// Draw order of the models and accessories: sorts them by what they are, and puts
// new ones in their place.  It sets MMD's own order (the one the "draw order"
// dialogs edit), so it is saved in the .pmm and works in MMD too.
#include <Windows.h>
#include <d3d9.h>
#include <d3dx9.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cwctype>
#include <string>
#include <vector>

#include "draw_order_settings.hpp"
#include "mikudancestudio/accessory_layout.hpp"
#include "mikudancestudio/d3d_wrapper.hpp"
#include "mikudancestudio/load_guard.hpp"
#include "mikudancestudio/mmd_app.hpp"
#include "mikudancestudio/model.hpp"
#include "mikudancestudio/panel_controls.hpp"
#include "mikudancestudio/ported_funcs.hpp"
#include "mikudancestudio/render_backend.hpp"
#include "mikudancestudio/scene_order.hpp"
#include "mme_host_api.h"
#include "scene_order_plan.hpp"

namespace mikudancestudio {
namespace {

using scene_order::Kind;
using scene_order::Object;
using scene_order::Order;

std::wstring FileName(const wchar_t* path) {
    const std::wstring text(path, wcsnlen(path, 256));
    const std::size_t slash = text.find_last_of(L"\\/");
    return slash == std::wstring::npos ? text : text.substr(slash + 1);
}

void ReadName(std::wstring name, scene_order::Traits* traits) {
    std::transform(name.begin(), name.end(), name.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    const auto has = [&name](const wchar_t* part) { return name.find(part) != std::wstring::npos; };
    traits->skyName = has(L"sky") || has(L"\u30B9\u30AB\u30A4") || has(L"\u7A7A") || has(L"\u5929\u7403");
    traits->stageName = has(L"stage") || has(L"\u30B9\u30C6\u30FC\u30B8");
}

class ExtentOf {
public:
    void Add(const float* p) {
        if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2]))
            return;
        for (int c = 0; c < 3; ++c) {
            extent_.low[c] = empty_ ? p[c] : (std::min)(extent_.low[c], p[c]);
            extent_.high[c] = empty_ ? p[c] : (std::max)(extent_.high[c], p[c]);
        }
        empty_ = false;
    }
    scene_order::Extent Scaled(float scale) const {
        scene_order::Extent result = extent_;
        for (int c = 0; c < 3; ++c) {
            result.low[c] *= scale;
            result.high[c] *= scale;
        }
        return result;
    }

private:
    scene_order::Extent extent_{};
    bool empty_ = true;
};

void ReadEffect(const void* object, scene_order::Traits* traits) {
    int scene = 0, particle = 0;
    if (MmeHostObjectEffect(reinterpret_cast<std::uintptr_t>(object), &scene, &particle) != 0) {
        traits->sceneEffect = scene != 0;
        traits->particle = particle != 0;
    }
}

const mdl::AccessoryRecord* SelectedAccessory(MMDApp* app) {
    const int slot = app->SelectedAccessorySlot();
    return slot < mdl::kAccessorySlotCount ? app->AccessorySlot(slot) : nullptr;
}

Kind KindOf(MMDApp* app, const mdl::ModelRecord* model) {
    scene_order::Traits traits;
    ReadEffect(model, &traits);
    traits.particle = traits.particle || model->additiveBlend != 0; // additive blending
    ReadName(FileName(model->path), &traits);
    traits.translucent = TranslucentShare(app->Renderer(), model);
    ExtentOf extent;
    const bool pmx = model->physicsMode == 2;
    if (pmx ? model->pmxVertices != nullptr : model->rawVertices != nullptr)
        for (std::uint32_t i = 0; i < model->vertexCount; ++i)
            extent.Add(pmx ? model->pmxVertices[i].position : model->rawVertices[i].position);
    traits.extent = extent.Scaled(1.0f);
    return scene_order::Classify(traits);
}

