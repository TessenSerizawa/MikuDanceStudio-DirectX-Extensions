// Settings of the compute pre-tessellation: "<model file>.tess" next to the
// model, and the window that edits it.
//
//   method=pn          # or flat
//   model=3            # factor of every material, 1 = off
//   material.5=1       # factor of one material (the effect's Subset index)
#include <Windows.h>
#include <d3d9.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "mikudancestudio/d3d9rhi/d3d9rhi.hpp"
#include "mikudancestudio/d3d_wrapper.hpp"
#include "mikudancestudio/mmd_app.hpp"
#include "mikudancestudio/model_layout.hpp"
#include "mikudancestudio/pretess_settings.hpp"
#include "mikudancestudio/render_backend.hpp"
#include "mikudancestudio/subrecord_layout.hpp"
#include "mme_host_api.h"

namespace mikudancestudio {
namespace {

constexpr int kMaxFactor = 8;

struct TessSettings {
    bool pn = true;
    int model = 1;
    std::map<int, int> materials; // overrides of the model factor

    int Factor(int material) const {
        const auto found = materials.find(material);
        return found == materials.end() ? model : found->second;
    }
    bool Default() const { return model == 1 && materials.empty(); }
};

std::wstring SettingsPath(const mdl::ModelRecord* model) {
    return std::wstring(model->path, wcsnlen(model->path, 256)) + L".tess";
}

bool LoadSettings(const mdl::ModelRecord* model, TessSettings* settings) {
    FILE* file = nullptr;
    if (_wfopen_s(&file, SettingsPath(model).c_str(), L"rb") != 0 || file == nullptr)
        return false;
    char line[128];
    while (std::fgets(line, sizeof(line), file) != nullptr) {
        char* equals = std::strchr(line, '=');
        if (line[0] == '#' || equals == nullptr)
            continue;
        const std::string key(line, equals);
        const char* value = equals + 1;
        const int factor = std::clamp(std::atoi(value), 1, kMaxFactor);
        if (key == "method")
            settings->pn = std::strncmp(value, "flat", 4) != 0;
        else if (key == "model")
            settings->model = factor;
        else if (key.compare(0, 9, "material.") == 0)
            settings->materials[std::atoi(key.c_str() + 9)] = factor;
    }
    std::fclose(file);
    return true;
}

bool SaveSettings(const mdl::ModelRecord* model, const TessSettings& settings) {
    const std::wstring path = SettingsPath(model);
    if (settings.Default())
        return DeleteFileW(path.c_str()) != 0 || GetLastError() == ERROR_FILE_NOT_FOUND;
    FILE* file = nullptr;
    if (_wfopen_s(&file, path.c_str(), L"wb") != 0 || file == nullptr)
        return false;
    std::fprintf(file, "# MikuDanceStudio tessellation\r\nmethod=%s\r\nmodel=%d\r\n",
                 settings.pn ? "pn" : "flat", settings.model);
    for (const auto& material : settings.materials)
        std::fprintf(file, "material.%d=%d\r\n", material.first, material.second);
    return std::fclose(file) == 0;
}

// False when the device cannot take it (native DirectX 9, or too many vertices).
bool Apply(D3DRenderer* renderer, mdl::ModelRecord* model, const TessSettings& settings) {
    if (renderer == nullptr || renderer->device == nullptr || model == nullptr || model->materials == nullptr)
        return false;
    std::vector<d3d9rhi::PreTessellationRange> ranges(model->materialCount);
    UINT start = 0;
    for (std::uint32_t i = 0; i < model->materialCount; ++i) {
        ranges[i].startIndex = start;
        ranges[i].indexCount = static_cast<UINT>(model->materials[i].faceVertexCount);
        ranges[i].factor = static_cast<UINT>(settings.Factor(static_cast<int>(i)));
        start += ranges[i].indexCount;
    }
    return d3d9rhi::SetPreTessellation(renderer->device, model->indexBuffer, model->vertexBuffer,
                                       model->vertexBuffer2, model->vertexCount, ranges.data(),
                                       ranges.size(), settings.pn);
}

// ---- window ------------------------------------------------------------------

enum : int { kIdMethod = 100, kIdModel, kIdList, kIdMaterial, kIdClose };

struct TessWindow {
    HWND window = nullptr;
    HWND method = nullptr, modelFactor = nullptr, list = nullptr, materialFactor = nullptr, status = nullptr;
    HWND title = nullptr;
    HFONT font = nullptr;
    MMDApp* app = nullptr;
    int slot = 0;
    mdl::ModelRecord* model = nullptr;
    std::wstring path;
    TessSettings settings;
    std::vector<std::wstring> names;
    bool english = false;
} g_tess;

const wchar_t* Text(const wchar_t* english, const wchar_t* japanese) {
    return g_tess.english ? english : japanese;
}

// The shown model may have been deleted (and its memory reused) meanwhile.
bool ModelStillThere() {
    return g_tess.model != nullptr && g_tess.app->ModelSlot(g_tess.slot) == g_tess.model &&
           g_tess.path == g_tess.model->path;
}

std::wstring FactorText(int factor) {
    if (factor <= 1)
        return Text(L"1 (off)", L"1 (\u5206\u5272\u3057\u306A\u3044)");
    return std::to_wstring(factor);
}

void __cdecl AddName(void* context, const wchar_t* name) {
    static_cast<std::vector<std::wstring>*>(context)->emplace_back(name != nullptr ? name : L"");
}

std::wstring MaterialLine(int index) {
    std::wstring line = std::to_wstring(index) + L": ";
    if (index < static_cast<int>(g_tess.names.size()) && !g_tess.names[index].empty())
        line += g_tess.names[index];
    else
        line += Text(L"material", L"\u6750\u8CEA");
    const auto found = g_tess.settings.materials.find(index);
    if (found != g_tess.settings.materials.end())
        line += L"  [" + FactorText(found->second) + L"]";
    line += L"  (" + std::to_wstring(g_tess.model->materials[index].faceVertexCount / 3) +
            Text(L" triangles)", L" \u9762)");
    return line;
}

void FillList() {
    const int top = static_cast<int>(SendMessageW(g_tess.list, LB_GETTOPINDEX, 0, 0));
    std::vector<int> selected(g_tess.model->materialCount + 1);
    const int count = static_cast<int>(SendMessageW(g_tess.list, LB_GETSELITEMS, selected.size(),
                                                    reinterpret_cast<LPARAM>(selected.data())));
    SendMessageW(g_tess.list, WM_SETREDRAW, FALSE, 0);
    SendMessageW(g_tess.list, LB_RESETCONTENT, 0, 0);
    for (std::uint32_t i = 0; i < g_tess.model->materialCount; ++i)
        SendMessageW(g_tess.list, LB_ADDSTRING, 0,
                     reinterpret_cast<LPARAM>(MaterialLine(static_cast<int>(i)).c_str()));
    for (int i = 0; i < count; ++i)
        SendMessageW(g_tess.list, LB_SETSEL, TRUE, selected[i]);
    SendMessageW(g_tess.list, LB_SETTOPINDEX, top, 0);
    SendMessageW(g_tess.list, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(g_tess.list, nullptr, TRUE);
}

void ApplyAndReport(bool save) {
    std::uint64_t before = 0, after = 0;
    for (std::uint32_t i = 0; i < g_tess.model->materialCount; ++i) {
        const std::uint64_t triangles = static_cast<std::uint32_t>(g_tess.model->materials[i].faceVertexCount) / 3;
        const std::uint64_t factor = g_tess.settings.Factor(static_cast<int>(i));
        before += triangles;
        after += triangles * factor * factor;
    }
    const bool applied = Apply(g_tess.app->Renderer(), g_tess.model, g_tess.settings);
    std::wstring status = std::wstring(Text(L"Triangles: ", L"\u4E09\u89D2\u5F62\u6570: ")) +
                          std::to_wstring(before) + L" \u2192 " + std::to_wstring(applied ? after : before);
    const RenderBackend backend = ActiveRenderBackend();
    if (backend != RenderBackend::D3D11 && backend != RenderBackend::D3D12)
        status += Text(L"\nWorks with DirectX 11 / 12 only (File > renderer).",
                       L"\nDirectX 11 / 12 \u306E\u3068\u304D\u3060\u3051\u6709\u52B9\u3067\u3059 (\u30D5\u30A1\u30A4\u30EB > \u63CF\u753BAPI)\u3002");
    else if (!applied)
        status += Text(L"\nToo many vertices for these factors. Lower them.",
                       L"\n\u9802\u70B9\u6570\u304C\u591A\u3059\u304E\u307E\u3059\u3002\u5206\u5272\u6570\u3092\u4E0B\u3052\u3066\u304F\u3060\u3055\u3044\u3002");
    if (save && !SaveSettings(g_tess.model, g_tess.settings))
        status += Text(L"\nThe .tess file next to the model could not be written.",
                       L"\n\u30E2\u30C7\u30EB\u306E\u96A3\u306E .tess \u30D5\u30A1\u30A4\u30EB\u3092\u4FDD\u5B58\u3067\u304D\u307E\u305B\u3093\u3067\u3057\u305F\u3002");
    SetWindowTextW(g_tess.status, status.c_str());
    g_tess.app->state.messageSeen = 1; // draw a frame
}

// Shows the model selected in the main window.
bool ShowSelectedModel() {
    MMDApp* app = g_tess.app;
    mdl::ModelRecord* model = app->CameraMode() == 0 ? app->SelectedModel() : nullptr;
    if (model == nullptr || model->materials == nullptr)
        return false;
    g_tess.slot = app->SelectedModelSlot();
    g_tess.model = model;
    g_tess.path = model->path;
    g_tess.settings = TessSettings();
    LoadSettings(model, &g_tess.settings);
    g_tess.names.clear();
    MmeHostReadMaterialNames(model->path, g_tess.english ? 1 : 0, AddName, &g_tess.names);
    const wchar_t* file = wcsrchr(model->path, L'\\');
    SetWindowTextW(g_tess.title, file != nullptr ? file + 1 : model->path);
    SendMessageW(g_tess.method, CB_SETCURSEL, g_tess.settings.pn ? 0 : 1, 0);
    SendMessageW(g_tess.modelFactor, CB_SETCURSEL, g_tess.settings.model - 1, 0);
    SendMessageW(g_tess.materialFactor, CB_SETCURSEL, static_cast<WPARAM>(-1), 0);
    SendMessageW(g_tess.list, LB_SETSEL, FALSE, -1);
    FillList();
    ApplyAndReport(false);
    return true;
}

void OnCommand(int id, int code) {
    if (id == kIdClose) {
        DestroyWindow(g_tess.window);
        return;
    }
    const bool combo = code == CBN_SELCHANGE;
    const bool list = id == kIdList && code == LBN_SELCHANGE;
    if (!combo && !list)
        return;
    if (!ModelStillThere()) {
        if (!ShowSelectedModel())
            DestroyWindow(g_tess.window);
        return;
    }
    std::vector<int> selected(g_tess.model->materialCount + 1);
    int count = static_cast<int>(SendMessageW(g_tess.list, LB_GETSELITEMS, selected.size(),
                                              reinterpret_cast<LPARAM>(selected.data())));
    count = (std::max)(count, 0);
    if (list) {
        // Show the factor the selection has in common (nothing when mixed).
        int common = -2;
        for (int i = 0; i < count; ++i) {
            const auto found = g_tess.settings.materials.find(selected[i]);
            const int item = found == g_tess.settings.materials.end() ? 0 : found->second;
            common = common == -2 || common == item ? item : -1;
        }
        SendMessageW(g_tess.materialFactor, CB_SETCURSEL, static_cast<WPARAM>((std::max)(common, -1)), 0);
        return;
    }
    if (id == kIdMethod) {
        g_tess.settings.pn = SendMessageW(g_tess.method, CB_GETCURSEL, 0, 0) == 0;
    } else if (id == kIdModel) {
        g_tess.settings.model = 1 + static_cast<int>(SendMessageW(g_tess.modelFactor, CB_GETCURSEL, 0, 0));
    } else if (id == kIdMaterial) {
        const int item = static_cast<int>(SendMessageW(g_tess.materialFactor, CB_GETCURSEL, 0, 0));
        for (int i = 0; i < count; ++i) {
            if (item <= 0)
                g_tess.settings.materials.erase(selected[i]);
            else
                g_tess.settings.materials[selected[i]] = item;
        }
    }
    FillList();
    ApplyAndReport(true);
}

LRESULT CALLBACK TessProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_COMMAND:
        OnCommand(LOWORD(wParam), HIWORD(wParam));
        return 0;
    case WM_ACTIVATE:
        // Follow the model selected in the main window.
        if (LOWORD(wParam) != WA_INACTIVE && g_tess.status != nullptr &&
            (!ModelStillThere() || g_tess.app->SelectedModel() != g_tess.model))
            ShowSelectedModel();
        break;
    case WM_CTLCOLORSTATIC:
        SetBkMode(reinterpret_cast<HDC>(wParam), TRANSPARENT);
        return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_BTNFACE));
    case WM_DESTROY:
        if (g_tess.font != nullptr)
            DeleteObject(g_tess.font);
        g_tess = TessWindow();
        return 0;
    default:
        break;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

} // namespace

