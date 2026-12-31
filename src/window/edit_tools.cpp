// See edit_tools.hpp.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

#include <cwchar>
#include <string>
#include <vector>

#include "mikudancestudio/edit_tools.hpp"
#include "mikudancestudio/key_correction.hpp"
#include "mikudancestudio/load_guard.hpp"
#include "mikudancestudio/mmd_app.hpp"
#include "mikudancestudio/model.hpp"
#include "mikudancestudio/model_tools.hpp"
#include "mikudancestudio/panel_controls.hpp"
#include "mikudancestudio/ported_funcs.hpp"
#include "mikudancestudio/surface_paste.hpp"

namespace mikudancestudio {
namespace {

enum : int {
    kConfirm = 100,
    kDiscard,
    kTarget,
    kCurve,
    kDistance,
    kClick,
    kFrom,
    kTo,
    kBake,
    kUndoBake,
    kNote,
};

struct Tools {
    HWND correction = nullptr, paste = nullptr;
    std::vector<int> targets; // model slots of the list
    bool waiting = false;     // for a click in the view
    const mdl::ModelRecord* bakedModel = nullptr;
    int bakedStep = -1;
};
Tools& State() {
    static Tools tools;
    return tools;
}

const wchar_t* Text(const wchar_t* japanese, const wchar_t* english) {
    return g_Block->EnglishUI() != 0 ? english : japanese;
}

HWND Add(HWND window, const wchar_t* type, const wchar_t* text, DWORD style, int id, int x, int y,
         int w, int h) {
    HDC dc = GetDC(window);
    const int dpi = GetDeviceCaps(dc, LOGPIXELSX);
    ReleaseDC(window, dc);
    const auto px = [dpi](int value) { return MulDiv(value, dpi, 96); };
    const HWND control =
        CreateWindowExW(wcscmp(type, L"EDIT") == 0 ? WS_EX_CLIENTEDGE : 0, type, text,
                        WS_CHILD | WS_VISIBLE | style, px(x), px(y), px(w), px(h), window,
                        reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), nullptr, nullptr);
    SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)),
                 TRUE);
    return control;
}

HWND Open(WNDPROC procedure, const wchar_t* name, const wchar_t* title, int width, int height) {
    WNDCLASSW type{};
    type.lpfnWndProc = procedure;
    type.hInstance = GetModuleHandleW(nullptr);
    type.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)); // IDC_ARROW
    type.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    type.lpszClassName = name;
    RegisterClassW(&type); // fails when it is registered already
    const HWND main = static_cast<HWND>(g_Block->Hwnd());
    HDC dc = GetDC(main);
    const int dpi = GetDeviceCaps(dc, LOGPIXELSX);
    ReleaseDC(main, dc);
    RECT owner, size{0, 0, MulDiv(width, dpi, 96), MulDiv(height, dpi, 96)};
    GetWindowRect(main, &owner);
    constexpr DWORD kStyle = WS_POPUP | WS_CAPTION | WS_SYSMENU;
    AdjustWindowRectEx(&size, kStyle, FALSE, WS_EX_TOOLWINDOW);
    const HWND window = CreateWindowExW(
        WS_EX_TOOLWINDOW, name, title, kStyle, owner.right - (size.right - size.left) - 40,
        owner.top + 120, size.right - size.left, size.bottom - size.top, main, nullptr,
        type.hInstance, nullptr);
    return window;
}

void Note(HWND window, const std::wstring& text) { SetDlgItemTextW(window, kNote, text.c_str()); }

int Number(HWND window, int id) {
    wchar_t text[32] = {};
    GetDlgItemTextW(window, id, text, 32);
    return _wtoi(text);
}

// ---- correction --------------------------------------------------------------------

