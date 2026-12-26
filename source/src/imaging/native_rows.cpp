#include "native_rows.h"
#include "extended_image.h"
#include "tiff_area.h"
#include "win_handle.h"

#include <objbase.h>
#include <cstring>

namespace ippview {

// The handle owns the temporary file. A shared snapshot survives a viewer
// switch only while a crop or export still owns the same source revision.
class NativeRows {
public:
    NativeRows(unsigned w, unsigned h, unsigned orientation, FileRevision revision, bool jxl = false, bool exif = false)
        : width(w), height(h), orientation_(orientation), revision_(revision), jxl_(jxl), autoExif_(exif) {}
    ~NativeRows() { reset(); }

    bool create(bool localOnly = false) const {
        // Keep space for one retiring image during navigation.
        constexpr size_t budget = 2ull << 30;
        const auto bytes = size_t{width} * height * 4;
        auto used = reserved_.load();
        do {
            if (bytes > budget - used) return false;
        } while (!reserved_.compare_exchange_weak(used, used + bytes));
        bytes_ = bytes;
        const auto directory = std::filesystem::temp_directory_path();
        if (localOnly && GetDriveTypeW(directory.root_path().c_str()) != DRIVE_FIXED) return false;
        ULARGE_INTEGER free{};
        GUID id{};
        wchar_t name[40]{};
        if (!GetDiskFreeSpaceExW(directory.c_str(), &free, nullptr, nullptr) ||
            free.QuadPart < bytes + (64ull << 20) || FAILED(CoCreateGuid(&id)) ||
            !StringFromGUID2(id, name, static_cast<int>(std::size(name)))) return false;
        const auto path = directory / (std::wstring(jxl_ ? L"IppView-JXL-" : L"IppView-RAW-") + name + L".tmp");
        file_ = takeHandle(CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                           FILE_FLAG_DELETE_ON_CLOSE | FILE_ATTRIBUTE_NOT_CONTENT_INDEXED |
                           (localOnly ? FILE_ATTRIBUTE_TEMPORARY : 0), nullptr));
        return file_ != nullptr;
    }

    bool matches(const RegionRequest& request) const {
        return width == request.width && height == request.height && orientation_ == request.exifOrientation &&
               fileRevision(request.path) == revision_;
    }

    bool prepare(const RegionRequest& request, const std::atomic<std::uint64_t>& latest) const {
        std::unique_lock lock(init_, std::defer_lock);
        while (!lock.try_lock_for(std::chrono::milliseconds(30))) if (latest.load() != request.generation) return false;
        if (latest.load() != request.generation) return false;
        if (file_) return true;
#ifdef IPPVIEW_JXL
        // An uncached preview can still build rows on demand. If a detail
        // and an export overlap, only the first one does the work.
        try {
            if (jxl_ && create() && storeJxlRows(request, latest, autoExif_, file_.get(), profile_) &&
                latest.load() == request.generation && matches(request)) return true;
        } catch (...) {
            reset();
            throw;
        }
        reset();
#endif
        return false;
    }

    bool append(const std::vector<std::uint8_t>& buffer, DWORD bytes) {
        DWORD written{};
        return WriteFile(file_.get(), buffer.data(), bytes, &written, nullptr) && written == bytes;
    }

