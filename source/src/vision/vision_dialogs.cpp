#include "vision_dialogs.h"
#include "ocr_languages.h"
#include "localization.h"
#include "vision_http.h"
#include "ocr_install.h"
#include <future>
#include "image_actions.h"
#include "chrome_theme.h"
#include "windows_compat.h"

#include <commdlg.h>
#include <shellapi.h>
#include <uxtheme.h>
#include <array>
#include <utility>

namespace ippview {
namespace {
enum { browse = 317, status = 319, verification = 340, introduction = 342, pathLabel = 344, localPath = 364, clearPath, downloadOcr, readerChoice, readerLabel,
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
    INT_PTR handlePaint(UINT message, WPARAM wp, LPARAM lp) const {
        switch (message) {
        case WM_DRAWITEM:
            if (contrast) return FALSE;
            paintUtilityButton(*reinterpret_cast<const DRAWITEMSTRUCT*>(lp), wp == IDOK, dark);
            return TRUE;
        case WM_CTLCOLORDLG:
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORBTN:
            return paintColors(message, reinterpret_cast<HDC>(wp));
        default:
            return FALSE;
        }
    }
    INT_PTR paintColors(UINT message, HDC dc) const {
        auto theme = chromePalette(dark, contrast);
        if (message == WM_CTLCOLORDLG) return reinterpret_cast<INT_PTR>(background);
        SetTextColor(dc, theme.text);
        SetBkColor(dc, message == WM_CTLCOLOREDIT ? (custom() ? darkSettings.card : theme.canvas) :
                                                    (custom() ? darkSettings.surface : theme.chrome));
        return reinterpret_cast<INT_PTR>(message == WM_CTLCOLOREDIT ? edit : background);
    }
};
constexpr int installDialog = 309;
constexpr int firstModel = 510, selectAll = 530, selectRequired = 531, installSize = 532, installNote = 533;
constexpr auto modelChoices = std::span(ocrLanguages).subspan(1); // Auto owns no model of its own.
static_assert(modelChoices.size() == 13); // Checkboxes 510..522 in the dialog resource.

// Size includes the detector, runtime and all redistribution notices in the pinned 0.2.1 ZIP.
constexpr std::uint64_t sharedOcrBytes = 30312577;
std::wstring mebibytes(std::uint64_t bytes) {
    const auto tenths = (bytes * 10 + 524288) / 1048576;
    return std::to_wstring(tenths / 10) + L"." + std::to_wstring(tenths % 10) + L" MiB";
}

const wchar_t* languageLabel(const OcrLanguage& language) {
    return uiLanguage() == Language::English ? language.english : language.chinese;
}

struct ModelPicker {
    Style style;
    const std::wstring& language;
    OcrReaders readers;

    void summarize(HWND dialog) {
        readers.clear();
        std::uint64_t bytes = sharedOcrBytes;
        for (int i = 0; i < static_cast<int>(modelChoices.size()); ++i) {
            if (IsDlgButtonChecked(dialog, firstModel + i) != BST_CHECKED) continue;
            readers.emplace(modelChoices[i].id);
            bytes += modelChoices[i].bytes;
        }
        const auto* current = findOcrLanguage(preferredOcrLanguage(readers, language));
        EnableWindow(GetDlgItem(dialog, IDOK), current != nullptr);
        if (!current) {
            label(dialog, installSize, L"请至少选择一种有效的 OCR 识别语言。");
            return;
        }
        const auto text = std::wstring(tr(L"预计占用 ")) + mebibytes(bytes) + L"    ·    " +
                          tr(L"识别语言") + L"  " + languageLabel(*current);
        SetDlgItemTextW(dialog, installSize, text.c_str());
    }

    void select(HWND dialog, const OcrReaders& selection) {
        for (int i = 0; i < static_cast<int>(modelChoices.size()); ++i)
            CheckDlgButton(dialog, firstModel + i, selection.contains(modelChoices[i].id) ? BST_CHECKED : BST_UNCHECKED);
        summarize(dialog);
    }

