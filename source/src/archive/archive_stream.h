#pragma once
#include "image_archive.h"
#include <span>

namespace ippview {

bool usesArchiveReader(const std::filesystem::path& path);
bool visitStreamPrefixes(const ArchiveImage& first, std::span<const size_t> sequence,
                         const std::atomic<std::uint64_t>& latest, std::uint64_t generation,
                         const ArchivePrefixVisitor& visit);
ArchiveScanResult scanStreamArchive(const ArchiveScanRequest& request, const std::atomic<std::uint64_t>& latest);
ArchiveBytes readStreamArchive(const ArchiveImage& entry, const std::atomic<std::uint64_t>& latest,
                               std::uint64_t generation, std::uint64_t limit, HANDLE target = INVALID_HANDLE_VALUE,
                               bool readAhead = false);

} // namespace ippview
