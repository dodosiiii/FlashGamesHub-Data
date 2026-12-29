#ifndef FLASH3DS_AS3_RASTER_HPP
#define FLASH3DS_AS3_RASTER_HPP

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace f3d_as3 {

// Fast 256-entry gradient ramp and scanline polygon fill inspired by
// flashporter/flash/raster.c.

inline double raster_unit01(double t) {
    // NaN-safe clamp to [0, 1] (matches flashporter/flash/raster.c unit01).
    return (t > 0.0) ? ((t < 1.0) ? t : 1.0) : 0.0;
}

inline uint8_t raster_clamp_u8(double v) {
    if (v <= 0.0) return 0u;
    if (v >= 255.0) return 255u;
    return static_cast<uint8_t>(v + 0.5);
}

inline double srgb_to_linear(double c01) {
    return (c01 <= 0.04045) ? (c01 / 12.92) : std::pow((c01 + 0.055) / 1.055, 2.4);
}

inline double linear_to_srgb(double c01) {
    return (c01 <= 0.0031308) ? (c01 * 12.92) : (1.055 * std::pow(c01, 1.0 / 2.4) - 0.055);
}

enum class GradientSpread : uint8_t {
    Pad = 0,
    Reflect = 1,
    Repeat = 2,
};

struct GradientRamp {
    std::array<uint32_t, 256> lut{};
    GradientSpread spread = GradientSpread::Pad;

    // Build a 256-entry ARGB32 lookup table from stops.
    // ratios are in [0, 255], colors are 0xRRGGBB, alphas are in [0, 1].
    void build(const std::vector<uint32_t> &colors,
               const std::vector<double> &alphas,
               const std::vector<double> &ratios,
               GradientSpread spread_mode = GradientSpread::Pad,
               bool linear_rgb = false) {
        spread = spread_mode;
        const size_t n = std::min(colors.size(), std::min(alphas.size(), ratios.size()));
        if (n == 0) {
            lut.fill(0u);
            return;
        }
        auto pack = [](uint8_t a, uint8_t r, uint8_t g, uint8_t b) -> uint32_t {
            return (static_cast<uint32_t>(a) << 24) |
                   (static_cast<uint32_t>(r) << 16) |
                   (static_cast<uint32_t>(g) << 8) |
                   static_cast<uint32_t>(b);
        };
        for (size_t i = 0; i < 256; ++i) {
            const double pos = static_cast<double>(i);
            if (pos <= ratios[0] || n == 1) {
                const uint32_t c = colors[0];
                lut[i] = pack(raster_clamp_u8(alphas[0] * 255.0),
                              static_cast<uint8_t>((c >> 16) & 0xFFu),
                              static_cast<uint8_t>((c >> 8) & 0xFFu),
                              static_cast<uint8_t>(c & 0xFFu));
                continue;
            }
            if (pos >= ratios[n - 1]) {
                const uint32_t c = colors[n - 1];
                lut[i] = pack(raster_clamp_u8(alphas[n - 1] * 255.0),
                              static_cast<uint8_t>((c >> 16) & 0xFFu),
                              static_cast<uint8_t>((c >> 8) & 0xFFu),
                              static_cast<uint8_t>(c & 0xFFu));
                continue;
            }
            size_t seg = 0;
            while (seg + 1 < n && ratios[seg + 1] < pos) ++seg;
            const double r0 = ratios[seg];
            const double r1 = ratios[seg + 1];
            const double span = r1 - r0;
            const double f = (span > 1e-9) ? raster_unit01((pos - r0) / span) : 0.0;
            const uint32_t c0 = colors[seg];
            const uint32_t c1 = colors[seg + 1];
            double red0 = static_cast<double>((c0 >> 16) & 0xFFu) / 255.0;
            double grn0 = static_cast<double>((c0 >> 8) & 0xFFu) / 255.0;
            double blu0 = static_cast<double>(c0 & 0xFFu) / 255.0;
            double red1 = static_cast<double>((c1 >> 16) & 0xFFu) / 255.0;
            double grn1 = static_cast<double>((c1 >> 8) & 0xFFu) / 255.0;
            double blu1 = static_cast<double>(c1 & 0xFFu) / 255.0;
            double rr, gg, bb;
            if (linear_rgb) {
                rr = linear_to_srgb(srgb_to_linear(red0) * (1.0 - f) + srgb_to_linear(red1) * f);
                gg = linear_to_srgb(srgb_to_linear(grn0) * (1.0 - f) + srgb_to_linear(grn1) * f);
                bb = linear_to_srgb(srgb_to_linear(blu0) * (1.0 - f) + srgb_to_linear(blu1) * f);
            } else {
                rr = red0 * (1.0 - f) + red1 * f;
                gg = grn0 * (1.0 - f) + grn1 * f;
                bb = blu0 * (1.0 - f) + blu1 * f;
            }
            const double aa = alphas[seg] * (1.0 - f) + alphas[seg + 1] * f;
            lut[i] = pack(raster_clamp_u8(aa * 255.0),
                          raster_clamp_u8(rr * 255.0),
                          raster_clamp_u8(gg * 255.0),
                          raster_clamp_u8(bb * 255.0));
        }
    }

    uint32_t sample(double t) const {
        if (!std::isfinite(t)) t = 0.0;
        if (spread == GradientSpread::Pad) {
            t = raster_unit01(t);
        } else if (spread == GradientSpread::Repeat) {
            t = t - std::floor(t);
        } else { // Reflect
            double m = std::fmod(t, 2.0);
            if (m < 0.0) m += 2.0;
            t = (m > 1.0) ? (2.0 - m) : m;
        }
        const size_t idx = static_cast<size_t>(std::min(255.0, std::max(0.0, t * 255.0 + 0.5)));
        return lut[idx];
    }

    static double linear_t(double gx) {
        // Flash gradient box spans [-819.2, 819.2].
        return (gx + 819.2) / 1638.4;
    }

    static double radial_t(double gx, double gy, double focal = 0.0) {
        const double x = gx / 819.2;
        const double y = gy / 819.2;
        if (std::fabs(focal) < 1e-6) {
            return std::sqrt(x * x + y * y);
        }
        const double f = std::max(-0.99, std::min(0.99, focal));
        const double dx = x - f;
        const double a = dx * dx + y * y;
        if (a < 1e-12) return 0.0;
        const double b = f * dx;
        const double c = f * f - 1.0;
        const double disc = std::max(0.0, b * b - a * c);
        const double s = (-b + std::sqrt(disc)) / a;
        return (s > 1e-9) ? (1.0 / s) : 1.0;
    }
};

// Porter-Duff source-over blend of ARGB32 `src` onto `dst`.
inline uint32_t raster_blend_over(uint32_t dst, uint32_t src) {
    const uint32_t sa = (src >> 24) & 0xFFu;
    if (sa == 0u) return dst;
    if (sa == 255u) return src;
    const double af = static_cast<double>(sa) / 255.0;
    const double ad = static_cast<double>((dst >> 24) & 0xFFu) / 255.0;
    const double ao = af + ad * (1.0 - af);
    if (ao <= 0.0) return 0u;
    const uint8_t r = raster_clamp_u8((((src >> 16) & 0xFFu) * af + ((dst >> 16) & 0xFFu) * ad * (1.0 - af)) / ao);
    const uint8_t g = raster_clamp_u8((((src >> 8) & 0xFFu) * af + ((dst >> 8) & 0xFFu) * ad * (1.0 - af)) / ao);
    const uint8_t b = raster_clamp_u8(((src & 0xFFu) * af + (dst & 0xFFu) * ad * (1.0 - af)) / ao);
    return (static_cast<uint32_t>(raster_clamp_u8(ao * 255.0)) << 24) |
           (static_cast<uint32_t>(r) << 16) |
           (static_cast<uint32_t>(g) << 8) |
           static_cast<uint32_t>(b);
}

struct RasterPoint {
    double x = 0.0;
    double y = 0.0;
};

// Scanline polygon fill supporting even-odd and non-zero winding rules.
template <typename PixelFn>
inline void raster_fill_polygon(std::vector<uint32_t> &dst, uint32_t dw, uint32_t dh,
                                const std::vector<RasterPoint> &poly,
                                bool non_zero_winding,
                                PixelFn &&pixel_color) {
    if (dw == 0 || dh == 0 || poly.size() < 3) return;
    double min_y = poly[0].y, max_y = poly[0].y;
    for (const auto &p : poly) {
        if (p.y < min_y) min_y = p.y;
        if (p.y > max_y) max_y = p.y;
    }
    const int32_t y0 = std::max<int32_t>(0, static_cast<int32_t>(std::floor(min_y)));
    const int32_t y1 = std::min<int32_t>(static_cast<int32_t>(dh) - 1, static_cast<int32_t>(std::ceil(max_y)));
    struct Crossing {
        double x;
        int dir;
    };
    std::vector<Crossing> crossings;
    crossings.reserve(16);
    const size_t n = poly.size();
    for (int32_t y = y0; y <= y1; ++y) {
        const double sy = static_cast<double>(y) + 0.5;
        crossings.clear();
        for (size_t i = 0; i < n; ++i) {
            const auto &a = poly[i];
            const auto &b = poly[(i + 1) % n];
            if ((a.y <= sy && b.y > sy) || (b.y <= sy && a.y > sy)) {
                const double t = (sy - a.y) / (b.y - a.y);
                crossings.push_back(Crossing{a.x + t * (b.x - a.x), (b.y > a.y) ? 1 : -1});
            }
        }
        if (crossings.size() < 2) continue;
        std::sort(crossings.begin(), crossings.end(),
                  [](const Crossing &l, const Crossing &r) { return l.x < r.x; });
        int winding = 0;
        bool inside = false;
        for (size_t k = 0; k + 1 < crossings.size(); ++k) {
            if (non_zero_winding) {
                winding += crossings[k].dir;
                inside = (winding != 0);
            } else {
                inside = !inside;
            }
            if (!inside) continue;
            const int32_t x0 = std::max<int32_t>(0, static_cast<int32_t>(std::ceil(crossings[k].x - 0.5)));
            const int32_t x1 = std::min<int32_t>(static_cast<int32_t>(dw) - 1, static_cast<int32_t>(std::floor(crossings[k + 1].x - 0.5)));
            for (int32_t x = x0; x <= x1; ++x) {
                const size_t idx = static_cast<size_t>(y) * dw + static_cast<size_t>(x);
                dst[idx] = raster_blend_over(dst[idx], pixel_color(x, y));
            }
        }
    }
}

} // namespace f3d_as3

#endif