AccessoryMesh ReadMesh(ID3DXMesh* mesh) {
    AccessoryMesh result;
    if (mesh == nullptr || mesh->GetNumBytesPerVertex() != sizeof(AccessoryMesh::Vertex))
        return result;
    void* data = nullptr;
    DWORD* attributes = nullptr;
    if (SUCCEEDED(mesh->LockVertexBuffer(D3DLOCK_READONLY, &data))) {
        const auto* vertices = static_cast<const AccessoryMesh::Vertex*>(data);
        result.vertices.assign(vertices, vertices + mesh->GetNumVertices());
        mesh->UnlockVertexBuffer();
    }
    const std::size_t faces = mesh->GetNumFaces();
    if (SUCCEEDED(mesh->LockIndexBuffer(D3DLOCK_READONLY, &data))) {
        if ((mesh->GetOptions() & 1) != 0) // D3DXMESH_32BIT
            result.indices.assign(static_cast<const DWORD*>(data), static_cast<const DWORD*>(data) + faces * 3);
        else
            result.indices.assign(static_cast<const WORD*>(data), static_cast<const WORD*>(data) + faces * 3);
        mesh->UnlockIndexBuffer();
    }
    if (result.indices.size() == faces * 3 && SUCCEEDED(mesh->LockAttributeBuffer(D3DLOCK_READONLY, &attributes))) {
        result.materials.assign(attributes, attributes + faces);
        mesh->UnlockAttributeBuffer();
    }
    return result;
}

Kind KindOf(MMDApp* app, const mdl::AccessoryRecord* accessory) {
    scene_order::Traits traits;
    ReadEffect(accessory, &traits);
    traits.particle = traits.particle || accessory->additiveBlend != 0;
    ReadName(FileName(accessory->sourcePath), &traits);
    const AccessoryMesh mesh = ReadMesh(accessory->mesh);
    traits.translucent = TranslucentShare(app->Renderer(), accessory, mesh);
    ExtentOf extent;
    for (const AccessoryMesh::Vertex& vertex : mesh.vertices)
        extent.Add(vertex.position);
    traits.extent = extent.Scaled(std::fabs(accessory->scale) * 10.0f); // see AccessoryPlacement
    return scene_order::Classify(traits);
}

// The slots in the order MMD draws them.
std::vector<int> CurrentSlots(MMDApp* app, bool models) {
    std::vector<int> slots;
    const int count = models ? kModelSlotCount : mdl::kAccessorySlotCount;
    for (int slot = 0; slot < count; ++slot)
        if (models ? app->ModelSlot(slot) != nullptr : app->AccessorySlot(slot) != nullptr)
            slots.push_back(slot);
    std::stable_sort(slots.begin(), slots.end(), [&](int a, int b) {
        return models ? app->ModelSlot(a)->comboSelIndex < app->ModelSlot(b)->comboSelIndex
                      : app->AccessorySlot(a)->order < app->AccessorySlot(b)->order;
    });
    return slots;
}

int Split(MMDApp* app, std::size_t accessories) {
    return (std::max)(0, (std::min)(app->AccessoryRenderSplitOrder(), static_cast<std::int32_t>(accessories)));
}

Order CurrentOrder(MMDApp* app) {
    Order order;
    for (const int slot : CurrentSlots(app, true))
        order.models.push_back({slot, KindOf(app, app->ModelSlot(slot))});
    for (const int slot : CurrentSlots(app, false))
        order.accessories.push_back({slot, KindOf(app, app->AccessorySlot(slot))});
    order.split = Split(app, order.accessories.size());
    return order;
}

bool SameOrder(MMDApp* app, const Order& order) {
    return order.Slots(true) == CurrentSlots(app, true) && order.Slots(false) == CurrentSlots(app, false) &&
           (order.accessories.empty() || order.split == Split(app, order.accessories.size()));
}

// Lists the models in the three combo boxes again.  Unlike MMD's dialog this keeps
// the mode and the selected model.
void RefillModelCombos(MMDApp* app, const std::vector<int>& slots) {
    HWND main = app->state.hwnd;
    const bool cameraMode = app->CameraMode() != 0;
    for (const int id : {panel::kMainComboModel, panel::kMainComboGround, panel::kMainComboNormal}) {
        HWND combo = GetDlgItem(main, id);
        while (SendMessageA(combo, CB_GETCOUNT, 0, 0) > 1) // the first entry is no model
            if (SendMessageA(combo, CB_DELETESTRING, 1, 0) == CB_ERR)
                break;
        for (const int slot : slots) {
            const mdl::ModelRecord* model = app->ModelSlot(slot);
            SendMessageA(combo, CB_ADDSTRING, 0,
                         reinterpret_cast<LPARAM>(app->EnglishUI() != 0 ? model->nameEn : model->name));
        }
    }
    const mdl::ModelRecord* selected = cameraMode ? nullptr : app->SelectedModel();
    const int selection = selected != nullptr ? selected->comboSelIndex : 0;
    SendMessageA(GetDlgItem(main, panel::kMainComboModel), CB_SETCURSEL, selection, 0);
    if (selected != nullptr)
        app->state.mainModelComboSelection = selection;
    const int parent = app->CameraParentModel();
    const mdl::ModelRecord* followed = parent >= 0 && parent < kModelSlotCount ? app->ModelSlot(parent) : nullptr;
    SendMessageA(GetDlgItem(main, panel::kMainComboNormal), CB_SETCURSEL,
                 followed != nullptr ? followed->comboSelIndex : 0, 0);
    const mdl::AccessoryRecord* accessory = SelectedAccessory(app);
    const mdl::ModelRecord* carrier = accessory != nullptr && accessory->parentModel >= 0
                                          ? app->ModelSlot(accessory->parentModel)
                                          : nullptr;
    SendMessageA(GetDlgItem(main, panel::kMainComboGround), CB_SETCURSEL,
                 carrier != nullptr ? carrier->comboSelIndex : 0, 0);
}

