#include "preferences.h"
#include "ocr_languages.h"

#include <windows.h>
#include <algorithm>
#include <windows.data.json.h>
#include <roapi.h>
#include <shlobj.h>
#include <wrl/client.h>
#include <wrl/wrappers/corewrappers.h>
#include <array>
#include <cmath>
#include <fstream>
#include <string>
#include <string_view>

namespace ippview {

WindowCorners editionDefaultCorners() {
#ifdef IPPVIEW_WIN10_EDITION
    return WindowCorners::Square;
#else
    return WindowCorners::Rounded;
#endif
}

namespace {

using namespace ABI::Windows::Data::Json;
using Microsoft::WRL::ComPtr;
using Microsoft::WRL::Wrappers::HString;
using Microsoft::WRL::Wrappers::HStringReference;
namespace fs = std::filesystem;

struct Apartment {
    HRESULT result = RoInitialize(RO_INIT_SINGLETHREADED);
    ~Apartment() { if (SUCCEEDED(result)) RoUninitialize(); }
};

struct WriteLock {
    HANDLE mutex = CreateMutexW(nullptr, FALSE, L"Local\\IppView.Preferences.Write");
    bool held{};

    WriteLock() {
        if (!mutex) return;
        const DWORD result = WaitForSingleObject(mutex, 250);
        held = result == WAIT_OBJECT_0 || result == WAIT_ABANDONED;
    }
    ~WriteLock() {
        if (held) ReleaseMutex(mutex);
        if (mutex) CloseHandle(mutex);
    }
};

struct BooleanField {
    const wchar_t* section;
    const wchar_t* key;
    bool Preferences::*member;
};

struct DragSpeedField {
    const wchar_t* key;
    unsigned Preferences::*member;
};
constexpr std::array dragSpeedFields{
    DragSpeedField{L"dragPercent", &Preferences::dragPercent},
    DragSpeedField{L"readingDragPercent", &Preferences::readingDragPercent}
};
static_assert(std::ranges::is_sorted(dragSpeedSteps));

constexpr std::array folderSortKeys{L"explorer", L"name", L"modified", L"created", L"size", L"type"};
constexpr std::array readingWidthKeys{L"comfortable", L"wide", L"fit", L"actual", L"percent", L"pixels", L"windowPercent"};
static_assert(readingWidthKeys.size() == static_cast<size_t>(ReadingWidth::WindowPercent) + 1);
constexpr std::array fields{
    BooleanField{L"vision", L"autoQr", &Preferences::qrAutoScan},
    BooleanField{L"vision", L"toolbar", &Preferences::visionToolbar},
    BooleanField{L"vision", L"livePhotoPlayback", &Preferences::livePhotoPlayback},
    BooleanField{L"diagnostics", L"menu", &Preferences::menuDiagnostics},
    BooleanField{L"performance", L"softwareRendering", &Preferences::softwareRendering},
    BooleanField{L"appearance", L"showImageInfo", &Preferences::showImageInfo},
    BooleanField{L"appearance", L"showZoomPercentage", &Preferences::showZoom},
    BooleanField{L"appearance", L"showZoomSlider", &Preferences::showZoomSlider},
    BooleanField{L"appearance", L"showBorderlessBottomBar", &Preferences::showBorderlessBottomBar},
    BooleanField{L"appearance", L"zoomWithWindow", &Preferences::zoomWithWindow},
    BooleanField{L"appearance", L"showThumbnails", &Preferences::showThumbnails},
    BooleanField{L"appearance", L"pinThumbnails", &Preferences::pinThumbnails},
    BooleanField{L"appearance", L"animationBarOverThumbnails", &Preferences::animationBarOverThumbnails},
    BooleanField{L"appearance", L"checkerBackground", &Preferences::checker},
    BooleanField{L"appearance", L"canvasChecker", &Preferences::canvasChecker},
    BooleanField{L"appearance", L"imageShadow", &Preferences::imageShadow},
    BooleanField{L"navigation", L"loopNavigation", &Preferences::loop},
    BooleanField{L"navigation", L"sequentialBrowse", &Preferences::sequentialBrowse},
    BooleanField{L"viewer", L"pixelMode", &Preferences::pixels},
    BooleanField{L"viewer", L"freePan", &Preferences::freePan},
    BooleanField{L"updates", L"autoUpdateCheck", &Preferences::autoUpdateCheck},
    BooleanField{L"viewer", L"defaultWebtoon", &Preferences::defaultWebtoon},
    BooleanField{L"viewer", L"customReadingWheel", &Preferences::customReadingWheel},
    BooleanField{L"viewer", L"readingScrollbar", &Preferences::readingScrollbar},
    BooleanField{L"viewer", L"readingReminder", &Preferences::readingReminder},
    BooleanField{L"viewer", L"rememberReading", &Preferences::rememberReading},
    BooleanField{L"viewer", L"autoRotateExif", &Preferences::autoExif},
    BooleanField{L"viewer", L"autoSaveRotate", &Preferences::autoSaveRotate},
    BooleanField{L"color", L"embeddedIcc", &Preferences::embeddedIcc},
    BooleanField{L"color", L"displayIcc", &Preferences::displayIcc},
    BooleanField{L"color", L"showHdrButton", &Preferences::showHdrButton},
    BooleanField{L"color", L"srgbFallback", &Preferences::srgbFallback},
    BooleanField{L"viewer", L"rawFullDecode", &Preferences::rawFull},
    BooleanField{L"window", L"alwaysOnTop", &Preferences::pinned},
    BooleanField{L"contextMenu", L"copy", &Preferences::menuCopy},
    BooleanField{L"contextMenu", L"files", &Preferences::menuFiles},
    BooleanField{L"contextMenu", L"output", &Preferences::menuOutput},
    BooleanField{L"contextMenu", L"transforms", &Preferences::menuTransforms},
    BooleanField{L"contextMenu", L"open", &Preferences::menuOpen},
    BooleanField{L"contextMenu", L"webtoonReading", &Preferences::menuWebtoonReading},
    BooleanField{L"contextMenu", L"paste", &Preferences::menuPaste},
    BooleanField{L"contextMenu", L"imageInfo", &Preferences::menuImageInfo},
    BooleanField{L"contextMenu", L"compare", &Preferences::menuCompare},
    BooleanField{L"contextMenu", L"pick", &Preferences::menuPick},
    BooleanField{L"contextMenu", L"vision", &Preferences::menuVision},
    BooleanField{L"contextMenu", L"edit", &Preferences::menuEdit},
    BooleanField{L"contextMenu", L"raw", &Preferences::menuRaw},
    BooleanField{L"contextMenu", L"archiveUnlock", &Preferences::menuArchiveUnlock},
    BooleanField{L"contextMenu", L"archiveEncoding", &Preferences::menuArchiveEncoding},
    BooleanField{L"contextMenu", L"readingProgress", &Preferences::menuReadingProgress},
    BooleanField{L"contextMenu", L"window", &Preferences::menuWindow},
    BooleanField{L"contextMenu", L"navigator", &Preferences::menuNavigator},
    BooleanField{L"contextMenu", L"thumbnails", &Preferences::menuThumbnails},
    BooleanField{L"contextMenu", L"more", &Preferences::menuMore},
    BooleanField{L"contextMenu", L"pageBack", &Preferences::menuPageBack},
    BooleanField{L"contextMenu", L"pageNext", &Preferences::menuPageNext},
    BooleanField{L"contextMenu", L"theme", &Preferences::menuTheme},
    BooleanField{L"contextMenu", L"exit", &Preferences::menuExit},
    BooleanField{L"compression", L"enabled", &Preferences::compressionEnabled},
    BooleanField{L"fileActions", L"confirmDelete", &Preferences::confirmDelete},
    BooleanField{L"fileActions", L"permanentDelete", &Preferences::permanentDelete},
    BooleanField{L"fileActions", L"wallpaperFit", &Preferences::wallpaperFit},
};

ComPtr<IJsonObject> parse(const fs::path& path) {
    std::error_code error;
    const auto size = fs::file_size(path, error);
    if (error || !size || size > 1024 * 1024) return {};
    std::string bytes(static_cast<size_t>(size), '\0');
    std::ifstream file(path, std::ios::binary);
    if (!file.read(bytes.data(), static_cast<std::streamsize>(size))) return {};
    if (bytes.starts_with("\xef\xbb\xbf")) bytes.erase(0, 3);
    const int wideSize = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(),
                                            static_cast<int>(bytes.size()), nullptr, 0);
    if (!wideSize) return {};
    std::wstring wide(wideSize, L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), static_cast<int>(bytes.size()),
                        wide.data(), wideSize);
    HString source;
    if (FAILED(source.Set(wide.data(), static_cast<UINT32>(wideSize)))) return {};
    ComPtr<IJsonObjectStatics> statics;
    ComPtr<IJsonObject> root;
    if (FAILED(RoGetActivationFactory(HStringReference(RuntimeClass_Windows_Data_Json_JsonObject).Get(),
            IID_PPV_ARGS(&statics))) || FAILED(statics->Parse(source.Get(), &root))) return {};
    return root;
}

