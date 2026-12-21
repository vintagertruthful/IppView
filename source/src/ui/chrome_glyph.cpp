#include "chrome_glyph.h"
#include "chrome_theme.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <map>
#include <tuple>
#include <vector>

namespace ippview {
namespace {

struct Point { float x, y; };
struct Stroke { Point a, b; };

float distanceSquared(Point p, Stroke stroke) {
    const float dx = stroke.b.x - stroke.a.x, dy = stroke.b.y - stroke.a.y;
    const float px = p.x - stroke.a.x, py = p.y - stroke.a.y;
    const float length = dx * dx + dy * dy;
    const float along = length > 0 ? std::clamp((px * dx + py * dy) / length, 0.0f, 1.0f) : 0;
    const float x = px - along * dx, y = py - along * dy;
    return x * x + y * y;
}

void drawPixels(HDC dc, RECT area, const std::uint32_t* pixels) {
    const int width = area.right - area.left, height = area.bottom - area.top;
    BITMAPINFO bitmap{};
    bitmap.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bitmap.bmiHeader.biWidth = width;
    bitmap.bmiHeader.biHeight = -height;
    bitmap.bmiHeader.biPlanes = 1;
    bitmap.bmiHeader.biBitCount = 32;
    bitmap.bmiHeader.biCompression = BI_RGB;
    SetDIBitsToDevice(dc, area.left, area.top, width, height, 0, 0, 0, height, pixels, &bitmap, DIB_RGB_COLORS);
}

void drawAntialiased(HDC dc, RECT area, const auto& colorAt) {
    const int width = area.right - area.left, height = area.bottom - area.top;
    std::vector<std::uint32_t> pixels(static_cast<size_t>(width) * height);
    constexpr int samples = 4, count = samples * samples;
    const auto average = [](unsigned sum) { return (sum + count / 2) / count; };
    for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x) {
        unsigned r{}, g{}, b{};
        for (int sy = 0; sy < samples; ++sy) for (int sx = 0; sx < samples; ++sx) {
            const auto color = colorAt(Point{x + (sx + 0.5f) / samples, y + (sy + 0.5f) / samples});
            r += GetRValue(color); g += GetGValue(color); b += GetBValue(color);
        }
        pixels[y * width + x] = (average(r) << 16) | (average(g) << 8) | average(b);
    }
    drawPixels(dc, area, pixels.data());
}

// All coordinates are in the toolbar SVG viewBox (0 0 20 20). A 19 DIP
// viewport scales the 1.3 unit stroke along with the path, including small slots.
class GlyphMask {
    static constexpr int samples = 8;
    int side;
    float scale;
    Point cursor{};
    std::vector<std::uint64_t> coverage;

    int bound(float v) const {
        return std::clamp(static_cast<int>(std::floor((v - 10) * scale + side * 0.5f)), 0, side);
    }

    // The only circular arcs in the artwork are semicircles or large arcs.
    GlyphMask& arc(float r, float sign, Point end) {
        const float dx = (end.x - cursor.x) * 0.5f, dy = (end.y - cursor.y) * 0.5f;
        const float chord2 = dx * dx + dy * dy;
        if (!chord2) return *this;
        const float offset = sign * std::sqrt(std::max(0.0f, r * r / chord2 - 1.0f));
        const Point center{cursor.x + dx + dy * offset, cursor.y + dy - dx * offset};
        const float start = std::atan2(cursor.y - center.y, cursor.x - center.x);
        constexpr float turn = 2 * std::numbers::pi_v<float>;
        const float sweep = sign * (turn - 2 * std::asin(std::min(1.0f, std::sqrt(chord2) / r)));
        const int steps = std::max(4, static_cast<int>(std::ceil(std::abs(sweep) * std::sqrt(r * scale * 4))));
        for (int i = 1; i < steps; ++i) {
            const float angle = start + sweep * i / steps;
            to(center.x + r * std::cos(angle), center.y + r * std::sin(angle));
        }
        return to(end.x, end.y);
    }

public:
    GlyphMask(int size, float unit) : side(size), scale(unit), coverage(size * size) {}

    GlyphMask& move(float x, float y) {
        cursor = {x, y};
        return *this;
    }

    GlyphMask& to(float x, float y) {
        // Edge rasterizes fine horizontal strokes as one pixel at 100% and
        // uses lighter diagonal hairlines for subpixel-width chevrons.
        const float radius = scale * 1.3f < 1 ? 0.5f :
                             cursor.y == y && scale < 1 ? 0.5f / scale : 0.65f;
        const Stroke line{cursor, {x, y}};
        const int left = bound(std::min(cursor.x, x) - radius);
        const int top = bound(std::min(cursor.y, y) - radius);
        const int right = std::min(side, bound(std::max(cursor.x, x) + radius) + 1);
        const int bottom = std::min(side, bound(std::max(cursor.y, y) + radius) + 1);
        // Round caps and joins share coverage. Blend once even at a path crossing.
        for (int j = top; j < bottom; ++j) for (int i = left; i < right; ++i) {
            auto& bits = coverage[j * side + i];
            for (int sy = 0; sy < samples; ++sy) for (int sx = 0; sx < samples; ++sx) {
                const Point p{10 + (i + (sx + 0.5f) / samples - side * 0.5f) / scale,
                              10 + (j + (sy + 0.5f) / samples - side * 0.5f) / scale};
                if (distanceSquared(p, line) <= radius * radius)
                    bits |= std::uint64_t{1} << (sy * samples + sx);
            }
        }
        return move(x, y);
    }

