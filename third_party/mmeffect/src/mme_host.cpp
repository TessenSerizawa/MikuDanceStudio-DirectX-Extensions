// Device callbacks shared by the renderer and the embedded effect engine.
#include "mme_host_api.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>
#include <wrl/client.h>

#include "mmhack_state.h"
#include "mme_abi.h"
#include "mmeffect/mme_ui.h"
#include "mmeffect/mme_log.h"
#include "mmeffect/mme_util.h"
#include "mmeffect/mme_context.h"
#include "mmeffect/model_data.h"
#include "mmeffect/device_initialization.h"
#include "mmeffect/host_object_cache.h"
#include "mmeffect/emm_manager.h"
#include "mmeffect/material_bind.h"
#include "mmeffect/effect_engine.h"
#include "mmeffect/mme_dlg.h"
#include "mikudancestudio/particle_shape.hpp"
#include "mikudancestudio/subrecord_layout.hpp"
#include "mikudancestudio/model_layout.hpp"
#include "mikudancestudio/accessory_layout.hpp"

extern "C" void __cdecl MmeHostInitializeRuntime(HINSTANCE instance) {
    mme::MmeUiInitializeRuntime(instance);
}

extern "C" void __cdecl MmeHostShutdownRuntime() {
    mme::MmeUiShutdownRuntime();
}

namespace {

using Microsoft::WRL::ComPtr;
using mme::HostObjectKind;
using PathProvider = const wchar_t* (__cdecl*)(int);

struct MmeHostDeviceState {
    mme::DeviceInitialization initialization;
    IDirect3DSurface9* trackedRT = nullptr; // Borrowed identity of the main target.
    bool endSceneFired = false;

