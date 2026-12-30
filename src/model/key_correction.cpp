// See key_correction.hpp.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

#include "mikudancestudio/key_correction.hpp"
#include "mikudancestudio/mmd_app.hpp"
#include "mikudancestudio/model.hpp"
#include "mikudancestudio/model_tools.hpp"
#include "mikudancestudio/ported_funcs.hpp"

namespace mikudancestudio {
namespace key_correction {
namespace {

struct Pose {
    float trans[3], rot[4];
};
struct State {
    bool active = false, camera = false;
    const mdl::ModelRecord* model = nullptr;
    std::vector<Pose> poses;
    float position[3], rotation[3], distance, fov;
};
State& Current() {
    static State state;
    return state;
}

// q = b after a, for MMD's row vectors: the matrix of the result is A * B.
void Product(const float a[4], const float b[4], float q[4]) {
    const float r[4] = {
        b[3] * a[0] + b[0] * a[3] + b[1] * a[2] - b[2] * a[1],
        b[3] * a[1] - b[0] * a[2] + b[1] * a[3] + b[2] * a[0],
        b[3] * a[2] + b[0] * a[1] - b[1] * a[0] + b[2] * a[3],
        b[3] * a[3] - b[0] * a[0] - b[1] * a[1] - b[2] * a[2],
    };
    const float length = std::sqrt(r[0] * r[0] + r[1] * r[1] + r[2] * r[2] + r[3] * r[3]);
    for (int i = 0; i < 4; ++i)
        q[i] = length > 1e-8f ? r[i] / length : a[i];
}

template <class Visit>
void SelectedKeys(mdl::ModelRecord* model, std::uint32_t bone, Visit&& visit) {
    std::uint32_t key = bone;
    do {
        if (model->boneKeys[key].allocated != 0)
            visit(key);
        key = model->boneKeys[key].next;
    } while (key != 0 && key < mdl::kBoneKeyCapacity);
}

template <class Visit> void SelectedCameraKeys(MMDApp* app, Visit&& visit) {
    std::uint32_t key = 0;
    do {
        if (app->CameraKeys()[key].selected != 0)
            visit(app->CameraKeys()[key]);
        key = app->CameraKeys()[key].next;
    } while (key != 0 && key < mdl::kTimelineKeyCapacity);
}

} // namespace

int Begin(MMDApp* app) {
    State& state = Current();
    state = {};
    int count = 0;
    if (app->CameraMode() != 0) {
        SelectedCameraKeys(app, [&](mdl::CameraKey&) { ++count; });
        state.camera = true;
        std::memcpy(state.position, app->CameraPosition(), sizeof state.position);
        std::memcpy(state.rotation, app->CameraRotation(), sizeof state.rotation);
        state.distance = app->CameraDistance();
        state.fov = app->CameraFov();
    } else if (mdl::ModelRecord* const model = app->SelectedModel()) {
        state.model = model;
        state.poses.resize(model->boneCount);
        for (std::uint32_t b = 0; b < model->boneCount; ++b) {
            SelectedKeys(model, b, [&](std::uint32_t) { ++count; });
            std::memcpy(state.poses[b].trans, model->boneTable[b].trans, sizeof(Pose::trans));
            std::memcpy(state.poses[b].rot, model->boneTable[b].rotQuat, sizeof(Pose::rot));
        }
    }
    state.active = count > 0;
    return count;
}

bool Active(MMDApp* app) {
    const State& state = Current();
    return state.active &&
           (state.camera ? app->CameraMode() != 0
                         : app->CameraMode() == 0 && app->SelectedModel() == state.model &&
                               state.poses.size() == state.model->boneCount);
}

int Apply(MMDApp* app) {
    if (!Active(app))
        return 0;
    State& state = Current();
    int changed = 0;
    if (state.camera) {
        float move[3], turn[3];
        for (int i = 0; i < 3; ++i) {
            move[i] = app->CameraPosition()[i] - state.position[i];
            turn[i] = app->CameraRotation()[i] - state.rotation[i];
        }
        const float distance = app->CameraDistance() - state.distance,
                    fov = app->CameraFov() - state.fov;
        SelectedCameraKeys(app, [&](mdl::CameraKey& key) {
            ++changed;
            for (int i = 0; i < 3; ++i) {
                key.eye[i] += move[i];
                key.target[i] += turn[i];
            }
            key.distance += distance;
            key.fov = std::clamp(key.fov + static_cast<std::int32_t>(std::lround(fov)), 1, 125);
        });
    } else {
        mdl::ModelRecord* const model = app->SelectedModel();
        struct Change {
            std::uint32_t bone;
            float move[3], turn[4];
        };
        std::vector<Change> changes;
        for (std::uint32_t b = 0; b < model->boneCount; ++b) {
            const Pose& before = state.poses[b];
            const mdl::BoneRecord& bone = model->boneTable[b];
            if (std::memcmp(before.trans, bone.trans, sizeof before.trans) == 0 &&
                std::memcmp(before.rot, bone.rotQuat, sizeof before.rot) == 0)
                continue;
            Change change{b, {}, {}};
            for (int i = 0; i < 3; ++i)
                change.move[i] = bone.trans[i] - before.trans[i];
            const float back[4] = {-before.rot[0], -before.rot[1], -before.rot[2], before.rot[3]};
            Product(back, bone.rotQuat, change.turn);
            const int count = changed;
            SelectedKeys(model, b, [&](std::uint32_t) { ++changed; });
            if (changed != count)
                changes.push_back(change);
        }
        if (changed > 0) {
            BeginBoneKeyUndo(model, app->CurrentFrame(), changed);
            for (const Change& change : changes)
                SelectedKeys(model, change.bone, [&](std::uint32_t index) {
                    AppendBoneKeyToUndo(model, static_cast<int>(index));
                    mdl::BoneKey& key = model->boneKeys[index];
                    for (int i = 0; i < 3; ++i)
                        key.position[i] += change.move[i];
                    float turned[4];
                    Product(key.rotation, change.turn, turned);
                    std::memcpy(key.rotation, turned, sizeof turned);
                });
        }
    }
    Cancel(app);
    if (changed > 0)
        app->SceneModified() = 1;
    return changed;
}

void Cancel(MMDApp* app) {
    State& state = Current();
    const bool active = Active(app);
    state = {};
    if (!active)
        return;
    if (app->CameraMode() != 0) {
        ReloadModels(app); // the camera of the current frame
        InvalidateRect(static_cast<HWND>(app->Hwnd()), nullptr, FALSE);
    } else {
        mdl::ModelRecord* const model = app->SelectedModel();
        std::memset(model->bonePhysicsState, 0,
                    model->boneCount); // the marks of unregistered poses
        SeekModelFrame(*model, app->CurrentFrame(), app->PlaybackPhysicsMode());
        const auto modified = app->SceneModified();
        RefreshAfterModelEdit(app);
        app->SceneModified() = modified;
    }
}

} // namespace key_correction
} // namespace mikudancestudio
