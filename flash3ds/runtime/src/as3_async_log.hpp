#ifndef FLASH3DS_AS3_ASYNC_LOG_HPP
#define FLASH3DS_AS3_ASYNC_LOG_HPP

#include <array>
#include <cstddef>
#include <string>

namespace f3d_perf {

// Bounded ring-buffer logger inspired by flashporter/platform/3ds/asynclog.c.
// Avoids blocking the 3DS frame loop on slow SD card writes: gameplay queues
// short messages and flushes them in batches on idle/pause/exit.

template <size_t Capacity = 64>
class AsyncLogRing {
public:
    void push(std::string msg) {
        if (msg.empty()) return;
        ring_[head_] = std::move(msg);
        head_ = (head_ + 1u) % Capacity;
        if (count_ < Capacity) {
            ++count_;
        } else {
            tail_ = (tail_ + 1u) % Capacity;
            ++dropped_;
        }
    }

    bool pop(std::string &out) {
        if (count_ == 0u) return false;
        out = std::move(ring_[tail_]);
        tail_ = (tail_ + 1u) % Capacity;
        --count_;
        return true;
    }

    template <typename WriterFn>
    size_t flush(WriterFn &&writer, size_t max_items = Capacity) {
        size_t written = 0u;
        std::string msg;
        while (written < max_items && pop(msg)) {
            writer(msg);
            ++written;
        }
        return written;
    }

    size_t size() const { return count_; }
    size_t dropped() const { return dropped_; }

private:
    std::array<std::string, Capacity> ring_{};
    size_t head_ = 0u;
    size_t tail_ = 0u;
    size_t count_ = 0u;
    size_t dropped_ = 0u;
};

} // namespace f3d_perf

#endif
