// Draw order of models and accessories, and the shape of particle bodies.
#include <Windows.h>
#include <d3d9.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "../src/render/scene_order_plan.hpp"
#include "mikudancestudio/accessory_layout.hpp"
#include "mikudancestudio/d3d_wrapper.hpp"
#include "mikudancestudio/mmd_app.hpp"
#include "mikudancestudio/model.hpp"
#include "mikudancestudio/panel_controls.hpp"
#include "mikudancestudio/particle_shape.hpp"
#include "mikudancestudio/render_backend.hpp"
#include "mikudancestudio/scene_order.hpp"
#include "mme_host_api.h"

// The program's texture cache is not linked here.
const mikudancestudio::ResourcePoolEntry*
mikudancestudio::D3DRenderer::FindTextureEntry(const wchar_t* path) const {
    for (const ResourcePoolEntry& entry : resourcePool) {
        if (entry.path == nullptr)
            return nullptr;
        if (std::wcscmp(entry.path, path) == 0)
            return &entry;
    }
    return nullptr;
}

using namespace mikudancestudio;

namespace {
int g_failures = 0;
bool g_automatic = true;
struct Effect {
    int known, scene, particle;
};
std::map<unsigned long long, Effect> g_effects;

void Check(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAILED: %s\n", what);
        ++g_failures;
    }
}
} // namespace

// The parts of the application this needs.
extern "C" int __cdecl MmeHostObjectEffect(unsigned long long id, int* scene, int* particle) {
    const Effect effect = g_effects.count(id) != 0 ? g_effects[id] : Effect{1, 0, 0};
    *scene = effect.scene;
    *particle = effect.particle;
    return effect.known;
}
namespace mikudancestudio {
bool RenderBackendSceneOrderAuto() {
    return g_automatic;
}
bool SetRenderBackendSceneOrderAuto(HWND, bool enabled) {
    g_automatic = enabled;
    return true;
}
void RebuildTimelineTrackPanel(MMDApp*) {
}
void InvalidateSelectionReadouts(MMDApp*) {
}
} // namespace mikudancestudio