void RefillAccessoryCombos(MMDApp* app, const std::vector<int>& slots) {
    HWND main = app->state.hwnd;
    HWND combo = GetDlgItem(main, panel::kAccessoryCombo);
    HWND scope = GetDlgItem(main, panel::kRegisterScopeCombo);
    // In camera mode this one holds camera, light, shadow, gravity, accessories.
    constexpr int kFixed = 4;
    const bool scopeToo = app->CameraMode() != 0 &&
                          SendMessageA(scope, CB_GETCOUNT, 0, 0) == kFixed + static_cast<LRESULT>(slots.size());
    const LRESULT scopeRow = SendMessageA(scope, CB_GETCURSEL, 0, 0);
    std::string scopeName;
    if (scopeToo && scopeRow >= kFixed) {
        char text[256] = {};
        SendMessageA(scope, CB_GETLBTEXT, static_cast<WPARAM>(scopeRow), reinterpret_cast<LPARAM>(text));
        scopeName = text;
    }
    SendMessageA(combo, CB_RESETCONTENT, 0, 0);
    if (scopeToo)
        while (SendMessageA(scope, CB_GETCOUNT, 0, 0) > kFixed)
            if (SendMessageA(scope, CB_DELETESTRING, kFixed, 0) == CB_ERR)
                break;
    LRESULT scopeSelection = scopeRow < kFixed ? scopeRow : kFixed;
    for (std::size_t i = 0; i < slots.size(); ++i) {
        const mdl::AccessoryRecord* accessory = app->AccessorySlot(slots[i]);
        SendMessageA(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(accessory->name));
        if (!scopeToo)
            continue;
        SendMessageA(scope, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(accessory->name));
        if (!scopeName.empty() && scopeName == accessory->name)
            scopeSelection = kFixed + static_cast<LRESULT>(i);
    }
    if (scopeToo)
        SendMessageA(scope, CB_SETCURSEL, static_cast<WPARAM>(scopeSelection), 0);
    if (const mdl::AccessoryRecord* selected = SelectedAccessory(app))
        SendMessageA(combo, CB_SETCURSEL, selected->order, 0);
}

void Apply(MMDApp* app, const Order& order) {
    const std::vector<int> models = order.Slots(true), accessories = order.Slots(false);
    for (std::size_t i = 0; i < models.size(); ++i)
        app->ModelSlot(models[i])->comboSelIndex = static_cast<std::uint8_t>(i + 1); // 0 is the camera
    for (std::size_t i = 0; i < accessories.size(); ++i)
        app->AccessorySlot(accessories[i])->order = static_cast<std::uint8_t>(i);
    if (!accessories.empty())
        app->AccessoryRenderSplitOrder() = order.split;
    RefillModelCombos(app, models);
    RefillAccessoryCombos(app, accessories);
    RebuildTimelineTrackPanel(app); // the accessory rows
    InvalidateSelectionReadouts(app);
    app->SceneModified() = 1;
    app->state.messageSeen = 1; // draw a frame
}

// ---- the window --------------------------------------------------------------
enum : int { kIdCurrent = 100, kIdSuggested, kIdAuto, kIdApply, kIdClose };

struct SceneWindow {
    HWND window = nullptr;
    HWND current = nullptr, suggested = nullptr, automatic = nullptr, apply = nullptr, status = nullptr;
    HFONT font = nullptr;
    MMDApp* app = nullptr;
    bool english = false;
} g_scene;

