// A single-producer / single-consumer ring buffer in fixed storage (N a power of two). Lock-free with 32-bit atomics only (the
// Wii U's CPU has no 64-bit atomics, see App). The producer calls write(), the consumer read(); size()/space() are safe from both.
#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace voice {

template <typename T, size_t N>
class SpscRing {
    static_assert(N && (N & (N - 1)) == 0, "N must be a power of two");
public:
    size_t size() const { return head_.load(std::memory_order_acquire) - tail_.load(std::memory_order_acquire); }
    size_t space() const { return N - size(); }
    // Producer: copies up to n items in, returns how many fit.
    size_t write(const T* src, size_t n) {
        const uint32_t head = head_.load(std::memory_order_relaxed);
        const size_t room = N - (head - tail_.load(std::memory_order_acquire));
        if (n > room) n = room;
        for (size_t i = 0; i < n; i++) buf_[(head + i) & (N - 1)] = src[i];
        head_.store(head + (uint32_t)n, std::memory_order_release);
        return n;
    }
    // Consumer: copies up to n items out, returns how many were there.
    size_t read(T* dst, size_t n) {
        const uint32_t tail = tail_.load(std::memory_order_relaxed);
        const size_t have = head_.load(std::memory_order_acquire) - tail;
        if (n > have) n = have;
        for (size_t i = 0; i < n; i++) dst[i] = buf_[(tail + i) & (N - 1)];
        tail_.store(tail + (uint32_t)n, std::memory_order_release);
        return n;
    }
    // Consumer: throws the oldest n items away (to catch up after a stall).
    size_t skip(size_t n) {
        const uint32_t tail = tail_.load(std::memory_order_relaxed);
        const size_t have = head_.load(std::memory_order_acquire) - tail;
        if (n > have) n = have;
        tail_.store(tail + (uint32_t)n, std::memory_order_release);
        return n;
    }
private:
    T buf_[N] = {};
    std::atomic<uint32_t> head_{0};
    std::atomic<uint32_t> tail_{0};
};

} // namespace voice