namespace {
using scene_order::Kind;
using Slots = std::vector<int>;

void TestPlan() {
    scene_order::Order order;
    order.models = {{0, Kind::Translucent}, {1, Kind::Solid}, {2, Kind::Stage}, {3, Kind::Solid}, {4, Kind::Sky}};
    order.accessories = {{0, Kind::Effect}, {1, Kind::Particle}, {2, Kind::Solid}, {3, Kind::Effect}, {4, Kind::Sky}};
    order.split = 5;
    const scene_order::Order sorted = scene_order::Sorted(order);
    Check(sorted.Slots(true) == Slots{4, 2, 1, 3, 0}, "models: sky, stage, characters, glass");
    Check(sorted.Slots(false) == Slots{4, 2, 1, 0, 3} && sorted.split == 2,
          "accessories: the solid ones before the models, post effects last and in their order");

    scene_order::Order scene;
    scene.models = {{0, Kind::Solid}, {1, Kind::Stage}}; // the user's order, though not ours
    scene_order::Insert(&scene, true, {2, Kind::Stage});
    Check(scene.Slots(true) == Slots{0, 1, 2}, "the others stay where they are");
    scene.models = {{1, Kind::Stage}, {0, Kind::Solid}};
    scene_order::Insert(&scene, true, {2, Kind::Stage});
    Check(scene.Slots(true) == Slots{1, 2, 0}, "a stage goes before the characters");

    scene.accessories = {{0, Kind::Effect}};
    scene.split = 1; // MMD's default
    scene_order::Insert(&scene, false, {1, Kind::Particle});
    Check(scene.Slots(false) == Slots{0, 1} && scene.split == 1, "particles after the models");
    scene_order::Insert(&scene, false, {2, Kind::Solid});
    Check(scene.Slots(false) == Slots{2, 0, 1} && scene.split == 2, "solid accessories before the models");
    scene_order::Insert(&scene, false, {3, Kind::Translucent});
    Check(scene.Slots(false) == Slots{2, 0, 3, 1} && scene.split == 2, "glass before particles");
}

void TestKinds() {
    const auto kind = [](float x, float y, float z, auto change) {
        scene_order::Traits traits;
        traits.extent = {{0, 0, 0}, {x, y, z}};
        change(traits);
        return scene_order::Classify(traits);
    };
    const auto plain = [](scene_order::Traits&) {};
    const auto sky = [](scene_order::Traits& t) { t.skyName = true; };
    const auto stage = [](scene_order::Traits& t) { t.stageName = true; };
    Check(kind(16, 20, 4, plain) == Kind::Solid, "a character");
    Check(kind(200, 40, 150, plain) == Kind::Stage, "a stage");
    Check(kind(40, 5, 40, stage) == Kind::Stage && kind(4, 5, 4, stage) == Kind::Solid, "a small stage by its name");
    Check(kind(5000, 3000, 5000, plain) == Kind::Sky && kind(800, 400, 800, sky) == Kind::Sky, "a sky dome");
    Check(kind(800, 60, 800, sky) == Kind::Stage, "a flat place with sky in its name");
    Check(kind(300, 0, 300, [](scene_order::Traits& t) { t.translucent = 0.9f; }) == Kind::Translucent, "water");
    Check(kind(300, 0, 300, [](scene_order::Traits& t) { t.particle = true; }) == Kind::Particle, "particles");
    Check(kind(2, 2, 0, [](scene_order::Traits& t) { t.sceneEffect = t.particle = true; }) == Kind::Effect, "a post effect");
}

// `count` squares; place(i) gives the centre of each.
template <class Place>
ParticleShape Squares(int count, float size, Place place) {
    std::vector<ParticlePoint> points;
    std::vector<std::uint32_t> indices;
    for (int i = 0; i < count; ++i) {
        const ParticlePoint c = place(i);
        const std::uint32_t first = static_cast<std::uint32_t>(points.size());
        for (int k = 0; k < 4; ++k)
            points.push_back({c.x + (k & 1 ? size : -size), c.y + (k & 2 ? size : -size), c.z});
        for (const int k : {0, 1, 2, 2, 1, 3})
            indices.push_back(first + static_cast<std::uint32_t>(k));
    }
    return FindParticleShape(points, indices);
}

void TestParticleShape() {
    Check(Squares(1000, 0.5f, [](int i) { return ParticlePoint{0, 0, float(i)}; }) == ParticleShape::Chain, "squares along z");
    Check(Squares(20000, 0.1f, [](int i) { return ParticlePoint{i * 0.01f, 0, i * 0.02f}; }) == ParticleShape::Chain,
          "a long chain across");
    Check(Squares(500, 1, [](int) { return ParticlePoint{3, 4, 5}; }) == ParticleShape::Chain, "all in one place");
    Check(Squares(400, 1, [](int i) { return ParticlePoint{float(i % 20) * 3, float(i / 20) * 3, 0}; }) ==
              ParticleShape::EqualPieces,
          "a sheet of squares needs another sign");
    Check(Squares(1, 1, [](int) { return ParticlePoint{0, 0, 0}; }) == ParticleShape::None, "one square: a post effect");
    std::vector<ParticlePoint> points;
    std::vector<std::uint32_t> indices;
    for (std::uint32_t i = 0; i < 60; ++i) { // triangles of growing size
        points.push_back({float(i), i % 3 == 1 ? float(i) : 0.0f, 0});
        indices.push_back(i);
    }
    Check(FindParticleShape(points, indices) == ParticleShape::None, "ordinary geometry");
    indices[5] = 1000;
    Check(FindParticleShape(points, indices) == ParticleShape::None, "a broken index");
}

// ---- the application ---------------------------------------------------------
struct Model {
    std::unique_ptr<mdl::ModelRecord> record = std::make_unique<mdl::ModelRecord>();
    std::vector<mdl::PmxVertex> vertices{2};
    Model(const char* name, float width, float height) {
        for (int c = 0; c < 3; ++c)
            vertices[1].position[c] = c == 1 ? height : width;
        record->physicsMode = 2;
        record->pmxVertices = vertices.data();
        record->vertexCount = 2;
        strcpy_s(record->name, name);
        wcscpy_s(record->path, L"C:\\models\\a.pmx");
    }
};

struct Accessory {
    mdl::AccessoryRecord record{};
    explicit Accessory(const char* name) {
        strcpy_s(record.name, name);
        record.opacity = 1;
        record.scale = 1;
        record.parentModel = -1;
    }
};

struct App {
    std::unique_ptr<MMDApp> app = std::make_unique<MMDApp>();
    std::unique_ptr<D3DRenderer> renderer = std::make_unique<D3DRenderer>();
    HWND window = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 10, 10, nullptr, nullptr, nullptr, nullptr);
    App() {
        std::memset(&app->state, 0, sizeof app->state);
        app->Renderer() = renderer.get();
        app->state.hwnd = window;
        app->AccessoryRenderSplitOrder() = 1;
        app->CameraParentModel() = -1;
        for (const int id : {panel::kMainComboModel, panel::kMainComboGround, panel::kMainComboNormal,
                             panel::kAccessoryCombo, panel::kRegisterScopeCombo})
            CreateWindowExA(0, "COMBOBOX", "", WS_CHILD | CBS_DROPDOWNLIST, 0, 0, 10, 10, window,
                            reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), nullptr, nullptr);
        for (const int id : {panel::kMainComboModel, panel::kMainComboGround, panel::kMainComboNormal})
            Send(id, CB_ADDSTRING, "none");
    }
    ~App() { DestroyWindow(window); }
    LRESULT Send(int id, UINT message, const char* text) {
        return SendDlgItemMessageA(window, id, message, 0, reinterpret_cast<LPARAM>(text));
    }
    // What the loaders do.
    void Load(int slot, Model& model) {
        app->ModelSlot(slot) = model.record.get();
        model.record->comboSelIndex =
            static_cast<std::uint8_t>(Send(panel::kMainComboModel, CB_ADDSTRING, model.record->name));
        Send(panel::kMainComboGround, CB_ADDSTRING, model.record->name);
        Send(panel::kMainComboNormal, CB_ADDSTRING, model.record->name);
        SendDlgItemMessageA(window, panel::kMainComboModel, CB_SETCURSEL, model.record->comboSelIndex, 0);
        app->SetSelectedModelSlot(static_cast<std::uint8_t>(slot));
    }
    void Load(int slot, Accessory& accessory) {
        app->AccessorySlot(slot) = &accessory.record;
        const int place = static_cast<int>(Send(panel::kAccessoryCombo, CB_ADDSTRING, accessory.record.name));
        accessory.record.order = static_cast<std::uint8_t>(place);
        app->AccessoryRenderSplitOrder() = (std::max)(app->AccessoryRenderSplitOrder(), place + 1);
        SendDlgItemMessageA(window, panel::kAccessoryCombo, CB_SETCURSEL, static_cast<WPARAM>(place), 0);
        app->SelectedAccessorySlot() = static_cast<std::uint8_t>(slot);
    }
    std::string Combo(int id) {
        std::string all;
        const LRESULT count = SendDlgItemMessageA(window, id, CB_GETCOUNT, 0, 0);
        for (LRESULT i = 0; i < count; ++i) {
            char text[256] = {};
            SendDlgItemMessageA(window, id, CB_GETLBTEXT, static_cast<WPARAM>(i), reinterpret_cast<LPARAM>(text));
            all += (i == SendDlgItemMessageA(window, id, CB_GETCURSEL, 0, 0) ? "*" : " ") + std::string(text);
        }
        return all;
    }
};

