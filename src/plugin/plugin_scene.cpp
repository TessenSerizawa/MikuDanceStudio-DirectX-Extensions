// The scene as plug-ins see it: models, poses and key frames.  Edits go through
// the same registrars and undo ring as the application's own commands.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <new>
#include <string>
#include <vector>

#include "mikudancestudio/mmd_app.hpp"
#include "mikudancestudio/model.hpp"
#include "mikudancestudio/panel_controls.hpp"
#include "mikudancestudio/plugin_host.hpp"
#include "mikudancestudio/ported_funcs.hpp"
#include "mikudancestudio/render_backend.hpp"
#include "mikudancestudio/version.hpp"

namespace mikudancestudio {
namespace {

DWORD g_thread = 0;

// ---- checks ------------------------------------------------------------------

bool OnMainThread() { return g_thread == 0 || GetCurrentThreadId() == g_thread; }

mdl::ModelRecord* ModelAt(int32_t slot) {
    if (g_Block == nullptr || slot < 0 || slot >= kModelSlotCount)
        return nullptr;
    return g_Block->ModelSlot(slot);
}

// MDS_OK when the model can be read / edited now.
int32_t Readable(int32_t slot, mdl::ModelRecord** model) {
    if (!OnMainThread())
        return MDS_E_THREAD;
    *model = ModelAt(slot);
    return *model != nullptr ? MDS_OK : MDS_E_NOT_FOUND;
}

int32_t Editable() {
    if (!OnMainThread())
        return MDS_E_THREAD;
    if (g_Block == nullptr)
        return MDS_E_NOT_FOUND;
    return g_Block->PlaybackActive() != 0 || g_Block->RecordingWindow() != nullptr ? MDS_E_BUSY : MDS_OK;
}

int32_t Editable(int32_t slot, mdl::ModelRecord** model) {
    const int32_t result = Editable();
    return result != MDS_OK ? result : Readable(slot, model);
}

bool HasBone(const mdl::ModelRecord& m, int32_t bone) {
    return bone >= 0 && static_cast<std::uint32_t>(bone) < m.boneCount && m.boneTable != nullptr;
}

bool HasMorph(const mdl::ModelRecord& m, int32_t morph) {
    return morph >= 0 && static_cast<std::uint32_t>(morph) < m.morphCount && m.morphs != nullptr;
}

bool Finite(const float* values, int count) {
    for (int i = 0; i < count; ++i)
        if (!std::isfinite(values[i]))
            return false;
    return true;
}

// A unit quaternion in the direction of `in`; false when it has none.
bool Normalize(const float* in, float* out) {
    if (!Finite(in, 4))
        return false;
    const double length = std::sqrt(double(in[0]) * in[0] + double(in[1]) * in[1] + double(in[2]) * in[2] +
                                    double(in[3]) * in[3]);
    if (!(length > 1e-6))
        return false;
    for (int i = 0; i < 4; ++i)
        out[i] = static_cast<float>(in[i] / length);
    return true;
}

bool Curve(const uint8_t* values, int count) {
    return std::all_of(values, values + count, [](uint8_t v) { return v <= 127; });
}

// Names are Shift-JIS in fields that a longer name fills without a terminator.
void Name(const char* text, std::size_t capacity, wchar_t (&out)[64]) {
    std::memset(out, 0, sizeof(out));
    MultiByteToWideChar(932, 0, text, static_cast<int>(strnlen(text, capacity)), out, 63);
}

// ---- after an edit -------------------------------------------------------------

void ShowUndoButtons(MMDApp* app) { // they belong to the selected model
    const mdl::ModelRecord* model = app->SelectedModel();
    if (app->CameraMode() != 0 || model == nullptr)
        return;
    EnableWindow(GetDlgItem(app->MainWindow(), panel::kUndoButton), model->undoDirty != 0);
    EnableWindow(GetDlgItem(app->MainWindow(), panel::kRedoButton), model->redoDirty != 0);
}

void ModelChanged(mdl::ModelRecord* model) {
    MMDApp* app = g_Block;
    app->SceneModified() = 1;
    PanelPaint(app);
    SelectionReeval(app);
    SeekModelFrame(*model, app->state.currentFrame, app->PlaybackPhysicsMode());
    if (model == app->SelectedModel())
        SyncModelEditControls(model);
    ShowUndoButtons(app);
    app->PhysicsResetPending() = 1;
}

void CameraChanged() {
    MMDApp* app = g_Block;
    app->SceneModified() = 1;
    PanelPaint(app);
    SelectionReeval(app);
    // While editing a model the view is free; it follows the keys otherwise.
    if (app->CameraMode() != 0 || app->state.followCameraEnabled != 0)
        ReloadModels(app);
}

template <typename Key> void ClearMarks(Key* keys, std::size_t capacity) {
    for (std::size_t i = 0; i < capacity; ++i)
        keys[i].allocated = 0;
}

void ClearModelMarks(mdl::ModelRecord* model) {
    ClearMarks(model->boneKeys, mdl::kBoneKeyCapacity);
    ClearMarks(model->morphKeys, mdl::kMorphKeyCapacity);
    ClearMarks(model->displayKeys, mdl::kDisplayKeyCapacity);
}

// Room for `count` new keys behind the `heads` track heads.
template <typename Key> bool Room(const Key* keys, std::size_t heads, std::size_t capacity, int32_t count) {
    for (std::size_t i = heads; i < capacity && count > 0; ++i)
        if (keys[i].frame == 0)
            --count;
    return count <= 0;
}

mdl::UndoRecord& NextUndo(mdl::ModelRecord* model) {
    model->undoDirty = 1;
    model->redoDirty = 0;
    std::uint32_t& cursor = model->UndoCursor();
    cursor = cursor + 1 >= static_cast<std::uint32_t>(mdl::UndoHistoryDepth()) ? 0 : cursor + 1;
    model->LatestUndoCursor() = cursor;
    return model->undoRings[0].slots[cursor];
}

template <typename Record> Record* Renew(Record*& slot, std::size_t count) {
    ::operator delete(slot);
    slot = nullptr;
    slot = static_cast<Record*>(::operator new((std::max<std::size_t>)(count, 1) * sizeof(Record)));
    std::memset(slot, 0, (std::max<std::size_t>)(count, 1) * sizeof(Record));
    return slot;
}

void SnapshotBone(const mdl::ModelRecord& model, int bone, mdl::BonePoseSnapshot* out) {
    const mdl::BoneRecord& b = model.boneTable[bone];
    out->boneIndex = bone;
    std::memcpy(out->position, b.trans, sizeof(out->position));
    std::memcpy(out->rotation, b.rotQuat, sizeof(out->rotation));
    out->poseEdited = model.bonePhysicsState[bone];
}

// The same entry as pasting keys makes.
void BeginKeyUndo(mdl::ModelRecord* model, std::size_t insertions) {
    mdl::UndoRecord& undo = NextUndo(model);
    undo.operation = mdl::UndoOperation::BoneKeys;
    undo.frame = static_cast<std::uint32_t>(g_Block->state.currentFrame);
    undo.recordCount = 0;
    auto* poses = Renew(undo.bonePose, model->boneCount);
    for (std::uint32_t i = 0; i < model->boneCount; ++i)
        SnapshotBone(*model, static_cast<int>(i), &poses[i]);
    Renew(undo.keySnapshots, insertions * mdl::kUndoKeysPerInsertion);
    std::memset(model->keyVisitMap, 0, sizeof(model->keyVisitMap));
}

// ---- timeline --------------------------------------------------------------------

int32_t MDS_CALL CurrentFrame(const MdsHost*) { return g_Block != nullptr ? g_Block->state.currentFrame : 0; }

int32_t MDS_CALL SetCurrentFrame(const MdsHost*, int32_t frame) {
    if (const int32_t result = Editable(); result != MDS_OK)
        return result;
    if (frame < 0 || frame > 9999999)
        return MDS_E_ARGUMENT;
    MMDApp* app = g_Block;
    app->CurrentFrame() = frame;
    char text[16];
    std::snprintf(text, sizeof(text), "%d", frame);
    SetWindowTextA(GetDlgItem(app->MainWindow(), panel::kCurrentFrameEdit), text);
    RefreshAfterFrameApply(app);
    PostViewRefresh(app);
    return MDS_OK;
}

int32_t MDS_CALL IsPlaying(const MdsHost*) { return g_Block != nullptr && g_Block->PlaybackActive() != 0 ? 1 : 0; }

// ---- models ------------------------------------------------------------------------

int32_t MDS_CALL Models(const MdsHost*, int32_t* slots, int32_t capacity) {
    if (!OnMainThread())
        return MDS_E_THREAD;
    int32_t count = 0;
    for (int32_t slot = 0; slot < kModelSlotCount; ++slot) {
        if (ModelAt(slot) == nullptr)
            continue;
        if (slots != nullptr && count < capacity)
            slots[count] = slot;
        ++count;
    }
    return count;
}

int32_t SelectedSlot() {
    if (g_Block == nullptr || g_Block->CameraMode() != 0 || ModelAt(g_Block->SelectedModelSlot()) == nullptr)
        return -1;
    return g_Block->SelectedModelSlot();
}

int32_t MDS_CALL SelectedModel(const MdsHost*) {
    const int32_t slot = SelectedSlot();
    return slot >= 0 ? slot : MDS_E_NOT_FOUND;
}

int32_t MDS_CALL ModelInfo(const MdsHost*, int32_t slot, MdsModelInfo* info) {
    mdl::ModelRecord* m = nullptr;
    if (info == nullptr || info->size < sizeof(MdsModelInfo))
        return MDS_E_ARGUMENT;
    if (const int32_t result = Readable(slot, &m); result != MDS_OK)
        return result;
    info->slot = slot;
    Name(m->name, sizeof(m->name), info->name);
    Name(m->nameEn, sizeof(m->nameEn), info->name_en);
    std::memset(info->path, 0, sizeof(info->path));
    std::wmemcpy(info->path, m->path, wcsnlen(m->path, 256));
    info->bone_count = static_cast<int32_t>(m->boneCount);
    info->morph_count = static_cast<int32_t>(m->morphCount);
    info->last_frame = static_cast<int32_t>(m->maxFrame);
    info->visible = m->loadComplete != 0 ? 1 : 0;
    info->selected_bone = HasBone(*m, m->selectedBone) ? m->selectedBone : -1;
    return MDS_OK;
}

int32_t MDS_CALL BoneInfo(const MdsHost*, int32_t slot, int32_t bone, MdsBoneInfo* info) {
    mdl::ModelRecord* m = nullptr;
    if (info == nullptr || info->size < sizeof(MdsBoneInfo))
        return MDS_E_ARGUMENT;
    if (const int32_t result = Readable(slot, &m); result != MDS_OK)
        return result;
    if (!HasBone(*m, bone))
        return MDS_E_NOT_FOUND;
    const mdl::BoneRecord& b = m->boneTable[bone];
    Name(b.name, sizeof(b.name), info->name);
    Name(b.nameEn, sizeof(b.nameEn), info->name_en);
    info->parent = HasBone(*m, b.parent) ? b.parent : -1;
    std::memcpy(info->position, b.position, sizeof(info->position));
    info->can_move = b.type == mdl::BoneType::Move || b.type == mdl::BoneType::Ik ? 1 : 0;
    info->can_key = b.type != mdl::BoneType::InertTip ? 1 : 0;
    info->selected = m->boneSelection != nullptr && m->boneSelection[bone] != 0 ? 1 : 0;
    return MDS_OK;
}

int32_t MDS_CALL MorphInfo(const MdsHost*, int32_t slot, int32_t morph, MdsMorphInfo* info) {
    mdl::ModelRecord* m = nullptr;
    if (info == nullptr || info->size < sizeof(MdsMorphInfo))
        return MDS_E_ARGUMENT;
    if (const int32_t result = Readable(slot, &m); result != MDS_OK)
        return result;
    if (!HasMorph(*m, morph))
        return MDS_E_NOT_FOUND;
    const mdl::MorphRecord& record = m->morphs[morph];
    Name(record.name, sizeof(record.name), info->name);
    Name(record.nameEn, sizeof(record.nameEn), info->name_en);
    info->panel = static_cast<int32_t>(record.panel);
    info->value = record.value;
    return MDS_OK;
}

// Compares as the names are stored: cut to 20 bytes of Shift-JIS.
template <typename Record> int32_t FindName(const Record* records, std::uint32_t count, const wchar_t* name) {
    char wanted[256] = {};
    if (name == nullptr || WideCharToMultiByte(932, 0, name, -1, wanted, sizeof(wanted) - 1, nullptr, nullptr) <= 1)
        return MDS_E_ARGUMENT;
    constexpr std::size_t kLength = sizeof(records->name);
    for (std::uint32_t i = 0; records != nullptr && i < count; ++i) {
        const std::size_t length = strnlen(records[i].name, kLength);
        const std::size_t given = std::strlen(wanted);
        if (std::memcmp(records[i].name, wanted, length) == 0 &&
            (given == length || (given > length && length >= kLength - 2)))
            return static_cast<int32_t>(i);
    }
    return MDS_E_NOT_FOUND;
}

int32_t MDS_CALL FindBone(const MdsHost*, int32_t slot, const wchar_t* name) {
    mdl::ModelRecord* m = nullptr;
    const int32_t result = Readable(slot, &m);
    return result != MDS_OK ? result : FindName(m->boneTable, m->boneCount, name);
}

int32_t MDS_CALL FindMorph(const MdsHost*, int32_t slot, const wchar_t* name) {
    mdl::ModelRecord* m = nullptr;
    const int32_t result = Readable(slot, &m);
    return result != MDS_OK ? result : FindName(m->morphs, m->morphCount, name);
}

int32_t MDS_CALL BonePose(const MdsHost*, int32_t slot, int32_t bone, float* position, float* rotation) {
    mdl::ModelRecord* m = nullptr;
    if (const int32_t result = Readable(slot, &m); result != MDS_OK)
        return result;
    if (!HasBone(*m, bone))
        return MDS_E_NOT_FOUND;
    if (position != nullptr)
        std::memcpy(position, m->boneTable[bone].trans, 12);
    if (rotation != nullptr)
        std::memcpy(rotation, m->boneTable[bone].rotQuat, 16);
    return MDS_OK;
}

int32_t MDS_CALL BoneMatrix(const MdsHost*, int32_t slot, int32_t bone, float* matrix) {
    mdl::ModelRecord* m = nullptr;
    if (matrix == nullptr)
        return MDS_E_ARGUMENT;
    if (const int32_t result = Readable(slot, &m); result != MDS_OK)
        return result;
    if (!HasBone(*m, bone))
        return MDS_E_NOT_FOUND;
    // ExpGetPmdBoneWorldMat: translation(bone position) * skinning matrix
    const mdl::BoneRecord& b = m->boneTable[bone];
    std::memcpy(matrix, b.matInit, sizeof(b.matInit));
    for (int column = 0; column < 4; ++column)
        matrix[12 + column] = b.position[0] * b.matInit[column] + b.position[1] * b.matInit[4 + column] +
                              b.position[2] * b.matInit[8 + column] + b.matInit[12 + column];
    return MDS_OK;
}

int32_t MDS_CALL SetBonePoses(const MdsHost*, int32_t slot, const MdsBoneKey* poses, int32_t count) {
    mdl::ModelRecord* m = nullptr;
    if (poses == nullptr || count < 0)
        return MDS_E_ARGUMENT;
    if (const int32_t result = Editable(slot, &m); result != MDS_OK)
        return result;
    float unit[4];
    std::vector<bool> used(m->boneCount);
    for (int32_t i = 0; i < count; ++i) {
        if (!HasBone(*m, poses[i].bone))
            return MDS_E_NOT_FOUND;
        // Twice the same bone would make the undo step restore the wrong pose.
        if (used[poses[i].bone] || !Finite(poses[i].position, 3) || !Normalize(poses[i].rotation, unit))
            return MDS_E_ARGUMENT;
        used[poses[i].bone] = true;
    }
    if (count == 0)
        return 0;
    mdl::UndoRecord& undo = NextUndo(m);
    undo.operation = mdl::UndoOperation::BonePose;
    undo.recordCount = count;
    auto* snapshot = Renew(undo.bonePose, static_cast<std::size_t>(count));
    for (int32_t i = 0; i < count; ++i) {
        SnapshotBone(*m, poses[i].bone, &snapshot[i]);
        mdl::BoneRecord& b = m->boneTable[poses[i].bone];
        Normalize(poses[i].rotation, b.rotQuat);
        if (b.type == mdl::BoneType::Move || b.type == mdl::BoneType::Ik)
            std::memcpy(b.trans, poses[i].position, sizeof(b.trans));
        m->bonePhysicsState[poses[i].bone] = 1; // not registered yet
    }
    if (m == g_Block->SelectedModel())
        InvalidateSelectionReadouts(g_Block);
    ShowUndoButtons(g_Block);
    g_Block->PhysicsResetPending() = 1;
    return count;
}

int32_t MDS_CALL SetMorphValue(const MdsHost*, int32_t slot, int32_t morph, float value) {
    mdl::ModelRecord* m = nullptr;
    if (const int32_t result = Editable(slot, &m); result != MDS_OK)
        return result;
    if (!HasMorph(*m, morph))
        return MDS_E_NOT_FOUND;
    if (!std::isfinite(value))
        return MDS_E_ARGUMENT;
    m->morphs[morph].value = value;
    if (m == g_Block->SelectedModel())
        SyncModelEditControls(m);
    return MDS_OK;
}

// ---- keys ---------------------------------------------------------------------------

// Calls visit(index) along the track of `head`, in frame order.
template <typename Key, typename Visit> int32_t Walk(const Key* keys, std::uint32_t head, Visit visit) {
    int32_t count = 0;
    std::uint32_t index = head;
    do {
        visit(index, count++);
        index = keys[index].next;
    } while (index != 0);
    return count;
}

int32_t MDS_CALL BoneKeys(const MdsHost*, int32_t slot, int32_t bone, MdsBoneKey* out, int32_t capacity) {
    mdl::ModelRecord* m = nullptr;
    if (const int32_t result = Readable(slot, &m); result != MDS_OK)
        return result;
    if (!HasBone(*m, bone))
        return MDS_E_NOT_FOUND;
    return Walk(m->boneKeys, static_cast<std::uint32_t>(bone), [&](std::uint32_t index, int32_t i) {
        if (out == nullptr || i >= capacity)
            return;
        const mdl::BoneKey& key = m->boneKeys[index];
        out[i].bone = bone;
        out[i].frame = static_cast<int32_t>(key.frame);
        std::memcpy(out[i].position, key.position, sizeof(key.position));
        std::memcpy(out[i].rotation, key.rotation, sizeof(key.rotation));
        std::memcpy(out[i].interpolation, key.interpolation, sizeof(key.interpolation));
        out[i].physics_off = key.physicsDisabled != 0 ? 1 : 0;
        out[i].selected = key.allocated != 0 ? 1 : 0;
    });
}

int32_t MDS_CALL SetBoneKeys(const MdsHost*, int32_t slot, const MdsBoneKey* keys, int32_t count) {
    mdl::ModelRecord* m = nullptr;
    if (keys == nullptr || count < 0)
        return MDS_E_ARGUMENT;
    if (const int32_t result = Editable(slot, &m); result != MDS_OK)
        return result;
    float unit[4];
    for (int32_t i = 0; i < count; ++i) {
        if (!HasBone(*m, keys[i].bone))
            return MDS_E_NOT_FOUND;
        if (keys[i].frame < 0 || m->boneTable[keys[i].bone].type == mdl::BoneType::InertTip ||
            !Finite(keys[i].position, 3) || !Normalize(keys[i].rotation, unit) || !Curve(keys[i].interpolation, 16))
            return MDS_E_ARGUMENT;
    }
    if (count == 0)
        return 0;
    if (!Room(m->boneKeys, m->boneCount, mdl::kBoneKeyCapacity, count))
        return MDS_E_FULL;
    ClearModelMarks(m);
    BeginKeyUndo(m, static_cast<std::size_t>(count));
    ResetBoneKeyCursor(m);
    // By index, not by name: names can repeat after being cut to 20 bytes.
    const std::int32_t selected = m->selectedBone;
    int32_t written = 0;
    for (int32_t i = 0; i < count; ++i) {
        mdl::BoneClipboardRecord record{};
        std::memcpy(record.position, keys[i].position, sizeof(record.position));
        Normalize(keys[i].rotation, record.rotation);
        record.physicsDisabled = keys[i].physics_off != 0 ? 1 : 0;
        std::memcpy(record.interpolation, keys[i].interpolation, sizeof(record.interpolation));
        m->selectedBone = keys[i].bone;
        if (!RegisterBoneKey(m, record, keys[i].frame, 1))
            break;
        ++written;
    }
    m->selectedBone = selected;
    ModelChanged(m);
    return written;
}

// Marks the keys of a track inside the range; the rest is the delete command.
template <typename Key>
int32_t Mark(Key* keys, std::uint32_t head, int32_t first, int32_t last) {
    int32_t marked = 0;
    Walk(keys, head, [&](std::uint32_t index, int32_t) {
        const auto frame = static_cast<int64_t>(keys[index].frame);
        if (frame >= first && frame <= last) {
            keys[index].allocated = 1;
            ++marked;
        }
    });
    return marked;
}

int32_t MDS_CALL DeleteBoneKeys(const MdsHost*, int32_t slot, int32_t bone, int32_t first, int32_t last) {
    mdl::ModelRecord* m = nullptr;
    if (const int32_t result = Editable(slot, &m); result != MDS_OK)
        return result;
    if (!HasBone(*m, bone))
        return MDS_E_NOT_FOUND;
    ClearModelMarks(m);
    const int32_t marked = Mark(m->boneKeys, static_cast<std::uint32_t>(bone), first, last);
    if (marked != 0) {
        m->undoDirty = 1;
        m->redoDirty = 0;
        DeleteMarkedModelKeys(m, g_Block->state.currentFrame);
        ModelChanged(m);
    }
    return marked;
}

int32_t MDS_CALL MorphKeys(const MdsHost*, int32_t slot, int32_t morph, MdsMorphKey* out, int32_t capacity) {
    mdl::ModelRecord* m = nullptr;
    if (const int32_t result = Readable(slot, &m); result != MDS_OK)
        return result;
    if (!HasMorph(*m, morph))
        return MDS_E_NOT_FOUND;
    return Walk(m->morphKeys, static_cast<std::uint32_t>(morph), [&](std::uint32_t index, int32_t i) {
        if (out == nullptr || i >= capacity)
            return;
        const mdl::MorphKey& key = m->morphKeys[index];
        out[i] = {morph, static_cast<int32_t>(key.frame), key.value, key.allocated != 0 ? 1 : 0};
    });
}

int32_t MDS_CALL SetMorphKeys(const MdsHost*, int32_t slot, const MdsMorphKey* keys, int32_t count) {
    mdl::ModelRecord* m = nullptr;
    if (keys == nullptr || count < 0)
        return MDS_E_ARGUMENT;
    if (const int32_t result = Editable(slot, &m); result != MDS_OK)
        return result;
    for (int32_t i = 0; i < count; ++i) {
        if (!HasMorph(*m, keys[i].morph))
            return MDS_E_NOT_FOUND;
        // Morph 0 of a PMD is its base shape and has no track.
        if (keys[i].frame < 0 || !std::isfinite(keys[i].value) || (m->physicsMode != 2 && keys[i].morph == 0))
            return MDS_E_ARGUMENT;
    }
    if (count == 0)
        return 0;
    if (!Room(m->morphKeys, m->morphCount, mdl::kMorphKeyCapacity, count))
        return MDS_E_FULL;
    ClearModelMarks(m);
    for (int32_t i = 0; i < count; ++i) { // registers the value on screen, by index
        float& value = m->morphs[keys[i].morph].value;
        const float shown = value;
        value = keys[i].value;
        RegisterMorphKeyCurrent(m, keys[i].morph, keys[i].frame);
        value = shown;
    }
    ModelChanged(m);
    return count;
}

int32_t MDS_CALL DeleteMorphKeys(const MdsHost*, int32_t slot, int32_t morph, int32_t first, int32_t last) {
    mdl::ModelRecord* m = nullptr;
    if (const int32_t result = Editable(slot, &m); result != MDS_OK)
        return result;
    if (!HasMorph(*m, morph))
        return MDS_E_NOT_FOUND;
    ClearModelMarks(m);
    const int32_t marked = Mark(m->morphKeys, static_cast<std::uint32_t>(morph), first, last);
    if (marked != 0) {
        DeleteMarkedModelKeys(m, g_Block->state.currentFrame);
        ModelChanged(m);
    }
    return marked;
}

int32_t MDS_CALL CameraKeys(const MdsHost*, MdsCameraKey* out, int32_t capacity) {
    if (!OnMainThread())
        return MDS_E_THREAD;
    if (g_Block == nullptr || g_Block->CameraKeys() == nullptr)
        return MDS_E_NOT_FOUND;
    const mdl::CameraKey* keys = g_Block->CameraKeys();
    return Walk(keys, 0, [&](std::uint32_t index, int32_t i) {
        if (out == nullptr || i >= capacity)
            return;
        const mdl::CameraKey& key = keys[index];
        out[i].frame = static_cast<int32_t>(key.frame);
        std::memcpy(out[i].center, key.eye, sizeof(key.eye));
        std::memcpy(out[i].rotation, key.target, sizeof(key.target));
        out[i].distance = key.distance;
        out[i].fov = key.fov;
        out[i].perspective = key.perspective;
        std::memcpy(out[i].interpolation, key.interpolation, sizeof(key.interpolation));
        out[i].parent_model = key.parentModel;
        out[i].parent_bone = key.parentBone;
        out[i].selected = key.selected != 0 ? 1 : 0;
    });
}

int32_t MDS_CALL SetCameraKeys(const MdsHost*, const MdsCameraKey* keys, int32_t count) {
    if (keys == nullptr || count < 0)
        return MDS_E_ARGUMENT;
    if (const int32_t result = Editable(); result != MDS_OK)
        return result;
    MMDApp* app = g_Block;
    mdl::CameraKey* table = app->CameraKeys();
    if (table == nullptr)
        return MDS_E_NOT_FOUND;
    for (int32_t i = 0; i < count; ++i) {
        const MdsCameraKey& key = keys[i];
        if (key.frame < 0 || !Finite(key.center, 3) || !Finite(key.rotation, 3) || !std::isfinite(key.distance) ||
            key.fov < 1 || key.fov > 179 || !Curve(key.interpolation, 24))
            return MDS_E_ARGUMENT;
        if (key.parent_model >= 0) {
            const mdl::ModelRecord* parent = ModelAt(key.parent_model);
            if (parent == nullptr || !HasBone(*parent, key.parent_bone))
                return MDS_E_NOT_FOUND;
        }
    }
    if (count == 0)
        return 0;
    if (!Room(table, 1, mdl::kTimelineKeyCapacity, count))
        return MDS_E_FULL;
    for (std::size_t i = 0; i < mdl::kTimelineKeyCapacity; ++i)
        table[i].selected = 0;
    for (int32_t i = 0; i < count; ++i) {
        const MdsCameraKey& key = keys[i];
        mdl::CameraClipboardRecord record{};
        // The registrar adds the current frame.
        record.frame = static_cast<std::uint32_t>(key.frame) - static_cast<std::uint32_t>(app->CurrentFrame());
        std::memcpy(record.eye, key.center, sizeof(record.eye));
        std::memcpy(record.target, key.rotation, sizeof(record.target));
        record.distance = key.distance;
        record.fov = key.fov;
        record.perspective = key.perspective != 0 ? 1 : 0;
        std::memcpy(record.interpolation, key.interpolation, sizeof(record.interpolation));
        record.parentModel = key.parent_model >= 0 ? key.parent_model : -1;
        record.parentBone = key.parent_model >= 0 ? key.parent_bone : 0;
        RegisterCameraKey(app, record);
    }
    CameraChanged();
    return count;
}

int32_t MDS_CALL DeleteCameraKeys(const MdsHost*, int32_t first, int32_t last) {
    if (const int32_t result = Editable(); result != MDS_OK)
        return result;
    mdl::CameraKey* table = g_Block->CameraKeys();
    if (table == nullptr)
        return MDS_E_NOT_FOUND;
    std::vector<std::uint32_t> found;
    Walk(table, 0, [&](std::uint32_t index, int32_t) {
        const auto frame = static_cast<int64_t>(table[index].frame);
        if (frame >= first && frame <= last)
            found.push_back(index);
    });
    for (const std::uint32_t index : found) {
        mdl::CameraKey& key = table[index];
        const std::uint32_t previous = key.previous, next = key.next;
        const std::int32_t fov = key.fov;
        const std::uint8_t perspective = key.perspective;
        if (index != 0) {
            table[previous].next = next;
            if (next != 0)
                table[next].previous = previous;
        }
        key = mdl::CameraKey{};
        key.next = index == 0 ? next : 0;
        key.distance = -45.0f;
        key.eye[1] = index == 0 ? 10.0f : 0.0f;
        key.fov = fov;
        key.perspective = perspective;
        std::memset(key.interpolation[0], 20, 12);
        std::memset(key.interpolation[2], 107, 12);
        key.parentModel = -1;
    }
    if (!found.empty())
        CameraChanged();
    return static_cast<int32_t>(found.size());
}

} // namespace

void FillPluginSceneApi(MdsHost* host) {
    host->current_frame = CurrentFrame;
    host->set_current_frame = SetCurrentFrame;
    host->is_playing = IsPlaying;
    host->models = Models;
    host->selected_model = SelectedModel;
    host->model_info = ModelInfo;
    host->bone_info = BoneInfo;
    host->morph_info = MorphInfo;
    host->find_bone = FindBone;
    host->find_morph = FindMorph;
    host->bone_pose = BonePose;
    host->bone_matrix = BoneMatrix;
    host->set_bone_poses = SetBonePoses;
    host->set_morph_value = SetMorphValue;
    host->bone_keys = BoneKeys;
    host->set_bone_keys = SetBoneKeys;
    host->delete_bone_keys = DeleteBoneKeys;
    host->morph_keys = MorphKeys;
    host->set_morph_keys = SetMorphKeys;
    host->delete_morph_keys = DeleteMorphKeys;
    host->camera_keys = CameraKeys;
    host->set_camera_keys = SetCameraKeys;
    host->delete_camera_keys = DeleteCameraKeys;
}

void StartScenePlugins(MMDApp* app) {
    if (app == nullptr)
        return;
    g_thread = GetCurrentThreadId();
    PluginHostSetup setup;
    setup.window = app->MainWindow();
    wchar_t path[1024] = {};
    const DWORD length = GetModuleFileNameW(nullptr, path, 1024);
    setup.directory.assign(path, length < 1024 ? length : 0);
    setup.directory.resize(setup.directory.find_last_of(L'\\') + 1); // npos + 1 == 0
    setup.english = app->EnglishUI() != 0;
    const RenderBackend backend = ActiveRenderBackend();
    setup.renderer = backend == RenderBackend::D3D11 ? 11 : backend == RenderBackend::D3D12 ? 12 : 9;
    const std::string version = kVersion;
    setup.version.assign(version.begin(), version.end());
    setup.fillScene = [](MdsHost* host) {
        FillPluginSceneApi(host);
        FillPluginFileApi(host);
    };
    StartPlugins(setup);
}

void PluginsTick(MMDApp* app) {
    if (app == nullptr)
        return;
    // Compared with the last pass, so nothing in the ported code has to report.
    struct Seen {
        int frame = 0, playing = 0, selected = -1;
        mdl::ModelRecord* models[kModelSlotCount] = {};
    };
    static Seen seen;
    if (LoadedPluginCount() != 0) {
        Seen now;
        now.frame = app->state.currentFrame;
        now.playing = app->PlaybackActive() != 0 ? 1 : 0;
        now.selected = SelectedSlot();
        std::copy(app->ModelSlots(), app->ModelSlots() + kModelSlotCount, now.models);
        const Seen before = seen;
        seen = now;
        if (!std::equal(std::begin(now.models), std::end(now.models), std::begin(before.models)))
            PluginsEvent(MDS_EVENT_MODELS_CHANGED, 0);
        if (now.selected != before.selected)
            PluginsEvent(MDS_EVENT_MODEL_SELECTED, now.selected);
        if (now.playing != before.playing)
            PluginsEvent(MDS_EVENT_PLAYBACK, now.playing);
        if (now.frame != before.frame)
            PluginsEvent(MDS_EVENT_FRAME_CHANGED, now.frame);
    }
    PluginFilesTick(app);
    PluginsIdle(app->DeltaTime(), app->EnglishUI() != 0);
}

} // namespace mikudancestudio
