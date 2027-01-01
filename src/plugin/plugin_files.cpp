// Files, effects, the view and pictures for plug-ins (MDS_PLUGIN_API 2).
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

#include "../app/image_capture.hpp"
#include "../window/editor_state.hpp"
#include "../window/file_dialog.hpp"
#include "mikudancestudio/accessory_layout.hpp"
#include "mikudancestudio/d3d_wrapper.hpp"
#include "mikudancestudio/mmd_app.hpp"
#include "mikudancestudio/mme_bridge.hpp"
#include "mikudancestudio/model.hpp"
#include "mikudancestudio/panel_controls.hpp"
#include "mikudancestudio/plugin_host.hpp"
#include "mikudancestudio/ported_funcs.hpp"

namespace mikudancestudio {
namespace {

// The output size to go back to after a picture of another size.
struct SavedSize {
    bool active = false;
    int width = 0, height = 0;
} g_savedSize;

// While a model is edited the view is kept as an offset from a reference point.
// This is the view a plug-in asked for, as long as nothing moved it since.
struct AskedView {
    bool valid = false;
    MdsView view{};
    float offset[2] = {}, distance = 0.0f;
} g_askedView;

bool OnMainThread(MMDApp* app) {
    return GetWindowThreadProcessId(app->MainWindow(), nullptr) == GetCurrentThreadId();
}

// MDS_OK when the scene can be read now.
int32_t Ready(MMDApp* app) {
    if (app == nullptr)
        return MDS_E_NOT_FOUND;
    return OnMainThread(app) ? MDS_OK : MDS_E_THREAD;
}

bool SavingPicture(MMDApp* app) { return app->ImageCaptureActive() || g_savedSize.active; }

// ... and changed.
int32_t Editable(MMDApp* app) {
    if (const int32_t result = Ready(app); result != MDS_OK)
        return result;
    return app->PlaybackActive() != 0 || app->RecordingWindow() != nullptr || SavingPicture(app) ? MDS_E_BUSY
                                                                                                 : MDS_OK;
}

const void* ObjectAt(MMDApp* app, int32_t object, int32_t slot, int32_t* materials) {
    if (object == MDS_OBJECT_MODEL && slot >= 0 && slot < kModelSlotCount) {
        const mdl::ModelRecord* const model = app->ModelSlot(slot);
        *materials = model != nullptr ? static_cast<int32_t>(model->materialCount) : 0;
        return model;
    }
    if (object == MDS_OBJECT_ACCESSORY && slot >= 0 && slot < mdl::kAccessorySlotCount) {
        const mdl::AccessoryRecord* const accessory = app->AccessorySlot(slot);
        *materials = accessory != nullptr ? static_cast<int32_t>(accessory->materialCount) : 0;
        return accessory;
    }
    return nullptr;
}

int32_t MDS_CALL Modified(const MdsHost*) {
    const int32_t result = Ready(g_Block);
    return result != MDS_OK ? result : g_Block->SceneModified() != 0 ? 1 : 0;
}

int32_t MDS_CALL OpenFile(const MdsHost*, const wchar_t* path, int32_t discard) {
    if (path == nullptr || *path == L'\0')
        return MDS_E_ARGUMENT;
    if (const int32_t result = Editable(g_Block); result != MDS_OK)
        return result;
    switch (files::OpenPath(*g_Block, path, discard != 0)) {
    case files::OpenResult::Opened:
        return MDS_OK;
    case files::OpenResult::Unsaved:
        return MDS_E_UNSAVED;
    default:
        return MDS_E_NOT_FOUND;
    }
}

int32_t MDS_CALL NewProject(const MdsHost*, int32_t discard) {
    if (const int32_t result = Editable(g_Block); result != MDS_OK)
        return result;
    if (discard == 0 && g_Block->SceneModified() != 0)
        return MDS_E_UNSAVED;
    ResetAppState(g_Block);
    g_Block->MessageSeen() = 1;
    return MDS_OK;
}

int32_t MDS_CALL Play(const MdsHost*, int32_t start) {
    MMDApp* const app = g_Block;
    if (const int32_t result = Ready(app); result != MDS_OK)
        return result;
    if (app->RecordingWindow() != nullptr || SavingPicture(app))
        return MDS_E_BUSY;
    if ((app->PlaybackActive() != 0) == (start != 0))
        return MDS_OK;
    editor::TogglePlayback(*app);
    CheckDlgButton(app->MainWindow(), panel::kPlayButton, app->PlaybackActive() != 0 ? BST_CHECKED : BST_UNCHECKED);
    return MDS_OK;
}

int32_t MDS_CALL View(const MdsHost*, MdsView* view) {
    if (view == nullptr || view->size < sizeof(MdsView))
        return MDS_E_ARGUMENT;
    MMDApp* const app = g_Block;
    if (const int32_t result = Ready(app); result != MDS_OK)
        return result;
    std::copy_n(app->CameraPosition(), 3, view->center);
    std::copy_n(app->CameraRotation(), 3, view->rotation);
    view->distance = app->CameraDistance();
    view->fov = app->CameraFov();
    view->perspective = app->CameraPerspective() != 0 ? 1 : 0;
    const AskedView& asked = g_askedView;
    if (asked.valid && app->CameraMode() == 0 && asked.offset[0] == app->ViewOffsetX() &&
        asked.offset[1] == app->ViewOffsetY() && asked.distance == view->distance &&
        std::equal(view->center, view->center + 3, asked.view.center))
        view->distance = asked.view.distance;
    return MDS_OK;
}

int32_t MDS_CALL SetView(const MdsHost*, const MdsView* view) {
    if (view == nullptr || view->size < sizeof(MdsView))
        return MDS_E_ARGUMENT;
    for (int i = 0; i < 3; ++i)
        if (!std::isfinite(view->center[i]) || !std::isfinite(view->rotation[i]))
            return MDS_E_ARGUMENT;
    if (!std::isfinite(view->distance) || !(view->fov >= 0.0f && view->fov < 180.0f))
        return MDS_E_ARGUMENT;
    MMDApp* const app = g_Block;
    if (const int32_t result = Editable(app); result != MDS_OK)
        return result;
    std::copy_n(view->center, 3, app->CameraPosition());
    std::copy_n(view->rotation, 3, app->CameraRotation());
    app->CameraDistance() = view->distance;
    app->CameraFov() = view->fov;
    app->CameraPerspective() = view->perspective != 0 ? 1 : 0;
    g_askedView.valid = false;
    if (app->CameraMode() == 0 && app->CameraParentModel() < 0) { // as the "camera" view button
        app->ViewOffsetX() = 0.0f;
        app->ViewOffsetY() = 0.0f;
        PostModelReload(app);
        g_askedView = {true, *view, {app->ViewOffsetX(), app->ViewOffsetY()}, app->CameraDistance()};
    }
    app->MessageSeen() = 1;
    PostViewRefresh(app);
    return MDS_OK;
}

int32_t MDS_CALL Accessories(const MdsHost*, int32_t* slots, int32_t capacity) {
    if (const int32_t result = Ready(g_Block); result != MDS_OK)
        return result;
    int32_t count = 0;
    for (int32_t slot = 0; slot < mdl::kAccessorySlotCount; ++slot) {
        if (g_Block->AccessorySlot(slot) == nullptr)
            continue;
        if (slots != nullptr && count < capacity)
            slots[count] = slot;
        ++count;
    }
    return count;
}

int32_t MDS_CALL AccessoryInfo(const MdsHost*, int32_t slot, MdsAccessoryInfo* info) {
    if (info == nullptr || info->size < sizeof(MdsAccessoryInfo))
        return MDS_E_ARGUMENT;
    if (const int32_t result = Ready(g_Block); result != MDS_OK)
        return result;
    int32_t materials = 0;
    const auto* const a =
        static_cast<const mdl::AccessoryRecord*>(ObjectAt(g_Block, MDS_OBJECT_ACCESSORY, slot, &materials));
    if (a == nullptr)
        return MDS_E_NOT_FOUND;
    info->slot = slot;
    std::memset(info->name, 0, sizeof(info->name));
    MultiByteToWideChar(932, 0, a->name, static_cast<int>(strnlen(a->name, sizeof(a->name))), info->name, 103);
    std::memset(info->path, 0, sizeof(info->path));
    std::wmemcpy(info->path, a->sourcePath, wcsnlen(a->sourcePath, 256));
    info->visible = a->visible != 0 ? 1 : 0;
    info->material_count = materials;
    return MDS_OK;
}

int32_t MDS_CALL SetEffect(const MdsHost*, int32_t object, int32_t slot, int32_t material, const wchar_t* path) {
    if (const int32_t result = Editable(g_Block); result != MDS_OK)
        return result;
    int32_t materials = 0;
    const void* const target = ObjectAt(g_Block, object, slot, &materials);
    if (target == nullptr || material >= materials)
        return MDS_E_NOT_FOUND;
    if (path != nullptr && *path != L'\0' && GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES)
        return MDS_E_NOT_FOUND;
    if (!mme::SetEffect(target, material, path))
        return MDS_E_BUSY; // effects are off
    g_Block->MessageSeen() = 1;
    g_Block->SceneModified() = 1;
    return MDS_OK;
}

int32_t MDS_CALL EffectInfo(const MdsHost*, int32_t object, int32_t slot, int32_t material, MdsEffectInfo* info) {
    if (info == nullptr || info->size < sizeof(MdsEffectInfo))
        return MDS_E_ARGUMENT;
    if (const int32_t result = Ready(g_Block); result != MDS_OK)
        return result;
    int32_t materials = 0;
    const void* const target = ObjectAt(g_Block, object, slot, &materials);
    if (target == nullptr || material >= materials)
        return MDS_E_NOT_FOUND;
    std::memset(info->path, 0, sizeof(info->path));
    info->loaded = mme::EffectState(target, material, info->path, 260) > 0 ? 1 : 0;
    return MDS_OK;
}

int32_t MDS_CALL EffectTab(const MdsHost*, int32_t tab, MdsEffectTab* info) {
    if (info != nullptr && info->size < sizeof(MdsEffectTab))
        return MDS_E_ARGUMENT;
    if (const int32_t result = Ready(g_Block); result != MDS_OK)
        return result;
    MdsEffectTab found{};
    const void* owner = nullptr;
    const int32_t count = mme::EffectTab(tab, &owner, found.name, found.description, found.defaults);
    if (info == nullptr)
        return count;
    if (tab < 0 || tab >= count)
        return MDS_E_NOT_FOUND;
    found.size = info->size;
    found.owner = found.owner_slot = -1;
    for (const int32_t object : {MDS_OBJECT_MODEL, MDS_OBJECT_ACCESSORY}) {
        int32_t materials = 0;
        const int32_t slots = object == MDS_OBJECT_MODEL ? kModelSlotCount : mdl::kAccessorySlotCount;
        for (int32_t slot = 0; owner != nullptr && slot < slots; ++slot)
            if (ObjectAt(g_Block, object, slot, &materials) == owner) {
                found.owner = object;
                found.owner_slot = slot;
            }
    }
    *info = found;
    return count;
}

int32_t MDS_CALL TabEffect(const MdsHost*, int32_t tab, int32_t object, int32_t slot, int32_t material,
                           MdsTabEffect* info) {
    if (info == nullptr || info->size < sizeof(MdsTabEffect))
        return MDS_E_ARGUMENT;
    if (const int32_t result = Ready(g_Block); result != MDS_OK)
        return result;
    int32_t materials = 0;
    const void* const target = ObjectAt(g_Block, object, slot, &materials);
    if (target == nullptr || material >= materials)
        return MDS_E_NOT_FOUND;
    MdsTabEffect found{};
    found.size = info->size;
    int shown = 0;
    const int loaded = mme::TabEffect(tab, target, material, &shown, found.path);
    if (loaded < 0)
        return MDS_E_NOT_FOUND;
    found.shown = shown;
    found.loaded = loaded;
    *info = found;
    return MDS_OK;
}

int32_t MDS_CALL SetTabEffect(const MdsHost* host, int32_t tab, int32_t object, int32_t slot, int32_t material,
                              int32_t action, const wchar_t* path) {
    if (action < MDS_EFFECT_ASSIGN || action > MDS_EFFECT_DEFAULT)
        return MDS_E_ARGUMENT;
    if (tab == 0 && action == MDS_EFFECT_ASSIGN)
        return SetEffect(host, object, slot, material, path);
    if (const int32_t result = Editable(g_Block); result != MDS_OK)
        return result;
    int32_t materials = 0;
    const void* const target = ObjectAt(g_Block, object, slot, &materials);
    if (target == nullptr || material >= materials)
        return MDS_E_NOT_FOUND;
    if (action == MDS_EFFECT_ASSIGN && path != nullptr && *path != L'\0' &&
        GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES)
        return MDS_E_NOT_FOUND;
    if (!mme::EffectsActive())
        return MDS_E_BUSY;
    const int result = mme::SetTabEffect(tab, target, material, action, path);
    if (result <= 0)
        return result == 0 ? MDS_E_NOT_FOUND : result == -1 ? MDS_E_ARGUMENT : MDS_E_FAILED;
    g_Block->MessageSeen() = 1;
    g_Block->SceneModified() = 1;
    return MDS_OK;
}

int32_t MDS_CALL DescribeEffect(const MdsHost*, int32_t tab, int32_t object, int32_t slot, int32_t material,
                                wchar_t* text, int32_t capacity) {
    if (capacity < 0 || (text == nullptr && capacity != 0))
        return MDS_E_ARGUMENT;
    if (const int32_t result = Ready(g_Block); result != MDS_OK)
        return result;
    int32_t materials = 0;
    const void* const target = ObjectAt(g_Block, object, slot, &materials);
    if (target == nullptr || material >= materials)
        return MDS_E_NOT_FOUND;
    const int length = mme::DescribeEffect(tab, target, material, text, capacity);
    return length > 0 ? length : MDS_E_NOT_FOUND;
}

int32_t MDS_CALL CheckEffect(const MdsHost*, const wchar_t* path, int32_t* compiled, wchar_t* text, int32_t capacity) {
    if (path == nullptr || compiled == nullptr || capacity < 0 || (text == nullptr && capacity != 0))
        return MDS_E_ARGUMENT;
    if (const int32_t result = Editable(g_Block); result != MDS_OK)
        return result;
    if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES)
        return MDS_E_NOT_FOUND;
    if (!mme::EffectsActive())
        return MDS_E_BUSY;
    int good = 0;
    const int length = mme::CheckEffect(path, &good, text, capacity);
    *compiled = good;
    return length > 0 ? length : MDS_E_FAILED;
}

int32_t MDS_CALL ReadTexture(const MdsHost*, int32_t tab, int32_t object, int32_t slot, int32_t material,
                             const wchar_t* name, int32_t level, int32_t face, MdsTexture* info, float* rgba,
                             int32_t capacity) {
    if (name == nullptr || info == nullptr || info->size < sizeof(MdsTexture))
        return MDS_E_ARGUMENT;
    if (const int32_t result = Ready(g_Block); result != MDS_OK)
        return result;
    int32_t materials = 0;
    const void* const target = ObjectAt(g_Block, object, slot, &materials);
    if (target == nullptr || material >= materials)
        return MDS_E_NOT_FOUND;
    MdsTexture found{};
    found.size = info->size;
    int width = 0, height = 0;
    const int result = mme::ReadTexture(tab, target, material, name, level, face, &width, &height, &found.format, rgba,
                                        capacity);
    found.width = width;
    found.height = height;
    if (result == 0)
        return MDS_E_NOT_FOUND;
    *info = found;
    return result > 0 ? MDS_OK : MDS_E_FAILED;
}

int32_t MDS_CALL Redraw(const MdsHost*) {
    if (const int32_t result = Ready(g_Block); result != MDS_OK)
        return result;
    g_Block->MessageSeen() = 1;
    return MDS_OK;
}

bool AllFinite(const float* values, int count) {
    return std::all_of(values, values + count, [](float v) { return std::isfinite(v); });
}

int32_t MDS_CALL AccessoryState(const MdsHost*, int32_t slot, MdsAccessoryState* state) {
    if (state == nullptr || state->size < sizeof(MdsAccessoryState))
        return MDS_E_ARGUMENT;
    if (const int32_t result = Ready(g_Block); result != MDS_OK)
        return result;
    int32_t materials = 0;
    if (ObjectAt(g_Block, MDS_OBJECT_ACCESSORY, slot, &materials) == nullptr)
        return MDS_E_NOT_FOUND;
    const auto& a = *g_Block->AccessorySlot(slot);
    std::memcpy(state->position, a.position, sizeof(a.position));
    std::memcpy(state->rotation, a.rotation, sizeof(a.rotation));
    state->scale = a.scale;
    state->opacity = a.opacity;
    state->visible = a.visible != 0 ? 1 : 0;
    state->shadow = a.shadowEnabled != 0 ? 1 : 0;
    return MDS_OK;
}

int32_t MDS_CALL SetAccessoryState(const MdsHost*, int32_t slot, const MdsAccessoryState* state) {
    if (state == nullptr || state->size < sizeof(MdsAccessoryState) || !AllFinite(state->position, 3) ||
        !AllFinite(state->rotation, 3) || !std::isfinite(state->scale) || !std::isfinite(state->opacity))
        return MDS_E_ARGUMENT;
    if (const int32_t result = Editable(g_Block); result != MDS_OK)
        return result;
    int32_t materials = 0;
    if (ObjectAt(g_Block, MDS_OBJECT_ACCESSORY, slot, &materials) == nullptr)
        return MDS_E_NOT_FOUND;
    auto& a = *g_Block->AccessorySlot(slot);
    std::memcpy(a.position, state->position, sizeof(a.position));
    std::memcpy(a.rotation, state->rotation, sizeof(a.rotation));
    a.scale = state->scale;
    a.opacity = (std::min)((std::max)(state->opacity, 0.0f), 1.0f);
    a.visible = state->visible != 0 ? 1 : 0;
    a.shadowEnabled = state->shadow != 0 ? 1 : 0;
    SyncAccessoryEditPanel(g_Block);
    g_Block->MessageSeen() = 1;
    return MDS_OK;
}

int32_t MDS_CALL Light(const MdsHost*, MdsLight* light) {
    if (light == nullptr || light->size < sizeof(MdsLight))
        return MDS_E_ARGUMENT;
    if (const int32_t result = Ready(g_Block); result != MDS_OK)
        return result;
    std::memcpy(light->color, g_Block->LightColor(), sizeof(light->color));
    std::memcpy(light->direction, g_Block->LightDirection(), sizeof(light->direction));
    return MDS_OK;
}

int32_t MDS_CALL SetLight(const MdsHost*, const MdsLight* light) {
    if (light == nullptr || light->size < sizeof(MdsLight) || !AllFinite(light->color, 3) ||
        !AllFinite(light->direction, 3))
        return MDS_E_ARGUMENT;
    if (const int32_t result = Editable(g_Block); result != MDS_OK)
        return result;
    for (int i = 0; i < 3; ++i) { // the ranges of the sliders
        g_Block->LightColor()[i] = (std::min)((std::max)(light->color[i], 0.0f), 1.0f);
        g_Block->LightDirection()[i] = (std::min)((std::max)(light->direction[i], -1.0f), 1.0f);
    }
    g_Block->ApplyTimelineLightState();
    SyncLightPanel(*g_Block);
    g_Block->MessageSeen() = 1;
    return MDS_OK;
}

int32_t MDS_CALL ReloadEffects(const MdsHost*) {
    if (const int32_t result = Editable(g_Block); result != MDS_OK)
        return result;
    mme::ReloadEffects();
    g_Block->MessageSeen() = 1;
    return MDS_OK;
}

int32_t MDS_CALL EffectLog(const MdsHost*, int32_t from, wchar_t* text, int32_t capacity) {
    if (from < 0 || capacity < 0 || (text == nullptr && capacity != 0))
        return MDS_E_ARGUMENT;
    if (const int32_t result = Ready(g_Block); result != MDS_OK)
        return result;
    const char* const log = mme::EffectLog();
    const int bytes = static_cast<int>((std::min<std::size_t>)(std::strlen(log), 0x3FFFFFFF));
    std::wstring wide;
    if (bytes > 0) {
        wide.resize(static_cast<std::size_t>(MultiByteToWideChar(CP_ACP, 0, log, bytes, nullptr, 0)));
        MultiByteToWideChar(CP_ACP, 0, log, bytes, &wide[0], static_cast<int>(wide.size()));
    }
    if (capacity > 0) {
        const std::size_t start = (std::min)(static_cast<std::size_t>(from), wide.size());
        const std::size_t count = (std::min)(wide.size() - start, static_cast<std::size_t>(capacity) - 1);
        std::wmemcpy(text, wide.data() + start, count);
        text[count] = L'\0';
    }
    return static_cast<int32_t>(wide.size());
}

int32_t MDS_CALL SavePicture(const MdsHost*, const wchar_t* path, int32_t width, int32_t height) {
    MMDApp* const app = g_Block;
    if (path == nullptr || *path == L'\0' || width < 0 || height < 0 || (width == 0) != (height == 0))
        return MDS_E_ARGUMENT;
    if (const int32_t result = Editable(app); result != MDS_OK)
        return result;
    const D3DRenderer* const renderer = app->Renderer();
    if (renderer == nullptr || width > renderer->maxTextureWidth || height > renderer->maxTextureHeight)
        return MDS_E_ARGUMENT;
    if (width != 0) {
        g_savedSize = {true, app->RenderWidth(), app->RenderHeight()};
        app->RenderWidth() = width;
        app->RenderHeight() = height;
    }
    if (StartImageCapture(*app, path))
        return MDS_OK;
    PluginFilesTick(app);
    return MDS_E_ARGUMENT;
}

int32_t MDS_CALL SavingPictureNow(const MdsHost*) {
    const int32_t result = Ready(g_Block);
    return result != MDS_OK ? result : SavingPicture(g_Block) ? 1 : 0;
}

} // namespace

