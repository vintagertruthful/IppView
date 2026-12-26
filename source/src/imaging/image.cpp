#include "image.h"
#include "image_format.h"
#include "bmff_box.h"
#include "png_chunks.h"
#ifdef IPPVIEW_WEBP
#include <webp/decode.h>
#endif
#include "win_handle.h"
#include "extended_image.h"
#include "raw_preview.h"
#include "raw_decode.h"
#include "native_rows.h"
#include "compatible_image.h"
#include "photoshop.h"
#include "animation.h"
#include "tiff.h"
#include "stream_decode.h"
#include "view.h"
#include "wic_color.h"
#include "sdr_color.h"
#include "linear_color.h"
#include "icc_linear.h"
#ifdef IPPVIEW_SYSTEM_CODECS
#include "heif_collection.h"
#endif
#ifdef IPPVIEW_IPPSTILL
#include "heif_input.h"
#include "heif_picture.h"
#include "heif_view.h"
#ifdef IPPVIEW_IPPSTILL_SEQUENCE
#include "heif_sequence.h"
#endif
#endif

#include <wincodec.h>
#include <wrl.h>
#include <fcntl.h>
#include <io.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <cwctype>
#include <limits>
#include <future>
#include <fstream>
#include <memory>
#include <mutex>
#include <thread>
#include <tuple>
#include <utility>

#ifdef IPPVIEW_STREAM_CODECS
#include <compressapi.h>
#include "jpeg_gain_map.h"
#include "large_decode.h"
#ifdef IPPVIEW_IPPSTILL_HDR
#include "heif_gain_map.h"
#endif
#endif
#ifdef IPPVIEW_LCMS
#include <lcms2.h>
#endif

namespace ippview {

namespace {
constexpr std::uint64_t MiB = 1024 * 1024;
constexpr std::uint64_t pngMemoryLimit = 32 * MiB;
constexpr std::uint64_t pngRowCacheBudget = 40 * MiB;
std::atomic<std::uint64_t> pngDiskReserved{};
std::atomic<std::uint64_t> pngDiskWritten{};
}

std::uint64_t pngDiskCacheReservedBytes() {
    return pngDiskReserved.load(std::memory_order_relaxed);
}

std::uint64_t pngDiskCacheWrittenBytes() {
    return pngDiskWritten.load(std::memory_order_relaxed);
}

bool wantsPngDiskCache(unsigned width, unsigned height, const DiskCacheOptions& options) {
#ifdef IPPVIEW_STREAM_CODECS
    const auto bytes = static_cast<std::uint64_t>(width) * height * 4;
    // Leave room for persistent fit/detail entries when a large PNG is active.
    return options && bytes > pngMemoryLimit && bytes <= std::min(options.quota - std::min(options.quota, 64 * MiB),
                                                                    512 * MiB);
#else
    (void)width;
    (void)height;
    (void)options;
    return false;
#endif
}

#ifdef IPPVIEW_STREAM_CODECS
class PngRowCache {
public:
    PngRowCache(unsigned width, unsigned height, ImageRegion rows)
        : width_(width), height_(height), rowsArea_(rows), bytes_(static_cast<size_t>(rows.width) * rows.height * 4) {}
    ~PngRowCache() {
        if (compressor_) CloseCompressor(compressor_);
        releaseMemory();
        if (file_ != INVALID_HANDLE_VALUE) CloseHandle(file_);
        if (diskWrittenBytes_) pngDiskWritten.fetch_sub(diskWrittenBytes_, std::memory_order_relaxed);
        if (diskReservedBytes_) pngDiskReserved.fetch_sub(diskReservedBytes_, std::memory_order_relaxed);
    }

    static std::shared_ptr<PngRowCache> memory(unsigned width, unsigned height, ImageRegion rows, bool compact = false) {
        const auto bytes = static_cast<std::uint64_t>(rows.width) * rows.height * 4;
        MEMORYSTATUSEX state{sizeof(state)};
        if (bytes > 64 * MiB || !GlobalMemoryStatusEx(&state)) return {};
        const auto budget = std::min<std::uint64_t>({pngRowCacheBudget, state.ullAvailPhys / 8,
                                                   state.ullAvailPageFile / 8, state.ullAvailVirtual / 4});
        auto cache = create(width, height, rows);
        if (!cache) return {};
        cache->budget_ = budget;
        try {
            if (compact) {
                if (!CreateCompressor(COMPRESS_ALGORITHM_XPRESS, nullptr, &cache->compressor_)) return {};
                const auto bandSize = static_cast<size_t>(rows.width) * 4 * std::min(rows.height, bandRows);
                cache->pending_.resize(bandSize);
                cache->compressed_.resize(bandSize);
                cache->bands_.reserve((rows.height + bandRows - 1) / bandRows);
            } else {
                if (!cache->reserve(bytes)) return {};
                cache->memory_.reset(new std::uint8_t[cache->bytes_]);
            }
        } catch (const std::bad_alloc&) {
            return {};
        }
        return cache;
    }

    static std::shared_ptr<PngRowCache> disk(unsigned width, unsigned height, const DiskCacheOptions& options) {
        if (!wantsPngDiskCache(width, height, options)) return {};
        const auto bytes = static_cast<std::uint64_t>(width) * height * 4;
        auto cache = create(width, height, {0, 0, width, height});
        if (!cache) return {};
        try {
            cache->pending_.resize(std::max<size_t>(1024 * 1024, static_cast<size_t>(width) * 4));
        } catch (const std::bad_alloc&) {
            return {};
        }
        cache->file_ = reservePngCacheFile(options, bytes);
        if (cache->file_ == INVALID_HANDLE_VALUE) return {};
        cache->diskReservedBytes_ = bytes;
        pngDiskReserved.fetch_add(bytes, std::memory_order_relaxed);
        return cache;
    }

    std::uint8_t* stagingRow(unsigned y, size_t bytes) {
        if (!acceptRow(y, bytes)) return nullptr;
        ++rows_;
        return memory_.get() + y * bytes;
    }

    std::uint8_t* stagingImage(unsigned width, unsigned height) {
        if (!healthy_ || rows_ || !memory_ || !fullImage() || width != width_ || height != height_) return nullptr;
        rows_ = rowsArea_.height;
        return memory_.get();
    }

    void store(unsigned y, const std::uint8_t* row, size_t bytes) {
        if (y < rowsArea_.y || y - rowsArea_.y >= rowsArea_.height) return;
        if (!acceptRow(y, bytes)) return;
        const auto stride = static_cast<size_t>(rowsArea_.width) * 4;
        const auto* start = row + static_cast<size_t>(rowsArea_.x) * 4;
        if (compressor_) {
            std::memcpy(pending_.data() + used_, start, stride);
            used_ += stride;
            ++rows_;
            if (used_ == pending_.size()) healthy_ = flush();
            return;
        }
        if (memory_) {
            std::memcpy(memory_.get() + rows_ * stride, start, stride);
            ++rows_;
            return;
        }
        if (used_ + bytes > pending_.size() && !flush()) {
            healthy_ = false;
            return;
        }
        std::memcpy(pending_.data() + used_, row, bytes);
        used_ += bytes;
        ++rows_;
    }

    bool seal(bool alpha) {
        alpha_ = alpha;
        const bool complete = healthy_ && rows_ == rowsArea_.height && flush();
        if (compressor_) CloseCompressor(std::exchange(compressor_, nullptr));
        std::vector<std::uint8_t>().swap(pending_);
        std::vector<std::uint8_t>().swap(compressed_);
        return complete;
    }

    unsigned endRow() const { return rowsArea_.y + rowsArea_.height; }

    bool covers(const IppViewStreamRegion& region) const {
        return width_ == region.source_width && height_ == region.source_height &&
               rowsArea_.contains({region.x, region.y, region.width, region.height});
    }
    bool alpha() const { return alpha_; }
    bool fullImage() const { return rowsArea_.width == width_ && rowsArea_.height == height_; }
    bool canStageDirectly() const { return fullImage() && memory_ != nullptr; }

    class Reader {
    public:
        explicit Reader(const PngRowCache& source) : source_(source) {}
        ~Reader() { if (decoder_) CloseDecompressor(decoder_); }

        bool read(unsigned y, unsigned x, unsigned width, std::uint8_t* row) {
            if (source_.bands_.empty()) return source_.read(y, x, width, row);
            const auto relative = y - source_.rowsArea_.y;
            const auto index = relative / bandRows;
            const auto& band = source_.bands_[index];
            const std::uint8_t* pixels = band.data.get();
            const auto stride = static_cast<size_t>(source_.rowsArea_.width) * 4;
            if (band.compressed) {
                if (index != decodedBand_) {
                    const auto bytes = stride * std::min(bandRows, source_.rowsArea_.height - index * bandRows);
                    try { scratch_.resize(bytes); } catch (const std::bad_alloc&) { return false; }
                    if (!decoder_ && !CreateDecompressor(COMPRESS_ALGORITHM_XPRESS, nullptr, &decoder_)) return false;
                    SIZE_T decoded{};
                    if (!Decompress(decoder_, band.data.get(), band.size, scratch_.data(), bytes, &decoded) || decoded != bytes)
                        return false;
                    decodedBand_ = index;
                }
                pixels = scratch_.data();
            }
            std::memcpy(row, pixels + (relative % bandRows) * stride + static_cast<size_t>(x - source_.rowsArea_.x) * 4,
                        static_cast<size_t>(width) * 4);
            return true;
        }

    private:
        const PngRowCache& source_;
        DECOMPRESSOR_HANDLE decoder_{};
        unsigned decodedBand_ = std::numeric_limits<unsigned>::max();
        std::vector<std::uint8_t> scratch_;
    };

    bool read(unsigned y, unsigned x, unsigned width, std::uint8_t* row) const {
        const std::scoped_lock lock(backing_);
        LARGE_INTEGER offset{};
        offset.QuadPart = (static_cast<std::int64_t>(y - rowsArea_.y) * rowsArea_.width + x - rowsArea_.x) * 4;
        const DWORD bytes = width * 4;
        if (memory_) {
            std::memcpy(row, memory_.get() + static_cast<size_t>(offset.QuadPart), bytes);
            return true;
        }
        if (file_ == INVALID_HANDLE_VALUE) return false;
        DWORD count{};
        return SetFilePointerEx(file_, offset, nullptr, FILE_BEGIN) &&
               ReadFile(file_, row, bytes, &count, nullptr) && count == bytes;
    }

    bool moveToDisk(const DiskCacheOptions& options, auto&& current) {
        // Only the cache worker changes the backing after publication. Region readers
        // can keep using the immutable RAM rows until a complete disk file is ready.
        {
            const std::scoped_lock lock(backing_);
            if (!memory_ || moving_) return file_ != INVALID_HANDLE_VALUE;
            moving_ = true;
        }
        auto target = disk(width_, height_, options);
        if (target) {
            for (size_t offset = 0; offset < bytes_ && current(); offset += target->pending_.size()) {
                const auto count = static_cast<DWORD>(std::min(target->pending_.size(), bytes_ - offset));
                if (!target->write(memory_.get() + offset, count)) { target.reset(); break; }
            }
        }
        std::unique_ptr<std::uint8_t[]> retired;
        {
            const std::scoped_lock lock(backing_);
            if (target && current()) {
                std::swap(file_, target->file_);
                std::swap(diskReservedBytes_, target->diskReservedBytes_);
                std::swap(diskWrittenBytes_, target->diskWrittenBytes_);
                retired = std::move(memory_);
            }
            moving_ = false;
        }
        if (retired) {
            retired.reset();
            releaseReservation();
            return true;
        }
        return false;
    }

private:
    bool acceptRow(unsigned y, size_t bytes) {
        healthy_ = healthy_ && y == rowsArea_.y + rows_ && rows_ < rowsArea_.height &&
                   bytes == static_cast<size_t>(width_) * 4;
        return healthy_;
    }

    static std::shared_ptr<PngRowCache> create(unsigned width, unsigned height, ImageRegion rows) {
        try { return std::make_shared<PngRowCache>(width, height, rows); }
        catch (const std::bad_alloc&) { return {}; }
    }

    void releaseMemory() {
        memory_.reset();
        releaseReservation();
    }

    void releaseReservation() {
        if (reservedBytes_) stagedBytes_.fetch_sub(std::exchange(reservedBytes_, 0), std::memory_order_relaxed);
    }

    bool reserve(std::uint64_t bytes) {
        auto used = stagedBytes_.load(std::memory_order_relaxed);
        do {
            if (used > budget_ || bytes > budget_ - used) return false;
        } while (!stagedBytes_.compare_exchange_weak(used, used + bytes, std::memory_order_relaxed));
        reservedBytes_ += bytes;
        return true;
    }

    bool write(const std::uint8_t* data, DWORD bytes) {
        DWORD written{};
        const bool success = WriteFile(file_, data, bytes, &written, nullptr) && written == bytes;
        diskWrittenBytes_ += written;
        pngDiskWritten.fetch_add(written, std::memory_order_relaxed);
        return success;
    }

    bool flush() {
        if (!used_) return true;
        if (compressor_) {
            SIZE_T size{};
            const bool compressed = Compress(compressor_, pending_.data(), used_, compressed_.data(), used_, &size) && size < used_;
            if (!compressed) size = used_;
            if (!reserve(size)) {
                bands_.clear();
                releaseReservation();
                return false;
            }
            auto data = std::unique_ptr<std::uint8_t[]>(new (std::nothrow) std::uint8_t[size]);
            if (!data) return false;
            std::memcpy(data.get(), compressed ? compressed_.data() : pending_.data(), size);
            bands_.push_back({std::move(data), size, compressed});
        } else if (!write(pending_.data(), static_cast<DWORD>(used_))) return false;
        used_ = 0;
        return true;
    }

    HANDLE file_ = INVALID_HANDLE_VALUE;
    static constexpr unsigned bandRows = 24;
    struct Band { std::unique_ptr<std::uint8_t[]> data; size_t size; bool compressed; };
    COMPRESSOR_HANDLE compressor_{};
    std::vector<Band> bands_;
    std::vector<std::uint8_t> compressed_;
    const unsigned width_, height_;
    const ImageRegion rowsArea_;
    const size_t bytes_;
    unsigned rows_{};
    size_t used_{};
    bool healthy_{true}, alpha_{}, moving_{};
    std::uint64_t budget_{};
    std::uint64_t reservedBytes_{};
    std::uint64_t diskReservedBytes_{};
    std::uint64_t diskWrittenBytes_{};
    std::vector<std::uint8_t> pending_;
    std::unique_ptr<std::uint8_t[]> memory_;
    mutable std::mutex backing_;
    inline static std::atomic<std::uint64_t> stagedBytes_{};
};
#endif

using Microsoft::WRL::ComPtr;

bool applyColor(IWICImagingFactory* factory, ComPtr<IWICBitmapSource>& source, IWICColorContext* profile,
                REFGUID format) {
    ComPtr<IWICColorContext> destination;
    ComPtr<IWICColorTransform> transform;
    if (FAILED(factory->CreateColorContext(&destination)) ||
        FAILED(destination->InitializeFromExifColorSpace(1)) ||
        FAILED(factory->CreateColorTransformer(&transform)) ||
        FAILED(transform->Initialize(source.Get(), profile, destination.Get(), format))) return false;
    source = transform;
    return true;
}

namespace {

ComPtr<IWICColorContext> memoryProfile(IWICImagingFactory* factory, std::span<const std::uint8_t> icc) {
    if (icc.empty() || icc.size() > 4 * MiB) return {};
    ComPtr<IWICColorContext> profile;
    if (FAILED(factory->CreateColorContext(&profile)) ||
        FAILED(profile->InitializeFromMemory(icc.data(), static_cast<UINT>(icc.size())))) return {};
    return profile;
}

// For ordinary bitmap sources an unusable ICC profile permits format-only
// conversion. Strict stream and band decoders call applyColor directly.
bool convertBgra(IWICImagingFactory* factory, ComPtr<IWICBitmapSource>& source,
                 IWICColorContext* profile, PixelAlpha alpha, bool* colorManaged = nullptr) {
    const auto& format = alpha == PixelAlpha::Straight ? GUID_WICPixelFormat32bppBGRA : GUID_WICPixelFormat32bppPBGRA;
    const bool managed = profile && applyColor(factory, source, profile, format);
    if (colorManaged) *colorManaged = managed;
    if (managed) return true;

    ComPtr<IWICFormatConverter> converter;
    if (FAILED(factory->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(source.Get(), format, WICBitmapDitherTypeNone,
                                     nullptr, 0, WICBitmapPaletteTypeCustom))) return false;
    source = converter;
    return true;
}

bool sameSourceRevision(const std::filesystem::path& path, std::uintmax_t fileBytes,
                        std::filesystem::file_time_type modified) {
    std::error_code error;
    return std::filesystem::file_size(path, error) == fileBytes && !error &&
           std::filesystem::last_write_time(path, error) == modified && !error;
}

class ImageInput {
public:
    ImageInput(const std::filesystem::path& path, std::span<const BYTE> bytes, std::uint64_t size)
        : bytes_(bytes), size_(bytes.empty() ? size : bytes.size()) {
        if (bytes.empty()) file_.open(path, std::ios::binary);
    }

    bool read(std::uint64_t offset, std::span<BYTE> output) {
        if (offset > size_ || output.size() > size_ - offset) return false;
        if (!bytes_.empty()) {
            std::memcpy(output.data(), bytes_.data() + static_cast<size_t>(offset), output.size());
            return true;
        }
        file_.clear();
        return file_.seekg(static_cast<std::streamoff>(offset)) &&
               file_.read(reinterpret_cast<char*>(output.data()), static_cast<std::streamsize>(output.size()));
    }

    template<class T> bool readHeader(std::uint64_t offset, T& object) {
        return read(offset, {reinterpret_cast<BYTE*>(&object), sizeof(object)});
    }

