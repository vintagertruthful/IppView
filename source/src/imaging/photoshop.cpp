#include "photoshop.h"
#ifdef IPPVIEW_LAYER_TOOL
#include "photoshop_layers.h"
#endif
#include "compatible_input.h"
#include "compatible_pixels.h"
#include "linear_color.h"
#include "sdr_color.h"
#include "win_handle.h"

#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <ranges>
#ifdef IPPVIEW_EXTENDED_CODECS
#include "decoder.hpp"
#endif
#ifdef IPPVIEW_LCMS
#include <lcms2.h>
#endif
#ifdef IPPVIEW_STREAM_CODECS
#include <zlib.h>
#endif

namespace ippview {
namespace {
using namespace compatible;

auto cancellationCheck(const std::atomic<std::uint64_t>& latest, std::uint64_t generation) {
    return [&latest, generation] { return latest.load(std::memory_order_relaxed) != generation; };
}

bool unpackBits(Input in, std::span<std::uint8_t> row) {
    while (!row.empty() && in.valid && !in.rest.empty()) {
        const auto kind = in.byte();
        if (kind == 128) continue;
        const auto count = kind < 128 ? kind + 1 : 257 - kind;
        if (count > row.size()) return false;
        if (kind < 128) {
            const auto bytes = in.take(count);
            std::copy(bytes.begin(), bytes.end(), row.begin());
        } else {
            std::fill_n(row.begin(), count, static_cast<std::uint8_t>(in.byte()));
        }
        row = row.subspan(count);
    }
    return in.valid && row.empty() && std::ranges::all_of(in.rest, [](auto b) { return b == 128; });
}

// Map only the local input. Skipping a multi-gigabyte layer section costs no
// corresponding heap buffer. Archive members already own their verified bytes.
struct PhotoshopFile {
    std::unique_ptr<void, decltype(&UnmapViewOfFile)> view{nullptr, UnmapViewOfFile};
    Bytes open(const std::filesystem::path& path) {
        auto file = takeHandle(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
        LARGE_INTEGER size{};
        if (!file || !GetFileSizeEx(file.get(), &size) || size.QuadPart < 26) return {};
        auto mapping = takeHandle(CreateFileMappingW(file.get(), nullptr, PAGE_READONLY, 0, 0, nullptr));
        if (!mapping) return {};
        view.reset(MapViewOfFile(mapping.get(), FILE_MAP_READ, 0, 0, 0));
        if (!view) return {};
        return {static_cast<const std::uint8_t*>(view.get()), static_cast<size_t>(size.QuadPart)};
    }
};

struct PhotoshopDocument {
    PhotoshopInfo info;
    unsigned width{}, height{};
    Bytes palette, profile, transparency, thumbnail, legacyThumbnail, records, composite;
    bool realMerged{true}, mergedAlpha{};

    unsigned lengthBytes() const { return info.version == 1 ? 4 : 8; }

    // In PSB, selected additional-information keys use 64-bit lengths even
    // with the 8BIM signature, both inside a layer and after the global mask.
    static unsigned blockLengthBytes(unsigned lengthBytes, std::string_view key) {
        constexpr std::string_view wideKeys[]{
            "LMsk", "Lr16", "Lr32", "Layr", "Mt16", "Mt32", "Mtrn", "Alph", "FMsk", "lnk2", "FEid", "FXid", "PxSD"
        };
        return lengthBytes == 8 && std::ranges::find(wideKeys, key) != std::end(wideKeys) ? 8u : 4u;
    }

    // Adobe Photoshop File Formats, image resource blocks. A Pascal name and
    // each payload are padded separately to even length.
    void resources(Input src) {
        for (unsigned n = 0; n < 65536 && src.valid && src.rest.size() >= 12; ++n) {
            if (!src.tag("8BIM")) break;
            const auto id = src.be(2);
            const auto name = src.byte();
            src.take(name | 1u);
            const auto data = src.take(src.be(4));
            if (!src.valid) break;
            switch (id) {
            case 1005:
                if (data.size() >= 16) {
                    info.dpiX = static_cast<std::uint16_t>(Input{data}.be(2));
                    info.dpiY = static_cast<std::uint16_t>(Input{data.subspan(8)}.be(2));
                }
                break;
            case 1033: legacyThumbnail = data; break;
            case 1036: thumbnail = data; break;
            case 1039: profile = data; break;
            case 1047: transparency = data; break;
            case 1057: if (data.size() >= 5) realMerged = data[4] != 0; break;
            }
            src.take(data.size() & 1);
        }
    }

