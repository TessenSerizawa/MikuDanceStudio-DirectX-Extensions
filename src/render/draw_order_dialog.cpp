// The window that edits the transparent-material sort of the selected model.
#include <Windows.h>
#include <d3d9.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include "draw_order_settings.hpp"
#include "mikudancestudio/d3d_wrapper.hpp"
#include "mikudancestudio/draw_order.hpp"
#include "mikudancestudio/load_guard.hpp"
#include "mikudancestudio/mmd_app.hpp"
#include "mikudancestudio/model.hpp"
#include "mme_host_api.h"

namespace mikudancestudio {
namespace {

enum : int { kIdSort = 100, kIdList, kIdRule, kIdClose };

struct OrderWindow {
    HWND window = nullptr;
    HWND title = nullptr, sort = nullptr, list = nullptr, rule = nullptr, status = nullptr;
    HFONT font = nullptr;
    MMDApp* app = nullptr;
    int slot = 0;
    mdl::ModelRecord* model = nullptr;
    std::wstring path;
    DrawOrderSettings settings;
    std::vector<std::wstring> names;
    bool english = false;
} g_order;

const wchar_t* Text(const wchar_t* english, const wchar_t* japanese) {
    return g_order.english ? english : japanese;
}

// The shown model may have been deleted (and its memory reused) meanwhile.
bool ModelStillThere() {
    return g_order.model != nullptr && g_order.app->ModelSlot(g_order.slot) == g_order.model &&
           g_order.path == g_order.model->path;
}

void __cdecl AddName(void* context, const wchar_t* name) {
    static_cast<std::vector<std::wstring>*>(context)->emplace_back(name != nullptr ? name : L"");
}

std::vector<int> Selection() {
    std::vector<int> selected(g_order.model->materialCount + 1);
    const int count = static_cast<int>(SendMessageW(g_order.list, LB_GETSELITEMS, selected.size(),
                                                    reinterpret_cast<LPARAM>(selected.data())));
    selected.resize(static_cast<std::size_t>((std::max)(count, 0)));
    return selected;
}

void Fill() {
    const std::vector<bool> transparent = TransparentMaterials(g_order.app->Renderer(), g_order.model);
    const int top = static_cast<int>(SendMessageW(g_order.list, LB_GETTOPINDEX, 0, 0));
    const std::vector<int> selected = Selection();
    SendMessageW(g_order.list, WM_SETREDRAW, FALSE, 0);
    SendMessageW(g_order.list, LB_RESETCONTENT, 0, 0);
    int sorted = 0;
    for (std::uint32_t i = 0; i < g_order.model->materialCount; ++i) {
        std::wstring line = std::to_wstring(i) + L": ";
        line += i < g_order.names.size() && !g_order.names[i].empty() ? g_order.names[i]
                                                                      : std::wstring(Text(L"material", L"\u6750\u8CEA"));
        if (transparent[i]) {
            line += Text(L"  [transparent]", L"  [\u900F\u660E]");
            ++sorted;
        }
        const MaterialRule rule = g_order.settings.Rule(static_cast<int>(i));
        if (rule != MaterialRule::Auto)
            line += rule == MaterialRule::Fixed ? Text(L"  (set: fixed)", L"  (\u6307\u5B9A: \u9806\u756A\u3092\u56FA\u5B9A)")
                                                : Text(L"  (set: transparent)", L"  (\u6307\u5B9A: \u900F\u660E)");
        SendMessageW(g_order.list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(line.c_str()));
    }
    for (const int index : selected)
        SendMessageW(g_order.list, LB_SETSEL, TRUE, index);
    SendMessageW(g_order.list, LB_SETTOPINDEX, static_cast<WPARAM>(top), 0);
    SendMessageW(g_order.list, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(g_order.list, nullptr, TRUE);

    std::wstring status;
    if (g_order.model->postLoadFlag2 != 0)
        status = Text(L"This model is drawn with additive blending, so it is not sorted.",
                      L"\u52A0\u7B97\u5408\u6210\u306E\u30E2\u30C7\u30EB\u306A\u306E\u3067\u3001\u4E26\u3079\u66FF\u3048\u307E\u305B\u3093\u3002");
    else if (!g_order.settings.sort)
        status = Text(L"Off: drawn in MMD's order.", L"\u30AA\u30D5: MMD \u3068\u540C\u3058\u9806\u756A\u3067\u63CF\u304D\u307E\u3059\u3002");
    else
        status = std::to_wstring(sorted) + Text(L" materials are sorted.", L" \u500B\u306E\u6750\u8CEA\u3092\u4E26\u3079\u66FF\u3048\u307E\u3059\u3002");
    SetWindowTextW(g_order.status, status.c_str());
}

void ApplyAndSave() {
    SetDrawOrder(g_order.model, g_order.settings);
    const bool saved = SaveDrawOrder(g_order.model, g_order.settings);
    Fill();
    if (!saved)
        SetWindowTextW(g_order.status, Text(L"The .draworder file next to the model could not be written.",
                                            L"\u30E2\u30C7\u30EB\u306E\u96A3\u306E .draworder \u30D5\u30A1\u30A4\u30EB\u3092\u4FDD\u5B58\u3067\u304D\u307E\u305B\u3093\u3067\u3057\u305F\u3002"));
    g_order.app->state.messageSeen = 1; // draw a frame
}

// Shows the model selected in the main window.
bool ShowSelectedModel() {
    MMDApp* app = g_order.app;
    mdl::ModelRecord* model = app->CameraMode() == 0 ? app->SelectedModel() : nullptr;
    if (model == nullptr || model->materials == nullptr)
        return false;
    g_order.slot = app->SelectedModelSlot();
    g_order.model = model;
    g_order.path = model->path;
    g_order.settings = DrawOrderOf(model);
    g_order.names.clear();
    MmeHostReadMaterialNames(model->path, g_order.english ? 1 : 0, AddName, &g_order.names);
    const wchar_t* file = wcsrchr(model->path, L'\\');
    SetWindowTextW(g_order.title, file != nullptr ? file + 1 : model->path);
    SendMessageW(g_order.sort, BM_SETCHECK, g_order.settings.sort ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(g_order.rule, CB_SETCURSEL, static_cast<WPARAM>(-1), 0);
    SendMessageW(g_order.list, LB_RESETCONTENT, 0, 0);
    Fill();
    return true;
}

void OnCommand(int id, int code) {
    if (id == kIdClose) {
        DestroyWindow(g_order.window);
        return;
    }
    const bool sort = id == kIdSort && code == BN_CLICKED;
    const bool list = id == kIdList && code == LBN_SELCHANGE;
    const bool rule = id == kIdRule && code == CBN_SELCHANGE;
    if (!sort && !list && !rule)
        return;
    if (!ModelStillThere()) {
        if (!ShowSelectedModel())
            DestroyWindow(g_order.window);
        return;
    }
    if (sort) {
        g_order.settings.sort = SendMessageW(g_order.sort, BM_GETCHECK, 0, 0) == BST_CHECKED;
        ApplyAndSave();
        return;
    }
    const std::vector<int> selected = Selection();
    if (list) {
        // Show the rule the selection has in common (nothing when mixed).
        int common = -2;
        for (const int index : selected) {
            const int item = static_cast<int>(g_order.settings.Rule(index));
            common = common == -2 || common == item ? item : -1;
        }
        SendMessageW(g_order.rule, CB_SETCURSEL, static_cast<WPARAM>((std::max)(common, -1)), 0);
        return;
    }
    const int item = static_cast<int>(SendMessageW(g_order.rule, CB_GETCURSEL, 0, 0));
    for (const int index : selected) {
        if (item <= 0)
            g_order.settings.materials.erase(index);
        else
            g_order.settings.materials[index] = item == 1 ? MaterialRule::Fixed : MaterialRule::Transparent;
    }
    ApplyAndSave();
}

LRESULT CALLBACK OrderProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_COMMAND:
        OnCommand(LOWORD(wParam), HIWORD(wParam));
        return 0;
    case WM_ACTIVATE:
        // Follow the model selected in the main window.
        if (LOWORD(wParam) != WA_INACTIVE && !LoadGuard::Active() && g_order.status != nullptr &&
            (!ModelStillThere() || g_order.app->SelectedModel() != g_order.model))
            ShowSelectedModel();
        break;
    case WM_CTLCOLORSTATIC:
        SetBkMode(reinterpret_cast<HDC>(wParam), TRANSPARENT);
        return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_BTNFACE));
    case WM_DESTROY:
        if (g_order.font != nullptr)
            DeleteObject(g_order.font);
        g_order = OrderWindow();
        return 0;
    default:
        break;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

} // namespace

void ShowDrawOrderDialog(MMDApp* app, HWND owner) {
    const bool english = app->EnglishUI() != 0;
    if (app->CameraMode() != 0 || app->SelectedModel() == nullptr) {
        MessageBoxW(owner, english ? L"Select a model first." : L"\u5148\u306B\u30E2\u30C7\u30EB\u3092\u9078\u629E\u3057\u3066\u304F\u3060\u3055\u3044\u3002", L"MikuDanceStudio",
                    MB_OK | MB_ICONINFORMATION);
        return;
    }
    if (g_order.window != nullptr) {
        ShowWindow(g_order.window, SW_SHOWNORMAL);
        SetForegroundWindow(g_order.window);
        return;
    }
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc = {sizeof(wc)};
        wc.lpfnWndProc = OrderProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
        wc.lpszClassName = L"MikuDanceStudioDrawOrder";
        registered = RegisterClassExW(&wc) != 0;
    }
    g_order.app = app;
    g_order.english = english;

