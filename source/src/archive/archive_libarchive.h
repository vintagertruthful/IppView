#pragma once
#include "image_archive.h"

namespace ippview {

bool isNativeRarPath(const std::filesystem::path& path);
bool isNativeSevenZipPath(const std::filesystem::path& path);
ArchiveScanResult scanNativeArchive(const ArchiveScanRequest& request, const std::atomic<std::uint64_t>& latest);
std::shared_ptr<const ArchiveTempImage> findNativeStage(const ArchiveImage& entry);
void rememberNativeStage(const ArchiveImage& entry, std::shared_ptr<const ArchiveTempImage> temp);
ArchiveBytes readNativeArchive(const ArchiveImage& entry, const std::atomic<std::uint64_t>& latest,
                          std::uint64_t generation, std::uint64_t limit, HANDLE target = INVALID_HANDLE_VALUE,
                          bool prefix = false);

} // namespace ippview
