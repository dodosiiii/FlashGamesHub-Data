#ifndef FLASH3DS_AS3_ZLIB_HPP
#define FLASH3DS_AS3_ZLIB_HPP

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace f3d_as3 {

// Minimal self-contained RFC 1951 DEFLATE inflate + stored-block deflate
// + RFC 1950 zlib wrapper (Adler-32) for ByteArray.compress/uncompress/deflate/inflate.
// Zero external dependencies (works identically on MSVC and ARM11 / 3DS).

inline uint32_t adler32(const uint8_t *data, size_t len) {
    uint32_t a = 1u;
    uint32_t b = 0u;
    constexpr uint32_t kMod = 65521u;
    size_t i = 0;
    while (i < len) {
        size_t chunk = std::min<size_t>(len - i, 5552u);
        for (size_t j = 0; j < chunk; ++j) {
            a += data[i + j];
            b += a;
        }
        a %= kMod;
        b %= kMod;
        i += chunk;
    }
    return (b << 16) | a;
}

inline void deflate_stored(const uint8_t *in, size_t in_len, std::vector<uint8_t> &out) {
    out.clear();
    if (in_len == 0) {
        out.push_back(0x01u); // BFINAL=1, BTYPE=00 (stored)
        out.push_back(0x00u); out.push_back(0x00u);
        out.push_back(0xFFu); out.push_back(0xFFu);
        return;
    }
    size_t pos = 0;
    while (pos < in_len) {
        size_t n = std::min<size_t>(in_len - pos, 65535u);
        bool last = (pos + n == in_len);
        out.push_back(last ? 0x01u : 0x00u);
        uint16_t len16 = static_cast<uint16_t>(n);
        uint16_t nlen16 = static_cast<uint16_t>(~len16);
        out.push_back(static_cast<uint8_t>(len16 & 0xFFu));
        out.push_back(static_cast<uint8_t>((len16 >> 8) & 0xFFu));
        out.push_back(static_cast<uint8_t>(nlen16 & 0xFFu));
        out.push_back(static_cast<uint8_t>((nlen16 >> 8) & 0xFFu));
        out.insert(out.end(), in + pos, in + pos + n);
        pos += n;
    }
}

inline void zlib_compress(const uint8_t *in, size_t in_len, std::vector<uint8_t> &out) {
    std::vector<uint8_t> raw;
    deflate_stored(in, in_len, raw);
    out.clear();
    out.reserve(2 + raw.size() + 4);
    out.push_back(0x78u); // CM=8 (deflate), CINFO=7 (32K window)
    out.push_back(0x01u); // FCHECK makes (0x7801 % 31 == 0), fastest level
    out.insert(out.end(), raw.begin(), raw.end());
    uint32_t ad = adler32(in, in_len);
    out.push_back(static_cast<uint8_t>((ad >> 24) & 0xFFu));
    out.push_back(static_cast<uint8_t>((ad >> 16) & 0xFFu));
    out.push_back(static_cast<uint8_t>((ad >> 8) & 0xFFu));
    out.push_back(static_cast<uint8_t>(ad & 0xFFu));
}

struct InflateBitReader {
    const uint8_t *data = nullptr;
    size_t size = 0;
    size_t byte_pos = 0;
    uint32_t bit_buf = 0;
    int bit_count = 0;

    bool ensure(int n) {
        while (bit_count < n) {
            if (byte_pos >= size) return false;
            bit_buf |= static_cast<uint32_t>(data[byte_pos++]) << bit_count;
            bit_count += 8;
        }
        return true;
    }

    bool read_bits(int n, uint32_t &out) {
        if (n == 0) { out = 0; return true; }
        if (!ensure(n)) return false;
        out = bit_buf & ((1u << n) - 1u);
        bit_buf >>= n;
        bit_count -= n;
        return true;
    }

    void align_byte() {
        int drop = bit_count & 7;
        bit_buf >>= drop;
        bit_count -= drop;
    }

    bool read_aligned_u16(uint16_t &out) {
        align_byte();
        uint32_t lo = 0, hi = 0;
        if (bit_count >= 16) {
            lo = bit_buf & 0xFFu;
            hi = (bit_buf >> 8) & 0xFFu;
            bit_buf >>= 16;
            bit_count -= 16;
            out = static_cast<uint16_t>(lo | (hi << 8));
            return true;
        }
        if (byte_pos + 2 > size) return false;
        if (bit_count == 8) {
            lo = bit_buf & 0xFFu;
            hi = data[byte_pos++];
            bit_buf = 0;
            bit_count = 0;
            out = static_cast<uint16_t>(lo | (hi << 8));
            return true;
        }
        out = static_cast<uint16_t>(data[byte_pos] | (data[byte_pos + 1] << 8));
        byte_pos += 2;
        return true;
    }
};

struct InflateHuffman {
    static constexpr int kMaxBits = 15;
    int counts[kMaxBits + 1] = {};
    std::vector<int> symbols;

    bool build(const uint8_t *lengths, int num_syms) {
        std::memset(counts, 0, sizeof(counts));
        for (int i = 0; i < num_syms; ++i) {
            if (lengths[i] > kMaxBits) return false;
            counts[lengths[i]]++;
        }
        if (counts[0] == num_syms) {
            symbols.clear();
            return true;
        }
        int offs[kMaxBits + 1] = {};
        for (int len = 1; len < kMaxBits; ++len) {
            offs[len + 1] = offs[len] + counts[len];
        }
        symbols.assign(static_cast<size_t>(num_syms), 0);
        for (int sym = 0; sym < num_syms; ++sym) {
            if (lengths[sym] != 0) {
                symbols[static_cast<size_t>(offs[lengths[sym]]++)] = sym;
            }
        }
        return true;
    }

    bool decode(InflateBitReader &br, int &sym_out) const {
        int code = 0;
        int first = 0;
        int index = 0;
        for (int len = 1; len <= kMaxBits; ++len) {
            uint32_t bit = 0;
            if (!br.read_bits(1, bit)) return false;
            code |= static_cast<int>(bit);
            int count = counts[len];
            if (code - count < first) {
                size_t idx = static_cast<size_t>(index + (code - first));
                if (idx >= symbols.size()) return false;
                sym_out = symbols[idx];
                return true;
            }
            index += count;
            first += count;
            first <<= 1;
            code <<= 1;
        }
        return false;
    }
};

inline bool inflate_raw(const uint8_t *in, size_t in_len, std::vector<uint8_t> &out, size_t max_out) {
    static const uint16_t kLenBase[29] = {
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
        35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
    };
    static const uint8_t kLenExtra[29] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
        3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
    };
    static const uint16_t kDistBase[30] = {
        1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
        257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
    };
    static const uint8_t kDistExtra[30] = {
        0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
        7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
    };
    static const uint8_t kCodeOrder[19] = {
        16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
    };

    out.clear();
    InflateBitReader br{in, in_len, 0, 0, 0};
    uint32_t bfinal = 0;
    do {
        uint32_t btype = 0;
        if (!br.read_bits(1, bfinal) || !br.read_bits(2, btype)) return false;
        if (btype == 0) {
            uint16_t len = 0, nlen = 0;
            if (!br.read_aligned_u16(len) || !br.read_aligned_u16(nlen)) return false;
            if ((len ^ nlen) != 0xFFFFu) return false;
            if (out.size() + len > max_out) return false;
            if (br.byte_pos + len > br.size) return false;
            out.insert(out.end(), br.data + br.byte_pos, br.data + br.byte_pos + len);
            br.byte_pos += len;
        } else if (btype == 1 || btype == 2) {
            InflateHuffman litlen, dist;
            if (btype == 1) {
                uint8_t ll[288];
                for (int i = 0; i <= 143; ++i) ll[i] = 8;
                for (int i = 144; i <= 255; ++i) ll[i] = 9;
                for (int i = 256; i <= 279; ++i) ll[i] = 7;
                for (int i = 280; i <= 287; ++i) ll[i] = 8;
                uint8_t dl[32];
                std::memset(dl, 5, sizeof(dl));
                if (!litlen.build(ll, 288) || !dist.build(dl, 32)) return false;
            } else {
                uint32_t hlit = 0, hdist = 0, hclen = 0;
                if (!br.read_bits(5, hlit) || !br.read_bits(5, hdist) || !br.read_bits(4, hclen)) return false;
                hlit += 257; hdist += 1; hclen += 4;
                if (hlit > 286 || hdist > 30) return false;
                uint8_t cl[19] = {};
                for (uint32_t i = 0; i < hclen; ++i) {
                    uint32_t v = 0;
                    if (!br.read_bits(3, v)) return false;
                    cl[kCodeOrder[i]] = static_cast<uint8_t>(v);
                }
                InflateHuffman clh;
                if (!clh.build(cl, 19)) return false;
                std::vector<uint8_t> lengths(hlit + hdist, 0);
                uint32_t idx = 0;
                while (idx < hlit + hdist) {
                    int sym = 0;
                    if (!clh.decode(br, sym)) return false;
                    if (sym < 16) {
                        lengths[idx++] = static_cast<uint8_t>(sym);
                    } else {
                        uint8_t val = 0;
                        uint32_t rep = 0, extra = 0;
                        if (sym == 16) {
                            if (idx == 0 || !br.read_bits(2, extra)) return false;
                            val = lengths[idx - 1];
                            rep = 3 + extra;
                        } else if (sym == 17) {
                            if (!br.read_bits(3, extra)) return false;
                            rep = 3 + extra;
                        } else {
                            if (!br.read_bits(7, extra)) return false;
                            rep = 11 + extra;
                        }
                        if (idx + rep > hlit + hdist) return false;
                        for (uint32_t r = 0; r < rep; ++r) lengths[idx++] = val;
                    }
                }
                if (!litlen.build(lengths.data(), static_cast<int>(hlit)) ||
                    !dist.build(lengths.data() + hlit, static_cast<int>(hdist))) return false;
            }

            for (;;) {
                int sym = 0;
                if (!litlen.decode(br, sym)) return false;
                if (sym < 256) {
                    if (out.size() >= max_out) return false;
                    out.push_back(static_cast<uint8_t>(sym));
                } else if (sym == 256) {
                    break;
                } else {
                    int li = sym - 257;
                    if (li < 0 || li >= 29) return false;
                    uint32_t lextra = 0;
                    if (!br.read_bits(kLenExtra[li], lextra)) return false;
                    size_t copy_len = static_cast<size_t>(kLenBase[li] + lextra);
                    int dsym = 0;
                    if (!dist.decode(br, dsym)) return false;
                    if (dsym < 0 || dsym >= 30) return false;
                    uint32_t dextra = 0;
                    if (!br.read_bits(kDistExtra[dsym], dextra)) return false;
                    size_t distance = static_cast<size_t>(kDistBase[dsym] + dextra);
                    if (distance == 0 || distance > out.size()) return false;
                    if (out.size() + copy_len > max_out) return false;
                    for (size_t c = 0; c < copy_len; ++c) {
                        uint8_t b = out[out.size() - distance];
                        out.push_back(b);
                    }
                }
            }
        } else {
            return false;
        }
    } while (!bfinal);
    return true;
}

inline bool zlib_uncompress(const uint8_t *in, size_t in_len, std::vector<uint8_t> &out, size_t max_out) {
    if (in_len < 6) return false;
    uint8_t cmf = in[0];
    uint8_t flg = in[1];
    if ((cmf & 0x0Fu) != 8u) return false;
    if (((static_cast<uint32_t>(cmf) << 8) | flg) % 31u != 0u) return false;
    if ((flg & 0x20u) != 0u) return false; // preset dictionary unsupported
    if (!inflate_raw(in + 2, in_len - 6, out, max_out)) return false;
    uint32_t expected = (static_cast<uint32_t>(in[in_len - 4]) << 24) |
                        (static_cast<uint32_t>(in[in_len - 3]) << 16) |
                        (static_cast<uint32_t>(in[in_len - 2]) << 8) |
                        static_cast<uint32_t>(in[in_len - 1]);
    return adler32(out.data(), out.size()) == expected;
}

} // namespace f3d_as3

#endif