    PixelBuffer read(ImageRegion r, PixelAlpha alpha, const auto& stopped) const {
        PixelBuffer pixels{r.width, r.height};
        pixels.bgra.resize(size_t{r.width} * r.height * 4);
        const DWORD stride = r.width * 4;
        const DWORD batch = r.width == width ? r.height : 1;
        // A sideways PNG band spans all source rows but only a few columns.
        // Read just those columns from bounded views of the completed row file.
        const bool columns = jxl_ && alpha == PixelAlpha::Straight && r.height == height && r.width < width;
        const bool copied = columns && readColumns(r, pixels.bgra.data(), stopped);
        for (unsigned y = 0; !copied && y < r.height; y += batch) {
            if (stopped()) return {};
            const auto offset = (std::uint64_t{r.y + y} * width + r.x) * 4;
            OVERLAPPED pos{};
            pos.Offset = static_cast<DWORD>(offset);
            pos.OffsetHigh = static_cast<DWORD>(offset >> 32);
            DWORD got{};
            if (!ReadFile(file_.get(), pixels.bgra.data() + size_t{y} * stride, stride * batch, &got, &pos) ||
                got != stride * batch) return {};
        }
        pixels.alpha = alpha;
        if (!jxl_) return pixels;
        if (!profile_.empty()) {
            Image converted;
            DecodeRequest color;
            if (!copyExternalPixels({pixels.bgra.data(), r.width, r.height, stride,
                                     GUID_WICPixelFormat32bppRGBA, profile_}, color, converted, alpha)) return {};
            return std::move(converted.preview);
        }
        for (auto* p = pixels.bgra.data(); p != pixels.bgra.data() + pixels.bgra.size(); p += 4) {
            std::swap(p[0], p[2]);
            if (alpha == PixelAlpha::Premultiplied && p[3] != 255)
                for (unsigned c = 0; c < 3; ++c) p[c] = static_cast<std::uint8_t>((p[c] * p[3] + 127) / 255);
        }
        return pixels;
    }

    const unsigned width, height;
private:
    // A valid mapping can still fault on a disk read. Handle only that view's
    // read failures so the caller can retry using the ordinary file path.
    static int pageReadFailure(const EXCEPTION_RECORD& fault, const std::uint8_t* view, size_t length) noexcept {
        if (fault.ExceptionCode == EXCEPTION_IN_PAGE_ERROR && fault.NumberParameters >= 2 &&
            fault.ExceptionInformation[0] == 0 &&
            fault.ExceptionInformation[1] - reinterpret_cast<ULONG_PTR>(view) < length)
            return EXCEPTION_EXECUTE_HANDLER;
        return EXCEPTION_CONTINUE_SEARCH;
    }

    static bool copyColumns(std::uint8_t* output, const std::uint8_t* view,
                            size_t pitch, size_t stride, unsigned count) noexcept {
        __try {
            for (unsigned i = 0; i < count; ++i)
                std::memcpy(output + i * stride, view + i * pitch, stride);
            return true;
        } __except (pageReadFailure(*GetExceptionInformation()->ExceptionRecord, view, (count - 1) * pitch + stride)) {
            return false;
        }
    }

    bool readColumns(ImageRegion r, std::uint8_t* output, const auto& stopped) const {
        auto section = takeHandle(CreateFileMappingW(file_.get(), nullptr, PAGE_READONLY, 0, 0, nullptr));
        if (!section) return false;
        SYSTEM_INFO system{};
        GetSystemInfo(&system);
        const size_t pitch = size_t{width} * 4, stride = size_t{r.width} * 4;
        const unsigned batch = std::max(1u, static_cast<unsigned>((8u << 20) / pitch));
        for (unsigned y = 0; y < height; y += batch) {
            if (stopped()) return false;
            const unsigned count = std::min(batch, height - y);
            const auto offset = y * pitch + r.x * 4;
            const auto skip = offset % system.dwAllocationGranularity;
            const auto length = skip + (count - 1) * pitch + stride;
            const auto* view = static_cast<const std::uint8_t*>(
                MapViewOfFile(section.get(), FILE_MAP_READ, 0, static_cast<DWORD>(offset - skip), length));
            if (!view) return false;
            const bool copied = copyColumns(output + y * stride, view + skip, pitch, stride, count);
            UnmapViewOfFile(view);
            if (!copied) return false;
        }
        return true;
    }

#ifdef IPPVIEW_JXL
    friend HANDLE beginJxlCache(const NativeRows&) noexcept;
    friend void finishJxlCache(const NativeRows&, bool, std::vector<std::uint8_t>);
#endif
    void reset() const {
        file_.reset();
        profile_.clear();
        reserved_.fetch_sub(std::exchange(bytes_, 0));
    }

