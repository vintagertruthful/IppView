#include "windows_compat.h"
#include "image_editor.h"

#include "localization.h"
#include "ui_font.h"
#include "worker.h"
#include "chrome_glyph.h"
#include "chrome_theme.h"
#include "editor_color.h"
#include "renderer.h"
#include <commctrl.h>
#include <windowsx.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <gdiplus.h>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>

namespace ippview {
namespace {
namespace fs = std::filesystem;
namespace gd = Gdiplus;

constexpr wchar_t editorClass[] = L"IppView.ImageEditor";
constexpr UINT pixelsReady = WM_APP + 1;
constexpr UINT_PTR feedbackTimer = 1;
constexpr UINT_PTR qualityTimer = 2;
constexpr UINT_PTR textCaretTimer = 3;
constexpr UINT qualityDelay = 120;
constexpr int textField = 212;
enum Tool { Rectangle = 300, Ellipse, Arrow, Pen, Mosaic, Text, Crop, Eraser, PanTool, MirrorX = 328, MirrorY };
enum ActionId { Ink = 320, Width = 321, Undo = 322, Redo, Copy, SaveAs, Save, FitView, ZoomSlider = 330, WheelWidth, WheelZoom, Eyedropper, ColorPreset = 340 };
constexpr bool isMirror(int id) { return id == MirrorX || id == MirrorY; }
constexpr bool needsAppliedCrop(int id) { return id == Copy || id == SaveAs || id == Save || isMirror(id); }
constexpr int cropRatioBase = 360, cropReset = 366, cropApply = 367;
struct CropRatio { LONG width, height; const wchar_t* label; };
constexpr std::array cropRatios{
    CropRatio{0, 0, L"自由"}, CropRatio{1, 1, L"1:1"}, CropRatio{4, 3, L"4:3"},
    CropRatio{3, 4, L"3:4"}, CropRatio{16, 9, L"16:9"}, CropRatio{9, 16, L"9:16"}};
struct CropDrag {
    RECT start;
    Point anchor;
    int horizontal{}, vertical{};
    bool creating{};
};
constexpr int minimumWidth = 1, maximumWidth = 25;
constexpr int minimumZoom = 50, maximumZoom = 1600;
constexpr float textSizeRatio = 5.5f;
constexpr std::array tools{L"矩形", L"椭圆", L"箭头", L"画笔", L"马赛克", L"文字", L"裁剪", L"橡皮", L"拖动画面"};
constexpr std::array toolIcons{Glyph::Rectangle, Glyph::Ellipse, Glyph::Arrow, Glyph::Pen,
                               Glyph::Mosaic, Glyph::Text, Glyph::Crop, Glyph::Eraser, Glyph::Pointer};
constexpr std::array toolOrder{PanTool, Rectangle, Ellipse, Arrow, Pen, Eraser, Mosaic, Text, Crop};
struct EditorButton { int id; const wchar_t* label; Glyph glyph; };
constexpr std::array actionButtons{
    EditorButton{Ink, L"颜色…", Glyph::Palette},
    EditorButton{Eyedropper, L"吸管取色", Glyph::Eyedropper},
    EditorButton{MirrorX, L"水平翻转", Glyph::FlipHorizontal}, EditorButton{MirrorY, L"垂直翻转", Glyph::FlipVertical},
    EditorButton{Undo, L"撤销", Glyph::Undo},
    EditorButton{Redo, L"重做", Glyph::Redo}, EditorButton{Copy, L"复制到剪贴板", Glyph::Copy},
    EditorButton{SaveAs, L"另存为…", Glyph::SaveFrame}, EditorButton{Save, L"保存", Glyph::Save},
    EditorButton{FitView, L"适应窗口", Glyph::Fit}};
struct InkChoice { COLORREF color; const wchar_t* label; };
constexpr std::array colors{
    InkChoice{RGB(236, 53, 66), L"红色"}, InkChoice{RGB(255, 177, 30), L"黄色"},
    InkChoice{RGB(40, 171, 104), L"绿色"}, InkChoice{RGB(0, 135, 234), L"蓝色"},
    InkChoice{RGB(160, 91, 213), L"紫色"}, InkChoice{RGB(255, 255, 255), L"白色"},
    InkChoice{RGB(28, 28, 28), L"黑色"}};

struct Mark {
    Tool tool{};
    std::vector<Point> points;
    RECT clip{};
    COLORREF color{};
    float width{};
    std::wstring text;
    bool pointText{};
    // One sample per visited tile, before any later strokes or erasures.
    std::vector<gd::Color> tileColors;
};

RECT selection(Point a, Point b) {
    return {static_cast<LONG>(std::floor(std::min(a.x, b.x))), static_cast<LONG>(std::floor(std::min(a.y, b.y))),
            static_cast<LONG>(std::ceil(std::max(a.x, b.x))), static_cast<LONG>(std::ceil(std::max(a.y, b.y)))};
}

LONG ratioUnits(RECT box, CropRatio ratio) {
    return std::min((box.right - box.left) / ratio.width, (box.bottom - box.top) / ratio.height);
}

RECT fitCrop(RECT bounds, CropRatio ratio) {
    if (!ratio.width || IsRectEmpty(&bounds)) return bounds;
    const LONG units = ratioUnits(bounds, ratio);
    if (!units) return bounds;
    const LONG width = units * ratio.width, height = units * ratio.height;
    const LONG left = bounds.left + (bounds.right - bounds.left - width) / 2;
    const LONG top = bounds.top + (bounds.bottom - bounds.top - height) / 2;
    return {left, top, left + width, top + height};
}

RECT moveCrop(RECT box, RECT bounds, LONG dx, LONG dy) {
    OffsetRect(&box, std::clamp(dx, bounds.left - box.left, bounds.right - box.right),
                      std::clamp(dy, bounds.top - box.top, bounds.bottom - box.bottom));
    return box;
}

RECT resizeCrop(const CropDrag& drag, RECT bounds, CropRatio ratio, Point point) {
    const auto& box = drag.start;
    const LONG dx = std::lround(point.x - drag.anchor.x), dy = std::lround(point.y - drag.anchor.y);
    const int x = drag.horizontal, y = drag.vertical;
    if (drag.creating) {
        const LONG ax = std::clamp(std::lround(drag.anchor.x), bounds.left, bounds.right);
        const LONG ay = std::clamp(std::lround(drag.anchor.y), bounds.top, bounds.bottom);
        const LONG bx = std::clamp(std::lround(point.x), bounds.left, bounds.right);
        const LONG by = std::clamp(std::lround(point.y), bounds.top, bounds.bottom);
        return {std::min(ax, bx), std::min(ay, by), std::max(ax, bx), std::max(ay, by)};
    }
    if (!x && !y) return moveCrop(box, bounds, dx, dy);
    if (!ratio.width) {
        RECT result = box;
        if (x < 0) result.left = std::clamp(box.left + dx, bounds.left, box.right - 1);
        if (x > 0) result.right = std::clamp(box.right + dx, box.left + 1, bounds.right);
        if (y < 0) result.top = std::clamp(box.top + dy, bounds.top, box.bottom - 1);
        if (y > 0) result.bottom = std::clamp(box.bottom + dy, box.top + 1, bounds.bottom);
        return result;
    }
    const double centerX = (box.left + box.right) / 2.0, centerY = (box.top + box.bottom) / 2.0;
    const LONG maxWidth = x < 0 ? box.right - bounds.left : x > 0 ? bounds.right - box.left :
        static_cast<LONG>(2 * std::min(centerX - bounds.left, bounds.right - centerX));
    const LONG maxHeight = y < 0 ? box.bottom - bounds.top : y > 0 ? bounds.bottom - box.top :
        static_cast<LONG>(2 * std::min(centerY - bounds.top, bounds.bottom - centerY));
    const LONG maxUnits = std::min(maxWidth / ratio.width, maxHeight / ratio.height);
    if (!maxUnits) return box;
    const double proposedWidth = box.right - box.left + x * dx, proposedHeight = box.bottom - box.top + y * dy;
    const double proposedUnits = !x ? proposedHeight / ratio.height : !y ? proposedWidth / ratio.width :
        (proposedWidth * ratio.width + proposedHeight * ratio.height) /
        (ratio.width * ratio.width + ratio.height * ratio.height);
    const LONG units = std::clamp(std::lround(proposedUnits), 1L, maxUnits);
    const LONG width = units * ratio.width, height = units * ratio.height;
    const LONG left = x < 0 ? box.right - width : x > 0 ? box.left : std::lround(centerX - width / 2.0);
    const LONG top = y < 0 ? box.bottom - height : y > 0 ? box.top : std::lround(centerY - height / 2.0);
    return {left, top, left + width, top + height};
}

gd::Color rgba(COLORREF color, BYTE alpha = 255) {
    return {alpha, GetRValue(color), GetGValue(color), GetBValue(color)};
}

gd::Rect area(const RECT& rectangle) {
    return {rectangle.left, rectangle.top, rectangle.right - rectangle.left, rectangle.bottom - rectangle.top};
}

struct EditorTextLayout {
    gd::Font font;
    gd::StringFormat format;
    gd::RectF bounds;

    explicit EditorTextLayout(const Mark& mark)
        : font(L"Microsoft YaHei UI", mark.width * textSizeRatio, gd::FontStyleRegular, gd::UnitPixel),
          format(gd::StringFormat::GenericTypographic()) {
        const auto box = selection(mark.points.front(), mark.points.back());
        bounds = {static_cast<float>(box.left), static_cast<float>(box.top),
                  static_cast<float>(box.right - box.left), static_cast<float>(box.bottom - box.top)};
        auto flags = format.GetFormatFlags() | gd::StringFormatFlagsMeasureTrailingSpaces;
        if (mark.pointText) flags |= gd::StringFormatFlagsNoWrap;
        format.SetFormatFlags(flags);
        format.SetTrimming(gd::StringTrimmingNone);
    }

    void draw(gd::Graphics& drawing, std::wstring_view text, COLORREF color) const {
        if (text.empty()) return;
        gd::SolidBrush brush(rgba(color));
        drawing.SetTextRenderingHint(gd::TextRenderingHintAntiAliasGridFit);
        drawing.DrawString(text.data(), static_cast<int>(text.size()), &font, bounds, &format, &brush);
    }

