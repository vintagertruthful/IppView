#pragma once

#include "jpeg_gain_metadata.h"
#include "linear_color.h"
#include "stream_decode.h"

#include <algorithm>
#include <cstring>
#ifdef IPPVIEW_LCMS
#include <lcms2.h>
#endif

namespace ippview::jpeg_gain {

constexpr std::uint64_t maxEncoded = 16ull * 1024 * 1024;

// read(offset, length) borrows a span until the next read. Skip unrelated
// payloads by their extent, including large camera APP segments before MPF.
struct Header {
    unsigned width{}, height{}, channels{};
    bool iso{}, xmp{};
    Location gain;
    std::uint64_t directoryLength{}, videoLength{}, scan{};
    Metadata metadata;
};

inline bool inspect(auto read, Header& header, bool primary) {
    using namespace std::string_view_literals;
    constexpr auto iso = "urn:iso:std:iso:ts:21496:-1\0"sv;
    constexpr auto xmp = "http://ns.adobe.com/xap/1.0/\0"sv;
    auto b = read(0, 2);
    if (b.size() != 2 || be16(b) != 0xffd8) return false;
    size_t pos = 2;
    for (unsigned n = 0; n < 256 && pos < 8 * 1024 * 1024; ++n) {
        b = read(pos, 4);
        if (b.size() != 4 || b[0] != 255) return false;
        const unsigned code = b[1];
        if (code == 255) { ++pos; continue; }
        if (code == 0xda) {
            header.scan = pos;
            return header.width && header.height && (header.iso || header.xmp);
        }
        const auto length = be16(b.subspan(2));
        if (length < 2 || code == 0xd9) return false;
        const auto start = pos + 4;
        pos += 2 + length;
        if (code == 0xc0 || code == 0xc1 || code == 0xc2) {
            b = read(start, 6);
            if (header.width || length < 8 || b.size() != 6 || b[0] != 8 || (b[5] != 1 && b[5] != 3))
                return false;
            header.height = be16(b.subspan(1));
            header.width = be16(b.subspan(3));
            header.channels = b[5];
        }
        if (code != 0xe1 && code != 0xe2) continue;
        b = read(start, std::min(32u, length - 2));
        if (b.empty()) continue;
        const Text id(reinterpret_cast<const char*>(b.data()), b.size());
        const bool isMpf = primary && code == 0xe2 && id.starts_with("MPF\0"sv);
        const bool isIso = code == 0xe2 && id.starts_with(iso);
        if (!isMpf && !isIso && !(code == 0xe1 && id.starts_with(xmp))) continue;
        b = read(start, length - 2);
        if (b.size() != length - 2) return false;
        if (isMpf) {
            if (header.gain.offset || !readMpf(b.subspan(4), start + 4, header.gain)) return false;
        } else if (isIso) {
            b = b.subspan(iso.size());
            if (header.iso || (primary ? b.size() != 4 || be16(b) != 0 : !parseIso(b, header.metadata)))
                return false;
            header.iso = true;
        } else {
            const auto xml = Text(reinterpret_cast<const char*>(b.data()), b.size()).substr(xmp.size());
            if (xml.find("hdrgm:") == Text::npos) continue;
            if (header.xmp || xml.find("<!DOCTYPE") != Text::npos || xml.find("<!--") != Text::npos) return false;
            if (primary) {
                if (!directory(xml, header.directoryLength, header.videoLength)) return false;
            } else if (!header.iso && !parseXmp(xml, header.metadata)) return false;
            header.xmp = true;
        }
    }
    return false;
}

inline bool locate(auto read, std::uint64_t size, Header& primary) {
    if (!inspect(read, primary, true) || primary.videoLength > size) return false;
    auto& range = primary.gain;
    const auto video = size - primary.videoLength;
    if (!range.offset) {
        if (!primary.directoryLength || primary.directoryLength > video) return false;
        range = {video - primary.directoryLength, primary.directoryLength};
    }
    if (range.offset < primary.scan + 4 || range.offset > size || range.length < 8 ||
        range.length > maxEncoded || range.length > size - range.offset ||
        (primary.directoryLength && primary.directoryLength != range.length)) return false;
    const auto boundary = read(range.offset - 2, 4);
    if (boundary.size() != 4 || be32(boundary) != 0xffd9ffd8u) return false;
    const auto end = read(range.offset + range.length - 2, 2);
    if (end.size() == 2 && be16(end) == 0xffd9) return true;
    // A motion-photo editor may remove one XMP segment without reducing
    // either map length. Trust the independent video extent only at EOI+ftyp.
    if (primary.videoLength < 8 || video < range.offset + 8 || video >= range.offset + range.length ||
        range.offset + range.length - video > 65537) return false;
    const auto junction = read(video - 2, 10);
    if (junction.size() != 10 || be16(junction) != 0xffd9 || std::memcmp(junction.data() + 6, "ftyp", 4))
        return false;
    range.length = video - range.offset;
    return true;
}

struct BaseColor {
    std::array<std::array<float, 256>, 3> transfer;
    std::array<std::array<float, 3>, 3> rgb{};

