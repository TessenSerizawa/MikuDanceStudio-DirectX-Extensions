// Extension (DX11 / DX12): tells the D3D9 emulation how a model's vertices are
// skinned, so that tangents are computed once in the rest pose and then turn
// with the bones like the normals do.
#include <cmath>
#include <cstring>
#include <memory>
#include <vector>

#include "mikudancestudio/d3d9rhi/d3d9rhi.hpp"
#include "mikudancestudio/mmd_app.hpp"
#include "mikudancestudio/model.hpp"
#include "mikudancestudio/ported_funcs.hpp"

namespace mikudancestudio {
namespace {

// The unit direction each bone points in, towards its tail; bones without a
// length continue their parent's.  Children point into the same half space as
// their parent: hair hanging from the head would otherwise cancel out where
// the weights of the two meet.
std::vector<float> BoneDirections(const mdl::ModelRecord& model) {
    const int count = static_cast<int>(model.boneCount);
    const mdl::BoneRecord* bones = model.boneTable;
    std::vector<float> directions(static_cast<std::size_t>(count) * 3, 0.0f);
    std::vector<unsigned char> state(static_cast<std::size_t>(count), 0); // 1 on the path, 2 done
    std::vector<int> path;
    for (int start = 0; start < count; ++start) {
        path.clear();
        for (int b = start; b >= 0 && b < count && state[b] == 0; b = bones[b].parent) {
            state[b] = 1; // a loop in a broken file ends here
            path.push_back(b);
        }
        for (std::size_t i = path.size(); i-- > 0;) {
            const int index = path[i];
            const mdl::BoneRecord& bone = bones[index];
            float* out = &directions[static_cast<std::size_t>(index) * 3];
            const bool offset = model.physicsMode == 2 && (bone.flags & mdl::kBoneFlagTailIsBone) == 0;
            // PMD files write 0 for "no tail".
            const bool tail = !offset && bone.tailBone < count && bone.tailBone != index &&
                              (model.physicsMode == 2 ? bone.tailBone >= 0 : bone.tailBone > 0);
            for (int k = 0; k < 3; ++k)
                out[k] = offset ? bone.tailOffset[k]
                         : tail ? bones[bone.tailBone].position[k] - bone.position[k]
                                : 0.0f;
            const float* parent = bone.parent >= 0 && bone.parent < count && state[bone.parent] == 2
                                      ? &directions[static_cast<std::size_t>(bone.parent) * 3]
                                      : nullptr;
            float length = std::sqrt(out[0] * out[0] + out[1] * out[1] + out[2] * out[2]);
            if (!(length > 1e-4f) || !std::isfinite(length)) {
                static const float kUp[3] = {0, 1, 0};
                std::memcpy(out, parent != nullptr ? parent : kUp, 12);
                length = 1;
            }
            if (parent != nullptr && out[0] * parent[0] + out[1] * parent[1] + out[2] * parent[2] < 0)
                length = -length;
            for (int k = 0; k < 3; ++k)
                out[k] /= length;
            state[index] = 2;
        }
    }
    return directions;
}

class ModelFrames final : public d3d9rhi::VertexFrames {
public:
    explicit ModelFrames(const mdl::ModelRecord* model) : model_(model), buffer_(model->vertexBuffer) {}

    bool Rest(float* out) const override {
        if (!Alive())
            return false;
        const mdl::ModelRecord& m = *model_;
        for (std::uint32_t i = 0; i < m.vertexCount; ++i) {
            std::memcpy(out + std::size_t(i) * 6, Pmx() ? m.pmxVertices[i].position : m.rawVertices[i].position, 12);
            std::memcpy(out + std::size_t(i) * 6 + 3, Pmx() ? m.pmxVertices[i].normal : m.rawVertices[i].normal, 12);
        }
        // Morphs move the working vertices; morph zero has where they started.
        for (std::uint32_t i = 0; m.morph0Table != nullptr && i < m.morph0Count; ++i)
            if (const std::uint32_t vertex = static_cast<std::uint32_t>(m.morph0Table[i].vertexIndex);
                vertex < m.vertexCount)
                std::memcpy(out + std::size_t(vertex) * 6, m.morph0Table[i].offset, 12);
        return true;
    }

