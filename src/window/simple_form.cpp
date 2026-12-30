// See simple_form.hpp.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

#include "mikudancestudio/simple_form.hpp"

namespace mikudancestudio {
namespace {

constexpr int kFirstField = 1000;
constexpr int kRow = 30, kLabel = 170, kEdit = 260, kMargin = 14;

struct FormState {
    const wchar_t* title;
    std::vector<FormField>* fields;
    bool english;
};

int Scaled(HWND window, int value) {
    HDC dc = GetDC(window);
    const int dpi = GetDeviceCaps(dc, LOGPIXELSX);
    ReleaseDC(window, dc);
    return MulDiv(value, dpi, 96);
}

void Create(HWND dialog, FormState& form) {
    const auto px = [&](int value) { return Scaled(dialog, value); };
    const HFONT font = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
    const auto add = [&](const wchar_t* type, const std::wstring& text, DWORD style, int id, int x,
                         int y, int w, int h) {
        const HWND control =
            CreateWindowExW(wcscmp(type, L"EDIT") == 0 ? WS_EX_CLIENTEDGE : 0, type, text.c_str(),
                            WS_CHILD | WS_VISIBLE | style, px(x), px(y), px(w), px(h), dialog,
                            reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), nullptr, nullptr);
        SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        return control;
    };
    SetWindowTextW(dialog, form.title);
    int y = kMargin, id = kFirstField;
    HWND focus = nullptr;
    for (const FormField& field : *form.fields) {
        HWND control = nullptr;
        if (field.kind == FormField::Kind::Note) {
            int lines = 1;
            for (const wchar_t c : field.label)
                lines += c == L'\n';
            add(L"STATIC", field.label, SS_NOPREFIX, id, kMargin, y, kLabel + kEdit, 17 * lines);
            y += 17 * lines + 10;
        } else if (field.kind == FormField::Kind::Check) {
            control = add(L"BUTTON", field.label, BS_AUTOCHECKBOX | WS_TABSTOP, id, kMargin, y,
                          kLabel + kEdit, 22);
            SendMessageW(control, BM_SETCHECK, field.choice != 0, 0);
            y += kRow;
        } else {
            add(L"STATIC", field.label, SS_NOPREFIX, -1, kMargin, y + 4, kLabel - 6, 20);
            if (field.kind == FormField::Kind::Text) {
                control = add(L"EDIT", field.text, ES_AUTOHSCROLL | WS_TABSTOP, id,
                              kMargin + kLabel, y, kEdit, 23);
            } else {
                control = add(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, id,
                              kMargin + kLabel, y, kEdit, 300);
                for (const std::wstring& item : field.items)
                    SendMessageW(control, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(item.c_str()));
                SendMessageW(control, CB_SETCURSEL, static_cast<WPARAM>(field.choice), 0);
            }
            y += kRow;
        }
        if (focus == nullptr)
            focus = control;
        ++id;
    }
    y += 6;
    const int width = 2 * kMargin + kLabel + kEdit;
    add(L"BUTTON", L"OK", BS_DEFPUSHBUTTON | WS_TABSTOP, IDOK, width - kMargin - 190, y, 90, 26);
    add(L"BUTTON", form.english ? L"Cancel" : L"\u30AD\u30E3\u30F3\u30BB\u30EB", WS_TABSTOP,
        IDCANCEL, width - kMargin - 90, y, 90, 26);
    RECT area{0, 0, px(width), px(y + 26 + kMargin)};
    AdjustWindowRectEx(&area, static_cast<DWORD>(GetWindowLongW(dialog, GWL_STYLE)), FALSE,
                       static_cast<DWORD>(GetWindowLongW(dialog, GWL_EXSTYLE)));
    RECT owner{};
    GetWindowRect(GetWindow(dialog, GW_OWNER) != nullptr ? GetWindow(dialog, GW_OWNER)
                                                         : GetDesktopWindow(),
                  &owner);
    const int w = area.right - area.left, h = area.bottom - area.top;
    SetWindowPos(dialog, nullptr, (owner.left + owner.right - w) / 2,
                 (owner.top + owner.bottom - h) / 2, w, h, SWP_NOZORDER);
    if (focus != nullptr) {
        SendMessageW(focus, EM_SETSEL, 0, -1);
        SetFocus(focus);
    }
}

INT_PTR CALLBACK FormProc(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_INITDIALOG) {
        SetWindowLongPtrW(dialog, DWLP_USER, lParam);
        Create(dialog, *reinterpret_cast<FormState*>(lParam));
        return FALSE;
    }
    if (message != WM_COMMAND || (LOWORD(wParam) != IDOK && LOWORD(wParam) != IDCANCEL))
        return FALSE;
    if (LOWORD(wParam) == IDOK) {
        auto& form = *reinterpret_cast<FormState*>(GetWindowLongPtrW(dialog, DWLP_USER));
        int id = kFirstField;
        for (FormField& field : *form.fields) {
            const HWND control = GetDlgItem(dialog, id++);
            if (field.kind == FormField::Kind::Text) {
                std::wstring text(static_cast<std::size_t>(GetWindowTextLengthW(control)) + 1,
                                  L'\0');
                text.resize(static_cast<std::size_t>(
                    GetWindowTextW(control, &text[0], static_cast<int>(text.size()))));
                field.text = text;
            } else if (field.kind == FormField::Kind::List) {
                field.choice = static_cast<int>(SendMessageW(control, CB_GETCURSEL, 0, 0));
            } else if (field.kind == FormField::Kind::Check) {
                field.choice = SendMessageW(control, BM_GETCHECK, 0, 0) == BST_CHECKED;
            }
        }
    }
    EndDialog(dialog, LOWORD(wParam));
    return TRUE;
}

} // namespace

bool AskForm(HWND owner, const wchar_t* title, std::vector<FormField>* fields, bool english) {
    struct {
        DLGTEMPLATE dialog;
        WORD menu, type, caption;
    } form{};
    form.dialog.style = WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME;
    form.dialog.cx = form.dialog.cy = 100;
    FormState state{title, fields, english};
    return DialogBoxIndirectParamW(GetModuleHandleW(nullptr), &form.dialog, owner, FormProc,
                                   reinterpret_cast<LPARAM>(&state)) == IDOK;
}

} // namespace mikudancestudio
