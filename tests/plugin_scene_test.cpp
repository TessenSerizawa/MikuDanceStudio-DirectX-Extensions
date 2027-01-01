// Key frames and poses through the plug-in API (src/plugin/plugin_scene.cpp),
// with the application's registrars, delete command and undo ring.
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <vector>

#include "mikudancestudio/mmd_app.hpp"
#include "mikudancestudio/model.hpp"
#include "mikudancestudio/plugin_host.hpp"
#include "mikudancestudio/ported_funcs.hpp"
#include "mikudancestudio/render_backend.hpp"

namespace mds = mikudancestudio;
namespace mdl = mikudancestudio::mdl;

namespace {
int failures, seeks;
void Check(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}
} // namespace

// The parts of the user interface an edit refreshes.
namespace mikudancestudio {
void PanelPaint(MMDApp*) {}
void SelectionReeval(MMDApp*) {}
int SeekModelFrame(mdl::ModelRecord&, int, int) {
    ++seeks;
    return 0;
}
void ReloadModels(MMDApp*) {}
void RefreshAfterFrameApply(MMDApp*) { ++seeks; }
void PostViewRefresh(MMDApp*) {}
void InvalidateSelectionReadouts(MMDApp*) {}
void NotifyBonePhysicsMode(mdl::ModelRecord*, int, unsigned char) {}
RenderBackend ActiveRenderBackend() { return RenderBackend::D3D9; }
void StartPlugins(const PluginHostSetup&) {}
void PluginsIdle(float, bool) {}
void PluginsEvent(int, int) {}
int LoadedPluginCount() { return 0; }
void FillPluginFileApi(MdsHost*) {}
void PluginFilesTick(MMDApp*) {}
} // namespace mikudancestudio