    std::uint64_t size() const { return size_; }

private:
    std::span<const BYTE> bytes_;
    std::uint64_t size_;
    std::ifstream file_;
};

PixelBuffer readBmpRegion(const RegionRequest& request, const std::atomic<std::uint64_t>& latest) {
    const auto bytes = request.archiveData ? std::span<const BYTE>(*request.archiveData) : std::span<const BYTE>{};
    ImageInput input(request.path, bytes, request.fileBytes);
    BITMAPFILEHEADER file{};
    BITMAPINFOHEADER info{};
    if (!input.readHeader(0, file) || !input.readHeader(sizeof(file), info) ||
        file.bfType != 0x4d42 || (info.biSize != sizeof(info) && info.biSize != sizeof(BITMAPV4HEADER) &&
        info.biSize != sizeof(BITMAPV5HEADER)) || info.biPlanes != 1 || info.biCompression != BI_RGB ||
        (info.biBitCount != 24 && info.biBitCount != 32) ||
        info.biWidth != static_cast<LONG>(request.width) ||
        (info.biHeight != static_cast<LONG>(request.height) && info.biHeight != -static_cast<LONG>(request.height)) ||
        file.bfOffBits < sizeof(file) + info.biSize) return {};
    if (info.biSize != sizeof(info)) {
        BITMAPV4HEADER color{};
        if (!input.readHeader(sizeof(file), color) ||
            (color.bV4CSType != LCS_sRGB && color.bV4CSType != LCS_WINDOWS_COLOR_SPACE)) return {};
    }
    const unsigned channels = info.biBitCount / 8;
    const auto stride = (static_cast<std::uint64_t>(request.width) * channels + 3) & ~std::uint64_t{3};
    if (static_cast<std::uint64_t>(file.bfOffBits) + stride * request.height > input.size()) return {};
    const auto& region = request.region;
    PixelBuffer pixels{request.outputWidth, request.outputHeight, {}};
    pixels.bgra.resize(static_cast<size_t>(pixels.width) * pixels.height * 4);
    std::vector<BYTE> row(static_cast<size_t>(region.width) * channels);
    std::vector<size_t> columns(pixels.width);
    for (unsigned x = 0; x < pixels.width; ++x)
        columns[x] = static_cast<size_t>(sampleCenter(x, region.width, pixels.width)) * channels;
    for (unsigned y = 0; y < pixels.height; ++y) {
        if (latest.load(std::memory_order_relaxed) != request.generation) return {};
        const auto sourceY = region.y + sampleCenter(y, region.height, pixels.height);
        const auto fileY = info.biHeight < 0 ? sourceY : request.height - 1 - sourceY;
        const auto offset = file.bfOffBits + fileY * stride + static_cast<std::uint64_t>(region.x) * channels;
        if (!input.read(offset, row)) return {};
        auto* destination = pixels.bgra.data() + static_cast<size_t>(y) * pixels.width * 4;
        for (const auto column : columns) {
            std::memcpy(destination, row.data() + column, 3);
            destination[3] = 255;
            destination += 4;
        }
    }
    return pixels;
}

bool readPackedDib(const std::filesystem::path& path, std::uintmax_t bytes, std::vector<BYTE>& bmp) {
    if (bytes < sizeof(BITMAPCOREHEADER) || bytes > IPPVIEW_WIC_SOURCE_BYTE_LIMIT) return false;
    FILE* raw{};
    if (_wfopen_s(&raw, path.c_str(), L"rb") != 0) return false;
    const std::unique_ptr<FILE, decltype(&fclose)> file(raw, fclose);
    std::array<BYTE, sizeof(BITMAPV5HEADER)> header{};
    const auto headerBytes = static_cast<size_t>(std::min<std::uintmax_t>(bytes, header.size()));
    if (fread(header.data(), 1, headerBytes, file.get()) != headerBytes) return false;
    DWORD headerSize{};
    std::memcpy(&headerSize, header.data(), sizeof(headerSize));
    if (headerSize > headerBytes) return false;
    unsigned bits{}, paletteEntrySize{}, masks{};
    DWORD colors{};
    if (headerSize == sizeof(BITMAPCOREHEADER)) {
        BITMAPCOREHEADER core{};
        std::memcpy(&core, header.data(), sizeof(core));
        if (core.bcPlanes != 1 || !core.bcWidth || !core.bcHeight) return false;
        bits = core.bcBitCount;
        paletteEntrySize = sizeof(RGBTRIPLE);
    } else {
        if (headerSize != sizeof(BITMAPINFOHEADER) && headerSize != 52 && headerSize != 56 &&
            headerSize != sizeof(BITMAPV4HEADER) && headerSize != sizeof(BITMAPV5HEADER)) return false;
        BITMAPINFOHEADER info{};
        std::memcpy(&info, header.data(), sizeof(info));
        if (info.biPlanes != 1 || info.biWidth <= 0 || !info.biHeight) return false;
        bits = info.biBitCount;
        colors = info.biClrUsed;
        paletteEntrySize = sizeof(RGBQUAD);
        if (headerSize == sizeof(info)) {
            if (info.biCompression == BI_BITFIELDS) masks = 3;
            else if (info.biCompression == 6) masks = 4; // BI_ALPHABITFIELDS
        }
        if (headerSize == sizeof(BITMAPV5HEADER)) {
            BITMAPV5HEADER v5{};
            std::memcpy(&v5, header.data(), sizeof(v5));
            if (v5.bV5CSType == PROFILE_LINKED) return false;
        }
    }
    if (bits != 1 && bits != 4 && bits != 8 && bits != 16 && bits != 24 && bits != 32) return false;
    if (bits <= 8) {
        if (colors > (1u << bits)) return false;
        if (!colors) colors = 1u << bits;
    }
    const auto pixelOffset = headerSize + masks * sizeof(DWORD) + static_cast<std::uint64_t>(colors) * paletteEntrySize;
    if (pixelOffset >= bytes || _fseeki64(file.get(), 0, SEEK_SET) != 0) return false;
    bmp.resize(sizeof(BITMAPFILEHEADER) + static_cast<size_t>(bytes));
    const BITMAPFILEHEADER fileHeader{0x4d42, static_cast<DWORD>(bmp.size()), 0, 0,
                                      static_cast<DWORD>(sizeof(BITMAPFILEHEADER) + pixelOffset)};
    std::memcpy(bmp.data(), &fileHeader, sizeof(fileHeader));
    return fread(bmp.data() + sizeof(fileHeader), 1, static_cast<size_t>(bytes), file.get()) == bytes;
}

unsigned orientation(IWICBitmapFrameDecode* frame) {
    ComPtr<IWICMetadataQueryReader> metadata;
    if (FAILED(frame->GetMetadataQueryReader(&metadata))) return 1;
    for (const wchar_t* key : {L"/app1/ifd/{ushort=274}", L"/ifd/{ushort=274}"}) {
        PROPVARIANT value{};
        const HRESULT result = metadata->GetMetadataByName(key, &value);
        const unsigned number = value.vt == VT_UI2 ? value.uiVal : value.vt == VT_UI4 ? value.ulVal : 0;
        PropVariantClear(&value);
        if (SUCCEEDED(result) && number >= 1 && number <= 8) return number;
    }
    return 1;
}

constexpr std::array<WICBitmapTransformOptions, 8> exifTransforms{
    WICBitmapTransformRotate0, WICBitmapTransformFlipHorizontal, WICBitmapTransformRotate180,
    WICBitmapTransformFlipVertical,
    // WIC flips before rotating.
    static_cast<WICBitmapTransformOptions>(WICBitmapTransformRotate270 | WICBitmapTransformFlipHorizontal),
    WICBitmapTransformRotate90,
    static_cast<WICBitmapTransformOptions>(WICBitmapTransformRotate90 | WICBitmapTransformFlipHorizontal),
    WICBitmapTransformRotate270
};

ComPtr<IWICColorContext> embeddedProfile(IWICImagingFactory* factory, IWICBitmapFrameDecode* frame) {
    UINT count{};
    if (FAILED(frame->GetColorContexts(0, nullptr, &count)) || count == 0 || count > 8) return {};
    std::array<ComPtr<IWICColorContext>, 8> contexts;
    std::array<IWICColorContext*, 8> raw{};
    for (UINT i = 0; i < count; ++i) {
        if (FAILED(factory->CreateColorContext(&contexts[i]))) return {};
        raw[i] = contexts[i].Get();
    }
    if (FAILED(frame->GetColorContexts(count, raw.data(), &count))) return {};
    for (UINT i = 0; i < count && i < raw.size(); ++i) {
        WICColorContextType type{};
        if (SUCCEEDED(contexts[i]->GetType(&type)) && type == WICColorContextProfile) return contexts[i];
    }
    return {};
}

bool mayHaveAlpha(IWICImagingFactory* factory, IWICBitmapFrameDecode* frame, REFWICPixelFormatGUID format) {
    ComPtr<IWICComponentInfo> component;
    ComPtr<IWICPixelFormatInfo2> info;
    BOOL transparent = FALSE;
    if (SUCCEEDED(factory->CreateComponentInfo(format, &component)) && SUCCEEDED(component.As(&info)) &&
        SUCCEEDED(info->SupportsTransparency(&transparent)) && transparent) return true;
    ComPtr<IWICPalette> palette;
    return SUCCEEDED(factory->CreatePalette(&palette)) && SUCCEEDED(frame->CopyPalette(palette.Get())) &&
           SUCCEEDED(palette->HasAlpha(&transparent)) && transparent;
}

} // namespace

bool applyOrientation(IWICImagingFactory* factory, ComPtr<IWICBitmapSource>& source, unsigned orient) {
    if (orient == 1) return true;
    ComPtr<IWICBitmapFlipRotator> rotator;
    if (FAILED(factory->CreateBitmapFlipRotator(&rotator)) ||
        FAILED(rotator->Initialize(source.Get(), exifTransforms[orient - 1]))) return false;
    source = rotator;
    return true;
}

namespace {

bool readPixels(IWICBitmapSource* source, PixelBuffer& pixels, std::uint64_t byteLimit = previewByteLimit) {
    if (FAILED(source->GetSize(&pixels.width, &pixels.height))) return false;
    const auto bytes = static_cast<std::uint64_t>(pixels.width) * pixels.height * 4;
    if (!bytes || bytes > byteLimit) return false;
    pixels.bgra.resize(static_cast<size_t>(bytes));
    return SUCCEEDED(source->CopyPixels(nullptr, pixels.width * 4, static_cast<UINT>(bytes), pixels.bgra.data()));
}

#ifdef IPPVIEW_STREAM_CODECS
struct StreamPixels {
    PixelBuffer pixels;
    bool alpha{};
    bool ok{};
    bool quarterJpegPreview{};
    unsigned orientation{1};
    bool mappedColor{};
    bool toneMapped{};
};

struct PngStreamOptions {
    bool allowUnmanaged{};
    unsigned orientation{1};
    std::pair<unsigned, unsigned> displayLimits{};
    bool mapColor{};
    bool captureLinear{};
    bool mapJpegCmyk{};
};

using StreamFile = std::unique_ptr<FILE, decltype(&fclose)>;

FILE* openArchiveReader(const ArchiveTempImage& temp) {
    const HANDLE reader = temp.openRead();
    if (reader == INVALID_HANDLE_VALUE) return nullptr;
    const int descriptor = _open_osfhandle(reinterpret_cast<intptr_t>(reader), _O_RDONLY | _O_BINARY);
    if (descriptor < 0) {
        CloseHandle(reader);
        return nullptr;
    }
    auto* raw = _fdopen(descriptor, "rb");
    if (!raw) _close(descriptor);
    return raw;
}

enum class StreamWork { Bounded, Thumbnail, Display, FullSize };

WinHandle decodeScratchFile(std::uint64_t bytes, RegionDecoder decoder) noexcept try {
    const auto directory = std::filesystem::temp_directory_path();
    ULARGE_INTEGER space{};
    GUID id{};
    wchar_t name[40]{};
    if (GetDriveTypeW(directory.root_path().c_str()) != DRIVE_FIXED ||
        !GetDiskFreeSpaceExW(directory.c_str(), &space, nullptr, nullptr) ||
        space.QuadPart <= 64 * MiB || bytes > (space.QuadPart - 64 * MiB) / 4 ||
        FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, name, static_cast<int>(std::size(name)))) return {};
    const auto prefix = decoder == RegionDecoder::Png ? L"IppView-Adam7-" : L"IppView-JPEG-";
    const auto path = directory / (std::wstring(prefix) + name + L".tmp");
    return takeHandle(CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                      FILE_FLAG_DELETE_ON_CLOSE | FILE_ATTRIBUTE_NOT_CONTENT_INDEXED | FILE_ATTRIBUTE_TEMPORARY, nullptr));
} catch (...) {
    return {};
}

StreamPixels readStream(const std::filesystem::path& path, const std::atomic<std::uint64_t>& latest,
                        std::uint64_t generation, RegionDecoder decoder, bool hasProfile,
                        std::pair<unsigned, unsigned> limits, const IppViewStreamRegion* region = nullptr,
                        PngRowCache* cache = nullptr, bool rowsOnly = false, PngRowCache* capture = nullptr,
                        bool jpegQuarterPreview = false, DecodeTiming* timing = nullptr, bool jpegQuickOnly = false,
                        PngStreamOptions png = {}, std::span<const std::uint8_t> bytes = {},
                        const ArchiveTempImage* temp = nullptr, const IppViewJpegSource* growing = nullptr,
                        StreamFile* gainReader = nullptr, StreamWork work = StreamWork::Bounded,
                        bool* progressive = nullptr, std::shared_ptr<JpegScans>* jpegScans = nullptr) {
    PixelBuffer pixels;
    struct ReadContext {
        const std::atomic<std::uint64_t>& latest;
        std::uint64_t expected;
        PixelBuffer& pixels;
        PngRowCache* cache;
        std::pair<unsigned, unsigned> pngDisplayLimits;
        PngRowCache::Reader* reader{};
        std::unique_ptr<SdrColorTransform> color;
        std::shared_ptr<LinearPixels> linear;
        std::vector<unsigned> columns, rows;
        const IppViewStreamRegion* region{};
        std::unique_lock<std::timed_mutex> largeDecode;
        WinHandle scratch;
        RegionDecoder decoder{};
#ifdef IPPVIEW_LCMS
        std::unique_ptr<void, decltype(&cmsDeleteTransform)> cmyk{nullptr, cmsDeleteTransform};
        std::vector<std::uint8_t> cmykRgb;
#endif
    } read{latest, generation, pixels, cache, png.displayLimits, nullptr, {}, {}, {}, {}, region};
    read.decoder = decoder;
    IppViewStreamImage stream{};
    IppViewJpegTiming jpegTiming{};
    IppViewPngTiming pngTiming{};
    stream.limit_width = limits.first;
    stream.limit_height = limits.second;
    stream.context = &read;
    stream.color_profile = hasProfile;
#ifdef IPPVIEW_LCMS
    if (decoder == RegionDecoder::Jpeg && png.mapJpegCmyk) {
        stream.jpeg_start_cmyk = [](void* context, const std::uint8_t* data, unsigned size) -> int {
            if (size > 4 * MiB) return 0;
            const std::unique_ptr<void, decltype(&cmsCloseProfile)> input(cmsOpenProfileFromMem(data, size), cmsCloseProfile);
            const std::unique_ptr<void, decltype(&cmsCloseProfile)> output(cmsCreate_sRGBProfile(), cmsCloseProfile);
            if (!input || !output || cmsGetColorSpace(input.get()) != cmsSigCmykData) return 0;
            auto& state = *static_cast<ReadContext*>(context);
            state.cmyk.reset(cmsCreateTransform(input.get(), TYPE_CMYK_8, output.get(), TYPE_RGB_8,
                                                INTENT_RELATIVE_COLORIMETRIC, 0));
            return state.cmyk != nullptr;
        };
        stream.jpeg_convert_cmyk = [](void* context, std::uint8_t* row, unsigned width, int inverted, int bgra) -> int {
            auto& state = *static_cast<ReadContext*>(context);
            try { state.cmykRgb.resize(static_cast<size_t>(width) * 3); }
            catch (const std::bad_alloc&) { return 0; }
            if (inverted) for (size_t i = 0; i < static_cast<size_t>(width) * 4; ++i) row[i] ^= 255;
            cmsDoTransform(state.cmyk.get(), row, state.cmykRgb.data(), width);
            const auto* rgb = state.cmykRgb.data();
            for (unsigned i = 0; i < width; ++i, row += 4, rgb += 3) {
                row[0] = rgb[bgra ? 2 : 0];
                row[1] = rgb[1];
                row[2] = rgb[bgra ? 0 : 2];
                row[3] = 255;
            }
            return 1;
        };
    }
#endif
    stream.png_allow_unmanaged = png.allowUnmanaged;
    stream.png_orientation = png.orientation;
    if (png.mapColor) {
        stream.png_start_color = [](void* context, unsigned primaries, unsigned transfer, unsigned matrix,
                                    unsigned range) -> IppViewPngColor {
            auto& state = *static_cast<ReadContext*>(context);
            if (matrix != 0 || range != 1) return IPPVIEW_PNG_COLOR_NONE;
            if (primaries == 1 && transfer == 13) return IPPVIEW_PNG_COLOR_SRGB;
            auto color = std::unique_ptr<SdrColorTransform>(new (std::nothrow) SdrColorTransform);
            if (!color || !color->configure(primaries, transfer)) return IPPVIEW_PNG_COLOR_NONE;
            state.color = std::move(color);
            return IPPVIEW_PNG_COLOR_CONVERT;
        };
        stream.png_convert_row = [](void* context, std::uint8_t* row, unsigned pixels, unsigned bits) {
            static_cast<ReadContext*>(context)->color->pngRow(row, pixels, bits);
        };
    }
    if (png.captureLinear) stream.png_begin_capture = [](IppViewStreamImage* image, unsigned width, unsigned height) {
        auto& state = *static_cast<ReadContext*>(image->context);
        try {
            const unsigned sourceWidth = state.region ? state.region->width : width;
            const unsigned sourceHeight = state.region ? state.region->height : height;
            const auto [w, h] = state.region ? std::pair{image->limit_width, image->limit_height} :
                linearPreviewSize(width, height, image->limit_width, image->limit_height);
            if (!w || !h) return;
            const auto bytes = static_cast<std::uint64_t>(w) * h * 8;
            if (state.region) {
                MEMORYSTATUSEX memory{sizeof(memory)};
                if (!GlobalMemoryStatusEx(&memory) || bytes > nativeRegionByteLimit * 2 ||
                    bytes > memory.ullAvailPhys / 8 || bytes > memory.ullAvailVirtual / 4) return;
            }
            auto plane = std::make_shared<LinearPixels>();
            plane->width = w;
            plane->height = h;
            plane->hdr = state.color->hdr();
            plane->hdrTransfer = state.color->hdrTransfer();
            plane->rgba.resize(static_cast<size_t>(w) * h * 4);
            state.columns.resize(w);
            state.rows.resize(h);
            const unsigned left = state.region ? state.region->x : 0, top = state.region ? state.region->y : 0;
            for (unsigned x = 0; x < w; ++x) state.columns[x] = left + sampleCenter(x, sourceWidth, w);
            for (unsigned y = 0; y < h; ++y) state.rows[y] = top + sampleCenter(y, sourceHeight, h);
            state.linear = std::move(plane);
            image->png_capture_row = [](void* context, const std::uint8_t* row, unsigned count, unsigned bits,
                                        unsigned y, unsigned first, unsigned step) {
                auto& capture = *static_cast<ReadContext*>(context);
                const auto it = std::lower_bound(capture.rows.begin(), capture.rows.end(), y);
                if (it == capture.rows.end() || *it != y) return;
                auto& output = *capture.linear;
                const auto dest = static_cast<size_t>(it - capture.rows.begin()) * output.width;
                const unsigned stride = bits / 2, maxCode = bits == 16 ? 65535 : 255;
                for (unsigned x = 0; x < output.width; ++x) {
                    const unsigned column = capture.columns[x];
                    if (column < first || (column - first) % step || (column - first) / step >= count) continue;
                    const auto* p = row + static_cast<size_t>((column - first) / step) * stride;
                    const auto sample = [&](unsigned c) -> unsigned {
                        return bits == 16 ? 256u * p[c * 2] + p[c * 2 + 1] : p[c];
                    };
                    const auto alpha = sample(3);
                    if (!alpha) continue;
                    const auto v = nativeCicp(*capture.color, sample(0), sample(1), sample(2), alpha, maxCode);
                    storeLinear(output, dest + x, {v[0], v[1], v[2]}, v[3]);
                }
            };
        } catch (const std::bad_alloc&) {
            state.linear.reset();
        }
    };
    if (png.displayLimits.first) stream.png_read_orientation = [](IppViewStreamImage* image, const uint8_t* bytes,
                                                                  size_t size, unsigned width, unsigned height) {
        const unsigned orientation = readExifOrientation({bytes, size});
        const bool swapped = orientation >= 5;
        if (swapped != (image->png_orientation >= 5)) {
            const auto [w, h] = static_cast<const ReadContext*>(image->context)->pngDisplayLimits;
            std::tie(image->limit_width, image->limit_height) = previewSize(width, height, swapped ? h : w, swapped ? w : h);
        }
        image->png_orientation = orientation;
    };
    stream.jpeg_quarter_preview = jpegQuarterPreview;
    stream.jpeg_quick_only = jpegQuickOnly;
    // Keep ownership outside both codecs' longjmp boundaries. A speculative
    // PNG thumbnail must never create a full-image scratch file.
    const bool allowJpeg = decoder == RegionDecoder::Jpeg && work != StreamWork::Bounded;
    const bool allowPng = decoder == RegionDecoder::Png && (region || rowsOnly || work == StreamWork::Display);
    stream.thumbnail = work == StreamWork::Thumbnail;
    if (allowJpeg && work == StreamWork::FullSize) stream.jpeg_full_limit = static_cast<unsigned>(fullPictureByteLimit);
    if (allowJpeg || allowPng) {
        stream.lock_large = [](void* context) -> int {
            auto& state = *static_cast<ReadContext*>(context);
            state.largeDecode = lockLargeDecode([&] {
                return state.latest.load(std::memory_order_relaxed) != state.expected;
            });
            return state.largeDecode.owns_lock();
        };
        stream.open_scratch = [](void* context, std::uint64_t bytes) -> void* {
            auto& state = *static_cast<ReadContext*>(context);
            state.scratch = decodeScratchFile(bytes, state.decoder);
            return state.scratch.get();
        };
    }
    if (timing && decoder == RegionDecoder::Jpeg) stream.jpeg_timing = &jpegTiming;
    if (timing && decoder == RegionDecoder::Png) stream.png_timing = &pngTiming;
    stream.collect_rows_only = rowsOnly;
    stream.allocate = [](void* context, size_t bytes) -> std::uint8_t* {
        auto& buffer = static_cast<ReadContext*>(context)->pixels.bgra;
        try {
            buffer.resize(bytes);
            return buffer.data();
        } catch (...) {
            return nullptr;
        }
    };
    stream.cancelled = [](void* context) -> int {
        const auto& value = *static_cast<const ReadContext*>(context);
        return value.latest.load(std::memory_order_relaxed) != value.expected;
    };
    bool ok = false;
    JpegRead* retained{};
    std::optional<FileRevision> scanRevision;
    if (jpegScans) {
        if (*jpegScans && region) {
            ok = ippview_read_jpeg_scans((*jpegScans)->decoder.get(), &stream, region) != 0;
            if (!ok && !stream.cancelled(stream.context)) jpegScans->reset();
        }
        if (!*jpegScans) stream.retain_jpeg_scans = &retained;
    }
    if (growing) ok = ippview_read_jpeg_stream(growing, &stream) != 0;
    if (region && cache && cache->covers(*region)) {
        PngRowCache::Reader reader(*cache);
        read.reader = &reader;
        stream.load_row = [](void* context, unsigned y, unsigned x, unsigned width, std::uint8_t* row) {
            return static_cast<int>(static_cast<ReadContext*>(context)->reader->read(y, x, width, row));
        };
        ok = ippview_read_png_rows(&stream, region, cache->alpha());
    }
    if (!growing && !ok && !bytes.empty() && !stream.cancelled(stream.context)) {
        ok = decoder == RegionDecoder::Jpeg ? ippview_read_jpeg_memory(bytes.data(), bytes.size(), &stream, region) :
                                              ippview_read_png_memory(bytes.data(), bytes.size(), &stream, region);
    }
    if (!growing && !ok && bytes.empty() && !stream.cancelled(stream.context)) {
        const auto openStart = timing ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        FILE* raw{};
        if (temp) {
            raw = openArchiveReader(*temp);
            if (!raw) return {};
        } else if (_wfopen_s(&raw, path.c_str(), L"rb") != 0) return {};
        StreamFile file(raw, fclose);
        setvbuf(file.get(), nullptr, _IOFBF, 64 * 1024);
        if (timing) timing->streamOpenMs = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - openStart).count();
        if (capture) {
            read.cache = capture;
            stream.store_until = capture->endRow();
            stream.store_row = [](void* context, unsigned y, const std::uint8_t* row, size_t bytes) {
                static_cast<ReadContext*>(context)->cache->store(y, row, bytes);
            };
        } else if (!region && cache) {
            if (!rowsOnly && cache->canStageDirectly()) {
                stream.target_image = [](void* context, unsigned width, unsigned height) {
                    return static_cast<ReadContext*>(context)->cache->stagingImage(width, height);
                };
                stream.target_row = [](void* context, unsigned y, size_t bytes) {
                    return static_cast<ReadContext*>(context)->cache->stagingRow(y, bytes);
                };
            } else stream.store_row = [](void* context, unsigned y, const std::uint8_t* row, size_t bytes) {
                static_cast<ReadContext*>(context)->cache->store(y, row, bytes);
            };
        }
        if (stream.retain_jpeg_scans && !temp) {
            scanRevision = fileRevision(reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(file.get()))));
            if (!scanRevision) stream.retain_jpeg_scans = nullptr;
        }
        ok = decoder == RegionDecoder::Jpeg ? ippview_read_jpeg(file.get(), &stream, region) :
                                              ippview_read_png(file.get(), &stream, region);
        if (ok && gainReader) *gainReader = std::move(file);
    }
    if (retained) {
        // The delete-on-close scratch handle must outlive the coefficient
        // store, but the large decode lock belongs to this call only.
        *jpegScans = std::make_shared<JpegScans>(JpegScans{
            scanRevision, std::move(read.scratch), {retained, ippview_free_jpeg_scans}});
    }
    if (progressive) *progressive = stream.jpeg_progressive != 0;
    if (stream.jpeg_timing) {
        LARGE_INTEGER frequency{};
        if (QueryPerformanceFrequency(&frequency)) {
            const double milliseconds = 1000.0 / frequency.QuadPart;
            timing->jpegSetupMs = jpegTiming.setup_ticks * milliseconds;
            timing->jpegScanlinesMs = jpegTiming.scanline_ticks * milliseconds;
            timing->jpegFilterMs = jpegTiming.filter_ticks * milliseconds;
        }
        timing->jpegScaleDenominator = jpegTiming.scale_denominator;
        timing->jpegDirectPreview = jpegTiming.direct_preview != 0;
    }
    if (stream.png_timing) {
        LARGE_INTEGER frequency{};
        if (QueryPerformanceFrequency(&frequency)) {
            const double milliseconds = 1000.0 / frequency.QuadPart;
            timing->pngScanlinesMs = pngTiming.scanline_ticks * milliseconds;
            timing->pngFilterMs = pngTiming.filter_ticks * milliseconds;
            timing->pngColorMs = pngTiming.color_ticks * milliseconds;
            timing->pngLinearMs = pngTiming.linear_ticks * milliseconds;
            timing->pngCacheMs = pngTiming.cache_ticks * milliseconds;
        }
    }
    if (!ok || latest.load(std::memory_order_relaxed) != generation) return {};
    pixels.width = stream.width;
    pixels.height = stream.height;
    if (read.linear) pixels.linear = std::move(read.linear);
    return {std::move(pixels), stream.alpha != 0, true, stream.jpeg_direct_preview != 0, stream.png_orientation,
            stream.png_color_mode != IPPVIEW_PNG_COLOR_NONE || stream.jpeg_mapped_color, read.color && read.color->hdr()};
}

struct JpegPrefix {
    unsigned width{}, height{}, orientation{1};
    bool baseline{}, profiled{};
    std::span<const std::uint8_t> thumbnail;
};

