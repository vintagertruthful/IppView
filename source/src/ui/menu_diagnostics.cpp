#include "menu_diagnostics.h"
#include "chrome_theme.h"
#include "windows_compat.h"

#include <windows.h>
#include <dwmapi.h>
#include <cstdarg>
#include <cstdio>
#include <cwchar>
#include <memory>
#include <share.h>
#include <uxtheme.h>

namespace ippview {
namespace {

constexpr long logLimit = 256 * 1024;
std::unique_ptr<FILE, decltype(&fclose)> logFile{nullptr, fclose};
long written{};

void openLog(const std::filesystem::path& path) {
    std::error_code error;
    const auto bytes = std::filesystem::file_size(path, error);
    const bool append = !error && bytes < logLimit;
    logFile.reset(_wfsopen(path.c_str(), append ? L"ab" : L"wb", _SH_DENYWR));
    written = append ? static_cast<long>(bytes) : 0;
}

} // namespace

void setMenuDiagnostics(bool enabled, const std::filesystem::path& settings) {
    if (!enabled) {
        if (logFile) menuDiagnostic("diagnostics disabled");
        logFile.reset();
        return;
    }
    if (logFile || settings.empty()) return;
    const auto folder = settings.parent_path() / L"diagnostics";
    std::error_code error;
    std::filesystem::create_directories(folder, error);
    if (error) return;
    const auto pid = GetCurrentProcessId();
    openLog(folder / L"menu.log");
    if (!logFile) openLog(folder / (L"menu-" + std::to_wstring(pid) + L".log"));
    if (!logFile) return;

    menuDiagnostic("diagnostics enabled schema=2 pid=%lu bits=%zu legacy_frame=%d legacy_dpi=%d",
                   pid, sizeof(void*) * 8, usesLegacyWindowChrome(), usesLegacyDpi());
    menuDiagnostic("environment %ls", menuEnvironment(nullptr).c_str());
}

std::wstring menuEnvironment(HWND window) {
    DWORD build{};
    wchar_t buildText[16]{};
    DWORD buildBytes = sizeof(buildText);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"CurrentBuildNumber",
                     RRF_RT_REG_SZ, nullptr, buildText, &buildBytes) == ERROR_SUCCESS)
        build = static_cast<DWORD>(wcstoul(buildText, nullptr, 10));
    BOOL composition{}, shadow{}, smoothing{}, animations{};
    UINT smoothingType{};
    HIGHCONTRASTW contrast{sizeof(contrast)};
    DwmIsCompositionEnabled(&composition);
    SystemParametersInfoW(SPI_GETDROPSHADOW, 0, &shadow, 0);
    SystemParametersInfoW(SPI_GETFONTSMOOTHING, 0, &smoothing, 0);
    SystemParametersInfoW(SPI_GETFONTSMOOTHINGTYPE, 0, &smoothingType, 0);
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animations, 0);
    SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0);
    wchar_t report[384]{};
    swprintf_s(report, L"windows_build=%lu bits=%zu remote=%d theme_active=%d composition=%d system_shadow=%d "
        L"font_smoothing=%d smoothing_type=%u high_contrast=%d animations=%d dpi=%u monitors=%d legacy_frame=%d legacy_dpi=%d",
        build, sizeof(void*) * 8, GetSystemMetrics(SM_REMOTESESSION), IsThemeActive(), composition, shadow,
        smoothing, smoothingType, (contrast.dwFlags & HCF_HIGHCONTRASTON) != 0, animations,
        window ? windowDpi(window) : systemDpi(), GetSystemMetrics(SM_CMONITORS), usesLegacyWindowChrome(), usesLegacyDpi());
    return report;
}

bool menuDiagnosticsActive() { return static_cast<bool>(logFile); }

void menuDiagnostic(const char* format, ...) {
    if (!logFile || written >= logLimit) return;
    const DWORD lastError = GetLastError();
    SYSTEMTIME time{};
    GetLocalTime(&time);
    const int prefix = fprintf(logFile.get(), "%04u-%02u-%02u %02u:%02u:%02u.%03u ",
                               unsigned(time.wYear), unsigned(time.wMonth), unsigned(time.wDay),
                               unsigned(time.wHour), unsigned(time.wMinute), unsigned(time.wSecond),
                               unsigned(time.wMilliseconds));
    va_list arguments;
    va_start(arguments, format);
    const int payload = vfprintf(logFile.get(), format, arguments);
    va_end(arguments);
    fputc('\n', logFile.get());
    fflush(logFile.get());
    if (prefix < 0 || payload < 0 || ferror(logFile.get())) logFile.reset();
    else written += prefix + payload + 1;
    SetLastError(lastError);
}

} // namespace ippview
