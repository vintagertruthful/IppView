#pragma once
#include "image_archive.h"

namespace ippview {
ArchiveSecret askArchivePassword(HWND owner, const std::filesystem::path& path, ArchiveStatus reason,
                                 bool dark, bool highContrast);
}