void ApplyModelPreTessellation(D3DRenderer* renderer, mdl::ModelRecord* model) {
    TessSettings settings;
    if (model != nullptr && LoadSettings(model, &settings) && !settings.Default())
        Apply(renderer, model, settings);
}

void ShowPreTessellationDialog(MMDApp* app, HWND owner) {
    const bool english = app->EnglishUI() != 0;
    if (app->CameraMode() != 0 || app->SelectedModel() == nullptr) {
        MessageBoxW(owner, english ? L"Select a model first." : L"\u5148\u306B\u30E2\u30C7\u30EB\u3092\u9078\u629E\u3057\u3066\u304F\u3060\u3055\u3044\u3002",
                    L"MikuDanceStudio", MB_OK | MB_ICONINFORMATION);
        return;
    }
    if (g_tess.window != nullptr) {
        ShowWindow(g_tess.window, SW_SHOWNORMAL);
        SetForegroundWindow(g_tess.window);
        return;
    }
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc = {sizeof(wc)};
        wc.lpfnWndProc = TessProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
        wc.lpszClassName = L"MikuDanceStudioTessellation";
        registered = RegisterClassExW(&wc) != 0;
    }
    g_tess.app = app;
    g_tess.english = english;

    HDC dc = GetDC(owner);
    const int dpi = dc != nullptr ? GetDeviceCaps(dc, LOGPIXELSY) : 96;
    if (dc != nullptr)
        ReleaseDC(owner, dc);
    const auto px = [dpi](int value) { return MulDiv(value, dpi, 96); };

    constexpr int kWidth = 420, kHeight = 480;
    RECT frame = {0, 0, px(kWidth), px(kHeight)};
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN;
    AdjustWindowRectEx(&frame, style, FALSE, WS_EX_TOOLWINDOW);
    g_tess.window = CreateWindowExW(WS_EX_TOOLWINDOW, L"MikuDanceStudioTessellation",
                                    Text(L"Tessellation", L"\u30C6\u30C3\u30BB\u30EC\u30FC\u30B7\u30E7\u30F3"), style,
                                    CW_USEDEFAULT, CW_USEDEFAULT, frame.right - frame.left,
                                    frame.bottom - frame.top, owner, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (g_tess.window == nullptr)
        return;
    NONCLIENTMETRICSW metrics = {sizeof(metrics)};
    if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0))
        g_tess.font = CreateFontIndirectW(&metrics.lfMessageFont);

    const auto child = [&](const wchar_t* type, const wchar_t* text, DWORD childStyle, int id, int x, int y,
                           int width, int height) {
        HWND control = CreateWindowExW(wcscmp(type, L"LISTBOX") == 0 ? WS_EX_CLIENTEDGE : 0, type, text,
                                       WS_CHILD | WS_VISIBLE | childStyle, px(x), px(y), px(width), px(height),
                                       g_tess.window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                       GetModuleHandleW(nullptr), nullptr);
        if (control != nullptr && g_tess.font != nullptr)
            SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(g_tess.font), FALSE);
        return control;
    };
    const DWORD combo = CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL;
    g_tess.title = child(L"STATIC", L"", SS_ENDELLIPSIS, 0, 12, 10, 396, 20);
    child(L"STATIC", Text(L"Method", L"\u5206\u5272\u65B9\u6CD5"), 0, 0, 12, 40, 150, 20);
    g_tess.method = child(L"COMBOBOX", L"", combo, kIdMethod, 170, 36, 238, 200);
    child(L"STATIC", Text(L"Factor of the model", L"\u30E2\u30C7\u30EB\u5168\u4F53\u306E\u5206\u5272\u6570"), 0, 0, 12, 70, 150, 20);
    g_tess.modelFactor = child(L"COMBOBOX", L"", combo, kIdModel, 170, 66, 238, 300);
    child(L"STATIC", Text(L"Materials (multiple selection)", L"\u6750\u8CEA (\u8907\u6570\u9078\u629E\u3067\u304D\u307E\u3059)"), 0, 0, 12, 100, 396, 20);
    g_tess.list = child(L"LISTBOX", L"", LBS_EXTENDEDSEL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_TABSTOP,
                        kIdList, 12, 122, 396, 240);
    child(L"STATIC", Text(L"Factor of the selection", L"\u9078\u629E\u3057\u305F\u6750\u8CEA\u306E\u5206\u5272\u6570"), 0, 0, 12, 374, 150, 20);
    g_tess.materialFactor = child(L"COMBOBOX", L"", combo, kIdMaterial, 170, 370, 238, 300);
    g_tess.status = child(L"STATIC", L"", 0, 0, 12, 402, 396, 40);
    child(L"BUTTON", Text(L"Close", L"\u9589\u3058\u308B"), BS_PUSHBUTTON | WS_TABSTOP, kIdClose, 318, 446, 90, 26);

    SendMessageW(g_tess.method, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(Text(L"PN triangles (rounded)", L"PN triangles (\u4E38\u3081\u308B)")));
    SendMessageW(g_tess.method, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(Text(L"Flat subdivision", L"\u5E73\u9762\u5206\u5272")));
    SendMessageW(g_tess.materialFactor, CB_ADDSTRING, 0,
                 reinterpret_cast<LPARAM>(Text(L"Same as the model", L"\u30E2\u30C7\u30EB\u306B\u5408\u308F\u305B\u308B")));
    for (int factor = 1; factor <= kMaxFactor; ++factor) {
        const std::wstring text = FactorText(factor);
        SendMessageW(g_tess.modelFactor, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text.c_str()));
        SendMessageW(g_tess.materialFactor, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text.c_str()));
    }
    if (!ShowSelectedModel()) {
        DestroyWindow(g_tess.window);
        return;
    }
    ShowWindow(g_tess.window, SW_SHOWNORMAL);
}

} // namespace mikudancestudio
