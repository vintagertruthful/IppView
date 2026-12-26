#pragma once

#include "reading_width.h"

#include <algorithm>
#include <cmath>

namespace ippview {

struct Point {
    float x{};
    float y{};
};

struct Rect {
    float left{};
    float top{};
    float right{};
    float bottom{};

    float width() const { return right - left; }
    float height() const { return bottom - top; }
    bool contains(Point point) const { return point.x >= left && point.x < right && point.y >= top && point.y < bottom; }
    bool operator==(const Rect&) const = default;
};

inline Rect pixelBounds(Rect r) {
    return {std::round(r.left), std::round(r.top), std::round(r.right), std::round(r.bottom)};
}

inline Point edgeButtonCenter(Point canvas, float dpi, unsigned side) {
    const float inset = 32 * dpi;
    return {side == 0 ? inset : canvas.x - inset, canvas.y / 2};
}

inline constexpr float edgeButtonRadius = 21;

struct Overview {
    Rect panel;
    Rect handle;
    Rect thumbnail;
    Rect visible;
    bool operator==(const Overview&) const = default;
};

inline Rect orientRect(Rect r, Point image, int turns) {
    switch (turns & 3) {
    case 1: return {image.y - r.bottom, r.left, image.y - r.top, r.right};
    case 2: return {image.x - r.right, image.y - r.bottom, image.x - r.left, image.y - r.top};
    case 3: return {r.top, image.x - r.right, r.bottom, image.x - r.left};
    default: return r;
    }
}

inline Overview makeOverview(Rect panel, Rect picture, Point canvas, float padding, float header) {
    const Rect handle{panel.left, panel.top, panel.right, panel.top + header};
    const float scale = std::min((panel.width() - 2 * padding) / picture.width(),
                                 (panel.height() - header - 2 * padding) / picture.height());
    const float width = picture.width() * scale;
    const float height = picture.height() * scale;
    const float x = panel.left + (panel.width() - width) / 2;
    const float y = panel.top + header + (panel.height() - header - height) / 2;
    const Rect thumbnail{x, y, x + width, y + height};
    const Rect visible{
        x + std::clamp(-picture.left, 0.0f, picture.width()) * scale,
        y + std::clamp(-picture.top, 0.0f, picture.height()) * scale,
        x + std::clamp(canvas.x - picture.left, 0.0f, picture.width()) * scale,
        y + std::clamp(canvas.y - picture.top, 0.0f, picture.height()) * scale,
    };
    return {panel, handle, thumbnail, visible};
}

inline Point overviewTarget(const Overview& overview, Point point) {
    const auto& thumb = overview.thumbnail;
    return {std::clamp((point.x - thumb.left) / thumb.width(), 0.0f, 1.0f),
            std::clamp((point.y - thumb.top) / thumb.height(), 0.0f, 1.0f)};
}

enum class ZoomMode { Fit, Actual, Width, Cover, Manual, Reading };

struct ReadingScrollbar {
    Rect track, thumb;
    bool active{};
};

struct View {
    static constexpr float minManualScale = 0.01f;
    static constexpr float maxManualScale = 64.0f;

    ZoomMode mode = ZoomMode::Fit;
    float manualScale = 1;
    // Keep drag deltas independent of the float rectangle sent to the renderer.
    struct Pan { double x{}, y{}; };
    Pan pan{};
    int turns{};
    bool freePan{};
    bool flipX{}, flipY{};
    float readingScale{};
    ReadingWidth readingWidth{};
    unsigned readingValue{};
    float readingDpi{1};
    double readingTop{};
    bool readingAtEnd{};

    Point orientedSize(Point image) const {
        return turns % 2 ? Point{image.y, image.x} : image;
    }

    Rect mirror(Rect rect, Point size) const {
        if (flipX) {
            const float left = size.x - rect.right;
            rect.right = size.x - rect.left;
            rect.left = left;
        }
        if (flipY) {
            const float top = size.y - rect.bottom;
            rect.bottom = size.y - rect.top;
            rect.top = top;
        }
        return rect;
    }

    static float readingCanvasWidth(Point canvas, ReadingWidth width, float dpi, float native, unsigned value) {
        switch (width) {
        case ReadingWidth::Comfortable: return std::min({native, canvas.x, 720 * dpi, canvas.y * 1.12f});
        case ReadingWidth::Wide: return std::min({native, canvas.x, 960 * dpi, canvas.y * 1.45f});
        case ReadingWidth::Fit: return std::min(native, canvas.x);
        case ReadingWidth::Actual: return native;
        case ReadingWidth::Percent: return native * value / 100.0f;
        case ReadingWidth::Pixels: return static_cast<float>(value);
        case ReadingWidth::WindowPercent: return std::max(1.0f, std::round(canvas.x * value / 100.0f));
        }
        return canvas.x;
    }

