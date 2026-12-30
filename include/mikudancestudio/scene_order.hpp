// Extension: the draw order of models and accessories (File > Render settings).
#pragma once

#include <Windows.h>

namespace mikudancestudio {

class MMDApp;

// Set by the scene loader: the order saved in a .pmm is kept as it is.
inline bool g_sceneOrderLoaded = false;

// The window that shows the current and the suggested order.
void ShowSceneOrderDialog(MMDApp* app, HWND owner);
// Once per main loop: puts a model / accessory that was just added in its place.
void SceneOrderTick(MMDApp* app);
// Writes the model names into the lists of the main window again.
void RefillModelLists(MMDApp* app);

} // namespace mikudancestudio
