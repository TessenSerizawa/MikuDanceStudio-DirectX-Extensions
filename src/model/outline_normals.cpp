// Extension: the rest pose of a loaded model and its smoothed outline normals.
#include "outline_normals.hpp"

#include <Windows.h>
#include <d3d9.h>

#include <cwchar>
#include <string>
#include <unordered_map>

#include "mikudancestudio/model.hpp"
#include "mikudancestudio/skinning_options.hpp"

namespace mikudancestudio {

bool ModelRestPose(const mdl::ModelRecord& model, float* out) {
    const bool pmx = model.physicsMode == 2;
    if (pmx ? model.pmxVertices == nullptr : model.rawVertices == nullptr)
        return false;
    for (std::uint32_t i = 0; i < model.vertexCount; ++i) {
        std::memcpy(out + std::size_t(i) * 6, pmx ? model.pmxVertices[i].position : model.rawVertices[i].position, 12);
        std::memcpy(out + std::size_t(i) * 6 + 3, pmx ? model.pmxVertices[i].normal : model.rawVertices[i].normal, 12);
    }
    // Morphs move the working vertices; morph zero has where they started.
    for (std::uint32_t i = 0; model.morph0Table != nullptr && i < model.morph0Count; ++i)
        if (const std::uint32_t vertex = static_cast<std::uint32_t>(model.morph0Table[i].vertexIndex);
            vertex < model.vertexCount)
            std::memcpy(out + std::size_t(vertex) * 6, model.morph0Table[i].offset, 12);
    return true;
}

const std::vector<float>* OutlineNormals(const mdl::ModelRecord& model) {
    struct Entry {
        // What it was made for: the memory of a deleted model is used again.
        const void *buffer = nullptr, *indices = nullptr;
        std::uint32_t vertexCount = 0, indexCount = 0;
        std::wstring path;
        std::vector<float> normals;
    };
    static std::unordered_map<const mdl::ModelRecord*, Entry> cache;
    if (model.vertexCount == 0 || model.indices == nullptr)
        return nullptr;
    const auto found = cache.find(&model);
    if (found != cache.end()) {
        const Entry& e = found->second;
        if (e.buffer == model.vertexBuffer && e.indices == model.indices && e.vertexCount == model.vertexCount &&
            e.indexCount == model.indexCount && std::wcsncmp(e.path.c_str(), model.path, e.path.size() + 1) == 0)
            return &e.normals;
    } else if (cache.size() >= 600) { // more than twice the model slots: mostly deleted ones
        cache.clear();
    }
    std::vector<float> pose(std::size_t(model.vertexCount) * 6);
    if (!ModelRestPose(model, pose.data()))
        return nullptr;
    Entry& entry = cache[&model];
    entry.buffer = model.vertexBuffer;
    entry.indices = model.indices;
    entry.vertexCount = model.vertexCount;
    entry.indexCount = model.indexCount;
    entry.path.assign(model.path, wcsnlen(model.path, sizeof(model.path) / sizeof(model.path[0]) - 1));
    entry.normals = SmoothOutlineNormals(pose.data(), model.vertexCount, model.indices, model.indexCount);
    return &entry.normals;
}

} // namespace mikudancestudio
