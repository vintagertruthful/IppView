#include "tiff.h"
#include "tiff_area.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdio>
#include <fcntl.h>
#include <io.h>
#include <memory>
#include <span>
#include <thread>

namespace ippview {
namespace {

struct TiffFile {
    FILE* stream{};
    std::uint64_t size{};
    bool little{};

    bool read(std::uint64_t offset, std::span<unsigned char> bytes) const {
        return offset <= size && bytes.size() <= size - offset &&
               _fseeki64(stream, static_cast<__int64>(offset), SEEK_SET) == 0 &&
               std::fread(bytes.data(), 1, bytes.size(), stream) == bytes.size();
    }

    std::unique_ptr<FILE, decltype(&fclose)> reopen() const {
        const auto source = reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(stream)));
        const auto handle = ReOpenFile(source, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                       FILE_FLAG_SEQUENTIAL_SCAN);
        if (handle == INVALID_HANDLE_VALUE) return {nullptr, fclose};
        const int fd = _open_osfhandle(reinterpret_cast<intptr_t>(handle), _O_RDONLY | _O_BINARY);
        if (fd < 0) {
            CloseHandle(handle);
            return {nullptr, fclose};
        }
        auto* reader = _fdopen(fd, "rb");
        if (!reader) _close(fd);
        return {reader, fclose};
    }

    unsigned short u16(const unsigned char* bytes) const {
        return static_cast<unsigned short>(little ? bytes[0] | (bytes[1] << 8) : (bytes[0] << 8) | bytes[1]);
    }

    unsigned u32(const unsigned char* bytes) const {
        const unsigned first = u16(bytes), second = u16(bytes + 2);
        return little ? first | (second << 16) : (first << 16) | second;
    }
};

struct Entry {
    unsigned type{}, count{};
    std::array<unsigned char, 4> value{};

    unsigned unit() const { return type == 3 ? 2 : type == 4 ? 4 : 0; }

    bool values(const TiffFile& file, std::span<unsigned> output) const {
        const auto stride = unit();
        if (!stride || count != output.size() || count > 131072) return false;
        const size_t bytes = static_cast<size_t>(count) * stride;
        std::vector<unsigned char> stored;
        const unsigned char* data = value.data();
        if (bytes > value.size()) {
            stored.resize(bytes);
            if (!file.read(file.u32(data), stored)) return false;
            data = stored.data();
        }
        for (size_t i = 0; i < output.size(); ++i) {
            output[i] = stride == 2 ? file.u16(data + i * stride) : file.u32(data + i * stride);
        }
        return true;
    }

    unsigned scalar(const TiffFile& file, unsigned fallback = 0) const {
        unsigned result{};
        return values(file, std::span(&result, 1)) ? result : fallback;
    }
};

struct Directory {
    Entry flags, width, height, bits, compression, photometric, stripOffsets, orientation, samples, rows,
        stripBytes, planar, predictor;
    bool profile{}, extraSamples{}, tiled{}, oldSubfile{};
    unsigned next{};
};

bool readDirectory(const TiffFile& file, unsigned offset, Directory& directory) {
    std::array<unsigned char, 2> size{};
    if (offset < 8 || !file.read(offset, size)) return false;
    const unsigned count = file.u16(size.data());
    if (count == 0 || count > 512) return false;
    std::vector<unsigned char> bytes(count * 12 + 4);
    if (!file.read(static_cast<std::uint64_t>(offset) + 2, bytes)) return false;
    for (unsigned i = 0; i < count; ++i) {
        const auto* raw = bytes.data() + i * 12;
        Entry entry{file.u16(raw + 2), file.u32(raw + 4)};
        std::copy_n(raw + 8, 4, entry.value.begin());
        switch (file.u16(raw)) {
        case 254: directory.flags = entry; break;
        case 255: directory.oldSubfile = entry.scalar(file) == 2; break;
        case 256: directory.width = entry; break;
        case 257: directory.height = entry; break;
        case 258: directory.bits = entry; break;
        case 259: directory.compression = entry; break;
        case 262: directory.photometric = entry; break;
        case 273: directory.stripOffsets = entry; break;
        case 274: directory.orientation = entry; break;
        case 277: directory.samples = entry; break;
        case 278: directory.rows = entry; break;
        case 279: directory.stripBytes = entry; break;
        case 284: directory.planar = entry; break;
        case 317: directory.predictor = entry; break;
        case 324: directory.tiled = true; break;
        case 338: directory.extraSamples = true; break;
        case 34675: directory.profile = true; break;
        default: break;
        }
    }
    directory.next = file.u32(bytes.data() + count * 12);
    return true;
}

