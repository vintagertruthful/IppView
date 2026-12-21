#include "codec_svg.h"

#include <lunasvg/lunasvg.h>
#include <cmath>
#include <memory>
#include <mutex>

#ifdef IPPVIEW_RESVG
struct IppViewResvg;
extern "C" {
IppViewResvg* ippview_resvg_open(const char*, std::size_t, double*, double*) noexcept;
bool ippview_resvg_render(const IppViewResvg*, unsigned, unsigned, float, float, float, float, std::uint8_t*) noexcept;
void ippview_resvg_close(IppViewResvg*) noexcept;
}
#endif

// The export name identifies the build and the matching set of codec entry points.
extern "C" void ippview_codec_module_abi() {}

struct IppViewSvg {
    std::unique_ptr<lunasvg::Document> document;
    std::mutex mutex;
    double width{}, height{};
#ifdef IPPVIEW_RESVG
    std::unique_ptr<IppViewResvg, decltype(&ippview_resvg_close)> resvg{nullptr, ippview_resvg_close};
#endif
};

IppViewSvg* ippview_svg_open(const char* text, std::size_t length, double* width, double* height,
                            bool* usesResvg) noexcept {
    try {
        auto svg = std::make_unique<IppViewSvg>();
        *usesResvg = false;
#ifdef IPPVIEW_RESVG
        svg->resvg.reset(ippview_resvg_open(text, length, &svg->width, &svg->height));
        *usesResvg = svg->resvg != nullptr;
#endif
        if (!*usesResvg) {
            svg->document = lunasvg::Document::loadFromData(text, length);
            if (!svg->document) return nullptr;
            svg->width = svg->document->width();
            svg->height = svg->document->height();
        }
        *width = svg->width;
        *height = svg->height;
        return svg.release();
    } catch (...) {
        return nullptr;
    }
}

bool ippview_svg_render(IppViewSvg* svg, unsigned width, unsigned height, std::uint8_t* pixels,
                        unsigned x, unsigned y, unsigned viewWidth, unsigned viewHeight) noexcept {
    try {
        const double dx = static_cast<double>(width) / viewWidth;
        const double dy = static_cast<double>(height) / viewHeight;
        const float sx = static_cast<float>(dx * std::ceil(svg->width) / svg->width);
        const float sy = static_cast<float>(dy * std::ceil(svg->height) / svg->height);
        const float tx = static_cast<float>(-dx * x);
        const float ty = static_cast<float>(-dy * y);
#ifdef IPPVIEW_RESVG
        if (svg->resvg) return ippview_resvg_render(svg->resvg.get(), width, height, sx, sy, tx, ty, pixels);
#endif
        std::lock_guard<std::mutex> lock(svg->mutex);
        lunasvg::Bitmap bitmap(pixels, static_cast<int>(width), static_cast<int>(height), static_cast<int>(width * 4));
        if (bitmap.isNull()) return false;
        bitmap.clear(0);
        svg->document->render(bitmap, lunasvg::Matrix(sx, 0, 0, sy, tx, ty));
        return true;
    } catch (...) {
        return false;
    }
}

void ippview_svg_close(IppViewSvg* svg) noexcept { delete svg; }
