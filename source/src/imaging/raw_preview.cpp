#include "raw_preview.h"
#include "extended_image.h"
#include "heif_collection.h"
#include "input.hpp"

#include <array>
#include <cwctype>

namespace ippview {
namespace raw {
Input::Input(const DecodeRequest& request, std::uint64_t size, const std::atomic<std::uint64_t>& latest)
    : stream_(request.path, std::ios::binary), size_(size), generation_(request.generation), latest_(latest) {}

bool Input::read(std::uint64_t offset, std::span<std::uint8_t> bytes) {
    if (offset > size_ || bytes.size() > size_ - offset || ++reads_ > 256 ||
        bytes.size() > (40u << 20) - bytesRead_ || latest_.load(std::memory_order_relaxed) != generation_) return false;
    bytesRead_ += bytes.size();
    return static_cast<bool>(stream_.seekg(static_cast<std::streamoff>(offset)).read(
        reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())));
}

void Input::add(Preview p) {
    if (p.offset < 8 || p.offset > size_ || p.length > size_ - p.offset || !p.length ||
        p.length > (16u << 20) || p.orientation > 8 || candidates_.size() >= 12 ||
        std::ranges::find(candidates_, p.offset, &Preview::offset) != candidates_.end()) return;
    if (p.width || p.height) {
        if (!p.width || !p.height || p.length % 3 || std::uint64_t{p.width} * p.height != p.length / 3) return;
    } else {
        std::array<std::uint8_t, 3> marker{};
        if (p.length < 4 || !read(p.offset, marker) || marker != std::array<std::uint8_t, 3>{255, 216, 255}) return;
    }
    candidates_.push_back(p);
}
} // namespace raw

namespace {
struct Raster {
    raw::Preview source;
    std::vector<std::uint8_t> bytes;
    unsigned width{}, height{};
    bool jpeg() const { return !source.width; }
    std::uint64_t area() const { return std::uint64_t{width} * height; }
};

bool inspect(Raster& raster, const m1::Request& job) {
    if (raster.jpeg()) {
        m1::Header header;
        if (m1::inspect(raster.bytes, header, job) != m1::Error::ok) return false;
        raster.width = header.meta.width;
        raster.height = header.meta.height;
        if (header.meta.orientation != 1) raster.source.orientation = header.meta.orientation;
    } else {
        raster.width = raster.source.width;
        raster.height = raster.source.height;
    }
    return raster.area() && raster.area() <= extendedPixelLimit;
}

// M1 reduces JPEG in the IDCT. Average the remaining fractional footprint
// in integer pixel coordinates, preserving thin lines at arbitrary fit sizes.
bool fit(m1::Image& pixels, unsigned w, unsigned h, const m1::Request& job) {
    const auto sw = pixels.width, sh = pixels.height;
    if (sw == w && sh == h) return true;
    if (!w || !h || w > sw || h > sh) return false;
    std::vector<std::uint8_t> out(size_t{w} * h * 4, 255);
    const auto area = std::uint64_t{sw} * sh;
    for (unsigned y = 0; y < h; ++y) {
        if (job.cancelled()) return false;
        const auto top = std::uint64_t{y} * sh, bottom = top + sh;
        for (unsigned x = 0; x < w; ++x) {
            const auto left = std::uint64_t{x} * sw, right = left + sw;
            std::uint64_t sum[3]{};
            for (auto j = top / h; j * h < bottom; ++j) {
                const auto dy = std::min(bottom, (j + 1) * h) - std::max(top, j * h);
                for (auto i = left / w; i * w < right; ++i) {
                    const auto dx = std::min(right, (i + 1) * w) - std::max(left, i * w);
                    const auto* p = pixels.bgra.data() + 4 * (j * sw + i);
                    for (unsigned c = 0; c < 3; ++c) sum[c] += p[c] * (dx * dy);
                }
            }
            for (unsigned c = 0; c < 3; ++c)
                out[4 * (size_t{y} * w + x) + c] = static_cast<std::uint8_t>((sum[c] + area / 2) / area);
        }
    }
    pixels.width = w;
    pixels.height = h;
    pixels.bgra = std::move(out);
    return true;
}

bool render(const Raster& raster, const DecodeRequest& request, m1::Request job, Image& image, bool full) {
    const auto orientation = request.autoExif && raster.source.orientation ? raster.source.orientation : 1u;
    const auto width = orientation >= 5 ? raster.height : raster.width;
    const auto height = orientation >= 5 ? raster.width : raster.height;
    const auto [w, h] = full ? std::pair{width, height} : request.exactPreviewSize ?
        std::pair{request.maxWidth, request.maxHeight} : previewSize(width, height, request.maxWidth, request.maxHeight);
    const auto limit = full ? fullPictureByteLimit : previewByteLimit;
    if (!w || !h || w > width || h > height || std::uint64_t{w} * h > limit / 4) return false;
    m1::Image pixels;
    if (raster.jpeg()) {
        while (job.scale < 8 && width / (2 * job.scale) >= w && height / (2 * job.scale) >= h)
            job.scale *= 2;
        job.limit = full ? fullPictureByteLimit + previewByteLimit : 5 * previewByteLimit;
        if (m1::jpeg(raster.bytes, job, pixels) != m1::Error::ok) return false;
    } else {
        pixels.width = raster.width;
        pixels.height = raster.height;
        pixels.bgra.resize(raster.area() * 4, 255);
        for (size_t i = 0; i < raster.area(); ++i) {
            if (!(i % 65536) && job.cancelled()) return false;
            for (unsigned c = 0; c < 3; ++c) pixels.bgra[i * 4 + c] = raster.bytes[i * 3 + 2 - c];
        }
    }
    if (!fit(pixels, orientation >= 5 ? h : w, orientation >= 5 ? w : h, job) ||
        m1::orient(pixels, orientation, limit) != m1::Error::ok || job.cancelled()) return false;
    image.width = width;
    image.height = height;
    image.exifOrientation = orientation;
    image.hasEmbeddedIcc = !pixels.meta.icc.empty();
    image.preview = {pixels.width, pixels.height, std::move(pixels.bgra)};
    return true;
}
} // namespace