const wchar_t* Text(const wchar_t* english, const wchar_t* japanese) {
    return g_scene.english ? english : japanese;
}

const wchar_t* KindName(Kind kind) {
    switch (kind) {
    case Kind::Sky:
        return Text(L"sky", L"\u7A7A\u30FB\u80CC\u666F");
    case Kind::Stage:
        return Text(L"stage", L"\u30B9\u30C6\u30FC\u30B8");
    case Kind::Solid:
        return Text(L"solid", L"\u4E0D\u900F\u660E");
    case Kind::Translucent:
        return Text(L"translucent", L"\u534A\u900F\u660E");
    case Kind::Particle:
        return Text(L"particles / additive", L"\u7C92\u5B50\u30FB\u52A0\u7B97");
    default:
        return Text(L"scene effect", L"\u753B\u9762\u30A8\u30D5\u30A7\u30AF\u30C8");
    }
}

void FillList(HWND list, const Order& order) {
    SendMessageW(list, WM_SETREDRAW, FALSE, 0);
    const LRESULT top = SendMessageW(list, LB_GETTOPINDEX, 0, 0);
    SendMessageW(list, LB_RESETCONTENT, 0, 0);
    int number = 0;
    const auto add = [&](const wchar_t* path, Kind kind) {
        const std::wstring line = std::to_wstring(++number) + L". " + FileName(path) + L"  [" + KindName(kind) + L"]";
        SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(line.c_str()));
    };
    const std::size_t split = static_cast<std::size_t>(order.split);
    for (std::size_t i = 0; i < split; ++i)
        add(g_scene.app->AccessorySlot(order.accessories[i].slot)->sourcePath, order.accessories[i].kind);
    for (const Object& model : order.models)
        add(g_scene.app->ModelSlot(model.slot)->path, model.kind);
    for (std::size_t i = split; i < order.accessories.size(); ++i)
        add(g_scene.app->AccessorySlot(order.accessories[i].slot)->sourcePath, order.accessories[i].kind);
    SendMessageW(list, LB_SETTOPINDEX, static_cast<WPARAM>(top), 0);
    SendMessageW(list, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(list, nullptr, TRUE);
}

void Fill() {
    if (g_scene.status == nullptr || LoadGuard::Active())
        return;
    const Order current = CurrentOrder(g_scene.app), suggested = scene_order::Sorted(current);
    FillList(g_scene.current, current);
    FillList(g_scene.suggested, suggested);
    const bool same = SameOrder(g_scene.app, suggested);
    EnableWindow(g_scene.apply, same ? FALSE : TRUE);
    SetWindowTextW(g_scene.status,
                   current.models.empty() && current.accessories.empty()
                       ? Text(L"Nothing is loaded.", L"\u4F55\u3082\u8AAD\u307F\u8FBC\u307E\u308C\u3066\u3044\u307E\u305B\u3093\u3002")
                   : same ? Text(L"The order is fine as it is.", L"\u4ECA\u306E\u9806\u756A\u306E\u307E\u307E\u3067\u554F\u984C\u3042\u308A\u307E\u305B\u3093\u3002")
                          : Text(L"The order can be improved.", L"\u9806\u756A\u3092\u6539\u5584\u3067\u304D\u307E\u3059\u3002"));
}

LRESULT CALLBACK SceneProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_COMMAND:
        if (LOWORD(wParam) == kIdClose) {
            DestroyWindow(window);
        } else if (LOWORD(wParam) == kIdApply && HIWORD(wParam) == BN_CLICKED) {
            Apply(g_scene.app, scene_order::Sorted(CurrentOrder(g_scene.app)));
            Fill();
        } else if (LOWORD(wParam) == kIdAuto && HIWORD(wParam) == BN_CLICKED) {
            SetRenderBackendSceneOrderAuto(window, SendMessageW(g_scene.automatic, BM_GETCHECK, 0, 0) == BST_CHECKED);
        }
        return 0;
    case WM_ACTIVATE:
        if (LOWORD(wParam) != WA_INACTIVE) // opacity, size or effects may have changed
            Fill();
        break;
    case WM_CTLCOLORSTATIC:
        SetBkMode(reinterpret_cast<HDC>(wParam), TRANSPARENT);
        return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_BTNFACE));
    case WM_DESTROY:
        if (g_scene.font != nullptr)
            DeleteObject(g_scene.font);
        g_scene = SceneWindow();
        return 0;
    default:
        break;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

} // namespace

