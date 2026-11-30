#pragma once

/*
 * Fixed-capacity containers for the heap-free core.  The model and the UI
 * state structs use these instead of std::string / std::vector so that a
 * steady-state frame performs zero allocations on the bare-metal target.
 * Overflow never throws: text is truncated, push_back returns false.
 */

#include <array>
#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <string_view>

namespace freescope {

template <std::size_t N>
class FixedString {
public:
    constexpr FixedString() = default;
    FixedString(const char* text) { assign(text != nullptr ? std::string_view(text) : std::string_view()); }
    FixedString(std::string_view text) { assign(text); }

    FixedString& operator=(std::string_view text)
    {
        assign(text);
        return *this;
    }

    FixedString& operator=(const char* text)
    {
        assign(text != nullptr ? std::string_view(text) : std::string_view());
        return *this;
    }

    void assign(std::string_view text)
    {
        size_ = text.size() < N ? text.size() : N;
        if(size_ > 0) {
            std::memcpy(data_, text.data(), size_);
        }
        data_[size_] = '\0';
    }

    void clear()
    {
        size_ = 0;
        data_[0] = '\0';
    }

    void append(std::string_view text)
    {
        const std::size_t room = N - size_;
        const std::size_t count = text.size() < room ? text.size() : room;
        if(count > 0) {
            std::memcpy(data_ + size_, text.data(), count);
        }
        size_ += count;
        data_[size_] = '\0';
    }

    /* printf into the buffer, replacing the content.  Truncates silently. */
#if defined(__GNUC__)
    __attribute__((format(printf, 2, 3)))
#endif
    int format(const char* fmt, ...)
    {
        va_list args;
        va_start(args, fmt);
        const int written = std::vsnprintf(data_, N + 1, fmt, args);
        va_end(args);
        size_ = written < 0 ? 0 : (static_cast<std::size_t>(written) < N ? static_cast<std::size_t>(written) : N);
        data_[size_] = '\0';
        return written;
    }

    const char* c_str() const { return data_; }
    const char* data() const { return data_; }
    std::size_t size() const { return size_; }
    bool empty() const { return size_ == 0; }
    static constexpr std::size_t capacity() { return N; }
    std::string_view view() const { return std::string_view(data_, size_); }
    operator std::string_view() const { return view(); }

    bool operator==(std::string_view other) const { return view() == other; }
    bool operator!=(std::string_view other) const { return view() != other; }

private:
    char data_[N + 1] = {};
    std::size_t size_ = 0;
};

using Text8 = FixedString<7>;
using Text16 = FixedString<15>;
using Text24 = FixedString<23>;
using Text32 = FixedString<31>;
using Text48 = FixedString<47>;
using Text64 = FixedString<63>;

template <typename T, std::size_t N>
class StaticVector {
public:
    bool push_back(const T& value)
    {
        if(size_ >= N) {
            return false;
        }
        items_[size_++] = value;
        return true;
    }

    void clear() { size_ = 0; }
    void pop_back()
    {
        if(size_ > 0) {
            --size_;
        }
    }
    bool erase(std::size_t index)
    {
        if(index >= size_) {
            return false;
        }
        for(std::size_t i = index; i + 1 < size_; ++i) {
            items_[i] = items_[i + 1];
        }
        --size_;
        return true;
    }

    T* erase(T* position)
    {
        const std::size_t index = static_cast<std::size_t>(position - begin());
        erase(index);
        return begin() + index;
    }

    T* insert(T* position, const T& value)
    {
        const std::size_t offset = static_cast<std::size_t>(position - begin());
        if(size_ >= N || offset > size_) {
            return end();
        }
        for(std::size_t i = size_; i > offset; --i) {
            items_[i] = items_[i - 1];
        }
        items_[offset] = value;
        ++size_;
        return begin() + offset;
    }

    T* erase(T* first, T* last)
    {
        const std::size_t firstIndex = static_cast<std::size_t>(first - begin());
        const std::size_t lastIndex = static_cast<std::size_t>(last - begin());
        if(firstIndex > lastIndex || lastIndex > size_) {
            return end();
        }
        const std::size_t count = lastIndex - firstIndex;
        for(std::size_t i = firstIndex; i + count < size_; ++i) {
            items_[i] = items_[i + count];
        }
        size_ -= count;
        return begin() + firstIndex;
    }

    std::size_t size() const { return size_; }
    bool empty() const { return size_ == 0; }
    bool full() const { return size_ == N; }
    static constexpr std::size_t capacity() { return N; }
    T& operator[](std::size_t index) { return items_[index]; }
    const T& operator[](std::size_t index) const { return items_[index]; }
    T& front() { return items_[0]; }
    const T& front() const { return items_[0]; }
    T& back() { return items_[size_ - 1]; }
    const T& back() const { return items_[size_ - 1]; }
    T* begin() { return items_.data(); }
    T* end() { return items_.data() + size_; }
    const T* begin() const { return items_.data(); }
    const T* end() const { return items_.data() + size_; }
    T* data() { return items_.data(); }
    const T* data() const { return items_.data(); }

    bool operator==(const StaticVector& other) const
    {
        if(size_ != other.size_) {
            return false;
        }
        for(std::size_t i = 0; i < size_; ++i) {
            if(!(items_[i] == other.items_[i])) {
                return false;
            }
        }
        return true;
    }

    bool operator!=(const StaticVector& other) const { return !(*this == other); }

private:
    std::array<T, N> items_{};
    std::size_t size_ = 0;
};

} // namespace freescope
