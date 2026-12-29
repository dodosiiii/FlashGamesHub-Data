#ifndef FLASH3DS_AS3_FILTERS_HPP
#define FLASH3DS_AS3_FILTERS_HPP

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace f3d_as3 {

// Self-contained live BitmapData filter processors (inspired by flashporter/flash/filters.h).
// Pixel format is ARGB32 (0xAARRGGBB).

inline uint8_t clamp_u8(double v) {
    if (v <= 0.0) return 0u;
    if (v >= 255.0) return 255u;
    return static_cast<uint8_t>(v + 0.5);
}

// Separable box blur pass on an ARGB32 pixel buffer (supports blurX, blurY, quality passes).
inline void filter_blur(std::vector<uint32_t> &dst, uint32_t dw, uint32_t dh,
                        const std::vector<uint32_t> &src, uint32_t sw, uint32_t sh,
                        int32_t sx0, int32_t sy0, int32_t rw, int32_t rh,
                        int32_t dx0, int32_t dy0,
                        double blur_x, double blur_y, int32_t quality) {
    if (sw == 0 || sh == 0 || dw == 0 || dh == 0 || rw <= 0 || rh <= 0) return;
    int32_t passes = std::max<int32_t>(1, std::min<int32_t>(quality, 3));
    int32_t rx = std::max<int32_t>(0, std::min<int32_t>(static_cast<int32_t>(blur_x * 0.5), 64));
    int32_t ry = std::max<int32_t>(0, std::min<int32_t>(static_cast<int32_t>(blur_y * 0.5), 64));

    std::vector<uint32_t> cur(static_cast<size_t>(rw) * static_cast<size_t>(rh), 0u);
    for (int32_t y = 0; y < rh; ++y) {
        int32_t sy = sy0 + y;
        if (sy < 0 || sy >= static_cast<int32_t>(sh)) continue;
        for (int32_t x = 0; x < rw; ++x) {
            int32_t sx = sx0 + x;
            if (sx < 0 || sx >= static_cast<int32_t>(sw)) continue;
            cur[static_cast<size_t>(y) * rw + x] = src[static_cast<size_t>(sy) * sw + sx];
        }
    }

    std::vector<uint32_t> tmp(cur.size(), 0u);
    for (int32_t p = 0; p < passes; ++p) {
        if (rx > 0) {
            for (int32_t y = 0; y < rh; ++y) {
                for (int32_t x = 0; x < rw; ++x) {
                    int32_t a = 0, r = 0, g = 0, b = 0, cnt = 0;
                    int32_t x0 = std::max<int32_t>(0, x - rx);
                    int32_t x1 = std::min<int32_t>(rw - 1, x + rx);
                    for (int32_t k = x0; k <= x1; ++k) {
                        uint32_t px = cur[static_cast<size_t>(y) * rw + k];
                        a += static_cast<int32_t>((px >> 24) & 0xFFu);
                        r += static_cast<int32_t>((px >> 16) & 0xFFu);
                        g += static_cast<int32_t>((px >> 8) & 0xFFu);
                        b += static_cast<int32_t>(px & 0xFFu);
                        ++cnt;
                    }
                    tmp[static_cast<size_t>(y) * rw + x] =
                        (static_cast<uint32_t>(a / cnt) << 24) |
                        (static_cast<uint32_t>(r / cnt) << 16) |
                        (static_cast<uint32_t>(g / cnt) << 8) |
                        static_cast<uint32_t>(b / cnt);
                }
            }
            cur.swap(tmp);
        }
        if (ry > 0) {
            for (int32_t y = 0; y < rh; ++y) {
                int32_t y0 = std::max<int32_t>(0, y - ry);
                int32_t y1 = std::min<int32_t>(rh - 1, y + ry);
                for (int32_t x = 0; x < rw; ++x) {
                    int32_t a = 0, r = 0, g = 0, b = 0, cnt = 0;
                    for (int32_t k = y0; k <= y1; ++k) {
                        uint32_t px = cur[static_cast<size_t>(k) * rw + x];
                        a += static_cast<int32_t>((px >> 24) & 0xFFu);
                        r += static_cast<int32_t>((px >> 16) & 0xFFu);
                        g += static_cast<int32_t>((px >> 8) & 0xFFu);
                        b += static_cast<int32_t>(px & 0xFFu);
                        ++cnt;
                    }
                    tmp[static_cast<size_t>(y) * rw + x] =
                        (static_cast<uint32_t>(a / cnt) << 24) |
                        (static_cast<uint32_t>(r / cnt) << 16) |
                        (static_cast<uint32_t>(g / cnt) << 8) |
                        static_cast<uint32_t>(b / cnt);
                }
            }
            cur.swap(tmp);
        }
    }

    for (int32_t y = 0; y < rh; ++y) {
        int32_t dy = dy0 + y;
        if (dy < 0 || dy >= static_cast<int32_t>(dh)) continue;
        for (int32_t x = 0; x < rw; ++x) {
            int32_t dx = dx0 + x;
            if (dx < 0 || dx >= static_cast<int32_t>(dw)) continue;
            dst[static_cast<size_t>(dy) * dw + dx] = cur[static_cast<size_t>(y) * rw + x];
        }
    }
}

// ColorMatrixFilter: 4 rows of 5 coefficients (r, g, b, a, offset).
inline void filter_color_matrix(std::vector<uint32_t> &dst, uint32_t dw, uint32_t dh,
                                const std::vector<uint32_t> &src, uint32_t sw, uint32_t sh,
                                int32_t sx0, int32_t sy0, int32_t rw, int32_t rh,
                                int32_t dx0, int32_t dy0,
                                const double m[20]) {
    if (sw == 0 || sh == 0 || dw == 0 || dh == 0 || rw <= 0 || rh <= 0) return;
    // Copy region first so in-place (dst == src) is safe when rects overlap.
    std::vector<uint32_t> region(static_cast<size_t>(rw) * static_cast<size_t>(rh), 0u);
    for (int32_t y = 0; y < rh; ++y) {
        int32_t sy = sy0 + y;
        if (sy < 0 || sy >= static_cast<int32_t>(sh)) continue;
        for (int32_t x = 0; x < rw; ++x) {
            int32_t sx = sx0 + x;
            if (sx < 0 || sx >= static_cast<int32_t>(sw)) continue;
            uint32_t px = src[static_cast<size_t>(sy) * sw + sx];
            double r = static_cast<double>((px >> 16) & 0xFFu);
            double g = static_cast<double>((px >> 8) & 0xFFu);
            double b = static_cast<double>(px & 0xFFu);
            double a = static_cast<double>((px >> 24) & 0xFFu);
            uint8_t nr = clamp_u8(m[0] * r + m[1] * g + m[2] * b + m[3] * a + m[4]);
            uint8_t ng = clamp_u8(m[5] * r + m[6] * g + m[7] * b + m[8] * a + m[9]);
            uint8_t nb = clamp_u8(m[10] * r + m[11] * g + m[12] * b + m[13] * a + m[14]);
            uint8_t na = clamp_u8(m[15] * r + m[16] * g + m[17] * b + m[18] * a + m[19]);
            region[static_cast<size_t>(y) * rw + x] =
                (static_cast<uint32_t>(na) << 24) |
                (static_cast<uint32_t>(nr) << 16) |
                (static_cast<uint32_t>(ng) << 8) |
                static_cast<uint32_t>(nb);
        }
    }
    for (int32_t y = 0; y < rh; ++y) {
        int32_t dy = dy0 + y;
        if (dy < 0 || dy >= static_cast<int32_t>(dh)) continue;
        for (int32_t x = 0; x < rw; ++x) {
            int32_t dx = dx0 + x;
            if (dx < 0 || dx >= static_cast<int32_t>(dw)) continue;
            dst[static_cast<size_t>(dy) * dw + dx] = region[static_cast<size_t>(y) * rw + x];
        }
    }
}

// GlowFilter / DropShadowFilter composite: blur source alpha, tint with color/alpha/strength,
// shift by (ox, oy), then composite original source on top (unless knockout/hideObject).
inline void filter_glow_or_shadow(std::vector<uint32_t> &dst, uint32_t dw, uint32_t dh,
                                  const std::vector<uint32_t> &src, uint32_t sw, uint32_t sh,
                                  int32_t sx0, int32_t sy0, int32_t rw, int32_t rh,
                                  int32_t dx0, int32_t dy0,
                                  uint32_t rgb_color, double alpha, double strength,
                                  double blur_x, double blur_y, int32_t quality,
                                  int32_t ox, int32_t oy, bool hide_object) {
    if (sw == 0 || sh == 0 || dw == 0 || dh == 0 || rw <= 0 || rh <= 0) return;
    std::vector<uint32_t> orig(static_cast<size_t>(rw) * static_cast<size_t>(rh), 0u);
    std::vector<uint32_t> mask(orig.size(), 0u);
    for (int32_t y = 0; y < rh; ++y) {
        int32_t sy = sy0 + y;
        if (sy < 0 || sy >= static_cast<int32_t>(sh)) continue;
        for (int32_t x = 0; x < rw; ++x) {
            int32_t sx = sx0 + x;
            if (sx < 0 || sx >= static_cast<int32_t>(sw)) continue;
            uint32_t px = src[static_cast<size_t>(sy) * sw + sx];
            orig[static_cast<size_t>(y) * rw + x] = px;
            mask[static_cast<size_t>(y) * rw + x] = (px & 0xFF000000u) | (rgb_color & 0x00FFFFFFu);
        }
    }
    std::vector<uint32_t> blurred(mask.size(), 0u);
    filter_blur(blurred, static_cast<uint32_t>(rw), static_cast<uint32_t>(rh),
                mask, static_cast<uint32_t>(rw), static_cast<uint32_t>(rh),
                0, 0, rw, rh, 0, 0, blur_x, blur_y, quality);

    const uint8_t cr = static_cast<uint8_t>((rgb_color >> 16) & 0xFFu);
    const uint8_t cg = static_cast<uint8_t>((rgb_color >> 8) & 0xFFu);
    const uint8_t cb = static_cast<uint8_t>(rgb_color & 0xFFu);
    const double a_scale = std::max(0.0, alpha) * std::max(0.0, strength);

    for (int32_t y = 0; y < rh; ++y) {
        int32_t dy = dy0 + y;
        if (dy < 0 || dy >= static_cast<int32_t>(dh)) continue;
        for (int32_t x = 0; x < rw; ++x) {
            int32_t dx = dx0 + x;
            if (dx < 0 || dx >= static_cast<int32_t>(dw)) continue;
            int32_t mx = x - ox;
            int32_t my = y - oy;
            uint8_t sa = 0;
            if (mx >= 0 && mx < rw && my >= 0 && my < rh) {
                sa = clamp_u8(static_cast<double>((blurred[static_cast<size_t>(my) * rw + mx] >> 24) & 0xFFu) * a_scale);
            }
            uint32_t out_px = (static_cast<uint32_t>(sa) << 24) |
                              (static_cast<uint32_t>(cr) << 16) |
                              (static_cast<uint32_t>(cg) << 8) |
                              static_cast<uint32_t>(cb);
            if (!hide_object) {
                uint32_t fg = orig[static_cast<size_t>(y) * rw + x];
                uint32_t fa = (fg >> 24) & 0xFFu;
                if (fa == 255u) {
                    out_px = fg;
                } else if (fa > 0u) {
                    double af = static_cast<double>(fa) / 255.0;
                    double ab = static_cast<double>(sa) / 255.0;
                    double ao = af + ab * (1.0 - af);
                    if (ao > 0.0) {
                        uint8_t rr = clamp_u8((((fg >> 16) & 0xFFu) * af + cr * ab * (1.0 - af)) / ao);
                        uint8_t gg = clamp_u8((((fg >> 8) & 0xFFu) * af + cg * ab * (1.0 - af)) / ao);
                        uint8_t bb = clamp_u8(((fg & 0xFFu) * af + cb * ab * (1.0 - af)) / ao);
                        out_px = (static_cast<uint32_t>(clamp_u8(ao * 255.0)) << 24) |
                                 (static_cast<uint32_t>(rr) << 16) |
                                 (static_cast<uint32_t>(gg) << 8) |
                                 static_cast<uint32_t>(bb);
                    }
                }
            }
            dst[static_cast<size_t>(dy) * dw + dx] = out_px;
        }
    }
}

} // namespace f3d_as3

#endif
