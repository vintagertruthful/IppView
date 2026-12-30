#include "windows_compat.h"
#include "localization.h"
#include "settings_window.h"

#include "chrome_glyph.h"
#include "file_associations.h"
#include "chrome_theme.h"
#include "menu_diagnostics.h"
#include "image_actions.h"
#include "image.h"
#include "ui_font.h"
#include "vision_dialogs.h"
#include "window_activation.h"
#include <commdlg.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <psapi.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <wrl/client.h>
#include <uxtheme.h>
#include <winver.h>
#include <windowsx.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cwctype>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ippview {
namespace {

constexpr wchar_t className[] = L"IppView.Settings";
constexpr wchar_t choicesClass[] = L"IppView.SettingsChoices";
constexpr int searchId = 100;
constexpr int defaultsId = 101;
constexpr int scrollId = 102;
constexpr int widthEditId = 103;
constexpr UINT scrollDragMessage = WM_APP + 1;
constexpr UINT contentRedrawMessage = WM_APP + 2;
constexpr UINT_PTR cacheUsageTimer = 1;
constexpr int pageBase = 200;
constexpr int rowBase = 300;
constexpr int associationSelect = 500, associationInvert = 501, associationApply = 502, associationWindows = 503;
constexpr int associationBase = 600;
constexpr std::array formatGroups{L"常用与矢量", L"现代图像", L"相机 RAW", L"其他图像"};
constexpr std::array languageLabels{L"简体中文", L"English"};
constexpr std::array associationActionLabels{L"全选", L"反选", L"应用关联", L"Windows 默认应用"};
constexpr std::array zoomLabels{L"5% / 格", L"10% / 格", L"15% / 格", L"25% / 格"};
constexpr std::array readingWheelLabels{L"0.5×", L"0.75×", L"1×", L"1.25×", L"1.5×", L"2×", L"3×"};
static_assert(readingWheelLabels.size() == readingWheelSteps.size());
constexpr std::array dragSpeedLabels{L"0.5×", L"1×", L"1.5×", L"2×", L"3×", L"4×", L"6×", L"8×"};
static_assert(dragSpeedLabels.size() == dragSpeedSteps.size());
constexpr std::array readingDetectionLabels{L"关闭", L"提示", L"自动进入"};
constexpr std::array wheelLabels{L"缩放", L"切换图片"};
constexpr std::array browseLabels{L"快速跳转", L"逐张显示"};
constexpr std::array pixelLabels{L"平滑", L"逐像素"};
constexpr std::array rawLabels{L"优先内嵌预览", L"请求完整解码"};
constexpr std::array backgroundLabels{L"纯色", L"棋盘格"};
constexpr std::array borderlessBackgroundLabels{L"纯色", L"棋盘格", L"透明"};
constexpr std::array canvasColorLabels{L"跟随主题", L"选择颜色…"};
constexpr std::array toolbarLabels{L"独立（不遮挡图片）", L"覆盖（浮于图片上）"};
constexpr std::array windowCornerLabels{L"Windows 11 圆角", L"Windows 10 直角"};
constexpr std::array windowLayoutLabels{L"原有布局", L"相册布局"};
constexpr std::array borderlessTitleLabels{L"窗口上方（默认）", L"窗口内（半透明）"};
constexpr std::array animationBarLabels{L"自由拖动", L"固定上方", L"固定下方"};
constexpr std::array animationBarThumbnailLabels{L"错开显示", L"重叠显示"};
constexpr std::array cacheLabels{L"内存缓存（默认）", L"磁盘缓存", L"关闭 PNG 缓存"};
constexpr std::array diskCapacityLabels{L"128 MiB", L"256 MiB", L"512 MiB", L"1 GiB", L"2 GiB", L"5 GiB", L"10 GiB", L"20 GiB"};
static_assert(diskCapacityLabels.size() == diskCacheLimits.size());
constexpr std::array contextMenuStyleLabels{L"Windows 11 风格", L"经典风格"};
constexpr std::array compressionPercentLabels{
    L"不限", L"5%", L"10%", L"15%", L"20%", L"25%", L"30%", L"35%", L"40%", L"45%",
    L"50%", L"55%", L"60%", L"65%", L"70%", L"75%", L"80%", L"85%", L"90%", L"95%"
};
constexpr std::array compressionLimitLabels{
    L"不限", L"0.125 MB", L"0.25 MB", L"0.5 MB", L"0.75 MB", L"1 MB", L"1.5 MB", L"2 MB",
    L"2.5 MB", L"3 MB", L"4 MB", L"5 MB", L"6 MB", L"8 MB", L"10 MB", L"12 MB", L"15 MB",
    L"16 MB", L"20 MB", L"25 MB", L"32 MB", L"50 MB", L"64 MB", L"100 MB"
};
static_assert(compressionPercentLabels.size() == compressionPercents.size() && std::ranges::is_sorted(compressionPercents));
static_assert(compressionLimitLabels.size() == compressionLimitsKiB.size() && std::ranges::is_sorted(compressionLimitsKiB));
constexpr std::array deleteLabels{L"移到回收站", L"永久删除"};
constexpr std::array wallpaperLabels{L"填充", L"适应"};
static_assert(zoomLabels.size() == wheelZoomSteps.size());

enum class Page { General, Appearance, Browsing, Image, Performance, ContextMenu, Shortcuts, Advanced, About };
struct Category { const wchar_t* text; Glyph glyph; };
constexpr std::array categories{
    Category{L"常规", Glyph::Settings}, Category{L"外观", Glyph::Palette}, Category{L"浏览", Glyph::Document},
    Category{L"图片", Glyph::Picture}, Category{L"性能", Glyph::Performance}, Category{L"右键菜单", Glyph::Menu},
    Category{L"快捷键", Glyph::Keyboard}, Category{L"高级与扩展", Glyph::Adjustments}, Category{L"关于", Glyph::Info},
};

enum class Field { Language, Theme, SystemDefaults, WindowCorners, WindowLayout, ShowInfo, ShowZoom, ShowZoomSlider, ZoomWithWindow, Background, CanvasBackground, BorderlessBackground,
                   EmbeddedIcc, DisplayIcc, ShowHdrButton, SrgbFallback, CanvasColor, ImageShadow, Wheel, Loop, Overview,
                   Exif, Pixels, Formats, Memory, Shortcut, Pin, Config, About, WheelZoom, FreePan,
                   Toolbar, Cache, DiskCacheLimit, DiskCacheFolder, DiskCacheStatus, SoftwareRendering, MenuStyle, MenuCopy, MenuFiles, MenuOutput, MenuTransforms, ConfirmDelete,
                   CompressionEnabled, CompressionPercent, CompressionLimit, DeleteMode, WallpaperMode, BorderlessTitle, AnimationBar, BrowsePolicy,
                   ShowThumbnails, PinThumbnails, RawDecode, AnimationBarThumbnails, MenuDiagnostics, DiagnosticFolder,
                   DiagnosticGuide, CopyEnvironment, DefaultWebtoon, CustomReadingWheel, ReadingWheel, ReadingDetection, ReadingScrollbar, ReadingReminder, RememberReading, AutoQr, VisionToolbar, VisionSetup, ReadingTools, LivePhotoPlayback, CornerDetails, CornersBack,
                   GitHubReleases, MenuTool, MenuOther, MenuReset, DefaultReadingWidth,
                   DragSpeed, ReadingDragSpeed, UpdateCheck, AutoUpdate, UpdatePackage, UpdateReminder,
                   ReleaseNotes, ShowBorderlessBottomBar, AutoSaveRotate, CornerOverrideFirst };
constexpr std::array cornerOverrideLabels{L"跟随全局", L"圆角", L"直角"};
constexpr std::array cornerTargetLabels{
    L"主窗口", L"设置窗口", L"图片编辑器", L"图片信息", L"颜色选择窗口", L"文件操作窗口", L"导出窗口",
    L"快捷键编辑窗口", L"压缩包密码窗口", L"OCR 设置窗口", L"OCR 结果窗口", L"OCR 浮窗", L"导航器浮窗",
    L"右键菜单和子菜单", L"设置下拉菜单", L"上拖动栏圆角", L"识图与长图浮条", L"长图阅读提醒",
    L"动图控制栏", L"工具提示", L"系统消息与文件对话框"
};
static_assert(cornerTargetLabels.size() == cornerKeys.size());

constexpr int cornerOverrideIndex(Field field) {
    return static_cast<int>(field) - static_cast<int>(Field::CornerOverrideFirst);
}

constexpr bool isTitleBarCorners(Field field) {
    return cornerOverrideIndex(field) == static_cast<int>(CornerTarget::BorderlessTitle);
}

std::span<const wchar_t* const> choiceLabels(Field field) {
    if (cornerOverrideIndex(field) >= 0) return cornerOverrideLabels;
    switch (field) {
    case Field::Language: return languageLabels;
    case Field::Theme: return themeLabels;
    case Field::WheelZoom: return zoomLabels;
    case Field::Wheel: return wheelLabels;
    case Field::ReadingWheel: return readingWheelLabels;
    case Field::DragSpeed: case Field::ReadingDragSpeed: return dragSpeedLabels;
    case Field::ReadingDetection: return readingDetectionLabels;
    case Field::DefaultReadingWidth: return readingWidthLabels;
    case Field::BrowsePolicy: return browseLabels;
    case Field::Pixels: return pixelLabels;
    case Field::RawDecode: return rawLabels;
    case Field::Background: case Field::CanvasBackground: return backgroundLabels;
    case Field::BorderlessBackground: return borderlessBackgroundLabels;
    case Field::CanvasColor: return canvasColorLabels;
    case Field::Toolbar: return toolbarLabels;
    case Field::ReadingTools: return readingToolsLabels;
    case Field::WindowCorners: return windowCornerLabels;
    case Field::WindowLayout: return windowLayoutLabels;
    case Field::BorderlessTitle: return borderlessTitleLabels;
    case Field::AnimationBar: return animationBarLabels;
    case Field::AnimationBarThumbnails: return animationBarThumbnailLabels;
    case Field::Cache: return cacheLabels;
    case Field::DiskCacheLimit: return diskCapacityLabels;
    case Field::MenuStyle: return contextMenuStyleLabels;
    case Field::CompressionPercent: return compressionPercentLabels;
    case Field::CompressionLimit: return compressionLimitLabels;
    case Field::DeleteMode: return deleteLabels;
    case Field::WallpaperMode: return wallpaperLabels;
    default: return {};
    }
}
bool isChoice(Field field) { return field == Field::Overview || !choiceLabels(field).empty(); }
struct Row {
    Page page;
    Field field;
    const wchar_t* title;
    const wchar_t* description;
    bool actionable;
    bool Preferences::*toggle{};
    size_t shortcut{};
};

enum class Section {
    None, Layout, Canvas, Borderless, Navigation, Animation, Zoom, Browsing,
    Color, Decode, Formats, Rendering, Cache, Memory, MenuAppearance, MenuTools, MenuItems, MenuOther, Compression, FileActions, Output,
    KeysOpen, KeysBrowse, KeysView, KeysWindow, KeysFile, LongImageReading,
    ImageRecognition, Diagnostics, WindowConfiguration, KeysRecognition,
};
constexpr std::array sectionTitles{
    L"", L"主题、窗口布局与底栏", L"画布与图片背景", L"无边框窗口", L"导航器与缩略图", L"动图控制",
    L"滚轮与拖动", L"翻图与浏览顺序", L"色彩管理", L"解码与显示", L"格式与文件关联",
    L"图形渲染", L"图片缓存", L"内存诊断", L"菜单外观", L"打开与工具", L"文件与输出", L"窗口与其他", L"图片压缩", L"文件删除", L"输出偏好",
    L"打开与设置", L"翻图与翻页", L"缩放与变换", L"窗口与信息", L"文件与输出", L"长图阅读",
    L"图像识别", L"诊断与日志", L"窗口与配置", L"图像识别",
};

Section sectionOf(const Row& row) {
    if (isTitleBarCorners(row.field)) return Section::Borderless;
    switch (row.field) {
    case Field::WindowCorners: case Field::CornerDetails: case Field::WindowLayout: case Field::Toolbar: case Field::ShowZoomSlider: case Field::ZoomWithWindow:
    case Field::ShowZoom: case Field::ShowInfo: case Field::Theme:
        return Section::Layout;
    case Field::CanvasColor: case Field::CanvasBackground: case Field::Background: case Field::ImageShadow:
        return Section::Canvas;
    case Field::BorderlessBackground: case Field::BorderlessTitle: case Field::ShowBorderlessBottomBar:
        return Section::Borderless;
    case Field::Overview: case Field::ShowThumbnails: case Field::PinThumbnails: return Section::Navigation;
    case Field::AnimationBar: case Field::AnimationBarThumbnails: return Section::Animation;
    case Field::Wheel: case Field::WheelZoom: case Field::FreePan: case Field::DragSpeed: return Section::Zoom;
    case Field::Loop: case Field::BrowsePolicy: return Section::Browsing;
    case Field::DefaultWebtoon: case Field::CustomReadingWheel: case Field::ReadingWheel:
    case Field::ReadingDragSpeed: case Field::ReadingTools:
    case Field::ReadingDetection: case Field::ReadingScrollbar: case Field::ReadingReminder:
    case Field::RememberReading: case Field::DefaultReadingWidth: return Section::LongImageReading;
    case Field::EmbeddedIcc: case Field::DisplayIcc: case Field::ShowHdrButton: case Field::SrgbFallback: return Section::Color;
    case Field::Exif: case Field::AutoSaveRotate: case Field::RawDecode: case Field::Pixels: return Section::Decode;
    case Field::Formats: return Section::Formats;
    case Field::SoftwareRendering: return Section::Rendering;
    case Field::Cache: case Field::DiskCacheLimit: case Field::DiskCacheFolder: case Field::DiskCacheStatus: return Section::Cache;
    case Field::Memory: return Section::Memory;
    case Field::MenuStyle: case Field::MenuReset: return Section::MenuAppearance;
    case Field::MenuTool: return Section::MenuTools;
    case Field::MenuOther: return Section::MenuOther;
    case Field::MenuCopy: case Field::MenuFiles: case Field::MenuOutput: case Field::MenuTransforms: return Section::MenuItems;
    case Field::CompressionEnabled: case Field::CompressionPercent: case Field::CompressionLimit: return Section::Compression;
    case Field::DeleteMode: case Field::ConfirmDelete: return Section::FileActions;
    case Field::WallpaperMode: return Section::Output;
    case Field::AutoQr: case Field::VisionToolbar: case Field::VisionSetup: case Field::LivePhotoPlayback:
        return Section::ImageRecognition;
    case Field::MenuDiagnostics: case Field::DiagnosticFolder: case Field::DiagnosticGuide: case Field::CopyEnvironment:
        return Section::Diagnostics;
    case Field::Pin: case Field::Config: return Section::WindowConfiguration;
    case Field::Shortcut:
        switch (shortcutActions[row.shortcut].command) {
        case Open: case Options: case PastePicture: return Section::KeysOpen;
        case Previous: case Next: case FirstPicture: case LastPicture: case PageBack: case PageNext:
            return Section::KeysBrowse;
        case ZoomIn: case ZoomOut: case Fit: case Actual: case FitWidth: case LongImageReading: case WebtoonReading:
        case RotateLeft: case RotateRight: case FlipHorizontal: case FlipVertical: case CompareSdr: return Section::KeysView;
        case Borderless: case Fullscreen: case Pin: case ToggleThumbnails: case ShowOverview: case ImageInfo:
            return Section::KeysWindow;
        case ScanQr: case RecognizeText: case RecognizeRegion: return Section::KeysRecognition;
        default: return Section::KeysFile;
        }
    default: return Section::None;
    }
}

constexpr std::array baseRows{
    Row{Page::Advanced, Field::AutoQr, L"自动扫描二维码", L"图片显示后在本机扫描二维码。", true, &Preferences::qrAutoScan},
    Row{Page::Advanced, Field::VisionToolbar, L"显示识图图标", L"在画布右上角显示识图入口。", true, &Preferences::visionToolbar},
    Row{Page::Advanced, Field::VisionSetup, L"离线 OCR", L"配置 IppOCR 和识别语言。韩语等多语言选项需要 v0.2.0。", true},
    Row{Page::Advanced, Field::LivePhotoPlayback, L"实况图播放（测试）", L"打开实况图时自动播放一次，点击右上角 LIVE 可重播。", true, &Preferences::livePhotoPlayback},
    Row{Page::General, Field::Language, L"界面语言", L"选择查看器和设置使用的语言。", true},
    Row{Page::General, Field::SystemDefaults, L"设为 Windows 默认图片查看器", L"在 Windows 设置中选择 IppView，也可以切换回其他应用。", true},
    Row{Page::Appearance, Field::Theme, L"应用主题", L"立即切换查看器与设置窗口的配色。", true},
    Row{Page::Appearance, Field::WindowCorners, L"窗口边角", L"为未单独设置的窗口选择默认边角。", true},
    Row{Page::Appearance, Field::CornerDetails, L"按窗口设置边角", L"单独调整窗口、浮窗和右键菜单。", true},
    Row{Page::Appearance, Field::WindowLayout, L"窗口布局", L"切换工具按钮与图片信息的排列方式。", true},
    Row{Page::Appearance, Field::ShowZoomSlider, L"显示缩放滑条", L"在底栏的缩小和放大按钮之间显示滑条。", true, &Preferences::showZoomSlider},
    Row{Page::Appearance, Field::ZoomWithWindow, L"图片随窗口缩放", L"调整窗口大小时，手动缩放和实际大小也按画布比例变化。", true, &Preferences::zoomWithWindow},
    Row{Page::Appearance, Field::ShowZoom, L"显示缩放比例", L"显示在底栏右侧，百分比相对原图。", true, &Preferences::showZoom},
    Row{Page::Appearance, Field::CanvasColor, L"画布底色", L"设置图片周围的纯色背景。", true},
    Row{Page::Appearance, Field::CanvasBackground, L"画布背景", L"选择整片画布使用纯色或棋盘格。", true},
    Row{Page::Appearance, Field::Background, L"图片透明区域背景", L"画布为纯色时，透明像素可单独显示棋盘格。", true},
    Row{Page::Appearance, Field::BorderlessBackground, L"无边框窗口背景", L"默认透明，也可选择纯色或棋盘格。", true},
    Row{Page::Appearance, Field::ImageShadow, L"图片阴影", L"在图片边缘外侧绘制阴影。", true, &Preferences::imageShadow},
    Row{Page::Appearance, Field::ShowInfo, L"显示图片尺寸与文件大小", L"显示在底栏左侧。", true, &Preferences::showImageInfo},
    Row{Page::Browsing, Field::Wheel, L"鼠标滚轮", L"Ctrl + 滚轮始终缩放，适应宽度模式下可滚动长图。", true},
    Row{Page::Browsing, Field::Loop, L"循环浏览", L"从最后一张继续到第一张，也可以反向循环。", true, &Preferences::loop},
    Row{Page::Appearance, Field::Overview, L"导航器模式", L"自动模式在图片有一部分超出画布时显示。", true},
    Row{Page::Image, Field::Exif, L"自动校正 EXIF 方向", L"按拍摄方向显示，也适用于当前打开的图片。", true, &Preferences::autoExif},
    Row{Page::Image, Field::EmbeddedIcc, L"使用图片色彩配置", L"读取嵌入的 ICC 和色域信息。", true, &Preferences::embeddedIcc},
    Row{Page::Image, Field::DisplayIcc, L"使用显示器 ICC", L"按窗口所在屏幕的 Windows 色彩配置校正画面。", true, &Preferences::displayIcc},
    Row{Page::Image, Field::ShowHdrButton, L"显示 HDR 按钮", L"在画布右上角切换 HDR。每张图片默认以 SDR 显示。", true, &Preferences::showHdrButton},
    Row{Page::Image, Field::SrgbFallback, L"使用内置 sRGB 回退", L"没有可用的图片 ICC 时，按 sRGB 解释普通 RGB 像素。", true, &Preferences::srgbFallback},
#if defined(IPPVIEW_SYSTEM_CODECS) && defined(IPPVIEW_EXTENDED_CODECS)
    Row{Page::Image, Field::RawDecode, L"RAW 显示方式", L"无法确认完整像素时会标明预览来源。", true},
#endif
    Row{Page::Image, Field::Pixels, L"缩放插值", L"需要查看像素边缘时可切换到逐像素显示。", true},
    Row{Page::Image, Field::Formats, L"支持的图片格式与文件关联", L"选择关联格式，查看 Windows 当前的默认应用。", true},
    Row{Page::Performance, Field::Memory, L"当前进程私有提交量", L"对应任务管理器「详细信息」中的提交大小。", true},
    Row{Page::Advanced, Field::MenuDiagnostics, L"菜单诊断日志", L"记录菜单展开、绘制和系统环境，便于排查二级菜单问题。", true, &Preferences::menuDiagnostics},
    Row{Page::Advanced, Field::DiagnosticFolder, L"诊断日志目录", L"复现问题后，在这里找到菜单日志。", true},
    Row{Page::Advanced, Field::DiagnosticGuide, L"诊断日志收集方法",
        L"1. 打开「菜单诊断日志」，回到图片窗口复现问题。例如右键后，把鼠标停在带箭头的菜单项上。\n"
        L"2. 按 Esc 关闭菜单。回到此页关闭日志，再点击「打开目录」。\n"
        L"3. 发送最新修改的 menu.log 或 menu-进程号.log，并附上发生时间和触发问题的菜单项。\n"
        L"日志默认关闭，记录系统环境和菜单事件，不包含图片内容、文件名或路径。", false},
    Row{Page::Advanced, Field::CopyEnvironment, L"复制环境信息", L"复制 Windows、主题、阴影、字体平滑和 DPI 信息。", true},
    Row{Page::Advanced, Field::Pin, L"查看器置顶", L"让主查看器保持在其他普通窗口上方。", true, &Preferences::pinned},
    Row{Page::Advanced, Field::Config, L"配置目录", L"查看自动保存的 settings.json 文件。", true},
    Row{Page::About, Field::About, L"IppView 图片查看器",
        L"IppView 是一款开源图片查看器，界面简洁现代。Ipp 取自 image、photo 和 picture 的首字母。", false},
    Row{Page::Browsing, Field::WheelZoom, L"滚轮缩放步进", L"每滚一格的缩放比例，也适用于 Ctrl + 滚轮。", true},
    Row{Page::Browsing, Field::FreePan, L"允许越界拖动", L"可把图片边缘拖入画布，露出周围背景。", true, &Preferences::freePan},
    Row{Page::Appearance, Field::Toolbar, L"工具栏模式", L"覆盖模式在鼠标移近画布底部时显示半透明工具栏。", true},
    Row{Page::ContextMenu, Field::MenuStyle, L"右键菜单风格", L"更改后立即生效。", true},
    Row{Page::ContextMenu, Field::MenuCopy, L"复制", L"复制图片、原文件、文件名、路径与分辨率。", true, &Preferences::menuCopy},
    Row{Page::ContextMenu, Field::MenuFiles, L"文件", L"重命名、另存原文件、定位、打开方式与删除。", true, &Preferences::menuFiles},
    Row{Page::ContextMenu, Field::MenuOutput, L"输出", L"导出当前图像、打印与设置桌面壁纸。", true, &Preferences::menuOutput},
    Row{Page::ContextMenu, Field::MenuTransforms, L"查看与变换", L"缩放、旋转、翻转与 TIFF 翻页。", true, &Preferences::menuTransforms},
    Row{Page::ContextMenu, Field::CompressionEnabled, L"在“更多”中显示“压缩图片…”",
        L"另存为 JPEG 副本，保留原文件。必要时会降低分辨率。", true, &Preferences::compressionEnabled},
    Row{Page::ContextMenu, Field::CompressionPercent, L"压缩后占原文件大小的百分比",
        L"例如，设为 70% 时，10 MB 的文件会压缩到 7 MB 以内。", true},
    Row{Page::ContextMenu, Field::CompressionLimit, L"目标大小上限（MB）",
        L"两项都设置时取较小值。两项均不限时，副本仍须小于原文件。", true},
    Row{Page::ContextMenu, Field::DeleteMode, L"删除方式", L"适用于右键菜单与 Delete。永久删除时会再次确认。", true},
    Row{Page::ContextMenu, Field::ConfirmDelete, L"移到回收站前确认", L"删除前显示文件名，等待确认。", true, &Preferences::confirmDelete},
    Row{Page::ContextMenu, Field::WallpaperMode, L"壁纸显示方式", L"填充铺满桌面，适应会保留完整画面。", true},
#ifdef IPPVIEW_STREAM_CODECS
    Row{Page::Performance, Field::Cache, L"图片缓存方式", L"复用 JPEG、PNG 等图片的首屏和已解码的缩放区域。", true},
    Row{Page::Performance, Field::DiskCacheLimit, L"磁盘缓存上限", L"空间不足时自动移除较少使用的缓存。", true},
    Row{Page::Performance, Field::DiskCacheFolder, L"磁盘缓存目录", L"缓存目录", true},
    Row{Page::Performance, Field::DiskCacheStatus, L"磁盘缓存占用", L"优先使用空间充足、读写快的本地 SSD。分区在同一物理盘时会共享带宽。", true},
    Row{Page::Performance, Field::SoftwareRendering, L"软件渲染（WARP）", L"下次启动生效。用 CPU 绘制画布，内存和速度表现依窗口大小而异。", true, &Preferences::softwareRendering},
#endif
    Row{Page::Appearance, Field::BorderlessTitle, L"无边框标题栏", L"靠近顶部淡入，离开淡出。上方空间不足时移入画布。", true},
    Row{Page::Appearance, Field::AnimationBar, L"动图控制栏位置", L"自由模式可拖动控制栏空白处，位置会自动保存。", true},
    Row{Page::Appearance, Field::AnimationBarThumbnails, L"动图控制栏与目录缩略图", L"控制栏固定下方时，可放在缩略图带上方或与它重叠。", true},
    Row{Page::Browsing, Field::BrowsePolicy, L"连续翻图策略", L"逐张先显示预览，快速跳转优先最新请求。", true},
    Row{Page::Browsing, Field::DefaultWebtoon, L"默认开启条漫连续阅读", L"打开图片时，从当前页连续阅读文件夹或压缩包里的图片。", true, &Preferences::defaultWebtoon},
    Row{Page::Browsing, Field::ReadingDetection, L"长图检测", L"打开需要纵向滚动的长图时，可以先提示或直接进入阅读。", true},
    Row{Page::Browsing, Field::ReadingReminder, L"长图检测气泡", L"检测到长图时在图标旁显示可点击的提醒。", true, &Preferences::readingReminder},
    Row{Page::Browsing, Field::CustomReadingWheel, L"自定义长图滚轮速度", L"同时适用于条漫。关闭后恢复 1×，保留上次选择。", true, &Preferences::customReadingWheel},
    Row{Page::Browsing, Field::ReadingWheel, L"阅读滚轮速度", L"调整每格滚动距离。选择后自动开启自定义速度。", true},
    Row{Page::Browsing, Field::RememberReading, L"保存阅读进度", L"仅保存在本机。右键可删除长图或章节进度。", true, &Preferences::rememberReading},
    Row{Page::Browsing, Field::ReadingScrollbar, L"显示滚动条", L"在长图阅读时显示画布右侧的悬浮滚动条。", true, &Preferences::readingScrollbar},
    Row{Page::About, Field::ReleaseNotes, L"更新说明", L"", false},
    Row{Page::About, Field::GitHubReleases, L"版本与架构", L"", true},
    Row{Page::Appearance, Field::ShowThumbnails, L"显示目录缩略图带", L"在底栏上方显示缩略图。", true, &Preferences::showThumbnails},
    Row{Page::Appearance, Field::PinThumbnails, L"固定目录缩略图带", L"关闭后，鼠标靠近窗口底部时淡入，移开后淡出。", true, &Preferences::pinThumbnails},
    Row{Page::Browsing, Field::ReadingTools, L"识图与长图浮条", L"固定小浮条贴在标题栏下方。固定自动隐藏会先显示工具，再渐隐。自由拖动模式可抓住工具条左侧，收起时贴到最近的边缘。", true},
};

bool isMenuVisibility(const Row& row) {
    if (row.page != Page::ContextMenu || !row.toggle) return false;
    const auto section = sectionOf(row);
    return section == Section::MenuTools || section == Section::MenuItems || section == Section::MenuOther;
}

// Append controls to keep existing row IDs stable. Sections determine display order.
constexpr std::array additionalMenuRows{
    Row{Page::ContextMenu, Field::MenuTool, L"打开图片", L"", true, &Preferences::menuOpen},
    Row{Page::ContextMenu, Field::MenuTool, L"条漫连续阅读", L"未显示「查看与变换」时，作为独立菜单项。", true, &Preferences::menuWebtoonReading},
    Row{Page::ContextMenu, Field::MenuTool, L"从剪贴板打开", L"", true, &Preferences::menuPaste},
    Row{Page::ContextMenu, Field::MenuTool, L"图片信息", L"", true, &Preferences::menuImageInfo},
    Row{Page::ContextMenu, Field::MenuTool, L"对比图片", L"", true, &Preferences::menuCompare},
    Row{Page::ContextMenu, Field::MenuTool, L"挑图", L"", true, &Preferences::menuPick},
    Row{Page::ContextMenu, Field::MenuTool, L"识图", L"", true, &Preferences::menuVision},
    Row{Page::ContextMenu, Field::MenuTool, L"编辑图片", L"", true, &Preferences::menuEdit},
    Row{Page::ContextMenu, Field::MenuTool, L"RAW 显示方式", L"", true, &Preferences::menuRaw},
    Row{Page::ContextMenu, Field::MenuTool, L"输入压缩包密码", L"", true, &Preferences::menuArchiveUnlock},
    Row{Page::ContextMenu, Field::MenuTool, L"包内文件名编码", L"", true, &Preferences::menuArchiveEncoding},
    Row{Page::ContextMenu, Field::MenuOther, L"阅读进度", L"", true, &Preferences::menuReadingProgress},
    Row{Page::ContextMenu, Field::MenuOther, L"窗口", L"", true, &Preferences::menuWindow},
    Row{Page::ContextMenu, Field::MenuOther, L"导航器", L"", true, &Preferences::menuNavigator},
    Row{Page::ContextMenu, Field::MenuOther, L"目录缩略图带", L"", true, &Preferences::menuThumbnails},
    Row{Page::ContextMenu, Field::MenuOther, L"更多", L"压缩图片与切换同名 RAW / JPEG。", true, &Preferences::menuMore},
    Row{Page::ContextMenu, Field::MenuOther, L"上一页", L"图片无法显示时，仍可翻页。", true, &Preferences::menuPageBack},
    Row{Page::ContextMenu, Field::MenuOther, L"下一页", L"图片无法显示时，仍可翻页。", true, &Preferences::menuPageNext},
    Row{Page::ContextMenu, Field::MenuOther, L"主题", L"", true, &Preferences::menuTheme},
    Row{Page::ContextMenu, Field::MenuOther, L"退出", L"", true, &Preferences::menuExit},
    Row{Page::ContextMenu, Field::MenuReset, L"显示的菜单项", L"仅控制菜单显示。设置入口始终保留。", true},
};

constexpr std::array additionalBrowsingRows{
    Row{Page::Browsing, Field::DefaultReadingWidth, L"默认阅读宽度", L"长图和条漫开始阅读时使用的宽度。", true},
    Row{Page::Browsing, Field::DragSpeed, L"普通看图拖动速度", L"调整普通图片横向和纵向的拖动速度。", true},
    Row{Page::Browsing, Field::ReadingDragSpeed, L"阅读拖动速度", L"只调整长图和条漫的纵向拖动速度。", true},
};

constexpr std::array updateRows{
    Row{Page::About, Field::UpdateCheck, L"软件更新", L"从 GitHub 获取最新版本信息。", true},
    Row{Page::About, Field::AutoUpdate, L"自动检查更新", L"有新版本时提醒我。", true, &Preferences::autoUpdateCheck},
    Row{Page::About, Field::UpdatePackage, L"更新包", L"", true},
    Row{Page::About, Field::UpdateReminder, L"版本提醒", L"", true},
};

constexpr bool updateField(Field field) {
    return field >= Field::UpdateCheck && field <= Field::ReleaseNotes;
}

constexpr auto rows = [] {
    constexpr size_t menuStart = baseRows.size() + shortcutActions.size() + 1 + cornerKeys.size();
    constexpr size_t browsingStart = menuStart + additionalMenuRows.size();
    constexpr size_t updateStart = browsingStart + additionalBrowsingRows.size();
    std::array<Row, updateStart + updateRows.size() + 2> result{};
    std::ranges::copy(baseRows, result.begin());
    for (size_t i = 0; i < shortcutActions.size(); ++i)
        result[baseRows.size() + i] = {Page::Shortcuts, Field::Shortcut, shortcutActions[i].label, L"", true, nullptr, i};
    constexpr size_t back = baseRows.size() + shortcutActions.size();
    result[back] = {Page::Appearance, Field::CornersBack, L"返回外观", L"", true};
    for (size_t i = 0; i < cornerKeys.size(); ++i) {
        const auto field = static_cast<Field>(static_cast<int>(Field::CornerOverrideFirst) + i);
        result[back + 1 + i] = {Page::Appearance, field, cornerTargetLabels[i],
            isTitleBarCorners(field) ? L"无边框标题浮窗在窗口上方或内部时均生效。" : L"", true};
    }
    std::ranges::copy(additionalMenuRows, result.begin() + menuStart);
    std::ranges::copy(additionalBrowsingRows, result.begin() + browsingStart);
    std::ranges::copy(updateRows, result.begin() + updateStart);
    result[updateStart + updateRows.size()] = {Page::Appearance, Field::ShowBorderlessBottomBar, L"显示无边框底部工具栏",
        L"鼠标移到图片下沿时显示。关闭后始终隐藏。", true, &Preferences::showBorderlessBottomBar};
    result.back() = {Page::Image, Field::AutoSaveRotate, L"旋转图片后自动保存",
        L"旋转本地静图后自动写入原文件（支持 PNG、JPEG、BMP）。", true, &Preferences::autoSaveRotate};
    return result;
}();
static_assert(rowBase + rows.size() <= associationSelect);
constexpr size_t cornerDetailsRow = std::ranges::find(rows, Field::CornerDetails, &Row::field) - rows.begin();
constexpr size_t readingWidthRow = std::ranges::find(rows, Field::DefaultReadingWidth, &Row::field) - rows.begin();
constexpr size_t notesRow = std::ranges::find(rows, Field::ReleaseNotes, &Row::field) - rows.begin();
constexpr size_t checkRow = std::ranges::find(rows, Field::UpdateCheck, &Row::field) - rows.begin();
constexpr size_t packageRow = std::ranges::find(rows, Field::UpdatePackage, &Row::field) - rows.begin();

std::wstring executableVersion() {
    std::wstring path(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!length || length >= path.size()) return L"版本未知";
    const DWORD bytes = GetFileVersionInfoSizeW(path.c_str(), nullptr);
    std::vector<BYTE> data(bytes);
    if (!bytes || !GetFileVersionInfoW(path.c_str(), 0, bytes, data.data())) return L"版本未知";
    void* info{};
    UINT size{};
    if (VerQueryValueW(data.data(), L"\\StringFileInfo\\040904B0\\ProductVersion", &info, &size) && size > 1)
        return static_cast<const wchar_t*>(info);
    if (!VerQueryValueW(data.data(), L"\\", &info, &size) || size < sizeof(VS_FIXEDFILEINFO))
        return L"版本未知";
    const auto& file = *static_cast<const VS_FIXEDFILEINFO*>(info);
    return std::to_wstring(HIWORD(file.dwFileVersionMS)) + L"." + std::to_wstring(LOWORD(file.dwFileVersionMS)) +
           L"." + std::to_wstring(HIWORD(file.dwFileVersionLS)) + L"." + std::to_wstring(LOWORD(file.dwFileVersionLS));
}

using Colors = SettingsPalette;

void fill(HDC dc, RECT box, COLORREF color) {
    HBRUSH brush = CreateSolidBrush(color);
    FillRect(dc, &box, brush);
    DeleteObject(brush);
}

void rounded(HDC dc, RECT box, int radius, COLORREF background, COLORREF border) {
    roundChrome(dc, box, radius, background, border);
}

void text(HDC dc, HFONT font, COLORREF color, std::wstring_view value, RECT box, UINT flags) {
    value = translate(value);
    const auto oldFont = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, color);
    DrawTextW(dc, value.data(), static_cast<int>(value.size()), &box, flags | DT_NOPREFIX);
    SelectObject(dc, oldFont);
}

