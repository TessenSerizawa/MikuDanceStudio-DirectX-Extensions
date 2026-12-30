// Extension: changes all selected bone or camera keys by what is changed on screen.
#pragma once

namespace mikudancestudio {
class MMDApp;

namespace key_correction {
// Remembers the pose (or camera) to compare with.  The number of selected keys.
int Begin(MMDApp* app);
bool Active(MMDApp* app); // begun, and still the same model or camera
// Applies the difference to the selected keys.  The number of changed keys.
int Apply(MMDApp* app);
void Cancel(MMDApp* app); // back to the keys
} // namespace key_correction
} // namespace mikudancestudio
