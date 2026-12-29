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

// DisplacementMapFilter (inspired by flashporter/flash/filters.c).
// componentX/Y use BitmapDataChannel bitmasks: 1=R, 2=G, 4=B, 8=A.
// mode: 0=clamp, 1=wrap, 2=ignore, 3=color.
inline uint8_t dmf_channel_value(uint32_t px, uint32_t comp) {
    if (comp == 1u) return static_cast<uint8_t>((px >> 16) & 0xFFu);
    if (comp == 2u) return static_cast<uint8_t>((px >> 8) & 0xFFu);
    if (comp == 4u) return static_cast<uint8_t>(px & 0xFFu);
    if (comp == 8u) return static_cast<uint8_t>((px >> 24) & 0xFFu);
    return 128u;
}

inline void filter_displacement_map(std::vector<uint32_t> &dst, uint32_t dw, uint32_t dh,
                                    const std::vector<uint32_t> &src, uint32_t sw, uint32_t sh,
                                    int32_t sx0, int32_t sy0, int32_t rw, int32_t rh,
                                    int32_t dx0, int32_t dy0,
                                    const std::vector<uint32_t> &map, uint32_t mw, uint32_t mh,
                                    int32_t map_x, int32_t map_y,
                                    uint32_t comp_x, uint32_t comp_y,
                                    double scale_x, double scale_y,
                                    int mode, uint32_t color_rgb, double color_alpha) {
    if (sw == 0 || sh == 0 || dw == 0 || dh == 0 || rw <= 0 || rh <= 0) return;
    if (mw == 0 || mh == 0 || map.empty()) return;
    const uint32_t fill_px = (static_cast<uint32_t>(clamp_u8(color_alpha * 255.0)) << 24) |
                             (color_rgb & 0x00FFFFFFu);
    std::vector<uint32_t> region(static_cast<size_t>(rw) * static_cast<size_t>(rh), 0u);
    for (int32_t y = 0; y < rh; ++y) {
        for (int32_t x = 0; x < rw; ++x) {
            const int32_t mx = x - map_x;
            const int32_t my = y - map_y;
            uint32_t mpx = 0x80808080u;
            if (mx >= 0 && my >= 0 && static_cast<uint32_t>(mx) < mw && static_cast<uint32_t>(my) < mh) {
                mpx = map[static_cast<size_t>(my) * mw + static_cast<size_t>(mx)];
            }
            const double cx = static_cast<double>(dmf_channel_value(mpx, comp_x));
            const double cy = static_cast<double>(dmf_channel_value(mpx, comp_y));
            int32_t tx = sx0 + x + static_cast<int32_t>(((cx - 128.0) * scale_x) / 256.0);
            int32_t ty = sy0 + y + static_cast<int32_t>(((cy - 128.0) * scale_y) / 256.0);
            bool oob = (tx < 0 || ty < 0 || tx >= static_cast<int32_t>(sw) || ty >= static_cast<int32_t>(sh));
            if (oob) {
                if (mode == 0) { // clamp
                    tx = std::max<int32_t>(0, std::min<int32_t>(static_cast<int32_t>(sw) - 1, tx));
                    ty = std::max<int32_t>(0, std::min<int32_t>(static_cast<int32_t>(sh) - 1, ty));
                } else if (mode == 1) { // wrap
                    tx %= static_cast<int32_t>(sw);
                    if (tx < 0) tx += static_cast<int32_t>(sw);
                    ty %= static_cast<int32_t>(sh);
                    if (ty < 0) ty += static_cast<int32_t>(sh);
                } else if (mode == 2) { // ignore
                    int32_t ix = sx0 + x;
                    int32_t iy = sy0 + y;
                    if (ix >= 0 && iy >= 0 && ix < static_cast<int32_t>(sw) && iy < static_cast<int32_t>(sh)) {
                        region[static_cast<size_t>(y) * rw + x] = src[static_cast<size_t>(iy) * sw + ix];
                    }
                    continue;
                } else { // color
                    region[static_cast<size_t>(y) * rw + x] = fill_px;
                    continue;
                }
            }
            region[static_cast<size_t>(y) * rw + x] = src[static_cast<size_t>(ty) * sw + tx];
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

// ConvolutionFilter: matrixX * matrixY kernel with divisor, bias, preserveAlpha, clamp, color/alpha.
inline void filter_convolution(std::vector<uint32_t> &dst, uint32_t dw, uint32_t dh,
                               const std::vector<uint32_t> &src, uint32_t sw, uint32_t sh,
                               int32_t sx0, int32_t sy0, int32_t rw, int32_t rh,
                               int32_t dx0, int32_t dy0,
                               int32_t mat_x, int32_t mat_y, const std::vector<double> &mat,
                               double divisor, double bias, bool preserve_alpha, bool clamp_edges,
                               uint32_t color_rgb, double color_alpha) {
    if (sw == 0 || sh == 0 || dw == 0 || dh == 0 || rw <= 0 || rh <= 0) return;
    if (mat_x <= 0 || mat_y <= 0 || static_cast<int32_t>(mat.size()) < mat_x * mat_y) return;
    if (divisor == 0.0) {
        double sum = 0.0;
        for (int32_t i = 0; i < mat_x * mat_y; ++i) sum += mat[static_cast<size_t>(i)];
        divisor = (sum != 0.0) ? sum : 1.0;
    }
    const int32_t half_x = mat_x / 2;
    const int32_t half_y = mat_y / 2;
    const uint32_t edge_px = (static_cast<uint32_t>(clamp_u8(color_alpha * 255.0)) << 24) |
                             (color_rgb & 0x00FFFFFFu);
    std::vector<uint32_t> region(static_cast<size_t>(rw) * static_cast<size_t>(rh), 0u);
    for (int32_t y = 0; y < rh; ++y) {
        for (int32_t x = 0; x < rw; ++x) {
            double sa = 0.0, sr = 0.0, sg = 0.0, sb = 0.0;
            for (int32_t ky = 0; ky < mat_y; ++ky) {
                int32_t sy = sy0 + y + ky - half_y;
                for (int32_t kx = 0; kx < mat_x; ++kx) {
                    int32_t sx = sx0 + x + kx - half_x;
                    uint32_t px = edge_px;
                    if (sy >= 0 && sy < static_cast<int32_t>(sh) && sx >= 0 && sx < static_cast<int32_t>(sw)) {
                        px = src[static_cast<size_t>(sy) * sw + sx];
                    } else if (clamp_edges) {
                        int32_t cx = std::max<int32_t>(0, std::min<int32_t>(static_cast<int32_t>(sw) - 1, sx));
                        int32_t cy = std::max<int32_t>(0, std::min<int32_t>(static_cast<int32_t>(sh) - 1, sy));
                        px = src[static_cast<size_t>(cy) * sw + cx];
                    }
                    double w = mat[static_cast<size_t>(ky) * mat_x + kx];
                    sa += static_cast<double>((px >> 24) & 0xFFu) * w;
                    sr += static_cast<double>((px >> 16) & 0xFFu) * w;
                    sg += static_cast<double>((px >> 8) & 0xFFu) * w;
                    sb += static_cast<double>(px & 0xFFu) * w;
                }
            }
            uint8_t oa = 0;
            if (preserve_alpha) {
                int32_t ix = sx0 + x, iy = sy0 + y;
                if (ix >= 0 && iy >= 0 && ix < static_cast<int32_t>(sw) && iy < static_cast<int32_t>(sh)) {
                    oa = static_cast<uint8_t>((src[static_cast<size_t>(iy) * sw + ix] >> 24) & 0xFFu);
                }
            } else {
                oa = clamp_u8(sa / divisor + bias);
            }
            uint8_t or_ = clamp_u8(sr / divisor + bias);
            uint8_t og = clamp_u8(sg / divisor + bias);
            uint8_t ob = clamp_u8(sb / divisor + bias);
            region[static_cast<size_t>(y) * rw + x] =
                (static_cast<uint32_t>(oa) << 24) |
                (static_cast<uint32_t>(or_) << 16) |
                (static_cast<uint32_t>(og) << 8) |
                static_cast<uint32_t>(ob);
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

// Perlin noise (exact SVG 1.1 feTurbulence algorithm, matching flashporter/flash/filters.c).
inline void perlin_noise(std::vector<uint32_t> &dst, uint32_t w, uint32_t h, bool transparent,
                         double base_x, double base_y, uint32_t num_octaves, int32_t random_seed,
                         bool stitch, bool fractal_noise, uint32_t channel_options, bool gray_scale,
                         const std::vector<std::pair<double, double>> &offsets) {
    if (w == 0 || h == 0) return;
    static constexpr int32_t BSize = 0x100;
    static constexpr int32_t BM = 0xFF;
    static constexpr int32_t PerlinN = 0x1000;
    static constexpr int32_t RAND_m = 2147483647;
    static constexpr int32_t RAND_a = 16807;
    static constexpr int32_t RAND_q = 127773;
    static constexpr int32_t RAND_r = 2836;

    auto turb_random = [](int32_t seed) -> int32_t {
        int32_t res = RAND_a * (seed % RAND_q) - RAND_r * (seed / RAND_q);
        return res <= 0 ? res + RAND_m : res;
    };
    int32_t seed = random_seed;
    if (seed <= 0) seed = -(seed % (RAND_m - 1)) + 1;
    if (seed > RAND_m - 1) seed = RAND_m - 1;

    std::vector<int32_t> lat(BSize + BSize + 2, 0);
    std::vector<double> grad(4 * (BSize + BSize + 2) * 2, 0.0);
    auto g_at = [&](int k, int i, int j) -> double & {
        return grad[(static_cast<size_t>(k) * (BSize + BSize + 2) + static_cast<size_t>(i)) * 2 + j];
    };
    for (int k = 0; k < 4; ++k) {
        for (int i = 0; i < BSize; ++i) {
            lat[static_cast<size_t>(i)] = i;
            for (int j = 0; j < 2; ++j) {
                seed = turb_random(seed);
                g_at(k, i, j) = static_cast<double>((seed % (BSize + BSize)) - BSize) / BSize;
            }
            double s = std::sqrt(g_at(k, i, 0) * g_at(k, i, 0) + g_at(k, i, 1) * g_at(k, i, 1));
            if (s != 0.0) {
                g_at(k, i, 0) /= s;
                g_at(k, i, 1) /= s;
            }
        }
    }
    for (int i = BSize - 1; i > 0; --i) {
        seed = turb_random(seed);
        int j = seed % BSize;
        std::swap(lat[static_cast<size_t>(i)], lat[static_cast<size_t>(j)]);
    }
    for (int i = 0; i < BSize + 2; ++i) {
        lat[static_cast<size_t>(BSize + i)] = lat[static_cast<size_t>(i)];
        for (int k = 0; k < 4; ++k) {
            g_at(k, BSize + i, 0) = g_at(k, i, 0);
            g_at(k, BSize + i, 1) = g_at(k, i, 1);
        }
    }

    const uint32_t octaves = std::max<uint32_t>(1u, std::min<uint32_t>(num_octaves, 12u));
    double fx = (base_x != 0.0 && std::isfinite(base_x)) ? 1.0 / base_x : 0.0;
    double fy = (base_y != 0.0 && std::isfinite(base_y)) ? 1.0 / base_y : 0.0;
    int64_t wrap_x = PerlinN, span_x = 1;
    int64_t wrap_y = PerlinN, span_y = 1;
    if (stitch) {
        if (fx != 0.0) {
            double lo = std::floor(static_cast<double>(w) * fx) / static_cast<double>(w);
            double hi = std::ceil(static_cast<double>(w) * fx) / static_cast<double>(w);
            fx = (lo > 0.0 && fx / lo < hi / fx) ? lo : hi;
            span_x = std::max<int64_t>(1, static_cast<int64_t>(std::floor(static_cast<double>(w) * fx + 0.5)));
            wrap_x = PerlinN + span_x;
        }
        if (fy != 0.0) {
            double lo = std::floor(static_cast<double>(h) * fy) / static_cast<double>(h);
            double hi = std::ceil(static_cast<double>(h) * fy) / static_cast<double>(h);
            fy = (lo > 0.0 && fy / lo < hi / fy) ? lo : hi;
            span_y = std::max<int64_t>(1, static_cast<int64_t>(std::floor(static_cast<double>(h) * fy + 0.5)));
            wrap_y = PerlinN + span_y;
        }
    }

    struct TurbAxis {
        int b0, b1;
        double r0, r1, s;
    };
    auto make_axis = [&](double v, bool col, bool do_stitch, int64_t wrap, int64_t span) -> TurbAxis {
        TurbAxis a{};
        double t = v + PerlinN;
        if (!std::isfinite(t) || t > 4e18 || t < -4e18) t = 0.0;
        if (do_stitch && span > 0) {
            int64_t ti = static_cast<int64_t>(t);
            a.r0 = t - static_cast<double>(ti);
            int64_t b0 = ti, b1 = ti + 1;
            if (b0 >= wrap) b0 -= span;
            if (b1 >= wrap) b1 -= span;
            a.b0 = static_cast<int>(static_cast<uint64_t>(b0) & 0xFFu);
            a.b1 = static_cast<int>(static_cast<uint64_t>(b1) & 0xFFu);
        } else {
            t = std::fmod(t, static_cast<double>(BM + 1));
            if (t < 0.0) t += static_cast<double>(BM + 1);
            int ti = static_cast<int>(t);
            a.b0 = ti & BM;
            a.b1 = (a.b0 + 1) & BM;
            a.r0 = t - ti;
        }
        a.r1 = a.r0 - 1.0;
        a.s = a.r0 * a.r0 * (3.0 - 2.0 * a.r0);
        if (col) {
            a.b0 = lat[static_cast<size_t>(a.b0)];
            a.b1 = lat[static_cast<size_t>(a.b1)];
        }
        return a;
    };

    std::vector<TurbAxis> cols(static_cast<size_t>(w) * octaves);
    std::vector<TurbAxis> rows(static_cast<size_t>(h) * octaves);
    double ox_freq = fx, oy_freq = fy;
    int64_t sx_oct = span_x, sy_oct = span_y;
    for (uint32_t o = 0; o < octaves; ++o) {
        double off_x = (o < offsets.size()) ? offsets[o].first : 0.0;
        double off_y = (o < offsets.size()) ? offsets[o].second : 0.0;
        for (uint32_t x = 0; x < w; ++x) {
            cols[static_cast<size_t>(x) * octaves + o] =
                make_axis((static_cast<double>(x) + off_x) * ox_freq, true, stitch, PerlinN + sx_oct, sx_oct);
        }
        for (uint32_t y = 0; y < h; ++y) {
            rows[static_cast<size_t>(y) * octaves + o] =
                make_axis((static_cast<double>(y) + off_y) * oy_freq, false, stitch, PerlinN + sy_oct, sy_oct);
        }
        ox_freq *= 2.0;
        oy_freq *= 2.0;
        sx_oct *= 2;
        sy_oct *= 2;
    }

    auto s_lerp = [](double t, double a, double b) { return a + t * (b - a); };
    std::vector<double> sum(w, 0.0);
    std::vector<uint8_t> ch_out[4];
    for (int k = 0; k < 4; ++k) ch_out[k].assign(w, (k == 3) ? 255u : 0u);

    const bool do_r = (channel_options & 1u) != 0;
    const bool do_g = (channel_options & 2u) != 0;
    const bool do_b = (channel_options & 4u) != 0;
    const bool do_a = transparent && (channel_options & 8u) != 0;

    for (uint32_t y = 0; y < h; ++y) {
        const TurbAxis *ry = &rows[static_cast<size_t>(y) * octaves];
        for (int k = 0; k < 4; ++k) {
            bool active = false;
            if (gray_scale) active = (k == 0) || (k == 3 && do_a);
            else active = (k == 0 && do_r) || (k == 1 && do_g) || (k == 2 && do_b) || (k == 3 && do_a);
            if (!active) continue;
            std::fill(sum.begin(), sum.end(), 0.0);
            double part = 1.0;
            for (uint32_t o = 0; o < octaves; ++o, part *= 0.5) {
                const TurbAxis *cy = &ry[o];
                int prev_b0 = -1, prev_b1 = -1;
                double left = 0.0, left_at = 0.0, right = 0.0, right_at = 0.0;
                for (uint32_t x = 0; x < w; ++x) {
                    const TurbAxis *cx = &cols[static_cast<size_t>(x) * octaves + o];
                    if (cx->b0 != prev_b0 || cx->b1 != prev_b1) {
                        prev_b0 = cx->b0;
                        prev_b1 = cx->b1;
                        int i00 = lat[static_cast<size_t>(prev_b0 + cy->b0)];
                        int i01 = lat[static_cast<size_t>(prev_b0 + cy->b1)];
                        int i10 = lat[static_cast<size_t>(prev_b1 + cy->b0)];
                        int i11 = lat[static_cast<size_t>(prev_b1 + cy->b1)];
                        left = s_lerp(cy->s, g_at(k, i00, 0), g_at(k, i01, 0));
                        left_at = s_lerp(cy->s, cy->r0 * g_at(k, i00, 1), cy->r1 * g_at(k, i01, 1));
                        right = s_lerp(cy->s, g_at(k, i10, 0), g_at(k, i11, 0));
                        right_at = s_lerp(cy->s, cy->r0 * g_at(k, i10, 1), cy->r1 * g_at(k, i11, 1));
                    }
                    double u = cx->r0 * left + left_at;
                    double v = cx->r1 * right + right_at;
                    double n = s_lerp(cx->s, u, v);
                    sum[x] += (fractal_noise ? n : std::fabs(n)) * part;
                }
            }
            for (uint32_t x = 0; x < w; ++x) {
                double v = fractal_noise ? (sum[x] * 255.0 + 255.0) * 0.5 : sum[x] * 255.0;
                ch_out[k][x] = clamp_u8(v);
            }
        }
        for (uint32_t x = 0; x < w; ++x) {
            uint8_t r = gray_scale ? ch_out[0][x] : (do_r ? ch_out[0][x] : 0u);
            uint8_t g = gray_scale ? ch_out[0][x] : (do_g ? ch_out[1][x] : 0u);
            uint8_t b = gray_scale ? ch_out[0][x] : (do_b ? ch_out[2][x] : 0u);
            uint8_t a = do_a ? ch_out[3][x] : 255u;
            dst[static_cast<size_t>(y) * w + x] =
                (static_cast<uint32_t>(a) << 24) |
                (static_cast<uint32_t>(r) << 16) |
                (static_cast<uint32_t>(g) << 8) |
                static_cast<uint32_t>(b);
        }
    }
}

// BitmapData.noise: uniform random noise using Flash's LCG PRNG.
inline void bitmap_noise(std::vector<uint32_t> &dst, uint32_t w, uint32_t h, bool transparent,
                         int32_t random_seed, uint8_t low, uint8_t high,
                         uint32_t channel_options, bool gray_scale) {
    if (w == 0 || h == 0) return;
    uint32_t state = static_cast<uint32_t>(random_seed);
    if (state == 0u) state = 1u;
    const uint32_t span = (high > low) ? static_cast<uint32_t>(high - low + 1) : 1u;
    auto next_ch = [&]() -> uint8_t {
        state = state * 1664525u + 1013904223u;
        return static_cast<uint8_t>(low + ((state >> 16) % span));
    };
    const bool do_r = (channel_options & 1u) != 0;
    const bool do_g = (channel_options & 2u) != 0;
    const bool do_b = (channel_options & 4u) != 0;
    const bool do_a = transparent && (channel_options & 8u) != 0;
    for (size_t i = 0; i < static_cast<size_t>(w) * static_cast<size_t>(h); ++i) {
        uint8_t r = 0, g = 0, b = 0, a = do_a ? next_ch() : 255u;
        if (gray_scale) {
            uint8_t v = next_ch();
            r = g = b = v;
        } else {
            r = do_r ? next_ch() : 0u;
            g = do_g ? next_ch() : 0u;
            b = do_b ? next_ch() : 0u;
        }
        dst[i] = (static_cast<uint32_t>(a) << 24) |
                 (static_cast<uint32_t>(r) << 16) |
                 (static_cast<uint32_t>(g) << 8) |
                 static_cast<uint32_t>(b);
    }
}

// BevelFilter: highlight + shadow alpha-offset difference composited with source.
inline void filter_bevel(std::vector<uint32_t> &dst, uint32_t dw, uint32_t dh,
                         const std::vector<uint32_t> &src, uint32_t sw, uint32_t sh,
                         int32_t sx0, int32_t sy0, int32_t rw, int32_t rh,
                         int32_t dx0, int32_t dy0,
                         uint32_t highlight_rgb, double highlight_alpha,
                         uint32_t shadow_rgb, double shadow_alpha,
                         double blur_x, double blur_y, double strength, int32_t quality,
                         int32_t ox, int32_t oy, bool knockout) {
    if (sw == 0 || sh == 0 || dw == 0 || dh == 0 || rw <= 0 || rh <= 0) return;
    std::vector<uint32_t> orig(static_cast<size_t>(rw) * static_cast<size_t>(rh), 0u);
    for (int32_t y = 0; y < rh; ++y) {
        int32_t sy = sy0 + y;
        if (sy < 0 || sy >= static_cast<int32_t>(sh)) continue;
        for (int32_t x = 0; x < rw; ++x) {
            int32_t sx = sx0 + x;
            if (sx < 0 || sx >= static_cast<int32_t>(sw)) continue;
            orig[static_cast<size_t>(y) * rw + x] = src[static_cast<size_t>(sy) * sw + sx];
        }
    }
    std::vector<uint32_t> blurred(orig.size(), 0u);
    filter_blur(blurred, static_cast<uint32_t>(rw), static_cast<uint32_t>(rh),
                orig, static_cast<uint32_t>(rw), static_cast<uint32_t>(rh),
                0, 0, rw, rh, 0, 0, blur_x, blur_y, quality);
    auto alpha_at = [&](int32_t x, int32_t y) -> double {
        if (x < 0 || y < 0 || x >= rw || y >= rh) return 0.0;
        return static_cast<double>((blurred[static_cast<size_t>(y) * rw + x] >> 24) & 0xFFu) / 255.0;
    };
    const double str = std::max(0.0, strength);
    for (int32_t y = 0; y < rh; ++y) {
        int32_t dy = dy0 + y;
        if (dy < 0 || dy >= static_cast<int32_t>(dh)) continue;
        for (int32_t x = 0; x < rw; ++x) {
            int32_t dx = dx0 + x;
            if (dx < 0 || dx >= static_cast<int32_t>(dw)) continue;
            const double diff = (alpha_at(x + ox, y + oy) - alpha_at(x - ox, y - oy)) * str;
            uint32_t base = knockout ? 0u : orig[static_cast<size_t>(y) * rw + x];
            uint32_t effect = 0u;
            if (diff > 0.0) {
                uint8_t a = clamp_u8(std::min(1.0, diff) * std::max(0.0, highlight_alpha) * 255.0);
                effect = (static_cast<uint32_t>(a) << 24) | (highlight_rgb & 0x00FFFFFFu);
            } else if (diff < 0.0) {
                uint8_t a = clamp_u8(std::min(1.0, -diff) * std::max(0.0, shadow_alpha) * 255.0);
                effect = (static_cast<uint32_t>(a) << 24) | (shadow_rgb & 0x00FFFFFFu);
            }
            const uint32_t ea = (effect >> 24) & 0xFFu;
            if (ea == 0u) {
                dst[static_cast<size_t>(dy) * dw + dx] = base;
            } else if (ea == 255u || ((base >> 24) & 0xFFu) == 0u) {
                dst[static_cast<size_t>(dy) * dw + dx] = effect;
            } else {
                const double af = static_cast<double>(ea) / 255.0;
                const double ab = static_cast<double>((base >> 24) & 0xFFu) / 255.0;
                const double ao = af + ab * (1.0 - af);
                const uint8_t rr = clamp_u8((((effect >> 16) & 0xFFu) * af + ((base >> 16) & 0xFFu) * ab * (1.0 - af)) / ao);
                const uint8_t gg = clamp_u8((((effect >> 8) & 0xFFu) * af + ((base >> 8) & 0xFFu) * ab * (1.0 - af)) / ao);
                const uint8_t bb = clamp_u8(((effect & 0xFFu) * af + (base & 0xFFu) * ab * (1.0 - af)) / ao);
                dst[static_cast<size_t>(dy) * dw + dx] =
                    (static_cast<uint32_t>(clamp_u8(ao * 255.0)) << 24) |
                    (static_cast<uint32_t>(rr) << 16) |
                    (static_cast<uint32_t>(gg) << 8) |
                    static_cast<uint32_t>(bb);
            }
        }
    }
}

// GradientGlowFilter / GradientBevelFilter using a 256-entry ARGB lookup table.
inline void filter_gradient_effect(std::vector<uint32_t> &dst, uint32_t dw, uint32_t dh,
                                   const std::vector<uint32_t> &src, uint32_t sw, uint32_t sh,
                                   int32_t sx0, int32_t sy0, int32_t rw, int32_t rh,
                                   int32_t dx0, int32_t dy0,
                                   const uint32_t ramp256[256],
                                   double blur_x, double blur_y, double strength, int32_t quality,
                                   int32_t ox, int32_t oy, bool knockout) {
    if (sw == 0 || sh == 0 || dw == 0 || dh == 0 || rw <= 0 || rh <= 0 || !ramp256) return;
    std::vector<uint32_t> orig(static_cast<size_t>(rw) * static_cast<size_t>(rh), 0u);
    for (int32_t y = 0; y < rh; ++y) {
        int32_t sy = sy0 + y;
        if (sy < 0 || sy >= static_cast<int32_t>(sh)) continue;
        for (int32_t x = 0; x < rw; ++x) {
            int32_t sx = sx0 + x;
            if (sx < 0 || sx >= static_cast<int32_t>(sw)) continue;
            orig[static_cast<size_t>(y) * rw + x] = src[static_cast<size_t>(sy) * sw + sx];
        }
    }
    std::vector<uint32_t> blurred(orig.size(), 0u);
    filter_blur(blurred, static_cast<uint32_t>(rw), static_cast<uint32_t>(rh),
                orig, static_cast<uint32_t>(rw), static_cast<uint32_t>(rh),
                0, 0, rw, rh, 0, 0, blur_x, blur_y, quality);
    const double str = std::max(0.0, strength);
    for (int32_t y = 0; y < rh; ++y) {
        int32_t dy = dy0 + y;
        if (dy < 0 || dy >= static_cast<int32_t>(dh)) continue;
        for (int32_t x = 0; x < rw; ++x) {
            int32_t dx = dx0 + x;
            if (dx < 0 || dx >= static_cast<int32_t>(dw)) continue;
            const int32_t mx = x - ox;
            const int32_t my = y - oy;
            uint8_t idx = 0;
            if (mx >= 0 && my >= 0 && mx < rw && my < rh) {
                idx = clamp_u8(static_cast<double>((blurred[static_cast<size_t>(my) * rw + mx] >> 24) & 0xFFu) * str);
            }
            const uint32_t gpx = ramp256[idx];
            if (knockout) {
                dst[static_cast<size_t>(dy) * dw + dx] = gpx;
                continue;
            }
            const uint32_t fg = orig[static_cast<size_t>(y) * rw + x];
            const uint32_t fa = (fg >> 24) & 0xFFu;
            if (fa == 255u) {
                dst[static_cast<size_t>(dy) * dw + dx] = fg;
            } else if (fa == 0u) {
                dst[static_cast<size_t>(dy) * dw + dx] = gpx;
            } else {
                const double af = static_cast<double>(fa) / 255.0;
                const double ab = static_cast<double>((gpx >> 24) & 0xFFu) / 255.0;
                const double ao = af + ab * (1.0 - af);
                const uint8_t rr = clamp_u8((((fg >> 16) & 0xFFu) * af + ((gpx >> 16) & 0xFFu) * ab * (1.0 - af)) / ao);
                const uint8_t gg = clamp_u8((((fg >> 8) & 0xFFu) * af + ((gpx >> 8) & 0xFFu) * ab * (1.0 - af)) / ao);
                const uint8_t bb = clamp_u8(((fg & 0xFFu) * af + (gpx & 0xFFu) * ab * (1.0 - af)) / ao);
                dst[static_cast<size_t>(dy) * dw + dx] =
                    (static_cast<uint32_t>(clamp_u8(ao * 255.0)) << 24) |
                    (static_cast<uint32_t>(rr) << 16) |
                    (static_cast<uint32_t>(gg) << 8) |
                    static_cast<uint32_t>(bb);
            }
        }
    }
}

} // namespace f3d_as3

#endif
