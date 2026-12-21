#include "archive_password.h"
#include "chrome_theme.h"
#include "localization.h"
#include "windows_compat.h"

#include <commctrl.h>
#include <uxtheme.h>

#include <array>

namespace ippview {
namespace {
constexpr int dialogId = 240, promptLabel = 241, archiveLabel = 242, passwordEdit = 243, reveal = 244;
struct PasswordDialog {
    std::wstring filename;
    ArchiveStatus reason{};
    bool dark{}, highContrast{};
    ArchiveSecret password;
};

INT_PTR CALLBACK passwordProc(HWND dialog, UINT message, WPARAM wp, LPARAM lp) {
    auto* state = reinterpret_cast<PasswordDialog*>(GetWindowLongPtrW(dialog, DWLP_USER));
    if (message == WM_INITDIALOG) {
        state = reinterpret_cast<PasswordDialog*>(lp);
        SetWindowLongPtrW(dialog, DWLP_USER, lp);
        styleUtilityDialog(dialog, state->dark, state->highContrast, CornerTarget::ArchivePassword);
        SetWindowTextW(dialog, tr(L"输入压缩包密码"));
        SetDlgItemTextW(dialog, promptLabel, tr(archiveStatusMessage(state->reason)));
        SetDlgItemTextW(dialog, archiveLabel, state->filename.c_str());
        SetDlgItemTextW(dialog, reveal, tr(L"显示密码"));
        SetDlgItemTextW(dialog, IDOK, tr(L"确定"));
        SetDlgItemTextW(dialog, IDCANCEL, tr(L"取消"));
        const auto input = GetDlgItem(dialog, passwordEdit);
        if (state->dark && !state->highContrast)
            styleUtilityControls(dialog, std::array{passwordEdit}, std::array{IDOK, IDCANCEL});
        SendMessageW(input, EM_SETLIMITTEXT, 255, 0);
        EnableWindow(GetDlgItem(dialog, IDOK), FALSE);
        SetFocus(input);
        return FALSE;
    }
    if (!state) return FALSE;
    if (message == WM_DRAWITEM && (wp == IDOK || wp == IDCANCEL)) {
        paintUtilityButton(*reinterpret_cast<const DRAWITEMSTRUCT*>(lp), wp == IDOK, true);
        return TRUE;
    }
    if (message == WM_COMMAND) {
        const auto input = GetDlgItem(dialog, passwordEdit);
        switch (LOWORD(wp)) {
        case passwordEdit:
            if (HIWORD(wp) == EN_CHANGE) EnableWindow(GetDlgItem(dialog, IDOK), GetWindowTextLengthW(input) != 0);
            return TRUE;
        case reveal:
            SendMessageW(input, EM_SETPASSWORDCHAR, IsDlgButtonChecked(dialog, reveal) == BST_CHECKED ? 0 : 0x25cf, 0);
            InvalidateRect(input, nullptr, TRUE);
            SetFocus(input);
            return TRUE;
        case IDOK: {
            struct Input {
                std::array<wchar_t, 256> text{};
                ~Input() { SecureZeroMemory(text.data(), text.size() * sizeof(wchar_t)); }
            } buffer;
            const int count = GetWindowTextW(input, buffer.text.data(), static_cast<int>(buffer.text.size()));
            if (!count) return TRUE;
            try {
                state->password = std::make_shared<ArchivePassword>(std::wstring_view(buffer.text.data(), count));
            } catch (const std::exception&) {
                EndDialog(dialog, IDCANCEL);
                return TRUE;
            }
            SetWindowTextW(input, L"");
            SendMessageW(input, EM_EMPTYUNDOBUFFER, 0, 0);
            EndDialog(dialog, IDOK);
            return TRUE;
        }
        case IDCANCEL:
            SetWindowTextW(input, L"");
            SendMessageW(input, EM_EMPTYUNDOBUFFER, 0, 0);
            EndDialog(dialog, IDCANCEL);
            return TRUE;
        }
    }
    if (message == WM_CLOSE) {
        SendMessageW(dialog, WM_COMMAND, IDCANCEL, 0);
        return TRUE;
    }
    return utilityDialogColors(message, wp, state->dark, state->highContrast,
                              message == WM_CTLCOLORSTATIC && reinterpret_cast<HWND>(lp) == GetDlgItem(dialog, promptLabel) &&
                              state->reason == ArchiveStatus::WrongPassword);
}
} // namespace

ArchiveSecret askArchivePassword(HWND owner, const std::filesystem::path& path, ArchiveStatus reason,
                                 bool dark, bool highContrast) {
    PasswordDialog dialog{path.filename().native(), reason, dark, highContrast};
    return DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(dialogId), owner, passwordProc,
                           reinterpret_cast<LPARAM>(&dialog)) == IDOK ? std::move(dialog.password) : ArchiveSecret{};
}

} // namespace ippview
