#include "app.h"
#include "image_actions.h"
#include "localization.h"
#include <commctrl.h>
#include <cwctype>
#include <string_view>

namespace ippview::viewer {
namespace {

// Neither arbitrary extensions nor the free-form decoder/error text may cross
// the clipboard boundary. Return only constants even for cached metadata.
std::wstring knownFormat(std::wstring extension) {
    for (auto& ch : extension) ch = static_cast<wchar_t>(std::towupper(ch));
    if (extension.starts_with(L".")) extension.erase(0, 1);
    for (auto format : {L"PNG", L"APNG", L"JPG", L"JPEG", L"JPE", L"JFIF", L"JXL", L"JXR", L"AVIF", L"HEIC",
                        L"HEIF", L"WEBP", L"GIF", L"TIFF", L"TIF", L"BMP", L"DIB", L"ICO", L"CUR", L"ICNS",
                        L"EXR", L"HDR", L"PSD", L"PSB", L"SVG", L"SVGZ", L"WMF", L"EMF", L"QOI", L"TGA", L"DDS",
                        L"DNG", L"CR2", L"CR3", L"ARW", L"NEF", L"RAF", L"RW2", L"ORF", L"RAW", L"PPM", L"PGM"})
        if (extension == format) return format;
    return L"unknown";
}

const wchar_t* knownDecoder(std::wstring_view name) {
    for (auto value : {L"IppStill", L"IppView", L"libjxl", L"libjpeg-turbo", L"libpng", L"libwebp", L"libtiff",
                       L"libavif", L"libheif", L"resvg", L"LunaSVG", L"Windows Imaging Component", L"WIC",
                       L"DirectXTex", L"GDI+", L"RAW (LibRaw)", L"RAW", L"HEIF", L"TIFF strip reader"})
        if (name.starts_with(value)) return value;
    return L"unknown";
}

std::wstring dimensions(unsigned width, unsigned height) {
    return width && height ? std::to_wstring(width) + L"x" + std::to_wstring(height) : L"unknown";
}

TOOLINFOW trackingTool(HWND owner) {
    TOOLINFOW tool{sizeof(tool)};
    tool.hwnd = owner;
    tool.uId = 1;
    tool.uFlags = TTF_TRACK | TTF_ABSOLUTE;
    return tool;
}

} // namespace

std::wstring App::diagnosticSummary() const {
    const bool failed = !hasImage() || !error_.empty();
    std::wstring result = L"IppView\r\nDPI=" + std::to_wstring(std::lround(dpi_ * 96));
    result += L"\r\nInput=";
    result += activeArchive_ ? L"archive" : current_.empty() ? L"clipboard" : L"file";
    const auto ext = !failed && !image_.detectedExtension.empty() ? image_.detectedExtension :
        current_.empty() ? std::wstring{} : fs::path(pictureFilename()).extension().wstring();
    result += L"\r\nFormat=" + knownFormat(ext);
    if (failed) {
        result += L"\r\nFailure=";
        result += activeArchive_ && archiveNeedsPassword(archiveProblem_) ? L"archive password required" :
            activeArchive_ ? L"archive read or decode failed" : L"read or decode failed";
        return result;
    }
    result += L"\r\nDecoder=";
    result += current_.empty() ? L"clipboard" : knownDecoder(image_.backend);
    result += L"\r\nSource=";
    result += image_.rawSource == RawSource::Embedded ? L"embedded RAW preview" :
        image_.rawSource == RawSource::Unverified ? L"unverified RAW preview" :
        image_.photoshopSource == PhotoshopSource::Thumbnail ? L"document thumbnail" :
        image_.scaledOnly ? L"scaled preview" : image_.quarterJpegPreview ? L"quarter JPEG" :
        image_.preview.width != image_.width || image_.preview.height != image_.height ? L"resized preview" : L"full resolution";
    const bool embedded = image_.rawSource == RawSource::Embedded || image_.rawSource == RawSource::Unverified ||
        image_.photoshopSource == PhotoshopSource::Thumbnail;
    result += L"\r\nOriginal=" + (embedded || image_.documentWidth ? dimensions(image_.documentWidth, image_.documentHeight)
                                                                   : dimensions(image_.width, image_.height));
    result += L"\r\nPreview=" + dimensions(image_.preview.width, image_.preview.height);
    const auto canvasExtent = compareViewport(canvasSize(), compareActive() && compare_.split);
    result += L"\r\nZoom=" + std::to_wstring(std::lround(view_.scale(canvasExtent, imageSize()) * 100)) + L"%";
    result += L"\r\nHDR=";
    result += renderer_->usingHdrOutput() ? L"active" : renderer_->hdrRenderFailed() ? L"SDR (HDR output failed)" :
        image_.toneMapped || image_.gainMapPending || renderer_->sourcePeakNits() > 0 ?
        (!hdrRequested_ ? L"SDR (HDR disabled)" : !renderer_->displayColor().hdr ? L"SDR (display)" :
                          L"SDR (compatibility or mode)") : L"SDR";
    result += L"\r\nICC=";
    result += image_.colorManaged ? L"applied" : !prefs_.embeddedIcc ? L"disabled" :
        image_.hasEmbeddedIcc ? L"conversion unavailable" : L"none";
    return result;
}

void App::endInspector() {
    if (pixelTip_) DestroyWindow(std::exchange(pixelTip_, nullptr));
    pixelLabel_.clear();
}

void App::toggleInspector() {
    if (pixelTip_) { endInspector(); return; }
    if (!hasImage() || loading_ || image_.animationFrames > 1 || liveVideo_ || visionCrop_ || dragging_) {
        showBrowseFeedback(L"请在静图上检查像素");
        return;
    }
    if (slideshow_) setSlideshow(false);
    cancelViewMotion();
    pixelTip_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT, TOOLTIPS_CLASSW, nullptr,
        WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, 0, 0, 0, 0, window, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!pixelTip_) return;
    auto tool = trackingTool(window);
    pixelLabel_ = tr(L"单击复制像素值，Esc 退出");
    tool.lpszText = pixelLabel_.data();
    if (!SendMessageW(pixelTip_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&tool))) { endInspector(); return; }
    SendMessageW(pixelTip_, TTM_SETMAXTIPWIDTH, 0, dip(440));
    showBrowseFeedback(L"单击复制像素值，Esc 退出");
}

