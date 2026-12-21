#include "localization.h"
#include "shortcuts.h"
#include "chrome_theme.h"

#include <commctrl.h>

namespace ippview {
namespace {

constexpr int shortcutDialog = 203, currentKeys = 204, captureKeys = 205, validationText = 206;
constexpr int clearKeys = 207, restoreKeys = 208;

struct ShortcutEditor {
    ShortcutBindings& bindings;
    size_t index;
    std::optional<KeyChord> captured;
    bool dark, highContrast;
    bool error{};

    void status(HWND dialog, const wchar_t* message, bool enabled) {
        error = !enabled && *message;
        SetDlgItemTextW(dialog, validationText, message);
        EnableWindow(GetDlgItem(dialog, IDOK), enabled);
    }

    bool accept(HWND dialog, std::optional<KeyChord> binding) {
        if (const auto* other = shortcutConflict(bindings, index, binding)) {
            status(dialog, (tr(L"该快捷键已用于「") + std::wstring(tr(other->label)) + tr(L"」。")).c_str(), false);
            SetFocus(GetDlgItem(dialog, captureKeys));
            return false;
        }
        const bool changed = bindings[index] != binding;
        bindings[index] = binding;
        EndDialog(dialog, changed ? IDOK : IDCANCEL);
        return true;
    }

    static LRESULT CALLBACK capture(HWND field, UINT message, WPARAM key, LPARAM lp, UINT_PTR, DWORD_PTR data) {
        auto& editor = *reinterpret_cast<ShortcutEditor*>(data);
        const HWND dialog = GetParent(field);
        const auto isDialogKey = [](WPARAM value) {
            return value == VK_TAB || value == VK_ESCAPE || value == VK_RETURN;
        };
        if (message == WM_GETDLGCODE && lp) {
            const auto* input = reinterpret_cast<const MSG*>(lp);
            if (!isDialogKey(input->wParam) && input->wParam != VK_MENU)
                return DLGC_WANTMESSAGE;
        }
        if ((message == WM_KEYDOWN || message == WM_SYSKEYDOWN) && !isDialogKey(key)) {
            if (!isModifierKey(key)) {
                const auto chord = readKeyChord(key);
                if (!validShortcut(chord) || GetKeyState(VK_LWIN) < 0 || GetKeyState(VK_RWIN) < 0) {
                    editor.captured.reset();
                    SetWindowTextW(field, L"");
                    editor.status(dialog, tr(L"此按键由系统保留或无法用作快捷键。"), false);
                    return 0;
                }
                editor.captured = chord;
                SetWindowTextW(field, shortcutLabel(chord).c_str());
                if (const auto* other = shortcutConflict(editor.bindings, editor.index, chord))
                    editor.status(dialog, (tr(L"该快捷键已用于「") + std::wstring(tr(other->label)) + tr(L"」。")).c_str(), false);
                else
                    editor.status(dialog, tr(L"按 Enter 或点「保存」应用。"), true);
            }
            return 0;
        }
        if (message == WM_CHAR || message == WM_SYSCHAR || message == WM_PASTE || message == WM_CUT) return 0;
        return DefSubclassProc(field, message, key, lp);
    }

