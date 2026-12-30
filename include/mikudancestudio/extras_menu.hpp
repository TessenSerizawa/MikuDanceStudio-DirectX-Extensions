// The "extras" menu of this fork: playback speed, model tools, scenes and so on.
#pragma once

#include <Windows.h>

namespace mikudancestudio {
class MMDApp;

constexpr unsigned kExtrasMenuFirst = 0x6000;
constexpr unsigned kExtrasMenuLast = 0x6FFF;

void InstallExtrasMenu(HWND main, bool english);
bool HandleExtrasCommand(MMDApp* app, unsigned id);
bool HandleExtrasKey(MMDApp* app, const MSG& message); // before the message is dispatched
void UpdateExtrasMenu(MMDApp* app);                    // checks and greys, when a menu opens
void ExtrasTick(MMDApp* app);                          // from the main loop
} // namespace mikudancestudio
