#include "codec_loader.h"

#include <filesystem>
#include <string>

namespace ippview {
namespace {

constexpr wchar_t layersTool[] = L"ippview-layers.exe";

const std::filesystem::path& codecDirectory() {
    static const auto path = []() -> std::filesystem::path {
        std::wstring exe(32768, L'\0');
        const DWORD size = GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size()));
        if (!size || size >= exe.size()) return {};
        exe.resize(size);
        return std::filesystem::path(exe).parent_path() / L"codecs";
    }();
    return path;
}

bool codecComponentPresent(const wchar_t* name) {
    if (codecDirectory().empty()) return false;
    const DWORD attributes = GetFileAttributesW((codecDirectory() / name).c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

} // namespace

bool extendedCodecFilesPresent() {
    return codecComponentPresent(L"ippview-codecs.dll");
}

bool photoshopLayersPresent() {
    return codecComponentPresent(layersTool);
}

bool openPhotoshopLayers(const std::filesystem::path& document, bool english) {
    if (document.empty() || !photoshopLayersPresent()) return false;
    std::error_code error;
    const auto path = std::filesystem::absolute(document, error);
    if (error || path.native().find(L'"') != std::wstring::npos) return false;
    // Resolve the optional component beside the viewer, never on PATH or
    // relative to the image. The document is a single literal argument.
    const auto exe = codecDirectory() / layersTool;
    auto command = L"\"" + exe.native() + (english ? L"\" --en \"" : L"\" \"") + path.native() + L"\"";
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr,
                        codecDirectory().c_str(), &startup, &process)) return false;
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return true;
}

HMODULE loadCodecComponent(const wchar_t* name) {
    if (codecDirectory().empty()) return nullptr;
    return LoadLibraryExW((codecDirectory() / name).c_str(), nullptr,
                          LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
}

bool prepareExtendedCodecs() {
#ifdef IPPVIEW_CODEC_ABI
    static const HMODULE module = []() -> HMODULE {
        const HMODULE handle = loadCodecComponent(L"ippview-codecs.dll");
        if (handle && !GetProcAddress(handle, IPPVIEW_CODEC_ABI)) {
            FreeLibrary(handle);
            return nullptr;
        }
        return handle;
    }();
    return module != nullptr;
#else
    return false;
#endif
}

} // namespace ippview
