#include "disk_cache.h"
#include "image.h"
#include "image_format.h"
#include "win_handle.h"
#include "linear_color.h"

#include <bcrypt.h>
#include <objbase.h>
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <span>
#include <string_view>

namespace ippview {
namespace {

namespace fs = std::filesystem;
using Digest = std::array<unsigned char, 32>;
using Identity = std::array<std::uint64_t, 7>;
constexpr unsigned schema = 3;
constexpr std::uint64_t reserveFreeBytes = 64 * diskCacheMiB;
constexpr std::uint64_t linearLimit = 2 * nativeRegionByteLimit;

struct Hash {
    BCRYPT_HASH_HANDLE value{};
    bool ok{};
    Hash() {
        static const auto provider = [] {
            BCRYPT_ALG_HANDLE algorithm{};
            BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0);
            return algorithm;
        }();
        ok = provider && BCryptCreateHash(provider, &value, nullptr, 0, nullptr, 0, 0) >= 0;
    }
    ~Hash() { if (value) BCryptDestroyHash(value); }
    void bytes(const void* data, size_t size) {
        if (ok && size) ok = BCryptHashData(value, static_cast<PUCHAR>(const_cast<void*>(data)),
                                           static_cast<ULONG>(size), 0) >= 0;
    }
    template<class T> void add(const T& data) { bytes(&data, sizeof(T)); }
    bool finish(Digest& out) { return ok && BCryptFinishHash(value, out.data(), static_cast<ULONG>(out.size()), 0) >= 0; }
};

std::uint64_t ticks(FILETIME time) {
    return (static_cast<std::uint64_t>(time.dwHighDateTime) << 32) | time.dwLowDateTime;
}

bool identify(const fs::path& path, Identity& identity) {
    auto file = takeHandle(CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                          nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    BY_HANDLE_FILE_INFORMATION info{};
    FILE_BASIC_INFO basic{};
    if (!file || GetFileType(file.get()) != FILE_TYPE_DISK ||
        !GetFileInformationByHandle(file.get(), &info) ||
        !GetFileInformationByHandleEx(file.get(), FileBasicInfo, &basic, sizeof(basic)) ||
        (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return false;
    identity = {info.dwVolumeSerialNumber, info.nFileIndexHigh, info.nFileIndexLow,
                (static_cast<std::uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow,
                ticks(info.ftCreationTime), ticks(info.ftLastWriteTime),
                static_cast<std::uint64_t>(basic.ChangeTime.QuadPart)};
    return true;
}

bool unchanged(const DiskCacheKey& key) {
    Identity now{};
    return identify(key.source, now) && now == key.identity;
}

template<class T>
std::optional<DiskCacheKey> makeKey(const fs::path& source, const T& settings) {
    DiskCacheKey key{source};
    if (source.empty() || !identify(source, key.identity)) return {};
    Hash hash;
    hash.add(schema);
    constexpr auto decoderArchitecture = sizeof(void*);
    hash.add(decoderArchitecture);
    hash.add(key.identity);
    hash.add(settings);
    const auto& path = source.native();
    hash.bytes(path.data(), path.size() * sizeof(wchar_t));
    if (!hash.finish(key.digest)) return {};
    return key;
}

std::wstring hexName(const Digest& digest) {
    constexpr std::wstring_view digits = L"0123456789abcdef";
    std::wstring name;
    name.reserve(64);
    for (const auto byte : digest) {
        name += digits[byte >> 4];
        name += digits[byte & 15];
    }
    return name;
}

fs::path recordPath(const DiskCacheOptions& options, const DiskCacheKey& key) {
    return options.directory / (hexName(key.digest) + L".ivc");
}

fs::path uniquePath(const DiskCacheOptions& options, const wchar_t* extension) {
    GUID id{};
    wchar_t name[40]{};
    if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, name, static_cast<int>(std::size(name)))) return {};
    std::wstring compact;
    for (const auto ch : std::wstring_view(name)) {
        if (ch >= L'0' && ch <= L'9') compact += ch;
        if (ch >= L'A' && ch <= L'F') compact += ch + (L'a' - L'A');
        if (ch >= L'a' && ch <= L'f') compact += ch;
    }
    return options.directory / (compact + extension);
}

bool directoryReady(const DiskCacheOptions& options, bool create) {
    if (!options) return false;
    if (create) {
        std::error_code error;
        fs::create_directories(options.directory, error);
        if (error) return false;
    }
    const auto attributes = GetFileAttributesW(options.directory.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) &&
           !(attributes & FILE_ATTRIBUTE_REPARSE_POINT);
}

HANDLE lockDirectory(const DiskCacheOptions& options) {
    if (!directoryReady(options, true)) return INVALID_HANDLE_VALUE;
    const auto path = options.directory / L"quota.lock";
    for (unsigned attempt = 0; attempt < 16; ++attempt) {
        const auto handle = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
                                        FILE_ATTRIBUTE_NOT_CONTENT_INDEXED | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (handle != INVALID_HANDLE_VALUE || GetLastError() != ERROR_SHARING_VIOLATION) return handle;
        Sleep(8);
    }
    return INVALID_HANDLE_VALUE;
}

struct Entry {
    fs::path path;
    std::uint64_t bytes, lastUsed;
};

bool cacheName(std::wstring_view name, size_t length, std::wstring_view extension) {
    return name.size() == length + extension.size() && name.ends_with(extension) &&
        std::ranges::all_of(name.substr(0, length), [](wchar_t c) {
            return (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f');
        });
}

std::uint64_t entries(const DiskCacheOptions& options, std::vector<Entry>* records = nullptr) {
    WIN32_FIND_DATAW item{};
    const auto pattern = options.directory / L"*";
    const HANDLE search = FindFirstFileW(pattern.c_str(), &item);
    if (search == INVALID_HANDLE_VALUE) return 0;
    struct CloseSearch { HANDLE handle; ~CloseSearch() { FindClose(handle); } } closing{search};
    std::uint64_t total{};
    do {
        if (item.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) continue;
        const std::wstring_view name(item.cFileName);
        const bool record = cacheName(name, 64, L".ivc");
        const bool row = cacheName(name, 32, L".ivp");
        const bool interrupted = cacheName(name, 32, L".ivw");
        if (!record && !row && !interrupted) continue;
        const auto bytes = (static_cast<std::uint64_t>(item.nFileSizeHigh) << 32) | item.nFileSizeLow;
        if (records && interrupted && DeleteFileW((options.directory / name).c_str())) continue;
        if (records && record) records->push_back({options.directory / name, bytes, ticks(item.ftLastWriteTime)});
        total += bytes;
    } while (FindNextFileW(search, &item));
    return total;
}

bool makeRoom(const DiskCacheOptions& options, std::uint64_t bytes) {
    if (bytes > options.quota) return false;
    std::vector<Entry> records;
    auto used = entries(options, &records);
    ULARGE_INTEGER space{};
    if (!GetDiskFreeSpaceExW(options.directory.c_str(), &space, nullptr, nullptr)) return false;
    const auto fits = [&] {
        return used <= options.quota - bytes && (!bytes || space.QuadPart >= bytes + reserveFreeBytes);
    };
    if (fits()) return true;
    std::ranges::sort(records, {}, &Entry::lastUsed);
    for (const auto& entry : records) {
        if (!DeleteFileW(entry.path.c_str())) continue;
        used -= entry.bytes;
        if (bytes && space.QuadPart < bytes + reserveFreeBytes)
            GetDiskFreeSpaceExW(options.directory.c_str(), &space, nullptr, nullptr);
        if (fits()) return true;
    }
    return false;
}

struct Record {
    Digest dataHash, key;
    std::uint32_t version, kind, width, height, linearWidth, linearHeight, linearFlags;
    float peakNits;
    std::uint32_t sourceWidth, sourceHeight, pages, orientation, decoder, raw, imageFlags;
    std::uint32_t photoshop, documentWidth, documentHeight;
    std::uint32_t animation, animationFrames, animationFirstDelay;
    wchar_t backend[80];
};

std::uint64_t pixelCount(unsigned width, unsigned height, std::uint64_t maxBytes, unsigned bytesPerPixel) {
    if (!width || !height || height > maxBytes / bytesPerPixel / width) return 0;
    return static_cast<std::uint64_t>(width) * height;
}

bool safeRead(HANDLE file, void* data, size_t size) {
    DWORD read{};
    return ReadFile(file, data, static_cast<DWORD>(size), &read, nullptr) && read == size;
}

// Keep non-Photoshop records byte-compatible. Only PSD/PSB previews carry this extra block.
size_t metadataSize(const Record& record) {
    return record.photoshop ? sizeof(PhotoshopInfo) : 0;
}

bool hashRecord(Record record, const PhotoshopInfo& info, const PixelBuffer& pixels, Digest& result) {
    record.dataHash = {};
    Hash hash;
    hash.add(record);
    if (record.photoshop) hash.add(info);
    hash.bytes(pixels.bgra.data(), pixels.bgra.size());
    if (const auto& linear = pixels.linear) hash.bytes(linear->rgba.data(), linear->rgba.size() * 2);
    return hash.finish(result);
}

bool readRecord(const DiskCacheOptions& options, const DiskCacheKey& key, PixelBuffer& output, Image* image) {
    if (!directoryReady(options, false)) return false;
    const auto path = recordPath(options, key);
    constexpr auto share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
    auto file = takeHandle(CreateFileW(path.c_str(), GENERIC_READ, share, nullptr, OPEN_EXISTING,
                         FILE_FLAG_SEQUENTIAL_SCAN | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    Record record{};
    LARGE_INTEGER size{};
    FILE_ATTRIBUTE_TAG_INFO attributes{};
    if (!file || !GetFileInformationByHandleEx(file.get(), FileAttributeTagInfo, &attributes, sizeof(attributes)) ||
        (attributes.FileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) ||
        !GetFileSizeEx(file.get(), &size) || size.QuadPart < static_cast<LONGLONG>(sizeof(record)) ||
        static_cast<std::uint64_t>(size.QuadPart) > options.quota ||
        !safeRead(file.get(), &record, sizeof(record)) || record.version != schema ||
        record.kind != (image ? 1u : 2u) || record.key != key.digest) return false;
    const auto count = pixelCount(record.width, record.height, image ? previewByteLimit : nativeRegionByteLimit, 4);
    const auto linearCount = pixelCount(record.linearWidth, record.linearHeight, linearLimit, 8);
    const unsigned hdrTransfer = record.linearFlags >> 2;
    if (!count || ((record.linearWidth || record.linearHeight) && !linearCount) ||
        (hdrTransfer && (!linearCount || !(record.linearFlags & 1) || (hdrTransfer != 16 && hdrTransfer != 18))) ||
        !std::isfinite(record.peakNits) ||
        (linearCount && record.peakNits <= 0) ||
        static_cast<std::uint64_t>(size.QuadPart) != sizeof(record) + metadataSize(record) + count * 4 + linearCount * 8) return false;
    const bool photoshop = record.decoder == static_cast<unsigned>(RegionDecoder::Photoshop);
    if (photoshop && (!image || record.documentWidth != record.sourceWidth ||
        record.documentHeight != record.sourceHeight ||
        (record.photoshop != static_cast<unsigned>(PhotoshopSource::Composite) &&
         record.photoshop != static_cast<unsigned>(PhotoshopSource::Layers)))) return false;
    if (image && (!record.sourceWidth || !record.sourceHeight || !record.pages ||
        record.orientation < 1 || record.orientation > 8 ||
        (!photoshop && record.decoder >= static_cast<unsigned>(RegionDecoder::Memory) &&
         (record.decoder != static_cast<unsigned>(RegionDecoder::Rows) || record.raw ||
          !sameImageExtension(L".jxl", key.source.extension().native()))) ||
        record.raw > static_cast<unsigned>(RawSource::Unverified) || record.imageFlags > 511 ||
        ((record.imageFlags & 256) && record.decoder != static_cast<unsigned>(RegionDecoder::Jpeg)) ||
        record.photoshop > static_cast<unsigned>(PhotoshopSource::Thumbnail) ||
        (record.photoshop && (record.raw || !record.documentWidth || !record.documentHeight)) ||
        record.animation > static_cast<unsigned>(AnimationFormat::Ani) || record.animationFrames > 1 ||
        record.width > record.sourceWidth || record.height > record.sourceHeight ||
        record.backend[std::size(record.backend) - 1] != L'\0')) return false;
    PhotoshopInfo info{};
    if (record.photoshop && (!image || !safeRead(file.get(), &info, sizeof(info)) ||
        (info.version != 1 && info.version != 2) || info.whiteMatte > 1)) return false;
    PixelBuffer pixels{record.width, record.height, {}};
    pixels.bgra.resize(static_cast<size_t>(count * 4));
    if (!safeRead(file.get(), pixels.bgra.data(), pixels.bgra.size())) return false;
    if (linearCount) {
        auto linear = std::make_shared<LinearPixels>();
        linear->width = record.linearWidth;
        linear->height = record.linearHeight;
        linear->hdr = (record.linearFlags & 1) != 0;
        linear->displayAdaptive = (record.linearFlags & 2) != 0;
        linear->hdrTransfer = hdrTransfer;
        linear->peakNits = record.peakNits;
        linear->rgba.resize(static_cast<size_t>(linearCount * 4));
        if (!safeRead(file.get(), linear->rgba.data(), linear->rgba.size() * 2)) return false;
        pixels.linear = std::move(linear);
    }
    Digest checksum{};
    if (!hashRecord(record, info, pixels, checksum) || checksum != record.dataHash || !unchanged(key)) return false;
    if (image) {
        std::error_code error;
        image->modified = fs::last_write_time(key.source, error);
        if (error || !unchanged(key)) return false;
        image->fileBytes = key.identity[3];
        image->width = record.sourceWidth;
        image->height = record.sourceHeight;
        image->pages = record.pages;
        image->exifOrientation = record.orientation;
        image->regionDecoder = static_cast<RegionDecoder>(record.decoder);
        image->rawSource = static_cast<RawSource>(record.raw);
        image->photoshopInfo = info;
        image->photoshopSource = static_cast<PhotoshopSource>(record.photoshop);
        image->documentWidth = record.documentWidth;
        image->documentHeight = record.documentHeight;
        image->animation = static_cast<AnimationFormat>(record.animation);
        image->animationFrames = record.animationFrames;
        image->animationFirstDelay = record.animationFirstDelay;
        image->alpha = (record.imageFlags & 1) != 0;
        image->colorManaged = (record.imageFlags & 2) != 0;
        image->hasEmbeddedIcc = (record.imageFlags & 4) != 0;
        image->quarterJpegPreview = (record.imageFlags & 8) != 0;
        image->decodedColor = (record.imageFlags & 16) != 0;
        image->toneMapped = (record.imageFlags & 32) != 0;
        image->scaledOnly = (record.imageFlags & 64) != 0;
        image->gainMapPending = (record.imageFlags & 128) != 0;
        image->progressiveJpeg = (record.imageFlags & 256) != 0;
        image->backend = record.backend;
#ifdef IPPVIEW_IPPSTILL
        if (image->backend == L"IppStill" || image->ippStillSingleFrame()) {
            image->regionDecoder = RegionDecoder::IppStill;
            image->ippStillRevision = fileRevision(key.source);
            if (!unchanged(key)) return false;
        }
#endif
    }
    output = std::move(pixels);
    FILETIME used{}, now{};
    GetSystemTimeAsFileTime(&now);
    constexpr std::uint64_t touchPeriod = 60ull * 60 * 10'000'000;
    if (GetFileTime(file.get(), nullptr, nullptr, &used) && ticks(now) > ticks(used) + touchPeriod) {
        auto touch = takeHandle(CreateFileW(path.c_str(), FILE_WRITE_ATTRIBUTES, share, nullptr, OPEN_EXISTING,
                              FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        if (touch) SetFileTime(touch.get(), nullptr, nullptr, &now);
    }
    return true;
}

bool fillRecord(Record& record, const DiskCacheWrite& request) {
    const auto& pixels = *request.pixels;
    const auto* image = request.image.get();
    const auto count = pixelCount(pixels.width, pixels.height, image ? previewByteLimit : nativeRegionByteLimit, 4);
    if (!count || pixels.bgra.size() != count * 4) return false;
    record.key = request.key->digest;
    record.version = schema;
    record.kind = image ? 1u : 2u;
    record.width = pixels.width;
    record.height = pixels.height;
    if (image) {
        if (!cacheablePreview(*image)) return false;
        record.sourceWidth = image->width;
        record.sourceHeight = image->height;
        record.pages = image->pages;
        record.orientation = image->exifOrientation;
        // Earlier builds identify IppStill previews by their backend name.
        record.decoder = static_cast<unsigned>(image->regionDecoder == RegionDecoder::IppStill ?
            RegionDecoder::None : image->regionDecoder);
        record.raw = static_cast<unsigned>(image->rawSource);
        record.photoshop = static_cast<unsigned>(image->photoshopSource);
        record.documentWidth = image->documentWidth;
        record.documentHeight = image->documentHeight;
        record.animation = static_cast<unsigned>(image->animation);
        record.animationFrames = image->animationFrames;
        record.animationFirstDelay = image->animationFirstDelay;
        record.imageFlags = static_cast<unsigned>(image->alpha) | (image->colorManaged << 1) | (image->hasEmbeddedIcc << 2) |
            (image->quarterJpegPreview << 3) | (image->decodedColor << 4) | (image->toneMapped << 5) |
            (image->scaledOnly << 6) | (image->gainMapPending << 7) | (image->progressiveJpeg << 8);
        std::ranges::copy(image->backend, record.backend);
    }
    if (const auto& linear = pixels.linear) {
        const auto n = pixelCount(linear->width, linear->height, linearLimit, 8);
        if (!n || linear->rgba.size() != n * 4) return false;
        record.linearWidth = linear->width;
        record.linearHeight = linear->height;
        record.linearFlags = static_cast<unsigned>(linear->hdr) | (linear->displayAdaptive << 1) |
                             (linear->hdrTransfer << 2);
        record.peakNits = linear->peakNits;
    }
    return hashRecord(record, image ? image->photoshopInfo : PhotoshopInfo{}, pixels, record.dataHash);
}

} // namespace

DiskCacheOptions diskCacheOptions(const fs::path& chosenFolder, const fs::path& preferences, unsigned capacityMiB) {
    const auto root = chosenFolder.empty() ? preferences.parent_path() : chosenFolder;
    if (root.empty() || !root.is_absolute()) return {};
    return {root / L"IppView.Cache.v1", static_cast<std::uint64_t>(capacityMiB) * diskCacheMiB};
}

std::optional<DiskCacheKey> diskPreviewKey(const DecodeRequest& r) {
    if (!r.diskOptions || r.archive || r.jpegQuickOnly || r.photoshopQuickOnly || !r.maxWidth || !r.maxHeight) return {};
    const auto extension = r.path.extension();
    if (_wcsicmp(extension.c_str(), L".svg") == 0 || _wcsicmp(extension.c_str(), L".svgz") == 0) return {};
    // Older RAW entries can be thumbnail fallbacks even for a full sensor request.
    unsigned previewKind = isRawPath(r.path) ? 13 : sameImageExtension(L".jxl", extension.native()) ? 6 : 1;
#ifdef IPPVIEW_IPPSTILL_HDR
    // Older HEIF previews can be SDR-only even for advanced colour requests, or show a sequence cover.
    if (sameImageExtension(L".heic", extension.native())) previewKind = 3;
#endif
    // Old JPEG previews did not record scan type. Give only JPEG previews new
    // keys so reopening an existing cache cannot bypass progressive scheduling.
    if (sameImageExtension(L".jpg", extension.native()))
        previewKind = !r.advancedColor ? 14 : r.deferGainMap ? 15 : 16;
    // Never reuse a deferred base image for a request that needs its HDR plane.
    else if (r.advancedColor && (previewKind == 3 || sameImageExtension(L".avif", extension.native())))
        previewKind = r.deferGainMap ? 9 : 7;
    else if (r.advancedColor && previewKind == 6) previewKind = 10;
    if (sameImageExtension(L".psd", extension.native()) || sameImageExtension(L".psb", extension.native()))
        previewKind = 12; // PSD/PSB previews with source-resolution region support.
    return makeKey(r.path, std::array{previewKind, r.maxWidth, r.maxHeight, r.page, static_cast<unsigned>(r.autoExif),
        r.jpegFitWidth, r.jpegFitHeight, static_cast<unsigned>(r.jpegResizeQuickPreview),
        static_cast<unsigned>(r.rawMode), static_cast<unsigned>(r.embeddedIcc), static_cast<unsigned>(r.advancedColor),
        std::bit_cast<unsigned>(r.sdrWhiteNits), std::bit_cast<unsigned>(r.displayPeakNits),
        static_cast<unsigned>(r.exactPreviewSize)});
}

std::optional<DiskCacheKey> diskRegionKey(const RegionRequest& r) {
    if (!r.diskOptions || r.archiveData || r.archiveTemp || r.memorySource ||
        r.decoder == RegionDecoder::None || r.decoder == RegionDecoder::Memory || r.decoder == RegionDecoder::Svg) return {};
    const unsigned kind = r.heifGainMap ? 11u : r.advancedColor && r.decoder == RegionDecoder::Jpeg ? 8u : 2u;
    auto key = makeKey(r.path, std::array{kind, r.page, r.width, r.height, r.region.x, r.region.y, r.region.width,
        r.region.height, static_cast<unsigned>(r.decoder), r.exifOrientation, r.outputWidth, r.outputHeight,
        static_cast<unsigned>(r.colorManaged), static_cast<unsigned>(r.embeddedIcc), static_cast<unsigned>(r.advancedColor),
        static_cast<unsigned>(r.mapJpegCmyk)});
    if (!key || key->identity[3] != r.fileBytes) return {};
    return key;
}

bool cacheablePreview(const Image& image) {
    return !image.hdrScaleUnknown && !image.heifGainMap && image.detectedExtension.empty() &&
           image.animationFrames < 2 && !image.archiveData &&
           !image.archiveTemp && image.regionDecoder != RegionDecoder::Memory && image.regionDecoder != RegionDecoder::Svg &&
           image.regionDecoder != RegionDecoder::Bmp && image.rawSource != RawSource::Full &&
           !image.quarterJpegPreview &&
           image.backend.size() < std::size(Record{}.backend) && image.width && image.height;
}

bool loadDiskPreview(const DiskCacheOptions& options, const DiskCacheKey& key, Image& image) {
    try {
        Image found;
        if (!readRecord(options, key, found.preview, &found)) return false;
        image = std::move(found);
        return true;
    } catch (...) { return false; }
}

bool loadDiskRegion(const DiskCacheOptions& options, const DiskCacheKey& key, PixelBuffer& pixels) {
    try { return readRecord(options, key, pixels, nullptr); }
    catch (...) { return false; }
}

bool writeDiskCache(const DiskCacheWrite& request, const std::atomic<std::uint64_t>& latest) {
    const auto current = [&] { return latest.load(std::memory_order_relaxed) == request.generation; };
    if (!request.options || !current()) return false;
    const auto thread = GetCurrentThread();
    struct Background {
        HANDLE thread;
        bool active;
        ~Background() { if (active) SetThreadPriority(thread, THREAD_MODE_BACKGROUND_END); }
    } background{thread, SetThreadPriority(thread, THREAD_MODE_BACKGROUND_BEGIN) != FALSE};
    if (!request.key) {
        if (!directoryReady(request.options, false)) return false;
        auto lock = takeHandle(lockDirectory(request.options));
        return lock && current() && makeRoom(request.options, 0);
    }
    if (!request.pixels || !unchanged(*request.key)) return false;
    Record record{};
    if (!fillRecord(record, request) || !current()) return false;
    auto lock = takeHandle(lockDirectory(request.options));
    if (!lock) return false;
    const auto destination = recordPath(request.options, *request.key);
    const auto& pixels = *request.pixels;
    const auto bytes = sizeof(record) + metadataSize(record) + pixels.bgra.size() + (pixels.linear ? pixels.linear->rgba.size() * 2 : 0);
    // The caller already tried reading the destination. Replacing it also repairs
    // corrupt or incomplete records and never exposes a partially written record.
    const auto attrs = GetFileAttributesW(destination.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES) {
        if (attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT) || !DeleteFileW(destination.c_str())) return false;
    }
    if (!current() || !makeRoom(request.options, bytes)) return false;
    const auto temporary = uniquePath(request.options, L".ivw");
    if (temporary.empty()) return false;
    auto file = takeHandle(CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                          FILE_ATTRIBUTE_NOT_CONTENT_INDEXED | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!file) return false;
    const auto write = [&](const void* data, size_t size) {
        const auto* begin = static_cast<const unsigned char*>(data);
        constexpr size_t block = 1024 * 1024;
        for (size_t offset = 0; offset < size; offset += block) {
            const auto chunk = static_cast<DWORD>(std::min(block, size - offset));
            DWORD done{};
            if (!current() || !WriteFile(file.get(), begin + offset, chunk, &done, nullptr) || done != chunk) return false;
        }
        return true;
    };
    const bool ready = write(&record, sizeof(record)) &&
        (!record.photoshop || write(&request.image->photoshopInfo, metadataSize(record))) &&
        write(pixels.bgra.data(), pixels.bgra.size()) &&
        (!pixels.linear || write(pixels.linear->rgba.data(), pixels.linear->rgba.size() * 2));
    file.reset();
    if (ready && current() && unchanged(*request.key) && MoveFileExW(temporary.c_str(), destination.c_str(), 0)) return true;
    DeleteFileW(temporary.c_str());
    return false;
}

std::uint64_t diskCacheSize(const DiskCacheOptions& options) {
    return directoryReady(options, false) ? entries(options) : 0;
}

HANDLE reservePngCacheFile(const DiskCacheOptions& options, std::uint64_t bytes) {
    auto lock = takeHandle(lockDirectory(options));
    if (!lock || !makeRoom(options, bytes)) return INVALID_HANDLE_VALUE;
    const auto path = uniquePath(options, L".ivp");
    if (path.empty()) return INVALID_HANDLE_VALUE;
    auto file = takeHandle(CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                          FILE_FLAG_DELETE_ON_CLOSE | FILE_ATTRIBUTE_TEMPORARY | FILE_ATTRIBUTE_NOT_CONTENT_INDEXED, nullptr));
    LARGE_INTEGER size{}, zero{};
    size.QuadPart = static_cast<LONGLONG>(bytes);
    if (!file || !SetFilePointerEx(file.get(), size, nullptr, FILE_BEGIN) || !SetEndOfFile(file.get()) ||
        !SetFilePointerEx(file.get(), zero, nullptr, FILE_BEGIN)) return INVALID_HANDLE_VALUE;
    return file.release();
}

} // namespace ippview