    GlyphMask& quad(float cx, float cy, float x, float y) {
        const Point a = cursor;
        const int steps = std::max(4, static_cast<int>(std::ceil(8 * std::sqrt(scale))));
        for (int i = 1; i <= steps; ++i) {
            const float t = static_cast<float>(i) / steps, u = 1 - t;
            to(u*u*a.x + 2*u*t*cx + t*t*x, u*u*a.y + 2*u*t*cy + t*t*y);
        }
        return *this;
    }

    GlyphMask& clockwise(float r, float x, float y) { return arc(r, 1, {x, y}); }
    GlyphMask& counterclockwise(float r, float x, float y) { return arc(r, -1, {x, y}); }

    void resolve(std::vector<std::uint8_t>& mask) const {
        constexpr int count = samples * samples;
        mask.resize(coverage.size());
        for (size_t i = 0; i < mask.size(); ++i)
            mask[i] = static_cast<std::uint8_t>((std::popcount(coverage[i]) * 255 + count / 2) / count);
    }
};

void traceGlyph(GlyphMask& p, Glyph glyph) {
    switch (glyph) {
    case Glyph::Previous:
        p.move(12.2f, 5).to(7.2f, 10).to(12.2f, 15);
        break;
    case Glyph::Next:
        p.move(7.8f, 5).to(12.8f, 10).to(7.8f, 15);
        break;
    case Glyph::Minus:
        p.move(4.6f, 10).to(15.4f, 10);
        break;
    case Glyph::Plus:
        p.move(4.6f, 10).to(15.4f, 10);
        p.move(10, 4.6f).to(10, 15.4f);
        break;
    case Glyph::Fit:
        p.move(3, 7).to(3, 5).quad(3, 3, 5, 3).to(7, 3);
        p.move(13, 3).to(15, 3).quad(17, 3, 17, 5).to(17, 7);
        p.move(17, 13).to(17, 15).quad(17, 17, 15, 17).to(13, 17);
        p.move(7, 17).to(5, 17).quad(3, 17, 3, 15).to(3, 13);
        break;
    case Glyph::RotateLeft:
        p.move(3.4f, 3.2f).to(3.4f, 8).to(8.2f, 8);
        p.move(3.6f, 7.9f).clockwise(7, 3.7f, 13);
        break;
    case Glyph::RotateRight:
        p.move(16.6f, 3.2f).to(16.6f, 8).to(11.8f, 8);
        p.move(16.4f, 7.9f).counterclockwise(7, 16.3f, 13);
        break;
    case Glyph::Settings:
        p.move(8, 3.6f).to(8.6f, 2).to(11.4f, 2).to(12, 3.6f).to(14.1f, 4.8f).to(15.9f, 4.5f).to(17.4f, 7);
        p.to(16.2f, 8.6f).to(16.2f, 11.4f).to(17.4f, 13).to(15.9f, 15.5f).to(14.1f, 15.2f).to(12, 16.4f);
        p.to(11.4f, 18).to(8.6f, 18).to(8, 16.4f).to(5.9f, 15.2f).to(4.1f, 15.5f).to(2.6f, 13).to(3.8f, 11.4f);
        p.to(3.8f, 8.6f).to(2.6f, 7).to(4.1f, 4.5f).to(5.9f, 4.8f).to(8, 3.6f);
        p.move(13, 10).clockwise(3, 7, 10).clockwise(3, 13, 10);
        break;
    case Glyph::Close:
        p.move(5, 5).to(15, 15);
        p.move(15, 5).to(5, 15);
        break;
    case Glyph::StepBack:
        p.move(4.2f, 4.8f).to(4.2f, 15.2f);
        p.move(14.8f, 4.8f).to(8, 10).to(14.8f, 15.2f);
        break;
    case Glyph::StepNext:
        p.move(15.8f, 4.8f).to(15.8f, 15.2f);
        p.move(5.2f, 4.8f).to(12, 10).to(5.2f, 15.2f);
        break;
    case Glyph::Pause:
        p.move(6.8f, 4).to(6.8f, 16);
        p.move(13.2f, 4).to(13.2f, 16);
        break;
    case Glyph::SaveFrame:
        p.move(10, 2.8f).to(10, 12.3f);
        p.move(5.8f, 8.2f).to(10, 12.4f).to(14.2f, 8.2f);
        p.move(3.3f, 13.3f).to(3.3f, 15).quad(3.3f, 17, 5.3f, 17).to(14.7f, 17).quad(16.7f, 17, 16.7f, 15);
        p.to(16.7f, 13.3f);
        break;
    case Glyph::OpenFile:
        p.move(2, 14).to(2, 5).quad(2, 3.5f, 3.5f, 3.5f).to(7, 3.5f).to(9, 5.6f).to(15, 5.6f);
        p.quad(16.5f, 5.6f, 16.5f, 7).to(16.5f, 8);
        p.move(2, 14.5f).to(4.6f, 9).quad(4.9f, 8.4f, 5.8f, 8.4f).to(17.4f, 8.4f).quad(18.5f, 8.4f, 18, 9.6f);
        p.to(15.6f, 15.3f).quad(15.3f, 16, 14.5f, 16).to(3.2f, 16).quad(1.5f, 16, 2, 14.5f);
        break;
    case Glyph::Pin:
        p.move(5, 3.5f).to(15, 3.5f);
        p.move(6.8f, 3.5f).to(6.8f, 8.2f).to(4.5f, 11.4f).to(15.5f, 11.4f).to(13.2f, 8.2f).to(13.2f, 3.5f);
        p.move(10, 11.4f).to(10, 17.2f);
        break;
    case Glyph::Pinned:
        p.move(5, 3.5f).to(15, 3.5f);
        p.move(6.8f, 3.5f).to(6.8f, 8.2f).to(4.5f, 11.4f).to(15.5f, 11.4f).to(13.2f, 8.2f).to(13.2f, 3.5f);
        p.move(10, 11.4f).to(10, 17.2f);
        p.move(10, 5.8f).to(10, 8.5f);
        break;
    case Glyph::Maximize:
        p.move(5.5f, 4.5f).to(14.5f, 4.5f).quad(15.5f, 4.5f, 15.5f, 5.5f).to(15.5f, 14.5f);
        p.quad(15.5f, 15.5f, 14.5f, 15.5f).to(5.5f, 15.5f).quad(4.5f, 15.5f, 4.5f, 14.5f).to(4.5f, 5.5f);
        p.quad(4.5f, 4.5f, 5.5f, 4.5f);
        break;
    case Glyph::Restore:
        p.move(7, 4).to(14.8f, 4).quad(16, 4, 16, 5.2f).to(16, 13);
        p.move(5.2f, 7).to(11.8f, 7).quad(13, 7, 13, 8.2f).to(13, 14.8f).quad(13, 16, 11.8f, 16).to(5.2f, 16);
        p.quad(4, 16, 4, 14.8f).to(4, 8.2f).quad(4, 7, 5.2f, 7);
        break;
    case Glyph::Thumbnails:
        p.move(4, 4.5f).to(16, 4.5f).quad(18, 4.5f, 18, 6.5f).to(18, 13.5f).quad(18, 15.5f, 16, 15.5f).to(4, 15.5f);
        p.quad(2, 15.5f, 2, 13.5f).to(2, 6.5f).quad(2, 4.5f, 4, 4.5f);
        p.move(7, 4.5f).to(7, 15.5f);
        p.move(13, 4.5f).to(13, 15.5f);
        break;
    case Glyph::Menu:
        p.move(3.5f, 5).to(16.5f, 5);
        p.move(3.5f, 10).to(16.5f, 10);
        p.move(3.5f, 15).to(16.5f, 15);
        break;
    case Glyph::Delete:
        p.move(3, 5).to(17, 5);
        p.move(8, 2.5f).to(12, 2.5f);
        p.move(5, 7).to(6, 17).to(14, 17).to(15, 7);
        p.move(8.5f, 8).to(8.5f, 14);
        p.move(11.5f, 8).to(11.5f, 14);
        break;
    case Glyph::Print:
        p.move(5.5f, 7).to(5.5f, 3).to(14.5f, 3).to(14.5f, 7);
        p.move(5, 14).to(4, 14).quad(2, 14, 2, 12).to(2, 9).quad(2, 7, 4, 7).to(16, 7).quad(18, 7, 18, 9);
        p.to(18, 12).quad(18, 14, 16, 14).to(15, 14);
        p.move(5, 11.5f).to(15, 11.5f).to(15, 17).to(5, 17).to(5, 11.5f);
        p.move(14.8f, 9.2f).to(15, 9.2f);
        break;
    case Glyph::Share:
        p.move(4, 14).quad(5.5f, 7, 11.5f, 7).to(11.5f, 3).to(18, 9).to(11.5f, 14.6f).to(11.5f, 11);
        p.quad(7.4f, 10.9f, 4, 14);
        p.move(2, 8).to(2, 15).quad(2, 17, 4, 17).to(14, 17);
        break;
    case Glyph::Play:
        p.move(5.4f, 4.1f).quad(5.4f, 2.9f, 6.5f, 3.5f).to(16.2f, 9.3f).quad(17.4f, 10, 16.2f, 10.7f);
        p.to(6.5f, 16.5f).quad(5.4f, 17.1f, 5.4f, 15.9f).to(5.4f, 4.1f);
        break;
    case Glyph::Info:
        p.move(10, 9).to(10, 14);
        p.move(10, 6.1f).to(10, 6.3f);
        p.move(10, 2.3f).counterclockwise(7.7f, 10, 17.7f).counterclockwise(7.7f, 10, 2.3f);
        break;
    case Glyph::Fullscreen:
        p.move(3, 11.8f).to(3, 17).to(8.2f, 17);
        p.move(3, 17).to(8.4f, 11.6f);
        p.move(11.8f, 3).to(17, 3).to(17, 8.2f);
        p.move(17, 3).to(11.6f, 8.4f);
        break;
    case Glyph::FlipHorizontal:
        p.move(10, 2).to(10, 18);
        p.move(6.8f, 5).to(2, 15).to(6.8f, 15).to(6.8f, 5);
        p.move(13.2f, 5).to(18, 15).to(13.2f, 15).to(13.2f, 5);
        break;
    case Glyph::FlipVertical:
        p.move(2, 10).to(18, 10);
        p.move(5, 6.8f).to(15, 2).to(15, 6.8f).to(5, 6.8f);
        p.move(5, 13.2f).to(15, 18).to(15, 13.2f).to(5, 13.2f);
        break;
    case Glyph::Palette:
        p.move(10, 2.5f).counterclockwise(7.5f, 10, 17.5f).quad(12, 17.5f, 11.3f, 15.2f);
        p.quad(10.2f, 12.3f, 13, 12.3f).to(15.2f, 12.3f).quad(17.5f, 12.3f, 17.5f, 10).quad(17.5f, 3, 10, 2.5f);
        p.move(5.7f, 10).to(5.9f, 10);
        p.move(7.3f, 6.7f).to(7.5f, 6.7f);
        p.move(11.4f, 6).to(11.6f, 6);
        p.move(14.1f, 8.7f).to(14.3f, 8.7f);
        break;
    case Glyph::Document:
        p.move(6, 2.5f).to(12, 2.5f).to(16, 6.5f).to(16, 15.5f).quad(16, 17.5f, 14, 17.5f).to(6, 17.5f);
        p.quad(4, 17.5f, 4, 15.5f).to(4, 4.5f).quad(4, 2.5f, 6, 2.5f);
        p.move(11.5f, 3).to(11.5f, 7).to(15.5f, 7);
        p.move(7, 10).to(13, 10);
        p.move(7, 13.5f).to(11, 13.5f);
        break;
    case Glyph::Picture:
        p.move(4, 3.5f).to(16, 3.5f).quad(18, 3.5f, 18, 5.5f).to(18, 14.5f).quad(18, 16.5f, 16, 16.5f).to(4, 16.5f);
        p.quad(2, 16.5f, 2, 14.5f).to(2, 5.5f).quad(2, 3.5f, 4, 3.5f);
        p.move(2.5f, 14).to(7, 9.5f).to(13.5f, 16);
        p.move(11, 13.4f).to(14.4f, 10).to(17.7f, 13.3f);
        p.move(12.2f, 7).to(12.5f, 7);
        break;
    case Glyph::Performance:
        p.move(11.4f, 2).to(4, 11).to(9.2f, 11).to(8.6f, 18).to(16, 9).to(10.8f, 9).to(11.4f, 2);
        break;
    case Glyph::Keyboard:
        p.move(4, 4.5f).to(16, 4.5f).quad(18, 4.5f, 18, 6.5f).to(18, 13.5f).quad(18, 15.5f, 16, 15.5f).to(4, 15.5f);
        p.quad(2, 15.5f, 2, 13.5f).to(2, 6.5f).quad(2, 4.5f, 4, 4.5f);
        p.move(5.2f, 8).to(5.4f, 8);
        p.move(8.3f, 8).to(8.5f, 8);
        p.move(11.5f, 8).to(11.7f, 8);
        p.move(14.6f, 8).to(14.8f, 8);
        p.move(6, 12).to(14, 12);
        break;
    case Glyph::Adjustments:
        p.move(3, 5).to(6, 5);
        p.move(9, 5).to(17, 5);
        p.move(3, 10).to(11, 10);
        p.move(14, 10).to(17, 10);
        p.move(3, 15).to(6, 15);
        p.move(9, 15).to(17, 15);
        p.move(7.5f, 3.5f).counterclockwise(1.5f, 7.5f, 6.5f).counterclockwise(1.5f, 7.5f, 3.5f);
        p.move(12.5f, 8.5f).counterclockwise(1.5f, 12.5f, 11.5f).counterclockwise(1.5f, 12.5f, 8.5f);
        p.move(7.5f, 13.5f).counterclockwise(1.5f, 7.5f, 16.5f).counterclockwise(1.5f, 7.5f, 13.5f);
        break;
    case Glyph::Rectangle:
        p.move(5, 3.5f).to(15, 3.5f).quad(17, 3.5f, 17, 5.5f).to(17, 14.5f).quad(17, 16.5f, 15, 16.5f).to(5, 16.5f);
        p.quad(3, 16.5f, 3, 14.5f).to(3, 5.5f).quad(3, 3.5f, 5, 3.5f);
        break;
    case Glyph::Ellipse:
        p.move(10, 2.8f).counterclockwise(7.2f, 10, 17.2f).counterclockwise(7.2f, 10, 2.8f);
        break;
    case Glyph::Pointer:
        p.move(3.5f, 2.5f).to(17, 10).to(11, 11).to(15, 17).to(12.5f, 18.5f)
            .to(8.5f, 12.5f).to(5, 17).to(3.5f, 2.5f);
        break;
    case Glyph::Arrow:
        p.move(3.5f, 16.5f).to(16.5f, 3.5f);
        p.move(9.5f, 3.5f).to(16.5f, 3.5f).to(16.5f, 10.5f);
        break;
    case Glyph::Pen:
        p.move(2.5f, 17.5f).to(3.7f, 12.7f).to(13.6f, 2.8f).quad(14.5f, 1.9f, 15.4f, 2.8f).to(17.2f, 4.6f);
        p.quad(18.1f, 5.5f, 17.2f, 6.4f).to(7.3f, 16.3f).to(2.5f, 17.5f);
        p.move(11.8f, 4.6f).to(15.4f, 8.2f);
        break;
    case Glyph::Mosaic:
        p.move(3, 3).to(8, 3).to(8, 8).to(3, 8).to(3, 3);
        p.move(12, 3).to(17, 3).to(17, 8).to(12, 8).to(12, 3);
        p.move(3, 12).to(8, 12).to(8, 17).to(3, 17).to(3, 12);
        p.move(12, 12).to(14, 12).to(14, 14).to(12, 14).to(12, 12);
        p.move(17, 12).to(17, 13);
        p.move(12, 17).to(13, 17);
        p.move(16, 17).to(17, 17).to(17, 16);
        break;
    case Glyph::Text:
        p.move(3.5f, 6.5f).to(3.5f, 3.5f).to(16.5f, 3.5f).to(16.5f, 6.5f);
        p.move(10, 3.5f).to(10, 16.5f);
        p.move(6.8f, 16.5f).to(13.2f, 16.5f);
        break;
    case Glyph::Crop:
        p.move(5.5f, 2).to(5.5f, 13).quad(5.5f, 14.5f, 7, 14.5f).to(18, 14.5f);
        p.move(2, 5.5f).to(13, 5.5f).quad(14.5f, 5.5f, 14.5f, 7).to(14.5f, 18);
        break;
    case Glyph::Undo:
        p.move(7.2f, 3).to(3, 7.2f).to(7.2f, 11.4f);
        p.move(3, 7.2f).to(12.5f, 7.2f).quad(17, 7.2f, 17, 11.6f).quad(17, 16, 12.5f, 16).to(6, 16);
        break;
    case Glyph::Redo:
        p.move(12.8f, 3).to(17, 7.2f).to(12.8f, 11.4f);
        p.move(17, 7.2f).to(7.5f, 7.2f).quad(3, 7.2f, 3, 11.6f).quad(3, 16, 7.5f, 16).to(14, 16);
        break;
    case Glyph::Copy:
        p.move(4, 13).to(3.7f, 13).quad(2.5f, 13, 2.5f, 11.8f).to(2.5f, 4).quad(2.5f, 2.5f, 4, 2.5f);
        p.to(11.8f, 2.5f).quad(13, 2.5f, 13, 4);
        p.move(8.5f, 7).to(16, 7).quad(17.5f, 7, 17.5f, 8.5f).to(17.5f, 16).quad(17.5f, 17.5f, 16, 17.5f);
        p.to(8.5f, 17.5f).quad(7, 17.5f, 7, 16).to(7, 8.5f).quad(7, 7, 8.5f, 7);
        break;
    case Glyph::Save:
        p.move(4.5f, 3).to(13.5f, 3).to(17, 6.5f).to(17, 15.5f).quad(17, 17, 15.5f, 17).to(4.5f, 17);
        p.quad(3, 17, 3, 15.5f).to(3, 4.5f).quad(3, 3, 4.5f, 3);
        p.move(7, 3).to(7, 8).to(13, 8).to(13, 3.5f);
        p.move(6.5f, 17).to(6.5f, 12).to(13.5f, 12).to(13.5f, 17);
        break;
    case Glyph::Eraser:
        p.move(2.5f, 12).to(12, 2.5f).to(17.5f, 8).to(8.5f, 17).to(7.5f, 17).to(2.5f, 12);
        p.move(6, 8.5f).to(11.5f, 14);
        p.move(8, 17).to(17.5f, 17);
        break;
    case Glyph::Overflow:
        p.move(4, 10).to(4.9f, 10);
        p.move(9.55f, 10).to(10.45f, 10);
        p.move(15.1f, 10).to(16, 10);
        break;
    case Glyph::Search:
        p.move(8.6f, 2.5f).counterclockwise(6.1f, 8.6f, 14.7f).counterclockwise(6.1f, 8.6f, 2.5f);
        p.move(13, 13).to(17.6f, 17.6f);
        break;
    case Glyph::EmptyPicture:
        p.move(5, 2.5f).to(16, 2.5f).quad(18, 2.5f, 18, 4.5f).to(18, 13);
        p.move(4, 5.5f).to(13, 5.5f).quad(15, 5.5f, 15, 7.5f).to(15, 15.5f).quad(15, 17.5f, 13, 17.5f).to(4, 17.5f);
        p.quad(2, 17.5f, 2, 15.5f).to(2, 7.5f).quad(2, 5.5f, 4, 5.5f);
        p.move(2.5f, 15).to(6.5f, 11).to(10, 14.5f).to(12, 12.5f).to(14.8f, 15.3f);
        p.move(10.8f, 9).to(11, 9);
        break;
    case Glyph::Check:
        p.move(3.3f, 10.2f).to(7.8f, 14.7f).to(16.8f, 5.5f);
        break;
    case Glyph::Radio:
        p.move(10, 7.8f).counterclockwise(2.2f, 10, 12.2f).counterclockwise(2.2f, 10, 7.8f);
        p.move(8.2f, 10).to(11.8f, 10);
        p.move(9, 9).to(11, 9);
        p.move(9, 11).to(11, 11);
        break;
    case Glyph::Clipboard:
        p.move(7, 4).to(5.5f, 4).quad(4, 4, 4, 5.5f).to(4, 16).quad(4, 17.5f, 5.5f, 17.5f).to(14.5f, 17.5f);
        p.quad(16, 17.5f, 16, 16).to(16, 5.5f).quad(16, 4, 14.5f, 4).to(13, 4);
        p.move(7, 2.5f).to(13, 2.5f).to(13, 6).to(7, 6).to(7, 2.5f);
        p.move(7.5f, 10).to(12.5f, 10);
        p.move(7.5f, 13.5f).to(11, 13.5f);
        break;
    case Glyph::Theme:
        p.move(10, 2.5f).counterclockwise(7.5f, 10, 17.5f).counterclockwise(7.5f, 10, 2.5f);
        p.move(10, 2.5f).to(10, 17.5f);
        p.move(13, 6).to(13, 14);
        p.move(15.4f, 8).to(15.4f, 12);
        break;
    case Glyph::Navigator:
        p.move(4, 3.5f).to(16, 3.5f).quad(18, 3.5f, 18, 5.5f).to(18, 14.5f).quad(18, 16.5f, 16, 16.5f).to(4, 16.5f);
        p.quad(2, 16.5f, 2, 14.5f).to(2, 5.5f).quad(2, 3.5f, 4, 3.5f);
        p.move(5, 6.5f).to(12, 6.5f).to(12, 12).to(5, 12).to(5, 6.5f);
        break;
    case Glyph::Warning:
        p.move(9.1f, 3.5f).quad(10, 1.9f, 10.9f, 3.5f).to(18, 15.8f).quad(18.7f, 17, 17, 17).to(3, 17);
        p.quad(1.3f, 17, 2, 15.8f).to(9.1f, 3.5f);
        p.move(10, 7).to(10, 11.5f);
        p.move(10, 14).to(10, 14.2f);
        break;
    case Glyph::Stop:
        p.move(5.8f, 4).to(14.2f, 4).quad(16, 4, 16, 5.8f).to(16, 14.2f).quad(16, 16, 14.2f, 16).to(5.8f, 16);
        p.quad(4, 16, 4, 14.2f).to(4, 5.8f).quad(4, 4, 5.8f, 4);
        break;
    case Glyph::Eyedropper:
        p.move(9, 6.5f).to(12.5f, 3).quad(15, 0.5f, 17.3f, 2.8f).quad(19.5f, 5, 17, 7.5f).to(13.5f, 11);
        p.move(7.5f, 5).to(15, 12.5f);
        p.move(9, 6.5f).to(3, 12.5f).to(2, 18).to(7.5f, 17).to(13.5f, 11);
        p.move(3.5f, 13).to(9, 13);
        break;
    case Glyph::Webtoon:
        for (const float top : {2.5f, 11.5f}) {
            p.move(3.5f, top).to(10.5f, top).quad(12, top, 12, top + 1.5f).to(12, top + 4.5f);
            p.quad(12, top + 6, 10.5f, top + 6).to(3.5f, top + 6).quad(2, top + 6, 2, top + 4.5f);
            p.to(2, top + 1.5f).quad(2, top, 3.5f, top);
        }
        p.move(16.5f, 3.5f).to(16.5f, 16.5f);
        p.move(14.3f, 14).to(16.5f, 16.5f).to(18.7f, 14);
        break;
    case Glyph::LongImageEnter:
        p.move(5, 2.5f).to(12, 2.5f).quad(14, 2.5f, 14, 4.5f).to(14, 15.5f).quad(14, 17.5f, 12, 17.5f).to(5, 17.5f);
        p.quad(3, 17.5f, 3, 15.5f).to(3, 4.5f).quad(3, 2.5f, 5, 2.5f);
        p.move(6, 7).to(11, 7);
        p.move(6, 10.5f).to(10, 10.5f);
        p.move(17, 5).to(17, 13);
        break;
    case Glyph::LongImageWidth:
        p.move(2.5f, 4).to(2.5f, 16);
        p.move(17.5f, 4).to(17.5f, 16);
        p.move(5.2f, 10).to(14.8f, 10);
        p.move(7.6f, 7.6f).to(5.2f, 10).to(7.6f, 12.4f);
        p.move(12.4f, 7.6f).to(14.8f, 10).to(12.4f, 12.4f);
        break;
    case Glyph::LongImageUnlock:
        p.move(6, 8.7f).to(14, 8.7f).quad(16, 8.7f, 16, 10.7f).to(16, 15).quad(16, 17, 14, 17).to(6, 17);
        p.quad(4, 17, 4, 15).to(4, 10.7f).quad(4, 8.7f, 6, 8.7f);
        p.move(10, 12).to(10, 13.8f);
        p.move(6.5f, 8.7f).to(6.5f, 6).quad(6.5f, 2.5f, 10, 2.5f).quad(13.5f, 2.5f, 13.5f, 6);
        break;
    case Glyph::LongImageLock:
        p.move(6, 8.7f).to(14, 8.7f).quad(16, 8.7f, 16, 10.7f).to(16, 15).quad(16, 17, 14, 17).to(6, 17);
        p.quad(4, 17, 4, 15).to(4, 10.7f).quad(4, 8.7f, 6, 8.7f);
        p.move(10, 12).to(10, 13.8f);
        p.move(6.5f, 8.7f).to(6.5f, 6).quad(6.5f, 2.5f, 10, 2.5f).quad(13.5f, 2.5f, 13.5f, 6).to(13.5f, 8.7f);
        break;
    case Glyph::LongImageExit:
        p.move(4.8f, 4.8f).to(15.2f, 15.2f);
        p.move(4.8f, 15.2f).to(15.2f, 4.8f);
        break;
    case Glyph::QrCode:
        p.move(2.8f, 2.8f).to(8, 2.8f).to(8, 8).to(2.8f, 8).to(2.8f, 2.8f);
        p.move(12, 2.8f).to(17.2f, 2.8f).to(17.2f, 8).to(12, 8).to(12, 2.8f);
        p.move(2.8f, 12).to(8, 12).to(8, 17.2f).to(2.8f, 17.2f).to(2.8f, 12);
        p.move(12, 12).to(14.5f, 12).to(14.5f, 14.5f).to(17.2f, 14.5f).to(17.2f, 17.2f);
        p.move(12, 17.2f).to(12.2f, 17.2f);
        break;
    case Glyph::OcrText:
        p.move(2.8f, 7).to(2.8f, 4.8f).quad(2.8f, 2.8f, 4.8f, 2.8f).to(7, 2.8f);
        p.move(13, 2.8f).to(15.2f, 2.8f).quad(17.2f, 2.8f, 17.2f, 4.8f).to(17.2f, 7);
        p.move(17.2f, 13).to(17.2f, 15.2f).quad(17.2f, 17.2f, 15.2f, 17.2f).to(13, 17.2f);
        p.move(7, 17.2f).to(4.8f, 17.2f).quad(2.8f, 17.2f, 2.8f, 15.2f).to(2.8f, 13);
        p.move(6.8f, 7).to(13.2f, 7);
        p.move(10, 7).to(10, 13.5f);
        break;
    case Glyph::Sort:
        p.move(2.5f, 4.5f).to(10, 4.5f);
        p.move(2.5f, 10).to(8, 10);
        p.move(2.5f, 15.5f).to(6, 15.5f);
        p.move(14.5f, 3.5f).to(14.5f, 16.5f);
        p.move(11.5f, 13.5f).to(14.5f, 16.5f).to(17.5f, 13.5f);
        break;
    case Glyph::ChevronRight:
        p.move(7, 4).to(13, 10).to(7, 16);
        break;
    case Glyph::ChevronDown:
        p.move(4, 7).to(10, 13).to(16, 7);
        break;
    case Glyph::ChevronUp:
        p.move(4, 13).to(10, 7).to(16, 13);
        break;
    case Glyph::Recognition:
        p.move(2.8f, 7).to(2.8f, 4.8f).quad(2.8f, 2.8f, 4.8f, 2.8f).to(7, 2.8f);
        p.move(13, 2.8f).to(15.2f, 2.8f).quad(17.2f, 2.8f, 17.2f, 4.8f).to(17.2f, 7);
        p.move(17.2f, 13).to(17.2f, 15.2f).quad(17.2f, 17.2f, 15.2f, 17.2f).to(13, 17.2f);
        p.move(7, 17.2f).to(4.8f, 17.2f).quad(2.8f, 17.2f, 2.8f, 15.2f).to(2.8f, 13);
        p.move(10, 6.7f).counterclockwise(3.3f, 10, 13.3f).counterclockwise(3.3f, 10, 6.7f);
        break;
    case Glyph::Compress:
        p.move(3, 17).to(8, 12);
        p.move(3, 12).to(8, 12).to(8, 17);
        p.move(17, 3).to(12, 8);
        p.move(12, 3).to(12, 8).to(17, 8);
        break;
    case Glyph::Swap:
        p.move(3, 6.5f).to(17, 6.5f).to(13.5f, 3);
        p.move(17, 13.5f).to(3, 13.5f).to(6.5f, 17);
        break;
    case Glyph::Actual:
        p.move(3.8f, 4.1f).to(16.2f, 4.1f).quad(18, 4.1f, 18, 6).to(18, 14).quad(18, 15.9f, 16.2f, 15.9f);
        p.to(3.8f, 15.9f).quad(2, 15.9f, 2, 14).to(2, 6).quad(2, 4.1f, 3.8f, 4.1f);
        p.move(5, 8.7f).to(6.5f, 7.3f).to(6.5f, 12.7f);
        p.move(12, 8.7f).to(13.5f, 7.3f).to(13.5f, 12.7f);
        p.move(9.5f, 9).to(9.55f, 9);
        p.move(9.5f, 11.5f).to(9.55f, 11.5f);
        break;
    case Glyph::Compare:
        p.move(4, 3).to(16, 3).to(16, 17).to(4, 17).to(4, 3);
        p.move(10, 3).to(10, 17);
        break;
    case Glyph::Bookmark:
        p.move(5, 3).to(15, 3).to(15, 17).to(10, 13.5f).to(5, 17).to(5, 3);
        break;
    case Glyph::ReadingPosition:
        p.move(3, 4).to(17, 4).to(17, 16).to(3, 16).to(3, 4);
        p.move(7, 4).to(7, 16);
        break;
    }
}

} // namespace

