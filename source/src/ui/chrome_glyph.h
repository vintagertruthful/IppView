#pragma once

#include <windows.h>
#include <uxtheme.h>
#include <algorithm>

namespace ippview {

enum class Glyph { Previous, Next, Minus, Plus, Fit, RotateLeft, RotateRight, Settings, Close,
                   StepBack, StepNext, Pause, SaveFrame, OpenFile, Pin, Pinned, Maximize, Restore, Thumbnails, Menu,
                   Delete, Print, Share, Play, Info, Fullscreen, Borderless, FlipHorizontal, FlipVertical,
                   Palette, Document, Picture, Performance, Keyboard, Adjustments,
                   Rectangle, Ellipse, Arrow, Pen, Mosaic, Text, Crop, Undo, Redo, Copy, Save, Eraser,
                   Overflow, Search, EmptyPicture, Check, Radio, Clipboard, Theme, Navigator, Warning, Stop,
                   LongImageEnter, LongImageWidth, LongImageUnlock, LongImageLock, LongImageExit, QrCode, OcrText, Sort,
                   ChevronRight, ChevronDown, ChevronUp, Recognition, Compress, Swap, Actual, ReadingPosition, Compare, Bookmark, Pointer, Webtoon, Eyedropper };

inline BYTE overlayFadeOpacity(BYTE from, bool showing, ULONGLONG elapsed) {
    constexpr ULONGLONG duration = 155;
    const int step = static_cast<int>(std::min(elapsed, duration) * 255 / duration);
    return static_cast<BYTE>(showing ? std::min(255, from + step) : std::max(0, from - step));
}

void drawChromeGlyph(HDC dc, RECT area, Glyph glyph, float dpi, COLORREF foreground, COLORREF background);
void drawChromeSwitch(HDC dc, RECT track, float dpi, bool on, COLORREF background,
                      COLORREF surface, COLORREF outline, COLORREF knob);
void drawChromeSlider(HDC dc, RECT client, RECT track, float dpi, float progress, bool pressed,
                      COLORREF background, COLORREF rail, COLORREF active, COLORREF thumb);

inline void paintBuffered(HDC target, const RECT& area, const auto& draw, BP_BUFFERFORMAT format = BPBF_COMPATIBLEBITMAP) {
    HDC buffer{};
    const HPAINTBUFFER paint = BeginBufferedPaint(target, &area, format, nullptr, &buffer);
    draw(paint && buffer ? buffer : target);
    if (paint) EndBufferedPaint(paint, buffer != nullptr);
}

} // namespace ippview