ComPtr<IJsonObject> section(IJsonObject* root, const wchar_t* key) {
    ComPtr<IJsonObject> result;
    root->GetNamedObject(HStringReference(key, static_cast<UINT32>(wcslen(key))).Get(), &result);
    return result;
}

std::wstring stringValue(IJsonObject* root, const wchar_t* group, const wchar_t* key) {
    auto object = section(root, group);
    HString value;
    if (!object || FAILED(object->GetNamedString(HStringReference(key, static_cast<UINT32>(wcslen(key))).Get(),
                                                  value.GetAddressOf()))) return {};
    return value.GetRawBuffer(nullptr);
}

std::optional<unsigned> unsignedValue(IJsonObject* object, const wchar_t* key, unsigned maximum) {
    double number{};
    if (!object || FAILED(object->GetNamedNumber(HStringReference(key, static_cast<UINT32>(wcslen(key))).Get(), &number)) ||
        !std::isfinite(number) || number < 0 || number > maximum || number != std::floor(number)) return {};
    return static_cast<unsigned>(number);
}

std::optional<ViewerPlacement> readViewerPlacement(IJsonObject* root) {
    const auto group = section(root, L"window");
    if (!group) return {};
    const auto read = [&](const wchar_t* key) -> std::optional<int> {
        double value{};
        if (FAILED(group->GetNamedNumber(HStringReference(key, static_cast<UINT32>(wcslen(key))).Get(), &value)) ||
            !std::isfinite(value) || value < -1000000 || value > 1000000 || value != std::floor(value)) return {};
        return static_cast<int>(value);
    };
    const auto x = read(L"x"), y = read(L"y"), width = read(L"width"), height = read(L"height");
    if (!x || !y || !width || !height || *width < 1 || *height < 1) return {};
    return ViewerPlacement{*x, *y, *width, *height, read(L"maximized").value_or(0) == 1};
}

