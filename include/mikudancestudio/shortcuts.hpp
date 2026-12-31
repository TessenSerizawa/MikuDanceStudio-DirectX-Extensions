// The keys of the extras menu: Data\Renderer.ini [Shortcuts], changed in a window.
#pragma once

#include <Windows.h>

#include <string>

namespace mikudancestudio {
class MMDApp;

enum class Shortcut {
    Slower,
    Faster,
    NormalSpeed,
    PreviousScene,
    NextScene,
    NewScene,
    CopyScene,
    Rename,
    Duplicate,
    CorrectKeys,
    SurfacePaste,
    ExportScenes,
    Count
};

// Which one a WM_KEYDOWN / WM_SYSKEYDOWN is with the keys held now; Count: none.
Shortcut ShortcutFor(const MSG& message);
// "Ctrl+Shift+/", empty without a key.
std::wstring ShortcutText(Shortcut shortcut);
// Ctrl+Shift+1 to 9 show a scene.
bool SceneNumberKeys();
void AskShortcuts(MMDApp* app);
} // namespace mikudancestudio
