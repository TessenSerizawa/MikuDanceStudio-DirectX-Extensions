// Extension: which timeline rows show a lane of the display track; see display_lanes.hpp.
#pragma once

#include <algorithm>
#include <iterator>
#include <vector>

#include "mikudancestudio/display_lanes.hpp"
#include "mikudancestudio/timeline_selection_grid.hpp"

namespace mikudancestudio {

inline constexpr int kDisplayTrackGroup = 1;

struct DisplayLaneRows {
    const mdl::ModelRecord* model = nullptr;
    std::vector<int> shown; // as laid out, also those scrolled away
    int lanes[kTimelineHitGridStride];

    DisplayLaneRows() { Clear(); }
    void Clear() {
        model = nullptr;
        shown.clear();
        std::fill(std::begin(lanes), std::end(lanes), -1);
    }
    int At(const mdl::ModelRecord& of, int row) const {
        return model == &of && row >= 0 && row < kTimelineHitGridStride ? lanes[row] : -1;
    }
};
inline DisplayLaneRows& LaneRows() {
    static DisplayLaneRows rows;
    return rows;
}

inline bool DisplayTrackExpanded(const mdl::ModelRecord& model) {
    return model.groupCount > kDisplayTrackGroup && model.displayGroups != nullptr &&
           model.displayGroups[kDisplayTrackGroup].flags != 0;
}

} // namespace mikudancestudio
