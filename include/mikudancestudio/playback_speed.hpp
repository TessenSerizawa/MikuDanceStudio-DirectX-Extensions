// Extension: playback at 0.25 to 2 times the speed.  Recording is not affected, and
// the program starts at normal speed.
#pragma once

#include <Windows.h>

namespace mikudancestudio {
class MMDApp;

float PlaybackSpeed();
void SetPlaybackSpeed(MMDApp* app, float speed); // the nearest step
void StepPlaybackSpeed(MMDApp* app, int steps);  // -1 slower, +1 faster
void PlaybackSpeedTick(MMDApp* app);             // keeps the title up to date
} // namespace mikudancestudio