void drawChromeGlyph(HDC dc, RECT area, Glyph glyph, float dpi, COLORREF foreground, COLORREF background) {
    constexpr int maxSide = 96;
    if (!(dpi > 0)) return;
    const int density = static_cast<int>(std::lround(dpi * 96));
    const bool chevron = glyph >= Glyph::ChevronRight && glyph <= Glyph::ChevronUp;
    const float extent = (chevron ? 14 : 19) * density / 96.0f;
    // Keep odd pixel sizes: the center of a 19 px SVG lies on a pixel center.
    const int side = std::min({maxSide, static_cast<int>(area.right - area.left), static_cast<int>(area.bottom - area.top),
                              static_cast<int>(std::lround(extent))});
    if (side <= 0) return;
    using Key = std::tuple<Glyph, int, int>;
    static thread_local std::map<Key, std::vector<std::uint8_t>> masks;
    const Key key{glyph, side, density};
    if (masks.size() >= 512 && !masks.contains(key)) masks.clear();
    auto& mask = masks[key];
    if (mask.empty()) {
        GlyphMask path(side, std::min(static_cast<float>(side), extent) / 20);
        traceGlyph(path, glyph);
        path.resolve(mask);
    }
    std::array<std::uint32_t, maxSide * maxSide> pixels;
    const auto blend = [](unsigned base, unsigned ink, unsigned alpha) {
        return (base * (255 - alpha) + ink * alpha + 127) / 255;
    };
    for (int i = 0; i < side * side; ++i) {
        const auto alpha = mask[i];
        pixels[i] = blend(GetBValue(background), GetBValue(foreground), alpha) |
            (blend(GetGValue(background), GetGValue(foreground), alpha) << 8) |
            (blend(GetRValue(background), GetRValue(foreground), alpha) << 16);
    }
    const LONG x = (area.left + area.right - side) / 2, y = (area.top + area.bottom - side) / 2;
    drawPixels(dc, {x, y, x + side, y + side}, pixels.data());
}

