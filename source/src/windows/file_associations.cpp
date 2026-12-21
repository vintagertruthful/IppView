#include "localization.h"
#include "file_associations.h"

#include "codec_loader.h"
#include "compatible_image.h"
#include "extended_image.h"
#include "windows_compat.h"
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wrl/client.h>
#include <algorithm>
#include <filesystem>
#include <memory>
#include <string>
#include <tuple>

namespace ippview {
namespace {

constexpr wchar_t application[] = L"IppView-" IPPVIEW_EDITION_NAME;
constexpr wchar_t progId[] = L"IppView-" IPPVIEW_EDITION_NAME L".Image";
constexpr wchar_t classes[] = L"Software\\Classes\\";
constexpr wchar_t capabilities[] = L"Software\\IppView-" IPPVIEW_EDITION_NAME L"\\Capabilities";
constexpr wchar_t associations[] = L"Software\\IppView-" IPPVIEW_EDITION_NAME L"\\Capabilities\\FileAssociations";
constexpr wchar_t registeredApps[] = L"Software\\RegisteredApplications";
constexpr wchar_t installKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\IppView-" IPPVIEW_EDITION_NAME;
constexpr wchar_t openCommand[] = L"Software\\Classes\\IppView-" IPPVIEW_EDITION_NAME L".Image\\shell\\open\\command";

struct CloseKey {
    void operator()(HKEY key) const { RegCloseKey(key); }
};
using Key = std::unique_ptr<std::remove_pointer_t<HKEY>, CloseKey>;

std::filesystem::path executablePath() {
    std::wstring name(32768, L'\0');
    const DWORD size = GetModuleFileNameW(nullptr, name.data(), static_cast<DWORD>(name.size()));
    if (!size || size >= name.size()) return {};
    name.resize(size);
    return name;
}

std::wstring openWithKey(std::wstring_view extension) {
    return classes + std::wstring(extension) + L"\\OpenWithProgids";
}

bool hasValue(const wchar_t* path, const wchar_t* name) {
    DWORD size{};
    return RegGetValueW(HKEY_CURRENT_USER, path, name, RRF_RT_ANY, nullptr, nullptr, &size) == ERROR_SUCCESS;
}

std::wstring readString(const wchar_t* path, const wchar_t* name, HKEY root = HKEY_CURRENT_USER) {
    const DWORD flags = RRF_RT_REG_SZ | (root == HKEY_LOCAL_MACHINE ? RRF_SUBKEY_WOW6464KEY : 0);
    DWORD size{};
    if (RegGetValueW(root, path, name, flags, nullptr, nullptr, &size) != ERROR_SUCCESS ||
        size < sizeof(wchar_t)) return {};
    std::wstring value(size / sizeof(wchar_t), L'\0');
    if (RegGetValueW(root, path, name, flags, nullptr, value.data(), &size) != ERROR_SUCCESS)
        return {};
    value.resize(wcslen(value.c_str()));
    return value;
}

std::wstring commandFor(const std::filesystem::path& executable) {
    return L"\"" + executable.wstring() + L"\" \"%1\"";
}

bool isManagedByOtherInstall(const std::filesystem::path& executable) {
    for (const auto root : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
        const auto directory = readString(installKey, L"InstallLocation", root);
        if (directory.empty()) continue;
        const auto installed = std::filesystem::path(directory) / L"ippview.exe";
        std::error_code error;
        if (std::filesystem::is_regular_file(installed, error))
            return !std::filesystem::equivalent(installed, executable, error);
    }
    return false;
}

REGSAM viewFor(HKEY root) {
    return root == HKEY_LOCAL_MACHINE ? KEY_WOW64_64KEY : 0;
}

LSTATUS writeValue(const wchar_t* path, const wchar_t* name, const std::wstring& value, HKEY root = HKEY_CURRENT_USER) {
    HKEY raw{};
    const auto status = RegCreateKeyExW(root, path, 0, nullptr, 0, KEY_SET_VALUE | viewFor(root), nullptr, &raw, nullptr);
    if (status != ERROR_SUCCESS) return status;
    const Key key(raw);
    const DWORD type = value.empty() ? REG_NONE : REG_SZ;
    const auto bytes = value.empty() ? 0 : static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t));
    return RegSetValueExW(key.get(), name, 0, type, reinterpret_cast<const BYTE*>(value.c_str()), bytes);
}

