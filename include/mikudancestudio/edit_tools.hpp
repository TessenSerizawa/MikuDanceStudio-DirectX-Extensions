// The windows of "correct the selected keys on screen" and "paste a bone onto a
// surface" (extras menu).
#pragma once

#include <Windows.h>

namespace mikudancestudio {
class MMDApp;

void ShowKeyCorrection(MMDApp* app);
void ShowSurfacePaste(MMDApp* app);
// A click in the 3D view while the paste window waits for one.  True: used.
bool EditToolsClick(MMDApp* app, const MSG& message);
void CloseEditTools(); // another project
} // namespace mikudancestudio