    HDC dc = GetDC(owner);
    const int dpi = dc != nullptr ? GetDeviceCaps(dc, LOGPIXELSY) : 96;
    if (dc != nullptr)
        ReleaseDC(owner, dc);
    const auto px = [dpi](int value) { return MulDiv(value, dpi, 96); };

    RECT frame = {0, 0, px(420), px(440)};
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN;
    AdjustWindowRectEx(&frame, style, FALSE, WS_EX_TOOLWINDOW);
    g_order.window = CreateWindowExW(WS_EX_TOOLWINDOW, L"MikuDanceStudioDrawOrder",
                                     Text(L"Transparent draw order", L"\u900F\u660E\u6750\u8CEA\u306E\u63CF\u753B\u9806"), style, CW_USEDEFAULT,
                                     CW_USEDEFAULT, frame.right - frame.left, frame.bottom - frame.top, owner, nullptr,
                                     GetModuleHandleW(nullptr), nullptr);
    if (g_order.window == nullptr)
        return;
    NONCLIENTMETRICSW metrics = {sizeof(metrics)};
    if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0))
        g_order.font = CreateFontIndirectW(&metrics.lfMessageFont);

    const auto child = [&](const wchar_t* type, const wchar_t* text, DWORD childStyle, int id, int x, int y,
                           int width, int height) {
        HWND control = CreateWindowExW(wcscmp(type, L"LISTBOX") == 0 ? WS_EX_CLIENTEDGE : 0, type, text,
                                       WS_CHILD | WS_VISIBLE | childStyle, px(x), px(y), px(width), px(height),
                                       g_order.window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                       GetModuleHandleW(nullptr), nullptr);
        if (control != nullptr && g_order.font != nullptr)
            SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(g_order.font), FALSE);
        return control;
    };
    g_order.title = child(L"STATIC", L"", SS_ENDELLIPSIS, 0, 12, 10, 396, 20);
    g_order.sort = child(L"BUTTON", Text(L"Draw transparent materials last, far to near", L"\u900F\u660E\u306A\u6750\u8CEA\u3092\u6700\u5F8C\u306B\u3001\u5965\u304B\u3089\u9806\u306B\u63CF\u304F"),
                         BS_AUTOCHECKBOX | WS_TABSTOP, kIdSort, 12, 36, 396, 22);
    child(L"STATIC", Text(L"Materials (multiple selection)", L"\u6750\u8CEA (\u8907\u6570\u9078\u629E\u3067\u304D\u307E\u3059)"), 0, 0, 12, 66, 396, 20);
    g_order.list = child(L"LISTBOX", L"",
                         LBS_EXTENDEDSEL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_TABSTOP, kIdList, 12,
                         88, 396, 240);
    child(L"STATIC", Text(L"Selected materials", L"\u9078\u629E\u3057\u305F\u6750\u8CEA\u306E\u6271\u3044"), 0, 0, 12, 340, 130, 20);
    g_order.rule = child(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, kIdRule, 150, 336, 258, 200);
    g_order.status = child(L"STATIC", L"", 0, 0, 12, 370, 300, 40);
    child(L"BUTTON", Text(L"Close", L"\u9589\u3058\u308B"), BS_PUSHBUTTON | WS_TABSTOP, kIdClose, 318, 404, 90, 26);

    for (const wchar_t* text : {Text(L"Automatic", L"\u81EA\u52D5 (\u900F\u660E\u5EA6\u3067\u5224\u5B9A)"), Text(L"Keep in file order", L"\u9806\u756A\u3092\u56FA\u5B9A (\u4E26\u3079\u66FF\u3048\u306A\u3044)"),
                                Text(L"Treat as transparent", L"\u900F\u660E\u3068\u3057\u3066\u4E26\u3079\u66FF\u3048\u308B")})
        SendMessageW(g_order.rule, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text));
    if (!ShowSelectedModel()) {
        DestroyWindow(g_order.window);
        return;
    }
    ShowWindow(g_order.window, SW_SHOWNORMAL);
}

} // namespace mikudancestudio
