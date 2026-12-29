#ifndef FLASH3DS_PLATFORM_3DS_PERF_HPP
#define FLASH3DS_PLATFORM_3DS_PERF_HPP

#include <algorithm>
#include <cstdint>
#include <vector>

namespace f3d_perf {

// Nintendo 3DS performance & stability helpers inspired by FlashPorter:
// - flash/readahead.c (prefetch hints once per frame window)
// - platform/common/framepace.h (fixed-timestep pacing with frame-skip cap)
// - platform/common/vramroom.h / linearcheck.c (linear/VRAM budget tracking)

class ReadAheadTracker {
public:
    explicit ReadAheadTracker(uint32_t max_chars = 4096, uint32_t window_frames = 60)
        : max_chars_(max_chars), window_frames_(window_frames),
          told_(static_cast<size_t>((max_chars + 7u) / 8u), 0u) {}

    void begin_frame() {
        if (++age_ >= window_frames_) {
            std::fill(told_.begin(), told_.end(), static_cast<uint8_t>(0u));
            age_ = 0;
        }
    }

    // Returns true the first time `char_id` is hinted in the current window.
    bool mark_hint(uint32_t char_id) {
        if (char_id >= max_chars_) return false;
        const size_t byte = char_id >> 3;
        const uint8_t bit = static_cast<uint8_t>(1u << (char_id & 7u));
        if ((told_[byte] & bit) != 0u) return false;
        told_[byte] |= bit;
        return true;
    }

private:
    uint32_t max_chars_;
    uint32_t window_frames_;
    uint32_t age_ = 0;
    std::vector<uint8_t> told_;
};

class FramePacer {
public:
    explicit FramePacer(double target_fps = 30.0, uint32_t max_catchup_steps = 3)
        : step_ms_(target_fps > 0.0 ? (1000.0 / target_fps) : (1000.0 / 30.0)),
          max_catchup_(max_catchup_steps) {}

    void set_target_fps(double fps) {
        if (fps > 0.0) step_ms_ = 1000.0 / fps;
    }

    // Feed elapsed milliseconds and return how many simulation frames to advance.
    uint32_t advance(double elapsed_ms) {
        if (elapsed_ms < 0.0) elapsed_ms = 0.0;
        if (elapsed_ms > step_ms_ * 4.0) elapsed_ms = step_ms_ * 4.0;
        accum_ms_ += elapsed_ms;
        uint32_t steps = 0;
        while (accum_ms_ >= step_ms_ && steps < max_catchup_) {
            accum_ms_ -= step_ms_;
            ++steps;
        }
        if (steps == max_catchup_ && accum_ms_ >= step_ms_) {
            accum_ms_ = 0.0;
        }
        return steps;
    }

    double step_ms() const { return step_ms_; }

private:
    double step_ms_;
    uint32_t max_catchup_;
    double accum_ms_ = 0.0;
};

class VramBudgetTracker {
public:
    explicit VramBudgetTracker(size_t budget_bytes = 24u * 1024u * 1024u)
        : budget_bytes_(budget_bytes) {}

    bool can_allocate(size_t bytes) const {
        return used_bytes_ <= budget_bytes_ && bytes <= (budget_bytes_ - used_bytes_);
    }

    bool needs_eviction(size_t high_water_percent = 85u) const {
        return used_bytes_ * 100u >= budget_bytes_ * high_water_percent;
    }

    void track_alloc(size_t bytes) {
        used_bytes_ += bytes;
        if (used_bytes_ > peak_bytes_) peak_bytes_ = used_bytes_;
    }

    void track_free(size_t bytes) {
        used_bytes_ = (bytes >= used_bytes_) ? 0u : (used_bytes_ - bytes);
    }

    size_t used_bytes() const { return used_bytes_; }
    size_t peak_bytes() const { return peak_bytes_; }
    size_t budget_bytes() const { return budget_bytes_; }

private:
    size_t budget_bytes_;
    size_t used_bytes_ = 0;
    size_t peak_bytes_ = 0;
};

} // namespace f3d_perf

#endif
