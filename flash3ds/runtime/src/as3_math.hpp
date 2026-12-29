#ifndef FLASH3DS_AS3_MATH_HPP
#define FLASH3DS_AS3_MATH_HPP

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>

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

// --- AS3 / AVM1 string <-> number helpers (adapted from flashporter/as3/as3rt.c & avm1_number.inc) ---

inline bool as3_is_ws(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

inline double as3_pow10_u32(uint32_t e) {
    double r = 1.0;
    double a = 10.0;
    for (;;) {
        if (e & 1u) r *= a;
        e >>= 1;
        if (e == 0) return r;
        a *= a;
    }
}

// Exact ECMAScript / AS3 Number(s) coercion:
// - Whitespace-only / empty string -> 0.0
// - Only "Infinity" (with optional +/-) is accepted as infinity (not "inf"/"INF")
// - Hex prefix "0x" / "0X" is parsed as unsigned base-16
// - Trailing non-whitespace junk -> NaN (unlike strtod)
inline double as3_str_num(const char *s) {
    if (!s) return 0.0;
    while (as3_is_ws(*s)) ++s;
    if (*s == '\0') return 0.0;

    // Fast path for plain integers up to 9 digits (avoids strtod overhead on ARM11).
    {
        const char *p = s;
        bool neg = (*p == '-');
        if (neg) ++p;
        int32_t v = 0, n = 0;
        while (*p >= '0' && *p <= '9' && n < 9) {
            v = v * 10 + (*p++ - '0');
            ++n;
        }
        const char *q = p;
        while (as3_is_ws(*q)) ++q;
        if (n > 0 && *q == '\0' && !(*p >= '0' && *p <= '9') && *p != '.' && *p != 'e' && *p != 'E') {
            return neg ? -static_cast<double>(v) : static_cast<double>(v);
        }
    }

    // Only accept exact "Infinity" word (reject "inf", "INF", "infinity", "nan").
    const char *w = s + ((*s == '+' || *s == '-') ? 1 : 0);
    if ((*w >= 'a' && *w <= 'z') || (*w >= 'A' && *w <= 'Z')) {
        if (std::strncmp(w, "Infinity", 8) != 0) {
            return std::numeric_limits<double>::quiet_NaN();
        }
        const char *q = w + 8;
        while (as3_is_ws(*q)) ++q;
        if (*q != '\0') return std::numeric_limits<double>::quiet_NaN();
        return (*s == '-') ? -std::numeric_limits<double>::infinity()
                           : std::numeric_limits<double>::infinity();
    }

    char *end = nullptr;
    double v = 0.0;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        v = static_cast<double>(std::strtoul(s, &end, 16));
    } else {
        v = std::strtod(s, &end);
    }
    if (end == s) return std::numeric_limits<double>::quiet_NaN();
    while (as3_is_ws(*end)) ++end;
    return (*end != '\0') ? std::numeric_limits<double>::quiet_NaN() : v;
}

