#pragma once

#include "link_zynq_client.h"
#include "scope_model.hpp"

#include <cstddef>
#include <cstdint>

namespace freescope::amp {

struct Stm32TouchSnapshot {
    bool pressed = false;
    std::uint16_t x = 0u;
    std::uint16_t y = 0u;
    std::uint32_t eventCount = 0u;
};

/* Freestanding, zero-allocation CPU0 bridge between ScopeModel and Zynq<->STM32 link v1.
 * Defaults to a safe no-op stub transport until physical STM32 SPI/I2C pins are finalized
 * (zero fabricated hardware registers, zero blocking retries in stub mode). */
class Stm32LinkBridge {
public:
    Stm32LinkBridge();

    /* Pass nullptr for safe stub mode (no physical bus attached yet), or a real/simulated FsLinkTransport. */
    void init(const FsLinkTransport* transport);

    using SingleShotHook = void (*)(bool armed, void* ctx);
    void setSingleShotHook(SingleShotHook hook, void* ctx);

    bool hasLiveTransport() const { return liveTransport_; }
    const FsLinkZynqClient& client() const { return client_; }
    const Stm32TouchSnapshot& touch() const { return touch_; }
    bool popTouch(Stm32TouchSnapshot& out);
    std::size_t touchPendingCount() const { return touchCount_; }
    std::uint32_t eventsDispatched() const { return eventsDispatched_; }
    std::uint32_t frontendSyncCount() const { return frontendSyncCount_; }

    /* Drain up to maxEvents queued STM32 events (KEY/KNOB/TOUCH/FRONTEND_STATUS) and apply to ScopeModel.
     * Also executes automatic full frontend resync if STM32 reboot (session change) was detected. */
    std::size_t pollEvents(ScopeModel& model, std::size_t maxEvents = 4u);

    /* Diff ScopeModel channel frontend state (50 Ohm / 10x atten / coupling) and push changes to STM32. */
    std::size_t syncFrontend(const ScopeModel& model);

    /* Apply one ASCII link/UI command ("LINK:STAT?", "LINK:PING", "LINK:RESYNC", "UI:KEY ...", "UI:TOUCH ..."). */
    bool handleCommand(ScopeModel& model, const char* command, char* response, std::size_t capacity);

    /* Apply a translated STM32 event command ("UI:KNOB ...", "UI:KEY ...", "UI:TOUCH ...") to ScopeModel. */
    bool dispatchEventCommand(ScopeModel& model, const char* command);

private:
    static FsZynqFrontendConfig extractFrontend(const ChannelState& ch);
    static bool sameFrontend(const FsZynqFrontendConfig& a, const FsZynqFrontendConfig& b);

    FsLinkZynqClient client_{};
    bool liveTransport_ = false;
    bool channelSynced_[4]{};
    FsZynqFrontendConfig lastShadow_[4]{};
    std::uint64_t lastSyncModelRevision_ = 0u;
    bool hasPendingRetry_ = false;
    SingleShotHook singleShotHook_ = nullptr;
    void* singleShotCtx_ = nullptr;
    Stm32TouchSnapshot touch_{};
    static constexpr std::size_t kTouchQueueCapacity = 8u;
    Stm32TouchSnapshot touchQueue_[kTouchQueueCapacity]{};
    std::size_t touchHead_ = 0u;
    std::size_t touchTail_ = 0u;
    std::size_t touchCount_ = 0u;
    std::uint32_t eventsDispatched_ = 0u;
    std::uint32_t frontendSyncCount_ = 0u;
};

} // namespace freescope::amp
