// Extension: the "display / IK / outside parent" track shown as one row for each value.
// A display key stores all values of a frame together, as in MMD and its files.  A lane
// is one of these values; its keys are the frames at which the value changes, and frame 0.
// Edits of lanes work on a copy of the track, which is then written back as ordinary keys.
#pragma once

#include <algorithm>
#include <cstdint>
#include <set>
#include <utility>
#include <vector>

#include "mikudancestudio/model.hpp"

namespace mikudancestudio::mdl {

struct DisplayValue {
    std::uint32_t frame = 0;
    std::vector<BoneReference> lanes; // visible, the IKs (0 / 1 in modelIndex), the parents
};
using DisplayTrack = std::vector<DisplayValue>;
using LaneKeys = std::set<std::pair<std::uint32_t, int>>; // frame, lane

inline bool SameLaneValue(const BoneReference& a, const BoneReference& b) {
    return a.modelIndex == b.modelIndex && a.boneIndex == b.boneIndex;
}

inline int DisplayLaneCount(const ModelRecord& model) {
    return 1 + static_cast<int>(model.ikChainCount) + static_cast<int>(model.boneOrderCount);
}
inline bool IsIkLane(const ModelRecord& model, int lane) {
    return lane > 0 && lane <= static_cast<int>(model.ikChainCount);
}
inline int LaneParent(const ModelRecord& model, int lane) { // negative: no parent lane
    return lane - 1 - static_cast<int>(model.ikChainCount);
}
inline BoneReference DefaultLaneValue(const ModelRecord& model, int lane) {
    return LaneParent(model, lane) >= 0 ? BoneReference{-1, 0} : BoneReference{1, 0};
}

inline BoneReference LaneValue(const ModelRecord& model, const DisplayKey& key, int lane) {
    if (lane == 0)
        return {key.visible != 0, 0};
    if (IsIkLane(model, lane))
        return {IkStates(key)[lane - 1] != 0, 0};
    return SelectorStates(key)[LaneParent(model, lane)];
}

// Visits the keys from frame 0 on.
template <class Visit> void VisitDisplayKeys(const ModelRecord& model, Visit visit) {
    if (model.displayKeys == nullptr)
        return;
    std::uint32_t at = 0;
    for (std::size_t steps = 0; steps < kDisplayKeyCapacity; ++steps) {
        visit(model.displayKeys[at]);
        at = model.displayKeys[at].next;
        if (at == 0 || at >= kDisplayKeyCapacity)
            return;
    }
}

template <class Visit> void VisitLaneKeys(const ModelRecord& model, int lane, Visit visit) {
    const DisplayKey* before = nullptr;
    VisitDisplayKeys(model, [&](const DisplayKey& key) {
        if (before == nullptr ||
            !SameLaneValue(LaneValue(model, *before, lane), LaneValue(model, key, lane)))
            visit(key.frame);
        before = &key;
    });
}

inline bool HasLaneKey(const ModelRecord& model, int lane, std::uint32_t frame) {
    bool found = false;
    VisitLaneKeys(model, lane, [&](std::uint32_t at) { found = found || at == frame; });
    return found;
}

// "Visible", and the IKs and parents that are changed by any key.
inline std::vector<int> ShownDisplayLanes(const ModelRecord& model) {
    std::vector<int> shown;
    for (int lane = 0; lane < DisplayLaneCount(model); ++lane) {
        const BoneReference usual = DefaultLaneValue(model, lane);
        bool used = lane == 0;
        VisitDisplayKeys(model, [&](const DisplayKey& key) {
            used = used || !SameLaneValue(LaneValue(model, key, lane), usual);
        });
        if (used)
            shown.push_back(lane);
    }
    return shown;
}

// ---- the copy ---------------------------------------------------------------
inline DisplayTrack ReadDisplayTrack(const ModelRecord& model) {
    DisplayTrack track;
    const int lanes = DisplayLaneCount(model);
    VisitDisplayKeys(model, [&](const DisplayKey& key) {
        DisplayValue value{key.frame, {}};
        value.lanes.reserve(lanes);
        for (int lane = 0; lane < lanes; ++lane)
            value.lanes.push_back(LaneValue(model, key, lane));
        track.push_back(std::move(value));
    });
    return track;
}

inline bool MatchesDisplayTrack(const ModelRecord& model, const DisplayTrack& track) {
    std::size_t at = 0;
    bool same = true;
    const int lanes = DisplayLaneCount(model);
    VisitDisplayKeys(model, [&](const DisplayKey& key) {
        same = same && at < track.size() && track[at].frame == key.frame &&
               static_cast<int>(track[at].lanes.size()) == lanes;
        for (int lane = 0; same && lane < lanes; ++lane)
            same = SameLaneValue(track[at].lanes[lane], LaneValue(model, key, lane));
        ++at;
    });
    return same && at == track.size();
}

inline std::set<std::uint32_t> SelectedDisplayFrames(const ModelRecord& model) {
    std::set<std::uint32_t> frames;
    VisitDisplayKeys(model, [&](const DisplayKey& key) {
        if (key.allocated)
            frames.insert(key.frame);
    });
    return frames;
}

// Replaces the whole track.  `selected`: the frames of the keys that stay selected.
inline bool WriteDisplayTrack(ModelRecord& model, const DisplayTrack& track,
                              const std::set<std::uint32_t>& selected) {
    if (model.displayKeys == nullptr || track.empty() || track.size() > kDisplayKeyCapacity)
        return false;
    const int ikCount = static_cast<int>(model.ikChainCount);
    for (std::size_t i = 0; i < kDisplayKeyCapacity; ++i) {
        DisplayKey& key = model.displayKeys[i];
        const bool used = i < track.size();
        key.frame = used ? track[i].frame : 0;
        key.previous = used && i != 0 ? static_cast<std::uint32_t>(i - 1) : 0;
        key.next = i + 1 < track.size() ? static_cast<std::uint32_t>(i + 1) : 0;
        key.allocated = used && selected.count(track[i].frame) != 0;
        const auto value = [&](int lane) {
            return used ? track[i].lanes[lane] : DefaultLaneValue(model, lane);
        };
        key.visible = value(0).modelIndex != 0;
        for (int n = 0; n < ikCount; ++n)
            IkStates(key)[n] = value(1 + n).modelIndex != 0;
        for (int n = 0; n < static_cast<int>(model.boneOrderCount); ++n)
            SelectorStates(key)[n] = value(1 + ikCount + n);
        if (used)
            model.maxFrame = (std::max)(model.maxFrame, key.frame);
    }
    return true;
}

// Sets the model to the values of a frame, as seeking does.
inline void ApplyDisplayTrack(ModelRecord& model, const DisplayTrack& track, std::uint32_t frame) {
    std::size_t at = 0;
    while (at + 1 < track.size() && track[at + 1].frame <= frame)
        ++at;
    const int ikCount = static_cast<int>(model.ikChainCount);
    model.loadComplete = track[at].lanes[0].modelIndex != 0;
    for (int n = 0; n < ikCount; ++n)
        model.ikChains[n].enabled = track[at].lanes[1 + n].modelIndex != 0;
    for (int n = 0; n < static_cast<int>(model.boneOrderCount); ++n) {
        const int lane = 1 + ikCount + n;
        const BoneReference& parent = track[at].lanes[lane];
        std::size_t first = at, next = at + 1;
        while (first > 0 && SameLaneValue(track[first - 1].lanes[lane], parent))
            --first;
        while (next < track.size() && SameLaneValue(track[next].lanes[lane], parent))
            ++next;
        BoneOrderEntry& binding = model.boneOrderTable[n];
        binding.linkedModel = parent.modelIndex;
        binding.linkedBone = parent.boneIndex;
        binding.windowStart = track[first].frame;
        binding.windowEnd = next < track.size() ? track[next].frame : 0;
    }
}

// ---- the edits --------------------------------------------------------------
struct LaneChange {
    std::uint32_t frame, from; // now, and before the edit
    BoneReference value;
    bool selected;
};
using LaneChanges = std::vector<std::vector<LaneChange>>;

inline LaneChanges ListLaneChanges(const DisplayTrack& track, const LaneKeys& selected) {
    LaneChanges lanes(track.front().lanes.size());
    for (std::size_t lane = 0; lane < lanes.size(); ++lane)
        for (std::size_t i = 0; i < track.size(); ++i)
            if (i == 0 || !SameLaneValue(track[i].lanes[lane], track[i - 1].lanes[lane]))
                lanes[lane].push_back(
                    {track[i].frame, track[i].frame, track[i].lanes[lane],
                     selected.count({track[i].frame, static_cast<int>(lane)}) != 0});
    return lanes;
}

// `frames`: the keys that remain even where no value changes.
inline DisplayTrack BuildDisplayTrack(const LaneChanges& lanes, std::set<std::uint32_t> frames) {
    frames.insert(0);
    for (const auto& lane : lanes)
        for (const LaneChange& change : lane)
            frames.insert(change.frame);
    DisplayTrack track;
    std::vector<std::size_t> at(lanes.size(), 0);
    for (const std::uint32_t frame : frames) {
        DisplayValue value{frame, {}};
        for (std::size_t lane = 0; lane < lanes.size(); ++lane) {
            while (at[lane] + 1 < lanes[lane].size() && lanes[lane][at[lane] + 1].frame <= frame)
                ++at[lane];
            value.lanes.push_back(lanes[lane][at[lane]].value);
        }
        track.push_back(std::move(value));
    }
    return track;
}

struct LaneEdit {
    DisplayTrack track;
    LaneKeys selected;
    std::set<std::uint32_t> whole; // selected keys of the common row
};

// Moves the selected keys.  Like the keys of other tracks they do not pass the key before
// or after them.  With whole keys among them everything moves by the same distance.
inline LaneEdit MoveLaneKeys(const LaneEdit& start, int delta) {
    LaneEdit result;
    LaneKeys moving = start.selected;
    std::set<std::uint32_t> whole = start.whole;
    whole.erase(0);
    const std::size_t laneCount = start.track.front().lanes.size();
    for (const std::uint32_t frame : whole)
        for (std::size_t lane = 0; lane < laneCount; ++lane)
            moving.insert({frame, static_cast<int>(lane)});
    LaneChanges lanes = ListLaneChanges(start.track, moving);
    for (auto& lane : lanes)
        lane.front().selected = false; // frame 0 stays

    const auto room = [&](std::int64_t gap) { // free frames up to a key that stays
        const std::int64_t wanted = delta;
        delta = static_cast<int>(delta < 0 ? (std::max)(wanted, 1 - gap)
                                           : (std::min)(wanted, gap - 1));
    };
    if (!whole.empty() && delta != 0) {
        for (const auto& lane : lanes)
            for (std::size_t i = 1; i < lane.size(); ++i) {
                if (!lane[i].selected)
                    continue;
                if (delta < 0 && !lane[i - 1].selected)
                    room(static_cast<std::int64_t>(lane[i].frame) - lane[i - 1].frame);
                if (delta > 0 && i + 1 < lane.size() && !lane[i + 1].selected)
                    room(static_cast<std::int64_t>(lane[i + 1].frame) - lane[i].frame);
            }
        for (std::size_t i = 1; i < start.track.size(); ++i) {
            if (whole.count(start.track[i].frame) == 0)
                continue;
            const std::size_t other = delta < 0 ? i - 1 : i + 1;
            if (other < start.track.size() && whole.count(start.track[other].frame) == 0)
                room(std::int64_t{delta < 0 ? start.track[i].frame - start.track[other].frame
                                            : start.track[other].frame - start.track[i].frame});
        }
    }
    for (auto& lane : lanes) {
        const auto move = [&](std::size_t i) {
            if (!lane[i].selected)
                return;
            std::int64_t frame = static_cast<std::int64_t>(lane[i].from) + delta;
            if (delta < 0)
                frame = (std::max)(frame, std::int64_t{lane[i - 1].frame} + 1);
            else if (i + 1 < lane.size())
                frame = (std::min)(frame, std::int64_t{lane[i + 1].frame} - 1);
            lane[i].frame = static_cast<std::uint32_t>(frame);
        };
        if (delta < 0)
            for (std::size_t i = 1; i < lane.size(); ++i)
                move(i);
        else if (delta > 0)
            for (std::size_t i = lane.size(); i-- > 1;)
                move(i);
    }

    // A key goes when all of its changes have moved away.
    std::set<std::uint32_t> left, frames;
    for (std::size_t lane = 0; lane < lanes.size(); ++lane)
        for (const LaneChange& change : lanes[lane]) {
            if (change.frame != change.from)
                left.insert(change.from);
            if (start.selected.count({change.from, static_cast<int>(lane)}) != 0)
                result.selected.insert({change.frame, static_cast<int>(lane)});
        }
    for (const DisplayValue& key : start.track) {
        if (whole.count(key.frame) != 0) {
            const auto frame = static_cast<std::uint32_t>(static_cast<int>(key.frame) + delta);
            frames.insert(frame);
            result.whole.insert(frame);
        } else if (left.count(key.frame) == 0) {
            frames.insert(key.frame);
        }
    }
    if (start.whole.count(0) != 0)
        result.whole.insert(0);
    result.track = BuildDisplayTrack(lanes, std::move(frames));
    return result;
}

// At frame 0 the value returns to the usual one, as with other keys.
inline DisplayTrack DeleteLaneKeys(const ModelRecord& model, const DisplayTrack& track,
                                   const LaneKeys& selected) {
    LaneChanges lanes = ListLaneChanges(track, selected);
    std::set<std::uint32_t> removed, frames;
    for (std::size_t lane = 0; lane < lanes.size(); ++lane) {
        auto& changes = lanes[lane];
        if (changes.front().selected)
            changes.front().value = DefaultLaneValue(model, static_cast<int>(lane));
        for (std::size_t i = 1; i < changes.size();) {
            if (changes[i].selected) {
                removed.insert(changes[i].frame);
                changes.erase(changes.begin() + static_cast<std::ptrdiff_t>(i));
            } else {
                ++i;
            }
        }
    }
    for (const DisplayValue& key : track)
        if (removed.count(key.frame) == 0)
            frames.insert(key.frame);
    return BuildDisplayTrack(lanes, std::move(frames));
}

inline DisplayTrack SetLaneKey(const DisplayTrack& track, int lane, std::uint32_t frame,
                               BoneReference value) {
    LaneChanges lanes = ListLaneChanges(track, {});
    auto& changes = lanes[static_cast<std::size_t>(lane)];
    const auto at = std::find_if(changes.begin(), changes.end(),
                                 [frame](const LaneChange& c) { return c.frame >= frame; });
    if (at != changes.end() && at->frame == frame)
        at->value = value;
    else
        changes.insert(at, {frame, frame, value, false});
    std::set<std::uint32_t> frames{frame};
    for (const DisplayValue& key : track)
        frames.insert(key.frame);
    return BuildDisplayTrack(lanes, std::move(frames));
}

// ---- the selection ----------------------------------------------------------
struct LaneSelection {
    const ModelRecord* model = nullptr;
    LaneKeys keys;
};
inline LaneSelection& SelectedLanes() {
    static LaneSelection selection;
    return selection;
}
inline const LaneKeys& SelectedLaneKeys(const ModelRecord& model) {
    static const LaneKeys none;
    return SelectedLanes().model == &model ? SelectedLanes().keys : none;
}
inline void SelectLaneKeys(const ModelRecord& model, LaneKeys keys) {
    SelectedLanes() = {&model, std::move(keys)};
}
inline void ClearLaneSelection(const ModelRecord& model) {
    if (SelectedLanes().model == &model)
        SelectedLanes() = {};
}

inline void DeleteSelectedLaneKeys(ModelRecord& model) {
    const LaneKeys keys = SelectedLaneKeys(model);
    if (keys.empty() || model.displayKeys == nullptr)
        return;
    WriteDisplayTrack(model, DeleteLaneKeys(model, ReadDisplayTrack(model), keys),
                      SelectedDisplayFrames(model));
    ClearLaneSelection(model);
}

} // namespace mikudancestudio::mdl