// Left-aligned labels keep the same glyphs across widths until they need ellipsis.
// Pack only their text strips into one page-local DIB, capped at 1024 x 512 pixels.
struct LabelCache {
    struct Entry {
        HFONT font;
        COLORREF ink, background;
        std::wstring text;
        RECT source;
    };
    ChromeSurface surface;
    std::vector<Entry> entries;
    int x{}, y{}, nextLine{};

    void clear() {
        entries.clear();
        surface.clear();
        x = y = nextLine = 0;
    }

    bool draw(HDC dc, HFONT font, RECT box, std::wstring_view value, COLORREF ink, COLORREF background, int margin) {
        const int width = box.right - box.left, height = box.bottom - box.top;
        const auto copy = [&](RECT src) {
            const int w = src.right - src.left;
            return w <= width && BitBlt(dc, box.left, box.top, w, height, surface.dc, src.left, src.top, SRCCOPY);
        };
        for (const auto& entry : entries) {
            if (entry.font == font && entry.ink == ink && entry.background == background &&
                entry.source.bottom - entry.source.top == height && entry.text == value)
                return copy(entry.source);
        }
        if (value.size() > 96 || height > 128) return false;
        SIZE size{};
        const auto old = SelectObject(dc, font);
        const bool measured = GetTextExtentPoint32W(dc, value.data(), static_cast<int>(value.size()), &size) != FALSE;
        SelectObject(dc, old);
        // Leave room for differences between GDI metrics and DirectWrite. Tight boxes
        // always use the original renderer at their actual width.
        const int w = size.cx + margin;
        if (!measured || w > width || w > 1024 || (!surface.dc && !surface.resize(dc, 1024, 512))) return false;
        if (x + w > surface.width) { x = 0; y = nextLine; }
        if (y + height > surface.height) return false;
        const RECT src{x, y, x + w, y + height};
        fill(surface.dc, src, background);
        drawUiTextOnSurface(surface.dc, font, src, value, ink, background, DT_LEFT);
        entries.push_back({font, ink, background, std::wstring(value), src});
        x += w;
        nextLine = std::max(nextLine, y + height);
        return copy(src);
    }
};

