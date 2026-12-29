#ifndef FLASH3DS_AS3_SOUND_ENV_HPP
#define FLASH3DS_AS3_SOUND_ENV_HPP

#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

namespace f3d_as3 {

// SWF timeline sound envelope / fade mixer inspired by flashporter/as3/avm1.h
// (`fading[8]`) and flashporter/flash/sound_backend.h.

struct SoundEnvelopePoint {
    uint32_t pos44 = 0;       // sample position at 44.1 kHz
    uint16_t left_level = 32768;  // 0..32768
    uint16_t right_level = 32768; // 0..32768
};

struct ActiveSoundFade {
    bool active = false;
    int32_t voice = -1;
    double start_ms = 0.0;
    std::vector<SoundEnvelopePoint> points;
};

struct SoundTransformState {
    double volume = 100.0; // 0..100
    double pan = 0.0;      // -100..100
};

inline SoundTransformState evaluate_sound_envelope(
    const std::vector<SoundEnvelopePoint> &points, double elapsed_ms) {
    SoundTransformState out;
    if (points.empty()) return out;
    const double pos44 = std::max(0.0, elapsed_ms * 44.1);
    double left = static_cast<double>(points[0].left_level) / 32768.0;
    double right = static_cast<double>(points[0].right_level) / 32768.0;
    if (pos44 >= static_cast<double>(points.back().pos44)) {
        left = static_cast<double>(points.back().left_level) / 32768.0;
        right = static_cast<double>(points.back().right_level) / 32768.0;
    } else {
        for (size_t i = 0; i + 1 < points.size(); ++i) {
            const double p0 = static_cast<double>(points[i].pos44);
            const double p1 = static_cast<double>(points[i + 1].pos44);
            if (pos44 >= p0 && pos44 <= p1) {
                const double span = p1 - p0;
                const double f = (span > 1e-6) ? ((pos44 - p0) / span) : 0.0;
                const double l0 = static_cast<double>(points[i].left_level) / 32768.0;
                const double l1 = static_cast<double>(points[i + 1].left_level) / 32768.0;
                const double r0 = static_cast<double>(points[i].right_level) / 32768.0;
                const double r1 = static_cast<double>(points[i + 1].right_level) / 32768.0;
                left = l0 + (l1 - l0) * f;
                right = r0 + (r1 - r0) * f;
                break;
            }
        }
    }
    const double peak = std::max(left, right);
    out.volume = std::max(0.0, std::min(100.0, peak * 100.0));
    if (peak > 1e-6) {
        out.pan = std::max(-100.0, std::min(100.0, ((right - left) / peak) * 100.0));
    } else {
        out.pan = 0.0;
    }
    return out;
}

template <size_t MaxVoices = 8>
class SoundEnvelopeMixer {
public:
    void start(int32_t voice, double now_ms, std::vector<SoundEnvelopePoint> points) {
        if (points.empty()) return;
        size_t slot = 0;
        for (size_t i = 0; i < MaxVoices; ++i) {
            if (!slots_[i].active) { slot = i; break; }
        }
        slots_[slot].active = true;
        slots_[slot].voice = voice;
        slots_[slot].start_ms = now_ms;
        slots_[slot].points = std::move(points);
    }

    template <typename ApplyFn>
    void tick(double now_ms, ApplyFn &&apply) {
        for (auto &s : slots_) {
            if (!s.active) continue;
            const double elapsed = now_ms - s.start_ms;
            SoundTransformState st = evaluate_sound_envelope(s.points, elapsed);
            apply(s.voice, st.volume, st.pan);
            if (!s.points.empty() && elapsed * 44.1 >= static_cast<double>(s.points.back().pos44)) {
                s.active = false;
                s.points.clear();
            }
        }
    }

    size_t active_count() const {
        size_t c = 0;
        for (const auto &s : slots_) if (s.active) ++c;
        return c;
    }

private:
    std::array<ActiveSoundFade, MaxVoices> slots_{};
};

} // namespace f3d_as3

#endif
