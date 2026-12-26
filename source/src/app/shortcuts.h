#pragma once

#include <windows.h>
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>

namespace ippview {

enum Command : WORD {
    Open = 100, Previous, Next, ZoomOut, ZoomIn, Fit, Actual, FitWidth, RotateLeft, RotateRight,
    ImageInfo, Options, Fullscreen, Pin, ShowOverview, FileLocation, SaveOriginal, CopyOriginal, PageBack, PageNext,
    CopyPicture, PastePicture, CopyName, CopyFullPath, CopyDirectory, CopyResolution,
    RenamePicture, DeletePicture, ExportPicture, PrintPicture, DesktopPicture, OpenWith,
    FlipHorizontal, FlipVertical, Borderless, Exit, ExportFrame,
    CaptionMinimize, CaptionMaximize, ToggleThumbnails, RawEmbedded, RawFull, CaptionMore, SlideShow, SharePicture, ShareWithWindows,
    NavigatorChoice = 150,
    ThemeChoice = 160,
    FirstPicture = 170, LastPicture,
    EditPicture = 174, BottomOverflow, AlbumOverflow, LongImageReading,
    ReadingWidthMenu, ReadingLock, ReadingExit, ReadingComfortable, ReadingWide, ReadingFit, WebtoonReading,
    ArchiveEncodingAuto, ArchiveEncoding437, ArchiveEncoding936, ArchiveEncoding932, ArchiveUnlock,
    ScanQr, RecognizeText,
    RecognizeRegion = 193,
    PlayLivePhoto = 211,
    FolderSortMenu, FolderSortExplorer, FolderSortName, FolderSortModified, FolderSortCreated,
    FolderSortSize, FolderSortType, FolderSortAscending, FolderSortDescending, CompareSdr, CompressPicture,
    SwitchRawJpeg, ToggleHdr,
    ForgetImage = 225, ForgetChapter, ClearReadingProgress, RememberReading,
    ComparePin = 230, CompareSwitch, CompareSplit, CompareSync, CompareClear,
    TogglePick, PickedOnly, ClearPicks, CopyPickedPaths, InspectPixel,
    ReadingActual = 240, ReadingPercent, ReadingPixels, ReadingWindowPercent, ReadingSaveDefault, ReadingRestoreDefault,
    ShowPhotoshopLayers,
};

enum KeyModifiers : std::uint8_t { Shift = 1, Ctrl = 2, Alt = 4 };

struct KeyChord {
    std::uint8_t key{}, modifiers{};
    bool operator==(const KeyChord&) const = default;
};

struct ShortcutAction {
    Command command;
    const wchar_t* key;
    const wchar_t* label;
    std::array<KeyChord, 3> defaults{};
};

inline constexpr std::array shortcutActions{
    ShortcutAction{Open, L"open", L"打开图片", {{{'O', Ctrl}}}},
    ShortcutAction{Options, L"settings", L"打开设置", {{{VK_OEM_COMMA, Ctrl}}}},
    ShortcutAction{Previous, L"previous", L"上一张", {{{VK_LEFT}, {VK_PRIOR}, {VK_SPACE, Shift}}}},
    ShortcutAction{Next, L"next", L"下一张", {{{VK_RIGHT}, {VK_NEXT}, {VK_SPACE}}}},
    ShortcutAction{FirstPicture, L"first", L"第一张", {{{VK_HOME}}}},
    ShortcutAction{LastPicture, L"last", L"最后一张", {{{VK_END}}}},
    ShortcutAction{PageBack, L"pageBack", L"上一页图片", {{{VK_PRIOR, Alt}}}},
    ShortcutAction{PageNext, L"pageNext", L"下一页图片", {{{VK_NEXT, Alt}}}},
    ShortcutAction{ZoomIn, L"zoomIn", L"放大", {{{VK_ADD}, {VK_OEM_PLUS}, {VK_OEM_PLUS, Shift}}}},
    ShortcutAction{ZoomOut, L"zoomOut", L"缩小", {{{VK_SUBTRACT}, {VK_OEM_MINUS}, {VK_OEM_MINUS, Shift}}}},
    ShortcutAction{Fit, L"fit", L"适应窗口", {{{'0', Ctrl}, {'F'}}}},
    ShortcutAction{Actual, L"actual", L"实际大小", {{{'1', Ctrl}}}},
    ShortcutAction{FitWidth, L"fitWidth", L"适应宽度"},
    ShortcutAction{LongImageReading, L"longImageReading", L"长图阅读"},
    ShortcutAction{WebtoonReading, L"webtoonReading", L"条漫连续阅读"},
    ShortcutAction{RotateLeft, L"rotateLeft", L"向左旋转", {{{'L', Ctrl}}}},
    ShortcutAction{RotateRight, L"rotateRight", L"向右旋转", {{{'R', Ctrl}}}},
    ShortcutAction{FlipHorizontal, L"flipHorizontal", L"水平翻转"},
    ShortcutAction{FlipVertical, L"flipVertical", L"垂直翻转"},
    ShortcutAction{Borderless, L"borderless", L"无边框模式", {{{VK_F10}}}},
    ShortcutAction{Fullscreen, L"fullscreen", L"全屏模式", {{{VK_F11}}}},
    ShortcutAction{Pin, L"pin", L"窗口置顶"},
    ShortcutAction{ToggleThumbnails, L"thumbnails", L"目录缩略图带", {{{'T', Ctrl}}}},
    ShortcutAction{ShowOverview, L"navigator", L"切换导航器"},
    ShortcutAction{ImageInfo, L"imageInfo", L"图片信息"},
    ShortcutAction{CopyPicture, L"copyPicture", L"复制图片", {{{'C', Ctrl}}}},
    ShortcutAction{CopyOriginal, L"copyOriginal", L"复制原文件", {{{'C', Ctrl | Shift}}}},
    ShortcutAction{PastePicture, L"paste", L"从剪贴板打开", {{{'V', Ctrl}}}},
    ShortcutAction{CopyName, L"copyName", L"复制文件名"},
    ShortcutAction{CopyFullPath, L"copyPath", L"复制完整路径"},
    ShortcutAction{CopyDirectory, L"copyDirectory", L"复制所在文件夹路径"},
    ShortcutAction{CopyResolution, L"copyResolution", L"复制分辨率"},
    ShortcutAction{FileLocation, L"fileLocation", L"在资源管理器中定位", {{{'O', Ctrl | Shift}}}},
    ShortcutAction{RenamePicture, L"rename", L"重命名", {{{VK_F2}}}},
    ShortcutAction{DeletePicture, L"delete", L"删除图片", {{{VK_DELETE}}}},
    ShortcutAction{SaveOriginal, L"saveOriginal", L"另存原文件", {{{'S', Ctrl}}}},
    ShortcutAction{OpenWith, L"openWith", L"打开方式"},
    ShortcutAction{ExportPicture, L"export", L"导出当前图像为 PNG"},
    ShortcutAction{PrintPicture, L"print", L"打印", {{{'P', Ctrl}}}},
    ShortcutAction{DesktopPicture, L"wallpaper", L"设为桌面壁纸"},
    ShortcutAction{ScanQr, L"scanQr", L"扫描二维码"},
    ShortcutAction{RecognizeText, L"recognizeText", L"识别图中文字"},
    ShortcutAction{RecognizeRegion, L"recognizeRegion", L"框选识字"},
    ShortcutAction{CompareSdr, L"compareSdr", L"按住对照 SDR", {{{'H'}}}},
    ShortcutAction{ComparePin, L"comparePin", L"固定参考图 A", {{{'A', Ctrl | Shift}}}},
    ShortcutAction{CompareSwitch, L"compareSwitch", L"切换 A / B", {{{'A'}}}},
    ShortcutAction{CompareSplit, L"compareSplit", L"并排对比", {{{'A', Shift}}}},
    ShortcutAction{CompareSync, L"compareSync", L"联动缩放和平移"},
    ShortcutAction{CompareClear, L"compareClear", L"解除对比"},
    ShortcutAction{TogglePick, L"togglePick", L"标记这张图片", {{{'M'}}}},
    ShortcutAction{PickedOnly, L"pickedOnly", L"仅看已选", {{{'M', Shift}}}},
    ShortcutAction{ClearPicks, L"clearPicks", L"清除全部标记"},
    ShortcutAction{CopyPickedPaths, L"copyPickedPaths", L"复制已选路径"},
    ShortcutAction{InspectPixel, L"inspectPixel", L"像素检查", {{{'I'}}}},
};

// Empty optional uses all defaults. A chord with no key disables the action's shortcuts.
using ShortcutBindings = std::array<std::optional<KeyChord>, shortcutActions.size()>;

[[nodiscard]] constexpr std::span<const KeyChord> effectiveShortcuts(const ShortcutBindings& bindings, size_t index) {
    if (const auto& binding = bindings[index]) return binding->key ? std::span(&*binding, 1) : std::span<const KeyChord>{};
    const auto& defaults = shortcutActions[index].defaults;
    size_t count = 0;
    while (count < defaults.size() && defaults[count].key) ++count;
    return {defaults.data(), count};
}

[[nodiscard]] constexpr const ShortcutAction* shortcutConflict(const ShortcutBindings& bindings,
                                                                size_t index, std::optional<KeyChord> value) {
    const auto proposed = value ? std::span<const KeyChord>(&*value, value->key ? 1 : 0) :
                                 std::span<const KeyChord>(shortcutActions[index].defaults);
    for (size_t other = 0; other < shortcutActions.size(); ++other) {
        if (other == index) continue;
        const auto active = effectiveShortcuts(bindings, other);
        for (const auto chord : proposed)
            for (const auto bound : active)
                if (chord == bound) return &shortcutActions[other];
    }
    return nullptr;
}

[[nodiscard]] constexpr std::optional<Command> shortcutCommand(const ShortcutBindings& bindings, KeyChord chord) {
    for (size_t i = 0; i < shortcutActions.size(); ++i) {
        for (const auto bound : effectiveShortcuts(bindings, i))
            if (chord == bound) return shortcutActions[i].command;
    }
    return {};
}

[[nodiscard]] constexpr KeyChord primaryShortcut(const ShortcutBindings& bindings, Command id) {
    for (size_t i = 0; i < shortcutActions.size(); ++i) {
        if (shortcutActions[i].command != id) continue;
        const auto active = effectiveShortcuts(bindings, i);
        return active.empty() ? KeyChord{} : active.front();
    }
    return {};
}

KeyChord readKeyChord(WPARAM key);
bool isModifierKey(WPARAM key);
bool validShortcut(KeyChord chord);
std::wstring shortcutLabel(KeyChord chord);
std::wstring shortcutLabel(const ShortcutBindings& bindings, size_t index);
std::wstring primaryShortcutLabel(const ShortcutBindings& bindings, Command command);
bool editShortcut(HWND owner, ShortcutBindings& bindings, size_t index, bool dark, bool highContrast);

} // namespace ippview
