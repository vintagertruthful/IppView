#include "file_interaction.h"
#include "win_handle.h"

#include <algorithm>
#include <ole2.h>
#include <exdisp.h>
#include <memory>
#include <optional>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <unordered_map>
#include <wrl/client.h>

namespace ippview {
namespace fs = std::filesystem;
namespace {

using Microsoft::WRL::ComPtr;
using ExplorerRanks = std::unordered_map<std::wstring, size_t>;

std::wstring win32Path(const fs::path& path) {
    auto name = path.native();
    if (name.size() >= MAX_PATH && path.is_absolute() && !name.starts_with(L"\\\\?\\") &&
        !name.starts_with(L"\\\\.\\")) {
        name = name.starts_with(L"\\\\") ? L"\\\\?\\UNC\\" + name.substr(2) : L"\\\\?\\" + name;
    }
    return name;
}

std::wstring explorerPath(const fs::path& path) {
    auto name = win32Path(path);
    const DWORD needed = GetLongPathNameW(name.c_str(), nullptr, 0);
    if (!needed) return name;
    std::wstring expanded(needed, L'\0');
    const DWORD length = GetLongPathNameW(name.c_str(), expanded.data(), needed);
    if (!length || length >= needed) return name;
    expanded.resize(length);
    return win32Path(fs::path(std::move(expanded)));
}

ExplorerRanks explorerRanks(const fs::path& root, std::uint64_t generation,
                            const std::atomic<std::uint64_t>& latest) {
    ComPtr<IShellWindows> windows;
    long count{};
    if (FAILED(CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_LOCAL_SERVER, IID_PPV_ARGS(&windows))) ||
        FAILED(windows->get_Count(&count))) return {};
    const auto wantedPath = explorerPath(root);
    for (long i = count; i > 0 && latest.load() == generation;) {
        VARIANT index{};
        index.vt = VT_I4;
        index.lVal = --i;
        ComPtr<IDispatch> entry;
        ComPtr<IServiceProvider> provider;
        ComPtr<IShellBrowser> browser;
        ComPtr<IShellView> shellView;
        ComPtr<IFolderView> view;
        ComPtr<IPersistFolder2> location;
        if (windows->Item(index, &entry) != S_OK || !entry || FAILED(entry.As(&provider)) ||
            FAILED(provider->QueryService(SID_STopLevelBrowser, IID_PPV_ARGS(&browser))) ||
            FAILED(browser->QueryActiveShellView(&shellView)) || FAILED(shellView.As(&view)) ||
            FAILED(view->GetFolder(IID_PPV_ARGS(&location)))) continue;
        PIDLIST_ABSOLUTE rawFolder{};
        if (FAILED(location->GetCurFolder(&rawFolder))) continue;
        const std::unique_ptr<void, decltype(&CoTaskMemFree)> folder(rawFolder, CoTaskMemFree);
        PWSTR rawPath{};
        if (FAILED(SHGetNameFromIDList(rawFolder, SIGDN_FILESYSPATH, &rawPath))) continue;
        const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> path(rawPath, CoTaskMemFree);
        if (CompareStringOrdinal(wantedPath.c_str(), -1, win32Path(fs::path(rawPath)).c_str(), -1, TRUE)
            != CSTR_EQUAL) continue;

        ComPtr<IEnumIDList> items;
        ComPtr<IShellFolder> shellFolder;
        if (FAILED(view->GetFolder(IID_PPV_ARGS(&shellFolder))) ||
            view->Items(SVGIO_ALLVIEW | SVGIO_FLAG_VIEWORDER, IID_PPV_ARGS(&items)) != S_OK || !items) continue;
        ExplorerRanks ranks;
        PITEMID_CHILD rawItem{};
        while (latest.load() == generation && items->Next(1, &rawItem, nullptr) == S_OK) {
            const std::unique_ptr<void, decltype(&CoTaskMemFree)> item(rawItem, CoTaskMemFree);
            STRRET display{};
            wchar_t name[MAX_PATH]{};
            if (SUCCEEDED(shellFolder->GetDisplayNameOf(rawItem, SHGDN_INFOLDER | SHGDN_FORPARSING, &display)) &&
                SUCCEEDED(StrRetToBufW(&display, rawItem, name, MAX_PATH))) ranks.try_emplace(name, ranks.size());
        }
        return ranks;
    }
    return {};
}

std::optional<std::uint64_t> fileSortValue(const fs::path& path, FolderSort by) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(win32Path(path).c_str(), GetFileExInfoStandard, &data)) return {};
    if (by == FolderSort::Size) return (std::uint64_t{data.nFileSizeHigh} << 32) | data.nFileSizeLow;
    const auto time = by == FolderSort::Created ? data.ftCreationTime : data.ftLastWriteTime;
    return (std::uint64_t{time.dwHighDateTime} << 32) | time.dwLowDateTime;
}

} // namespace

