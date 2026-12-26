#include "photoshop_layers.h"
#include "compatible_pixels.h"
#include "windows_compat.h"
#include "worker.h"

#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <uxtheme.h>
#include <wrl/client.h>
#include <cstring>

namespace ippview {
namespace {
namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;

constexpr wchar_t windowClass[] = L"IppView.PhotoshopLayers";
constexpr UINT finished = WM_APP + 1;
enum Control { Tree = 101, Open, Solo, Reset, Export };

bool english{};
const wchar_t* text(const wchar_t* zh, const wchar_t* en) { return english ? en : zh; }

struct Request {
    std::shared_ptr<const PhotoshopLayers> doc;
    std::vector<std::uint8_t> visible;
    std::optional<size_t> solo;
    fs::path file;
    std::uint64_t generation{};
};

struct Result {
    std::shared_ptr<const PhotoshopLayers> doc;
    PixelBuffer preview;
    bool saved{};
};

bool encodePng(IStream* stream, PixelBuffer& pixels, const auto& cancelled) {
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    auto format = GUID_WICPixelFormat32bppBGRA;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) ||
        FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) ||
        FAILED(encoder->Initialize(stream, WICBitmapEncoderNoCache)) ||
        FAILED(encoder->CreateNewFrame(&frame, nullptr)) || FAILED(frame->Initialize(nullptr)) ||
        FAILED(frame->SetSize(pixels.width, pixels.height)) || FAILED(frame->SetPixelFormat(&format)) ||
        !IsEqualGUID(format, GUID_WICPixelFormat32bppBGRA)) return false;
    const unsigned stride = pixels.width * 4;
    for (unsigned y = 0; y < pixels.height;) {
        const unsigned rows = std::min(64u, pixels.height - y);
        if (cancelled() || FAILED(frame->WritePixels(rows, stride, rows * stride,
            pixels.bgra.data() + static_cast<size_t>(y) * stride))) return false;
        y += rows;
    }
    return SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit()) && SUCCEEDED(stream->Commit(STGC_DEFAULT));
}

bool saveNewPng(const fs::path& destination, PixelBuffer& pixels, const auto& cancelled) {
    GUID id{};
    wchar_t name[40]{};
    if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, name, static_cast<int>(std::size(name)))) return false;
    const auto temp = destination.parent_path() / (std::wstring(L".ippview-") + name + L".tmp");
    ComPtr<IStream> stream;
    if (FAILED(SHCreateStreamOnFileEx(temp.c_str(), STGM_WRITE | STGM_SHARE_EXCLUSIVE | STGM_FAILIFTHERE,
                                     FILE_ATTRIBUTE_NORMAL, TRUE, nullptr, &stream))) return false;
    const bool ok = encodePng(stream.Get(), pixels, cancelled);
    stream.Reset();
    // Publish only a complete file. Never replace an existing path, even if
    // another process created it while the full-resolution image was rendering.
    if (ok && !cancelled() && MoveFileExW(temp.c_str(), destination.c_str(), MOVEFILE_WRITE_THROUGH)) return true;
    DeleteFileW(temp.c_str());
    return false;
}

Result execute(const Request& request, const std::atomic<std::uint64_t>& latest) {
    if (!request.doc) return {PhotoshopLayers::open(request.file, latest, request.generation)};
    const auto cancelled = [&] { return latest.load(std::memory_order_relaxed) != request.generation; };
    const bool save = !request.file.empty();
    auto pixels = request.doc->render(request.visible, request.solo, save ? 0 : 1920, save ? 0 : 1200,
                                      latest, request.generation);
    if (cancelled() || !pixels.width || !pixels.height || pixels.alpha != PixelAlpha::Straight ||
        pixels.bgra.size() != std::uint64_t{pixels.width} * pixels.height * 4) return {};
    if (save) {
        if (pixels.width != request.doc->width || pixels.height != request.doc->height) return {};
        return {.saved = saveNewPng(request.file, pixels, cancelled)};
    }
    // Only GDI needs premultiplication. Keep the PNG path at straight alpha.
    for (size_t i = 0; i < pixels.bgra.size(); i += 4) {
        if ((i & 65535) == 0 && cancelled()) return {};
        auto* p = pixels.bgra.data() + i;
        for (unsigned c = 0; c < 3; ++c) p[c] = static_cast<BYTE>((p[c] * p[3] + 127) / 255);
    }
    pixels.alpha = PixelAlpha::Premultiplied;
    return {.preview = std::move(pixels)};
}

