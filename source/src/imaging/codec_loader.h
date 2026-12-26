#pragma once

#include <windows.h>
#include <filesystem>

namespace ippview {

bool extendedCodecFilesPresent();
bool photoshopLayersPresent();
bool openPhotoshopLayers(const std::filesystem::path& document, bool english);
HMODULE loadCodecComponent(const wchar_t* name);
bool prepareExtendedCodecs();

} // namespace ippview
