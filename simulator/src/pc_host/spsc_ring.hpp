#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace freescope::pc_host {

/* Lock-free Single-Producer Single-Consumer fixed-capacity ring buffer.
   All slots are pre-allocated once on construction so the I/O receive thread
   performs zero heap allocations on the hot waveform ingest path. */
template<typename T, std::size_t CapacityPow2>
class SpscRing {
    static_assert((CapacityPow2 >= 2) && ((CapacityPow2 & (CapacityPow2 - 1)) == 0),
                  "CapacityPow2 must be a power of two >= 2");

public:
    SpscRing() : slots_(std::make_unique<std::array<T, CapacityPow2>>()) {}

    template<typename Writer>
    bool tryPushInPlace(Writer&& writer)
    {
        const std::size_t head = head_.load(std::memory_order_relaxed);
        const std::size_t next = (head + 1U) & kMask;
        if(next == tail_.load(std::memory_order_acquire)) {
            return false;
        }
        if(!writer((*slots_)[head])) {
            return false;
        }
        head_.store(next, std::memory_order_release);
        return true;
    }

    bool tryPop(T& out)
    {
        const std::size_t tail = tail_.load(std::memory_order_relaxed);
        if(tail == head_.load(std::memory_order_acquire)) {
            return false;
        }
        out = (*slots_)[tail];
        tail_.store((tail + 1U) & kMask, std::memory_order_release);
        return true;
    }

    /* Drain all queued items and deliver only the newest frame to the UI thread,
       counting intermediate frames skipped for display pacing. */
    bool popLatest(T& out, std::uint64_t& skippedCount)
    {
        std::size_t tail = tail_.load(std::memory_order_relaxed);
        const std::size_t head = head_.load(std::memory_order_acquire);
        if(tail == head) {
            return false;
        }
        std::size_t latest = tail;
        std::size_t next = (tail + 1U) & kMask;
        while(next != head) {
            latest = next;
            next = (next + 1U) & kMask;
            ++skippedCount;
        }
        out = (*slots_)[latest];
        tail_.store(head, std::memory_order_release);
        return true;
    }

    void clear()
    {
        const std::size_t head = head_.load(std::memory_order_acquire);
        tail_.store(head, std::memory_order_release);
    }

private:
    static constexpr std::size_t kMask = CapacityPow2 - 1U;

    std::unique_ptr<std::array<T, CapacityPow2>> slots_;
    alignas(64) std::atomic<std::size_t> head_{0};
    alignas(64) std::atomic<std::size_t> tail_{0};
};

} // namespace freescope::pc_host
