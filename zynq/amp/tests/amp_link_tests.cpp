#include "stm32_link_bridge.hpp"
#include "link_transports.h"
#include "stm32_core.h"

#include <cstdio>
#include <cstring>

namespace {

struct AsyncTestHal {
    int asyncMode = 0;
    int failCh = -1;
    uint8_t appliedTerm[4]{};
    uint8_t appliedAtten[4]{};
    uint8_t appliedCoup[4]{};
    int applyCalls = 0;
};

int halApplyFrontend(void* ctx, uint8_t ch, uint8_t term50, uint8_t atten10x, uint8_t coupling)
{
    auto* h = static_cast<AsyncTestHal*>(ctx);
    if(h == nullptr || ch >= 4u) return -1;
    ++h->applyCalls;
    if(h->failCh == static_cast<int>(ch)) return -1;
    h->appliedTerm[ch] = term50;
    h->appliedAtten[ch] = atten10x;
    h->appliedCoup[ch] = coupling;
    return h->asyncMode ? 1 : 0; /* 1 = ACCEPTED async, 0 = APPLIED sync */
}

} // namespace

extern "C" int test_amp_link(void)
{
    int errors = 0;
    const auto check = [&](bool ok, const char* msg) {
        if(!ok) {
            std::fprintf(stderr, "AMP_LINK FAIL: %s\n", msg);
            ++errors;
        }
    };

    /* 1. Safe stub mode (default on Zynq until STM32 physical bus pins are finalized) */
    {
        freescope::ScopeModel model;
        freescope::amp::Stm32LinkBridge bridge;
        char resp[160]{};
        check(!bridge.hasLiveTransport(), "default bridge starts in stub mode");
        check(bridge.handleCommand(model, "LINK:STAT?", resp, sizeof(resp)), "stub LINK:STAT? succeeds");
        check(std::strstr(resp, "LINK stub") != nullptr && std::strlen(resp) < 128u,
              "stub telemetry compact and < 128 B");
        /* Strict integer overflow / UB defense on UI:KNOB, UI:KEY, and UI:TOUCH + tiny buffer check */
        check(!bridge.handleCommand(model, "UI:KNOB 999999999999999999", resp, sizeof(resp)),
              "overflowing UI:KNOB rejected safely");
        check(bridge.handleCommand(model, "UI:KNOB 2", resp, sizeof(resp)) &&
              std::strcmp(resp, "OK\n") == 0, "valid UI:KNOB accepted via bridge");
        check(!bridge.handleCommand(model, "UI:KEY 999999999999999999 1", resp, sizeof(resp)),
              "overflowing UI:KEY rejected safely");
        check(!bridge.handleCommand(model, "UI:TOUCH DOWN 999999999999999999 10", resp, sizeof(resp)),
              "overflowing UI:TOUCH rejected safely");
        char tiny[8]{};
        check(!bridge.handleCommand(model, "LINK:STAT?", tiny, sizeof(tiny)) && tiny[0] == '\0',
              "undersized LINK:STAT? leaves empty string instead of truncated telemetry");
        char tiny2[2]{};
        check(!bridge.handleCommand(model, "UI:KEY 0 1", tiny2, sizeof(tiny2)),
              "tiny buffer must fail instead of returning true on truncated OK");
        /* Fast DOWN+UP tap drained before LVGL read must preserve both events in touch FIFO */
        check(bridge.handleCommand(model, "UI:TOUCH DOWN 500 300", resp, sizeof(resp)) &&
              bridge.handleCommand(model, "UI:TOUCH UP 500 300", resp, sizeof(resp)),
              "fast touch DOWN+UP queued");
        freescope::amp::Stm32TouchSnapshot t1{}, t2{};
        check(bridge.touchPendingCount() == 2u &&
              bridge.popTouch(t1) && t1.pressed && t1.x == 500u && t1.y == 300u &&
              bridge.popTouch(t2) && !t2.pressed && t2.x == 500u && t2.y == 300u &&
              bridge.touchPendingCount() == 0u,
              "touch FIFO preserves rapid tap DOWN then UP without collapse");
        bool armedSeen = false;
        bridge.setSingleShotHook([](bool armed, void* ctx) { *static_cast<bool*>(ctx) = armed; }, &armedSeen);
        check(bridge.handleCommand(model, "UI:KEY 1 1", resp, sizeof(resp)) && armedSeen,
              "Single key invokes SingleShotHook(true)");
        check(!bridge.handleCommand(model, "LINK:PING", resp, sizeof(resp)) &&
              std::strcmp(resp, "ERR LINK_STUB\n") == 0, "stub LINK:PING reports ERR LINK_STUB");
        check(!bridge.handleCommand(model, "LINK:RESYNC", resp, sizeof(resp)) &&
              std::strcmp(resp, "ERR LINK_STUB\n") == 0, "stub LINK:RESYNC reports ERR LINK_STUB");
        check(bridge.pollEvents(model) == 0u, "stub pollEvents is zero-work no-op");
        check(bridge.syncFrontend(model) == 0u, "stub syncFrontend performs zero bus sends");
    }

    /* 2. Full end-to-end Zynq Stm32LinkBridge <-> SPI+IRQ Sim <-> Stm32Core */
    {
        freescope::ScopeModel model;
        AsyncTestHal halState{};
        halState.asyncMode = 1; /* exercise 3-state desired/in_flight/applied flow */
        Stm32BoardHal hal{};
        hal.ctx = &halState;
        hal.apply_frontend = &halApplyFrontend;

        Stm32Core stm32{};
        stm32_core_init(&stm32, 0x1111u, &hal);

        FsLinkSpiIrqSim spiSim{};
        FsLinkTransport tr{};
        fslink_spi_sim_init(&spiSim, &stm32, 42u, 0u, &tr);

        freescope::amp::Stm32LinkBridge bridge;
        bridge.init(&tr);
        check(bridge.hasLiveTransport(), "live SPI transport active");

        char resp[160]{};
        check(bridge.handleCommand(model, "LINK:PING", resp, sizeof(resp)) &&
              std::strstr(resp, "OK session=") != nullptr, "live LINK:PING succeeds");
        check(bridge.client().peer_session_id == 0x1111u, "peer session_id captured");

        /* Initial frontend sync: reject all-zero CH0 first, verify retry succeeds once HAL heals! */
        halState.failCh = 0;
        check(bridge.syncFrontend(model) == 3u, "initial sync with CH0 rejected pushes 3 channels");
        halState.failCh = -1;
        check(bridge.syncFrontend(model) == 1u, "rejected all-zero CH0 retries on next sync");
        check(bridge.syncFrontend(model) == 0u, "unchanged channels do not re-send");

        /* Change CH1 scale to 1.0 V/div (atten_10x=1) and confirm STM32 async completion */
        check(model.setChannelVoltsPerDivision(0, 1.0), "CH1 scale updated to 1.0 V/div");
        check(bridge.syncFrontend(model) == 1u, "only changed CH1 synced");
        check(bridge.client().fe[0].status == STM32_FE_ACCEPTED &&
              bridge.client().fe[0].has_in_flight == 1u, "CH1 stays in_flight until async complete");
        check(stm32_core_complete_frontend(&stm32, 0u, stm32.fe[0].in_flight_token, 1, 20u) == 0,
              "STM32 async completion enqueues FRONTEND_STATUS");
        check(bridge.pollEvents(model) >= 1u, "pollEvents drains FRONTEND_STATUS");
        check(bridge.client().fe[0].status == STM32_FE_APPLIED &&
              bridge.client().fe[0].applied.atten_10x == 1u &&
              bridge.client().fe[0].has_in_flight == 0u, "CH1 transitioned to APPLIED");

        /* STM32 front-panel button (key 0 = Run/Stop) toggles ScopeModel running state! */
        const bool wasRunning = model.isRunning();
        stm32_core_poll_button(&stm32, 0u, 1u, 10u); /* edge -> candidate_state=1 */
        stm32_core_poll_button(&stm32, 0u, 1u, 30u); /* >= debounce -> KEY press event */
        check(bridge.pollEvents(model) >= 1u, "pollEvents receives KEY press");
        check(model.isRunning() != wasRunning, "STM32 KEY 0 toggled ScopeModel Run/Stop");

        /* STM32 quadrature knob turn (4 quarter-steps = 1 detent) dispatches UI:KNOB */
        const uint8_t cwSeq[4] = {1u, 3u, 2u, 0u};
        for(int i = 0; i < 4; ++i) {
            stm32_core_poll_knob(&stm32, 0u, cwSeq[i], static_cast<uint32_t>(50 + i * 5));
        }
        const std::uint32_t evBeforeKnob = bridge.eventsDispatched();
        check(bridge.pollEvents(model) >= 1u, "pollEvents receives KNOB detent");
        check(bridge.eventsDispatched() > evBeforeKnob, "KNOB event dispatched to ScopeModel");

        /* STM32 touch event clamped & captured */
        stm32_core_push_touch(&stm32, 1u, 1234u, 567u);
        check(bridge.pollEvents(model) >= 1u, "pollEvents receives TOUCH event");
        check(bridge.touch().pressed && bridge.touch().x == 1234u && bridge.touch().y == 567u,
              "touch snapshot matches STM32 coordinates");

        /* STM32 unexpected reboot (new session_id = 0x2222) -> automatic full resync! */
        halState.asyncMode = 0;
        halState.appliedAtten[0] = 0u;
        stm32_core_init(&stm32, 0x2222u, &hal);
        stm32_core_push_touch(&stm32, 0u, 100u, 200u);
        check(bridge.pollEvents(model) >= 1u, "pollEvents detects STM32 reboot session change");
        check(bridge.client().peer_session_id == 0x2222u, "updated peer_session_id after reboot");
        check(bridge.client().resync_count >= 1u, "auto resync executed after STM32 reboot");
        check(halState.appliedAtten[0] == 1u, "rebooted STM32 restored CH1 atten_10x=1 via resync");

        check(bridge.handleCommand(model, "LINK:STAT?", resp, sizeof(resp)) &&
              std::strstr(resp, "LINK live") != nullptr &&
              std::strstr(resp, "rs=1") != nullptr &&
              std::strlen(resp) < 128u, "LINK:STAT? reports live compact telemetry");

        /* Failed SYNC_SNAPSHOT (STM32 sets FSLINK_FLAG_ERROR) must NOT advance session or return OK */
        halState.failCh = 1;
        stm32_core_init(&stm32, 0x4444u, &hal);
        const uint32_t prevResyncs = bridge.client().resync_count;
        check(!bridge.handleCommand(model, "LINK:RESYNC", resp, sizeof(resp)) &&
              std::strcmp(resp, "ERR LINK_IO\n") == 0, "failed SYNC_SNAPSHOT reports ERR LINK_IO");
        check(bridge.client().peer_session_id == 0x2222u &&
              bridge.client().needs_resync == 1u &&
              bridge.client().resync_count == prevResyncs,
              "failed SYNC_SNAPSHOT preserves old session & needs_resync=1");

        /* Rejected set_frontend (STM32_FE_FAILED) must NOT poison lastShadow_ -> retries once HAL heals */
        halState.failCh = -1;
        check(bridge.handleCommand(model, "LINK:RESYNC", resp, sizeof(resp)) &&
              bridge.client().peer_session_id == 0x4444u, "healed SYNC_SNAPSHOT succeeds");
        halState.failCh = 2;
        check(model.setChannelVoltsPerDivision(2, 2.0), "CH3 scale changed to 2.0 V/div");
        check(bridge.syncFrontend(model) == 0u, "rejected CH3 sync not counted as applied");
        halState.failCh = -1;
        check(bridge.syncFrontend(model) == 1u && halState.appliedAtten[2] == 1u,
              "rejected CH3 retries cleanly once STM32 HAL recovers");
    }

    /* 3. Dual-bus portability: same Stm32LinkBridge over I2C transport */
    {
        freescope::ScopeModel model;
        AsyncTestHal halState{};
        Stm32BoardHal hal{};
        hal.ctx = &halState;
        hal.apply_frontend = &halApplyFrontend;

        Stm32Core stm32{};
        stm32_core_init(&stm32, 0x3333u, &hal);

        FsLinkI2cSim i2cSim{};
        FsLinkTransport tr{};
        fslink_i2c_sim_init(&i2cSim, &stm32, &tr);

        freescope::amp::Stm32LinkBridge bridge;
        bridge.init(&tr);
        char resp[128]{};
        check(bridge.handleCommand(model, "LINK:PING", resp, sizeof(resp)), "I2C LINK:PING succeeds");
        check(bridge.syncFrontend(model) == 4u && i2cSim.transactions >= 5u,
              "I2C syncFrontend transfers all 4 channels");
        check(bridge.handleCommand(model, "LINK:RESYNC", resp, sizeof(resp)) &&
              std::strcmp(resp, "OK\n") == 0, "I2C LINK:RESYNC succeeds");
    }

    return errors;
}