struct StripSource {
    TiffFile file{};
    std::unique_ptr<FILE, decltype(&fclose)> owner{nullptr, fclose};
    unsigned width{}, height{}, stripHeight{}, pages{};
    std::vector<unsigned> offsets, lengths;

    bool open(const std::filesystem::path& path, unsigned pageIndex, std::uintmax_t bytes, const auto& cancelled);
    PixelBuffer read(ImageRegion region, unsigned outWidth, unsigned outHeight, const auto& cancelled) const;
};

bool StripSource::open(const std::filesystem::path& path, unsigned pageIndex, std::uintmax_t bytes,
                       const auto& cancelled) {
    FILE* stream{};
    if (_wfopen_s(&stream, path.c_str(), L"rb") != 0) return false;
    owner.reset(stream);
    file = TiffFile{stream, bytes};
    std::array<unsigned char, 8> header{};
    if (!file.read(0, header)) return false;
    file.little = header[0] == 'I' && header[1] == 'I';
    if ((!file.little && (header[0] != 'M' || header[1] != 'M')) || file.u16(header.data() + 2) != 42) return false;

    Directory page{};
    std::vector<unsigned> visited;
    unsigned next = file.u32(header.data() + 4);
    while (next) {
        if (cancelled() || visited.size() >= 256 ||
            std::ranges::find(visited, next) != visited.end()) return false;
        visited.push_back(next);
        Directory directory{};
        if (!readDirectory(file, next, directory)) return false;
        // Reduced images and transparency masks are associated with a page.
        if (!(directory.flags.scalar(file) & 5) && !directory.oldSubfile) {
            if (pages == pageIndex) page = directory;
            ++pages;
        }
        next = directory.next;
    }
    if (pageIndex >= pages) return false;
    width = page.width.scalar(file);
    height = page.height.scalar(file);
    stripHeight = std::min(height, page.rows.scalar(file, height));
    std::array<unsigned, 3> bits{};
    if (!width || !height || width > 1048576 || height > 1048576 || !stripHeight || page.tiled ||
        page.extraSamples || page.profile || page.photometric.scalar(file) != 2 ||
        page.compression.scalar(file, 1) != 1 || page.samples.scalar(file) != 3 ||
        page.planar.scalar(file, 1) != 1 || page.orientation.scalar(file, 1) != 1 ||
        page.predictor.scalar(file, 1) != 1 ||
        !page.bits.values(file, bits) || bits != std::array<unsigned, 3>{8, 8, 8}) return false;

    const unsigned strips = (height - 1) / stripHeight + 1;
    if (strips > 131072) return false;
    offsets.resize(strips);
    lengths.resize(strips);
    return page.stripOffsets.values(file, offsets) && page.stripBytes.values(file, lengths);
}