std::span<const std::uint8_t> exifThumbnail(std::span<const std::uint8_t> data) {
    if (data.size() < 8) return {};
    const bool little = data[0] == 'I' && data[1] == 'I';
    if (!little && !(data[0] == 'M' && data[1] == 'M')) return {};
    const auto number = [&](size_t offset, unsigned bytes) {
        std::uint32_t result{};
        if (offset > data.size() || bytes > data.size() - offset) return result;
        for (unsigned i = 0; i < bytes; ++i)
            result = (result << 8) | data[offset + (little ? bytes - 1 - i : i)];
        return result;
    };
    if (number(2, 2) != 42) return {};
    const size_t first = number(4, 4);
    if (first < 8 || first > data.size() - 2) return {};
    const size_t link = first + 2 + 12 * number(first, 2);
    const size_t directory = number(link, 4);
    if (directory < 8 || directory > data.size() - 2) return {};
    const auto count = number(directory, 2);
    if (count > (data.size() - directory - 2) / 12) return {};
    size_t begin{}, length{};
    for (size_t i = directory + 2, end = i + 12 * count; i < end; i += 12) {
        const auto tag = number(i, 2);
        if (number(i + 2, 2) != 4 || number(i + 4, 4) != 1) continue;
        if (tag == 513) begin = number(i + 8, 4);
        if (tag == 514) length = number(i + 8, 4);
    }
    if (!begin || length < 4 || begin > data.size() || length > data.size() - begin ||
        data[begin] != 0xff || data[begin + 1] != 0xd8) return {};
    return data.subspan(begin, length);
}

JpegPrefix inspectArchiveJpeg(std::span<const std::uint8_t> bytes) {
    JpegPrefix info;
    if (bytes.size() < 2 || bytes[0] != 0xff || bytes[1] != 0xd8) return {};
    for (size_t cursor = 2; cursor < bytes.size();) {
        if (bytes[cursor++] != 0xff) return {};
        while (cursor < bytes.size() && bytes[cursor] == 0xff) ++cursor;
        if (cursor + 3 > bytes.size()) return {};
        const auto marker = bytes[cursor++];
        const size_t size = (static_cast<size_t>(bytes[cursor]) << 8) | bytes[cursor + 1];
        if (size < 2 || size > bytes.size() - cursor) return {};
        const auto body = bytes.subspan(cursor + 2, size - 2);
        cursor += size;
        if (marker == 0xda) return info;
        if (marker == 0xe1 && body.size() >= 6 && std::memcmp(body.data(), "Exif\0\0", 6) == 0) {
            const auto tiff = body.subspan(6);
            info.orientation = readExifOrientation(tiff);
            info.thumbnail = exifThumbnail(tiff);
        }
        if (marker == 0xe2 || marker == 0xeb) info.profiled = true;
        if ((marker == 0xc0 || marker == 0xc2) && body.size() >= 6) {
            info.height = (static_cast<unsigned>(body[1]) << 8) | body[2];
            info.width = (static_cast<unsigned>(body[3]) << 8) | body[4];
            info.baseline = marker == 0xc0 && body[0] == 8 && (body[5] == 1 || body[5] == 3);
        }
    }
    return {};
}

enum class ArchiveJpegStage { Writing, Verified, Failed };

class GrowingJpeg {
public:
    GrowingJpeg(const ArchiveTempImage& source, const std::atomic<std::uint64_t>& latest,
                std::uint64_t generation, const std::atomic<ArchiveJpegStage>& stage)
        : file_(source.openRead()), latest_(latest), generation_(generation), stage_(stage) {}
    ~GrowingJpeg() { if (file_ != INVALID_HANDLE_VALUE) CloseHandle(file_); }

    bool stopped() const {
        return latest_.load(std::memory_order_relaxed) != generation_ ||
               stage_.load(std::memory_order_acquire) == ArchiveJpegStage::Failed;
    }
    size_t read(std::uint8_t* data, size_t size) {
        if (file_ == INVALID_HANDLE_VALUE || stopped()) return 0;
        if (!replay_.empty()) {
            const auto count = std::min(size, replay_.size());
            std::memcpy(data, replay_.data(), count);
            replay_ = replay_.subspan(count);
            return count;
        }
        while (!stopped()) {
            const bool finished = stage_.load(std::memory_order_acquire) == ArchiveJpegStage::Verified;
            DWORD read{};
            if (!ReadFile(file_, data, static_cast<DWORD>(size), &read, nullptr)) return 0;
            if (read || finished) return read;
            Sleep(2);
        }
        return 0;
    }
    void rewindPrefix(std::span<const std::uint8_t> prefix) { replay_ = prefix; }

private:
    HANDLE file_;
    const std::atomic<std::uint64_t>& latest_;
    const std::uint64_t generation_;
    const std::atomic<ArchiveJpegStage>& stage_;
    std::span<const std::uint8_t> replay_;
};

struct ArchiveParallelPixels {
    StreamPixels preview;
    unsigned width{}, height{}, orientation{1};
    double elapsed{};
};

ArchiveParallelPixels readArchivePreview(const ArchiveTempImage& temp, const DecodeRequest& request,
                                         const std::atomic<std::uint64_t>& latest,
                                         const std::atomic<ArchiveJpegStage>& stage) {
    const auto start = std::chrono::steady_clock::now();
    GrowingJpeg input(temp, latest, request.generation, stage);
    ArchiveData prefix(128 * 1024);
    size_t amount{};
    while (amount < prefix.size()) {
        const auto read = input.read(prefix.data() + amount, prefix.size() - amount);
        if (!read) break;
        amount += read;
    }
    prefix.resize(amount);
    if (input.stopped()) return {};
    const auto info = inspectArchiveJpeg(prefix);
    // Only cap speculative work while the archive reader is still verifying the entry.
    if (!info.width || !info.height ||
        static_cast<std::uint64_t>(info.width) * info.height > archiveTempPixels) return {};
    const unsigned orient = request.autoExif ? info.orientation : 1;
    if (request.archivePreview && orient == 1 && !info.profiled && !info.thumbnail.empty()) {
        auto embeddedPreview = readStream({}, latest, request.generation, RegionDecoder::Jpeg, false, {256u, 256u},
                                          nullptr, nullptr, false, nullptr, false, nullptr, false, {}, info.thumbnail);
        if (!embeddedPreview.pixels.bgra.empty() && !input.stopped()) {
            const auto notice = request.archivePreview;
            {
                std::lock_guard lock(notice->mutex);
                notice->thumbnail = std::make_shared<PixelBuffer>(std::move(embeddedPreview.pixels));
            }
            PostMessageW(notice->window, archiveThumbnailReady, 0, 0);
        }
    }
    if (!info.baseline || info.profiled || request.jpegFitWidth || request.jpegQuickOnly || input.stopped()) return {};
    input.rewindPrefix(prefix);
    const IppViewJpegSource growing{&input, [](void* context, std::uint8_t* bytes, size_t size) {
        return static_cast<GrowingJpeg*>(context)->read(bytes, size);
    }};
    const bool transpose = orient >= 5;
    const auto [width, height] = previewSize(transpose ? info.height : info.width, transpose ? info.width : info.height,
                                             request.maxWidth, request.maxHeight);
    auto preview = readStream({}, latest, request.generation, RegionDecoder::Jpeg, false,
                              transpose ? std::pair{height, width} : std::pair{width, height},
                              nullptr, nullptr, false, nullptr, false, nullptr, false, {false, orient}, {}, nullptr, &growing);
    return {std::move(preview), info.width, info.height, orient, std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - start).count()};
}

bool transformStreamPixels(IWICImagingFactory* factory, IWICColorContext* profile, unsigned orient, StreamPixels& result,
                           std::uint64_t byteLimit = previewByteLimit, std::pair<unsigned, unsigned> fit = {}) {
    auto& pixels = result.pixels;
    pixels.linear = orientLinear(std::move(pixels.linear), orient);
    if (result.mappedColor) profile = nullptr;
    if (orient == 1 && !profile) return true;
    ComPtr<IWICBitmap> bitmap;
    if (FAILED(factory->CreateBitmapFromMemory(pixels.width, pixels.height, GUID_WICPixelFormat32bppPBGRA,
               pixels.width * 4, static_cast<UINT>(pixels.bgra.size()), pixels.bgra.data(), &bitmap))) return false;
    ComPtr<IWICBitmapSource> source = bitmap;
    if (!applyOrientation(factory, source, orient)) return false;
    if (fit.first && fit.second) {
        ComPtr<IWICBitmapScaler> scaler;
        if (FAILED(factory->CreateBitmapScaler(&scaler)) ||
            FAILED(scaler->Initialize(source.Get(), fit.first, fit.second, WICBitmapInterpolationModeFant))) return false;
        source = scaler;
    }
    if (profile && !applyColor(factory, source, profile)) return false;
    if (orient == 1 && !fit.first && pixels.bgra.size() > 8 * MiB) {
        // Color conversion is pixel-local. Copy each converted band over its
        // input to avoid a second full viewport output buffer.
        const unsigned stride = pixels.width * 4;
        const unsigned bandHeight = std::max(1u, 1024 * 1024 / stride);
        std::vector<std::uint8_t> band(stride * bandHeight);
        for (unsigned y = 0; y < pixels.height; y += bandHeight) {
            const unsigned rows = std::min(bandHeight, pixels.height - y);
            const WICRect area{0, static_cast<INT>(y), static_cast<INT>(pixels.width), static_cast<INT>(rows)};
            const unsigned bytes = stride * rows;
            if (FAILED(source->CopyPixels(&area, stride, bytes, band.data()))) return false;
            std::memcpy(pixels.bgra.data() + static_cast<size_t>(y) * stride, band.data(), bytes);
        }
        return true;
    }
    PixelBuffer transformed;
    if (!readPixels(source.Get(), transformed, byteLimit)) return false;
    transformed.linear = std::move(pixels.linear);
    pixels = std::move(transformed);
    return true;
}

std::shared_ptr<const LinearPixels> jpegGainPlane(StreamFile file,
        std::span<const std::uint8_t> bytes, std::uint64_t size,
        const std::atomic<std::uint64_t>& latest, std::uint64_t generation, const PixelBuffer& base,
        const IppViewStreamRegion& area, IWICColorContext* profile, bool detail, bool* deferred = nullptr) {
    const auto cancelled = [&] { return latest.load(std::memory_order_relaxed) != generation; };
    if (cancelled() || base.bgra.empty() || size < 16 || (bytes.empty() ? !file : size != bytes.size())) return {};
    try {
        std::vector<std::uint8_t> window;
        std::uint64_t start{};
        auto read = [&](std::uint64_t offset, size_t count) -> jpeg_gain::Bytes {
            if (cancelled() || offset > size || count > size - offset || count > jpeg_gain::maxEncoded) return {};
            if (!bytes.empty()) return bytes.subspan(offset, count);
            if (offset < start || offset + count > start + window.size()) {
                start = size;
                window.resize(std::min<std::uint64_t>(size - offset, std::max<size_t>(count, 4096)));
                if (_fseeki64(file.get(), static_cast<__int64>(offset), SEEK_SET)) return {};
                for (size_t i = 0; i < window.size();) {
                    const auto chunk = std::min<size_t>(window.size() - i, 256 * 1024);
                    if (cancelled() || fread(window.data() + i, 1, chunk, file.get()) != chunk)
                        return {};
                    i += chunk;
                }
                start = offset;
            }
            return jpeg_gain::Bytes(window).subspan(offset - start, count);
        };
        jpeg_gain::Header primary, map;
        if (!jpeg_gain::locate(read, size, primary) || primary.width != area.source_width ||
            primary.height != area.source_height) return {};
        // Foreground first paint only needs the verified secondary header.
        // Reuse the same bounded range check for the full reconstruction.
        const auto part = [&](size_t pos, size_t length) -> jpeg_gain::Bytes {
            if (pos > primary.gain.length || length > primary.gain.length - pos) return {};
            return read(primary.gain.offset + pos, length);
        };
        if (!jpeg_gain::inspect(part, map, false) || !(map.iso ? primary.iso : primary.xmp) ||
            map.width > primary.width || map.height > primary.height ||
            std::abs(static_cast<double>(map.width) * primary.height / map.height / primary.width - 1) > .02 ||
            static_cast<std::uint64_t>(map.width) * map.height > 36'000'000 || cancelled()) return {};
        if (deferred) {
            *deferred = true;
            return {};
        }
        const auto linearBytes = static_cast<std::uint64_t>(base.width) * base.height * 8;
        MEMORYSTATUSEX memory{sizeof(memory)};
        const auto budget = linearBytes + primary.gain.length + nativeRegionByteLimit;
        if (linearBytes > 2 * (detail ? nativeRegionByteLimit : previewByteLimit) ||
            !GlobalMemoryStatusEx(&memory) || budget > memory.ullAvailPhys / 8 ||
            budget > memory.ullAvailVirtual / 4 || budget > memory.ullAvailPageFile / 8) return {};
        const auto encoded = read(primary.gain.offset, primary.gain.length);
        file.reset();
        if (encoded.empty() || cancelled()) return {};
        jpeg_gain::BaseColor color;
        std::vector<std::uint8_t> icc;
        if (profile) {
            UINT length{};
            if (FAILED(profile->GetProfileBytes(0, nullptr, &length)) || length < 128 || length > 4 * MiB) return {};
            icc.resize(length);
            if (FAILED(profile->GetProfileBytes(length, icc.data(), &length)) || length != icc.size()) return {};
        }
        if (!color.configure(icc)) return {};
        auto crop = jpeg_gain::gainCrop(base, area, map);
        const bool native = static_cast<std::uint64_t>(crop.width) * crop.height * 4 <= nativeRegionByteLimit;
        const auto limits = native ? std::pair{crop.width, crop.height} :
            previewSize(map.width, map.height, map.width, map.height);
        const auto gain = readStream({}, latest, generation, RegionDecoder::Jpeg, false, limits,
                                     native ? &crop : nullptr, nullptr, false, nullptr, false, nullptr, false, {}, encoded);
        if (!native) crop = {gain.pixels.width, gain.pixels.height, 0, 0, gain.pixels.width, gain.pixels.height};
        return jpeg_gain::reconstruct(base, gain.pixels, area, crop, map.metadata, color, cancelled);
    } catch (const std::bad_alloc&) {
        return {};
    }
}

bool streamPreview(const DecodeRequest& request, const std::atomic<std::uint64_t>& latest,
                   IWICImagingFactory* factory, IWICColorContext* profile, unsigned orient,
                   REFGUID container, unsigned width, unsigned height, unsigned previewWidth,
                   unsigned previewHeight, Image& image, DecodeTiming* timing, std::span<const std::uint8_t> bytes,
                   ArchiveParallelPixels* archiveParallel, bool& progressive) {
    RegionDecoder decoder{};
    if (IsEqualGUID(container, GUID_ContainerFormatJpeg)) decoder = RegionDecoder::Jpeg;
    else if (IsEqualGUID(container, GUID_ContainerFormatPng)) decoder = RegionDecoder::Png;
    else return false;
    if (request.jpegQuickOnly && decoder != RegionDecoder::Jpeg) return false;

    const bool needsRows = previewWidth < width || previewHeight < height;
    std::pair pngDisplayLimits{request.maxWidth, request.maxHeight};
    std::shared_ptr<PngRowCache> cache;
    if (decoder == RegionDecoder::Png && needsRows && !request.thumbnail && !request.diskCache &&
        static_cast<std::uint64_t>(width) * height * 4 > 96 * MiB) {
        // Keep a sharper full-image fallback for zooms outside the native-resolution crop.
        std::tie(previewWidth, previewHeight) = previewSize(width, height, std::max(previewWidth, 2304u),
                                                           std::max(previewHeight, 2304u));
        pngDisplayLimits = {std::max(pngDisplayLimits.first, 2304u), std::max(pngDisplayLimits.second, 2304u)};
    }
    if (decoder == RegionDecoder::Png && needsRows && !request.thumbnail && request.cachePngRows && bytes.empty()) {
        const auto fullBytes = static_cast<std::uint64_t>(width) * height * 4;
        if (fullBytes <= pngRowCacheBudget)
            cache = PngRowCache::memory(width, height, {0, 0, width, height}, !request.diskCache && fullBytes > 8 * MiB);
        if (!cache) {
            // Keep enough scanlines for the usual centre zoom, including mid-range steps.
            const bool largeCanvas = request.maxWidth >= 3840 && request.maxHeight >= 2160;
            // At 4K, keep a central native viewport with a small margin.
            const auto centre = largeCanvas ? std::pair{4160u, 2368u} : std::pair{4992u, 3328u};
            const std::array crops{centre, std::pair{3072u, 2304u}, std::pair{1536u, 1152u}};
            for (const auto& [w, h] : crops) {
                const unsigned cropWidth = std::min(width, orient >= 5 ? h : w);
                const unsigned cropHeight = std::min(height, orient >= 5 ? w : h);
                if (cropWidth == width && cropHeight == height) continue;
                cache = PngRowCache::memory(width, height,
                    {(width - cropWidth) / 2, (height - cropHeight) / 2, cropWidth, cropHeight}, true);
                if (cache) break;
            }
        }
    }
    bool jpegQuarterPreview = false;
    std::pair<unsigned, unsigned> quickFit;
    if (decoder == RegionDecoder::Jpeg && request.jpegFitWidth && request.jpegFitHeight) {
        const unsigned fitWidth = orient >= 5 ? request.jpegFitHeight : request.jpegFitWidth;
        const unsigned fitHeight = orient >= 5 ? request.jpegFitWidth : request.jpegFitHeight;
        const double fit = std::min({1.0, static_cast<double>(fitWidth) / width, static_cast<double>(fitHeight) / height});
        const unsigned quarterWidth = (width + 3) / 4;
        const unsigned quarterHeight = (height + 3) / 4;
        jpegQuarterPreview = quarterWidth >= width * fit && quarterHeight >= height * fit &&
                             quarterWidth <= previewWidth && quarterHeight <= previewHeight &&
                             (quarterWidth < previewWidth || quarterHeight < previewHeight);
        if (jpegQuarterPreview && profile && request.jpegResizeQuickPreview) {
            const Point canvas{static_cast<float>(request.jpegFitWidth), static_cast<float>(request.jpegFitHeight)};
            const Point source{static_cast<float>(image.width), static_cast<float>(image.height)};
            const auto raster = pixelBounds(View{}.bounds(canvas, source));
            const auto w = static_cast<unsigned>(std::max(1.0f, raster.width()));
            const auto h = static_cast<unsigned>(std::max(1.0f, raster.height()));
            if (static_cast<std::uint64_t>(w) * h * 5 < static_cast<std::uint64_t>(quarterWidth) * quarterHeight * 4)
                quickFit = {w, h};
        }
    }
    if (request.jpegQuickOnly && !jpegQuarterPreview) return false;
    const bool allowUnmanagedPng = !request.embeddedIcc ||
        static_cast<std::uint64_t>(width) * height * 4 > IPPVIEW_WIC_SOURCE_BYTE_LIMIT;
    const bool useParallel = archiveParallel && decoder == RegionDecoder::Jpeg && !profile && !jpegQuarterPreview &&
        archiveParallel->width == width && archiveParallel->height == height && archiveParallel->orientation == orient &&
        !archiveParallel->preview.pixels.bgra.empty();
    if (timing) timing->archiveParallelUsed = useParallel;
    const bool wantGain = decoder == RegionDecoder::Jpeg && request.advancedColor;
    const bool retainScans = decoder == RegionDecoder::Jpeg && request.retainJpegScans && needsRows &&
                             !request.speculative && !request.thumbnail && !request.jpegQuickOnly;
    StreamFile gainReader(nullptr, fclose);
    auto result = useParallel ? std::move(archiveParallel->preview) :
        readStream(request.path, latest, request.generation, decoder, profile != nullptr,
                             {previewWidth, previewHeight}, nullptr, cache.get(), false, nullptr,
                             jpegQuarterPreview, timing, request.jpegQuickOnly,
                             {allowUnmanagedPng, orient, decoder == RegionDecoder::Png && request.autoExif
                                 ? pngDisplayLimits : std::pair<unsigned, unsigned>{}, request.embeddedIcc,
                              decoder == RegionDecoder::Png && request.advancedColor,
                              profile != nullptr},
                             bytes, image.archiveTemp.get(), nullptr, wantGain ? &gainReader : nullptr,
                             request.thumbnail ? StreamWork::Thumbnail :
                             request.speculative ? StreamWork::Bounded : StreamWork::Display, &progressive,
                             retainScans ? &image.jpegScans : nullptr);
    if (result.pixels.bgra.empty()) return false;
    const auto transformStart = timing ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    if (!result.quarterJpegPreview) quickFit = {};
    orient = result.orientation;
    if (wantGain) {
        if (useParallel && image.archiveTemp) gainReader.reset(openArchiveReader(*image.archiveTemp));
        result.pixels.linear = jpegGainPlane(std::move(gainReader), bytes, image.fileBytes,
            latest, request.generation, result.pixels, {width, height, 0, 0, width, height}, profile, false,
            request.deferGainMap ? &image.gainMapPending : nullptr);
        if (latest.load(std::memory_order_relaxed) != request.generation) return false;
    }
    if (!transformStreamPixels(factory, profile, orient, result, previewByteLimit, quickFit)) return false;
    if (timing) timing->transformMs = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - transformStart).count();
    image.preview = std::move(result.pixels);
    image.alpha = result.alpha;
    image.quarterJpegPreview = result.quarterJpegPreview;
    image.progressiveJpeg = decoder == RegionDecoder::Jpeg && progressive;
    image.colorManaged = result.mappedColor || profile != nullptr;
    image.decodedColor = result.mappedColor;
    image.toneMapped = result.toneMapped ||
        (decoder == RegionDecoder::Jpeg && image.preview.linear && image.preview.linear->hdr);
    if (image.toneMapped || image.decodedColor) image.jpegScans.reset();
    image.exifOrientation = orient;
    image.width = orient >= 5 ? height : width;
    image.height = orient >= 5 ? width : height;
    image.regionDecoder = decoder;
    image.backend = decoder == RegionDecoder::Jpeg ? L"libjpeg-turbo" : L"libpng";
    if (decoder == RegionDecoder::Jpeg && image.toneMapped) image.backend = L"libjpeg-turbo (Ultra HDR)";
    if (cache && cache->seal(result.alpha)) image.pngRows = std::move(cache);
    return true;
}

IppViewStreamRegion sourceRegion(ImageRegion r, unsigned width, unsigned height, unsigned exifOrientation) {
    const auto flippedX = width - r.x - r.width;
    const auto flippedY = height - r.y - r.height;
    switch (exifOrientation) {
    case 2: return {width, height, flippedX, r.y, r.width, r.height};
    case 3: return {width, height, flippedX, flippedY, r.width, r.height};
    case 4: return {width, height, r.x, flippedY, r.width, r.height};
    case 5: return {height, width, r.y, r.x, r.height, r.width};
    case 6: return {height, width, r.y, flippedX, r.height, r.width};
    case 7: return {height, width, flippedY, flippedX, r.height, r.width};
    case 8: return {height, width, flippedY, r.x, r.height, r.width};
    default: return {width, height, r.x, r.y, r.width, r.height};
    }
}