std::optional<FileRevision> fileRevision(HANDLE file) {
    BY_HANDLE_FILE_INFORMATION info{};
    FILE_BASIC_INFO basic{};
    const bool found = GetFileInformationByHandle(file, &info) != FALSE;
    GetFileInformationByHandleEx(file, FileBasicInfo, &basic, sizeof(basic));
    if (!found || (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return {};
    return FileRevision{info.dwVolumeSerialNumber,
        (std::uint64_t{info.nFileIndexHigh} << 32) | info.nFileIndexLow,
        (std::uint64_t{info.nFileSizeHigh} << 32) | info.nFileSizeLow,
        (std::uint64_t{info.ftLastWriteTime.dwHighDateTime} << 32) | info.ftLastWriteTime.dwLowDateTime,
        basic.ChangeTime.QuadPart};
}

std::optional<FileRevision> fileRevision(const fs::path& path) {
    const auto file = takeHandle(CreateFileW(win32Path(path).c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr));
    return file ? fileRevision(file.get()) : std::nullopt;
}

std::optional<FileRevision> folderIdentity(const fs::path& path) {
    const auto directory = takeHandle(CreateFileW(win32Path(path).c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    BY_HANDLE_FILE_INFORMATION info{};
    if (!directory || !GetFileInformationByHandle(directory.get(), &info) ||
        !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return {};
    return FileRevision{info.dwVolumeSerialNumber,
        (std::uint64_t{info.nFileIndexHigh} << 32) | info.nFileIndexLow};
}

bool allowBackgroundRead(const fs::path& path) {
    if (path.empty()) return false;
    WIN32_FIND_DATAW data{};
    const HANDLE search = FindFirstFileW(win32Path(path).c_str(), &data);
    if (search == INVALID_HANDLE_VALUE) return false;
    FindClose(search);
    return !(data.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_OFFLINE |
                                     FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS));
}

bool imageNameLess(const fs::path& a, const fs::path& b) {
    const int order = StrCmpLogicalW(a.filename().c_str(), b.filename().c_str());
    return order != 0 ? order < 0 : a.native() < b.native();
}

bool sortFolderImages(std::vector<fs::path>& images, const fs::path& root, FolderOrder order,
                      std::uint64_t generation, const std::atomic<std::uint64_t>& latest) {
    if (order.by == FolderSort::Name) {
        std::ranges::sort(images, [&](const auto& a, const auto& b) {
            return order.descending ? imageNameLess(b, a) : imageNameLess(a, b);
        });
        return false;
    }
    const auto ranks = order.by == FolderSort::Explorer ? explorerRanks(root, generation, latest) : ExplorerRanks{};
    struct Entry {
        fs::path path;
        std::optional<std::uint64_t> value;
        std::wstring type;
    };
    std::unordered_map<std::wstring, std::wstring> typeNames;
    std::vector<Entry> entries;
    entries.reserve(images.size());
    bool matchedExplorer = false;
    for (auto& path : images) {
        if (latest.load() != generation) return false;
        Entry entry{std::move(path)};
        if (order.by == FolderSort::Explorer) {
            if (const auto match = ranks.find(entry.path.filename().native()); match != ranks.end()) {
                entry.value = match->second;
                matchedExplorer = true;
            }
        } else if (order.by == FolderSort::Type) {
            const auto extension = entry.path.extension().native();
            auto [type, inserted] = typeNames.try_emplace(extension, extension);
            if (inserted) {
                SHFILEINFOW info{};
                if (SHGetFileInfoW((L"image" + extension).c_str(), FILE_ATTRIBUTE_NORMAL, &info, sizeof(info),
                                  SHGFI_USEFILEATTRIBUTES | SHGFI_TYPENAME) && info.szTypeName[0])
                    type->second = info.szTypeName;
            }
            entry.type = type->second;
        } else {
            entry.value = fileSortValue(entry.path, order.by);
        }
        entries.push_back(std::move(entry));
    }
    const bool descending = order.by != FolderSort::Explorer && order.descending;
    std::ranges::sort(entries, [&](const auto& a, const auto& b) {
        if (a.value.has_value() != b.value.has_value()) return a.value.has_value();
        if (a.value != b.value) return descending ? a.value > b.value : a.value < b.value;
        const int typeOrder = StrCmpLogicalW(a.type.c_str(), b.type.c_str());
        if (typeOrder != 0) return descending ? typeOrder > 0 : typeOrder < 0;
        return imageNameLess(a.path, b.path);
    });
    for (size_t i = 0; i < entries.size(); ++i) images[i] = std::move(entries[i].path);
    return matchedExplorer;
}

} // namespace ippview
