#include "windows_compat.h"
#include "image_info_window.h"

#include "chrome_glyph.h"
#include "image_actions.h"
#include "localization.h"
#include "ui_font.h"
#include <commctrl.h>
#include <dwmapi.h>
#include <propkey.h>
#include <propsys.h>
#include <propvarutil.h>
#include <shobjidl.h>
#include <wincodec.h>
#include <windowsx.h>
#include <wrl/client.h>
#include <cmath>
#include <cwchar>

namespace ippview {
namespace {

constexpr int dialogId = 213, copyPath = 214, copyDiagnostics = 215;
constexpr int infoHeader = 88, infoFooter = 56;
constexpr UINT_PTR copiedTimer = 1;
using Microsoft::WRL::ComPtr;

struct PropertyValue {
    PROPVARIANT value{};
    ~PropertyValue() { PropVariantClear(&value); }
};

std::wstring shellString(wchar_t* raw) {
    std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> owned(raw, CoTaskMemFree);
    return raw ? raw : L"";
}

std::wstring propertyLabel(std::wstring_view name, const wchar_t* fallback) {
    for (const auto& [key, label] : std::initializer_list<std::pair<std::wstring_view, const wchar_t*>>{
        {L"System.PropGroup.Description", L"描述"}, {L"System.PropGroup.Origin", L"来源"},
        {L"System.PropGroup.Image", L"图像"}, {L"System.PropGroup.Camera", L"照相机"},
        {L"System.PropGroup.AdvancedPhoto", L"高级照片"}, {L"System.PropGroup.GPS", L"GPS"},
        {L"System.PropGroup.FileSystem", L"文件"}, {L"System.Image.Dimensions", L"分辨率"},
        {L"System.Image.HorizontalSize", L"宽度"}, {L"System.Image.VerticalSize", L"高度"},
        {L"System.Image.HorizontalResolution", L"水平分辨率"}, {L"System.Image.VerticalResolution", L"垂直分辨率"},
        {L"System.Image.BitDepth", L"位深度"}, {L"System.Image.Compression", L"压缩"},
        {L"System.Image.ResolutionUnit", L"分辨率单位"}, {L"System.Image.ColorSpace", L"颜色表示"},
        {L"System.Image.CompressedBitsPerPixel", L"压缩的位/像素"}, {L"System.Title", L"标题"},
        {L"System.Subject", L"主题"}, {L"System.Author", L"作者"}, {L"System.Keywords", L"标记"},
        {L"System.Comment", L"备注"}, {L"System.Copyright", L"版权"}, {L"System.Rating", L"分级"},
        {L"System.ApplicationName", L"程序名称"}, {L"System.DateAcquired", L"获取日期"},
        {L"System.Photo.DateTaken", L"拍摄日期"}, {L"System.Photo.CameraManufacturer", L"照相机制造商"},
        {L"System.Photo.CameraModel", L"照相机型号"}, {L"System.Photo.ISOSpeed", L"ISO 感光度"},
        {L"System.Photo.FNumber", L"光圈值"}, {L"System.Photo.ExposureTime", L"曝光时间"},
        {L"System.Photo.FocalLength", L"焦距"}, {L"System.Photo.Orientation", L"方向"},
        {L"System.ItemNameDisplay", L"名称"}, {L"System.ItemTypeText", L"项目类型"},
        {L"System.ItemFolderPathDisplay", L"文件夹路径"},
        {L"System.Size", L"大小"}, {L"System.DateCreated", L"创建日期"},
        {L"System.DateModified", L"修改日期"}, {L"System.FileAttributes", L"属性"}})
        if (name == key) return label;
    return fallback;
}

std::vector<ImageInfoGroup> readDetails(const PictureInfo& info) {
    std::vector<ImageInfoGroup> groups;
    if (info.path.empty()) return groups;
    ComPtr<IShellItem2> item;
    ComPtr<IPropertyStore> store;
    ComPtr<IPropertyDescriptionList> list;
    if (SUCCEEDED(SHCreateItemFromParsingName(info.path.c_str(), nullptr, IID_PPV_ARGS(&item)))) {
        item->GetPropertyStore(GPS_BESTEFFORT, IID_PPV_ARGS(&store));
        item->GetPropertyDescriptionList(PKEY_PropList_FullDetails, IID_PPV_ARGS(&list));
    }
    if (!list) PSGetPropertyDescriptionListFromString(
        L"prop:System.PropGroup.Description;System.Title;System.Subject;System.Author;System.Keywords;System.Comment;"
        L"System.PropGroup.Origin;System.Photo.DateTaken;System.ApplicationName;System.Copyright;"
        L"System.PropGroup.Image;System.Image.HorizontalSize;System.Image.VerticalSize;System.Image.HorizontalResolution;"
        L"System.Image.VerticalResolution;System.Image.BitDepth;System.Image.Compression;System.Image.ColorSpace;"
        L"System.PropGroup.Camera;System.Photo.CameraManufacturer;System.Photo.CameraModel;System.Photo.FNumber;"
        L"System.Photo.ExposureTime;System.Photo.ISOSpeed;System.Photo.FocalLength;"
        L"System.PropGroup.FileSystem;System.ItemTypeText;System.DateCreated;System.DateModified;System.FileAttributes",
        IID_PPV_ARGS(&list));
    std::vector<PROPERTYKEY> seen;
    UINT count{};
    if (list && store) list->GetCount(&count);
    for (UINT i = 0; i < count; ++i) {
        ComPtr<IPropertyDescription> property;
        PROPERTYKEY key{};
        if (FAILED(list->GetAt(i, IID_PPV_ARGS(&property))) || FAILED(property->GetPropertyKey(&key))) continue;
        wchar_t* rawName{};
        property->GetCanonicalName(&rawName);
        const auto name = shellString(rawName);
        wchar_t* rawLabel{};
        property->GetDisplayName(&rawLabel);
        const auto shellLabel = shellString(rawLabel);
        auto label = propertyLabel(name, shellLabel.c_str());
        if (label.empty()) continue;
        if (name.starts_with(L"System.PropGroup.")) {
            groups.push_back({std::move(label), {}});
            continue;
        }
        if (std::ranges::any_of(seen, [&](const auto& entry) { return IsEqualPropertyKey(entry, key); })) continue;
        PropertyValue value;
        if (FAILED(store->GetValue(key, &value.value)) || value.value.vt == VT_EMPTY || value.value.vt == VT_NULL) continue;
        wchar_t* rawValue{};
        property->FormatForDisplay(value.value, PDFF_DEFAULT, &rawValue);
        auto formatted = shellString(rawValue);
        if (formatted.empty()) continue;
        seen.push_back(key);
        if (groups.empty()) groups.push_back({L"Windows 详细信息", {}});
        groups.back().rows.push_back({std::move(label), std::move(formatted)});
    }

    // WIC supplies technical fields if the file's Explorer property handler omits them.
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) &&
        SUCCEEDED(factory->CreateDecoderFromFilename(info.path.c_str(), nullptr, GENERIC_READ,
                                                     WICDecodeMetadataCacheOnDemand, &decoder)) &&
        SUCCEEDED(decoder->GetFrame(info.page, &frame))) {
        auto section = std::ranges::find(groups, std::wstring(L"图像"), &ImageInfoGroup::title);
        if (section == groups.end()) section = groups.insert(groups.end(), {L"图像", {}});
        const auto fallback = [&](const PROPERTYKEY& key, const wchar_t* label, std::wstring value) {
            if (!std::ranges::any_of(seen, [&](const auto& entry) { return IsEqualPropertyKey(entry, key); }))
                section->rows.push_back({label, std::move(value)});
        };
        UINT width{}, height{};
        if (SUCCEEDED(frame->GetSize(&width, &height))) {
            fallback(PKEY_Image_HorizontalSize, L"宽度", std::to_wstring(width) + L" px");
            fallback(PKEY_Image_VerticalSize, L"高度", std::to_wstring(height) + L" px");
        }
        double dpiX{}, dpiY{};
        if (SUCCEEDED(frame->GetResolution(&dpiX, &dpiY))) {
            const auto resolution = [](double dpi) {
                wchar_t text[32]{};
                swprintf_s(text, L"%.4g dpi", dpi);
                return std::wstring(text);
            };
            if (std::isfinite(dpiX) && dpiX > 0) fallback(PKEY_Image_HorizontalResolution, L"水平分辨率", resolution(dpiX));
            if (std::isfinite(dpiY) && dpiY > 0) fallback(PKEY_Image_VerticalResolution, L"垂直分辨率", resolution(dpiY));
        }
        WICPixelFormatGUID pixel{};
        ComPtr<IWICComponentInfo> component;
        ComPtr<IWICPixelFormatInfo> format;
        UINT depth{};
        if (SUCCEEDED(frame->GetPixelFormat(&pixel)) && SUCCEEDED(factory->CreateComponentInfo(pixel, &component)) &&
            SUCCEEDED(component.As(&format)) && SUCCEEDED(format->GetBitsPerPixel(&depth)))
            fallback(PKEY_Image_BitDepth, L"位深度", std::to_wstring(depth));
    }
    std::erase_if(groups, [](const auto& group) { return group.rows.empty(); });
    return groups;
}

