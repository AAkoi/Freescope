#include "pc_host/frame_recorder.hpp"

namespace freescope::pc_host {

FrameRecorder::~FrameRecorder()
{
    stop();
}

bool FrameRecorder::start(const std::string& path)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if(file_ != nullptr) {
        std::fclose(file_);
        file_ = nullptr;
    }
    recording_.store(false, std::memory_order_release);
    if(path.empty()) {
        return false;
    }
    std::FILE* opened = std::fopen(path.c_str(), "wb");
    if(opened == nullptr) {
        return false;
    }
    file_ = opened;
    path_ = path;
    frames_.store(0, std::memory_order_relaxed);
    bytes_.store(0, std::memory_order_relaxed);
    recording_.store(true, std::memory_order_release);
    return true;
}

void FrameRecorder::stop()
{
    std::lock_guard<std::mutex> lock(mutex_);
    recording_.store(false, std::memory_order_release);
    if(file_ != nullptr) {
        std::fflush(file_);
        std::fclose(file_);
        file_ = nullptr;
    }
}

bool FrameRecorder::writeRawFrame(const std::uint8_t* bytes, std::size_t len)
{
    if(!recording_.load(std::memory_order_acquire) || bytes == nullptr || len == 0) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if(file_ == nullptr) {
        return false;
    }
    const std::size_t written = std::fwrite(bytes, 1, len, file_);
    if(written != len) {
        std::fclose(file_);
        file_ = nullptr;
        recording_.store(false, std::memory_order_release);
        return false;
    }
    frames_.fetch_add(1, std::memory_order_relaxed);
    bytes_.fetch_add(written, std::memory_order_relaxed);
    return true;
}

std::string FrameRecorder::path() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return path_;
}

} // namespace freescope::pc_host