    void layerInfo(Input section) {
        // A negative signed layer count marks the first extra channel as
        // transparency. Other channels may be spot colors or saved selections.
        const auto recordList = [&](Bytes data) {
            if (data.size() < 2) return;
            const auto count = std::bit_cast<std::int16_t>(static_cast<std::uint16_t>(Input{data}.be(2)));
            info.layers = static_cast<std::uint16_t>(std::abs(static_cast<int>(count)));
            mergedAlpha |= count < 0;
            records = data.subspan(2);
        };
        recordList(section.take(section.be(lengthBytes())));
        section.take(section.be(4)); // Global layer mask.
        const auto layerKey = info.bits == 16 ? "Lr16" : info.bits == 32 ? "Lr32" : "Layr";
        const auto alphaKey = info.bits == 16 ? "Mt16" : info.bits == 32 ? "Mt32" : "Mtrn";
        for (unsigned n = 0; n < 65536 && section.valid && section.rest.size() >= 12; ++n) {
            const auto signature = text(section.take(4));
            if (signature != "8BIM" && signature != "8B64") break;
            const auto key = text(section.take(4));
            const auto data = section.take(section.be(blockLengthBytes(lengthBytes(), key)));
            if (!section.valid) break;
            if (key == layerKey) recordList(data);
            if (key == alphaKey && data.empty()) mergedAlpha = true;
            section.take((4 - (data.size() & 3)) & 3);
        }
    }

    bool header(Input& in) {
        if (!in.tag("8BPS")) return false;
        info.version = static_cast<std::uint16_t>(in.be(2));
        if (info.version != 1 && info.version != 2) return false;
        in.take(6);
        info.channels = static_cast<std::uint16_t>(in.be(2));
        height = static_cast<unsigned>(in.be(4));
        width = static_cast<unsigned>(in.be(4));
        info.bits = static_cast<std::uint16_t>(in.be(2));
        info.mode = static_cast<std::uint16_t>(in.be(2));
        const unsigned limit = info.version == 1 ? 30000 : 300000;
        if (!in.valid || !width || !height || width > limit || height > limit ||
            !info.channels || info.channels > 56 ||
            (info.bits != 1 && info.bits != 8 && info.bits != 16 && info.bits != 32)) return false;
        return true;
    }

