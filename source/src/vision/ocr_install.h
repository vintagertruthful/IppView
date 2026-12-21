#pragma once

#include <filesystem>

namespace ippview {
// On success, return nullptr and publish the installed executable path.
const wchar_t* installOcrPackage(const std::filesystem::path& zip, std::filesystem::path& installed);
} // namespace ippview
