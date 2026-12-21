#include "vision_dialogs.h"
#include "vision_http.h"
#include "ocr_install.h"
#include <future>
#include "image_actions.h"
#include "chrome_theme.h"
#include "windows_compat.h"

#include <commdlg.h>
#include <shellapi.h>
#include <array>
#include <utility>

namespace ippview {
namespace {
enum { browse = 317, status = 319, verification = 340, introduction = 342, pathLabel = 344, localPath = 364, clearPath, downloadOcr,
       resultText = 330, previousResult = 332, nextResult, copyResult, openResult, captionResult };

void label(HWND dialog, int id, const wchar_t* value) { SetDlgItemTextW(dialog, id, tr(value)); }
struct Style {
    bool dark{}, contrast{};
    HBRUSH background{}, edit{};
    bool custom() const { return dark && !contrast; }
    ~Style() {
        if (background) DeleteObject(background);
        if (edit) DeleteObject(edit);
    }
    void init(HWND window, CornerTarget target) {
        auto theme = chromePalette(dark, contrast);
        background = CreateSolidBrush(custom() ? darkSettings.surface : theme.chrome);
        edit = CreateSolidBrush(custom() ? darkSettings.card : theme.canvas);
        styleChromeWindow(window, theme.chrome, dark, contrast, target, ChromeResize::PrepareClip);
    }
    void controls(HWND dialog, int editId, std::array<int, 5> buttons) const {
        if (contrast) return;
        if (!dark && editId == localPath) ShowScrollBar(GetDlgItem(dialog, editId), SB_VERT, FALSE);
        styleUtilityControls(dialog, dark ? std::span(&editId, 1) : std::span<int>{}, buttons);
    }
    INT_PTR paint(UINT message, HDC dc) const {
        auto theme = chromePalette(dark, contrast);
        if (message == WM_CTLCOLORDLG) return reinterpret_cast<INT_PTR>(background);
        SetTextColor(dc, theme.text);
        SetBkColor(dc, message == WM_CTLCOLOREDIT ? (custom() ? darkSettings.card : theme.canvas) :
                                                    (custom() ? darkSettings.surface : theme.chrome));
        return reinterpret_cast<INT_PTR>(message == WM_CTLCOLOREDIT ? edit : background);
    }
};
struct Setup {
    Style style;
    std::wstring external;
    bool package{};
    struct Installation {
        std::filesystem::path path;
        const wchar_t* error{};
    };
    std::future<Installation> installation;
    static constexpr UINT_PTR pollInstall = 1;

    void setBusy(HWND dlg, bool busy) const {
        for (int id : std::array<int, 5>{browse, clearPath, downloadOcr, IDOK, IDCANCEL})
            EnableWindow(GetDlgItem(dlg, id), !busy);
        EnableMenuItem(GetSystemMenu(dlg, FALSE), SC_CLOSE, MF_BYCOMMAND | (busy ? MF_GRAYED : MF_ENABLED));
    }

    void install(HWND dlg) {
        if (SetTimer(dlg, pollInstall, 60, nullptr)) {
            try {
                installation = std::async(std::launch::async, [zip = std::filesystem::path(external)] {
                    Installation result;
                    result.error = installOcrPackage(zip, result.path);
                    return result;
                });
                setBusy(dlg, true);
                label(dlg, status, L"正在校验并安装 IppOCR…");
                return;
            } catch (...) {
                KillTimer(dlg, pollInstall);
            }
        }
        label(dlg, status, L"无法启动安装，请重试。");
    }