    bool parse(Input in, bool thumbnailOnly) {
        if (!header(in)) return false;
        palette = in.take(in.be(4));
        resources({in.take(in.be(4))});
        if (!in.valid || thumbnailOnly) return in.valid;
        const auto section = in.take(in.be(lengthBytes()));
        if (in.valid) {
            layerInfo({section});
            if (in.rest.size() >= 2) {
                info.compression = static_cast<std::uint16_t>(in.be(2));
                composite = in.rest;
            }
        }
        return true; // An intact thumbnail can survive a missing tail.
    }
};

#ifdef IPPVIEW_STREAM_CODECS
struct PhotoshopZip {
    z_stream stream{};
    bool initialized{}, ended{};
    ~PhotoshopZip() { if (initialized) inflateEnd(&stream); }
    bool open(Bytes bytes) {
        if (bytes.empty() || bytes.size() > std::numeric_limits<uInt>::max()) return false;
        stream.next_in = const_cast<Bytef*>(bytes.data());
        stream.avail_in = static_cast<uInt>(bytes.size());
        initialized = inflateInit(&stream) == Z_OK;
        return initialized;
    }
    bool row(std::span<std::uint8_t> bytes) {
        if (ended) return false;
        stream.next_out = bytes.data();
        stream.avail_out = static_cast<uInt>(bytes.size());
        const auto result = inflate(&stream, Z_NO_FLUSH);
        ended = result == Z_STREAM_END;
        return (result == Z_OK || ended) && stream.avail_out == 0;
    }
    bool finish() {
        if (ended) return true;
        std::uint8_t extra{};
        stream.next_out = &extra;
        stream.avail_out = 1;
        return inflate(&stream, Z_FINISH) == Z_STREAM_END && stream.avail_out == 1;
    }
};
#endif

#include "photoshop_composite.inc"
#include "photoshop_layers.inc"

#ifdef IPPVIEW_LAYER_TOOL
} // namespace
#include "photoshop_layer_tool.inc"
#else
bool thumbnailPixels(Bytes resource, bool legacy, const DecodeRequest& request,
                     const std::atomic<std::uint64_t>& latest, Image& image) {
    Input in{resource};
    const auto format = in.be(4);
    const auto w = static_cast<unsigned>(in.be(4)), h = static_cast<unsigned>(in.be(4));
    const auto stride = in.be(4), uncompressed = in.be(4), length = in.be(4);
    if (!w || !h || w > 4096 || h > 4096 || std::uint64_t{w} * h > previewByteLimit / 4 ||
        in.be(2) != 24 || in.be(2) != 1 || !in.valid) return false;
    CompatiblePixels pixels;
    if (format == 0) {
        if (stride != ((w * 3u + 3) & ~3u) || stride * h != uncompressed ||
            (length && length != uncompressed) || uncompressed > in.rest.size() || !pixels.resize(w, h)) return false;
        for (unsigned y = 0; y < h; ++y) {
            const auto row = in.take(stride);
            for (unsigned x = 0; x < w; ++x)
                pixels.put(y * w + x, row[x * 3], row[x * 3 + 1], row[x * 3 + 2]);
        }
    } else if (format == 1) {
#ifdef IPPVIEW_EXTENDED_CODECS
        const auto jpeg = in.take(length);
        const m1::Request job{.limit = 32u << 20, .latest = &latest, .generation = request.generation};
        m1::Image decoded;
        if (!in.valid || jpeg.empty() || jpeg.size() > previewByteLimit ||
            m1::jpeg(jpeg, job, decoded) != m1::Error::ok || decoded.width != w || decoded.height != h) return false;
        pixels.w = w;
        pixels.h = h;
        pixels.bgra = std::move(decoded.bgra);
#else
        return false;
#endif
    } else return false;
    if (legacy) {
        // Photoshop 4 resource 1033 stores BGR, including JPEG thumbnails.
        for (size_t j = 0; j < pixels.bgra.size(); j += 4) std::swap(pixels.bgra[j], pixels.bgra[j + 2]);
    }
    if (latest.load(std::memory_order_relaxed) != request.generation ||
        !finishCompatiblePicture(pixels, request, image, {}, L"IppView PSD/PSB (embedded thumbnail)")) return false;
    image.photoshopSource = PhotoshopSource::Thumbnail;
    return true;
}
} // namespace

bool readPhotoshop(const DecodeRequest& request, const std::atomic<std::uint64_t>& latest, Image& image,
                   Bytes memory, std::optional<PixelAlpha> full) {
    const auto cancelled = cancellationCheck(latest, request.generation);
    if (cancelled() || request.page) return false;
    PhotoshopFile file;
    const auto bytes = memory.empty() ? file.open(request.path) : memory;
    PhotoshopDocument doc;
    if (!doc.parse({bytes}, request.photoshopQuickOnly) || cancelled()) return false;
    image.photoshopInfo = doc.info;
    image.documentWidth = doc.width;
    image.documentHeight = doc.height;
    const auto thumbnail = [&] {
        return !full && !cancelled() &&
            (thumbnailPixels(doc.thumbnail, false, request, latest, image) ||
             thumbnailPixels(doc.legacyThumbnail, true, request, latest, image));
    };
    if (request.photoshopQuickOnly) return thumbnail();
    if (!full && request.speculative && request.maxWidth <= 256 && request.maxHeight <= 160 && thumbnail())
        return true;

    CompatiblePixels pixels;
    const ImageRegion canvas{0, 0, doc.width, doc.height};
    const bool merged = doc.realMerged && photoshop(doc, canvas, request, pixels, full.has_value(), cancelled);
    if (!merged) {
        pixels = {};
        // First open also precedes chapter detection. A layered PSB without a
        // composite must be able to reach the reader without a full-size canvas.
        const bool sample = !full && request.maxWidth && request.maxHeight &&
                            (request.thumbnail || std::uint64_t{doc.width} * doc.height > compatiblePixelLimit);
        DecodeRequest preview;
        if (sample) {
            const auto size = previewSize(doc.width, doc.height, request.maxWidth, request.maxHeight);
            preview.maxWidth = size.first;
            preview.maxHeight = size.second;
        }
        if (cancelled() || !photoshopLayers(doc, canvas, pixels, cancelled, sample ? &preview : nullptr))
            return thumbnail();
    }
    const bool scaled = pixels.w != doc.width || pixels.h != doc.height;
    const auto backend = merged ? L"IppView PSD/PSB" : L"IppView PSD/PSB (raster layers)";
    if (cancelled() || (scaled && full)) return false;
    if (!finishCompatiblePicture(pixels, request, image, full, backend)) return thumbnail();
    image.photoshopInfo.whiteMatte = doc.info.whiteMatte;
    const auto& linear = image.preview.linear;
    if (!full && (image.preview.width < doc.width || image.preview.height < doc.height ||
                  (linear && (linear->width < doc.width || linear->height < doc.height))))
        image.regionDecoder = RegionDecoder::Photoshop;
    image.photoshopSource = merged ? PhotoshopSource::Composite : PhotoshopSource::Layers;
    if (scaled) {
        image.width = doc.width;
        image.height = doc.height;
        image.scaledOnly = true;
    }
    return !cancelled();
}

void inspectPhotoshopPage(Bytes header, RegionRequest& page) {
    Input input{header};
    PhotoshopDocument doc;
    if (!doc.header(input)) return;
    page.decoder = RegionDecoder::Photoshop;
    page.photoshopWebtoon = true;
    page.width = doc.width;
    page.height = doc.height;
}

static RegionResult decodePhotoshopRegion(const RegionRequest& request, const std::atomic<std::uint64_t>& latest) {
    const auto cancelled = cancellationCheck(latest, request.generation);
    if (cancelled() || request.page || request.archiveTemp) return {};
    PhotoshopFile file;
    const auto bytes = request.archiveData ? Bytes{*request.archiveData} : file.open(request.path);
    PhotoshopDocument doc;
    if (bytes.size() != request.fileBytes || !doc.parse({bytes}, false) ||
        doc.width != request.width || doc.height != request.height || cancelled()) return {};

    DecodeRequest settings{.maxWidth = request.outputWidth, .maxHeight = request.outputHeight,
                           .generation = request.generation, .embeddedIcc = request.embeddedIcc,
                           .advancedColor = request.advancedColor, .exactPreviewSize = true};
    CompatiblePixels pixels;
    // The first real chapter tile chooses a pixel source. Keep it and the matte
    // decision for subsequent crops, including after an archive member eviction.
    RegionResult result;
    const bool choose = request.photoshopWebtoon && request.photoshopSource == PhotoshopSource::None;
    if (choose || request.photoshopSource == PhotoshopSource::Composite) {
        const auto matte = choose ? std::optional<bool>{} : std::optional{request.photoshopWhiteMatte};
        if (doc.realMerged && photoshop(doc, request.region, settings, pixels, false, cancelled, matte,
                                        request.photoshopWebtoon)) {
            result.photoshopSource = PhotoshopSource::Composite;
            result.photoshopWhiteMatte = doc.info.whiteMatte;
        }
    }
    if (result.photoshopSource == PhotoshopSource::None) {
        if (cancelled() || (!choose && request.photoshopSource != PhotoshopSource::Layers)) return {};
        pixels = {};
        if (!photoshopLayers(doc, request.region, pixels, cancelled,
                             request.photoshopWebtoon ? &settings : nullptr)) return {};
        result.photoshopSource = PhotoshopSource::Layers;
    }
    if (cancelled()) return {};
    if (!pixels.alpha && pixels.icc.empty() && pixels.format == GUID_WICPixelFormat32bppBGRA &&
        pixels.w == request.outputWidth && pixels.h == request.outputHeight) {
        result.pixels = {pixels.w, pixels.h, std::move(pixels.bgra), std::move(pixels.linear)};
        return result;
    }

    Image image;
    if (!copyExternalPixels({pixels.bgra.data(), pixels.w, pixels.h, pixels.w * 4, pixels.format, pixels.icc},
                            settings, image, {}, true) || cancelled()) return {};
    if (pixels.linear) image.preview.linear = std::move(pixels.linear);
    result.pixels = std::move(image.preview);
    return result;
}

// As in the retained IppStill pan path, only native SDR samples share a
// sampling grid. A vertical overlap leaves exactly one new strip to decode.
RegionResult readPhotoshopRegion(const RegionRequest& request, const std::atomic<std::uint64_t>& latest) {
    const auto& area = request.region;
    const auto& prior = request.previousRegion;
    const auto& old = request.previousPixels;
    const auto top = std::max(area.y, prior.y);
    const auto bottom = std::min(area.y + area.height, prior.y + prior.height);
    const size_t stride = size_t{area.width} * 4;
    if (!old || request.advancedColor || request.photoshopWebtoon || old->linear ||
        old->alpha != PixelAlpha::Premultiplied || old->width != prior.width || old->height != prior.height ||
        area.width != request.outputWidth || area.height != request.outputHeight ||
        area.x != prior.x || area.width != prior.width || old->bgra.size() != stride * prior.height ||
        bottom <= top || (top > area.y && bottom < area.y + area.height) || bottom - top == area.height)
        return decodePhotoshopRegion(request, latest);

    auto strip = request;
    strip.region.y = top == area.y ? bottom : area.y;
    strip.outputHeight = strip.region.height = area.height - (bottom - top);
    auto result = decodePhotoshopRegion(strip, latest);
    const auto& fresh = result.pixels;
    if (latest.load(std::memory_order_relaxed) != request.generation) return {};
    if (fresh.bgra.empty()) return {};
    if (fresh.linear || fresh.alpha != old->alpha || fresh.width != area.width || fresh.height != strip.outputHeight ||
        fresh.bgra.size() != stride * strip.outputHeight) return decodePhotoshopRegion(request, latest);
    PixelBuffer pixels{area.width, area.height};
    pixels.bgra.resize(stride * area.height);
    std::memcpy(pixels.bgra.data() + stride * (top - area.y), old->bgra.data() + stride * (top - prior.y),
                stride * (bottom - top));
    std::memcpy(pixels.bgra.data() + stride * (strip.region.y - area.y), fresh.bgra.data(), fresh.bgra.size());
    result.pixels = std::move(pixels);
    return result;
}
#endif
} // namespace ippview
