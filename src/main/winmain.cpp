// ===========================================================================
// VA 0x004C4460 - WinMain  (original: _WinMain@16)
// ===========================================================================
// Full 1:1 port.  Flow (verified against decompilation + disassembly):
//   1. operator new(0xA4530) -> ctor (0x42AE60) -> Block (0x54593C)
//      -> memset 0 -> InitDefaults (0x40A730)
//   2. command line -> ConvertAnsiToWide (0x407A70) into wchar_t[256]
//      @ this+0xA0900;  empty command line -> swprintf_s(buf, 0x100, L"%s%s")
//      with ZERO varargs (faithful to the original call site).
//   3. InitMainWindowAndD3D (0x47A5B0);  failure -> return 0.
//   4. FPS-capped PeekMessage loop; idle branch computes the frame delta
//      from timeGetTime() and calls the frame driver (0x46B090).
//   5. WM_QUIT -> ShutdownCleanup (0x462C40) -> free(Block), Block = 0.
// ===========================================================================
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <shellapi.h> // CommandLineToArgvW
#include <timeapi.h> // timeGetTime (excluded by WIN32_LEAN_AND_MEAN)
#include <new>

#include <cstdint>
#include <cstring>
#include <cwchar>
#include <cstdio>
#include <string>

#include "mikudancestudio/globals.hpp"
#include "mikudancestudio/mmd_app.hpp"
#include "mikudancestudio/ported_funcs.hpp"
#include "mikudancestudio/render_backend.hpp"
#include "mikudancestudio/auto_save.hpp"
#include "mikudancestudio/edit_history.hpp"
#include "mikudancestudio/extras_menu.hpp"
#include "mikudancestudio/long_path.hpp"
#include "mikudancestudio/plugin_host.hpp"
#include "mikudancestudio/scene_order.hpp"
#include "mme_host_api.h"

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, LPSTR lpCmdLine, int nShowCmd) {
    using namespace mikudancestudio;

    (void)hPrevInstance;

    struct EffectRuntime {
        explicit EffectRuntime(HINSTANCE instance) { MmeHostInitializeRuntime(instance); }
        ~EffectRuntime() { MmeHostShutdownRuntime(); }
    } effectRuntime(hInstance);

    // operator new(0xA4530), then ctor 0x42AE60 and the global Block
    // assignment.  The x64 original calls THROWING operator new
    // (__imp_??2@YAPEAX_K@Z at 0x7FF7CB4FB31F, size 0xA55E0) and never
    // null-checks - an OOM propagates bad_alloc.
    MMDApp* app = new MMDApp();
    g_Block = app;
    app->state = MMDAppState{}; // original: memset(p, 0, 0xA4530)
    app->InitDefaults();        // 0x40A730
    ReadEditHistorySettings();

    // MikuDanceStudio extension: leading --renderer=dx9|dx11|dx12 options
    // are consumed here so the remainder is still the startup file path.
    // --no-plugins may stand on either side of it.
    ConsumePluginOptions(lpCmdLine);
    SelectRenderBackend(lpCmdLine);
    ConsumePluginOptions(lpCmdLine);

    std::wstring longPath; // startup file with a path beyond the 255-character fields
    if (std::strlen(lpCmdLine) > 255) {
        int count = 0;
        if (wchar_t** arguments = CommandLineToArgvW(GetCommandLineW(), &count)) {
            if (count > 1)
                longPath = ShortenPath(arguments[count - 1]);
            LocalFree(arguments);
        }
    }

    if (!longPath.empty() && longPath.size() <= 255) {
        wcscpy_s(app->EnvFileName(), 0x100, longPath.c_str());
    } else if (*lpCmdLine != '\0') {
        wchar_t converted[256];            // `Source` local in the original (ebp-0x204)
        ConvertAnsiToWide(app->Renderer(), // [Block+0xA06C4]
                          lpCmdLine, converted, 0x100); // 0x407A70
        wcscpy_s(app->EnvFileName(), 0x100, converted);
    } else {
        // Original pushes only Format/BufferCount/Buffer - no varargs
        // (verified in disassembly at 0x4C44CA..0x4C44DA).  VC9 read two
        // garbage stack "pointers" and produced a junk path that the load
        // step then failed to open.  Deterministic equivalent: two empty
        // strings, so the buffer ends up empty and the load fails the same
        // way without relying on undefined behaviour of the modern CRT.
        swprintf_s(app->EnvFileName(), 0x100, g_SourceFormat, L"", L"");
    }

    if (!InitMainWindowAndD3D(g_Block, hInstance, nShowCmd)) // 0x47A5B0
        return 0;

    if (RenderBackendGpuSkinningFailed())
        MessageBoxW(
            static_cast<HWND>(app->Hwnd()),
            app->EnglishUI() != 0
                ? L"The program ended right after it began to skin models on the GPU, so that "
                  L"setting "
                  L"was turned off.\nIt can be turned on again under File > Render settings."
                : L"\u524D\u56DE\u306F\u3001GPU "
                  L"\u3067\u306E\u30E2\u30C7\u30EB\u5909\u5F62\u3092\u59CB\u3081\u3066\u3059\u3050"
                  L"\u306B\u7570\u5E38\u7D42\u4E86\u3057\u305F\u305F\u3081\u3001\u3053\u306E\u8A2D"
                  L"\u5B9A\u3092\u30AA\u30D5\u306B\u3057\u307E\u3057\u305F\u3002"
                  L"\n\u30D5\u30A1\u30A4\u30EB \u2192 "
                  L"\u63CF\u753B\u8A2D\u5B9A\u304B\u3089\u3001\u3082\u3046\u4E00\u5EA6\u30AA\u30F3"
                  L"\u306B\u3067\u304D\u307E\u3059\u3002",
            L"MikuDanceStudio", MB_OK | MB_ICONINFORMATION);
    OfferAutoSaveRecovery(app); // copies of a session that did not end normally
    StartScenePlugins(app);     // plugins\*.dll

    MSG msg;
    std::uint64_t previousTick = timeGetTime();
    app->MilliToSec() = 0.001f;

    PeekMessageA(&msg, nullptr, 0, 0, 0); // PM_NOREMOVE prime, original arg set
#ifdef MIKUDANCESTUDIO_DIAG
    // DIAG(fps): once per second append loop/pump/sleep statistics to the
    // file named by MIKUDANCESTUDIO_PUMP_STATS.  Purely observational -
    // the loop below is untouched when the variable is unset.
    char pumpStatsPath[MAX_PATH]{};
    std::FILE* pumpStats = nullptr;
    if (GetEnvironmentVariableA("MIKUDANCESTUDIO_PUMP_STATS", pumpStatsPath, MAX_PATH) > 0) {
        pumpStats = std::fopen(pumpStatsPath, "a");
    }
    DWORD statsT0 = timeGetTime();
    std::uint64_t statsLoops = 0, statsMsgs = 0, statsPumps = 0;
    double statsSleepMs = 0.0, statsPumpMs = 0.0;
#endif
    while (msg.message != WM_QUIT) { // 18
        if (PeekMessageA(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (!HandleExtrasKey(g_Block, msg)) {
                TranslateMessage(&msg);
                DispatchMessageA(&msg);
            }
#ifdef MIKUDANCESTUDIO_DIAG
            if (pumpStats != nullptr)
                ++statsMsgs;
#endif
        } else {
            std::uint64_t currentTick = timeGetTime();
            const auto elapsedMs = static_cast<std::int64_t>(currentTick - previousTick);
            const float delta = static_cast<float>(elapsedMs) * 0.001f;
            app->DeltaTime() = delta; // [Block+0xA077C]

            // v14 = 1/fpsLimit - delta (divss + subss, both float);
            // Sleep when cap enabled and positive.
            float sleepSec = 1.0f / app->FpsLimit() - delta;
            if (app->RecordingWindow() == nullptr && sleepSec > 0.0f) {
#ifdef MIKUDANCESTUDIO_DIAG
                DWORD pre = timeGetTime();
#endif
                Sleep(static_cast<DWORD>(sleepSec * 1000.0f));
                currentTick += static_cast<std::int64_t>(sleepSec / 0.001f);
                app->DeltaTime() = sleepSec + app->DeltaTime();
#ifdef MIKUDANCESTUDIO_DIAG
                if (pumpStats != nullptr)
                    statsSleepMs += timeGetTime() - pre;
#endif
            }
            app->TimeNowLow() = static_cast<std::uint32_t>(currentTick);
            app->TimeNowHigh() = static_cast<std::uint32_t>(currentTick >> 32);
            previousTick = currentTick;

#ifdef MIKUDANCESTUDIO_DIAG
            DWORD pumpT0 = pumpStats != nullptr ? timeGetTime() : 0;
#endif
            FrameDriver(g_Block); // 0x46B090
            SceneOrderTick(g_Block);
            AutoSaveTick(g_Block);
            EditHistoryTick(g_Block);
            ExtrasTick(g_Block);
            PluginsTick(g_Block);
#ifdef MIKUDANCESTUDIO_DIAG
            if (pumpStats != nullptr) {
                statsPumpMs += timeGetTime() - pumpT0;
                ++statsPumps;
                ++statsLoops;
                DWORD elapsed = timeGetTime() - statsT0;
                if (elapsed >= 1000) {
                    std::fprintf(pumpStats,
                                 "loops=%llu msgs=%llu pump=%llu pumpMs=%.0f "
                                 "sleepMs=%.0f fpsLimit=%.2f\n",
                                 (unsigned long long)statsLoops, (unsigned long long)statsMsgs,
                                 (unsigned long long)statsPumps, statsPumpMs, statsSleepMs,
                                 app->FpsLimit());
                    std::fflush(pumpStats);
                    statsT0 += elapsed;
                    statsLoops = statsMsgs = statsPumps = 0;
                    statsSleepMs = statsPumpMs = 0.0;
                }
            }
#endif
        }
    }
#ifdef MIKUDANCESTUDIO_DIAG
    if (pumpStats != nullptr)
        std::fclose(pumpStats);
#endif

    if (g_Block != nullptr) {
        MMDApp* victim = g_Block;
        StopPlugins(); // while the scene and the device still exist
        ShutdownCleanup(g_Block); // 0x462C40
        EndAutoSave();
        delete victim;
        g_Block = nullptr;
    }
    ShutdownRenderBackend();
    return static_cast<int>(msg.wParam);
}
