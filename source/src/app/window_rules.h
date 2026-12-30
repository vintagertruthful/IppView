#pragma once

#include <algorithm>
#include <windows.h>

namespace ippview {

// All timers below belong to the main window. onTimer's switch enforces unique IDs.
enum MainTimer : UINT_PTR {
    smokeTimer = 1, detailTimer, toolbarTimer, animationTimer, preloadTimer, playbackTimer, titleTimer, browseTimer,
    toolbarFadeTimer, slideTimer, boundaryTimer, previewRecoveryTimer, resizeCueTimer, readingScrollTimer,
    readingUiTimer, visionScanTimer, viewMotionTimer, sourceRevisionTimer, startupTransitionTimer, preloadNativeTimer, progressTimer,
    updateStartupTimer, updatePollTimer, wheelFallbackTimer, rotateSaveTimer,
};

[[nodiscard]] constexpr bool affectsWindowLayout(UINT flags) noexcept {
    constexpr UINT unchanged = SWP_NOMOVE | SWP_NOSIZE;
    return (flags & unchanged) != unchanged || (flags & (SWP_SHOWWINDOW | SWP_HIDEWINDOW)) != 0;
}

// Rehome only a fully disconnected window. Work areas may have negative coordinates.
[[nodiscard]] constexpr RECT relocatedFrame(RECT frame, const MONITORINFO& display, bool fullscreen) noexcept {
    if (fullscreen) return display.rcMonitor;
    const auto area = display.rcWork;
    const LONG width = std::min(frame.right - frame.left, area.right - area.left);
    const LONG height = std::min(frame.bottom - frame.top, area.bottom - area.top);
    const LONG x = std::clamp(frame.left, area.left, area.right - width);
    const LONG y = std::clamp(frame.top, area.top, area.bottom - height);
    return {x, y, x + width, y + height};
}

} // namespace ippview
