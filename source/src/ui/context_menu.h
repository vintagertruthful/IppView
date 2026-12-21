#pragma once

#include <windows.h>
#include <oleacc.h>
#include <list>
#include <string>
#include <cstdint>
#include <optional>
#include "chrome_glyph.h"

namespace ippview {

class StyledContextMenu {
public:
    StyledContextMenu(HWND owner, HMENU menu, bool modern, bool dark, UINT dpi);
    ~StyledContextMenu();
    StyledContextMenu(const StyledContextMenu&) = delete;
    StyledContextMenu& operator=(const StyledContextMenu&) = delete;

    bool measure(MEASUREITEMSTRUCT& item) const;
    bool draw(const DRAWITEMSTRUCT& item);
    bool beginTracking();
    void updatePopups();

private:
    struct Row {
        MSAAMENUINFO accessible{};
        std::wstring label, shortcut;
        std::optional<Glyph> chromeIcon;
        bool radio{}, danger{}, separator{};
        bool submenu{};
        bool nested{};
        int width{};
    };

    struct Surface {
        HDC surface{};
        HBITMAP bitmap{};
        HGDIOBJ originalBitmap{};
        std::uint32_t* pixels{};
        SIZE size{};

        ~Surface();
        bool resize(SIZE next);
    };

    struct Shadow {
        HWND window{};
        RECT panel{};
        bool fringe{};

        ~Shadow();
    };

    struct Popup : Surface {
        HWND window{};
        LONG_PTR originalStyle{};
        bool layered{}, dirty{true}, presented{};
        Shadow shadow;
    };

    struct Submenu {
        HWND window{};
        Shadow shadow;
    };

    void style(HMENU menu, HDC dc);
    void preparePopup(HWND popup);
    void presentPopup(Popup& popup);
    void showShadow(Shadow& shadow, HWND popup, const RECT& panel, std::optional<COLORREF> fringe);
    void showNativeShadow(Shadow& shadow, HWND popup, COLORREF color);
    void paintArrows(HDC dc, HWND popup, HMENU menu, const RECT& bounds) const;
    void clipFallback(Popup& popup);
    void paintRow(HDC dc, const DRAWITEMSTRUCT& item, const Row& row);
    void paintText(HDC dc, RECT box, const std::wstring& text, COLORREF ink, COLORREF background, UINT align);
    static LRESULT CALLBACK popupProc(HWND popup, UINT message, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data);
    static LRESULT CALLBACK submenuProc(HWND window, UINT message, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data);
    static LRESULT CALLBACK beforePopup(int code, WPARAM wp, LPARAM lp);
    int dip(int value) const { return MulDiv(value, dpi_, 96); }
    int cornerDiameter() const;
    const Row* find(ULONG_PTR data) const;

    bool modern_;
    UINT dpi_;
    HMENU root_{};
    HWND rootWindow_{};
    COLORREF surface_, nestedSurface_, text_, muted_, disabled_, hover_, nestedHover_, divider_, border_;
    HBRUSH background_{}, nestedBackground_{};
    HFONT font_{}, rasterFont_{};
    Surface textRaster_;
    COLORREF accent_{}, danger_{};
    bool compact_{}, customShadow_{};
    std::list<Row> rows_;
    std::list<Popup> popups_;
    std::list<Submenu> submenus_;
    HHOOK hook_{};
    HWND shadowClassWindow_{};
    bool nativeClassShadowDisabled_{};
    bool presenting_{};
    unsigned printedRows_{};
};

} // namespace ippview
