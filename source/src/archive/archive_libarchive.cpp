#include "archive_libarchive.h"
#include "archive_common.h"

#include <archive.h>
#include <archive_entry.h>

#include <algorithm>
#include <cstring>
#include <mutex>

namespace ippview {
namespace {

class NativeReader {
public:
    NativeReader(const std::filesystem::path& path, const std::atomic<std::uint64_t>& latest,
                 std::uint64_t generation)
        : latest_(&latest), generation_(generation) {
        handle_ = openArchiveHandle(path);
        if (!handle_ || !GetFileInformationByHandle(handle_.get(), &revision) || !reader_) return;
        const bool supported = isNativeSevenZipPath(path)
            ? archive_read_support_format_7zip(reader_.get()) == ARCHIVE_OK
            : archive_read_support_format_rar(reader_.get()) == ARCHIVE_OK &&
                archive_read_support_format_rar5(reader_.get()) == ARCHIVE_OK;
        if (!supported || archive_read_set_callback_data(reader_.get(), this) != ARCHIVE_OK ||
            archive_read_set_read_callback(reader_.get(), readBlock) != ARCHIVE_OK ||
            archive_read_set_skip_callback(reader_.get(), skip) != ARCHIVE_OK ||
            archive_read_set_seek_callback(reader_.get(), seek) != ARCHIVE_OK) return;
        valid_ = archive_read_open1(reader_.get()) == ARCHIVE_OK;
    }

    explicit operator bool() const { return valid_; }
    bool stopped() const { return latest_ && latest_->load(std::memory_order_relaxed) != generation_; }
    void bind(const std::atomic<std::uint64_t>& latest, std::uint64_t generation) {
        latest_ = &latest;
        generation_ = generation;
    }
    void unbind() { latest_ = nullptr; }
    std::int64_t nextPosition{};
    archive* get() const { return reader_.get(); }
    bool encrypted(archive_entry* entry = nullptr) const {
        return (entry && archive_entry_is_encrypted(entry)) ||
               (reader_ && archive_read_has_encrypted_entries(reader_.get()) > 0);
    }
    ArchiveStatus failure() const {
        if (stopped()) return ArchiveStatus::Cancelled;
        return encrypted() ? ArchiveStatus::Encrypted : ArchiveStatus::Invalid;
    }

    BY_HANDLE_FILE_INFORMATION revision{};

private:
    static la_ssize_t readBlock(archive*, void* context, const void** data) {
        auto& reader = *static_cast<NativeReader*>(context);
        if (reader.stopped()) return -1;
        DWORD read{};
        if (!ReadFile(reader.handle_.get(), reader.buffer_.data(),
                      static_cast<DWORD>(reader.buffer_.size()), &read, nullptr)) return -1;
        *data = reader.buffer_.data();
        return static_cast<la_ssize_t>(read);
    }
    static la_int64_t skip(archive*, void* context, la_int64_t requested) {
        auto& reader = *static_cast<NativeReader*>(context);
        if (reader.stopped()) return -1;
        LARGE_INTEGER offset{}, position{};
        if (!SetFilePointerEx(reader.handle_.get(), offset, &position, FILE_CURRENT)) return -1;
        const auto fileSize = (static_cast<std::uint64_t>(reader.revision.nFileSizeHigh) << 32) |
                              reader.revision.nFileSizeLow;
        const auto remaining = static_cast<la_int64_t>(fileSize) - position.QuadPart;
        offset.QuadPart = std::min(requested, std::max<la_int64_t>(0, remaining));
        return SetFilePointerEx(reader.handle_.get(), offset, nullptr, FILE_CURRENT) ? offset.QuadPart : -1;
    }
    static la_int64_t seek(archive*, void* context, la_int64_t requested, int origin) {
        auto& reader = *static_cast<NativeReader*>(context);
        if (reader.stopped()) return ARCHIVE_FATAL;
        DWORD method{};
        switch (origin) {
        case SEEK_SET: method = FILE_BEGIN; break;
        case SEEK_CUR: method = FILE_CURRENT; break;
        case SEEK_END: method = FILE_END; break;
        default: return ARCHIVE_FATAL;
        }
        LARGE_INTEGER offset{}, position{};
        offset.QuadPart = requested;
        return SetFilePointerEx(reader.handle_.get(), offset, &position, method) ? position.QuadPart : ARCHIVE_FATAL;
    }