std::wstring folded(std::wstring_view value) {
    std::wstring result(value);
    for (auto& ch : result) ch = static_cast<wchar_t>(std::towlower(ch));
    return result;
}

} // namespace

struct SettingsWindow::Impl {
    Preferences& prefs;
    const std::filesystem::path& path;
    std::function<void()> changed;
    std::function<void(UpdateAction, HWND)> updateHandler;
    UpdateView updateView;
    HWND window{}, search{}, reset{}, scrollbar{}, contentFace{};
    HWND widthEdit{};
    ReadingWidth displayedWidth{};
    Language displayedLanguage{};
    struct SyncCounts {
        unsigned callbacks{}, passes{}, layouts{}, actionWrites{}, widthWrites{};
    } counts;
    HWND returnFocus{}, fallbackFocus{};
    HWND choices{}, choiceList{}, choiceAnchor{};
    Field choiceField{};
    int checkedChoice{}, hotChoice{-1};
    std::array<HWND, categories.size()> nav{};
    std::array<HWND, rows.size()> actions{};
    std::array<COLORREF, 16> customColors{};
    HFONT font{}, heading{}, rowTitle{}, groupTitle{};
    LabelCache labelCache;
    HBRUSH editBrush{};
    Colors colors = lightSettings;
    bool dark{}, highContrast{}, saveFailed{};
    bool buffered{};
    HWND hovered{};
    Page active = Page::General;
    bool editingCorners{};
    UINT dpi = 96;
    int offset{}, limit{};
    struct ScrollDrag { int grab, trackTop, travel, lastY; };
    std::optional<ScrollDrag> scrollbarDrag;
    bool scrollDragQueued{};
    bool contentRedrawQueued{};
    int dragOffset{};
    std::wstring query;
    std::vector<size_t> visible;
    struct RowGroup { Section section; size_t first, end; };
    std::vector<RowGroup> groups;
    std::vector<size_t> rowGroups;
    struct RowGeometry { int top, height; };
    std::vector<RowGeometry> rowGeometry;
    SIZE layoutSize{};
    bool hasWrappedRows{};
    int rowsHeight{};
    std::wstring memory;
    struct AssociationItem {
        FileAssociation format;
        HWND control{};
        bool selected{};
    };
    struct AssociationGroup {
        RECT header{}, card{};
        size_t count{};
    };
    std::vector<AssociationItem> associationItems;
    std::vector<size_t> visibleAssociations;
    std::vector<RECT> associationCells;
    std::array<AssociationGroup, formatGroups.size()> associationGroups{};
    std::array<HWND, 4> associationActions{};
    std::wstring associationNote;
    bool environmentCopied{};
    bool formatsExpanded{};

    Impl(Preferences& preferences, const std::filesystem::path& config, std::function<void()> callback)
        : prefs(preferences), path(config), changed(std::move(callback)) {}
    ~Impl() { if (window) DestroyWindow(window); }

    void close() {
        const HWND closing = window;
        const HWND owner = GetWindow(closing, GW_OWNER);
        const bool restore = foregroundOrActiveWindow() == closing && owner &&
                             IsWindowVisible(owner) && IsWindowEnabled(owner) && !IsIconic(owner);
        HWND focus = returnFocus;
        if (!IsWindow(focus) || !IsWindowVisible(focus) || !IsWindowEnabled(focus)) focus = fallbackFocus;
        // Destroying the active window first can leave the viewer without keyboard focus.
        if (restore) SetActiveWindow(owner);
        DestroyWindow(closing);
        if (restore && foregroundOrActiveWindow() == owner && (focus == owner || IsChild(owner, focus)))
            SetFocus(focus);
    }

    int dip(int value) const { return MulDiv(value, dpi, 96); }
    RECT client() const { RECT r{}; GetClientRect(window, &r); return r; }
    int left() const { return dip(220); }
    int top() const { return dip(88); }
    int step() const { return dip(64); }
    bool showingFormats() const { return active == Page::Image && formatsExpanded; }
    int bottom() const { return client().bottom - dip(showingFormats() ? 99 : 62); }
    int groupSpace() const { return dip(40); }
    int rowHeightTotal() const { return rowsHeight; }
    int formatSummaryY() const { return rowHeightTotal() + dip(9); }
    bool previewTiles(Field field) const {
        return !highContrast && (field == Field::WindowLayout || field == Field::MenuStyle);
    }
    int actionWidth(Field field) const {
        if (previewTiles(field)) return dip(2 * ui::previewTileWidth + ui::previewTileGap);
        if (uiLanguage() == Language::English && (field == Field::GitHubReleases || field == Field::UpdateCheck || field == Field::UpdatePackage ||
                                                  field == Field::UpdateReminder)) return dip(158);
        return dip(field == Field::Shortcut ? 224 : isChoice(field) ? 172 :
                   uiLanguage() == Language::English && field == Field::SystemDefaults ? 165 : 130);
    }
    COLORREF sidebar() const {
        return highContrast ? colors.surface : colors.sidebar;
    }
    RECT bounds(size_t position) const {
        const auto& row = rowGeometry[position];
        const LONG y = top() + row.top - offset;
        return {left(), y, client().right - dip(32), y + row.height};
    }

    LONG rowTextReserve(const Row& row) const {
        if (row.field == Field::DefaultReadingWidth && widthInput()) return actionWidth(row.field) + dip(128);
        return row.actionable ? actionWidth(row.field) + dip(32) : dip(16);
    }

    bool wrapsDescription(Field field) const {
        if (field == Field::GitHubReleases || field == Field::UpdateReminder) return false;
        if (updateField(field)) return true;
        return uiLanguage() == Language::English || field == Field::DiagnosticGuide || field == Field::ReadingTools ||
               field == Field::MenuTool || field == Field::MenuOther || field == Field::MenuReset ||
               field == Field::CompressionEnabled || field == Field::CompressionPercent || field == Field::CompressionLimit ||
               field == Field::DiskCacheStatus || field == Field::DefaultReadingWidth || field == Field::About;
    }