void fill(HDC dc, RECT box, COLORREF color) {
    SetDCBrushColor(dc, color);
    FillRect(dc, &box, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

void label(HDC dc, HFONT font, RECT box, const std::wstring& value, COLORREF color, UINT align = DT_LEFT) {
    const auto old = SelectObject(dc, font);
    SetTextColor(dc, color);
    DrawTextW(dc, value.c_str(), -1, &box, align | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
    SelectObject(dc, old);
}

class Window {
    using Worker = LatestWorker<Request, Result>;
    HWND hwnd{}, tree{};
    HFONT body{}, heading{};
    int dpi{96};
    std::unique_ptr<Worker> worker;
    fs::path file;
    std::shared_ptr<const PhotoshopLayers> doc;
    std::vector<std::uint8_t> visible;
    std::vector<HTREEITEM> items;
    std::optional<size_t> selected;
    bool solo{}, populating{}, busy{}, exporting{}, incomplete{};
    HBITMAP preview{};
    int bitmapWidth{}, bitmapHeight{};
    std::wstring status;

    int dip(int px) const { return MulDiv(px, dpi, 96); }
    HWND control(int id) const { return GetDlgItem(hwnd, id); }
    bool exportable() const { return doc && std::uint64_t{doc->width} * doc->height <= compatiblePixelLimit; }

    bool create() {
        const auto add = [&](Control id, const wchar_t* type, const wchar_t* title, DWORD style) {
            return CreateWindowExW(0, type, title, WS_CHILD | WS_VISIBLE | WS_TABSTOP | style,
                                   0, 0, 1, 1, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                   GetModuleHandleW(nullptr), nullptr);
        };
        tree = add(Tree, WC_TREEVIEWW, text(L"图层", L"Layers"), TVS_HASBUTTONS | TVS_LINESATROOT |
                   TVS_SHOWSELALWAYS | TVS_FULLROWSELECT | TVS_DISABLEDRAGDROP);
        if (!tree || !add(Open, WC_BUTTONW, text(L"打开…", L"Open…"), BS_PUSHBUTTON) ||
            !add(Solo, WC_BUTTONW, text(L"单独预览所选图层", L"Isolate selected layer"), BS_CHECKBOX) ||
            !add(Reset, WC_BUTTONW, text(L"还原", L"Reset"), BS_PUSHBUTTON) ||
            !add(Export, WC_BUTTONW, text(L"导出 PNG…", L"Export PNG…"), BS_DEFPUSHBUTTON)) return false;
        SetWindowTheme(tree, L"Explorer", nullptr);
        SetWindowLongPtrW(tree, GWL_STYLE, GetWindowLongPtrW(tree, GWL_STYLE) | TVS_CHECKBOXES);
        TreeView_SetExtendedStyle(tree, TVS_EX_DOUBLEBUFFER, TVS_EX_DOUBLEBUFFER);
        dpi = windowDpi(hwnd);
        fonts();
        worker = std::make_unique<Worker>(hwnd, finished, execute);
        DragAcceptFiles(hwnd, TRUE);
        update();
        return true;
    }

    void fonts() {
        const auto font = [&](int height, int weight) {
            return CreateFontW(-dip(height), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                               OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH,
                               text(L"Microsoft YaHei UI", L"Segoe UI"));
        };
        auto old = std::exchange(body, font(14, FW_NORMAL));
        for (auto id : {Tree, Open, Solo, Reset, Export})
            SendMessageW(control(id), WM_SETFONT, reinterpret_cast<WPARAM>(body), TRUE);
        if (old) DeleteObject(old);
        if (heading) DeleteObject(heading);
        heading = font(16, FW_SEMIBOLD);
        TreeView_SetItemHeight(tree, dip(32));
        TreeView_SetIndent(tree, dip(17));
    }

    int divider(int width) const { return width - std::clamp(width / 3, dip(300), dip(390)); }

    void layout() const {
        RECT rc{};
        GetClientRect(hwnd, &rc);
        const int w = rc.right, h = rc.bottom, side = divider(w);
        const int margin = dip(16), button = dip(32);
        const auto place = [&](int id, int x, int y, int width, int height) {
            SetWindowPos(control(id), nullptr, x, y, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
        };
        place(Open, margin, margin, dip(94), button);
        place(Export, w - margin - dip(132), margin, dip(132), button);
        place(Tree, side + dip(8), dip(112), w - side - margin, std::max(0, h - dip(180)));
        place(Solo, side + margin, h - dip(50), w - side - dip(120), button);
        place(Reset, w - margin - dip(76), h - dip(50), dip(76), button);
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    void update() const {
        const bool enabled = doc && doc->canRender && !exporting;
        EnableWindow(control(Open), !exporting);
        EnableWindow(tree, !exporting);
        EnableWindow(control(Reset), enabled);
        EnableWindow(control(Solo), enabled && selected.has_value());
        CheckDlgButton(hwnd, Solo, solo ? BST_CHECKED : BST_UNCHECKED);
        EnableWindow(control(Export), enabled && !busy && preview && exportable());
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    void clearPreview() {
        if (preview) DeleteObject(std::exchange(preview, nullptr));
    }

    void setPreview(const PixelBuffer& pixels) {
        clearPreview();
        if (pixels.bgra.empty()) return;
        bitmapWidth = static_cast<int>(pixels.width);
        bitmapHeight = static_cast<int>(pixels.height);
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = bitmapWidth;
        info.bmiHeader.biHeight = -bitmapHeight;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        void* data{};
        preview = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &data, nullptr, 0);
        if (preview) std::memcpy(data, pixels.bgra.data(), pixels.bgra.size());
    }

    void render(fs::path destination = {}) {
        if (!doc || !doc->canRender || exporting) return;
        busy = true;
        exporting = !destination.empty();
        status = exporting ? text(L"正在导出原始尺寸 PNG…", L"Exporting full-resolution PNG…") :
                             text(L"正在更新预览…", L"Updating preview…");
        worker->submit({doc, visible, solo ? selected : std::nullopt, std::move(destination)});
        update();
    }

    void open(fs::path path) {
        if (exporting || path.empty()) return;
        clearPreview();
        doc.reset();
        visible.clear();
        selected.reset();
        items.clear();
        solo = incomplete = false;
        TreeView_DeleteAllItems(tree);
        file = std::move(path);
        SetWindowTextW(hwnd, (file.filename().wstring() + text(L" · PSD 图层 — IppView", L" · PSD Layers — IppView")).c_str());
        busy = true;
        status = text(L"正在读取图层…", L"Reading layers…");
        worker->submit({.file = file});
        update();
    }

    void populate() {
        populating = true;
        SendMessageW(tree, WM_SETREDRAW, FALSE, 0);
        std::vector<HTREEITEM> parents;
        for (const auto& layer : doc->layers) {
            auto title = layer.name;
            if (title.empty()) title = std::wstring(layer.group ? text(L"组 ", L"Group ") : text(L"图层 ", L"Layer ")) +
                                       std::to_wstring(items.size() + 1);
            if (layer.opacity < 255) title += L"   " + std::to_wstring((layer.opacity * 100 + 127) / 255) + L"%";
            if (layer.clipped) title += text(L" · 剪贴", L" · Clipped");
            if (layer.unsupported) title += text(L" · 已跳过", L" · Skipped");
            incomplete |= layer.unsupported;
            TVINSERTSTRUCTW insert{};
            insert.hParent = layer.depth && layer.depth <= parents.size() ? parents[layer.depth - 1] : TVI_ROOT;
            insert.hInsertAfter = TVI_LAST;
            insert.item.mask = TVIF_TEXT | TVIF_PARAM | TVIF_STATE;
            insert.item.pszText = title.data();
            insert.item.lParam = static_cast<LPARAM>(items.size());
            insert.item.stateMask = TVIS_BOLD | TVIS_STATEIMAGEMASK;
            insert.item.state = (layer.group ? TVIS_BOLD : 0) | INDEXTOSTATEIMAGEMASK(layer.visible ? 2 : 1);
            const auto item = TreeView_InsertItem(tree, &insert);
            items.push_back(item);
            visible.push_back(layer.visible);
            if (layer.group) {
                parents.resize(layer.depth + 1);
                parents[layer.depth] = item;
            }
        }
        for (size_t i = 0; i < items.size(); ++i)
            if (doc->layers[i].group) TreeView_Expand(tree, items[i], TVE_EXPAND);
        if (!items.empty()) {
            selected = 0;
            TreeView_SelectItem(tree, items.front());
            TreeView_EnsureVisible(tree, items.front());
        }
        SendMessageW(tree, WM_SETREDRAW, TRUE, 0);
        InvalidateRect(tree, nullptr, TRUE);
        populating = false;
        SetFocus(tree);
    }

    void complete() {
        auto result = worker->take();
        if (!result) return;
        auto& [request, output] = *result;
        busy = exporting = false;
        if (!request.doc) {
            doc = std::move(output.doc);
            if (doc) populate();
            if (doc && doc->canRender) return render();
            if (!doc) status = text(L"图层读取失败。请检查文件是否损坏或过大。", L"Cannot read layers. Check the file and its size.");
            else if (items.empty()) status = text(L"文件没有可用图层。", L"No layers in this document.");
            else status = text(L"没有可预览的 8 位 RGB 栅格图层。", L"No supported 8-bit RGB raster layers.");
        } else if (!request.file.empty()) {
            status = output.saved ? text(L"已导出  ", L"Saved  ") + request.file.filename().wstring() :
                                    text(L"导出失败。请选择新的文件名并检查可用空间。", L"Export failed. Check the name and free space.");
        } else {
            setPreview(output.preview);
            if (!preview && solo && selected && doc->layers[*selected].unsupported)
                status = text(L"此图层或分组暂不支持单独预览。", L"This layer or group cannot be isolated.");
            else if (!preview) status = text(L"无法渲染当前组合，请检查图层数据。", L"Cannot render this selection. Check the layer data.");
            else if (!exportable()) status = text(L"画布超过 4800 万像素，仅可预览。", L"Preview only above 48 million pixels.");
            else if (incomplete && (!solo || (selected && doc->layers[*selected].group)))
                status = text(L"部分图层或效果无法还原，预览和导出可能不完整。", L"Some layers or effects may be missing in the preview and export.");
            else status = solo ? text(L"单独预览 · 切换选中项可查看其他图层", L"Isolated · Select another layer to preview it") :
                                 text(L"勾选图层或分组切换可见性，原文件保持不变。", L"Check layers or groups to change visibility. The source file stays unchanged.");
        }
        update();
    }

    void choose(bool save) {
        if (exporting || (save && !IsWindowEnabled(control(Export)))) return;
        std::wstring path(32768, L'\0');
        if (save) {
            auto stem = file.stem().wstring();
            if (stem.size() > 150) stem = L"IppView";
            const auto suffix = solo && selected ? L"-layer-" + std::to_wstring(*selected + 1) : L"-layers";
            const auto proposed = file.parent_path() / (stem + suffix + L".png");
            if (proposed.native().size() < path.size()) std::ranges::copy(proposed.native(), path.begin());
        }
        OPENFILENAMEW dialog{sizeof(dialog)};
        dialog.hwndOwner = hwnd;
        dialog.lpstrFile = path.data();
        dialog.nMaxFile = static_cast<DWORD>(path.size());
        dialog.lpstrFilter = save ? L"PNG (*.png)\0*.png\0" : L"Photoshop (*.psd, *.psb)\0*.psd;*.psb\0";
        dialog.lpstrDefExt = save ? L"png" : L"psd";
        dialog.Flags = OFN_PATHMUSTEXIST | OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_HIDEREADONLY;
        if (!save) {
            dialog.Flags |= OFN_FILEMUSTEXIST;
            if (GetOpenFileNameW(&dialog)) open(path.c_str());
        } else {
            dialog.lpstrTitle = text(L"导出为新 PNG 文件", L"Export to a new PNG file");
            while (GetSaveFileNameW(&dialog)) {
                fs::path destination(path.c_str());
                if (!_wcsicmp(destination.extension().c_str(), L".png") &&
                    destination.filename().native().find(L':') == std::wstring::npos &&
                    GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
                    render(destination);
                    break;
                }
                MessageBoxW(hwnd, text(L"请使用尚不存在的 .png 文件名。", L"Please choose a new .png filename."),
                            L"IppView", MB_OK | MB_ICONINFORMATION);
            }
        }
    }

    void command(int id) {
        if (exporting) return;
        if (id == Open || id == Export) return choose(id == Export);
        if (!doc || !doc->canRender) return;
        if (id == Solo && selected) {
            solo = !solo;
            render();
        } else if (id == Reset) {
            solo = false;
            populating = true;
            for (size_t i = 0; i < items.size(); ++i) {
                if ((visible[i] != 0) == doc->layers[i].visible) continue;
                visible[i] = doc->layers[i].visible;
                TreeView_SetCheckState(tree, items[i], visible[i]);
            }
            populating = false;
            render();
        }
    }

    LRESULT notify(const NMHDR* header) {
        if (header->hwndFrom != tree || populating || !doc) return 0;
        if (header->code == TVN_SELCHANGEDW) {
            const auto& item = reinterpret_cast<const NMTREEVIEWW*>(header)->itemNew;
            selected = static_cast<size_t>(item.lParam);
            if (!item.hItem || *selected >= items.size()) selected.reset();
            if (solo) {
                if (!selected) solo = false;
                render();
            } else {
                EnableWindow(control(Solo), !exporting && doc->canRender && selected.has_value());
            }
        } else if (header->code == TVN_ITEMCHANGINGW || header->code == TVN_ITEMCHANGEDW) {
            const auto& change = *reinterpret_cast<const NMTVITEMCHANGE*>(header);
            if (!((change.uStateNew ^ change.uStateOld) & TVIS_STATEIMAGEMASK)) return 0;
            const auto i = static_cast<size_t>(change.lParam);
            if (i >= items.size()) return 0;
            if (header->code == TVN_ITEMCHANGINGW)
                return exporting || !doc->canRender || doc->layers[i].unsupported;
            visible[i] = (change.uStateNew & TVIS_STATEIMAGEMASK) == INDEXTOSTATEIMAGEMASK(2);
            solo = false;
            render();
        }
        return 0;
    }

    void drawPreview(HDC dc, RECT box) const {
        const auto width = box.right - box.left, height = box.bottom - box.top;
        if (width < 1 || height < 1) return;
        fill(dc, box, RGB(39, 43, 50));
        if (!preview) {
            label(dc, heading, box, status.empty() ? text(L"拖入 PSD 或 PSB 文件", L"Drop a PSD or PSB here") : status,
                  RGB(234, 237, 243), DT_CENTER);
            return;
        }
        const auto inset = dip(24);
        const auto scale = std::min(double(width - 2 * inset) / doc->width, double(height - 2 * inset) / doc->height);
        const int w = std::max(1, static_cast<int>(doc->width * scale + .5));
        const int h = std::max(1, static_cast<int>(doc->height * scale + .5));
        const int x = box.left + (width - w) / 2, y = box.top + (height - h) / 2;
        const RECT art{x, y, x + w, y + h};
        const auto src = CreateCompatibleDC(dc);
        if (!src) return;
        const auto cell = dip(9);
        const auto tile = CreateCompatibleBitmap(dc, 2 * cell, 2 * cell);
        const auto old = SelectObject(src, tile);
        fill(src, {0, 0, 2 * cell, 2 * cell}, RGB(244, 245, 247));
        fill(src, {0, 0, cell, cell}, RGB(212, 215, 221));
        fill(src, {cell, cell, cell * 2, cell * 2}, RGB(212, 215, 221));
        SelectObject(src, preview);
        const auto checker = CreatePatternBrush(tile);
        FillRect(dc, &art, checker);
        DeleteObject(checker);
        DeleteObject(tile);
        AlphaBlend(dc, x, y, w, h, src, 0, 0, bitmapWidth, bitmapHeight, {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA});
        SelectObject(src, old);
        DeleteDC(src);
    }

    void paint(HDC target) const {
        RECT rc{};
        GetClientRect(hwnd, &rc);
        HDC dc{};
        const auto buffer = BeginBufferedPaint(target, &rc, BPBF_COMPATIBLEBITMAP, nullptr, &dc);
        if (!buffer) dc = target;
        const int w = rc.right, h = rc.bottom, side = divider(w), margin = dip(16);
        const int bar = dip(64), bottom = h - dip(42);
        const auto ink = GetSysColor(COLOR_WINDOWTEXT), line = GetSysColor(COLOR_3DLIGHT);
        const auto muted = GetSysColor(COLOR_GRAYTEXT);
        SetBkMode(dc, TRANSPARENT);
        FillRect(dc, &rc, GetSysColorBrush(COLOR_WINDOW));
        fill(dc, {0, bar - 1, w, bar}, line);
        fill(dc, {side, bar, side + 1, h}, line);
        fill(dc, {side, h - dip(66), w, h - dip(66) + 1}, line);
        const auto title = file.empty() ? text(L"PSD 图层", L"PSD Layers") : file.filename().wstring();
        label(dc, heading, {dip(128), 0, side - margin, bar}, title, ink);
        if (doc) {
            auto size = std::to_wstring(doc->width) + L" × " + std::to_wstring(doc->height) + L" px";
            label(dc, body, {side + margin, 0, w - dip(158), bar}, size, ink);
        }
        drawPreview(dc, {0, bar, side, bottom});
        const auto hint = !busy && doc && doc->canRender ?
            text(L"试试单独预览普通图层，或还原图层可见性。", L"Try isolating a raster layer or resetting visibility.") :
            text(L"只读模式 · 支持 8 位 RGB 栅格图层", L"Read-only · Supports 8-bit RGB raster layers");
        label(dc, body, {margin, bottom, side - margin, h}, preview ? status : hint, ink);
        label(dc, heading, {side + margin, bar, w - margin, dip(112)},
              std::wstring(text(L"图层", L"Layers")) + (doc ? L"   " + std::to_wstring(items.size()) : L""), ink);
        label(dc, body, {side + dip(124), bar, w - margin, dip(112)},
              solo ? text(L"单独预览", L"Isolated") : text(L"只读", L"Read-only"), muted, DT_RIGHT);
        if (buffer) EndBufferedPaint(buffer, TRUE);
    }

    LRESULT dispatch(UINT msg, WPARAM wp, LPARAM lp) {
        switch (msg) {
        case WM_CREATE: return create() ? 0 : -1;
        case WM_COMMAND: command(LOWORD(wp)); return 0;
        case WM_NOTIFY: return notify(reinterpret_cast<const NMHDR*>(lp));
        case WM_DROPFILES: {
            const auto drop = reinterpret_cast<HDROP>(wp);
            std::wstring path(DragQueryFileW(drop, 0, nullptr, 0) + 1, L'\0');
            path.resize(DragQueryFileW(drop, 0, path.data(), static_cast<UINT>(path.size())));
            DragFinish(drop);
            open(path);
            return 0;
        }
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            const auto dc = BeginPaint(hwnd, &ps);
            paint(dc);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_PRINTCLIENT: paint(reinterpret_cast<HDC>(wp)); return 0;
        case WM_GETMINMAXINFO:
            reinterpret_cast<MINMAXINFO*>(lp)->ptMinTrackSize = {dip(740), dip(426)};
            return 0;
        case WM_SIZE:
            if (tree && wp != SIZE_MINIMIZED) layout();
            return 0;
        case WM_DPICHANGED: {
            dpi = HIWORD(wp);
            fonts();
            const auto& rect = *reinterpret_cast<const RECT*>(lp);
            SetWindowPos(hwnd, nullptr, rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            layout();
            return 0;
        }
        case finished: complete(); return 0;
        case WM_DESTROY:
            worker.reset();
            doc.reset();
            if (const auto checks = TreeView_SetImageList(tree, nullptr, TVSIL_STATE)) ImageList_Destroy(checks);
            PostQuitMessage(0);
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    static LRESULT CALLBACK procedure(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        auto* self = reinterpret_cast<Window*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (msg == WM_NCCREATE) {
            self = static_cast<Window*>(reinterpret_cast<const CREATESTRUCTW*>(lp)->lpCreateParams);
            self->hwnd = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        if (!self) return DefWindowProcW(hwnd, msg, wp, lp);
        try {
            return self->dispatch(msg, wp, lp);
        } catch (...) {
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
            return msg == WM_CREATE ? -1 : 0;
        }
    }

public:
    ~Window() {
        clearPreview();
        if (body) DeleteObject(body);
        if (heading) DeleteObject(heading);
    }

    int run(HINSTANCE instance, int show, const fs::path& path) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = procedure;
        wc.hInstance = instance;
        wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(101));
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = windowClass;
        if (!RegisterClassW(&wc)) return 1;
        dpi = systemDpi();
        if (!CreateWindowExW(0, windowClass, text(L"PSD 图层 — IppView", L"PSD Layers — IppView"),
                             WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT,
                             dip(1060), dip(720), nullptr, nullptr, instance, this)) return 1;
        MONITORINFO monitor{sizeof(monitor)};
        if (GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor)) {
            const auto& work = monitor.rcWork;
            const int w = std::min<int>(dip(1060), work.right - work.left);
            const int h = std::min<int>(dip(720), work.bottom - work.top);
            SetWindowPos(hwnd, nullptr, (work.left + work.right - w) / 2, (work.top + work.bottom - h) / 2,
                         w, h, SWP_NOACTIVATE | SWP_NOZORDER);
        }
        if (!path.empty()) open(path);
        ShowWindow(hwnd, show);
        MSG msg{};
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            if (msg.message == WM_KEYDOWN) {
                const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
                if (ctrl && msg.wParam == 'O') { command(Open); continue; }
                if (ctrl && msg.wParam == 'S') { command(Export); continue; }
                if (msg.wParam == VK_RETURN && msg.hwnd == tree) { command(Solo); continue; }
                if (msg.wParam == VK_ESCAPE) {
                    if (solo) command(Solo);
                    else PostMessageW(hwnd, WM_CLOSE, 0, 0);
                    continue;
                }
            }
            if (!IsDialogMessageW(hwnd, &msg)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
        return static_cast<int>(msg.wParam);
    }
};
} // namespace
} // namespace ippview

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    using namespace ippview;
    const auto hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(hr)) return 1;
    const INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_TREEVIEW_CLASSES};
    InitCommonControlsEx(&controls);
    BufferedPaintInit();
    int argc{};
    std::unique_ptr<wchar_t*, decltype(&LocalFree)> args(CommandLineToArgvW(GetCommandLineW(), &argc), LocalFree);
    fs::path file;
    for (int i = 1; i < argc; ++i) {
        if (std::wstring_view(args.get()[i]) == L"--en") english = true;
        else if (file.empty()) file = args.get()[i];
    }
    const auto result = Window{}.run(instance, show, file);
    BufferedPaintUnInit();
    CoUninitialize();
    return result;
}