    void checkInstall(HWND dlg) {
        if (installation.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
        KillTimer(dlg, pollInstall);
        const auto result = installation.get();
        if (result.error) {
            setBusy(dlg, false);
            label(dlg, status, result.error);
            SetFocus(GetDlgItem(dlg, browse));
            return;
        }
        external = result.path.native();
        EndDialog(dlg, IDOK);
    }

    bool refresh(HWND dlg) const {
        SetDlgItemTextW(dlg, localPath, external.c_str());
        const bool empty = external.empty();
        const bool valid = package || empty || localOcrAvailable(external);
        EnableWindow(GetDlgItem(dlg, clearPath), !empty);
        EnableWindow(GetDlgItem(dlg, IDOK), valid);
        label(dlg, IDOK, package ? L"安装并保存" : L"保存");
        label(dlg, status, package ? L"保存后将安装到 IppView 旁的 OCR 文件夹。" : empty ? L"尚未选择 OCR 程序。" :
              valid ? L"已找到 OCR 程序，识别前将校验版本。" : L"OCR 程序不可用，请重新选择。");
        return valid;
    }
    void choose(HWND dlg) {
        wchar_t path[32768]{};
        OPENFILENAMEW picker{sizeof(picker)};
        picker.hwndOwner = dlg;
        picker.lpstrFilter = L"IppOCR (ZIP / EXE)\0*.zip;IppOCR.exe;LocalOCR.exe\0ZIP\0*.zip\0IppOCR (*.exe)\0IppOCR.exe;LocalOCR.exe\0\0";
        picker.lpstrFile = path;
        picker.nMaxFile = static_cast<DWORD>(std::size(path));
        picker.Flags = OFN_DONTADDTORECENT | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST;
        if (!GetOpenFileNameW(&picker)) return;
        const bool zip = !_wcsicmp(std::filesystem::path(path).extension().c_str(), L".zip");
        if (!zip && !localOcrAvailable(path)) {
            label(dlg, status, L"请选择 IppOCR 便携包或 OCR 程序。");
            return;
        }
        package = zip;
        external = path;
        refresh(dlg);
    }
};
INT_PTR CALLBACK setupProc(HWND dlg, UINT message, WPARAM wp, LPARAM lp) {
    auto* state = reinterpret_cast<Setup*>(GetWindowLongPtrW(dlg, DWLP_USER));
    if (message == WM_INITDIALOG) {
        state = reinterpret_cast<Setup*>(lp);
        SetWindowLongPtrW(dlg, DWLP_USER, lp);
        state->style.init(dlg, CornerTarget::OcrSetup);
        state->style.controls(dlg, localPath, {browse, clearPath, downloadOcr, IDOK, IDCANCEL});
        SetWindowTextW(dlg, tr(L"离线 OCR"));
        label(dlg, introduction, L"选择下载的 IppOCR-x64.zip，点击「安装并保存」。已解压的用户可直接选择 IppOCR.exe。");
        label(dlg, verification, L"下载按钮会在浏览器中打开 GitHub。安装及识别前会校验 SHA-256。");
        label(dlg, pathLabel, L"完整文件路径");
        label(dlg, browse, L"选择 ZIP 或程序…");
        label(dlg, downloadOcr, L"下载 IppOCR v0.1.0");
        label(dlg, clearPath, L"清除路径");
        label(dlg, IDOK, L"保存");
        label(dlg, IDCANCEL, L"取消");
        state->refresh(dlg);
        SetFocus(GetDlgItem(dlg, browse));
        return FALSE;
    }
    if (!state) return FALSE;
    if (state->installation.valid()) {
        if (message == WM_TIMER && wp == Setup::pollInstall) {
            state->checkInstall(dlg);
            return TRUE;
        }
        if (message == WM_CLOSE || message == WM_COMMAND) return TRUE;
    }
    if (message == WM_DRAWITEM && !state->style.contrast) {
        paintUtilityButton(*reinterpret_cast<const DRAWITEMSTRUCT*>(lp), wp == IDOK, state->style.dark);
        return TRUE;
    }
    if (message == WM_CTLCOLORDLG || message == WM_CTLCOLORSTATIC || message == WM_CTLCOLOREDIT ||
        message == WM_CTLCOLORBTN) return state->style.paint(message, reinterpret_cast<HDC>(wp));
    if (message == WM_CLOSE || (message == WM_COMMAND && LOWORD(wp) == IDCANCEL)) {
        EndDialog(dlg, IDCANCEL);
        return TRUE;
    }
    if (message != WM_COMMAND) return FALSE;
    switch (LOWORD(wp)) {
    case browse:
        state->choose(dlg);
        return TRUE;
    case downloadOcr: {
        // Pin the package to the version verified by this viewer.
        constexpr auto url = L"https://github.com/vintagertruthful/IppOCR/releases/download/v0.1.0/IppOCR-x64.zip";
        if (reinterpret_cast<INT_PTR>(ShellExecuteW(dlg, L"open", url, nullptr, nullptr, SW_SHOWNORMAL)) <= 32)
            MessageBoxW(dlg, tr(L"无法打开链接。"), L"IppView", MB_OK | MB_ICONWARNING);
        return TRUE;
    }
    case clearPath:
        state->package = false;
        state->external.clear();
        SetFocus(GetDlgItem(dlg, browse));
        state->refresh(dlg);
        return TRUE;
    case IDOK:
        if (state->package) state->install(dlg);
        else if (state->refresh(dlg)) EndDialog(dlg, IDOK);
        return TRUE;
    default: return FALSE;
    }
}

struct Result {
    std::span<const VisionItem> codes;
    Style style;
    const std::function<void(size_t)>& active;
    size_t index{};
    void update(HWND dialog) const {
        const auto& text = codes[index].text;
        SetDlgItemTextW(dialog, resultText, text.c_str());
        const auto counter = std::to_wstring(index + 1) + L" / " + std::to_wstring(codes.size());
        SetDlgItemTextW(dialog, captionResult, counter.c_str());
        EnableWindow(GetDlgItem(dialog, openResult), browserLink(text));
        if (active) active(index);
    }
};
INT_PTR CALLBACK resultProc(HWND dlg, UINT message, WPARAM wp, LPARAM lp) {
    auto* state = reinterpret_cast<Result*>(GetWindowLongPtrW(dlg, DWLP_USER));
    if (message == WM_INITDIALOG) {
        state = reinterpret_cast<Result*>(lp);
        SetWindowLongPtrW(dlg, DWLP_USER, lp);
        state->style.init(dlg, CornerTarget::OcrResult);
        state->style.controls(dlg, resultText, {previousResult, nextResult, openResult, copyResult, IDCANCEL});
        SetWindowTextW(dlg, tr(L"二维码结果"));
        label(dlg, copyResult, L"复制内容");
        label(dlg, openResult, L"打开链接");
        label(dlg, IDCANCEL, L"关闭");
        for (const auto id : {previousResult, nextResult, captionResult})
            ShowWindow(GetDlgItem(dlg, id), state->codes.size() > 1 ? SW_SHOW : SW_HIDE);
        const HWND owner = GetWindow(dlg, GW_OWNER);
        RECT ownerBounds{}, dialogBounds{};
        if (owner && GetWindowRect(owner, &ownerBounds) && GetWindowRect(dlg, &dialogBounds)) {
            const int inset = MulDiv(14, static_cast<int>(windowDpi(owner)), 96);
            const int top = MulDiv(64, static_cast<int>(windowDpi(owner)), 96);
            const int width = dialogBounds.right - dialogBounds.left;
            const int height = dialogBounds.bottom - dialogBounds.top;
            if (ownerBounds.right - ownerBounds.left >= width + 2 * inset &&
                ownerBounds.bottom - ownerBounds.top >= height + top + inset)
                SetWindowPos(dlg, nullptr, ownerBounds.right - width - inset, ownerBounds.top + top,
                             0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
        state->update(dlg);
        return TRUE;
    }
    if (!state) return FALSE;
    if (message == WM_DRAWITEM && !state->style.contrast) {
        paintUtilityButton(*reinterpret_cast<const DRAWITEMSTRUCT*>(lp), wp == IDOK, state->style.dark);
        return TRUE;
    }
    if (message == WM_CTLCOLORDLG || message == WM_CTLCOLORSTATIC || message == WM_CTLCOLOREDIT ||
        message == WM_CTLCOLORBTN) return state->style.paint(message, reinterpret_cast<HDC>(wp));
    if (message == WM_CLOSE || (message == WM_COMMAND && LOWORD(wp) == IDCANCEL)) {
        EndDialog(dlg, 0);
        return TRUE;
    }
    if (message != WM_COMMAND) return FALSE;
    switch (LOWORD(wp)) {
    case previousResult: case nextResult: {
        const auto count = state->codes.size();
        state->index = (state->index + (LOWORD(wp) == nextResult ? 1 : count - 1)) % count;
        state->update(dlg);
        return TRUE;
    }
    case copyResult:
        copyText(dlg, state->codes[state->index].text);
        return TRUE;
    case openResult:
        if (browserLink(state->codes[state->index].text))
            ShellExecuteW(dlg, L"open", state->codes[state->index].text.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return TRUE;
    default: return FALSE;
    }
}
} // namespace

bool editVisionSettings(HWND owner, Preferences& prefs, bool dark, bool highContrast) {
    Setup state{{dark, highContrast}, prefs.ocrExternal};
    if (DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(305), owner, setupProc,
                        reinterpret_cast<LPARAM>(&state)) != IDOK) return false;
    prefs.ocrExternal = std::move(state.external);
    return true;
}

void showQrResult(HWND owner, std::span<const VisionItem> codes, bool dark, bool highContrast,
                  const std::function<void(size_t)>& activeCode) {
    if (codes.empty()) return;
    Result result{codes, {dark, highContrast}, activeCode};
    DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(306), owner, resultProc, reinterpret_cast<LPARAM>(&result));
}
} // namespace ippview
