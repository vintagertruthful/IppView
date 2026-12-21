#include "compatible_pixels.h"
#include "codec_loader.h"
#include "sdr_color.h"
#include "linear_color.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <openjpeg.h>
#include <zlib.h>

#define TINYEXR_USE_MINIZ 0
#define TINYEXR_IMPLEMENTATION
#include <tinyexr.h>

#define STBI_ONLY_HDR
#define STBI_NO_STDIO
#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>

namespace ippview {
namespace {

struct Jpeg2000Input {
    std::span<const std::uint8_t> bytes;
    size_t at{};
};

unsigned sample(const opj_image_comp_t& component, unsigned x, unsigned y) {
    const auto cx = std::clamp(x / component.dx, component.x0, component.x0 + component.w - 1) - component.x0;
    const auto cy = std::clamp(y / component.dy, component.y0, component.y0 + component.h - 1) - component.y0;
    const int bias = component.sgnd ? 1 << (component.prec - 1) : 0;
    const int maximum = (1 << component.prec) - 1;
    const auto raw = static_cast<std::int64_t>(component.data[static_cast<size_t>(cy) * component.w + cx]) + bias;
    const auto value = static_cast<unsigned>(std::clamp(raw, std::int64_t{0}, static_cast<std::int64_t>(maximum)));
    return (value * 65535u + maximum / 2) / maximum;
}

unsigned displayByte(float value) {
    return static_cast<unsigned>(std::lround(std::clamp(value, 0.0f, 1.0f) * 255));
}

void floatPixel(CompatiblePixels& out, size_t i, float r, float g, float b, float a, bool map) {
    if (!std::isfinite(r)) r = 0;
    if (!std::isfinite(g)) g = 0;
    if (!std::isfinite(b)) b = 0;
    if (!std::isfinite(a)) a = 0;
    if (map) {
        std::uint8_t rgb[3];
        SdrColorTransform::sceneLinear(r, g, b, rgb);
        out.put(i, rgb[0], rgb[1], rgb[2], displayByte(a));
    } else {
        out.put(i, displayByte(r), displayByte(g), displayByte(b), displayByte(a));
    }
}

bool readExr(std::span<const std::uint8_t> bytes, const DecodeRequest& request, CompatiblePixels& out) {
    EXRVersion version{};
    if (ParseEXRVersionFromMemory(&version, bytes.data(), bytes.size()) != TINYEXR_SUCCESS ||
        version.multipart || version.non_image) return false;
    struct Header {
        EXRHeader value;
        Header() { InitEXRHeader(&value); }
        ~Header() { FreeEXRHeader(&value); }
    } header;
    auto& h = header.value;
    if (ParseEXRHeaderFromMemory(&h, &version, bytes.data(), bytes.size(), nullptr) != TINYEXR_SUCCESS) return false;
    const auto w = static_cast<std::int64_t>(h.data_window.max_x) - h.data_window.min_x + 1;
    const auto height = static_cast<std::int64_t>(h.data_window.max_y) - h.data_window.min_y + 1;
    constexpr std::int64_t pixelLimit = 30'000'000;
    if (w <= 0 || height <= 0 || w > 32768 || height > 32768 || w * height > pixelLimit ||
        h.num_channels <= 0 || h.num_channels > 4 ||
        (h.tiled && (h.tile_level_mode != 0 || h.tile_size_x <= 0 || h.tile_size_y <= 0 ||
                     h.tile_size_x > 2048 || h.tile_size_y > 2048)))
        return false;
    std::array<int, 4> channels{-1, -1, -1, -1};
    for (int c = 0; c < h.num_channels; ++c) {
        if (h.channels[c].x_sampling != 1 || h.channels[c].y_sampling != 1) return false;
        if (h.pixel_types[c] == TINYEXR_PIXELTYPE_HALF) h.requested_pixel_types[c] = TINYEXR_PIXELTYPE_FLOAT;
        else if (h.pixel_types[c] != TINYEXR_PIXELTYPE_FLOAT) return false;
        const std::string_view name(h.channels[c].name);
        if (name == "R" || name == "Y") channels[0] = c;
        else if (name == "G") channels[1] = c;
        else if (name == "B") channels[2] = c;
        else if (name == "A") channels[3] = c;
    }
    if (channels[0] < 0) return false;
    if (h.num_channels <= 2 && channels[1] < 0 && channels[2] < 0) channels[1] = channels[2] = channels[0];
    if (channels[1] < 0 || channels[2] < 0) return false;
    struct Raster {
        EXRImage value;
        Raster() { InitEXRImage(&value); }
        ~Raster() { FreeEXRImage(&value); }
    } raster;
    if (LoadEXRImageFromMemory(&raster.value, &h, bytes.data(), bytes.size(), nullptr) != TINYEXR_SUCCESS ||
        raster.value.width != w || raster.value.height != height ||
        !out.resize(static_cast<unsigned>(w), static_cast<unsigned>(height))) return false;
    const auto write = [&](unsigned char** planes, unsigned x, unsigned y, unsigned stride, unsigned width,
                           unsigned rows) {
        const auto* red = reinterpret_cast<const float*>(planes[channels[0]]);
        const auto* green = reinterpret_cast<const float*>(planes[channels[1]]);
        const auto* blue = reinterpret_cast<const float*>(planes[channels[2]]);
        const auto* alpha = channels[3] < 0 ? nullptr : reinterpret_cast<const float*>(planes[channels[3]]);
        for (unsigned row = 0; row < rows; ++row) {
            for (unsigned col = 0; col < width; ++col) {
                const auto i = static_cast<size_t>(row) * stride + col;
                const auto j = static_cast<size_t>(y + row) * out.w + x + col;
                const float a = alpha ? alpha[i] : 1.0f;
                const float unassociate = alpha && a > 0.0f ? 1.0f / a : 1.0f;
                floatPixel(out, j, red[i] * unassociate, green[i] * unassociate, blue[i] * unassociate, a,
                           request.embeddedIcc);
            }
        }
    };
    if (raster.value.tiles) {
        for (int i = 0; i < raster.value.num_tiles; ++i) {
            const auto& tile = raster.value.tiles[i];
            const auto x = static_cast<std::int64_t>(tile.offset_x) * h.tile_size_x;
            const auto y = static_cast<std::int64_t>(tile.offset_y) * h.tile_size_y;
            if (!tile.images || x < 0 || y < 0 || tile.width <= 0 || tile.height <= 0 ||
                x + tile.width > w || y + tile.height > height) return false;
            write(tile.images, static_cast<unsigned>(x), static_cast<unsigned>(y), h.tile_size_x,
                  tile.width, tile.height);
        }
    } else if (raster.value.images) {
        write(raster.value.images, 0, 0, out.w, out.w, out.h);
    } else {
        return false;
    }
    if (request.advancedColor && request.embeddedIcc) {
        float white = 203;
        for (int i = 0; i < h.num_custom_attributes; ++i) {
            const auto& attr = h.custom_attributes[i];
            if (std::string_view(attr.name) != "whiteLuminance" || attr.size != sizeof(float)) continue;
            float nits{};
            std::memcpy(&nits, attr.value, sizeof(nits));
            if (std::isfinite(nits) && nits > 0 && nits <= 10000) white = nits;
        }
        const unsigned across = h.tiled ? (out.w + h.tile_size_x - 1) / h.tile_size_x : 0;
        std::vector<const EXRTile*> tiles;
        if (raster.value.tiles) {
            const unsigned down = (out.h + h.tile_size_y - 1) / h.tile_size_y;
            if (static_cast<std::uint64_t>(across) * down > 1'000'000) return true;
            tiles.resize(static_cast<size_t>(across) * down);
            for (int i = 0; i < raster.value.num_tiles; ++i) {
                const auto& tile = raster.value.tiles[i];
                tiles[static_cast<size_t>(tile.offset_y) * across + tile.offset_x] = &tile;
            }
        }
        out.linear = makeLinearPreview(out.w, out.h, 1, request, true, [&](unsigned x, unsigned y) {
            const auto tile = tiles.empty() ? nullptr : tiles[static_cast<size_t>(y / h.tile_size_y) * across + x / h.tile_size_x];
            auto* planes = tile ? tile->images : raster.value.images;
            if (!planes) return std::array<float, 4>{};
            const auto at = tile ? static_cast<size_t>(y % h.tile_size_y) * h.tile_size_x + x % h.tile_size_x
                                 : static_cast<size_t>(y) * out.w + x;
            const auto channel = [&](unsigned c) { return reinterpret_cast<const float*>(planes[channels[c]])[at]; };
            const float alpha = channels[3] < 0 ? 1.f : channel(3);
            const float scale = alpha > 0 ? white / (80 * alpha) : 0;
            return std::array{channel(0) * scale, channel(1) * scale, channel(2) * scale, alpha};
        });
    }
    return true;
}

} // namespace

bool readJpeg2000(std::span<const std::uint8_t> bytes, CompatiblePixels& out, std::wstring& error) {
#ifdef IPPVIEW_SIDECAR_OPENJPEG
    if (!prepareExtendedCodecs()) return false;
#endif
    static constexpr std::array<std::uint8_t, 12> jp2{0, 0, 0, 12, 'j', 'P', ' ', ' ', 13, 10, 135, 10};
    const bool container = bytes.size() >= jp2.size() && std::equal(jp2.begin(), jp2.end(), bytes.begin());
    if (!container && (bytes.size() < 4 || bytes[0] != 255 || bytes[1] != 79)) return false;
    const std::unique_ptr<opj_codec_t, decltype(&opj_destroy_codec)> codec(
        opj_create_decompress(container ? OPJ_CODEC_JP2 : OPJ_CODEC_J2K), opj_destroy_codec);
    const std::unique_ptr<opj_stream_t, decltype(&opj_stream_destroy)> stream(
        opj_stream_default_create(OPJ_TRUE), opj_stream_destroy);
    if (!codec || !stream) return false;
    opj_dparameters_t params{};
    opj_set_default_decoder_parameters(&params);
    if (!opj_setup_decoder(codec.get(), &params) || !opj_decoder_set_strict_mode(codec.get(), OPJ_TRUE)) return false;
    Jpeg2000Input input{bytes};
    opj_stream_set_user_data(stream.get(), &input, nullptr);
    opj_stream_set_user_data_length(stream.get(), bytes.size());
    opj_stream_set_read_function(stream.get(), [](void* buffer, OPJ_SIZE_T count, void* user) -> OPJ_SIZE_T {
        auto& in = *static_cast<Jpeg2000Input*>(user);
        const size_t got = std::min(static_cast<size_t>(count), in.bytes.size() - in.at);
        if (!got) return static_cast<OPJ_SIZE_T>(-1);
        std::memcpy(buffer, in.bytes.data() + in.at, got);
        in.at += got;
        return got;
    });
    opj_stream_set_seek_function(stream.get(), [](OPJ_OFF_T position, void* user) -> OPJ_BOOL {
        auto& in = *static_cast<Jpeg2000Input*>(user);
        if (position < 0 || static_cast<std::uint64_t>(position) > in.bytes.size()) return OPJ_FALSE;
        in.at = static_cast<size_t>(position);
        return OPJ_TRUE;
    });
    opj_stream_set_skip_function(stream.get(), [](OPJ_OFF_T delta, void* user) -> OPJ_OFF_T {
        auto& in = *static_cast<Jpeg2000Input*>(user);
        if (delta < -static_cast<OPJ_OFF_T>(in.at) || delta > static_cast<OPJ_OFF_T>(in.bytes.size() - in.at))
            return -1;
        in.at = static_cast<size_t>(static_cast<OPJ_OFF_T>(in.at) + delta);
        return delta;
    });
    opj_image_t* raw = nullptr;
    const bool valid = opj_read_header(stream.get(), codec.get(), &raw) != 0;
    const std::unique_ptr<opj_image_t, decltype(&opj_image_destroy)> image(raw, opj_image_destroy);
    if (!valid || !image || !image->numcomps || image->numcomps > 4 || image->x1 <= image->x0 ||
        image->y1 <= image->y0) return false;
    const auto w = image->x1 - image->x0, h = image->y1 - image->y0;
    constexpr unsigned jp2PixelLimit = 40'000'000;
    if (w > 65535 || h > 65535 || static_cast<std::uint64_t>(w) * h > jp2PixelLimit ||
        !opj_decode(codec.get(), stream.get(), image.get()) || !opj_end_decompress(codec.get(), stream.get()) ||
        !image->numcomps || image->numcomps > 4) return false;
    for (unsigned c = 0; c < image->numcomps; ++c) {
        const auto& component = image->comps[c];
        if (!component.w || component.w > w || !component.h || component.h > h || !component.dx || !component.dy ||
            !component.prec || component.prec > 16 || !component.data ||
            component.x0 > UINT32_MAX - component.w || component.y0 > UINT32_MAX - component.h) return false;
    }
    if (image->color_space == OPJ_CLRSPC_CMYK) {
        error = L"暂不支持 CMYK 色彩的 JPEG 2000 图片。";
        return false;
    }
    if (image->color_space == OPJ_CLRSPC_EYCC || !out.resize(w, h)) return false;
    const bool gray = image->numcomps <= 2;
    const bool alpha = image->numcomps == 2 || (image->numcomps == 4 && (!container || image->comps[3].alpha));
    if (image->icc_profile_buf && image->icc_profile_len && image->icc_profile_len <= 4 * 1024 * 1024)
        out.icc.assign(image->icc_profile_buf, image->icc_profile_buf + image->icc_profile_len);
    for (unsigned y = 0; y < h; ++y) {
        for (unsigned x = 0; x < w; ++x) {
            const auto at = [&](unsigned c) { return sample(image->comps[c], x + image->x0, y + image->y0); };
            unsigned r = at(0), g = gray ? r : at(1), b = gray ? r : at(2);
            if (!gray && image->color_space == OPJ_CLRSPC_SYCC) {
                const float luma = static_cast<float>(r) / 65535;
                const float cb = (static_cast<float>(g) - 32768.0f) / 65535;
                const float cr = (static_cast<float>(b) - 32768.0f) / 65535;
                r = displayByte(luma + 1.402f * cr) * 257;
                g = displayByte(luma - 0.344136f * cb - 0.714136f * cr) * 257;
                b = displayByte(luma + 1.772f * cb) * 257;
            }
            const unsigned a = alpha ? at(image->numcomps - 1) : 65535;
            out.put(static_cast<size_t>(y) * w + x, (r + 128) / 257, (g + 128) / 257, (b + 128) / 257, (a + 128) / 257);
        }
    }
    return true;
}

bool readFloatImage(std::span<const std::uint8_t> bytes, bool exr, const DecodeRequest& request, CompatiblePixels& image) {
    image.managed = image.hdr = request.embeddedIcc;
    if (exr) return readExr(bytes, request, image);
    int w{}, h{}, channels{};
    const auto size = static_cast<int>(bytes.size());
    constexpr std::int64_t limit = 36'000'000;
    if (!stbi_is_hdr_from_memory(bytes.data(), size) || !stbi_info_from_memory(bytes.data(), size, &w, &h, &channels) ||
        w <= 0 || h <= 0 || static_cast<std::int64_t>(w) * h > limit) return false;
    const std::unique_ptr<float, decltype(&stbi_image_free)> raster(
        stbi_loadf_from_memory(bytes.data(), size, &w, &h, &channels, 3), stbi_image_free);
    if (!raster || !image.resize(w, h)) return false;
    const auto* input = raster.get();
    const auto count = static_cast<size_t>(w) * h;
    for (size_t i = 0; i < count; ++i, input += 3)
        floatPixel(image, i, input[0], input[1], input[2], 1.0f, request.embeddedIcc);
    if (request.embeddedIcc) image.linear = makeLinearPreview(w, h, 1, request, true, [&](unsigned x, unsigned y) {
        const auto* p = raster.get() + (static_cast<size_t>(y) * w + x) * 3;
        constexpr float scale = 203.f / 80;
        return std::array{p[0] * scale, p[1] * scale, p[2] * scale, 1.f};
    });
    return true;
}

} // namespace ippview
