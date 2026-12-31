// Undo history of the scene tracks and of morph and display keys; see edit_history.hpp.
// The editing commands of the original are many and know nothing of it.  So the key
// tables are compared with a copy after each edit, and the difference is one step.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <deque>
#include <string>
#include <type_traits>
#include <vector>

#include "mikudancestudio/edit_history.hpp"
#include "mikudancestudio/edit_tools.hpp"
#include "mikudancestudio/load_guard.hpp"
#include "mikudancestudio/mmd_app.hpp"
#include "mikudancestudio/model.hpp"
#include "mikudancestudio/panel_controls.hpp"
#include "mikudancestudio/ported_funcs.hpp"
#include "mikudancestudio/undo_morphs.hpp"

namespace mikudancestudio {
namespace {

// Tracks in the order camera, light, self shadow, gravity, accessories.
constexpr int kFixedTracks = 4;
constexpr int kTracks = kFixedTracks + mdl::kAccessorySlotCount;

struct KeyChange {
    int track;
    std::uint32_t index;
    std::vector<unsigned char> before, after;
};
using Step = std::vector<KeyChange>;

struct Track {
    const void* keys = nullptr;  // the table `known` was copied from
    const void* owner = nullptr; // the accessory
    std::vector<unsigned char> known;
};

struct History {
    int cameraSteps = 60;
    bool camera = true, scene = true, morphs = true, display = true;
    ULONGLONG looked = 0;
    Track tracks[kTracks];
    std::deque<Step> undo, redo;
};

History& State() {
    static History history;
    return history;
}

struct View {
    unsigned char* keys = nullptr;
    std::size_t size = 0;     // of a key
    std::size_t selected = 0; // offset of the selection mark, which is no edit
    const void* owner = nullptr;
};

template <class Key> View Table(Key* keys, const void* owner) {
    return {reinterpret_cast<unsigned char*>(keys), sizeof(Key), offsetof(Key, selected), owner};
}

View ViewOf(MMDApp* app, int track) {
    switch (track) {
    case 0:
        return Table(app->CameraKeys(), app);
    case 1:
        return Table(app->LightKeys(), app);
    case 2:
        return Table(app->ShadowKeys(), app);
    case 3:
        return Table(app->GravityKeys(), app);
    default: {
        const int slot = track - kFixedTracks;
        return app->AccessorySlot(slot) != nullptr
                   ? Table(app->AccessoryKeys(slot), app->AccessorySlot(slot))
                   : View{};
    }
    }
}

bool Covered(int track) { return track == 0 ? State().camera : State().scene; }

void DropTrack(int track) {
    for (auto* list : {&State().undo, &State().redo}) {
        for (Step& step : *list)
            step.erase(std::remove_if(step.begin(), step.end(),
                                      [track](const KeyChange& c) { return c.track == track; }),
                       step.end());
        list->erase(std::remove_if(list->begin(), list->end(),
                                   [](const Step& step) { return step.empty(); }),
                    list->end());
    }
}

void LookAtScene(MMDApp* app) {
    History& h = State();
    Step step;
    for (int t = 0; t < kTracks; ++t) {
        const View view = ViewOf(app, t);
        Track& track = h.tracks[t];
        if (view.keys == nullptr || !Covered(t)) {
            if (track.keys != nullptr) {
                track = {};
                DropTrack(t);
            }
            continue;
        }
        const std::size_t bytes = view.size * mdl::kTimelineKeyCapacity;
        if (track.keys != view.keys || track.owner != view.owner) {
            if (track.keys != nullptr)
                DropTrack(t); // another accessory
            track.keys = view.keys;
            track.owner = view.owner;
            track.known.assign(view.keys, view.keys + bytes);
            continue;
        }
        if (std::memcmp(track.known.data(), view.keys, bytes) == 0)
            continue;
        for (std::size_t i = 0; i < mdl::kTimelineKeyCapacity; ++i) {
            unsigned char* const known = track.known.data() + i * view.size;
            const unsigned char* const now = view.keys + i * view.size;
            known[view.selected] = now[view.selected];
            if (std::memcmp(known, now, view.size) == 0)
                continue;
            step.push_back({t,
                            static_cast<std::uint32_t>(i),
                            {known, known + view.size},
                            {now, now + view.size}});
            std::memcpy(known, now, view.size);
        }
    }
    if (step.empty())
        return;
    h.undo.push_back(std::move(step));
    h.redo.clear();
    while (static_cast<int>(h.undo.size()) > h.cameraSteps)
        h.undo.pop_front();
}

void SyncButton(MMDApp* app, int id, bool enabled) {
    const HWND button = GetDlgItem(static_cast<HWND>(app->Hwnd()), id);
    if (button != nullptr && (IsWindowEnabled(button) != FALSE) != enabled)
        EnableWindow(button, enabled);
}

bool Idle(MMDApp* app) {
    return app->PlaybackActive() == 0 && app->RecordingWindow() == nullptr && !LoadGuard::Active();
}

bool ApplyStep(MMDApp* app, std::deque<Step>& from, std::deque<Step>& to, bool undo) {
    if (!Idle(app))
        return false;
    LookAtScene(app);
    if (from.empty())
        return false;
    History& h = State();
    Step step = std::move(from.back());
    from.pop_back();
    for (const KeyChange& change : step) {
        const View view = ViewOf(app, change.track);
        if (view.keys == nullptr)
            continue;
        unsigned char* const key = view.keys + change.index * view.size;
        const unsigned char selected = key[view.selected];
        const auto& bytes = undo ? change.before : change.after;
        std::memcpy(key, bytes.data(), view.size);
        key[view.selected] = selected;
        std::memcpy(h.tracks[change.track].known.data() + change.index * view.size, key, view.size);
    }
    to.push_back(std::move(step));
    app->SceneModified() = 1;
    PanelPaint(app);
    ReloadModels(app); // camera and light at the current frame
    RefreshLightPanel(app);
    RefreshSelfShadowPanel(app);
    ApplyGravityTrack(app);
    for (int slot = 0; slot < mdl::kAccessorySlotCount; ++slot)
        if (app->AccessorySlot(slot) != nullptr)
            ApplyAccessoryTrack(app, slot);
    SyncAccessoryEditPanel(app);
    InvalidateRect(static_cast<HWND>(app->Hwnd()), nullptr, FALSE);
    return true;
}

void LookAtMorphs(MMDApp* app) {
    mdl::ModelRecord* const model = app->SelectedModel();
    if (model == nullptr || model->morphKeys == nullptr || model->displayKeys == nullptr)
        return;
    mdl::MorphHistory& h = mdl::MorphHistories()[model];
    const int latest = static_cast<int>(model->LatestUndoCursor());
    const int depth = mdl::UndoHistoryDepth();
    if (h.known.empty()) {
        h.known.assign(model->morphKeys, model->morphKeys + mdl::kMorphKeyCapacity);
        h.display = mdl::ReadDisplayTrack(*model);
        h.latest = latest;
    }
    // The editing commands write 1; 2 marks what has been seen here.
    const bool edited = model->undoDirty == 1;
    if (edited) {
        for (int slot = h.latest; slot != latest;) {
            slot = (slot + 1) % depth;
            h.slots.erase(slot);
            h.displaySlots.erase(slot);
        }
        h.slots.erase(latest);
        h.displaySlots.erase(latest);
        model->undoDirty = 2;
    }
    h.latest = latest;

    std::vector<mdl::MorphKeyChange> changes;
    if (std::memcmp(h.known.data(), model->morphKeys,
                    sizeof(mdl::MorphKey) * h.known.size()) != 0) {
        for (std::size_t i = 0; i < h.known.size(); ++i) {
            if (State().morphs && !mdl::SameMorphKey(h.known[i], model->morphKeys[i]))
                changes.push_back({static_cast<std::int32_t>(i), h.known[i], model->morphKeys[i]});
            h.known[i] = model->morphKeys[i];
        }
    }
    mdl::DisplayTrackChange display;
    if (!mdl::MatchesDisplayTrack(*model, h.display)) {
        mdl::DisplayTrack now = mdl::ReadDisplayTrack(*model);
        if (State().display)
            display = {std::move(h.display), now};
        h.display = std::move(now);
    }
    if (changes.empty() && display.after.empty())
        return;
    int slot = latest;
    if (!edited) { // no bone keys: a step of its own
        slot = (static_cast<int>(model->UndoCursor()) + 1) % depth;
        mdl::UndoRecord& undo = model->undoRings[0].slots[slot];
        ::operator delete(undo.bonePose);
        ::operator delete(undo.keySnapshots);
        undo = {};
        undo.operation = mdl::UndoOperation::MorphKeys;
        undo.frame = static_cast<std::uint32_t>(app->CurrentFrame());
        model->UndoCursor() = model->LatestUndoCursor() = static_cast<std::uint32_t>(slot);
        h.latest = slot;
        model->undoDirty = 2;
        model->redoDirty = 0;
        SyncButton(app, panel::kUndoButton, true);
        SyncButton(app, panel::kRedoButton, false);
    }
    h.slots.erase(slot);
    h.displaySlots.erase(slot);
    if (!changes.empty())
        h.slots[slot] = std::move(changes);
    if (!display.after.empty())
        h.displaySlots[slot] = std::move(display);
}

std::string IniPath() {
    char path[MAX_PATH] = {};
    const DWORD length = GetModuleFileNameA(nullptr, path, MAX_PATH);
    const std::string text(path, length < MAX_PATH ? length : 0);
    return text.substr(0, text.find_last_of('\\') + 1) + "Data\\Renderer.ini";
}

} // namespace

void ReadEditHistorySettings(bool starting) {
    const std::string ini = IniPath();
    const auto read = [&](const char* key, int fallback) {
        return static_cast<int>(GetPrivateProfileIntA("Edit", key, fallback, ini.c_str()));
    };
    History& h = State();
    h.camera = read("CameraUndo", 1) != 0;
    h.scene = read("SceneUndo", 1) != 0;
    h.morphs = read("MorphUndo", 1) != 0;
    h.display = read("DisplayUndo", 1) != 0;
    h.cameraSteps = std::clamp(read("CameraUndoSteps", 60), 1, 1000);
    if (starting)
        mdl::UndoHistorySetting() =
            std::clamp(read("ModelUndoSteps", 60), 30, mdl::kUndoHistoryCapacity);
}

void EditHistoryTick(MMDApp* app) {
    History& h = State();
    const ULONGLONG now = GetTickCount64();
    // A drag is one step: wait until the button is up.
    if (app == nullptr || now - h.looked < 100 || !Idle(app) || GetCapture() != nullptr ||
        GetAsyncKeyState(VK_LBUTTON) < 0)
        return;
    h.looked = now;
    if (app->CameraMode() == 0)
        LookAtMorphs(app);
    LookAtScene(app);
    if (app->CameraMode() != 0) {
        SyncButton(app, panel::kUndoButton, !h.undo.empty());
        SyncButton(app, panel::kRedoButton, !h.redo.empty());
    }
}

void NoteModelEdit(MMDApp* app) {
    if (app != nullptr && app->CameraMode() == 0)
        LookAtMorphs(app);
}

void SettleModelHistory(MMDApp* app) {
    mdl::ModelRecord* const model = app != nullptr ? app->SelectedModel() : nullptr;
    if (model != nullptr && model->undoDirty != 0)
        model->undoDirty = 2;
}

bool SceneUndo(MMDApp* app) { return ApplyStep(app, State().undo, State().redo, true); }

bool SceneRedo(MMDApp* app) { return ApplyStep(app, State().redo, State().undo, false); }

void ForgetSceneHistory() {
    CloseEditTools();
    History& h = State();
    h.undo.clear();
    h.redo.clear();
    for (Track& track : h.tracks)
        track = {};
}

} // namespace mikudancestudio