    bool measure(gd::Graphics& drawing, std::wstring_view text, int start, int length, gd::Region& region) {
        const gd::CharacterRange range(start, length);
        format.SetMeasurableCharacterRanges(1, &range);
        return drawing.MeasureCharacterRanges(text.data(), static_cast<int>(text.size()), &font,
                                              bounds, &format, 1, &region) == gd::Ok;
    }
};

void drawMark(gd::Graphics& drawing, const Mark& mark, bool previewStroke = false) {
    const auto a = mark.points.front();
    const auto b = mark.points.back();
    const auto box = selection(a, b);
    const auto clip = drawing.Save();
    drawing.SetClip(area(mark.clip), gd::CombineModeIntersect);
    drawing.SetSmoothingMode(gd::SmoothingModeAntiAlias);
    gd::Pen pen(rgba(mark.color), mark.width);
    pen.SetStartCap(gd::LineCapRound);
    pen.SetEndCap(gd::LineCapRound);
    pen.SetLineJoin(gd::LineJoinRound);
    switch (mark.tool) {
    case Rectangle: drawing.DrawRectangle(&pen, area(box)); break;
    case Ellipse: drawing.DrawEllipse(&pen, area(box)); break;
    case Arrow: {
        const float length = std::hypot(b.x - a.x, b.y - a.y);
        if (length <= 0.1f) break;
        const Point along{(b.x - a.x) / length, (b.y - a.y) / length};
        const float head = std::min(length * 0.55f, mark.width * 4.5f);
        const Point tipBase{b.x - along.x * head, b.y - along.y * head};
        drawing.DrawLine(&pen, a.x, a.y, b.x, b.y);
        drawing.DrawLine(&pen, b.x, b.y, tipBase.x + along.y * head * 0.48f, tipBase.y - along.x * head * 0.48f);
        drawing.DrawLine(&pen, b.x, b.y, tipBase.x - along.y * head * 0.48f, tipBase.y + along.x * head * 0.48f);
        break;
    }
    case Pen: {
        // Mouse-down stamps a dot before the first live segment. Match that coverage
        // in the preview, leaving the original export rasterization unchanged.
        if (previewStroke || mark.points.size() == 1) {
            gd::SolidBrush brush(rgba(mark.color));
            drawing.FillEllipse(&brush, a.x - mark.width / 2, a.y - mark.width / 2, mark.width, mark.width);
        }
        if (mark.points.size() > 1) {
            std::vector<gd::PointF> points;
            points.reserve(mark.points.size());
            for (const auto point : mark.points) points.emplace_back(point.x, point.y);
            drawing.DrawLines(&pen, points.data(), static_cast<int>(points.size()));
        }
        break;
    }
    case Text: {
        EditorTextLayout layout(mark);
        drawing.SetClip(layout.bounds, gd::CombineModeIntersect);
        layout.draw(drawing, mark.text, mark.color);
        break;
    }
    default: break;
    }
    drawing.Restore(clip);
}

template<class Draw>
void mosaicTiles(const Mark& mark, Draw draw) {
    const int block = std::max(5, static_cast<int>(std::lround(mark.width * 2.4f)));
    RECT previous{-1, -1, -1, -1};
    auto tileAt = [&](Point point) {
        const int x = static_cast<int>(point.x) / block * block;
        const int y = static_cast<int>(point.y) / block * block;
        const RECT grid{x, y, x + block, y + block};
        RECT tile{};
        if (IntersectRect(&tile, &grid, &mark.clip) && !EqualRect(&previous, &tile)) {
            draw(tile);
            previous = tile;
        }
    };
    tileAt(mark.points.front());
    for (size_t i = 1; i < mark.points.size(); ++i) {
        const auto a = mark.points[i - 1], b = mark.points[i];
        const int steps = std::max(1, static_cast<int>(std::ceil(std::hypot(b.x - a.x, b.y - a.y) * 2 / block)));
        for (int j = 1; j <= steps; ++j) {
            const float t = static_cast<float>(j) / steps;
            tileAt({std::lerp(a.x, b.x, t), std::lerp(a.y, b.y, t)});
        }
    }
}

void eraseSegment(BYTE* pixels, const BYTE* original, size_t stride, const RECT& clip, Point a, Point b, float width) {
    const float radius = width / 2, edge = radius + 0.5f;
    auto bounds = selection(a, b);
    const int pad = static_cast<int>(std::ceil(edge));
    InflateRect(&bounds, pad, pad);
    if (!IntersectRect(&bounds, &bounds, &clip)) return;
    const float dx = b.x - a.x, dy = b.y - a.y, length = dx * dx + dy * dy;
    for (LONG y = bounds.top; y < bounds.bottom; ++y) {
        const size_t start = (static_cast<size_t>(y) * stride + bounds.left) * 4;
        auto* dest = pixels + start;
        const auto* src = original + start;
        for (LONG x = bounds.left; x < bounds.right; ++x, dest += 4, src += 4) {
            const float px = x + 0.5f - a.x, py = y + 0.5f - a.y;
            const float t = length > 0 ? std::clamp((px * dx + py * dy) / length, 0.0f, 1.0f) : 0;
            const float rx = px - t * dx, ry = py - t * dy;
            const float square = rx * rx + ry * ry;
            if (square >= edge * edge) continue;
            const auto alpha = static_cast<unsigned>(std::lround(255 * std::min(1.0f, edge - std::sqrt(square))));
            for (int c = 0; c < 4; ++c) dest[c] = static_cast<BYTE>((src[c] * alpha + dest[c] * (255 - alpha) + 127) / 255);
        }
    }
}

void mirrorPixels(PixelBuffer& pixels, const Mark& mark) {
    const auto& box = mark.clip;
    const size_t stride = static_cast<size_t>(pixels.width) * 4;
    const size_t rowBytes = static_cast<size_t>(box.right - box.left) * 4;
    auto* first = pixels.bgra.data() + box.top * stride + box.left * 4;
    if (mark.tool == MirrorX) {
        for (LONG y = box.top; y < box.bottom; ++y) {
            auto* row = first + (y - box.top) * stride;
            for (size_t offset = 0; offset + 4 <= rowBytes / 2; offset += 4)
                std::swap_ranges(row + offset, row + offset + 4, row + rowBytes - offset - 4);
        }
    } else {
        for (LONG y = 0; y < (box.bottom - box.top) / 2; ++y) {
            auto* row = first + y * stride;
            std::swap_ranges(row, row + rowBytes, first + (box.bottom - box.top - y - 1) * stride);
        }
    }
}

void applyMark(PixelBuffer& pixels, const PixelBuffer& original, Mark& mark) {
    if (mark.tool == Eraser) {
        Point previous = mark.points.front();
        for (const auto point : mark.points) {
            eraseSegment(pixels.bgra.data(), original.bgra.data(), pixels.width, mark.clip, previous, point, mark.width);
            previous = point;
        }
    } else if (mark.tool == Mosaic) {
        mark.tileColors.clear();
        const auto scan = [&](const RECT& tile, auto visit) {
            for (LONG y = tile.top; y < tile.bottom; ++y) {
                auto* pixel = pixels.bgra.data() + (static_cast<size_t>(y) * pixels.width + tile.left) * 4;
                for (LONG x = tile.left; x < tile.right; ++x, pixel += 4) visit(pixel);
            }
        };
        mosaicTiles(mark, [&](const RECT& tile) {
            std::array<std::uint64_t, 4> sum{};
            scan(tile, [&](auto pixel) { for (size_t c = 0; c < 4; ++c) sum[c] += pixel[c]; });
            const auto count = static_cast<std::uint64_t>(tile.right - tile.left) * (tile.bottom - tile.top);
            std::array<BYTE, 4> average{};
            for (size_t c = 0; c < 4; ++c) average[c] = static_cast<BYTE>((sum[c] + count / 2) / count);
            scan(tile, [&](auto pixel) { std::copy(average.begin(), average.end(), pixel); });
            const unsigned alpha = average[3];
            const auto channel = [alpha](BYTE value) {
                return static_cast<BYTE>(alpha ? std::min(255u, (value * 255u + alpha / 2) / alpha) : 0);
            };
            mark.tileColors.emplace_back(average[3], channel(average[2]), channel(average[1]), channel(average[0]));
        });
    } else {
        gd::Bitmap bitmap(pixels.width, pixels.height, pixels.width * 4, PixelFormat32bppPARGB, pixels.bgra.data());
        gd::Graphics drawing(&bitmap);
        drawMark(drawing, mark);
    }
}

std::optional<PictureFormat> formatFor(const fs::path& path) {
    const auto extension = path.extension().native();
    if (_wcsicmp(extension.c_str(), L".png") == 0) return PictureFormat::Png;
    if (_wcsicmp(extension.c_str(), L".jpg") == 0 || _wcsicmp(extension.c_str(), L".jpeg") == 0)
        return PictureFormat::Jpeg;
    return {};
}

constexpr int exportDialogId = 307;
enum ExportControl { ExportWidthLabel = 410, ExportWidth, ExportHeightLabel, ExportHeight,
                     ExportAspect, ExportQualityLabel, ExportQuality, ExportQualityValue, ExportStatus };

struct ExportOptions {
    unsigned pixels{};
    bool byHeight{};
    unsigned jpegQuality{95};
};

struct ExportDialog {
    unsigned width, height;
    bool jpeg, dark, highContrast;
    bool previewOnly;
    bool updating{true};
    ExportOptions options;
};

std::pair<unsigned, unsigned> exportSize(unsigned width, unsigned height, const ExportOptions& options) {
    if (!width || !height) return {};
    if (!options.pixels) return {width, height};
    const auto scaled = [pixels = options.pixels](unsigned from, unsigned to) {
        const auto value = (std::uint64_t{pixels} * to + from / 2) / from;
        return static_cast<unsigned>(std::clamp<std::uint64_t>(value, 1, std::numeric_limits<unsigned>::max()));
    };
    if (options.byHeight) return {scaled(height, width), options.pixels};
    return {options.pixels, scaled(width, height)};
}

bool validExportSize(unsigned width, unsigned height, bool jpeg) {
    constexpr auto maxPixels = 192ull * 1024 * 1024 / 4;
    const auto maxSide = jpeg ? 65535u : 1048576u;
    return width && height && width <= maxSide && height <= maxSide && std::uint64_t{width} * height <= maxPixels;
}

void showExportValidity(HWND dialog, bool valid) {
    SetDlgItemTextW(dialog, ExportStatus, valid ? L"" : tr(L"输出尺寸无效或过大。"));
    EnableWindow(GetDlgItem(dialog, IDOK), valid);
}

void updateExportQuality(HWND dialog, ExportDialog& state) {
    state.options.jpegQuality = static_cast<unsigned>(SendDlgItemMessageW(dialog, ExportQuality, TBM_GETPOS, 0, 0));
    SetDlgItemInt(dialog, ExportQualityValue, state.options.jpegQuality, FALSE);
}

INT_PTR CALLBACK exportDialog(HWND dialog, UINT message, WPARAM wp, LPARAM lp) {
    if (message == WM_INITDIALOG) {
        auto& state = *reinterpret_cast<ExportDialog*>(lp);
        SetWindowLongPtrW(dialog, DWLP_USER, lp);
        styleUtilityDialog(dialog, state.dark, state.highContrast, CornerTarget::Export);
        SetWindowTextW(dialog, tr(L"导出设置"));
        SetDlgItemTextW(dialog, ExportWidthLabel, tr(L"宽度（像素）"));
        SetDlgItemTextW(dialog, ExportHeightLabel, tr(L"高度（像素）"));
        SetDlgItemTextW(dialog, ExportAspect, tr(L"宽高比已锁定"));
        SetDlgItemTextW(dialog, IDOK, tr(L"保存"));
        SetDlgItemTextW(dialog, IDCANCEL, tr(L"取消"));
        for (int id : {ExportWidth, ExportHeight}) SendDlgItemMessageW(dialog, id, EM_SETLIMITTEXT, 7, 0);
        SetDlgItemInt(dialog, ExportWidth, state.width, FALSE);
        SetDlgItemInt(dialog, ExportHeight, state.height, FALSE);
        if (state.jpeg) {
            SetDlgItemTextW(dialog, ExportQualityLabel, tr(L"JPEG 质量"));
            SendDlgItemMessageW(dialog, ExportQuality, TBM_SETRANGE, TRUE, MAKELPARAM(1, 100));
            SendDlgItemMessageW(dialog, ExportQuality, TBM_SETPOS, TRUE, state.options.jpegQuality);
            updateExportQuality(dialog, state);
        } else {
            ShowWindow(GetDlgItem(dialog, ExportQuality), SW_HIDE);
        }
        showExportValidity(dialog, validExportSize(state.width, state.height, state.jpeg));
        state.updating = false;
        SetFocus(GetDlgItem(dialog, ExportWidth));
        SendDlgItemMessageW(dialog, ExportWidth, EM_SETSEL, 0, -1);
        return FALSE;
    }
    auto* state = reinterpret_cast<ExportDialog*>(GetWindowLongPtrW(dialog, DWLP_USER));
    if (!state) return FALSE;
    if (message == WM_HSCROLL && reinterpret_cast<HWND>(lp) == GetDlgItem(dialog, ExportQuality)) {
        updateExportQuality(dialog, *state);
        return TRUE;
    }
    if (message == WM_CLOSE || (message == WM_COMMAND && LOWORD(wp) == IDCANCEL)) {
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    }
    if (message == WM_COMMAND) {
        const auto id = LOWORD(wp);
        if (id == IDOK) {
            if (IsWindowEnabled(GetDlgItem(dialog, IDOK))) EndDialog(dialog, IDOK);
            return TRUE;
        }
        if (!state->updating && HIWORD(wp) == EN_CHANGE && (id == ExportWidth || id == ExportHeight)) {
            wchar_t input[9]{};
            const auto count = GetDlgItemTextW(dialog, id, input, static_cast<int>(std::size(input)));
            unsigned pixels{};
            if (count && std::ranges::all_of(std::wstring_view(input, count), [](wchar_t ch) { return ch >= L'0' && ch <= L'9'; }))
                pixels = GetDlgItemInt(dialog, id, nullptr, FALSE);
            state->options.byHeight = id == ExportHeight;
            state->options.pixels = pixels;
            const auto [width, height] = exportSize(state->width, state->height, state->options);
            const auto valid = pixels && validExportSize(width, height, state->jpeg) &&
                (!state->previewOnly || (width <= state->width && height <= state->height));
            state->updating = true;
            const int other = id == ExportWidth ? ExportHeight : ExportWidth;
            if (valid) SetDlgItemInt(dialog, other, id == ExportWidth ? height : width, FALSE);
            else SetDlgItemTextW(dialog, other, L"");
            state->updating = false;
            showExportValidity(dialog, valid);
            return TRUE;
        }
    }
    return utilityDialogColors(message, wp, state->dark, state->highContrast,
                               reinterpret_cast<HWND>(lp) == GetDlgItem(dialog, ExportStatus));
}

} // namespace

std::wstring pictureOutputSummary(unsigned width, unsigned height, PictureFormat format, const PixelBuffer* output) {
    const bool jpeg = format == PictureFormat::Jpeg;
    // For asynchronous PNG export the full buffer is still pending. State the encoder policy.
    bool transparent = !output;
    if (output) {
        for (size_t i = 3; i < output->bgra.size(); i += 4) {
            if (output->bgra[i] != 255) { transparent = true; break; }
        }
    }
    const auto alpha = tr(!transparent ? L"不透明" : jpeg ? L"透明区域将填充白色" : L"保留透明度");
    return std::to_wstring(width) + L" × " + std::to_wstring(height) +
        (jpeg ? L" px · JPEG · " : L" px · PNG · ") + alpha + L"\n" +
        tr(L"每通道 8 位 SDR，高位深或 HDR 信息可能丢失。");
}

struct ImageEditor::State {
    HWND window{};
    HWND hints{}, hovered{}, textInput{};
    HFONT textFont{};
    int textFontPixels{};
    RECT textInputBox{};
    bool textCaretVisible{};
    HINSTANCE instance{};
    HFONT font{};
    ULONG_PTR gdiplus{};
    UINT dpi{96};
    bool dark{}, highContrast{}, loading{};
    ChromePalette theme{lightChrome};
    EditorInput source;
    fs::path destination;
    std::optional<PictureRevision> revision;
    ExportOptions exportOptions;
    std::function<void(const fs::path&)> saved;
    std::unique_ptr<LatestWorker<DecodeRequest, PixelBuffer>> worker;
    PixelBuffer base, rendered;
    std::vector<Mark> marks;
    size_t cursor{};
    std::uint64_t editRevision{};
    std::optional<size_t> savedAt{0};
    std::optional<Mark> gesture;
    std::optional<Mark> textDraft;
    RECT crop{}, viewport{};
    RECT cropDraft{};
    std::optional<CropDrag> cropDrag;
    size_t cropRatio{};
    gd::RectF imageRect{};
    ChromeSurface preview, livePen, originalPreview, interactionSource, resizeFrame;
    RECT arrangedClient{};
    SIZE preparedResize{};
    UINT preparedResizeDpi{};
    bool layeredResize{}, submittingResize{};
    SIZE interactionSourceSize{};
    bool previewValid{}, penValid{}, sizing{}, interactivePreview{};
    bool originalPreviewValid{};
    std::array<ChromeControlPlacement, toolOrder.size() + colors.size() + (cropApply - cropRatioBase + 1)
                                      + actionButtons.size() + 4> chromeLayout{};
    RECT zoomPercent{}, zoomSliderBox{}, widthControls{};
    int historyDivider{};
    HWND resizeFocus{};
    ULONGLONG lastPenPresent{};
    float scale{1};
    float zoom{1};
    Point pan{};
    std::optional<Point> panStart;
    bool leftPan{}, wheelWidth{}, sampling{};
    std::optional<COLORREF> hoverColor;
    int widthRemainder{};
    Tool tool{Pen};
    Tool beforeCrop{Pen};
    int strokeWidth{4};
    COLORREF ink{colors.front().color};
    const wchar_t* status{};
    void success(const wchar_t* message) {
        status = message;
        SetTimer(window, feedbackTimer, ui::editorFeedbackTime, nullptr);
    }

    ~State() {
        if (window) DestroyWindow(window);
        worker.reset();
        if (font) DeleteObject(font);
        if (textFont) DeleteObject(textFont);
        if (gdiplus) gd::GdiplusShutdown(gdiplus);
    }

    int dip(int value) const { return MulDiv(value, dpi, 96); }
    bool ready() const { return !base.bgra.empty() && !loading; }
    bool changed() const { return !savedAt || *savedAt != cursor; }
    bool pendingCrop() const { return tool == Crop && !IsRectEmpty(&cropDraft) && !EqualRect(&crop, &cropDraft); }
    const PixelBuffer& pixels() const { return rendered.bgra.empty() ? base : rendered; }
    void invalidatePreview() { previewValid = penValid = false; }
    const wchar_t* guide() const {
        if (sampling) return hoverColor == CLR_INVALID ? tr(L"透明像素，请换个位置。") : tr(L"单击图片取色，Esc 取消。");
        if (status) return tr(status);
        if (loading) return tr(L"正在读取原图…");
        if (!ready()) return tr(L"无法按原尺寸编辑这张图片。");
        if (textDraft) return tr(L"输入文字。Ctrl+Enter 应用，Esc 取消。");
        if (tool == PanTool) return tr(L"按住鼠标左键拖动放大的图片。");
        if (tool == Text) return tr(L"单击直接输入文字，或拖出文字框。");
        if (tool == Eraser) return tr(L"拖动擦除编辑痕迹。");
        if (tool == Crop) return tr(L"拖动裁剪框或手柄，按 Enter 应用，Esc 取消。");
        if (tool == Mosaic) return tr(L"在需要遮盖的位置拖动画笔。");
        return tr(L"在图片上拖动绘制。");
    }

    void refresh() {
        for (HWND child = GetWindow(window, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT)) {
            if (child == textInput) continue;
            const int id = GetDlgCtrlID(child);
            bool enabled = ready() && (id != Undo || cursor > 0) && (id != Redo || cursor < marks.size());
            if (id == cropApply) enabled = enabled && pendingCrop();
            if (needsAppliedCrop(id)) enabled = enabled && !pendingCrop();
            if (id > cropRatioBase && id < cropReset) enabled = enabled && ratioUnits(crop, cropRatios[id - cropRatioBase]) > 0;
            EnableWindow(child, enabled);
        }
        RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
    }