LSTATUS removeValue(const wchar_t* path, const wchar_t* name, HKEY root = HKEY_CURRENT_USER) {
    HKEY raw{};
    auto status = RegOpenKeyExW(root, path, 0, KEY_SET_VALUE | viewFor(root), &raw);
    if (status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND) return ERROR_SUCCESS;
    if (status != ERROR_SUCCESS) return status;
    const Key key(raw);
    status = RegDeleteValueW(key.get(), name);
    return status == ERROR_FILE_NOT_FOUND ? ERROR_SUCCESS : status;
}

bool isHeif(std::wstring_view extension) {
    return extension == L".heic" || extension == L".heif" || extension == L".hif" ||
           extension == L".heics" || extension == L".heifs";
}

FormatGroup groupFor(std::wstring_view extension) {
    if (std::ranges::find(rawImageExtensions, extension) != std::end(rawImageExtensions)) return FormatGroup::Raw;
    if (isHeif(extension) || extension == L".avif" || extension == L".avifs" ||
        extension == L".webp" || extension == L".jxl") return FormatGroup::Modern;
    const auto compatible = compatibleImageExtensions();
    if (extension == L".emf" || extension == L".wmf" || extension == L".tga" ||
        extension == L".dds" || std::ranges::find(compatible, extension) != compatible.end()) return FormatGroup::Other;
    return FormatGroup::Standard;
}

struct CodecAvailability {
    bool extended = extendedCodecFilesPresent();

    bool supports(std::wstring_view extension, FormatGroup group) const {
        if (isHeif(extension) || extension == L".avif" || extension == L".avifs") return true;
#ifdef IPPVIEW_SIDECAR_OPENJPEG
        if (isJpeg2000Extension(extension)) return extended;
#endif
        return (group != FormatGroup::Raw && extension != L".jxl") || extended;
    }
};

bool isRegistered(std::wstring_view extension) {
    return hasValue(openWithKey(extension).c_str(), progId) &&
           hasValue(associations, std::wstring(extension).c_str());
}

bool isDefault(IApplicationAssociationRegistration* query, const wchar_t* extension, const std::wstring& applicationId) {
    wchar_t* result{};
    if (!query || FAILED(query->QueryCurrentDefault(extension, AT_FILEEXTENSION, AL_EFFECTIVE, &result)) ||
        !result) return false;
    const bool matches = _wcsicmp(result, progId) == 0 || _wcsicmp(result, applicationId.c_str()) == 0;
    CoTaskMemFree(result);
    return matches;
}

LSTATUS setExtension(std::wstring_view extension, bool enabled) {
    const auto path = openWithKey(extension);
    const std::wstring ext(extension);
    const bool wasOpenWith = hasValue(path.c_str(), progId);
    if (!enabled && !wasOpenWith && !hasValue(associations, ext.c_str())) return ERROR_SUCCESS;
    const auto status = enabled ? writeValue(path.c_str(), progId, {}) : removeValue(path.c_str(), progId);
    if (status != ERROR_SUCCESS) return status;
    const auto capStatus = enabled ? writeValue(associations, ext.c_str(), progId) : removeValue(associations, ext.c_str());
    if (capStatus != ERROR_SUCCESS && enabled != wasOpenWith) {
        if (wasOpenWith) writeValue(path.c_str(), progId, {});
        else removeValue(path.c_str(), progId);
    }
    return capStatus;
}