void SceneOrderTick(MMDApp* app) {
    struct Added {
        const void* object;
        bool model;
    };
    static std::vector<const void*> known;
    static std::vector<Added> added;
    static int split = 1;  // the setting before `added` came
    static int waited = 0; // main loops since the last one came

    std::vector<Added> objects;
    for (int slot = 0; slot < kModelSlotCount; ++slot)
        if (const auto* model = app->ModelSlot(slot))
            objects.push_back({model, true});
    for (int slot = 0; slot < mdl::kAccessorySlotCount; ++slot)
        if (const auto* accessory = app->AccessorySlot(slot))
            objects.push_back({accessory, false});
    std::vector<const void*> now;
    for (const Added& object : objects)
        now.push_back(object.object);
    std::sort(now.begin(), now.end());

    if (g_sceneOrderLoaded) { // a .pmm: its order was chosen
        g_sceneOrderLoaded = false;
        known = now;
        added.clear();
        Fill();
    } else if (now != known) {
        const auto gone = [&now](const Added& object) { return !std::binary_search(now.begin(), now.end(), object.object); };
        added.erase(std::remove_if(added.begin(), added.end(), gone), added.end());
        for (const Added& object : objects)
            if (!std::binary_search(known.begin(), known.end(), object.object))
                added.push_back(object);
        known = now;
        waited = 0;
        Fill();
    }
    if (added.empty() || !RenderBackendSceneOrderAuto()) {
        added.clear();
        split = app->AccessoryRenderSplitOrder();
        return;
    }

    // The effect engine knows what an object is once it was drawn.
    constexpr int kLongestWait = 120;
    const bool ready = std::all_of(added.begin(), added.end(), [](const Added& object) {
        int scene = 0, particle = 0;
        return MmeHostObjectEffect(reinterpret_cast<std::uintptr_t>(object.object), &scene, &particle) != 0;
    });
    if (!ready && ++waited < kLongestWait)
        return;

    const auto isNew = [](const void* object) {
        return std::any_of(added.begin(), added.end(), [object](const Added& item) { return item.object == object; });
    };
    const Order current = CurrentOrder(app);
    Order order;
    for (const Object& model : current.models)
        if (!isNew(app->ModelSlot(model.slot)))
            order.models.push_back(model);
    for (const Object& accessory : current.accessories)
        if (!isNew(app->AccessorySlot(accessory.slot)))
            order.accessories.push_back(accessory);
    // Loading an accessory moved the split behind it, past the ones that were
    // meant to come after the models.
    order.split = (std::max)(0, (std::min)(split, static_cast<int>(order.accessories.size())));
    for (const Object& model : current.models)
        if (isNew(app->ModelSlot(model.slot)))
            scene_order::Insert(&order, true, model);
    for (const Object& accessory : current.accessories)
        if (isNew(app->AccessorySlot(accessory.slot)))
            scene_order::Insert(&order, false, accessory);
    added.clear();
    if (!SameOrder(app, order))
        Apply(app, order);
    split = app->AccessoryRenderSplitOrder();
    Fill();
}

