#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <timeapi.h> // timeGetTime (excluded by WIN32_LEAN_AND_MEAN)

#include <cstdint>
#include <cwchar>
#include <cstdio>
#include <memory>

#include <shellapi.h> // CommandLineToArgvW

#include <cstring>
#include <string>

#include "mikudancestudio/auto_save.hpp"
#include "mikudancestudio/edit_history.hpp"
#include "mikudancestudio/extras_menu.hpp"
#include "mikudancestudio/long_path.hpp"
#include "mikudancestudio/plugin_host.hpp"
#include "mikudancestudio/render_backend.hpp"
#include "mikudancestudio/scene_order.hpp"
#include "frame_loop.hpp"
#include "mikudancestudio/ported_funcs.hpp"
#ifdef MIKUDANCESTUDIO_MME_EMBEDDED
#include "mme_host_api.h"
#endif

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, LPSTR lpCmdLine, int nShowCmd) {
    using namespace mikudancestudio;

    (void)hPrevInstance;

#ifdef MIKUDANCESTUDIO_MME_EMBEDDED
    struct EffectRuntime {
        explicit EffectRuntime(HINSTANCE instance) { MmeHostInitializeRuntime(instance); }
        ~EffectRuntime() { MmeHostShutdownRuntime(); }
    } effectRuntime(hInstance);
#endif

    const auto destroyApp = [](MMDApp* app) {
        StopPlugins(); // while the scene and the device still exist
        ShutdownCleanup(app);
        EndAutoSave();
        g_Block = nullptr;
        delete app;
        ShutdownRenderBackend();
    };
    std::unique_ptr<MMDApp, decltype(destroyApp)> app(new MMDApp(), destroyApp);
    g_Block = app.get();
    app->state = MMDAppState{};
    app->InitDefaults();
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

    auto& startupPath = app->state.envFileName;
    if (!longPath.empty() && longPath.size() <= 255)
        wcscpy_s(startupPath, longPath.c_str());
    else
        ConvertAnsiToWide(app->Renderer(), lpCmdLine, startupPath, _countof(startupPath));

    const auto startup = InitMainWindowAndD3D(app.get(), hInstance, nShowCmd);
    if (startup != WindowStartup::Ready)
        return startup == WindowStartup::ControlsFailed ? 1 : 0;

    if (RenderBackendGpuSkinningFailed())
        MessageBoxW(
            app->MainWindow(),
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
    OfferAutoSaveRecovery(app.get()); // copies of a session that did not end normally
    StartScenePlugins(app.get()); // plugins\*.dll

    MSG msg{};
    FrameClock frameClock(timeGetTime());
    app->MilliToSec() = 0.001f;

    PeekMessageA(&msg, nullptr, 0, 0, PM_NOREMOVE);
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
    while (msg.message != WM_QUIT) {
        if (DispatchPendingMessage(
                msg, [&](MSG& message) { return HandleExtrasKey(app.get(), message); })) {
#ifdef MIKUDANCESTUDIO_DIAG
            if (pumpStats != nullptr)
                ++statsMsgs;
#endif
            continue;
        }
        frameClock.advance(*app, timeGetTime(), [&](DWORD milliseconds) {
#ifdef MIKUDANCESTUDIO_DIAG
            const DWORD pre = timeGetTime();
#endif
            Sleep(milliseconds);
#ifdef MIKUDANCESTUDIO_DIAG
            if (pumpStats != nullptr)
                statsSleepMs += timeGetTime() - pre;
#endif
        });
#ifdef MIKUDANCESTUDIO_DIAG
        const DWORD pumpT0 = pumpStats != nullptr ? timeGetTime() : 0;
#endif
        FrameDriver(app.get());
        SceneOrderTick(app.get());
        AutoSaveTick(app.get());
        EditHistoryTick(app.get());
        ExtrasTick(app.get());
        PluginsTick(app.get());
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
#ifdef MIKUDANCESTUDIO_DIAG
    if (pumpStats != nullptr)
        std::fclose(pumpStats);
#endif

    return static_cast<int>(msg.wParam);
}
