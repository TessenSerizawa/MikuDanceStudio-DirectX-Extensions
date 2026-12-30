// Extension: morph keys in the undo history of a model.  The rings of the original
// only hold bone keys; the morph keys an edit changed are kept here, per ring slot.
#pragma once

#include <cstdint>
#include <cstring>
#include <map>
#include <vector>

#include "mikudancestudio/model.hpp"

namespace mikudancestudio::mdl {

struct MorphKeyChange {
    std::int32_t index;
    MorphKey before, after;
};

struct MorphHistory {
    std::vector<MorphKey> known; // the keys at the last look
    int latest = 0;              // LatestUndoCursor() at the last look
    std::map<int, std::vector<MorphKeyChange>> slots;
};

inline std::map<const ModelRecord*, MorphHistory>& MorphHistories() {
    static std::map<const ModelRecord*, MorphHistory> histories;
    return histories;
}
inline void ForgetUndoMorphs(const ModelRecord* model) { MorphHistories().erase(model); }

// The selection mark is no edit.
inline bool SameMorphKey(const MorphKey& a, const MorphKey& b) {
    return a.frame == b.frame && a.previous == b.previous && a.next == b.next && a.value == b.value;
}

inline float MorphValueAt(const ModelRecord& model, std::uint32_t morph, std::uint32_t frame) {
    const MorphKey* const keys = model.morphKeys;
    std::uint32_t at = morph;
    for (std::size_t steps = 0; steps < kMorphKeyCapacity; ++steps) {
        const std::uint32_t next = keys[at].next;
        if (next == 0 || next >= kMorphKeyCapacity)
            return keys[at].value;
        if (keys[next].frame > frame) {
            const float part = keys[next].frame > keys[at].frame && frame > keys[at].frame
                                   ? static_cast<float>(frame - keys[at].frame) /
                                         static_cast<float>(keys[next].frame - keys[at].frame)
                                   : 0.0f;
            return keys[at].value + (keys[next].value - keys[at].value) * part;
        }
        at = next;
    }
    return keys[morph].value;
}

// Takes back (or repeats) the morph keys of a ring slot.
inline void SwapUndoMorphs(ModelRecord* model, int slot, bool undo, std::uint32_t frame) {
    const auto history = MorphHistories().find(model);
    if (history == MorphHistories().end() || model->morphKeys == nullptr)
        return;
    const auto changes = history->second.slots.find(slot);
    if (changes == history->second.slots.end())
        return;
    std::vector<float> values(model->morphCount);
    for (std::uint32_t i = 0; i < model->morphCount; ++i)
        values[i] = MorphValueAt(*model, i, frame);
    for (const MorphKeyChange& change : changes->second) {
        MorphKey& key = model->morphKeys[change.index];
        const auto selected = key.allocated;
        key = undo ? change.before : change.after;
        key.allocated = selected;
        history->second.known[static_cast<std::size_t>(change.index)] = key;
    }
    for (std::uint32_t i = 0; i < model->morphCount; ++i) {
        const float value = MorphValueAt(*model, i, frame);
        if (value != values[i])
            model->morphs[i].value = value;
    }
}

} // namespace mikudancestudio::mdl