bool readCameraPreview(const DecodeRequest& request, const std::atomic<std::uint64_t>& latest, Image& image) {
    auto ext = request.path.extension().wstring();
    for (auto& letter : ext) letter = static_cast<wchar_t>(std::towlower(letter));
    raw::Input input(request, image.fileBytes, latest);
    if (ext == L".cr3" || ext == L".raf") raw::locateCamera(input, ext);
    else raw::locateTiff(input, ext);

    const m1::Request job{.latest = &latest, .generation = request.generation};
    std::vector<Raster> candidates;
    for (const auto& source : input.candidates()) {
        if (job.cancelled()) return false;
        Raster candidate{source};
        candidate.bytes.resize(source.length);
        if (input.read(source.offset, candidate.bytes) && inspect(candidate, job))
            candidates.push_back(std::move(candidate));
    }
    std::ranges::sort(candidates, std::greater{}, &Raster::area);
    for (const auto& raster : candidates) {
        if (job.cancelled()) return false;
        if (!render(raster, request, job, image, false)) continue;
        image.rawSource = RawSource::Embedded;
        image.backend = raster.jpeg() ? L"RAW (M1 JPEG preview)" : L"RAW (RGB8 preview)";
        return true;
    }
    return false;
}

bool readHeifJpeg(HeifJpeg&& jpeg, const DecodeRequest& request,
                  const std::atomic<std::uint64_t>& latest, Image& image, bool full) {
    const m1::Request job{.latest = &latest, .generation = request.generation};
    Raster raster{{}, std::move(jpeg.data)};
    if (raster.bytes.empty() || !inspect(raster, job) || raster.width != jpeg.width || raster.height != jpeg.height ||
        !render(raster, request, job, image, full)) return false;
    image.hasEmbeddedIcc |= jpeg.hasIcc;
    image.backend = L"HEIF (M1 JPEG)";
    return true;
}
} // namespace ippview