LRESULT CALLBACK CorrectionProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    MMDApp* const app = g_Block;
    switch (message) {
    case WM_COMMAND:
        if (app == nullptr || app->PlaybackActive() != 0 || LoadGuard::Active())
            return 0;
        if (LOWORD(wParam) == kConfirm) {
            const int changed = key_correction::Apply(app);
            wchar_t text[128];
            if (changed > 0)
                swprintf_s(
                    text,
                    Text(
                        L"%d "
                        L"\u500B\u306E\u30AD\u30FC\u3092\u88DC\u6B63\u3057\u307E\u3057\u305F\u3002",
                        L"%d keys were changed."),
                    changed);
            else
                wcscpy_s(text, Text(L"\u9078\u629E\u30AD\u30FC\u306E\u3042\u308B\u30DC\u30FC\u30F3"
                                    L"\u306F\u52D5\u3044\u3066\u3044\u307E\u305B\u3093\u3002",
                                    L"No bone with selected keys was moved."));
            const int left = key_correction::Begin(app); // ready for the next one
            Note(window,
                 left > 0 ? std::wstring(text)
                          : std::wstring(text) + Text(L"\n\u30AD\u30FC\u304C\u9078\u629E\u3055"
                                                      L"\u308C\u3066\u3044\u307E\u305B\u3093\u3002",
                                                      L"\nNo keys are selected."));
        } else if (LOWORD(wParam) == kDiscard) {
            DestroyWindow(window);
        }
        return 0;
    case WM_CLOSE:
        DestroyWindow(window);
        return 0;
    case WM_DESTROY:
        if (app != nullptr && !LoadGuard::Active())
            key_correction::Cancel(app);
        State().correction = nullptr;
        return 0;
    default:
        return DefWindowProcW(window, message, wParam, lParam);
    }
}

// ---- paste --------------------------------------------------------------------------

void FillTargets(HWND window) {
    Tools& tools = State();
    MMDApp* const app = g_Block;
    const HWND list = GetDlgItem(window, kTarget);
    const LRESULT chosen = SendMessageW(list, CB_GETCURSEL, 0, 0);
    const int before = chosen >= 0 && static_cast<std::size_t>(chosen) < tools.targets.size()
                           ? tools.targets[static_cast<std::size_t>(chosen)]
                           : -1;
    tools.targets = ModelSlotsInOrder(app);
    SendMessageW(list, CB_RESETCONTENT, 0, 0);
    int select = -1, index = 0;
    for (const std::wstring& name : ModelNames(app, tools.targets)) {
        SendMessageW(list, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(name.c_str()));
        const int slot = tools.targets[static_cast<std::size_t>(index)];
        if (slot == before || (select < 0 && slot != app->SelectedModelSlot()))
            select = index;
        ++index;
    }
    SendMessageW(list, CB_SETCURSEL, static_cast<WPARAM>(select), 0);
}

surface_paste::Options PasteOptions(HWND window) {
    surface_paste::Options options;
    const LRESULT chosen = SendDlgItemMessageW(window, kTarget, CB_GETCURSEL, 0, 0);
    const auto& targets = State().targets;
    if (chosen >= 0 && static_cast<std::size_t>(chosen) < targets.size())
        options.target = targets[static_cast<std::size_t>(chosen)];
    options.followCurve = IsDlgButtonChecked(window, kCurve) == BST_CHECKED;
    wchar_t text[32] = {};
    GetDlgItemTextW(window, kDistance, text, 32);
    options.distance = static_cast<float>(_wtof(text));
    return options;
}

void BakePaste(HWND window) {
    MMDApp* const app = g_Block;
    const int first = Number(window, kFrom), last = Number(window, kTo);
    if (!surface_paste::Pasted(app)) {
        Note(window,
             Text(L"\u5148\u306B\u300C\u30AF\u30EA\u30C3\u30AF\u3067\u8CBC\u308A\u4ED8\u3051\u300D"
                  L"\u3067\u4F4D\u7F6E\u3092\u6C7A\u3081\u3066\u304F\u3060\u3055\u3044\u3002",
                  L"Paste the bone first."));
        return;
    }
    if (first < 0 || last < first || last - first > 100000) {
        Note(window, Text(L"\u958B\u59CB\u30FB\u7D42\u4E86\u30D5\u30EC\u30FC\u30E0\u3092\u78BA"
                          L"\u8A8D\u3057\u3066\u304F\u3060\u3055\u3044\u3002",
                          L"Check the frames."));
        return;
    }
    const HCURSOR arrow = SetCursor(LoadCursorW(nullptr, MAKEINTRESOURCEW(32514))); // IDC_WAIT
    int done = 0;
    const bool all = surface_paste::Bake(app, first, last, [&](int frame) {
        done = frame - first + 1;
        if (frame % 10 == 0) {
            wchar_t text[96];
            swprintf_s(
                text,
                Text(L"\u713C\u304D\u8FBC\u307F\u4E2D %d / %d\uFF08Esc \u3067\u4E2D\u6B62\uFF09",
                     L"Baking %d / %d (Esc stops)"),
                done, last - first + 1);
            Note(window, text);
            UpdateWindow(GetDlgItem(window, kNote));
        }
        return GetAsyncKeyState(VK_ESCAPE) >= 0;
    });
    SetCursor(arrow);
    State().bakedModel = app->SelectedModel();
    State().bakedStep = static_cast<int>(app->SelectedModel()->UndoCursor());
    wchar_t text[96];
    swprintf_s(
        text,
        all ? Text(
                  L"%d "
                  L"\u30D5\u30EC\u30FC\u30E0\u3092\u713C\u304D\u8FBC\u307F\u307E\u3057\u305F\u3002",
                  L"%d frames were baked.")
            : Text(L"%d \u30D5\u30EC\u30FC\u30E0\u3067\u4E2D\u6B62\u3057\u307E\u3057\u305F\u3002",
                   L"Stopped after %d frames."),
        done);
    Note(window, text);
}