    void FinishScene(IDirect3DDevice9* device)
    {
        if (endSceneFired)
            return;
        OnEndScene(device);
        endSceneFired = true;
    }
};

MmeHostDeviceState g_host;
PathProvider g_modelPath = nullptr;
PathProvider g_accessoryPath = nullptr;

std::vector<mme::HostObjectSource> SceneObjects()
{
    const int models = ExpGetPmdNum();
    const int accessories = ExpGetAcsNum();
    std::vector<mme::HostObjectSource> objects;
    objects.reserve(models + accessories);
    for (int i = 0; i < models; ++i) {
        auto* model = static_cast<mikudancestudio::mdl::ModelRecord*>(ExpGetPmdID(i));
        if (model)
            objects.push_back({reinterpret_cast<uintptr_t>(model), HostObjectKind::Model,
                               i, model->indexBuffer});
    }
    for (int i = 0; i < accessories; ++i) {
        auto* accessory = static_cast<mikudancestudio::mdl::AccessoryRecord*>(ExpGetAcsID(i));
        if (accessory)
            objects.push_back({reinterpret_cast<uintptr_t>(accessory), HostObjectKind::Accessory,
                               i, accessory->mesh});
    }
    return objects;
}

// Effect files dropped on the main window, applied once their model is registered.
struct PendingEffect {
    unsigned long long object;
    std::wstring path;
    int material; // -1: the whole object
};
std::vector<PendingEffect> g_pendingEffects;

using mikudancestudio::ParticlePoint;

int ModelParticleShape(const mikudancestudio::mdl::ModelRecord* model)
{
    if (model == nullptr || model->indices == nullptr)
        return 0;
    const bool pmx = model->physicsMode == 2;
    if (pmx ? model->pmxVertices == nullptr : model->rawVertices == nullptr)
        return 0;
    std::vector<ParticlePoint> points(model->vertexCount);
    for (size_t i = 0; i < points.size(); ++i) {
        const float* p = pmx ? model->pmxVertices[i].position : model->rawVertices[i].position;
        points[i] = {p[0], p[1], p[2]};
    }
    const std::vector<std::uint32_t> indices(model->indices, model->indices + model->indexCount);
    return static_cast<int>(mikudancestudio::FindParticleShape(points, indices));
}

int AccessoryParticleShape(const mikudancestudio::mdl::AccessoryRecord* accessory)
{
    ID3DXMesh* mesh = accessory != nullptr ? accessory->mesh : nullptr;
    if (mesh == nullptr)
        return 0;
    const DWORD stride = mesh->GetNumBytesPerVertex();
    std::vector<ParticlePoint> points(mesh->GetNumVertices());
    std::vector<std::uint32_t> indices(static_cast<size_t>(mesh->GetNumFaces()) * 3);
    void* data = nullptr;
    // A position always comes first in the vertices of an .x file.
    if (stride < sizeof(ParticlePoint) || FAILED(mesh->LockVertexBuffer(D3DLOCK_READONLY, &data)))
        return 0;
    for (size_t i = 0; i < points.size(); ++i)
        std::memcpy(&points[i], static_cast<const char*>(data) + i * stride, sizeof(ParticlePoint));
    mesh->UnlockVertexBuffer();
    if (FAILED(mesh->LockIndexBuffer(D3DLOCK_READONLY, &data)))
        return 0;
    const bool wide = (mesh->GetOptions() & 1) != 0; // D3DXMESH_32BIT
    for (size_t i = 0; i < indices.size(); ++i)
        indices[i] = wide ? static_cast<const DWORD*>(data)[i] : static_cast<const WORD*>(data)[i];
    mesh->UnlockIndexBuffer();
    return static_cast<int>(mikudancestudio::FindParticleShape(points, indices));
}

void ApplyPendingEffects() {
    if (g_pendingEffects.empty())
        return;
    std::vector<PendingEffect> pending;
    pending.swap(g_pendingEffects);
    for (const auto& item : pending) {
        auto* const context = mme::MmeGetContext();
        mme::ModelData* const model = context ? context->findModel(item.object) : nullptr;
        if (model == nullptr)
            continue; // the model is gone
        const std::string path = mme::MmeWideToAnsi(item.path.c_str());
        const size_t dot = path.find_last_of('.');
        if (item.material < 0 && dot != std::string::npos && _stricmp(path.c_str() + dot, ".emd") == 0) {
            mme::MmeEmdLoad(path.c_str(), std::vector<mme::ModelData*>(1, model));
        } else {
            mme::MmeAssignEffect(item.object, item.material, path);
        }
    }
    mme::MmeDlgRefreshAssignments(true);
}

void RegisterObject(IDirect3DDevice9* device, mme::HostObject& object, int index)
{
    const bool model = object.kind == HostObjectKind::Model;
    const auto path = model ? g_modelPath : g_accessoryPath;
    const wchar_t* widePath = path ? path(index) : nullptr;
    // Keep the original path for file access and UI, even for non-SJIS names.
    if (widePath)
        object.filename = mme::MmeWideToAnsi(widePath);
    else if (const char* name = model ? ExpGetPmdFilename(index) : ExpGetAcsFilename(index))
        object.filename = name;

    const int count = model ? ExpGetPmdMatNum(index) : ExpGetAcsMatNum(index);
    if (model && widePath)
        object.materials = MmhReadMaterials(widePath);
    OnCreateModel(device, object.id, object.filename.c_str(), model, count, nullptr, nullptr);
    auto* const context = mme::MmeGetContext();
    if (auto* entry = context ? context->findModel(object.id) : nullptr) {
        if (widePath)
            entry->setDisplayFilename(widePath);
        entry->setParticleShape(
            model ? ModelParticleShape(static_cast<const mikudancestudio::mdl::ModelRecord*>(
                        ExpGetPmdID(index)))
                  : AccessoryParticleShape(
                        static_cast<const mikudancestudio::mdl::AccessoryRecord*>(
                            ExpGetAcsID(index))));
    }
}

IDirect3DSurface9* CurrentRenderTarget(IDirect3DDevice9& device)
{
    ComPtr<IDirect3DSurface9> target;
    device.GetRenderTarget(0, &target);
    return target.Get();
}

void SyncSceneObjects(IDirect3DDevice9* device)
{
    g_mmh.objects.synchronize(SceneObjects(),
        [device](mme::HostObjectId id) { OnDeleteModel(device, id); },
        [device](mme::HostObject& object, int index) { RegisterObject(device, object, index); },
        [](const mme::HostObjectSource& source) {
            return source.kind == HostObjectKind::Model
                ? ExpGetPmdOrder(source.index) : ExpGetAcsOrder(source.index);
        });
}

} // namespace

