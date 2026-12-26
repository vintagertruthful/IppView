#pragma once

#include <windows.h>
#include <climits>
#include <cstdint>
#include <utility>

namespace ippview {

// Own the memory DC and the top-down BGRA bitmap as a pair. Callers may draw
// through dc or pixels, but must leave our bitmap selected when they return.
class DibSurface {
public:
    HDC dc{};
    BYTE* pixels{};
    int width{}, height{};

    DibSurface() = default;
    DibSurface(const DibSurface&) = delete;
    DibSurface& operator=(const DibSurface&) = delete;
    ~DibSurface() { clear(); }

    SIZE size() const { return {width, height}; }
    std::uint32_t* row(int y) const {
        return reinterpret_cast<std::uint32_t*>(pixels) + static_cast<size_t>(y) * width;
    }

    void clear() {
        if (original_) SelectObject(dc, original_);
        if (bitmap_) DeleteObject(bitmap_);
        if (dc) DeleteDC(dc);
        original_ = nullptr;
        bitmap_ = nullptr;
        dc = nullptr;
        pixels = nullptr;
        width = height = 0;
    }

    void swap(DibSurface& other) {
        std::swap(dc, other.dc);
        std::swap(pixels, other.pixels);
        std::swap(width, other.width);
        std::swap(height, other.height);
        std::swap(bitmap_, other.bitmap_);
        std::swap(original_, other.original_);
    }

    bool resize(SIZE extent, HDC screen = nullptr) {
        if (!valid(extent)) return false;
        if (width == extent.cx && height == extent.cy) return true;
        DibSurface next;
        next.dc = CreateCompatibleDC(screen);
        if (!next.dc || !next.replaceBitmap(extent, screen ? screen : next.dc)) return false;
        swap(next);
        return true;
    }

protected:
    bool resizeKeepingDC(SIZE extent) {
        if (!dc) return resize(extent);
        if (!valid(extent)) return false;
        if (width == extent.cx && height == extent.cy) return true;
        return replaceBitmap(extent, dc);
    }

private:
    HBITMAP bitmap_{};
    HGDIOBJ original_{}; // Borrowed from the DC, including across bitmap changes.

    static bool valid(SIZE size) {
        return size.cx > 0 && size.cy > 0 && size.cx <= LONG_MAX / 4 &&
               static_cast<std::uint64_t>(size.cx) * size.cy <= MAXDWORD / 4;
    }

    bool replaceBitmap(SIZE extent, HDC compatible) {
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = extent.cx;
        info.bmiHeader.biHeight = -extent.cy;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        void* bits{};
        const auto next = CreateDIBSection(compatible, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!next) return false;
        const auto previous = bits ? SelectObject(dc, next) : nullptr;
        if (!previous || previous == HGDI_ERROR) {
            DeleteObject(next);
            return false;
        }

        // Only a successful selection detaches the old bitmap and commits the new stride.
        if (bitmap_) DeleteObject(bitmap_);
        else original_ = previous;
        bitmap_ = next;
        pixels = static_cast<BYTE*>(bits);
        width = extent.cx;
        height = extent.cy;
        return true;
    }
};

} // namespace ippview