    const std::atomic<std::uint64_t>* latest_;
    std::uint64_t generation_;
    WinHandle handle_;
    std::vector<char> buffer_{std::vector<char>(256 * 1024)};
    std::unique_ptr<archive, decltype(&archive_read_free)> reader_{archive_read_new(), archive_read_free};
    bool valid_{};
};

} // namespace

struct NativeArchiveSession {
    std::mutex mutex;
    std::unique_ptr<NativeReader> reader;
    // Keep one verified delete-on-close file and its small neighbour under the original reservations.
    size_t stagedIndex{}, neighbourIndex{};
    std::shared_ptr<const ArchiveTempImage> staged;
    std::shared_ptr<const ArchiveData> neighbour;
};

std::shared_ptr<const ArchiveTempImage> findNativeStage(const ArchiveImage& entry) {
    auto& session = *entry.archive->nativeArchiveSession;
    std::lock_guard lock(session.mutex);
    if (session.stagedIndex == entry.index) return session.staged;
    session.neighbour.reset();
    session.staged.reset();
    return {};
}

void rememberNativeStage(const ArchiveImage& entry, std::shared_ptr<const ArchiveTempImage> temp) {
    auto& session = *entry.archive->nativeArchiveSession;
    std::lock_guard lock(session.mutex);
    session.neighbour.reset();
    session.stagedIndex = entry.index;
    session.staged = std::move(temp);
}

bool isNativeRarPath(const std::filesystem::path& path) {
    const auto extension = path.extension().native();
    return _wcsicmp(extension.c_str(), L".rar") == 0 || _wcsicmp(extension.c_str(), L".cbr") == 0;
}

bool isNativeSevenZipPath(const std::filesystem::path& path) {
    const auto extension = path.extension().native();
    return _wcsicmp(extension.c_str(), L".7z") == 0 || _wcsicmp(extension.c_str(), L".cb7") == 0;
}

ArchiveScanResult scanNativeArchive(const ArchiveScanRequest& request, const std::atomic<std::uint64_t>& latest) {
    NativeReader reader(request.path, latest, request.generation);
    if (!reader) return {{}, reader.failure()};
    auto result = std::make_shared<PictureArchive>();
    result->path = request.path;
    result->revision = reader.revision;
    result->nativeArchiveSession = std::make_shared<NativeArchiveSession>();
    std::size_t nameChars{};
    for (std::int64_t position = 0;; ++position) {
        if (reader.stopped()) return {{}, ArchiveStatus::Cancelled};
        archive_entry* header{};
        const auto status = archive_read_next_header(reader.get(), &header);
        if (reader.encrypted(header)) return {{}, ArchiveStatus::Encrypted};
        if (status == ARCHIVE_EOF) break;
        if (status != ARCHIVE_OK) return {{}, reader.failure()};
        if (position >= 60'000) return {{}, ArchiveStatus::TooLarge};
        if (archive_entry_filetype(header) != AE_IFREG || !archive_entry_size_is_set(header) ||
            archive_entry_size(header) <= 0 || archive_entry_hardlink(header)) continue;
        const auto path = archive_entry_pathname_w(header);
        // Preserve labels and ordinal identity through the fallback if conversion is unavailable.
        if (!path || !*path) return {{}, ArchiveStatus::Unsupported};
        std::wstring name(path);
        std::ranges::replace(name, L'\\', L'/');
        if (!archiveImageName(name)) continue;
        nameChars += name.size();
        if (nameChars > 4 * 1024 * 1024) return {{}, ArchiveStatus::TooLarge};
        const auto size = static_cast<std::uint64_t>(archive_entry_size(header));
        const auto itemStatus = archiveSizeStatus(name, size, false);
        result->images.push_back({std::move(name), position, size, 0, itemStatus, false, {}});
    }
    if (!archiveUnchanged(*result)) return {{}, ArchiveStatus::Changed};
    if (result->images.empty()) return {{}, ArchiveStatus::Empty};
    sortArchiveItems(result->images);
    return {std::move(result), ArchiveStatus::Ok};
}

ArchiveBytes readNativeArchive(const ArchiveImage& entry, const std::atomic<std::uint64_t>& latest,
                           std::uint64_t generation, std::uint64_t limit, HANDLE target, bool prefix) {
    const auto& item = entry.item();
    if (latest.load(std::memory_order_relaxed) != generation) return {{}, ArchiveStatus::Cancelled};
    if (item.status != ArchiveStatus::Ok) return {{}, item.status};
    if (!item.size || item.size > limit) return {{}, ArchiveStatus::TooLarge};
    const auto& session = entry.archive->nativeArchiveSession;
    std::unique_ptr<NativeReader> decoder;
    std::shared_ptr<const ArchiveData> cached;
    if (session) {
        std::lock_guard lock(session->mutex);
        if (target == INVALID_HANDLE_VALUE && session->neighbour && entry.index == session->neighbourIndex)
            cached = session->neighbour;
        else if (session->reader && session->reader->nextPosition <= item.position)
            decoder = std::move(session->reader);
    }
    if (cached) {
        if (!archiveUnchanged(*entry.archive)) return {{}, ArchiveStatus::Changed};
        if (latest.load(std::memory_order_relaxed) != generation) return {{}, ArchiveStatus::Cancelled};
        return {std::move(cached), ArchiveStatus::Ok};
    }
    if (decoder) decoder->bind(latest, generation);
    else decoder = std::make_unique<NativeReader>(entry.archive->path, latest, generation);
    auto& reader = *decoder;
    if (!reader) return {{}, reader.failure()};
    if (!archiveRevisionMatches(entry.archive->revision, reader.revision) || !archiveUnchanged(*entry.archive))
        return {{}, ArchiveStatus::Changed};

    archive_entry* header{};
    for (; reader.nextPosition <= item.position; ++reader.nextPosition) {
        if (reader.stopped()) return {{}, ArchiveStatus::Cancelled};
        const auto status = archive_read_next_header(reader.get(), &header);
        if (reader.encrypted(header)) return {{}, ArchiveStatus::Encrypted};
        if (status != ARCHIVE_OK) return {{}, reader.failure()};
    }
    if (!archive_entry_size_is_set(header) || archive_entry_size(header) <= 0 ||
        static_cast<std::uint64_t>(archive_entry_size(header)) != item.size) return {};
    const bool onDisk = target != INVALID_HANDLE_VALUE;
    const auto needed = prefix ? std::min(archivePrefixLimit, item.size) : item.size;
    auto destination = onDisk ? std::shared_ptr<ArchiveData>{} : allocateArchiveData(needed);
    if (!onDisk && !destination) return {{}, ArchiveStatus::TooLarge};
    std::uint64_t written{};
    for (;;) {
        if (reader.stopped()) return {{}, ArchiveStatus::Cancelled};
        const void* block{};
        std::size_t size{};
        la_int64_t offset{};
        const auto status = archive_read_data_block(reader.get(), &block, &size, &offset);
        if (status == ARCHIVE_EOF) break;
        if (status != ARCHIVE_OK) return {{}, reader.failure()};
        if (offset < 0 || static_cast<std::uint64_t>(offset) != written || size > item.size - written) return {};
        if (size && onDisk) {
            DWORD count{};
            if (!WriteFile(target, block, static_cast<DWORD>(size), &count, nullptr) || count != size)
                return {{}, ArchiveStatus::TempUnavailable};
        } else if (size) {
            std::memcpy(destination->data() + static_cast<std::size_t>(written), block, std::min(size, needed - written));
        }
        written += size;
        if (needed < item.size && written >= needed) break;
    }
    if (written < needed) return {};
    if (!archiveUnchanged(*entry.archive)) return {{}, ArchiveStatus::Changed};
    constexpr auto small = 8ull * 1024 * 1024;
    if (!prefix && session && destination && item.size <= small) {
        std::lock_guard lock(session->mutex);
        if (session->staged && entry.rank() && entry.atRank(entry.rank() - 1).index == session->stagedIndex) {
            session->neighbourIndex = entry.index;
            session->neighbour = destination;
        }
    }
    // A solid 7z would otherwise inflate the entire large page again just to reach its successor.
    bool reuse = prefix;
    if (session && !prefix && (item.size <= small || (onDisk && isNativeSevenZipPath(entry.archive->path))) &&
        entry.nextIndex() < entry.archive->images.size()) {
        const auto& next = entry.archive->images[entry.nextIndex()];
        reuse = next.position >= reader.nextPosition && next.position - reader.nextPosition <= 8 && next.size <= small;
    }
    if (session && reuse) {
        reader.unbind();
        std::lock_guard lock(session->mutex);
        if (!session->reader || prefix) session->reader = std::move(decoder);
    }
    return {std::move(destination), ArchiveStatus::Ok};
}

} // namespace ippview