void __cdecl MmeHostSetPathProviders(const wchar_t* (__cdecl* model_path)(int),
                                     const wchar_t* (__cdecl* acs_path)(int))
{
    g_modelPath = model_path;
    g_accessoryPath = acs_path;
}

void __cdecl MmeHostSetMainWindow(HWND window)
{
    g_mmh.mainWindow = window;
    if (g_mmh.presentWindow == nullptr)
        g_mmh.presentWindow = window;

    // [Original MMHack DllMain] Enable debug mode if MMEffect.debug exists in the EXE directory
    // (the x64 original checks beside MMHack.dll, which shares the host EXE directory).
    // Probe only once (the host bridge may call this function repeatedly during per-frame refresh).
    static bool debugProbed = false;
    if (!debugProbed) {
        debugProbed = true;
        if (!g_mmh.debugMode) {
            char modulePath[MAX_PATH];
            if (GetModuleFileNameA(nullptr, modulePath, MAX_PATH) > 0) {
                char* slash = strrchr(modulePath, '\\');
                std::string debugFile =
                    (slash != nullptr)
                        ? std::string(modulePath, slash - modulePath + 1) +
                              "MMEffect.debug"
                        : std::string("MMEffect.debug");
                FILE* fp = nullptr;
                if (fopen_s(&fp, debugFile.c_str(), "rb") == 0 && fp != nullptr) {
                    g_mmh.debugMode = true;
                    fclose(fp);
                }
            }
        }
    }
}

void __cdecl MmeHostSetStandardEffect(void* effect)
{
    if (!effect || g_mmh.currentEffect)
        return;
    auto* fx = static_cast<ID3DXEffect*>(effect);
    g_mmh.techniques.clear();
    for (const auto& technique : g_tecTable) {
        if (const auto handle = fx->GetTechniqueByName(technique.name))
            g_mmh.techniques[handle] = &technique;
    }
    g_mmh.currentEffect = fx;
}

void __cdecl MmeHostReadMaterialNames(const wchar_t* model_path, int english,
                                      MmeHostNameSink sink, void* context)
{
    if (model_path == nullptr || sink == nullptr)
        return;
    for (const auto& m : MmhReadMaterials(model_path))
        sink(context, (english != 0 && !m.englishName.empty() ? m.englishName : m.japaneseName).c_str());
}

void __cdecl MmeHostSetDrawnWindow(HWND window)
{
    g_mmh.presentWindow = window;
}

void __cdecl MmeHostNotifyPmmLoaded(const wchar_t* path)
{
    if (path == nullptr || path[0] == L'\0')
        return;
    g_mmh.projects.pendingLoad = path;
}

void __cdecl MmeHostNotifyPmmSaved(const wchar_t* path)
{
    if (path == nullptr || path[0] == L'\0')
        return;
    g_mmh.projects.pendingSaves.emplace_back(path);
}

void __cdecl MmeHostRecordTextureFile(const wchar_t* path, IDirect3DBaseTexture9* texture,
                                     IDirect3DTexture9* const* toonSlots)
{
    if (path && *path)
        MmhRecordTextureFile(path, texture, toonSlots);
}

void __cdecl MmeHostAssignEffectFile(unsigned long long object_id, const wchar_t* path)
{
    if (path != nullptr && path[0] != L'\0')
        g_pendingEffects.push_back({object_id, path, -1});
}

void __cdecl MmeHostAssignMaterialEffect(unsigned long long object_id, int material, const wchar_t* path)
{
    g_pendingEffects.push_back({object_id, path != nullptr ? path : L"", material < 0 ? -1 : material});
}

int __cdecl MmeHostEffectState(unsigned long long object_id, int material, wchar_t* path, int capacity)
{
    auto* const context = mme::MmeGetContext();
    mme::ModelData* const model = context ? context->findModel(object_id) : nullptr;
    if (model == nullptr || path == nullptr || capacity <= 0)
        return -1;
    std::string file;
    if (material < 0) {
        file = model->effectFile();
    } else {
        const auto found = model->subsetEffects().find(material);
        if (found != model->subsetEffects().end())
            file = found->second;
    }
    wcsncpy_s(path, static_cast<size_t>(capacity), mme::MmeAnsiToWide(file.c_str()).c_str(), _TRUNCATE);
    const mme::MaterialBinding* const binding =
        file.empty() ? nullptr : context->effects.find({0, model, material < 0 ? -1 : material});
    return binding != nullptr && binding->effect != nullptr ? 1 : 0;
}

