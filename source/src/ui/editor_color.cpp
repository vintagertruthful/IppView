#include "windows_compat.h"
#include "editor_color.h"

#include "chrome_glyph.h"
#include "chrome_theme.h"
#include "localization.h"
#include "ui_font.h"
#include <windowsx.h>
#include <array>
#include <cmath>
#include <cwchar>
#include <vector>

namespace ippview {
namespace {
constexpr int colorDialog = 215, hexField = 216, rgbField = 220, hslField = 223;
constexpr int storeColor = 226, basicSwatch = 500, customSwatch = 550;
constexpr int columns = 8, customCount = 16;
constexpr unsigned hslScale = 240;
constexpr std::array<DWORD, 48> basicColors{
    0xff8080,0xffa060,0xffff80,0x80ff80,0x80ffff,0x80bfff,0x8080ff,0xff80ff,
    0xff0000,0xff8000,0xffff00,0x00ff00,0x00ffff,0x0080ff,0x0000ff,0xff00ff,
    0xc02020,0xc06020,0xd0b020,0x20c040,0x20b0b0,0x2060c0,0x4020c0,0xc02080,
    0x800000,0x804000,0x808000,0x008000,0x008080,0x004080,0x000080,0x800080,
    0x400000,0x402000,0x404000,0x004000,0x004040,0x002040,0x000040,0x400040,
    0xffffff,0xe0e0e0,0xc0c0c0,0xa0a0a0,0x808080,0x606060,0x404040,0x000000
};
constexpr COLORREF rgbHex(DWORD color) { return RGB(color >> 16, color >> 8, color); }
std::array<COLORREF, customCount> customColors{};
int nextCustomSlot{};

struct Hsl { float hue, saturation, lightness; };

Hsl fromRgb(COLORREF color) {
    const float r = GetRValue(color) / 255.0f, g = GetGValue(color) / 255.0f, b = GetBValue(color) / 255.0f;
    const float high = std::max({r, g, b}), low = std::min({r, g, b}), range = high - low;
    const float lightness = (high + low) / 2;
    if (range == 0) return {0, 0, lightness};
    float hue = high == r ? (g - b) / range : high == g ? 2 + (b - r) / range : 4 + (r - g) / range;
    if (hue < 0) hue += 6;
    return {hue / 6, range / (1 - std::abs(2 * lightness - 1)), lightness};
}

COLORREF toRgb(Hsl hsl) {
    const float h = hsl.hue * 12;
    const float a = hsl.saturation * std::min(hsl.lightness, 1 - hsl.lightness);
    const auto channel = [&](float n) {
        const float k = std::fmod(n + h, 12.0f);
        return std::lround(255 * (hsl.lightness - a * std::max(-1.0f, std::min({k - 3, 9 - k, 1.0f}))));
    };
    return RGB(channel(0), channel(8), channel(4));
}

void formatHex(wchar_t (&text)[8], COLORREF color) {
    swprintf_s(text, L"#%02X%02X%02X", static_cast<unsigned>(GetRValue(color)),
        static_cast<unsigned>(GetGValue(color)), static_cast<unsigned>(GetBValue(color)));
}

struct ColorDialog {
    COLORREF before, chosen;
    bool dark, highContrast;
    Hsl hsl;
    ChromePalette theme;
    UINT dpi{96};
    HFONT font{};
    HBRUSH inputBrush{};
    RECT picker{}, lightBar{};
    std::vector<std::uint32_t> gradient;
    int drag{};
    int selectedSwatch{-1};
    int invalidField{};
    bool updating{};

