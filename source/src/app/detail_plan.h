#pragma once

#include "image.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>

namespace ippview {

inline constexpr unsigned detailMaxSide = 4096;
inline constexpr double detailHeadroom = 1.1;

inline ImageRegion paddedDetail(ImageRegion area, unsigned width, unsigned height, unsigned dx, unsigned dy) {
    const unsigned left = area.x - std::min(area.x, dx);
    const unsigned top = area.y - std::min(area.y, dy);
    const unsigned right = area.x + area.width, bottom = area.y + area.height;
    return {left, top, right - left + std::min(width - right, dx), bottom - top + std::min(height - bottom, dy)};
}

inline bool fitsDetail(unsigned width, unsigned height, std::uint64_t maxPixels = regionByteLimit / 4) {
    return width <= detailMaxSide && height <= detailMaxSide && std::uint64_t{width} * height <= maxPixels;
}

inline double detailDensity(ImageRegion area, double desired, unsigned maxPixels) {
    return std::min({desired, static_cast<double>(detailMaxSide) / area.width,
                     static_cast<double>(detailMaxSide) / area.height,
                     std::sqrt(static_cast<double>(maxPixels) / area.width / area.height)});
}

inline DetailRegion planDetail(ImageRegion visible, unsigned width, unsigned height, float scale,
                               unsigned padding = 96, double headroom = detailHeadroom, bool moving = false) {
    const double screenScale = std::min(1.0f, scale);
    const double screenPixels = static_cast<double>(visible.width) * visible.height * screenScale * screenScale;
    const auto maxPixels = static_cast<unsigned>(std::clamp(std::ceil(screenPixels * (moving ? 1.45 : 1.2)),
        static_cast<double>(smallRegionByteLimit / 4), static_cast<double>(regionByteLimit / 4)));
    const auto fits = [maxPixels](ImageRegion area) { return fitsDetail(area.width, area.height, maxPixels); };
    auto padded = paddedDetail(visible, width, height, padding, padding);
    if (fits(padded)) return {padded, padded.width, padded.height};
    if (!moving && fits(visible)) return {visible, visible.width, visible.height};

    const auto density = [maxPixels, screenScale, headroom](ImageRegion area) {
        return detailDensity(area, std::min(1.0, screenScale * headroom), maxPixels);
    };
    // During a pan, trade surplus source pixels for a margin at screen resolution.
    while (moving && padding && density(padded) < screenScale) {
        padding /= 2;
        padded = paddedDetail(visible, width, height, padding, padding);
    }
    const auto source = density(padded) >= screenScale ? padded : visible;
    if (fits(source) && scale >= 1) return {source, source.width, source.height};
    const double factor = density(source);
    const auto w = std::clamp(static_cast<unsigned>(source.width * factor), 1u, detailMaxSide);
    const auto h = std::clamp(static_cast<unsigned>(source.height * factor), 1u, std::min(detailMaxSide, maxPixels / w));
    return {source, w, h};
}

// A fractional zoom can still use a 1:1 texture. Keep a quarter viewport on
// each side for panning, trimming the margins before sacrificing resolution.
inline std::optional<DetailRegion> nativePanDetail(ImageRegion visible, unsigned width, unsigned height) {
    for (const unsigned divisor : {4u, 6u, 8u}) {
        const auto area = paddedDetail(visible, width, height, visible.width / divisor, visible.height / divisor);
        if (fitsDetail(area.width, area.height)) return DetailRegion{area, area.width, area.height};
    }
    return {};
}

// IppStill limits the *source* rectangle independently of the scaled bitmap.
// Keep the settled sampling density even in motion. When possible, one crop
// also serves the next wheel step while the range decoder is still working.
inline std::optional<DetailRegion> scaledPanDetail(ImageRegion visible, unsigned width, unsigned height,
                                                   float scale, unsigned wheelPercent, const ImageRegion* previous) {
    const auto origin = [](unsigned pos, unsigned span, unsigned limit, unsigned margin, unsigned last) {
        // Keep some slack behind the pointer in case it reverses direction.
        const unsigned behind = margin / 4;
        const unsigned before = pos < last ? 2 * margin - behind : pos > last ? behind : margin;
        return std::min(pos - std::min(pos, before), limit - span);
    };
    const auto distance = [](unsigned a, unsigned b) { return std::max(a, b) - std::min(a, b); };
    const auto moveX = previous ? distance(previous->x, visible.x) : 0u;
    const auto moveY = previous ? distance(previous->y, visible.y) : 0u;
    const double density = scale * detailHeadroom;
    const double next = density * (1 + std::min(10u, wheelPercent) / 100.);
    for (const auto divisor : {10u, 12u, 16u, 24u, 32u, 64u, 0u}) {
        unsigned dx = divisor ? visible.width / divisor : 0;
        unsigned dy = divisor ? visible.height / divisor : 0;
        // Spend more of the same source budget along the dominant pan axis.
        if (moveX > 2 * moveY) { dx += dx / 2; dy /= 2; }
        else if (moveY > 2 * moveX) { dy += dy / 2; dx /= 2; }
        const unsigned w = std::min(width, visible.width + 2 * dx);
        const unsigned h = std::min(height, visible.height + 2 * dy);
        if (std::uint64_t{w} * h > nativeRegionByteLimit / 4) continue;
        const unsigned x = origin(visible.x, w, width, dx, previous ? previous->x : visible.x);
        const unsigned y = origin(visible.y, h, height, dy, previous ? previous->y : visible.y);
        for (const double factor : {next, density}) {
            const auto outW = static_cast<unsigned>(std::ceil(w * factor));
            const auto outH = static_cast<unsigned>(std::ceil(h * factor));
            if (fitsDetail(outW, outH)) return DetailRegion{{x, y, w, h}, outW, outH};
        }
    }
    return {};
}

inline bool detailOverlapsView(ImageRegion region, ImageRegion view) {
    const auto overlap = [](unsigned first, unsigned span, unsigned other, unsigned otherSpan) {
        const auto begin = std::max(first, other);
        return std::max(begin, std::min(first + span, other + otherSpan)) - begin;
    };
    const auto width = overlap(region.x, region.width, view.x, view.width);
    const auto height = overlap(region.y, region.height, view.y, view.height);
    return static_cast<std::uint64_t>(width) * height * 2 >= static_cast<std::uint64_t>(view.width) * view.height;
}

inline DetailRegion planViewportDetail(ImageRegion visible, float scale, bool allowLarge) {
    const auto maxPixels = static_cast<unsigned>((allowLarge ? nativeRegionByteLimit : regionByteLimit) / 4);
    const double factor = detailDensity(visible, scale, maxPixels);
    const auto width = std::clamp(static_cast<unsigned>(std::ceil(factor * visible.width)), 1u, detailMaxSide);
    const auto height = std::clamp(static_cast<unsigned>(std::ceil(factor * visible.height)), 1u,
                                  std::min(detailMaxSide, maxPixels / width));
    return {visible, width, height};
}

// Fractional viewport edges can make successive textures alternate by one texel.
// Trim only the guard band and never reduce the number of samples per source pixel.
inline void alignPanExtent(unsigned visible, unsigned& span, unsigned& samples) {
    const unsigned trim = samples % 8;
    if (!trim || samples <= trim) return;
    const auto remove = static_cast<unsigned>((std::uint64_t{trim} * span + samples - 1) / samples);
    if (span < visible || remove > (span - visible) / 4) return;
    span -= remove;
    samples -= trim;
}

// Move the guard band ahead of the viewport without changing its resolution or byte cost.
// Leave a margin behind for small reversals and keep the entire visible rectangle covered.
inline ImageRegion panAhead(ImageRegion area, ImageRegion visible, ImageRegion previous,
                            unsigned width, unsigned height) {
    const auto origin = [](unsigned pos, unsigned last, unsigned span, unsigned size, unsigned limit) {
        const auto margin = size - span;
        const auto behind = margin / 6;
        const auto offset = pos < last ? margin - behind : pos > last ? behind : margin / 2;
        return std::min(pos - std::min(pos, offset), limit - size);
    };
    area.x = origin(visible.x, previous.x, visible.width, area.width, width);
    area.y = origin(visible.y, previous.y, visible.height, area.height, height);
    return area;
}

inline unsigned scaledSamples(unsigned span, unsigned source, unsigned count) {
    return static_cast<unsigned>((std::uint64_t{span} * count + source - 1) / source);
}

// Size the return margin only on a cache miss. Keep both axes at the planned
// density, within two small crops of output and one native region of input.
inline DetailRegion panReserve(DetailRegion plan, ImageRegion visible, unsigned width, unsigned height,
                               const DetailRegion* active = nullptr, ImageRegion needed = {}) {
    auto area = paddedDetail(visible, width, height, visible.width * 3 / 8, visible.height * 3 / 8);
    if (!area.contains(plan.source) || std::uint64_t{area.width} * area.height > nativeRegionByteLimit / 4)
        return plan;
    const auto w = scaledSamples(area.width, plan.source.width, plan.width);
    const auto h = scaledSamples(area.height, plan.source.height, plan.height);
    if (!fitsDetail(w, h, 2 * smallRegionByteLimit / 4)) return plan;
    // Keep the first larger crop centred on the previous view for quick reversals.
    // Keep the visible pixels and the lead for the next frame inside the same budget.
    if (active && area.contains(active->source)) {
        const auto center = [](unsigned start, unsigned size, unsigned span, unsigned limit) {
            const unsigned shift = (span - size) / 2;
            return std::min(start - std::min(start, shift), limit - span);
        };
        auto anchored = area;
        anchored.x = center(active->source.x, active->source.width, area.width, width);
        anchored.y = center(active->source.y, active->source.height, area.height, height);
        if (anchored.contains(visible) && anchored.contains(needed.width ? needed : plan.source)) area = anchored;
    }
    return {area, w, h};
}

// Reading keeps one vertical band at a stable density. Prefer native rows so
// the next worker can copy the overlap. Never enlarge a scaled source beyond
// the normal native scratch budget just to fetch speculative pixels.
inline DetailRegion readingBand(DetailRegion fallback, ImageRegion visible, unsigned width, unsigned height,
                                const std::optional<ImageRegion>& previous, float scale, bool limitedCpu, bool grab) {
    const auto pixels = static_cast<unsigned>(regionByteLimit / 4);
    const auto extra = limitedCpu ? visible.height * 3 / 4 : visible.height * 3 / 2;
    auto area = visible;
    if (grab && visible.width && visible.height) {
        // Share the band across both axes. Choose the same source margin
        // in X and Y, giving unused horizontal space back to vertical motion.
        const bool native = fitsDetail(visible.width, visible.height, pixels);
        const auto limit = native ? pixels : static_cast<unsigned>(nativeRegionByteLimit / 4);
        const auto budget = std::min<std::uint64_t>(limit, std::uint64_t{visible.width} * (visible.height + extra));
        if (std::uint64_t{visible.width} * visible.height <= budget) {
            const auto w = visible.width, h = visible.height;
            const double delta = double(w) - h;
            const auto margin = static_cast<unsigned>((std::sqrt(delta * delta + 4.0 * budget) - w - h) / 2);
            const auto side = native ? detailMaxSide : limit;
            ImageRegion band{0, 0, std::min({width, side, w + std::min(margin, w / 2)}), 0};
            // Outward rounding changes the visible span by a pixel. Keep the
            // stride stable so vertical renewals can copy the overlapping rows.
            if (native && band.width < width && band.width >= w + 4) band.width -= band.width % 4;
            band.height = std::min({height, side, static_cast<unsigned>(budget / band.width)});
            if (native) {
                auto origin = visible;
                if (previous) {
                    origin.x = std::min(previous->x, width - w);
                    origin.y = std::min(previous->y, height - h);
                }
                auto placed = panAhead(band, origin, origin, width, height);
                if (!placed.contains(visible)) placed = panAhead(band, visible, visible, width, height);
                return {placed, band.width, band.height};
            }
            // Never expand a scaled crop beyond the native scratch budget.
            // A reversal can reuse the preceding screen-density texture.
            const double density = std::min(1.0, scale * detailHeadroom);
            const auto outW = static_cast<unsigned>(std::ceil(band.width * density));
            const auto outH = static_cast<unsigned>(std::ceil(band.height * density));
            if (!fallback.native() && fitsDetail(outW, outH, pixels))
                return {panAhead(band, visible, previous.value_or(visible), width, height), outW, outH};
        }
    }
    const auto last = grab ? visible : previous.value_or(visible);
    for (unsigned margin = extra; margin; margin /= 2) {
        area.height = std::min(height, visible.height + margin);
        if (!fitsDetail(area.width, area.height, pixels)) continue;
        area = panAhead(area, visible, last, width, height);
        return {area, area.width, area.height};
    }
    const double density = std::min(1.0, scale * detailHeadroom);
    for (unsigned margin = extra; margin; margin /= 2) {
        area.height = std::min(height, visible.height + margin);
        if (std::uint64_t{area.width} * area.height > nativeRegionByteLimit / 4) continue;
        const auto w = static_cast<unsigned>(std::ceil(area.width * density));
        const auto h = static_cast<unsigned>(std::ceil(area.height * density));
        if (!fitsDetail(w, h, pixels) || fallback.native()) continue;
        area = panAhead(area, visible, last, width, height);
        return {area, w, h};
    }
    return fallback;
}

// Predict the next displayed positions, never past the current plan.
// Leave some margin for a reversal instead of always demanding the full crop.
inline void extendPanLead(ImageRegion& target, ImageRegion previous, ImageRegion area,
                          unsigned steps, unsigned divisor) {
    const auto extend = [=](unsigned& pos, unsigned& span, unsigned last, unsigned low, unsigned size) {
        const auto delta = std::max(pos, last) - std::min(pos, last);
        const auto room = pos < last ? pos - low : low + size - pos - span;
        const auto lead = std::min(room / divisor, steps * delta);
        if (pos < last) pos -= lead;
        span += lead;
    };
    extend(target.x, target.width, previous.x, area.x, area.width);
    extend(target.y, target.height, previous.y, area.y, area.height);
}

// Start the next band before its leading edge enters the viewport. A small
// change in the rounded viewport height must not reset the prediction.
inline DetailRegion readingNeed(DetailRegion plan, ImageRegion visible, const std::optional<ImageRegion>& previous,
                                bool grab) {
    const auto& area = plan.source;
    if (!area.contains(visible)) return plan;
    if (grab && previous) {
        auto last = *previous;
        // A native row cache can extend vertically in place. Speculating on
        // columns would evict those same rows just before a horizontal reversal.
        if (plan.native()) last.x = visible.x;
        extendPanLead(visible, last, area, plan.native() ? 2 : 3, 2);
    } else if (previous && previous->y != visible.y) {
        const bool up = previous->y > visible.y;
        const auto space = up ? visible.y - area.y : area.y + area.height - visible.y - visible.height;
        const auto lead = std::min(space / 2, visible.height / 2);
        if (up) visible.y -= lead;
        visible.height += lead;
    }
    return {visible, scaledSamples(visible.width, area.width, plan.width),
                     scaledSamples(visible.height, area.height, plan.height)};
}

struct DetailPlanFlags {
    bool svg{}, scaledPan{}, moving{}, nativePan{}, ippStill{}, dragging{};
};

inline DetailRegion neededDetail(DetailRegion requested, ImageRegion visible,
                                 const std::optional<ImageRegion>& previous, float scale, DetailPlanFlags flags) {
    const auto& area = requested.source;
    if (!area.contains(visible)) return requested;
    if (!flags.moving)
        return requested.native() ? DetailRegion{visible, visible.width, visible.height} : requested;

    DetailRegion needed{visible, scaledSamples(visible.width, area.width, requested.width),
                                 scaledSamples(visible.height, area.height, requested.height)};
    if (!flags.svg && !flags.scaledPan && scale < 1 && !(flags.nativePan && requested.native())) {
        needed.width = std::min(needed.width, static_cast<unsigned>(std::ceil(visible.width * scale)));
        needed.height = std::min(needed.height, static_cast<unsigned>(std::ceil(visible.height * scale)));
    }

    auto& target = needed.source;
    if (previous) {
        if (flags.ippStill && flags.dragging && (needed.native() || flags.scaledPan)) {
            // Range decoding needs more lead than copying retained planes.
            extendPanLead(target, *previous, area, flags.scaledPan ? 6 : 2, flags.scaledPan ? 2 : 4);
            needed.width = target.width;
            needed.height = target.height;
        } else if (previous->width == visible.width && previous->height == visible.height) {
            // Start the next crop while the current texture still has pixels in the pan direction.
            const auto lead = [divisor = flags.dragging ? 3u : 2u](unsigned pos, unsigned last, unsigned span,
                                                                   unsigned start, unsigned size) {
                if (pos > last) return pos + (start + size - span - pos + 1) / divisor;
                if (pos < last) return pos - (pos - start + 1) / divisor;
                return pos;
            };
            target.x = lead(visible.x, previous->x, visible.width, area.x, area.width);
            target.y = lead(visible.y, previous->y, visible.height, area.y, area.height);
        }
    }
    if (flags.scaledPan) {
        const double density = scale * detailHeadroom;
        needed.width = static_cast<unsigned>(std::ceil(target.width * density));
        needed.height = static_cast<unsigned>(std::ceil(target.height * density));
    }
    return needed;
}

} // namespace ippview