LRESULT CALLBACK PasteProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    MMDApp* const app = g_Block;
    Tools& tools = State();
    switch (message) {
    case WM_COMMAND:
        if (app == nullptr || app->PlaybackActive() != 0 || LoadGuard::Active())
            return 0;
        switch (LOWORD(wParam)) {
        case kTarget:
            if (HIWORD(wParam) == CBN_DROPDOWN)
                FillTargets(window);
            break;
        case kClick:
            tools.waiting = !tools.waiting;
            Note(window, tools.waiting ? Text(L"3D "
                                              L"\u753B\u9762\u3067\u8CBC\u308A\u4ED8\u3051\u5148"
                                              L"\u306E\u8868\u9762\u3092\u30AF\u30EA\u30C3\u30AF"
                                              L"\u3057\u3066\u304F\u3060\u3055\u3044\u3002",
                                              L"Click the surface in the 3D view.")
                                       : L"");
            break;
        case kBake:
            BakePaste(window);
            break;
        case kUndoBake:
            if (tools.bakedModel != nullptr && app->CameraMode() == 0 &&
                app->SelectedModel() == tools.bakedModel &&
                static_cast<int>(tools.bakedModel->UndoCursor()) == tools.bakedStep) {
                SendMessageW(static_cast<HWND>(app->Hwnd()), WM_COMMAND, panel::kUndoButton,
                             reinterpret_cast<LPARAM>(
                                 GetDlgItem(static_cast<HWND>(app->Hwnd()), panel::kUndoButton)));
                tools.bakedModel = nullptr;
                Note(window, Text(L"\u713C\u304D\u8FBC\u307F\u3092\u5143\u306B\u623B\u3057\u307E"
                                  L"\u3057\u305F\u3002",
                                  L"The keys were taken back."));
            } else {
                Note(window, Text(L"\u5143\u306B\u623B\u305B\u308B\u713C\u304D\u8FBC\u307F\u306F"
                                  L"\u3042\u308A\u307E\u305B\u3093\u3002",
                                  L"There is nothing to undo."));
            }
            break;
        case kDiscard:
            DestroyWindow(window);
            break;
        default:
            break;
        }
        return 0;
    case WM_CLOSE:
        DestroyWindow(window);
        return 0;
    case WM_DESTROY:
        tools = {};
        return 0;
    default:
        return DefWindowProcW(window, message, wParam, lParam);
    }
}

} // namespace

