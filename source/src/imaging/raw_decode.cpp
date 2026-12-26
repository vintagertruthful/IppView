#include "raw_decode.h"
#include "codec_loader.h"
#include "image.h"
#include "large_decode.h"
#include "native_rows.h"

#include <array>
#include <bit>
#include <cmath>
#include <string_view>
#include <libraw/libraw.h>

namespace ippview {
namespace {
struct RawApi {
    decltype(&libraw_init) init{};
    decltype(&libraw_close) close{};
    decltype(&libraw_set_progress_handler) progress{};
    decltype(&libraw_set_dataerror_handler) dataError{};
    decltype(&libraw_open_wfile) open{};
    decltype(&libraw_unpack) unpack{};
    decltype(&libraw_dcraw_process) process{};
};

RawApi loadRaw() {
    const auto module = loadCodecComponent(L"ippview-raw.dll");
    if (!module) return {};
    // Snapshot and release builds can share a version number but differ in structure layout.
    const auto version = std::bit_cast<decltype(&libraw_version)>(GetProcAddress(module, "libraw_version"));
    const char* release = version ? version() : nullptr;
    RawApi api;
    auto bind = [module](auto& target, const char* name) {
        target = std::bit_cast<std::remove_reference_t<decltype(target)>>(GetProcAddress(module, name));
        return target != nullptr;
    };
    if (release && std::string_view(release) == LIBRAW_VERSION_STR &&
        bind(api.init, "libraw_init") && bind(api.close, "libraw_close") &&
        bind(api.progress, "libraw_set_progress_handler") && bind(api.dataError, "libraw_set_dataerror_handler") &&
        bind(api.open, "libraw_open_wfile") && bind(api.unpack, "libraw_unpack") &&
        bind(api.process, "libraw_dcraw_process")) return api;
    FreeLibrary(module);
    return {};
}

struct DecodeState {
    const std::atomic<std::uint64_t>& latest;
    std::uint64_t generation;
    std::atomic<bool> damaged{};
    bool stopped() const {
        return latest.load(std::memory_order_relaxed) != generation || damaged.load(std::memory_order_relaxed);
    }
    static int progress(void* context, LibRaw_progress, int, int) {
        return static_cast<DecodeState*>(context)->stopped();
    }
    static void dataError(void* context, const char*, INT64) {
        static_cast<DecodeState*>(context)->damaged.store(true, std::memory_order_relaxed);
    }
};

constexpr size_t maxRawPixels = 64ull * 1024 * 1024;

bool fits(const libraw_image_sizes_t& size, bool fullSize) {
    const size_t sensor = size_t{size.raw_width} * size.raw_height;
    const size_t visible = size_t{size.width} * size.height;
    return sensor && sensor <= maxRawPixels && visible && visible <= maxRawPixels &&
           (!fullSize || visible <= fullPictureByteLimit / 4);
}

// dcraw_process leaves linear 16-bit values. Compute one white point on the source
// for both preview and export, then apply the sRGB transfer after area averaging.
bool makeCurve(const libraw_data_t& raw, const DecodeState& state, std::vector<std::uint8_t>& curve) {
    std::array<unsigned, 4096> histogram{};
    const unsigned width = raw.sizes.width, height = raw.sizes.height;
    unsigned samples = 0;
    for (unsigned y = 0; y < height; y += 4) {
        if (state.stopped()) return false;
        const auto* row = raw.image + size_t{y} * width;
        for (unsigned x = 0; x < width; x += 4) {
            const auto* p = row[x];
            const auto peak = raw.idata.colors == 1 ? p[0] : std::max({p[0], p[1], p[2]});
            ++histogram[peak >> 4];
            ++samples;
        }
    }
    unsigned bin = 4095, above = 0;
    while (bin > 511 && (above += histogram[bin]) <= samples / 100) --bin;
    const double white = bin * 16 + 15;
    curve.resize(65536);
    for (size_t i = 0; i < curve.size(); ++i) {
        const double v = std::min(1.0, static_cast<double>(i) / white);
        const double srgb = v <= 0.0031308 ? 12.92 * v : 1.055 * std::pow(v, 1.0 / 2.4) - 0.055;
        curve[i] = static_cast<std::uint8_t>(255 * srgb + 0.5);
    }
    return true;
}

struct SensorView {
    const libraw_data_t& raw;
    const DecodeState& state;
    unsigned flip, width, height;
    std::span<const std::uint8_t> curve;