RegionResult readStreamRegion(const RegionRequest& request, const std::atomic<std::uint64_t>& latest) {
    const auto bytes = request.archiveData ? std::span<const std::uint8_t>(*request.archiveData) : std::span<const std::uint8_t>{};
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICColorContext> profile;
    if (request.exifOrientation != 1 || request.colorManaged) {
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_PPV_ARGS(&factory)))) return {};
    }
    if (request.colorManaged) {
        ComPtr<IWICBitmapDecoder> decoder;
        ComPtr<IWICBitmapFrameDecode> frame;
        if (FAILED(openWicDecoder(factory.Get(), request.path, bytes, &decoder, request.archiveTemp)) ||
            FAILED(decoder->GetFrame(0, &frame))) return {};
        profile = embeddedProfile(factory.Get(), frame.Get());
        if (!profile) return {};
    }
    const auto region = sourceRegion(request.region, request.width, request.height, request.exifOrientation);
    const auto limits = request.exifOrientation >= 5 ? std::pair{request.outputHeight, request.outputWidth} :
                                                       std::pair{request.outputWidth, request.outputHeight};
    std::shared_ptr<PngRowCache> capture;
    if (request.retainPngRows && !request.pngRows && bytes.empty()) {
        constexpr unsigned margin = 144;
        const unsigned left = region.x - std::min(region.x, margin);
        const unsigned top = region.y - std::min(region.y, margin);
        const unsigned right = std::min(region.source_width, region.x + region.width + margin);
        const unsigned bottom = std::min(region.source_height, region.y + region.height + margin);
        const ImageRegion expanded{left, top, right - left, bottom - top};
        // The raw crop may contain more pixels than the detail texture. The
        // shared PNG budget still caps the combined centre and viewport caches.
        constexpr auto limit = 38 * MiB;
        const ImageRegion area = static_cast<std::uint64_t>(expanded.width) * expanded.height * 4 <= limit ?
            expanded : ImageRegion{region.x, region.y, region.width, region.height};
        if (static_cast<std::uint64_t>(area.width) * area.height * 4 <= limit)
            capture = PngRowCache::memory(region.source_width, region.source_height, area, true);
    }
    const bool native = request.advancedColor && request.decoder == RegionDecoder::Png;
    const bool wantGain = request.advancedColor && request.decoder == RegionDecoder::Jpeg;
    auto scans = request.jpegScans;
    StreamFile gainReader(nullptr, fclose);
    auto result = readStream(request.path, latest, request.generation, request.decoder,
                             profile != nullptr, limits, &region, native ? nullptr : request.pngRows.get(),
                             false, capture.get(), false, nullptr, false,
                             {.allowUnmanaged = true, .mapColor = request.embeddedIcc, .captureLinear = native,
                              .mapJpegCmyk = request.mapJpegCmyk}, bytes, request.archiveTemp.get(),
                             nullptr, wantGain ? &gainReader : nullptr, StreamWork::Display, nullptr,
                             request.retainJpegScans && !wantGain ? &scans : nullptr);
    if (wantGain) {
        result.pixels.linear = jpegGainPlane(std::move(gainReader), bytes, request.fileBytes,
            latest, request.generation, result.pixels, region, profile.Get(), true);
        if (latest.load(std::memory_order_relaxed) != request.generation) return {};
    }
    if (result.pixels.bgra.empty() ||
        !transformStreamPixels(factory.Get(), profile.Get(), request.exifOrientation, result,
                               nativeRegionByteLimit)) return {};
    if (capture && !capture->seal(result.alpha)) capture.reset();
    RegionResult output{std::move(result.pixels), std::move(capture)};
    output.jpegScans = std::move(scans);
    return output;
}
#endif

} // namespace

std::shared_ptr<PngRowCache> Image::pngCacheFor(ImageRegion area) const {
#ifdef IPPVIEW_STREAM_CODECS
    const auto region = sourceRegion(area, width, height, exifOrientation);
    if (pngRows && pngRows->covers(region)) return pngRows;
    if (pngViewportRows && pngViewportRows->covers(region)) return pngViewportRows;
#else
    (void)area;
#endif
    return {};
}

bool Image::hasCachedPngRegion(ImageRegion area) const { return pngCacheFor(area) != nullptr; }

std::shared_ptr<PngRowCache> buildPngDiskCache(const PngCacheRequest& request, const std::atomic<std::uint64_t>& latest) {
#ifdef IPPVIEW_STREAM_CODECS
    const auto current = [&] { return latest.load(std::memory_order_relaxed) == request.generation; };
    if (!current() || !wantsPngDiskCache(request.width, request.height, request.diskOptions)) return {};
    const HANDLE thread = GetCurrentThread();
    struct Background {
        HANDLE thread;
        bool active;
        ~Background() { if (active) SetThreadPriority(thread, THREAD_MODE_BACKGROUND_END); }
    } background{thread, SetThreadPriority(thread, THREAD_MODE_BACKGROUND_BEGIN) != FALSE};
    const auto original = [&] {
        return sameSourceRevision(request.path, request.fileBytes, request.modified);
    };
    if (!original()) return {};
    if (request.source && request.source->fullImage()) {
        if (request.source->moveToDisk(request.diskOptions, current) && current() && original()) return request.source;
        return {};
    }
    auto cache = PngRowCache::disk(request.width, request.height, request.diskOptions);
    if (!cache) return {};
    const auto result = readStream(request.path, latest, request.generation, RegionDecoder::Png,
                                   request.colorManaged, {}, nullptr, cache.get(), true, nullptr,
                                   false, nullptr, false, {.allowUnmanaged = true, .mapColor = request.mapPngColor});
    if (result.ok && current() && original() && cache->seal(result.alpha)) return cache;
#else
    (void)request;
    (void)latest;
#endif
    return {};
}

std::pair<unsigned, unsigned> previewSize(unsigned width, unsigned height, unsigned maxWidth, unsigned maxHeight) {
    const double ratio = std::min({1.0, static_cast<double>(maxWidth) / width,
        static_cast<double>(maxHeight) / height, std::sqrt(static_cast<double>(previewByteLimit) / 4 / width / height)});
    return {std::max(1u, static_cast<unsigned>(width * ratio)), std::max(1u, static_cast<unsigned>(height * ratio))};
}

namespace {

bool copyExternalSource(IWICImagingFactory* factory, ComPtr<IWICBitmapSource> source,
                        IWICColorContext* profile, unsigned orient, const DecodeRequest& request, Image& image,
                        std::uint64_t byteLimit = previewByteLimit, std::uint64_t sourcePixelLimit = extendedPixelLimit) {
    UINT width{}, height{};
    if (FAILED(source->GetSize(&width, &height)) || !width || !height ||
        static_cast<std::uint64_t>(width) * height > sourcePixelLimit) return false;
    const bool transposed = orient >= 5;
    const unsigned displayWidth = transposed ? height : width;
    const unsigned displayHeight = transposed ? width : height;
    const auto [w, h] = request.exactPreviewSize ? std::pair{request.maxWidth, request.maxHeight} :
        previewSize(displayWidth, displayHeight, request.maxWidth, request.maxHeight);
    if (!w || !h || w > displayWidth || h > displayHeight ||
        static_cast<std::uint64_t>(w) * h * 4 > byteLimit) return false;
    const unsigned sw = transposed ? h : w, sh = transposed ? w : h;
    bool managed{};
    if (!convertBgra(factory, source, request.embeddedIcc ? profile : nullptr,
                     PixelAlpha::Premultiplied, &managed)) return false;
    if (sw != width || sh != height) {
        ComPtr<IWICBitmapScaler> scaler;
        if (FAILED(factory->CreateBitmapScaler(&scaler)) ||
            FAILED(scaler->Initialize(source.Get(), sw, sh, WICBitmapInterpolationModeFant))) return false;
        source = scaler;
    }
    if (!applyOrientation(factory, source, orient)) return false;
    PixelBuffer pixels;
    if (!readPixels(source.Get(), pixels, byteLimit)) return false;
    image.width = displayWidth;
    image.height = displayHeight;
    image.exifOrientation = orient;
    image.colorManaged = managed;
    image.hasEmbeddedIcc = profile != nullptr;
    image.preview = std::move(pixels);
    return true;
}

ComPtr<IWICImagingFactory> externalFactory() {
    ComPtr<IWICImagingFactory> result;
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&result));
    return result;
}

PixelBuffer copyFullPicture(IWICImagingFactory* factory, ComPtr<IWICBitmapSource> source,
                            IWICColorContext* profile, PixelAlpha alpha);
} // namespace

bool copyExternalPixels(const ExternalPixels& pixels, const DecodeRequest& request, Image& image,
                        std::optional<PixelAlpha> full, bool region) {
    const auto bytes = static_cast<std::uint64_t>(pixels.stride) * pixels.height;
    if (bytes > UINT_MAX || pixels.orientation < 1 || pixels.orientation > 8) return false;
    auto factory = externalFactory();
    ComPtr<IWICBitmap> bitmap;
    if (!factory || FAILED(factory->CreateBitmapFromMemory(pixels.width, pixels.height, pixels.format, pixels.stride,
                    static_cast<UINT>(bytes), const_cast<BYTE*>(pixels.data), &bitmap))) return false;
    const auto profile = memoryProfile(factory.Get(), pixels.icc);
    if (full) {
        image.preview = copyFullPicture(factory.Get(), bitmap, request.embeddedIcc ? profile.Get() : nullptr, *full);
        return !image.preview.bgra.empty();
    }
    const bool result = copyExternalSource(factory.Get(), bitmap, profile.Get(), pixels.orientation, request, image,
                                           region ? nativeRegionByteLimit : previewByteLimit);
    if (result) {
        image.hasEmbeddedIcc = !pixels.icc.empty();
        image.preview.linear = readLinearProfile(pixels, request);
        if (!image.preview.linear)
            image.preview.linear = readLinearProfile(factory.Get(), bitmap.Get(), profile.Get(), pixels.orientation, request, region);
    }
    return result;
}

static bool readEmbeddedRaster(std::span<const std::uint8_t> bytes, REFCLSID decoderClass, unsigned fallbackOrientation,
                               const DecodeRequest& request, Image& image) {
    if (bytes.empty() || bytes.size() > 32 * 1024 * 1024) return false;
    auto factory = externalFactory();
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    if (!factory || FAILED(factory->CreateStream(&stream)) ||
        FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(bytes.data()), static_cast<DWORD>(bytes.size()))) ||
        FAILED(CoCreateInstance(decoderClass, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&decoder))) ||
        FAILED(decoder->Initialize(stream.Get(), WICDecodeMetadataCacheOnDemand)) ||
        FAILED(decoder->GetFrame(0, &frame))) return false;
    unsigned orient = request.autoExif ? orientation(frame.Get()) : 1;
    if (request.autoExif && orient == 1) orient = fallbackOrientation;
    const auto profile = embeddedProfile(factory.Get(), frame.Get());
    return copyExternalSource(factory.Get(), frame, profile.Get(), orient, request, image);
}

bool readEmbeddedJpeg(std::span<std::uint8_t> jpeg, unsigned fallbackOrientation,
                      const DecodeRequest& request, Image& image) {
    return jpeg.size() >= 2 && jpeg[0] == 0xff && jpeg[1] == 0xd8 &&
           readEmbeddedRaster(jpeg, CLSID_WICJpegDecoder, fallbackOrientation, request, image);
}

bool readEmbeddedPng(std::span<const std::uint8_t> png, const DecodeRequest& request, Image& image) {
    return readEmbeddedRaster(png, CLSID_WICPngDecoder, 1, request, image);
}

bool readPngColorFrame(std::span<const std::uint8_t> bytes, unsigned sourceW, unsigned sourceH,
                       unsigned w, unsigned h, bool advanced, PixelBuffer& pixels, bool& hdr) {
#ifdef IPPVIEW_STREAM_CODECS
    if (w > sourceW || h > sourceH) return false;
    static const std::atomic<std::uint64_t> generation{0};
    const IppViewStreamRegion region{sourceW, sourceH, 0, 0, sourceW, sourceH};
    auto result = readStream({}, generation, 0, RegionDecoder::Png, false, {w, h}, &region, nullptr,
                             false, nullptr, false, nullptr, false,
                             {.allowUnmanaged = true, .mapColor = true, .captureLinear = advanced}, bytes);
    if (!result.mappedColor || result.pixels.bgra.empty()) return false;
    pixels = std::move(result.pixels);
    hdr = result.toneMapped;
    return true;
#else
    (void)bytes; (void)sourceW; (void)sourceH; (void)w; (void)h; (void)advanced; (void)pixels; (void)hdr;
    return false;
#endif
}

bool readAnimationPixels(IWICImagingFactory* factory, IWICBitmapFrameDecode* frame,
                         unsigned width, unsigned height, PixelBuffer& pixels, bool& colorManaged,
                         bool embeddedIcc, bool& hasEmbeddedIcc) {
    ComPtr<IWICBitmapSource> source = frame;
    const auto profile = embeddedProfile(factory, frame);
    hasEmbeddedIcc = profile != nullptr;
    if (!convertBgra(factory, source, embeddedIcc ? profile.Get() : nullptr,
                     PixelAlpha::Premultiplied, &colorManaged)) return false;
    UINT sourceWidth{}, sourceHeight{};
    if (FAILED(source->GetSize(&sourceWidth, &sourceHeight))) return false;
    if (width != sourceWidth || height != sourceHeight) {
        ComPtr<IWICBitmapScaler> scaler;
        if (FAILED(factory->CreateBitmapScaler(&scaler)) ||
            FAILED(scaler->Initialize(source.Get(), width, height, WICBitmapInterpolationModeFant))) return false;
        source = scaler;
    }
    return readPixels(source.Get(), pixels);
}

std::span<const std::wstring_view> supportedImageExtensions() {
    static const auto supported = [] {
        std::vector<std::wstring_view> extensions{
        L".jpg", L".jpeg", L".jpe", L".jfif", L".png", L".apng", L".bmp", L".gif", L".ico", L".cur", L".ani", L".tif", L".tiff", L".dib",
        L".jxr", L".wdp", L".hdp",
#ifdef IPPVIEW_WEBP
        L".webp",
#endif
#ifdef IPPVIEW_EXTENDED_CODECS
        L".svg", L".svgz", L".tga", L".dds", L".emf", L".wmf",
#endif
#if defined(IPPVIEW_SYSTEM_CODECS) || defined(IPPVIEW_IPPSTILL_AV1)
        L".avif", L".avifs",
#endif
#if defined(IPPVIEW_SYSTEM_CODECS) || defined(IPPVIEW_IPPSTILL)
        L".heic", L".heif", L".hif", L".heics", L".heifs",
#endif
#ifdef IPPVIEW_JXL
        L".jxl",
#endif
        };
#ifdef IPPVIEW_EXTENDED_CODECS
        extensions.insert(extensions.end(), std::begin(rawImageExtensions), std::end(rawImageExtensions));
#endif
        const auto compatible = compatibleImageExtensions();
        extensions.insert(extensions.end(), compatible.begin(), compatible.end());
        return extensions;
    }();
    return supported;
}

bool isImagePath(const std::filesystem::path& path) {
    auto extension = path.extension().wstring();
    for (auto& letter : extension) letter = static_cast<wchar_t>(std::towlower(letter));
    const auto supported = supportedImageExtensions();
    return std::ranges::find(supported, extension) != supported.end();
}

bool isRawPath(const std::filesystem::path& path) {
#if (defined(IPPVIEW_SYSTEM_CODECS) && defined(IPPVIEW_EXTENDED_CODECS))
    const auto extension = path.extension();
    return std::ranges::any_of(rawImageExtensions, [&](const auto candidate) {
        return _wcsicmp(extension.c_str(), candidate.data()) == 0;
    });
#else
    (void)path;
    return false;
#endif
}

namespace {

constexpr std::uint64_t jxrSourceByteLimit = 64 * MiB;

bool readScRgbJxr(IWICImagingFactory* factory, IWICBitmapFrameDecode* frame,
                  const DecodeRequest& request, const std::atomic<std::uint64_t>& latest,
                  unsigned orientation, Image& image) {
    WICPixelFormatGUID format{};
    if (FAILED(frame->GetPixelFormat(&format))) return false;
    const bool alpha = format == GUID_WICPixelFormat64bppRGBAHalf;
    if (!alpha && format != GUID_WICPixelFormat48bppRGBHalf && format != GUID_WICPixelFormat64bppRGBHalf)
        return false;
    const unsigned channels = format == GUID_WICPixelFormat48bppRGBHalf ? 3 : 4;
    // Some WIC codecs materialize an entire frame even when CopyPixels requests a band.
    if (static_cast<std::uint64_t>(image.width) * image.height * channels * 2 > jxrSourceByteLimit) return false;
    auto [width, height] = request.advancedColor
        ? linearPreviewSize(image.width, image.height, request.maxWidth, request.maxHeight)
        : previewSize(image.width, image.height, request.maxWidth, request.maxHeight);
    ComPtr<IWICBitmapSource> source(frame);
    if (!applyOrientation(factory, source, orientation)) return false;
    if (width != image.width || height != image.height) {
        ComPtr<IWICBitmapScaler> scaler;
        if (FAILED(factory->CreateBitmapScaler(&scaler)) ||
            FAILED(scaler->Initialize(source.Get(), width, height, WICBitmapInterpolationModeFant))) return false;
        source = scaler;
    }
    WICPixelFormatGUID outputFormat{};
    if (FAILED(source->GetPixelFormat(&outputFormat)) || outputFormat != format) return false;
    PixelBuffer preview{width, height, std::vector<std::uint8_t>(static_cast<size_t>(width) * height * 4)};
    std::shared_ptr<LinearPixels> linear;
    if (request.advancedColor) {
        linear = std::make_shared<LinearPixels>();
        linear->width = width;
        linear->height = height;
        linear->hdr = true;
        linear->rgba.resize(static_cast<size_t>(width) * height * 4);
    }
    constexpr unsigned bandRows = 16;
    const unsigned stride = width * channels;
    std::vector<std::uint16_t> band(static_cast<size_t>(stride) * std::min(height, bandRows));
    const float sdrScale = 80.0f / std::max(80.0f, request.sdrWhiteNits);
    for (unsigned y = 0; y < height; y += bandRows) {
        if (latest.load(std::memory_order_relaxed) != request.generation) return false;
        const unsigned rows = std::min(bandRows, height - y);
        const WICRect area{0, static_cast<INT>(y), static_cast<INT>(width), static_cast<INT>(rows)};
        if (FAILED(source->CopyPixels(&area, stride * 2, stride * rows * 2,
                                      reinterpret_cast<BYTE*>(band.data())))) return false;
        for (size_t i = 0; i < static_cast<size_t>(width) * rows; ++i) {
            const auto* encoded = band.data() + i * channels;
            const std::array rgb{halfToFloat(encoded[0]), halfToFloat(encoded[1]), halfToFloat(encoded[2])};
            const float opacity = alpha ? halfToFloat(encoded[3]) : 1.0f;
            const size_t index = static_cast<size_t>(y) * width + i;
            if (linear) storeLinear(*linear, index, rgb, opacity);
            const auto a = std::isfinite(opacity) ? static_cast<unsigned>(std::lround(std::clamp(opacity, 0.0f, 1.0f) * 255)) : 0;
            std::uint8_t sdr[3]{};
            SdrColorTransform::sceneLinear(rgb[0] * sdrScale, rgb[1] * sdrScale, rgb[2] * sdrScale, sdr);
            auto* dest = preview.bgra.data() + index * 4;
            for (unsigned c = 0; c < 3; ++c) dest[c] = static_cast<std::uint8_t>((sdr[2 - c] * a + 127) / 255);
            dest[3] = static_cast<std::uint8_t>(a);
        }
    }
    preview.linear = std::move(linear);
    image.preview = std::move(preview);
    image.alpha = alpha;
    image.exifOrientation = orientation;
    image.colorManaged = image.toneMapped = true;
    image.backend = L"WIC JPEG XR scRGB";
    return true;
}

bool readLargeJxrPreview(IWICImagingFactory* factory, IWICBitmapFrameDecode* frame, IWICColorContext* profile,
                         const DecodeRequest& request, unsigned orient, Image& image) {
    WICPixelFormatGUID format{};
    ComPtr<IWICComponentInfo> component;
    ComPtr<IWICPixelFormatInfo> pixelFormat;
    UINT bits{};
    if (FAILED(frame->GetPixelFormat(&format)) ||
        FAILED(factory->CreateComponentInfo(format, &component)) || FAILED(component.As(&pixelFormat)) ||
        FAILED(pixelFormat->GetBitsPerPixel(&bits)) || !bits) return false;
    const auto rowBytes = (static_cast<std::uint64_t>(image.width) * std::max(32u, bits) + 7) / 8;
    if (rowBytes > jxrSourceByteLimit / image.height) return false;

    // WIC can materialize native JPEG XR pixels. Bound that allocation and convert high-bit-depth
    // input before scaling, so the scaler can use its ordinary PBGRA path.
    if (!copyExternalSource(factory, frame, profile, orient, request, image)) return false;
    image.alpha = mayHaveAlpha(factory, frame, format);
    image.backend = L"Windows Imaging Component";
    return true;
}

} // namespace

namespace {
class TempImageStream final : public Microsoft::WRL::RuntimeClass<
    Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, IStream> {
public:
    explicit TempImageStream(const std::shared_ptr<const ArchiveTempImage>& source) : source_(source), file_(source->openRead()) {}
    ~TempImageStream() { if (valid()) CloseHandle(file_); }
    bool valid() const { return file_ != INVALID_HANDLE_VALUE; }

    STDMETHODIMP Read(void* data, ULONG count, ULONG* read) override {
        if (read) *read = 0;
        if (!count) return S_OK;
        DWORD actual{};
        if (!ReadFile(file_, data, count, &actual, nullptr)) return HRESULT_FROM_WIN32(GetLastError());
        if (read) *read = actual;
        return actual == count ? S_OK : S_FALSE;
    }
    STDMETHODIMP Write(const void*, ULONG, ULONG*) override { return STG_E_ACCESSDENIED; }
    STDMETHODIMP Seek(LARGE_INTEGER offset, DWORD origin, ULARGE_INTEGER* position) override {
        if (origin > STREAM_SEEK_END) return STG_E_INVALIDFUNCTION;
        LARGE_INTEGER actual{};
        if (!SetFilePointerEx(file_, offset, &actual, origin)) return HRESULT_FROM_WIN32(GetLastError());
        if (position) position->QuadPart = actual.QuadPart;
        return S_OK;
    }
    STDMETHODIMP SetSize(ULARGE_INTEGER) override { return STG_E_ACCESSDENIED; }
    STDMETHODIMP CopyTo(IStream*, ULARGE_INTEGER, ULARGE_INTEGER*, ULARGE_INTEGER*) override { return E_NOTIMPL; }
    STDMETHODIMP Commit(DWORD) override { return STG_E_ACCESSDENIED; }
    STDMETHODIMP Revert() override { return STG_E_ACCESSDENIED; }
    STDMETHODIMP LockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return STG_E_INVALIDFUNCTION; }
    STDMETHODIMP UnlockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return STG_E_INVALIDFUNCTION; }
    STDMETHODIMP Stat(STATSTG* stats, DWORD) override {
        if (!stats) return E_POINTER;
        *stats = {};
        stats->type = STGTY_STREAM;
        stats->cbSize.QuadPart = source_->size();
        stats->grfMode = STGM_READ;
        return S_OK;
    }
    STDMETHODIMP Clone(IStream** output) override {
        if (!output) return E_POINTER;
        *output = nullptr;
        LARGE_INTEGER position{};
        if (!SetFilePointerEx(file_, {}, &position, FILE_CURRENT)) return HRESULT_FROM_WIN32(GetLastError());
        auto clone = Microsoft::WRL::Make<TempImageStream>(source_);
        if (!clone) return E_OUTOFMEMORY;
        if (!clone->valid()) return STG_E_READFAULT;
        const auto status = clone->Seek(position, STREAM_SEEK_SET, nullptr);
        if (SUCCEEDED(status)) *output = clone.Detach();
        return status;
    }
