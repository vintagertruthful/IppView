#include "launch.h"
#include "windows_compat.h"

namespace ippview::viewer {

namespace {
bool parseProbeIndex(std::wstring_view text, unsigned& index) {
    if (text.empty()) return false;
    std::uint64_t value = 0;
    for (const auto digit : text) {
        if (digit < L'0' || digit > L'9') return false;
        value = value * 10 + (digit - L'0');
        if (value > UINT_MAX) return false;
    }
    index = static_cast<unsigned>(value);
    return true;
}
} // namespace

LaunchOptions parseLaunchOptions(std::span<const wchar_t* const> arguments) {
    LaunchOptions result;
    for (const std::wstring_view argument : arguments) {
        const auto equals = argument.find(L'=');
        const auto key = equals == argument.npos ? std::wstring_view{} : argument.substr(0, equals);
        const auto value = equals == argument.npos ? std::wstring_view{} : argument.substr(equals + 1);
        if (key == L"--probe") result.probe.report = value;
        else if (key == L"--probe-page")
            result.validProbe &= parseProbeIndex(value, result.probe.page);
        else if (key == L"--probe-archive-index")
            result.validProbe &= parseProbeIndex(value, result.probe.archiveIndex);
        else if (key == L"--probe-export") result.probe.exportPath = value;
        else if (key == L"--probe-turns")
            result.validProbe &= parseProbeIndex(value, result.probe.turns) && result.probe.turns < 4;
        else if (argument == L"--probe-flip-x") result.probe.flipX = true;
        else if (argument == L"--probe-flip-y") result.probe.flipY = true;
        else if (argument == L"--probe-warm-rows") result.probe.warmRows = true;
        else if (key == L"--smoke") result.smoke.report = value;
        else if (argument == L"--warp") result.graphics = GraphicsPreference::Warp;
        else if (argument == L"--legacy-chrome") result.legacyChrome = true;
        else if (argument == L"--win10-1507") forceWindows10Baseline();
        else if (argument == L"--system-gpu") result.graphics = GraphicsPreference::System;
        else if (argument == L"--jpeg-quarter-preview") result.jpegQuarterPreview = true;
        else if (argument == L"--serial-archive-preview") result.archivePreRender = false;
        else if (argument == L"--raw-full") result.probe.rawFull = true;
        else if (argument == L"--probe-linear") result.probe.linearColor = true;
        else if (argument == L"--probe-animation") result.probe.animation = true;
        else if (argument == L"--probe-source") result.probe.source = true;
        else if (argument == L"--detail") result.smoke.detail = true;
        else if (argument == L"--smoke-4k") result.smoke.fourK = true;
        else if (argument == L"--smoke-hold") result.smoke.hold = true;
        else if (argument == L"--smoke-update") result.smoke.update = SmokeUpdate::Available;
        else if (argument == L"--smoke-update=timeout") result.smoke.update = SmokeUpdate::Timeout;
        else if (key == L"--smoke-detail-bgra") result.smoke.detailBgra = value;
        else if (argument == L"--smoke-wait-for-drop") result.smoke.waitForDrop = true;
        else if (!argument.starts_with(L"--")) result.paths.emplace_back(argument);
    }
    return result;
}

} // namespace ippview::viewer
