#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#if defined(_M_IX86)
#include "mikudancestudio/mmd_math.hpp"
#endif
#include <Windows.h>
#include <d3d9.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "mikudancestudio/d3dx_api.hpp"
#include "mikudancestudio/mmd_app.hpp"
#include "mikudancestudio/model.hpp"
#include "vertex_layout.hpp"
#include "morph_weights.hpp"
#include "mikudancestudio/ported_funcs.hpp"
#include "mikudancestudio/skinning_options.hpp"
#include "parallel_for.hpp"

namespace mikudancestudio {

std::uint32_t PackedEdgeColor(const float color[4], bool opaque) {
    const auto channel = [](float value) -> std::uint32_t {
        return static_cast<std::uint8_t>(static_cast<std::int32_t>(value * 255.0f));
    };
    const std::uint32_t red = channel(color[0]);
    const std::uint32_t green = channel(color[1]);
    const std::uint32_t blue = channel(color[2]);
    const std::uint32_t alpha = opaque ? 0xFFu : channel(color[3]);
    return (alpha << 24) | (red << 16) | (green << 8) | blue;
}

namespace {

// Porting-era VB dump under MIKUDANCESTUDIO_VB_DUMP_DIR (CMake option
// MIKUDANCESTUDIO_DIAG, default OFF); the OFF stub below keeps the call
// site valid and inlines away to nothing.
#ifdef MIKUDANCESTUDIO_DIAG
bool ModelVbCaptureReady(char directory[MAX_PATH]) {
    const DWORD length =
        GetEnvironmentVariableA("MIKUDANCESTUDIO_VB_DUMP_DIR", directory, MAX_PATH);
    if (length == 0 || length >= MAX_PATH)
        return false;

    char stable[2]{};
    if (GetEnvironmentVariableA("MIKUDANCESTUDIO_AB_STABLE_CAPTURE", stable, sizeof(stable)) != 1 ||
        stable[0] != '1')
        return true;

    char requireLine[2]{};
    const bool refreshed = GetEnvironmentVariableA("MIKUDANCESTUDIO_AB_REQUIRE_LINE", requireLine,
                                                   sizeof(requireLine)) == 1 &&
                           requireLine[0] == '1';
    char gate[MAX_PATH]{};
    std::snprintf(gate, sizeof(gate), "%s\\%s", directory,
                  refreshed ? "vb.capture.active" : "vb.capture.ready");
    const DWORD attributes = GetFileAttributesA(gate);
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

void WriteBytes(const char* path, const void* bytes, DWORD size) {
    HANDLE file = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return;
    DWORD written = 0;
    WriteFile(file, bytes, size, &written, nullptr);
    CloseHandle(file);
}

void DumpModelVertexBuffers(MMDApp* app, mdl::ModelRecord* model, const void* mainVertices,
                            const mdl::EdgeVertex* edgeVertices, std::uint32_t count,
                            std::uint32_t mainStride) {
    char directory[MAX_PATH]{};
    if (!ModelVbCaptureReady(directory))
        return;

    int slot = -1;
    // port diagnostic: bound = model-slot capacity (kModelSlotCount)
    for (int i = 0; i < kModelSlotCount; ++i) {
        if (app->ModelSlot(i) == model) {
            slot = i;
            break;
        }
    }
    if (slot < 0)
        return;

    // sized to the slot capacity: the old [100] let a slot >= 100 index past
    // the array (out-of-bounds InterlockedCompareExchange write)
    static LONG dumped[kModelSlotCount]{};
    if (InterlockedCompareExchange(&dumped[slot], 1, 0) != 0)
        return;

    CreateDirectoryA(directory, nullptr);
    char path[MAX_PATH]{};
    std::snprintf(path, sizeof(path), "%s\\model.%03d.main.bin", directory, slot);
    WriteBytes(path, mainVertices, mainStride * count);
    std::snprintf(path, sizeof(path), "%s\\model.%03d.edge.bin", directory, slot);
    WriteBytes(path, edgeVertices, sizeof(*edgeVertices) * count);
    std::snprintf(path, sizeof(path), "%s\\model.%03d.meta.json", directory, slot);
    char metadata[160]{};
    const mdl::ModelRecord& state = *model;
    const int chars =
        std::snprintf(metadata, sizeof(metadata),
                      "{\"schema\":1,\"slot\":%d,\"format\":%u,"
                      "\"vertex_count\":%u,\"main_stride\":%u,\"edge_stride\":16}\n",
                      slot, static_cast<unsigned>(state.physicsMode), count, mainStride);
    WriteBytes(path, metadata, static_cast<DWORD>(chars));
}
#else
inline void DumpModelVertexBuffers(MMDApp*, mdl::ModelRecord*, const void*, const mdl::EdgeVertex*,
                                   std::uint32_t, std::uint32_t) {
}
#endif

// The x86 workers accumulate on the x87 stack at the calling thread's precision.
// Round only when the transformed vector or a completed blend is stored.
#if defined(_M_IX86)
using SkinAccumulator = double;
#else
using SkinAccumulator = float;
#endif

SkinAccumulator TransformComponent(const float input[3], const float matrix[16], int component,
                                   bool position) {
    SkinAccumulator value = SkinAccumulator(input[0]) * matrix[component];
    value += SkinAccumulator(input[1]) * matrix[component + 4];
    value += SkinAccumulator(input[2]) * matrix[component + 8];
    if (position)
        value += matrix[component + 12];
    return value;
}

float EdgeComponent(float position, float normal, float amount) {
#if defined(_M_IX86)
    return mikudancestudio::mmd_math::edgeComponent(position, normal, amount);
#else
    return position + normal * amount;
#endif
}

float PmxEdgeComponent(float position, float normal, float frameScale, float vertexScale,
                       float materialSize) {
#if defined(_M_IX86)
    return mikudancestudio::mmd_math::pmxEdgeComponent(position, normal, frameScale, vertexScale,
                                                       materialSize);
#else
    float amount = frameScale * normal;
    amount *= vertexScale;
    amount *= materialSize;
    return position + amount;
#endif
}

const float* SkinMatrix(const mdl::BoneRecord* bones, int boneCount, int index) {
    static constexpr float zero[16]{};
    return index >= 0 && index < boneCount ? bones[index].matInit : zero;
}

void SkinPmxBdef1(const mdl::PmxVertex& source, const mdl::BoneRecord* bones, int boneCount,
                  mdl::SkinnedVertexBase& destination) {
    const float* matrix = SkinMatrix(bones, boneCount, source.bone[0]);
    for (int c = 0; c < 3; ++c) {
        destination.position[c] = TransformComponent(source.position, matrix, c, true);
        destination.normal[c] = TransformComponent(source.normal, matrix, c, false);
    }
}

float BlendTransformComponent(const float* input, const float* matrix0, const float* matrix1,
                              int component, float weight0, bool position) {
#if defined(_M_IX86)
    return mikudancestudio::mmd_math::blendTransformComponent(input, matrix0, matrix1, component,
                                                              weight0, position);
#else
    const float a = TransformComponent(input, matrix0, component, position);
    const float b = TransformComponent(input, matrix1, component, position);
    return b * (1.0f - weight0) + a * weight0;
#endif
}

template <typename Vertex>
void SkinTwoBones(const Vertex& source, const mdl::BoneRecord* bones, int boneCount, float weight0,
                  mdl::SkinnedVertexBase& destination) {
    const float* matrix0 = SkinMatrix(bones, boneCount, source.bone[0]);
    const float* matrix1 = SkinMatrix(bones, boneCount, source.bone[1]);
    for (int component = 0; component < 3; ++component) {
        destination.position[component] =
            BlendTransformComponent(source.position, matrix0, matrix1, component, weight0, true);
        destination.normal[component] =
            BlendTransformComponent(source.normal, matrix0, matrix1, component, weight0, false);
    }
}

// Keep the original accumulation order for positions and normals.
void SkinPmxBdef4(const mdl::PmxVertex& source, const mdl::BoneRecord* bones, int boneCount,
                  mdl::SkinnedVertexBase& destination) {
    const float* matrices[4];
    for (int i = 0; i < 4; ++i)
        matrices[i] = SkinMatrix(bones, boneCount, source.bone[i]);
    for (int component = 0; component < 3; ++component) {
        const auto weighted = [&](int index, bool position) {
            const auto* vector = position ? source.position : source.normal;
            return TransformComponent(vector, matrices[index], component, position) *
                   source.weight[index];
        };
        auto position = weighted(1, true) + weighted(0, true);
        auto normal = weighted(0, false) + weighted(1, false);
        for (int i = 2; i < 4; ++i) {
            position += weighted(i, true);
            normal += weighted(i, false);
        }
        destination.position[component] = position;
        destination.normal[component] = normal;
    }
}

D3DXQUATERNION BlendSdefRotations(const D3DXQUATERNION& from, const D3DXQUATERNION& to,
                                  float weight) {
    const float dot = static_cast<float>(
        ((SkinAccumulator(to.x) * from.x + SkinAccumulator(to.w) * from.w) +
         SkinAccumulator(to.y) * from.y) + SkinAccumulator(to.z) * from.z);
    const bool flip = dot < 0.0f;
    if (flip)
        weight = -weight;
    const auto blend = [&](SkinAccumulator a, SkinAccumulator b) {
        const auto delta = flip ? b + a : b - a;
        return static_cast<float>(delta * weight + a);
    };
    const float x = blend(from.x, to.x), y = blend(from.y, to.y);
    const float z = blend(from.z, to.z), w = blend(from.w, to.w);
    const auto square = [](SkinAccumulator v) { return v * v; };
    const float squared = static_cast<float>(square(x) + square(y) + square(z) + square(w));
    const float length = std::sqrt(squared);
    if (!(length > 0.0f))
        return {0, 0, 0, 1};
    const float inverse = 1.0f / length;
    return {x * inverse, y * inverse, z * inverse, w * inverse};
}

D3DXQUATERNION SkinRotation(const float matrix[16]) {
    const auto transform = d3dx::LoadMatrix(matrix);
    D3DXQUATERNION rotation;
    D3DXQuaternionRotationMatrix(&rotation, &transform);
    return rotation;
}

void SkinPmxSdef(const mdl::PmxVertex& source, const mdl::BoneRecord* bones, int boneCount,
                 mdl::SkinnedVertexBase& destination) {
    const float* matrix0 = SkinMatrix(bones, boneCount, source.bone[0]);
    const float* matrix1 = SkinMatrix(bones, boneCount, source.bone[1]);
    const float weight0 = source.weight[0];
    const float weight1 = 1.0f - weight0;
    const float* center = source.sdef.center;
    const float* r0 = source.sdef.r0Offset;
    const float* r1 = source.sdef.r1Offset;

    float pivot[3];
    for (int component = 0; component < 3; ++component) {
        const float blendedCenter = BlendTransformComponent(center, matrix0, matrix1, component,
                                                            weight0, true);
        const float arm0 = static_cast<float>(TransformComponent(r0, matrix0, component, false));
        const float arm1 = static_cast<float>(TransformComponent(r1, matrix1, component, false));
        const float blendedArms = arm0 * weight0 + arm1 * weight1;
        // Adding the center twice preserves the original rounding before halving.
        pivot[component] = ((blendedArms + blendedCenter) + blendedCenter) * 0.5f;
    }

    const auto quaternion =
        BlendSdefRotations(SkinRotation(matrix0), SkinRotation(matrix1), weight1);
    D3DXMATRIX blended;
    D3DXMatrixRotationQuaternion(&blended, &quaternion);
    const float* rotation = &blended._11;
    const float delta[3] = {source.position[0] - center[0], source.position[1] - center[1],
                            source.position[2] - center[2]};
    for (int component = 0; component < 3; ++component) {
        destination.position[component] =
            TransformComponent(delta, rotation, component, false) + pivot[component];
        destination.normal[component] =
            TransformComponent(source.normal, rotation, component, false);
    }
}

// Extension: `in` (3 floats) turned like the vertex's normal.  `out` keeps its
// contents for the weight types the workers do not skin.
void TurnPmxVector(const mdl::PmxVertex& vertex, const mdl::BoneRecord* bones, int boneCount,
                   const float* in, float* out) {
    const auto matrix = [&](int k) { return SkinMatrix(bones, boneCount, vertex.bone[k]); };
    switch (vertex.weightType) {
    case mdl::PmxWeightType::bdef1:
        for (int c = 0; c < 3; ++c)
            out[c] = TransformComponent(in, matrix(0), c, false);
        break;
    case mdl::PmxWeightType::bdef2:
        for (int c = 0; c < 3; ++c)
            out[c] = BlendTransformComponent(in, matrix(0), matrix(1), c, vertex.weight[0], false);
        break;
    case mdl::PmxWeightType::bdef4:
        for (int c = 0; c < 3; ++c) {
            float sum = 0;
            for (int k = 0; k < 4; ++k)
                sum += TransformComponent(in, matrix(k), c, false) * vertex.weight[k];
            out[c] = sum;
        }
        break;
    case mdl::PmxWeightType::sdef: {
        mdl::PmxVertex turned = vertex;
        std::memcpy(turned.normal, in, sizeof(turned.normal));
        mdl::SkinnedVertexBase skinned{};
        SkinPmxSdef(turned, bones, boneCount, skinned);
        std::memcpy(out, skinned.normal, sizeof(skinned.normal));
        break;
    }
    default:
        break;
    }
}

void TurnPmdVector(const mdl::PmdVertex& vertex, const mdl::BoneRecord* bones, int boneCount, const float* in,
                   float* out) {
    const float weight = static_cast<float>(vertex.weightPercent) * 0.01f;
    const float* matrix0 = SkinMatrix(bones, boneCount, vertex.bone[0]);
    const float* matrix1 = SkinMatrix(bones, boneCount, vertex.bone[1]);
    for (int c = 0; c < 3; ++c)
        out[c] = BlendTransformComponent(in, matrix0, matrix1, c, weight, false);
}

template <class Vertex> void RestorePositions(Vertex* vertices, const mdl::ModelRecord& model) {
    for (std::uint32_t i = 0; i < model.morph0Count; ++i) {
        const auto& base = model.morph0Table[i];
        std::copy_n(base.offset, 3, vertices[base.vertexIndex].position);
    }
}

template <class Vertex>
void AddVertexOffsets(Vertex* vertices, const mdl::MorphRecord& morph, MorphWeights weights) {
    for (int i = 0; i < morph.offsetCount; ++i) {
        const auto& entry = morph.vertexEntries[i];
        auto& position = vertices[entry.vertexIndex].position;
        for (int axis = 0; axis < 3; ++axis)
            position[axis] += (entry.offset[axis] * weights.value) * weights.reference;
    }
}

template <class Update>
void UpdateUvComponents(mdl::PmxVertex* vertices, int family, const mdl::PmxUvMorphEntry* entries,
                        int count, Update update) {
    for (int i = 0; i < count; ++i) {
        const auto& entry = entries[i];
        auto& vertex = vertices[entry.vertexIndex];
        if (family == 0) {
            for (int c = 0; c < 2; ++c)
                update(vertex.uv[c], entry.offset[c]);
        } else {
            for (int c = 0; c < 4; ++c)
                update(vertex.additionalUvByComponent[c][family - 1], entry.offset[c]);
        }
    }
}

void ApplyPmxVertexMorphs(const mdl::ModelRecord& model) {
    auto* vertices = model.pmxVertices;
    if (!vertices || !model.morphs)
        return;
    RestorePositions(vertices, model);
    for (unsigned family = 0; family <= mdl::kMaxAdditionalUvs; ++family) {
        UpdateUvComponents(vertices, family, model.uvMorphTables.byFamily[family],
                           model.uvMorphCounts.byFamily[family],
                           [](float& component, float base) { component = base; });
    }
    ForEachActiveMorph(model, [&](const mdl::MorphRecord& morph, MorphWeights weights) {
        if (morph.type == mdl::PmxMorphType::vertex) {
            AddVertexOffsets(vertices, morph, weights);
            return;
        }
        const int family = mdl::UvMorphFamily(morph.type);
        if (static_cast<unsigned>(family) > mdl::kMaxAdditionalUvs)
            return;
        UpdateUvComponents(vertices, family, morph.uvEntries[family], morph.uvCounts[family],
                           [weights](float& component, float offset) {
                               component += (offset * weights.value) * weights.reference;
                           });
    });
}

void ApplyPmdVertexMorphs(const mdl::ModelRecord& model) {
    auto* vertices = model.rawVertices;
    if (!vertices || !model.morph0Table || !model.morphs)
        return;
    RestorePositions(vertices, model);
    // The first PMD morph is the reference pose.
    for (std::uint32_t i = 1; i < model.morphCount; ++i) {
        const auto& morph = model.morphs[i];
        if (morph.value != 0.0f && morph.vertexEntries)
            AddVertexOffsets(vertices, morph, {morph.value, 1.0f});
    }
}

float ModelEdgeDistance(MMDApp* app, const mdl::ModelRecord& model, const float world[16]) {
    float point[4] = {0, 0, 0, 1};
    if (model.boneTable && model.boneCount) {
        const auto& anchor = model.boneTable[model.boneCount > 1 ? 1 : 0];
        for (int c = 0; c < 4; ++c)
            point[c] = TransformComponent(anchor.position, anchor.matInit, c, true);
    }

    const auto worldCoordinate = [&](int c) {
        return static_cast<float>(TransformComponent(point, world, c, false) +
                                  SkinAccumulator(point[3]) * world[c + 12]);
    };
    const float dx = worldCoordinate(0) - app->ViewOffsetX();
    const float dy = worldCoordinate(1) - app->ViewOffsetY();
    const float dz = worldCoordinate(2) - app->CameraDistance();
    const float distance = std::sqrt(dx * dx + dy * dy + dz * dz);
#if defined(_M_IX86)
    return mmd_math::edgeDistanceScale(distance, app->CameraFov(), model.edgeScale);
#else
    return distance * 0.000045f * (app->CameraFov() * 0.6f + 1.0f) * model.edgeScale;
#endif
}

// Extension: on the thread pool with OpenMP's static partition.  The results are the
// same, but idle workers sleep between frames (see parallel_for.hpp).  x86 keeps the
// OpenMP team: its x87 precision coverage relies on it.
template <class Body> void ForEachVertex(std::uint32_t count, const Body& body) {
#if defined(_M_X64)
    ParallelFor(static_cast<int>(count), body);
#else
#pragma omp parallel for
    for (int i = 0; i < static_cast<int>(count); ++i)
        body(i);
#endif
}

// `outline` (extension): 3 floats per vertex to push the outline along instead of
// the normals.
void SkinPmd(const mdl::ModelRecord* model, float edgeDistance, mdl::EdgeVertex* edgeVertices,
             mdl::SkinnedVertexBase* mainVertices, const float* outline = nullptr) {
    const auto* vertices = model->rawVertices;
    const auto* bones = model->boneTable;
    if (vertices == nullptr || bones == nullptr)
        return;

    ForEachVertex(model->vertexCount, [&](int i) {
        const mdl::PmdVertex& src = vertices[i];
        mdl::SkinnedVertexBase& main = mainVertices[i];
        mdl::EdgeVertex& edge = edgeVertices[i];
        SkinTwoBones(src, bones, model->boneCount, src.weightPercent * 0.01f, main);
        main.uv[0] = src.uv[0];
        main.uv[1] = src.uv[1];

        const float amount = src.edgeDisabled ? -0.005f : edgeDistance;
        float turned[3];
        const float* direction = main.normal;
        if (outline != nullptr && src.edgeDisabled == 0) {
            TurnPmdVector(src, bones, model->boneCount, outline + std::size_t(i) * 3, turned);
            direction = turned;
        }
        for (int c = 0; c < 3; ++c)
            edge.position[c] = EdgeComponent(main.position[c], direction[c], amount);
    });
}

template <std::size_t AdditionalUvCount>
void SkinPmx(const mdl::ModelRecord* model, float edgeDistance, bool opaqueEdge,
             mdl::EdgeVertex* edgeVertices, mdl::SkinnedVertex<AdditionalUvCount>* mainVertices,
             const float* outline = nullptr) {
    const mdl::ModelRecord& record = *model;
    const std::uint32_t vertexCount = record.vertexCount;
    const mdl::PmxVertex* vertices = record.pmxVertices;
    const mdl::BoneRecord* bones = model->boneTable;
    const mdl::ModelMaterialRecord* materials = model->materials;
    const int boneCount = static_cast<int>(record.boneCount);
    if (vertices == nullptr || bones == nullptr || materials == nullptr)
        return;

    ForEachVertex(vertexCount, [&](int i) {
        const mdl::PmxVertex& source = vertices[i];
        mdl::SkinnedVertex<AdditionalUvCount>& main = mainVertices[i];
        mdl::EdgeVertex& edge = edgeVertices[i];
        switch (source.weightType) {
        case mdl::PmxWeightType::bdef2:
            SkinTwoBones(source, bones, boneCount, source.weight[0], main.base);
            break;
        case mdl::PmxWeightType::bdef1:
            SkinPmxBdef1(source, bones, boneCount, main.base);
            break;
        case mdl::PmxWeightType::bdef4:
            SkinPmxBdef4(source, bones, boneCount, main.base);
            break;
        case mdl::PmxWeightType::sdef:
            SkinPmxSdef(source, bones, boneCount, main.base);
            break;
        default:
            break;
        }
        mdl::CopyPmxUvs(source, main);

        const mdl::ModelMaterialRecord& material = materials[source.materialIndex];
        edge.diffuse = PackedEdgeColor(material.edgeColor, opaqueEdge);
        if (source.hasPmxEdgeData == 0) {
            for (int component = 0; component < 3; ++component)
                edge.position[component] = EdgeComponent(main.base.position[component],
                                                         main.base.normal[component], -0.005f);
        } else {
            float turned[3] = {main.base.normal[0], main.base.normal[1], main.base.normal[2]};
            if (outline != nullptr)
                TurnPmxVector(source, bones, boneCount, outline + std::size_t(i) * 3, turned);
            for (int component = 0; component < 3; ++component) {
                edge.position[component] =
                    PmxEdgeComponent(main.base.position[component], turned[component],
                                     edgeDistance, source.edgeScale, material.edgeSize);
            }
        }
    });
}

} // namespace

void SkinModelVertices(const mdl::ModelRecord& model, float edgeDistance, bool opaqueEdge,
                       bool smoothOutline, void* main, void* edge) {
    const std::vector<float>* smooth = smoothOutline && g_skinning.outlineNormals != nullptr
                                           ? g_skinning.outlineNormals(model)
                                           : nullptr;
    const float* outline = smooth != nullptr ? smooth->data() : nullptr;
    auto* edgeVertices = static_cast<mdl::EdgeVertex*>(edge);
    if (model.physicsMode != 2) {
        SkinPmd(&model, edgeDistance, edgeVertices, static_cast<mdl::SkinnedVertexBase*>(main),
                outline);
        return;
    }
    mdl::WritePmxVertices(model.pmxAdditionalUvCount, main, [&](auto* output) {
        SkinPmx(&model, edgeDistance, opaqueEdge, edgeVertices, output, outline);
    });
}

// Extension: turns extra vectors (tangents) the way the workers above turn the
// normals.  `in` / `out` hold 4 floats per vector, w is copied; vector i belongs
// to vertex origin[i], or i without `origin`.
bool RotateModelVectors(const mdl::ModelRecord& model, const float* in, const std::uint32_t* origin,
                        std::size_t count, float* out) {
    const mdl::BoneRecord* bones = model.boneTable;
    const int boneCount = static_cast<int>(model.boneCount);
    const bool pmx = model.physicsMode == 2;
    if (bones == nullptr || (pmx ? model.pmxVertices == nullptr : model.rawVertices == nullptr))
        return false;
    ParallelFor(static_cast<int>(count), [&](int i) {
        const std::size_t index = origin != nullptr ? origin[i] : static_cast<std::size_t>(i);
        const float* source = in + std::size_t(i) * 4;
        float* result = out + std::size_t(i) * 4;
        std::memcpy(result, source, 16);
        if (index >= model.vertexCount)
            return;
        if (!pmx) {
            TurnPmdVector(model.rawVertices[index], bones, boneCount, source, result);
            return;
        }
        TurnPmxVector(model.pmxVertices[index], bones, boneCount, source, result);
    });
    return true;
}

// Extension: where the workers above put the given vertices (3 floats each).
bool SkinModelPositions(const mdl::ModelRecord& model, const std::uint32_t* vertices, std::size_t count,
                        float* out) {
    const mdl::BoneRecord* bones = model.boneTable;
    const int boneCount = static_cast<int>(model.boneCount);
    const bool pmx = model.physicsMode == 2;
    if (bones == nullptr || (pmx ? model.pmxVertices == nullptr : model.rawVertices == nullptr))
        return false;
    for (std::size_t i = 0; i < count; ++i) {
        float* result = out + i * 3;
        if (vertices[i] >= model.vertexCount)
            return false;
        if (!pmx) {
            const mdl::PmdVertex& vertex = model.rawVertices[vertices[i]];
            const float weight = static_cast<float>(vertex.weightPercent) * 0.01f;
            const float* matrix0 = SkinMatrix(bones, boneCount, vertex.bone[0]);
            const float* matrix1 = SkinMatrix(bones, boneCount, vertex.bone[1]);
            for (int c = 0; c < 3; ++c)
                result[c] = BlendTransformComponent(vertex.position, matrix0, matrix1, c, weight, true);
            continue;
        }
        const mdl::PmxVertex& vertex = model.pmxVertices[vertices[i]];
        mdl::SkinnedVertexBase skinned{};
        std::memcpy(skinned.position, vertex.position, sizeof(skinned.position));
        switch (vertex.weightType) {
        case mdl::PmxWeightType::bdef1:
            SkinPmxBdef1(vertex, bones, boneCount, skinned);
            break;
        case mdl::PmxWeightType::bdef2:
            SkinTwoBones(vertex, bones, boneCount, vertex.weight[0], skinned);
            break;
        case mdl::PmxWeightType::bdef4:
            SkinPmxBdef4(vertex, bones, boneCount, skinned);
            break;
        case mdl::PmxWeightType::sdef:
            SkinPmxSdef(vertex, bones, boneCount, skinned);
            break;
        default: // the workers leave these vertices alone
            break;
        }
        std::memcpy(result, skinned.position, sizeof(skinned.position));
    }
    return true;
}


void UpdateModelVertexBuffers(MMDApp* app, mdl::ModelRecord* model, const float frameWorld[16]) {
    if (!app || !model || !frameWorld || !model->loadComplete || !model->vertexCount)
        return;

    const bool pmx = model->physicsMode == 2;
    if (pmx)
        ApplyPmxVertexMorphs(*model);
    else
        ApplyPmdVertexMorphs(*model);

    auto* mainBuffer = model->vertexBuffer;
    auto* edgeBuffer = model->vertexBuffer2;
    const unsigned additionalUvs = pmx ? model->pmxAdditionalUvCount : 0;
    if (!mainBuffer || !edgeBuffer || additionalUvs > mdl::kMaxAdditionalUvs)
        return;

    const float edgeDistance = ModelEdgeDistance(app, *model, frameWorld);
    const bool opaque = pmx && app->state.selfShadowEnabled != 0;
    if (g_skinning.gpu != nullptr && g_skinning.gpu(model, edgeDistance, opaque))
        return;
    const auto format = mdl::ModelVertexFormat(additionalUvs);
    const UINT count = model->vertexCount;
    void* vertices = nullptr;
    void* edges = nullptr;
    if (FAILED(mainBuffer->Lock(0, format.stride * count, &vertices, 0)))
        return;
    if (FAILED(edgeBuffer->Lock(0, mdl::kEdgeFormat.stride * count, &edges, 0))) {
        mainBuffer->Unlock();
        return;
    }

    auto* edgeVertices = static_cast<mdl::EdgeVertex*>(edges);
    SkinModelVertices(*model, edgeDistance, opaque, g_skinning.smoothOutline, vertices, edges);
    DumpModelVertexBuffers(app, model, vertices, edgeVertices, count, format.stride);
    mainBuffer->Unlock();
    edgeBuffer->Unlock();
}

} // namespace mikudancestudio
