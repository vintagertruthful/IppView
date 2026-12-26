#pragma once
#include "renderer.h"
#include <filesystem>
#include <span>
#include <vector>

namespace ippview::viewer {

namespace fs = std::filesystem;

using Paths = std::vector<fs::path>;

struct ProbeOptions {
    fs::path report, exportPath;
    unsigned page{}, archiveIndex{};
    bool rawFull{}, linearColor{}, animation{}, source{};
    unsigned turns{};
    bool flipX{}, flipY{}, warmRows{};
};

enum class SmokeUpdate { None, Available, Timeout };

struct SmokeOptions {
    SmokeUpdate update{};
    fs::path report, detailBgra;
    bool detail{}, fourK{}, waitForDrop{}, hold{};
};

struct LaunchOptions {
    Paths paths;
    ProbeOptions probe;
    SmokeOptions smoke;
    GraphicsPreference graphics = GraphicsPreference::LowPower;
    bool jpegQuarterPreview{}, archivePreRender = true, legacyChrome{}, validProbe = true;
};

LaunchOptions parseLaunchOptions(std::span<const wchar_t* const> arguments);
int probe(const fs::path& file, const ProbeOptions& options);

} // namespace ippview::viewer
