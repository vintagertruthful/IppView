#pragma once

#include <windows.h>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <vector>

namespace ippview {
enum class FolderSort { Explorer, Name, Modified, Created, Size, Type };

struct FolderOrder {
    FolderSort by = FolderSort::Name;
    bool descending = false;
    bool operator==(const FolderOrder&) const = default;
};

struct FileRevision {
    DWORD volume{};
    std::uint64_t id{}, bytes{}, modified{};
    std::int64_t changed{};
    bool operator==(const FileRevision&) const = default;
};

std::optional<FileRevision> fileRevision(HANDLE file);
std::optional<FileRevision> fileRevision(const std::filesystem::path& path, DWORD access);
inline std::optional<FileRevision> fileRevision(const std::filesystem::path& path) {
    return fileRevision(path, FILE_READ_ATTRIBUTES);
}
std::optional<FileRevision> folderIdentity(const std::filesystem::path& path);
bool allowBackgroundRead(const std::filesystem::path& path);
bool imageNameLess(const std::filesystem::path& a, const std::filesystem::path& b);
bool sortFolderImages(std::vector<std::filesystem::path>& images, const std::filesystem::path& root,
                      FolderOrder order, std::uint64_t generation, const std::atomic<std::uint64_t>& latest);
} // namespace ippview