    static INT_PTR CALLBACK procedure(HWND dialog, UINT message, WPARAM wp, LPARAM lp) {
        if (message == WM_INITDIALOG) {
            auto& editor = *reinterpret_cast<ShortcutEditor*>(lp);
            SetWindowLongPtrW(dialog, DWLP_USER, lp);
            SetWindowTextW(dialog, (tr(L"自定义快捷键 · ") + std::wstring(tr(shortcutActions[editor.index].label))).c_str());
            styleUtilityDialog(dialog, editor.dark, editor.highContrast, CornerTarget::Shortcuts);
            const auto active = shortcutLabel(editor.bindings, editor.index);
            SetDlgItemTextW(dialog, currentKeys, (tr(L"当前  ") + (active.empty() ? tr(L"未设置") : active)).c_str());
            const HWND field = GetDlgItem(dialog, captureKeys);
            SendMessageW(field, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(tr(L"按下新的组合键")));
            SetWindowSubclass(field, capture, 1, reinterpret_cast<DWORD_PTR>(&editor));
            editor.status(dialog, L"", false);
            SetFocus(field);
            return FALSE;
        }
        auto* editor = reinterpret_cast<ShortcutEditor*>(GetWindowLongPtrW(dialog, DWLP_USER));
        if (!editor) return FALSE;
        if (message == WM_COMMAND) {
            switch (LOWORD(wp)) {
            case IDOK:
                if (editor->captured && IsWindowEnabled(GetDlgItem(dialog, IDOK)))
                    editor->accept(dialog, editor->captured);
                return TRUE;
            case clearKeys: editor->accept(dialog, KeyChord{}); return TRUE;
            case restoreKeys: editor->accept(dialog, {}); return TRUE;
            case IDCANCEL: EndDialog(dialog, IDCANCEL); return TRUE;
            }
        }
        if (message == WM_CLOSE) { EndDialog(dialog, IDCANCEL); return TRUE; }
        return utilityDialogColors(message, wp, editor->dark, editor->highContrast,
                                   editor->error && reinterpret_cast<HWND>(lp) == GetDlgItem(dialog, validationText));
    }
};

} // namespace

KeyChord readKeyChord(WPARAM key) {
    return {static_cast<std::uint8_t>(key), static_cast<std::uint8_t>(
        (GetKeyState(VK_SHIFT) < 0 ? Shift : 0) | (GetKeyState(VK_CONTROL) < 0 ? Ctrl : 0) |
        (GetKeyState(VK_MENU) < 0 ? Alt : 0))};
}

bool isModifierKey(WPARAM key) {
    return key == VK_SHIFT || key == VK_CONTROL || key == VK_MENU ||
           (key >= VK_LSHIFT && key <= VK_RMENU) || key == VK_LWIN || key == VK_RWIN;
}

bool validShortcut(KeyChord chord) {
    const auto key = chord.key;
    if (!key) return chord.modifiers == 0;
    if (chord.modifiers > (Ctrl | Shift | Alt)) return false;
    if ((chord.modifiers & Alt) && (key == VK_F4 || key == VK_SPACE)) return false;
    if ((chord.modifiers & (Ctrl | Alt)) == (Ctrl | Alt) && key == VK_DELETE) return false;
    return (key >= '0' && key <= '9') || (key >= 'A' && key <= 'Z') ||
           (key >= VK_NUMPAD0 && key <= VK_DIVIDE) || (key >= VK_F1 && key <= VK_F24) ||
           (key >= VK_PRIOR && key <= VK_DOWN) || key == VK_SPACE || key == VK_BACK ||
           key == VK_INSERT || key == VK_DELETE || (key >= VK_OEM_1 && key <= VK_OEM_3) ||
           (key >= VK_OEM_4 && key <= VK_OEM_8) || key == VK_OEM_102;
}

std::wstring shortcutLabel(KeyChord chord) {
    if (!chord.key) return {};
    std::wstring result;
    if (chord.modifiers & Ctrl) result += L"Ctrl+";
    if (chord.modifiers & Alt) result += L"Alt+";
    if (chord.modifiers & Shift) result += L"Shift+";
    const auto key = chord.key;
    switch (key) {
    case VK_PRIOR: return result + L"PgUp";
    case VK_NEXT: return result + L"PgDn";
    case VK_LEFT: return result + L"←";
    case VK_UP: return result + L"↑";
    case VK_RIGHT: return result + L"→";
    case VK_DOWN: return result + L"↓";
    case VK_SPACE: return result + L"Space";
    case VK_HOME: return result + L"Home";
    case VK_END: return result + L"End";
    case VK_DELETE: return result + L"Delete";
    case VK_INSERT: return result + L"Insert";
    case VK_BACK: return result + L"Backspace";
    case VK_ADD: return result + tr(L"小键盘 +");
    case VK_SUBTRACT: return result + tr(L"小键盘 −");
    case VK_MULTIPLY: return result + tr(L"小键盘 *");
    case VK_DIVIDE: return result + tr(L"小键盘 /");
    case VK_DECIMAL: return result + tr(L"小键盘 .");
    default: break;
    }
    if ((key >= 'A' && key <= 'Z') || (key >= '0' && key <= '9')) return result + static_cast<wchar_t>(key);
    if (key >= VK_F1 && key <= VK_F24) return result + L"F" + std::to_wstring(key - VK_F1 + 1);
    if (key >= VK_NUMPAD0 && key <= VK_NUMPAD9) return result + tr(L"小键盘 ") + std::to_wstring(key - VK_NUMPAD0);
    const UINT character = MapVirtualKeyW(key, MAPVK_VK_TO_CHAR) & 0xffff;
    if (character) return result + static_cast<wchar_t>(character);
    return result + L"VK " + std::to_wstring(key);
}

std::wstring shortcutLabel(const ShortcutBindings& bindings, size_t index) {
    std::wstring result;
    for (const auto chord : effectiveShortcuts(bindings, index)) {
        if (!result.empty()) result += L" / ";
        result += shortcutLabel(chord);
    }
    return result;
}

std::wstring primaryShortcutLabel(const ShortcutBindings& bindings, Command command) {
    return shortcutLabel(primaryShortcut(bindings, command));
}

bool editShortcut(HWND owner, ShortcutBindings& bindings, size_t index, bool dark, bool highContrast) {
    ShortcutEditor editor{bindings, index, {}, dark, highContrast};
    return DialogBoxParamW(GetModuleHandleW(nullptr),
                           MAKEINTRESOURCEW(uiLanguage() == Language::English ? 303 : shortcutDialog), owner,
                           ShortcutEditor::procedure, reinterpret_cast<LPARAM>(&editor)) == IDOK;
}

} // namespace ippview
