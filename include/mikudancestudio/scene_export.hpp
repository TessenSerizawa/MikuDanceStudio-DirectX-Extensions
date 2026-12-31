// Extension: writes every scene of a project (scenes.hpp) one after another with the
// settings of one output dialog.
#pragma once

namespace mikudancestudio {
class MMDApp;

namespace scene_export {
void Ask(MMDApp* app); // the menu item
// The output dialog was confirmed.  True: it was opened by Ask and the first scene is
// being recorded.
bool TakeOver(MMDApp* app);
void NoteCompleted();   // a recording reached its last frame
void Tick(MMDApp* app); // starts the next scene
bool Running();
} // namespace scene_export
} // namespace mikudancestudio
