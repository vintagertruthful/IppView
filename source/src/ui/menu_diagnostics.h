#pragma once
#include <string>
#include <windows.h>

#include <filesystem>

namespace ippview {

std::wstring menuEnvironment(HWND window);

void setMenuDiagnostics(bool enabled, const std::filesystem::path& settings);
bool menuDiagnosticsActive();
void menuDiagnostic(const char* format, ...);

} // namespace ippview
