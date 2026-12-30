// Extension: the width of the name column of the timeline, changed by dragging its
// right border, and mouse moves over the timeline handled once per frame.
#pragma once

#include <Windows.h>

#include <algorithm>

#include "mikudancestudio/mmd_app.hpp"

namespace mikudancestudio {

inline int g_timelineNameExtra = 0; // as dragged
// How much wider than MMD's 91 pixels the column is.  At least six frames stay visible.
inline int TimelineNameExtra(const MMDApp* app) {
    return std::clamp(g_timelineNameExtra, 0, std::max(0, app->state.sidebarWidth - 190));
}

// Before the main window handles a mouse message.  True: done.
bool TimelineViewMessage(MMDApp* app, HWND main, UINT message, WPARAM wParam, LPARAM lParam);
void TimelineViewTick(MMDApp* app); // delivers the last mouse move
} // namespace mikudancestudio
