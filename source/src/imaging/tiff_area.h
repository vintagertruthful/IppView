#pragma once

#include "image.h"
#include <type_traits>

namespace ippview {

// Validate the origin before subtracting so wrapped coordinates cannot pass.
constexpr bool validTiffRegion(ImageRegion region, unsigned width, unsigned height,
                               unsigned outWidth, unsigned outHeight) {
    return outWidth && outHeight && region.x < width && region.y < height &&
           region.width <= width - region.x && region.height <= height - region.y &&
           outWidth <= region.width && outHeight <= region.height;
}

// Weight each source pixel by its exact overlap with the output pixel.
// Retain only one band of output sums, so tiles need no full-width decoded buffer.
template<bool withAlpha = false>
class TiffAreaFilter {
public:
    TiffAreaFilter(unsigned width, unsigned height, unsigned outWidth, unsigned outHeight)
        : width_(width), height_(height), outWidth_(outWidth), outHeight_(outHeight),
          bandRows_(std::max(1u, static_cast<unsigned>(4 * 1024 * 1024 / sizeof(Sum)) / outWidth)) {}

    void beginBand(unsigned y, unsigned end) {
        top_ = y;
        bottom_ = std::min(end, top_ + bandRows_);
        sums_.assign(static_cast<size_t>(bottom_ - top_) * outWidth_, {});
    }

    unsigned outputBottom() const { return bottom_; }
    unsigned sourceTop() const {
        return static_cast<unsigned>(static_cast<std::uint64_t>(top_) * height_ / outHeight_);
    }
    unsigned sourceBottom() const {
        return ceilDivide(static_cast<std::uint64_t>(bottom_) * height_, outHeight_);
    }

    void selectColumns(unsigned x, unsigned count) {
        const auto left = static_cast<std::uint64_t>(x) * outWidth_;
        const auto right = static_cast<std::uint64_t>(x + count) * outWidth_;
        firstColumn_ = static_cast<unsigned>(left / width_);
        const auto end = ceilDivide(right, width_);
        columns_.clear();
        for (unsigned column = firstColumn_; column < end; ++column) {
            const auto first = std::max(left, static_cast<std::uint64_t>(column) * width_) - left;
            const auto last = std::min(right, static_cast<std::uint64_t>(column + 1) * width_) - left;
            const auto start = static_cast<unsigned>(first / outWidth_);
            const auto stop = static_cast<unsigned>((last - 1) / outWidth_);
            const auto firstWeight = start == stop ? last - first : outWidth_ - first % outWidth_;
            const auto lastWeight = start == stop ? 0 : (last - 1) % outWidth_ + 1;
            columns_.push_back({start, stop, static_cast<unsigned>(firstWeight), static_cast<unsigned>(lastWeight)});
        }
    }

    template <unsigned stride>
    void addRow(unsigned y, const std::uint8_t* row) {
        static_assert(!withAlpha || stride == 4);
        const auto start = static_cast<std::uint64_t>(y) * outHeight_;
        const auto end = start + outHeight_;
        const auto first = std::max(start, static_cast<std::uint64_t>(top_) * height_);
        const auto last = std::min(end, static_cast<std::uint64_t>(bottom_) * height_);
        const auto output = static_cast<unsigned>(first / height_);
        const auto boundary = std::min(last, static_cast<std::uint64_t>(output + 1) * height_);
        const auto weight = static_cast<unsigned>(boundary - first);
        const auto nextWeight = static_cast<unsigned>(last - boundary);
        auto* sums = sums_.data() + static_cast<size_t>(output - top_) * outWidth_ + firstColumn_;
        for (const auto& span : columns_) {
            const auto* head = row + static_cast<size_t>(span.first) * stride;
            const auto* tail = row + static_cast<size_t>(span.last) * stride;
            unsigned a{}, b{}, c{}, alpha{};
            if (head != tail) {
                for (auto* p = head + stride; p < tail; p += stride) {
                    a += p[0];
                    b += p[1];
                    c += p[2];
                    if constexpr (withAlpha) alpha += p[3];
                }
            }
            a = a * outWidth_ + head[0] * span.firstWeight + tail[0] * span.lastWeight;
            b = b * outWidth_ + head[1] * span.firstWeight + tail[1] * span.lastWeight;
            c = c * outWidth_ + head[2] * span.firstWeight + tail[2] * span.lastWeight;
            if constexpr (stride == 3) std::swap(a, c); // RGB input, BGRA output.
            if constexpr (withAlpha)
                alpha = alpha * outWidth_ + head[3] * span.firstWeight + tail[3] * span.lastWeight;
            accumulate(*sums, a, b, c, alpha, weight);
            if (nextWeight) accumulate(sums[outWidth_], a, b, c, alpha, nextWeight);
            ++sums;
        }
    }

    void finishBand(PixelBuffer& result) const {
        const auto area = static_cast<std::uint64_t>(width_) * height_;
        auto* output = result.bgra.data() + static_cast<size_t>(top_) * outWidth_ * 4;
        for (const auto& sum : sums_) {
            output[0] = static_cast<std::uint8_t>((sum.blue + area / 2) / area);
            output[1] = static_cast<std::uint8_t>((sum.green + area / 2) / area);
            output[2] = static_cast<std::uint8_t>((sum.red + area / 2) / area);
            if constexpr (withAlpha) output[3] = static_cast<std::uint8_t>((sum.alpha + area / 2) / area);
            else output[3] = 255;
            output += 4;
        }
    }

private:
    struct RgbSum { std::uint64_t blue{}, green{}, red{}; };
    struct RgbaSum : RgbSum { std::uint64_t alpha{}; };
    using Sum = std::conditional_t<withAlpha, RgbaSum, RgbSum>;
    struct Column { unsigned first, last, firstWeight, lastWeight; };

    static unsigned ceilDivide(std::uint64_t value, unsigned divisor) {
        return static_cast<unsigned>((value + divisor - 1) / divisor);
    }

    static void accumulate(Sum& sum, unsigned b, unsigned g, unsigned r, unsigned alpha, unsigned weight) {
        sum.blue += static_cast<std::uint64_t>(b) * weight;
        sum.green += static_cast<std::uint64_t>(g) * weight;
        sum.red += static_cast<std::uint64_t>(r) * weight;
        if constexpr (withAlpha) sum.alpha += static_cast<std::uint64_t>(alpha) * weight;
    }

    unsigned width_, height_, outWidth_, outHeight_, bandRows_, top_{}, bottom_{}, firstColumn_{};
    std::vector<Column> columns_;
    std::vector<Sum> sums_;
};

} // namespace ippview
