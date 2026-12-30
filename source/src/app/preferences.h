#pragma once

#include "shortcuts.h"
#include "reading_width.h"
#include "localization.h"
#include "disk_cache.h"
#include "file_interaction.h"

#include <filesystem>
#include <optional>
#include <string>
#include <array>

namespace ippview {

#ifdef IPPVIEW_IPPSTILL_HDR
inline constexpr bool nativeHdrDisplayAvailable = true;
#else
inline constexpr bool nativeHdrDisplayAvailable = false;
#endif

enum class WindowCorners { Rounded, Square };
WindowCorners editionDefaultCorners();

enum class CornerTarget {
    Viewer, Settings, Editor, ImageInfo, ColorPicker, FileDialogs, Export, Shortcuts,
    ArchivePassword, OcrSetup, OcrResult, OcrPane, Navigator, ContextMenu, SettingsChoices,
    BorderlessTitle, ReadingTools, ReadingReminder, AnimationBar, Tooltips, Messages, Count
};
enum class CornerOverride { Inherit, Rounded, Square };

inline constexpr std::array cornerKeys{
    L"viewer", L"settings", L"editor", L"imageInfo", L"colorPicker", L"fileDialogs", L"export",
    L"shortcuts", L"archivePassword", L"ocrSetup", L"ocrResult", L"ocrPane", L"navigator",
    L"contextMenu", L"settingsChoices", L"borderlessTitle", L"readingTools", L"readingReminder",
    L"animationBar", L"tooltips", L"messages"
};
static_assert(cornerKeys.size() == static_cast<size_t>(CornerTarget::Count));

struct CornerPreferences {
    WindowCorners defaultShape = editionDefaultCorners();
    std::array<CornerOverride, cornerKeys.size()> overrides{};

    bool rounded(CornerTarget target) const {
        const auto choice = overrides[static_cast<size_t>(target)];
        return choice == CornerOverride::Rounded ||
            (choice == CornerOverride::Inherit && defaultShape == WindowCorners::Rounded);
    }

