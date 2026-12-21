#pragma once

#include "image_archive.h"

namespace ippview {

ArchiveScanResult scanEncryptedSevenZip(const ArchiveScanRequest& request,
                                       const std::atomic<std::uint64_t>& latest);
ArchiveBytes readEncryptedSevenZip(const ArchiveImage& entry, const std::atomic<std::uint64_t>& latest,
                                  std::uint64_t generation, std::uint64_t limit);

} // namespace ippview
