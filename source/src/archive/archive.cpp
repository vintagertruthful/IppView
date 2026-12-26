#include "image_archive.h"
#include "archive_common.h"
#include "archive_stream.h"
#include "archive_libarchive.h"
#include "archive_7z.h"
#include "image.h"

#include <algorithm>
#include <cwctype>
#include <numeric>
#include <shlwapi.h>

#ifdef IPPVIEW_ZIP
#include <mz.h>
#include <mz_strm.h>
#include <mz_zip.h>
#include <zlib.h>
#endif

namespace ippview {
namespace {
std::filesystem::path extendedPath(std::filesystem::path path) {
    auto name = path.make_preferred().native();
    if (name.size() < MAX_PATH || name.starts_with(L"\\\\?\\") || name.starts_with(L"\\\\.\\")) return name;
    return name.starts_with(L"\\\\") ? L"\\\\?\\UNC\\" + name.substr(2) : L"\\\\?\\" + name;
}

constexpr auto MiB = 1024ull * 1024;
constexpr DWORD tempShare = FILE_SHARE_READ | FILE_SHARE_DELETE;
std::atomic<std::uint64_t> tempReserved{};
std::atomic<unsigned> tempSerial{};

bool zipPath(const std::filesystem::path& path) {
    const auto extension = path.extension().native();
    return _wcsicmp(extension.c_str(), L".zip") == 0 || _wcsicmp(extension.c_str(), L".cbz") == 0;
}

#ifdef IPPVIEW_ZIP
struct ZipStream {
    mz_stream stream{&callbacks, nullptr};
    HANDLE file{};
    const std::atomic<std::uint64_t>* latest{};
    std::uint64_t generation{};
    static mz_stream_vtbl callbacks;
};

mz_stream_vtbl ZipStream::callbacks{
    .is_open = [](void*) -> int32_t { return MZ_OK; },
    .read = [](void* stream, void* bytes, int32_t size) -> int32_t {
        const auto& source = *static_cast<const ZipStream*>(stream);
        if (source.latest->load(std::memory_order_relaxed) != source.generation) return MZ_READ_ERROR;
        DWORD read{};
        return size >= 0 && ReadFile(source.file, bytes, static_cast<DWORD>(size), &read, nullptr)
            ? static_cast<int32_t>(read) : MZ_READ_ERROR;
    },
    .tell = [](void* stream) -> int64_t {
        LARGE_INTEGER position{};
        return SetFilePointerEx(static_cast<ZipStream*>(stream)->file, {}, &position, FILE_CURRENT)
            ? position.QuadPart : MZ_TELL_ERROR;
    },
    .seek = [](void* stream, int64_t offset, int32_t origin) -> int32_t {
        LARGE_INTEGER distance{};
        distance.QuadPart = offset;
        return SetFilePointerEx(static_cast<ZipStream*>(stream)->file, distance, nullptr, static_cast<DWORD>(origin))
            ? MZ_OK : MZ_SEEK_ERROR;
    }
};

class ZipReader {
public:
    ZipReader(const std::filesystem::path& path, const std::atomic<std::uint64_t>& latest, std::uint64_t generation)
        : file(openArchiveHandle(path)) {
        stream.file = file.get();
        stream.latest = &latest;
        stream.generation = generation;
        if (!file || !GetFileInformationByHandle(file.get(), &revision) ||
            (revision.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return;
        zip = mz_zip_create();
        if (!zip) return;
        mz_zip_set_recover(zip, 0);
        if (mz_zip_open(zip, &stream, MZ_OPEN_MODE_READ) != MZ_OK) {
            mz_zip_delete(&zip);
            return;
        }
        uint32_t disk{};
        if (mz_zip_get_disk_number_with_cd(zip, &disk) != MZ_OK || disk) {
            mz_zip_close(zip);
            mz_zip_delete(&zip);
        }
    }
    ~ZipReader() {
        if (!zip) return;
        if (mz_zip_entry_is_open(zip) == MZ_OK) mz_zip_entry_read_close(zip, nullptr, nullptr, nullptr);
        mz_zip_close(zip);
        mz_zip_delete(&zip);
    }
    WinHandle file;
    ZipStream stream;
    BY_HANDLE_FILE_INFORMATION revision{};
    void* zip{};
};

std::wstring convertName(std::string_view raw, unsigned page) {
    if (raw.empty() || raw.find('\0') != std::string_view::npos) return {};
    const int length = static_cast<int>(raw.size());
    const int needed = MultiByteToWideChar(page, MB_ERR_INVALID_CHARS, raw.data(), length, nullptr, 0);
    if (!needed) return {};
    std::wstring text(static_cast<size_t>(needed), L'\0');
    return MultiByteToWideChar(page, MB_ERR_INVALID_CHARS, raw.data(), length, text.data(), needed) ? text : std::wstring{};
}

std::wstring entryName(const mz_zip_file& info, unsigned codePage) {
    const std::string_view raw(info.filename, info.filename_size);
    if (raw.find('\0') != std::string_view::npos) return {};
    if (info.flag & MZ_ZIP_FLAG_UTF8) return convertName(raw, CP_UTF8);
    auto extra = std::span(info.extrafield, info.extrafield_size);
    while (extra.size() >= 4) {
        const auto length = static_cast<size_t>(extra[2] | (extra[3] << 8));
        if (length > extra.size() - 4) break;
        if (extra[0] == 0x75 && extra[1] == 0x70 && length >= 5 && extra[4] == 1) {
            const auto crc = std::uint32_t(extra[5]) | (std::uint32_t(extra[6]) << 8) |
                             (std::uint32_t(extra[7]) << 16) | (std::uint32_t(extra[8]) << 24);
            if (crc32(0, reinterpret_cast<const Bytef*>(raw.data()), static_cast<uInt>(raw.size())) == crc) {
                auto name = convertName({reinterpret_cast<const char*>(extra.data() + 9), length - 5}, CP_UTF8);
                if (!name.empty()) return name;
            }
        }
        extra = extra.subspan(4 + length);
    }
    if (!codePage) {
        auto utf8 = convertName(raw, CP_UTF8);
        if (!utf8.empty()) return utf8;
        const auto locale = GetACP();
        codePage = locale == 936 || locale == 932 || locale == 949 || locale == 950 ? locale : 437;
    }
    auto name = convertName(raw, codePage);
    return name.empty() ? convertName(raw, 437) : name;
}

#endif


bool archiveOrder(const ArchiveItem& a, const ArchiveItem& b) {
    auto left = std::wstring_view(a.name), right = std::wstring_view(b.name);
    for (;;) {
        const auto l = left.find(L'/'), r = right.find(L'/');
        const bool leftLeaf = l == std::wstring_view::npos, rightLeaf = r == std::wstring_view::npos;
        if (leftLeaf != rightLeaf) return leftLeaf;
        const std::wstring lc(left.substr(0, l)), rc(right.substr(0, r));
        const auto order = StrCmpLogicalW(lc.c_str(), rc.c_str());
        if (order) return order < 0;
        if (leftLeaf) break;
        left.remove_prefix(l + 1);
        right.remove_prefix(r + 1);
    }
    if (a.name != b.name) return a.name < b.name;
    return a.position < b.position;
}

std::atomic<std::uint64_t> bytesInUse{};
constexpr auto totalArchiveBytes = 2 * archiveEntryLimit + 16 * 1024 * 1024;
struct ReservedBytes : ArchiveData {
    explicit ReservedBytes(size_t size) : ArchiveData(size) {}
    ~ReservedBytes() { bytesInUse.fetch_sub(size(), std::memory_order_relaxed); }
};
} // namespace

std::shared_ptr<ArchiveData> allocateArchiveData(std::uint64_t bytes) {
    auto prior = bytesInUse.load(std::memory_order_relaxed);
    do {
        if (bytes > totalArchiveBytes - prior) return {};
    } while (!bytesInUse.compare_exchange_weak(prior, prior + bytes, std::memory_order_relaxed));
    try {
        return std::make_shared<ReservedBytes>(static_cast<size_t>(bytes));
    } catch (...) {
        bytesInUse.fetch_sub(bytes, std::memory_order_relaxed);
        return {};
    }
}

WinHandle openArchiveHandle(const std::filesystem::path& path) {
    return takeHandle(CreateFileW(extendedPath(path).c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
}

bool archiveRevisionMatches(const BY_HANDLE_FILE_INFORMATION& a, const BY_HANDLE_FILE_INFORMATION& b) {
    return a.dwVolumeSerialNumber == b.dwVolumeSerialNumber && a.nFileIndexHigh == b.nFileIndexHigh &&
           a.nFileIndexLow == b.nFileIndexLow && a.nFileSizeHigh == b.nFileSizeHigh &&
           a.nFileSizeLow == b.nFileSizeLow && CompareFileTime(&a.ftLastWriteTime, &b.ftLastWriteTime) == 0;
}

bool archiveImageName(std::wstring_view name) {
    if (name.empty() || name.ends_with(L'/')) return false;
    const auto base = name.substr(name.find_last_of(L'/') + 1);
    if (base.starts_with(L"._")) return false;
    while (!name.empty()) {
        const auto slash = name.find(L'/');
        const std::wstring component(name.substr(0, slash));
        if (_wcsicmp(component.c_str(), L"__MACOSX") == 0) return false;
        if (slash == std::wstring_view::npos) break;
        name.remove_prefix(slash + 1);
    }
    // Interpret only the extension. UNC paths, stream names and reserved
    // filenames are meaningful only if the user explicitly saves a copy.
    const auto dot = base.find_last_of(L'.');
    return dot != std::wstring_view::npos && isImagePath(std::filesystem::path(L"image" + std::wstring(base.substr(dot))));
}

void sortArchiveItems(std::vector<ArchiveItem>& items) { std::ranges::sort(items, archiveOrder); }

bool ArchiveImage::sortBy(FolderOrder sort) try {
    if (sort == FolderOrder{}) {
        order.reset();
        return true;
    }
    const auto& items = archive->images;
    auto view = std::make_shared<ArchiveOrder>();
    view->sort = sort;
    view->indices.resize(items.size());
    std::iota(view->indices.begin(), view->indices.end(), size_t{});
    if (sort.by == FolderSort::Name) {
        std::ranges::reverse(view->indices);
    } else {
        // Scans already provide natural path order, including a tie-break for duplicate names.
        std::ranges::sort(view->indices, [&](size_t a, size_t b) {
            const auto& left = items[a];
            const auto& right = items[b];
            if (sort.by == FolderSort::Size && left.size != right.size)
                return sort.descending ? left.size > right.size : left.size < right.size;
            if (sort.by == FolderSort::Type) {
                const auto extension = [](const ArchiveItem& item) {
                    return item.name.c_str() + (item.name.rfind(L'.') + 1);
                };
                const int type = _wcsicmp(extension(left), extension(right));
                if (type) return sort.descending ? type > 0 : type < 0;
            }
            return a < b;
        });
    }
    view->ranks.resize(items.size());
    for (size_t i = 0; i < items.size(); ++i) view->ranks[view->indices[i]] = i;
    order = std::move(view);
    return true;
} catch (const std::bad_alloc&) {
    return false;
}

ArchivePassword::ArchivePassword(std::wstring_view password) : wide_(password) {
    const int size = WideCharToMultiByte(CP_UTF8, 0, wide_.data(), static_cast<int>(wide_.size()), nullptr, 0, nullptr, nullptr);
    if (size > 0) {
        utf8_.resize(static_cast<size_t>(size));
        WideCharToMultiByte(CP_UTF8, 0, wide_.data(), static_cast<int>(wide_.size()), utf8_.data(), size, nullptr, nullptr);
    }
}
ArchivePassword::~ArchivePassword() {
    if (!wide_.empty()) SecureZeroMemory(wide_.data(), wide_.size() * sizeof(wchar_t));
    if (!utf8_.empty()) SecureZeroMemory(utf8_.data(), utf8_.size());
}

bool archiveUsesTemp(std::wstring_view name, std::uint64_t size, bool encrypted) {
#ifdef IPPVIEW_STREAM_CODECS
    if (encrypted || size <= archiveEntryLimit || size > archiveTempLimit) return false;
    const auto dot = name.find_last_of(L'.');
    if (dot == std::wstring_view::npos) return false;
    const auto ext = name.substr(dot);
    for (const auto jpeg : {L".jpg", L".jpeg", L".jpe", L".jfif"})
        if (CompareStringOrdinal(ext.data(), static_cast<int>(ext.size()), jpeg, -1, TRUE) == CSTR_EQUAL) return true;
#else
    (void)name; (void)size; (void)encrypted;
#endif
    return false;
}

std::shared_ptr<ArchiveTempImage> ArchiveTempImage::create(std::uint64_t size) {
    auto result = std::shared_ptr<ArchiveTempImage>(new ArchiveTempImage);
    wchar_t base[32768];
    const auto length = GetTempPathW(static_cast<DWORD>(std::size(base)), base);
    if (!length || length >= std::size(base)) return {};
    const auto directory = extendedPath(std::filesystem::path(base) / L"IppView");
    if (!CreateDirectoryW(directory.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) return {};
    ULARGE_INTEGER free{};
    if (!GetDiskFreeSpaceExW(directory.c_str(), &free, nullptr, nullptr) || free.QuadPart < size + 64 * MiB)
        return {};
    // A cancelled detail job may still hold the previous image while the current one opens.
    auto reserved = tempReserved.load(std::memory_order_relaxed);
    do {
        if (size > 2 * archiveTempLimit - reserved) return {};
    } while (!tempReserved.compare_exchange_weak(reserved, reserved + size, std::memory_order_relaxed));
    result->size_ = size;
    for (unsigned attempt = 0; attempt < 8; ++attempt) {
        const auto name = directory / (L"archive-page-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
            std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(tempSerial.fetch_add(1, std::memory_order_relaxed)) + L".tmp");
        result->file_ = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, tempShare, nullptr, CREATE_NEW,
            FILE_FLAG_DELETE_ON_CLOSE | FILE_FLAG_SEQUENTIAL_SCAN | FILE_ATTRIBUTE_NOT_CONTENT_INDEXED, nullptr);
        if (result->file_ != INVALID_HANDLE_VALUE) return result;
        if (GetLastError() != ERROR_FILE_EXISTS) break;
    }
    return {};
}

ArchiveTempImage::~ArchiveTempImage() {
    if (file_ != INVALID_HANDLE_VALUE) CloseHandle(file_);
    tempReserved.fetch_sub(size_, std::memory_order_relaxed);
}

HANDLE ArchiveTempImage::openRead() const {
    // The anchor owns cleanup. Readers get independent file positions and share the anchor's access.
    return ReOpenFile(file_, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, 0);
}

bool isZipArchive(const std::filesystem::path& path) { return zipPath(path); }

bool isArchivePath(const std::filesystem::path& path) {
    const auto extension = path.extension().native();
    return zipPath(path) || _wcsicmp(extension.c_str(), L".rar") == 0 || _wcsicmp(extension.c_str(), L".cbr") == 0 ||
           _wcsicmp(extension.c_str(), L".7z") == 0 || _wcsicmp(extension.c_str(), L".cb7") == 0 ||
           _wcsicmp(extension.c_str(), L".tar") == 0;
}

ArchiveScanResult scanPictureArchive(const ArchiveScanRequest& request, const std::atomic<std::uint64_t>& latest) {
    if (isNativeSevenZipPath(request.path)) {
        if (request.password) return scanEncryptedSevenZip(request, latest);
        return scanNativeArchive(request, latest);
    }
    if (isNativeRarPath(request.path) && !request.password) {
        auto native = scanNativeArchive(request, latest);
        if (native.status != ArchiveStatus::Encrypted && native.status != ArchiveStatus::Invalid &&
            native.status != ArchiveStatus::Unsupported) return native;
    }
    if (!zipPath(request.path)) return usesArchiveReader(request.path) ?
        scanStreamArchive(request, latest) : ArchiveScanResult{{}, ArchiveStatus::Unsupported};
#ifndef IPPVIEW_ZIP
    (void)latest;
    return {{}, ArchiveStatus::MissingReader};
#else
    ZipReader reader(request.path, latest, request.generation);
    if (!reader.zip) return {};
    uint64_t count{};
    if (mz_zip_get_number_entry(reader.zip, &count) != MZ_OK) return {};
    constexpr auto entryCountLimit = 60'000;
    if (count > entryCountLimit) return {{}, ArchiveStatus::TooLarge};
    auto result = std::make_shared<PictureArchive>();
    result->path = request.path;
    result->revision = reader.revision;
    size_t countRead{}, nameChars{};
    auto next = mz_zip_goto_first_entry(reader.zip);
    for (; next == MZ_OK; next = mz_zip_goto_next_entry(reader.zip)) {
        if (latest.load(std::memory_order_relaxed) != request.generation) return {{}, ArchiveStatus::Cancelled};
        if (++countRead > entryCountLimit) return {{}, ArchiveStatus::TooLarge};
        mz_zip_file* info{};
        if (mz_zip_entry_get_info(reader.zip, &info) != MZ_OK || !info) return {};
        if (info->disk_number) return {{}, ArchiveStatus::Unsupported};
        if (info->uncompressed_size <= 0 || mz_zip_entry_is_dir(reader.zip) == MZ_OK ||
            mz_zip_entry_is_symlink(reader.zip) == MZ_OK) continue;
        auto name = entryName(*info, request.codePage);
        std::ranges::replace(name, L'\\', L'/');
        if (!archiveImageName(name)) continue;
        nameChars += name.size();
        if (nameChars > 4 * 1024 * 1024) return {{}, ArchiveStatus::TooLarge};
        const auto method = info->compression_method;
        const auto size = static_cast<std::uint64_t>(info->uncompressed_size);
        const bool encrypted = (info->flag & MZ_ZIP_FLAG_ENCRYPTED) != 0;
        const auto status = (method != MZ_COMPRESS_METHOD_STORE && method != MZ_COMPRESS_METHOD_DEFLATE) ?
            ArchiveStatus::Unsupported : archiveSizeStatus(name, size, encrypted);
        result->images.push_back({std::move(name), mz_zip_get_entry(reader.zip), size, info->crc, status, encrypted});
    }
    if (next != MZ_END_OF_LIST) return {};
    BY_HANDLE_FILE_INFORMATION after{};
    if (!GetFileInformationByHandle(reader.file.get(), &after) || !archiveRevisionMatches(result->revision, after))
        return {{}, ArchiveStatus::Changed};
    if (result->images.empty()) return {{}, ArchiveStatus::Empty};
    sortArchiveItems(result->images);
    return {std::move(result), ArchiveStatus::Ok};
#endif
}

#ifdef IPPVIEW_ZIP
static bool verifyZipAes(void* zip, int64_t compressedSize) {
    // minizip-ng 4.2.2 closes only the compressor on the read path.
    // Explicitly finish its AES stream so the authentication code is checked.
    void* compressor{};
    if (mz_zip_entry_get_compress_stream(zip, &compressor) != MZ_OK || !compressor) return false;
    auto* aes = static_cast<mz_stream*>(compressor)->base;
    int64_t consumed{}, footer{};
    return aes && mz_stream_get_prop_int64(aes, MZ_STREAM_PROP_TOTAL_IN, &consumed) == MZ_OK &&
        mz_stream_get_prop_int64(aes, MZ_STREAM_PROP_FOOTER_SIZE, &footer) == MZ_OK &&
        footer > 0 && compressedSize >= footer && consumed == compressedSize - footer &&
        mz_stream_close(aes) == MZ_OK;
}
#endif

static ArchiveBytes readZipImage(const ArchiveImage& entry, const std::atomic<std::uint64_t>& latest,
                                 std::uint64_t generation, std::uint64_t limit, bool prefix,
                                 HANDLE target = INVALID_HANDLE_VALUE) {
#ifndef IPPVIEW_ZIP
    (void)entry; (void)latest; (void)generation; (void)limit; (void)prefix; (void)target;
    return {{}, ArchiveStatus::MissingReader};
#else
    const auto& item = entry.item();
    if (latest.load(std::memory_order_relaxed) != generation) return {{}, ArchiveStatus::Cancelled};
    if (item.status != ArchiveStatus::Ok) return {{}, item.status};
    if (!prefix && item.size > limit) return {{}, ArchiveStatus::TooLarge};
    if (item.encrypted && !entry.password) return {{}, ArchiveStatus::Encrypted};

    ZipReader reader(entry.archive->path, latest, generation);
    if (!reader.zip || !archiveRevisionMatches(reader.revision, entry.archive->revision)) return {{}, ArchiveStatus::Changed};
    if (mz_zip_goto_entry(reader.zip, item.position) != MZ_OK) return {};
    mz_zip_file* info{};
    if (mz_zip_entry_get_info(reader.zip, &info) != MZ_OK || !info) return {};
    const bool checkCrc = info->aes_version <= 1;
    const auto password = entry.password ? entry.password->utf8() : nullptr;
    const auto opened = mz_zip_entry_read_open(reader.zip, 0, password);
    if (opened != MZ_OK)
        return {{}, opened == MZ_PASSWORD_ERROR ? ArchiveStatus::WrongPassword : ArchiveStatus::Invalid};
    const auto size = std::min(item.size, limit);
    const bool onDisk = target != INVALID_HANDLE_VALUE;
    auto bytes = allocateArchiveData(onDisk ? std::min(size, 64 * 1024ull) : size);
    if (!bytes) return {{}, ArchiveStatus::TooLarge};
    std::uint64_t length{};
    uLong checksum{};
    while (length < size) {
        if (latest.load(std::memory_order_relaxed) != generation) return {{}, ArchiveStatus::Cancelled};
        const int chunk = static_cast<int>(std::min(64 * 1024ull, size - length));
        auto* buffer = bytes->data() + (onDisk ? 0 : static_cast<size_t>(length));
        const auto read = mz_zip_entry_read(reader.zip, buffer, chunk);
        if (read <= 0 || read > chunk) return {};
        if (checkCrc) checksum = crc32(checksum, buffer, static_cast<uInt>(read));
        if (onDisk) {
            DWORD written{};
            if (!WriteFile(target, buffer, static_cast<DWORD>(read), &written, nullptr) ||
                written != static_cast<DWORD>(read)) return {{}, ArchiveStatus::TempUnavailable};
        }
        length += static_cast<std::uint64_t>(read);
    }
    if (length == item.size) {
        std::uint8_t excess{};
        if (mz_zip_entry_read(reader.zip, &excess, 1) != 0 ||
            (info->aes_version != 0 && !verifyZipAes(reader.zip, info->compressed_size)) ||
            mz_zip_entry_read_close(reader.zip, nullptr, nullptr, nullptr) != MZ_OK ||
            (checkCrc && checksum != item.crc)) return {};
    }
    BY_HANDLE_FILE_INFORMATION after{};
    if (!GetFileInformationByHandle(reader.file.get(), &after) || !archiveRevisionMatches(entry.archive->revision, after))
        return {{}, ArchiveStatus::Changed};
    if (onDisk) bytes.reset();
    return {std::move(bytes), ArchiveStatus::Ok};
#endif
}

static ArchiveBytes readEntry(const ArchiveImage& entry, const std::atomic<std::uint64_t>& latest,
                              std::uint64_t generation, std::uint64_t limit, HANDLE target, bool readAhead) {
    const auto& archive = *entry.archive;
    if (zipPath(archive.path)) return readZipImage(entry, latest, generation, limit, false, target);
    if (archive.encryptedSevenZip) {
        if (target != INVALID_HANDLE_VALUE) return {{}, ArchiveStatus::TooLarge};
        return readEncryptedSevenZip(entry, latest, generation, limit);
    }
    if (archive.nativeArchiveSession) return readNativeArchive(entry, latest, generation, limit, target);
    if (usesArchiveReader(archive.path)) return readStreamArchive(entry, latest, generation, limit, target, readAhead);
    return {{}, ArchiveStatus::Unsupported};
}

std::pair<std::shared_ptr<const ArchiveTempImage>, ArchiveStatus> stageArchiveImage(
    const ArchiveImage& entry, const std::atomic<std::uint64_t>& latest, std::uint64_t generation,
    const ArchiveStageStarted& started) {
    if (!entry) return {};
    if (latest.load(std::memory_order_relaxed) != generation) return {{}, ArchiveStatus::Cancelled};
    const auto& item = entry.item();
    if (item.status != ArchiveStatus::Ok) return {{}, item.status};
    if (!archiveUsesTemp(item)) return {{}, ArchiveStatus::TooLarge};
    const bool reuse = entry.archive->nativeArchiveSession && isNativeSevenZipPath(entry.archive->path);
    if (reuse) {
        if (auto cached = findNativeStage(entry)) {
            if (!archiveUnchanged(*entry.archive)) return {{}, ArchiveStatus::Changed};
            if (latest.load(std::memory_order_relaxed) != generation) return {{}, ArchiveStatus::Cancelled};
            return {std::move(cached), ArchiveStatus::Ok};
        }
    }
    auto temp = ArchiveTempImage::create(item.size);
    if (!temp) return {{}, ArchiveStatus::TempUnavailable};
    if (started) started(temp);
    const auto result = readEntry(entry, latest, generation, archiveTempLimit, temp->file_, false);
    if (result.status != ArchiveStatus::Ok) return {{}, result.status};
    if (latest.load(std::memory_order_relaxed) != generation) return {{}, ArchiveStatus::Cancelled};
    if (reuse) rememberNativeStage(entry, temp);
    return {std::move(temp), ArchiveStatus::Ok};
}

ArchiveBytes readArchiveImage(const ArchiveImage& entry, const std::atomic<std::uint64_t>& latest,
                              std::uint64_t generation, std::uint64_t limit, bool readAhead) {
    if (!entry) return {};
    return readEntry(entry, latest, generation, limit, INVALID_HANDLE_VALUE, readAhead);
}

bool isWebtoonPath(const std::filesystem::path& path) {
    const auto ext = path.extension().native();
    return _wcsicmp(ext.c_str(), L".jpg") == 0 || _wcsicmp(ext.c_str(), L".jpeg") == 0 ||
           _wcsicmp(ext.c_str(), L".jpe") == 0 || _wcsicmp(ext.c_str(), L".jfif") == 0 ||
           _wcsicmp(ext.c_str(), L".png") == 0 || _wcsicmp(ext.c_str(), L".apng") == 0 ||
           _wcsicmp(ext.c_str(), L".webp") == 0 || _wcsicmp(ext.c_str(), L".avif") == 0 ||
           _wcsicmp(ext.c_str(), L".avifs") == 0 || _wcsicmp(ext.c_str(), L".psd") == 0 ||
           _wcsicmp(ext.c_str(), L".psb") == 0;
}

bool visitArchivePrefixes(const ArchiveImage& first, const std::atomic<std::uint64_t>& latest,
                          std::uint64_t generation, const ArchivePrefixVisitor& visit) {
    if (!first || !archiveUnchanged(*first.archive)) return false;
    const auto& archive = *first.archive;
    const bool zip = zipPath(archive.path);
    // Oversized pages keep their place, but never request a payload from any reader.
    std::vector<size_t> sequence;
    auto entry = first;
    for (size_t i = 0; i < archive.images.size(); ++i) {
        if (latest.load(std::memory_order_relaxed) != generation) return false;
        const auto& item = archive.images[i];
        if (!isWebtoonPath(archiveSaveName(item.name))) continue;
        if (item.size > archiveEntryLimit) {
            entry.index = i;
            visit(entry, {{}, ArchiveStatus::TooLarge});
        } else sequence.push_back(i);
    }
    if (sequence.empty()) return archiveUnchanged(archive);
    // A solid stream must follow physical order even when the user reads backwards.
    if (!zip) std::ranges::sort(sequence, {}, [&](size_t i) { return archive.images[i].position; });
    if (!zip && !archive.nativeArchiveSession && !archive.encryptedSevenZip)
        return visitStreamPrefixes(first, sequence, latest, generation, visit);
    for (auto index : sequence) {
        if (latest.load(std::memory_order_relaxed) != generation) return false;
        entry.index = index;
        auto bytes = zip ? readZipImage(entry, latest, generation, archivePrefixLimit, true) :
            archive.encryptedSevenZip ? readEncryptedSevenZip(entry, latest, generation, archiveEntryLimit) :
            readNativeArchive(entry, latest, generation, archiveTempLimit, INVALID_HANDLE_VALUE, true);
        if (bytes.status == ArchiveStatus::Changed || bytes.status == ArchiveStatus::Cancelled) return false;
        visit(entry, bytes);
    }
    return archiveUnchanged(archive);
}

bool archiveUnchanged(const PictureArchive& archive) {
    const auto file = openArchiveHandle(archive.path);
    BY_HANDLE_FILE_INFORMATION revision{};
    return file && GetFileInformationByHandle(file.get(), &revision) && archiveRevisionMatches(revision, archive.revision);
}

const wchar_t* archiveStatusMessage(ArchiveStatus status) {
    switch (status) {
    case ArchiveStatus::MissingReader: return L"此构建未包含 ZIP 解码组件。";
    case ArchiveStatus::MissingArchiveReader: return L"缺少 RAR／TAR 读取组件，或组件无法启动。";
    case ArchiveStatus::Unsupported: return L"暂不支持此压缩格式或条目的压缩方法。";
    case ArchiveStatus::Empty: return L"此压缩包中没有可浏览的图片。";
    case ArchiveStatus::Changed: return L"压缩包已更改，请重新打开。";
    case ArchiveStatus::Encrypted: return L"此压缩包需要密码。";
    case ArchiveStatus::WrongPassword: return L"密码不正确，或加密数据已损坏。";
    case ArchiveStatus::TooLarge: return L"压缩包索引或图片超过读取上限。";
    case ArchiveStatus::TempUnavailable: return L"无法创建超大图临时文件。请检查临时目录权限及磁盘空间。";
    default: return L"压缩包或此条目已损坏，或暂时无法读取。";
    }
}

std::wstring archiveSaveName(std::wstring name) {
    name.erase(0, name.find_last_of(L"/\\") + 1);
    constexpr std::wstring_view forbidden = L"<>:\"/\\|?*";
    for (auto& ch : name) if (ch < 32 || forbidden.find(ch) != std::wstring_view::npos) ch = L'_';
    while (!name.empty() && (name.back() == L' ' || name.back() == L'.')) name.pop_back();
    if (name.empty()) return L"image";
    auto base = name.substr(0, name.find(L'.'));
    while (!base.empty() && base.back() == L' ') base.pop_back();
    for (auto& ch : base) ch = static_cast<wchar_t>(std::towupper(ch));
    const bool port = base.size() == 4 && (base.starts_with(L"COM") || base.starts_with(L"LPT")) &&
        std::wstring_view(L"0123456789¹²³").find(base[3]) != std::wstring_view::npos;
    if (port || base == L"CON" || base == L"PRN" || base == L"AUX" || base == L"NUL" ||
        base == L"CONIN$" || base == L"CONOUT$") name.insert(0, L"_");
    if (name.size() > 220) name = name.substr(0, 200) + std::filesystem::path(name).extension().wstring().substr(0, 16);
    return name;
}

static bool saveArchiveOutput(const std::filesystem::path& target, const std::optional<FileRevision>& expected,
                              const std::function<bool()>& canPublish, const auto& copy) {
    const auto path = extendedPath(target);
    const auto parent = path.parent_path();
    for (unsigned attempt = 0; attempt < 16; ++attempt) {
        const auto temporary = parent / (L".ippview-extract-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
            std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(attempt));
        bool ok = false;
        try {
            {
                auto file = takeHandle(CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                                   FILE_ATTRIBUTE_NORMAL, nullptr));
                if (!file) {
                    if (GetLastError() == ERROR_FILE_EXISTS) continue;
                    return false;
                }
                ok = copy(file.get()) && FlushFileBuffers(file.get());
            }
            const DWORD flags = MOVEFILE_WRITE_THROUGH | (expected ? MOVEFILE_REPLACE_EXISTING : 0);
            if (ok && canPublish() && (!expected || fileRevision(path) == expected) &&
                MoveFileExW(temporary.c_str(), path.c_str(), flags)) return true;
        } catch (...) {
            DeleteFileW(temporary.c_str());
            throw;
        }
        DeleteFileW(temporary.c_str());
        return false;
    }
    return false;
}

bool saveArchiveImage(const std::filesystem::path& target, std::span<const std::uint8_t> bytes,
                      const std::optional<FileRevision>& expected, const std::function<bool()>& canPublish) {
    return saveArchiveOutput(target, expected, canPublish, [bytes](HANDLE file) {
        DWORD written{};
        return WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) && written == bytes.size();
    });
}

bool saveArchiveImage(const std::filesystem::path& target, const ArchiveTempImage& source,
                      const std::optional<FileRevision>& expected, const std::function<bool()>& canPublish,
                      const std::atomic<std::uint64_t>& latest, std::uint64_t generation) {
    auto input = takeHandle(source.openRead());
    if (!input) return false;
    return saveArchiveOutput(target, expected, canPublish, [&](HANDLE file) {
        std::uint8_t buffer[64 * 1024];
        for (auto left = source.size(); left;) {
            if (latest.load(std::memory_order_relaxed) != generation) return false;
            const auto chunk = static_cast<DWORD>(std::min<std::uint64_t>(sizeof(buffer), left));
            DWORD read{}, written{};
            if (!ReadFile(input.get(), buffer, chunk, &read, nullptr) || !read ||
                !WriteFile(file, buffer, read, &written, nullptr) || written != read) return false;
            left -= read;
        }
        return true;
    });
}

} // namespace ippview
