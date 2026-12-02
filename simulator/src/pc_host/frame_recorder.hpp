#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>

namespace freescope::pc_host {

/* Lossless raw wire-frame recorder (.fsw binary stream of FreescopeWaveHeader v1/v2 + payload).
   Invoked directly from the I/O receive thread so every received frame is captured even when
   the 60 Hz UI skips intermediate frames. */
class FrameRecorder {
public:
    FrameRecorder() = default;
    ~FrameRecorder();

    FrameRecorder(const FrameRecorder&) = delete;
    FrameRecorder& operator=(const FrameRecorder&) = delete;

    bool start(const std::string& path);
    void stop();
    bool writeRawFrame(const std::uint8_t* bytes, std::size_t len);

    bool isRecording() const { return recording_.load(std::memory_order_acquire); }
    std::uint64_t framesWritten() const { return frames_.load(std::memory_order_relaxed); }
    std::uint64_t bytesWritten() const { return bytes_.load(std::memory_order_relaxed); }
    std::string path() const;

private:
    mutable std::mutex mutex_;
    std::FILE* file_ = nullptr;
    std::string path_;
    std::atomic<bool> recording_{false};
    std::atomic<std::uint64_t> frames_{0};
    std::atomic<std::uint64_t> bytes_{0};
};

} // namespace freescope::pc_host