    bool BoneAxes(float* out) const override {
        if (!Alive() || model_->boneTable == nullptr)
            return false;
        const mdl::ModelRecord& m = *model_;
        const std::vector<float> directions = BoneDirections(m);
        for (std::uint32_t i = 0; i < m.vertexCount; ++i) {
            int bones[4] = {-1, -1, -1, -1};
            float weights[4] = {1, 0, 0, 0};
            if (!Pmx()) {
                bones[0] = m.rawVertices[i].bone[0];
                bones[1] = m.rawVertices[i].bone[1];
                weights[0] = static_cast<float>(m.rawVertices[i].weightPercent) * 0.01f;
                weights[1] = 1.0f - weights[0];
            } else {
                const mdl::PmxVertex& vertex = m.pmxVertices[i];
                const bool two = vertex.weightType == mdl::PmxWeightType::bdef2 ||
                                 vertex.weightType == mdl::PmxWeightType::sdef;
                const int used = vertex.weightType == mdl::PmxWeightType::bdef1 ? 1 : two ? 2 : 4;
                for (int k = 0; k < used; ++k) {
                    bones[k] = vertex.bone[k];
                    weights[k] = used == 1 ? 1.0f : two && k == 1 ? 1.0f - vertex.weight[0] : vertex.weight[k];
                }
            }
            int heaviest = -1;
            for (int k = 0; k < 4; ++k)
                if (bones[k] >= 0 && static_cast<std::uint32_t>(bones[k]) < m.boneCount && weights[k] > 0 &&
                    (heaviest < 0 || weights[k] > weights[heaviest]))
                    heaviest = k;
            float* sum = out + std::size_t(i) * 3;
            sum[0] = sum[1] = sum[2] = 0;
            if (heaviest < 0)
                continue;
            const float* main = &directions[static_cast<std::size_t>(bones[heaviest]) * 3];
            for (int k = 0; k < 4; ++k) {
                if (bones[k] < 0 || static_cast<std::uint32_t>(bones[k]) >= m.boneCount || !(weights[k] > 0))
                    continue;
                const float* d = &directions[static_cast<std::size_t>(bones[k]) * 3];
                const float w = d[0] * main[0] + d[1] * main[1] + d[2] * main[2] < 0 ? -weights[k] : weights[k];
                for (int c = 0; c < 3; ++c)
                    sum[c] += d[c] * w;
            }
        }
        return true;
    }

    bool Rotate(const float* in, const std::uint32_t* origin, std::size_t count, float* out) const override {
        return Alive() && RotateModelVectors(*model_, in, origin, count, out);
    }

private:
    bool Pmx() const { return model_->physicsMode == 2; }
    // The buffer can outlive the model while the device still has it bound.  A
    // model that is being loaded is in no slot yet.
    bool Alive() const {
        bool listed = false;
        for (int slot = 0; g_Block != nullptr && slot < kModelSlotCount && !listed; ++slot)
            listed = g_Block->ModelSlot(slot) == model_;
        if (!listed && seen_)
            return false;
        seen_ = seen_ || listed;
        return model_->vertexBuffer == buffer_ && (Pmx() ? model_->pmxVertices != nullptr : model_->rawVertices != nullptr);
    }
    const mdl::ModelRecord* model_;
    const IDirect3DVertexBuffer9* buffer_;
    mutable bool seen_ = false;
};

} // namespace

void AttachVertexFrames(mdl::ModelRecord* model) {
    if (model == nullptr || model->vertexBuffer == nullptr || model->vertexCount == 0)
        return;
    IDirect3DDevice9* device = nullptr;
    if (FAILED(model->vertexBuffer->GetDevice(&device)) || device == nullptr)
        return;
    d3d9rhi::SetVertexFrames(device, model->vertexBuffer, model->vertexCount, std::make_shared<ModelFrames>(model));
    device->Release();
}

} // namespace mikudancestudio
