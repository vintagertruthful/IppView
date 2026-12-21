#pragma once

#include "file_interaction.h"
#include <windows.h>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ippview {

enum class ArchiveStatus { Invalid, Ok, MissingReader, MissingArchiveReader, Unsupported,
    Empty, Changed, Encrypted, WrongPassword, TooLarge, TempUnavailable, Cancelled };
using ArchiveData = std::vector<std::uint8_t>;

class ArchivePassword {
public:
    explicit ArchivePassword(std::wstring_view password);
    ~ArchivePassword();
    ArchivePassword(const ArchivePassword&) = delete;
    ArchivePassword& operator=(const ArchivePassword&) = delete;
    const char* utf8() const { return utf8_.c_str(); }
    std::wstring_view wide() const { return wide_; }
private:
    std::wstring wide_;
    std::string utf8_;
};
using ArchiveSecret = std::shared_ptr<const ArchivePassword>;
inline bool archiveNeedsPassword(ArchiveStatus status) {
    return status == ArchiveStatus::Encrypted || status == ArchiveStatus::WrongPassword;
}

struct ArchiveItem {
    std::wstring name;
    std::int64_t position{};
    std::uint64_t size{};
    std::uint32_t crc{};
    ArchiveStatus status{};
    bool encrypted{};
    std::optional<std::uint64_t> block;
    std::wstring_view basename() const { return std::wstring_view(name).substr(name.find_last_of(L'/') + 1); }
};

struct NativeArchiveSession;
struct EncryptedSevenZip;
struct StreamArchiveReadAhead;
struct PictureArchive {
    std::filesystem::path path;
    BY_HANDLE_FILE_INFORMATION revision{};
    std::vector<ArchiveItem> images;
    bool solid{};
    std::shared_ptr<NativeArchiveSession> nativeArchiveSession;
    std::shared_ptr<EncryptedSevenZip> encryptedSevenZip;
    std::shared_ptr<StreamArchiveReadAhead> streamReadAhead;
};

inline bool archiveSortSupported(FolderSort by) {
    return by == FolderSort::Name || by == FolderSort::Size || by == FolderSort::Type;
}

struct ArchiveOrder {
    FolderOrder sort;
    std::vector<size_t> indices, ranks;
};

struct ArchiveImage {
    std::shared_ptr<const PictureArchive> archive;
    size_t index{};
    ArchiveSecret password;
    // Sorting changes navigation only. Reads and cache hits use the original scan index.
    std::shared_ptr<const ArchiveOrder> order;
    explicit operator bool() const { return archive && index < archive->images.size(); }
    const ArchiveItem& item() const { return archive->images[index]; }
    bool operator==(const ArchiveImage& other) const {
        return archive == other.archive && index == other.index && password == other.password;
    }
    FolderOrder sortOrder() const { return order ? order->sort : FolderOrder{}; }
    [[nodiscard]] bool sortBy(FolderOrder sort);
    size_t rank() const { return order ? order->ranks[index] : index; }
    ArchiveImage atRank(size_t rank) const { return {archive, order ? order->indices[rank] : rank, password, order}; }
    size_t nextIndex() const {
        const auto next = rank() + 1;
        return order && next < order->indices.size() ? order->indices[next] : next;
    }
};

struct ArchiveScanRequest {
    std::filesystem::path path;
    unsigned codePage{};
    std::int64_t selectPosition{-1};
    std::uint64_t generation{};
    ArchiveSecret password;
};

struct ArchiveScanResult {
    std::shared_ptr<const PictureArchive> archive;
    ArchiveStatus status{ArchiveStatus::Invalid};
};

struct ArchiveBytes {
    std::shared_ptr<const ArchiveData> data;
    ArchiveStatus status{ArchiveStatus::Invalid};
};

class ArchiveTempImage;
using ArchiveStageStarted = std::function<void(std::shared_ptr<const ArchiveTempImage>)>;

class ArchiveTempImage {
public:
    ~ArchiveTempImage();
    ArchiveTempImage(const ArchiveTempImage&) = delete;
    ArchiveTempImage& operator=(const ArchiveTempImage&) = delete;
    static std::shared_ptr<ArchiveTempImage> create(std::uint64_t size);
    HANDLE openRead() const;
    std::uint64_t size() const { return size_; }
private:
    ArchiveTempImage() = default;
    HANDLE file_{INVALID_HANDLE_VALUE};
    std::uint64_t size_{};
    friend std::pair<std::shared_ptr<const ArchiveTempImage>, ArchiveStatus>
        stageArchiveImage(const ArchiveImage&, const std::atomic<std::uint64_t>&, std::uint64_t, const ArchiveStageStarted&);
};

inline constexpr std::uint64_t archiveTempLimit = 512ull * 1024 * 1024;
inline constexpr std::uint64_t archiveTempPixels = 200'000'000;
bool archiveUsesTemp(std::wstring_view name, std::uint64_t size, bool encrypted);
inline bool archiveUsesTemp(const ArchiveItem& item) { return archiveUsesTemp(item.basename(), item.size, item.encrypted); }
std::pair<std::shared_ptr<const ArchiveTempImage>, ArchiveStatus> stageArchiveImage(
    const ArchiveImage& entry, const std::atomic<std::uint64_t>& latest, std::uint64_t generation,
    const ArchiveStageStarted& started = {});

inline constexpr std::uint64_t archiveEntryLimit = 128ull * 1024 * 1024;
bool isArchivePath(const std::filesystem::path& path);
bool isZipArchive(const std::filesystem::path& path);
ArchiveScanResult scanPictureArchive(const ArchiveScanRequest& request, const std::atomic<std::uint64_t>& latest);
ArchiveBytes readArchiveImage(const ArchiveImage& entry, const std::atomic<std::uint64_t>& latest,
                              std::uint64_t generation, std::uint64_t limit = archiveEntryLimit,
                              bool readAhead = false);
bool isWebtoonPath(const std::filesystem::path& path);
inline constexpr std::uint64_t archivePrefixLimit = 256 * 1024;
using ArchivePrefixVisitor = std::function<void(const ArchiveImage&, const ArchiveBytes&)>;
// Headers are layout hints only. Pixel reads must still verify the entire member.
bool visitArchivePrefixes(const ArchiveImage& first, const std::atomic<std::uint64_t>& latest,
                          std::uint64_t generation, const ArchivePrefixVisitor& visit);
bool archiveUnchanged(const PictureArchive& archive);
const wchar_t* archiveStatusMessage(ArchiveStatus status);
std::wstring archiveSaveName(std::wstring name);
bool saveArchiveImage(const std::filesystem::path& target, std::span<const std::uint8_t> bytes,
                      const std::optional<FileRevision>& expected, const std::function<bool()>& canPublish);
bool saveArchiveImage(const std::filesystem::path& target, const ArchiveTempImage& source,
                      const std::optional<FileRevision>& expected, const std::function<bool()>& canPublish,
                      const std::atomic<std::uint64_t>& latest, std::uint64_t generation);

} // namespace ippview