    bool configure(Bytes icc) {
        if (icc.empty()) {
            for (size_t c = 0; c < 3; ++c) {
                rgb[c][c] = 1;
                for (unsigned i = 0; i < 256; ++i) transfer[c][i] = srgbToLinear(i / 255.f);
            }
            return true;
        }
#ifdef IPPVIEW_LCMS
        const std::unique_ptr<void, decltype(&cmsCloseProfile)> profile(
            cmsOpenProfileFromMem(icc.data(), static_cast<cmsUInt32Number>(icc.size())), cmsCloseProfile);
        if (!profile || cmsGetColorSpace(profile.get()) != cmsSigRgbData || !cmsIsMatrixShaper(profile.get()))
            return false;
        constexpr cmsTagSignature trc[]{cmsSigRedTRCTag, cmsSigGreenTRCTag, cmsSigBlueTRCTag};
        constexpr cmsTagSignature xyz[]{cmsSigRedColorantTag, cmsSigGreenColorantTag, cmsSigBlueColorantTag};
        for (unsigned c = 0; c < 3; ++c) {
            const auto* curve = static_cast<const cmsToneCurve*>(cmsReadTag(profile.get(), trc[c]));
            const auto* p = static_cast<const cmsCIEXYZ*>(cmsReadTag(profile.get(), xyz[c]));
            if (!curve || !p) return false;
            for (unsigned i = 0; i < 256; ++i) {
                const float v = cmsEvalToneCurveFloat(curve, i / 255.f);
                if (!(v >= 0 && v <= 1.01f)) return false;
                transfer[c][i] = v;
            }
            // ICC PCS (XYZ D50) -> linear sRGB after per-channel gain.
            rgb[c] = {static_cast<float>( 3.1338561 * p->X - 1.6168667 * p->Y - 0.4906146 * p->Z),
                      static_cast<float>(-0.9787684 * p->X + 1.9161415 * p->Y + 0.0334540 * p->Z),
                      static_cast<float>( 0.0719453 * p->X - 0.2289914 * p->Y + 1.4052427 * p->Z)};
            for (auto v : rgb[c]) if (!(std::abs(v) <= 8)) return false;
        }
        return true;
#else
        return false;
#endif
    }
};

// Keep the map phase in original (pre-EXIF) image coordinates. Neighbouring
// crops use exactly the same pair of source samples at every shared pixel.
struct Axis {
    unsigned first, second;
    float fraction;
};

inline Axis sample(unsigned index, unsigned output, unsigned origin, unsigned span, unsigned source, unsigned map) {
    const double position = ((index + .5) * span / output + origin) * map / source - .5;
    const auto x = std::clamp(position, 0., static_cast<double>(map - 1));
    const unsigned first = static_cast<unsigned>(x);
    return {first, std::min(first + 1, map - 1), static_cast<float>(x - first)};
}

inline IppViewStreamRegion gainCrop(const PixelBuffer& base, const IppViewStreamRegion& area, const Header& map) {
    const auto x = [&](unsigned i) { return sample(i, base.width, area.x, area.width, area.source_width, map.width); };
    const auto y = [&](unsigned i) { return sample(i, base.height, area.y, area.height, area.source_height, map.height); };
    const unsigned left = x(0).first, top = y(0).first;
    return {map.width, map.height, left, top, x(base.width - 1).second - left + 1,
            y(base.height - 1).second - top + 1};
}

inline std::shared_ptr<const LinearPixels> reconstruct(const PixelBuffer& base, const PixelBuffer& map,
        const IppViewStreamRegion& area, const IppViewStreamRegion& crop, const Metadata& metadata,
        const BaseColor& color, auto cancelled) {
    if (map.bgra.empty() || map.width != crop.width || map.height != crop.height || cancelled()) return {};
    auto result = std::make_shared<LinearPixels>();
    result->width = base.width;
    result->height = base.height;
    result->hdr = true;
    result->rgba.resize(static_cast<size_t>(base.width) * base.height * 4);
    std::vector<Axis> columns(base.width);
    for (unsigned x = 0; x < base.width; ++x) {
        auto& column = columns[x];
        column = sample(x, base.width, area.x, area.width, area.source_width, crop.source_width);
        if (column.first < crop.x || column.second >= crop.x + map.width) return {};
        column.first -= crop.x;
        column.second -= crop.x;
    }
    // Reconstruct at full headroom. The renderer adapts these absolute scRGB
    // samples to the current monitor, including after a monitor change.
    std::array<std::array<float, 257>, 3> boost;
    for (unsigned c = 0; c < 3; ++c) {
        const auto& p = metadata.channels[c];
        for (unsigned i = 0; i <= 255; ++i)
            boost[c][i] = std::exp2(p.low + (p.high - p.low) * std::pow(i / 255.f, 1.f / p.gamma));
        boost[c][256] = boost[c][255];
    }
    for (unsigned y = 0; y < base.height; ++y) {
        if (cancelled()) return {};
        const auto row = sample(y, base.height, area.y, area.height, area.source_height, crop.source_height);
        if (row.first < crop.y || row.second >= crop.y + map.height) return {};
        const auto* a = map.bgra.data() + static_cast<size_t>(row.first - crop.y) * map.width * 4;
        const auto* b = map.bgra.data() + static_cast<size_t>(row.second - crop.y) * map.width * 4;
        for (unsigned x = 0; x < base.width; ++x) {
            const auto index = static_cast<size_t>(y) * base.width + x;
            const auto* pixel = base.bgra.data() + index * 4;
            const auto column = columns[x];
            std::array<float, 3> hdr{};
            for (unsigned c = 0; c < 3; ++c) {
                const unsigned left = column.first * 4 + 2 - c, right = column.second * 4 + 2 - c;
                const float top = a[left] + (a[right] - a[left]) * column.fraction;
                const float bottom = b[left] + (b[right] - b[left]) * column.fraction;
                const float v = std::clamp(top + (bottom - top) * row.fraction, 0.f, 255.f);
                const auto i = static_cast<unsigned>(v);
                const float gain = boost[c][i] + (boost[c][i + 1] - boost[c][i]) * (v - i);
                const auto& p = metadata.channels[c];
                hdr[c] = ((color.transfer[c][pixel[2 - c]] + p.offsetSdr) * gain - p.offsetHdr) * (203.f / 80);
            }
            std::array<float, 3> rgb{};
            for (unsigned c = 0; c < 3; ++c)
                rgb[c] = hdr[0] * color.rgb[0][c] + hdr[1] * color.rgb[1][c] + hdr[2] * color.rgb[2][c];
            storeLinear(*result, index, rgb, 1);
        }
    }
    return result;
}

} // namespace ippview::jpeg_gain