namespace {

struct EffectTab {
    unsigned turn = 0;
    mme::MmeAssignmentTarget target;
};

// In the order of the dialog's tabs.
std::vector<EffectTab> EffectTabs()
{
    std::vector<EffectTab> tabs;
    if (const auto* const context = mme::MmeGetContext()) {
        tabs.emplace_back();
        for (const auto& pass : context->renderPassList)
            if (pass.offscreen)
                tabs.push_back({pass.turnId, {pass.carrier, pass.offscreen}});
    }
    return tabs;
}

void CopyText(const std::string& text, wchar_t* out, int capacity)
{
    if (out != nullptr && capacity > 0)
        wcsncpy_s(out, static_cast<size_t>(capacity), mme::MmeAnsiToWide(text.c_str()).c_str(), _TRUNCATE);
}

} // namespace

int __cdecl MmeHostEffectTab(int tab, unsigned long long* owner, wchar_t* name, int name_capacity,
                             wchar_t* description, int description_capacity, wchar_t* defaults,
                             int defaults_capacity)
{
    const auto tabs = EffectTabs();
    if (tab >= 0 && static_cast<size_t>(tab) < tabs.size()) {
        const auto& target = tabs[static_cast<size_t>(tab)].target;
        if (owner != nullptr)
            *owner = target.owner != nullptr ? target.owner->objectId() : 0;
        CopyText(target.resource ? target.resource->name : "Main", name, name_capacity);
        CopyText(target.resource ? target.resource->description : "Main Render Target", description,
                 description_capacity);
        std::string rules;
        if (target.resource)
            for (const auto& rule : target.resource->defaultEffectMap)
                rules += rule.first + "=" + rule.second + "; ";
        else
            rules = mme::MmeEmmDefaultEffect();
        CopyText(rules, defaults, defaults_capacity);
    }
    return static_cast<int>(tabs.size());
}

int __cdecl MmeHostTabEffect(int tab, unsigned long long object_id, int material, int* shown,
                             wchar_t* path, int capacity)
{
    const auto tabs = EffectTabs();
    auto* const context = mme::MmeGetContext();
    mme::ModelData* const model = context ? context->findModel(object_id) : nullptr;
    if (model == nullptr || tab < 0 || static_cast<size_t>(tab) >= tabs.size())
        return -1;
    const auto& [turn, target] = tabs[static_cast<size_t>(tab)];
    const int subset = material < 0 ? -1 : material;
    const std::string& file = target.effectPath(model, subset);
    *shown = target.shown(model, subset) ? 1 : 0;
    CopyText(file, path, capacity);
    const mme::MaterialBinding* const binding =
        file.empty() ? nullptr : context->effects.find({turn, model, subset}, true);
    return binding != nullptr && binding->effect != nullptr ? 1 : 0;
}

int __cdecl MmeHostSetTabEffect(int tab, unsigned long long object_id, int material, int action,
                                const wchar_t* path)
{
    const auto tabs = EffectTabs();
    auto* const context = mme::MmeGetContext();
    mme::ModelData* const model = context ? context->findModel(object_id) : nullptr;
    if (model == nullptr || tab < 0 || static_cast<size_t>(tab) >= tabs.size())
        return 0;
    const auto& target = tabs[static_cast<size_t>(tab)].target;
    const int subset = material < 0 ? -1 : material;
    if (action == 1 || action == 2) {
        target.setShown(model, subset, action == 1);
    } else if (model->renderClass() != mme::kSasOrderStandard) {
        return -1; // the dialog does not offer it either
    } else if (action == 3) {
        target.reset(model, subset);
    } else {
        const std::string file = path != nullptr ? mme::MmeWideToAnsi(path) : std::string();
        const size_t dot = file.find_last_of('.');
        if (dot != std::string::npos && _stricmp(file.c_str() + dot, ".emd") == 0) {
            if (subset >= 0)
                return -1;
            if (!mme::MmeEmdLoad(file.c_str(), std::vector<mme::ModelData*>(1, model), target))
                return -2;
        } else {
            if (!file.empty()) {
                const auto loaded = mme::MmeEngineLoadEffectFile(context->device(), file.c_str());
                if (loaded == nullptr)
                    return -2;
                if (loaded->effect == nullptr) {
                    const std::string error = loaded->errorText;
                    mme::MmeEngineUnloadEffectFile(file.c_str(), loaded);
                    mme::MmeLogEffectError(file, error);
                    return -2;
                }
                if (mme::SasGetScriptOrder(loaded->sas) != mme::kSasOrderStandard)
                    return -1;
            }
            target.assign(model, subset, file);
        }
    }
    mme::MmeDlgRefreshAssignments(true);
    return 1;
}

