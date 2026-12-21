#pragma once

#include <windows.h>

namespace ippview {

bool extendedCodecFilesPresent();
HMODULE loadCodecComponent(const wchar_t* name);
bool prepareExtendedCodecs();

} // namespace ippview