void Loops(MMDApp* app, int count) {
    for (int i = 0; i < count; ++i)
        SceneOrderTick(app);
}

void TestTick() {
    App scene;
    MMDApp* app = scene.app.get();
    Loops(app, 1);
    Model miku("miku", 16, 20), stage("stage", 300, 50), rin("rin", 16, 18), hill("hill", 300, 50);
    scene.Load(0, miku);
    Loops(app, 1);
    Check(scene.Combo(panel::kMainComboModel) == " none*miku", "the first model stays");
    app->CameraParentModel() = 0;
    scene.Load(1, stage);
    Loops(app, 1);
    Check(stage.record->comboSelIndex == 1 && miku.record->comboSelIndex == 2, "the stage goes first");
    Check(scene.Combo(panel::kMainComboModel) == " none*stage miku", "the loaded model stays selected");
    Check(scene.Combo(panel::kMainComboNormal) == " none stage*miku", "the camera still follows its model");

    Accessory post("post"), rain("rain"), box("box"), late("late");
    const auto id = [](const Accessory& a) { return static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(&a.record)); };
    g_effects[id(post)] = {1, 1, 0};
    g_effects[id(rain)] = {0, 0, 1};
    scene.Load(0, post);
    Loops(app, 1);
    scene.Load(1, rain);
    Loops(app, 5);
    Check(app->AccessoryRenderSplitOrder() == 2, "nothing happens before the effect is known");
    g_effects[id(rain)].known = 1;
    Loops(app, 1);
    Check(rain.record.order == 0 && post.record.order == 1 && app->AccessoryRenderSplitOrder() == 0,
          "both after the models, the post effect last");
    scene.Load(2, box);
    Loops(app, 1);
    Check(box.record.order == 0 && rain.record.order == 1 && post.record.order == 2 &&
              app->AccessoryRenderSplitOrder() == 1,
          "a solid accessory before the models, and the others stay after them");
    Check(scene.Combo(panel::kAccessoryCombo) == "*box rain post", "the accessory list follows");

    g_automatic = false;
    scene.Load(3, hill);
    scene.Load(3, late);
    Loops(app, 1);
    Check(hill.record->comboSelIndex == 3 && late.record.order == 3 && app->AccessoryRenderSplitOrder() == 4,
          "switched off: MMD's way");
    g_automatic = true;
    Loops(app, 1);
    Check(hill.record->comboSelIndex == 3, "switching it on moves nothing");

    app->ModelSlot(4) = rin.record.get(); // a .pmm with the stage last
    rin.record->comboSelIndex = 1;
    stage.record->comboSelIndex = 4;
    g_sceneOrderLoaded = true;
    Loops(app, 200);
    Check(stage.record->comboSelIndex == 4 && !g_sceneOrderLoaded, "the order of a .pmm is kept");
    app->ModelSlot(4) = nullptr;
    Loops(app, 1);
    Check(stage.record->comboSelIndex == 4, "deleting sorts nothing");
}

