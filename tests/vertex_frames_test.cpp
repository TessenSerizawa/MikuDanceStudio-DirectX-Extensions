// What the renderer learns about a model's skinning (src/model/vertex_frames.cpp):
// the rest pose, the direction of the bones, and vectors turned like normals.
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

#include "mikudancestudio/d3d9rhi/d3d9rhi.hpp"
#include "mikudancestudio/mmd_app.hpp"
#include "mikudancestudio/model.hpp"
#include "mikudancestudio/ported_funcs.hpp"

namespace mds = mikudancestudio;
namespace mdl = mikudancestudio::mdl;

namespace {
int failures;
void Check(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}
bool Is(const float* v, float x, float y, float z) {
    return std::fabs(v[0] - x) < 1e-5f && std::fabs(v[1] - y) < 1e-5f && std::fabs(v[2] - z) < 1e-5f;
}

std::shared_ptr<const mds::d3d9rhi::VertexFrames> attached;
UINT attachedCount;

// Only GetDevice is used; the device itself is passed on unread.
struct Device {
    virtual HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void**) { return E_NOINTERFACE; }
    virtual ULONG STDMETHODCALLTYPE AddRef() { return 2; }
    virtual ULONG STDMETHODCALLTYPE Release() { return 1; }
};
struct VertexBuffer final : IDirect3DVertexBuffer9 {
    Device device;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void**) override { return E_NOINTERFACE; }
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9** out) override {
        *out = reinterpret_cast<IDirect3DDevice9*>(&device);
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, const void*, DWORD, DWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, void*, DWORD*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE FreePrivateData(REFGUID) override { return E_NOTIMPL; }
    DWORD STDMETHODCALLTYPE SetPriority(DWORD) override { return 0; }
    DWORD STDMETHODCALLTYPE GetPriority() override { return 0; }
    void STDMETHODCALLTYPE PreLoad() override {}
    D3DRESOURCETYPE STDMETHODCALLTYPE GetType() override { return D3DRTYPE_VERTEXBUFFER; }
    HRESULT STDMETHODCALLTYPE Lock(UINT, UINT, void**, DWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Unlock() override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetDesc(D3DVERTEXBUFFER_DESC*) override { return E_NOTIMPL; }
};
} // namespace

namespace mikudancestudio::d3d9rhi {
bool SetVertexFrames(IDirect3DDevice9*, IDirect3DVertexBuffer9*, UINT count, std::shared_ptr<const VertexFrames> f) {
    attached = std::move(f);
    attachedCount = count;
    return true;
}
} // namespace mikudancestudio::d3d9rhi

