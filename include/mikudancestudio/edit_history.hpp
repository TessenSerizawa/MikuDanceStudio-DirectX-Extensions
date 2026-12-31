// Extension: undo and redo of camera, light, self shadow, gravity and accessory keys
// (one common history), and of the morph keys of the selected model (in the
// model's own history).
#pragma once

namespace mikudancestudio {
class MMDApp;

// Looks for edits since the last call; from the main loop.
void EditHistoryTick(MMDApp* app);
// The same at once, before an undo or redo of a model ...
void NoteModelEdit(MMDApp* app);
// ... and afterwards.
void SettleModelHistory(MMDApp* app);

// Undo button, Ctrl+Z / Ctrl+X in camera mode.  False: nothing to do.
bool SceneUndo(MMDApp* app);
bool SceneRedo(MMDApp* app);

void ForgetSceneHistory(); // another project
// `starting`: also the number of steps of the models, which cannot change later.
void ReadEditHistorySettings(bool starting = true);
} // namespace mikudancestudio