ShortcutBindings readShortcuts(IJsonObject* root) {
    ShortcutBindings result{};
    const auto group = section(root, L"shortcuts");
    if (!group) return result;
    for (size_t i = 0; i < result.size(); ++i) {
        const auto number = unsignedValue(group.Get(), shortcutActions[i].key, 0x7ff);
        if (!number) continue;
        const KeyChord binding{static_cast<std::uint8_t>(*number), static_cast<std::uint8_t>(*number >> 8)};
        if (validShortcut(binding)) result[i] = binding;
    }
    // Actions appended since CompareSdr may claim keys that were free in an
    // older release. Only suppress an implicit default, never a saved chord.
    constexpr auto firstAdded = std::ranges::find(shortcutActions, CompareSdr, &ShortcutAction::command);
    static_assert(firstAdded != shortcutActions.end());
    for (size_t i = firstAdded - shortcutActions.begin(); i < result.size(); ++i) {
        if (!result[i] && shortcutActions[i].defaults.front().key && shortcutConflict(result, i, std::nullopt))
            result[i] = KeyChord{};
    }
    // A hand-edited or older file may contain collisions. Restoring a default can expose another one.
    bool removed{};
    do {
        removed = false;
        for (size_t i = 0; i < result.size(); ++i) {
            if (result[i] && shortcutConflict(result, i, result[i])) {
                result[i].reset();
                removed = true;
            }
        }
    } while (removed);
    return result;
}

std::optional<NavigatorPosition> positionValue(IJsonObject* root, const wchar_t* key, int minimum, int maximum) {
    auto appearance = section(root, L"appearance");
    if (!appearance) return {};
    auto position = section(appearance.Get(), key);
    double x{}, y{};
    if (!position || FAILED(position->GetNamedNumber(HStringReference(L"x").Get(), &x)) ||
        FAILED(position->GetNamedNumber(HStringReference(L"y").Get(), &y)) ||
        !std::isfinite(x) || !std::isfinite(y) || x < minimum || x > maximum || y < minimum || y > maximum) return {};
    return NavigatorPosition{static_cast<int>(std::lround(x)), static_cast<int>(std::lround(y))};
}

ComPtr<IJsonObject> makeObject() {
    ComPtr<IInspectable> inspectable;
    ComPtr<IJsonObject> object;
    if (SUCCEEDED(RoActivateInstance(HStringReference(RuntimeClass_Windows_Data_Json_JsonObject).Get(),
                                     &inspectable))) inspectable.As(&object);
    return object;
}

bool insert(IJsonObject* root, const wchar_t* group, const wchar_t* key, IJsonValue* value) {
    auto object = section(root, group);
    if (!object) {
        object = makeObject();
        ComPtr<IJsonValue> objectValue;
        if (!object || FAILED(object.As(&objectValue)) ||
            FAILED(root->SetNamedValue(HStringReference(group, static_cast<UINT32>(wcslen(group))).Get(),
                                        objectValue.Get()))) return false;
    }
    return SUCCEEDED(object->SetNamedValue(HStringReference(key, static_cast<UINT32>(wcslen(key))).Get(), value));
}

