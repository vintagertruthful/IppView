#include "localization.h"
#include "file_associations.h"

#include "codec_loader.h"
#include "compatible_image.h"
#include "extended_image.h"
#include "windows_compat.h"
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <algorithm>
#include <filesystem>
#include <memory>
#include <string>
#include <tuple>

namespace ippview {
namespace {

constexpr wchar_t application[] = L"IppView";
constexpr wchar_t legacyName[] = L"IppView-" IPPVIEW_EDITION_NAME;
constexpr wchar_t progId[] = L"IppView-" IPPVIEW_EDITION_NAME L".Image";
constexpr wchar_t portableId[] = L"IppView-" IPPVIEW_EDITION_NAME L".Portable";
constexpr wchar_t portableName[] = L"IppView Portable";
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

bool hasValue(const wchar_t* path, const wchar_t* name, HKEY root) {
    DWORD size{};
    return RegGetValueW(root, path, name, RRF_RT_ANY, nullptr, nullptr, &size) == ERROR_SUCCESS;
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

bool installedHere(const std::filesystem::path& exe) {
    const auto directory = readString(installKey, L"InstallLocation", HKEY_LOCAL_MACHINE);
    return !directory.empty() && !exe.empty() &&
           _wcsicmp((std::filesystem::path(directory) / L"ippview.exe").c_str(), exe.c_str()) == 0;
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

// HKCU classes take precedence over machine classes. Give the portable copy
// its own command so it cannot redirect a choice made for the installed app.
std::wstring formatId(std::wstring_view extension, HKEY root) {
    return (root == HKEY_CURRENT_USER ? portableId : progId) + std::wstring(extension);
}

bool knownHandler(std::wstring_view id, std::wstring_view extension, HKEY root) {
    return id == progId || id == formatId(extension, root) ||
           (root == HKEY_CURRENT_USER && id == formatId(extension, HKEY_LOCAL_MACHINE));
}

std::wstring activeHandler(const std::wstring& ext) {
    wchar_t id[256]{};
    DWORD length = static_cast<DWORD>(std::size(id));
    return AssocQueryStringW(ASSOCF_NONE, ASSOCSTR_PROGID, ext.c_str(), nullptr, id, &length) == S_OK
        ? std::wstring(id) : std::wstring{};
}

bool isRegistered(std::wstring_view extension, HKEY root) {
    const auto id = readString(associations, std::wstring(extension).c_str(), root);
    return knownHandler(id, extension, root) && hasValue(openWithKey(extension).c_str(), id.c_str(), root);
}

enum class Opener { ThisViewer, Other, Unresolved };

Opener effectiveOpener(const wchar_t* extension, const std::filesystem::path& exe) {
    // A matching ProgID alone can point to an old or portable copy.
    wchar_t command[32768];
    DWORD size = static_cast<DWORD>(std::size(command));
    if (AssocQueryStringW(ASSOCF_NONE, ASSOCSTR_EXECUTABLE, extension, nullptr, command, &size) == S_OK) {
        if (_wcsicmp(command, exe.c_str()) == 0) return Opener::ThisViewer;
        if (_wcsicmp(PathFindFileNameW(command), L"OpenWith.exe") == 0) return Opener::Unresolved;
        return Opener::Other;
    }
    // Packaged apps can have a valid association without an executable path.
    size = static_cast<DWORD>(std::size(command));
    if (AssocQueryStringW(ASSOCF_NONE, ASSOCSTR_PROGID, extension, nullptr, command, &size) == S_OK &&
        *command && _wcsicmp(command, L"Unknown") != 0 && _wcsicmp(command, progId) != 0 &&
        _wcsicmp(command, formatId(extension, HKEY_LOCAL_MACHINE).c_str()) != 0 &&
        _wcsicmp(command, formatId(extension, HKEY_CURRENT_USER).c_str()) != 0) return Opener::Other;
    return Opener::Unresolved;
}

// The file icon belongs to the shell's image class. Only the app uses our logo.
std::wstring shellImageIcon() {
    wchar_t icon[2048]{};
    DWORD size = sizeof(icon);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"Software\\Classes\\SystemFileAssociations\\image\\DefaultIcon",
                     nullptr, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_SUBKEY_WOW6464KEY,
                     nullptr, icon, &size) == ERROR_SUCCESS && icon[0]) return icon;
    return L"shell32.dll,-16823";
}

// Only Explorer's type label folds aliases. Each extension keeps its own ProgID.
std::wstring formatLabel(std::wstring_view extension) {
    std::wstring label(extension.substr(1));
    for (auto& c : label) {
        if (c >= L'a' && c <= L'z') c = static_cast<wchar_t>(c - L'a' + L'A');
    }
    if (label == L"JPG" || label == L"JPE" || label == L"JFIF") return L"JPEG";
    if (label == L"TIF") return L"TIFF";
    return label;
}

std::wstring fileTypeName(std::wstring_view extension, bool chinese) {
    // The shared legacy ProgID cannot name one particular format.
    if (extension.empty()) return chinese ? L"图片" : L"Image";
    const auto label = formatLabel(extension);
    if (label == L"ICO") return label + (chinese ? L" 图标" : L" Icon");
    if (label == L"CUR" || label == L"ANI") return label + (chinese ? L" 光标" : L" Cursor");
    return label + (chinese ? L" 图片" : L" Image");
}

LSTATUS registerType(const std::filesystem::path& exe, HKEY root, const std::wstring& id,
                     std::wstring_view extension = {}) {
    const auto key = classes + id;
    const auto icon = L"\"" + exe.wstring() + L"\",0";
    const auto label = fileTypeName(extension, PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_CHINESE);
    for (const auto& [path, name, value] : {
        std::tuple<std::wstring, const wchar_t*, std::wstring>{key, nullptr, label},
        {key, L"FriendlyTypeName", label},
        {key + L"\\DefaultIcon", nullptr, shellImageIcon()},
        {key + L"\\Application", L"ApplicationIcon", icon},
        {key + L"\\Application", L"ApplicationName", root == HKEY_CURRENT_USER ? portableName : application},
        {key + L"\\shell\\open\\command", nullptr, commandFor(exe)},
    }) {
        const auto status = writeValue(path.c_str(), name, value, root);
        if (status != ERROR_SUCCESS) return status;
    }
    return ERROR_SUCCESS;
}

LSTATUS registerApplication(const std::filesystem::path& exe, HKEY root = HKEY_CURRENT_USER) {
    auto status = registerType(exe, root, root == HKEY_CURRENT_USER ? portableId : progId);
    if (status != ERROR_SUCCESS) return status;
    status = writeValue(capabilities, L"ApplicationName", root == HKEY_CURRENT_USER ? portableName : application, root);
    if (status != ERROR_SUCCESS) return status;
    status = writeValue(capabilities, L"ApplicationDescription", tr(L"使用 IppView 查看图片。"), root);
    if (status != ERROR_SUCCESS) return status;
    return writeValue(capabilities, L"ApplicationIcon", L"\"" + exe.wstring() + L"\",0", root);
}

std::wstring commandKey(const std::wstring& name) {
    return classes + name + L"\\shell\\open\\command";
}

LSTATUS removeOtherHandlers(const std::wstring& ext, HKEY root, const std::wstring& keep,
                            const std::filesystem::path& exe, bool uninstall) {
    const auto path = openWithKey(ext);
    const auto typed = formatId(ext, HKEY_LOCAL_MACHINE);
    const auto portable = formatId(ext, HKEY_CURRENT_USER);
    for (const auto* name : {progId, typed.c_str(), portable.c_str()}) {
        if (keep == name || (root != HKEY_CURRENT_USER && portable == name)) continue;
        if (hasValue(path.c_str(), name, root)) {
            const auto status = removeValue(path.c_str(), name, root);
            if (status != ERROR_SUCCESS) return status;
        }
        if (!uninstall || name == progId) continue;
        const auto command = readString(commandKey(name).c_str(), nullptr, root);
        if (_wcsicmp(command.c_str(), commandFor(exe).c_str()) != 0) continue;
        const auto status = RegDeleteTreeW(root, (classes + std::wstring(name)).c_str());
        if (status != ERROR_SUCCESS) return status;
    }
    return ERROR_SUCCESS;
}

LSTATUS setExtension(std::wstring_view extension, const std::filesystem::path& exe, HKEY root,
                     bool enabled, bool uninstall) {
    const std::wstring ext(extension);
    const auto path = openWithKey(extension);
    const auto typeKey = classes + ext;
    const auto previous = readString(associations, ext.c_str(), root);
    const auto mapped = readString(typeKey.c_str(), nullptr, root);
    const bool ownType = knownHandler(mapped, extension, root);
    if (!enabled) {
        const auto status = removeOtherHandlers(ext, root, {}, exe, uninstall);
        if (status != ERROR_SUCCESS) return status;
        if (knownHandler(previous, extension, root)) {
            const auto removed = removeValue(associations, ext.c_str(), root);
            if (removed != ERROR_SUCCESS) return removed;
        }
        return ownType ? removeValue(typeKey.c_str(), nullptr, root) : ERROR_SUCCESS;
    }

    auto handler = formatId(extension, root);
    if (previous != handler) {
        // An HKLM default must never be interpreted as a portable registration.
        const auto current = activeHandler(ext);
        if (knownHandler(current, extension, root) && hasValue(commandKey(current).c_str(), nullptr, root))
            handler = current;
    }
    const auto registered = registerType(exe, root, handler, handler == progId ? std::wstring_view{} : extension);
    if (registered != ERROR_SUCCESS) return registered;
    const bool alreadyListed = hasValue(path.c_str(), handler.c_str(), root);
    auto status = writeValue(path.c_str(), handler.c_str(), {}, root);
    if (status != ERROR_SUCCESS) return status;
    status = writeValue(associations, ext.c_str(), handler, root);
    if (status != ERROR_SUCCESS) {
        if (!alreadyListed) removeValue(path.c_str(), handler.c_str(), root);
        return status;
    }
    // Keep existing system / third-party class mappings and unrelated candidates.
    if ((ownType && mapped != handler) || (!hasValue(typeKey.c_str(), nullptr, root) &&
        (root != HKEY_CURRENT_USER || !hasValue(typeKey.c_str(), nullptr, HKEY_LOCAL_MACHINE)))) {
        status = writeValue(typeKey.c_str(), nullptr, handler, root);
        if (status != ERROR_SUCCESS) return status;
    }
    return removeOtherHandlers(ext, root, handler, exe, false);
}

// Keep the edition-specific ProgID stable for existing Windows choices.
bool ownsRegistration(HKEY root, const wchar_t* name) {
    return readString(registeredApps, name, root) == capabilities;
}

LSTATUS updateRegistrationName(HKEY root, bool enabled) {
    const auto* name = root == HKEY_CURRENT_USER ? portableName : application;
    if (enabled) {
        const auto existing = readString(registeredApps, name, root);
        if (!existing.empty() && existing != capabilities) return ERROR_ALREADY_EXISTS;
        const auto status = writeValue(registeredApps, name, capabilities, root);
        if (status != ERROR_SUCCESS) return status;
    }
    for (const auto* candidate : {application, portableName, legacyName}) {
        if (root != HKEY_CURRENT_USER && candidate == portableName) continue;
        if (enabled && candidate == name) continue;
        if (!ownsRegistration(root, candidate)) continue;
        const auto status = removeValue(registeredApps, candidate, root);
        if (status != ERROR_SUCCESS) return status;
    }
    return ERROR_SUCCESS;
}

LSTATUS updateMachineRegistration(std::span<const std::wstring_view> selected, bool unregister) {
    const auto exe = executablePath();
    if (exe.empty()) return ERROR_FILE_NOT_FOUND;
    const auto root = HKEY_LOCAL_MACHINE;
    const auto prior = readString(registeredApps, application, root);
    if (!prior.empty() && prior != capabilities && !unregister) return ERROR_ALREADY_EXISTS;
    if (unregister && _wcsicmp(readString(openCommand, nullptr, root).c_str(), commandFor(exe).c_str()) != 0)
        return ERROR_SUCCESS;
    if (!unregister) {
        const auto status = registerApplication(exe, root);
        if (status != ERROR_SUCCESS) return status;
    }
    LSTATUS error = ERROR_SUCCESS;
    bool any{};
    for (const auto ext : supportedImageExtensions()) {
        const bool enabled = !unregister && std::ranges::find(selected, ext) != selected.end();
        const auto status = setExtension(ext, exe, root, enabled, unregister);
        if (error == ERROR_SUCCESS && status != ERROR_SUCCESS) error = status;
        any |= isRegistered(ext, root);
    }
    const auto registered = updateRegistrationName(root, any);
    if (error == ERROR_SUCCESS) error = registered;
    if (unregister && error == ERROR_SUCCESS) {
        for (const auto* path : {capabilities, L"Software\\Classes\\IppView-" IPPVIEW_EDITION_NAME L".Image"}) {
            const auto removed = RegDeleteTreeW(root, path);
            if (removed != ERROR_SUCCESS && removed != ERROR_FILE_NOT_FOUND && removed != ERROR_PATH_NOT_FOUND)
                return removed;
        }
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return error;
}

} // namespace

std::vector<FileAssociation> readFileAssociations() {
    const auto exe = executablePath();
    const CodecAvailability codecs;
    const auto root = installedHere(exe) ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER;
    std::vector<FileAssociation> result;
    for (const auto ext : supportedImageExtensions()) {
        const std::wstring name(ext);
        const auto group = groupFor(ext);
        const auto opener = effectiveOpener(name.c_str(), exe);
        result.push_back({ext, group, codecs.supports(ext, group), isRegistered(ext, root),
                          opener == Opener::ThisViewer, opener == Opener::Unresolved});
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
    const auto portableKey = std::wstring(classes) + portableId;
    if (unregister) {
        const auto portableCommand = readString(commandKey(portableId).c_str(), nullptr);
        const auto owner = portableCommand.empty() ? readString(openCommand, nullptr) : portableCommand;
        if (_wcsicmp(owner.c_str(), commandFor(exe).c_str()) != 0) return ERROR_SUCCESS;
    }
    if (!selected.empty()) {
        const auto prior = readString(registeredApps, portableName);
        if (!prior.empty() && prior != capabilities) return ERROR_ALREADY_EXISTS;
        const auto status = registerApplication(exe);
        if (status != ERROR_SUCCESS) return status;
    }
    LSTATUS error = ERROR_SUCCESS;
    const CodecAvailability codecs;
    bool any{};
    for (const auto ext : supportedImageExtensions()) {
        const bool requested = std::ranges::find(selected, ext) != selected.end();
        const bool enabled = requested && codecs.supports(ext, groupFor(ext));
        const auto status = setExtension(ext, exe, HKEY_CURRENT_USER, enabled, unregister);
        if (error == ERROR_SUCCESS && status != ERROR_SUCCESS) error = status;
        if (error == ERROR_SUCCESS && requested && !enabled) error = ERROR_MOD_NOT_FOUND;
        any |= status == ERROR_SUCCESS ? enabled : isRegistered(ext, HKEY_CURRENT_USER);
    }
    auto status = updateRegistrationName(HKEY_CURRENT_USER, any);
    if (unregister && error == ERROR_SUCCESS && status == ERROR_SUCCESS) {
        const auto oldKey = std::wstring(classes) + progId;
        for (const auto* path : {capabilities, portableKey.c_str(), oldKey.c_str()}) {
            if (oldKey == path && _wcsicmp(readString(openCommand, nullptr).c_str(), commandFor(exe).c_str()) != 0)
                continue;
            const auto removed = RegDeleteTreeW(HKEY_CURRENT_USER, path);
            if (removed != ERROR_SUCCESS && removed != ERROR_FILE_NOT_FOUND && removed != ERROR_PATH_NOT_FOUND)
                status = removed;
        }
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return error != ERROR_SUCCESS ? error : status;
}

LSTATUS applyInstalledFormats(std::wstring_view selection) {
    const auto extensions = supportedImageExtensions();
    if (selection.size() != extensions.size() || selection.find_first_not_of(L"01") != selection.npos)
        return ERROR_INVALID_PARAMETER;
    if (!installedHere(executablePath())) return ERROR_ACCESS_DENIED;
    std::vector<std::wstring_view> selected;
    for (size_t i = 0; i < extensions.size(); ++i)
        if (selection[i] == L'1') selected.push_back(extensions[i]);
    return updateMachineRegistration(selected, false);
}

LSTATUS applyFileAssociations(std::span<const std::wstring_view> selected, HWND owner) {
    const auto exe = executablePath();
    if (!installedHere(exe)) return updateAssociations(selected, false);
    // The installed edition edits the same machine registration as Setup.
    // The helper accepts only a selection over the built-in extension list.
    std::wstring arguments(installedFormatsOption);
    for (const auto ext : supportedImageExtensions())
        arguments += std::ranges::find(selected, ext) != selected.end() ? L'1' : L'0';
    SHELLEXECUTEINFOW info{sizeof(info)};
    info.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    info.hwnd = owner;
    info.lpVerb = L"runas";
    info.lpFile = exe.c_str();
    info.lpParameters = arguments.c_str();
    info.nShow = SW_HIDE;
    if (!ShellExecuteExW(&info)) return static_cast<LSTATUS>(GetLastError());
    if (!info.hProcess) return ERROR_INVALID_HANDLE;
    const std::unique_ptr<void, decltype(&CloseHandle)> child(info.hProcess, CloseHandle);
    DWORD code{};
    if (WaitForSingleObject(child.get(), 15000) != WAIT_OBJECT_0) return ERROR_TIMEOUT;
    if (!GetExitCodeProcess(child.get(), &code)) return static_cast<LSTATUS>(GetLastError());
    return static_cast<LSTATUS>(code);
}

LSTATUS registerImageViewer(AssociationScope scope) {
    std::vector<std::wstring_view> supported;
    const CodecAvailability codecs;
    for (const auto extension : supportedImageExtensions())
        if (codecs.supports(extension, groupFor(extension))) supported.push_back(extension);
    return scope == AssociationScope::Machine ? updateMachineRegistration(supported, false) : updateAssociations(supported, false);
}

LSTATUS unregisterImageViewer(AssociationScope scope) {
    return scope == AssociationScope::Machine ? updateMachineRegistration({}, true) : updateAssociations({}, true);
}

bool hasDefaultAppsRegistration() {
    for (auto root : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE})
        if (ownsRegistration(root, portableName) || ownsRegistration(root, application) ||
            ownsRegistration(root, legacyName)) return true;
    return false;
}

bool openDefaultApps(HWND owner, bool registered) {
    const auto open = [owner](const wchar_t* uri) {
        return reinterpret_cast<INT_PTR>(ShellExecuteW(owner, L"open", uri, nullptr, nullptr, SW_SHOWNORMAL)) > 32;
    };
    if (registered && !windows10BaselineForced()) {
        for (auto root : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
            const auto prefix = root == HKEY_CURRENT_USER ? L"ms-settings:defaultapps?registeredAppUser=" :
                                                           L"ms-settings:defaultapps?registeredAppMachine=";
            for (const auto* name : {portableName, application, legacyName})
                if (ownsRegistration(root, name) && open((std::wstring(prefix) + name).c_str())) return true;
        }
    }
    return open(L"ms-settings:defaultapps");
}

} // namespace ippview
