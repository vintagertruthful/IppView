#include "ui_font.h"
#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>
#include <cstdlib>
#include <map>
#include <string>
#include <tuple>

namespace ippview {
namespace {
using Microsoft::WRL::ComPtr;

D2D1_COLOR_F rgba(COLORREF color) {
    return D2D1::ColorF(GetRValue(color) / 255.0f, GetGValue(color) / 255.0f, GetBValue(color) / 255.0f);
}

class SurfaceText {
    ComPtr<IDWriteFactory> fonts_;
    ComPtr<ID2D1DCRenderTarget> target_;
    using FormatKey = std::tuple<std::wstring, LONG, LONG, DWRITE_TEXT_ALIGNMENT>;
    std::map<FormatKey, ComPtr<IDWriteTextFormat>> formats_;

public:
    SurfaceText() {
        DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                            reinterpret_cast<IUnknown**>(fonts_.GetAddressOf()));
    }

    bool draw(HDC dc, HFONT font, const RECT& box, std::wstring_view value, COLORREF ink, COLORREF background, UINT flags) {
        if (!fonts_) return false;
        if (!target_) {
            ComPtr<ID2D1Factory> factory;
            // The destination is a GDI bitmap. Keep small text runs on the CPU
            // to avoid opening a graphics device for the first tool window.
            const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), 96, 96);
            if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory.GetAddressOf())) ||
                FAILED(factory->CreateDCRenderTarget(&props, target_.GetAddressOf())))
                return false;
            target_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        }
        LOGFONTW definition{};
        if (!GetObjectW(font, sizeof(definition), &definition)) return false;
        // GDI may substitute a different family on systems without the requested language pack.
        const auto savedFont = SelectObject(dc, font);
        if (!savedFont || savedFont == HGDI_ERROR) return false;
        const int length = GetTextFaceW(dc, LF_FACESIZE, definition.lfFaceName);
        SelectObject(dc, savedFont);
        if (length <= 0) return false;
        const auto alignment = flags & DT_RIGHT ? DWRITE_TEXT_ALIGNMENT_TRAILING :
                               flags & DT_CENTER ? DWRITE_TEXT_ALIGNMENT_CENTER : DWRITE_TEXT_ALIGNMENT_LEADING;
        const FormatKey key{definition.lfFaceName, definition.lfHeight, definition.lfWeight, alignment};
        if (formats_.size() >= 64 && !formats_.contains(key)) formats_.clear();
        auto& format = formats_[key];
        if (!format) {
            if (FAILED(fonts_->CreateTextFormat(definition.lfFaceName, nullptr,
                    static_cast<DWRITE_FONT_WEIGHT>(definition.lfWeight ? definition.lfWeight : FW_NORMAL),
                    DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, static_cast<float>(std::abs(definition.lfHeight)),
                    L"", format.GetAddressOf()))) return false;
            format->SetTextAlignment(alignment);
            format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
            ComPtr<IDWriteInlineObject> ellipsis;
            if (SUCCEEDED(fonts_->CreateEllipsisTrimmingSign(format.Get(), ellipsis.GetAddressOf())))
                format->SetTrimming(&trimming, ellipsis.Get());
        }
        if (FAILED(target_->BindDC(dc, &box))) return false;
        ComPtr<ID2D1SolidColorBrush> brush;
        if (FAILED(target_->CreateSolidColorBrush(rgba(ink), brush.GetAddressOf()))) return false;
        target_->BeginDraw();
        target_->Clear(rgba(background));
        target_->DrawText(value.data(), static_cast<UINT32>(value.size()), format.Get(),
            D2D1::RectF(0, 0, static_cast<float>(box.right - box.left), static_cast<float>(box.bottom - box.top)),
            brush.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP, DWRITE_MEASURING_MODE_GDI_NATURAL);
        if (SUCCEEDED(target_->EndDraw())) return true;
        target_.Reset();
        return false;
    }
};
} // namespace

HFONT createUiFont(int pixelHeight, UiWeight weight, BYTE quality) {
    int fontWeight = FW_NORMAL;
    if (weight == UiWeight::Medium) fontWeight = FW_MEDIUM;
    if (weight == UiWeight::Semibold) fontWeight = FW_SEMIBOLD;
    if (weight == UiWeight::Bold) fontWeight = FW_BOLD;
    return CreateFontW(-pixelHeight, 0, 0, 0, fontWeight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                       OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, quality, DEFAULT_PITCH, L"Microsoft YaHei UI");
}

void drawUiTextOnSurface(HDC dc, HFONT font, RECT box, std::wstring_view value, COLORREF ink, COLORREF background, UINT flags) {
    if (value.empty() || IsRectEmpty(&box)) return;
    RECT clip{}, visible{};
    const int kind = GetClipBox(dc, &clip);
    if (kind != ERROR && !IntersectRect(&visible, &clip, &box)) return;
    static thread_local SurfaceText text;
    if (text.draw(dc, font, box, value, ink, background, flags)) return;
    const auto previous = SelectObject(dc, font);
    const auto oldMode = SetBkMode(dc, TRANSPARENT);
    const auto oldColor = SetTextColor(dc, ink);
    DrawTextW(dc, value.data(), static_cast<int>(value.size()), &box,
              flags | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
    SetTextColor(dc, oldColor);
    SetBkMode(dc, oldMode);
    SelectObject(dc, previous);
}

} // namespace ippview
