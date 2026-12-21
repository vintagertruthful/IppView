#pragma once

#include "preferences.h"
#include "view.h"
#include <windows.h>
#include <array>
#include <functional>
#include <cstdint>

namespace ippview {

enum class AnimationAction { Back, Toggle, Next, Save, Pause, Seek };

class AnimationBar {
public:
    AnimationBar(HWND owner, HWND canvas, std::function<void(AnimationAction, unsigned)> action,
                 std::function<void(NavigatorPosition)> moved);
    ~AnimationBar();

    void start(unsigned count);
    void update(unsigned index, bool playing, bool seeking);
    void hide();
    void layout(Point size, float dpi, bool reserveToolbar, std::optional<int> fixedBottomEdge);
    void placement(AnimationBarPlacement mode, std::optional<NavigatorPosition> position);
    void theme(bool dark, bool highContrast);
    void refreshLanguage();
    void hover(Point point);
    bool sliderFocused() const { return IsWindowVisible(slider_) && GetFocus() == slider_; }
    std::optional<RECT> canvasBounds() const { return count_ > 1 ? std::optional{bounds_} : std::nullopt; }

private:
    HWND owner_, canvas_, window_{}, slider_{}, hot_{};
    HFONT font_{};
    HDC surface_{};
    HBITMAP bitmap_{};
    HGDIOBJ oldBitmap_{};
    std::uint32_t* pixels_{};
    SIZE surfaceSize_{};
    std::array<HWND, 4> buttons_{};
    std::array<RECT, 4> buttonBoxes_{};
    RECT sliderBox_{}, countBox_{};
    std::function<void(AnimationAction, unsigned)> action_;
    std::function<void(NavigatorPosition)> moved_;
    float dpi_{1};
    Point size_{};
    RECT bounds_{}, origins_{};
    AnimationBarPlacement mode_ = AnimationBarPlacement::Free;
    std::optional<NavigatorPosition> freePosition_;
    std::optional<int> fixedBottomEdge_;
    std::optional<POINT> dragGrab_;
    bool reserveToolbar_{}, dragMoved_{}, dirty_{true}, redrawQueued_{};
    unsigned count_{}, index_{}, sliderIndex_{};
    bool playing_{}, seeking_{}, scrubbing_{}, dark_{}, contrast_{};
    bool showing_{};
    BYTE opacity_{}, fadeFrom_{};
    ULONGLONG fadeAt_{}, interactionAt_{};

    int dip(int value) const;
    bool create();
    bool inHoverArea(Point point) const;
    bool contains(HWND window) const;
    void touch();
    void fade(bool showing, ULONGLONG now);
    void tick();
    void showOpacity(BYTE opacity);
    void dragTo(POINT point);
    void finishDrag();
    void requestRedraw();
    bool makeSurface(SIZE size);
    void releaseSurface();
    bool render();
    void present();
    void drawRounded(RECT rect, float radius, COLORREF color);
    void setSlider(unsigned index);
    void trackMouse(int x);
    COLORREF background() const;
    COLORREF textColor() const;
    void drawSlider();
    void drawButton(size_t index);
    static LRESULT CALLBACK windowProc(HWND, UINT, WPARAM, LPARAM);
    static LRESULT CALLBACK sliderProc(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
    static LRESULT CALLBACK buttonProc(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
};

} // namespace ippview
