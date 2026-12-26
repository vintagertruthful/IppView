#pragma once
#include "chrome_theme.h"
#include "update_ui.h"

namespace ippview {

inline constexpr UINT updateBubbleClick = WM_APP + 35;
enum class BubbleChoice : int { Open = 1, Later, Close };

class UpdateBubble {
public:
    void place(HWND parent, RECT area, float dpi, const ChromePalette& colors, HFONT body, HFONT heading,
               bool highContrast, const UpdateView& view);
    void hide();
    HWND handle() const { return panel_; }
    bool paused() const;

private:
    HWND panel_{}, hot_{};
    HFONT body_{}, heading_{};
    float dpi_ = 1;
    bool contrast_{}, failure_{};
    std::wstring title_, note_;
    ChromePalette theme_{};
    int dip(int n) const;
    void paint(HDC print = nullptr);
    static LRESULT CALLBACK procedure(HWND, UINT, WPARAM, LPARAM);
    static LRESULT CALLBACK buttonProc(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
};

} // namespace ippview