    ~ColorDialog() {
        if (font) DeleteObject(font);
        if (inputBrush) DeleteObject(inputBrush);
    }
    int dip(int value) const { return MulDiv(value, dpi, 96); }
    static int componentRow(int index) { return index < 3 ? 40 + index * 27 : 144 + (index - 3) * 27; }
    void place(HWND dialog, int id, int x, int y, int width, int height) const {
        MoveWindow(GetDlgItem(dialog, id), dip(x), dip(y), dip(width), dip(height), TRUE);
    }
    bool createControls(HWND dialog) const {
        const auto instance = GetModuleHandleW(nullptr);
        const auto create = [&](int id, const wchar_t* kind, const wchar_t* title, DWORD style) {
            return CreateWindowExW(0, kind, title, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0,
                dialog, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, nullptr);
        };
        for (int i = 0; i < 6; ++i) {
            if (!create(rgbField + i, L"Edit", L"", ES_NUMBER | ES_AUTOHSCROLL | WS_TABSTOP)) return false;
            SendDlgItemMessageW(dialog, rgbField + i, EM_SETLIMITTEXT, 3, 0);
        }
        for (int i = 0; i < static_cast<int>(basicColors.size()); ++i) {
            wchar_t name[8]{};
            formatHex(name, rgbHex(basicColors[i]));
            if (!create(basicSwatch + i, L"Button", name, BS_OWNERDRAW | WS_TABSTOP)) return false;
        }
        for (int i = 0; i < customCount; ++i) {
            if (!create(customSwatch + i, L"Button", tr(L"自定义色槽"), BS_OWNERDRAW | WS_TABSTOP)) return false;
        }
        return create(storeColor, L"Button", tr(L"添加到自定义颜色"), BS_OWNERDRAW | WS_TABSTOP) != nullptr;
    }
    void layout(HWND dialog) {
        picker = {dip(250), dip(36), dip(474), dip(190)};
        lightBar = {dip(488), picker.top, dip(509), picker.bottom};
        for (int i = 0; i < static_cast<int>(basicColors.size()); ++i)
            place(dialog, basicSwatch + i, 16 + i % columns * 27, 34 + i / columns * 25, 25, 23);
        for (int i = 0; i < customCount; ++i)
            place(dialog, customSwatch + i, 16 + i % columns * 27, 211 + i / columns * 25, 25, 23);
        for (int i = 0; i < 6; ++i)
            place(dialog, rgbField + i, 570, componentRow(i), 55, 22);
        place(dialog, hexField, 532, 254, 93, 23);
        place(dialog, storeColor, 16, 268, 213, 30);
        place(dialog, IDCANCEL, 454, 318, 82, 32);
        place(dialog, IDOK, 544, 318, 82, 32);
        const auto previous = font;
        font = createUiFont(dip(ui::body));
        for (HWND child = GetWindow(dialog, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT))
            SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        if (previous) DeleteObject(previous);
        gradient.clear();
        InvalidateRect(dialog, nullptr, FALSE);
    }
    void refreshFields(HWND dialog, int editing = 0) {
        invalidField = 0;
        updating = true;
        wchar_t hex[8]{};
        formatHex(hex, chosen);
        if (editing != hexField) SetDlgItemTextW(dialog, hexField, hex);
        const UINT values[]{GetRValue(chosen), GetGValue(chosen), GetBValue(chosen),
            std::min(hslScale - 1, static_cast<UINT>(std::lround(hsl.hue * hslScale))),
            static_cast<UINT>(std::lround(hsl.saturation * hslScale)),
            static_cast<UINT>(std::lround(hsl.lightness * hslScale))};
        for (int i = 0; i < 6; ++i) {
            const int id = rgbField + i;
            if (id != editing) SetDlgItemInt(dialog, id, values[i], FALSE);
        }
        updating = false;
        EnableWindow(GetDlgItem(dialog, IDOK), TRUE);
        EnableWindow(GetDlgItem(dialog, storeColor), TRUE);
        InvalidateRect(dialog, nullptr, FALSE);
    }
    void choose(HWND dialog, COLORREF color, int editing = 0) {
        chosen = color;
        hsl = fromRgb(color);
        refreshFields(dialog, editing);
    }
    bool edit(HWND dialog, int id) {
        if (id == hexField) {
            wchar_t hex[9]{};
            GetDlgItemTextW(dialog, id, hex, static_cast<int>(std::size(hex)));
            const wchar_t* start = *hex == L'#' ? hex + 1 : hex;
            if (wcslen(start) != 6 || wcsspn(start, L"0123456789abcdefABCDEF") != 6) return false;
            choose(dialog, rgbHex(wcstoul(start, nullptr, 16)), id);
            return true;
        }
        BOOL valid{};
        const auto value = GetDlgItemInt(dialog, id, &valid, FALSE);
        if (!valid || value > (id < hslField ? 255u : id == hslField ? hslScale - 1 : hslScale)) return false;
        switch (id) {
        case rgbField: choose(dialog, RGB(value, GetGValue(chosen), GetBValue(chosen)), id); break;
        case rgbField + 1: choose(dialog, RGB(GetRValue(chosen), value, GetBValue(chosen)), id); break;
        case rgbField + 2: choose(dialog, RGB(GetRValue(chosen), GetGValue(chosen), value), id); break;
        case hslField: hsl.hue = static_cast<float>(value) / hslScale; break;
        case hslField + 1: hsl.saturation = static_cast<float>(value) / hslScale; break;
        case hslField + 2: hsl.lightness = static_cast<float>(value) / hslScale; break;
        }
        if (id >= hslField) { chosen = toRgb(hsl); refreshFields(dialog, id); }
        return true;
    }
    void setSwatch(HWND dialog, int id) {
        if (selectedSwatch == id) return;
        if (selectedSwatch >= 0) InvalidateRect(GetDlgItem(dialog, selectedSwatch), nullptr, FALSE);
        selectedSwatch = id;
        if (id >= 0) InvalidateRect(GetDlgItem(dialog, id), nullptr, FALSE);
    }
    void select(HWND dialog, POINT point) {
        const auto frac = [](LONG value, LONG first, LONG last) {
            return std::clamp(static_cast<float>(value - first) / std::max(1L, last - first - 1), 0.0f, 1.0f);
        };
        if (drag == 1) {
            hsl.hue = frac(point.x, picker.left, picker.right);
            hsl.saturation = 1 - frac(point.y, picker.top, picker.bottom);
        } else hsl.lightness = 1 - frac(point.y, lightBar.top, lightBar.bottom);
        chosen = toRgb(hsl);
        setSwatch(dialog, -1);
        refreshFields(dialog);
    }
    void paintGradient(HDC dc) {
        const int width = picker.right - picker.left, height = picker.bottom - picker.top;
        if (width < 2 || height < 2) return;
        if (gradient.empty()) {
            gradient.resize(static_cast<size_t>(width) * height);
            for (int y = 0; y < height; ++y) {
                const float saturation = 1 - y / static_cast<float>(height - 1);
                for (int x = 0; x < width; ++x) {
                    const auto color = toRgb({x / static_cast<float>(width - 1), saturation, 0.5f});
                    gradient[static_cast<size_t>(y) * width + x] =
                        (GetRValue(color) << 16) | (GetGValue(color) << 8) | GetBValue(color);
                }
            }
        }
        BITMAPINFO bitmap{};
        bitmap.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bitmap.bmiHeader.biWidth = width;
        bitmap.bmiHeader.biHeight = -height;
        bitmap.bmiHeader.biPlanes = 1;
        bitmap.bmiHeader.biBitCount = 32;
        const auto clipped = [&](RECT box, const auto& draw) {
            const int saved = SaveDC(dc);
            if (saved) {
                const int diameter = dip(chromeCornerDiameter);
                if (const auto shape = CreateRoundRectRgn(box.left, box.top, box.right + 1, box.bottom + 1, diameter, diameter)) {
                    ExtSelectClipRgn(dc, shape, RGN_AND);
                    DeleteObject(shape);
                }
            }
            draw();
            if (saved) RestoreDC(dc, saved);
        };
        clipped(picker, [&] {
            SetDIBitsToDevice(dc, picker.left, picker.top, width, height, 0, 0, 0, height, gradient.data(), &bitmap, DIB_RGB_COLORS);
        });
        clipped(lightBar, [&] {
            for (int y = 0; y < height; ++y)
                fillChrome(dc, {lightBar.left, lightBar.top + y, lightBar.right, lightBar.top + y + 1},
                    toRgb({hsl.hue, hsl.saturation, 1 - y / static_cast<float>(height - 1)}));
        });
        const int x = picker.left + static_cast<int>(std::lround(hsl.hue * (width - 1)));
        const int y = picker.top + static_cast<int>(std::lround((1 - hsl.saturation) * (height - 1)));
        const int radius = dip(6);
        const auto brush = SelectObject(dc, GetStockObject(NULL_BRUSH));
        const auto pen = SelectObject(dc, GetStockObject(BLACK_PEN));
        Ellipse(dc, x - radius, y - radius, x + radius + 1, y + radius + 1);
        SelectObject(dc, GetStockObject(WHITE_PEN));
        Ellipse(dc, x - radius + 1, y - radius + 1, x + radius, y + radius);
        SelectObject(dc, pen);
        SelectObject(dc, brush);
        const int light = lightBar.top + static_cast<int>(std::lround((1 - hsl.lightness) * (height - 1)));
        fillChrome(dc, {lightBar.left - 2, light - 2, lightBar.right + 2, light + 2}, RGB(25, 25, 25));
        fillChrome(dc, {lightBar.left - 1, light - 1, lightBar.right + 1, light + 1}, RGB(255, 255, 255));
    }
    void text(HDC dc, const wchar_t* value, RECT rect, UINT align = DT_LEFT, bool error = false) const {
        const auto old = SelectObject(dc, font);
        SetTextColor(dc, error ? theme.danger : theme.text);
        SetBkMode(dc, TRANSPARENT);
        DrawTextW(dc, value, -1, &rect, align | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
        SelectObject(dc, old);
    }
    void paint(HWND window, HDC dc) {
        const auto box = [&](int x, int y, int w, int h) -> RECT { return {dip(x), dip(y), dip(x + w), dip(y + h)}; };
        RECT client{};
        GetClientRect(window, &client);
        fillChrome(dc, client, theme.chrome);
        paintGradient(dc);
        text(dc, tr(L"基本颜色"), box(16, 10, 214, 20));
        text(dc, tr(L"自定义色槽"), box(16, 185, 214, 20));
        text(dc, tr(L"色相 / 饱和度"), box(250, 10, 222, 20));
        text(dc, L"HSL", box(528, 119, 90, 20));
        text(dc, L"RGB", box(528, 14, 90, 20));
        text(dc, tr(L"当前颜色"), box(250, 200, 107, 20));
        text(dc, tr(L"新颜色"), box(370, 200, 110, 20));
        roundChrome(dc, box(250, 224, 109, 33), dip(chromeCornerDiameter), before, theme.border);
        roundChrome(dc, box(370, 224, 109, 33), dip(chromeCornerDiameter), chosen, theme.border);
        text(dc, L"HEX", box(528, 231, 97, 20));
        roundChrome(dc, box(528, 251, 101, 29), dip(ui::buttonDiameter), theme.canvas,
                    invalidField == hexField ? theme.danger : theme.border);
        const wchar_t* labels[]{L"R", L"G", L"B", L"H", L"S", L"L"};
        for (int i = 0; i < 6; ++i) {
            const int y = componentRow(i);
            text(dc, labels[i], box(530, y, 37, 21));
            roundChrome(dc, box(566, y - 2, 63, 25), dip(ui::buttonDiameter), theme.canvas,
                        invalidField == rgbField + i ? theme.danger : theme.border);
        }
        if (invalidField)
            text(dc, tr(invalidField == hexField ? L"请输入六位十六进制颜色。" :
                        invalidField < hslField ? L"请输入 0–255。" :
                        invalidField == hslField ? L"请输入 0–239。" : L"请输入 0–240。"),
                 box(250, 280, 377, 24), DT_RIGHT, true);
        fillChrome(dc, {0, dip(309), client.right, dip(309) + 1}, theme.border);
    }
    void paintButton(const DRAWITEMSTRUCT& item) const {
        const int id = static_cast<int>(item.CtlID);
        const auto box = item.rcItem;
        const int diameter = dip(chromeCornerDiameter);
        fillChrome(item.hDC, box, theme.chrome);
        if (id >= basicSwatch) {
            const auto color = id >= customSwatch ? customColors[id - customSwatch] : rgbHex(basicColors[id - basicSwatch]);
            const bool selected = selectedSwatch == id || id == customSwatch + nextCustomSlot;
            roundChrome(item.hDC, box, diameter, selected ? theme.hover : theme.chrome,
                selected ? theme.accent : theme.chrome);
            RECT swatch = box;
            InflateRect(&swatch, -dip(3), -dip(3));
            roundChrome(item.hDC, swatch, diameter, color, theme.border);
            return;
        }
        const bool primary = id == IDOK && !(item.itemState & ODS_DISABLED);
        const auto face = primary ? theme.accent : item.itemState & ODS_SELECTED ? theme.pressed : theme.chrome;
        roundChrome(item.hDC, box, dip(ui::buttonDiameter), face, theme.border);
        const auto title = id == IDOK ? L"应用" : id == IDCANCEL ? L"取消" : L"添加到自定义颜色";
        if (primary) {
            const auto oldFont = SelectObject(item.hDC, font);
            SetBkMode(item.hDC, TRANSPARENT);
            SetTextColor(item.hDC, theme.accentText);
            RECT label = box;
            DrawTextW(item.hDC, tr(title), -1, &label, DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
            SelectObject(item.hDC, oldFont);
        } else text(item.hDC, tr(title), box, DT_CENTER);
    }
};

INT_PTR CALLBACK colorProc(HWND hwnd, UINT message, WPARAM wp, LPARAM lp) {
    if (message == WM_INITDIALOG) {
        auto& dialog = *reinterpret_cast<ColorDialog*>(lp);
        SetWindowLongPtrW(hwnd, DWLP_USER, lp);
        dialog.dpi = windowDpi(hwnd);
        dialog.inputBrush = CreateSolidBrush(dialog.theme.canvas);
        if (!dialog.createControls(hwnd)) { EndDialog(hwnd, IDCANCEL); return FALSE; }
        SetWindowTextW(hwnd, tr(L"自定义颜色"));
        SetDlgItemTextW(hwnd, IDOK, tr(L"应用"));
        SetDlgItemTextW(hwnd, IDCANCEL, tr(L"取消"));
        SendDlgItemMessageW(hwnd, hexField, EM_SETLIMITTEXT, 7, 0);
        RECT box{0, 0, dialog.dip(644), dialog.dip(363)};
        adjustWindowForDpi(box, static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_STYLE)),
                          static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_EXSTYLE)), dialog.dpi);
        centerChromeWindow(hwnd, GetWindow(hwnd, GW_OWNER), box.right - box.left, box.bottom - box.top);
        styleChromeWindow(hwnd, dialog.theme.chrome, dialog.dark, dialog.highContrast, CornerTarget::ColorPicker);
        dialog.layout(hwnd);
        dialog.refreshFields(hwnd);
        SetFocus(GetDlgItem(hwnd, hexField));
        SendDlgItemMessageW(hwnd, hexField, EM_SETSEL, 0, -1);
        return FALSE;
    }
    auto* dialog = reinterpret_cast<ColorDialog*>(GetWindowLongPtrW(hwnd, DWLP_USER));
    if (!dialog) return FALSE;
    const POINT pointer{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    switch (message) {
    case WM_COMMAND: {
        const int id = LOWORD(wp);
        if (id == IDOK) {
            if (IsWindowEnabled(GetDlgItem(hwnd, IDOK))) EndDialog(hwnd, IDOK);
            return TRUE;
        }
        if (id == IDCANCEL) { EndDialog(hwnd, IDCANCEL); return TRUE; }
        if (HIWORD(wp) == BN_CLICKED) {
            if (id >= basicSwatch && id < basicSwatch + static_cast<int>(basicColors.size())) {
                dialog->setSwatch(hwnd, id);
                dialog->choose(hwnd, rgbHex(basicColors[id - basicSwatch]));
            } else if (id >= customSwatch && id < customSwatch + customCount) {
                const int previous = nextCustomSlot;
                nextCustomSlot = id - customSwatch;
                InvalidateRect(GetDlgItem(hwnd, customSwatch + previous), nullptr, FALSE);
                dialog->setSwatch(hwnd, id);
                dialog->choose(hwnd, customColors[nextCustomSlot]);
            } else if (id == storeColor && IsWindowEnabled(GetDlgItem(hwnd, storeColor))) {
                const int slot = nextCustomSlot;
                customColors[slot] = dialog->chosen;
                nextCustomSlot = (slot + 1) % customCount;
                dialog->setSwatch(hwnd, -1);
                InvalidateRect(GetDlgItem(hwnd, customSwatch + slot), nullptr, FALSE);
                InvalidateRect(GetDlgItem(hwnd, customSwatch + nextCustomSlot), nullptr, FALSE);
            }
        } else if ((id == hexField || (id >= rgbField && id < hslField + 3)) && !dialog->updating) {
            if (HIWORD(wp) == EN_CHANGE) {
                dialog->setSwatch(hwnd, -1);
                const bool valid = dialog->edit(hwnd, id);
                dialog->invalidField = valid ? 0 : id;
                EnableWindow(GetDlgItem(hwnd, IDOK), valid);
                EnableWindow(GetDlgItem(hwnd, storeColor), valid);
                if (!valid) InvalidateRect(hwnd, nullptr, FALSE);
            } else if (HIWORD(wp) == EN_KILLFOCUS) dialog->refreshFields(hwnd);
        }
        return TRUE;
    }
    case WM_CLOSE: EndDialog(hwnd, IDCANCEL); return TRUE;
    case WM_LBUTTONDOWN:
        dialog->drag = PtInRect(&dialog->picker, pointer) ? 1 : PtInRect(&dialog->lightBar, pointer) ? 2 : 0;
        if (dialog->drag) { SetCapture(hwnd); dialog->select(hwnd, pointer); }
        return TRUE;
    case WM_MOUSEMOVE: if (dialog->drag) dialog->select(hwnd, pointer); return TRUE;
    case WM_LBUTTONUP:
        if (dialog->drag) { dialog->select(hwnd, pointer); dialog->drag = 0; ReleaseCapture(); }
        return TRUE;
    case WM_CANCELMODE: if (GetCapture() == hwnd) ReleaseCapture(); return TRUE;
    case WM_CAPTURECHANGED: dialog->drag = 0; return TRUE;
    case WM_CTLCOLOREDIT:
        SetTextColor(reinterpret_cast<HDC>(wp), dialog->theme.text);
        SetBkColor(reinterpret_cast<HDC>(wp), dialog->theme.canvas);
        return reinterpret_cast<INT_PTR>(dialog->inputBrush);
    case WM_DPICHANGED: {
        dialog->dpi = HIWORD(wp);
        const auto& box = *reinterpret_cast<const RECT*>(lp);
        SetWindowPos(hwnd, nullptr, box.left, box.top, box.right - box.left, box.bottom - box.top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        dialog->layout(hwnd);
        return TRUE;
    }
    case WM_DRAWITEM: dialog->paintButton(*reinterpret_cast<const DRAWITEMSTRUCT*>(lp)); return TRUE;
    case WM_ERASEBKGND: return TRUE;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        const auto dc = BeginPaint(hwnd, &paint);
        try { paintBuffered(dc, paint.rcPaint, [&](HDC buffer) { dialog->paint(hwnd, buffer); }); }
        catch (const std::bad_alloc&) { EndPaint(hwnd, &paint); EndDialog(hwnd, IDCANCEL); return TRUE; }
        EndPaint(hwnd, &paint);
        return TRUE;
    }
    }
    return FALSE;
}
} // namespace

std::optional<COLORREF> pickEditorColor(HWND owner, COLORREF current, bool dark, bool highContrast) {
    ColorDialog dialog{current, current, dark, highContrast, fromRgb(current), chromePalette(dark, highContrast)};
    if (DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(colorDialog), owner, colorProc,
                        reinterpret_cast<LPARAM>(&dialog)) == IDOK) return dialog.chosen;
    return {};
}

} // namespace ippview
