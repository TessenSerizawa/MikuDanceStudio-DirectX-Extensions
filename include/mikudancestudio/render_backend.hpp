// ===========================================================================
// MikuDanceStudio - render backend selection (DX9 / DX11 / DX12)
// ===========================================================================
// Not part of the original MikuMikuDance binary.  This module chooses the
// graphics runtime at startup without touching the layout-pinned
// D3DRenderer record (include/mikudancestudio/d3d_wrapper.hpp).
//
// Selection priority (first hit wins):
//   1. leading command-line option   --renderer=dx12 | /renderer:dx11 | --dx9
//   2. environment variable          MIKUDANCESTUDIO_RENDERER=dx12
//   3. Data\Renderer.ini next to EXE [Renderer] Backend=dx12
//   4. default                       dx9
//
// Backends (see docs/DX11_DX12_PORTING.md):
//   * dx9   -> native Direct3D 9 (unchanged behaviour)
//   * dx11  -> native Direct3D 11: the D3D9 API is emulated on the RHI
//              (src/d3d9rhi), so the renderer, D3DX and MMEffect run unchanged
//   * dx12  -> native Direct3D 12 through the same emulation; if that fails,
//              the D3D9On12 mapping layer (Windows 10 1803+)
//   * 9on12 -> D3D9On12 explicitly
// Any failure falls back to native Direct3D 9.
// ===========================================================================
#pragma once

#include <Windows.h>
#include <unknwn.h>

#include <cstdint>
#include <vector>

struct IDirect3D9;
struct IDirect3DDevice9;