    float scale(Point canvas, Point image) const {
        const Point size = orientedSize(image);
        if (size.x <= 0 || size.y <= 0 || canvas.x <= 0 || canvas.y <= 0) return 1;
        switch (mode) {
        case ZoomMode::Actual: return 1;
        case ZoomMode::Width: return canvas.x / size.x;
        case ZoomMode::Cover: return std::max(canvas.x / size.x, canvas.y / size.y);
        case ZoomMode::Manual: return manualScale;
        case ZoomMode::Reading: return readingScale > 0 ? readingScale :
            readingCanvasWidth(canvas, readingWidth, readingDpi, size.x, readingValue) / size.x;
        case ZoomMode::Fit: return std::min({canvas.x / size.x, canvas.y / size.y, 1.0f});
        }
        return 1;
    }

    double readingLimit(Point canvas, Point image) const {
        return std::max(0.0, static_cast<double>(orientedSize(image).y) * scale(canvas, image) - canvas.y);
    }

    double readingOffset(Point canvas, Point image) const {
        const double limit = readingLimit(canvas, image);
        return readingAtEnd ? limit : std::clamp(readingTop * scale(canvas, image), 0.0, limit);
    }

    void scrollReading(Point canvas, Point image, double offset) {
        const double limit = readingLimit(canvas, image);
        if (limit <= 0) return;
        offset = std::clamp(offset, 0.0, limit);
        readingTop = offset / scale(canvas, image);
        readingAtEnd = offset == limit;
    }

    Pan limitedPan(Point canvas, Point extent) const {
        const auto limit = [this](double offset, float window, float picture) {
            // Free pan keeps a small piece visible so the image can be dragged back.
            const double range = freePan && mode != ZoomMode::Reading ?
                (window + picture) / 2 - std::min({window, picture, 32.0f}) :
                std::max(0.0f, (picture - window) / 2);
            return std::clamp(offset, -range, range);
        };
        return {limit(pan.x, canvas.x, extent.x),
                mode == ZoomMode::Reading ? 0 : limit(pan.y, canvas.y, extent.y)};
    }

    Rect bounds(Point canvas, Point image) const {
        const float s = scale(canvas, image);
        const Point size = orientedSize(image);
        const Point extent{size.x * s, size.y * s};
        const auto offset = limitedPan(canvas, extent);
        float left = (canvas.x - extent.x) / 2 + static_cast<float>(offset.x);
        float top = mode == ZoomMode::Reading ? -static_cast<float>(readingOffset(canvas, image)) :
            (canvas.y - extent.y) / 2 + static_cast<float>(offset.y);
        if (s == 1) {
            left = std::round(left);
            top = std::round(top);
        }
        return {left, top, left + extent.x, top + extent.y};
    }

    bool clipped(Point canvas, Point image) const {
        if (canvas.x <= 0 || canvas.y <= 0) return false;
        const auto rect = bounds(canvas, image);
        constexpr float tolerance = 0.5f;
        return rect.left < -tolerance || rect.top < -tolerance ||
               rect.right > canvas.x + tolerance || rect.bottom > canvas.y + tolerance;
    }

    void clamp(Point canvas, Point image) {
        const float s = scale(canvas, image);
        const Point size = orientedSize(image);
        pan = limitedPan(canvas, {size.x * s, size.y * s});
    }

    void zoom(Point canvas, Point image, Point anchor, float factor) {
        clamp(canvas, image);
        const float old = scale(canvas, image);
        // An exceptionally long image can fit below the usual manual minimum.
        const float next = std::clamp(old * factor, std::min(minManualScale, old), std::max(maxManualScale, old));
        const float gain = next / old;
        if (mode == ZoomMode::Reading) {
            const double offset = readingOffset(canvas, image);
            readingScale = next;
            pan.x = anchor.x - canvas.x / 2 - (anchor.x - canvas.x / 2 - pan.x) * gain;
            readingTop = 0;
            readingAtEnd = false;
            scrollReading(canvas, image, (offset + anchor.y) * gain - anchor.y);
            clamp(canvas, image);
            return;
        }
        pan = {anchor.x - canvas.x / 2 - (anchor.x - canvas.x / 2 - pan.x) * gain,
               anchor.y - canvas.y / 2 - (anchor.y - canvas.y / 2 - pan.y) * gain};
        mode = ZoomMode::Manual;
        manualScale = next;
        clamp(canvas, image);
    }

    void setMode(ZoomMode next, Point canvas, Point image) {
        mode = next;
        pan = {};
        readingScale = 0;
        readingTop = 0;
        readingAtEnd = false;
        if (mode == ZoomMode::Width) {
            pan.y = std::max(0.0f, (orientedSize(image).y * scale(canvas, image) - canvas.y) / 2);
        }
    }

    void rotate(Point canvas, Point image, int direction) {
        const bool reading = mode == ZoomMode::Reading;
        const double limit = reading ? readingLimit(canvas, image) : 0;
        const double progress = limit > 0 ? readingOffset(canvas, image) / limit : 0;
        clamp(canvas, image);
        turns = (turns + direction + 4) % 4;
        std::swap(flipX, flipY);
        if (reading) {
            pan = {};
            readingTop = 0;
            readingAtEnd = false;
            scrollReading(canvas, image, progress * readingLimit(canvas, image));
            return;
        }
        pan = direction > 0 ? Pan{-pan.y, pan.x} : Pan{pan.y, -pan.x};
        clamp(canvas, image);
    }
};

} // namespace ippview
