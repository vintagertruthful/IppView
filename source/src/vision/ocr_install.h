#pragma once

#include "local_ocr.h"
#include "ocr_languages.h"
#include <filesystem>

namespace ippview {
// An empty path means the version or the application folder is unavailable.
std::filesystem::path ocrInstallationFolder(OcrVersion version);

// On success, return nullptr and publish the installed executable path.
const wchar_t* installOcrPackage(const std::filesystem::path& zip, std::filesystem::path& installed,
                                 const OcrReaders& readers = allOcrReaders());
} // namespace ippview