void App::inspectPoint(Point point, bool copy) {
    TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, canvasWindow(), 0};
    if (point.x >= 0 && point.y >= 0) TrackMouseEvent(&track);
    auto tool = trackingTool(window);
    const auto bounds = view_.bounds(canvasSize(), imageSize());
    if (point.x < 0 || point.y < 0 || !bounds.contains(point) || loading_ || !hasImage()) {
        SendMessageW(pixelTip_, TTM_TRACKACTIVATE, FALSE, reinterpret_cast<LPARAM>(&tool));
        return;
    }
    const auto pixels = clipboardSource_ ? clipboardSource_ : visionPreview_ ? visionPreview_ : previewCache_.displayed;
    const auto width = pixels ? pixels->width : 0, height = pixels ? pixels->height : 0;
    if (!width || !height || pixels->bgra.size() / 4 / width < height) {
        pixelLabel_ = tr(L"原像素与预览像素均不可用");
    } else {
        // Select one texel before display interpolation, in the same orientation
        // as orientPixels. Report the preview grid when no full buffer survives.
        const unsigned w = view_.turns % 2 ? height : width, h = view_.turns % 2 ? width : height;
        const unsigned x = std::min(w - 1, static_cast<unsigned>((point.x - bounds.left) / bounds.width() * w));
        const unsigned y = std::min(h - 1, static_cast<unsigned>((point.y - bounds.top) / bounds.height() * h));
        const unsigned u = view_.flipX ? w - 1 - x : x, v = view_.flipY ? h - 1 - y : y;
        unsigned sx = u, sy = v;
        switch (view_.turns & 3) {
        case 1: sx = v; sy = height - 1 - u; break;
        case 2: sx = width - 1 - u; sy = height - 1 - v; break;
        case 3: sx = width - 1 - v; sy = u; break;
        }
        const auto* data = pixels->bgra.data() + (size_t{sy} * width + sx) * 4;
        const unsigned alpha = data[3];
        const auto channel = [&](unsigned c) {
            if (pixels->alpha == PixelAlpha::Straight) return c;
            return alpha ? std::min(255u, (c * 255 + alpha / 2) / alpha) : 0u;
        };
        const unsigned r = channel(data[2]), g = channel(data[1]), b = channel(data[0]);
        wchar_t value[128]{};
        swprintf_s(value, L"(%u, %u)  RGBA(%u, %u, %u, %u)  #%02X%02X%02X%02X", x, y, r, g, b, alpha, r, g, b, alpha);
        const bool preview = image_.previewOnly() || width != image_.width || height != image_.height;
        pixelLabel_ = value;
        pixelLabel_ += L"\r\n";
        pixelLabel_ += tr(preview ? L"预览坐标 · 无原像素" : L"原图坐标 · 解码像素");
        pixelLabel_ += tr(L" · SDR 8 位 · 显示变换前");
        if (image_.colorManaged) pixelLabel_ += L" · ICC";
        if (image_.toneMapped || pixels->linear || renderer_->sourcePeakNits() > 0)
            pixelLabel_ += tr(L" · 线性原值不可用");
        if (copy && copyText(window, pixelLabel_)) pixelLabel_ += std::wstring(L"\r\n") + tr(L"已复制");
    }
    tool.lpszText = pixelLabel_.data();
    SendMessageW(pixelTip_, TTM_UPDATETIPTEXTW, 0, reinterpret_cast<LPARAM>(&tool));
    POINT pos{static_cast<LONG>(point.x) + dip(16), static_cast<LONG>(point.y) + dip(20)};
    ClientToScreen(canvasWindow(), &pos);
    SendMessageW(pixelTip_, TTM_TRACKPOSITION, 0, MAKELPARAM(pos.x, pos.y));
    SendMessageW(pixelTip_, TTM_TRACKACTIVATE, TRUE, reinterpret_cast<LPARAM>(&tool));
}

} // namespace ippview::viewer
