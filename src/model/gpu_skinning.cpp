// Extension (DX11 / DX12): hands a model to the compute-shader skinning of the
// D3D9 emulation.  The CPU still poses the bones and applies the vertex morphs.
#include <Windows.h>
#include <d3d9.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <string>
#include <unordered_map>
#include <vector>

#include "mikudancestudio/d3d9rhi/d3d9rhi.hpp"
#include "mikudancestudio/d3dx_api.hpp"
#include "mikudancestudio/mmd_app.hpp"
#include "mikudancestudio/model.hpp"
#include "mikudancestudio/skinning_options.hpp"
#include "parallel_for.hpp"

namespace mikudancestudio {
namespace {

struct GpuModel {
    // What it was made for: the memory of a deleted model is used again.
    const void *buffer = nullptr, *source = nullptr;
    std::uint32_t vertexCount = 0;
    std::wstring path;
    bool supported = false;
    std::vector<d3d9rhi::SkinVertex> vertices;
    std::uint64_t vertexRevision = 0;
    std::vector<float> moving;
    std::uint64_t movingRevision = 0, morphs = 0;
    std::vector<float> bones;
    std::vector<std::uint32_t> materials;
};

std::unordered_map<const mdl::ModelRecord*, GpuModel> g_models;
std::uint64_t g_revision = 0;

const void* SourceOf(const mdl::ModelRecord& model) {
    return model.physicsMode == 2 ? static_cast<const void*>(model.pmxVertices) : model.rawVertices;
}

bool Loaded(const mdl::ModelRecord* model) {
    for (int slot = 0; g_Block != nullptr && slot < kModelSlotCount; ++slot)
        if (g_Block->ModelSlot(slot) == model)
            return true;
    return false;
}

bool Build(const mdl::ModelRecord& model, GpuModel* gpu) {
    const std::vector<float>* smooth = OutlineNormals(model);
    if (smooth == nullptr || smooth->size() < std::size_t(model.vertexCount) * 3)
        return false;
    gpu->vertices.assign(model.vertexCount, {});
    for (std::uint32_t i = 0; i < model.vertexCount; ++i) {
        d3d9rhi::SkinVertex& out = gpu->vertices[i];
        std::memcpy(out.smoothNormal, smooth->data() + std::size_t(i) * 3, 12);
        if (model.physicsMode != 2) {
            const mdl::PmdVertex& in = model.rawVertices[i];
            std::memcpy(out.normal, in.normal, 12);
            out.bone[0] = in.bone[0];
            out.bone[1] = in.bone[1];
            out.weight[0] = static_cast<float>(in.weightPercent) * 0.009999999776482582f;
            out.edgeScale = 1;
            out.kind = 2 | (in.edgeDisabled == 0 ? 0x100 : 0);
            continue;
        }
        const mdl::PmxVertex& in = model.pmxVertices[i];
        switch (in.weightType) {
        case mdl::PmxWeightType::bdef1:
            out.kind = 1;
            break;
        case mdl::PmxWeightType::bdef2:
            out.kind = 2;
            break;
        case mdl::PmxWeightType::bdef4:
            out.kind = 3;
            break;
        case mdl::PmxWeightType::sdef:
            out.kind = 4;
            break;
        default:
            return false; // the CPU workers leave such vertices where they were
        }
        if (in.materialIndex < 0 || static_cast<std::uint32_t>(in.materialIndex) >= model.materialCount)
            return false;
        std::memcpy(out.normal, in.normal, 12);
        std::memcpy(out.bone, in.bone, 16);
        std::memcpy(out.weight, in.weight, 16);
        std::memcpy(out.center, in.sdef.center, 12);
        std::memcpy(out.r0, in.sdef.r0Offset, 12);
        std::memcpy(out.r1, in.sdef.r1Offset, 12);
        out.edgeScale = in.edgeScale;
        out.material = static_cast<std::uint32_t>(in.materialIndex);
        out.kind |= in.hasPmxEdgeData != 0 ? 0x100 : 0;
    }
    return true;
}

GpuModel& Find(const mdl::ModelRecord& model) {
    GpuModel& gpu = g_models[&model];
    if (gpu.buffer == model.vertexBuffer && gpu.source == SourceOf(model) && gpu.vertexCount == model.vertexCount &&
        std::wcsncmp(gpu.path.c_str(), model.path, gpu.path.size() + 1) == 0)
        return gpu;
    gpu = GpuModel();
    gpu.buffer = model.vertexBuffer;
    gpu.source = SourceOf(model);
    gpu.vertexCount = model.vertexCount;
    gpu.path.assign(model.path, wcsnlen(model.path, sizeof(model.path) / sizeof(model.path[0]) - 1));
    gpu.supported = model.pmxAdditionalUvCount <= 4 && model.materials != nullptr && model.materialCount != 0 &&
                    Build(model, &gpu);
    if (!gpu.supported)
        gpu.vertices.clear();
    gpu.vertexRevision = ++g_revision;
    return gpu;
}

// Positions and UVs only change with the weights of the morphs.
std::uint64_t MorphState(const mdl::ModelRecord& model) {
    std::uint64_t hash = 1469598103934665603ull;
    for (int i = 0; model.morphs != nullptr && i < static_cast<int>(model.morphCount); ++i) {
        std::uint32_t bits = 0;
        std::memcpy(&bits, &model.morphs[i].value, 4);
        hash = (hash ^ bits) * 1099511628211ull;
        hash ^= hash >> 32;
    }
    return hash | 1; // never 0
}

void ReadMoving(const mdl::ModelRecord& model, UINT floats, std::vector<float>* moving) {
    moving->resize(std::size_t(model.vertexCount) * floats);
    ParallelFor(static_cast<int>(model.vertexCount), [&](int i) {
        float* out = moving->data() + std::size_t(i) * floats;
        if (model.physicsMode != 2) {
            std::memcpy(out, model.rawVertices[i].position, 12);
            std::memcpy(out + 3, model.rawVertices[i].uv, 8);
            return;
        }
        const mdl::PmxVertex& in = model.pmxVertices[i];
        std::memcpy(out, in.position, 12);
        std::memcpy(out + 3, in.uv, 8);
        for (UINT k = 5; k < floats; ++k)
            out[k] = in.additionalUvByComponent[(k - 5) % 4][(k - 5) / 4];
    });
}

void ReadBones(const mdl::ModelRecord& model, std::vector<float>* bones) {
    d3dx::Api& api = d3dx::Get();
    bones->resize((std::size_t(model.boneCount) + 1) * 16);
    static const float kZero[16] = {};
    for (std::uint32_t b = 0; b <= model.boneCount; ++b) {
        const float* matrix = b < model.boneCount ? model.boneTable[b].matInit : kZero;
        float quaternion[4];
        api.quatFromMatrix(quaternion, reinterpret_cast<const d3dx::D3DXMATRIXF*>(matrix));
        float* out = bones->data() + std::size_t(b) * 16;
        for (int row = 0; row < 4; ++row) {
            std::memcpy(out + row * 4, matrix + row * 4, 12);
            out[row * 4 + 3] = quaternion[row];
        }
    }
}

bool SkinOnGpu(mdl::ModelRecord* record, float edgeDistance, bool opaqueEdge) {
    const mdl::ModelRecord& model = *record;
    if (model.vertexBuffer == nullptr || model.vertexBuffer2 == nullptr || model.boneTable == nullptr ||
        SourceOf(model) == nullptr)
        return false;
    IDirect3DDevice9* device = nullptr;
    if (FAILED(model.vertexBuffer->GetDevice(&device)) || device == nullptr)
        return false;
    device->Release(); // the buffer keeps it
    if (d3d9rhi::GetRhiDevice(device) == nullptr)
        return false; // DX9
    if (g_models.size() > 600) // more than twice the model slots: mostly deleted ones
        g_models.clear();
    GpuModel& gpu = Find(model);
    if (!gpu.supported)
        return false;

    const bool pmx = model.physicsMode == 2;
    d3d9rhi::SkinningInput input;
    input.vertexCount = model.vertexCount;
    input.boneCount = model.boneCount;
    input.movingFloats = 5 + (pmx ? model.pmxAdditionalUvCount * 4 : 0);
    const std::uint64_t morphs = MorphState(model);
    if (gpu.morphs != morphs) {
        ReadMoving(model, input.movingFloats, &gpu.moving);
        gpu.morphs = morphs;
        gpu.movingRevision = ++g_revision;
    }
    ReadBones(model, &gpu.bones);
    input.materialCount = pmx ? model.materialCount : 1;
    gpu.materials.resize(std::size_t(input.materialCount) * 2);
    for (UINT m = 0; m < input.materialCount; ++m) {
        const float size = pmx ? model.materials[m].edgeSize : 1.0f;
        std::memcpy(&gpu.materials[std::size_t(m) * 2], &size, 4);
        gpu.materials[std::size_t(m) * 2 + 1] = pmx ? PackedEdgeColor(model.materials[m].edgeColor, opaqueEdge) : 0;
    }
    input.vertices = gpu.vertices.data();
    input.vertexRevision = gpu.vertexRevision;
    input.moving = gpu.moving.data();
    input.movingRevision = gpu.movingRevision;
    input.bones = gpu.bones.data();
    input.materials = gpu.materials.data();
    input.edgeDistance = edgeDistance;
    input.smoothOutline = g_skinning.smoothOutline;
    input.keepEdgeColor = !pmx; // set by SetModelColor
    const void* buffer = model.vertexBuffer;
    const bool smooth = g_skinning.smoothOutline, listed = Loaded(record);
    input.cpu = [record, buffer, edgeDistance, opaqueEdge, smooth, listed](void* main, void* edge) {
        // The device can keep the buffers longer than the model lives.
        if ((listed && !Loaded(record)) || record->vertexBuffer != buffer)
            return false;
        SkinModelVertices(*record, edgeDistance, opaqueEdge, smooth, main, edge);
        return true;
    };
    if (!d3d9rhi::SkinVertices(device, model.vertexBuffer, model.vertexBuffer2, input))
        return false;
    if (g_gpuSkinningRan != nullptr)
        g_gpuSkinningRan();
    return true;
}

} // namespace

void SetSkinningOptions(bool smoothOutline, bool gpu) {
    g_skinning.smoothOutline = smoothOutline;
    g_skinning.outlineNormals = &OutlineNormals;
    g_skinning.gpu = gpu ? &SkinOnGpu : nullptr;
    if (!gpu)
        g_models.clear();
}

} // namespace mikudancestudio
