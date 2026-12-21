#pragma once

#include "heif_picture.h"
#include "jpeg_gain_map.h"

namespace ippview {

// Both supported HEIF variants use a scalar gain with no RGB offset. It
// commutes with the linear ICC matrix, so the SDR conversion stays intact.
struct HeifGainMap {
    unsigned width{}, height{}, baseWidth{}, baseHeight{};
    std::vector<std::uint8_t> samples;
    std::array<float, 257> multiplier{};

    bool configure(std::string_view xml, bool apple) {
        using namespace jpeg_gain;
        float headroom{};
        Metadata metadata;
        const auto& channel = metadata.channels.front();
        if (apple) {
            if (property(xml, "xmlns:HDRGainMap") != "http://ns.apple.com/HDRGainMap/1.0/" ||
                property(xml, "HDRGainMap:HDRGainMapVersion") != "131072" ||
                !number(property(xml, "HDRGainMap:HDRGainMapHeadroom").value_or(""), headroom) ||
                !(headroom > 1 && headroom <= 64)) return false;
        } else {
            if (!parseXmp(xml, metadata)) return false;
            for (const auto& c : metadata.channels)
                if (c.offsetSdr || c.offsetHdr || c.low != channel.low || c.high != channel.high ||
                    c.gamma != channel.gamma) return false;
        }
        for (unsigned i = 0; i < 256; ++i) {
            const float v = i / 255.f;
            // Apple uses inverse Rec.709 and linear headroom. Adobe stores log2 gain.
            const float gain = apple ?
                1 + (headroom - 1) * (v < .081f ? v / 4.5f : std::pow((v + .099f) / 1.099f, 1.f / .45f)) :
                std::exp2(channel.low + (channel.high - channel.low) * std::pow(v, 1.f / channel.gamma));
            multiplier[i] = gain * (203.f / 80);
        }
        multiplier[256] = multiplier[255];
        return true;
    }

    static void read(heif_input::RangeSource file, const DecodeRequest& request, Image& image,
                     const std::function<bool()>& cancelled) try {
        using namespace heif_input;
        constexpr auto apple = "urn:com:apple:photo:2020:aux:hdrgainmap";
        constexpr auto samsung = "urn:com:samsung:photo:2024:aux:hdrgainmap";
        PageReader reader(std::move(file), request.page, true);
        const auto& items = reader.readRelations();
        const auto root = std::ranges::find(items, reader.layout().image.itemId, &ItemRelations::itemId);
        if (root == items.end()) return;
        for (const auto& aux : root->images) {
            if (aux.kind != RelatedImageKind::auxiliary ||
                (aux.auxiliaryType != apple && aux.auxiliaryType != samsung)) continue;
            const auto item = std::ranges::find(items, aux.itemId, &ItemRelations::itemId);
            if (item == items.end()) return;
            const auto tag = std::ranges::find(item->metadata, MetadataKind::xmp, &MetadataItem::kind);
            if (tag == item->metadata.end() || !tag->contentEncoding.empty()) return;
            const auto xml = reader.readMetadata(tag->itemId);
            auto map = std::make_shared<HeifGainMap>();
            if (xml.empty() || xml.size() > 65536 ||
                !map->configure({reinterpret_cast<const char*>(xml.data()), xml.size()}, aux.auxiliaryType == apple)) return;
            const auto layout = reader.readRelatedImage(aux.itemId);
            const auto size = layout.image.size;
            const auto base = heif_picture::displayGeometry(reader.layout());
            const auto view = heif_picture::displayGeometry(layout);
            const auto count = std::uint64_t(size.width) * size.height;
            if (!count || count > 8 * 1024 * 1024 || !view.width || !view.height ||
                view.width > base.width || view.height > base.height ||
                std::abs(double(view.width) * base.height / view.height / base.width - 1) > .02 ||
                std::uint64_t(view.width) * view.height > count || layout.tiles.empty() ||
                layout.tiles.front().lumaDepth != 8 ||
                layout.tiles.front().codec != Codec::hevc || cancelled()) return;
            if (request.deferGainMap) {
                image.gainMapPending = true;
                return;
            }
            std::array<hevc::Plane8, 3> planes;
            const auto decoded = heif_picture::decodeSourceRegion(reader, layout, {0, 0, size.width, size.height},
                                                                  cancelled, true, &planes);
            const auto& yPlane = planes.front();
            if (!decoded.native.color.fullRange || yPlane.width != size.width || yPlane.height != size.height ||
                yPlane.pixels.size() != count) return;
            map->baseWidth = base.width;
            map->baseHeight = base.height;
            map->width = view.width;
            map->height = view.height;
            map->samples.resize(size_t(view.width) * view.height);
            for (unsigned y = 0; y < view.height; ++y) {
                if (cancelled()) return;
                for (unsigned x = 0; x < view.width; ++x) {
                    const auto [sx, sy] = view.sourceAt(x, y);
                    map->samples[size_t(y) * view.width + x] = yPlane.pixels[size_t(sy) * size.width + sx];
                }
            }
            image.heifGainMap = std::move(map);
            return;
        }
    } catch (const std::exception&) {
        // A missing or unsupported auxiliary must not invalidate the primary still.
    }

    bool apply(PixelBuffer& pixels, ImageRegion area, const std::function<bool()>& cancelled) const try {
        const auto& base = pixels.linear;
        const unsigned w = base ? base->width : pixels.width, h = base ? base->height : pixels.height;
        if (!w || !h || std::uint64_t(w) * h > nativeRegionByteLimit / 4 || (base && base->hdr)) return false;
        auto out = std::make_shared<LinearPixels>();
        out->width = w;
        out->height = h;
        out->hdr = true;
        out->rgba.resize(size_t(w) * h * 4);
        std::vector<jpeg_gain::Axis> columns(w);
        for (unsigned x = 0; x < w; ++x)
            columns[x] = jpeg_gain::sample(x, w, area.x, area.width, baseWidth, width);
        std::array<float, 256> srgb{};
        if (!base) for (unsigned i = 0; i < 256; ++i) srgb[i] = srgbToLinear(i / 255.f);
        for (unsigned y = 0; y < h; ++y) {
            if (cancelled()) return false;
            const auto row = jpeg_gain::sample(y, h, area.y, area.height, baseHeight, height);
            const auto* a = samples.data() + size_t(row.first) * width;
            const auto* b = samples.data() + size_t(row.second) * width;
            for (unsigned x = 0; x < w; ++x) {
                const auto [left, right, t] = columns[x];
                const float top = a[left] + (a[right] - a[left]) * t;
                const float bottom = b[left] + (b[right] - b[left]) * t;
                const float code = std::clamp(top + (bottom - top) * row.fraction, 0.f, 255.f);
                const auto i = static_cast<unsigned>(code);
                const float gain = multiplier[i] + (multiplier[i+1] - multiplier[i]) * (code - i);
                const size_t index = size_t(y) * w + x;
                std::array<float, 3> rgb{};
                for (unsigned c = 0; c < 3; ++c)
                    rgb[c] = gain * (base ? halfToFloat(base->rgba[4 * index + c]) : srgb[pixels.bgra[4 * index + 2 - c]]);
                storeLinear(*out, index, rgb, 1);
            }
        }
        pixels.linear = std::move(out);
        return true;
    } catch (const std::bad_alloc&) { return false; }
};
} // namespace ippview