void ShowSceneOrderDialog(MMDApp* app, HWND owner) {
    if (g_scene.window != nullptr) {
        ShowWindow(g_scene.window, SW_SHOWNORMAL);
        SetForegroundWindow(g_scene.window);
        return;
    }
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc = {sizeof(wc)};
        wc.lpfnWndProc = SceneProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
        wc.lpszClassName = L"MikuDanceStudioSceneOrder";
        registered = RegisterClassExW(&wc) != 0;
    }
    g_scene.app = app;
    g_scene.english = app->EnglishUI() != 0;

    HDC dc = GetDC(owner);
    const int dpi = dc != nullptr ? GetDeviceCaps(dc, LOGPIXELSY) : 96;
    if (dc != nullptr)
        ReleaseDC(owner, dc);
    const auto px = [dpi](int value) { return MulDiv(value, dpi, 96); };

    RECT frame = {0, 0, px(720), px(430)};
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN;
    AdjustWindowRectEx(&frame, style, FALSE, WS_EX_TOOLWINDOW);
    g_scene.window = CreateWindowExW(WS_EX_TOOLWINDOW, L"MikuDanceStudioSceneOrder",
                                     Text(L"Draw order of models and accessories", L"\u30E2\u30C7\u30EB\u30FB\u30A2\u30AF\u30BB\u30B5\u30EA\u306E\u63CF\u753B\u9806"), style,
                                     CW_USEDEFAULT, CW_USEDEFAULT, frame.right - frame.left, frame.bottom - frame.top,
                                     owner, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (g_scene.window == nullptr)
        return;
    NONCLIENTMETRICSW metrics = {sizeof(metrics)};
    if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0))
        g_scene.font = CreateFontIndirectW(&metrics.lfMessageFont);

    const auto child = [&](const wchar_t* type, const wchar_t* text, DWORD childStyle, int id, int x, int y,
                           int width, int height) {
        HWND control = CreateWindowExW(wcscmp(type, L"LISTBOX") == 0 ? WS_EX_CLIENTEDGE : 0, type, text,
                                       WS_CHILD | WS_VISIBLE | childStyle, px(x), px(y), px(width), px(height),
                                       g_scene.window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                       GetModuleHandleW(nullptr), nullptr);
        if (control != nullptr && g_scene.font != nullptr)
            SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(g_scene.font), FALSE);
        return control;
    };
    constexpr DWORD kList = LBS_NOINTEGRALHEIGHT | LBS_NOSEL | WS_VSCROLL | WS_HSCROLL;
    child(L"STATIC", Text(L"Now (drawn from the top)", L"\u4ECA\u306E\u9806\u756A (\u4E0A\u304B\u3089\u63CF\u753B)"), 0, 0, 12, 10, 340, 20);
    child(L"STATIC", Text(L"Suggested", L"\u63D0\u6848\u3059\u308B\u9806\u756A"), 0, 0, 366, 10, 340, 20);
    g_scene.current = child(L"LISTBOX", L"", kList, kIdCurrent, 12, 32, 342, 280);
    g_scene.suggested = child(L"LISTBOX", L"", kList, kIdSuggested, 366, 32, 342, 280);
    for (HWND list : {g_scene.current, g_scene.suggested})
        SendMessageW(list, LB_SETHORIZONTALEXTENT, static_cast<WPARAM>(px(600)), 0);
    g_scene.automatic = child(L"BUTTON", Text(L"Put models and accessories in their place when they are added", L"\u8FFD\u52A0\u3057\u305F\u30E2\u30C7\u30EB\u30FB\u30A2\u30AF\u30BB\u30B5\u30EA\u3092\u81EA\u52D5\u3067\u9069\u5207\u306A\u9806\u756A\u306B\u5165\u308C\u308B"),
                              BS_AUTOCHECKBOX | WS_TABSTOP, kIdAuto, 12, 322, 690, 22);
    child(L"STATIC", Text(L"The order of a loaded .pmm is kept. An accessory can not come between two models.",
                          L"\u8AAD\u307F\u8FBC\u3093\u3060 .pmm \u306E\u9806\u756A\u306F\u5909\u3048\u307E\u305B\u3093\u3002\u30A2\u30AF\u30BB\u30B5\u30EA\u3092\u30E2\u30C7\u30EB\u3068\u30E2\u30C7\u30EB\u306E\u9593\u306B\u5165\u308C\u308B\u3053\u3068\u306F\u3067\u304D\u307E\u305B\u3093\u3002"),
          0, 0, 12, 348, 690, 20);
    g_scene.status = child(L"STATIC", L"", 0, 0, 12, 396, 390, 20);
    g_scene.apply = child(L"BUTTON", Text(L"Use the suggested order", L"\u63D0\u6848\u3057\u305F\u9806\u756A\u306B\u3059\u308B"), BS_PUSHBUTTON | WS_TABSTOP,
                          kIdApply, 420, 390, 180, 28);
    child(L"BUTTON", Text(L"Close", L"\u9589\u3058\u308B"), BS_PUSHBUTTON | WS_TABSTOP, kIdClose, 612, 390, 96, 28);
    SendMessageW(g_scene.automatic, BM_SETCHECK, RenderBackendSceneOrderAuto() ? BST_CHECKED : BST_UNCHECKED, 0);
    Fill();
    ShowWindow(g_scene.window, SW_SHOWNORMAL);
}

void RefillModelLists(MMDApp* app) { RefillModelCombos(app, CurrentSlots(app, true)); }

} // namespace mikudancestudio