int main() {
    auto app = std::make_unique<mds::MMDApp>();
    std::memset(static_cast<void*>(&app->state), 0, sizeof(app->state));
    mds::g_Block = app.get();
    VertexBuffer buffer;
    auto model = std::make_unique<mdl::ModelRecord>();
    std::vector<mdl::BoneRecord> bones(5);
    std::vector<mdl::PmxVertex> vertices(5);
    model->physicsMode = 2;
    model->vertexBuffer = &buffer;
    model->boneTable = bones.data();
    model->boneCount = 5;
    model->pmxVertices = vertices.data();
    model->vertexCount = 5;

    for (auto& b : bones) {
        b.matInit[0] = b.matInit[5] = b.matInit[10] = b.matInit[15] = 1;
        b.parent = b.tailBone = -1;
    }
    // Bone 1 is turned by 90 degrees about Z (+X becomes +Y) and moved.
    float* turned = bones[1].matInit;
    turned[0] = turned[5] = 0;
    turned[1] = 1;
    turned[4] = -1;
    turned[12] = 100;
    // 0 head, up; 1 hair, down from the head; 2 hair tip, no length;
    // 3 arm along X by an offset; 4 a root without tail or parent.
    bones[0].position[1] = 10;
    bones[0].tailOffset[1] = 2;
    bones[1].parent = 0;
    bones[1].position[1] = 12;
    bones[1].flags = mdl::kBoneFlagTailIsBone;
    bones[1].tailBone = 2;
    bones[2].parent = 1;
    bones[2].position[1] = 5;
    bones[2].flags = mdl::kBoneFlagTailIsBone;
    bones[3].tailOffset[0] = 4;

    const mdl::PmxWeightType types[5] = {mdl::PmxWeightType::bdef1, mdl::PmxWeightType::bdef2,
                                         mdl::PmxWeightType::bdef4, mdl::PmxWeightType::sdef,
                                         mdl::PmxWeightType::qdef};
    for (int i = 0; i < 5; ++i) {
        vertices[i].weightType = types[i];
        vertices[i].normal[2] = -1;
        vertices[i].position[0] = static_cast<float>(i);
        vertices[i].bone[0] = 1;
        vertices[i].bone[2] = vertices[i].bone[3] = -1;
        vertices[i].weight[0] = 0.5f;
    }
    vertices[2].bone[1] = 3;
    vertices[2].weight[1] = 0.5f;

    // ---- vectors turned by the bones ----
    std::vector<float> in, out(20);
    for (int i = 0; i < 5; ++i)
        in.insert(in.end(), {1, 0, 0, i % 2 ? -1.0f : 1.0f});
    Check(mds::RotateModelVectors(*model, in.data(), nullptr, 5, out.data()), "rotate");
    Check(Is(&out[0], 0, 1, 0) && out[3] == 1, "BDEF1: the bone's rotation, no translation");
    Check(Is(&out[4], 0.5f, 0.5f, 0) && out[7] == -1, "BDEF2: blended");
    Check(Is(&out[8], 0.5f, 0.5f, 0), "BDEF4: blended");
    const float diagonal = std::sqrt(0.5f);
    Check(Is(&out[12], diagonal, diagonal, 0), "SDEF: the blended rotation keeps the length");
    Check(Is(&out[16], 1, 0, 0), "QDEF is not skinned");
    const std::uint32_t origin[2] = {4, 0};
    Check(mds::RotateModelVectors(*model, in.data(), origin, 2, out.data()) && Is(&out[0], 1, 0, 0) &&
              Is(&out[4], 0, 1, 0),
          "copies follow the vertex they came from");

    // ---- rest pose ----
    mdl::PmdVertexMorphEntry base{};
    base.vertexIndex = 3;
    base.offset[0] = 7;
    model->morph0Table = &base;
    model->morph0Count = 1;
    vertices[3].position[0] = 99; // moved by a morph at the moment
    mds::AttachVertexFrames(model.get());
    Check(attached != nullptr && attachedCount == 5, "attached");
    if (attached) {
        std::vector<float> rest(30), axes(15);
        Check(attached->Rest(rest.data()) && Is(&rest[18], 7, 0, 0) && Is(&rest[12], 2, 0, 0) &&
                  Is(&rest[21], 0, 0, -1),
              "rest positions without morphs");

        // ---- bone directions ----
        vertices[0].bone[0] = 0; // head
        vertices[1].bone[0] = 1; // hair and head
        vertices[1].bone[1] = 0;
        vertices[2].bone[0] = 2; // hair tip, and a bone that does not exist
        vertices[2].bone[1] = 77;
        vertices[3].bone[0] = 3; // arm and head
        vertices[3].bone[1] = 0;
        vertices[4].bone[0] = 4;
        vertices[4].weight[0] = 1;
        Check(attached->BoneAxes(axes.data()), "axes");
        Check(Is(&axes[0], 0, 1, 0), "towards the tail");
        Check(Is(&axes[3], 0, 1, 0), "hair and head do not cancel out");
        Check(axes[7] > 0 && axes[6] == 0, "a bone without length continues its parent");
        Check(Is(&axes[9], 0.5f, 0.5f, 0), "blended by the weights");
        Check(Is(&axes[12], 0, 1, 0), "no tail, no parent: vertical");

        // ---- lifetime ----
        app->ModelSlot(3) = model.get();
        Check(attached->Rotate(in.data(), nullptr, 5, out.data()), "listed model");
        app->ModelSlot(3) = nullptr;
        Check(!attached->Rotate(in.data(), nullptr, 5, out.data()) && !attached->Rest(rest.data()),
              "not used any more once the model is gone");
    }

    // ---- PMD ----
    std::vector<mdl::PmdVertex> pmd(1);
    pmd[0].bone[0] = 1;
    pmd[0].bone[1] = 3;
    pmd[0].weightPercent = 25;
    model->physicsMode = 0;
    model->rawVertices = pmd.data();
    model->vertexCount = 1;
    Check(mds::RotateModelVectors(*model, in.data(), nullptr, 1, out.data()) && Is(&out[0], 0.75f, 0.25f, 0), "PMD");

    attached.reset();
    model->vertexBuffer = nullptr;
    mds::g_Block = nullptr;
    std::printf(failures == 0 ? "PASS\n" : "%d failure(s)\n", failures);
    return failures != 0;
}