LSTATUS registerApplication(const std::filesystem::path& exe, HKEY root = HKEY_CURRENT_USER) {
    const std::wstring typeKey = std::wstring(classes) + progId;
    const auto quoted = L"\"" + exe.wstring() + L"\"";
    for (const auto& [path, name, value] : {
        std::tuple<std::wstring, const wchar_t*, std::wstring>{typeKey, nullptr, tr(L"IppView 图片")},
        {typeKey + L"\\DefaultIcon", nullptr, quoted + L",0"},
        {openCommand, nullptr, commandFor(exe)},
        {capabilities, L"ApplicationName", application},
        {capabilities, L"ApplicationDescription", tr(L"使用 IppView 查看图片。")},
        {capabilities, L"ApplicationIcon", quoted + L",0"},
    }) {
        const auto status = writeValue(path.c_str(), name, value, root);
        if (status != ERROR_SUCCESS) return status;
    }
    return ERROR_SUCCESS;
}

LSTATUS updateMachineRegistration(std::span<const std::wstring_view> selected, bool unregister) {
    const auto exe = executablePath();
    if (exe.empty()) return ERROR_FILE_NOT_FOUND;
    if (unregister) {
        if (_wcsicmp(readString(openCommand, nullptr, HKEY_LOCAL_MACHINE).c_str(), commandFor(exe).c_str()) != 0)
            return ERROR_SUCCESS;
        const auto status = removeValue(registeredApps, application, HKEY_LOCAL_MACHINE);
        if (status != ERROR_SUCCESS) return status;
        HKEY raw{};
        const auto opened = RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"Software", 0, KEY_READ | KEY_WRITE | DELETE |
                                           viewFor(HKEY_LOCAL_MACHINE), &raw);
        if (opened != ERROR_SUCCESS) return opened;
        const Key software(raw);
        for (const auto* path : {L"IppView-" IPPVIEW_EDITION_NAME L"\\Capabilities", L"Classes\\IppView-" IPPVIEW_EDITION_NAME L".Image"}) {
            const auto removed = RegDeleteTreeW(software.get(), path);
            if (removed != ERROR_SUCCESS && removed != ERROR_FILE_NOT_FOUND && removed != ERROR_PATH_NOT_FOUND)
                return removed;
        }
    } else {
        const auto status = registerApplication(exe, HKEY_LOCAL_MACHINE);
        if (status != ERROR_SUCCESS) return status;
        // The machine entry advertises formats in Windows Settings. Open With selections remain per-user.
        for (const auto ext : supportedImageExtensions()) {
            const std::wstring name(ext);
            const auto written = std::ranges::find(selected, ext) != selected.end() ?
                writeValue(associations, name.c_str(), progId, HKEY_LOCAL_MACHINE) :
                removeValue(associations, name.c_str(), HKEY_LOCAL_MACHINE);
            if (written != ERROR_SUCCESS) return written;
        }
        const auto registered = writeValue(registeredApps, application, capabilities, HKEY_LOCAL_MACHINE);
        if (registered != ERROR_SUCCESS) return registered;
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return ERROR_SUCCESS;
}

} // namespace

std::vector<FileAssociation> readFileAssociations() {
    const auto exe = executablePath();
    const CodecAvailability codecs;
    const auto applicationId = L"Applications\\" + exe.filename().wstring();
    Microsoft::WRL::ComPtr<IApplicationAssociationRegistration> query;
    CoCreateInstance(CLSID_ApplicationAssociationRegistration, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&query));
    std::vector<FileAssociation> result;
    for (const auto ext : supportedImageExtensions()) {
        const std::wstring name(ext);
        const auto group = groupFor(ext);
        result.push_back({ext, group, codecs.supports(ext, group),
                          isRegistered(ext), isDefault(query.Get(), name.c_str(), applicationId)});
    }
    return result;
}