void __cdecl MmeHostReloadEffects(void)
{
    mme::MmeUiReloadAllEffects();
}

const char* __cdecl MmeHostLogText(void)
{
    return mme::MmeGetLogDialogText();
}

int __cdecl MmeHostMaterialEdge(unsigned long long object_id, int material, float* colour, float* info)
{
    auto* const context = mme::MmeGetContext();
    const mme::ModelData* const entry = context ? context->findModel(object_id) : nullptr;
    if (entry == nullptr || !entry->isModel() || material < 0)
        return 0;
    const auto* model = reinterpret_cast<const mikudancestudio::mdl::ModelRecord*>(
        static_cast<uintptr_t>(object_id));
    if (model->materials == nullptr || static_cast<unsigned int>(material) >= model->materialCount)
        return 0;
    const auto& record = model->materials[material];
    std::memcpy(colour, record.edgeColor, sizeof(record.edgeColor));
    // The loaders keep the PMD / PMX "draw edge" flag (PMX bit 0x10) in this field.
    info[0] = record.doubleSided != 0 ? 1.0f : 0.0f;
    info[1] = record.edgeSize > 0.0f ? record.edgeSize : 1.0f;
    info[2] = model->edgeScale;
    info[3] = 1.0f; // these values are valid
    return 1;
}

void __cdecl MmeHostSetParticleGuard(int enabled)
{
    mme::MmeSetParticleGuard(enabled != 0);
}

int __cdecl MmeHostObjectEffect(unsigned long long object_id, int* scene_effect, int* particle)
{
    auto* const context = mme::MmeGetContext();
    mme::ModelData* const model = context ? context->findModel(object_id) : nullptr;
    if (model == nullptr || (!model->effectFile().empty() && mme::MmeActiveModelBinding(model) == nullptr))
        return 0;
    *scene_effect = model->renderClass() != 0 ? 1 : 0;
    *particle = mme::MmeIsParticleBody(model) ? 1 : 0;
    return 1;
}

int __cdecl MmeHostEffectsActive(void)
{
    return (g_host.initialization.IsReady() && !g_mmh.effectsDisabled) ? 1 : 0;
}

// ---------------------------------------------------------------------------
// Per-frame interception points
// ---------------------------------------------------------------------------

HRESULT __cdecl MmeHostClear(IDirect3DDevice9* device, unsigned long rect_count,
                               const D3DRECT* rects, unsigned long flags,
                               D3DCOLOR color, float z, unsigned long stencil)
{
    auto* surf = CurrentRenderTarget(*device);
    if (g_host.trackedRT == nullptr || !g_host.initialization.IsReady() ||
        g_mmh.effectsDisabled) {
        return device->Clear(rect_count, rects, flags, color, z, stencil);
    }
    int mainTarget = 0;
    if (surf == g_host.trackedRT && (flags & D3DCLEAR_TARGET) != 0) {
        g_mmh.clearColor = color;
        mainTarget = 1;
    }
    return OnClear(device, rect_count, rects, flags, color, z, stencil, mainTarget);
}