    void init(HWND dialog) {
        style.init(dialog, CornerTarget::OcrSetup);
        if (!style.contrast)
            styleUtilityControls(dialog, {}, std::array<int, 4>{selectAll, selectRequired, IDOK, IDCANCEL});
        SetWindowTextW(dialog, tr(L"选择安装语言"));
        label(dialog, installNote, L"可多选。自动识别需要中英日和韩语。重新安装时，取消勾选的同版语言模型将被移除。");
        label(dialog, selectAll, L"全部语言");
        label(dialog, selectRequired, L"仅当前语言");
        label(dialog, IDOK, L"安装");
        label(dialog, IDCANCEL, L"取消");
        for (int i = 0; i < static_cast<int>(modelChoices.size()); ++i) {
            const auto& row = modelChoices[i];
            const auto text = std::wstring(languageLabel(row)) + L"  ·  " + mebibytes(row.bytes);
            SetDlgItemTextW(dialog, firstModel + i, text.c_str());
            if (style.custom()) SetWindowTheme(GetDlgItem(dialog, firstModel + i), L"", L"");
        }
        auto initial = installedOcrReaders(ocrInstallationFolder(OcrVersion::V021));
        initial.merge(requiredOcrReaders(language));
        select(dialog, initial);
    }
};

INT_PTR CALLBACK modelPickerProc(HWND dialog, UINT message, WPARAM wp, LPARAM lp) {
    auto* picker = reinterpret_cast<ModelPicker*>(GetWindowLongPtrW(dialog, DWLP_USER));
    if (message == WM_INITDIALOG) {
        SetWindowLongPtrW(dialog, DWLP_USER, lp);
        reinterpret_cast<ModelPicker*>(lp)->init(dialog);
        return TRUE;
    }
    if (!picker) return FALSE;
    if (message == WM_CLOSE || (message == WM_COMMAND && LOWORD(wp) == IDCANCEL)) {
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    }
    if (message != WM_COMMAND) return picker->style.handlePaint(message, wp, lp);
    const auto id = LOWORD(wp);
    if (id == IDOK) {
        if (!picker->readers.empty()) EndDialog(dialog, IDOK);
    } else if (id == selectAll) picker->select(dialog, allOcrReaders());
    else if (id == selectRequired) picker->select(dialog, requiredOcrReaders(picker->language));
    else if (id >= firstModel && id < firstModel + modelChoices.size() && HIWORD(wp) == BN_CLICKED)
        picker->summarize(dialog);
    else return FALSE;
    return TRUE;
}

struct Setup {
    Style style;
    std::wstring external;
    std::wstring language;
    bool package{};
    OcrVersion packageVersion{};
    struct Installation {
        std::filesystem::path path;
        const wchar_t* error{};
    };
    std::future<Installation> installation;
    static constexpr UINT_PTR pollInstall = 1;

    void setBusy(HWND dlg, bool busy) const {
        for (int id : std::array<int, 6>{browse, clearPath, downloadOcr, readerChoice, IDOK, IDCANCEL})
            EnableWindow(GetDlgItem(dlg, id), !busy);
        EnableMenuItem(GetSystemMenu(dlg, FALSE), SC_CLOSE, MF_BYCOMMAND | (busy ? MF_GRAYED : MF_ENABLED));
    }