bool writeAtomically(IJsonObject* object, const fs::path& path) {
    ComPtr<IJsonValue> root;
    HString json;
    if (FAILED(object->QueryInterface(IID_PPV_ARGS(&root))) || FAILED(root->Stringify(json.GetAddressOf()))) return false;
    UINT32 chars{};
    const wchar_t* wide = json.GetRawBuffer(&chars);
    const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, static_cast<int>(chars), nullptr, 0, nullptr, nullptr);
    if (size <= 0) return false;
    std::string bytes(size, '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, static_cast<int>(chars), bytes.data(), size, nullptr, nullptr);
    std::error_code error;
    fs::create_directories(path.parent_path(), error);
    if (error) return false;
    const fs::path temporary = path.wstring() + L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
    HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written{};
    const bool done = WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) &&
                      written == bytes.size() && FlushFileBuffers(file);
    CloseHandle(file);
    if (done && MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
    DeleteFileW(temporary.c_str());
    return false;
}

fs::path installedPreferencesPath(const fs::path& local) {
    const auto edition = editionDefaultCorners() == WindowCorners::Rounded ? L"Win11" : L"Win10";
    const auto result = local / L"IppView" / edition / L"settings.json";
    std::error_code error;
    if (fs::exists(result, error) || error) return result;

    WriteLock lock;
    if (!lock.held || fs::exists(result, error) || error) return result;
    Apartment apartment;
    for (const auto* directory : {L"IppView", L"ipp", L"lpp"}) {
        if (auto previous = parse(local / directory / L"settings.json")) {
            writeAtomically(previous.Get(), result);
            break;
        }
    }
    return result;
}

} // namespace

fs::path preferencesPath() {
    std::wstring executable(32768, L'\0');
    const DWORD len = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    if (len && len < executable.size()) {
        executable.resize(len);
        const auto directory = fs::path(executable).parent_path();
        if (GetFileAttributesW((directory / L"portable.flag").c_str()) != INVALID_FILE_ATTRIBUTES)
            return directory / L"data" / L"settings.json";
    }
    PWSTR path{};
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &path))) return {};
    const fs::path local(path);
    CoTaskMemFree(path);
    return installedPreferencesPath(local);
}

namespace {
UpdateReminder readReminder(IJsonObject* root) {
    UpdateReminder result;
    if (!root) return result;
    if (const auto group = section(root, L"updates")) {
        boolean enabled{};
        if (SUCCEEDED(group->GetNamedBoolean(HStringReference(L"autoUpdateCheck").Get(), &enabled)))
            result.enabled = enabled != 0;
        result.checkedAt = unsignedValue(group.Get(), L"lastCheck", UINT_MAX).value_or(0);
        result.remindAfter = unsignedValue(group.Get(), L"remindAfter", UINT_MAX).value_or(0);
        result.postponed = stringValue(root, L"updates", L"postponedVersion");
        result.skipped = stringValue(root, L"updates", L"skippedVersion");
    }
    return result;
}

// Merge just the update fields while holding the same lock as the settings editor.
// A second viewer started for a different image must not start a concurrent daily check.
template<class Edit>
bool editReminder(const fs::path& path, Edit edit) {
    WriteLock lock;
    if (path.empty() || !lock.held) return false;
    Apartment apartment;
    auto root = parse(path);
    if (!root && GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) root = makeObject();
    ComPtr<IJsonValueStatics> values;
    if (!root || FAILED(RoGetActivationFactory(HStringReference(RuntimeClass_Windows_Data_Json_JsonValue).Get(),
                                                IID_PPV_ARGS(&values)))) return false;
    const auto number = [&](const wchar_t* key, unsigned n) {
        ComPtr<IJsonValue> value;
        return SUCCEEDED(values->CreateNumberValue(n, &value)) && insert(root.Get(), L"updates", key, value.Get());
    };
    const auto text = [&](const wchar_t* key, std::wstring_view s) {
        ComPtr<IJsonValue> value;
        HString str;
        return SUCCEEDED(str.Set(s.empty() ? L"" : s.data(), static_cast<UINT32>(s.size()))) &&
            SUCCEEDED(values->CreateStringValue(str.Get(), &value)) && insert(root.Get(), L"updates", key, value.Get());
    };
    return edit(readReminder(root.Get()), number, text) && writeAtomically(root.Get(), path);
}
} // namespace

UpdateReminder updateReminder(const fs::path& path) {
    Apartment apartment;
    return readReminder(parse(path).Get());
}

bool claimUpdateCheck(const fs::path& path, unsigned now, bool automatic) {
    return editReminder(path, [&](const UpdateReminder& previous, auto& number, auto&) {
        if (automatic && (!previous.enabled ||
            (previous.checkedAt <= now && now - previous.checkedAt < 86400))) return false;
        return number(L"lastCheck", now);
    });
}

bool setUpdateReminder(const fs::path& path, std::wstring_view version, unsigned remindAfter) {
    return editReminder(path, [&](const UpdateReminder&, auto& number, auto& text) {
        return number(L"remindAfter", remindAfter) &&
            text(L"postponedVersion", remindAfter ? version : L"") &&
            text(L"skippedVersion", remindAfter ? L"" : version);
    });
}

