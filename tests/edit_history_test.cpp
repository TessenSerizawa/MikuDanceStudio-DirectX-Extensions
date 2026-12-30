// Undo and redo of scene keys (camera, accessories) and of morph keys together with
// bone keys.
#include "scene_fixture.hpp"

#include "mikudancestudio/edit_history.hpp"

namespace {
void Look(MMDApp& app) {
    Sleep(110); // EditHistoryTick looks ten times a second
    EditHistoryTick(&app);
}

std::uint32_t FirstCameraFrame(MMDApp& app) {
    const auto next = app.CameraKeys()[0].next;
    return next != 0 ? app.CameraKeys()[next].frame : 0;
}
} // namespace

int main() {
    try {
        Fixture f(true);
        if (!f.ready)
            return 77;
        auto& app = *f.app;
        mdl::UndoHistorySetting() = 30;
        app.CameraMode() = 1;
        Look(app); // the state to start from
        const auto addCamera = [&](std::uint32_t index, std::uint32_t frame) {
            app.CameraKeys()[index] = app.CameraKeys()[0];
            app.CameraKeys()[index].frame = frame;
            app.CameraKeys()[index].next = app.CameraKeys()[0].next;
            app.CameraKeys()[index].previous = 0;
            app.CameraKeys()[0].next = index;
        };
        addCamera(1, 30);
        Look(app);
        app.CameraKeys()[1].selected = 1; // no edit
        Look(app);
        app.LightKeys()[0].color[0] = .25f;
        Look(app);
        Check(SceneUndo(&app) && app.LightKeys()[0].color[0] != .25f && FirstCameraFrame(app) == 30,
              "undo the light first");
        Check(SceneUndo(&app) && FirstCameraFrame(app) == 0, "undo the camera key");
        Check(!SceneUndo(&app), "nothing more to undo");
        Check(SceneRedo(&app) && FirstCameraFrame(app) == 30, "redo the camera key");
        addCamera(2, 10);
        Look(app);
        Check(!SceneRedo(&app), "an edit ends the redo");
        Check(SceneUndo(&app) && FirstCameraFrame(app) == 30, "undo the newer camera key");
        ForgetSceneHistory();
        Check(!SceneUndo(&app), "history cleared");

        auto& model = f.LoadModel(0, 1);
        app.SetSelectedModelSlot(0);
        app.CameraMode() = 0;
        Look(app);
        std::int32_t frame = 0;
        const auto undo = [&] {
            NoteModelEdit(&app);
            UndoModelEdit(&model, frame);
            SettleModelHistory(&app);
        };
        const auto redo = [&] {
            NoteModelEdit(&app);
            RedoModelEdit(&model, frame);
            SettleModelHistory(&app);
        };
        app.CurrentFrame() = 20;
        model.morphs[1].value = .5f;
        RegisterMorphKeyCurrent(&model, 1, 20); // morph only
        Look(app);
        model.boneSelection[1] = 1;
        model.boneTable[1].trans[0] = 3;
        RegisterSelectedBoneKeys(&model, 20, 0); // bones only
        Look(app);
        RegisterSelectedBoneKeys(&model, 40, 0); // both in one edit
        model.morphs[1].value = .75f;
        RegisterMorphKeyCurrent(&model, 1, 40);
        Look(app);
        const auto morphFrames = [&] {
            int count = 0;
            for (auto at = model.morphKeys[1].next; at != 0; at = model.morphKeys[at].next)
                ++count;
            return count;
        };
        const auto boneFrames = [&] {
            int count = 0;
            for (auto at = model.boneKeys[1].next; at != 0; at = model.boneKeys[at].next)
                ++count;
            return count;
        };
        Check(morphFrames() == 2 && boneFrames() == 2, "four keys registered");
        undo();
        Check(morphFrames() == 1 && boneFrames() == 1, "undo both kinds at once");
        undo();
        Check(morphFrames() == 1 && boneFrames() == 0, "then the bone key");
        undo();
        Check(morphFrames() == 0 && model.morphs[1].value == 0.0f, "then the morph key");
        redo();
        Check(morphFrames() == 1 && boneFrames() == 0 && frame == 20, "redo the morph key");
        Near(model.morphs[1].value, .5f, "redo the morph value");
        redo();
        redo();
        Check(morphFrames() == 2 && boneFrames() == 2, "redo the rest");
        undo();
        model.morphs[1].value = .1f;
        app.CurrentFrame() = 60;
        RegisterMorphKeyCurrent(&model, 1, 60); // replaces the undone step
        Look(app);
        Check(model.redoDirty == 0, "an edit ends the redo of the model");
        undo();
        Check(morphFrames() == 1 && boneFrames() == 1, "undo the new step only");
        for (int i = 0; i < 70; ++i) {
            RegisterMorphKeyCurrent(&model, 1, 100 + i);
            NoteModelEdit(&app);
        }
        Check(morphFrames() == 71, "more edits than the history holds");
        for (int i = 0; i < 29; ++i)
            undo();
        Check(morphFrames() == 71 - 29, "undo as far as the history reaches");
        std::puts("edit history passed");
    } catch (const std::exception& error) {
        std::fprintf(stderr, "edit_history_test: %s\n", error.what());
        return 1;
    }
    return 0;
}