private:
    std::shared_ptr<const ArchiveTempImage> source_;
    HANDLE file_;
};
} // namespace

HRESULT openWicDecoder(IWICImagingFactory* factory, const std::filesystem::path& path,
                       std::span<const std::uint8_t> bytes, IWICBitmapDecoder** decoder,
                       const std::shared_ptr<const ArchiveTempImage>& temp) {
    if (temp) {
        auto stream = Microsoft::WRL::Make<TempImageStream>(temp);
        if (!stream) return E_OUTOFMEMORY;
        if (!stream->valid()) return STG_E_READFAULT;
        ComPtr<IWICBitmapDecoder> jpeg;
        const auto created = factory->CreateDecoder(GUID_ContainerFormatJpeg, nullptr, jpeg.GetAddressOf());
        if (FAILED(created)) return created;
        const auto initialized = jpeg->Initialize(stream.Get(), WICDecodeMetadataCacheOnDemand);
        if (SUCCEEDED(initialized)) *decoder = jpeg.Detach();
        return initialized;
    }
    if (bytes.empty())
        return factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, decoder);
    if (bytes.size() > MAXDWORD) return E_INVALIDARG;
    ComPtr<IWICStream> stream;
    HRESULT hr = factory->CreateStream(&stream);
    if (SUCCEEDED(hr)) hr = stream->InitializeFromMemory(const_cast<BYTE*>(bytes.data()), static_cast<DWORD>(bytes.size()));
    return FAILED(hr) ? hr : factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, decoder);
}

namespace {

std::wstring_view detectImageExtension(const std::filesystem::path& path, std::span<const std::uint8_t> bytes) {
    if (!bytes.empty()) return imageSignature({reinterpret_cast<const char*>(bytes.data()), bytes.size()});
    const auto file = takeHandle(CreateFileW(path.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr));
    char header[signatureBytes];
    DWORD count{};
    if (!file || !ReadFile(file.get(), header, sizeof(header), &count, nullptr)) return {};
    return imageSignature({header, count});
}

std::wstring imageExtension(const DecodeRequest& request) {
    return request.archive ? std::filesystem::path(archiveSaveName(request.archive.item().name)).extension().wstring()
                           : request.path.extension().wstring();
}

#if defined(IPPVIEW_IPPSTILL) || defined(IPPVIEW_SYSTEM_CODECS)
bool hasHeifStillExtension(const std::wstring& extension) {
#ifdef IPPVIEW_IPPSTILL_AV1
    if (sameImageExtension(L".avif", extension)) return true;
#endif
    return std::ranges::any_of(std::array{L".heic", L".heif", L".hif"}, [&](auto type) {
        return _wcsicmp(extension.c_str(), type) == 0;
    });
}
#endif

#ifdef IPPVIEW_IPPSTILL
constexpr std::uint64_t ippStillPreviewPixelLimit = extendedPixelLimit;
std::atomic<std::uint64_t> ippStillNativeBytes{}, ippStillNativePeakBytes{};

template<class Decode>
auto readIppStill(const DecodeRequest& request, std::span<const std::uint8_t> bytes,
                  const std::atomic<std::uint64_t>& latest, std::uint64_t maxPixels, Decode decode,
                  DecodeTiming* timing = nullptr)
    -> std::optional<decltype(decode(bytes, request.page, std::function<bool()>{}, maxPixels))> {
    const auto cancelled = [&] { return latest.load(std::memory_order_relaxed) != request.generation; };
    if (cancelled()) throw heif_view::Error(heif_view::ErrorKind::cancelled, "HEIF decode cancelled");
    const auto started = std::chrono::steady_clock::now();
    const auto file = bytes.empty() ? readImageFile(request.path, extendedFileLimit) : std::vector<std::uint8_t>{};
    if (bytes.empty()) bytes = file;
    const auto read = std::chrono::steady_clock::now();
    if (cancelled()) throw heif_view::Error(heif_view::ErrorKind::cancelled, "HEIF decode cancelled");
    if (bytes.empty() || bytes.size() > extendedFileLimit) return {};
    try {
        auto decoded = decode(bytes, request.page, cancelled, maxPixels);
        if (timing) {
            using Ms = std::chrono::duration<double, std::milli>;
            timing->ippStillReadMs = Ms(read - started).count();
            timing->ippStillPrepareMs = Ms(std::chrono::steady_clock::now() - read).count();
        }
        return decoded;
    } catch (const heif_view::Error& error) {
        if (error.kind != heif_view::ErrorKind::unsupported || error.av1FallbackPageCount) throw;
        return {};
    }
}

bool currentIppStillSource(const DecodeRequest& request, const Image& image) {
    return request.archive || (image.ippStillRevision ? fileRevision(request.path) == image.ippStillRevision :
        sameSourceRevision(request.path, image.fileBytes, image.modified));
}

template<class Decode>
auto readIppStillRanges(const std::filesystem::path& path, std::uintmax_t fileBytes,
                        std::filesystem::file_time_type modified, const std::optional<FileRevision>& revision,
                        const std::function<bool()>& cancelled, DecodeTiming* timing, Decode decode)
    -> std::optional<decltype(decode(heif_input::RangeSource{}))> {
    if (!fileBytes || fileBytes > extendedFileLimit) return {};
    const auto current = [&] {
        return !cancelled() && (revision ? fileRevision(path) == revision : sameSourceRevision(path, fileBytes, modified));
    };
    if (!current())
        throw heif_view::Error(heif_view::ErrorKind::cancelled, "HEIF input changed or request cancelled");
    using Clock = std::chrono::steady_clock;
    using Ms = std::chrono::duration<double, std::milli>;
    const auto started = Clock::now();
    const auto handle = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return {};
    const std::unique_ptr<void, decltype(&CloseHandle)> input(handle, CloseHandle);
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(input.get(), &size) || size.QuadPart < 0 ||
        static_cast<std::uint64_t>(size.QuadPart) != fileBytes ||
        !current())
        throw heif_view::Error(heif_view::ErrorKind::cancelled, "HEIF input changed");
    auto readTime = Clock::now() - started;
    std::uint64_t bytesRead{};
    heif_input::RangeSource file{fileBytes, [&](std::uint64_t at, std::span<std::uint8_t> out) {
        const auto reading = timing ? Clock::now() : Clock::time_point{};
        if (cancelled())
            throw heif_view::Error(heif_view::ErrorKind::cancelled, "HEIF decode cancelled");
        if (at > fileBytes || out.size() > fileBytes - at) return false;
        LARGE_INTEGER position{};
        position.QuadPart = static_cast<LONGLONG>(at);
        if (!SetFilePointerEx(input.get(), position, nullptr, FILE_BEGIN)) return false;
        constexpr std::size_t chunkLimit = 256 * 1024;
        while (!out.empty()) {
            if (cancelled())
                throw heif_view::Error(heif_view::ErrorKind::cancelled, "HEIF decode cancelled");
            const auto count = static_cast<DWORD>(std::min(out.size(), chunkLimit));
            DWORD actual{};
            if (!ReadFile(input.get(), out.data(), count, &actual, nullptr) || actual != count) return false;
            bytesRead += actual;
            out = out.subspan(actual);
        }
        if (timing) readTime += Clock::now() - reading;
        return true;
    }};
    auto decoded = decode(std::move(file));
    if (!current())
        throw heif_view::Error(heif_view::ErrorKind::cancelled, "HEIF input changed or request cancelled");
    if (timing) {
        timing->ippStillReadMs = Ms(readTime).count();
        timing->ippStillPrepareMs = Ms(Clock::now() - started - readTime).count();
        timing->ippStillRangeReadBytes = bytesRead;
    }
    return decoded;
}

std::optional<heif_view::BgraSource> readIppStillPreview(const DecodeRequest& request,
        std::span<const std::uint8_t> bytes, const std::atomic<std::uint64_t>& latest,
        Image& image, DecodeTiming* timing) {
    if (request.archive)
        return readIppStill(request, bytes, latest, ippStillPreviewPixelLimit, heif_view::prepareBgra, timing);
    const auto cancelled = [&] { return latest.load(std::memory_order_relaxed) != request.generation; };
    try {
        return readIppStillRanges(request.path, image.fileBytes, image.modified, image.ippStillRevision, cancelled, timing,
            [&](heif_input::RangeSource source) {
                auto decoded = heif_view::prepareBgraRanges(source, request.page, cancelled, ippStillPreviewPixelLimit);
#ifdef IPPVIEW_IPPSTILL_HDR
                if (request.advancedColor && request.embeddedIcc && !decoded.hasLinearHdr() && !decoded.hasAlpha())
                    HeifGainMap::read(std::move(source), request, image, cancelled);
#endif
                return decoded;
            });
    } catch (const heif_view::Error& error) {
        if (error.kind == heif_view::ErrorKind::unsupported && !error.av1FallbackPageCount) return {};
        if (error.kind != heif_view::ErrorKind::rangeLimit) throw;
        // The contiguous reader also supports older files with unusually large metadata boxes.
        return readIppStill(request, bytes, latest, ippStillPreviewPixelLimit, heif_view::prepareBgra, timing);
    }
}

// Supply oriented BGRA to the existing WIC colour transform and area scaler
// on demand. The only persistent BGRA buffer belongs to the target preview.
class IppStillBitmapSource final : public Microsoft::WRL::RuntimeClass<
    Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, IWICBitmapSource> {
public:
    IppStillBitmapSource(const heif_view::BgraSource& source, ImageRegion area,
                         std::function<bool()> cancelled, DecodeTiming* timing = nullptr, bool batchRows = true)
        : source_(&source), area_(area), cancelled_(std::move(cancelled)), alpha_(source.hasAlpha()), timing_(timing),
          batchRows_(batchRows && source.prefersBatchedRows()) {}

    IppStillBitmapSource(const PixelBuffer& pixels, std::function<bool()> cancelled)
        : pixels_(pixels.bgra), area_{0, 0, pixels.width, pixels.height}, cancelled_(std::move(cancelled)),
          alpha_(pixels.alpha == PixelAlpha::Straight) {}

    IppStillBitmapSource(const heif_view::View& pixels, std::function<bool()> cancelled)
        : pixels_(pixels.bgra), area_{0, 0, pixels.width, pixels.height}, cancelled_(std::move(cancelled)),
          alpha_(pixels.alpha) {}

    STDMETHODIMP GetSize(UINT* width, UINT* height) override {
        if (!width || !height) return E_POINTER;
        *width = area_.width;
        *height = area_.height;
        return S_OK;
    }

    STDMETHODIMP GetPixelFormat(WICPixelFormatGUID* format) override {
        if (!format) return E_POINTER;
        *format = alpha_ ? GUID_WICPixelFormat32bppBGRA : GUID_WICPixelFormat32bppPBGRA;
        return S_OK;
    }

    STDMETHODIMP GetResolution(double* x, double* y) override {
        if (!x || !y) return E_POINTER;
        *x = *y = 96.;
        return S_OK;
    }

    STDMETHODIMP CopyPalette(IWICPalette*) override { return WINCODEC_ERR_PALETTEUNAVAILABLE; }

    STDMETHODIMP CopyPixels(const WICRect* rect, UINT stride, UINT bytes, BYTE* buffer) override {
        const WICRect full{0, 0, static_cast<INT>(area_.width), static_cast<INT>(area_.height)};
        const auto& area = rect ? *rect : full;
        if (!buffer || area.X < 0 || area.Y < 0 || area.Width <= 0 || area.Height <= 0) return E_INVALIDARG;
        const ImageRegion crop{static_cast<unsigned>(area.X), static_cast<unsigned>(area.Y),
                               static_cast<unsigned>(area.Width), static_cast<unsigned>(area.Height)};
        if (!ImageRegion{0, 0, area_.width, area_.height}.contains(crop)) return E_INVALIDARG;
        const auto rowBytes = static_cast<std::size_t>(crop.width) * 4;
        if (stride < rowBytes || bytes < rowBytes || crop.height - 1 > (bytes - rowBytes) / stride)
            return E_INVALIDARG;
        const auto started = timing_ ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        try {
            if (batchRows_ && crop.height == 1 && crop.width == area_.width &&
                area_.width >= 512 && area_.width <= 16384 &&
                std::uint64_t(area_.width) * area_.height >= 512u * 1024u) {
                // WIC's area scaler requests single scanlines. Feed it identical
                // bytes from a bounded strip so the decoder can parallelize costly
                // color conversion. Never expand a small region to the whole image.
                const std::lock_guard lock(stripMutex_);
                if (cancelled_ && cancelled_()) return E_ABORT;
                if (!strip_) {
                    const auto rows = std::min(area_.height, static_cast<unsigned>(3 * MiB / rowBytes));
                    strip_.reset(new (std::nothrow) BYTE[rows * rowBytes]);
                    stripCapacity_ = rows;
                }
                if (!strip_) {
                    source_->copyPixels(area_.x, area_.y + crop.y, crop.width, 1, {buffer, bytes}, stride, cancelled_);
                } else {
                    if (crop.y < stripStart_ || crop.y - stripStart_ >= stripRows_) {
                        const auto rows = std::min(stripCapacity_, area_.height - crop.y);
                        stripRows_ = 0;
                        source_->copyPixels(area_.x, area_.y + crop.y, crop.width, rows,
                                            {strip_.get(), rows * rowBytes}, rowBytes, cancelled_);
                        stripStart_ = crop.y;
                        stripRows_ = rows;
                    }
                    std::memcpy(buffer, strip_.get() + (crop.y - stripStart_) * rowBytes, rowBytes);
                }
            } else if (source_) {
                source_->copyPixels(area_.x + crop.x, area_.y + crop.y, crop.width, crop.height,
                                    {buffer, bytes}, stride, cancelled_);
            } else {
                for (unsigned y = 0; y < crop.height; ++y) {
                    if (cancelled_()) return E_ABORT;
                    const auto at = (static_cast<std::size_t>(crop.y + y) * area_.width + crop.x) * 4;
                    std::memcpy(buffer + static_cast<std::size_t>(y) * stride, pixels_.data() + at, rowBytes);
                }
            }
        } catch (const heif_view::Error& error) {
            return error.kind == heif_view::ErrorKind::cancelled ? E_ABORT : E_INVALIDARG;
        } catch (const std::bad_alloc&) {
            return E_OUTOFMEMORY;
        } catch (...) {
            return E_FAIL;
        }
        if (timing_) {
            using Ms = std::chrono::duration<double, std::milli>;
            timing_->ippStillConvertMs += Ms(std::chrono::steady_clock::now() - started).count();
            const auto used = static_cast<std::uint64_t>(stride) * static_cast<unsigned>(area.Height - 1) +
                std::uint64_t{4} * static_cast<unsigned>(area.Width);
            timing_->ippStillLargestSourceCopy = std::max(timing_->ippStillLargestSourceCopy, used);
        }
        return S_OK;
    }

private:
    const heif_view::BgraSource* source_{};
    const std::span<const std::uint8_t> pixels_;
    const ImageRegion area_;
    const std::function<bool()> cancelled_;
    const bool alpha_;
    DecodeTiming* timing_{};
    const bool batchRows_{};
    std::mutex stripMutex_;
    std::unique_ptr<BYTE[]> strip_;
    unsigned stripStart_{}, stripRows_{}, stripCapacity_{};
};

// Each worker uses the full display geometry, ICC transform and Fant filter, so
// a band boundary never resets the sampling phase or clips the filter footprint.
// WIC pulls individual scanlines directly from the shared immutable native planes.
bool copyIppStillColorBands(const heif_view::BgraSource& source, const DecodeRequest& request,
                            const std::function<bool()>& cancelled, Image& image, DecodeTiming* timing) {
    const ImageRegion area{0, 0, source.width(), source.height()};
    const auto count = std::uint64_t(area.width) * area.height;
    if (count < 2 * MiB || count > ippStillPreviewPixelLimit || area.width > 16384 ||
        source.hasAlpha() || source.icc().size() > 16 * 1024) return false;
    const auto [w, h] = request.exactPreviewSize ? std::pair{request.maxWidth, request.maxHeight} :
        previewSize(area.width, area.height, request.maxWidth, request.maxHeight);
    if (!w || w > area.width || h >= area.height || std::uint64_t(w) * h * 4 > previewByteLimit) return false;
    constexpr unsigned maxBands = 6;
    const auto bands = std::min({maxBands, std::thread::hardware_concurrency(), h / 64,
                                 static_cast<unsigned>(count / MiB)});
    if (bands < 2 || cancelled()) return false;

    PixelBuffer pixels;
    pixels.width = w;
    pixels.height = h;
    pixels.bgra.resize(static_cast<std::size_t>(w) * h * 4);
    std::array<DecodeTiming, maxBands> times{};
    std::atomic<bool> failed{};
    // The preview callback only reads the request generation and its atomic latest value.
    const auto stop = [&] { return failed.load(std::memory_order_relaxed) || cancelled(); };
    const auto copy = [&](unsigned band) {
        if (stop()) return false;
        const auto factory = externalFactory();
        if (!factory) return false;
        const auto profile = memoryProfile(factory.Get(), source.icc());
        ComPtr<IWICBitmapSource> bitmap = Microsoft::WRL::Make<IppStillBitmapSource>(
            source, area, stop, timing ? &times[band] : nullptr, false);
        if (!profile || !bitmap || !applyColor(factory.Get(), bitmap, profile.Get())) return false;
        ComPtr<IWICBitmapScaler> scaler;
        if (FAILED(factory->CreateBitmapScaler(&scaler)) ||
            FAILED(scaler->Initialize(bitmap.Get(), w, h, WICBitmapInterpolationModeFant))) return false;
        const auto first = band * h / bands, rows = (band + 1) * h / bands - first;
        const WICRect rect{0, static_cast<INT>(first), static_cast<INT>(w), static_cast<INT>(rows)};
        return SUCCEEDED(scaler->CopyPixels(&rect, w * 4, w * 4 * rows, pixels.bgra.data() + first * w * 4));
    };
    const auto run = [&](unsigned band) {
        try {
            if (!copy(band)) failed = true;
        } catch (...) { failed = true; }
    };
    {
        std::array<std::jthread, maxBands - 1> workers;
        try {
            for (unsigned i = 1; i < bands; ++i) {
                workers[i - 1] = std::jthread([&, i] {
                    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) {
                        failed = true;
                        return;
                    }
                    run(i);
                    CoUninitialize();
                });
            }
        } catch (...) { failed = true; }
        run(0);
    }
    if (stop()) return false;
    if (timing) {
        for (const auto& t : times) {
            timing->ippStillConvertMs = std::max(timing->ippStillConvertMs, t.ippStillConvertMs);
            timing->ippStillLargestSourceCopy = std::max(timing->ippStillLargestSourceCopy, t.ippStillLargestSourceCopy);
        }
    }
    image.width = area.width;
    image.height = area.height;
    image.exifOrientation = 1;
    image.colorManaged = true;
    image.preview = std::move(pixels);
    return true;
}

bool copyIppStillDisplay(ComPtr<IWICBitmapSource> bitmap, std::span<const std::uint8_t> icc,
                         const DecodeRequest& request, const std::function<bool()>& cancelled,
                         Image& image, std::uint64_t byteLimit, bool detail,
                         const heif_view::BgraSource* preview = nullptr, DecodeTiming* timing = nullptr) {
    auto factory = externalFactory();
    if (!factory || !bitmap) return false;
    const auto profile = memoryProfile(factory.Get(), icc);
    const bool copied = preview && request.embeddedIcc && profile &&
        copyIppStillColorBands(*preview, request, cancelled, image, timing);
    if (!copied && (cancelled() || !copyExternalSource(factory.Get(), bitmap, profile.Get(), 1, request, image,
                                                       byteLimit, ippStillPreviewPixelLimit))) return false;
    if (cancelled()) return false;
    image.hasEmbeddedIcc = !icc.empty();
    image.preview.linear = readLinearProfile(factory.Get(), bitmap.Get(), profile.Get(), 1, request, detail);
    return !cancelled();
}

#ifdef IPPVIEW_IPPSTILL_HDR
std::shared_ptr<const LinearPixels> copyIppStillHdr(const heif_view::BgraSource& source, ImageRegion area,
    const DecodeRequest& request, const std::function<bool()>& cancelled, bool detail) {
    if (!request.advancedColor || !source.hasLinearHdr()) return {};
    const auto [width,height] = detail ? std::pair{request.maxWidth,request.maxHeight} :
        linearPreviewSize(area.width,area.height,request.maxWidth,request.maxHeight);
    if (!width || !height || width > area.width || height > area.height ||
        std::uint64_t(width)*height > nativeRegionByteLimit / 8) return {};
    try {
        auto linear = std::make_shared<LinearPixels>();
        linear->width = width;
        linear->height = height;
        linear->hdr = true;
        linear->peakNits = std::max(linear->peakNits,source.hdrPeakNits());
        linear->rgba.resize(static_cast<std::size_t>(width)*height*4);
        for (unsigned y = 0; y < height; ++y) {
            if (cancelled()) return {};
            const auto sy = area.y + sampleCenter(y,area.height,height);
            for (unsigned x = 0; x < width; ++x) {
                const auto sx = area.x + sampleCenter(x,area.width,width);
                const auto [r,g,b,a] = source.hdrPixel(sx,sy);
                storeLinear(*linear,static_cast<std::size_t>(y)*width+x,{r,g,b},a);
            }
        }
        return linear;
    } catch (const std::bad_alloc&) {
        return {};
    }
}
#endif

bool copyIppStillPreview(const heif_view::BgraSource& source, const DecodeRequest& request,
                         const std::function<bool()>& cancelled, Image& image, DecodeTiming* timing) {
    const ImageRegion area{0, 0, source.width(), source.height()};
    const auto started = std::chrono::steady_clock::now();
    if (!copyIppStillDisplay(Microsoft::WRL::Make<IppStillBitmapSource>(source, area, cancelled, timing),
                             source.icc(), request, cancelled, image, previewByteLimit, false, &source, timing)) return false;
#ifdef IPPVIEW_IPPSTILL_HDR
    if (source.hasLinearHdr())
        image.preview.linear = copyIppStillHdr(source,area,request,cancelled,false);
#endif
    image.toneMapped = source.toneMapped();
#ifdef IPPVIEW_IPPSTILL_HDR
    if (image.heifGainMap) {
        image.toneMapped = image.heifGainMap->apply(image.preview, area, cancelled);
        if (!image.toneMapped) image.heifGainMap.reset();
    }
#endif
    // The decoder emits tone-mapped sRGB before WIC, so no source ICC remains to apply.
    image.colorManaged |= image.toneMapped;
    if (timing) {
        using Ms = std::chrono::duration<double, std::milli>;
        timing->ippStillPreviewMs = Ms(std::chrono::steady_clock::now() - started).count();
        timing->ippStillDirectPreview = true;
    }
    return true;
}