    static LRESULT CALLBACK buttonProc(HWND control, UINT message, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data) {
        auto* self = reinterpret_cast<State*>(data);
        if (message == WM_MOUSEMOVE && self->hovered != control) {
            const auto previous = std::exchange(self->hovered, control);
            if (previous) InvalidateRect(previous, nullptr, FALSE);
            InvalidateRect(control, nullptr, FALSE);
            TRACKMOUSEEVENT tracking{sizeof(tracking), TME_LEAVE, control, 0};
            TrackMouseEvent(&tracking);
        } else if (message == WM_MOUSELEAVE && self->hovered == control) {
            self->hovered = nullptr;
            InvalidateRect(control, nullptr, FALSE);
        } else if (message == WM_NCDESTROY) {
            if (self->hovered == control) self->hovered = nullptr;
            RemoveWindowSubclass(control, buttonProc, id);
        }
        return DefSubclassProc(control, message, wp, lp);
    }

    void setWidth(HWND control, int value) {
        value = std::clamp(value, minimumWidth, maximumWidth);
        if (std::exchange(strokeWidth, value) == value) return;
        InvalidateRect(control, nullptr, FALSE);
        RECT bar{};
        GetClientRect(window, &bar);
        bar.top = viewport.bottom;
        InvalidateRect(window, &bar, FALSE);
        if (textDraft) {
            textDraft->width = std::max(1, dip(strokeWidth)) / scale;
            positionTextInput();
        }
    }

    RECT sliderTrack(RECT client) const {
        const int margin = dip(9);
        const LONG left = client.left + margin;
        return {left, client.top, std::max(left + 1, client.right - margin), client.bottom};
    }

    void paintSlider(HWND control, HDC target) const {
        RECT client{};
        GetClientRect(control, &client);
        paintSlider(control, target, client);
    }

    void paintSlider(HWND control, HDC target, RECT client) const {
        fillChrome(target, client, theme.chrome);
        const bool enabled = IsWindowEnabled(control) != FALSE;
        const auto rail = enabled ? theme.subtle : theme.border;
        const auto accent = enabled ? theme.accent : theme.subtle;
        const float progress = GetDlgCtrlID(control) == ZoomSlider
            ? std::log2(zoom * 100 / minimumZoom) / std::log2(float(maximumZoom) / minimumZoom)
            : float(strokeWidth - minimumWidth) / (maximumWidth - minimumWidth);
        drawChromeSlider(target, client, sliderTrack(client), dpi / 96.0f, progress,
            GetCapture() == control, theme.chrome, rail, accent, accent);
        drawKeyboardFocus(control, target, client, theme.text);
    }

    static LRESULT CALLBACK sliderProc(HWND control, UINT message, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data) {
        auto* self = reinterpret_cast<State*>(data);
        const bool magnify = id == ZoomSlider;
        const int minimum = magnify ? minimumZoom : minimumWidth;
        const int maximum = magnify ? maximumZoom : maximumWidth;
        const int page = magnify ? 25 : 4;
        const int value = magnify ? static_cast<int>(std::lround(self->zoom * 100)) : self->strokeWidth;
        const auto set = [&](int next) {
            if (magnify) self->setZoom(self->viewportCenter(), next / 100.0f);
            else self->setWidth(control, next);
        };
        const auto trackPointer = [&] {
            RECT client{};
            GetClientRect(control, &client);
            const auto track = self->sliderTrack(client);
            const LONG x = std::clamp<LONG>(GET_X_LPARAM(lp), track.left, track.right);
            if (magnify) {
                // Equal travel for each doubling keeps the low end usable.
                const float progress = float(x - track.left) / (track.right - track.left);
                set(static_cast<int>(std::lround(minimum * std::pow(float(maximum) / minimum, progress))));
            } else set(minimum + MulDiv(x - track.left, maximum - minimum, track.right - track.left));
        };
        switch (message) {
        case WM_PAINT: {
            PAINTSTRUCT paint{};
            const HDC dc = BeginPaint(control, &paint);
            if (!IsRectEmpty(&paint.rcPaint))
                paintBuffered(dc, paint.rcPaint, [&](HDC target) { self->paintSlider(control, target); });
            EndPaint(control, &paint);
            return 0;
        }
        case WM_PRINTCLIENT: self->paintSlider(control, reinterpret_cast<HDC>(wp)); return 0;
        case WM_ERASEBKGND: return 1;
        case WM_GETDLGCODE:
            if (!lp) return DLGC_WANTARROWS;
            switch (reinterpret_cast<const MSG*>(lp)->wParam) {
            case VK_HOME: case VK_END: case VK_PRIOR: case VK_NEXT: return DLGC_WANTMESSAGE;
            default: return DLGC_WANTARROWS;
            }
        case WM_KEYDOWN:
            switch (wp) {
            case VK_LEFT: case VK_DOWN: set(value - 1); return 0;
            case VK_RIGHT: case VK_UP: set(value + 1); return 0;
            case VK_NEXT: set(value - page); return 0;
            case VK_PRIOR: set(value + page); return 0;
            case VK_HOME: set(minimum); return 0;
            case VK_END: set(maximum); return 0;
            }
            break;
        case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK:
            SetFocus(control);
            SetCapture(control);
            trackPointer();
            InvalidateRect(control, nullptr, FALSE);
            return 0;
        case WM_MOUSEMOVE:
            if (GetCapture() == control) trackPointer();
            return 0;
        case WM_LBUTTONUP:
            if (GetCapture() == control) { trackPointer(); ReleaseCapture(); }
            return 0;
        case WM_CANCELMODE:
            if (GetCapture() == control) ReleaseCapture();
            return 0;
        case WM_CAPTURECHANGED: case WM_SETFOCUS: case WM_KILLFOCUS: case WM_ENABLE:
            InvalidateRect(control, nullptr, FALSE);
            return 0;
        case WM_UPDATEUISTATE: InvalidateRect(control, nullptr, FALSE); break;
        case TBM_GETPOS: return value;
        case TBM_GETRANGEMIN: return minimum;
        case TBM_GETRANGEMAX: return maximum;
        case TBM_SETPOS: set(static_cast<int>(lp)); return 0;
        case WM_NCDESTROY: RemoveWindowSubclass(control, sliderProc, id); break;
        }
        return DefWindowProcW(control, message, wp, lp);
    }

    void applyChrome() const {
        setChromeWindowCorners(hints, true, CornerTarget::Tooltips);
        styleChromeWindow(window, theme.chrome, dark, highContrast, CornerTarget::Editor, ChromeResize::ComposeFrame);
    }