// AS3 parseFloat(s) matching avmplus / Flash Player behavior:
// - Ignores trailing junk ("3.5e2px" -> 350, "12abc" -> 12)
// - Does not parse hex ("0x10" -> 0)
// - Empty / non-numeric -> NaN
// - Supports optional +/- "Infinity"
inline double as3_parse_float(const char *s) {
    if (!s) return std::numeric_limits<double>::quiet_NaN();
    while (as3_is_ws(*s)) ++s;
    bool neg = (*s == '-');
    const char *digits = s + ((*s == '+' || *s == '-') ? 1 : 0);
    const char *p = digits;
    int total = 0;
    while (*p >= '0' && *p <= '9') { ++p; ++total; }
    if (*p == '.') {
        ++p;
        while (*p >= '0' && *p <= '9') { ++p; ++total; }
    }
    uint32_t exponent = 0;
    if (*p == 'e' || *p == 'E') {
        ++p;
        bool exp_neg = (*p == '-');
        if (*p == '+' || *p == '-') ++p;
        if (exp_neg && *p == '\0') {
            return std::numeric_limits<double>::quiet_NaN();
        }
        while (*p >= '0' && *p <= '9') {
            exponent = exponent * 10u + static_cast<uint32_t>(*p - '0');
            ++p;
        }
        if (exp_neg) exponent = 0u - exponent;
    }
    if (total == 0) {
        while (as3_is_ws(*p)) ++p;
        if (std::strncmp(p, "Infinity", 8) == 0 && (p[8] == '\0' || as3_is_ws(p[8]))) {
            return neg ? -std::numeric_limits<double>::infinity()
                       : std::numeric_limits<double>::infinity();
        }
        return std::numeric_limits<double>::quiet_NaN();
    }
    double result = 0.0;
    int32_t decimals = -1;
    if (total > 15) {
        std::string text;
        text.reserve(static_cast<size_t>(total) + 1);
        for (const char *q = digits; (*q >= '0' && *q <= '9') || (*q == '.' && decimals < 0); ++q) {
            if (*q == '.') {
                decimals = 0;
            } else {
                if (decimals >= 0) ++decimals;
                text.push_back(*q);
            }
        }
        result = std::strtod(text.c_str(), nullptr);
    } else {
        for (const char *q = digits; (*q >= '0' && *q <= '9') || (*q == '.' && decimals < 0); ++q) {
            if (*q == '.') {
                decimals = 0;
            } else {
                if (decimals >= 0) ++decimals;
                result = result * 10.0 + static_cast<double>(*q - '0');
            }
        }
    }
    int32_t e = static_cast<int32_t>(exponent);
    if (decimals > 0) e = static_cast<int32_t>(static_cast<uint32_t>(e) - static_cast<uint32_t>(decimals));
    if (e > 0) {
        result *= as3_pow10_u32(static_cast<uint32_t>(e));
    } else if (e < 0) {
        int64_t down = -static_cast<int64_t>(e);
        if (down > 307) {
            result /= as3_pow10_u32(static_cast<uint32_t>(down - 307));
            down = 307;
        }
        result /= as3_pow10_u32(static_cast<uint32_t>(down));
    }
    return neg ? -result : result;
}

// AS3 parseInt(s, radix):
// - Empty / no valid digits / invalid radix -> NaN
// - Leading "0x"/"0X" selects base 16 when radix is 0 or 16
// - Leading "0" with base 0 parses as base 10 (AS3 does not default to octal)
// - Accumulates in double to avoid 32-bit/64-bit strtol clamping
inline double as3_parse_int(const char *s, int32_t radix) {
    if (!s) return std::numeric_limits<double>::quiet_NaN();
    while (as3_is_ws(*s)) ++s;
    if (*s == '\0') return std::numeric_limits<double>::quiet_NaN();
    bool neg = false;
    if (*s == '-') {
        neg = true;
        ++s;
    } else if (*s == '+') {
        ++s;
    }
    bool strip_prefix = true;
    if (radix != 0) {
        if (radix < 2 || radix > 36) return std::numeric_limits<double>::quiet_NaN();
        if (radix != 16) strip_prefix = false;
    } else {
        radix = 10;
    }
    if (strip_prefix && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s += 2;
        radix = 16;
    }
    double result = 0.0;
    bool got_digit = false;
    for (; *s != '\0'; ++s) {
        int d = -1;
        if (*s >= '0' && *s <= '9') d = *s - '0';
        else if (*s >= 'a' && *s <= 'z') d = *s - 'a' + 10;
        else if (*s >= 'A' && *s <= 'Z') d = *s - 'A' + 10;
        if (d < 0 || d >= radix) break;
        got_digit = true;
        result = result * static_cast<double>(radix) + static_cast<double>(d);
    }
    if (!got_digit) return std::numeric_limits<double>::quiet_NaN();
    return neg ? -result : result;
}