    const unsigned orientation_;
    const FileRevision revision_;
    const bool jxl_, autoExif_;
    mutable std::timed_mutex init_;
    mutable WinHandle file_;
    mutable std::vector<std::uint8_t> profile_;
    mutable size_t bytes_{};
    inline static std::atomic<size_t> reserved_{};
};

#ifdef IPPVIEW_JXL
HANDLE beginJxlCache(const NativeRows& rows) noexcept {
    try {
        if (rows.create(true)) return rows.file_.get();
    } catch (...) {
        // A missing or unwritable TEMP must not prevent the preview.
    }
    rows.reset();
    return nullptr;
}

void finishJxlCache(const NativeRows& rows, bool complete, std::vector<std::uint8_t> profile) {
    if (complete) rows.profile_ = std::move(profile);
    else rows.reset();
}
#endif

std::shared_ptr<const NativeRows> makeRawRows(unsigned width, unsigned height, unsigned orientation,
                                             FileRevision revision, const FillRows& fill) try {
    if (!width || !height || size_t{width} * height > (64ull << 20)) return {};
    auto rows = std::make_shared<NativeRows>(width, height, orientation, revision);
    if (!rows->create()) return {};
    const unsigned stride = width * 4;
    const unsigned batch = std::min(height, std::max(1u, (1u << 20) / stride));
    std::vector<std::uint8_t> buffer(size_t{batch} * stride);
    for (unsigned y = 0; y < height; y += batch) {
        const unsigned count = std::min(batch, height - y);
        if (!fill(y, count, buffer.data()) || !rows->append(buffer, count * stride)) return {};
    }
    return rows;
} catch (...) {
    return {};
}

std::shared_ptr<const NativeRows> makeJxlRows(unsigned width, unsigned height, bool autoExif, FileRevision revision) {
    if (!width || !height || std::max(width, height) > (1u << 20) || size_t{width} * height > 256'000'000) return {};
    return std::make_shared<NativeRows>(width, height, 1, revision, true, autoExif);
}

PixelBuffer readNativeRegion(const RegionRequest& request, const std::atomic<std::uint64_t>& latest,
                             PixelAlpha alpha) try {
    const auto& source = request.nativeRows;
    const auto& r = request.region;
    const auto stopped = [&] { return latest.load(std::memory_order_relaxed) != request.generation; };
    const unsigned w = request.outputWidth, h = request.outputHeight;
    const bool native = w == r.width && h == r.height;
    if (!source || stopped() || request.page || !w || !h || w > r.width || h > r.height ||
        r.x >= request.width || r.width > request.width - r.x ||
        r.y >= request.height || r.height > request.height - r.y ||
        h > (native ? nativeRegionByteLimit : regionByteLimit) / 4 / w || !source->matches(request) ||
        !source->prepare(request, latest)) return {};
    PixelBuffer pixels{w, h};
    if (native) {
        pixels = source->read(r, alpha, stopped);
    } else {
        pixels.bgra.resize(size_t{w} * h * 4);
        TiffAreaFilter<true> filter(r.width, r.height, w, h);
        filter.selectColumns(0, r.width);
        const unsigned batch = std::max(1u, (1u << 20) / (r.width * 4));
        for (unsigned top = 0; top < h; top = filter.outputBottom()) {
            filter.beginBand(top, h);
            for (unsigned y = filter.sourceTop(); y < filter.sourceBottom(); y += batch) {
                const unsigned n = std::min(batch, filter.sourceBottom() - y);
                if (stopped()) return {};
                auto band = source->read({r.x, r.y + y, r.width, n}, PixelAlpha::Premultiplied, stopped);
                if (band.bgra.empty()) return {};
                for (unsigned i = 0; i < n; ++i) filter.addRow<4>(y + i, band.bgra.data() + size_t{i} * r.width * 4);
            }
            filter.finishBand(pixels);
        }
    }
    if (stopped() || !source->matches(request)) return {};
    return pixels;
} catch (...) {
    return {};
}
} // namespace ippview