void drawChromeSwitch(HDC dc, RECT track, float dpi, bool on, COLORREF background,
                      COLORREF surface, COLORREF outline, COLORREF knob) {
    constexpr int maxWidth = 320, maxHeight = 160;
    const int width = track.right - track.left, height = track.bottom - track.top;
    if (width <= 0 || height <= 0 || width > maxWidth || height > maxHeight) return;
    const float radius = height / 2.0f;
    const Stroke pill{{radius, radius}, {width - radius, radius}};
    const float inner = std::max(0.0f, radius - dpi);
    const float knobRadius = std::max(0.0f, radius - 3.0f * dpi);
    const Point center = on ? pill.b : pill.a;
    drawAntialiased(dc, track, [&](Point p) {
        const float d = distanceSquared(p, pill);
        const float dx = p.x - center.x, dy = p.y - center.y;
        return d >= radius * radius ? background :
            dx * dx + dy * dy < knobRadius * knobRadius ? knob : d < inner * inner ? surface : outline;
    });
}

void drawChromeSlider(HDC dc, RECT client, RECT track, float dpi, float progress, bool pressed,
                      COLORREF background, COLORREF rail, COLORREF active, COLORREF thumb) {
    const float thumbRadius = (pressed ? 5.0f : 6.0f) * dpi;
    const float railRadius = 1.0f * dpi;
    const float centerY = (track.top + track.bottom) / 2.0f;
    const auto extent = static_cast<LONG>(std::ceil(thumbRadius));
    const RECT bounds{track.left - extent, static_cast<LONG>(std::floor(centerY - thumbRadius)),
                      track.right + extent, static_cast<LONG>(std::ceil(centerY + thumbRadius))};
    RECT area{};
    if (!IntersectRect(&area, &client, &bounds)) return;
    const float y = centerY - area.top;
    const float left = static_cast<float>(track.left - area.left), right = static_cast<float>(track.right - area.left);
    const Point center{std::lerp(left, right, progress), y};
    const Stroke channel{{left, y}, {right, y}};
    drawAntialiased(dc, area, [&](Point p) {
        const float dx = p.x - center.x, dy = p.y - center.y;
        if (dx * dx + dy * dy <= thumbRadius * thumbRadius) return thumb;
        if (distanceSquared(p, channel) > railRadius * railRadius) return background;
        return p.x < center.x ? active : rail;
    });
}

} // namespace ippview