struct InfoDialog {
    const PictureInfo& info;
    bool dark, highContrast;
    ChromePalette colors;
    std::vector<ImageInfoGroup> details;
    HWND scrollbar{};
    UINT dpi{96};
    int scroll{};
    HFONT body{}, header{}, section{};

    ~InfoDialog() {
        for (const auto font : {body, header, section}) if (font) DeleteObject(font);
    }

    int dip(int value) const { return MulDiv(value, dpi, 96); }
    int cardHeight(size_t rows) const { return dip(32 + static_cast<int>(rows) * 28 + 5); }
    int contentHeight() const {
        int height = dip(14) + cardHeight(info.file.size()) + cardHeight(info.display.size()) + dip(14);
        for (const auto& group : details) height += dip(14) + cardHeight(group.rows.size());
        return height;
    }

    void text(HDC dc, HFONT font, COLORREF color, const std::wstring_view value, RECT rect,
              UINT flags = DT_LEFT) const {
        const auto previous = SelectObject(dc, font);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, color);
        DrawTextW(dc, value.data(), static_cast<int>(value.size()), &rect,
                  DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | flags);
        SelectObject(dc, previous);
    }

    void fonts(HWND hwnd) {
        for (const auto font : {body, header, section}) if (font) DeleteObject(font);
        body = createUiFont(dip(ui::body));
        header = createUiFont(dip(ui::pageTitle), UiWeight::Semibold);
        section = createUiFont(dip(ui::heading), UiWeight::Semibold);
        for (int id : {IDOK, copyPath, copyDiagnostics}) SendDlgItemMessageW(hwnd, id, WM_SETFONT, reinterpret_cast<WPARAM>(body), TRUE);
    }

    void layout(HWND hwnd) {
        RECT client{};
        GetClientRect(hwnd, &client);
        const int available = std::max(0L, client.bottom - dip(infoFooter + infoHeader));
        scroll = std::clamp(scroll, 0, std::max(0, contentHeight() - available));
        if (scrollbar) {
            SCROLLINFO range{sizeof(range), SIF_RANGE | SIF_PAGE | SIF_POS, 0, contentHeight() - 1,
                             static_cast<UINT>(std::max(0, available)), scroll};
            SetScrollInfo(scrollbar, SB_CTL, &range, highContrast ? TRUE : FALSE);
            MoveWindow(scrollbar, client.right - dip(16), dip(infoHeader), dip(16), std::max(0, available), FALSE);
            ShowWindow(scrollbar, available < contentHeight() ? SW_SHOWNA : SW_HIDE);
            InvalidateRect(scrollbar, nullptr, FALSE);
        }
        const int y = client.bottom - dip(45);
        MoveWindow(GetDlgItem(hwnd, copyDiagnostics), dip(167), y, dip(171), dip(33), TRUE);
        MoveWindow(GetDlgItem(hwnd, copyPath), dip(20), y, dip(137), dip(33), TRUE);
        MoveWindow(GetDlgItem(hwnd, IDOK), client.right - dip(108), y, dip(88), dip(33), TRUE);
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    void paintCard(HDC dc, int left, int right, int top, const wchar_t* title,
                   const std::vector<ImageInfoRow>& rows) const {
        const RECT card{left, top, right, top + cardHeight(rows.size())};
        const auto surface = highContrast ? colors.chrome : dark ? darkSettings.card : lightSettings.card;
        roundChrome(dc, card, dip(ui::panelDiameter), surface, colors.border);
        text(dc, section, colors.text, tr(title), {left + dip(15), top + dip(4), right - dip(15), top + dip(33)});
        int y = top + dip(32);
        for (const auto& row : rows) {
            fillChrome(dc, {left + dip(15), y, right - dip(15), y + 1}, colors.border);
            text(dc, body, colors.subtle, translate(row.label),
                 {left + dip(15), y, left + dip(151), y + dip(28)}, DT_END_ELLIPSIS);
            RECT value{left + dip(154), y, right - dip(15), y + dip(28)};
            if (row.tag != ImageInfoRow::Tag::None && !highContrast && value.right - value.left > dip(36)) {
                SIZE size{};
                const auto previous = SelectObject(dc, body);
                GetTextExtentPoint32W(dc, row.value.data(), static_cast<int>(row.value.size()), &size);
                SelectObject(dc, previous);
                value.right = std::min(value.right, value.left + size.cx + dip(14));
                InflateRect(&value, 0, -dip(3));
                const COLORREF outline = row.tag == ImageInfoRow::Tag::Accent ? colors.accent : colors.subtle;
                roundChrome(dc, value, dip(chromeCornerDiameter), surface, outline);
                InflateRect(&value, -dip(7), 0);
            }
            text(dc, body, colors.text, row.value, value, DT_END_ELLIPSIS);
            y += dip(28);
        }
    }

    void paint(HWND hwnd, HDC dc) const {
        RECT client{};
        GetClientRect(hwnd, &client);
        fillChrome(dc, client, highContrast ? colors.canvas : dark ? darkSettings.surface : lightSettings.surface);
        const int footer = client.bottom - dip(infoFooter);
        const int left = dip(20), right = client.right - dip(scrollbar && IsWindowVisible(scrollbar) ? 32 : 20);
        const RECT icon{left, dip(19), left + dip(40), dip(59)};
        roundChrome(dc, icon, dip(chromeCornerDiameter), colors.selected, colors.selected);
        drawChromeGlyph(dc, icon, Glyph::Picture, dpi / 96.0f * 1.28f, colors.accent, colors.selected);
        text(dc, header, colors.text, info.name,
             {left + dip(59), dip(15), right, dip(48)}, DT_END_ELLIPSIS);
        if (!info.path.empty())
            text(dc, body, colors.subtle, info.path,
                 {left + dip(59), dip(46), right, dip(69)}, DT_PATH_ELLIPSIS);
        const int saved = SaveDC(dc);
        IntersectClipRect(dc, 0, dip(infoHeader), client.right, footer);
        int top = dip(infoHeader) - scroll;
        const auto card = [&](const wchar_t* name, const std::vector<ImageInfoRow>& rows) {
            const int height = cardHeight(rows.size());
            if (top < footer && top + height > dip(infoHeader)) paintCard(dc, left, right, top, name, rows);
            top += height + dip(14);
        };
        card(L"文件属性", info.file);
        card(L"渲染与色彩", info.display);
        for (const auto& group : details) card(group.title.c_str(), group.rows);
        RestoreDC(dc, saved);
        fillChrome(dc, {0, footer, client.right, client.bottom}, colors.chrome);
        fillChrome(dc, {0, footer, client.right, footer + 1}, colors.border);
    }

    void paintButton(const DRAWITEMSTRUCT& item) const {
        const auto& box = item.rcItem;
        const bool primary = item.CtlID == IDOK;
        const bool pressed = (item.itemState & ODS_SELECTED) != 0;
        const auto face = primary ? colors.accent : pressed ? colors.pressed : colors.chrome;
        fillChrome(item.hDC, box, colors.chrome);
        roundChrome(item.hDC, box, dip(ui::buttonDiameter), face, primary ? colors.accent : colors.border);
        RECT label = box;
        const auto ink = item.itemState & ODS_DISABLED ? colors.disabled : primary ? colors.accentText : colors.text;
        if (item.CtlID == copyPath || item.CtlID == copyDiagnostics) {
            drawChromeGlyph(item.hDC, {box.left + dip(9), box.top, box.left + dip(31), box.bottom},
                            Glyph::Copy, dpi / 96.0f, ink, face);
            label.left += dip(26);
        }
        wchar_t buttonText[80]{};
        GetWindowTextW(item.hwndItem, buttonText, static_cast<int>(std::size(buttonText)));
        text(item.hDC, body, ink, buttonText, label, DT_CENTER | DT_END_ELLIPSIS);
    }

    void paintScrollbar(HWND control, HDC dc) const {
        RECT box{};
        GetClientRect(control, &box);
        fillChrome(dc, box, colors.canvas);
        SCROLLINFO range{sizeof(range), SIF_RANGE | SIF_PAGE | SIF_POS};
        if (!GetScrollInfo(control, SB_CTL, &range)) return;
        const int center = box.right / 2, half = std::max(2, dip(3));
        const int line = std::min(static_cast<int>(box.bottom) / 2, dip(16));
        const int track = box.bottom - 2 * line;
        const int total = range.nMax - range.nMin + 1;
        const int length = std::clamp(MulDiv(track, static_cast<int>(range.nPage), std::max(1, total)),
                                      std::min(dip(10), track), track);
        const int offset = line + MulDiv(track - length, range.nPos - range.nMin,
                                        std::max(1, total - static_cast<int>(range.nPage)));
        const RECT thumb{center - half, offset, center + half, offset + length};
        if (!IsRectEmpty(&thumb)) {
            const auto fill = GetCapture() == control ? colors.accent : colors.subtle;
            roundChrome(dc, thumb, dip(chromeCornerDiameter), fill, fill);
        }
        const int span = dip(3);
        if (const auto pen = CreatePen(PS_SOLID, 1, colors.subtle)) {
            const auto old = SelectObject(dc, pen);
            for (const int direction : {-1, 1}) {
                const int y = direction < 0 ? line / 2 : box.bottom - line / 2;
                const POINT arrow[]{{center - span, y - direction * span / 2}, {center, y + direction * span / 2},
                                     {center + span, y - direction * span / 2}};
                Polyline(dc, arrow, 3);
            }
            SelectObject(dc, old);
            DeleteObject(pen);
        }
    }
};