Preferences loadPreferences(const fs::path& path) {
    Preferences result;
    std::error_code error;
    if (path.empty() || !fs::exists(path, error)) return result;
    Apartment apartment;
    auto root = parse(path);
    if (!root) return result;
    result.viewerPlacement = readViewerPlacement(root.Get());
    result.ocrExternal = stringValue(root.Get(), L"vision", L"ocrExternal");
    if (const auto* reader = findOcrLanguage(stringValue(root.Get(), L"vision", L"ocrLanguage")))
        result.ocrLanguage = reader->id;
    if (stringValue(root.Get(), L"appearance", L"language") == L"en") result.language = Language::English;
    const auto theme = stringValue(root.Get(), L"appearance", L"theme");
    if (theme == L"dark") result.theme = Theme::Dark;
    else if (theme == L"light") result.theme = Theme::Light;
    result.canvasColor = unsignedValue(section(root.Get(), L"appearance").Get(), L"canvasColor", 0xffffff);
    const auto borderlessBackground = stringValue(root.Get(), L"appearance", L"borderlessBackground");
    if (borderlessBackground == L"checker") result.borderlessBackground = BorderlessBackground::Checker;
    else if (borderlessBackground == L"solid") result.borderlessBackground = BorderlessBackground::Solid;
    result.shortcuts = readShortcuts(root.Get());
    if (stringValue(root.Get(), L"appearance", L"toolbarMode") == L"overlay") result.toolbar = ToolbarMode::Overlay;
    const auto corners = stringValue(root.Get(), L"appearance", L"windowCorners");
    if (corners == L"square") result.windowCorners.defaultShape = WindowCorners::Square;
    else if (corners == L"rounded") result.windowCorners.defaultShape = WindowCorners::Rounded;
    for (size_t i = 0; i < cornerKeys.size(); ++i) {
        const auto choice = stringValue(root.Get(), L"windowCorners", cornerKeys[i]);
        if (choice == L"rounded") result.windowCorners.overrides[i] = CornerOverride::Rounded;
        else if (choice == L"square") result.windowCorners.overrides[i] = CornerOverride::Square;
    }
    if (stringValue(root.Get(), L"appearance", L"windowLayout") == L"gallery") result.windowLayout = WindowLayout::Gallery;
    if (stringValue(root.Get(), L"appearance", L"borderlessTitleMode") == L"inside")
        result.borderlessTitle = BorderlessTitleMode::Inside;
    const auto animationBar = stringValue(root.Get(), L"appearance", L"animationBar");
    if (animationBar == L"top") result.animationBar = AnimationBarPlacement::Top;
    else if (animationBar == L"bottom") result.animationBar = AnimationBarPlacement::Bottom;
    result.animationBarPosition = positionValue(root.Get(), L"animationBarPosition", 0, 10000);
    const auto readingTools = stringValue(root.Get(), L"appearance", L"readingTools");
    for (size_t i = 0; i < readingToolsKeys.size(); ++i)
        if (readingTools == readingToolsKeys[i]) result.readingTools = static_cast<ReadingToolsMode>(i);
    result.readingToolsPosition = positionValue(root.Get(), L"readingToolsPosition", 0, 10000);
    const auto folderSort = stringValue(root.Get(), L"navigation", L"folderSort");
    for (size_t i = 0; i < folderSortKeys.size(); ++i)
        if (folderSort == folderSortKeys[i]) result.folderOrder.by = static_cast<FolderSort>(i);
    result.folderOrder.descending = stringValue(root.Get(), L"navigation", L"folderDirection") == L"descending";
    const auto cache = stringValue(root.Get(), L"performance", L"cacheMode");
    if (cache == L"disk") result.cache = CacheMode::Disk;
    else if (cache == L"off") result.cache = CacheMode::Disabled;
    const auto performance = section(root.Get(), L"performance");
    const auto capacity = unsignedValue(performance.Get(), L"diskCacheCapacityMiB", diskCacheLimits.back());
    if (capacity && std::ranges::find(diskCacheLimits, *capacity) != diskCacheLimits.end()) result.diskCacheCapacityMiB = *capacity;
    const fs::path folder = stringValue(root.Get(), L"performance", L"diskCacheFolder");
    if (folder.is_absolute()) result.diskCacheFolder = folder;
    if (stringValue(root.Get(), L"contextMenu", L"style") == L"classic")
        result.contextMenuStyle = ContextMenuStyle::Classic;
    const auto compression = section(root.Get(), L"compression");
    const auto percent = unsignedValue(compression.Get(), L"percent", compressionPercents.back());
    const auto limit = unsignedValue(compression.Get(), L"limitKiB", compressionLimitsKiB.back());
    if (percent && std::ranges::binary_search(compressionPercents, *percent)) result.compressionPercent = *percent;
    if (limit && std::ranges::binary_search(compressionLimitsKiB, *limit)) result.compressionLimitKiB = *limit;
    const auto nav = stringValue(root.Get(), L"appearance", L"navigatorMode");
    for (const auto& option : navigatorOptions) if (nav == option.key) result.navigator = option.mode;
    result.navigatorCanvas = positionValue(root.Get(), L"navigatorCanvas", 0, 10000);
    result.navigatorDesktop = positionValue(root.Get(), L"navigatorDesktop", -1000000, 1000000);
    result.navigatorDockY = unsignedValue(section(root.Get(), L"appearance").Get(), L"navigatorDockY", 10000).value_or(0);
    result.wheelPages = stringValue(root.Get(), L"viewer", L"mouseWheelAction") == L"navigate";
    const auto detection = stringValue(root.Get(), L"viewer", L"longImageDetection");
    if (detection == L"off") result.longImageDetection = LongImageDetection::Off;
    else if (detection == L"auto") result.longImageDetection = LongImageDetection::Auto;
    const auto readingWidth = stringValue(root.Get(), L"viewer", L"readingWidth");
    for (size_t i = 0; i < readingWidthKeys.size(); ++i)
        if (readingWidth == readingWidthKeys[i]) result.readingWidth = static_cast<ReadingWidth>(i);
    const auto viewer = section(root.Get(), L"viewer");
    for (const auto& field : dragSpeedFields) {
        const auto speed = unsignedValue(viewer.Get(), field.key, dragSpeedSteps.back());
        if (speed && std::ranges::binary_search(dragSpeedSteps, *speed)) result.*field.member = *speed;
    }
    for (const auto& input : readingWidthInputs) {
        const auto number = unsignedValue(viewer.Get(), input.key, input.maximum);
        if (number && *number > 0) result.*input.member = *number;
    }
    double speed{};
    if (viewer && SUCCEEDED(viewer->GetNamedNumber(HStringReference(L"readingWheelPercent").Get(), &speed))) {
        for (const auto step : readingWheelSteps) if (speed == step) result.readingWheelPercent = step;
    }
    double zoom{};
    if (viewer && SUCCEEDED(viewer->GetNamedNumber(HStringReference(L"wheelZoomPercent").Get(), &zoom))) {
        for (const auto step : wheelZoomSteps) if (zoom == step) result.wheelZoomPercent = step;
    }
    for (const auto& field : fields) {
        auto group = section(root.Get(), field.section);
        boolean state{};
        if (group && SUCCEEDED(group->GetNamedBoolean(
                HStringReference(field.key, static_cast<UINT32>(wcslen(field.key))).Get(), &state))) result.*(field.member) = state;
    }
    return result;
}

