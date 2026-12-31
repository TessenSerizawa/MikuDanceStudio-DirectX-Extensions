// The display / IK / outside parent track opened into rows: selecting, moving, deleting,
// copying and undoing single values, through the mouse handlers and the commands.
#define NOMINMAX // timeline_selection_grid.hpp uses std::min
#include "scene_fixture.hpp"

#include "../src/window/timeline_selection.hpp"
#include "../src/window/frame_clipboard.hpp"
#include "mikudancestudio/display_lanes.hpp"
#include "mikudancestudio/edit_history.hpp"
#include "mikudancestudio/timeline_selection_grid.hpp"

namespace {
using Frames = std::vector<std::uint32_t>;

Frames LaneFrames(const mdl::ModelRecord& model, int lane) {
    Frames frames;
    mdl::VisitLaneKeys(model, lane, [&](std::uint32_t frame) { frames.push_back(frame); });
    return frames;
}
Frames KeyFrames(const mdl::ModelRecord& model) {
    Frames frames;
    mdl::VisitDisplayKeys(model, [&](const mdl::DisplayKey& key) { frames.push_back(key.frame); });
    return frames;
}

void Look(MMDApp& app) {
    Sleep(110);
    EditHistoryTick(&app);
}
} // namespace

int main() {
    try {
        Fixture f(true);
        if (!f.ready)
            return 77;
        auto& app = *f.app;
        mdl::UndoHistorySetting() = 30;
        complexScene = true;
        auto& model = f.LoadModel(0, 1);
        app.SetSelectedModelSlot(0);
        app.CameraMode() = 0;
        app.SidebarWidth() = 900;
        Check(model.ikChainCount > 0 && model.boneOrderCount > 1, "a model with IK and parents");
        const int ik = 1, parent = 1 + static_cast<int>(model.ikChainCount) + 1;
        ClearModelTimelineKeySelection(app);
        Look(app);

        // Values are registered as before.
        const auto registerKey = [&](int frame, bool visible, bool ikOn, int parentModel) {
            model.loadComplete = visible;
            model.ikChains[0].enabled = ikOn;
            model.boneOrderTable[1].linkedModel = parentModel;
            RegisterDisplayKeyCurrent(&model, frame);
        };
        const auto shown = [&] { return mdl::ShownDisplayLanes(model); };
        Check(shown() == std::vector<int>{0}, "only the display row without other keys");
        registerKey(10, true, false, -1);
        registerKey(20, false, false, -1);
        registerKey(30, false, true, 0);
        registerKey(40, true, true, -1);
        registerKey(50, true, true, -1); // no change
        ClearModelTimelineKeySelection(app);
        Look(app);
        Check((shown() == std::vector<int>{0, ik, parent}), "rows of the used values");
        Check((LaneFrames(model, 0) == Frames{0, 20, 40}), "display keys");
        Check((LaneFrames(model, ik) == Frames{0, 10, 30}), "IK keys");
        Check((LaneFrames(model, parent) == Frames{0, 30, 40}), "parent keys");

        // Opening the row.  Row 0 is the root bone, row 1 the track.
        const auto rowY = [](int row) {
            return kTimelineFirstTrackY + row * kTimelineTrackRowHeight + 6;
        };
        const auto at = [&](int x, int y) {
            app.MouseX() = x;
            app.MouseY() = y;
        };
        const auto cellX = [](int frame) {
            return kTimelineFirstFrameX + frame * kTimelineFrameColumnWidth + 4;
        };
        const auto press = [&](int x, int y) {
            at(x, y);
            HandleLButtonDown(&app);
        };
        const auto dragTo = [&](int x, int y) {
            at(x, y);
            UpdateTimelineDrag(app);
        };
        const auto click = [&](int x, int y) {
            press(x, y);
            HandleLButtonUp(&app);
        };
        MoveWindow(f.window, 0, 0, 1000, 900, FALSE);
        RebuildTimelineTrackPanel(&app);
        const int closed = model.boneListRows;
        click(10, rowY(1));
        Check(model.boneListRows == closed + 3, "three rows more when opened");
        const int displayY = rowY(2), ikY = rowY(3), parentY = rowY(4);

        // Selecting and moving one key.
        click(cellX(10), ikY);
        Check((mdl::SelectedLaneKeys(model) == mdl::LaneKeys{{10, ik}}), "select an IK key");
        press(cellX(10), ikY);
        dragTo(cellX(25), ikY);
        Check((LaneFrames(model, ik) == Frames{0, 25, 30}), "move the IK key");
        Check((KeyFrames(model) == Frames{0, 20, 25, 30, 40, 50}), "keys after moving");
        dragTo(cellX(35), ikY);
        Check((LaneFrames(model, ik) == Frames{0, 29, 30}), "not past the next key");
        dragTo(cellX(5), ikY);
        HandleLButtonUp(&app);
        Check((LaneFrames(model, ik) == Frames{0, 5, 30}), "to the left in the same drag");
        Check((LaneFrames(model, 0) == Frames{0, 20, 40} &&
               LaneFrames(model, parent) == Frames{0, 30, 40}),
              "other rows are not affected");
        Look(app);

        // Undo and redo.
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
        undo();
        Check((LaneFrames(model, ik) == Frames{0, 10, 30}), "undo the move");
        redo();
        Check((LaneFrames(model, ik) == Frames{0, 5, 30}), "redo the move");

        // A box around two rows, then delete.
        press(cellX(18), displayY - 3);
        dragTo(cellX(33), parentY + 7);
        HandleLButtonUp(&app);
        Check((mdl::SelectedLaneKeys(model) == mdl::LaneKeys{{20, 0}, {30, ik}, {30, parent}}),
              "box selection");
        DeleteMarkedKeyframes(&app);
        Check((LaneFrames(model, 0) == Frames{0} && LaneFrames(model, ik) == Frames{0, 5} &&
               LaneFrames(model, parent) == Frames{0}),
              "delete the selected keys");
        Check((KeyFrames(model) == Frames{0, 5, 40, 50}), "keys without changes are kept");
        Check(shown() == (std::vector<int>{0, ik}) && model.boneListRows == closed + 2,
              "the unused row is gone");
        Look(app);
        undo();
        Check((LaneFrames(model, 0) == Frames{0, 20, 40} && LaneFrames(model, ik) == Frames{0, 5, 30} &&
               LaneFrames(model, parent) == Frames{0, 30, 40}),
              "undo the deletion");
        PanelPaint(&app);
        Check(model.boneListRows == closed + 3, "the row is back");

        // Copy the IK row only, and paste it later.
        press(cellX(3), ikY - 3);
        dragTo(cellX(33), ikY + 3);
        HandleLButtonUp(&app);
        Check((mdl::SelectedLaneKeys(model) == mdl::LaneKeys{{5, ik}, {30, ik}}), "one row");
        CopySelectedKeyframes(&app, f.window);
        Check(app.ClipboardCounts().displays == 2, "two partial keys");
        app.CurrentFrame() = 60;
        PasteSelectedKeyframes(&app, f.window);
        Check((LaneFrames(model, ik) == Frames{0, 5, 30, 60, 85}), "paste the IK keys");
        Check((LaneFrames(model, 0) == Frames{0, 20, 40} &&
               LaneFrames(model, parent) == Frames{0, 30, 40}),
              "pasting leaves the other rows alone");
        app.CurrentFrame() = 0;

        // Whole keys together with single ones keep their distance.
        mdl::LaneEdit edit{mdl::ReadDisplayTrack(model), {{60, ik}}, {40}};
        const auto moved = mdl::MoveLaneKeys(edit, -15);
        Check((moved.whole == std::set<std::uint32_t>{31} &&
               moved.selected == mdl::LaneKeys{{51, ik}}),
              "all by the distance that is free");

        // The file format does not change.
        const auto before = mdl::ReadDisplayTrack(model);
        f.Save(L"lanes.pmm");
        f.Reload(L"lanes.pmm");
        Check(app.ModelSlot(0) && mdl::MatchesDisplayTrack(*app.ModelSlot(0), before),
              "the same keys after loading");
        Check(app.ModelSlot(0)->displayGroups[1].flags != 0, "the row stays open");
        std::puts("display lanes: ok");
    } catch (const std::exception& error) {
        std::fprintf(stderr, "display_lanes_test: %s\n", error.what());
        return 1;
    }
    return 0;
}
