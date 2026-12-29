#ifndef FLASH3DS_AS3_BITMAP_PAGES_HPP
#define FLASH3DS_AS3_BITMAP_PAGES_HPP

#include <algorithm>
#include <cstdint>
#include <vector>

namespace f3d_as3 {

// Paged 256x256 bitmap storage inspired by flashporter/flash/bitmap_sheet.h
// and flashporter/flash/bitmap_store.h. Keeps large bitmaps out of single
// contiguous heap blocks so Old 3DS (64 MB) avoids fragmentation/OOM.

class PagedBitmap {
public:
    static constexpr uint32_t kPageSize = 256u;

    PagedBitmap() = default;
    PagedBitmap(uint32_t w, uint32_t h, uint32_t fill = 0u) { reset(w, h, fill); }

    void reset(uint32_t w, uint32_t h, uint32_t fill = 0u) {
        width_ = w;
        height_ = h;
        cols_ = (w + kPageSize - 1u) / kPageSize;
        rows_ = (h + kPageSize - 1u) / kPageSize;
        pages_.assign(static_cast<size_t>(cols_) * static_cast<size_t>(rows_), Page{});
        fill_ = fill;
    }

    uint32_t width() const { return width_; }
    uint32_t height() const { return height_; }
    uint32_t page_cols() const { return cols_; }
    uint32_t page_rows() const { return rows_; }

    size_t allocated_pages() const {
        size_t count = 0;
        for (const auto &p : pages_) {
            if (!p.pixels.empty()) ++count;
        }
        return count;
    }

    uint32_t get_pixel(uint32_t x, uint32_t y) const {
        if (x >= width_ || y >= height_) return 0u;
        const size_t pidx = static_cast<size_t>(y / kPageSize) * cols_ + (x / kPageSize);
        const auto &page = pages_[pidx];
        if (page.pixels.empty()) return fill_;
        return page.pixels[static_cast<size_t>(y % kPageSize) * kPageSize + (x % kPageSize)];
    }

    void set_pixel(uint32_t x, uint32_t y, uint32_t argb) {
        if (x >= width_ || y >= height_) return;
        const size_t pidx = static_cast<size_t>(y / kPageSize) * cols_ + (x / kPageSize);
        auto &page = pages_[pidx];
        if (page.pixels.empty()) {
            if (argb == fill_) return;
            page.pixels.assign(static_cast<size_t>(kPageSize) * static_cast<size_t>(kPageSize), fill_);
        }
        page.pixels[static_cast<size_t>(y % kPageSize) * kPageSize + (x % kPageSize)] = argb;
        page.dirty = true;
    }

    bool is_page_dirty(uint32_t cx, uint32_t ry) const {
        if (cx >= cols_ || ry >= rows_) return false;
        return pages_[static_cast<size_t>(ry) * cols_ + cx].dirty;
    }

    void clear_dirty() {
        for (auto &p : pages_) p.dirty = false;
    }

private:
    struct Page {
        std::vector<uint32_t> pixels;
        bool dirty = false;
    };

    uint32_t width_ = 0;
    uint32_t height_ = 0;
    uint32_t cols_ = 0;
    uint32_t rows_ = 0;
    uint32_t fill_ = 0;
    std::vector<Page> pages_;
};

} // namespace f3d_as3

#endif
