// See playback_speed.hpp.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

#include <algorithm>
#include <cmath>
#include <string>

#include "mikudancestudio/mmd_app.hpp"
#include "mikudancestudio/playback_speed.hpp"
#include "mikudancestudio/ported_funcs.hpp"

namespace mikudancestudio {
namespace {
constexpr float kSpeeds[] = {0.25f, 0.5f, 0.75f, 1.0f, 1.25f, 1.5f, 2.0f};
constexpr int kNormal = 3, kCount = 7;
int g_step = kNormal;
std::wstring g_suffix; // in the title now
} // namespace

float PlaybackSpeed() { return kSpeeds[g_step]; }

static void SetStep(MMDApp* app, int step) {
    step = std::clamp(step, 0, kCount - 1);
    if (step == g_step)
        return;
    g_step = step;
    if (app->PlaybackActive() == 0 || app->FrameStepPlayback() != 0)
        return;
    // Go on from here at the new speed.
    app->PlaybackStartSeconds() = app->PlaybackCursorSeconds();
    app->PlaybackClockAnchorLow() = app->TimeNowLow();
    app->PlaybackClockAnchorHigh() = app->TimeNowHigh();
    if (app->WaveEnabled() != 0 && app->AutomaticFrameAdvanceEnabled() == 0) {
        CloseDataFile(app->Audio());
        WaveStartPlayback(app->Audio());
        WaveSeekAndFeed(app->Audio(), static_cast<double>(app->PlaybackStartSeconds()));
    }
}

void SetPlaybackSpeed(MMDApp* app, float speed) {
    int nearest = kNormal;
    for (int i = 0; i < kCount; ++i)
        if (std::fabs(kSpeeds[i] - speed) < std::fabs(kSpeeds[nearest] - speed))
            nearest = i;
    SetStep(app, nearest);
}

void StepPlaybackSpeed(MMDApp* app, int steps) { SetStep(app, g_step + steps); }

void PlaybackSpeedTick(MMDApp* app) {
    if (g_step == kNormal && g_suffix.empty())
        return;
    static ULONGLONG looked = 0;
    const ULONGLONG now = GetTickCount64();
    if (now - looked < 200)
        return;
    looked = now;
    std::wstring wanted;
    if (g_step != kNormal) {
        wchar_t text[64];
        swprintf_s(
            text, app->EnglishUI() != 0 ? L" [speed %gx]" : L" [\u518D\u751F\u901F\u5EA6 %g\u500D]",
            static_cast<double>(PlaybackSpeed()));
        wanted = text;
    }
    wchar_t buffer[1024] = {};
    const HWND main = static_cast<HWND>(app->Hwnd());
    GetWindowTextW(main, buffer, 1024);
    std::wstring title = buffer;
    const auto ends = [&](const std::wstring& end) {
        return !end.empty() && title.size() >= end.size() &&
               title.compare(title.size() - end.size(), end.size(), end) == 0;
    };
    if (wanted.empty() ? !ends(g_suffix) : ends(wanted)) {
        g_suffix = wanted;
        return;
    }
    if (ends(g_suffix))
        title.resize(title.size() - g_suffix.size());
    title += wanted;
    g_suffix = wanted;
    SetWindowTextW(main, title.c_str());
}

} // namespace mikudancestudio
