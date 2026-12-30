#pragma once

#include <cstddef>

namespace mikudancestudio {

inline constexpr std::size_t kTimelineHitGridStride = 200;
inline constexpr int kTimelineFrameColumnWidth = 13;
inline constexpr int kTimelineTrackRowHeight = 14;
// Size of the hit maps in the application state, in frames and in tracks.  The
// original's 2560 x 1920 window never shows more; larger ones can.
inline constexpr int kTimelineHitColumns = 200;
inline constexpr int kTimelineHitRows = 200;
inline constexpr int kTimelineFirstFrameX = 100;

// A frame row owns an independent column cursor. Advancing the cursor in
// one row must not shift the selected columns in the following frame.
template <class Visit>
void VisitTimelineSelectionCells(int firstRow, int lastRow, int firstColumn, int lastColumn,
                                 Visit&& visit) {
    lastRow = lastRow < kTimelineHitColumns ? lastRow : kTimelineHitColumns;
    lastColumn = lastColumn < kTimelineHitRows ? lastColumn : kTimelineHitRows;
    for (int row = firstRow; row < lastRow; ++row)
        for (int column = firstColumn; column < lastColumn; ++column)
            visit(static_cast<std::size_t>(row) * kTimelineHitGridStride +
                      static_cast<std::size_t>(column),
                  column);
}

} // namespace mikudancestudio
