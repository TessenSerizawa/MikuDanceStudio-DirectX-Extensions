// Extensions of the model skinning (File > Render settings), off by default.
#pragma once

#include <cstdint>
#include <functional>
#include <vector>

namespace mikudancestudio {

namespace mdl {
struct ModelRecord;
}

struct SkinningOptions {
    bool smoothOutline = false; // MMD's outline follows OutlineNormals
    // Skins `model` with a compute shader; false: the CPU has to do it.
    bool (*gpu)(mdl::ModelRecord* model, float edgeDistance, bool opaqueEdge) = nullptr;
    // OutlineNormals (a pointer: the skinning alone does not need its file).
    const std::vector<float>* (*outlineNormals)(const mdl::ModelRecord& model) = nullptr;
};
inline SkinningOptions g_skinning;
// Called after every model skinned by the GPU, when set.
inline void (*g_gpuSkinningRan)() = nullptr;

void SetSkinningOptions(bool smoothOutline, bool gpu);

// The rest pose without any morph: position and normal, 6 floats per vertex.
bool ModelRestPose(const mdl::ModelRecord& model, float* out);
// Smoothed normals of the rest pose, 3 floats per vertex; nullptr without vertices.
// Valid until the next call.
const std::vector<float>* OutlineNormals(const mdl::ModelRecord& model);

// What the workers write for the current bones: `main` in the layout of the
// model's vertex buffer, `edge` 16 bytes per vertex.
void SkinModelVertices(const mdl::ModelRecord& model, float edgeDistance, bool opaqueEdge, bool smoothOutline,
                       void* main, void* edge);
// The outline colour of a PMX material as the workers pack it.
std::uint32_t PackedEdgeColor(const float color[4], bool opaque);

} // namespace mikudancestudio