void ShowKeyCorrection(MMDApp* app) {
    Tools& tools = State();
    if (tools.correction != nullptr)
        DestroyWindow(tools.correction);
    const int count = key_correction::Begin(app);
    if (count == 0) {
        MessageBoxW(
            static_cast<HWND>(app->Hwnd()),
            Text(L"\u30BF\u30A4\u30E0\u30E9\u30A4\u30F3\u3067\u3001\u30DC\u30FC\u30F3\u307E\u305F"
                 L"\u306F\u30AB\u30E1\u30E9\u306E\u30AD\u30FC\u3092\u9078\u3093\u3067\u304B\u3089"
                 L"\u4F7F\u3063\u3066\u304F\u3060\u3055\u3044\u3002",
                 L"Select bone or camera keys in the timeline first."),
            Text(L"\u9078\u629E\u30AD\u30FC\u306E\u88DC\u6B63", L"Correct the selected keys"),
            MB_OK | MB_ICONINFORMATION);
        return;
    }
    tools.correction =
        Open(CorrectionProc, L"MDSKeyCorrection",
             Text(L"\u9078\u629E\u30AD\u30FC\u306E\u88DC\u6B63", L"Correct the selected keys"), 330,
             120);
    wchar_t text[256];
    swprintf_s(
        text,
        app->CameraMode() != 0
            ? Text(L"\u9078\u629E\u4E2D\u306E\u30AD\u30FC: %d "
                   L"\u500B\n\u30AB\u30E1\u30E9\u306E\u4F4D\u7F6E\u30FB\u89D2\u5EA6\u30FB\u8DDD"
                   L"\u96E2\u30FB\u8996\u91CE\u89D2\u3092\u5909\u3048\u3066\u300C\u78BA\u5B9A\u300D"
                   L"\u3092\u62BC\u3059\u3068\u3001\u5DEE\u5206\u3092\u5168\u3066\u306E\u9078\u629E"
                   L"\u30AD\u30FC\u306B\u52A0\u3048\u307E\u3059\u3002",
                   L"Selected keys: %d\nChange the camera, then press Apply: the difference is "
                   L"added to every selected key.")
            : Text(L"\u9078\u629E\u4E2D\u306E\u30AD\u30FC: %d "
                   L"\u500B\n\u30DC\u30FC\u30F3\u3092\u52D5\u304B\u3057\u3066\u300C\u78BA\u5B9A"
                   L"\u300D\u3092\u62BC\u3059\u3068\u3001\u5DEE\u5206\u3092\u5168\u3066\u306E\u9078"
                   L"\u629E\u30AD\u30FC\u306B\u52A0\u3048\u307E\u3059\u3002",
                   L"Selected keys: %d\nMove the bones, then press Apply: the difference is added "
                   L"to every selected key."),
        count);
    Add(tools.correction, L"STATIC", text, SS_NOPREFIX, kNote, 12, 10, 306, 66);
    Add(tools.correction, L"BUTTON", Text(L"\u78BA\u5B9A", L"Apply"), 0, kConfirm, 110, 84, 96, 26);
    Add(tools.correction, L"BUTTON", Text(L"\u9589\u3058\u308B", L"Close"), 0, kDiscard, 214, 84,
        96, 26);
    ShowWindow(tools.correction, SW_SHOWNOACTIVATE);
}

void ShowSurfacePaste(MMDApp* app) {
    Tools& tools = State();
    if (tools.paste != nullptr) {
        SetForegroundWindow(tools.paste);
        return;
    }
    tools.paste = Open(PasteProc, L"MDSSurfacePaste",
                       Text(L"\u30DC\u30FC\u30F3\u3092\u8868\u9762\u306B\u8CBC\u308A\u4ED8\u3051",
                            L"Paste a bone onto a surface"),
                       340, 236);
    const HWND w = tools.paste;
    Add(w, L"STATIC", Text(L"\u8CBC\u308A\u4ED8\u3051\u5148", L"Onto"), 0, -1, 12, 14, 90, 18);
    Add(w, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, kTarget, 106, 10, 222, 300);
    Add(w, L"BUTTON",
        Text(L"\u66F2\u9762\u306B\u6CBF\u308F\u305B\u308B\uFF08\u5B50\u30DC\u30FC\u30F3\u3082\u8CBC"
             L"\u308A\u4ED8\u3051\u308B\uFF09",
             L"Follow the curve (child bones as well)"),
        BS_AUTOCHECKBOX, kCurve, 12, 40, 316, 20);
    Add(w, L"STATIC", Text(L"\u9762\u304B\u3089\u306E\u8DDD\u96E2", L"Distance"), 0, -1, 12, 70, 90,
        18);
    Add(w, L"EDIT", L"0", ES_AUTOHSCROLL, kDistance, 106, 66, 60, 22);
    Add(w, L"BUTTON",
        Text(L"\u30AF\u30EA\u30C3\u30AF\u3067\u8CBC\u308A\u4ED8\u3051", L"Paste by a click"), 0,
        kClick, 190, 64, 138, 26);
    Add(w, L"STATIC", Text(L"\u30D5\u30EC\u30FC\u30E0", L"Frames"), 0, -1, 12, 104, 90, 18);
    wchar_t number[16];
    swprintf_s(number, L"%d", app->CurrentFrame());
    Add(w, L"EDIT", number, ES_AUTOHSCROLL | ES_NUMBER, kFrom, 106, 100, 60, 22);
    Add(w, L"STATIC", L"\uFF5E", SS_CENTER, -1, 168, 104, 18, 18);
    swprintf_s(number, L"%d", static_cast<int>(app->LastRegisteredFrame()));
    Add(w, L"EDIT", number, ES_AUTOHSCROLL | ES_NUMBER, kTo, 188, 100, 60, 22);
    Add(w, L"BUTTON", Text(L"\u713C\u304D\u8FBC\u307F\u958B\u59CB", L"Bake"), 0, kBake, 12, 132,
        100, 26);
    Add(w, L"BUTTON",
        Text(L"\u713C\u304D\u8FBC\u307F\u3092\u5143\u306B\u623B\u3059", L"Undo the baking"), 0,
        kUndoBake, 118, 132, 130, 26);
    Add(w, L"BUTTON", Text(L"\u9589\u3058\u308B", L"Close"), 0, kDiscard, 254, 132, 74, 26);
    Add(w, L"STATIC",
        Text(L"\u8CBC\u308A\u4ED8\u3051\u308B\u30E2\u30C7\u30EB\u306E\u30DC\u30FC\u30F3\u3092\u9078"
             L"\u3073\u3001\u8CBC\u308A\u4ED8\u3051\u5148\u3092\u6C7A\u3081\u3066\u304F\u3060\u3055"
             L"\u3044\u3002",
             L"Select a bone of the model to paste, then choose the model it goes onto."),
        SS_NOPREFIX, kNote, 12, 168, 316, 60);
    FillTargets(w);
    ShowWindow(w, SW_SHOWNOACTIVATE);
}