bool canRetainIppStillSource(std::uint64_t bytes) {
    MEMORYSTATUSEX memory{sizeof(memory)};
    return bytes && bytes <= ippStillNativeCacheBudget &&
        ippStillNativeBytes.load(std::memory_order_relaxed) <= ippStillNativeCacheBudget - bytes &&
        GlobalMemoryStatusEx(&memory) && bytes <= memory.ullAvailPhys / 8 &&
        bytes <= memory.ullAvailPageFile / 8 && bytes <= memory.ullAvailVirtual / 8;
}

std::shared_ptr<const heif_view::BgraSource> retainIppStillSource(heif_view::BgraSource& source) {
    const auto bytes = source.nativeBytes();
    // Small photo grids can serve a moving viewport without re-reading tiles.
    // Leave larger grids on the range decoder, including all oversized photos.
    if (source.isGrid() && bytes > 24 * MiB) return {};
    if (!canRetainIppStillSource(bytes)) return {};

    auto retained = ippStillNativeBytes.load(std::memory_order_relaxed);
    do {
        if (bytes > ippStillNativeCacheBudget - retained) return {};
    } while (!ippStillNativeBytes.compare_exchange_weak(retained, retained + bytes, std::memory_order_relaxed));

    struct Reservation {
        std::uint64_t bytes;
        ~Reservation() { ippStillNativeBytes.fetch_sub(bytes, std::memory_order_relaxed); }
    };
    struct RetainedSource {
        Reservation budget;
        heif_view::BgraSource source;
        RetainedSource(heif_view::BgraSource&& value, std::uint64_t size) : budget{size}, source(std::move(value)) {}
    };
    try {
        auto owner = std::make_shared<RetainedSource>(std::move(source), bytes);
        const auto* retainedSource = &owner->source;
        auto peak = ippStillNativePeakBytes.load(std::memory_order_relaxed);
        while (peak < retained + bytes &&
               !ippStillNativePeakBytes.compare_exchange_weak(peak, retained + bytes, std::memory_order_relaxed)) {}
        return std::shared_ptr<const heif_view::BgraSource>(std::move(owner), retainedSource);
    } catch (const std::bad_alloc&) {
        ippStillNativeBytes.fetch_sub(bytes, std::memory_order_relaxed);
        return {};
    }
}

template<class Decode>
auto readIppStillRegionSource(const RegionRequest& request, const std::function<bool()>& cancelled, Decode decode)
    -> std::optional<decltype(decode(heif_input::RangeSource{}))> {
    if (request.archiveData) {
        const auto& bytes = *request.archiveData;
        return decode({bytes.size(), [&](std::uint64_t at, std::span<std::uint8_t> dest) {
            if (at > bytes.size() || dest.size() > bytes.size() - at) return false;
            if (!dest.empty()) std::memcpy(dest.data(), bytes.data() + static_cast<std::size_t>(at), dest.size());
            return true;
        }});
    }
    if (request.archiveTemp) return {};
    return readIppStillRanges(request.path, request.fileBytes, request.modified, request.ippStillRevision,
                              cancelled, nullptr, decode);
}

#ifdef IPPVIEW_IPPSTILL_SEQUENCE
// The only presented frame after edits can differ from the primary still item.
std::optional<heif_view::View> readIppStillSingleFrame(const RegionRequest& request,
    const std::function<bool()>& cancelled) try {
    if (cancelled() || request.page) return {};
    return readIppStillRegionSource(request, cancelled, [&](heif_input::RangeSource file) {
        heif_sequence::Sequence sequence(std::move(file), animationPixelLimit, cancelled);
        if (sequence.frameCount() != 1) return heif_view::View{};
        const auto& r = request.region;
        if (r.width) {
            if (sequence.width() != request.width || sequence.height() != request.height) return heif_view::View{};
            return heif_view::renderNativeSequenceRegion(sequence.frameAt(0, cancelled),
                                                         {r.x, r.y, r.width, r.height}, cancelled);
        }
        return heif_view::renderNativeSequence(sequence.frameAt(0, cancelled), sequence.width(), sequence.height(), cancelled);
    });
} catch (const std::runtime_error&) {
    return {};
}
#endif

// Source-resolution SDR pixels keep their phase during a pan. Convert only
// the exposed strips and copy the intersection from the previous immutable crop.
PixelBuffer panIppStill(const RegionRequest& request, const std::function<bool()>& cancelled) {
    const auto& r = request.region;
    const auto& prior = request.previousRegion;
    const auto& old = *request.previousPixels;
    const auto left = std::max(r.x, prior.x), top = std::max(r.y, prior.y);
    const auto right = std::min(r.x + r.width, prior.x + prior.width);
    const auto bottom = std::min(r.y + r.height, prior.y + prior.height);
    if (left >= right || top >= bottom || old.width != prior.width || old.height != prior.height ||
        old.linear || old.alpha != PixelAlpha::Premultiplied ||
        old.bgra.size() != size_t{old.width} * old.height * 4) return {};
    const size_t stride = size_t{r.width} * 4;
    PixelBuffer pixels{r.width, r.height};
    pixels.bgra.resize(stride * r.height);
    const auto destination = [&](unsigned x, unsigned y) {
        return std::span{pixels.bgra}.subspan((y - r.y) * stride + (x - r.x) * 4);
    };
    const auto expose = [&](unsigned x, unsigned y, unsigned w, unsigned h) {
        if (w && h) request.ippStillSource->copyPixels(x, y, w, h, destination(x, y), stride, cancelled);
    };
    expose(r.x, r.y, r.width, top - r.y);
    expose(r.x, bottom, r.width, r.y + r.height - bottom);
    expose(r.x, top, left - r.x, bottom - top);
    expose(right, top, r.x + r.width - right, bottom - top);
    for (unsigned y = top; y < bottom; ++y) {
        if (cancelled()) return {};
        const auto offset = (size_t{y - prior.y} * prior.width + left - prior.x) * 4;
        std::memcpy(destination(left, y).data(), old.bgra.data() + offset, (right - left) * 4);
    }
    return pixels;
}

RegionResult readIppStillRegion(const RegionRequest& request, const std::function<bool()>& cancelled) {
    const auto& r = request.region;
    if (static_cast<std::uint64_t>(r.width) * r.height > nativeRegionByteLimit / 4)
        return {.ippStillStatus = IppStillDetailStatus::Budget};

    const bool reuse = request.ippStillSource != nullptr;
#ifdef IPPVIEW_IPPSTILL_HDR
    std::optional<heif_view::BgraSource> region;
    const heif_view::BgraSource* native = request.ippStillSource.get();
    // A region source is valid only inside its original crop. Rebuild a complete
    // source once on the first detail miss after switching to a cached preview.
    const bool rebuild = !reuse && canRetainIppStillSource(request.ippStillRebuildBytes);
#else
    std::optional<heif_view::View> region;
#endif
    ComPtr<IWICBitmapSource> bitmap;
    std::span<const std::uint8_t> icc;
#ifdef IPPVIEW_IPPSTILL_SEQUENCE
    std::optional<heif_view::View> single;
#endif
    try {
#ifdef IPPVIEW_IPPSTILL_SEQUENCE
        if (request.ippStillSingleFrame) {
            single = readIppStillSingleFrame(request, cancelled);
            if (!single || single->width != r.width || single->height != r.height ||
                single->bgra.size() != std::uint64_t(r.width) * r.height * 4)
                return {.ippStillStatus = IppStillDetailStatus::Unavailable};
            bitmap = Microsoft::WRL::Make<IppStillBitmapSource>(*single, cancelled);
            icc = single->icc;
        } else
#endif
        if (reuse) {
            const auto& source = *request.ippStillSource;
            if (source.width() != request.width || source.height() != request.height)
                return {.ippStillStatus = IppStillDetailStatus::Unavailable};
            if (request.previousPixels && request.outputWidth == r.width && request.outputHeight == r.height &&
                !request.advancedColor && !source.hasAlpha() && source.icc().empty()) {
                auto pixels = panIppStill(request, cancelled);
                if (!pixels.bgra.empty()) return {.pixels = std::move(pixels),
                    .ippStillStatus = IppStillDetailStatus::Ready, .ippStillReusedSource = true};
                if (cancelled()) return {};
            }
            bitmap = Microsoft::WRL::Make<IppStillBitmapSource>(source, r, cancelled);
            icc = source.icc();
        } else {
            const auto decode = [&](heif_input::RangeSource file) {
#ifdef IPPVIEW_IPPSTILL_HDR
                if (rebuild)
                    return heif_view::prepareBgraRanges(std::move(file), request.page, cancelled, ippStillPreviewPixelLimit);
                return heif_view::prepareBgraRegion(std::move(file), request.page, {r.x, r.y, r.width, r.height},
                                                   cancelled, ippStillPreviewPixelLimit);
#else
                return heif_view::decodeRegion(std::move(file), request.page, {r.x, r.y, r.width, r.height},
                                               cancelled, ippStillPreviewPixelLimit);
#endif
            };
            region = readIppStillRegionSource(request, cancelled, decode);
#ifdef IPPVIEW_IPPSTILL_HDR
            if (!region || region->width() != request.width || region->height() != request.height)
                return {.ippStillStatus = IppStillDetailStatus::Unavailable};
            native = &*region;
            bitmap = Microsoft::WRL::Make<IppStillBitmapSource>(*native,r,cancelled);
            icc = native->icc();
#else
            if (!region || region->width != r.width || region->height != r.height ||
                region->bgra.size() != static_cast<std::uint64_t>(r.width) * r.height * 4)
                return {.ippStillStatus = IppStillDetailStatus::Unavailable};
            bitmap = Microsoft::WRL::Make<IppStillBitmapSource>(*region, cancelled);
            icc = region->icc;
#endif
        }
        DecodeRequest settings;
        settings.maxWidth = request.outputWidth;
        settings.maxHeight = request.outputHeight;
        settings.exactPreviewSize = true;
        settings.embeddedIcc = request.embeddedIcc;
        settings.advancedColor = request.advancedColor;
        Image result;
        // Without an ICC profile, the decoder has already produced the same
        // display-space RGB for the whole image and for independently decoded regions.
        if (!copyIppStillDisplay(bitmap, icc, settings, cancelled, result, nativeRegionByteLimit, true) ||
            (!icc.empty() && result.colorManaged != request.colorManaged))
            return {.ippStillStatus = IppStillDetailStatus::Unavailable};
#ifdef IPPVIEW_IPPSTILL_HDR
        if (native && native->hasLinearHdr()) result.preview.linear = copyIppStillHdr(*native,r,settings,cancelled,true);
        if (request.advancedColor && request.heifGainMap && !request.heifGainMap->apply(result.preview, r, cancelled))
            return {.ippStillStatus = IppStillDetailStatus::Unavailable};
#endif
        if (cancelled()) return {};
        if (request.advancedColor && !result.preview.linear)
            return {.ippStillStatus = IppStillDetailStatus::Unavailable};
        RegionResult output{.pixels = std::move(result.preview), .ippStillStatus = IppStillDetailStatus::Ready,
                            .ippStillReusedSource = reuse};
#ifdef IPPVIEW_IPPSTILL_HDR
        if (rebuild && region) output.ippStillSource = retainIppStillSource(*region);
#endif
        return output;
    } catch (const heif_view::Error& error) {
        return {.ippStillStatus = error.kind == heif_view::ErrorKind::cancelled ?
            IppStillDetailStatus::None : IppStillDetailStatus::Unavailable};
    } catch (const std::bad_alloc&) {
        return {.ippStillStatus = IppStillDetailStatus::Budget};
    }
}
#endif

HRESULT readWicFrame(IWICImagingFactory* factory, REFGUID container, const std::filesystem::path& path,
                     std::span<const std::uint8_t> bytes, unsigned page, UINT& pages,
                     ComPtr<IWICBitmapDecoder>& decoder, ComPtr<IWICBitmapFrameDecode>& frame) {
    const bool heif = IsEqualGUID(container, GUID_ContainerFormatHeif);
    if (heif || IsEqualGUID(container, GUID_ContainerFormatTiff)) {
        UINT frameCount{};
        if (SUCCEEDED(decoder->GetFrameCount(&frameCount)) && frameCount) pages = frameCount;
#ifdef IPPVIEW_SYSTEM_CODECS
        if (heif) return readHeifCollectionFrame(factory, path, bytes, page, pages, decoder, frame);
#endif
    }
    return decoder->GetFrame(page, &frame);
}

PixelBuffer copyFullPicture(IWICImagingFactory* factory, ComPtr<IWICBitmapSource> source,
                            IWICColorContext* profile, PixelAlpha alpha) {
    if (!convertBgra(factory, source, profile, alpha)) return {};
    PixelBuffer pixels;
    if (!readPixels(source.Get(), pixels, fullPictureByteLimit)) return {};
    pixels.alpha = alpha;
    return pixels;
}
} // namespace

PixelBuffer readFullPicturePixels(const DecodeRequest& request, const std::atomic<std::uint64_t>& latest,
                                  const std::shared_ptr<const ArchiveTempImage>& temp, PixelAlpha alpha) {
    const auto archive = request.verifiedArchiveData ? ArchiveBytes{request.verifiedArchiveData, ArchiveStatus::Ok} :
        request.archive && !temp ? readArchiveImage(request.archive, latest, request.generation) : ArchiveBytes{};
    if (request.archive && !archive.data && !temp) return {};
    const auto bytesIn = archive.data ? std::span<const std::uint8_t>(*archive.data) : std::span<const std::uint8_t>{};
    auto extension = imageExtension(request);
    for (auto& letter : extension) letter = static_cast<wchar_t>(std::towlower(letter));
#ifdef IPPVIEW_EXTENDED_CODECS
    if (!request.archive && !temp && !request.page && isRawPath(request.path)) {
        Image decoded;
        if (!readRawSensor(request, latest, decoded, true)) return {};
        decoded.preview.alpha = alpha;
        return std::move(decoded.preview);
    }
#endif
    // These readers already reconstruct the whole document. Do not scale it through the preview budget.
    if (!temp && (extension == L".psd" || extension == L".psb" || isJpeg2000Extension(extension))) {
        DecodeResult decoded;
        if (!readCompatiblePicture(extension, request, latest, decoded, bytesIn, alpha)) return {};
        return std::move(decoded.image.preview);
    }
#ifdef IPPVIEW_IPPSTILL
    const auto stillExtension = hasHeifStillExtension(extension);
    const auto detected = !temp && !request.ippStillSingleFrame && !stillExtension ?
        detectImageExtension(request.path, bytesIn) : std::wstring_view{};
#ifdef IPPVIEW_JXL
    if (!request.archive && !request.page && detected == L".jxl")
        return readJxlPicture(request, latest, alpha);
#endif
    if (!temp && (request.ippStillSingleFrame || stillExtension ||
#ifdef IPPVIEW_IPPSTILL_AV1
                  detected == L".avif" ||
#endif
                  detected == L".heic")) {
        try {
            const auto cancelled = [&] { return latest.load(std::memory_order_relaxed) != request.generation; };
            std::optional<heif_view::View> view;
#ifdef IPPVIEW_IPPSTILL_SEQUENCE
            if (request.ippStillSingleFrame) {
                RegionRequest single;
                single.path = request.path;
                single.page = request.page;
                single.archiveData = archive.data;
                if (!archive.data) {
                    single.ippStillRevision = fileRevision(request.path);
                    if (!single.ippStillRevision) return {};
                    single.fileBytes = single.ippStillRevision->bytes;
                }
                view = readIppStillSingleFrame(single, cancelled);
                if (!view || view->bgra.empty()) return {};
            } else
#endif
            {
                const auto decodeView = [](auto bytes, unsigned page, auto stop, std::uint64_t limit) {
                    return heif_view::decode(bytes, page, std::move(stop), limit);
                };
                view = readIppStill(request, bytesIn, latest, fullPictureByteLimit / 4, decodeView);
            }
            if (view) {
                if (cancelled()) return {};
                const bool needsProfile = request.embeddedIcc && !view->icc.empty();
                if (!needsProfile && (!view->alpha || alpha == PixelAlpha::Straight))
                    return {view->width, view->height, std::move(view->bgra), {}, alpha};
                const auto factory = externalFactory();
                if (!factory) return {};
                const auto profile = needsProfile ? memoryProfile(factory.Get(), view->icc) : nullptr;
                auto bitmap = Microsoft::WRL::Make<IppStillBitmapSource>(*view, cancelled);
                if (!bitmap) return {};
                auto pixels = copyFullPicture(factory.Get(), bitmap, profile.Get(), alpha);
                return cancelled() ? PixelBuffer{} : std::move(pixels);
            }
#ifdef IPPVIEW_IPPSTILL_AV1
            if (detected == L".avif" || sameImageExtension(L".avif", extension)) return {};
#endif
#if defined(IPPVIEW_SYSTEM_CODECS) && defined(IPPVIEW_EXTENDED_CODECS)
            if (!request.page && !cancelled()) {
                std::error_code error;
                const auto length = bytesIn.empty() ? std::filesystem::file_size(request.path, error) : bytesIn.size();
                HeifJpeg primary;
                if (!error && unsupportedHeifPayload(request.path, bytesIn, length, &primary)) {
                    Image decoded;
                    if (primary.data.empty() || !readHeifJpeg(std::move(primary), request, latest, decoded, true)) return {};
                    decoded.preview.alpha = alpha;
                    return std::move(decoded.preview);
                }
            }
#endif
        } catch (const heif_view::Error& error) {
            if (!error.av1FallbackPageCount) return {};
        } catch (const std::bad_alloc&) {
            return {};
        }
    }
    if (latest.load(std::memory_order_relaxed) != request.generation) return {};
#endif
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) ||
        FAILED(openWicDecoder(factory.Get(), request.path, bytesIn, &decoder, temp))) return {};
    GUID container{};
    decoder->GetContainerFormat(&container);
    UINT pages{1};
    if (FAILED(readWicFrame(factory.Get(), container, request.path, bytesIn, request.page, pages, decoder, frame))) return {};
    UINT width{}, height{};
    if (FAILED(frame->GetSize(&width, &height)) || !width || !height ||
        static_cast<std::uint64_t>(width) * height * 4 > fullPictureByteLimit ||
        latest.load(std::memory_order_relaxed) != request.generation) return {};
    const auto profile = request.embeddedIcc ? embeddedProfile(factory.Get(), frame.Get()) : nullptr;
#ifdef IPPVIEW_STREAM_CODECS
    if (IsEqualGUID(container, GUID_ContainerFormatJpeg)) {
        const unsigned orient = request.autoExif ? orientation(frame.Get()) : 1;
        bool progressive{};
        auto full = readStream(request.path, latest, request.generation, RegionDecoder::Jpeg, profile != nullptr,
                               {width, height}, nullptr, nullptr, false, nullptr, false, nullptr, false,
                               {.mapJpegCmyk = profile != nullptr}, bytesIn, temp.get(), nullptr, nullptr,
                               StreamWork::FullSize, &progressive);
        if (progressive) {
            if (full.pixels.width != width || full.pixels.height != height ||
                !transformStreamPixels(factory.Get(), profile.Get(), orient, full, fullPictureByteLimit)) return {};
            full.pixels.alpha = alpha;
            return std::move(full.pixels);
        }
        if (latest.load(std::memory_order_relaxed) != request.generation) return {};
    }
#endif
    ComPtr<IWICBitmapSource> source = frame;
    if (request.autoExif && !applyOrientation(factory.Get(), source, orientation(frame.Get()))) return {};
    return copyFullPicture(factory.Get(), source, profile.Get(), alpha);
}

namespace {
template<class Cancelled, class UseFrame>
bool withIconFrame(IWICImagingFactory* factory, ImageInput& input, Cancelled cancelled, UseFrame useFrame) {
    struct Entry {
        BYTE width, height, colors, reserved;
        WORD planes, depth;
        DWORD bytes, offset;
        unsigned pixelWidth() const { return width ? width : 256; }
        unsigned pixelHeight() const { return height ? height : 256; }
    };
    static_assert(sizeof(Entry) == 16);
    std::array<WORD, 3> header{};
    if (!input.readHeader(0, header) || header[0] || (header[1] != 1 && header[1] != 2) || !header[2]) return false;
    const bool cursor = header[1] == 2;
    const auto tableBytes = sizeof(Entry) * header[2];
    const auto payloadStart = sizeof(header) + tableBytes;
    if (payloadStart > input.size()) return false;
    std::vector<Entry> entries(header[2]);
    if (!input.read(sizeof(header), {reinterpret_cast<BYTE*>(entries.data()), tableBytes})) return false;
    std::stable_sort(entries.begin(), entries.end(), [cursor](const Entry& a, const Entry& b) {
        return std::pair{a.pixelWidth() * a.pixelHeight(), cursor ? 0 : a.depth} >
               std::pair{b.pixelWidth() * b.pixelHeight(), cursor ? 0 : b.depth};
    });
    const std::array<WORD, 3> single{0, 1, 1};
    constexpr auto offset = sizeof(single) + sizeof(Entry);
    for (auto entry : entries) {
        if (cancelled()) return false;
        if (entry.offset < payloadStart || entry.offset > input.size() ||
            entry.bytes < 8 || entry.bytes > previewByteLimit || entry.bytes > input.size() - entry.offset) continue;
        std::vector<BYTE> data(offset + entry.bytes);
        auto payload = std::span(data).subspan(offset);
        if (!input.read(entry.offset, payload)) continue;
        constexpr std::array<BYTE, 8> png{0x89, 'P', 'N', 'G', 13, 10, 26, 10};
        if (!std::ranges::equal(payload.first(png.size()), png)) {
            // The system's ICO decoder can decode this DIB entry by itself.
            entry.offset = offset;
            if (cursor) {
                // CUR stores the hotspot in the two fields used for color information by ICO.
                entry.planes = 1;
                entry.depth = 0;
            }
            std::memcpy(data.data(), single.data(), sizeof(single));
            std::memcpy(data.data() + sizeof(single), &entry, sizeof(entry));
            payload = data;
        }
        ComPtr<IWICBitmapDecoder> decoder;
        ComPtr<IWICBitmapFrameDecode> frame;
        UINT width{}, height{};
        if (SUCCEEDED(openWicDecoder(factory, {}, payload, &decoder)) &&
            SUCCEEDED(decoder->GetFrame(0, &frame)) && SUCCEEDED(frame->GetSize(&width, &height)) &&
            width == entry.pixelWidth() && height == entry.pixelHeight() && useFrame(frame.Get(), width, height))
            return true;
    }
    return false;
}

bool readIconPreview(IWICImagingFactory* factory, const DecodeRequest& request, const std::atomic<std::uint64_t>& latest,
                     std::span<const BYTE> bytes, Image& image) {
    ImageInput input(request.path, bytes, image.fileBytes);
    return withIconFrame(factory, input, [&] { return latest.load(std::memory_order_relaxed) != request.generation; },
                         [&](IWICBitmapFrameDecode* frame, unsigned, unsigned) {
        const auto profile = request.embeddedIcc ? embeddedProfile(factory, frame) : nullptr;
        if (!copyExternalSource(factory, frame, profile.Get(), 1, request, image)) return false;
        WICPixelFormatGUID format{};
        image.alpha = SUCCEEDED(frame->GetPixelFormat(&format)) && mayHaveAlpha(factory, frame, format);
        image.backend = L"Windows Imaging Component";
        return true;
    });
}

using AniBytes = std::span<const BYTE>;

std::uint32_t aniDword(AniBytes bytes, size_t offset) {
    std::uint32_t value{};
    std::memcpy(&value, bytes.data() + offset, sizeof(value));
    return value;
}

std::string_view aniTag(AniBytes bytes) {
    return {reinterpret_cast<const char*>(bytes.data()), 4};
}

template<class Visit>
bool forEachAniChunk(AniBytes bytes, Visit visit) {
    while (!bytes.empty()) {
        if (bytes.size() < 8) return false;
        const auto length = aniDword(bytes, 4);
        const auto payload = bytes.subspan(8);
        if (length > payload.size() || (length % 2 && length == payload.size()) ||
            !visit(aniTag(bytes), payload.first(length))) return false;
        bytes = payload.subspan(static_cast<size_t>(length) + length % 2);
    }
    return true;
}

class AniAnimation final : public AnimationDecoder {
public:
    AniAnimation(IWICImagingFactory* factory, std::vector<BYTE> storage, AniBytes bytes, bool embeddedIcc)
        : factory_(factory), storage_(std::move(storage)), bytes_(storage_.empty() ? bytes : AniBytes(storage_)),
          embeddedIcc_(embeddedIcc) {}