int main() {
    auto app = std::make_unique<mds::MMDApp>();
    std::memset(static_cast<void*>(&app->state), 0, sizeof(app->state));
    auto model = std::make_unique<mdl::ModelRecord>();
    std::array<mdl::BoneRecord, 4> bones{};
    std::array<unsigned char, 4> selection{}, edited{};
    std::array<mdl::MorphRecord, 3> morphs{};
    std::vector<mdl::BoneKey> boneKeys(mdl::kBoneKeyCapacity);
    std::vector<mdl::MorphKey> morphKeys(mdl::kMorphKeyCapacity);
    std::vector<mdl::DisplayKey> displayKeys(mdl::kDisplayKeyCapacity);
    std::vector<mdl::CameraKey> cameraKeys(mdl::kTimelineKeyCapacity);
    mds::g_Block = app.get();
    app->state.slotIdx = 5;
    app->ModelSlot(5) = model.get();
    app->CameraKeys() = cameraKeys.data();
    app->state.currentFrame = 12;
    model->boneCount = 4;
    model->boneTable = bones.data();
    model->boneSelection = selection.data();
    model->bonePhysicsState = edited.data();
    model->boneKeys = boneKeys.data();
    model->morphCount = 3;
    model->morphs = morphs.data();
    model->morphKeys = morphKeys.data();
    model->displayKeys = displayKeys.data();
    model->physicsMode = 2;
    model->selectedBone = 3;
    std::strcpy(model->name, "\x8F\x89\x89\xB9"); // two kanji in Shift-JIS
    std::strcpy(bones[0].name, "root");
    // Two names that became the same when they were cut to 20 bytes, unterminated.
    std::memcpy(bones[1].name, "abcdefghijklmnopqrst", 20);
    std::memcpy(bones[2].name, "abcdefghijklmnopqrst", 20);
    std::strcpy(bones[3].name, "tip");
    bones[0].type = mdl::BoneType::Move;
    bones[3].type = mdl::BoneType::InertTip;
    for (int i = 0; i < 4; ++i) {
        bones[i].parent = i - 1;
        bones[i].rotQuat[3] = boneKeys[i].rotation[3] = 1;
        bones[i].matInit[0] = bones[i].matInit[5] = bones[i].matInit[10] = bones[i].matInit[15] = 1;
    }
    bones[1].position[1] = 10;
    bones[1].matInit[12] = 3;
    std::strcpy(morphs[1].name, "smile");

    MdsHost h{};
    mds::FillPluginSceneApi(&h);

    // ---- reading ----
    int32_t slots[2] = {-1, -1};
    MdsModelInfo info{sizeof(info)};
    Check(h.models(&h, slots, 2) == 1 && slots[0] == 5 && h.selected_model(&h) == 5, "models");
    Check(h.model_info(&h, 5, &info) == MDS_OK && info.name[0] == 0x521D && info.name[1] == 0x97F3 &&
              info.name[2] == 0 && info.bone_count == 4 && info.selected_bone == 3,
          "model information, converted from Shift-JIS");
    Check(h.model_info(&h, 6, &info) == MDS_E_NOT_FOUND && h.model_info(&h, -1, &info) == MDS_E_NOT_FOUND, "no model");
    info.size = 4;
    Check(h.model_info(&h, 5, &info) == MDS_E_ARGUMENT, "a too small structure is refused");
    MdsBoneInfo bone{sizeof(bone)};
    Check(h.bone_info(&h, 5, 1, &bone) == MDS_OK && std::wcslen(bone.name) == 20 && bone.parent == 0 &&
              !bone.can_move && bone.can_key,
          "bone information, unterminated name");
    Check(h.bone_info(&h, 5, 4, &bone) == MDS_E_NOT_FOUND, "no bone");
    Check(h.find_bone(&h, 5, L"tip") == 3 && h.find_bone(&h, 5, L"ti") == MDS_E_NOT_FOUND &&
              h.find_bone(&h, 5, L"abcdefghijklmnopqrstuvw") == 1 && h.find_morph(&h, 5, L"smile") == 1,
          "find by name");
    float matrix[16];
    Check(h.bone_matrix(&h, 5, 1, matrix) == MDS_OK && matrix[12] == 3 && matrix[13] == 10 && matrix[15] == 1,
          "bone matrix");

    // ---- bone keys ----
    const auto key = [](int bone, int frame, float x, float w = 1) {
        MdsBoneKey k{};
        k.bone = bone;
        k.frame = frame;
        k.position[0] = x;
        k.rotation[3] = w;
        std::memset(k.interpolation, 20, 8);
        std::memset(k.interpolation + 8, 107, 8);
        return k;
    };
    MdsBoneKey written[] = {key(0, 30, 3), key(0, 10, 1), key(0, 20, 2, 5), key(2, 7, 0), key(0, 0, 9)};
    Check(h.set_bone_keys(&h, 5, written, 5) == 5 && seeks == 1, "write keys");
    MdsBoneKey read[8] = {};
    Check(h.bone_keys(&h, 5, 0, read, 8) == 4 && read[0].frame == 0 && read[0].position[0] == 9 &&
              read[1].frame == 10 && read[2].frame == 20 && read[3].frame == 30 && read[3].position[0] == 3 &&
              read[2].rotation[3] == 1 && read[1].interpolation[0] == 20 && read[1].interpolation[15] == 107,
          "read back in order, rotations normalized");
    Check(read[1].selected && h.bone_keys(&h, 5, 0, nullptr, 0) == 4, "written keys are selected; counting");
    Check(h.bone_keys(&h, 5, 1, nullptr, 0) == 1 && h.bone_keys(&h, 5, 2, nullptr, 0) == 2,
          "of two bones with the same name the right one is written");
    Check(model->selectedBone == 3 && model->maxFrame == 30 && app->SceneModified() == 1 && model->undoDirty == 1,
          "selection kept, project marked as changed");

    int frame = app->state.currentFrame;
    mds::UndoModelEdit(model.get(), frame);
    Check(h.bone_keys(&h, 5, 0, read, 8) == 1 && read[0].position[0] == 0 && h.bone_keys(&h, 5, 2, nullptr, 0) == 1 &&
              frame == 12,
          "one undo takes the whole call back");
    mds::RedoModelEdit(model.get(), frame);
    Check(h.bone_keys(&h, 5, 0, read, 8) == 4 && read[3].frame == 30, "redo");

    // Nothing may change when one of the keys is bad.
    MdsBoneKey bad[] = {key(0, 40, 1), key(0, 41, std::numeric_limits<float>::quiet_NaN())};
    Check(h.set_bone_keys(&h, 5, bad, 2) == MDS_E_ARGUMENT, "not a number");
    bad[1] = key(0, 41, 0, 0);
    Check(h.set_bone_keys(&h, 5, bad, 2) == MDS_E_ARGUMENT, "rotation without a direction");
    bad[1] = key(3, 41, 0);
    Check(h.set_bone_keys(&h, 5, bad, 2) == MDS_E_ARGUMENT, "display-only bone");
    bad[1] = key(9, 41, 0);
    Check(h.set_bone_keys(&h, 5, bad, 2) == MDS_E_NOT_FOUND, "missing bone");
    bad[1] = key(0, -1, 0);
    Check(h.set_bone_keys(&h, 5, bad, 2) == MDS_E_ARGUMENT, "negative frame");
    Check(h.bone_keys(&h, 5, 0, nullptr, 0) == 4, "bad calls change nothing");
    app->PlaybackActive() = 1;
    Check(h.set_bone_keys(&h, 5, written, 1) == MDS_E_BUSY && h.set_current_frame(&h, 3) == MDS_E_BUSY,
          "not while playing");
    app->PlaybackActive() = 0;
    app->CameraMode() = 1;
    Check(h.selected_model(&h) == MDS_E_NOT_FOUND, "no selected model in camera mode");
    app->CameraMode() = 0;

    Check(h.delete_bone_keys(&h, 5, 0, 10, 20) == 2 && h.bone_keys(&h, 5, 0, read, 8) == 2 && read[1].frame == 30,
          "delete a range");
    mds::UndoModelEdit(model.get(), frame);
    Check(h.bone_keys(&h, 5, 0, read, 8) == 4 && read[1].frame == 10 && read[2].frame == 20, "undo the deletion");
    Check(h.delete_bone_keys(&h, 5, 0, 100, 200) == 0, "nothing to delete");

    std::vector<MdsBoneKey> many;
    for (int i = 0; i < 3000; ++i)
        many.push_back(key(1 + i % 2, 5 + i, static_cast<float>(i)));
    Check(h.set_bone_keys(&h, 5, many.data(), 3000) == 3000 && h.bone_keys(&h, 5, 1, nullptr, 0) == 1501, "many keys");
    mds::UndoModelEdit(model.get(), frame);
    Check(h.bone_keys(&h, 5, 1, nullptr, 0) == 1, "undo many keys");
    for (std::size_t i = 4; i < boneKeys.size(); ++i)
        if (boneKeys[i].frame == 0 && i + 1 < boneKeys.size())
            boneKeys[i].frame = 1; // full except for one
    Check(h.set_bone_keys(&h, 5, bad, 0) == 0 && h.set_bone_keys(&h, 5, many.data(), 2) == MDS_E_FULL &&
              h.bone_keys(&h, 5, 1, nullptr, 0) == 1,
          "no room: nothing is written");

    // ---- poses ----
    MdsBoneKey pose[] = {key(0, 0, 4), key(1, 0, 4)};
    pose[1].rotation[0] = 1;
    float position[3], rotation[4];
    Check(h.set_bone_poses(&h, 5, pose, 2) == 2 && h.bone_pose(&h, 5, 0, position, rotation) == MDS_OK &&
              position[0] == 4 && edited[0] == 1,
          "pose");
    Check(h.bone_pose(&h, 5, 1, position, rotation) == MDS_OK && position[0] == 0 &&
              std::fabs(rotation[0] - std::sqrt(0.5f)) < 1e-6f,
          "a rotating bone does not move");
    mds::UndoModelEdit(model.get(), frame);
    Check(h.bone_pose(&h, 5, 0, position, rotation) == MDS_OK && position[0] == 0 && edited[0] == 0, "undo a pose");
    pose[1].bone = 0;
    Check(h.set_bone_poses(&h, 5, pose, 2) == MDS_E_ARGUMENT, "the same bone twice");

    // ---- morphs ----
    morphs[1].value = 0.5f;
    const MdsMorphKey faces[] = {{1, 15, 1, 0}, {1, 5, 0.25f, 0}, {1, 0, 0.75f, 0}};
    MdsMorphKey face[4] = {};
    Check(h.set_morph_keys(&h, 5, faces, 3) == 3 && h.morph_keys(&h, 5, 1, face, 4) == 3 && face[0].value == 0.75f &&
              face[1].frame == 5 && face[2].value == 1,
          "morph keys");
    Check(morphs[1].value == 0.5f, "the value on screen is left to the frame update");
    Check(h.delete_morph_keys(&h, 5, 1, 1, 10) == 1 && h.morph_keys(&h, 5, 1, face, 4) == 2 && face[1].frame == 15,
          "delete morph keys");

    // ---- camera ----
    MdsCameraKey view[2] = {};
    for (int i = 0; i < 2; ++i) {
        view[i].frame = i * 40; // before and after the current frame
        view[i].distance = -30.0f - i;
        view[i].fov = 30;
        view[i].parent_model = -1;
        for (int k = 0; k < 24; ++k)
            view[i].interpolation[k] = static_cast<uint8_t>(k);
    }
    MdsCameraKey seen[4] = {};
    Check(h.set_camera_keys(&h, view, 2) == 2 && h.camera_keys(&h, seen, 4) == 2 && seen[1].frame == 40 &&
              seen[1].distance == -31 && seen[1].interpolation[23] == 23 && seen[0].frame == 0,
          "camera keys");
    view[1].parent_model = 6;
    Check(h.set_camera_keys(&h, view, 2) == MDS_E_NOT_FOUND, "camera on a missing model");
    Check(h.delete_camera_keys(&h, 0, 40) == 2 && h.camera_keys(&h, seen, 4) == 1 && seen[0].distance == -45 &&
              seen[0].fov == 30,
          "delete camera keys: frame 0 is reset");

    Check(h.set_current_frame(&h, 77) == MDS_OK && h.current_frame(&h) == 77 &&
              h.set_current_frame(&h, -1) == MDS_E_ARGUMENT,
          "current frame");

    for (auto& ring : model->undoRings)
        for (auto& slot : ring.slots) {
            ::operator delete(slot.bonePose);
            ::operator delete(slot.keySnapshots);
        }
    app->ModelSlot(5) = nullptr;
    app->CameraKeys() = nullptr;
    mds::g_Block = nullptr;
    std::printf(failures == 0 ? "PASS\n" : "%d failure(s)\n", failures);
    return failures != 0;
}