inline std::string as3_num_str_base10(double n) {
    if (std::isnan(n)) return "NaN";
    if (std::isinf(n)) return n > 0.0 ? "Infinity" : "-Infinity";
    if (n == 0.0) return "0";
    char buf[64];
    if (n == std::trunc(n) && std::fabs(n) < 1e15) {
        std::snprintf(buf, sizeof(buf), "%.0f", n);
    } else {
        std::snprintf(buf, sizeof(buf), "%.15g", n);
    }
    return buf;
}

// AS3 Number.toString(radix): radix 2..36.
// For radix != 10, drops fractional part like Flash Player ((3.75).toString(2) == "11").
inline std::string as3_num_to_string_radix(double n, int32_t radix) {
    if (radix == 10 || std::isnan(n) || std::isinf(n)) {
        return as3_num_str_base10(n);
    }
    if (radix < 2 || radix > 36) {
        return as3_num_str_base10(n);
    }
    double v = as3_floor(std::fabs(n));
    if (v == 0.0) return "0";
    static const char kDigits[] = "0123456789abcdefghijklmnopqrstuvwxyz";
    char buf[1100];
    int i = static_cast<int>(sizeof(buf)) - 1;
    buf[i] = '\0';
    do {
        int d = static_cast<int>(std::fmod(v, static_cast<double>(radix)));
        if (d < 0) d = 0;
        if (d >= radix) d = radix - 1;
        buf[--i] = kDigits[d];
        v = as3_floor(v / static_cast<double>(radix));
    } while (v > 0.0 && i > 1);
    if (n < 0.0) buf[--i] = '-';
    return std::string(buf + i);
}

// AS3 Number.toFixed(digits): rounds half away from zero per ECMA-262 15.7.4.5.
inline std::string as3_num_to_fixed(double n, int32_t digits) {
    if (digits < 0) digits = 0;
    if (digits > 20) digits = 20;
    if (std::isnan(n) || std::fabs(n) >= 1e21) {
        return as3_num_str_base10(n);
    }
    if (n == 0.0) n = 0.0; // -0 -> "0.00"
    char buf[64];
    double t = std::ldexp(std::fabs(n), digits + 1);
    if (t != std::floor(t) || std::fmod(t, 2.0) != 1.0) {
        std::snprintf(buf, sizeof(buf), "%.*f", static_cast<int>(digits), n);
        return buf;
    }
    // Exact tie: print digits+1 decimals, drop trailing '5', carry +1 away from zero.
    std::snprintf(buf, sizeof(buf), "%.*f", static_cast<int>(digits + 1), n);
    size_t len = std::strlen(buf);
    size_t cut = (digits == 0) ? 2u : 1u;
    if (len <= cut) return buf;
    len -= cut;
    buf[len] = '\0';
    size_t i = len;
    bool carry = true;
    while (carry && i > 0 && buf[i - 1] != '-') {
        --i;
        if (buf[i] == '.') continue;
        if (buf[i] == '9') {
            buf[i] = '0';
        } else {
            ++buf[i];
            carry = false;
        }
    }
    if (carry) {
        std::memmove(buf + i + 1, buf + i, len - i + 1);
        buf[i] = '1';
    }
    return buf;
}

inline std::string as3_num_to_exponential(double n, int32_t digits) {
    if (digits < 0) digits = 0;
    if (digits > 20) digits = 20;
    if (!std::isfinite(n)) return as3_num_str_base10(n);
    if (n == 0.0) n = 0.0;
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.*e", static_cast<int>(digits), n);
    return buf;
}

inline std::string as3_num_to_precision(double n, int32_t precision) {
    if (precision < 1) precision = 1;
    if (precision > 21) precision = 21;
    if (!std::isfinite(n)) return as3_num_str_base10(n);
    if (n == 0.0) n = 0.0;
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.*g", static_cast<int>(precision), n);
    return buf;
}