    bool open() {
        if (bytes_.size() < 12 || bytes_.size() > animationFileLimit ||
            aniTag(bytes_) != "RIFF" || aniTag(bytes_.subspan(8)) != "ACON") return false;
        const auto riffBytes = aniDword(bytes_, 4);
        // Some ANI writers include the RIFF header in this size. Accept an exact file-size
        // match in that case, and still validate every chunk against the bytes present.
        const auto end = riffBytes == bytes_.size() ? bytes_.size() : static_cast<std::uint64_t>(riffBytes) + 8;
        if (end < 12 || end > bytes_.size()) return false;

        std::optional<AniBytes> header, rates, sequence, frameList;
        if (!forEachAniChunk(bytes_.subspan(12, static_cast<size_t>(end) - 12),
                             [&](std::string_view tag, AniBytes data) {
            auto* chunk = tag == "anih" ? &header : tag == "rate" ? &rates : tag == "seq " ? &sequence : nullptr;
            if (tag == "LIST") {
                if (data.size() < 4) return false;
                if (aniTag(data) == "fram") {
                    chunk = &frameList;
                    data = data.subspan(4);
                }
            }
            if (!chunk) return true;
            if (*chunk) return false;
            *chunk = data;
            return true;
        })) return false;

        constexpr unsigned maxFrames = 4096, maxSteps = 65536;
        constexpr unsigned iconFlag = 1, sequenceFlag = 2;
        if (!header || header->size() != 36 || aniDword(*header, 0) != 36 || !frameList) return false;
        const auto storedFrames = aniDword(*header, 4);
        frameCount = aniDword(*header, 8);
        defaultRate_ = aniDword(*header, 28);
        const auto flags = aniDword(*header, 32);
        if (!storedFrames || storedFrames > maxFrames || !frameCount || frameCount > maxSteps || !(flags & iconFlag))
            return false;
        if (rates) {
            if (rates->size() != 4 * frameCount) return false;
            rates_ = *rates;
        }
        if (flags & sequenceFlag) {
            if (!sequence || sequence->size() != 4 * frameCount) return false;
            sequence_ = *sequence;
            for (unsigned i = 0; i < frameCount; ++i)
                if (aniDword(sequence_, 4 * i) >= storedFrames) return false;
        } else if (frameCount != storedFrames) return false;

        if (!forEachAniChunk(*frameList, [&](std::string_view tag, AniBytes data) {
            if (tag != "icon") return true;
            if (frames_.size() == storedFrames || data.size() < 6) return false;
            const unsigned entries = data[4] | (static_cast<unsigned>(data[5]) << 8);
            if (!entries || entries > 256) return false;
            frames_.push_back(data);
            return true;
        }) || frames_.size() != storedFrames) return false;

        return withStep(0, [&](IWICBitmapFrameDecode*, unsigned frameWidth, unsigned frameHeight) {
            width = frameWidth;
            height = frameHeight;
            return true;
        });
    }

    bool setOutputSize(unsigned w, unsigned h) override {
        if (!w || !h || w > width || h > height) return false;
        outputWidth_ = w;
        outputHeight_ = h;
        return true;
    }

    AnimationFrame next(bool copyPixels) override {
        if (!outputWidth_ || !outputHeight_) return {};
        AnimationFrame frame;
        const auto rate = rates_.empty() ? defaultRate_ : aniDword(rates_, step_ * 4);
        const auto jiffies = rate ? rate : std::max(1u, defaultRate_);
        frame.delayMs = static_cast<unsigned>(std::min<std::uint64_t>(
            (static_cast<std::uint64_t>(jiffies) * 1000 + 30) / 60, USER_TIMER_MAXIMUM));
        if (copyPixels && !withStep(step_, [&](IWICBitmapFrameDecode* bitmap, unsigned, unsigned) {
            return readAnimationPixels(factory_.Get(), bitmap, outputWidth_, outputHeight_, frame.pixels,
                                       frame.colorManaged, embeddedIcc_, frame.hasEmbeddedIcc);
        })) return {};
        if (++step_ == frameCount) step_ = 0;
        return frame;
    }

private:
    template<class UseFrame>
    bool withStep(unsigned step, UseFrame useFrame) {
        const auto index = sequence_.empty() ? step : aniDword(sequence_, step * 4);
        ImageInput input({}, frames_[index], frames_[index].size());
        return withIconFrame(factory_.Get(), input, [] { return false; }, useFrame);
    }

    ComPtr<IWICImagingFactory> factory_;
    std::vector<BYTE> storage_;
    AniBytes bytes_, rates_, sequence_;
    std::vector<AniBytes> frames_;
    bool embeddedIcc_{};
    unsigned defaultRate_{}, outputWidth_{}, outputHeight_{}, step_{};
};
} // namespace

std::unique_ptr<AnimationDecoder> openAniAnimation(const std::filesystem::path& path, std::uintmax_t fileBytes,
                                                   AniBytes bytes, bool embeddedIcc, IWICImagingFactory* factory) {
    auto owned = bytes.empty() ? readAnimationFile(path, fileBytes) : std::vector<BYTE>{};
    if (bytes.empty() && owned.empty()) return {};
    ComPtr<IWICImagingFactory> localFactory;
    if (!factory) {
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_PPV_ARGS(&localFactory)))) return {};
        factory = localFactory.Get();
    }
    auto decoder = std::make_unique<AniAnimation>(factory, std::move(owned), bytes, embeddedIcc);
    if (!decoder->open()) return {};
    return decoder;
}

DecodeResult decode(const DecodeRequest& request, const std::atomic<std::uint64_t>& latest) {
    const auto started = std::chrono::steady_clock::now();
    DecodeResult result;
    auto& image = result.image;
    auto finish = [&]() {
        if (image.preview.bgra.empty()) image.rawSource = RawSource::None;
        result.elapsed = std::chrono::steady_clock::now() - started;
        return std::move(result);
    };
    auto fail = [&](const wchar_t* message) {
        result.error = message;
        image.archiveTemp.reset();
        return finish();
    };
    auto cancelled = [&]() { return latest.load(std::memory_order_relaxed) != request.generation; };
#ifdef IPPVIEW_STREAM_CODECS
    ArchiveParallelPixels archiveParallel;
#endif
    if (request.archive && request.allowArchiveTemp && archiveUsesTemp(request.archive.item())) {
        ArchiveStageStarted onStart;
#ifdef IPPVIEW_STREAM_CODECS
        struct PreviewWork {
            std::atomic<ArchiveJpegStage> stage{ArchiveJpegStage::Writing};
            std::future<ArchiveParallelPixels> preview;
            ~PreviewWork() { stage.store(ArchiveJpegStage::Failed, std::memory_order_release); }
        } work;
        if (request.archivePreRender) onStart = [&](std::shared_ptr<const ArchiveTempImage> staged) {
            try {
                work.preview = std::async(std::launch::async, [&, staged = std::move(staged)] {
                    return readArchivePreview(*staged, request, latest, work.stage);
                });
            } catch (const std::exception&) {
                // Opening the picture can continue through the normal verified file path.
            }
        };
#endif
        const auto archiveStart = std::chrono::steady_clock::now();
        auto [temp, status] = stageArchiveImage(request.archive, latest, request.generation, onStart);
        result.timing.archiveStageMs = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - archiveStart).count();
#ifdef IPPVIEW_STREAM_CODECS
        work.stage.store(temp ? ArchiveJpegStage::Verified : ArchiveJpegStage::Failed, std::memory_order_release);
        if (temp && work.preview.valid()) {
            try {
                archiveParallel = work.preview.get();
                result.timing.archiveParallelMs = archiveParallel.elapsed;
            } catch (const std::exception&) {
                // The staged file is still available for the normal decoder.
            }
        }
#endif
        if (!temp) {
            result.archiveStatus = status;
            return cancelled() ? finish() : fail(archiveStatusMessage(status));
        }
        image.fileBytes = temp->size();
        image.archiveTemp = std::move(temp);
    } else if (request.archive) {
        auto input = request.verifiedArchiveData ? ArchiveBytes{request.verifiedArchiveData, ArchiveStatus::Ok} :
            readArchiveImage(request.archive, latest, request.generation, archiveEntryLimit, request.archiveReadAhead);
        if (!input.data) {
            result.archiveStatus = input.status;
            return cancelled() ? finish() : fail(archiveStatusMessage(input.status));
        }
        image.fileBytes = input.data->size();
        image.archiveData = std::move(input.data);
    } else {
        std::error_code error;
        image.fileBytes = std::filesystem::file_size(request.path, error);
        if (error) image.fileBytes = 0;
        image.modified = std::filesystem::last_write_time(request.path, error);
    }
    const auto bytes = image.archiveData ? std::span<const std::uint8_t>(*image.archiveData) : std::span<const std::uint8_t>{};
    auto extension = request.formatHint.empty() ? imageExtension(request) : std::wstring(request.formatHint);
    for (auto& letter : extension) letter = static_cast<wchar_t>(std::towlower(letter));
    // A TIFF frame (even at native size) does not establish sensor provenance.
    const bool rawInput = std::ranges::find(rawImageExtensions, extension) != std::end(rawImageExtensions);
    if (rawInput) image.rawSource = RawSource::Unverified;
    unsigned nativeAv1Pages{};
    const auto tryCorrected = [&]() -> std::optional<DecodeResult> {
        if (!request.formatHint.empty() || request.jpegQuickOnly || cancelled() || image.archiveTemp) return {};
        const auto real = detectImageExtension(request.path, bytes);
        if (real.empty() || sameImageExtension(real, extension) || (rawInput && real == L".tif")) return {};
        auto retry = request;
        retry.formatHint = real;
        if (image.archiveData) retry.verifiedArchiveData = image.archiveData;
        auto decoded = decode(retry, latest);
        if (decoded.image.preview.bgra.empty() || cancelled()) return {};
        decoded.image.detectedExtension = real;
        decoded.elapsed = std::chrono::steady_clock::now() - started;
        return decoded;
    };
    const auto outOfMemory = [&] {
        image.preview = {};
        return fail(L"可用内存不足，无法读取此图片。");
    };
    const auto correctOrFail = [&](const wchar_t* message) {
        if (auto corrected = tryCorrected()) return std::move(*corrected);
        return fail(message);
    };
    if (!request.jpegQuickOnly && !cancelled()) {
#ifdef IPPVIEW_IPPSTILL_SEQUENCE
        if (!image.archiveTemp && !request.page &&
            (hasHeifStillExtension(extension) || extension == L".heics" || extension == L".heifs")) {
            try {
                if (!request.archive) image.ippStillRevision = fileRevision(request.path);
                if (readIppStillAnimationPreview(request, image, cancelled)) {
                    if (cancelled() || !currentIppStillSource(request, image)) image.preview = {};
                    return finish();
                }
            } catch (const std::bad_alloc&) {
                return cancelled() ? finish() : fail(L"可用内存不足，无法读取此图片。");
            }
            if (cancelled()) return finish();
        }
#endif
#ifdef IPPVIEW_IPPSTILL
        if (!image.archiveTemp && hasHeifStillExtension(extension)) {
            try {
                auto* timing = request.measureTiming ? &result.timing : nullptr;
                if (!request.archive && !image.ippStillRevision) image.ippStillRevision = fileRevision(request.path);
                if (auto source = readIppStillPreview(request, bytes, latest, image, timing)) {
                    if (cancelled()) return finish();
                    if (!copyIppStillPreview(*source, request, cancelled, image, timing)) {
                        if (cancelled()) {
                            image.preview = {};
                            return finish();
                        }
                        return fail(L"无法读取此图片，文件可能损坏、尺寸超出范围，或此编码变体暂未支持。");
                    }
                    if (cancelled() || !currentIppStillSource(request, image)) {
                        image.preview = {};
                        return finish();
                    }
                    image.pages = source->pageCount();
                    image.alpha = source->hasAlpha();
                    image.backend = L"IppStill";
                    image.regionDecoder = RegionDecoder::IppStill;
                    const auto& preview = image.preview;
                    const bool fullSize = preview.width == image.width && preview.height == image.height &&
                        (!preview.linear || (preview.linear->width == image.width && preview.linear->height == image.height));
                    if (!fullSize && (request.archive || image.ippStillRevision)) {
                        // Reopening a cached grid preview should only decode visible tiles.
                        if (!source->isGrid()) image.ippStillRebuildBytes = source->nativeBytes();
                        if (request.retainIppStillSource) image.ippStillSource = retainIppStillSource(*source);
                    }
                    return finish();
                }
#ifdef IPPVIEW_SYSTEM_CODECS
                if (!cancelled() && !request.page) {
                    HeifJpeg primary;
                    if (auto reason = unsupportedHeifPayload(request.path, bytes, image.fileBytes, &primary)) {
#ifdef IPPVIEW_EXTENDED_CODECS
                        if (!primary.data.empty() && readHeifJpeg(std::move(primary), request, latest, image, false)) {
                            if (cancelled() || !currentIppStillSource(request, image)) image.preview = {};
                            return finish();
                        }
#endif
                        return fail(reason);
                    }
                }
#endif
            } catch (const heif_view::Error& error) {
                if (cancelled() || error.kind == heif_view::ErrorKind::cancelled) return finish();
                if (!error.av1FallbackPageCount) {
                    return correctOrFail(L"无法读取此图片，文件可能损坏、尺寸超出范围，或此编码变体暂未支持。");
                }
                if (!currentIppStillSource(request, image)) return finish();
                nativeAv1Pages = image.pages = error.av1FallbackPageCount;
            } catch (const std::bad_alloc&) {
                image.preview = {};
                return cancelled() ? finish() : fail(L"可用内存不足，无法读取此图片。");
            }
            if (cancelled()) return finish();
        }
#ifdef IPPVIEW_IPPSTILL_AV1
        if (sameImageExtension(L".avif", extension)) {
            return correctOrFail(L"此 AVIF 编码特性暂未支持，或文件已损坏。");
        }
#endif
#endif
#if defined(IPPVIEW_SYSTEM_CODECS) && defined(IPPVIEW_EXTENDED_CODECS)
        if (rawInput && !request.archive && !request.page && !request.jpegQuickOnly) {
            const bool full = request.rawMode == RawMode::Full;
            if (full && readRawSensor(request, latest, image, false)) return finish();
            if (cancelled()) return finish();
            try {
                if (readRawEmbeddedPreview(request, latest, image) && !cancelled()) return finish();
            } catch (const std::bad_alloc&) {
                return outOfMemory();
            }
            image.preview = {};
            if (cancelled() || request.speculative || request.rawMode == RawMode::EmbeddedOnly) return finish();
            if (!full && readRawSensor(request, latest, image, false)) return finish();
            if (cancelled()) return finish();
        }
#endif
        const auto compatible = compatibleImageExtensions();
        if (std::ranges::find(compatible, extension) != compatible.end()) {
            try {
                if (readCompatiblePicture(extension, request, latest, result, bytes) && !cancelled()) {
                    if (request.archive) image.animationFrames = 0;
                    return finish();
                }
            } catch (const std::bad_alloc&) {
                return outOfMemory();
            }
            image.preview = {};
            if (cancelled() || request.photoshopQuickOnly || !result.error.empty()) return finish();
            if (image.photoshopInfo.version)
                return correctOrFail(L"无法还原此设计稿，也未找到可用缩略图。请在 Photoshop 中开启最大兼容性后另存副本。");
            return correctOrFail(L"无法解码此图片的编码变体，或文件数据不完整。");
        }
#ifdef IPPVIEW_EXTENDED_CODECS
        const auto format = extendedFormat(extension);
        const bool svg = format == ExtendedFormat::Svg || format == ExtendedFormat::Svgz;
        if ((!request.archive || svg) && format != ExtendedFormat::None) {
            try {
                if (readExtendedPreview(format, request, latest, result) && !cancelled()) return finish();
            } catch (const std::bad_alloc&) {
                return outOfMemory();
            }
            image.preview = {};
            if (auto corrected = tryCorrected()) return std::move(*corrected);
            if (cancelled() || !result.error.empty()) return finish();
            return fail(L"无法读取此图片，文件可能损坏、尺寸超出范围，或此编码变体暂未支持。");
        }
#endif
    }
#ifdef IPPVIEW_WEBP
    if (!image.archiveTemp && request.page == 0 && extension == L".webp" && !cancelled()) {
        auto webp = openWebpAnimation(request.path, image.fileBytes, request.autoExif, request.embeddedIcc,
                                      image.archiveData);
        if (webp && readAnimationPreview(*webp, AnimationFormat::Webp, request, image)) return finish();
    }
#endif
    const auto tryTiff = [&] {
        if (request.archive || request.jpegQuickOnly || cancelled()) return false;
        if (readTiffPreview(request, latest, image)) return true;
#ifdef IPPVIEW_TIFF_BLOCKS
        if (!cancelled() && readTiffBlockPreview(request, latest, image)) return true;
#endif
        return false;
    };
    // Known TIFF files take the bounded path directly. For other extensions, let WIC identify them
    // before trying TIFF readers, so opening an ordinary JPEG does not open its file twice for TIFF checks.
    const bool tiffExtension = sameImageExtension(L".tif", extension);
    if ((tiffExtension && tryTiff()) || cancelled()) return finish();
    ComPtr<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&factory)))) return fail(L"无法初始化 Windows 图像组件。");
    if (!request.page && !image.archiveTemp && !request.jpegQuickOnly) {
        if (extension == L".ani") {
            auto ani = openAniAnimation(request.path, image.fileBytes, bytes, request.embeddedIcc, factory.Get());
            if (cancelled()) return finish();
            if (ani && readAnimationPreview(*ani, AnimationFormat::Ani, request, image)) return finish();
            return correctOrFail(L"无法读取此 ANI，文件可能损坏或使用了尚未支持的光标编码。");
        }
        if (extension == L".ico" && readIconPreview(factory.Get(), request, latest, bytes, image)) return finish();
    }
    if (cancelled()) return finish();
    std::vector<BYTE> dibBacking;
    GUID container{};
    ComPtr<IWICBitmapDecoder> decoder;
    result.timing.ippStillAv1WicAttempted = nativeAv1Pages != 0;
    if (FAILED(openWicDecoder(factory.Get(), request.path, bytes, &decoder, image.archiveTemp))) {
        if (cancelled()) return finish();
        if (!request.archive && !request.jpegQuickOnly && extension == L".dib" &&
            readPackedDib(request.path, image.fileBytes, dibBacking)) {
            ComPtr<IWICStream> stream;
            if (SUCCEEDED(factory->CreateStream(&stream)) &&
                SUCCEEDED(stream->InitializeFromMemory(dibBacking.data(), static_cast<DWORD>(dibBacking.size()))))
                factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder);
        }
        if (!decoder) {
            if ((!tiffExtension && tryTiff()) || cancelled()) return finish();
            if (auto corrected = tryCorrected()) return std::move(*corrected);
            if (nativeAv1Pages) return fail(L"无法读取此图片页面。");
            if (rawInput) return fail(L"无法读取此 RAW 的完整像素，也未找到可用预览。");
            return fail(L"文件可能已损坏，或格式暂未支持。");
        }
    }
    if (FAILED(decoder->GetContainerFormat(&container))) {
        if (auto corrected = tryCorrected()) return std::move(*corrected);
        return fail(L"无法识别图片格式。");
    }
    if (request.formatHint.empty() && !request.jpegQuickOnly) {
        std::wstring_view standard;
        if (IsEqualGUID(container, GUID_ContainerFormatJpeg)) standard = L".jpg";
        else if (IsEqualGUID(container, GUID_ContainerFormatPng)) standard = L".png";
        else if (IsEqualGUID(container, GUID_ContainerFormatGif)) standard = L".gif";
        else if (IsEqualGUID(container, GUID_ContainerFormatTiff)) standard = L".tif";
        else if (IsEqualGUID(container, GUID_ContainerFormatBmp)) standard = L".bmp";
        if (!standard.empty()) {
            if (!sameImageExtension(standard, extension) && !(rawInput && standard == L".tif")) {
                image.detectedExtension = standard;
                image.rawSource = RawSource::None;
            }
        } else if (auto corrected = tryCorrected()) return std::move(*corrected);
    }
    if (image.archiveTemp && !IsEqualGUID(container, GUID_ContainerFormatJpeg))
        return fail(L"超大图读取仅支持 JPEG。");
    if (!tiffExtension && IsEqualGUID(container, GUID_ContainerFormatTiff) && (tryTiff() || cancelled())) return finish();
    if (request.jpegQuickOnly && !IsEqualGUID(container, GUID_ContainerFormatJpeg)) return finish();
    if (IsEqualGUID(container, GUID_ContainerFormatGif) && request.page == 0) {
        if (cancelled()) return finish();
        auto gif = openGifAnimation(factory.Get(), decoder.Get());
        if (gif && readAnimationPreview(*gif, AnimationFormat::Gif, request, image)) return finish();
        return fail(L"无法读取此 GIF，或画面尺寸超出当前支持范围。");
    }
    if (!request.archive && request.page == 0 && IsEqualGUID(container, GUID_ContainerFormatPng) && !cancelled() &&
        image.fileBytes <= animationFileLimit && hasApngControl(request.path)) {
        auto apng = openApngAnimation(request.path, image.fileBytes, request.embeddedIcc, request.advancedColor);
        if (apng && readAnimationPreview(*apng, AnimationFormat::Apng, request, image)) return finish();
    }
    ComPtr<IWICBitmapFrameDecode> frame;
    auto wicPages = image.pages;
    if (FAILED(readWicFrame(factory.Get(), container, request.path, bytes, request.page, wicPages, decoder, frame)))
        return fail(L"无法读取此图片页面。");
    image.pages = nativeAv1Pages ? nativeAv1Pages : wicPages;
    unsigned width{}, height{};
    if (FAILED(frame->GetSize(&width, &height)) || width == 0 || height == 0 ||
        width > 1048576 || height > 1048576) return fail(L"图片尺寸无效或超出当前读取范围。");

    // The entry has passed archive verification. Let the bounded JPEG decoder
    // select resident or file-backed coefficients from the actual sampling grid.
    const unsigned orient = request.autoExif ? orientation(frame.Get()) : 1;
    const bool transposed = orient >= 5;
    image.width = transposed ? height : width;
    image.height = transposed ? width : height;
    const auto [previewWidth, previewHeight] = previewSize(image.width, image.height, request.maxWidth, request.maxHeight);
    const auto profile = embeddedProfile(factory.Get(), frame.Get());
    image.hasEmbeddedIcc = profile != nullptr;
    if (request.measureTiming) result.timing.metadataMs = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - started).count();
    if (cancelled()) return finish();