    bool operator==(const CornerPreferences&) const = default;
};

enum class Theme { System, Light, Dark };
enum class ToolbarMode { Separate, Overlay };
enum class ReadingToolsMode { Tab, Timed, Movable };
inline constexpr std::array readingToolsLabels{L"固定小浮条", L"固定自动隐藏", L"自由拖动停靠"};
inline constexpr std::array readingToolsKeys{L"tab", L"timed", L"movable"};
enum class WindowLayout { Original, Gallery };
enum class BorderlessTitleMode { Above, Inside };
enum class BorderlessBackground { Solid, Checker, Transparent };
enum class AnimationBarPlacement { Free, Top, Bottom };
enum class CacheMode { Memory, Disk, Disabled };
enum class LongImageDetection { Off, Prompt, Auto };
enum class ContextMenuStyle { Modern, Classic };
enum class NavigatorMode { Embedded, Detached, Right, Left, Auto, Off };
inline constexpr std::array themeLabels{L"跟随系统", L"浅色", L"深色"};
inline constexpr std::array readingWheelSteps{50u, 75u, 100u, 125u, 150u, 200u, 300u};
inline constexpr std::array dragSpeedSteps{50u, 100u, 150u, 200u, 300u, 400u, 600u, 800u};
inline constexpr std::array wheelZoomSteps{5u, 10u, 15u, 25u};
// Zero disables the corresponding cap. The compression action still requires a smaller copy.
inline constexpr std::array compressionPercents{
    0u, 5u, 10u, 15u, 20u, 25u, 30u, 35u, 40u, 45u, 50u, 55u, 60u, 65u, 70u, 75u, 80u, 85u, 90u, 95u
};
inline constexpr std::array compressionLimitsKiB{
    0u, 128u, 256u, 512u, 768u, 1024u, 1536u, 2048u, 2560u, 3072u, 4096u, 5120u,
    6144u, 8192u, 10240u, 12288u, 15360u, 16384u, 20480u, 25600u, 32768u, 51200u, 65536u, 102400u
};
inline constexpr COLORREF themeCanvasColor(bool dark) {
    return dark ? RGB(38, 38, 38) : RGB(239, 240, 242);
}

struct NavigatorOption { NavigatorMode mode; const wchar_t* key; const wchar_t* label; };
inline constexpr std::array navigatorOptions{
    NavigatorOption{NavigatorMode::Embedded, L"embed", L"画布内浮动"},
    NavigatorOption{NavigatorMode::Detached, L"detached", L"独立浮窗"},
    NavigatorOption{NavigatorMode::Right, L"right", L"停靠窗外右侧"},
    NavigatorOption{NavigatorMode::Left, L"left", L"停靠窗外左侧"},
    NavigatorOption{NavigatorMode::Auto, L"auto", L"自动（画面超出时）"},
    NavigatorOption{NavigatorMode::Off, L"off", L"关闭"},
};

struct NavigatorPosition {
    int x{}, y{};
    bool operator==(const NavigatorPosition&) const = default;
};

struct ViewerPlacement {
    int x{}, y{}, width{}, height{};
    bool maximized{};
    bool operator==(const ViewerPlacement&) const = default;
};

struct Preferences {
    bool menuDiagnostics = false;
    Language language = Language::Chinese;
    CacheMode cache = CacheMode::Memory;
    std::filesystem::path diskCacheFolder;
    unsigned diskCacheCapacityMiB = defaultDiskCacheMiB;
    bool softwareRendering = false;
    CornerPreferences windowCorners;
    Theme theme = Theme::System;
    ToolbarMode toolbar = ToolbarMode::Separate;
    ReadingToolsMode readingTools = ReadingToolsMode::Timed;
    std::optional<NavigatorPosition> readingToolsPosition;
    WindowLayout windowLayout = WindowLayout::Original;
    std::optional<ViewerPlacement> viewerPlacement;
    BorderlessTitleMode borderlessTitle = BorderlessTitleMode::Above;
    bool showBorderlessBottomBar = true;
    AnimationBarPlacement animationBar = AnimationBarPlacement::Free;
    std::optional<NavigatorPosition> animationBarPosition;
    bool animationBarOverThumbnails = false;
    bool showImageInfo = true;
    bool showZoom = true;
    bool showZoomSlider = true;
    bool zoomWithWindow = false;
    bool showThumbnails = false;
    bool pinThumbnails = true;
    bool checker = true;
    bool canvasChecker = false;
    BorderlessBackground borderlessBackground = BorderlessBackground::Transparent;
    std::optional<COLORREF> canvasColor;
    bool imageShadow = false;
    ShortcutBindings shortcuts{};
    NavigatorMode navigator = NavigatorMode::Embedded;
    std::optional<NavigatorPosition> navigatorCanvas, navigatorDesktop;
    unsigned navigatorDockY{};
    bool loop = false;
    FolderOrder folderOrder;
    bool sequentialBrowse = false;
    bool wheelPages = false;
    unsigned wheelZoomPercent = 10;
    bool freePan = false;
    unsigned dragPercent = 100;
    LongImageDetection longImageDetection = LongImageDetection::Prompt;
    bool autoUpdateCheck = true;
    bool defaultWebtoon = false;
    bool customReadingWheel = false;
    unsigned readingWheelPercent = 150;
    unsigned readingDragPercent = 100;
    bool readingScrollbar = true;
    bool readingReminder = true;
    bool rememberReading = false;
    ReadingWidth readingWidth = ReadingWidth::Comfortable;
    unsigned readingPercent = 100;
    unsigned readingPixels = 1000;
    unsigned readingWindowPercent = 80;
    bool pixels = false;
    bool autoExif = true;
    bool autoSaveRotate = true;
    bool embeddedIcc = true;
    bool displayIcc = false;
    bool showHdrButton = true;
    bool srgbFallback = true;
    bool rawFull = false;
    bool pinned = false;
    ContextMenuStyle contextMenuStyle = ContextMenuStyle::Modern;
    bool qrAutoScan = true;
    bool visionToolbar = true;
    bool livePhotoPlayback = true;
    std::wstring ocrExternal;
    std::wstring ocrLanguage = L"auto";
    bool menuCopy = true;
    bool menuFiles = true;
    bool menuOutput = false;
    bool menuTransforms = true;
    bool menuOpen = true;
    bool menuWebtoonReading = true;
    bool menuPaste = true;
    bool menuImageInfo = true;
    bool menuCompare = true;
    bool menuPick = false;
    bool menuVision = true;
    bool menuEdit = true;
    bool menuRaw = false;
    bool menuArchiveUnlock = false;
    bool menuArchiveEncoding = false;
    bool menuReadingProgress = false;
    bool menuWindow = false;
    bool menuNavigator = false;
    bool menuThumbnails = false;
    bool menuMore = false;
    bool menuPageBack = false;
    bool menuPageNext = false;
    bool menuTheme = true;
    bool menuExit = true;
    bool compressionEnabled = false;
    unsigned compressionPercent = 70;
    unsigned compressionLimitKiB = 0;
    bool confirmDelete = true;
    bool permanentDelete = false;
    bool wallpaperFit = false;
};

inline constexpr std::array readingWidthLabels{L"舒适宽度", L"宽幅阅读", L"适应窗口", L"实际大小",
                                        L"原图百分比", L"固定像素宽度", L"窗口宽度百分比"};
static_assert(readingWidthLabels.size() == static_cast<size_t>(ReadingWidth::WindowPercent) + 1);

struct ReadingWidthInput {
    ReadingWidth mode;
    const wchar_t* key;
    unsigned Preferences::*member;
    unsigned maximum;
};
inline constexpr std::array readingWidthInputs{
    ReadingWidthInput{ReadingWidth::Percent, L"readingPercent", &Preferences::readingPercent, maxReadingPercent},
    ReadingWidthInput{ReadingWidth::Pixels, L"readingPixels", &Preferences::readingPixels, maxReadingPixels},
    ReadingWidthInput{ReadingWidth::WindowPercent, L"readingWindowPercent", &Preferences::readingWindowPercent, maxReadingWindowPercent}
};

inline unsigned readingValue(const Preferences& prefs, ReadingWidth mode) {
    for (const auto& input : readingWidthInputs)
        if (input.mode == mode) return prefs.*input.member;
    return 0;
}

struct UpdateReminder {
    unsigned checkedAt{}, remindAfter{};
    std::wstring skipped, postponed;
    bool enabled = true;
};

UpdateReminder updateReminder(const std::filesystem::path& path);
bool claimUpdateCheck(const std::filesystem::path& path, unsigned now, bool automatic);
bool setUpdateReminder(const std::filesystem::path& path, std::wstring_view version, unsigned remindAfter);

std::filesystem::path preferencesPath();
Preferences loadPreferences(const std::filesystem::path& path);
bool savePreferences(const std::filesystem::path& path, const Preferences& previous, const Preferences& settings);

} // namespace ippview
