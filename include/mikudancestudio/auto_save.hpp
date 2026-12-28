// ===========================================================================
// auto_save.hpp - automatic project backup and recovery (extension)
// ===========================================================================
// While the project has unsaved changes a copy is written every N minutes to
// %LOCALAPPDATA%\MikuDanceStudio\AutoSave (three generations).  The user's
// own file is never touched.  The copies are removed when the project is
// saved or the application ends normally; when it did not, the next start
// offers to restore them.
// ===========================================================================
#pragma once

#include <Windows.h>

namespace mikudancestudio {

class MMDApp;

// File > Auto save: + 0 off, 1..5 = 1, 3, 5, 10, 15 minutes.
constexpr unsigned kAutoSaveMenuFirst = 360;
constexpr unsigned kAutoSaveMenuLast = 365;

void InstallAutoSaveMenu(HWND hwnd, bool english);
bool HandleAutoSaveCommand(HWND hwnd, unsigned id);

// After the main window is up: looks for copies of a session that crashed.
void OfferAutoSaveRecovery(MMDApp* app);
// Once per main-loop pass; saves when it is due and nothing is going on.
void AutoSaveTick(MMDApp* app);
// Normal end of the application: the copies are no longer needed.
void EndAutoSave();

} // namespace mikudancestudio