// AVM1 15-digit number formatting (adapted from flashporter/as3/avm1_number.inc):
// 0.1 + 0.2 -> "0.3", 1 / 3 -> "0.333333333333333", 1e15 -> "1e+15", 0.000001 -> "1e-6".
inline void avm1_format_number(double n, char *out, size_t out_size) {
    if (!out || out_size == 0) return;
    if (std::isnan(n)) { std::snprintf(out, out_size, "NaN"); return; }
    if (std::isinf(n)) { std::snprintf(out, out_size, "%s", n > 0.0 ? "Infinity" : "-Infinity"); return; }
    if (n == 0.0) { std::snprintf(out, out_size, "0"); return; }
    if (n == as3_floor(n) && std::fabs(n) <= 2147483648.0) {
        std::snprintf(out, out_size, "%.0f", n);
        return;
    }
    auto shift10 = [](double v, int exp) -> double {
        double base = 10.0;
        bool down = exp < 0;
        unsigned e = static_cast<unsigned>(exp < 0 ? -exp : exp);
        for (; e > 0; e >>= 1) {
            if (e & 1u) v = down ? (v / base) : (v * base);
            base *= base;
        }
        return v;
    };
    auto next_digit = [](double *m) -> char {
        int d = static_cast<int>(*m);
        *m = (*m - static_cast<double>(d)) * 10.0;
        return static_cast<char>('0' + d);
    };
    constexpr int kDigits = 15;
    char tmp[64];
    char *o = tmp;
    if (n < 0.0) {
        n = -n;
        *o++ = '-';
    }
    char *first = o;
    int binary = 0;
    std::frexp(n, &binary);
    int exp = static_cast<int>(std::round((binary - 1) * 0.301029995663981));
    double m = shift10(n, -exp);
    if (static_cast<int>(m) == 0) m = shift10(n, -(--exp));
    if (static_cast<int>(m) >= 10) m = shift10(n, -(++exp));
    *o++ = '0';
    int whole = (exp >= 0 && exp < kDigits) ? (exp + 1) : ((exp < 0 && exp >= -5) ? 0 : 1);
    if (whole == 0) {
        *o++ = '0';
        *o++ = '.';
        for (int i = exp + 1; i < 0; ++i) *o++ = '0';
    }
    for (int written = 0; written < kDigits; ++written) {
        if (written == whole && whole > 0) *o++ = '.';
        *o++ = next_digit(&m);
    }
    if (next_digit(&m) >= '5') {
        for (char *c = o - 1; c >= first; --c) {
            if (*c == '9') {
                *c = '0';
            } else if (*c != '.') {
                (*c)++;
                break;
            }
        }
    }
    if (whole < kDigits) {
        while (o > first && o[-1] == '0') --o;
        if (o > first && o[-1] == '.') --o;
    }
    *o = '\0';
    char *start = first;
    while (start[0] == '0' && start[1] != '.' && start[1] != '\0') ++start;
    if (exp >= kDigits || exp < -5) {
        if (start[0] == '1' && start[1] == '0') {
            start[1] = '\0';
            ++exp;
        }
        o = start + std::strlen(start);
        std::snprintf(o, sizeof(tmp) - static_cast<size_t>(o - tmp), "e%+d", exp);
    }
    if (start != first) {
        std::memmove(first, start, std::strlen(start) + 1);
    }
    std::snprintf(out, out_size, "%s", tmp);
}

// Fast string equality check (first-byte reject, adapted from flashporter/as3/as3.h).
inline bool as3_streq(const char *a, const char *b) {
    if (a == b) return true;
    if (!a || !b || a[0] != b[0]) return false;
    return std::strcmp(a, b) == 0;
}

// --- UTF-16 code-unit helpers over UTF-8 strings (adapted from flashporter/as3/as3rt.c) ---

inline size_t as3_utf16_len(const std::string &s) {
    size_t units = 0;
    for (unsigned char c : s) {
        if ((c & 0xC0u) != 0x80u) {
            units += (c >= 0xF0u) ? 2u : 1u;
        }
    }
    return units;
}

