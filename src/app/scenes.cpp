// See scenes.hpp.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <vector>

#include "mikudancestudio/edit_history.hpp"
#include "mikudancestudio/load_guard.hpp"
#include "mikudancestudio/mmd_app.hpp"
#include "mikudancestudio/mme_bridge.hpp"
#include "mikudancestudio/model.hpp"
#include "mikudancestudio/model_tools.hpp"
#include "mikudancestudio/ported_funcs.hpp"
#include "mikudancestudio/scenes.hpp"
#include "mikudancestudio/undo_morphs.hpp"

namespace mikudancestudio {
namespace scenes {
namespace {

// ---- keys of a scene ----------------------------------------------------------------

template <class Key> struct Entry {
    std::uint32_t index; // in the table; 0 or the track number for the first key
    Key key;
};
template <class Key> using Track = std::vector<Entry<Key>>; // in order of time

struct DisplayEntry {
    std::uint32_t index, frame;
    std::uint8_t visible;
    std::vector<std::uint8_t> ik;
    std::vector<mdl::BoneReference> parents;
};

struct ModelKeys {
    int slot = 0;
    std::uint32_t maxFrame = 0;
    std::vector<Track<mdl::BoneKey>> bones;
    std::vector<Track<mdl::MorphKey>> morphs;
    std::vector<DisplayEntry> display;
};
struct AccessoryKeys {
    int slot = 0;
    Track<mdl::AccessoryKey> keys;
};
struct Keys {
    std::int32_t lastFrame = 0;
    std::vector<ModelKeys> models;
    std::vector<AccessoryKeys> accessories;
    Track<mdl::CameraKey> camera;
    Track<mdl::LightKey> light;
    Track<mdl::SelfShadowKey> shadow;
    Track<mdl::GravityKey> gravity;
};
struct Scene {
    std::wstring name;
    Keys keys; // not of the shown scene
};

struct State {
    std::vector<Scene> scenes; // empty or at least two
    int current = 0;
    int beforePlayback = -1;
};
State& All() {
    static State state;
    return state;
}

// ---- names, to find bones and morphs again in another model --------------------------

struct Names {
    std::vector<std::string> bones, morphs, iks, parents; // parents: bones with an external parent
};

Names NamesOf(const mdl::ModelRecord* model) {
    Names names;
    const auto bone = [&](std::int32_t index) {
        return index >= 0 && static_cast<std::uint32_t>(index) < model->boneCount
                   ? std::string(model->boneTable[index].name)
                   : std::string();
    };
    for (std::uint32_t i = 0; i < model->boneCount; ++i)
        names.bones.push_back(bone(static_cast<std::int32_t>(i)));
    for (std::uint32_t i = 0; i < model->morphCount; ++i)
        names.morphs.push_back(model->morphs[i].name);
    for (std::uint32_t i = 0; i < model->ikChainCount; ++i)
        names.iks.push_back(bone(model->ikChains[i].boneIndex));
    for (std::uint32_t i = 0; i < model->boneOrderCount; ++i)
        names.parents.push_back(
            bone(model->boneOrderTable[i].boneIndex)); // the first is the model itself
    return names;
}

struct Mapping { // old number -> number in the scene now, -1 = gone
    std::vector<int> bones, morphs, iks, parents;
    bool same = true;
};

std::vector<int> Match(const std::vector<std::string>& before, const std::vector<std::string>& now,
                       bool* same) {
    std::map<std::string, int> places;
    for (std::size_t i = now.size(); i-- > 0;)
        places[now[i]] = static_cast<int>(i);
    std::vector<int> result(before.size(), -1);
    for (std::size_t i = 0; i < before.size(); ++i) {
        if (i < now.size() && now[i] == before[i]) {
            result[i] = static_cast<int>(i);
            continue;
        }
        const auto found = places.find(before[i]);
        if (found != places.end())
            result[i] = found->second;
    }
    *same = *same && before == now;
    return result;
}

using Mappings = std::map<int, Mapping>; // by model slot

Mappings MapNames(MMDApp* app, const std::map<int, Names>& before) {
    Mappings mappings;
    for (const auto& [slot, names] : before) {
        Mapping mapping;
        const mdl::ModelRecord* const model =
            slot >= 0 && slot < kModelSlotCount ? app->ModelSlot(slot) : nullptr;
        const Names now = model != nullptr ? NamesOf(model) : Names{};
        mapping.bones = Match(names.bones, now.bones, &mapping.same);
        mapping.morphs = Match(names.morphs, now.morphs, &mapping.same);
        mapping.iks = Match(names.iks, now.iks, &mapping.same);
        mapping.parents = Match(names.parents, now.parents, &mapping.same);
        mappings[slot] = std::move(mapping);
    }
    return mappings;
}

int At(const std::vector<int>& map, std::int32_t index) {
    return index >= 0 && static_cast<std::size_t>(index) < map.size()
               ? map[static_cast<std::size_t>(index)]
               : -1;
}

// ---- tables <-> Keys -----------------------------------------------------------------

template <class Key> Track<Key> Take(const Key* keys, std::uint32_t first, std::size_t capacity) {
    Track<Key> track;
    std::uint32_t at = first;
    do {
        track.push_back({at, keys[at]});
        at = static_cast<std::uint32_t>(keys[at].next);
    } while (at != 0 && at < capacity && track.size() < capacity);
    return track;
}

template <class Key> void Free(Key* keys, std::uint32_t first, std::size_t capacity) {
    std::uint32_t at = static_cast<std::uint32_t>(keys[first].next);
    for (std::size_t steps = 0; at != 0 && at < capacity && steps < capacity; ++steps) {
        const std::uint32_t next = static_cast<std::uint32_t>(keys[at].next);
        keys[at] = Key{};
        at = next;
    }
    keys[first].next = 0;
}

// Writes a track.  `next` counts the free places when the keys get new numbers,
// otherwise (null) they go where they came from.
template <class Key>
void Put(Key* keys, std::uint32_t first, const Track<Key>& track, std::size_t capacity,
         std::uint32_t* next) {
    std::uint32_t before = first;
    for (std::size_t i = 0; i < track.size(); ++i) {
        const std::uint32_t at = i == 0 ? first : next != nullptr ? (*next)++ : track[i].index;
        if (at >= capacity)
            return;
        keys[at] = track[i].key;
        keys[at].next = 0;
        keys[at].previous = i == 0 ? 0 : before;
        if (i != 0)
            keys[before].next = at;
        before = at;
    }
}

// The number of a morph called "シーン2" and so on (Shift-JIS), or 0.
int SceneMorph(const char* name) {
    constexpr char kScene[] = "\x83\x56\x81\x5B\x83\x93";
    constexpr std::size_t kLength = sizeof kScene - 1;
    if (std::strncmp(name, kScene, kLength) != 0 || name[kLength] < '1' || name[kLength] > '9')
        return 0;
    return std::atoi(name + kLength);
}

bool IsSwitchModel(const mdl::ModelRecord* model) {
    for (std::uint32_t i = 0; i < model->morphCount; ++i)
        if (SceneMorph(model->morphs[i].name) == 2)
            return true;
    return false;
}

Keys Gather(MMDApp* app) {
    Keys keys;
    keys.lastFrame = app->LastRegisteredFrame();
    for (int slot = 0; slot < kModelSlotCount; ++slot) {
        const mdl::ModelRecord* const model = app->ModelSlot(slot);
        if (model == nullptr || IsSwitchModel(model))
            continue;
        ModelKeys tracks;
        tracks.slot = slot;
        tracks.maxFrame = model->maxFrame;
        for (std::uint32_t i = 0; i < model->boneCount; ++i)
            tracks.bones.push_back(Take(model->boneKeys, i, mdl::kBoneKeyCapacity));
        for (std::uint32_t i = 0; i < model->morphCount; ++i)
            tracks.morphs.push_back(Take(model->morphKeys, i, mdl::kMorphKeyCapacity));
        std::uint32_t at = 0;
        do {
            const mdl::DisplayKey& key = model->displayKeys[at];
            DisplayEntry entry{at, key.frame, key.visible, {}, {}};
            if (key.ikStates != nullptr)
                entry.ik.assign(key.ikStates, key.ikStates + model->ikChainCount);
            if (key.selectorStates != nullptr)
                entry.parents.assign(key.selectorStates,
                                     key.selectorStates + model->boneOrderCount);
            tracks.display.push_back(std::move(entry));
            at = key.next;
        } while (at != 0 && at < mdl::kDisplayKeyCapacity &&
                 tracks.display.size() < mdl::kDisplayKeyCapacity);
        keys.models.push_back(std::move(tracks));
    }
    for (int slot = 0; slot < mdl::kAccessorySlotCount; ++slot)
        if (app->AccessorySlot(slot) != nullptr && app->AccessoryKeys(slot) != nullptr)
            keys.accessories.push_back(
                {slot, Take(app->AccessoryKeys(slot), 0, mdl::kTimelineKeyCapacity)});
    keys.camera = Take(app->CameraKeys(), 0, mdl::kTimelineKeyCapacity);
    keys.light = Take(app->LightKeys(), 0, mdl::kTimelineKeyCapacity);
    keys.shadow = Take(app->ShadowKeys(), 0, mdl::kTimelineKeyCapacity);
    keys.gravity = Take(app->GravityKeys(), 0, mdl::kTimelineKeyCapacity);
    return keys;
}

// Only what is at frame 0.
Keys FirstFrameOf(const Keys& keys) {
    Keys first = keys;
    const auto cut = [](auto& track) { track.erase(track.begin() + 1, track.end()); };
    first.lastFrame = 0;
    for (ModelKeys& model : first.models) {
        model.maxFrame = 0;
        for (auto& track : model.bones)
            cut(track);
        for (auto& track : model.morphs)
            cut(track);
        cut(model.display);
    }
    for (AccessoryKeys& accessory : first.accessories)
        cut(accessory.keys);
    cut(first.camera);
    cut(first.light);
    cut(first.shadow);
    cut(first.gravity);
    return first;
}

void MapParent(const Mappings* mappings, MMDApp* app, std::int32_t& model, std::int32_t& bone) {
    if (model < 0)
        return;
    if (mappings != nullptr) {
        const auto found = mappings->find(model);
        const int now = found != mappings->end() ? At(found->second.bones, bone) : -1;
        if (now < 0) {
            if (found == mappings->end())
                model = -1;
            bone = 0;
        } else {
            bone = now;
        }
    }
    const mdl::ModelRecord* const parent =
        model >= 0 && model < kModelSlotCount ? app->ModelSlot(model) : nullptr;
    if (parent == nullptr) { // deleted since
        model = -1;
        bone = 0;
    } else if (bone < 0 || static_cast<std::uint32_t>(bone) >= parent->boneCount) {
        bone = 0;
    }
}

// Replaces the keys in the tables.  With `mappings`, tracks are found by name.
void Install(MMDApp* app, const Keys& keys, const Mappings* mappings) {
    const ModelKeys* found[kModelSlotCount] = {};
    for (const ModelKeys& tracks : keys.models)
        if (tracks.slot >= 0 && tracks.slot < kModelSlotCount)
            found[tracks.slot] = &tracks;
    for (int slot = 0; slot < kModelSlotCount; ++slot) {
        mdl::ModelRecord* const model = app->ModelSlot(slot);
        if (model == nullptr || IsSwitchModel(model))
            continue;
        // Free everything first: the numbers of two tracks may be exchanged.
        for (std::uint32_t i = 0; i < model->boneCount; ++i)
            Free(model->boneKeys, i, mdl::kBoneKeyCapacity);
        for (std::uint32_t i = 0; i < model->morphCount; ++i)
            Free(model->morphKeys, i, mdl::kMorphKeyCapacity);
        for (std::uint32_t at = model->displayKeys[0].next;
             at != 0 && at < mdl::kDisplayKeyCapacity;) {
            mdl::DisplayKey& key = model->displayKeys[at];
            at = key.next;
            key.frame = key.previous = key.next = 0;
            key.allocated = 0;
        }
        model->displayKeys[0].next = 0;
        model->maxFrame = 0;
        const ModelKeys* const tracks = found[slot];
        if (tracks == nullptr)
            continue; // added later: only its first keys
        const Mapping* mapping = nullptr;
        if (mappings != nullptr) {
            const auto entry = mappings->find(slot);
            if (entry != mappings->end() && !entry->second.same)
                mapping = &entry->second;
        }
        if (mapping == nullptr && (tracks->bones.size() != model->boneCount ||
                                   tracks->morphs.size() != model->morphCount))
            continue;
        model->maxFrame = tracks->maxFrame;
        std::uint32_t nextBone = model->boneCount, nextMorph = model->morphCount, nextDisplay = 1;
        for (std::size_t i = 0; i < tracks->bones.size(); ++i) {
            const int bone = mapping != nullptr ? At(mapping->bones, static_cast<std::int32_t>(i))
                                                : static_cast<int>(i);
            if (bone >= 0)
                Put(model->boneKeys, static_cast<std::uint32_t>(bone), tracks->bones[i],
                    mdl::kBoneKeyCapacity, mapping != nullptr ? &nextBone : nullptr);
        }
        for (std::size_t i = 0; i < tracks->morphs.size(); ++i) {
            const int morph = mapping != nullptr ? At(mapping->morphs, static_cast<std::int32_t>(i))
                                                 : static_cast<int>(i);
            if (morph >= 0)
                Put(model->morphKeys, static_cast<std::uint32_t>(morph), tracks->morphs[i],
                    mdl::kMorphKeyCapacity, mapping != nullptr ? &nextMorph : nullptr);
        }
        std::uint32_t before = 0;
        for (std::size_t i = 0; i < tracks->display.size(); ++i) {
            const DisplayEntry& entry = tracks->display[i];
            const std::uint32_t at = i == 0 ? 0 : mapping != nullptr ? nextDisplay++ : entry.index;
            if (at >= mdl::kDisplayKeyCapacity)
                break;
            mdl::DisplayKey& key = model->displayKeys[at];
            key.frame = entry.frame;
            key.visible = entry.visible;
            key.previous = i == 0 ? 0 : before;
            key.next = 0;
            if (i != 0)
                model->displayKeys[before].next = at;
            before = at;
            if (key.ikStates != nullptr) {
                std::fill_n(key.ikStates, model->ikChainCount, std::uint8_t(1));
                for (std::size_t k = 0; k < entry.ik.size(); ++k) {
                    const int ik = mapping != nullptr
                                       ? At(mapping->iks, static_cast<std::int32_t>(k))
                                       : static_cast<int>(k);
                    if (ik >= 0 && static_cast<std::uint32_t>(ik) < model->ikChainCount)
                        key.ikStates[ik] = entry.ik[k];
                }
            }
            if (key.selectorStates != nullptr) {
                std::fill_n(key.selectorStates, model->boneOrderCount, mdl::BoneReference{-1, 0});
                for (std::size_t k = 0; k < entry.parents.size(); ++k) {
                    const int parent = mapping != nullptr
                                           ? At(mapping->parents, static_cast<std::int32_t>(k))
                                           : static_cast<int>(k);
                    if (parent < 0 || static_cast<std::uint32_t>(parent) >= model->boneOrderCount)
                        continue;
                    mdl::BoneReference reference = entry.parents[k];
                    MapParent(mappings, app, reference.modelIndex, reference.boneIndex);
                    key.selectorStates[parent] = reference;
                }
            }
        }
    }
    const auto global = [&](auto* table, auto track) {
        Free(table, 0, mdl::kTimelineKeyCapacity);
        if (track.empty())
            return;
        Put(table, 0, track, mdl::kTimelineKeyCapacity, nullptr);
    };
    auto camera = keys.camera;
    for (auto& entry : camera)
        MapParent(mappings, app, entry.key.parentModel, entry.key.parentBone);
    global(app->CameraKeys(), camera);
    global(app->LightKeys(), keys.light);
    global(app->ShadowKeys(), keys.shadow);
    global(app->GravityKeys(), keys.gravity);
    for (int slot = 0; slot < mdl::kAccessorySlotCount; ++slot) {
        if (app->AccessorySlot(slot) == nullptr || app->AccessoryKeys(slot) == nullptr)
            continue;
        Track<mdl::AccessoryKey> track;
        for (const AccessoryKeys& accessory : keys.accessories)
            if (accessory.slot == slot)
                track = accessory.keys;
        for (auto& entry : track)
            MapParent(mappings, app, entry.key.parentModel, entry.key.parentBone);
        global(app->AccessoryKeys(slot), track);
    }
    app->LastRegisteredFrame() = keys.lastFrame;
}

// ---- switching -----------------------------------------------------------------------

void SwapTables(MMDApp* app, int scene) {
    State& all = All();
    if (scene == all.current)
        return;
    all.scenes[static_cast<std::size_t>(all.current)].keys = Gather(app);
    Keys keys;
    std::swap(keys, all.scenes[static_cast<std::size_t>(scene)].keys);
    Install(app, keys, nullptr);
    all.current = scene;
}

void ForgetUndo(MMDApp* app) {
    for (int slot = 0; slot < kModelSlotCount; ++slot) {
        mdl::ModelRecord* const model = app->ModelSlot(slot);
        if (model == nullptr)
            continue;
        for (auto& ring : model->undoRings)
            for (auto& step : ring.slots)
                step.operation = mdl::UndoOperation::Empty;
        model->UndoCursor() = model->LatestUndoCursor() = 0;
        model->undoDirty = model->redoDirty = 0;
        mdl::ForgetUndoMorphs(model);
    }
    ForgetSceneHistory();
}

void SeekEverything(MMDApp* app, int frame) {
    for (int slot = 0; slot < kModelSlotCount; ++slot)
        if (app->ModelSlot(slot) != nullptr)
            SeekModelFrame(*app->ModelSlot(slot), frame, app->PlaybackPhysicsMode());
    ReloadModels(app); // camera and light
    ApplyGravityTrack(app);
    for (int slot = 0; slot < mdl::kAccessorySlotCount; ++slot)
        if (app->AccessorySlot(slot) != nullptr)
            ApplyAccessoryTrack(app, slot);
}

void RefreshAfterSwitch(MMDApp* app) {
    ForgetUndo(app);
    for (int slot = 0; slot < kModelSlotCount; ++slot)
        if (mdl::ModelRecord* const model = app->ModelSlot(slot))
            if (model->bonePhysicsState != nullptr)
                std::memset(model->bonePhysicsState, 0, model->boneCount);
    SeekEverything(app, app->CurrentFrame());
    RefreshLightPanel(app);
    RefreshSelfShadowPanel(app);
    SyncAccessoryEditPanel(app);
    RebuildTimelineTrackPanel(app);
    PostModelReload2(app); // the undo buttons as well
    app->PhysicsResetPending() = 1;
    InvalidateRect(static_cast<HWND>(app->Hwnd()), nullptr, FALSE);
}

bool Idle(MMDApp* app) {
    return app->PlaybackActive() == 0 && app->RecordingWindow() == nullptr && !LoadGuard::Active();
}

std::wstring DefaultName(std::size_t number) {
    return L"\u30B7\u30FC\u30F3" + std::to_wstring(number); // シーンN
}

// ---- the file beside the project -----------------------------------------------------

using Magic = std::array<char, 8>;
constexpr Magic kMagic = {'M', 'D', 'S', 'S', 'C', 'N', '1', 0};

constexpr std::int32_t kVideoOffsetTag = 0x4F444956; // "VIDO", after the scenes

class Writer {
public:
    std::vector<char> bytes;
    template <class T> void Value(const T& value) {
        static_assert(std::is_trivially_copyable_v<T>);
        const char* const first = reinterpret_cast<const char*>(&value);
        bytes.insert(bytes.end(), first, first + sizeof value);
    }
    void Count(std::size_t count) { Value(static_cast<std::uint32_t>(count)); }
    void Text(const std::string& text) {
        Count(text.size());
        bytes.insert(bytes.end(), text.begin(), text.end());
    }
    void Texts(const std::vector<std::string>& texts) {
        Count(texts.size());
        for (const auto& text : texts)
            Text(text);
    }
    template <class Key> void Keys(const Track<Key>& track) {
        Count(track.size());
        for (const auto& entry : track)
            Value(entry);
    }
};

class Reader {
public:
    explicit Reader(std::vector<char> bytes) : bytes_(std::move(bytes)) {}
    std::size_t Left() const { return bytes_.size() - at_; }
    bool good = true;
    template <class T> void Value(T& value) {
        static_assert(std::is_trivially_copyable_v<T>);
        if (bytes_.size() - at_ < sizeof value) {
            good = false;
            value = T{};
            return;
        }
        std::memcpy(&value, bytes_.data() + at_, sizeof value);
        at_ += sizeof value;
    }
    std::size_t Count(std::size_t itemSize) {
        std::uint32_t count = 0;
        Value(count);
        if (count > (bytes_.size() - at_) / itemSize) {
            good = false;
            return 0;
        }
        return count;
    }
    std::string Text() {
        const std::size_t size = Count(1);
        std::string text(bytes_.data() + at_, size);
        at_ += size;
        return text;
    }
    std::vector<std::string> Texts() {
        std::vector<std::string> texts(Count(4));
        for (auto& text : texts)
            text = Text();
        return texts;
    }
    // Frames in order, the first one at 0, numbers inside the table and used once.
    template <class Key>
    Track<Key> Keys(std::uint32_t first, std::size_t capacity, std::vector<bool>* used) {
        Track<Key> track(Count(sizeof(Entry<Key>)));
        for (std::size_t i = 0; i < track.size(); ++i) {
            Value(track[i]);
            const std::uint32_t index = track[i].index;
            if (index >= capacity ||
                (i == 0 ? index != first || track[i].key.frame != 0
                        : (*used)[index] || track[i].key.frame < track[i - 1].key.frame))
                good = false;
            else
                (*used)[index] = true;
        }
        if (track.empty())
            good = false;
        return track;
    }

private:
    std::vector<char> bytes_;
    std::size_t at_ = 0;
};

void WriteKeys(Writer& out, const Keys& keys) {
    out.Value(keys.lastFrame);
    out.Count(keys.models.size());
    for (const ModelKeys& model : keys.models) {
        out.Value(model.slot);
        out.Value(model.maxFrame);
        out.Count(model.bones.size());
        for (const auto& track : model.bones)
            out.Keys(track);
        out.Count(model.morphs.size());
        for (const auto& track : model.morphs)
            out.Keys(track);
        out.Count(model.display.size());
        for (const DisplayEntry& entry : model.display) {
            out.Value(entry.index);
            out.Value(entry.frame);
            out.Value(entry.visible);
            out.Count(entry.ik.size());
            for (const auto state : entry.ik)
                out.Value(state);
            out.Count(entry.parents.size());
            for (const auto& parent : entry.parents)
                out.Value(parent);
        }
    }
    out.Count(keys.accessories.size());
    for (const AccessoryKeys& accessory : keys.accessories) {
        out.Value(accessory.slot);
        out.Keys(accessory.keys);
    }
    out.Keys(keys.camera);
    out.Keys(keys.light);
    out.Keys(keys.shadow);
    out.Keys(keys.gravity);
}

Keys ReadKeys(Reader& in) {
    Keys keys;
    in.Value(keys.lastFrame);
    keys.models.resize(in.Count(16));
    for (ModelKeys& model : keys.models) {
        in.Value(model.slot);
        in.Value(model.maxFrame);
        std::vector<bool> used(mdl::kBoneKeyCapacity);
        model.bones.resize(in.Count(4));
        if (model.bones.size() > mdl::kBoneKeyCapacity)
            in.good = false;
        for (std::size_t i = 0; in.good && i < model.bones.size(); ++i)
            used[i] = true;
        for (std::size_t i = 0; in.good && i < model.bones.size(); ++i)
            model.bones[i] =
                in.Keys<mdl::BoneKey>(static_cast<std::uint32_t>(i), mdl::kBoneKeyCapacity, &used);
        used.assign(mdl::kMorphKeyCapacity, false);
        model.morphs.resize(in.Count(4));
        if (model.morphs.size() > mdl::kMorphKeyCapacity)
            in.good = false;
        for (std::size_t i = 0; in.good && i < model.morphs.size(); ++i)
            used[i] = true;
        for (std::size_t i = 0; in.good && i < model.morphs.size(); ++i)
            model.morphs[i] = in.Keys<mdl::MorphKey>(static_cast<std::uint32_t>(i),
                                                     mdl::kMorphKeyCapacity, &used);
        used.assign(mdl::kDisplayKeyCapacity, false);
        model.display.resize(in.Count(9));
        for (std::size_t i = 0; in.good && i < model.display.size(); ++i) {
            DisplayEntry& entry = model.display[i];
            in.Value(entry.index);
            in.Value(entry.frame);
            in.Value(entry.visible);
            entry.ik.resize(in.Count(1));
            for (auto& state : entry.ik)
                in.Value(state);
            entry.parents.resize(in.Count(sizeof(mdl::BoneReference)));
            for (auto& parent : entry.parents)
                in.Value(parent);
            if (entry.index >= mdl::kDisplayKeyCapacity || used[entry.index] ||
                (i == 0 && (entry.index != 0 || entry.frame != 0)) ||
                (i != 0 && entry.frame < model.display[i - 1].frame))
                in.good = false;
            else
                used[entry.index] = true;
        }
        if (!in.good || model.display.empty())
            return in.good = false, Keys{};
    }
    const auto global = [&](auto& track) {
        using Key = decltype(track[0].key);
        std::vector<bool> used(mdl::kTimelineKeyCapacity);
        track = in.Keys<Key>(0, mdl::kTimelineKeyCapacity, &used);
    };
    keys.accessories.resize(in.Count(8));
    for (AccessoryKeys& accessory : keys.accessories) {
        in.Value(accessory.slot);
        if (in.good)
            global(accessory.keys);
    }
    if (in.good)
        global(keys.camera);
    if (in.good)
        global(keys.light);
    if (in.good)
        global(keys.shadow);
    if (in.good)
        global(keys.gravity);
    return keys;
}

std::wstring Beside(const wchar_t* project) { return std::wstring(project) + L".scenes"; }

// Scenes from the second on.  `names`: the models the numbers belong to.
bool WriteScenes(const std::wstring& path, const std::map<int, Names>& names) {
    const State& all = All();
    Writer out;
    out.Value(kMagic);
    out.Count(names.size());
    for (const auto& [slot, name] : names) {
        out.Value(slot);
        out.Texts(name.bones);
        out.Texts(name.morphs);
        out.Texts(name.iks);
        out.Texts(name.parents);
    }
    const auto text = [&](const std::wstring& value) {
        std::string bytes(value.size() * 2, '\0');
        for (std::size_t i = 0; i < value.size(); ++i) {
            bytes[2 * i] = static_cast<char>(value[i] & 0xFF);
            bytes[2 * i + 1] = static_cast<char>(value[i] >> 8 & 0xFF);
        }
        out.Text(bytes);
    };
    out.Count(static_cast<std::size_t>(Count()));
    text(Name(0));
    for (std::size_t i = 1; i < all.scenes.size(); ++i) {
        text(all.scenes[i].name);
        WriteKeys(out, all.scenes[i].keys);
    }
    out.Value(kVideoOffsetTag);
    out.Value(g_videoOffset);
    // Complete in a temporary file first.
    const std::wstring temporary = path + L".tmp";
    std::FILE* const file = _wfopen(temporary.c_str(), L"wb");
    if (file == nullptr)
        return false;
    bool good = std::fwrite(out.bytes.data(), 1, out.bytes.size(), file) == out.bytes.size();
    good = std::fclose(file) == 0 && good;
    if (good)
        good = MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING) != FALSE;
    if (!good)
        DeleteFileW(temporary.c_str());
    return good;
}

std::map<int, Names> AllNames(MMDApp* app) {
    std::map<int, Names> names;
    for (int slot = 0; slot < kModelSlotCount; ++slot)
        if (app->ModelSlot(slot) != nullptr)
            names[slot] = NamesOf(app->ModelSlot(slot));
    return names;
}

} // namespace

// ---- interface -------------------------------------------------------------------------

int Count() { return All().scenes.empty() ? 1 : static_cast<int>(All().scenes.size()); }
int Current() { return All().current; }
std::wstring Name(int scene) {
    const State& all = All();
    return scene >= 0 && static_cast<std::size_t>(scene) < all.scenes.size()
               ? all.scenes[static_cast<std::size_t>(scene)].name
               : DefaultName(static_cast<std::size_t>(scene) + 1);
}

bool Add(MMDApp* app, bool copyKeys) {
    State& all = All();
    if (!Idle(app) || all.scenes.size() >= 99)
        return false;
    if (all.scenes.empty()) {
        all.scenes.resize(1);
        all.scenes[0].name = DefaultName(1);
        all.current = 0;
    }
    const Keys now = Gather(app);
    Scene scene;
    for (std::size_t number = all.scenes.size() + 1;; ++number) {
        scene.name = DefaultName(number);
        if (std::none_of(all.scenes.begin(), all.scenes.end(),
                         [&](const Scene& s) { return s.name == scene.name; }))
            break;
    }
    scene.keys = copyKeys ? now : FirstFrameOf(now);
    all.scenes.push_back(std::move(scene));
    app->SceneModified() = 1;
    return Show(app, static_cast<int>(all.scenes.size()) - 1);
}

bool Show(MMDApp* app, int scene) {
    if (!Idle(app) || scene < 0 || scene >= Count())
        return false;
    if (scene == Current())
        return true;
    SwapTables(app, scene);
    RefreshAfterSwitch(app);
    return true;
}

void Rename(MMDApp* app, int scene, const std::wstring& name) {
    State& all = All();
    if (scene < 0 || static_cast<std::size_t>(scene) >= all.scenes.size() || name.empty())
        return;
    all.scenes[static_cast<std::size_t>(scene)].name = name.substr(0, 40);
    app->SceneModified() = 1;
}

bool Remove(MMDApp* app, int scene) {
    State& all = All();
    if (!Idle(app) || scene < 0 || static_cast<std::size_t>(scene) >= all.scenes.size())
        return false;
    if (scene == all.current)
        Show(app, scene == 0 ? 1 : scene - 1);
    all.scenes.erase(all.scenes.begin() + scene);
    if (all.current > scene)
        --all.current;
    if (all.scenes.size() == 1) {
        all.scenes.clear();
        all.current = 0;
    }
    app->SceneModified() = 1;
    return true;
}

void Forget() {
    All() = {};
    g_videoOffset = 0;
}

SaveScope::SaveScope(MMDApp* app) : app_(app), shown_(Current()) {
    if (shown_ != 0)
        SwapTables(app_, 0);
}
SaveScope::~SaveScope() {
    if (shown_ != 0)
        SwapTables(app_, shown_);
}
bool SaveScope::WriteBeside(const wchar_t* project) const {
    const std::wstring path = Beside(project);
    if (All().scenes.empty() && g_videoOffset == 0) {
        // One written by this program for the project that was just replaced.
        if (std::FILE* const file = _wfopen(path.c_str(), L"rb")) {
            Magic magic{};
            const bool ours = std::fread(magic.data(), 1, 8, file) == 8 && magic == kMagic;
            std::fclose(file);
            if (ours)
                DeleteFileW(path.c_str());
        }
        return true;
    }
    return WriteScenes(path, AllNames(app_));
}

void ReadBeside(MMDApp* app, const wchar_t* project) {
    Forget();
    std::FILE* const file = _wfopen(Beside(project).c_str(), L"rb");
    if (file == nullptr)
        return;
    std::vector<char> bytes;
    char block[65536];
    for (std::size_t got; (got = std::fread(block, 1, sizeof block, file)) > 0;)
        bytes.insert(bytes.end(), block, block + got);
    std::fclose(file);
    Reader in(std::move(bytes));
    Magic magic;
    in.Value(magic);
    if (!in.good || magic != kMagic)
        return;
    std::map<int, Names> names;
    const std::size_t models = in.Count(20);
    for (std::size_t i = 0; in.good && i < models; ++i) {
        int slot = 0;
        in.Value(slot);
        Names& name = names[slot];
        name.bones = in.Texts();
        name.morphs = in.Texts();
        name.iks = in.Texts();
        name.parents = in.Texts();
    }
    const auto text = [&] {
        const std::string raw = in.Text();
        std::wstring value(raw.size() / 2, L'\0');
        for (std::size_t i = 0; i < value.size(); ++i)
            value[i] = static_cast<wchar_t>(static_cast<unsigned char>(raw[2 * i]) |
                                            static_cast<unsigned char>(raw[2 * i + 1]) << 8);
        return value;
    };
    State read;
    const std::size_t count = in.Count(4);
    if (count < 1 || count > 99)
        return;
    read.scenes.resize(count);
    read.scenes[0].name = text();
    for (std::size_t i = 1; in.good && i < count; ++i) {
        read.scenes[i].name = text();
        read.scenes[i].keys = ReadKeys(in);
    }
    if (in.good && in.Left() >= 8) {
        std::int32_t tag = 0, offset = 0;
        in.Value(tag);
        in.Value(offset);
        if (tag == kVideoOffsetTag && offset >= -kMaxVideoOffset && offset <= kMaxVideoOffset)
            g_videoOffset = offset;
    }
    if (in.good && count == 1)
        return;
    if (!in.good) {
        MessageBoxW(
            static_cast<HWND>(app->Hwnd()),
            app->EnglishUI() != 0
                ? L"The file with the further scenes is damaged. Only scene 1 was loaded."
                : L"\u8FFD\u52A0\u30B7\u30FC\u30F3\u306E\u30D5\u30A1\u30A4\u30EB\uFF08."
                  L"scenes\uFF09\u304C\u58CA\u308C\u3066\u3044\u307E\u3059\u3002\u30B7\u30FC\u30F3 "
                  L"1 \u3060\u3051\u3092\u8AAD\u307F\u8FBC\u307F\u307E\u3057\u305F\u3002",
            L"MikuDanceStudio", MB_OK | MB_ICONWARNING);
        return;
    }
    // Models that were replaced while loading: find the tracks by name once, by
    // putting each scene into the tables and taking it out again.
    const Mappings mappings = MapNames(app, names);
    const Keys first = Gather(app);
    for (std::size_t i = 1; i < count; ++i) {
        Install(app, read.scenes[i].keys, &mappings);
        read.scenes[i].keys = Gather(app);
    }
    Install(app, first, nullptr);
    All() = std::move(read);
}

bool Export(MMDApp* app, const wchar_t* project) {
    if (!Idle(app) || !WriteSceneCopy(app, project))
        return false;
    // WriteSceneCopy writes the shown scene; there are no others in this project.
    if (g_videoOffset == 0) {
        DeleteFileW(Beside(project).c_str());
    } else {
        State others = std::move(All()); // only the offset
        All() = {};
        const bool written = WriteScenes(Beside(project), {});
        All() = std::move(others);
        if (!written)
            return false;
    }
    mme::NotifyPmmCopied(project);
    return true;
}

std::wstring ExportWithModel(MMDApp* app, int slot, const wchar_t* path, const wchar_t* project) {
    const bool english = app->EnglishUI() != 0;
    mdl::ModelRecord* const before =
        slot >= 0 && slot < kModelSlotCount ? app->ModelSlot(slot) : nullptr;
    if (!Idle(app) || before == nullptr)
        return english
                   ? L"Select a model."
                   : L"\u30E2\u30C7\u30EB\u3092\u9078\u3093\u3067\u304F\u3060\u3055\u3044\u3002";
    const SaveScope scope(app); // scene 1 in the tables
    const LoadGuard guard(static_cast<HWND>(app->Hwnd()));
    const Keys keys = Gather(app);
    const std::map<int, Names> names = AllNames(app);

    auto* const model = static_cast<mdl::ModelRecord*>(::operator new(mdl::kSize));
    std::memset(model, 0, mdl::kSize);
    ModelInitDefaults(model);
    const bool loaded = ModelLoadPMD(model, static_cast<HWND>(app->Hwnd()), path, app->Renderer(),
                                     0, app->EnglishUI(), app->Physics(), app->PathWorkspace());
    std::wstring problem;
    if (!loaded) {
        problem = english ? L"The model could not be loaded."
                          : L"\u30E2\u30C7\u30EB\u3092\u8AAD\u307F\u8FBC\u3081\u307E\u305B\u3093"
                            L"\u3067\u3057\u305F\u3002";
    } else {
        model->comboSelIndex = before->comboSelIndex;
        model->comboSelIndex2 = before->comboSelIndex2;
        model->displayState = before->displayState;
        model->loadComplete = before->loadComplete;
        model->edgeScale = before->edgeScale;
        model->shadowEnabled = before->shadowEnabled;
        model->additiveBlend = before->additiveBlend;
        model->selectedBone = -1;
        // References of the present state besides the keys.
        struct Reference {
            std::int32_t *model, *bone, was;
        };
        std::vector<Reference> references;
        const auto note = [&](std::int32_t& m, std::int32_t& b) {
            if (m == slot)
                references.push_back({&m, &b, b});
        };
        note(app->CameraParentModel(), app->CameraParentBone());
        for (int a = 0; a < mdl::kAccessorySlotCount; ++a)
            if (app->AccessorySlot(a) != nullptr)
                note(app->AccessorySlot(a)->parentModel, app->AccessorySlot(a)->parentBone);
        for (int m = 0; m < kModelSlotCount; ++m)
            if (m != slot && app->ModelSlot(m) != nullptr)
                for (std::uint32_t r = 0; r < app->ModelSlot(m)->boneOrderCount; ++r)
                    note(app->ModelSlot(m)->boneOrderTable[r].linkedModel,
                         app->ModelSlot(m)->boneOrderTable[r].linkedBone);

        app->ModelSlot(slot) = model;
        const Mappings mappings = MapNames(app, names);
        const Mapping& mapping = mappings.at(slot);
        for (const Reference& reference : references)
            *reference.bone = std::max(0, At(mapping.bones, reference.was));
        for (std::uint32_t r = 0; r < before->boneOrderCount; ++r) {
            const int now = At(mapping.parents, static_cast<std::int32_t>(r));
            if (now >= 0) {
                model->boneOrderTable[now].linkedModel = before->boneOrderTable[r].linkedModel;
                model->boneOrderTable[now].linkedBone = before->boneOrderTable[r].linkedBone;
            }
        }
        Install(app, keys, &mappings);
        SeekModelFrame(*model, app->CurrentFrame(), 0);
        const bool written = WriteSceneCopy(app, project);
        // The other scenes keep their numbers and the names that belong to them.
        const bool nothingBeside = All().scenes.empty() && g_videoOffset == 0;
        const bool scenesWritten = nothingBeside || WriteScenes(Beside(project), names);
        if (nothingBeside)
            DeleteFileW(Beside(project).c_str());

        app->ModelSlot(slot) = before;
        for (const Reference& reference : references)
            *reference.bone = reference.was;
        Install(app, keys, nullptr);
        if (!written || !scenesWritten)
            problem =
                english
                    ? L"The project could not be written."
                    : L"PMM "
                      L"\u3092\u66F8\u304D\u51FA\u305B\u307E\u305B\u3093\u3067\u3057\u305F\u3002";
    }
    ModelDispose(model);
    ::operator delete(model);
    if (!problem.empty())
        return problem;

    // The effects: written for the open project, then with the other file name.
    mme::NotifyPmmCopied(project);
    std::wstring emm = project;
    const std::size_t dot = emm.find_last_of(L'.');
    emm = emm.substr(0, dot) + L".emm";
    if (std::FILE* const file = _wfopen(emm.c_str(), L"rb")) {
        std::string text;
        char block[4096];
        for (std::size_t got; (got = std::fread(block, 1, sizeof block, file)) > 0;)
            text.append(block, got);
        std::fclose(file);
        char old[1024] = {}, now[1024] = {};
        WideCharToMultiByte(CP_ACP, 0, before->path, -1, old, sizeof old, nullptr, nullptr);
        WideCharToMultiByte(CP_ACP, 0, path, -1, now, sizeof now, nullptr, nullptr);
        // Only the line of this model: another one may use the same file.
        std::string wanted;
        int number = 0;
        for (const int s : ModelSlotsInOrder(app)) {
            ++number;
            if (s == slot)
                wanted = "Pmd" + std::to_string(number) + " = ";
        }
        std::size_t at = text.find("\n" + wanted + old);
        if (at == std::string::npos)
            at = text.find(old);
        else
            at += 1 + wanted.size();
        if (at != std::string::npos && old[0] != '\0' && now[0] != '\0') {
            text.replace(at, std::strlen(old), now);
            if (std::FILE* const again = _wfopen(emm.c_str(), L"wb")) {
                std::fwrite(text.data(), 1, text.size(), again);
                std::fclose(again);
            }
        }
    }
    return {};
}

void PlaybackTick(MMDApp* app, float seconds) {
    State& all = All();
    if (all.scenes.empty() || !g_followSwitchModel)
        return;
    const int frame = static_cast<int>(seconds * 30.0f + 0.001f);
    int wanted = -1;
    for (int slot = 0; slot < kModelSlotCount; ++slot) {
        const mdl::ModelRecord* const model = app->ModelSlot(slot);
        if (model == nullptr || !IsSwitchModel(model))
            continue;
        wanted = std::max(wanted, 0);
        for (std::uint32_t m = 0; m < model->morphCount; ++m) {
            const int number = SceneMorph(model->morphs[m].name);
            if (number < 2 || number > static_cast<int>(all.scenes.size()))
                continue;
            // The value of the last key: no blending between keys.
            std::uint32_t at = m;
            for (std::uint32_t next; (next = model->morphKeys[at].next) != 0 &&
                                     static_cast<int>(model->morphKeys[next].frame) <= frame;)
                at = next;
            if (model->morphKeys[at].value >= 0.5f)
                wanted = std::max(wanted, number - 1);
        }
    }
    if (wanted < 0 || wanted == all.current)
        return;
    if (all.beforePlayback < 0)
        all.beforePlayback = all.current;
    // The timeline keeps its length: the end of the playback is already set.
    const auto last = app->LastRegisteredFrame();
    SwapTables(app, wanted);
    app->LastRegisteredFrame() = last;
    SeekEverything(app, frame);
    RestartPlaybackTracks(app, seconds);
    app->PhysicsResetPending() = 1;
}

void PlaybackEnded(MMDApp* app) {
    State& all = All();
    if (all.beforePlayback < 0 || !Idle(app))
        return;
    const int scene = all.beforePlayback;
    all.beforePlayback = -1;
    if (static_cast<std::size_t>(scene) < all.scenes.size()) {
        SwapTables(app, scene);
        RefreshAfterSwitch(app);
    }
}

} // namespace scenes
} // namespace mikudancestudio