void PluginFilesTick(MMDApp* app) {
    if (app == nullptr || !g_savedSize.active || app->ImageCaptureActive() || app->RecordingWindow() != nullptr)
        return;
    app->RenderWidth() = g_savedSize.width;
    app->RenderHeight() = g_savedSize.height;
    g_savedSize.active = false;
    RefreshMainWindowViewport(app);
    app->MessageSeen() = 1;
}

void FillPluginFileApi(MdsHost* host) {
    host->modified = Modified;
    host->open_file = OpenFile;
    host->new_project = NewProject;
    host->play = Play;
    host->view = View;
    host->set_view = SetView;
    host->accessories = Accessories;
    host->accessory_info = AccessoryInfo;
    host->set_effect = SetEffect;
    host->effect_info = EffectInfo;
    host->reload_effects = ReloadEffects;
    host->effect_log = EffectLog;
    host->save_picture = SavePicture;
    host->saving_picture = SavingPictureNow;
    host->effect_tab = EffectTab;
    host->tab_effect = TabEffect;
    host->set_tab_effect = SetTabEffect;
    host->describe_effect = DescribeEffect;
    host->check_effect = CheckEffect;
    host->read_texture = ReadTexture;
    host->redraw = Redraw;
    host->accessory_state = AccessoryState;
    host->set_accessory_state = SetAccessoryState;
    host->light = Light;
    host->set_light = SetLight;
}

} // namespace mikudancestudio
