#include "codec_loader.h"

#include <filesystem>
#include <string>

namespace ippview {
namespace {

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
