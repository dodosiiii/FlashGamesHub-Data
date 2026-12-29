#ifndef FLASH3DS_AS3_MATH_HPP
#define FLASH3DS_AS3_MATH_HPP

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace f3d_as3 {

// On Nintendo 3DS, the ARM11 FPU runs in flush-to-zero (FTZ) mode: denormals
// like 4.94e-324 become 0.0, which breaks code initialized to Number.MIN_VALUE
// that waits for a value > 0 (adapted from flashporter/as3/as3.h).
#if defined(__3DS__) || defined(__arm__)
constexpr double kNumberMinValue = 2.2250738585072014e-308;
#else
constexpr double kNumberMinValue = 4.9406564584124654e-324;
#endif

constexpr double kNumberMaxValue = 1.7976931348623157e+308;

// Guard against integer wraparound / catastrophic allocations on 32-bit 3DS
// (inspired by flashporter/as3/bytes.c BYTES_MAX).
constexpr size_t kMaxByteArrayLength = 64u * 1024u * 1024u;
constexpr size_t kMaxArrayLength = 1000000u;

// Fast floor avoiding libm calls on ARM11 (no hardware floor instruction).
inline double as3_floor(double x) {
    if (!(x > -2147483648.0 && x < 2147483647.0)) {
        return std::floor(x);
    }
    double t = static_cast<double>(static_cast<int32_t>(x));
    return (t == x) ? x : ((t > x) ? (t - 1.0) : t);
}

// Exact ECMAScript / AS3 ToUint32 (no UB on values outside int64_t range).
inline uint32_t as3_to_uint32(double d) {
    if (!std::isfinite(d) || d == 0.0) {
        return 0u;
    }
    if (d >= 0.0 && d < 4294967296.0) {
        return static_cast<uint32_t>(d);
    }
    if (d > -2147483648.0 && d < 0.0) {
        return static_cast<uint32_t>(static_cast<int32_t>(d));
    }
    double m = std::fmod(std::trunc(d), 4294967296.0);
    if (m < 0.0) {
        m += 4294967296.0;
    }
    return static_cast<uint32_t>(m);
}

// Exact ECMAScript / AS3 ToInt32.
inline int32_t as3_to_int32(double d) {
    if (!std::isfinite(d) || d == 0.0) {
        return 0;
    }
    if (d > -2147483648.0 && d < 2147483648.0) {
        return static_cast<int32_t>(d);
    }
    return static_cast<int32_t>(as3_to_uint32(d));
}

// AS3 Math.round: halves round toward +Infinity, preserves -0 for -0.5 <= a < 0.
// Avoids rounding artifacts of floor(a + 0.5) on 0.49999999999999994 and 2^52+1.
inline double as3_round(double a) {
    if (!std::isfinite(a)) {
        return a;
    }
    double f = as3_floor(a);
    double r = (a - f >= 0.5) ? (f + 1.0) : f;
    return (r == 0.0 && (a < 0.0 || std::signbit(a))) ? -0.0 : r;
}

// AS3 Math.pow: pow(1, NaN) and pow(+-1, +-Infinity) yield NaN (C yields 1).
inline double as3_pow(double a, double b) {
    if (std::isnan(b) || (std::fabs(a) == 1.0 && std::isinf(b))) {
        return std::numeric_limits<double>::quiet_NaN();
    }
    return std::pow(a, b);
}

// AS3 Math.min / Math.max propagate NaN instead of dropping it like std::min/max.
inline double as3_min(double a, double b) {
    return (a < b || std::isnan(a)) ? a : b;
}

inline double as3_max(double a, double b) {
    return (a > b || std::isnan(a)) ? a : b;
}

// Fast `%` on positive whole numbers (skips slow bit-by-bit fmod on ARM11).
inline double as3_mod(double a, double b) {
    if (a > 0.0 && a <= 4294967295.0 && b > 0.0 && b <= 4294967295.0) {
        uint32_t x = static_cast<uint32_t>(a);
        uint32_t y = static_cast<uint32_t>(b);
        if (static_cast<double>(x) == a && static_cast<double>(y) == b) {
            return static_cast<double>(x % y);
        }
    }
    return std::fmod(a, b);
}

// Deterministic, fast xorshift32 PRNG for Math.random() (adapted from flashporter/as3/as3rt.c).
inline uint32_t &as3_rng_state() {
    static uint32_t state = 0x6D2B79F5u;
    return state;
}

inline double as3_random() {
    uint32_t &s = as3_rng_state();
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return static_cast<double>(s) / 4294967296.0;
}

} // namespace f3d_as3

#endif