    void measureRows(const RECT& rc) {
        rowGeometry.clear();
        rowGeometry.reserve(visible.size());
        rowsHeight = 0;
        hasWrappedRows = false;
        const HDC dc = GetDC(window);
        const auto previous = dc ? SelectObject(dc, font) : nullptr;
        for (size_t position = 0; position < visible.size(); ++position) {
            const auto& row = rows[visible[position]];
            if (!rowGroups.empty() && position == groups[rowGroups[position]].first) rowsHeight += groupSpace();
            int height = row.description[0] || row.field == Field::UpdatePackage || row.field == Field::ReleaseNotes
                ? step() : dip(52);
            if (previewTiles(row.field)) height = std::max(height, dip(ui::previewTileHeight + 16));
            const bool wraps = row.field != Field::Shortcut && wrapsDescription(row.field);
            hasWrappedRows |= wraps;
            if (dc && wraps) {
                const std::wstring details(translate(description(row)));
                const LONG width = std::max(1L, rc.right - dip(32) - left() - dip(17) - rowTextReserve(row));
                RECT measured{0, 0, width, 0};
                if (!details.empty())
                    DrawTextW(dc, details.c_str(), static_cast<int>(details.size()), &measured,
                              DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
                if (row.field == Field::ReleaseNotes) {
                    TEXTMETRICW metrics{};
                    if (GetTextMetricsW(dc, &metrics)) measured.bottom = std::min(measured.bottom, 2 * metrics.tmHeight);
                }
                height = std::max(height, dip(32) + static_cast<int>(measured.bottom) +
                    dip(progressBar(row.field) ? 21 : 10));
            }
            rowGeometry.push_back({rowsHeight, height});
            rowsHeight += height;
        }
        if (dc) {
            if (previous) SelectObject(dc, previous);
            ReleaseDC(window, dc);
        }
    }

    RECT contentBounds() const { return {left() - 1, top(), client().right - dip(24), bottom()}; }

    RECT scrollBounds() const {
        const LONG right = client().right;
        return {right - dip(21), top(), right - dip(6), bottom()};
    }

    RECT faceBounds() const {
        RECT box = contentBounds();
        if (!highContrast && limit) box.right = scrollBounds().right;
        return box;
    }

    struct ScrollGeometry { int line, length, travel, thumbTop; };

    ScrollGeometry scrollGeometry() const {
        const auto box = scrollBounds();
        const int height = std::max(0L, box.bottom - box.top);
        SCROLLBARINFO info{sizeof(SCROLLBARINFO)};
        GetScrollBarInfo(scrollbar, OBJID_CLIENT, &info);
        const int systemLine = info.dxyLineButton > 0 ? info.dxyLineButton : dip(17);
        const int line = std::min(systemLine, height / 2);
        const int track = height - 2 * line;
        const int length = std::clamp(MulDiv(track, height, std::max(1, height + limit)), std::min(dip(8), track), track);
        const int travel = track - length;
        return {line, length, travel, line + (limit ? MulDiv(offset, travel, limit) : 0)};
    }

    void layoutContentFace() {
        if (!contentFace) return;
        const RECT box = faceBounds();
        // Paint in the parent window's redirection surface using ordinary child coordinates.
        SetWindowPos(contentFace, HWND_TOP, box.left, box.top, box.right - box.left, box.bottom - box.top,
                     SWP_NOACTIVATE | SWP_NOREDRAW);
        // The native edit paints its own text, selection and caret above the scrolling surface.
        SetWindowPos(widthEdit, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOREDRAW);
    }

    RECT rowButtonBounds(RECT card, Field field) const {
        const auto height = dip(previewTiles(field) ? ui::previewTileHeight : ui::button);
        const LONG y = card.top + (card.bottom - card.top - height) / 2;
        const LONG right = card.right - dip(16);
        return {right - actionWidth(field), y, right, y + height};
    }

    RECT widthEditFrame(RECT button) const {
        return {button.left - dip(96), button.top, button.left - dip(8), button.bottom};
    }

    const ReadingWidthInput* widthInput() const {
        for (const auto& input : readingWidthInputs)
            if (input.mode == prefs.readingWidth) return &input;
        return nullptr;
    }

    void syncWidthEdit() {
        const auto* input = widthInput();
        if (!input) return;
        const auto value = std::to_wstring(prefs.*input->member);
        wchar_t current[18]{};
        GetWindowTextW(widthEdit, current, static_cast<int>(std::size(current)));
        if (value != current && SetWindowTextW(widthEdit, value.c_str())) ++counts.widthWrites;
    }

    unsigned widthNumber(unsigned maximum) const {
        // Pasting can bypass ES_NUMBER. Reject partial parses and check the bound after each digit.
        wchar_t digits[18]{};
        const int length = GetWindowTextW(widthEdit, digits, static_cast<int>(std::size(digits)));
        if (length > 16) return 0;
        unsigned number{};
        for (int i = 0; i < length; ++i) {
            if (digits[i] < L'0' || digits[i] > L'9') return 0;
            number = number * 10 + (digits[i] - L'0');
            if (number > maximum) return 0;
        }
        return number;
    }

    void commitWidthEdit(bool enter) {
        const auto* input = widthInput();
        if (!input || displayedWidth != input->mode) return;
        const unsigned number = widthNumber(input->maximum);
        if (!number && enter) {
            MessageBeep(MB_ICONWARNING);
            SendMessageW(widthEdit, EM_SETSEL, 0, -1);
            return;
        }
        auto& stored = prefs.*input->member;
        if (number && stored != number) {
            stored = number;
            apply();
        }
        syncWidthEdit();
        if (enter) SetFocus(actions[readingWidthRow]);
    }

    bool drawsOnContent(HWND control) const {
        const int id = GetDlgCtrlID(control);
        return contentFace && ((id >= rowBase && id < rowBase + static_cast<int>(rows.size())) || id >= associationBase);
    }

    void invalidateButton(HWND control) {
        if (drawsOnContent(control)) invalidateContent();
        else InvalidateRect(control, nullptr, FALSE);
    }

    void invalidateContent() {
        // Initial layout is painted in full by showPreparedToolWindow.
        if (!contentFace || contentRedrawQueued || !IsWindowVisible(window)) return;
        contentRedrawQueued = PostMessageW(window, contentRedrawMessage, 0, 0) != FALSE;
        if (!contentRedrawQueued) InvalidateRect(contentFace, nullptr, FALSE);
    }

    void releaseDrawing() {
        labelCache.clear();
        for (HFONT f : {font, heading, rowTitle, groupTitle}) if (f) DeleteObject(f);
        font = heading = rowTitle = groupTitle = nullptr;
        if (editBrush) DeleteObject(editBrush);
        editBrush = nullptr;
    }

    void setDpi() {
        dpi = windowDpi(window);
        releaseDrawing();
        font = createUiFont(dip(ui::body));
        rowTitle = createUiFont(dip(ui::body));
        heading = createUiFont(dip(ui::pageTitle), UiWeight::Semibold);
        groupTitle = createUiFont(dip(ui::heading), UiWeight::Semibold);
        editBrush = CreateSolidBrush(colors.card);
        SendMessageW(search, WM_SETFONT, reinterpret_cast<WPARAM>(font), FALSE);
        SendMessageW(widthEdit, WM_SETFONT, reinterpret_cast<WPARAM>(font), FALSE);
        SendMessageW(search, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(dip(9), dip(7)));
    }

    void refreshMemory() {
        PROCESS_MEMORY_COUNTERS_EX counters{};
        counters.cb = sizeof(counters);
        if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters))) {
            wchar_t amount[40]{};
            swprintf_s(amount, L"%.1f MiB", static_cast<double>(counters.PrivateUsage) / (1024 * 1024));
            memory = amount;
        } else memory = tr(L"暂不可用");
    }

    bool progressBar(Field field) const {
        return field == Field::DiskCacheStatus ||
               (field == Field::UpdatePackage && updateView.phase == UpdatePhase::Downloading);
    }

    bool showUpdateRow(Field field) const {
        const auto phase = updateView.phase;
        const bool package = phase == UpdatePhase::Available || phase == UpdatePhase::Downloading ||
                             phase == UpdatePhase::Ready || phase == UpdatePhase::Applying;
        if (field == Field::UpdatePackage) return package;
        if (field == Field::UpdateReminder) return phase == UpdatePhase::Available;
        if (field == Field::ReleaseNotes) return package && !updateView.notes.empty();
        return true;
    }

    bool canCheck() const {
        const auto phase = updateView.phase;
        return phase != UpdatePhase::Checking && phase != UpdatePhase::Downloading &&
               phase != UpdatePhase::Applying && phase != UpdatePhase::Ready;
    }

    std::wstring updateStatus() const {
        if (!updateView.message.empty()) return updateView.message;
        switch (updateView.phase) {
        case UpdatePhase::Idle: return tr(rows[checkRow].description);
        case UpdatePhase::Checking: return tr(L"正在检查…");
        case UpdatePhase::Error: return tr(L"暂不可用");
        case UpdatePhase::Current: return std::wstring(tr(L"已是最新版本")) +
            (updateView.version.empty() ? L"" : L" · " + updateView.version);
        default: return std::wstring(tr(L"最新版本")) + L" · " + updateView.version;
        }
    }

    std::wstring packageStatus() const {
        std::wstring status;
        switch (updateView.phase) {
        case UpdatePhase::Downloading:
            status = std::wstring(tr(L"正在下载")) + L" " + std::to_wstring(std::min(100u, updateView.progress)) + L"%";
            break;
        case UpdatePhase::Ready: status = tr(L"下载完成"); break;
        case UpdatePhase::Applying: status = tr(L"正在更新…"); break;
        default: status = updateView.portable ? L"ZIP · x64" : L"EXE · x64"; break;
        }
        if (updateView.bytes) {
            wchar_t size[40]{};
            swprintf_s(size, L" · %.1f MiB", static_cast<double>(updateView.bytes) / (1024 * 1024));
            status += size;
        }
        return status;
    }

    std::wstring value(const Row& row) const { return std::wstring(translate(rawValue(row))); }

    std::wstring rawValue(const Row& row) const {
        if (row.toggle) return prefs.*row.toggle ? tr(L"开") : tr(L"关");
        switch (row.field) {
        case Field::MenuReset: return tr(L"全部显示");
        case Field::VisionSetup: return tr(L"配置");
        case Field::SystemDefaults: return tr(L"打开系统设置");
        case Field::CanvasColor: {
            if (!prefs.canvasColor) return canvasColorLabels[0];
            const COLORREF color = *prefs.canvasColor;
            wchar_t hex[8]{};
            swprintf_s(hex, L"#%02X%02X%02X", static_cast<unsigned>(GetRValue(color)),
                       static_cast<unsigned>(GetGValue(color)), static_cast<unsigned>(GetBValue(color)));
            return hex;
        }
        case Field::Formats:
            return showingFormats() ? tr(L"收起") : std::to_wstring(supportedImageExtensions().size()) + tr(L" 种 · 展开");
        case Field::Shortcut: {
            const auto label = shortcutLabel(prefs.shortcuts, row.shortcut);
            return label.empty() ? tr(L"未设置") : label;
        }
        case Field::CornerDetails: return tr(L"打开");
        case Field::CornersBack: return tr(L"返回");
        case Field::DiskCacheFolder: return tr(L"选择目录");
        case Field::WheelZoom: return std::to_wstring(prefs.wheelZoomPercent) + tr(L"% / 格");
        case Field::Overview:
            for (const auto& option : navigatorOptions) if (option.mode == prefs.navigator) return option.label;
            return {};
        case Field::GitHubReleases: return tr(L"GitHub 发布页");
        case Field::UpdateCheck: return tr(L"检查更新");
        case Field::UpdatePackage:
            if (updateView.phase == UpdatePhase::Downloading) return tr(L"取消下载");
            if (updateView.phase == UpdatePhase::Applying) return tr(L"正在更新…");
            if (updateView.phase == UpdatePhase::Ready) return updateView.portable ? tr(L"更新并重启") : tr(L"安装更新");
            return tr(L"下载更新");
        case Field::UpdateReminder: return updateView.skipped ? tr(L"恢复提醒") : tr(L"跳过此版本");
        case Field::Memory: return tr(L"刷新");
        case Field::Config: case Field::DiagnosticFolder: case Field::DiskCacheStatus: return tr(L"打开目录");
        case Field::CopyEnvironment: return environmentCopied ? tr(L"已复制") : tr(L"复制");
        default:
            const auto labels = choiceLabels(row.field);
            if (labels.empty()) return {};
            const auto selected = static_cast<size_t>(currentChoice(row.field));
            return selected < labels.size() ? labels[selected] : L"";
        }
    }
    std::wstring description(const Row& row) const {
        if (row.field == Field::UpdateCheck) return updateStatus();
        if (row.field == Field::UpdatePackage) return packageStatus();
        if (row.field == Field::ReleaseNotes) return updateView.notes;
        if (row.field == Field::DefaultReadingWidth) {
            if (const auto* input = widthInput())
                return L"1–" + std::to_wstring(input->maximum) +
                    (input->mode == ReadingWidth::Pixels ? L" px" : L"%") + L" · " + tr(L"按 Enter 应用");
        }
        if (row.field == Field::GitHubReleases) {
            static const auto build = executableVersion() + (editionDefaultCorners() == WindowCorners::Rounded ? L" · Win11" : L" · Win10") + L" · x64";
            return build;
        }
        if (row.field == Field::Memory) return memory + L" · " + tr(row.description);
        if (row.field == Field::Cache && prefs.cache == CacheMode::Memory)
            return tr(L"在内存预算内保留像素，大图按需从原文件补图。");
        if (row.field == Field::Cache && prefs.cache == CacheMode::Disabled)
            return tr(L"大 PNG 按需从原文件补图。");
        if (row.field == Field::Cache) return tr(row.description);
        if (row.field == Field::DiskCacheFolder) return cacheOptions().directory.native();
        if (row.field == Field::DiskCacheStatus) {
            const auto used = std::to_wstring((cacheUsage() + diskCacheMiB - 1) / diskCacheMiB);
            return used + L" MiB / " + diskCapacityLabels[diskCapacityIndex()] + L"\n" + tr(row.description);
        }
        return row.description;
    }

    size_t diskCapacityIndex() const {
        const auto it = std::ranges::find(diskCacheLimits, prefs.diskCacheCapacityMiB);
        return it == diskCacheLimits.end() ? 2 : static_cast<size_t>(it - diskCacheLimits.begin());
    }

    DiskCacheOptions cacheOptions() const {
        return diskCacheOptions(prefs.diskCacheFolder, path, prefs.diskCacheCapacityMiB);
    }

    mutable DiskCacheOptions measuredCache;
    mutable ULONGLONG cacheMeasuredAt{};
    mutable std::uint64_t measuredCacheBytes{};

    std::uint64_t cacheUsage() const {
        const auto options = cacheOptions();
        const auto now = GetTickCount64();
        if (options != measuredCache || now - cacheMeasuredAt >= 1500) {
            measuredCache = options;
            measuredCacheBytes = diskCacheSize(options);
            cacheMeasuredAt = now;
        }
        return measuredCacheBytes;
    }

    void pickCacheFolder() {
        Microsoft::WRL::ComPtr<IFileDialog> picker;
        if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&picker)))) return;
        FILEOPENDIALOGOPTIONS flags{};
        if (FAILED(picker->GetOptions(&flags)) ||
            FAILED(picker->SetOptions(flags | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST))) return;
        picker->SetTitle(tr(L"选择磁盘缓存目录"));
        const auto parent = prefs.diskCacheFolder.empty() ? path.parent_path() : prefs.diskCacheFolder;
        Microsoft::WRL::ComPtr<IShellItem> start;
        if (!parent.empty() && SUCCEEDED(SHCreateItemFromParsingName(parent.c_str(), nullptr, IID_PPV_ARGS(&start))))
            picker->SetFolder(start.Get());
        Microsoft::WRL::ComPtr<IShellItem> selected;
        PWSTR text{};
        if (FAILED(picker->Show(window)) || FAILED(picker->GetResult(&selected)) ||
            FAILED(selected->GetDisplayName(SIGDN_FILESYSPATH, &text))) return;
        const std::filesystem::path folder(text);
        CoTaskMemFree(text);
        if (!folder.is_absolute() || folder == prefs.diskCacheFolder) return;
        prefs.diskCacheFolder = folder;
        apply();
        invalidateContent();
    }

    HWND button(int id, const wchar_t* name, DWORD style = BS_OWNERDRAW) {
        HWND control = CreateWindowExW(0, WC_BUTTONW, tr(name), WS_CHILD | WS_CLIPSIBLINGS | WS_TABSTOP | style,
            0, 0, 1, 1, window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
        SetWindowSubclass(control, buttonProcedure, 1, reinterpret_cast<DWORD_PTR>(this));
        return control;
    }

    bool segmented(Field field, HDC dc, int width) const {
        if (previewTiles(field)) return true;
        const auto labels = choiceLabels(field);
        if (highContrast || labels.size() < 2 || labels.size() > 4 ||
            (labels.size() > 3 && field != Field::WheelZoom) || field == Field::Language ||
            field == Field::Cache || field == Field::CanvasColor) return false;
        HGDIOBJ fontBefore = SelectObject(dc, font);
        const int available = width / static_cast<int>(labels.size()) - dip(8);
        const bool fit = std::ranges::all_of(labels, [&](const auto* item) {
            const auto label = translate(item);
            SIZE size{};
            return GetTextExtentPoint32W(dc, label.data(), static_cast<int>(label.size()), &size) && size.cx <= available;
        });
        SelectObject(dc, fontBefore);
        return fit;
    }

    static LRESULT CALLBACK buttonProcedure(HWND control, UINT message, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR ref) {
        auto* self = reinterpret_cast<Impl*>(ref);
        if (message == WM_LBUTTONDOWN && self->choiceAnchor == control) {
            self->closeChoices(true);
            return 0;
        }
        if ((message == BM_CLICK || (message == WM_LBUTTONUP && GetCapture() == control)) && IsWindowEnabled(control)) {
            const int id = GetDlgCtrlID(control);
            const int rowIndex = id - rowBase;
            if (rowIndex >= 0 && rowIndex < static_cast<int>(rows.size()) && isChoice(rows[rowIndex].field)) {
                if (message == BM_CLICK) {
                    // An accessible Invoke carries no pointer position. Offer the same list as Enter.
                    SendMessageW(self->window, WM_COMMAND, MAKEWPARAM(id, BN_CLICKED), reinterpret_cast<LPARAM>(control));
                    return 0;
                }
                const Field field = rows[rowIndex].field;
                RECT box{};
                GetClientRect(control, &box);
                const POINT point{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                if (PtInRect(&box, point)) {
                    const HDC dc = GetDC(control);
                    const bool segments = dc && self->segmented(field, dc, box.right);
                    if (dc) ReleaseDC(control, dc);
                    if (segments) {
                        const int middle = box.right / 2;
                        if (self->previewTiles(field) && point.x >= middle - self->dip(ui::previewTileGap) / 2 &&
                            point.x < middle + self->dip(ui::previewTileGap) / 2) {
                            SendMessageW(control, BM_SETSTATE, FALSE, 0);
                            ReleaseCapture();
                            return 0;
                        }
                        const int choice = point.x * static_cast<int>(choiceLabels(field).size()) / box.right;
                        SendMessageW(control, BM_SETSTATE, FALSE, 0);
                        ReleaseCapture();
                        self->applyChoice(field, choice);
                        return 0;
                    }
                }
            }
        }
        if (message == WM_ERASEBKGND) return 1;
        if (message == WM_SETTEXT) {
            const auto result = DefWindowProcW(control, message, wp, lp);
            self->invalidateButton(control);
            return result;
        }
        if (message == WM_PAINT) {
            PAINTSTRUCT paint{};
            const HDC dc = BeginPaint(control, &paint);
            if (!self->drawsOnContent(control) && !IsRectEmpty(&paint.rcPaint)) {
                RECT box{};
                GetClientRect(control, &box);
                if (self->buffered) paintBuffered(dc, paint.rcPaint, [&](HDC target) { self->drawButton(control, target, box); });
                else self->drawButton(control, dc, box);
            }
            EndPaint(control, &paint);
            return 0;
        }
        if (message == WM_PRINTCLIENT) {
            if (!self->drawsOnContent(control)) {
                RECT box{};
                GetClientRect(control, &box);
                self->drawButton(control, reinterpret_cast<HDC>(wp), box);
            }
            return 0;
        }
        if (message == WM_MOUSEMOVE && self->hovered != control) {
            if (self->hovered) self->invalidateButton(self->hovered);
            self->hovered = control;
            TRACKMOUSEEVENT tracking{sizeof(TRACKMOUSEEVENT), TME_LEAVE, control, 0};
            TrackMouseEvent(&tracking);
            self->invalidateButton(control);
        } else if ((message == WM_MOUSELEAVE || message == WM_NCDESTROY) && self->hovered == control) {
            self->hovered = nullptr;
            if (message == WM_MOUSELEAVE) self->invalidateButton(control);
        }
        const LRESULT result = DefSubclassProc(control, message, wp, lp);
        if (message == WM_SETFOCUS || message == WM_KILLFOCUS || message == WM_UPDATEUISTATE)
            self->invalidateButton(control);
        return result;
    }

    void drawScrollbar(HDC dc) const {
        const RECT box = scrollBounds();
        const auto bar = scrollGeometry();
        POINT pointer{};
        GetCursorPos(&pointer);
        ScreenToClient(window, &pointer);
        const LONG width = std::min<LONG>(box.right - box.left, dip(scrollbarDrag || PtInRect(&box, pointer) ? 10 : 6));
        const LONG left = box.left + (box.right - box.left - width) / 2;
        const RECT track{left, box.top + bar.line, left + width, box.bottom - bar.line};
        const COLORREF trackInk = dark ? colors.card : RGB(229,233,239);
        if (!IsRectEmpty(&track)) rounded(dc, track, width, trackInk, trackInk);
        RECT thumb{left, box.top + bar.thumbTop, left + width, box.top + bar.thumbTop + bar.length};
        if (!IsRectEmpty(&thumb)) {
            const COLORREF ink = scrollbarDrag ? colors.muted : dark ? RGB(105,109,118) : RGB(127,136,149);
            rounded(dc, thumb, width, ink, ink);
        }
        const LONG x = (box.left + box.right) / 2;
        const auto pen = CreatePen(PS_SOLID, std::max(1, dip(1)), colors.muted);
        const auto old = SelectObject(dc, pen);
        for (int direction : {-1, 1}) {
            const LONG y = direction < 0 ? box.top + bar.line / 2 : box.bottom - bar.line / 2;
            const POINT arrow[]{{x - dip(3), y - direction * dip(2)}, {x, y + direction * dip(2)},
                                {x + dip(3), y - direction * dip(2)}};
            Polyline(dc, arrow, static_cast<int>(std::size(arrow)));
        }
        SelectObject(dc, old);
        DeleteObject(pen);
    }

    static LRESULT CALLBACK faceProcedure(HWND control, UINT message, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR ref) {
        auto* self = reinterpret_cast<Impl*>(ref);
        const auto draw = [&](HDC dc) { self->drawContentFace(dc); };
        if (message == WM_NCHITTEST) return HTTRANSPARENT;
        if (message == WM_ERASEBKGND) return 1;
        if (message == WM_PAINT) {
            PAINTSTRUCT paint{};
            const HDC dc = BeginPaint(control, &paint);
            if (!IsRectEmpty(&paint.rcPaint)) {
                if (self->buffered) paintBuffered(dc, paint.rcPaint, draw, BPBF_TOPDOWNDIB);
                else draw(dc);
            }
            EndPaint(control, &paint);
            return 0;
        }
        if (message == WM_PRINTCLIENT) { draw(reinterpret_cast<HDC>(wp)); return 0; }
        if (message == WM_GETOBJECT) return 0;
        return DefSubclassProc(control, message, wp, lp);
    }

    bool beginScrollbarDrag(int y) {
        const auto bar = scrollGeometry();
        if (!limit || bar.travel <= 0 || y < bar.thumbTop || y >= bar.thumbTop + bar.length) return false;
        SetFocus(scrollbar);
        SetCapture(scrollbar);
        if (GetCapture() != scrollbar) return false;
        scrollbarDrag = ScrollDrag{y - bar.thumbTop, bar.line, bar.travel, y};
        dragOffset = offset;
        invalidateContent();
        return true;
    }

    void trackScrollbar(int y) {
        auto& drag = *scrollbarDrag;
        if (y == drag.lastY) return;
        drag.lastY = y;
        const int position = std::clamp(y - drag.grab - drag.trackTop, 0, drag.travel);
        dragOffset = MulDiv(position, limit, drag.travel);
        if (!scrollDragQueued && dragOffset != offset) {
            scrollDragQueued = PostMessageW(window, scrollDragMessage, 0, 0) != FALSE;
            if (!scrollDragQueued) scrollTo(dragOffset);
        }
    }

    void endScrollbarDrag(bool commit = true) {
        if (!scrollbarDrag) return;
        if (commit) scrollTo(dragOffset);
        scrollbarDrag.reset();
        if (GetCapture() == scrollbar) ReleaseCapture();
        if (commit && contentFace) layoutScrollingControls();
        invalidateContent();
    }

    static LRESULT CALLBACK scrollbarProcedure(HWND control, UINT message, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR ref) {
        auto* self = reinterpret_cast<Impl*>(ref);
        if (message == WM_NCHITTEST) {
            const auto hit = SendMessageW(self->window, message, wp, lp);
            if (hit >= HTLEFT && hit <= HTBOTTOMRIGHT) return HTTRANSPARENT;
        }
        if (!self->highContrast && self->contentFace && message == WM_LBUTTONDOWN &&
            self->beginScrollbarDrag(GET_Y_LPARAM(lp))) return 0;
        if (self->scrollbarDrag) {
            if (message == WM_MOUSEMOVE) { self->trackScrollbar(GET_Y_LPARAM(lp)); return 0; }
            if (message == WM_LBUTTONUP || message == WM_CANCELMODE || message == WM_CAPTURECHANGED) {
                if (message == WM_LBUTTONUP) self->trackScrollbar(GET_Y_LPARAM(lp));
                self->endScrollbarDrag();
                return 0;
            }
        }
        const auto result = DefSubclassProc(control, message, wp, lp);
        if (message == WM_SETFOCUS || message == WM_KILLFOCUS || message == WM_UPDATEUISTATE)
            self->invalidateContent();
        return result;
    }

    void create() {
        displayedLanguage = uiLanguage();
        buffered = SUCCEEDED(BufferedPaintInit());
        search = CreateWindowExW(0, WC_EDITW, nullptr, WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
            0, 0, 1, 1, window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(searchId)), GetModuleHandleW(nullptr), nullptr);
        SendMessageW(search, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(tr(L"搜索设置")));
        SendMessageW(search, EM_LIMITTEXT, 96, 0);
        for (size_t i = 0; i < nav.size(); ++i) nav[i] = button(pageBase + static_cast<int>(i), categories[i].text);
        for (size_t i = 0; i < rows.size(); ++i) if (rows[i].actionable) actions[i] = button(rowBase + static_cast<int>(i), rows[i].title);
        widthEdit = CreateWindowExW(0, WC_EDITW, nullptr, WS_CHILD | WS_CLIPSIBLINGS | WS_TABSTOP | ES_NUMBER | ES_AUTOHSCROLL | ES_RIGHT,
            0, 0, 1, 1, window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(widthEditId)), GetModuleHandleW(nullptr), nullptr);
        SendMessageW(widthEdit, EM_LIMITTEXT, 16, 0);
        reset = button(defaultsId, tr(L"恢复默认设置"));
        scrollbar = CreateWindowExW(0, WC_SCROLLBARW, tr(L"设置滚动条"), WS_CHILD | WS_CLIPSIBLINGS | WS_TABSTOP | SBS_VERT,
            0, 0, 1, 1, window,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(scrollId)), GetModuleHandleW(nullptr), nullptr);
        SetWindowSubclass(scrollbar, scrollbarProcedure, 1, reinterpret_cast<DWORD_PTR>(this));
        // The paint surface lets clicks through to the existing keyboard and mouse controls.
        contentFace = CreateWindowExW(0, WC_STATICW, nullptr, WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
            0, 0, 1, 1, window, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (contentFace && !SetWindowSubclass(contentFace, faceProcedure, 1, reinterpret_cast<DWORD_PTR>(this)))
            DestroyWindow(std::exchange(contentFace, nullptr));
        setDpi();
        refreshMemory();
        filter();
    }

    void refreshAssociations(bool keepSelection) {
        const auto formats = readFileAssociations();
        if (associationItems.empty()) {
            for (const auto& format : formats) {
                const auto id = associationBase + static_cast<int>(associationItems.size());
                const HWND checkbox = button(id, format.extension.data(), BS_AUTOCHECKBOX);
                associationItems.push_back({format, checkbox, format.available && format.registered});
            }
            for (size_t i = 0; i < associationActions.size(); ++i) {
                associationActions[i] = button(associationSelect + static_cast<int>(i), associationActionLabels[i]);
            }
        } else {
            for (size_t i = 0; i < formats.size(); ++i) {
                auto& item = associationItems[i];
                item.format = formats[i];
                if (!keepSelection) item.selected = item.format.available && item.format.registered;
                if (!item.format.available) item.selected = false;
            }
        }
        syncAssociations();
    }

    size_t pendingAssociations() const {
        return std::ranges::count_if(associationItems, [](const auto& item) { return item.selected != item.format.registered; });
    }

    void syncAssociations() {
        for (const auto& item : associationItems) {
            EnableWindow(item.control, item.format.available);
            SendMessageW(item.control, BM_SETCHECK, item.selected ? BST_CHECKED : BST_UNCHECKED, 0);
            const auto label = std::wstring(item.format.extension) +
                (item.format.currentDefault ? tr(L" · 当前默认") : item.format.registered ? (item.format.needsChoice ? tr(L" · 待选择") : tr(L" · 其他应用")) : L"") +
                (item.format.available ? L"" : tr(L" · 缺随附解码组件"));
            SetWindowTextW(item.control, label.c_str());
            invalidateButton(item.control);
        }
        const bool available = std::ranges::any_of(visibleAssociations, [&](size_t i) {
            return associationItems[i].format.available;
        });
        EnableWindow(associationActions[0], available);
        EnableWindow(associationActions[1], available);
        const bool canRegister = pendingAssociations() || std::ranges::any_of(associationItems, [](const auto& item) {
            return item.selected;
        });
        EnableWindow(associationActions[2], canRegister);
        InvalidateRect(window, nullptr, FALSE);
    }

    void associationCommand(int id) {
        associationNote.clear();
        if (id == associationSelect || id == associationInvert) {
            for (size_t i : visibleAssociations) {
                auto& item = associationItems[i];
                if (item.format.available) item.selected = id == associationSelect || !item.selected;
            }
        } else if (id == associationApply) {
            std::vector<std::wstring_view> selected;
            for (const auto& item : associationItems) if (item.selected) selected.push_back(item.format.extension);
            const auto status = applyFileAssociations(selected, window);
            refreshAssociations(status != ERROR_SUCCESS);
            if (status == ERROR_CANCELLED) associationNote = tr(L"已取消授权，未更改关联。");
            else if (status != ERROR_SUCCESS)
                associationNote = tr(L"部分关联操作未完成，可重新应用。Windows 错误码 ") + std::to_wstring(status);
            else if (selected.empty()) associationNote = tr(L"已取消所选关联。");
            else associationNote = tr(L"已应用。若双击时弹出选择窗口，请选 IppView。");
        } else if (id == associationWindows) {
            if (!openDefaultApps(window, hasDefaultAppsRegistration())) associationNote = tr(L"无法打开 Windows 默认应用设置。");
        } else if (id >= associationBase && id < associationBase + static_cast<int>(associationItems.size())) {
            auto& item = associationItems[id - associationBase];
            if (item.format.available) item.selected = !item.selected;
        }
        syncAssociations();
    }

    void toggleFormats() {
        formatsExpanded = !showingFormats();
        active = Page::Image;
        if (formatsExpanded) refreshAssociations(pendingAssociations());
        filter();
        const auto row = std::ranges::find_if(visible, [](size_t index) { return rows[index].field == Field::Formats; });
        if (row != visible.end()) {
            scrollTo(bounds(static_cast<size_t>(row - visible.begin())).top - top() + offset);
            if (IsWindowVisible(actions[*row])) SetFocus(actions[*row]);
        }
    }

    void filter(bool preserveOffset = false) {
        labelCache.clear();
        visible.clear();
        groups.clear();
        rowGroups.clear();
        visibleAssociations.clear();
        const auto term = folded(query);
        const auto associationTerm = folded(tr(L"文件关联"));
        const auto formatsTerm = folded(tr(L"支持的图片格式"));
        const auto recognitionTerm = folded(tr(L"识图"));
        const bool menuItemsSearch = !term.empty() && folded(tr(L"显示的菜单项")).find(term) != std::wstring::npos;
        // Keep search results stable when a button changes from download to cancel or install.
        constexpr std::array updateLabels{L"检查更新", L"下载更新", L"取消下载", L"安装更新", L"更新并重启",
                                          L"恢复提醒", L"跳过此版本", L"更新说明"};
        const auto matches = [&](const wchar_t* label) { return folded(tr(label)).find(term) != std::wstring::npos; };
        const bool updateSearch = !term.empty() && (std::ranges::any_of(updateRows, matches, &Row::title) ||
                                                   std::ranges::any_of(updateLabels, matches));
        if (showingFormats()) {
            for (size_t i = 0; i < associationItems.size(); ++i) {
                const auto& format = associationItems[i].format;
                if (term.empty() || term == associationTerm || term == formatsTerm ||
                    format.extension.find(term) != std::wstring::npos ||
                    folded(tr(formatGroups[static_cast<size_t>(format.group)])).find(term) != std::wstring::npos)
                    visibleAssociations.push_back(i);
            }
        }
        for (size_t i = 0; i < rows.size(); ++i) {
            const auto& row = rows[i];
            if (!showUpdateRow(row.field)) continue;
            if ((row.field == Field::ShowHdrButton ||
                 (row.field == Field::Shortcut && shortcutActions[row.shortcut].command == CompareSdr)) &&
                (!nativeHdrDisplayAvailable || windows10BaselineForced())) continue;
            if (showingFormats() && row.page != Page::Image) continue;
            const bool cornerDetail = cornerOverrideIndex(row.field) >= 0 || row.field == Field::CornersBack;
            // The same control belongs to both Appearance views and appears only once in search.
            if (term.empty() && !isTitleBarCorners(row.field) && cornerDetail != (active == Page::Appearance && editingCorners)) continue;
            if (!term.empty() && row.field == Field::CornersBack) continue;
            const bool formatSearch = !term.empty() && row.field == Field::Formats &&
                (showingFormats() || term == associationTerm || std::ranges::any_of(supportedImageExtensions(), [&](auto ext) {
                    return ext.find(term) != std::wstring::npos;
                }));
            const auto section = sectionOf(row);
            if (term.empty() ? row.page == active :
                formatSearch || (updateSearch && updateField(row.field)) ||
                (section == Section::ImageRecognition && term == recognitionTerm) ||
                (menuItemsSearch && isMenuVisibility(row)) ||
                ((row.field == Field::DefaultReadingWidth || row.field == Field::DragSpeed || row.field == Field::ReadingDragSpeed) &&
                 std::ranges::any_of(choiceLabels(row.field),
                    [&](const auto* label) { return folded(tr(label)).find(term) != std::wstring::npos; })) ||
                ((row.field == Field::MenuReset || row.field == Field::GitHubReleases) &&
                 folded(value(row)).find(term) != std::wstring::npos) ||
                folded(std::wstring(tr(categories[static_cast<size_t>(row.page)].text)) + L" " + tr(row.title) +
                       L" " + tr(row.description) + L" " + tr(sectionTitles[static_cast<size_t>(section)]) +
                       (row.field == Field::Shortcut ? value(row) : std::wstring{})).find(term) != std::wstring::npos) {
                visible.push_back(i);
            }
        }
        if (const auto notes = std::ranges::find(visible, notesRow); notes != visible.end())
            std::rotate(notes, notes + 1, visible.end());
        if (term.empty() && !visible.empty() && sectionOf(rows[visible.front()]) != Section::None) {
            std::ranges::stable_sort(visible, {}, [](size_t row) { return sectionOf(rows[row]); });
            for (size_t i = 0; i < visible.size(); ++i) {
                const auto section = sectionOf(rows[visible[i]]);
                if (groups.empty() || groups.back().section != section) groups.push_back({section, i, i + 1});
                else groups.back().end = i + 1;
                rowGroups.push_back(groups.size() - 1);
            }
        }
        if (!preserveOffset) offset = 0;
        layout();
        if (showingFormats()) syncAssociations();
    }

    void layoutScroll(const RECT& rc, int contentHeight) {
        const int viewHeight = std::max(1, bottom() - top());
        limit = std::max(0, contentHeight - viewHeight);
        offset = std::clamp(offset, 0, limit);
        const bool shown = (GetWindowLongPtrW(scrollbar, GWL_STYLE) & WS_VISIBLE) != 0;
        if (!limit) {
            if (shown) ShowWindow(scrollbar, SW_HIDE);
            return;
        }
        MoveWindow(scrollbar, rc.right - dip(21), top(), dip(15), viewHeight, FALSE);
        SCROLLINFO scroll{sizeof(SCROLLINFO), SIF_RANGE | SIF_PAGE | SIF_POS, 0, limit + viewHeight - 1,
                         static_cast<UINT>(viewHeight), offset, 0};
        SetScrollInfo(scrollbar, SB_CTL, &scroll, highContrast || !contentFace);
        if (!shown) ShowWindow(scrollbar, SW_SHOWNA);
    }

    void layoutAssociations(const RECT& rc) {
        associationCells.assign(associationItems.size(), {});
        associationGroups = {};
        for (size_t i : visibleAssociations)
            ++associationGroups[static_cast<size_t>(associationItems[i].format.group)].count;
        const int width = rc.right - dip(32) - left();
        const int columnCount = width >= dip(600) ? 3 : 2;
        const int columnWidth = (width - dip(24)) / columnCount;
        const int height = dip(38);
        int y = formatSummaryY() + dip(32);
        for (auto& group : associationGroups) {
            if (!group.count) continue;
            group.header = {left() + dip(2), y, rc.right - dip(32), y + dip(28)};
            y += dip(29);
            const int rowCount = (static_cast<int>(group.count) + columnCount - 1) / columnCount;
            group.card = {left(), y, rc.right - dip(32), y + rowCount * height + dip(14)};
            y = group.card.bottom + dip(15);
        }
        layoutScroll(rc, y + (visibleAssociations.empty() ? dip(20) : 0));
        std::array<int, formatGroups.size()> positions{};
        for (size_t i : visibleAssociations) {
            const auto group = static_cast<size_t>(associationItems[i].format.group);
            const int position = positions[group]++;
            const int x = left() + dip(12) + (position % columnCount) * columnWidth;
            const int rowY = top() + associationGroups[group].card.top + dip(7) + (position / columnCount) * height;
            associationCells[i] = {x, rowY, x + columnWidth - dip(4), rowY + height - dip(2)};
        }
        int x = left();
        constexpr std::array widths{64, 64, 105, 147};
        for (size_t i = 0; i < associationActions.size(); ++i) {
            const int buttonWidth = dip(widths[i] + (uiLanguage() == Language::English && i < 3 ? 24 : 0));
            SetWindowPos(associationActions[i], nullptr, x, rc.bottom - dip(48), buttonWidth, dip(34),
                         SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
            x += buttonWidth + dip(8);
        }
    }

    void layout(bool resizing = false) {
        if (!search) return;
        const RECT rc = client();
        if (resizing && layoutSize.cx == rc.right && layoutSize.cy == rc.bottom) return;
        ++counts.layouts;
        endScrollbarDrag(false);
        closeChoices();
        if (!resizing || (hasWrappedRows && layoutSize.cx != rc.right)) measureRows(rc);
        layoutSize = {rc.right, rc.bottom};
        if (!resizing) {
            if (displayedWidth != prefs.readingWidth || GetFocus() != widthEdit) syncWidthEdit();
            displayedWidth = prefs.readingWidth;
            MoveWindow(search, dip(45), dip(28), dip(125), dip(23), FALSE);
            for (size_t i = 0; i < nav.size(); ++i) {
                SetWindowPos(nav[i], nullptr, dip(16), dip(70 + static_cast<int>(i) * 42), dip(162), dip(35),
                             SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_NOREDRAW);
            }
            syncVisibleActions();
        }
        if (showingFormats()) {
            layoutAssociations(rc);
            if (!resizing) ShowWindow(reset, SW_HIDE);
        } else {
            if (!resizing) {
                for (auto action : associationActions) if (action) ShowWindow(action, SW_HIDE);
                for (const auto& item : associationItems) ShowWindow(item.control, SW_HIDE);
            }
            SetWindowPos(reset, nullptr, left(), rc.bottom - dip(48), dip(125), dip(34),
                         SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
            layoutScroll(rc, rowHeightTotal());
        }
        layoutContentFace();
        layoutScrollingControls(!resizing);
        if (resizing && contentFace) {
            // The fixed sidebar keeps its pixels. The face owns the scrolling buttons' paint.
            InvalidateRect(window, nullptr, FALSE);
            InvalidateRect(contentFace, nullptr, FALSE);
        } else RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
    }

    void layoutScrollingControls(bool pageChanged = false) {
        const RECT viewport = contentBounds();
        const auto positionControl = [&](HWND control, const RECT& box) {
            const bool shown = (GetWindowLongPtrW(control, GWL_STYLE) & WS_VISIBLE) != 0;
            RECT clip{};
            const UINT flags = SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS | (contentFace ? SWP_NOREDRAW : 0);
            if (!IntersectRect(&clip, &box, &viewport)) {
                if (shown) SetWindowPos(control, nullptr, 0, 0, 0, 0, flags | SWP_NOMOVE | SWP_NOSIZE | SWP_HIDEWINDOW);
                return;
            }
            // Keep native hit-testing within the same visible portion that is painted.
            RECT previous{};
            const int region = GetWindowRgnBox(control, &previous);
            if (EqualRect(&clip, &box)) {
                if (region != ERROR) SetWindowRgn(control, nullptr, FALSE);
            } else {
                OffsetRect(&clip, -box.left, -box.top);
                if (region != SIMPLEREGION || !EqualRect(&clip, &previous)) {
                    if (const auto visible = CreateRectRgnIndirect(&clip)) {
                        if (!SetWindowRgn(control, visible, FALSE)) DeleteObject(visible);
                    }
                }
            }
            SetWindowPos(control, nullptr, box.left, box.top, box.right - box.left, box.bottom - box.top,
                         flags | (shown ? 0 : SWP_SHOWWINDOW));
        };
        if (showingFormats()) {
            for (size_t i = 0; i < associationCells.size(); ++i) {
                auto box = associationCells[i];
                OffsetRect(&box, 0, -offset);
                positionControl(associationItems[i].control, box);
            }
        }
        std::array<bool, rows.size()> onPage{};
        for (size_t position = 0; position < visible.size(); ++position) {
            const size_t i = visible[position];
            if (!actions[i]) continue;
            const auto buttonBox = rowButtonBounds(bounds(position), rows[i].field);
            positionControl(actions[i], buttonBox);
            if (i == readingWidthRow && widthInput()) {
                auto edit = widthEditFrame(buttonBox);
                edit.left += dip(6);
                edit.right -= dip(29);
                edit.top += dip(7);
                edit.bottom -= dip(4);
                positionControl(widthEdit, edit);
                InvalidateRect(widthEdit, nullptr, FALSE);
            }
            onPage[i] = true;
        }
        if (pageChanged && (!onPage[readingWidthRow] || !widthInput())) ShowWindow(widthEdit, SW_HIDE);
        if (!pageChanged) return;
        for (size_t i = 0; i < actions.size(); ++i) {
            if (actions[i] && !onPage[i] && (GetWindowLongPtrW(actions[i], GWL_STYLE) & WS_VISIBLE))
                ShowWindow(actions[i], SW_HIDE);
        }
    }

    void scrollTo(int position) {
        const int target = std::clamp(position, 0, limit);
        if (target == offset) return;
        closeChoices();
        offset = target;
        if (!scrollbarDrag || !contentFace || (widthInput() && std::ranges::find(visible, readingWidthRow) != visible.end()))
            layoutScrollingControls();
        SetScrollPos(scrollbar, SB_CTL, offset, highContrast || !contentFace);
        if (contentFace) invalidateContent();
        else {
            const RECT region = contentBounds();
            InvalidateRect(window, &region, FALSE);
        }
    }

    void syncVisibleActions() {
        ++counts.passes;
        for (const auto index : visible) syncAction(index);
    }

    void apply() {
        ++counts.callbacks;
        changed();
    }

    void refreshLanguage() {
        displayedLanguage = uiLanguage();
        SetWindowTextW(window, tr(L"IppView 设置"));
        SendMessageW(search, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(tr(L"搜索设置")));
        SetWindowTextW(scrollbar, tr(L"设置滚动条"));
        SetWindowTextW(reset, tr(L"恢复默认设置"));
        for (size_t i = 0; i < nav.size(); ++i) SetWindowTextW(nav[i], tr(categories[i].text));
        for (size_t i = 0; i < associationActions.size(); ++i)
            if (associationActions[i]) SetWindowTextW(associationActions[i], tr(associationActionLabels[i]));
        if (query.empty()) filter();
        else SetWindowTextW(search, L""); // EN_CHANGE rebuilds the filtered rows.
    }

    void refreshValues(bool saved) {
        const bool previousFailure = saveFailed;
        saveFailed = !saved;
        if (!window) return;
        // Filtering and layout already synchronize every action on this page.
        if (displayedLanguage != uiLanguage()) refreshLanguage();
        else if (displayedWidth != prefs.readingWidth) layout();
        else {
            if (GetFocus() != widthEdit) syncWidthEdit();
            syncVisibleActions();
        }
        if (previousFailure != saveFailed) {
            RECT footer = client();
            footer.top = bottom();
            footer.left = left();
            InvalidateRect(window, &footer, FALSE);
        }
    }

    void syncAction(size_t index) {
        const HWND action = actions[index];
        if (!action) return;
        auto label = std::wstring(tr(rows[index].title)) + L" · " + value(rows[index]);
        if (index == checkRow || index == packageRow) {
            label += L" · " + description(rows[index]);
            const bool enabled = index == checkRow ? canCheck() : updateView.phase != UpdatePhase::Applying;
            if ((IsWindowEnabled(action) != FALSE) != enabled) EnableWindow(action, enabled);
        }
        wchar_t old[160]{};
        if (GetWindowTextW(action, old, static_cast<int>(std::size(old))) && label == old) return;
        if (SetWindowTextW(action, label.c_str())) ++counts.actionWrites;
    }

    size_t choiceCount() const {
        return choiceField == Field::Overview ? navigatorOptions.size() : choiceLabels(choiceField).size();
    }
    const wchar_t* choiceLabel(size_t i) const {
        return tr(choiceField == Field::Overview ? navigatorOptions[i].label : choiceLabels(choiceField)[i]);
    }

    int currentChoice(Field field) const {
        if (const int index = cornerOverrideIndex(field); index >= 0)
            return static_cast<int>(prefs.windowCorners.overrides[index]);
        switch (field) {
        case Field::Language: return static_cast<int>(prefs.language);
        case Field::Theme: return static_cast<int>(prefs.theme);
        case Field::Overview:
            return static_cast<int>(std::ranges::find(navigatorOptions, prefs.navigator, &NavigatorOption::mode)
                                    - navigatorOptions.begin());
        case Field::WheelZoom:
            return static_cast<int>(std::ranges::find(wheelZoomSteps, prefs.wheelZoomPercent) - wheelZoomSteps.begin());
        case Field::Wheel: return prefs.wheelPages;
        case Field::DragSpeed: case Field::ReadingDragSpeed: {
            const auto speed = field == Field::DragSpeed ? prefs.dragPercent : prefs.readingDragPercent;
            return static_cast<int>(std::ranges::find(dragSpeedSteps, speed) - dragSpeedSteps.begin());
        }
        case Field::ReadingWheel: {
            const auto speed = prefs.customReadingWheel ? prefs.readingWheelPercent : 100u;
            return static_cast<int>(std::ranges::find(readingWheelSteps, speed) - readingWheelSteps.begin());
        }
        case Field::ReadingDetection: return static_cast<int>(prefs.longImageDetection);
        case Field::DefaultReadingWidth: return static_cast<int>(prefs.readingWidth);
        case Field::BrowsePolicy: return prefs.sequentialBrowse;
        case Field::Pixels: return prefs.pixels;
        case Field::Background: return prefs.checker;
        case Field::CanvasBackground: return prefs.canvasChecker;
        case Field::BorderlessBackground: return static_cast<int>(prefs.borderlessBackground);
        case Field::CanvasColor: return prefs.canvasColor.has_value();
        case Field::Toolbar: return static_cast<int>(prefs.toolbar);
        case Field::ReadingTools: return static_cast<int>(prefs.readingTools);
        case Field::WindowCorners: return static_cast<int>(prefs.windowCorners.defaultShape);
        case Field::WindowLayout: return static_cast<int>(prefs.windowLayout);
        case Field::BorderlessTitle: return static_cast<int>(prefs.borderlessTitle);
        case Field::AnimationBar: return static_cast<int>(prefs.animationBar);
        case Field::AnimationBarThumbnails: return prefs.animationBarOverThumbnails;
        case Field::Cache: return static_cast<int>(prefs.cache);
        case Field::DiskCacheLimit: return static_cast<int>(diskCapacityIndex());
        case Field::MenuStyle: return static_cast<int>(prefs.contextMenuStyle);
        case Field::CompressionPercent:
            return static_cast<int>(std::ranges::find(compressionPercents, prefs.compressionPercent) - compressionPercents.begin());
        case Field::CompressionLimit:
            return static_cast<int>(std::ranges::find(compressionLimitsKiB, prefs.compressionLimitKiB) - compressionLimitsKiB.begin());
        case Field::DeleteMode: return prefs.permanentDelete;
        case Field::WallpaperMode: return prefs.wallpaperFit;
        case Field::RawDecode: return prefs.rawFull;
        default: return 0;
        }
    }

    void closeChoices(bool restoreFocus = false) {
        if (!choices) return;
        const HWND popup = choices, anchor = choiceAnchor;
        choices = choiceList = choiceAnchor = nullptr;
        hotChoice = -1;
        RECT damage{};
        GetWindowRect(popup, &damage);
        MapWindowPoints(nullptr, window, reinterpret_cast<POINT*>(&damage), 2);
        DestroyWindow(popup);
        RedrawWindow(window, &damage, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
        if (IsWindow(anchor)) invalidateButton(anchor);
        if (restoreFocus && IsWindowVisible(anchor)) SetFocus(anchor);
    }

    void pickChoice(int index) {
        if (index < 0 || static_cast<size_t>(index) >= choiceCount()) return;
        const auto field = choiceField;
        closeChoices(true);
        applyChoice(field, index);
    }

    void applyChoice(Field field, int index) {
        if (const int surface = cornerOverrideIndex(field); surface >= 0) {
            prefs.windowCorners.overrides[surface] = static_cast<CornerOverride>(index);
            apply();
            return;
        }
        switch (field) {
        case Field::Language: prefs.language = static_cast<Language>(index); break;
        case Field::Theme: prefs.theme = static_cast<Theme>(index); break;
        case Field::WheelZoom: prefs.wheelZoomPercent = wheelZoomSteps[index]; break;
        case Field::Overview: prefs.navigator = navigatorOptions[index].mode; break;
        case Field::Wheel: prefs.wheelPages = index != 0; break;
        case Field::DragSpeed: prefs.dragPercent = dragSpeedSteps[index]; break;
        case Field::ReadingDragSpeed: prefs.readingDragPercent = dragSpeedSteps[index]; break;
        case Field::ReadingWheel:
            prefs.readingWheelPercent = readingWheelSteps[index];
            prefs.customReadingWheel = true;
            break;
        case Field::ReadingDetection: prefs.longImageDetection = static_cast<LongImageDetection>(index); break;
        case Field::DefaultReadingWidth:
            prefs.readingWidth = static_cast<ReadingWidth>(index);
            apply();
            if (widthInput() && IsWindowVisible(widthEdit)) {
                SetFocus(widthEdit);
                SendMessageW(widthEdit, EM_SETSEL, 0, -1);
            }
            return;
        case Field::BrowsePolicy: prefs.sequentialBrowse = index != 0; break;
        case Field::Pixels: prefs.pixels = index != 0; break;
        case Field::Background: prefs.checker = index != 0; break;
        case Field::CanvasBackground: prefs.canvasChecker = index != 0; break;
        case Field::BorderlessBackground: prefs.borderlessBackground = static_cast<BorderlessBackground>(index); break;
        case Field::CanvasColor:
            if (index == 0) prefs.canvasColor.reset();
            else {
                CHOOSECOLORW picker{sizeof(CHOOSECOLORW)};
                picker.hwndOwner = window;
                picker.rgbResult = prefs.canvasColor.value_or(themeCanvasColor(dark));
                picker.lpCustColors = customColors.data();
                picker.Flags = CC_RGBINIT | CC_FULLOPEN;
                if (!ChooseColorW(&picker)) return;
                prefs.canvasColor = picker.rgbResult;
            }
            break;
        case Field::Toolbar: prefs.toolbar = static_cast<ToolbarMode>(index); break;
        case Field::ReadingTools: prefs.readingTools = static_cast<ReadingToolsMode>(index); break;
        case Field::WindowCorners: prefs.windowCorners.defaultShape = static_cast<WindowCorners>(index); break;
        case Field::WindowLayout: prefs.windowLayout = static_cast<WindowLayout>(index); break;
        case Field::BorderlessTitle: prefs.borderlessTitle = static_cast<BorderlessTitleMode>(index); break;
        case Field::AnimationBar: prefs.animationBar = static_cast<AnimationBarPlacement>(index); break;
        case Field::AnimationBarThumbnails: prefs.animationBarOverThumbnails = index != 0; break;
        case Field::Cache: prefs.cache = static_cast<CacheMode>(index); InvalidateRect(window, nullptr, FALSE); break;
        case Field::DiskCacheLimit:
            prefs.diskCacheCapacityMiB = diskCacheLimits[index];
            invalidateContent();
            break;
        case Field::MenuStyle: prefs.contextMenuStyle = static_cast<ContextMenuStyle>(index); break;
        case Field::CompressionPercent: prefs.compressionPercent = compressionPercents[index]; break;
        case Field::CompressionLimit: prefs.compressionLimitKiB = compressionLimitsKiB[index]; break;
        case Field::DeleteMode: prefs.permanentDelete = index != 0; break;
        case Field::WallpaperMode: prefs.wallpaperFit = index != 0; break;
        case Field::RawDecode: prefs.rawFull = index != 0; break;
        default: return;
        }
        apply();
    }

    void setHotChoice(int next) {
        if (next == hotChoice) return;
        for (int i : {hotChoice, next}) {
            RECT item{};
            if (i >= 0 && SendMessageW(choiceList, LB_GETITEMRECT, i, reinterpret_cast<LPARAM>(&item)) != LB_ERR)
                InvalidateRect(choiceList, &item, FALSE);
        }
        hotChoice = next;
    }

    static LRESULT CALLBACK choiceListProcedure(HWND list, UINT message, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR ref) {
        auto* self = reinterpret_cast<Impl*>(ref);
        if (message == WM_KILLFOCUS && self->choiceList == list)
            PostMessageW(self->choices, WM_CLOSE, 0, 0);
        if (message == WM_KEYDOWN) {
            if (wp == VK_RETURN || wp == VK_SPACE) {
                self->pickChoice(static_cast<int>(SendMessageW(list, LB_GETCURSEL, 0, 0)));
                return 0;
            }
            if (wp == VK_ESCAPE || wp == VK_F4 || wp == VK_TAB) {
                const HWND anchor = self->choiceAnchor;
                self->closeChoices(true);
                if (wp == VK_TAB) SetFocus(GetNextDlgTabItem(self->window, anchor, GetKeyState(VK_SHIFT) < 0));
                return 0;
            }
            self->setHotChoice(-1);
        }
        if (message == WM_MOUSEMOVE || message == WM_LBUTTONUP) {
            const auto hit = SendMessageW(list, LB_ITEMFROMPOINT, 0, lp);
            if (message == WM_MOUSEMOVE) {
                self->setHotChoice(HIWORD(hit) ? -1 : LOWORD(hit));
                TRACKMOUSEEVENT tracking{sizeof(tracking), TME_LEAVE, list, 0};
                TrackMouseEvent(&tracking);
            } else {
                const auto result = DefSubclassProc(list, message, wp, lp);
                if (!HIWORD(hit) && self->choiceList == list) self->pickChoice(LOWORD(hit));
                return result;
            }
        } else if (message == WM_MOUSELEAVE || message == WM_MOUSEWHEEL || message == WM_VSCROLL) self->setHotChoice(-1);
        return DefSubclassProc(list, message, wp, lp);
    }

    static LRESULT CALLBACK choicesProcedure(HWND popup, UINT message, WPARAM wp, LPARAM lp) {
        if (message == WM_NCCREATE) {
            const auto create = reinterpret_cast<const CREATESTRUCTW*>(lp);
            SetWindowLongPtrW(popup, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        }
        auto* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(popup, GWLP_USERDATA));
        if (!self) return DefWindowProcW(popup, message, wp, lp);
        switch (message) {
        case WM_CLOSE: if (self->choices == popup) self->closeChoices(); return 0;
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: case WM_PRINTCLIENT: {
            PAINTSTRUCT paint{};
            const auto dc = message == WM_PAINT ? BeginPaint(popup, &paint) : reinterpret_cast<HDC>(wp);
            RECT box{};
            GetClientRect(popup, &box);
            fill(dc, box, self->colors.border);
            InflateRect(&box, -1, -1);
            rounded(dc, box, std::max(0, self->dip(preferredCornerDiameter(CornerTarget::SettingsChoices)) - 2), self->colors.card, self->colors.card);
            if (message == WM_PAINT) EndPaint(popup, &paint);
            return 0;
        }
        case WM_CTLCOLORLISTBOX: {
            const auto dc = reinterpret_cast<HDC>(wp);
            SetBkColor(dc, self->colors.card);
            SetTextColor(dc, self->colors.text);
            return reinterpret_cast<LRESULT>(self->editBrush);
        }
        case WM_MEASUREITEM:
            reinterpret_cast<MEASUREITEMSTRUCT*>(lp)->itemHeight = self->dip(32);
            return TRUE;
        case WM_DRAWITEM: {
            const auto& item = *reinterpret_cast<const DRAWITEMSTRUCT*>(lp);
            if (item.itemID >= self->choiceCount()) return TRUE;
            const int i = static_cast<int>(item.itemID);
            const RECT box = item.rcItem;
            const auto& colors = self->colors;
            paintBuffered(item.hDC, box, [&](HDC dc) {
                fill(dc, box, colors.card);
                if ((item.itemState & ODS_SELECTED) || i == self->hotChoice) {
                    const RECT highlight{box.left, box.top + 1, box.right, box.bottom - 1};
                    rounded(dc, highlight, self->dip(8), colors.hover, colors.hover);
                }
                if (i == self->checkedChoice) {
                    const RECT marker{box.left + self->dip(5), box.top + self->dip(9),
                                      box.left + self->dip(8), box.bottom - self->dip(9)};
                    rounded(dc, marker, self->dip(4), colors.accent, colors.accent);
                }
                text(dc, self->font, colors.text, self->choiceLabel(item.itemID),
                     {box.left + self->dip(16), box.top, box.right - self->dip(8), box.bottom},
                     DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
            });
            return TRUE;
        }
        case WM_NCDESTROY:
            if (self->choices == popup) self->choices = self->choiceList = self->choiceAnchor = nullptr;
            break;
        }
        return DefWindowProcW(popup, message, wp, lp);
    }

    void openChoices(Field field, HWND anchor) {
        if (choiceAnchor == anchor) { closeChoices(true); return; }
        closeChoices();
        RECT box{};
        if (!GetWindowRect(anchor, &box)) return;
        MapWindowPoints(nullptr, window, reinterpret_cast<POINT*>(&box), 2);
        choiceField = field;
        checkedChoice = currentChoice(field);
        const int pad = dip(5), row = dip(32);
        int width = box.right - box.left;
        const HDC dc = GetDC(window);
        if (dc) {
            const auto previous = SelectObject(dc, font);
            for (size_t i = 0; i < choiceCount(); ++i) {
                const auto* label = choiceLabel(i);
                SIZE extent{};
                if (GetTextExtentPoint32W(dc, label, static_cast<int>(wcslen(label)), &extent))
                    width = std::max(width, static_cast<int>(extent.cx) + dip(36));
            }
            SelectObject(dc, previous);
            ReleaseDC(window, dc);
        }
        const RECT work = client();
        const int gap = dip(4);
        const int available = std::max(box.top - work.top, work.bottom - box.bottom) - gap - 2 * pad;
        const int count = static_cast<int>(choiceCount());
        const int visibleRows = std::min({count, 10, available / row});
        if (visibleRows < 1 || width > work.right - work.left) return;
        const int height = row * visibleRows + 2 * pad;
        const LONG x = std::clamp(box.left, work.left, work.right - width);
        const LONG top = box.bottom + gap;
        const LONG y = top + height <= work.bottom ? top : box.top - gap - height;
        const HINSTANCE instance = GetModuleHandleW(nullptr);
        WNDCLASSW info{};
        info.hInstance = instance;
        info.lpfnWndProc = choicesProcedure;
        info.lpszClassName = choicesClass;
        info.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        if (!RegisterClassW(&info) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return;
        // Keep keyboard focus in the settings window and its native caption active.
        choices = CreateWindowExW(0, choicesClass, tr(L"设置选项"), WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
                                 x, y, width, height, window, nullptr, instance, this);
        if (!choices) return;
        choiceAnchor = anchor;
        choiceList = CreateWindowExW(0, WC_LISTBOXW, nullptr, WS_CHILD | WS_VISIBLE | WS_TABSTOP |
                                   LBS_OWNERDRAWFIXED | LBS_HASSTRINGS | LBS_NOINTEGRALHEIGHT |
                                   (count > visibleRows ? WS_VSCROLL : 0),
                                   pad, pad, width - 2 * pad, height - 2 * pad, choices, nullptr, instance, nullptr);
        if (!choiceList) { closeChoices(true); return; }
        SendMessageW(choiceList, WM_SETFONT, reinterpret_cast<WPARAM>(font), FALSE);
        SendMessageW(choiceList, LB_SETITEMHEIGHT, 0, row);
        for (size_t i = 0; i < choiceCount(); ++i)
            SendMessageW(choiceList, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(choiceLabel(i)));
        SendMessageW(choiceList, LB_SETCURSEL, checkedChoice, 0);
        if (count > visibleRows)
            SendMessageW(choiceList, LB_SETTOPINDEX, std::clamp(checkedChoice - visibleRows / 2, 0, count - visibleRows), 0);
        SetWindowSubclass(choiceList, choiceListProcedure, 1, reinterpret_cast<DWORD_PTR>(this));
        if (const int diameter = dip(preferredCornerDiameter(CornerTarget::SettingsChoices))) {
            if (const auto shape = CreateRoundRectRgn(0, 0, width + 1, height + 1, diameter, diameter))
                if (!SetWindowRgn(choices, shape, FALSE)) DeleteObject(shape);
        }
        SetWindowPos(choices, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        if (choiceList) {
            invalidateButton(anchor);
            SetFocus(choiceList);
        }
    }

    void openLink(const wchar_t* url) const {
        if (reinterpret_cast<INT_PTR>(ShellExecuteW(window, L"open", url, nullptr, nullptr, SW_SHOWNORMAL)) <= 32)
            MessageBoxW(window, tr(L"无法打开链接。"), L"IppView", MB_OK | MB_ICONWARNING);
    }

    void activate(const Row& row, HWND buttonWindow) {
        if (row.toggle) {
            bool& enabled = prefs.*row.toggle;
            enabled = !enabled;
            apply();
            return;
        }
        const Field field = row.field;
        if (isChoice(field)) { openChoices(field, buttonWindow); return; }
        switch (field) {
        case Field::MenuReset:
            for (const auto& entry : rows)
                if (isMenuVisibility(entry)) prefs.*(entry.toggle) = true;
            apply();
            return;
        case Field::Shortcut:
            if (editShortcut(window, prefs.shortcuts, row.shortcut, dark, highContrast)) apply();
            return;
        case Field::VisionSetup:
            if (editVisionSettings(window, prefs, dark, highContrast)) apply();
            return;
        case Field::GitHubReleases: openLink(L"https://github.com/vintagertruthful/IppView/releases"); return;
        case Field::UpdateCheck:
            if (canCheck() && updateHandler) updateHandler(UpdateAction::Check, window);
            return;
        case Field::UpdatePackage:
            if (!updateHandler) return;
            switch (updateView.phase) {
            case UpdatePhase::Available: updateHandler(UpdateAction::Download, window); break;
            case UpdatePhase::Downloading: updateHandler(UpdateAction::Cancel, window); break;
            case UpdatePhase::Ready: updateHandler(UpdateAction::Apply, window); break;
            default: break;
            }
            return;
        case Field::UpdateReminder:
            if (showUpdateRow(field) && updateHandler) updateHandler(UpdateAction::Skip, window);
            return;
        case Field::Formats: toggleFormats(); return;
        case Field::CornerDetails: case Field::CornersBack:
            editingCorners = field == Field::CornerDetails;
            active = Page::Appearance;
            query.clear();
            SetWindowTextW(search, L"");
            filter();
            if (editingCorners && visible.size() > 1) SetFocus(actions[visible[1]]);
            else if (const HWND action = actions[cornerDetailsRow]; IsWindowVisible(action)) SetFocus(action);
            return;
        case Field::SystemDefaults:
            if (!hasDefaultAppsRegistration() && registerImageViewer() != ERROR_SUCCESS) {
                MessageBoxW(window, tr(L"无法将 IppView 注册为 Windows 默认应用关联。"),
                            L"IppView", MB_OK | MB_ICONWARNING);
            } else if (!openDefaultApps(window, true)) {
                MessageBoxW(window, tr(L"无法打开 Windows 默认应用设置。"), L"IppView", MB_OK | MB_ICONWARNING);
            }
            return;
        case Field::CopyEnvironment:
            if (copyText(window, menuEnvironment(window))) {
                environmentCopied = true;
                SetWindowTextW(buttonWindow, tr(L"已复制"));
                menuDiagnostic("environment %ls", menuEnvironment(window).c_str());
                invalidateButton(buttonWindow);
            }
            return;
        case Field::Config:
        case Field::DiagnosticFolder:
        case Field::DiskCacheStatus: {
            std::error_code error;
            const auto directory = row.field == Field::Config ? path.parent_path() :
                row.field == Field::DiagnosticFolder ? (path.empty() ? std::filesystem::path{} : path.parent_path() / L"diagnostics") :
                cacheOptions().directory;
            if (!directory.empty()) std::filesystem::create_directories(directory, error);
            if (!directory.empty() && !error) ShellExecuteW(window, L"open", directory.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            return;
        }
        case Field::DiskCacheFolder: pickCacheFolder(); return;
        case Field::Memory:
            refreshMemory();
            invalidateContent();
            InvalidateRect(window, nullptr, FALSE);
            return;
        default: return;
        }
    }

    void command(int id, int notification, HWND control) {
        if (id == searchId && notification == EN_CHANGE) {
            wchar_t input[97]{};
            GetWindowTextW(search, input, static_cast<int>(std::size(input)));
            query = input;
            filter();
        } else if (id == widthEditId) {
            if (notification == EN_KILLFOCUS) commitWidthEdit(false);
            if (notification == EN_CHANGE || notification == EN_KILLFOCUS || notification == EN_SETFOCUS)
                invalidateContent();
        } else if (id == defaultsId) {
            const auto language = prefs.language;
            prefs = {};
            prefs.language = language;
            apply();
            InvalidateRect(window, nullptr, FALSE);
        } else if (id >= pageBase && id < pageBase + static_cast<int>(categories.size())) {
            const auto page = static_cast<Page>(id - pageBase);
            editingCorners = false;
            active = page;
            if (active == Page::Performance) refreshMemory();
            if (query.empty()) filter();
            else SetWindowTextW(search, L"");
            SetFocus(nav[static_cast<size_t>(active)]);
        } else if (id >= rowBase && id < rowBase + static_cast<int>(rows.size())) {
            activate(rows[id - rowBase], control);
        } else if (showingFormats() && id >= associationSelect) {
            associationCommand(id);
        }
    }

    void paintAssociations(HDC dc, const RECT& rc) {
        size_t available{}, registered{}, defaults{}, selected{};
        for (const auto& item : associationItems) {
            available += item.format.available;
            registered += item.format.registered;
            defaults += item.format.currentDefault;
            selected += item.selected;
        }
        const auto summary = std::to_wstring(available) + tr(L" 种可打开     ") + std::to_wstring(selected) +
            tr(L" 项勾选     ") + std::to_wstring(registered) + tr(L" 项已登记     ") + std::to_wstring(defaults) + tr(L" 项当前默认");
        const int saved = SaveDC(dc);
        IntersectClipRect(dc, left() - 1, top(), rc.right - dip(24), bottom());
        const int summaryTop = top() - offset + formatSummaryY();
        text(dc, font, colors.muted, summary, {left(), summaryTop, rc.right - dip(32), summaryTop + dip(24)},
             DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        for (size_t i = 0; i < associationGroups.size(); ++i) {
            const auto& group = associationGroups[i];
            if (!group.count) continue;
            auto header = group.header, card = group.card;
            OffsetRect(&header, 0, top() - offset);
            OffsetRect(&card, 0, top() - offset);
            if (card.bottom <= top() || header.top >= bottom()) continue;
            const auto label = std::wstring(tr(formatGroups[i])) + L"  ·  " + std::to_wstring(group.count);
            text(dc, rowTitle, colors.text, label, header, DT_SINGLELINE | DT_VCENTER);
            rounded(dc, card, dip(16), colors.card, colors.border);
        }
        if (visibleAssociations.empty())
            text(dc, font, colors.muted, tr(L"没有匹配的扩展名。"), {left(), summaryTop + dip(25), rc.right, summaryTop + dip(48)},
                 DT_SINGLELINE | DT_VCENTER);
        RestoreDC(dc, saved);
    }

    void paintAssociationFooter(HDC dc, const RECT& rc) {
        const auto pending = pendingAssociations();
        const std::wstring note = !associationNote.empty() ? associationNote :
            pending ? std::to_wstring(pending) + tr(L" 项更改未应用") :
                      tr(L"双击待选择的图片，选择 IppView，再选“始终”或“仅一次”。");
        text(dc, font, colors.muted, note, {left(), bottom() + dip(7), rc.right - dip(24), bottom() + dip(39)},
             DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    }

    void drawContentButton(HWND control, HDC dc, RECT box) {
        RECT visibleBox{};
        const RECT viewport = contentBounds();
        if (!IntersectRect(&visibleBox, &box, &viewport)) return;
        const int saved = SaveDC(dc);
        IntersectClipRect(dc, visibleBox.left, visibleBox.top, visibleBox.right, visibleBox.bottom);
        OffsetViewportOrgEx(dc, box.left, box.top, nullptr);
        drawButton(control, dc, {0, 0, box.right - box.left, box.bottom - box.top});
        RestoreDC(dc, saved);
    }

    void drawContentFace(HDC dc) {
        const RECT area = faceBounds();
        const int saved = SaveDC(dc);
        OffsetViewportOrgEx(dc, -area.left, -area.top, nullptr);
        fill(dc, area, colors.surface);
        paintContent(dc);
        if (!highContrast && limit) drawScrollbar(dc);
        RestoreDC(dc, saved);
    }

    void drawLabel(HDC dc, HFONT face, RECT box, std::wstring_view value, COLORREF ink, COLORREF background) {
        if (value.empty() || !RectVisible(dc, &box)) return;
        if (!labelCache.draw(dc, face, box, value, ink, background, dip(24)))
            drawUiTextOnSurface(dc, face, box, value, ink, background, DT_LEFT);
    }

    void paintContent(HDC dc) {
        const RECT rc = client();
        const RECT area = contentBounds();
        const int saved = SaveDC(dc);
        IntersectClipRect(dc, area.left, area.top, area.right, area.bottom);
        if (!contentFace) fill(dc, area, colors.surface);
        if (!visible.empty() && groups.empty()) {
            RECT group = bounds(0);
            group.bottom = bounds(visible.size() - 1).bottom;
            rounded(dc, group, dip(16), colors.card, colors.border);
        }
        for (const auto& group : groups) {
            RECT card = bounds(group.first);
            const RECT label{card.left + dip(2), card.top - groupSpace(), card.right, card.top - dip(3)};
            drawLabel(dc, groupTitle, label, translate(sectionTitles[static_cast<size_t>(group.section)]),
                      colors.text, colors.surface);
            card.bottom = bounds(group.end - 1).bottom;
            if (card.bottom > area.top && card.top < area.bottom)
                rounded(dc, card, dip(16), colors.card, colors.border);
        }
        for (size_t position = 0; position < visible.size(); ++position) {
            const auto& row = rows[visible[position]];
            const RECT card = bounds(position);
            if (card.bottom <= top() || card.top >= bottom()) continue;
            if (position && (rowGroups.empty() || position != groups[rowGroups[position]].first))
                fill(dc, {card.left + dip(16), card.top, card.right - dip(16), card.top + 1}, colors.border);
            const LONG labelX = card.left + dip(17);
            const LONG labelRight = card.right - rowTextReserve(row);
            const bool menuItem = isMenuVisibility(row);
            const auto title = !query.empty() && menuItem
                ? std::wstring(tr(L"右键菜单")) + L" · " + tr(row.title) : std::wstring{};
            const auto label = title.empty() ? translate(row.title) : std::wstring_view(title);
            if (row.field == Field::GitHubReleases || row.field == Field::UpdateReminder) {
                const auto name = row.field == Field::UpdateReminder && updateView.skipped ? tr(L"已跳过此版本") : tr(row.title);
                const auto details = row.field == Field::GitHubReleases ? description(row) : updateView.version;
                drawLabel(dc, rowTitle, {labelX, card.top + 1, labelRight, card.bottom - 1},
                          std::wstring(name) + L" · " + details, colors.text, colors.card);
            } else if (row.field == Field::Shortcut || (menuItem && !row.description[0])) {
                drawLabel(dc, rowTitle, {labelX, card.top + 1, labelRight, card.bottom - 1},
                          label, colors.text, colors.card);
            } else {
                drawLabel(dc, rowTitle, {labelX, card.top + dip(9), labelRight, card.top + dip(32)},
                          label, colors.text, colors.card);
                const RECT descriptionBox{labelX, card.top + dip(32), labelRight, card.bottom - dip(8)};
                const auto details = description(row);
                if (row.field == Field::ReleaseNotes)
                    text(dc, font, colors.muted, details, descriptionBox, DT_WORDBREAK | DT_END_ELLIPSIS | DT_EDITCONTROL);
                else if (wrapsDescription(row.field)) text(dc, font, colors.muted, details, descriptionBox, DT_WORDBREAK);
                else drawLabel(dc, font, descriptionBox, translate(details), colors.muted, colors.card);
                if (progressBar(row.field) && labelRight > labelX) {
                    const LONG width = labelRight - labelX;
                    const LONG y = card.bottom - dip(13);
                    const bool download = row.field == Field::UpdatePackage;
                    const auto quota = download ? 100u : cacheOptions().quota;
                    const auto used = std::min(download ? updateView.progress : cacheUsage(), quota);
                    const LONG filled = quota ? static_cast<LONG>(width * static_cast<double>(used) / quota) : 0;
                    rounded(dc, {labelX, y, labelRight, y + dip(4)}, dip(4), colors.border, colors.border);
                    if (filled > 0)
                        rounded(dc, {labelX, y, labelX + filled, y + dip(4)}, dip(4), colors.accent, colors.accent);
                }
            }
            const HWND control = actions[visible[position]];
            if (row.field == Field::DefaultReadingWidth) {
                if (const auto* input = widthInput()) {
                    const RECT frame = widthEditFrame(rowButtonBounds(card, row.field));
                    const bool focused = GetFocus() == widthEdit;
                    const COLORREF border = focused && !widthNumber(input->maximum) ? chromePalette(dark, highContrast).danger :
                        focused ? colors.accent : colors.border;
                    rounded(dc, frame, dip(ui::buttonDiameter), colors.card, border);
                    text(dc, font, colors.muted, input->mode == ReadingWidth::Pixels ? L"px" : L"%",
                         {frame.right - dip(27), frame.top, frame.right - dip(4), frame.bottom},
                         DT_SINGLELINE | DT_CENTER | DT_VCENTER);
                }
            }
            if (contentFace && control)
                drawContentButton(control, dc, rowButtonBounds(card, row.field));
        }
        if (visible.empty()) text(dc, font, colors.muted, tr(L"找不到匹配的设置。"), {left(), top(), rc.right, top() + dip(38)}, DT_SINGLELINE);
        if (showingFormats()) {
            paintAssociations(dc, rc);
            if (contentFace) for (size_t i : visibleAssociations) {
                auto box = associationCells[i];
                OffsetRect(&box, 0, -offset);
                drawContentButton(associationItems[i].control, dc, box);
            }
        }
        RestoreDC(dc, saved);
    }

    void paint(HDC dc) {
        const RECT rc = client();
        fill(dc, rc, colors.surface);
        fill(dc, {0, 0, dip(198), rc.bottom}, sidebar());
        fill(dc, {dip(198), 0, dip(198) + 1, rc.bottom}, colors.border);
        const RECT searchFrame{dip(16), dip(22), dip(178), dip(54)};
        rounded(dc, searchFrame, dip(ui::buttonDiameter), colors.card, colors.border);
        drawChromeGlyph(dc, {dip(22), searchFrame.top, dip(42), searchFrame.bottom},
                        Glyph::Search, dpi / 96.0f, colors.muted, colors.card);
        const auto* title = query.empty() || showingFormats() ?
            (active == Page::Appearance && editingCorners ? L"按窗口设置边角" : categories[static_cast<size_t>(active)].text) :
            L"搜索结果";
        drawLabel(dc, heading, {left(), dip(23), rc.right - dip(27), dip(64)},
                  translate(title), colors.text, colors.surface);
        if (!contentFace) paintContent(dc);
        fill(dc, {left(), bottom(), rc.right - dip(32), bottom() + 1}, colors.border);
        if (showingFormats()) { paintAssociationFooter(dc, rc); return; }
        if (saveFailed) text(dc, font, colors.text, tr(L"设置已生效，配置文件保存失败。"),
            {left() + dip(140), rc.bottom - dip(48), rc.right - dip(32), rc.bottom - dip(12)}, DT_SINGLELINE | DT_VCENTER);
    }

    void drawAssociationItem(HDC dc, const RECT& box, const AssociationItem& item, bool hot) {
        if (hot && item.format.available) rounded(dc, box, dip(9), colors.hover, colors.hover);
        const LONG y = (box.bottom - dip(17)) / 2;
        const RECT check{dip(8), y, dip(25), y + dip(17)};
        const COLORREF mark = highContrast ? GetSysColor(COLOR_HIGHLIGHTTEXT) :
            dark ? RGB(16, 36, 54) : RGB(255, 255, 255);
        rounded(dc, check, dip(5), item.selected ? colors.accent : colors.surface,
                item.selected ? colors.accent : colors.border);
        if (item.selected) {
            const POINT points[]{{dip(12), y + dip(8)}, {dip(15), y + dip(11)}, {dip(21), y + dip(5)}};
            const auto pen = CreatePen(PS_SOLID, std::max(1, dip(2)), mark);
            const auto old = SelectObject(dc, pen);
            Polyline(dc, points, static_cast<int>(std::size(points)));
            SelectObject(dc, old);
            DeleteObject(pen);
        }
        const auto* status = !item.format.available ? tr(L"缺解码组件") : item.format.currentDefault ? tr(L"当前默认") :
            item.format.registered ? (item.format.needsChoice ? tr(L"待选择") : tr(L"其他应用")) : nullptr;
        const LONG labelEnd = status ? box.right - dip(80) : box.right - dip(6);
        text(dc, font, item.format.available ? colors.text : colors.muted, item.format.extension,
             {dip(34), 0, labelEnd, box.bottom}, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        if (status) text(dc, font, item.format.currentDefault && item.format.available ? colors.accent : colors.muted,
                         status, {labelEnd, 0, box.right - dip(8), box.bottom},
                         DT_SINGLELINE | DT_VCENTER | DT_RIGHT | DT_END_ELLIPSIS);
    }

    void drawButton(HWND button, HDC dc, RECT box) {
        const int id = GetDlgCtrlID(button);
        const bool hot = IsWindowEnabled(button) && hovered == button;
        const bool focused = hasKeyboardFocus(button);
        const bool isNav = id >= pageBase && id < pageBase + static_cast<int>(nav.size());
        const bool associationAction = id >= associationSelect && id <= associationWindows;
        const bool rowControl = id >= rowBase && id < rowBase + static_cast<int>(rows.size());
        const Field field = rowControl ? rows[id - rowBase].field : Field::About;
        const COLORREF parent = isNav ? sidebar() : id == defaultsId || associationAction ? colors.surface : colors.card;
        fill(dc, box, parent);
        if (isNav) {
            const size_t i = static_cast<size_t>(id - pageBase);
            const bool selected = (query.empty() || showingFormats()) && static_cast<size_t>(active) == i;
            const COLORREF background = selected ? colors.active : hot || focused ? colors.hover : parent;
            if (selected || hot || focused)
                rounded(dc, box, dip(ui::buttonDiameter), background, selected ? colors.text : focused ? colors.accent : background);
            if (highContrast && selected) rounded(dc, {dip(4), dip(9), dip(7), box.bottom - dip(9)}, dip(4), colors.accent, colors.accent);
            const COLORREF icon = selected ? colors.accent : colors.text;
            drawChromeGlyph(dc, {dip(11), 0, dip(37), box.bottom}, categories[i].glyph,
                            dpi / 96.0f, icon, background);
            text(dc, rowTitle, colors.text, categories[i].text,
                 {dip(41), 0, box.right - dip(4), box.bottom}, DT_SINGLELINE | DT_VCENTER);
        } else if (id >= associationBase && id < associationBase + static_cast<int>(associationItems.size())) {
            drawAssociationItem(dc, box, associationItems[id - associationBase], hot);
        } else if (associationAction) {
            const bool enabled = IsWindowEnabled(button) != FALSE;
            const bool primary = id == associationApply && enabled;
            const COLORREF background = primary ? colors.accent : hot && enabled ? colors.hover : colors.card;
            const COLORREF ink = primary ? (highContrast ? GetSysColor(COLOR_HIGHLIGHTTEXT) :
                dark ? RGB(16, 36, 54) : RGB(255, 255, 255)) : enabled ? colors.text : colors.muted;
            wchar_t label[40]{};
            GetWindowTextW(button, label, static_cast<int>(std::size(label)));
            rounded(dc, box, dip(12), background, primary ? background : colors.border);
            text(dc, font, ink, label, box, DT_SINGLELINE | DT_CENTER | DT_VCENTER);
        } else {
            const auto label = rowControl ? value(rows[id - rowBase]) : tr(L"恢复默认");
            if (rowControl && rows[id - rowBase].toggle) {
                const bool on = prefs.*rows[id - rowBase].toggle;
                const COLORREF track = on ? colors.accent : colors.card;
                const COLORREF knob = !on ? colors.muted : highContrast ? GetSysColor(COLOR_HIGHLIGHTTEXT) :
                    dark ? RGB(16, 36, 54) : ui::white;
                const LONG y = (box.bottom - dip(20)) / 2;
                RECT slider{box.right - dip(44), y, box.right - dip(4), y + dip(20)};
                drawChromeSwitch(dc, slider, dpi / 96.0f, on, parent, track, on ? track : colors.border, knob);
                text(dc, font, colors.muted, label, {dip(25), 0, slider.left - dip(7), box.bottom},
                     DT_SINGLELINE | DT_VCENTER | DT_RIGHT);
            } else if (previewTiles(field)) {
                const auto labels = choiceLabels(field);
                const int selected = currentChoice(field);
                for (int index = 0; index < 2; ++index) {
                    const LONG x = index ? box.right - dip(ui::previewTileWidth) : box.left;
                    const RECT tile{x, box.top, x + dip(ui::previewTileWidth), box.bottom};
                    const COLORREF surface = selected == index ? colors.active : hot ? colors.hover : colors.surface;
                    const COLORREF ink = selected == index ? colors.accent : colors.muted;
                    rounded(dc, tile, dip(ui::buttonDiameter), surface, selected == index ? ink : colors.border);
                    const LONG center = (tile.left + tile.right) / 2;
                    const LONG y = tile.top + dip(10);
                    const bool menu = field == Field::MenuStyle;
                    const int halfWidth = dip(menu ? 17 : 23);
                    rounded(dc, {center - halfWidth, y, center + halfWidth, y + dip(28)}, dip(5), surface, ink);
                    for (int line = 0; line < 3; ++line) {
                        const LONG left = menu ? center - dip(index ? 13 : 7) : center - halfWidth + dip(5);
                        const LONG baseline = y + dip(menu ? 7 + line * 6 : line == 0 ? 6 : 20);
                        const LONG right = menu ? center + dip(10) : line == 1 && index ? center : center + halfWidth - dip(5);
                        fill(dc, {left, baseline, right, baseline + 1}, ink);
                        if (!menu && line == 1) break;
                    }
                    const auto caption = menu && index == 0 ? std::wstring_view(L"Windows 11") : translate(labels[index]);
                    drawUiTextOnSurface(dc, font, {tile.left + dip(4), tile.top + dip(40), tile.right - dip(4), tile.bottom - dip(3)},
                                        caption, selected == index ? colors.accent : colors.text, surface, DT_CENTER);
                }
            } else {
                const COLORREF background = hot ? colors.hover : colors.surface;
                rounded(dc, box, dip(12), background, colors.border);
                if (segmented(field, dc, box.right - box.left)) {
                    const auto labels = choiceLabels(field);
                    const int selected = currentChoice(field);
                    const int count = static_cast<int>(labels.size());
                    const LONG width = box.right - box.left;
                    for (int index = 0; index < count; ++index) {
                        const RECT segment{box.left + index * width / count + dip(2), box.top + dip(2),
                            box.left + (index + 1) * width / count - dip(2), box.bottom - dip(2)};
                        if (index == selected) {
                            rounded(dc, segment, dip(ui::buttonDiameter), colors.active, colors.active);
                            drawSelectionMark(dc, segment, 1, colors.accent);
                        }
                        text(dc, font, index == selected ? colors.accent : colors.text, labels[index],
                             segment, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_END_ELLIPSIS);
                    }
                } else if (isChoice(field)) {
                    int labelStart = dip(12);
                    if (field == Field::CanvasColor && prefs.canvasColor) {
                        RECT swatch{dip(10), dip(9), dip(26), box.bottom - dip(9)};
                        rounded(dc, swatch, dip(4), *prefs.canvasColor, colors.border);
                        labelStart = dip(34);
                    }
                    const RECT labelBox{box.left + labelStart, box.top, box.right - dip(30), box.bottom};
                    text(dc, font, colors.text, label, labelBox, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
                    const LONG x = box.right - dip(15), y = (box.top + box.bottom) / 2;
                    const RECT arrow{x - dip(7), y - dip(7), x + dip(7), y + dip(7)};
                    drawChromeGlyph(dc, arrow, choiceAnchor == button ? Glyph::ChevronUp : Glyph::ChevronDown,
                                    dpi / 96.0f, IsWindowEnabled(button) ? colors.text : colors.muted, background);
                } else text(dc, font, IsWindowEnabled(button) ? colors.text : colors.muted,
                            label, box, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_END_ELLIPSIS);
            }
            if (rowControl && rows[id - rowBase].page == Page::About) drawKeyboardFocus(button, dc, box, colors.accent);
        }
    }

    void setTheme(bool useDark, bool contrast) {
        labelCache.clear();
        const bool geometryChanged = highContrast != contrast;
        dark = useDark;
        highContrast = contrast;
        colors = dark ? darkSettings : lightSettings;
        if (contrast) colors = {GetSysColor(COLOR_WINDOW), GetSysColor(COLOR_BTNFACE), GetSysColor(COLOR_WINDOWTEXT),
            GetSysColor(COLOR_WINDOWTEXT), GetSysColor(COLOR_WINDOWTEXT), GetSysColor(COLOR_BTNFACE),
            GetSysColor(COLOR_BTNFACE), GetSysColor(COLOR_HIGHLIGHT), GetSysColor(COLOR_WINDOW)};
        if (!window) return;
        if (editBrush) DeleteObject(editBrush);
        editBrush = CreateSolidBrush(colors.card);
        styleChromeWindow(window, colors.surface, dark, contrast, CornerTarget::Settings);
        if (geometryChanged) {
            layout();
            return;
        }
        layoutContentFace();
        RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
    }

    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wp, LPARAM lp) {
        if (message == WM_NCCREATE) {
            auto* self = static_cast<Impl*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
            self->window = window;
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        auto* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (!self) return DefWindowProcW(window, message, wp, lp);
        switch (message) {
        case WM_CREATE:
            self->create();
            SetTimer(window, cacheUsageTimer, 1500, nullptr);
            return 0;
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: {
            PAINTSTRUCT paint{};
            auto* dc = BeginPaint(window, &paint);
            if (!IsRectEmpty(&paint.rcPaint)) {
                if (self->buffered) paintBuffered(dc, paint.rcPaint, [&](HDC target) { self->paint(target); }, BPBF_TOPDOWNDIB);
                else self->paint(dc);
            }
            EndPaint(window, &paint);
            return 0;
        }
        // The child paints once through WM_PAINT. Button state changes can also request synchronous owner drawing.
        case WM_DRAWITEM: return TRUE;
        case WM_CTLCOLORBTN:
            SetBkMode(reinterpret_cast<HDC>(wp), TRANSPARENT);
            return reinterpret_cast<LRESULT>(GetStockObject(NULL_BRUSH));
        case WM_CTLCOLOREDIT: {
            const auto dc = reinterpret_cast<HDC>(wp);
            SetTextColor(dc, self->colors.text);
            SetBkColor(dc, self->colors.card);
            return reinterpret_cast<LRESULT>(self->editBrush);
        }
        case WM_COMMAND: self->command(LOWORD(wp), HIWORD(wp), reinterpret_cast<HWND>(lp)); return 0;
        case WM_TIMER:
            if (wp == cacheUsageTimer && IsWindowVisible(window)) {
                const auto shown = std::ranges::any_of(self->visible, [](size_t i) {
                    return rows[i].field == Field::DiskCacheStatus;
                });
                const auto last = self->measuredCacheBytes;
                if (shown && self->cacheUsage() != last) self->invalidateContent();
                return 0;
            }
            break;
        case WM_CLOSE: self->close(); return 0;
        case WM_DESTROY: self->endScrollbarDrag(false); return 0;
        case WM_ACTIVATE:
            if (LOWORD(wp) == WA_INACTIVE) self->closeChoices();
            else if (self->showingFormats() && !self->associationItems.empty())
                self->refreshAssociations(self->pendingAssociations());
            break;
        case WM_LBUTTONDOWN: case WM_RBUTTONDOWN: case WM_NCLBUTTONDOWN:
            self->closeChoices(true);
            if (GetFocus() == self->widthEdit) SetFocus(window);
            break;
        case WM_SIZE: if (wp != SIZE_MINIMIZED) self->layout(true); return 0;
        case WM_MOUSEWHEEL: self->scrollTo(self->offset - GET_WHEEL_DELTA_WPARAM(wp) * self->step() / WHEEL_DELTA); return 0;
        case scrollDragMessage:
            self->scrollDragQueued = false;
            if (self->scrollbarDrag) self->scrollTo(self->dragOffset);
            return 0;
        case contentRedrawMessage:
            self->contentRedrawQueued = false;
            if (self->contentFace) InvalidateRect(self->contentFace, nullptr, FALSE);
            return 0;
        case WM_VSCROLL:
            if (LOWORD(wp) == SB_LINEUP) self->scrollTo(self->offset - self->step());
            if (LOWORD(wp) == SB_LINEDOWN) self->scrollTo(self->offset + self->step());
            if (LOWORD(wp) == SB_PAGEUP) self->scrollTo(self->offset - (self->bottom() - self->top()));
            if (LOWORD(wp) == SB_PAGEDOWN) self->scrollTo(self->offset + (self->bottom() - self->top()));
            if (LOWORD(wp) == SB_TOP) self->scrollTo(0);
            if (LOWORD(wp) == SB_BOTTOM) self->scrollTo(self->limit);
            if (LOWORD(wp) == SB_THUMBTRACK || LOWORD(wp) == SB_THUMBPOSITION) self->scrollTo(HIWORD(wp));
            return 0;
        case WM_GETMINMAXINFO: {
            auto* info = reinterpret_cast<MINMAXINFO*>(lp);
            info->ptMinTrackSize = {self->dip(790), self->dip(555)};
            return 0;
        }
        case WM_DPICHANGED: {
            const auto& next = *reinterpret_cast<const RECT*>(lp);
            SetWindowPos(window, nullptr, next.left, next.top, next.right - next.left, next.bottom - next.top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            self->setDpi();
            self->filter();
            return 0;
        }
        case WM_NCDESTROY:
            KillTimer(window, cacheUsageTimer);
            self->closeChoices();
            if (self->buffered) BufferedPaintUnInit();
            self->buffered = false;
            self->releaseDrawing();
            self->associationItems.clear();
            self->visibleAssociations.clear();
            self->associationCells.clear();
            self->associationActions = {};
            self->associationNote.clear();
            self->formatsExpanded = false;
            self->window = self->search = self->widthEdit = nullptr;
            self->scrollbar = self->contentFace = nullptr;
            self->scrollbarDrag.reset();
            self->scrollDragQueued = false;
            self->contentRedrawQueued = false;
            self->query.clear();
            SetWindowLongPtrW(window, GWLP_USERDATA, 0);
            break;
        }
        return DefWindowProcW(window, message, wp, lp);
    }
};

SettingsWindow::SettingsWindow(Preferences& preferences, const std::filesystem::path& path, std::function<void()> changed)
    : impl_(std::make_unique<Impl>(preferences, path, std::move(changed))) {}
SettingsWindow::~SettingsWindow() = default;

void SettingsWindow::setUpdateHandler(std::function<void(UpdateAction, HWND)> handler) {
    impl_->updateHandler = std::move(handler);
}

void SettingsWindow::setUpdateView(const UpdateView& view) {
    auto& self = *impl_;
    if (self.updateView == view) return;
    const auto previous = self.updateView.phase;
    self.updateView = view;
    if (!self.window || self.displayedLanguage != uiLanguage()) return;
    if (std::ranges::none_of(self.visible, [](size_t i) { return updateField(rows[i].field); })) return;
    if (previous == UpdatePhase::Downloading && view.phase == previous) {
        self.syncAction(packageRow);
        self.invalidateContent();
        if (!self.contentFace) InvalidateRect(self.window, nullptr, FALSE);
        return;
    }
    // A press on Cancel must never activate Install when the transfer finishes before release.
    if (previous == UpdatePhase::Downloading) {
        const HWND button = self.actions[packageRow];
        SendMessageW(button, WM_CANCELMODE, 0, 0);
        if (GetCapture() == button) ReleaseCapture();
    }
    self.filter(true);
}

void SettingsWindow::openUpdates(HWND owner, HWND fallbackFocus) {
    auto& self = *impl_;
    self.active = Page::About;
    self.editingCorners = false;
    if (self.window) {
        if (self.query.empty()) self.filter();
        else SetWindowTextW(self.search, L"");
    }
    open(owner, fallbackFocus);
    if (!self.window) return;
    const HWND action = self.actions[self.showUpdateRow(Field::UpdatePackage) ? packageRow : checkRow];
    if (IsWindowVisible(action) && IsWindowEnabled(action)) SetFocus(action);
}

void SettingsWindow::open(HWND owner, HWND fallbackFocus) {
    auto& self = *impl_;
    if (self.window) {
        ShowWindow(self.window, SW_SHOW);
        SetForegroundWindow(self.window);
        return;
    }

    self.returnFocus = GetFocus();
    if (self.returnFocus != owner && !IsChild(owner, self.returnFocus)) self.returnFocus = nullptr;
    self.fallbackFocus = fallbackFocus;
    HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSEXW info{sizeof(WNDCLASSEXW)};
    info.hInstance = instance;
    info.lpfnWndProc = Impl::procedure;
    info.lpszClassName = className;
    info.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    info.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(101));
    if (!RegisterClassExW(&info) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return;
    self.dpi = windowDpi(owner);
    RECT ownerRect{};
    GetWindowRect(owner, &ownerRect);
    MONITORINFO monitor{sizeof(MONITORINFO)};
    GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &monitor);
    const int width = std::min(self.dip(890), static_cast<int>(monitor.rcWork.right - monitor.rcWork.left));
    const int height = std::min(self.dip(625), static_cast<int>(monitor.rcWork.bottom - monitor.rcWork.top));
    const int x = std::clamp(static_cast<int>((ownerRect.left + ownerRect.right - width) / 2),
        static_cast<int>(monitor.rcWork.left), static_cast<int>(monitor.rcWork.right) - width);
    const int y = std::clamp(static_cast<int>((ownerRect.top + ownerRect.bottom - height) / 2),
        static_cast<int>(monitor.rcWork.top), static_cast<int>(monitor.rcWork.bottom) - height);
    if (CreateWindowExW(WS_EX_CONTROLPARENT, className, tr(L"IppView 设置"),
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME | WS_CLIPCHILDREN,
        x, y, width, height, owner, nullptr, instance, &self)) {
        self.setTheme(self.dark, self.highContrast);
        showPreparedToolWindow(self.window, self.highContrast, self.nav[static_cast<size_t>(self.active)]);
    }
}

void SettingsWindow::update(bool dark, bool highContrast) {
    if (impl_->dark == dark && impl_->highContrast == highContrast && !highContrast) {
        if (impl_->window) styleChromeWindow(impl_->window, impl_->colors.surface, dark, highContrast, CornerTarget::Settings);
        return;
    }
    impl_->setTheme(dark, highContrast);
}

void SettingsWindow::refreshValues(bool saved) {
    impl_->refreshValues(saved);
}

void SettingsWindow::writeDiagnostics(std::FILE* report) const {
    const auto& counts = impl_->counts;
    std::fprintf(report, "settingsCallbacks=%u\nsettingsPasses=%u\nsettingsLayouts=%u\n"
                        "settingsActionWrites=%u\nsettingsWidthWrites=%u\nsettingsSaveFailed=%d\n",
                 counts.callbacks, counts.passes, counts.layouts, counts.actionWrites, counts.widthWrites,
                 static_cast<int>(impl_->saveFailed));
}

bool SettingsWindow::handle(MSG& message) {
    auto& self = *impl_;
    if (self.choices && (message.hwnd == self.choices || IsChild(self.choices, message.hwnd))) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
        return true;
    }
    if (!self.window || (message.hwnd != self.window && !IsChild(self.window, message.hwnd))) return false;
    if (message.message == WM_KEYDOWN && message.wParam == VK_RETURN) {
        const int index = GetDlgCtrlID(message.hwnd) - rowBase;
        if (index >= 0 && index < static_cast<int>(rows.size()) && rows[index].page == Page::About) {
            if (!(message.lParam & (1LL << 30)) && IsWindowEnabled(message.hwnd))
                SendMessageW(message.hwnd, BM_CLICK, 0, 0);
            return true;
        }
    }
    if (message.message == WM_KEYDOWN && message.hwnd == self.widthEdit) {
        if (message.wParam == VK_RETURN) { self.commitWidthEdit(true); return true; }
        if (message.wParam == VK_ESCAPE) {
            self.syncWidthEdit();
            SetFocus(self.actions[readingWidthRow]);
            return true;
        }
        if (message.wParam == 'A' && GetKeyState(VK_CONTROL) < 0) {
            SendMessageW(self.widthEdit, EM_SETSEL, 0, -1);
            return true;
        }
    }
    if (message.message == WM_KEYDOWN && message.wParam == VK_ESCAPE) { self.close(); return true; }
    if (message.message == WM_KEYDOWN && message.wParam == 'F' && GetKeyState(VK_CONTROL) < 0) {
        SetFocus(self.search);
        SendMessageW(self.search, EM_SETSEL, 0, -1);
        return true;
    }
    if (message.message == WM_KEYDOWN && message.hwnd != self.search &&
        (message.wParam == VK_PRIOR || message.wParam == VK_NEXT) && self.limit) {
        const int distance = std::max(self.step(), self.bottom() - self.top() - self.step());
        self.scrollTo(self.offset + (message.wParam == VK_NEXT ? distance : -distance));
        return true;
    }
    if (!IsDialogMessageW(self.window, &message)) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return true;
}

} // namespace ippview
