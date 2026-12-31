// The transparent-material sort (src/render/draw_order.cpp): what counts as
// transparent, the order the model pass gets, and the .draworder file.
#include <Windows.h>
#include <d3d9.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "../src/render/draw_order_settings.hpp"
#include "../src/render/draw_order_sort.hpp"
#include "mikudancestudio/d3d_wrapper.hpp"
#include "mikudancestudio/draw_order.hpp"
#include "mikudancestudio/mmd_app.hpp"
#include "mikudancestudio/model.hpp"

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
int failures;
void Check(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

void TestSort() {
    using namespace draw_order;
    using Order = std::vector<std::uint32_t>;
    Check(BackToFront({{1, 0}, {3, 1}, {2, 2}}) == Order{1, 2, 0}, "far to near");
    Check(BackToFront({{1.0f, 0}, {1.05f, 1}, {1.02f, 2}}) == Order{0, 1, 2}, "the same depth keeps the file order");
    // Layers 0.04 apart must not chain up into one big group.
    std::vector<Item> layers;
    for (std::uint32_t i = 0; i < 20; ++i)
        layers.push_back({1.0f + 0.04f * static_cast<float>(i), i});
    const Order order = BackToFront(layers);
    bool sorted = true;
    for (std::size_t i = 0; i < order.size(); ++i)
        for (std::size_t j = i + 1; j < order.size(); ++j)
            sorted = sorted && layers[order[j]].depth <= layers[order[i]].depth + kSameDepth + 1e-4f;
    Check(sorted, "many close layers are sorted");
    Check(StillGood(layers, order), "a fresh order is good");
    Check(StillGood({{1.0f, 0}, {1.12f, 1}}, {0, 1}), "a small change keeps the order");
    Check(!StillGood({{1.0f, 0}, {1.2f, 1}}, {0, 1}), "a large change does not");
    Check(!StillGood({{1.0f, 0}}, {0, 1}), "another number of materials does not");
    std::vector<float> depths = {9, 1, 5, 3, 7, 8, 6, 4};
    Check(RepresentativeDepth(depths) == 2.0f, "the nearest quarter counts");
    AlphaCoverage lace, sheer, soft;
    lace.Add(0, 50), lace.Add(255, 45), lace.Add(128, 5);
    sheer.Add(128, 60), sheer.Add(255, 40);
    soft.Add(0, 100);
    Check(!lace.Translucent() && sheer.Translucent() && !soft.Translucent(), "cut-outs are not translucent");
}

// Only what the sort calls.
struct Device {
    void** vtable;
    D3DMATRIX world, view;
};
HRESULT WINAPI GetTransform(IDirect3DDevice9* p, D3DTRANSFORMSTATETYPE type, D3DMATRIX* out) {
    *out = type == D3DTS_VIEW ? reinterpret_cast<Device*>(p)->view : reinterpret_cast<Device*>(p)->world;
    return S_OK;
}
struct Texture {
    void** vtable;
    unsigned char pixels[2 * 4]; // left texel, right texel
    int locks = 0;
};
HRESULT WINAPI LevelDesc(void*, UINT, D3DSURFACE_DESC* out) {
    *out = {};
    out->Format = D3DFMT_A8R8G8B8;
    out->Width = 2;
    out->Height = 1;
    return S_OK;
}
HRESULT WINAPI LockRect(void* p, UINT, D3DLOCKED_RECT* out, const RECT*, DWORD flags) {
    Check(flags == D3DLOCK_READONLY, "the texture is only read");
    auto* texture = static_cast<Texture*>(p);
    ++texture->locks;
    out->pBits = texture->pixels;
    out->Pitch = 8;
    return S_OK;
}
HRESULT WINAPI UnlockRect(void* p, UINT) {
    --static_cast<Texture*>(p)->locks;
    return S_OK;
}

// One quad-less model: material i is a triangle at z[i], all on one bone.
struct Model {
    // 600 KB: two of them do not fit on the stack.
    std::unique_ptr<mdl::ModelRecord> owner = std::make_unique<mdl::ModelRecord>();
    mdl::ModelRecord& record = *owner;
    std::vector<mdl::ModelMaterialRecord> materials;
    std::vector<mdl::PmxVertex> vertices;
    std::vector<std::int32_t> indices;
    std::vector<mdl::BoneRecord> bones{1};
    int buffer = 0;
    Model(const std::vector<float>& z, int order, const wchar_t* path) : materials(z.size()) {
        for (std::size_t i = 0; i < z.size(); ++i) {
            for (int k = 0; k < 3; ++k) {
                mdl::PmxVertex vertex{};
                vertex.position[0] = k == 1 ? 1.0f : 0.0f;
                vertex.position[1] = k == 2 ? 1.0f : 0.0f;
                vertex.position[2] = z[i];
                vertex.uv[0] = 0.25f;
                vertex.uv[1] = 0.5f;
                vertex.weightType = mdl::PmxWeightType::bdef1;
                indices.push_back(static_cast<std::int32_t>(vertices.size()));
                vertices.push_back(vertex);
            }
            materials[i].faceVertexCount = 3;
            materials[i].diffuse[3] = 1.0f;
        }
        for (int k = 0; k < 4; ++k)
            bones[0].matInit[k * 5] = 1.0f;
        record.loadComplete = 1;
        record.physicsMode = 2;
        record.comboSelIndex = static_cast<unsigned char>(order);
        record.materialCount = static_cast<std::uint32_t>(z.size());
        record.materials = materials.data();
        record.vertexCount = static_cast<std::uint32_t>(vertices.size());
        record.pmxVertices = vertices.data();
        record.indexCount = static_cast<std::uint32_t>(indices.size());
        record.indices = indices.data();
        record.boneCount = 1;
        record.boneTable = bones.data();
        record.vertexBuffer = reinterpret_cast<IDirect3DVertexBuffer9*>(&buffer);
        wcscpy_s(record.path, path);
    }
};

using Steps = std::vector<std::pair<const mdl::ModelRecord*, int>>; // -1: the whole model
struct Scene {
    std::unique_ptr<MMDApp> app = std::make_unique<MMDApp>();
    std::unique_ptr<D3DRenderer> renderer = std::make_unique<D3DRenderer>();
    void* deviceTable[119] = {};
    Device device{deviceTable, {}, {}};
    Scene() {
        std::memset(&app->state, 0, sizeof app->state);
        app->Renderer() = renderer.get();
        deviceTable[45] = reinterpret_cast<void*>(&GetTransform);
        for (int k = 0; k < 4; ++k)
            device.world.m[k][k] = device.view.m[k][k] = 1.0f;
        device.view.m[3][2] = 50.0f;
    }
    Steps Plan() {
        Steps steps;
        for (const MaterialRun& run : PlanMaterialRuns(app.get(), reinterpret_cast<IDirect3DDevice9*>(&device))) {
            if (run.all)
                steps.emplace_back(run.model, -1);
            for (const std::uint32_t material : run.materials)
                steps.emplace_back(run.model, static_cast<int>(material));
        }
        return steps;
    }
};

void TestPlan() {
    Scene scene;
    Model a({0, 1, 2, 3}, 2, L"draw_order_a.pmx"), b({2.5f, -1}, 1, L"draw_order_b.pmx");
    const mdl::ModelRecord *pa = &a.record, *pb = &b.record;
    scene.app->ModelSlot(0) = &a.record;
    scene.app->ModelSlot(3) = &b.record;
    a.materials[0].diffuse[3] = a.materials[2].diffuse[3] = a.materials[3].diffuse[3] = 0.5f;
    b.materials[0].diffuse[3] = 0.5f;
    Check(scene.Plan() == Steps{{pb, -1}, {pa, -1}}, "without the setting: whole models in the draw order");

    DrawOrderSettings settings;
    settings.sort = true;
    SetDrawOrder(pa, settings);
    Check(scene.Plan() == Steps{{pb, -1}, {pa, 1}, {pa, 3}, {pa, 2}, {pa, 0}}, "opaque first, then far to near");
    SetDrawOrder(pb, settings);
    Check(scene.Plan() == Steps{{pb, 1}, {pa, 1}, {pa, 3}, {pb, 0}, {pa, 2}, {pa, 0}}, "sorted across models");

    for (int k = 0; k < 4; ++k) // from behind
        scene.device.view.m[2][2] = -1.0f;
    Check(scene.Plan() == Steps{{pb, 1}, {pa, 1}, {pa, 0}, {pa, 2}, {pb, 0}, {pa, 3}}, "the camera turns the order");
    scene.device.view.m[2][2] = 1.0f;

    a.bones[0].matInit[14] = 10.0f; // the model walks away
    Check(scene.Plan() == Steps{{pb, 1}, {pa, 1}, {pa, 3}, {pa, 2}, {pa, 0}, {pb, 0}}, "bones move the materials");
    a.bones[0].matInit[14] = 0.0f;

    settings.materials[3] = MaterialRule::Fixed;
    settings.materials[1] = MaterialRule::Transparent;
    SetDrawOrder(pa, settings);
    SetDrawOrder(pb, DrawOrderSettings());
    Check(scene.Plan() == Steps{{pb, -1}, {pa, 3}, {pa, 2}, {pa, 1}, {pa, 0}}, "rules per material");

    a.materials[2].diffuse[3] = 0.98000002f;
    Check(scene.Plan() == Steps{{pb, -1}, {pa, 2}, {pa, 3}, {pa, 1}, {pa, 0}}, "alpha 0.98 is MMD's opaque");
    a.record.additiveBlend = 1;
    Check(scene.Plan() == Steps{{pb, -1}, {pa, -1}}, "additive models stay as they are");
}

void TestTexture() {
    Scene scene;
    void* table[22] = {};
    table[17] = reinterpret_cast<void*>(&LevelDesc);
    table[19] = reinterpret_cast<void*>(&LockRect);
    table[20] = reinterpret_cast<void*>(&UnlockRect);
    Texture texture{table, {0, 0, 0, 128, 0, 0, 0, 255}};
    wchar_t name[] = L"atlas.png";
    scene.renderer->resourcePool[0].path = name;
    scene.renderer->resourcePool[0].texture = reinterpret_cast<IDirect3DTexture9*>(&texture);
    Model model({0, 1}, 1, L"draw_order_t.pmx");
    for (auto& material : model.materials)
        wcscpy_s(material.texturePath, name);
    for (int k = 3; k < 6; ++k)
        model.vertices[k].uv[0] = -0.25f; // wraps to the right texel
    const std::vector<bool> transparent = TransparentMaterials(scene.renderer.get(), &model.record);
    Check(transparent == std::vector<bool>{true, false} && texture.locks == 0,
          "only the part of an atlas that a material uses counts");
}

void TestFile() {
    wchar_t folder[MAX_PATH], path[MAX_PATH];
    GetTempPathW(MAX_PATH, folder);
    swprintf_s(path, MAX_PATH, L"%sdraw_order_test_%lu.pmx", folder, GetCurrentProcessId());
    const std::wstring file = std::wstring(path) + L".draworder";
    Model model({0, 1}, 1, path);
    DrawOrderSettings settings;
    settings.sort = true;
    settings.materials[0] = MaterialRule::Fixed;
    settings.materials[12] = MaterialRule::Transparent;
    Check(SaveDrawOrder(&model.record, settings), "saved");
    const DrawOrderSettings loaded = DrawOrderOf(&model.record);
    Check(loaded.sort && loaded.materials == settings.materials, "loaded with the model");
    // The memory of a deleted model is used for another one.
    int other = 0;
    model.record.vertexBuffer = reinterpret_cast<IDirect3DVertexBuffer9*>(&other);
    wcscpy_s(model.record.path, L"draw_order_none.pmx");
    Check(!DrawOrderOf(&model.record).sort, "another model in the same memory has its own settings");
    wcscpy_s(model.record.path, path);
    Check(SaveDrawOrder(&model.record, DrawOrderSettings()) && GetFileAttributesW(file.c_str()) == INVALID_FILE_ATTRIBUTES,
          "the default needs no file");
    Check(SaveDrawOrder(&model.record, DrawOrderSettings()), "nor does saving it again");
}
} // namespace

int main() {
    TestSort();
    TestPlan();
    TestTexture();
    TestFile();
    std::puts(failures == 0 ? "PASS" : "FAILED");
    return failures == 0 ? 0 : 1;
}