HRESULT __cdecl MmeHostBeginScene(IDirect3DDevice9* device, int not_edit_mode)
{
    g_host.endSceneFired = false;
    g_mmh.notEditMode = not_edit_mode;
    g_mmh.frameTime = ExpGetFrameTime();

    if (!g_host.initialization.EnsureReady(
        [device] { return Initialize(device); },
        [] {
            const char* msg = (g_mmh.currentEffect != nullptr)
                ? "Initialize Error"
                : "Initialize Error: failed to load default effect file. "
                  "Please check video card capability.";
            MessageBoxA(g_mmh.mainWindow, msg, "MikuMikuEffect", MB_ICONERROR);
            g_mmh.effectsDisabled = true;
        }))
        return S_OK; // Original failure returns 0 without real BeginScene.

    const HRESULT result = device->BeginScene();
    if (result != S_OK)
        return result;

    SyncSceneObjects(device);
    ApplyPendingEffects(); // MikuDanceStudio extension: dropped .fx / .emd files
    g_mmh.world.capture(*device);
    g_host.trackedRT = CurrentRenderTarget(*device);

    g_mmh.draw.subset = -1;
    g_mmh.draw.order = 0;
    OnBeginScene(device);
    return S_OK;
}

void __cdecl MmeHostPreRenderTargetCopy(IDirect3DDevice9* device,
                                        IDirect3DSurface9* source)
{
    // Only a read of the target bound at BeginScene needs the final effects.
    if (device && source && source == g_host.trackedRT)
        g_host.FinishScene(device);
}

HRESULT __cdecl MmeHostEndScene(IDirect3DDevice9* device)
{
    g_host.FinishScene(device);
    return device->EndScene();
}

// ---------------------------------------------------------------------------
// Draw interception points
// ---------------------------------------------------------------------------

namespace {

IDirect3DBaseTexture9* BoundTexture(IDirect3DDevice9& device, DWORD stage)
{
    ComPtr<IDirect3DBaseTexture9> texture;
    device.GetTexture(stage, &texture);
    return texture.Get();
}

MmhDrawTextures FixedFunctionTextures(IDirect3DDevice9& device, bool model)
{
    MmhDrawTextures textures;
    textures.diffuse = !model;
    // Stage zero is reserved for toon shading on PMD/PMX meshes.
    for (DWORD stage = model ? 1 : 0; stage < 3; ++stage) {
        DWORD operation = D3DTOP_DISABLE;
        device.GetTextureStageState(stage, D3DTSS_COLOROP, &operation);
        if (operation == D3DTOP_DISABLE)
            break;
        auto* texture = BoundTexture(device, stage);
        if (!texture)
            continue;

        DWORD transform = 0;
        device.GetTextureStageState(stage, D3DTSS_TEXTURETRANSFORMFLAGS, &transform);
        if (transform != D3DTTFF_COUNT2) {
            textures.base = texture;
            continue;
        }
        textures.sphere = texture;
        DWORD coordinates = 0;
        device.GetTextureStageState(stage, D3DTSS_TEXCOORDINDEX, &coordinates);
        // A subtexture on any active stage takes priority, even when a
        // later stage supplies the sphere texture.
        if (coordinates != D3DTSS_TCI_CAMERASPACENORMAL)
            textures.mode = MMH_SPHERE_SUBTEXTURE;
        else if (textures.mode != MMH_SPHERE_SUBTEXTURE)
            textures.mode = operation == D3DTOP_ADD ? MMH_SPHERE_ADD : MMH_SPHERE_MULTIPLY;
    }
    return textures;
}

MmhDrawTextures EffectTextures(IDirect3DDevice9& device, ID3DXEffect& effect)
{
    MmhDrawTextures textures;
    textures.effectFile = true;
    const auto it = g_mmh.techniques.find(effect.GetCurrentTechnique());
    if (it != g_mmh.techniques.end()) {
        const auto& technique = *it->second;
        textures.diffuse = technique.diffuse;
        if (technique.base)
            textures.base = BoundTexture(device, 1);
        if (technique.sphere != SphereSampler::None) {
            textures.sphere = BoundTexture(device, technique.base ? 2 : 1);
            textures.mode = technique.sphere == SphereSampler::Subtexture
                ? MMH_SPHERE_SUBTEXTURE : MMH_SPHERE_MULTIPLY;
        }
    }
    BOOL additive = FALSE;
    effect.GetBool("spadd", &additive);
    if (textures.mode == MMH_SPHERE_MULTIPLY && additive)
        textures.mode = MMH_SPHERE_ADD;
    return textures;
}

MmhDrawTextures CaptureTextures(IDirect3DDevice9& device)
{
    ComPtr<IDirect3DVertexShader9> shader;
    device.GetVertexShader(&shader);
    if (!shader)
        return FixedFunctionTextures(device, g_mmh.draw.isModel());
    return g_mmh.currentEffect ? EffectTextures(device, *g_mmh.currentEffect) : MmhDrawTextures{};
}

void SelectDrawObject(int order)
{
    auto& draw = g_mmh.draw;
    if (!order || draw.order != order) {
        const auto* object = order ? g_mmh.objects.atOrder(order) : nullptr;
        if (!object) {
            draw = {};
            return;
        }
        draw.order = order;
        draw.id = object->id;
        draw.kind = object->kind;
    }
    draw.subset = ExpGetCurrentMaterial();
    draw.pass = ExpGetCurrentTechnic();
}

}  // namespace