inline uint32_t as3_utf8_decode_one(const char *s, size_t len, size_t pos, size_t *step_out) {
    unsigned char b0 = static_cast<unsigned char>(s[pos]);
    if (b0 < 0x80u) { *step_out = 1; return b0; }
    if ((b0 & 0xE0u) == 0xC0u && pos + 1 < len) {
        *step_out = 2;
        return ((b0 & 0x1Fu) << 6) | (static_cast<unsigned char>(s[pos + 1]) & 0x3Fu);
    }
    if ((b0 & 0xF0u) == 0xE0u && pos + 2 < len) {
        *step_out = 3;
        return ((b0 & 0x0Fu) << 12) |
               ((static_cast<unsigned char>(s[pos + 1]) & 0x3Fu) << 6) |
               (static_cast<unsigned char>(s[pos + 2]) & 0x3Fu);
    }
    if ((b0 & 0xF8u) == 0xF0u && pos + 3 < len) {
        *step_out = 4;
        return ((b0 & 0x07u) << 18) |
               ((static_cast<unsigned char>(s[pos + 1]) & 0x3Fu) << 12) |
               ((static_cast<unsigned char>(s[pos + 2]) & 0x3Fu) << 6) |
               (static_cast<unsigned char>(s[pos + 3]) & 0x3Fu);
    }
    *step_out = 1;
    return b0;
}

inline void as3_utf8_append(std::string &out, uint32_t cp) {
    if (cp <= 0x7Fu) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0x10FFFFu) {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

// Convert UTF-16 code unit index to byte offset (clamped to s.size()).
inline size_t as3_utf16_to_byte(const std::string &s, size_t target_unit) {
    size_t pos = 0, unit = 0;
    while (pos < s.size() && unit < target_unit) {
        size_t step = 1;
        uint32_t cp = as3_utf8_decode_one(s.data(), s.size(), pos, &step);
        size_t ulen = (cp > 0xFFFFu) ? 2u : 1u;
        if (unit + ulen > target_unit) return pos;
        unit += ulen;
        pos += step;
    }
    return pos;
}

// Convert byte offset to UTF-16 code unit index.
inline size_t as3_byte_to_utf16(const std::string &s, size_t target_byte) {
    size_t pos = 0, unit = 0;
    if (target_byte > s.size()) target_byte = s.size();
    while (pos < target_byte) {
        size_t step = 1;
        uint32_t cp = as3_utf8_decode_one(s.data(), s.size(), pos, &step);
        unit += (cp > 0xFFFFu) ? 2u : 1u;
        pos += step;
    }
    return unit;
}

// Return the UTF-16 code unit at index i, or -1 if out of bounds.
inline int32_t as3_utf16_code_at(const std::string &s, int32_t idx) {
    if (idx < 0) return -1;
    size_t target = static_cast<size_t>(idx);
    size_t pos = 0, unit = 0;
    while (pos < s.size()) {
        size_t step = 1;
        uint32_t cp = as3_utf8_decode_one(s.data(), s.size(), pos, &step);
        if (cp <= 0xFFFFu) {
            if (unit == target) return static_cast<int32_t>(cp);
            unit += 1u;
        } else {
            uint32_t adj = cp - 0x10000u;
            if (unit == target) return static_cast<int32_t>(0xD800u + (adj >> 10));
            if (unit + 1u == target) return static_cast<int32_t>(0xDC00u + (adj & 0x3FFu));
            unit += 2u;
        }
        pos += step;
    }
    return -1;
}

inline std::string as3_utf16_char_at(const std::string &s, int32_t idx) {
    int32_t code = as3_utf16_code_at(s, idx);
    if (code < 0) return "";
    std::string out;
    as3_utf8_append(out, static_cast<uint32_t>(code));
    return out;
}

} // namespace f3d_as3

#endif