bool EditToolsClick(MMDApp* app, const MSG& message) {
    Tools& tools = State();
    if (!tools.waiting || tools.paste == nullptr || message.message != WM_LBUTTONDOWN ||
        app == nullptr || LoadGuard::Active())
        return false;
    const HWND view = app->FloatingWindow() != nullptr ? static_cast<HWND>(app->FloatingWindow())
                                                       : static_cast<HWND>(app->Hwnd());
    if (message.hwnd != view)
        return false;
    const POINT at{static_cast<short>(LOWORD(message.lParam)),
                   static_cast<short>(HIWORD(message.lParam))};
    if (!PtInRect(&app->ViewportRect(), at))
        return false;
    tools.waiting = false;
    if (app->CameraMode() != 0 || app->SelectedModel() == nullptr ||
        app->SelectedModel()->selectedBone < 0) {
        Note(tools.paste, Text(L"\u8CBC\u308A\u4ED8\u3051\u308B\u30E2\u30C7\u30EB\u306E\u30DC\u30FC"
                               L"\u30F3\u3092\u9078\u3093\u3067\u304F\u3060\u3055\u3044\u3002",
                               L"Select a bone of the model to paste."));
        return true;
    }
    const bool done = surface_paste::PasteAt(app, PasteOptions(tools.paste), at.x, at.y);
    Note(
        tools.paste,
        done
            ? Text(L"\u8CBC\u308A\u4ED8\u3051\u307E\u3057\u305F\u3002\u4F53\u306E\u52D5\u304D\u306B"
                   L"\u5408\u308F\u305B\u308B\u306B\u306F\u300C\u713C\u304D\u8FBC\u307F\u958B\u59CB"
                   L"\u300D\u3092\u62BC\u3057\u3066\u304F\u3060\u3055\u3044\u3002",
                   L"Pasted. Press Bake to follow the movement.")
            : Text(
                  L"\u8CBC\u308A\u4ED8\u3051\u3089\u308C\u307E\u305B\u3093\u3067\u3057\u305F\u3002"
                  L"\u8CBC\u308A\u4ED8\u3051\u5148\u306E\u30E2\u30C7\u30EB\u306E\u4E0A\u3092\u30AF"
                  L"\u30EA\u30C3\u30AF\u3057\u3066\u304F\u3060\u3055\u3044\uFF08\u7269\u7406\u6F14"
                  L"\u7B97\u306E\u30DC\u30FC\u30F3\u306F\u5BFE\u8C61\u5916\u3067\u3059\uFF09\u3002",
                  L"Nothing was pasted. Click the target model (physics bones cannot be pasted)."));
    return true;
}

void CloseEditTools() {
    Tools& tools = State();
    if (tools.correction != nullptr)
        DestroyWindow(tools.correction);
    if (tools.paste != nullptr)
        DestroyWindow(tools.paste);
}

} // namespace mikudancestudio