    bool createControls() {
        hints = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX,
                                0, 0, 0, 0, window, nullptr, instance, nullptr);
        auto control = [&](int id, const wchar_t* label, bool visible = true) {
            const HWND button = CreateWindowExW(0, L"Button", label,
                WS_CHILD | WS_TABSTOP | WS_CLIPSIBLINGS | BS_OWNERDRAW | (visible ? WS_VISIBLE : 0),
                0, 0, 0, 0, window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, nullptr);
            if (!button) return false;
            SetWindowSubclass(button, buttonProc, 1, reinterpret_cast<DWORD_PTR>(this));
            if (hints) {
                TOOLINFOW tip{sizeof(tip)};
                tip.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
                tip.hwnd = window;
                tip.uId = reinterpret_cast<UINT_PTR>(button);
                tip.lpszText = LPSTR_TEXTCALLBACKW;
                SendMessageW(hints, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&tip));
            }
            return true;
        };
        for (const auto id : toolOrder)
            if (!control(id, tr(tools[id - Rectangle]))) return false;
        for (const auto& button : actionButtons)
            if (!control(button.id, tr(button.label))) return false;
        for (size_t i = 0; i < colors.size(); ++i)
            if (!control(ColorPreset + static_cast<int>(i), tr(colors[i].label))) return false;
        for (size_t i = 0; i < cropRatios.size(); ++i)
            if (!control(cropRatioBase + static_cast<int>(i), tr(cropRatios[i].label), false)) return false;
        if (!control(cropReset, tr(L"还原"), false) || !control(cropApply, tr(L"应用裁剪"), false)) return false;
        if (!control(WheelWidth, tr(L"滚轮调节笔宽")) || !control(WheelZoom, tr(L"滚轮缩放图片"))) return false;
        for (const int id : {Width, ZoomSlider}) {
            const HWND slider = CreateWindowExW(0, L"Static", tr(id == Width ? L"笔宽" : L"缩放"),
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_CLIPSIBLINGS | SS_NOTIFY, 0, 0, 0, 0, window,
                reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, nullptr);
            if (!slider || !SetWindowSubclass(slider, sliderProc, id, reinterpret_cast<DWORD_PTR>(this))) return false;
        }
        changeFont();
        return true;
    }

    std::wstring title() const {
        std::wstring name = tr(L"编辑图片");
        if (source.previewOnly) name += L" · " + std::wstring(tr(L"仅编辑预览")) + L" " +
            std::to_wstring(base.width) + L" × " + std::to_wstring(base.height);
        if (!source.sourceName.empty()) name += L" — " + source.sourceName;
        else if (!source.decode.path.empty()) name += L" — " + source.decode.path.filename().native();
        return name;
    }

    void changeFont() {
        const auto next = createUiFont(dip(ui::body));
        if (!next) return;
        for (HWND child = GetWindow(window, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT))
            SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(next), TRUE);
        if (font) DeleteObject(font);
        font = next;
    }

    void arrange(const RECT& client) {
        arrangedClient = client;
        const int gutter = dip(13), lower = client.bottom - dip(43), options = client.bottom - dip(84);
        const bool labeledActions = client.right >= dip(900);
        const int saveWidth = dip(client.right >= dip(656) ? 86 : 33);
        const int saveAsWidth = dip(labeledActions ? 106 : 33), copyWidth = dip(labeledActions ? 164 : 33);
        const int available = client.right - 2 * gutter - saveWidth - saveAsWidth - copyWidth - 2 * dip(6);
        const int slot = std::clamp((available - dip(28)) / static_cast<int>(toolOrder.size() + 4), dip(25), dip(36));
        const int button = std::min(slot, dip(ui::button));
        viewport = {0, 0, client.right, std::max(0L, client.bottom - dip(116))};
        positionImage();
        size_t count = 0;
        const auto place = [&](int id, int x, int y, int width, int height, bool show = true) {
            chromeLayout[count++] = {GetDlgItem(window, id), {x, y, x + width, y + height}, show};
        };
        const bool cropping = tool == Crop;
        for (size_t i = 0; i < toolOrder.size(); ++i) {
            const int gap = (i >= 4 ? dip(4) : 0) + (i >= 7 ? dip(4) : 0);
            place(toolOrder[i], gutter + static_cast<int>(i) * slot + gap, lower, button, button);
        }
        const int transforms = gutter + static_cast<int>(toolOrder.size()) * slot + dip(12);
        place(MirrorX, transforms, lower, button, button);
        place(MirrorY, transforms + slot, lower, button, button);
        historyDivider = transforms + 2 * slot + dip(4);
        place(Undo, transforms + 2 * slot + dip(8), lower, button, button);
        place(Redo, transforms + 3 * slot + dip(8), lower, button, button);
        widthControls = cropping ? RECT{} : RECT{gutter, options, gutter + dip(236), options + dip(29)};
        place(WheelWidth, gutter, options, dip(74), dip(29), !cropping);
        place(Width, gutter + dip(81), options, dip(109), dip(29), !cropping);
        for (size_t i = 0; i < colors.size(); ++i)
            place(ColorPreset + static_cast<int>(i), gutter + dip(236 + 27 * static_cast<int>(i)),
                  options, dip(24), dip(29), !cropping);
        place(Ink, gutter + dip(429), options, dip(29), dip(29), !cropping);
        place(Eyedropper, gutter + dip(461), options, dip(29), dip(29), !cropping);
        int optionX = gutter;
        for (int id = cropRatioBase; id <= cropApply; ++id) {
            const int width = dip(id == cropApply ? 96 : id == cropReset ? 70 : 48);
            place(id, optionX, options, width, dip(29), cropping);
            optionX += width + dip(id == cropReset - 1 ? 12 : 4);
        }
        const bool compact = client.right < dip(720);
        const int zoomTop = compact ? client.bottom - dip(115) : options;
        zoomPercent = {client.right - dip(112), zoomTop, client.right - dip(54), zoomTop + dip(29)};
        const int sliderWidth = compact ? dip(123) : std::min<int>(dip(154), zoomPercent.left - dip(510));
        zoomSliderBox = {zoomPercent.left - sliderWidth, zoomTop, zoomPercent.left, zoomPercent.bottom};
        place(ZoomSlider, zoomSliderBox.left, zoomTop, sliderWidth, dip(29));
        place(WheelZoom, zoomPercent.left, zoomTop, zoomPercent.right - zoomPercent.left, dip(29));
        place(FitView, client.right - gutter - dip(33), zoomTop - dip(compact ? 1 : 2), dip(ui::button), dip(ui::button));
        int x = client.right - gutter;
        for (const auto& [id, width] : std::array{std::pair{Save, saveWidth}, std::pair{SaveAs, saveAsWidth},
                                                  std::pair{Copy, copyWidth}}) {
            x -= width;
            place(id, x, lower, width, button);
            x -= dip(6);
        }
    }

    void applyLayout() {
        placeChromeControls(window, chromeLayout, !sizing);
        positionTextInput();
        RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_NOERASE |
                     (sizing ? RDW_NOCHILDREN : RDW_ALLCHILDREN));
    }

    void layout() {
        RECT client{};
        GetClientRect(window, &client);
        if (IsRectEmpty(&client)) return;
        arrange(client);
        applyLayout();
    }

    void fillExposedResizeArea() const {
        RECT client{};
        GetClientRect(window, &client);
        const LONG oldHeight = viewport.bottom + dip(116);
        if (client.right <= viewport.right && client.bottom <= oldHeight) return;
        const HDC dc = GetDC(window);
        if (!dc) return;
        const LONG footer = std::max<LONG>(0, client.bottom - dip(116));
        if (client.right > viewport.right) {
            fillChrome(dc, {viewport.right, 0, client.right, footer}, theme.canvas);
            fillChrome(dc, {viewport.right, footer, client.right, client.bottom}, theme.chrome);
        }
        if (client.bottom > oldHeight) fillChrome(dc, {0, oldHeight, client.right, client.bottom}, theme.chrome);
        ReleaseDC(window, dc);
        GdiFlush();
    }

    void positionImage(std::optional<Point> anchor = {}, POINT pointer = {}) {
        invalidatePreview();
        originalPreviewValid = false;
        if (sampling) previewColor({});
        if (IsRectEmpty(&crop) || IsRectEmpty(&viewport)) { imageRect = {}; return; }
        const float w = static_cast<float>(crop.right - crop.left), h = static_cast<float>(crop.bottom - crop.top);
        scale = std::min({1.0f, (viewport.right - viewport.left) / w, (viewport.bottom - viewport.top) / h}) * zoom;
        if (anchor) {
            pan = {pointer.x - (viewport.left + viewport.right - w * scale) / 2 - (anchor->x - crop.left) * scale,
                   pointer.y - (viewport.top + viewport.bottom - h * scale) / 2 - (anchor->y - crop.top) * scale};
        }
        const float x = std::max(0.0f, (w * scale - (viewport.right - viewport.left)) / 2);
        const float y = std::max(0.0f, (h * scale - (viewport.bottom - viewport.top)) / 2);
        pan = {std::clamp(pan.x, -x, x), std::clamp(pan.y, -y, y)};
        imageRect = {(viewport.left + viewport.right - w * scale) / 2 + pan.x,
                     (viewport.top + viewport.bottom - h * scale) / 2 + pan.y, w * scale, h * scale};
        if (scale == 1.0f) {
            // Keep live text and composited image pixels on the same device grid.
            imageRect.X = std::floor(imageRect.X);
            imageRect.Y = std::floor(imageRect.Y);
        }
    }

    POINT viewportCenter() const {
        return {(viewport.left + viewport.right) / 2, (viewport.top + viewport.bottom) / 2};
    }

    void setZoom(POINT point, float next) {
        if (!ready() || gesture || panStart || cropDrag || !PtInRect(&viewport, point)) return;
        next = std::clamp(next, minimumZoom / 100.0f, maximumZoom / 100.0f);
        if (next == zoom) return;
        const auto anchor = imagePoint(point.x, point.y);
        zoom = next;
        positionImage(anchor, point);
        positionTextInput();
        previewInteraction();
        InvalidateRect(GetDlgItem(window, WheelZoom), nullptr, FALSE);
        InvalidateRect(GetDlgItem(window, ZoomSlider), nullptr, FALSE);
    }

    bool brushWheel() const { return wheelWidth && tool != Crop; }

    void scrollAt(POINT point, int delta) {
        if (!ready() || gesture || panStart || cropDrag) return;
        const bool overControls = PtInRect(&widthControls, point) || PtInRect(&zoomSliderBox, point) ||
                                  PtInRect(&zoomPercent, point);
        if (brushWheel() && (PtInRect(&viewport, point) || overControls)) {
            widthRemainder += delta;
            setWidth(GetDlgItem(window, Width), strokeWidth + widthRemainder / WHEEL_DELTA);
            widthRemainder %= WHEEL_DELTA;
            return;
        }
        if (overControls) point = viewportCenter();
        else if (textDraft) return;
        setZoom(point, zoom * std::pow(1.25f, static_cast<float>(delta) / WHEEL_DELTA));
        if (sampling && !overControls) previewColor(sampleAt(point));
    }

    void previewInteraction() {
        interactivePreview = true;
        SetTimer(window, qualityTimer, qualityDelay, nullptr);
        InvalidateRect(window, &viewport, FALSE);
    }

    void finishPreviewInteraction() {
        KillTimer(window, qualityTimer);
        interactivePreview = false;
        invalidatePreview();
        originalPreviewValid = false;
        InvalidateRect(window, &viewport, FALSE);
    }

    void move(POINT point) {
        if (cropDrag) { updateCrop(point.x, point.y); return; }
        if (sampling && !panStart) { previewColor(sampleAt(point)); return; }
        if (!panStart) { updateGesture(point.x, point.y); return; }
        const Point next{static_cast<float>(point.x), static_cast<float>(point.y)};
        pan.x += next.x - panStart->x;
        pan.y += next.y - panStart->y;
        panStart = next;
        positionImage();
        previewInteraction();
    }

    Point imagePoint(int x, int y) const {
        return {std::clamp(crop.left + (x - imageRect.X) / scale, static_cast<float>(crop.left),
                           std::nextafter(static_cast<float>(crop.right), 0.0f)),
                std::clamp(crop.top + (y - imageRect.Y) / scale, static_cast<float>(crop.top),
                           std::nextafter(static_cast<float>(crop.bottom), 0.0f))};
    }

    // Read the edited image, excluding display interpolation, the backdrop and the live text draft.
    std::optional<COLORREF> sampleAt(POINT point) const {
        if (!PtInRect(&viewport, point) || !imageRect.Contains(static_cast<float>(point.x), static_cast<float>(point.y)))
            return {};
        const auto position = imagePoint(point.x, point.y);
        const auto& buffer = pixels();
        const auto* pixel = buffer.bgra.data() + (static_cast<size_t>(position.y) * buffer.width +
                                                 static_cast<size_t>(position.x)) * 4;
        const unsigned alpha = pixel[3];
        if (!alpha) return CLR_INVALID;
        const auto channel = [&](unsigned value) {
            return buffer.alpha == PixelAlpha::Straight ? value : std::min(255u, (value * 255 + alpha / 2) / alpha);
        };
        return RGB(channel(pixel[2]), channel(pixel[1]), channel(pixel[0]));
    }

    void previewColor(std::optional<COLORREF> color) {
        if (color == hoverColor) return;
        if (color && !hoverColor) {
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, window};
            TrackMouseEvent(&track);
        }
        hoverColor = color;
        const RECT hint{0, viewport.bottom, arrangedClient.right, arrangedClient.bottom - dip(86)};
        InvalidateRect(window, &hint, FALSE);
    }

    void paintChrome(HDC dc) {
        const auto& client = arrangedClient;
        const int h = client.bottom;
        fillChrome(dc, {0, viewport.bottom, client.right, h}, theme.chrome);
        if (sizing) {
            for (const auto& [control, box, show] : chromeLayout) {
                if (!control || !show) continue;
                const auto id = static_cast<UINT>(GetDlgCtrlID(control));
                const int buttonClip = SaveDC(dc);
                if (buttonClip) IntersectClipRect(dc, box.left, box.top, box.right, box.bottom);
                if (id == Width || id == ZoomSlider) paintSlider(control, dc, box);
                else {
                    const UINT state = IsWindowEnabled(control) ? 0 : ODS_DISABLED;
                    paintButton({ODT_BUTTON, id, 0, ODA_DRAWENTIRE, state, control, dc, box, 0});
                }
                if (buttonClip) RestoreDC(dc, buttonClip);
            }
        }
        for (const int y : {static_cast<int>(viewport.bottom), h - dip(49)})
            fillChrome(dc, {0, y, client.right, y + 1}, theme.border);
        fillChrome(dc, {historyDivider, h - dip(39), historyDivider + 1, h - dip(14)}, theme.border);
        if (tool != Crop) fillChrome(dc, {dip(245), h - dip(80), dip(245) + 1, h - dip(59)}, theme.border);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, theme.subtle);
        const auto previous = SelectObject(dc, font);
        if (tool != Crop) {
            const int shownWidth = tool == Text ? static_cast<int>(std::lround(strokeWidth * textSizeRatio)) : strokeWidth;
            const std::wstring value = std::to_wstring(shownWidth) + L" px";
            RECT widthValue{dip(201), h - dip(84), dip(245), h - dip(55)};
            DrawTextW(dc, value.c_str(), -1, &widthValue, DT_SINGLELINE | DT_CENTER | DT_VCENTER);
        }
        RECT hint{dip(15), h - dip(115), client.right - dip(15), h - dip(89)};
        if (zoomSliderBox.top < hint.bottom) hint.right = zoomSliderBox.left - dip(6);
        if (status) {
            drawChromeGlyph(dc, {hint.left, hint.top, hint.left + dip(18), hint.bottom}, Glyph::Check,
                            dpi / 96.0f, theme.accent, theme.chrome);
            hint.left += dip(23);
        }
        const bool custom = tool != Crop && std::ranges::find(colors, ink, &InkChoice::color) == colors.end();
        if (sampling ? hoverColor && *hoverColor != CLR_INVALID : custom && !status) {
            const auto color = sampling ? *hoverColor : ink;
            const int mid = (hint.top + hint.bottom) / 2, r = dip(8);
            roundChrome(dc, {hint.left, mid - r, hint.left + 2 * r, mid + r}, 2 * r, color, theme.border);
            hint.left += dip(22);
            if (hint.right - hint.left >= dip(340)) {
                wchar_t value[8]{};
                swprintf_s(value, L"#%02X%02X%02X", GetRValue(color), GetGValue(color), GetBValue(color));
                drawUiTextOnSurface(dc, font, hint, value, theme.subtle, theme.chrome, DT_LEFT);
                hint.left += dip(76);
            }
        }
        drawUiTextOnSurface(dc, font, hint, guide(), theme.subtle, theme.chrome, DT_LEFT);
        SelectObject(dc, previous);
    }

    bool prepareInteractionSource(HDC dc, const PixelBuffer& original) {
        constexpr unsigned maxSide = 1536;
        const auto longest = std::max(original.width, original.height);
        if (longest <= maxSide || scale * longest > 1.5f * maxSide) return false;
        if (interactionSourceSize.cx) return true;
        const auto width = std::max(1, MulDiv(original.width, maxSide, longest));
        const auto height = std::max(1, MulDiv(original.height, maxSide, longest));
        if (!interactionSource.resize(dc, width, height)) return false;
        std::array<unsigned, maxSide> columns{};
        for (int x = 0; x < width; ++x)
            columns[x] = static_cast<unsigned>((2ull * x + 1) * original.width / (2 * width));
        for (int y = 0; y < height; ++y) {
            const auto row = (2ull * y + 1) * original.height / (2 * height);
            const auto* input = original.bgra.data() + row * original.width * 4;
            auto* output = interactionSource.pixels + static_cast<size_t>(y) * interactionSource.width * 4;
            for (int x = 0; x < width; ++x) std::memcpy(output + x * 4, input + columns[x] * 4, 4);
        }
        interactionSourceSize = {width, height};
        return true;
    }

    gd::HatchBrush checkerBrush() const {
        const auto checker = ippview::checkerColors(dark);
        return gd::HatchBrush(gd::HatchStyleLargeCheckerBoard,
            highContrast ? rgba(theme.border) : gd::Color(checker[0]),
            highContrast ? rgba(theme.canvas) : gd::Color(checker[1]));
    }

    void paintImage(HDC dc, bool unedited = false) {
        fillChrome(dc, viewport, theme.canvas);
        if (base.bgra.empty() || imageRect.Width <= 0 || imageRect.Height <= 0) return;
        auto& buffer = unedited ? base : const_cast<PixelBuffer&>(pixels());
        const bool quick = sizing || interactivePreview;
        const bool cached = quick && !unedited && prepareInteractionSource(dc, buffer);
        const UINT bitmapWidth = cached ? interactionSourceSize.cx : buffer.width;
        const UINT bitmapHeight = cached ? interactionSourceSize.cy : buffer.height;
        const UINT stride = (cached ? interactionSource.width : buffer.width) * 4;
        gd::Bitmap bitmap(bitmapWidth, bitmapHeight, stride, PixelFormat32bppPARGB,
                          cached ? interactionSource.pixels : buffer.bgra.data());
        gd::Graphics drawing(dc);
        drawing.SetClip(area(viewport));
        drawing.SetClip(imageRect, gd::CombineModeIntersect);
        auto checker = checkerBrush();
        gd::RectF visible;
        gd::RectF::Intersect(visible, imageRect, {0, 0, static_cast<float>(viewport.right),
                                                       static_cast<float>(viewport.bottom)});
        if (visible.IsEmptyArea()) return;
        drawing.FillRectangle(&checker, visible);
        if (quick) {
            drawing.SetInterpolationMode(gd::InterpolationModeBilinear);
            drawing.SetPixelOffsetMode(gd::PixelOffsetModeHalf);
            const float sx = static_cast<float>(bitmapWidth) / buffer.width;
            const float sy = static_cast<float>(bitmapHeight) / buffer.height;
            drawing.DrawImage(&bitmap, visible, (crop.left + (visible.X - imageRect.X) / scale) * sx,
                              (crop.top + (visible.Y - imageRect.Y) / scale) * sy,
                              visible.Width / scale * sx, visible.Height / scale * sy, gd::UnitPixel);
            return;
        }
        drawing.SetInterpolationMode(gd::InterpolationModeHighQualityBicubic);
        drawing.DrawImage(&bitmap, imageRect, static_cast<float>(crop.left), static_cast<float>(crop.top),
                          static_cast<float>(crop.right - crop.left), static_cast<float>(crop.bottom - crop.top), gd::UnitPixel);
    }

    bool needsInkPreview() const {
        return scale > 1 && std::any_of(marks.begin(), marks.begin() + cursor,
            [](const Mark& mark) { return mark.tool == Pen; });
    }

    bool paintInkPreview() {
        // The saved raster can contain subpixel strokes. Render them once at the viewport's
        // resolution, starting from the clean image so there is no enlarged halo underneath.
        paintImage(preview.dc, true);
        Point direction{1, 1}, offset{};
        const auto reflect = [&](const Mark& mark) {
            if (mark.tool == MirrorX) {
                offset.x += direction.x * (mark.clip.left + mark.clip.right);
                direction.x = -direction.x;
            } else if (mark.tool == MirrorY) {
                offset.y += direction.y * (mark.clip.top + mark.clip.bottom);
                direction.y = -direction.y;
            }
        };
        // The base already includes all flips. Each older mark needs only the flips
        // that followed it, around the crop in effect at the time of each flip.
        bool needsOriginal = false;
        for (size_t i = cursor; i > 0; --i) {
            reflect(marks[i - 1]);
            if (marks[i - 1].tool == Eraser) needsOriginal = true;
        }
        if (needsOriginal && !originalPreviewValid) {
            if (!originalPreview.resize(preview.dc, viewport.right, viewport.bottom) ||
                !BitBlt(originalPreview.dc, 0, 0, viewport.right, viewport.bottom, preview.dc, 0, 0, SRCCOPY))
                return false;
            originalPreviewValid = true;
        }
        RECT clip = selection({imageRect.X, imageRect.Y}, {imageRect.GetRight(), imageRect.GetBottom()});
        if (!IntersectRect(&clip, &clip, &viewport)) return true;
        for (size_t i = 0; i < cursor; ++i) {
            const auto& mark = marks[i];
            if (mark.tool == Crop) continue;
            if (isMirror(mark.tool)) { reflect(mark); continue; }
            if (mark.tool == Eraser) {
                GdiFlush();
                const auto project = [&](Point p) {
                    return screenPoint({offset.x + direction.x * p.x, offset.y + direction.y * p.y});
                };
                Point a = project(mark.points.front());
                for (auto point : mark.points) {
                    const auto b = project(point);
                    eraseSegment(preview.pixels, originalPreview.pixels, preview.width, clip, a, b, mark.width * scale);
                    a = b;
                }
                continue;
            }
            gd::Graphics drawing(preview.dc);
            drawing.SetClip(imageRect);
            const auto origin = screenPoint(offset);
            drawing.TranslateTransform(origin.x, origin.y);
            drawing.ScaleTransform(scale * direction.x, scale * direction.y);
            if (mark.tool == Mosaic) {
                auto checker = checkerBrush();
                size_t index = 0;
                mosaicTiles(mark, [&](RECT tile) {
                    const auto color = mark.tileColors[index++];
                    if (color.GetA() != 255) drawing.FillRectangle(&checker, area(tile));
                    gd::SolidBrush fill(color);
                    drawing.FillRectangle(&fill, area(tile));
                });
            } else drawMark(drawing, mark, true);
        }
        return true;
    }

    bool ensurePreview(HDC target) {
        if (!preview.resize(target, viewport.right, viewport.bottom)) return false;
        if (!previewValid) {
            if (!needsInkPreview() || !paintInkPreview()) paintImage(preview.dc);
            GdiFlush();
            previewValid = true;
        }
        return true;
    }

    void paintCrop(HDC dc, const RECT& damage) const {
        if (IsRectEmpty(&cropDraft)) return;
        const auto a = screenPoint({static_cast<float>(cropDraft.left), static_cast<float>(cropDraft.top)});
        const auto b = screenPoint({static_cast<float>(cropDraft.right), static_cast<float>(cropDraft.bottom)});
        const gd::RectF frame{a.x, a.y, b.x - a.x, b.y - a.y};
        gd::Graphics drawing(dc);
        drawing.SetClip(area(damage));
        drawing.SetSmoothingMode(gd::SmoothingModeAntiAlias);
        gd::Region mask(imageRect);
        mask.Exclude(frame);
        gd::SolidBrush shade(rgba(theme.canvas, 165));
        drawing.FillRegion(&shade, &mask);
        const auto edge = highContrast ? theme.text : theme.accent;
        gd::Pen underlay(gd::Color(210, 0, 0, 0), static_cast<float>(std::max(2, dip(3))));
        gd::Pen outline(rgba(edge), static_cast<float>(std::max(1, dip(1))));
        drawing.DrawRectangle(&underlay, frame);
        drawing.DrawRectangle(&outline, frame);
        gd::Pen grid(gd::Color(92, 255, 255, 255), 1.f);
        for (const float fraction : {1.f / 3, 2.f / 3}) {
            const float x = std::lerp(a.x, b.x, fraction), y = std::lerp(a.y, b.y, fraction);
            drawing.DrawLine(&grid, x, a.y, x, b.y);
            drawing.DrawLine(&grid, a.x, y, b.x, y);
        }
        const float half = static_cast<float>(dip(4));
        gd::SolidBrush grip(rgba(edge));
        for (const float y : {a.y, (a.y + b.y) / 2, b.y}) for (const float x : {a.x, (a.x + b.x) / 2, b.x}) {
            if (x == (a.x + b.x) / 2 && y == (a.y + b.y) / 2) continue;
            drawing.FillRectangle(&grip, x - half, y - half, 2 * half, 2 * half);
        }
        const float tagWidth = static_cast<float>(dip(116)), tagHeight = static_cast<float>(dip(22));
        const float tagX = std::clamp(b.x - tagWidth - dip(6), 0.0f,
                                     std::max(0.0f, viewport.right - tagWidth));
        const float tagY = std::clamp(b.y - tagHeight - dip(6), 0.0f,
                                     std::max(0.0f, viewport.bottom - tagHeight));
        const gd::RectF tag{tagX, tagY, tagWidth, tagHeight};
        gd::SolidBrush surface(rgba(theme.chrome)), text(rgba(theme.text));
        drawing.FillRectangle(&surface, tag);
        const auto dimensions = std::to_wstring(cropDraft.right - cropDraft.left) + L" × " +
            std::to_wstring(cropDraft.bottom - cropDraft.top) + L" px";
        const gd::Font label(L"Microsoft YaHei UI", static_cast<float>(dip(ui::meta)), gd::FontStyleRegular, gd::UnitPixel);
        gd::StringFormat alignment;
        alignment.SetAlignment(gd::StringAlignmentCenter);
        alignment.SetLineAlignment(gd::StringAlignmentCenter);
        drawing.SetTextRenderingHint(gd::TextRenderingHintAntiAliasGridFit);
        drawing.DrawString(dimensions.c_str(), static_cast<int>(dimensions.size()), &label, tag, &alignment, &text);
    }

    void paintCanvas(HDC dc, const RECT& dirty) {
        if (dirty.bottom > viewport.bottom) paintChrome(dc);
        RECT damage{};
        if (!IntersectRect(&damage, &dirty, &viewport)) return;
        if (ensurePreview(dc)) {
            const HDC backBuffer = penValid ? livePen.dc : preview.dc;
            BitBlt(dc, damage.left, damage.top, damage.right - damage.left, damage.bottom - damage.top,
                   backBuffer, damage.left, damage.top, SRCCOPY);
        } else paintImage(dc);
        if (tool == Crop) { paintCrop(dc, damage); return; }
        if (!gesture || penValid) return;
        gd::Graphics drawing(dc);
        drawing.SetClip(area(damage));
        drawing.SetClip(imageRect, gd::CombineModeIntersect);
        drawing.TranslateTransform(imageRect.X - crop.left * scale, imageRect.Y - crop.top * scale);
        drawing.ScaleTransform(scale, scale);
        if (gesture->tool == Mosaic) {
            gd::HatchBrush mosaic(gd::HatchStyleSmallCheckerBoard, gd::Color(105, 0, 0, 0), gd::Color(100, 255, 255, 255));
            mosaicTiles(*gesture, [&](RECT tile) { drawing.FillRectangle(&mosaic, area(tile)); });
        } else if (gesture->tool == Text) {
            const auto selected = selection(gesture->points.front(), gesture->points.back());
            gd::Pen outline(rgba(highContrast ? theme.text : theme.accent), 1.5f / scale);
            drawing.SetSmoothingMode(gd::SmoothingModeAntiAlias);
            drawing.DrawRectangle(&outline, area(selected));
        } else drawMark(drawing, *gesture);
    }

    void paintResizeContents(HDC dc) {
        if (gesture || needsInkPreview()) paintCanvas(dc, arrangedClient);
        else {
            paintImage(dc);
            if (tool == Crop) paintCrop(dc, viewport);
            paintChrome(dc);
        }
    }

    void paintResizeFrame(HDC dc, const RECT& dirty) {
        RECT client{};
        GetClientRect(window, &client);
        if (!resizeFrame.resize(dc, client.right, client.bottom)) {
            paintBuffered(dc, dirty, [&](HDC buffer) { paintCanvas(buffer, dirty); });
            return;
        }
        paintResizeContents(resizeFrame.dc);
        // Publish the resized canvas and toolbar in one copy.
        BitBlt(dc, dirty.left, dirty.top, dirty.right - dirty.left, dirty.bottom - dirty.top,
               resizeFrame.dc, dirty.left, dirty.top, SRCCOPY);
    }

    bool prepareResizeFrame(SIZE extent) {
        preparedResize = {};
        if (!resizeFrame.resize(nullptr, extent.cx, extent.cy)) return false;
        const bool composed = composeChromeResize(window, resizeFrame.dc, extent, [&](HDC frame, RECT client) {
            arrange(client);
            paintResizeContents(frame);
        });
        if (composed) {
            preparedResize = extent;
            preparedResizeDpi = windowDpi(window);
        }
        return composed;
    }

    bool presentResizeFrame(bool usePrepared) {
        RECT bounds{};
        if (!GetWindowRect(window, &bounds)) return false;
        const SIZE extent{bounds.right - bounds.left, bounds.bottom - bounds.top};
        if ((!usePrepared || preparedResize.cx != extent.cx || preparedResize.cy != extent.cy ||
             preparedResizeDpi != windowDpi(window)) && !prepareResizeFrame(extent)) return false;
        preparedResize = {};
        return presentChromeResize(window, resizeFrame.dc, extent);
    }

    bool presentLayeredResize(const RECT& bounds) {
        const SIZE extent{bounds.right - bounds.left, bounds.bottom - bounds.top};
        if (!prepareResizeFrame(extent)) {
            finishLayeredResize();
            return false;
        }
        submittingResize = true;
        layeredResize = presentLayeredChromeResize(window, resizeFrame.dc, resizeFrame.pixels, resizeFrame.width, bounds);
        submittingResize = false;
        return layeredResize;
    }

    void finishLayeredResize() {
        if (!layeredResize) return;
        submittingResize = true;
        endLayeredChromeResize(window);
        layeredResize = false;
        submittingResize = false;
        RECT bounds{};
        if (GetWindowRect(window, &bounds) && preparedResize.cx == bounds.right - bounds.left &&
            preparedResize.cy == bounds.bottom - bounds.top)
            presentChromeResize(window, resizeFrame.dc, preparedResize);
    }

    Point screenPoint(Point point) const {
        return {imageRect.X + (point.x - crop.left) * scale, imageRect.Y + (point.y - crop.top) * scale};
    }

    void previewPen(Point a, Point b) {
        a = screenPoint(a);
        b = screenPoint(b);
        const float width = gesture->width * scale;
        if (gesture->tool == Eraser) {
            GdiFlush();
            RECT clip = selection({imageRect.X, imageRect.Y}, {imageRect.GetRight(), imageRect.GetBottom()});
            IntersectRect(&clip, &clip, &viewport);
            eraseSegment(livePen.pixels, originalPreview.pixels, livePen.width, clip, a, b, width);
        } else {
            gd::Graphics drawing(livePen.dc);
            drawing.SetClip(imageRect);
            drawing.SetSmoothingMode(gd::SmoothingModeAntiAlias);
            if (a.x == b.x && a.y == b.y) {
                gd::SolidBrush brush(rgba(gesture->color));
                drawing.FillEllipse(&brush, a.x - width / 2, a.y - width / 2, width, width);
            } else {
                gd::Pen pen(rgba(gesture->color), width);
                pen.SetStartCap(gd::LineCapRound);
                pen.SetEndCap(gd::LineCapRound);
                drawing.DrawLine(&pen, a.x, a.y, b.x, b.y);
            }
            drawing.Flush(gd::FlushIntentionSync);
        }
        auto damage = selection(a, b);
        const int pad = static_cast<int>(std::ceil(width / 2)) + 2;
        InflateRect(&damage, pad, pad);
        if (IntersectRect(&damage, &damage, &viewport)) InvalidateRect(window, &damage, FALSE);
        const auto now = GetTickCount64();
        if (now - lastPenPresent >= 8) {
            lastPenPresent = now;
            UpdateWindow(window);
        }
    }

    void beginPenPreview() {
        const HDC dc = GetDC(window);
        if (!dc) return;
        const bool needsOriginal = gesture->tool == Eraser;
        if (needsOriginal && !originalPreviewValid && originalPreview.resize(dc, viewport.right, viewport.bottom)) {
            paintImage(originalPreview.dc, true);
            GdiFlush();
            originalPreviewValid = true;
        }
        if ((!needsOriginal || originalPreviewValid) && ensurePreview(dc) &&
            livePen.resize(dc, viewport.right, viewport.bottom)) {
            penValid = BitBlt(livePen.dc, 0, 0, viewport.right, viewport.bottom, preview.dc, 0, 0, SRCCOPY);
        }
        ReleaseDC(window, dc);
        if (penValid) {
            lastPenPresent = 0;
            previewPen(gesture->points.front(), gesture->points.front());
        }
    }

    void paintButton(const DRAWITEMSTRUCT& item) {
        const bool enabled = !(item.itemState & ODS_DISABLED);
        const int id = static_cast<int>(item.CtlID);
        const bool swatch = id >= ColorPreset && id < ColorPreset + static_cast<int>(colors.size());
        const bool ratio = id >= cropRatioBase && id < cropReset;
        const bool cropAction = ratio || id == cropReset || id == cropApply;
        const bool wheelChoice = id == WheelWidth || id == WheelZoom;
        const bool active = enabled && (id == (sampling ? static_cast<int>(Eyedropper) : tool) ||
                                        (wheelChoice && (id == WheelWidth) == brushWheel()) ||
                                        (swatch && colors[id - ColorPreset].color == ink) ||
                                        (ratio && static_cast<size_t>(id - cropRatioBase) == cropRatio));
        const bool pressed = enabled && (item.itemState & ODS_SELECTED);
        const bool hot = enabled && item.hwndItem == hovered;
        const bool primary = id == Save && enabled && !pressed;
        const bool highlight = highContrast && (active || hot || pressed || primary);
        const auto face = highlight ? theme.selected : primary ? primaryButtonFace(item.hwndItem, theme, highContrast) :
            pressed || (active && hot) ? theme.pressed : active ? theme.selected : hot ? theme.hover : theme.chrome;
        const auto foreground = primary || highlight ? theme.accentText : active ? theme.accent :
            enabled ? theme.text : theme.disabled;
        const RECT box = item.rcItem;
        fillChrome(item.hDC, box, theme.chrome);
        if (cropAction) {
            const bool apply = id == cropApply && enabled && !highContrast;
            const auto background = apply ? primaryButtonFace(item.hwndItem, theme, false) : face;
            const auto textColor = apply ? theme.accentText : foreground;
            roundChrome(item.hDC, box, dip(ui::buttonDiameter), background, apply ? background : theme.border);
            const auto* label = ratio ? cropRatios[id - cropRatioBase].label : id == cropReset ? L"还原" : L"应用裁剪";
            RECT text{box.left + dip(5), box.top + dip(2), box.right - dip(5), box.bottom - dip(2)};
            drawUiTextOnSurface(item.hDC, font, text, translate(label), textColor, background, DT_CENTER);
            if (active) drawSelectionMark(item.hDC, box, 1, textColor);
            if (!apply) drawKeyboardFocus(item.hwndItem, item.hDC, box, textColor);
            return;
        }
        if (id == Save || id == Copy || id == SaveAs)
            roundChrome(item.hDC, box, dip(ui::buttonDiameter), face, primary ? face : theme.border);
        else if (active || hot || pressed) roundChrome(item.hDC, box, dip(ui::buttonDiameter), face, face);
        if (wheelChoice) {
            const auto label = id == WheelWidth ? std::wstring(tr(tool == Text ? L"字号" : L"笔宽")) :
                ready() ? std::to_wstring(static_cast<int>(std::lround(scale * 100))) + L"%" : std::wstring{};
            RECT text = box;
            InflateRect(&text, -dip(4), -dip(3));
            drawUiTextOnSurface(item.hDC, font, text, label, foreground, face, DT_CENTER);
        } else if (swatch) {
            const int centerX = (box.left + box.right) / 2, centerY = (box.top + box.bottom) / 2;
            const int r = dip(9);
            const auto color = colors[id - ColorPreset].color;
            if (active) {
                const int ring = r + dip(3);
                roundChrome(item.hDC, {centerX - ring, centerY - ring, centerX + ring, centerY + ring},
                            ring * 2, theme.accent, theme.accent);
                const int gap = r + dip(1);
                roundChrome(item.hDC, {centerX - gap, centerY - gap, centerX + gap, centerY + gap},
                            gap * 2, face, face);
            }
            roundChrome(item.hDC, {centerX - r, centerY - r, centerX + r, centerY + r}, r * 2, color, theme.border);
        } else {
            const auto entry = std::ranges::find(actionButtons, id, &EditorButton::id);
            const bool labeled = (id == Save || id == Copy || id == SaveAs) && box.right - box.left > dip(33);
            const auto glyph = id >= Rectangle && id <= PanTool ? toolIcons[id - Rectangle] :
                               entry != actionButtons.end() ? entry->glyph : Glyph::Info;
            const RECT icon = labeled ? RECT{box.left + dip(8), box.top, box.left + dip(28), box.bottom} : box;
            drawChromeGlyph(item.hDC, icon, glyph, dpi / 96.0f, foreground, face);
            if (labeled) {
                const RECT text{box.left + dip(32), box.top + dip(2), box.right - dip(7), box.bottom - dip(2)};
                drawUiTextOnSurface(item.hDC, font, text, translate(entry->label), foreground, face, DT_LEFT);
            }
        }
        if (highContrast && active && !swatch) drawSelectionMark(item.hDC, box, dip(1), foreground);
        if (!primary || highContrast) drawKeyboardFocus(item.hwndItem, item.hDC, box, foreground);
    }

    void applyEdit(Mark& mark) {
        interactionSourceSize = {};
        if (mark.tool == Crop) crop = mark.clip;
        else if (isMirror(mark.tool)) {
            // Keep the eraser's clean pixels in the same coordinates as the annotated image.
            mirrorPixels(base, mark);
            if (!rendered.bgra.empty()) mirrorPixels(rendered, mark);
            originalPreviewValid = false;
        } else {
            if (rendered.bgra.empty()) rendered = base;
            applyMark(rendered, base, mark);
        }
    }

    void rebuild(size_t target = 0) {
        ++editRevision;
        if (target == cursor + 1) {
            applyEdit(marks[cursor]);
        } else if (cursor == target + 1 && isMirror(marks[target].tool)) {
            applyEdit(marks[target]);
        } else {
            // Nested crops can have different mirror axes. Unwind them in reverse before replay.
            for (size_t i = cursor; i > 0; --i)
                if (isMirror(marks[i - 1].tool)) mirrorPixels(base, marks[i - 1]);
            crop = {0, 0, static_cast<LONG>(base.width), static_cast<LONG>(base.height)};
            rendered.bgra.clear();
            for (size_t i = 0; i < target; ++i) applyEdit(marks[i]);
            if (rendered.bgra.empty()) rendered = {};
        }
        cursor = target;
        interactionSourceSize = {};
        if (tool == Crop) {
            if (cropRatio && ratioUnits(crop, cropRatios[cropRatio]) == 0) cropRatio = 0;
            cropDraft = fitCrop(crop, cropRatios[cropRatio]);
        }
        positionImage();
    }

    void add(Mark mark, bool paintedLive = false) {
        ++editRevision;
        if (savedAt && *savedAt > cursor) savedAt.reset();
        marks.resize(cursor);
        marks.push_back(std::move(mark));
        auto& last = marks.back();
        applyEdit(last);
        if (last.tool == Crop) {
            zoom = 1;
            pan = {};
            positionImage();
        } else if (paintedLive) preview.swap(livePen);
        else invalidatePreview();
        ++cursor;
        status = nullptr;
        refresh();
    }

    void resetTextCaret() {
        if (!textInput || GetFocus() != textInput) return;
        textCaretVisible = true;
        const auto interval = GetCaretBlinkTime();
        if (interval && interval != INFINITE) SetTimer(window, textCaretTimer, interval, nullptr);
        InvalidateRect(textInput, nullptr, FALSE);
    }

    SIZE pointTextExtent() {
        SIZE extent{dip(28), textFontPixels + dip(10)};
        const auto dc = GetDC(textInput);
        if (!dc) return extent;
        const auto previous = SelectObject(dc, textFont);
        TEXTMETRICW metrics{};
        GetTextMetricsW(dc, &metrics);
        unsigned lines = 0;
        std::wstring_view remaining = textDraft->text;
        for (;;) {
            const auto newline = remaining.find(L'\n');
            auto line = remaining.substr(0, newline);
            if (line.ends_with(L'\r')) line.remove_suffix(1);
            SIZE size{};
            if (!line.empty() && GetTextExtentPoint32W(dc, line.data(), static_cast<int>(line.size()), &size))
                extent.cx = std::max(extent.cx, size.cx + dip(14));
            ++lines;
            if (newline == std::wstring_view::npos) break;
            remaining.remove_prefix(newline + 1);
        }
        extent.cy = static_cast<LONG>(lines) * std::max(metrics.tmHeight, static_cast<LONG>(textFontPixels)) + dip(10);
        SelectObject(dc, previous);
        ReleaseDC(textInput, dc);
        return extent;
    }

    // Keep the image-space layout stable while the editor window moves or resizes.
    void positionTextInput() {
        if (!textInput || !textDraft) return;
        const int fontPixels = std::max(1, static_cast<int>(std::lround(textDraft->width * scale * textSizeRatio)));
        if (fontPixels != textFontPixels) {
            if (const auto next = createUiFont(fontPixels, UiWeight::Regular, ANTIALIASED_QUALITY)) {
                SendMessageW(textInput, WM_SETFONT, reinterpret_cast<WPARAM>(next), FALSE);
                if (textFont) DeleteObject(textFont);
                textFont = next;
                textFontPixels = fontPixels;
            }
        }
        const auto layout = selection(screenPoint(textDraft->points.front()), screenPoint(textDraft->points.back()));
        RECT control = layout;
        if (textDraft->pointText) {
            const auto extent = pointTextExtent();
            control.right = std::min(control.right, control.left + extent.cx);
            control.bottom = std::min(control.bottom, control.top + extent.cy);
        } else InflateRect(&control, dip(2), dip(2));
        const auto previous = textInputBox;
        if (!IntersectRect(&textInputBox, &control, &viewport)) {
            ShowWindow(textInput, SW_HIDE);
        } else {
            SetWindowPos(textInput, nullptr, textInputBox.left, textInputBox.top,
                         textInputBox.right - textInputBox.left, textInputBox.bottom - textInputBox.top,
                         SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW | SWP_SHOWWINDOW);
            auto nativeLayout = layout;
            OffsetRect(&nativeLayout, -textInputBox.left, -textInputBox.top);
            SendMessageW(textInput, EM_SETRECTNP, 0, reinterpret_cast<LPARAM>(&nativeLayout));
            InvalidateRect(textInput, nullptr, FALSE);
        }
        if (!EqualRect(&previous, &textInputBox)) InvalidateRect(window, &previous, FALSE);
    }

    void readTextDraft() {
        if (!textDraft) return;
        wchar_t text[4097]{};
        const auto length = GetWindowTextW(textInput, text, static_cast<int>(std::size(text)));
        textDraft->text.assign(text, static_cast<size_t>(length));
        if (textDraft->pointText) positionTextInput();
        resetTextCaret();
        InvalidateRect(textInput, nullptr, FALSE);
    }

    void paintTextEditor(HDC dc) {
        if (!dc || !textDraft || IsRectEmpty(&textInputBox)) return;
        const auto& box = textInputBox;
        const RECT client{0, 0, box.right - box.left, box.bottom - box.top};
        if (ensurePreview(dc)) BitBlt(dc, 0, 0, client.right, client.bottom, preview.dc, box.left, box.top, SRCCOPY);
        else fillChrome(dc, client, theme.canvas);

        gd::Graphics drawing(dc);
        drawing.SetSmoothingMode(gd::SmoothingModeAntiAlias);
        drawing.TranslateTransform(imageRect.X - crop.left * scale - box.left,
                                   imageRect.Y - crop.top * scale - box.top);
        drawing.ScaleTransform(scale, scale);
        const auto& mark = *textDraft;
        EditorTextLayout layout(mark);
        if (!mark.pointText) {
            gd::Pen edge(gd::Color(225, 0, 0, 0), dip(4) / scale);
            gd::Pen line(rgba(highContrast ? theme.text : RGB(63, 162, 255)), dip(2) / scale);
            drawing.DrawRectangle(&edge, layout.bounds);
            drawing.DrawRectangle(&line, layout.bounds);
        }
        drawing.SetClip(layout.bounds, gd::CombineModeIntersect);
        drawing.SetTextRenderingHint(gd::TextRenderingHintAntiAliasGridFit);
        const bool focused = GetFocus() == textInput;
        DWORD first{}, last{};
        if (focused) SendMessageW(textInput, EM_GETSEL, reinterpret_cast<WPARAM>(&first), reinterpret_cast<LPARAM>(&last));
        if (first < last && last <= mark.text.size()) {
            gd::Region selected;
            if (layout.measure(drawing, mark.text, first, last - first, selected)) {
                gd::SolidBrush tint(rgba(theme.accent, 86));
                drawing.FillRegion(&tint, &selected);
            }
        }
        layout.draw(drawing, mark.text, mark.color);
        if (!focused || !textCaretVisible || first != last) return;
        const size_t index = std::min<size_t>(first, mark.text.size());
        const auto isNewline = [](wchar_t c) { return c == L'\r' || c == L'\n'; };
        gd::RectF caret(layout.bounds.X, layout.bounds.Y, 0, layout.font.GetHeight(&drawing));
        float caretX = caret.X;
        if (index < mark.text.size() && !isNewline(mark.text[index])) {
            gd::Region next;
            if (layout.measure(drawing, mark.text, static_cast<int>(index), 1, next) &&
                next.GetBounds(&caret, &drawing) == gd::Ok) caretX = caret.X;
        } else if (index && !isNewline(mark.text[index - 1])) {
            gd::Region prior;
            if (layout.measure(drawing, mark.text, static_cast<int>(index - 1), 1, prior) &&
                prior.GetBounds(&caret, &drawing) == gd::Ok) caretX = caret.GetRight();
        } else if (index) {
            std::array<wchar_t, 4097> probe{};
            std::copy_n(mark.text.data(), index, probe.data());
            probe[index] = L'|';
            std::copy(mark.text.begin() + index, mark.text.end(), probe.begin() + index + 1);
            gd::Region next;
            if (layout.measure(drawing, {probe.data(), mark.text.size() + 1}, static_cast<int>(index), 1, next) &&
                next.GetBounds(&caret, &drawing) == gd::Ok) caretX = caret.X;
        }
        gd::Pen contrast(gd::Color(225, 0, 0, 0), 3.0f / scale);
        gd::Pen caretInk(gd::Color(255, 255, 255), 1.0f / scale);
        drawing.DrawLine(&contrast, caretX, caret.Y, caretX, caret.GetBottom());
        drawing.DrawLine(&caretInk, caretX, caret.Y, caretX, caret.GetBottom());
    }

    static LRESULT CALLBACK textProc(HWND control, UINT message, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data) {
        auto* self = reinterpret_cast<State*>(data);
        if (message == WM_NCHITTEST && self->sampling) return HTTRANSPARENT;
        try {
            switch (message) {
            case WM_ERASEBKGND: return 1;
            case WM_PAINT: {
                PAINTSTRUCT paint{};
                const auto dc = BeginPaint(control, &paint);
                paintBuffered(dc, paint.rcPaint, [&](HDC buffer) { self->paintTextEditor(buffer); });
                EndPaint(control, &paint);
                return 0;
            }
            case WM_PRINTCLIENT:
                self->paintTextEditor(reinterpret_cast<HDC>(wp));
                return 0;
            case WM_NCDESTROY:
                RemoveWindowSubclass(control, textProc, id);
                break;
            }
            const auto result = DefSubclassProc(control, message, wp, lp);
            if (message == WM_SETTEXT) self->readTextDraft();
            if (message == WM_SETFOCUS) HideCaret(control);
            switch (message) {
            case WM_KEYDOWN: case WM_KEYUP: case WM_CHAR: case WM_IME_COMPOSITION:
            case EM_SETSEL: case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_LBUTTONDBLCLK:
            case WM_SETFOCUS: case WM_KILLFOCUS:
                self->resetTextCaret();
                InvalidateRect(control, nullptr, FALSE);
                break;
            case WM_MOUSEMOVE:
                if (wp & MK_LBUTTON) InvalidateRect(control, nullptr, FALSE);
                break;
            }
            return result;
        } catch (const std::bad_alloc&) {
            return 0;
        }
    }

    void beginText(Mark mark) {
        const DWORD scroll = mark.pointText ? ES_AUTOHSCROLL : ES_AUTOVSCROLL;
        textInput = CreateWindowExW(0, L"Edit", L"", WS_CHILD | WS_TABSTOP | WS_CLIPSIBLINGS |
            ES_MULTILINE | ES_WANTRETURN | scroll, 0, 0, 0, 0, window,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(textField)), instance, nullptr);
        if (!textInput) return;
        if (!SetWindowSubclass(textInput, textProc, 1, reinterpret_cast<DWORD_PTR>(this))) {
            DestroyWindow(std::exchange(textInput, nullptr));
            return;
        }
        textDraft = std::move(mark);
        SendMessageW(textInput, EM_SETLIMITTEXT, 4096, 0);
        SendMessageW(textInput, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, 0);
        positionTextInput();
        SetFocus(textInput);
        status = nullptr;
        InvalidateRect(window, nullptr, FALSE);
    }

    void finishText(bool accept) {
        if (!textDraft) return;
        if (accept) readTextDraft();
        auto draft = std::move(*textDraft);
        textDraft.reset();
        KillTimer(window, textCaretTimer);
        DestroyWindow(std::exchange(textInput, nullptr));
        textInputBox = {};
        if (textFont) { DeleteObject(textFont); textFont = nullptr; }
        textFontPixels = 0;
        if (accept && draft.text.find_first_not_of(L" \t\r\n") != std::wstring::npos) add(std::move(draft));
        else InvalidateRect(window, nullptr, FALSE);
        SetFocus(window);
    }

    POINT cropGrip(int x, int y) const {
        POINT edge{};
        float best = static_cast<float>(dip(10) * dip(10));
        for (int vertical : {-1, 0, 1}) for (int horizontal : {-1, 0, 1}) {
            if (!vertical && !horizontal) continue;
            const auto xx = std::lerp(static_cast<float>(cropDraft.left), static_cast<float>(cropDraft.right),
                                      (horizontal + 1) / 2.0f);
            const auto yy = std::lerp(static_cast<float>(cropDraft.top), static_cast<float>(cropDraft.bottom),
                                      (vertical + 1) / 2.0f);
            const auto grip = screenPoint({xx, yy});
            const float dx = x - grip.x, dy = y - grip.y;
            if (const float distance = dx * dx + dy * dy; distance < best) {
                best = distance;
                edge = {horizontal, vertical};
            }
        }
        return edge;
    }

    void updateCropButtons() {
        const bool pending = pendingCrop();
        EnableWindow(GetDlgItem(window, cropApply), ready() && pending);
        for (const auto& button : actionButtons)
            if (needsAppliedCrop(button.id)) EnableWindow(GetDlgItem(window, button.id), ready() && !pending);
    }

    void beginCrop(int x, int y) {
        const auto grip = cropGrip(x, y);
        if (!grip.x && !grip.y && !imageRect.Contains(static_cast<float>(x), static_cast<float>(y))) return;
        SetFocus(window);
        SetCapture(window);
        if (GetCapture() != window) return;
        const auto point = imagePoint(x, y);
        const POINT pixel{static_cast<LONG>(point.x), static_cast<LONG>(point.y)};
        const bool outside = !PtInRect(&cropDraft, pixel) && !grip.x && !grip.y;
        const bool creating = !cropRatio && !grip.x && !grip.y && (outside || EqualRect(&cropDraft, &crop));
        if (outside && cropRatio) {
            cropDraft = moveCrop(cropDraft, crop, pixel.x - (cropDraft.left + cropDraft.right) / 2,
                                                   pixel.y - (cropDraft.top + cropDraft.bottom) / 2);
            updateCropButtons();
            InvalidateRect(window, &viewport, FALSE);
        }
        cropDrag = CropDrag{cropDraft, point, static_cast<int>(grip.x), static_cast<int>(grip.y), creating};
    }

    void updateCrop(int x, int y) {
        const RECT next = resizeCrop(*cropDrag, crop, cropRatios[cropRatio], imagePoint(x, y));
        if (IsRectEmpty(&next) || EqualRect(&cropDraft, &next)) return;
        cropDraft = next;
        updateCropButtons();
        InvalidateRect(window, &viewport, FALSE);
    }

    void finishCrop(bool apply) {
        if (tool != Crop) return;
        const bool changed = apply && pendingCrop();
        if (std::exchange(cropDrag, std::nullopt) && GetCapture() == window) ReleaseCapture();
        tool = beforeCrop;
        SetDlgItemTextW(window, Width, tr(tool == Text ? L"字号" : L"笔宽"));
        SetDlgItemTextW(window, WheelWidth, tr(tool == Text ? L"滚轮调节字号" : L"滚轮调节笔宽"));
        SetFocus(window);
        layout();
        if (changed) {
            Mark mark{};
            mark.tool = Crop;
            mark.clip = cropDraft;
            add(std::move(mark));
        } else refresh();
        cropDraft = {};
    }

    void begin(int x, int y) {
        if (!ready() || panStart || !PtInRect(&viewport, {x, y})) return;
        if (tool == Crop) { beginCrop(x, y); return; }
        if (!imageRect.Contains(static_cast<float>(x), static_cast<float>(y))) return;
        if (textDraft) finishText(true);
        if (interactivePreview) finishPreviewInteraction();
        float width = static_cast<float>(strokeWidth);
        if (tool == Pen) {
            // Reserve more control near the thinnest strokes without changing the maximum.
            const float range = float(strokeWidth - minimumWidth) / (maximumWidth - minimumWidth);
            width = std::lerp(0.55f, float(maximumWidth), std::pow(range, 1.2f));
        }
        width *= dpi / (96.0f * scale);
        Mark mark{tool, {imagePoint(x, y)}, crop, ink, width};
        SetCapture(window);
        if (GetCapture() == window) {
            gesture = std::move(mark);
            if (tool == Pen || tool == Eraser) beginPenPreview();
            if (!penValid) InvalidateRect(window, &viewport, FALSE);
        }
    }

    void updateGesture(int x, int y) {
        if (!gesture) return;
        const auto point = imagePoint(x, y);
        auto& points = gesture->points;
        if (gesture->tool == Pen || gesture->tool == Mosaic || gesture->tool == Eraser) {
            const auto previous = points.back();
            if (previous.x == point.x && previous.y == point.y) return;
            points.push_back(point);
            if (penValid) { previewPen(previous, point); return; }
        } else if (points.size() == 1) points.push_back(point);
        else points.back() = point;
        InvalidateRect(window, &viewport, FALSE);
    }

    void finish(int x, int y) {
        if (cropDrag) {
            updateCrop(x, y);
            cropDrag.reset();
            ReleaseCapture();
            return;
        }
        if (!gesture) return;
        updateGesture(x, y);
        auto mark = std::move(*gesture);
        gesture.reset();
        const bool paintedLive = std::exchange(penValid, false);
        ReleaseCapture();
        const auto box = selection(mark.points.front(), mark.points.back());
        if (mark.tool == Text) {
            if ((box.right - box.left) * scale < dip(12) || (box.bottom - box.top) * scale < dip(10)) {
                const auto origin = mark.points.front();
                mark.points = {origin, {static_cast<float>(crop.right), static_cast<float>(crop.bottom)}};
                mark.pointText = true;
            }
            beginText(std::move(mark));
            InvalidateRect(window, &viewport, FALSE);
        } else if (mark.tool == Pen || mark.tool == Mosaic || mark.tool == Eraser || (mark.tool == Arrow && mark.points.size() > 1) ||
            (box.right > box.left && box.bottom > box.top)) add(std::move(mark), paintedLive);
        else InvalidateRect(window, &viewport, FALSE);
    }

    // Borrow the current frame for synchronous consumers. A subrectangle needs
    // its own tightly packed rows, owned by the caller until encoding finishes.
    const PixelBuffer& selectionPixels(PixelBuffer& storage) const {
        const auto& buffer = pixels();
        const auto w = static_cast<unsigned>(crop.right - crop.left), h = static_cast<unsigned>(crop.bottom - crop.top);
        if (!crop.left && !crop.top && w == buffer.width && h == buffer.height) return buffer;
        storage = {w, h, std::vector<std::uint8_t>(static_cast<size_t>(w) * h * 4)};
        storage.alpha = buffer.alpha;
        for (unsigned y = 0; y < h; ++y)
            std::memcpy(storage.bgra.data() + static_cast<size_t>(y) * w * 4,
                        buffer.bgra.data() + (static_cast<size_t>(crop.top + y) * buffer.width + crop.left) * 4,
                        static_cast<size_t>(w) * 4);
        return storage;
    }

    void warn(const wchar_t* message) const { MessageBoxW(window, tr(message), tr(L"编辑图片"), MB_ICONWARNING); }

    void save(bool choose) {
        if (!ready()) return;
        const auto savingRevision = editRevision;
        fs::path target = destination;
        std::optional<PictureRevision> expected = revision;
        bool original = !target.empty() && target == source.decode.path;
        const bool pickDestination = choose || target.empty();
        if (pickDestination) {
            const auto stem = !source.sourceName.empty() ? fs::path(source.sourceName).stem().native() :
                source.decode.path.empty() ? std::wstring(tr(L"编辑后的图片")) : source.decode.path.stem().native();
            std::wstring name = stem + L" - IppView";
            std::wstring path(32768, L'\0');
            std::copy_n(name.begin(), std::min(name.size(), path.size() - 1), path.begin());
            const auto directory = source.decode.path.parent_path();
            OPENFILENAMEW dialog{sizeof(dialog)};
            dialog.hwndOwner = window;
            dialog.lpstrTitle = tr(L"另存为…");
            dialog.lpstrFilter = translateLiteral(L"PNG 图片 (*.png)\0*.png\0JPEG 图片 (*.jpg;*.jpeg)\0*.jpg;*.jpeg\0").data();
            dialog.nFilterIndex = 1;
            dialog.lpstrInitialDir = directory.empty() ? nullptr : directory.c_str();
            dialog.lpstrFile = path.data();
            dialog.nMaxFile = static_cast<DWORD>(path.size());
            dialog.Flags = OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
            auto selected = askSavePath(dialog, directory / (name + L".png"), dark, highContrast);
            if (!selected) return;
            target = std::move(*selected);
            const bool addedExtension = target.extension().empty();
            if (addedExtension) target.replace_extension(dialog.nFilterIndex == 2 ? L".jpg" : L".png");
            expected = pictureRevision(target);
            std::error_code error;
            original = !source.decode.path.empty() &&
                (_wcsicmp(target.lexically_normal().c_str(), source.decode.path.lexically_normal().c_str()) == 0 ||
                 fs::equivalent(target, source.decode.path, error));
            if (original) {
                if (!source.allowOverwrite) { warn(L"请为单帧或其他格式选择新的文件名。"); return; }
                if (!source.revision) { warn(L"目标文件已在外部修改。请另存为新文件。"); return; }
                expected = source.revision;
                // Use the same pathname as the viewed file, including when the dialog was given an alias.
                target = source.decode.path;
            }
        }
        const auto format = formatFor(target);
        if (!format) { warn(L"请选择 PNG 或 JPEG 文件名。"); return; }
        const auto width = static_cast<unsigned>(crop.right - crop.left);
        const auto height = static_cast<unsigned>(crop.bottom - crop.top);
        auto options = exportOptions;
        if (pickDestination) {
            ExportDialog settings{width, height, *format == PictureFormat::Jpeg, dark, highContrast, source.previewOnly};
            const auto result = DialogBoxParamW(instance, MAKEINTRESOURCEW(exportDialogId), window, exportDialog,
                                                reinterpret_cast<LPARAM>(&settings));
            if (result != IDOK) {
                if (result == -1) warn(L"无法保存编辑后的图片。");
                return;
            }
            options = settings.options;
        }
        if (expected && pictureRevision(target) != expected) {
            warn(L"目标文件已在外部修改。请另存为新文件。");
            return;
        }
        const auto [outWidth, outHeight] = exportSize(width, height, options);
        const bool resize = outWidth != width || outHeight != height;
        if (pickDestination && !resize) options.pixels = 0;
        if (!validExportSize(outWidth, outHeight, *format == PictureFormat::Jpeg) ||
            (source.previewOnly && (outWidth > width || outHeight > height))) {
            warn(L"输出尺寸无效或过大。");
            return;
        }
        if (!ready() || editRevision != savingRevision) return;
        PixelBuffer storage;
        const auto& selection = selectionPixels(storage);
        if (resize) storage = resizePicture(selection, outWidth, outHeight);
        const auto& output = resize ? storage : selection;
        if (output.bgra.empty()) { warn(L"无法保存编辑后的图片。"); return; }
        auto warning = target.filename().native() + L"\n";
        if (source.previewOnly) warning += std::wstring(tr(L"仅预览")) + L" · ";
        warning += pictureOutputSummary(outWidth, outHeight, *format, &output) + L"\n\n";
        warning += tr(!expected ? L"继续保存？" : original ?
            L"保存会替换原图。编辑后的文件将使用 SDR 色彩，原有元数据可能丢失。继续保存？" :
            L"目标文件已存在。替换它？");
        if (MessageBoxW(window, warning.c_str(), tr(L"编辑图片"),
                        MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) return;
        // The confirmation dialog pumps messages. Never save a different edit
        // (including undo followed by a new mark at the same history position).
        if (!ready() || editRevision != savingRevision) return;
        if (!savePicture(target, output, *format, expected, expected.has_value(), options.jpegQuality)) {
            warn(L"无法保存编辑后的图片。");
            return;
        }
        destination = target;
        revision = pictureRevision(target);
        exportOptions = options;
        if (original) source.revision = revision;
        savedAt = cursor;
        success(L"已保存图片。");
        refresh();
        if (saved) saved(target);
    }

    void setInk(COLORREF color) {
        ink = color;
        if (!textDraft) return;
        textDraft->color = color;
        SetFocus(textInput);
        InvalidateRect(textInput, nullptr, FALSE);
    }

    void setSampling(bool active) {
        sampling = active;
        status = nullptr;
        hoverColor.reset();
        if (textDraft) SetFocus(textInput);
        refresh();
    }

    void pickColor(POINT point) {
        const auto color = sampleAt(point);
        if (!color || *color == CLR_INVALID) { previewColor(color); return; }
        setInk(*color);
        if (tool == Eraser || tool == PanTool || tool == Mosaic) tool = Pen;
        setSampling(false);
    }

    void command(int id) {
        if (!ready() || cropDrag) return;
        if (id == Eyedropper) {
            if (tool != Crop && !gesture && !panStart) setSampling(!sampling);
            return;
        }
        if (sampling && id != WheelWidth && id != WheelZoom && id != FitView) setSampling(false);
        if (id == WheelWidth || id == WheelZoom) {
            wheelWidth = id == WheelWidth;
            widthRemainder = 0;
            for (int choice : {WheelWidth, WheelZoom}) InvalidateRect(GetDlgItem(window, choice), nullptr, FALSE);
            if (textDraft) SetFocus(textInput);
            return;
        }
        if (id >= Rectangle && id <= PanTool) {
            finishText(true);
            if (id == tool) return;
            if (tool == Crop) finishCrop(false);
            if (id == Crop) {
                beforeCrop = tool;
                cropRatio = 0;
                cropDraft = crop;
                zoom = 1;
                pan = {};
            }
            tool = static_cast<Tool>(id);
            SetDlgItemTextW(window, Width, tr(tool == Text ? L"字号" : L"笔宽"));
            SetDlgItemTextW(window, WheelWidth, tr(tool == Text ? L"滚轮调节字号" : L"滚轮调节笔宽"));
            status = nullptr;
            if (tool == Crop) layout();
            refresh();
            return;
        }
        if (id >= cropRatioBase && id <= cropApply) {
            if (tool != Crop) return;
            if (id == cropApply) { finishCrop(true); return; }
            if (id == cropReset) {
                cropRatio = 0;
                cropDraft = crop;
            } else {
                const auto next = static_cast<size_t>(id - cropRatioBase);
                if (next == cropRatio || (next && ratioUnits(crop, cropRatios[next]) == 0)) return;
                cropRatio = next;
                if (next) cropDraft = fitCrop(crop, cropRatios[next]);
            }
            refresh();
            return;
        }
        if (needsAppliedCrop(id) && pendingCrop()) return;
        if (id >= ColorPreset && id < ColorPreset + static_cast<int>(colors.size())) {
            setInk(colors[id - ColorPreset].color);
            refresh();
            return;
        }
        if (id != Ink) finishText(true);
        switch (id) {
        case MirrorX: case MirrorY:
            add(Mark{static_cast<Tool>(id), {}, crop});
            return;
        case Undo:
            if (cursor) rebuild(cursor - 1);
            break;
        case Redo:
            if (cursor < marks.size()) rebuild(cursor + 1);
            break;
        case FitView:
            zoom = 1;
            pan = {};
            positionImage();
            break;
        case Ink:
            if (const auto color = pickEditorColor(window, ink, dark, highContrast)) setInk(*color);
            break;
        case Copy: {
            PixelBuffer storage;
            if (copyPicture(window, selectionPixels(storage))) success(L"已复制图片到剪贴板。");
            else warn(L"无法写入剪贴板。");
            refresh();
            return;
        }
        case SaveAs: save(true); return;
        case Save: save(false); return;
        default: return;
        }
        status = nullptr;
        refresh();
    }

    bool askClose() const {
        return !window || (!changed() && !textDraft) ||
            confirmDiscardEdits(window, dark, highContrast);
    }

    void loaded() {
        auto result = worker->take();
        if (!result) return;
        loading = false;
        if (result->second.width == source.width && result->second.height == source.height &&
            !result->second.bgra.empty()) {
            if (source.orientation.turns || source.orientation.flipX || source.orientation.flipY)
                base = orientPixels(result->second, source.orientation);
            else base = std::move(result->second);
            base.linear.reset();
        } else if (!source.pixels.bgra.empty()) {
            usePreview();
            SetWindowTextW(window, title().c_str());
        }
        source.pixels = {};
        rebuild();
        refresh();
    }

    void usePreview() {
        base = std::move(source.pixels);
        base.linear.reset();
        source.previewOnly = true;
        source.allowOverwrite = false;
        destination.clear();
        revision.reset();
    }

    static LRESULT CALLBACK proc(HWND hwnd, UINT message, WPARAM wp, LPARAM lp) {
        if (message == WM_NCCREATE) {
            auto* self = static_cast<State*>(reinterpret_cast<const CREATESTRUCTW*>(lp)->lpCreateParams);
            self->window = hwnd;
            self->dpi = windowDpi(hwnd);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        auto* self = reinterpret_cast<State*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (!self) return DefWindowProcW(hwnd, message, wp, lp);
        try {
            switch (message) {
            case WM_CREATE: return self->createControls() ? 0 : -1;
            case WM_ENTERSIZEMOVE:
                self->sizing = true;
                self->resizeFocus = GetFocus();
                self->hovered = nullptr;
                self->layout();
                UpdateWindow(hwnd);
                return 0;
            case WM_EXITSIZEMOVE: {
                if (!self->sizing) return 0;
                self->finishLayeredResize();
                self->sizing = false;
                self->preparedResize = {};
                self->resizeFrame.clear();
                self->finishPreviewInteraction();
                self->layout();
                RedrawWindow(hwnd, nullptr, nullptr, RDW_UPDATENOW | RDW_NOERASE | RDW_FRAME | RDW_ALLCHILDREN);
                const HWND focus = std::exchange(self->resizeFocus, nullptr);
                if (IsWindowVisible(focus) && IsWindowEnabled(focus) && GetActiveWindow() == hwnd &&
                    (!GetFocus() || GetFocus() == hwnd)) SetFocus(focus);
                return 0;
            }
            case WM_SIZING: case WM_MOVING:
                if (self->sizing && composingChromeResize(hwnd) &&
                    (!self->textInput || !IsWindowVisible(self->textInput)) &&
                    self->presentLayeredResize(*reinterpret_cast<const RECT*>(lp))) {
                    self->applyLayout();
                    return TRUE;
                }
                break;
            case WM_WINDOWPOSCHANGING: {
                const auto result = DefWindowProcW(hwnd, message, wp, lp);
                const auto& position = *reinterpret_cast<const WINDOWPOS*>(lp);
                if (self->sizing && !self->submittingResize && !self->layeredResize &&
                    composingChromeResize(hwnd) && !(position.flags & SWP_NOSIZE))
                    self->prepareResizeFrame({position.cx, position.cy});
                return result;
            }
            case WM_SIZE:
                if (self->submittingResize || self->layeredResize) return 0;
                if (wp != SIZE_MINIMIZED) {
                    if (self->sizing && composingChromeResize(hwnd) && self->presentResizeFrame(true)) {
                        self->applyLayout();
                        ValidateRect(hwnd, nullptr);
                        return 0;
                    }
                    if (self->sizing) self->fillExposedResizeArea();
                    self->layout();
                    if (self->sizing)
                        RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW | RDW_FRAME |
                                     RDW_NOERASE | RDW_NOCHILDREN);
                }
                return 0;
            case WM_GETMINMAXINFO: {
                auto& mm = *reinterpret_cast<MINMAXINFO*>(lp);
                mm.ptMinTrackSize = {self->dip(600), self->dip(420)};
                return 0;
            }
            case WM_DPICHANGED: {
                self->dpi = HIWORD(wp);
                self->changeFont();
                const auto& box = *reinterpret_cast<const RECT*>(lp);
                SetWindowPos(hwnd, nullptr, box.left, box.top, box.right - box.left, box.bottom - box.top,
                             SWP_NOZORDER | SWP_NOACTIVATE);
                self->layout();
                return 0;
            }
            case WM_ERASEBKGND: return 1;
            case WM_PAINT: {
                PAINTSTRUCT paint{};
                const auto dc = BeginPaint(hwnd, &paint);
                if (self->submittingResize || self->layeredResize) {
                    EndPaint(hwnd, &paint);
                    return 0;
                }
                if (self->sizing && composingChromeResize(hwnd)) {
                    EndPaint(hwnd, &paint);
                    if (!self->presentResizeFrame(false)) {
                        if (const auto client = GetDC(hwnd)) {
                            self->paintResizeContents(client);
                            ReleaseDC(hwnd, client);
                        }
                    }
                    return 0;
                }
                if (IsRectEmpty(&paint.rcPaint)) {
                    EndPaint(hwnd, &paint);
                    return 0;
                }
                if (self->sizing) self->paintResizeFrame(dc, paint.rcPaint);
                else if (self->interactivePreview && !self->gesture && self->tool != Crop) {
                    RECT damage{};
                    if (IntersectRect(&damage, &paint.rcPaint, &self->viewport)) self->paintCanvas(dc, damage);
                    damage = paint.rcPaint;
                    damage.top = std::max(damage.top, self->viewport.bottom);
                    if (!IsRectEmpty(&damage))
                        paintBuffered(dc, damage, [&](HDC buffer) { self->paintChrome(buffer); });
                } else
                    paintBuffered(dc, paint.rcPaint, [&](HDC buffer) { self->paintCanvas(buffer, paint.rcPaint); });
                EndPaint(hwnd, &paint);
                return 0;
            }
            case WM_DRAWITEM: {
                const auto& item = *reinterpret_cast<const DRAWITEMSTRUCT*>(lp);
                if (!IsRectEmpty(&item.rcItem)) paintBuffered(item.hDC, item.rcItem, [&](HDC dc) {
                    auto buffered = item;
                    buffered.hDC = dc;
                    self->paintButton(buffered);
                });
                return TRUE;
            }
            case WM_NOTIFY: {
                const auto* header = reinterpret_cast<const NMHDR*>(lp);
                if (header->hwndFrom == self->hints && header->code == TTN_GETDISPINFOW) {
                    auto& tip = *reinterpret_cast<NMTTDISPINFOW*>(lp);
                    GetWindowTextW(reinterpret_cast<HWND>(header->idFrom), tip.szText, static_cast<int>(std::size(tip.szText)));
                    tip.lpszText = tip.szText;
                    return 0;
                }
                break;
            }
            case WM_COMMAND:
                if (LOWORD(wp) == textField && HIWORD(wp) == EN_CHANGE) self->readTextDraft();
                else if (HIWORD(wp) == BN_CLICKED) self->command(LOWORD(wp));
                return 0;
            case WM_CTLCOLOREDIT:
                if (self->textDraft && reinterpret_cast<HWND>(lp) == self->textInput) {
                    SetTextColor(reinterpret_cast<HDC>(wp), self->textDraft->color);
                    SetBkMode(reinterpret_cast<HDC>(wp), TRANSPARENT);
                    return reinterpret_cast<LRESULT>(GetStockObject(NULL_BRUSH));
                }
                break;
            case WM_MOUSELEAVE:
                if (self->sampling) self->previewColor({});
                break;
            case WM_RBUTTONDOWN:
                if (self->sampling) { self->setSampling(false); return 0; }
                break;
            case WM_LBUTTONDOWN:
                if (self->sampling) {
                    if (!self->panStart) self->pickColor({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
                    return 0;
                }
                if (self->tool != PanTool) {
                    self->begin(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
                    return 0;
                }
                [[fallthrough]];
            case WM_MBUTTONDOWN:
                if (self->ready() && !self->panStart && !self->gesture && !self->textDraft && !self->cropDrag &&
                    PtInRect(&self->viewport, {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)})) {
                    SetCapture(hwnd);
                    if (GetCapture() == hwnd) {
                        self->leftPan = message == WM_LBUTTONDOWN;
                        self->panStart = Point{static_cast<float>(GET_X_LPARAM(lp)), static_cast<float>(GET_Y_LPARAM(lp))};
                        SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
                    }
                }
                return 0;
            case WM_MOUSEMOVE: self->move({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}); return 0;
            case WM_LBUTTONUP: case WM_MBUTTONUP:
                if (self->panStart) {
                    if (self->leftPan == (message == WM_LBUTTONUP)) {
                        self->move({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
                        self->panStart.reset();
                        ReleaseCapture();
                        if (self->sampling) self->move({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
                    }
                } else if (message == WM_LBUTTONUP) self->finish(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
                return 0;
            case WM_SETCURSOR: {
                if (LOWORD(lp) != HTCLIENT || !self->ready()) break;
                POINT pointer{};
                if (!GetCursorPos(&pointer) || !ScreenToClient(hwnd, &pointer) || !PtInRect(&self->viewport, pointer)) break;
                if (self->sampling) {
                    SetCursor(LoadCursorW(nullptr, IDC_CROSS));
                    return TRUE;
                }
                if (self->tool == PanTool) {
                    SetCursor(LoadCursorW(nullptr, IDC_HAND));
                    return TRUE;
                }
                if (self->tool != Crop && self->tool != Text) break;
                if (self->tool == Text) {
                    if (!self->imageRect.Contains(static_cast<float>(pointer.x), static_cast<float>(pointer.y))) break;
                    SetCursor(LoadCursorW(nullptr, IDC_IBEAM));
                    return TRUE;
                }
                const POINT edge = self->cropDrag
                    ? POINT{self->cropDrag->horizontal, self->cropDrag->vertical} : self->cropGrip(pointer.x, pointer.y);
                if (!edge.x && !edge.y && !self->imageRect.Contains(static_cast<float>(pointer.x), static_cast<float>(pointer.y)))
                    break;
                const auto cursor = edge.x && edge.y ? (edge.x == edge.y ? IDC_SIZENWSE : IDC_SIZENESW) :
                    edge.x ? IDC_SIZEWE : edge.y ? IDC_SIZENS :
                    !self->cropRatio && EqualRect(&self->cropDraft, &self->crop) ? IDC_CROSS : IDC_SIZEALL;
                SetCursor(LoadCursorW(nullptr, cursor));
                return TRUE;
            }
            case WM_MOUSEWHEEL: {
                POINT point{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                ScreenToClient(hwnd, &point);
                self->scrollAt(point, GET_WHEEL_DELTA_WPARAM(wp));
                return 0;
            }
            case WM_CAPTURECHANGED:
                self->panStart.reset();
                self->cropDrag.reset();
                if (self->gesture) {
                    self->gesture.reset();
                    self->penValid = false;
                    InvalidateRect(hwnd, &self->viewport, FALSE);
                }
                return 0;
            case WM_TIMER:
                if (wp == textCaretTimer && self->textInput) {
                    self->textCaretVisible = !self->textCaretVisible;
                    InvalidateRect(self->textInput, nullptr, FALSE);
                    return 0;
                }
                if (wp == qualityTimer) {
                    if (self->interactivePreview) self->finishPreviewInteraction();
                    return 0;
                }
                if (wp != feedbackTimer) break;
                KillTimer(hwnd, feedbackTimer);
                self->status = nullptr;
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            case pixelsReady: self->loaded(); return 0;
            case WM_CLOSE:
                if (self->askClose()) {
                    const HWND owner = GetWindow(hwnd, GW_OWNER);
                    const bool returnFocus = GetForegroundWindow() == hwnd;
                    DestroyWindow(hwnd);
                    if (returnFocus && IsWindowVisible(owner) && IsWindowEnabled(owner)) {
                        if (IsIconic(owner)) ShowWindow(owner, SW_RESTORE);
                        SetActiveWindow(owner);
                        SetForegroundWindow(owner);
                    }
                }
                return 0;
            case WM_NCDESTROY:
                if (self->worker) self->worker->cancel();
                self->base = {};
                self->rendered = {};
                self->preview.clear();
                self->livePen.clear();
                self->originalPreview.clear();
                self->marks.clear();
                self->window = nullptr;
                break;
            }
        } catch (const std::bad_alloc&) {
            self->warn(L"可用内存不足，无法完成编辑操作。");
            return message == WM_CREATE ? -1 : 0;
        }
        return DefWindowProcW(hwnd, message, wp, lp);
    }
};

ImageEditor::ImageEditor() = default;
ImageEditor::~ImageEditor() = default;

bool ImageEditor::activate() const {
    if (!state_ || !state_->window) return false;
    if (IsIconic(state_->window)) ShowWindow(state_->window, SW_RESTORE);
    SetForegroundWindow(state_->window);
    return true;
}

bool ImageEditor::open(HWND owner, EditorInput input, std::function<void(const fs::path&)> saved) {
    if (activate()) return true;
    state_ = std::make_unique<State>();
    auto& self = *state_;
    self.instance = GetModuleHandleW(nullptr);
    self.dark = input.dark;
    self.highContrast = input.highContrast;
    self.theme = chromePalette(input.dark, input.highContrast);
    self.saved = std::move(saved);
    self.source = std::move(input);
    const auto size = self.source.orientation.orientedSize({static_cast<float>(self.source.width),
                                                             static_cast<float>(self.source.height)});
    const bool exact = self.source.pixels.width == static_cast<unsigned>(size.x) &&
                       self.source.pixels.height == static_cast<unsigned>(size.y);
    if (self.source.previewOnly || (!exact && !self.source.allowDecode)) self.usePreview();
    else if (exact) self.base = std::move(self.source.pixels);
    self.base.linear.reset();
    self.loading = self.base.bgra.empty() && self.source.allowDecode && !self.source.previewOnly;
    if (self.source.allowOverwrite && self.source.revision && formatFor(self.source.decode.path)) {
        self.destination = self.source.decode.path;
        self.revision = self.source.revision;
    }
    gd::GdiplusStartupInput graphics;
    if (gd::GdiplusStartup(&self.gdiplus, &graphics, nullptr) != gd::Ok) return false;
    WNDCLASSW klass{};
    klass.lpfnWndProc = State::proc;
    klass.hInstance = self.instance;
    klass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    klass.hIcon = LoadIconW(self.instance, MAKEINTRESOURCEW(101));
    klass.lpszClassName = editorClass;
    if (!RegisterClassW(&klass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    const UINT dpi = windowDpi(owner);
    MONITORINFO monitor{sizeof(monitor)};
    GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &monitor);
    const auto& work = monitor.rcWork;
    const int width = std::min<LONG>(MulDiv(1010, dpi, 96), work.right - work.left);
    const int height = std::min<LONG>(MulDiv(735, dpi, 96), work.bottom - work.top);
    const auto name = self.title();
    const HWND window = CreateWindowExW(WS_EX_CONTROLPARENT, editorClass, name.c_str(),
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, (work.left + work.right - width) / 2,
        (work.top + work.bottom - height) / 2, width, height, owner, nullptr, self.instance, &self);
    if (!window) return false;
    centerChromeWindow(window, owner, width, height);
    self.applyChrome();
    self.rebuild();
    self.refresh();
    if (self.loading) {
        self.worker = std::make_unique<LatestWorker<DecodeRequest, PixelBuffer>>(window, pixelsReady,
            [](const DecodeRequest& request, const auto& latest) { return readFullPicturePixels(request, latest); });
        self.worker->submit(self.source.decode);
    }
    showPreparedToolWindow(window, self.highContrast);
    return true;
}

bool ImageEditor::handle(MSG& message) {
    if (!state_ || !state_->window ||
        (message.hwnd != state_->window && !IsChild(state_->window, message.hwnd))) return false;
    if (message.message == WM_KEYDOWN) {
        const auto key = message.wParam;
        if (key == VK_ESCAPE && state_->sampling) { state_->setSampling(false); return true; }
        if (message.hwnd == state_->textInput) {
            if (key == VK_ESCAPE || (key == VK_RETURN && GetKeyState(VK_CONTROL) < 0)) {
                state_->finishText(key != VK_ESCAPE);
                return true;
            }
            return false;
        }
        if (state_->tool == Crop && (key == VK_ESCAPE || key == VK_RETURN)) {
            if (key == VK_ESCAPE || !state_->cropDrag) state_->finishCrop(key == VK_RETURN);
            return true;
        }
        if (key == VK_ESCAPE) { SendMessageW(state_->window, WM_CLOSE, 0, 0); return true; }
        if (GetKeyState(VK_CONTROL) < 0) {
            int id = 0;
            if (key == 'Z') id = GetKeyState(VK_SHIFT) < 0 ? Redo : Undo;
            if (key == 'Y') id = Redo;
            if (key == 'C') id = Copy;
            if (key == 'S') id = GetKeyState(VK_SHIFT) < 0 ? SaveAs : Save;
            if (id) { SendMessageW(state_->window, WM_COMMAND, id, 0); return true; }
        }
    }
    return IsDialogMessageW(state_->window, &message) != FALSE;
}

void ImageEditor::update(bool dark, bool highContrast) {
    if (!state_ || !state_->window) return;
    const HWND window = state_->window;
    state_->dark = dark;
    state_->highContrast = highContrast;
    state_->theme = chromePalette(dark, highContrast);
    state_->invalidatePreview();
    state_->originalPreviewValid = false;
    state_->applyChrome();
    SetWindowTextW(window, state_->title().c_str());
    for (size_t i = 0; i < tools.size(); ++i)
        SetDlgItemTextW(window, Rectangle + static_cast<int>(i), tr(tools[i]));
    for (const auto& button : actionButtons) SetDlgItemTextW(window, button.id, tr(button.label));
    for (size_t i = 0; i < colors.size(); ++i)
        SetDlgItemTextW(window, ColorPreset + static_cast<int>(i), tr(colors[i].label));
    for (size_t i = 0; i < cropRatios.size(); ++i)
        SetDlgItemTextW(window, cropRatioBase + static_cast<int>(i), tr(cropRatios[i].label));
    SetDlgItemTextW(window, cropReset, tr(L"还原"));
    SetDlgItemTextW(window, cropApply, tr(L"应用裁剪"));
    SetDlgItemTextW(window, Width, tr(state_->tool == Text ? L"字号" : L"笔宽"));
    SetDlgItemTextW(window, WheelWidth, tr(state_->tool == Text ? L"滚轮调节字号" : L"滚轮调节笔宽"));
    SetDlgItemTextW(window, WheelZoom, tr(L"滚轮缩放图片"));
    state_->refresh();
}

bool ImageEditor::confirmClose() { return !state_ || state_->askClose(); }

} // namespace ippview