#ifdef IPPVIEW_STREAM_CODECS
    bool progressive{};
    if (request.page == 0 && streamPreview(request, latest, factory.Get(),
        request.embeddedIcc ? profile.Get() : nullptr, orient, container,
        width, height, transposed ? previewHeight : previewWidth,
        transposed ? previewWidth : previewHeight, image,
        request.measureTiming || image.archiveTemp ? &result.timing : nullptr, bytes, &archiveParallel, progressive)) {
        if (!image.preview.linear && !image.decodedColor && !cancelled()) {
            const auto profileStart = std::chrono::steady_clock::now();
            image.preview.linear = readLinearProfile(factory.Get(), frame.Get(), profile.Get(), image.exifOrientation, request);
            if (request.measureTiming) result.timing.linearProfileMs = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - profileStart).count();
        }
        return finish();
    }
    if (progressive && !request.jpegQuickOnly && !cancelled())
        return fail(L"无法完整读取渐进式 JPEG，请检查文件、可用内存和本地临时目录空间。");
#endif
    if (request.jpegQuickOnly || cancelled()) return finish();
    const bool jpegXr = IsEqualGUID(container, GUID_ContainerFormatWmp);
    if (request.embeddedIcc && !profile && jpegXr &&
        readScRgbJxr(factory.Get(), frame.Get(), request, latest, orient, image)) return finish();
    if (cancelled()) return finish();
    // WIC fallbacks can materialize their entire input. Reserve this path for bounded images.
    if (static_cast<std::uint64_t>(width) * height * 4 > IPPVIEW_WIC_SOURCE_BYTE_LIMIT) {
        if (jpegXr && readLargeJxrPreview(factory.Get(), frame.Get(), profile.Get(), request, orient, image)) {
            if (!cancelled())
                image.preview.linear = readLinearProfile(factory.Get(), frame.Get(), profile.Get(), orient, request);
            return finish();
        }
        if (!image.archiveTemp && orient == 1 && (!request.embeddedIcc || !profile) &&
            IsEqualGUID(container, GUID_ContainerFormatBmp)) {
            RegionRequest bmp{request.path, request.page, width, height, image.fileBytes,
                              {0, 0, width, height}, image.modified, RegionDecoder::Bmp, 1, false,
                              request.generation, previewWidth, previewHeight};
            bmp.archiveData = image.archiveData;
            image.preview = readBmpRegion(bmp, latest);
            if (!image.preview.bgra.empty()) {
                image.regionDecoder = RegionDecoder::Bmp;
                image.backend = L"IppView BMP";
                return finish();
            }
        }
        if (cancelled()) return finish();
        return fail(image.archiveTemp ? L"无法分段读取此 JPEG，文件可能损坏或编码变体暂未支持。" :
                                        L"此图片变体需要尚未接入的大图读取路径。");
    }

    WICPixelFormatGUID sourceFormat{};
    if (FAILED(frame->GetPixelFormat(&sourceFormat))) return fail(L"无法读取图片像素格式。");
    image.alpha = mayHaveAlpha(factory.Get(), frame.Get(), sourceFormat);
    ComPtr<IWICBitmapSource> source = frame;
    const unsigned preRotateWidth = transposed ? previewHeight : previewWidth;
    const unsigned preRotateHeight = transposed ? previewWidth : previewHeight;
    if (preRotateWidth != width || preRotateHeight != height) {
        ComPtr<IWICBitmapScaler> scaler;
        if (FAILED(factory->CreateBitmapScaler(&scaler)) ||
            FAILED(scaler->Initialize(source.Get(), preRotateWidth, preRotateHeight, WICBitmapInterpolationModeFant))) {
            return fail(L"无法生成图片预览。");
        }
        source = scaler;
    }
    if (!applyOrientation(factory.Get(), source, orient)) return fail(L"无法应用图片方向。");
    if (!convertBgra(factory.Get(), source, request.embeddedIcc ? profile.Get() : nullptr,
                     PixelAlpha::Premultiplied, &image.colorManaged)) return fail(L"无法转换图片像素。");
    if (cancelled()) return finish();
    if (!readPixels(source.Get(), image.preview)) {
        image.preview = {};
        return fail(L"无法读取图片像素，文件可能已损坏。");
    }
    if (!image.preview.linear && !cancelled())
        image.preview.linear = readLinearProfile(factory.Get(), frame.Get(), profile.Get(), orient, request);
    image.backend = L"Windows Imaging Component";
    return finish();
}

namespace {

#ifdef IPPVIEW_WEBP
std::optional<RegionRequest> inspectWebpPage(RegionRequest info, ImageInput& input, bool autoExif) {
    std::array<std::uint8_t, 64> header{};
    auto bytes = std::span(header).first(static_cast<size_t>(std::min<std::uint64_t>(header.size(), input.size())));
    if (bytes.size() < 20 || !input.read(0, bytes)) return info;
    const auto little = [](const std::uint8_t* p, unsigned n) {
        unsigned value{};
        for (unsigned i = 0; i < n; ++i) value |= static_cast<unsigned>(p[i]) << (8 * i);
        return value;
    };
    const auto end = 8ull + little(header.data() + 4, 4);
    if (end > info.fileBytes || end < 20) return info;
    unsigned w{}, h{};
    if (std::memcmp(header.data() + 12, "VP8X", 4) == 0) {
        if (bytes.size() < 30 || end < 30 || little(header.data() + 16, 4) != 10) return info;
        if (header[20] & 2) return std::nullopt;
        w = 1 + little(header.data() + 24, 3);
        h = 1 + little(header.data() + 27, 3);
        // EXIF often follows VP8/VP8L. Never infer orientation from a truncated prefix.
        if (autoExif && (header[20] & 8)) {
            std::uint64_t offset = 30;
            for (unsigned count = 0; count < 65536 && offset < end; ++count) {
                std::array<std::uint8_t, 8> chunk{};
                if (end - offset < 8 || !input.readHeader(offset, chunk)) return info;
                offset += 8;
                const auto length = little(chunk.data() + 4, 4);
                if (length > end - offset) return info;
                if (std::memcmp(chunk.data(), "EXIF", 4) == 0) {
                    if (length > MiB) {
                        info.webtoonLimited = true;
                        return info;
                    }
                    std::vector<std::uint8_t> exif(length);
                    if (!input.read(offset, exif)) return info;
                    info.exifOrientation = readExifOrientation(exif);
                    break;
                }
                offset += static_cast<std::uint64_t>(length) + (length & 1);
            }
        }
    } else {
        WebPBitstreamFeatures features{};
        if (WebPGetFeatures(bytes.data(), bytes.size(), &features) != VP8_STATUS_OK ||
            features.width <= 0 || features.height <= 0) return info;
        if (features.has_animation) return std::nullopt;
        w = static_cast<unsigned>(features.width);
        h = static_cast<unsigned>(features.height);
    }
    if (info.exifOrientation >= 5) std::swap(w, h);
    info.decoder = RegionDecoder::Webp;
    info.width = w;
    info.height = h;
    info.webtoonLimited = static_cast<std::uint64_t>(w) * h > webtoonPageByteLimit / 4;
    return info;
}
#endif

#ifdef IPPVIEW_IPPSTILL_AV1
std::optional<RegionRequest> inspectAvifPage(RegionRequest info, ImageInput& input) {
    const auto read = [&](std::uint64_t at, std::span<std::uint8_t> out) { return input.read(at, out); };
    // A presentation track may coexist with a still cover item.
    std::uint64_t offset{};
    for (unsigned count = 0; offset < info.fileBytes; ++count) {
        if (count >= 65536) return info;
        const auto box = bmff::nextBox(read, offset, info.fileBytes);
        if (!box.end) return info;
        if (box.type == bmff::type("moov")) return std::nullopt;
        if (box.type == bmff::type("ftyp")) {
            if (box.end - box.payload > 4096) return info;
            for (auto at = box.payload; at + 4 <= box.end; at += at == box.payload ? 8 : 4) {
                std::array<std::uint8_t, 4> brand{};
                if (!read(at, brand)) return info;
                if (bmff::bigEndian(brand) == bmff::type("avis")) return std::nullopt;
            }
        }
        offset = box.end;
    }
    try {
        heif_input::PageReader reader({info.fileBytes, read}, 0);
        const auto& page = reader.layout();
        if (page.count != 1) return std::nullopt;
        const auto geometry = heif_picture::displayGeometry(page);
        if (!geometry.width || !geometry.height) return info;
        info.decoder = RegionDecoder::IppStill;
        info.width = geometry.width;
        info.height = geometry.height;
        info.colorManaged = info.embeddedIcc && !page.image.icc.empty();
        info.webtoonLimited = static_cast<std::uint64_t>(info.width) * info.height > webtoonPageByteLimit / 4 ||
            static_cast<std::uint64_t>(page.image.size.width) * page.image.size.height > webtoonPageByteLimit / 4;
    } catch (const std::runtime_error&) {
        // The directory may lie outside the archive prefix. Retry with verified bytes.
    }
    return info;
}
#endif
} // namespace

std::optional<RegionRequest> inspectWebtoonPage(const std::filesystem::path& path, bool autoExif, bool embeddedIcc,
                                               std::span<const std::uint8_t> bytes, std::uint64_t memberSize) {
    RegionRequest info;
    info.path = path;
    info.embeddedIcc = embeddedIcc;
    std::error_code error;
    if (bytes.empty()) {
        if (memberSize) return info;
        info.fileBytes = std::filesystem::file_size(path, error);
        if (error) return info;
        info.modified = std::filesystem::last_write_time(path, error);
        if (error) return info;
    } else info.fileBytes = memberSize ? memberSize : bytes.size();
    const auto format = detectImageExtension(path, bytes);
    if (format == L".psd" || format == L".psb") {
        ImageInput input(path, bytes, info.fileBytes);
        std::array<BYTE, 26> header{};
        if (input.read(0, header)) inspectPhotoshopPage(header, info);
        return info;
    }
    if (format == L".avif" || format == L".webp") {
        if (info.fileBytes > (format == L".webp" && bytes.empty() ? animationFileLimit : archiveEntryLimit)) {
            info.webtoonLimited = true;
            return info;
        }
        ImageInput input(path, bytes, info.fileBytes);
#ifdef IPPVIEW_WEBP
        if (format == L".webp") return inspectWebpPage(std::move(info), input, autoExif);
#endif
#ifdef IPPVIEW_IPPSTILL_AV1
        if (format == L".avif") return inspectAvifPage(std::move(info), input);
#endif
        return std::nullopt;
    }
    if (format.empty()) return info;
    if (format != L".png" && format != L".jpg") return std::nullopt;
    if (!bytes.empty() && format == L".png") {
        size_t offset = 8;
        const auto header = png_chunks::nextChunk(bytes, offset);
        if (!header || header->type != png_chunks::tag("IHDR") || header->data.size() != 13 || !header->crcValid())
            return info;
        unsigned orient = 1;
        // A large IDAT may extend beyond the prefix. Its header must be present
        // so we know the entire range in which acTL may appear has been checked.
        for (;;) {
            if (bytes.size() - offset < 8) return info;
            const auto type = png_chunks::bigEndian(bytes.data() + offset + 4);
            if (type == png_chunks::tag("acTL")) return std::nullopt;
            if (type == png_chunks::tag("IDAT")) {
                if (offset + 12 + png_chunks::bigEndian(bytes.data() + offset) > info.fileBytes) return info;
                break;
            }
            const auto chunk = png_chunks::nextChunk(bytes, offset);
            if (!chunk || type == png_chunks::tag("IEND")) return info;
            if (autoExif && type == png_chunks::tag("eXIf") && chunk->crcValid())
                orient = readExifOrientation(chunk->data);
        }
        unsigned width = png_chunks::bigEndian(header->data.data());
        unsigned height = png_chunks::bigEndian(header->data.data() + 4);
        if (!width || !height || width > 1048576 || height > 1048576) return info;
        if (orient >= 5) std::swap(width, height);
        info.width = width;
        info.height = height;
        info.exifOrientation = orient;
        info.decoder = RegionDecoder::Png;
        if (!embeddedIcc || bytes.size() < info.fileBytes) return info;
        // The complete member is available. Resolve its profile using the same reader as files.
    }
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    GUID container{};
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) ||
        FAILED(openWicDecoder(factory.Get(), path, bytes, &decoder)) ||
        FAILED(decoder->GetContainerFormat(&container))) return info;
    const bool png = IsEqualGUID(container, GUID_ContainerFormatPng);
    if (!png && !IsEqualGUID(container, GUID_ContainerFormatJpeg)) return std::nullopt;
    if (png && bytes.empty() && hasApngControl(path, autoExif ? &info.exifOrientation : nullptr))
        return std::nullopt;
    unsigned width{}, height{};
    if (FAILED(decoder->GetFrame(0, &frame)) || FAILED(frame->GetSize(&width, &height)) ||
        !width || !height || width > 1048576 || height > 1048576) return info;
    info.decoder = png ? RegionDecoder::Png : RegionDecoder::Jpeg;
    if (autoExif && info.exifOrientation == 1) info.exifOrientation = orientation(frame.Get());
    if (info.exifOrientation >= 5) std::swap(width, height);
    info.width = width;
    info.height = height;
    info.colorManaged = embeddedIcc && embeddedProfile(factory.Get(), frame.Get()) != nullptr;
    info.embeddedIcc = embeddedIcc;
    info.mapJpegCmyk = embeddedIcc;
    return info;
}

PixelBuffer readWebtoonPixels(const RegionRequest& request, const std::atomic<std::uint64_t>& latest) {
    const auto cancelled = [&] { return latest.load(std::memory_order_relaxed) != request.generation; };
    if (cancelled() || request.webtoonLimited || !request.width || !request.height ||
        static_cast<std::uint64_t>(request.width) * request.height > webtoonPageByteLimit / 4) return {};
    if (request.decoder == RegionDecoder::Webp) {
        auto decoder = openWebpAnimation(request.path, request.fileBytes, request.exifOrientation != 1,
                                         request.embeddedIcc, request.archiveData);
        if (!decoder || decoder->frameCount != 1 || decoder->width != request.width || decoder->height != request.height ||
            decoder->exifOrientation != request.exifOrientation || cancelled() ||
            !decoder->setOutputSize(request.width, request.height)) return {};
        auto frame = decoder->next();
        return cancelled() ? PixelBuffer{} : std::move(frame.pixels);
    }
#ifdef IPPVIEW_IPPSTILL_AV1
    if (request.decoder == RegionDecoder::IppStill) try {
        auto source = readIppStillRegionSource(request, cancelled, [&](heif_input::RangeSource file) {
            return heif_view::prepareBgraRanges(std::move(file), 0, cancelled, webtoonPageByteLimit / 4);
        });
        if (!source || source->pageCount() != 1 || source->width() != request.width ||
            source->height() != request.height || cancelled()) return {};
        DecodeRequest settings{.maxWidth = request.width, .maxHeight = request.height,
            .embeddedIcc = request.embeddedIcc, .exactPreviewSize = true};
        Image image;
        const ImageRegion area{0, 0, request.width, request.height};
        auto bitmap = Microsoft::WRL::Make<IppStillBitmapSource>(*source, area, cancelled);
        if (copyIppStillDisplay(bitmap, source->icc(), settings, cancelled, image, webtoonPageByteLimit, true))
            return std::move(image.preview);
    } catch (const heif_view::Error&) {
        return {};
    }
#endif
    return {};
}

std::uint64_t ippStillNativeCacheBytes() {
#ifdef IPPVIEW_IPPSTILL
    return ippStillNativeBytes.load(std::memory_order_relaxed);
#else
    return 0;
#endif
}

std::uint64_t ippStillNativeCachePeakBytes() {
#ifdef IPPVIEW_IPPSTILL
    return ippStillNativePeakBytes.load(std::memory_order_relaxed);
#else
    return 0;
#endif
}

static RegionResult readMemoryRegion(const RegionRequest& request, const std::atomic<std::uint64_t>& latest) {
    const auto& source = request.memorySource;
    if (!source || source->width != request.width || source->height != request.height ||
        source->bgra.size() != static_cast<std::uint64_t>(source->width) * source->height * 4) return {};
    const auto& r = request.region;
    PixelBuffer pixels{request.outputWidth, request.outputHeight};
    pixels.bgra.resize(static_cast<size_t>(pixels.width) * pixels.height * 4);
#ifdef IPPVIEW_IPPSTILL
    if (usesWebtoonRaster(request.decoder) &&
        r.width == source->width && pixels.width < r.width) {
        // Every strip samples the same full-page filter grid. The source borrows the
        // cached premultiplied pixels, and only the requested output rows are allocated.
        const auto cancelled = [&] { return latest.load(std::memory_order_relaxed) != request.generation; };
        auto bitmap = Microsoft::WRL::Make<IppStillBitmapSource>(*source, cancelled);
        auto factory = externalFactory();
        ComPtr<IWICBitmapScaler> scaler;
        const unsigned height = r.height == source->height ? pixels.height :
            std::max(pixels.height, webtoonRasterRow(source->height, source->width, pixels.width));
        const auto top = std::min(height - pixels.height, webtoonRasterRow(r.y, source->width, pixels.width));
        const WICRect rows{0, static_cast<INT>(top), static_cast<INT>(pixels.width), static_cast<INT>(pixels.height)};
        if (!bitmap || !factory || cancelled() || FAILED(factory->CreateBitmapScaler(&scaler)) ||
            FAILED(scaler->Initialize(bitmap.Get(), pixels.width, height, WICBitmapInterpolationModeFant)) ||
            FAILED(scaler->CopyPixels(&rows, pixels.width * 4, static_cast<UINT>(pixels.bgra.size()), pixels.bgra.data())) ||
            cancelled()) return {};
        return {std::move(pixels)};
    }
#endif
    for (unsigned y = 0; y < pixels.height; ++y) {
        if (latest.load(std::memory_order_relaxed) != request.generation) return {};
        // Memory crops sample the leading edge, unlike the centred BMP samples.
        const auto sy = r.y + static_cast<std::uint64_t>(y) * r.height / pixels.height;
        const auto* row = source->bgra.data() + (sy * source->width + r.x) * 4;
        auto* out = pixels.bgra.data() + static_cast<size_t>(y) * pixels.width * 4;
        if (pixels.width == r.width) std::memcpy(out, row, static_cast<size_t>(r.width) * 4);
        else for (unsigned x = 0; x < pixels.width; ++x) {
            const auto sx = static_cast<std::uint64_t>(x) * r.width / pixels.width;
            std::memcpy(out + 4 * x, row + 4 * sx, 4);
        }
    }
    return {std::move(pixels)};
}

RegionResult readImageRegion(const RegionRequest& request, const std::atomic<std::uint64_t>& latest) {
    const auto& r = request.region;
    if (request.decoder == RegionDecoder::None || !r.width || !r.height ||
        r.x >= request.width || r.y >= request.height ||
        r.width > request.width - r.x || r.height > request.height - r.y ||
        request.exifOrientation < 1 || request.exifOrientation > 8) return {};
    auto sized = request;
    sized.outputWidth = request.outputWidth ? request.outputWidth : r.width;
    sized.outputHeight = request.outputHeight ? request.outputHeight : r.height;
    static_assert(nativeRegionByteLimit == IPPVIEW_NATIVE_REGION_BYTE_LIMIT);
    const bool svg = sized.decoder == RegionDecoder::Svg;
    const auto byteLimit = svg || sized.decoder == RegionDecoder::Photoshop ||
        (sized.outputWidth == r.width && sized.outputHeight == r.height)
        ? nativeRegionByteLimit : regionByteLimit;
    if ((!svg && (sized.outputWidth > r.width || sized.outputHeight > r.height)) ||
        sized.outputHeight > byteLimit / 4 / sized.outputWidth) return {};
    if (request.decoder == RegionDecoder::Memory || (request.memorySource &&
        usesWebtoonRaster(request.decoder)))
        return readMemoryRegion(sized, latest);
    const auto current = [&] {
        if (latest.load(std::memory_order_relaxed) != request.generation) return false;
        if (request.archiveData) return request.archiveData->size() == request.fileBytes;
        if (request.archiveTemp) return request.archiveTemp->size() == request.fileBytes;
        if (request.ippStillRevision) return fileRevision(request.path) == request.ippStillRevision;
        if (request.jpegScans) return fileRevision(request.path) == request.jpegScans->revision;
        return sameSourceRevision(request.path, request.fileBytes, request.modified);
    };
    if (!current()) return {};
    const auto started = std::chrono::steady_clock::now();
    const auto finish = [&](RegionResult result) {
        if (!current()) return RegionResult{};
        result.decodeMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
        return result;
    };
#ifdef IPPVIEW_EXTENDED_CODECS
    if (svg) return finish({readSvgRegion(sized)});
    if (request.decoder == RegionDecoder::Rows) return finish({readNativeRegion(sized, latest)});
#endif
#ifdef IPPVIEW_IPPSTILL
    if (request.decoder == RegionDecoder::IppStill)
        return finish(readIppStillRegion(sized, [&] { return latest.load(std::memory_order_relaxed) != request.generation; }));
#endif
    RegionResult result;
    auto diskKey = diskRegionKey(sized);
    if (diskKey && loadDiskRegion(request.diskOptions, *diskKey, result.pixels) &&
        result.pixels.width == sized.outputWidth && result.pixels.height == sized.outputHeight && current()) {
        result.diskHit = true;
        return result;
    }
    result.pixels = {};
    if (request.decoder == RegionDecoder::Webp) {
        sized.memorySource = std::make_shared<PixelBuffer>(readWebtoonPixels(sized, latest));
        return finish(readMemoryRegion(sized, latest));
    }
    if (request.decoder == RegionDecoder::Photoshop) result = readPhotoshopRegion(sized, latest);
    else if (request.decoder == RegionDecoder::Bmp) result.pixels = readBmpRegion(sized, latest);
    else if (request.decoder == RegionDecoder::Tiff) result.pixels = readTiffRegion(sized, latest);
#ifdef IPPVIEW_TIFF_BLOCKS
    else if (request.decoder == RegionDecoder::TiffBlocks) result.pixels = readTiffBlockRegion(sized, latest);
#endif
#ifdef IPPVIEW_STREAM_CODECS
    else if (request.page == 0 && (request.decoder == RegionDecoder::Jpeg || request.decoder == RegionDecoder::Png))
        result = readStreamRegion(sized, latest);
#endif
    if (result.pixels.width != sized.outputWidth || result.pixels.height != sized.outputHeight) return {};
    result.diskKey = std::move(diskKey);
    return finish(std::move(result));
}

} // namespace ippview