bool savePreferences(const fs::path& path, const Preferences& before, const Preferences& settings) {
    if (path.empty()) return false;
    WriteLock lock;
    if (!lock.held) return false;
    Apartment apartment;
    auto root = parse(path);
    if (!root) {
        if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
            const fs::path backup = path.wstring() + L"." + std::to_wstring(GetCurrentProcessId()) +
                                    L"." + std::to_wstring(GetTickCount64()) + L".broken";
            if (!CopyFileW(path.c_str(), backup.c_str(), TRUE)) return false;
        }
        root = makeObject();
    }
    ComPtr<IJsonValueStatics> values;
    if (!root || FAILED(RoGetActivationFactory(HStringReference(RuntimeClass_Windows_Data_Json_JsonValue).Get(),
                                                IID_PPV_ARGS(&values)))) return false;
    const auto writeString = [&](const wchar_t* group, const wchar_t* key, const wchar_t* text) {
        ComPtr<IJsonValue> value;
        return SUCCEEDED(values->CreateStringValue(HStringReference(text, static_cast<UINT32>(wcslen(text))).Get(), &value)) &&
            insert(root.Get(), group, key, value.Get());
    };
    const auto writeNumber = [&](const wchar_t* group, const wchar_t* key, double number) {
        ComPtr<IJsonValue> value;
        return SUCCEEDED(values->CreateNumberValue(number, &value)) && insert(root.Get(), group, key, value.Get());
    };
    if (settings.viewerPlacement && before.viewerPlacement != settings.viewerPlacement) {
        const auto& placement = *settings.viewerPlacement;
        if (!writeNumber(L"window", L"x", placement.x) || !writeNumber(L"window", L"y", placement.y) ||
            !writeNumber(L"window", L"width", placement.width) || !writeNumber(L"window", L"height", placement.height) ||
            !writeNumber(L"window", L"maximized", placement.maximized ? 1 : 0)) return false;
    }
    ComPtr<IJsonValue> version;
    if (FAILED(root->GetNamedValue(HStringReference(L"version").Get(), &version)) &&
        (FAILED(values->CreateNumberValue(1, &version)) || FAILED(root->SetNamedValue(HStringReference(L"version").Get(), version.Get()))))
        return false;
    if (before.ocrLanguage != settings.ocrLanguage &&
        !writeString(L"vision", L"ocrLanguage", settings.ocrLanguage.c_str())) return false;
    if (before.ocrExternal != settings.ocrExternal &&
        !writeString(L"vision", L"ocrExternal", settings.ocrExternal.c_str())) return false;
    if (before.language != settings.language && !writeString(L"appearance", L"language",
            settings.language == Language::English ? L"en" : L"zh-CN")) return false;
    if (before.theme != settings.theme && !writeString(L"appearance", L"theme",
            settings.theme == Theme::Dark ? L"dark" : settings.theme == Theme::Light ? L"light" : L"system")) return false;
    if (before.canvasColor != settings.canvasColor && !writeNumber(L"appearance", L"canvasColor",
            settings.canvasColor ? static_cast<double>(*settings.canvasColor) : -1.0)) return false;
    if (before.borderlessBackground != settings.borderlessBackground && !writeString(L"appearance", L"borderlessBackground",
            settings.borderlessBackground == BorderlessBackground::Transparent ? L"transparent" :
            settings.borderlessBackground == BorderlessBackground::Checker ? L"checker" : L"solid")) return false;
    if (before.shortcuts != settings.shortcuts) {
        auto merged = readShortcuts(root.Get());
        for (size_t i = 0; i < merged.size(); ++i)
            if (before.shortcuts[i] != settings.shortcuts[i]) merged[i] = settings.shortcuts[i];
        for (size_t i = 0; i < merged.size(); ++i)
            if (merged[i] && shortcutConflict(merged, i, merged[i])) return false;
        for (size_t i = 0; i < merged.size(); ++i) {
            if (before.shortcuts[i] == settings.shortcuts[i]) continue;
            const auto chord = settings.shortcuts[i];
            const int packed = chord ? chord->key | (chord->modifiers << 8) : -1;
            if (!writeNumber(L"shortcuts", shortcutActions[i].key, packed)) return false;
        }
    }
    if (before.toolbar != settings.toolbar && !writeString(L"appearance", L"toolbarMode",
            settings.toolbar == ToolbarMode::Overlay ? L"overlay" : L"separate")) return false;
    if (before.windowCorners.defaultShape != settings.windowCorners.defaultShape &&
        !writeString(L"appearance", L"windowCorners",
                     settings.windowCorners.defaultShape == WindowCorners::Square ? L"square" : L"rounded")) return false;
    for (size_t i = 0; i < cornerKeys.size(); ++i) {
        const auto choice = settings.windowCorners.overrides[i];
        if (before.windowCorners.overrides[i] != choice &&
            !writeString(L"windowCorners", cornerKeys[i], choice == CornerOverride::Rounded ? L"rounded" :
                         choice == CornerOverride::Square ? L"square" : L"inherit")) return false;
    }
    if (before.windowLayout != settings.windowLayout && !writeString(L"appearance", L"windowLayout",
            settings.windowLayout == WindowLayout::Gallery ? L"gallery" : L"original")) return false;
    if (before.borderlessTitle != settings.borderlessTitle && !writeString(L"appearance", L"borderlessTitleMode",
            settings.borderlessTitle == BorderlessTitleMode::Inside ? L"inside" : L"above")) return false;
    if (before.readingTools != settings.readingTools && !writeString(L"appearance", L"readingTools",
            readingToolsKeys[static_cast<size_t>(settings.readingTools)])) return false;
    if (before.folderOrder.by != settings.folderOrder.by && !writeString(L"navigation", L"folderSort",
            folderSortKeys[static_cast<size_t>(settings.folderOrder.by)])) return false;
    if (before.folderOrder.descending != settings.folderOrder.descending &&
        !writeString(L"navigation", L"folderDirection", settings.folderOrder.descending ? L"descending" : L"ascending")) return false;
    if (before.animationBar != settings.animationBar && !writeString(L"appearance", L"animationBar",
            settings.animationBar == AnimationBarPlacement::Top ? L"top" :
            settings.animationBar == AnimationBarPlacement::Bottom ? L"bottom" : L"free")) return false;
    if (before.cache != settings.cache && !writeString(L"performance", L"cacheMode",
            settings.cache == CacheMode::Disk ? L"disk" :
            settings.cache == CacheMode::Disabled ? L"off" : L"memory")) return false;
    if (before.diskCacheFolder != settings.diskCacheFolder &&
        !writeString(L"performance", L"diskCacheFolder", settings.diskCacheFolder.c_str())) return false;
    if (before.diskCacheCapacityMiB != settings.diskCacheCapacityMiB &&
        !writeNumber(L"performance", L"diskCacheCapacityMiB", settings.diskCacheCapacityMiB)) return false;
    if (before.contextMenuStyle != settings.contextMenuStyle && !writeString(L"contextMenu", L"style",
            settings.contextMenuStyle == ContextMenuStyle::Classic ? L"classic" : L"modern")) return false;
    if (before.compressionPercent != settings.compressionPercent &&
        (!std::ranges::binary_search(compressionPercents, settings.compressionPercent) ||
         !writeNumber(L"compression", L"percent", settings.compressionPercent))) return false;
    if (before.compressionLimitKiB != settings.compressionLimitKiB &&
        (!std::ranges::binary_search(compressionLimitsKiB, settings.compressionLimitKiB) ||
         !writeNumber(L"compression", L"limitKiB", settings.compressionLimitKiB))) return false;
    if (before.navigator != settings.navigator) {
        for (const auto& option : navigatorOptions)
            if (option.mode == settings.navigator && !writeString(L"appearance", L"navigatorMode", option.key)) return false;
    }
    if (before.navigatorDockY != settings.navigatorDockY &&
        !writeNumber(L"appearance", L"navigatorDockY", settings.navigatorDockY)) return false;
    const auto writePosition = [&](const wchar_t* key, std::optional<NavigatorPosition> position) {
        ComPtr<IJsonValue> value;
        if (!position) {
            if (FAILED(values->Parse(HStringReference(L"null").Get(), &value))) return false;
        } else {
            auto object = makeObject();
            ComPtr<IJsonValue> x, y;
            if (!object || FAILED(values->CreateNumberValue(position->x, &x)) || FAILED(values->CreateNumberValue(position->y, &y)) ||
                FAILED(object->SetNamedValue(HStringReference(L"x").Get(), x.Get())) ||
                FAILED(object->SetNamedValue(HStringReference(L"y").Get(), y.Get())) || FAILED(object.As(&value))) return false;
        }
        return insert(root.Get(), L"appearance", key, value.Get());
    };
    if ((before.animationBarPosition != settings.animationBarPosition &&
         !writePosition(L"animationBarPosition", settings.animationBarPosition)) ||
        (before.readingToolsPosition != settings.readingToolsPosition &&
         !writePosition(L"readingToolsPosition", settings.readingToolsPosition)) ||
        (before.navigatorCanvas != settings.navigatorCanvas && !writePosition(L"navigatorCanvas", settings.navigatorCanvas)) ||
        (before.navigatorDesktop != settings.navigatorDesktop && !writePosition(L"navigatorDesktop", settings.navigatorDesktop))) return false;
    if (before.longImageDetection != settings.longImageDetection &&
        !writeString(L"viewer", L"longImageDetection", settings.longImageDetection == LongImageDetection::Off ? L"off" :
            settings.longImageDetection == LongImageDetection::Auto ? L"auto" : L"prompt")) return false;
    if (before.readingWidth != settings.readingWidth) {
        const auto index = static_cast<size_t>(settings.readingWidth);
        if (index >= readingWidthKeys.size() || !writeString(L"viewer", L"readingWidth", readingWidthKeys[index]))
            return false;
    }
    for (const auto& input : readingWidthInputs) {
        const auto number = settings.*input.member;
        if (before.*input.member != number &&
            (!number || number > input.maximum || !writeNumber(L"viewer", input.key, number))) return false;
    }
    for (const auto& field : dragSpeedFields) {
        const auto speed = settings.*field.member;
        if (before.*field.member != speed &&
            (!std::ranges::binary_search(dragSpeedSteps, speed) || !writeNumber(L"viewer", field.key, speed))) return false;
    }
    if (before.wheelPages != settings.wheelPages && !writeString(L"viewer", L"mouseWheelAction", settings.wheelPages ? L"navigate" : L"zoom"))
        return false;
    if (before.readingWheelPercent != settings.readingWheelPercent) {
        ComPtr<IJsonValue> speed;
        if (FAILED(values->CreateNumberValue(settings.readingWheelPercent, &speed)) ||
            !insert(root.Get(), L"viewer", L"readingWheelPercent", speed.Get())) return false;
    }
    if (before.wheelZoomPercent != settings.wheelZoomPercent) {
        ComPtr<IJsonValue> step;
        if (FAILED(values->CreateNumberValue(settings.wheelZoomPercent, &step)) ||
            !insert(root.Get(), L"viewer", L"wheelZoomPercent", step.Get())) return false;
    }
    for (const auto& field : fields) {
        if (before.*(field.member) == settings.*(field.member)) continue;
        ComPtr<IJsonValue> value;
        if (FAILED(values->CreateBooleanValue(settings.*(field.member), &value)) ||
            !insert(root.Get(), field.section, field.key, value.Get())) return false;
    }
    // Discard the retired switch on the next normal save, preserving unrelated settings.
    if (auto viewer = section(root.Get(), L"viewer")) {
        ComPtr<ABI::Windows::Foundation::Collections::IMap<HSTRING, IJsonValue*>> viewerFields;
        if (SUCCEEDED(viewer.As(&viewerFields))) {
            const HStringReference obsolete(L"highQualityReading");
            boolean present{};
            if (SUCCEEDED(viewerFields->HasKey(obsolete.Get(), &present)) && present) viewerFields->Remove(obsolete.Get());
        }
    }
    return writeAtomically(root.Get(), path);
}

} // namespace ippview