    void install(HWND dlg) {
        auto readers = allOcrReaders();
        if (packageVersion == OcrVersion::V021) {
            ModelPicker picker{{style.dark, style.contrast}, language};
            if (DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(installDialog), dlg,
                                modelPickerProc, reinterpret_cast<LPARAM>(&picker)) != IDOK) return;
            readers = std::move(picker.readers);
            language = preferredOcrLanguage(readers, language);
        }
        if (SetTimer(dlg, pollInstall, 60, nullptr)) {
            try {
                installation = std::async(std::launch::async, [zip = std::filesystem::path(external), readers] {
                    Installation result;
                    result.error = installOcrPackage(zip, result.path, readers);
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

    bool populateLanguages(HWND dlg) const {
        const auto combo = GetDlgItem(dlg, readerChoice);
        SendMessageW(combo, CB_RESETCONTENT, 0, 0);
        const std::filesystem::path exe(external);
        const bool program = !package && !external.empty();
        const bool legacy = package ? packageVersion == OcrVersion::V010 :
            program && (!_wcsicmp(exe.filename().c_str(), L"LocalOCR.exe") ||
                        GetFileAttributesW((exe.parent_path() / L"models/ppocrv5_dict.txt").c_str()) != INVALID_FILE_ATTRIBUTES);
        const auto readers = program && !legacy ? installedOcrReaders(exe.parent_path()) : allOcrReaders();
        int selected = 0;
        for (size_t i = 0; i < std::size(ocrLanguages); ++i) {
            const auto& reader = ocrLanguages[i];
            if (legacy ? i != 0 : !supportsOcrLanguage(readers, reader.id)) continue;
            const auto index = SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(languageLabel(reader)));
            if (index < 0 || SendMessageW(combo, CB_SETITEMDATA, index, i) == CB_ERR) return false;
            if (reader.id == language) selected = static_cast<int>(index);
        }
        return SendMessageW(combo, CB_SETCURSEL, selected, 0) != CB_ERR;
    }

    bool refresh(HWND dlg) const {
        SetDlgItemTextW(dlg, localPath, external.c_str());
        const bool empty = external.empty();
        const bool valid = package ? packageVersion != OcrVersion::Invalid : empty || localOcrAvailable(external);
        const bool available = populateLanguages(dlg);
        EnableWindow(GetDlgItem(dlg, clearPath), !empty);
        EnableWindow(GetDlgItem(dlg, IDOK), valid && available);
        label(dlg, IDOK, package ? L"安装并保存" : L"保存");
        if (package && !valid) label(dlg, status, L"便携包校验失败，请选择已验证的 IppOCR x64 ZIP。");
        else if (package && packageVersion == OcrVersion::V021) label(dlg, status, L"下一步可勾选安装语言，查看预计占用空间。");
        else if (package) label(dlg, status, L"旧版组件将完整安装，按语言安装请使用 v0.2.1。");
        else if (empty) label(dlg, status, L"尚未选择 OCR 程序。");
        else if (!valid) label(dlg, status, L"OCR 程序不可用，请重新选择。");
        else if (!available) label(dlg, status, L"未安装所选语言。请重新选择 IppOCR 便携包补装。");
        else label(dlg, status, L"已找到 OCR 程序，识别前将校验版本。");
        return valid && available;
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
        packageVersion = zip ? ocrPackageHint(path) : OcrVersion::Invalid;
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
        label(dlg, downloadOcr, L"IppOCR 下载页");
        label(dlg, readerLabel, L"识别语言");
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
    if (message == WM_CLOSE || (message == WM_COMMAND && LOWORD(wp) == IDCANCEL)) {
        EndDialog(dlg, IDCANCEL);
        return TRUE;
    }
    if (message != WM_COMMAND) return state->style.handlePaint(message, wp, lp);
    switch (LOWORD(wp)) {
    case browse:
        state->choose(dlg);
        return TRUE;
    case downloadOcr: {
        constexpr auto url = L"https://github.com/vintagertruthful/IppOCR/releases";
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
    case IDOK: {
        const auto selected = SendDlgItemMessageW(dlg, readerChoice, CB_GETCURSEL, 0, 0);
        if (selected < 0) return TRUE;
        const auto index = SendDlgItemMessageW(dlg, readerChoice, CB_GETITEMDATA, selected, 0);
        if (index < 0 || size_t(index) >= std::size(ocrLanguages)) return TRUE;
        state->language = ocrLanguages[index].id;
        if (state->package) state->install(dlg);
        else if (state->refresh(dlg)) EndDialog(dlg, IDOK);
        return TRUE;
    }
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
    if (message == WM_CLOSE || (message == WM_COMMAND && LOWORD(wp) == IDCANCEL)) {
        EndDialog(dlg, 0);
        return TRUE;
    }
    if (message != WM_COMMAND) return state->style.handlePaint(message, wp, lp);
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
    Setup state{{dark, highContrast}, prefs.ocrExternal, prefs.ocrLanguage};
    if (DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(305), owner, setupProc,
                        reinterpret_cast<LPARAM>(&state)) != IDOK) return false;
    prefs.ocrExternal = std::move(state.external);
    prefs.ocrLanguage = std::move(state.language);
    return true;
}

void showQrResult(HWND owner, std::span<const VisionItem> codes, bool dark, bool highContrast,
                  const std::function<void(size_t)>& activeCode) {
    if (codes.empty()) return;
    Result result{codes, {dark, highContrast}, activeCode};
    DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(306), owner, resultProc, reinterpret_cast<LPARAM>(&result));
}
} // namespace ippview
