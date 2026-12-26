#pragma once

#include "chrome_theme.h"
#include <span>
#include <string>

namespace ippview {

struct VisionItem;

class OcrSidePane {
public:
    static constexpr int textId = 611, copyId = 612, closeId = 613, joinId = 614;
    ~OcrSidePane();
    void show(std::span<const VisionItem> words);
    bool hide();
    bool active() const { return !text_.empty(); }
    bool joinLines() const { return joinLines_; }
    bool owns(HWND control) const;
    bool isText(HWND control) const { return control && control == edit_; }
    bool handlePopup(MSG& message) const;
    void layout(HWND owner, RECT box, bool floating, UINT closeMessage, UINT dpi, HFONT body, HFONT heading,
                bool dark, bool highContrast);
private:
    static LRESULT CALLBACK proc(HWND hwnd, UINT message, WPARAM wp, LPARAM lp);
    LRESULT message(HWND hwnd, UINT message, WPARAM wp, LPARAM lp);
    void destroy();
    const std::wstring& displayedText() const { return joinLines_ && !joined_.empty() ? joined_ : text_; }
    void refreshText();
    int footerHeight(int width) const { return dip(width < dip(250) ? 74 : 44); }
    void placeControls();
    void paintButton(const DRAWITEMSTRUCT& item) const;
    int dip(int value) const { return MulDiv(value, dpi_, 96); }
    HWND window_{}, owner_{}, label_{}, edit_{}, copy_{}, close_{}, join_{};
    HBRUSH background_{}, paper_{};
    std::wstring text_, joined_;
    HFONT body_{}, heading_{};
    ChromePalette colors_{};
    UINT dpi_{96}, closeMessage_{};
    bool floating_{}, dark_{}, highContrast_{}, copied_{}, joinLines_{};
};

} // namespace ippview
