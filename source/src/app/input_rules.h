#pragma once

#include "shortcuts.h"

namespace ippview {

enum class KeyRoute { Control, SelectText, SelectWords, CopyWords, Tab, Escape, Consume, Scroll, Shortcut };

struct KeyTarget {
    bool ocrText, hasWords, selected, cropping, zoomSlider, canvas;
};

[[nodiscard]] constexpr KeyRoute routeKey(WPARAM key, unsigned modifiers, KeyTarget target,
                                          auto animationSliderFocused, auto readingImage) {
    if (target.ocrText && key != VK_ESCAPE && key != VK_TAB)
        return modifiers == Ctrl && key == 'A' ? KeyRoute::SelectText : KeyRoute::Control;
    if (target.hasWords && modifiers == Ctrl) {
        if (key == 'A') return KeyRoute::SelectWords;
        if (key == 'C' && target.selected) return KeyRoute::CopyWords;
    }
    const bool plainOrShift = !(modifiers & (Ctrl | Alt));
    if (key == VK_TAB && plainOrShift) return KeyRoute::Tab;
    if (key == VK_ESCAPE && !modifiers) return KeyRoute::Escape;
    if (target.cropping) return KeyRoute::Consume;
    if (key >= VK_PRIOR && key <= VK_DOWN) {
        if (plainOrShift && animationSliderFocused()) return KeyRoute::Control;
        if (!modifiers && target.zoomSlider) return KeyRoute::Control;
        if (!modifiers && target.canvas && key != VK_LEFT && key != VK_RIGHT && readingImage())
            return KeyRoute::Scroll;
    }
    if (key == VK_SPACE && plainOrShift && !target.canvas) return KeyRoute::Control;
    return KeyRoute::Shortcut;
}

enum class EscapeAction { Consume, HideTools, StopSlides, LeaveWebtoon, Borderless, Fullscreen, EndReading,
                          RestoreWidth, Close };

struct EscapeState {
    bool toolFocused, slideshow, webtoon, borderless, fullscreen, reading, hint, beforeWidth;
};

[[nodiscard]] constexpr EscapeAction escapeAction(bool repeated, auto cancelCrop, auto endSelection, auto state) {
    if (repeated || cancelCrop() || endSelection()) return EscapeAction::Consume;
    const EscapeState current = state();
    if (current.toolFocused) return EscapeAction::HideTools;
    if (current.slideshow) return EscapeAction::StopSlides;
    if (current.webtoon) return EscapeAction::LeaveWebtoon;
    if (current.borderless) return EscapeAction::Borderless;
    if (current.fullscreen) return EscapeAction::Fullscreen;
    if (current.reading) return EscapeAction::EndReading;
    if (current.hint) return EscapeAction::HideTools;
    return current.beforeWidth ? EscapeAction::RestoreWidth : EscapeAction::Close;
}

// A matched key is consumed even when repeat suppresses dispatch or the mode later rejects the command.
[[nodiscard]] constexpr bool dispatchShortcut(const ShortcutBindings& bindings, KeyChord chord,
                                               bool repeated, auto dispatch) {
    const auto action = shortcutCommand(bindings, chord);
    if (!action) return false;
    const bool repeat = *action == Previous || *action == Next || *action == ZoomIn || *action == ZoomOut;
    if (repeat || !repeated) dispatch(*action);
    return true;
}

} // namespace ippview
