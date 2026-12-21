#pragma once

#include "shortcuts.h"
#include <string_view>
#include <utility>

namespace ippview {

// Mode restrictions apply before cancelling a crop. They never authorize a file operation.
struct CommandMode {
    bool archive, webtoon;

    [[nodiscard]] constexpr bool allows(Command id) const {
        if (archive && (id == RenamePicture || id == DeletePicture || id == OpenWith ||
                        id == CopyOriginal || id == ShareWithWindows)) return false;
        if (!webtoon) return true;
        switch (id) {
        case RotateLeft: case RotateRight: case FlipHorizontal: case FlipVertical:
        case EditPicture: case ImageInfo: case RenamePicture: case DeletePicture: case ExportPicture: case CompressPicture:
        case PrintPicture: case DesktopPicture: case SaveOriginal: case CopyPicture: case CopyOriginal:
        case CopyName: case CopyFullPath: case CopyDirectory: case CopyResolution: case ExportFrame:
        case SharePicture: case ShareWithWindows: case OpenWith: case FileLocation:
        case PageBack: case PageNext: case SlideShow: case ShowOverview:
            return false;
        default:
            return true;
        }
    }
};

struct PictureSource {
    bool image, path, archive;

    [[nodiscard]] constexpr bool hasFile() const { return image && path && !archive; }
    [[nodiscard]] constexpr bool galleryEnabled(Command id) const {
        return id == DeletePicture ? hasFile() : image;
    }
    // In R48 the lock affects execution only. Both rotation and flipping stop scrolling after this check.
    [[nodiscard]] constexpr bool canTransform(bool readingLocked) const { return image && !readingLocked; }
};

[[nodiscard]] constexpr bool canExtractOriginal(bool loading, bool extracting, auto entryIsOk) {
    return !loading && !extracting && entryIsOk();
}

[[nodiscard]] constexpr std::optional<unsigned> adjacentPage(Command id, unsigned current, unsigned count) {
    if (id == PageBack && current > 0) return current - 1;
    if (id == PageNext && current + 1 < count) return current + 1;
    return {};
}

[[nodiscard]] constexpr bool canStartSlideshow(bool image, size_t count) {
    return image && count > 1;
}

[[nodiscard]] constexpr bool shouldStopSlideshow(bool image, bool loading, auto canAdvance) {
    return image ? !canAdvance() : !loading;
}

[[nodiscard]] constexpr bool toolbarEnabled(Command id, bool picture, auto slideshow,
                                            auto thumbnails, auto navigate) {
    switch (id) {
    case Open: case Options: return true;
    case SlideShow: return slideshow();
    case ToggleThumbnails: return thumbnails();
    case Previous: case Next: return navigate(id == Previous ? 0u : 1u);
    default: return picture;
    }
}

template<size_t Count>
[[nodiscard]] constexpr std::optional<size_t> choiceIndex(Command id, Command first) {
    if (id < first || static_cast<size_t>(id - first) >= Count) return {};
    return static_cast<size_t>(id - first);
}

[[nodiscard]] constexpr bool readingChecked(Command id, bool reading, bool webtoon) {
    return id == WebtoonReading ? webtoon : reading && !webtoon;
}

[[nodiscard]] constexpr bool rawChecked(Command id, bool full) {
    return (id == RawFull) == full;
}

struct MenuGroups {
    bool quick, copy, files, output, transforms;
    [[nodiscard]] constexpr bool showFiles() const { return !quick && files; }
    [[nodiscard]] constexpr bool showCopy() const { return !quick && copy; }
    [[nodiscard]] constexpr bool showOutput() const { return !quick && output; }
    [[nodiscard]] constexpr bool showTransforms() const { return !quick && transforms; }
};

struct CommandItem {
    std::wstring text;
    UINT flags;
};

// Only regular command items use shortcuts. Callers own translation, group visibility and check marks.
[[nodiscard]] inline CommandItem commandItem(Command id, std::wstring_view translated, std::wstring_view shortcut,
                                              bool local, bool checked, auto modeAllows) {
    const bool enabled = local && modeAllows(id);
    std::wstring text(translated);
    if (!shortcut.empty()) {
        text.push_back(L'\t');
        text.append(shortcut);
    }
    return {std::move(text), MF_STRING | (checked ? MF_CHECKED : 0u) | (enabled ? 0u : MF_GRAYED)};
}

// Transfer focus before disabling the button. SetFocus may itself deliver window messages.
inline void updateButtonEnabled(bool enabled, auto focused, auto focusCanvas, auto enable) {
    if (!enabled && focused()) focusCanvas();
    enable(enabled);
}

} // namespace ippview
