#include "stm32_link_bridge.hpp"

#include <cstdio>
#include <cstring>

namespace freescope::amp {
namespace {

int stubSendFrame(void*, const uint8_t*, size_t) { return FSLINK_ERR_IO; }
int stubRecvFrame(void*, uint8_t*, size_t, size_t* out_len, uint32_t)
{
    if(out_len != nullptr) *out_len = 0u;
    return FSLINK_ERR_TIMEOUT;
}
int stubIrqPending(void*) { return 0; }
void stubBackoffMs(void*, uint32_t) {}

FsLinkTransport makeStubTransport()
{
    FsLinkTransport t{};
    t.ctx = nullptr;
    t.send_frame = &stubSendFrame;
    t.recv_frame = &stubRecvFrame;
    t.irq_pending = &stubIrqPending;
    t.backoff_ms = &stubBackoffMs;
    return t;
}

bool writeText(char* out, std::size_t cap, const char* text)
{
    if(out == nullptr || cap == 0u || text == nullptr) return false;
    const std::size_t len = std::strlen(text);
    if(len + 1u > cap) return false;
    std::memcpy(out, text, len + 1u);
    return true;
}

/* Overflow-safe strict signed 32-bit decimal parser (no sscanf UB on out-of-range inputs). */
bool parseInt32Strict(const char*& p, std::int32_t& out)
{
    if(p == nullptr) return false;
    bool neg = false;
    if(*p == '-') {
        neg = true;
        ++p;
    } else if(*p == '+') {
        ++p;
    }
    if(*p < '0' || *p > '9') return false;
    std::uint64_t acc = 0u;
    const std::uint64_t limit = neg ? 2147483648ULL : 2147483647ULL;
    while(*p >= '0' && *p <= '9') {
        const std::uint64_t digit = static_cast<std::uint64_t>(*p - '0');
        if(acc > (limit - digit) / 10ULL) return false;
        acc = acc * 10ULL + digit;
        ++p;
    }
    if(neg) {
        out = (acc == 2147483648ULL) ? (-2147483647 - 1) : -static_cast<std::int32_t>(acc);
    } else {
        out = static_cast<std::int32_t>(acc);
    }
    return true;
}

} // namespace

Stm32LinkBridge::Stm32LinkBridge()
{
    init(nullptr);
}

void Stm32LinkBridge::init(const FsLinkTransport* transport)
{
    FsLinkTransport active = (transport != nullptr) ? *transport : makeStubTransport();
    liveTransport_ = (transport != nullptr);
    std::memset(channelSynced_, 0, sizeof(channelSynced_));
    lastSyncModelRevision_ = 0u;
    hasPendingRetry_ = false;
    std::memset(lastShadow_, 0, sizeof(lastShadow_));
    touch_ = Stm32TouchSnapshot{};
    touchHead_ = 0u;
    touchTail_ = 0u;
    touchCount_ = 0u;
    eventsDispatched_ = 0u;
    frontendSyncCount_ = 0u;
    fslink_client_init(&client_, &active);
}

bool Stm32LinkBridge::popTouch(Stm32TouchSnapshot& out)
{
    if(touchCount_ == 0u) return false;
    out = touchQueue_[touchHead_];
    touchHead_ = (touchHead_ + 1u) % kTouchQueueCapacity;
    --touchCount_;
    return true;
}

void Stm32LinkBridge::setSingleShotHook(SingleShotHook hook, void* ctx)
{
    singleShotHook_ = hook;
    singleShotCtx_ = ctx;
}

FsZynqFrontendConfig Stm32LinkBridge::extractFrontend(const ChannelState& ch)
{
    FsZynqFrontendConfig cfg{};
    cfg.term_50ohm = ch.terminatedAtFiftyOhms ? 1u : 0u;
    cfg.atten_10x = (ch.voltsPerDivision >= 0.5) ? 1u : 0u;
    cfg.coupling = (ch.coupling == Coupling::AC) ? 1u
                                                 : (ch.coupling == Coupling::GND ? 2u : 0u);
    return cfg;
}

bool Stm32LinkBridge::sameFrontend(const FsZynqFrontendConfig& a, const FsZynqFrontendConfig& b)
{
    return a.term_50ohm == b.term_50ohm &&
           a.atten_10x == b.atten_10x &&
           a.coupling == b.coupling;
}

bool Stm32LinkBridge::dispatchEventCommand(ScopeModel& model, const char* command)
{
    if(command == nullptr || command[0] == '\0') return false;

    if(std::strncmp(command, "UI:KNOB ", 8u) == 0) {
        const char* p = command + 8u;
        std::int32_t steps = 0;
        if(!parseInt32Strict(p, steps) || *p != '\0' || steps < -1000 || steps > 1000) return false;
        model.knobTurn(static_cast<int>(steps));
        ++eventsDispatched_;
        return true;
    }
    if(std::strncmp(command, "UI:KEY ", 7u) == 0) {
        const char* p = command + 7u;
        std::int32_t keyId = 0;
        std::int32_t action = 0;
        if(!parseInt32Strict(p, keyId) || *p != ' ') return false;
        ++p;
        if(!parseInt32Strict(p, action) || *p != '\0') return false;
        if(keyId < 0 || keyId >= 16 || action < 0 || action > 2) return false;
        if(action == 1) {
            switch(keyId) {
                case 0:
                    if(singleShotHook_ != nullptr) singleShotHook_(false, singleShotCtx_);
                    model.dispatch(UiAction::RunStop);
                    break;
                case 1:
                    if(singleShotHook_ != nullptr) singleShotHook_(true, singleShotCtx_);
                    model.dispatch(UiAction::Single);
                    break;
                case 2:
                    if(singleShotHook_ != nullptr) singleShotHook_(false, singleShotCtx_);
                    model.dispatch(UiAction::AutoSetup);
                    break;
                case 3:
                    model.dispatch(UiAction::ToggleMenu);
                    break;
                case 4:
                case 5:
                case 6:
                case 7:
                    model.dispatch(UiAction::SelectChannel, static_cast<int>(keyId - 4));
                    break;
                default: break;
            }
        } else if(action == 2) {
            if(keyId == 2) {
                if(singleShotHook_ != nullptr) singleShotHook_(false, singleShotCtx_);
                model.dispatch(UiAction::Toolbar, static_cast<int>(ToolbarCommand::Preset));
            } else if(keyId >= 4 && keyId <= 7) {
                model.dispatch(UiAction::ToggleChannel, static_cast<int>(keyId - 4));
            }
        }
        ++eventsDispatched_;
        return true;
    }
    if(std::strncmp(command, "UI:TOUCH ", 9u) == 0) {
        const char* p = command + 9u;
        bool pressed = false;
        if(std::strncmp(p, "DOWN ", 5u) == 0) { pressed = true; p += 5u; }
        else if(std::strncmp(p, "MOVE ", 5u) == 0) { pressed = true; p += 5u; }
        else if(std::strncmp(p, "UP ", 3u) == 0) { pressed = false; p += 3u; }
        else return false;

        std::int32_t x = 0;
        std::int32_t y = 0;
        if(!parseInt32Strict(p, x) || *p != ' ') return false;
        ++p;
        if(!parseInt32Strict(p, y) || *p != '\0') return false;
        if(x < 0) x = 0;
        if(x > 2159) x = 2159;
        if(y < 0) y = 0;
        if(y > 1079) y = 1079;
        touch_.pressed = pressed;
        touch_.x = static_cast<std::uint16_t>(x);
        touch_.y = static_cast<std::uint16_t>(y);
        ++touch_.eventCount;
        if(touchCount_ < kTouchQueueCapacity) {
            touchQueue_[touchTail_] = touch_;
            touchTail_ = (touchTail_ + 1u) % kTouchQueueCapacity;
            ++touchCount_;
        } else {
            /* Drop oldest queued sample when consumer lags so newest tap/release is preserved. */
            touchQueue_[touchTail_] = touch_;
            touchTail_ = (touchTail_ + 1u) % kTouchQueueCapacity;
            touchHead_ = touchTail_;
        }
        ++eventsDispatched_;
        return true;
    }
    return false;
}

std::size_t Stm32LinkBridge::pollEvents(ScopeModel& model, std::size_t maxEvents)
{
    if(!liveTransport_ || maxEvents == 0u) return 0u;
    std::size_t handled = 0u;
    for(std::size_t i = 0u; i < maxEvents; ++i) {
        char cmdBuf[64]{};
        const int rc = fslink_client_poll_event(&client_, cmdBuf, sizeof(cmdBuf));
        if(rc <= 0) break;
        ++handled;
        if(cmdBuf[0] != '\0') {
            (void)dispatchEventCommand(model, cmdBuf);
        }
        if(client_.needs_resync != 0u) {
            (void)fslink_client_resync_all(&client_);
        }
    }
    if(client_.needs_resync != 0u) {
        (void)fslink_client_resync_all(&client_);
    }
    return handled;
}

std::size_t Stm32LinkBridge::syncFrontend(const ScopeModel& model)
{
    const std::uint64_t rev = model.revision();
    const bool allSynced = channelSynced_[0] && channelSynced_[1] && channelSynced_[2] && channelSynced_[3];
    if(allSynced && rev == lastSyncModelRevision_ && !hasPendingRetry_) {
        return 0u;
    }
    std::size_t pushed = 0u;
    bool anyFailed = false;
    const auto& channels = model.channels();
    for(std::uint8_t ch = 0u; ch < 4u; ++ch) {
        const FsZynqFrontendConfig desired = extractFrontend(channels[ch]);
        if(channelSynced_[ch] && sameFrontend(desired, lastShadow_[ch])) {
            continue;
        }
        if(liveTransport_) {
            uint8_t ackStatus = 0u;
            const int rc = fslink_client_set_frontend(&client_, ch,
                                                      desired.term_50ohm, desired.atten_10x,
                                                      desired.coupling, &ackStatus);
            if(rc == FSLINK_OK && ackStatus != 2u) {
                lastShadow_[ch] = desired;
                channelSynced_[ch] = true;
                ++pushed;
                ++frontendSyncCount_;
            } else {
                /* Rejected (STM32_FE_FAILED) or transport error: leave channelSynced_[ch]=false to retry. */
                anyFailed = true;
            }
        } else {
            /* Stub mode: record desired shadow without issuing blocking bus retries. */
            client_.fe[ch].desired = desired;
            lastShadow_[ch] = desired;
            channelSynced_[ch] = true;
        }
    }
    lastSyncModelRevision_ = rev;
    hasPendingRetry_ = anyFailed;
    return pushed;
}

bool Stm32LinkBridge::handleCommand(ScopeModel& model, const char* command,
                                    char* response, std::size_t capacity)
{
    if(command == nullptr || response == nullptr || capacity == 0u) return false;
    if(std::strcmp(command, "LINK:STAT?") == 0) {
        /* Compact telemetry (<= 106 bytes even with all 32-bit counters maxed; guaranteed < 128 B). */
        const int n = std::snprintf(
            response, capacity,
            "LINK %s s=%lx ev=%lu sy=%lu rs=%lu e=%lu/%lu/%lu fe=%u%u%u%u\n",
            liveTransport_ ? "live" : "stub",
            static_cast<unsigned long>(client_.peer_session_id),
            static_cast<unsigned long>(eventsDispatched_),
            static_cast<unsigned long>(frontendSyncCount_),
            static_cast<unsigned long>(client_.resync_count),
            static_cast<unsigned long>(client_.send_errors),
            static_cast<unsigned long>(client_.crc_errors),
            static_cast<unsigned long>(client_.timeouts),
            static_cast<unsigned>(client_.fe[0].status),
            static_cast<unsigned>(client_.fe[1].status),
            static_cast<unsigned>(client_.fe[2].status),
            static_cast<unsigned>(client_.fe[3].status));
        if(n <= 0 || static_cast<std::size_t>(n) >= capacity) {
            if(!writeText(response, capacity, "ERR OVERFLOW\n")) response[0] = '\0';
            return false;
        }
        return true;
    }
    if(std::strcmp(command, "LINK:PING") == 0) {
        if(!liveTransport_) {
            (void)writeText(response, capacity, "ERR LINK_STUB\n");
            return false;
        }
        const int rc = fslink_client_ping(&client_);
        if(rc == FSLINK_OK) {
            if(client_.needs_resync != 0u) {
                (void)fslink_client_resync_all(&client_);
            }
            const int n = std::snprintf(response, capacity, "OK session=%lu\n",
                                        static_cast<unsigned long>(client_.peer_session_id));
            if(n <= 0 || static_cast<std::size_t>(n) >= capacity) {
                if(!writeText(response, capacity, "ERR OVERFLOW\n")) response[0] = '\0';
                return false;
            }
            return true;
        }
        (void)writeText(response, capacity, "ERR LINK_IO\n");
        return false;
    }
    if(std::strcmp(command, "LINK:RESYNC") == 0) {
        if(!liveTransport_) {
            (void)writeText(response, capacity, "ERR LINK_STUB\n");
            return false;
        }
        const int rc = fslink_client_resync_all(&client_);
        if(rc == FSLINK_OK) {
            hasPendingRetry_ = false;
            for(std::size_t ch = 0u; ch < 4u; ++ch) {
                channelSynced_[ch] = true;
                lastShadow_[ch] = client_.fe[ch].desired;
            }
            return writeText(response, capacity, "OK\n");
        }
        (void)writeText(response, capacity, "ERR LINK_IO\n");
        return false;
    }
    if(std::strncmp(command, "UI:KNOB ", 8u) == 0 ||
       std::strncmp(command, "UI:KEY ", 7u) == 0 ||
       std::strncmp(command, "UI:TOUCH ", 9u) == 0) {
        if(dispatchEventCommand(model, command)) {
            return writeText(response, capacity, "OK\n");
        }
        return false;
    }
    return false;
}

} // namespace freescope::amp