    bool nativeRows(unsigned first, unsigned count, std::uint8_t* output) const;
    bool preview(PixelBuffer& pixels) const;
};

// Export and detail use the same display-oriented BGRA. A transposed output
// band corresponds to a strip of columns in the linear sensor buffer.
bool SensorView::nativeRows(unsigned first, unsigned count, std::uint8_t* output) const {
    const bool transpose = (flip & 4) != 0, mono = raw.idata.colors == 1;
    const unsigned sw = raw.sizes.width, sh = raw.sizes.height;
    const unsigned left = transpose ? first : 0, top = transpose ? 0 : first;
    const unsigned cols = transpose ? count : width, rows = transpose ? width : count;
    const unsigned xStep = transpose ? width : 1, yStep = transpose ? 1 : width;
    for (unsigned y = 0; y < rows; ++y) {
        if (state.stopped()) return false;
        const unsigned sy = flip & 2 ? sh - 1 - (top + y) : top + y;
        const auto* row = raw.image + size_t{sy} * sw;
        for (unsigned x = 0; x < cols; ++x) {
            const auto* p = row[flip & 1 ? sw - 1 - (left + x) : left + x];
            auto* dst = output + (size_t{y} * yStep + size_t{x} * xStep) * 4;
            dst[0] = curve[p[mono ? 0 : 2]];
            dst[1] = curve[p[mono ? 0 : 1]];
            dst[2] = curve[p[0]];
            dst[3] = 255;
        }
    }
    return !state.stopped();
}

bool SensorView::preview(PixelBuffer& pixels) const {
    const unsigned sw = raw.sizes.width, sh = raw.sizes.height;
    const unsigned w = flip & 4 ? pixels.height : pixels.width, h = flip & 4 ? pixels.width : pixels.height;
    const bool mono = raw.idata.colors == 1;
    const auto area = std::uint64_t{sw} * sh;
    pixels.bgra.resize(size_t{w} * h * 4);
    if (w == sw && h == sh) return nativeRows(0, height, pixels.bgra.data());
    for (unsigned y = 0; y < h; ++y) {
        if (state.stopped()) return false;
        const auto top = std::uint64_t{y} * sh, bottom = top + sh;
        const unsigned dy = flip & 2 ? h - 1 - y : y;
        for (unsigned x = 0; x < w; ++x) {
            const unsigned dx = flip & 1 ? w - 1 - x : x;
            const size_t index = flip & 4 ? size_t{dx} * h + dy : size_t{dy} * w + dx;
            auto* dst = pixels.bgra.data() + index * 4;
            dst[3] = 255;
            const auto left = std::uint64_t{x} * sw, right = left + sw;
            std::uint64_t sum[3]{};
            for (auto j = top / h; j * h < bottom; ++j) {
                if (!(j % 256) && state.stopped()) return false;
                const auto wy = std::min(bottom, (j + 1) * h) - std::max(top, j * h);
                for (auto i = left / w; i * w < right; ++i) {
                    const auto wx = std::min(right, (i + 1) * w) - std::max(left, i * w);
                    const auto* p = raw.image[j * sw + i];
                    for (unsigned c = 0; c < 3; ++c) sum[c] += p[mono ? 0 : 2 - c] * (wx * wy);
                }
            }
            for (unsigned c = 0; c < 3; ++c) dst[c] = curve[(sum[c] + area / 2) / area];
        }
    }
    return !state.stopped();
}
} // namespace

bool readRawSensor(const DecodeRequest& request, const std::atomic<std::uint64_t>& latest,
                   Image& image, bool fullSize) try {
    DecodeState state{latest, request.generation};
    if (state.stopped() || request.path.empty()) return false;
    const auto lock = lockLargeDecode([&] { return state.stopped(); });
    if (!lock || state.stopped()) return false;
    const bool retain = request.retainRawRows && !fullSize && !request.speculative;
    const auto revision = retain ? fileRevision(request.path) : std::nullopt;
    static const RawApi api = loadRaw();
    if (!api.init) return false;
    std::unique_ptr<libraw_data_t, decltype(api.close)> raw(api.init(LIBRAW_OPTIONS_NO_DATAERR_CALLBACK), api.close);
    if (!raw) return false;
    api.progress(raw.get(), DecodeState::progress, &state);
    api.dataError(raw.get(), DecodeState::dataError, &state);
    raw->rawparams.max_raw_memory_mb = 512;
    raw->params.half_size = 0;
    raw->params.use_camera_wb = 1;
    raw->params.output_color = 1;
    raw->params.output_bps = 16;
    if (api.open(raw.get(), request.path.c_str()) || state.stopped() || !raw->idata.raw_count ||
        !fits(raw->sizes, fullSize) || api.unpack(raw.get()) || state.stopped() || !fits(raw->sizes, fullSize) ||
        api.process(raw.get()) || state.stopped() || !raw->image || !fits(raw->sizes, fullSize) ||
        (raw->idata.colors != 1 && raw->idata.colors != 3)) return false;

    constexpr unsigned exif[]{1, 2, 4, 3, 5, 8, 6, 7};
    const unsigned flip = request.autoExif ? static_cast<unsigned>(raw->sizes.flip) : 0;
    if (flip > 7) return false;
    const unsigned width = flip & 4 ? raw->sizes.height : raw->sizes.width;
    const unsigned height = flip & 4 ? raw->sizes.width : raw->sizes.height;
    const auto [w, h] = fullSize ? std::pair{width, height} : request.exactPreviewSize ?
        std::pair{request.maxWidth, request.maxHeight} : previewSize(width, height, request.maxWidth, request.maxHeight);
    if (!w || !h || w > width || h > height ||
        size_t{w} * h > (fullSize ? fullPictureByteLimit : previewByteLimit) / 4) return false;
    PixelBuffer pixels{w, h};
    std::vector<std::uint8_t> curve;
    if (!makeCurve(*raw, state, curve)) return false;
    const SensorView view{*raw, state, flip, width, height, curve};
    if (!view.preview(pixels)) return false;
    std::shared_ptr<const NativeRows> rows;
    if (revision && (w != width || h != height)) {
        rows = makeRawRows(width, height, exif[flip], *revision, [&](unsigned y, unsigned count, std::uint8_t* out) {
            return view.nativeRows(y, count, out);
        });
    }
    if (state.stopped() || (revision && fileRevision(request.path) != revision)) return false;
    image.backend = L"RAW (LibRaw)";
    image.preview = std::move(pixels);
    image.width = width;
    image.height = height;
    image.exifOrientation = exif[flip];
    image.documentWidth = width;
    image.documentHeight = height;
    image.rawSource = RawSource::Full;
    image.nativeRows = std::move(rows);
    image.regionDecoder = image.nativeRows ? RegionDecoder::Rows : RegionDecoder::None;
    return true;
} catch (...) {
    return false;
}
} // namespace ippview