PixelBuffer StripSource::read(ImageRegion region, unsigned outWidth, unsigned outHeight, const auto& cancelled) const {
    if (!outWidth || !outHeight || region.x >= width || region.y >= height ||
        region.width > width - region.x || region.height > height - region.y ||
        outWidth > region.width || outHeight > region.height) return {};
    PixelBuffer result{outWidth, outHeight, {}};
    result.bgra.resize(static_cast<size_t>(outWidth) * outHeight * 4);
    const unsigned stride = region.width * 3;
    const unsigned batchRows = region.width == width ? std::clamp((1024u * 1024) / stride, 1u, region.height) : 1;
    const auto readRows = [&](const TiffFile& reader, std::span<unsigned char> input, unsigned first,
                              unsigned end, const auto& consume) {
        for (unsigned y = first; y < end;) {
            if (cancelled()) return false;
            const unsigned sourceY = region.y + y;
            const unsigned strip = sourceY / stripHeight;
            const unsigned stripRow = sourceY % stripHeight;
            unsigned rows = std::min({end - y, stripHeight - stripRow, batchRows});
            const auto relative = (static_cast<std::uint64_t>(stripRow) * width + region.x) * 3;
            if (relative + static_cast<std::uint64_t>(rows) * stride > lengths[strip]) return false;
            // Many large RGB TIFFs use one contiguous strip per scanline.
            if (stripHeight == 1 && region.width == width) {
                const auto limit = std::min(end - y, batchRows);
                while (rows < limit && lengths[strip + rows] >= stride &&
                       offsets[strip + rows] == offsets[strip] + static_cast<std::uint64_t>(rows) * stride) ++rows;
            }
            const auto bytes = input.first(static_cast<size_t>(rows) * stride);
            if (!reader.read(offsets[strip] + relative, bytes)) return false;
            for (unsigned i = 0; i < rows; ++i) {
                if (cancelled()) return false;
                consume(y + i, input.data() + static_cast<size_t>(i) * stride);
            }
            y += rows;
        }
        return true;
    };
    if (region.width == outWidth && region.height == outHeight) {
        std::vector<unsigned char> input(static_cast<size_t>(stride) * batchRows);
        const bool ok = readRows(file, input, 0, outHeight, [&](unsigned y, const std::uint8_t* row) {
            auto* dest = result.bgra.data() + static_cast<size_t>(y) * outWidth * 4;
            for (unsigned x = 0; x < outWidth; ++x, row += 3, dest += 4) {
                dest[0] = row[2];
                dest[1] = row[1];
                dest[2] = row[0];
                dest[3] = 255;
            }
        });
        if (!ok) return {};
        return result;
    }
    const auto scale = [&](const TiffFile& reader, unsigned first, unsigned end) {
        std::vector<unsigned char> input(static_cast<size_t>(stride) * batchRows);
        TiffAreaFilter<> filter(region.width, region.height, outWidth, outHeight);
        filter.selectColumns(0, region.width);
        for (unsigned y = first; y < end; y = filter.outputBottom()) {
            filter.beginBand(y, end);
            if (!readRows(reader, input, filter.sourceTop(), filter.sourceBottom(),
                          [&](unsigned row, const std::uint8_t* pixels) { filter.addRow<3>(row, pixels); })) return false;
            filter.finishBand(result);
        }
        return true;
    };

    constexpr std::uint64_t MiB = 1024 * 1024;
    const auto sourceBytes = static_cast<std::uint64_t>(stride) * region.height;
    DWORD_PTR available{}, system{};
    const int cores = GetProcessAffinityMask(GetCurrentProcess(), &available, &system) ? std::popcount(available) : 0;
    if (region.width == width && outHeight >= 128 && sourceBytes >= 64 * MiB && cores > 4) {
        const unsigned lanes = sourceBytes >= 256 * MiB && cores > 8 ? 4 : 2;
        try {
            // Independent file positions and output rows let every worker use the same exact area filter.
            std::atomic_bool success{true};
            std::vector<std::jthread> workers;
            workers.reserve(lanes - 1);
            for (unsigned lane = 1; lane < lanes; ++lane) {
                auto stream = file.reopen();
                if (!stream) break;
                workers.emplace_back([&, lane, stream = std::move(stream)] {
                    try {
                        const TiffFile reader{stream.get(), file.size, file.little};
                        if (scale(reader, outHeight * lane / lanes, outHeight * (lane + 1) / lanes)) return;
                    } catch (const std::bad_alloc&) {
                        // The serial path uses less scratch memory.
                    }
                    success.store(false, std::memory_order_relaxed);
                });
            }
            const bool scaled = workers.size() == lanes - 1 && scale(file, 0, outHeight / lanes);
            for (auto& worker : workers) worker.join();
            if (scaled && success.load(std::memory_order_relaxed)) return result;
        } catch (const std::exception&) {
            // Resource pressure can prevent starting the parallel path.
        }
        if (cancelled()) return {};
    }
    return scale(file, 0, outHeight) ? std::move(result) : PixelBuffer{};
}

} // namespace

bool readTiffPreview(const DecodeRequest& request, const std::atomic<std::uint64_t>& latest, Image& image) {
    const auto cancelled = [&] { return latest.load(std::memory_order_relaxed) != request.generation; };
    StripSource source;
    if (!source.open(request.path, request.page, image.fileBytes, cancelled)) return false;
    const unsigned width = source.width, height = source.height;
    const auto [outWidth, outHeight] = previewSize(width, height, request.maxWidth, request.maxHeight);
    auto preview = source.read({0, 0, width, height}, outWidth, outHeight, cancelled);
    if (preview.bgra.empty()) return false;
    image.width = width;
    image.height = height;
    image.pages = source.pages;
    image.backend = L"TIFF strip reader";
    image.regionDecoder = RegionDecoder::Tiff;
    image.preview = std::move(preview);
    return true;
}

PixelBuffer readTiffRegion(const RegionRequest& request, const std::atomic<std::uint64_t>& latest) {
    const auto cancelled = [&] { return latest.load(std::memory_order_relaxed) != request.generation; };
    StripSource source;
    if (!source.open(request.path, request.page, request.fileBytes, cancelled) ||
        source.width != request.width || source.height != request.height) return {};
    return source.read(request.region, request.outputWidth, request.outputHeight, cancelled);
}

} // namespace ippview
