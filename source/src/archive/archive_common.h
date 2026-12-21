#pragma once
#include "image_archive.h"
#include "win_handle.h"

namespace ippview {

WinHandle openArchiveHandle(const std::filesystem::path& path);
bool archiveRevisionMatches(const BY_HANDLE_FILE_INFORMATION& a, const BY_HANDLE_FILE_INFORMATION& b);
bool archiveImageName(std::wstring_view name);
inline ArchiveStatus archiveSizeStatus(std::wstring_view name, std::uint64_t size, bool encrypted) {
    return size <= archiveEntryLimit || archiveUsesTemp(name, size, encrypted) ?
        ArchiveStatus::Ok : ArchiveStatus::TooLarge;
}
void sortArchiveItems(std::vector<ArchiveItem>& items);
std::shared_ptr<ArchiveData> allocateArchiveData(std::uint64_t size);

} // namespace ippview