namespace mikudancestudio {

enum class RenderBackend : int {
    D3D9 = 0,     // native Direct3D 9
    D3D9On12 = 1, // Direct3D 9 API on the Direct3D 12 runtime
    D3D11 = 2,    // native Direct3D 11 (src/rhi)
    D3D12 = 3,    // native Direct3D 12 (src/rhi)
};

// Short user-facing name: "DX9", "DX12 (D3D9On12)", "DX11", "DX12".
const char* RenderBackendName(RenderBackend backend);

// Accepts dx9/d3d9/9, dx11/d3d11/11, dx12/d3d12/12, 9on12/d3d9on12 (any case).
bool ParseRenderBackend(const char* text, RenderBackend* out);

// Removes leading renderer options from `commandLine` in place so the rest
// is still treated as the startup file path by WinMain.  Returns true and
// writes `out` when at least one option was found (the last one wins).
bool ConsumeRenderBackendOptions(char* commandLine, RenderBackend* out);

// Resolves the requested backend (command line > env > ini > default).
// Call once from WinMain before the main window is created.
void SelectRenderBackend(char* commandLine);

RenderBackend RequestedRenderBackend();
RenderBackend ActiveRenderBackend();

// Replacement for Direct3DCreate9(D3D_SDK_VERSION) inside InitD3D.  Updates
// ActiveRenderBackend(); returns nullptr only when even Direct3D 9 fails.
IDirect3D9* CreateDirect3D9ForSelectedBackend();

// For tests: resolves the backend from MIKUDANCESTUDIO_RENDERER / Renderer.ini
// (no command line) and creates IDirect3D9.  Without either it is plain DX9,
// so existing GPU tests behave as before; set MIKUDANCESTUDIO_RENDERER=dx11 or
// dx12 to run the same checks on the emulated device.
IDirect3D9* CreateDirect3D9ForTest();

// The ID3D12Device used by D3D9On12 (AddRef'd by the caller if kept), or
// nullptr when the active backend is not D3D12-based.
IUnknown* RenderBackendD3D12Device();

// Human-readable reason for the last fallback ("" when none).
const char* RenderBackendFallbackReason();

// Appends " [DX12 (D3D9On12)]" style suffix to the main window title when
// the active backend is not plain DX9 (title stays original under DX9).
void ApplyRenderBackendTitle(HWND hwnd);

// File menu "renderer" submenu (DirectX 9 / 11 / 12).  Every id below sits in
// the 303..399 gap that the ported command dispatcher leaves unused: ids from
// 400 up belong to the main window's buttons / combo boxes (model load, ...)
// and must never be claimed here.
constexpr unsigned kRendererMenuDx9 = 390;
constexpr unsigned kRendererMenuDx11 = 391;
constexpr unsigned kRendererMenuDx12 = 392;
// File > GPU: automatic (Windows default), high performance, power saving,
// then one item per hardware adapter (kGpuMenuAdapterFirst + index).
constexpr unsigned kGpuMenuAuto = 393;
constexpr unsigned kGpuMenuHighPerformance = 394;
constexpr unsigned kGpuMenuPowerSaving = 395;
constexpr unsigned kGpuMenuAdapterFirst = 304;
constexpr unsigned kGpuMenuAdapterLast = 319;

// Adapter ordinal for IDirect3D9 calls (CreateDevice, Check*): the chosen GPU
// on native DX9 when D3D9 lists it, otherwise D3DADAPTER_DEFAULT (0).
unsigned RenderBackendD3D9Adapter();
// Name of the GPU the device was created on ("" when unknown).
const wchar_t* RenderBackendGpuName();

// File > Render settings (Data\Renderer.ini).
constexpr unsigned kSettingsMsaaAuto = 320; // + 0 auto, 1 off, 2 2x, 3 4x, 4 8x
constexpr unsigned kSettingsMsaa8x = 324;
constexpr unsigned kSettingsVSync = 325;
constexpr unsigned kSettingsFpsNone = 326; // + 0 none, 1 30, 2 60, 3 120, 4 144
constexpr unsigned kSettingsFps144 = 330;
constexpr unsigned kSettingsShaderCache = 331;
constexpr unsigned kSettingsClearShaderCache = 332;
constexpr unsigned kSettingsLog = 333;
constexpr unsigned kSettingsDebugLayer = 334;
constexpr unsigned kSettingsInfo = 335;
constexpr unsigned kSettingsRenderDocLoad = 336;    // load renderdoc.dll at start-up (restart)
constexpr unsigned kSettingsRenderDocCapture = 337; // capture the next frame
constexpr unsigned kSettingsRenderDocOpen = 338;    // open the newest capture in RenderDoc
constexpr unsigned kSettingsGpuTiming = 339;        // GPU time per effect pass window
constexpr unsigned kSettingsOutput8 = 340;  // + 0 8-bit, 1 10-bit, 2 HDR (scRGB)
constexpr unsigned kSettingsOutputHdr = 342;
constexpr unsigned kSettingsNits100 = 343;  // HDR SDR-white: + 0 100, 1 200, 2 300 nits
constexpr unsigned kSettingsNits300 = 345;
constexpr unsigned kSettingsTonemapNone = 346; // + 0 none, 1 soft (compress highlights), 2 ACES
constexpr unsigned kSettingsTonemapAces = 348;
constexpr unsigned kSettingsSaveExr = 349;     // save the back buffer as OpenEXR
constexpr unsigned kSettingsDpiFirst = 350;    // + 0 Windows scaling, 1 sharp text, 2 no scaling
constexpr unsigned kSettingsDpiLast = 352;
constexpr unsigned kSettingsMmdTitle = 353;    // window title "MikuMikuDance" for tools that look for it
constexpr unsigned kSettingsTessellation = 354; // pre-tessellation of the selected model
constexpr unsigned kSettingsDrawOrder = 355;    // transparent draw order of the selected model
constexpr unsigned kSettingsSceneOrder = 356;   // draw order of the models and accessories
constexpr unsigned kSettingsParticleGuard = 357; // keep particle bodies out of other effects' targets
constexpr unsigned kSettingsSmoothOutline = 358; // MMD's outline without gaps at split vertices
constexpr unsigned kSettingsGpuSkinning = 359;   // skin models with a compute shader (DX11 / DX12)
constexpr unsigned kSettingsLast = 359;
static_assert(kSettingsLast < 360, "360 and up belong to the auto save menu");
static_assert(kSettingsLast < kRendererMenuDx9, "render settings ids must stay below 390");

// Highest MSAA sample count to use at device creation (0 = off).
unsigned RenderBackendMsaaLimit();
// GPU timing on native DX9 / D3D9On12 (the "GPU time per pass" window):
// MMEffect names each effect pass while the window is open; nullptr returns to
// MMD's own drawing.  The emulated DX11 / DX12 devices time inside d3d9rhi.
bool RenderBackendNativeTimingActive();
void RenderBackendNativeTimingSection(const char* label);
// Added models / accessories go to their place in the draw order (SceneOrderAuto).
bool RenderBackendSceneOrderAuto();
bool SetRenderBackendSceneOrderAuto(HWND hwnd, bool enabled);
// Particle bodies are hidden in other effects' offscreen targets (ParticleGuard).
bool RenderBackendParticleGuard();
// For SetSkinningOptions (SmoothOutline, GpuSkinning).
bool RenderBackendSmoothOutline();
bool RenderBackendGpuSkinning();
// A model was skinned on the GPU.  A run that crashes within the first seconds of it
// turns the setting off for the next one; Failed() says so once.
void RenderBackendGpuSkinningRan();
bool RenderBackendGpuSkinningFailed();
// Present with vertical sync (D3DPRESENT_INTERVAL_ONE).
bool RenderBackendVSync();
// Frame-rate limiter; call right before IDirect3DDevice9::Present.
void RenderBackendBeforePresent();
// Before IDirect3DDevice9::Reset: releases the GPU timing queries.
void RenderBackendBeforeReset();
// The device the app created (not owned), for the render information dialog.
void RenderBackendSetDevice(IDirect3DDevice9* device);

// Adds the submenu to the main window's File menu, checking the backend
// stored in Data\Renderer.ini.  Call once after the main window exists.
void InstallRenderBackendMenu(HWND hwnd);

// Handles a WM_COMMAND id from that submenu: stores the choice in
// Data\Renderer.ini and offers to restart.  Returns false for other ids.
bool HandleRenderBackendCommand(HWND hwnd, unsigned id);

// "MikuDanceStudio", or "MikuMikuDance" when the title setting asks for it.
const wchar_t* AppTitleName();

// Writes linear RGBA as a half-float OpenEXR file (any thread).
bool WriteExrFile(const wchar_t* path, const std::vector<float>& rgba, std::uint32_t width,
                  std::uint32_t height);

// Releases objects owned by this module.  Also relaunches the EXE when the
// user accepted a renderer restart.  Call after the D3D9 device and
// IDirect3D9 have been released (ShutdownCleanup).
void ShutdownRenderBackend();

} // namespace mikudancestudio