static LSTATUS updateAssociations(std::span<const std::wstring_view> selected, bool unregister) {
    const std::unique_ptr<void, decltype(&CloseHandle)> mutex(
        CreateMutexW(nullptr, FALSE, L"Local\\IppView.FileAssociations"), CloseHandle);
    if (!mutex) return static_cast<LSTATUS>(GetLastError());
    const DWORD wait = WaitForSingleObject(mutex.get(), 250);
    if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED) return ERROR_BUSY;
    struct Unlock {
        HANDLE handle;
        ~Unlock() { ReleaseMutex(handle); }
    } unlock{mutex.get()};

    const auto exe = executablePath();
    if (exe.empty()) return ERROR_FILE_NOT_FOUND;
    if (unregister && _wcsicmp(readString(openCommand, nullptr).c_str(), commandFor(exe).c_str()) != 0)
        return ERROR_SUCCESS;
    if (!unregister && isManagedByOtherInstall(exe)) return ERROR_ACCESS_DENIED;
    if (!selected.empty()) {
        const auto status = registerApplication(exe);
        if (status != ERROR_SUCCESS) return status;
    }
    LSTATUS error = ERROR_SUCCESS;
    const CodecAvailability codecs;
    bool any{};
    for (const auto ext : supportedImageExtensions()) {
        const bool requested = std::ranges::find(selected, ext) != selected.end();
        const bool enabled = requested && codecs.supports(ext, groupFor(ext));
        const auto status = setExtension(ext, enabled);
        if (error == ERROR_SUCCESS && status != ERROR_SUCCESS) error = status;
        if (error == ERROR_SUCCESS && requested && !enabled) error = ERROR_MOD_NOT_FOUND;
        any |= status == ERROR_SUCCESS ? enabled : isRegistered(ext);
    }
    auto status = any ? writeValue(registeredApps, application, capabilities) : removeValue(registeredApps, application);
    if (unregister && error == ERROR_SUCCESS && status == ERROR_SUCCESS) {
        for (const auto* path : {capabilities, L"Software\\Classes\\IppView-" IPPVIEW_EDITION_NAME L".Image"}) {
            const auto removed = RegDeleteTreeW(HKEY_CURRENT_USER, path);
            if (removed != ERROR_SUCCESS && removed != ERROR_FILE_NOT_FOUND && removed != ERROR_PATH_NOT_FOUND)
                status = removed;
        }
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return error != ERROR_SUCCESS ? error : status;
}

LSTATUS applyFileAssociations(std::span<const std::wstring_view> selected) {
    return updateAssociations(selected, false);
}

LSTATUS registerImageViewer(AssociationScope scope) {
    std::vector<std::wstring_view> supported;
    const CodecAvailability codecs;
    for (const auto extension : supportedImageExtensions())
        if (codecs.supports(extension, groupFor(extension))) supported.push_back(extension);
    return scope == AssociationScope::Machine ? updateMachineRegistration(supported, false) : applyFileAssociations(supported);
}

LSTATUS unregisterImageViewer(AssociationScope scope) {
    return scope == AssociationScope::Machine ? updateMachineRegistration({}, true) : updateAssociations({}, true);
}

bool hasDefaultAppsRegistration() {
    return readString(registeredApps, application) == capabilities ||
           readString(registeredApps, application, HKEY_LOCAL_MACHINE) == capabilities;
}

bool openDefaultApps(HWND owner, bool registered) {
    const auto open = [owner](const wchar_t* uri) {
        return reinterpret_cast<INT_PTR>(ShellExecuteW(owner, L"open", uri, nullptr, nullptr, SW_SHOWNORMAL)) > 32;
    };
    if (registered && !windows10BaselineForced()) {
        if (readString(registeredApps, application) == capabilities && open(L"ms-settings:defaultapps?registeredAppUser=IppView-" IPPVIEW_EDITION_NAME))
            return true;
        if (readString(registeredApps, application, HKEY_LOCAL_MACHINE) == capabilities &&
            open(L"ms-settings:defaultapps?registeredAppMachine=IppView-" IPPVIEW_EDITION_NAME)) return true;
    }
    return open(L"ms-settings:defaultapps");
}

} // namespace ippview