// While effects are active the engine reissues the draw.
HRESULT __cdecl MmeHostDrawPrimitive(IDirect3DDevice9* device,
                                       D3DPRIMITIVETYPE type,
                                       unsigned int start_vertex,
                                       unsigned int primitive_count)
{
    if (g_mmh.effectsDisabled || g_host.endSceneFired) {
        return device->DrawPrimitive(type, start_vertex, primitive_count);
    }
    g_mmh.draw = {};
    g_mmh.textures.effectFile = false;
    OnDrawPrimitive(device, type, start_vertex, primitive_count);
    return 0;
}

HRESULT __cdecl MmeHostDrawIndexedPrimitive(IDirect3DDevice9* device,
                                              D3DPRIMITIVETYPE type,
                                              int base_vertex_index,
                                              unsigned int min_vertex_index,
                                              unsigned int vertex_count,
                                              unsigned int start_index,
                                              unsigned int primitive_count)
{
    if (g_mmh.effectsDisabled || g_host.endSceneFired) {
        return device->DrawIndexedPrimitive(type, base_vertex_index, min_vertex_index,
                                            vertex_count, start_index, primitive_count);
    }

    SelectDrawObject(ExpGetCurrentObject());
    DWORD blend = 0;
    device->GetRenderState(D3DRS_DESTBLEND, &blend);
    g_mmh.blendMode = blend == D3DBLEND_ONE;
    g_mmh.textures = CaptureTextures(*device);

    OnDrawIndexedPrimitive(device, type, base_vertex_index, min_vertex_index,
                           vertex_count, start_index, primitive_count);
    return 0;
}

// ---------------------------------------------------------------------------
// Device lifecycle
// ---------------------------------------------------------------------------
void __cdecl MmeHostOnLostDevice(IDirect3DDevice9* device)
{
    g_host.trackedRT = nullptr;
    g_host.endSceneFired = false;
    // BeginScene still reports the last object and draw type after a reset.
    g_mmh.textures.base = nullptr;
    g_mmh.textures.sphere = nullptr;
    if (!g_host.initialization.IsReady())
        return;
    OnLostDevice(device);
}

void __cdecl MmeHostOnResetDevice(IDirect3DDevice9* device)
{
    if (!g_host.initialization.IsReady())
        return;
    OnResetDevice(device);
}

void __cdecl MmeHostDestroyDevice(IDirect3DDevice9* device)
{
    // Cleanup may still read model filenames and materials, even after a failed Initialize.
    Cleanup(device);
    g_mmh.objects.clear();
    g_mmh.projects = {};
    g_mmh.draw = {};
    g_mmh.textures = {};
    g_mmh.texCache.clear();
    g_mmh.techniques.clear();
    g_mmh.currentEffect = nullptr;
    g_mmh.mainWindow = nullptr;
    g_mmh.presentWindow = nullptr;
    g_mmh.effectsDisabled = false;
    g_mmh.blendMode = 0;
    g_mmh.clearColor = 0;
    g_host.initialization.Reset();
    g_host.endSceneFired = false;
    g_host.trackedRT = nullptr;
}