void TestDialog() {
    App scene;
    MMDApp* app = scene.app.get();
    Model miku("miku", 16, 20), stage("stage", 300, 50);
    g_automatic = false;
    scene.Load(0, miku);
    scene.Load(1, stage);
    Loops(app, 1);
    ShowSceneOrderDialog(app, nullptr);
    HWND window = FindWindowW(L"MikuDanceStudioSceneOrder", nullptr);
    Check(window != nullptr, "the window opens");
    if (window == nullptr)
        return;
    Check(IsWindowEnabled(GetDlgItem(window, 103)) != 0, "there is something to improve");
    SendMessageW(GetDlgItem(window, 103), BM_CLICK, 0, 0);
    Check(stage.record->comboSelIndex == 1 && miku.record->comboSelIndex == 2, "the suggested order is used");
    Check(IsWindowEnabled(GetDlgItem(window, 103)) == 0, "then there is nothing left to do");
    SendMessageW(GetDlgItem(window, 102), BM_CLICK, 0, 0);
    Check(g_automatic, "the check box switches the automatic order");
    DestroyWindow(window);
}
} // namespace

int main() {
    TestPlan();
    TestKinds();
    TestParticleShape();
    TestTick();
    TestDialog();
    std::printf(g_failures == 0 ? "PASS\n" : "%d failure(s)\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