LRESULT CALLBACK scrollbarProc(HWND control, UINT message, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR context) {
    auto* view = reinterpret_cast<InfoDialog*>(context);
    if (!view->highContrast && message == WM_PAINT) {
        PAINTSTRUCT paint{};
        const auto dc = BeginPaint(control, &paint);
        if (!IsRectEmpty(&paint.rcPaint))
            paintBuffered(dc, paint.rcPaint, [&](HDC buffer) { view->paintScrollbar(control, buffer); });
        EndPaint(control, &paint);
        return 0;
    }
    if (!view->highContrast && message == WM_ERASEBKGND) return 1;
    if (message == WM_NCDESTROY) RemoveWindowSubclass(control, scrollbarProc, id);
    const auto result = DefSubclassProc(control, message, wp, lp);
    if (message == WM_SETFOCUS || message == WM_KILLFOCUS || message == WM_CAPTURECHANGED)
        InvalidateRect(control, nullptr, FALSE);
    return result;
}

INT_PTR CALLBACK infoProc(HWND hwnd, UINT message, WPARAM wp, LPARAM lp) {
    if (message == WM_INITDIALOG) {
        auto& view = *reinterpret_cast<InfoDialog*>(lp);
        SetWindowLongPtrW(hwnd, DWLP_USER, lp);
        view.dpi = windowDpi(hwnd);
        view.fonts(hwnd);
        SetWindowTextW(hwnd, tr(L"IppView · 图片信息"));
        SetDlgItemTextW(hwnd, IDOK, translateLiteral(L"关闭\0图片信息").data());
        SetDlgItemTextW(hwnd, copyPath, tr(L"复制文件路径"));
        SetDlgItemTextW(hwnd, copyDiagnostics, tr(L"复制诊断摘要"));
        EnableWindow(GetDlgItem(hwnd, copyPath), !view.info.path.empty());
        view.scrollbar = CreateWindowExW(0, L"ScrollBar", tr(L"滚动查看属性"), WS_CHILD | WS_TABSTOP | SBS_VERT,
                                        0, 0, 0, 0, hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (view.scrollbar) SetWindowSubclass(view.scrollbar, scrollbarProc, 1, reinterpret_cast<DWORD_PTR>(&view));
        auto placement = RECT{0, 0, view.dip(600), std::min(view.contentHeight() + view.dip(infoHeader + infoFooter), view.dip(620))};
        adjustWindowForDpi(placement, static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_STYLE)),
                          static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_EXSTYLE)), view.dpi);
        centerChromeWindow(hwnd, GetWindow(hwnd, GW_OWNER), placement.right - placement.left, placement.bottom - placement.top);
        styleChromeWindow(hwnd, view.colors.chrome, view.dark, view.highContrast, CornerTarget::ImageInfo);
        view.layout(hwnd);
        SetFocus(GetDlgItem(hwnd, IDOK));
        return FALSE;
    }
    auto* view = reinterpret_cast<InfoDialog*>(GetWindowLongPtrW(hwnd, DWLP_USER));
    if (!view) return FALSE;
    switch (message) {
    case WM_CLOSE: EndDialog(hwnd, IDCANCEL); return TRUE;
    case WM_COMMAND:
        if (LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL) { EndDialog(hwnd, LOWORD(wp)); return TRUE; }
        if (LOWORD(wp) == copyPath || LOWORD(wp) == copyDiagnostics) {
            const auto& value = LOWORD(wp) == copyPath ? view->info.path : view->info.diagnostic;
            if (!value.empty() && copyText(hwnd, value)) {
                SetDlgItemTextW(hwnd, LOWORD(wp), tr(L"已复制"));
                SetTimer(hwnd, copiedTimer, 2000, nullptr);
            }
            return TRUE;
        }
        break;
    case WM_TIMER:
        if (wp != copiedTimer) return FALSE;
        KillTimer(hwnd, copiedTimer);
        SetDlgItemTextW(hwnd, copyPath, tr(L"复制文件路径"));
        SetDlgItemTextW(hwnd, copyDiagnostics, tr(L"复制诊断摘要"));
        return TRUE;
    case WM_DRAWITEM:
        view->paintButton(*reinterpret_cast<const DRAWITEMSTRUCT*>(lp));
        return TRUE;
    case WM_DPICHANGED: {
        view->dpi = HIWORD(wp);
        const auto& box = *reinterpret_cast<const RECT*>(lp);
        SetWindowPos(hwnd, nullptr, box.left, box.top, box.right - box.left, box.bottom - box.top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        view->fonts(hwnd);
        view->layout(hwnd);
        return TRUE;
    }
    case WM_SIZE: view->layout(hwnd); return TRUE;
    case WM_MOUSEWHEEL:
        view->scroll -= MulDiv(view->dip(60), GET_WHEEL_DELTA_WPARAM(wp), WHEEL_DELTA);
        view->layout(hwnd);
        return TRUE;
    case WM_VSCROLL: {
        SCROLLINFO range{sizeof(range), SIF_PAGE | SIF_TRACKPOS};
        if (GetScrollInfo(view->scrollbar, SB_CTL, &range)) {
            switch (LOWORD(wp)) {
            case SB_LINEUP: view->scroll -= view->dip(29); break;
            case SB_LINEDOWN: view->scroll += view->dip(29); break;
            case SB_PAGEUP: view->scroll -= static_cast<int>(range.nPage); break;
            case SB_PAGEDOWN: view->scroll += static_cast<int>(range.nPage); break;
            case SB_THUMBTRACK: case SB_THUMBPOSITION: view->scroll = range.nTrackPos; break;
            case SB_TOP: view->scroll = 0; break;
            case SB_BOTTOM: view->scroll = view->contentHeight(); break;
            }
            view->layout(hwnd);
        }
        return TRUE;
    }
    case WM_ERASEBKGND: return TRUE;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        const auto dc = BeginPaint(hwnd, &paint);
        if (!IsRectEmpty(&paint.rcPaint))
            paintBuffered(dc, paint.rcPaint, [&](HDC buffer) { view->paint(hwnd, buffer); });
        EndPaint(hwnd, &paint);
        return TRUE;
    }
    }
    return FALSE;
}
} // namespace

void showImageInfo(HWND owner, const PictureInfo& info, bool dark, bool highContrast) {
    InfoDialog view{info, dark, highContrast, chromePalette(dark, highContrast), readDetails(info)};
    DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(dialogId), owner, infoProc,
                    reinterpret_cast<LPARAM>(&view));
}

} // namespace ippview
