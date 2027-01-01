// ===========================================================================
// mme_host_api.h - host integration API for embedded MMEffect.dll
// ===========================================================================
// Original MME intercepts MMD device calls through a d3d9.dll proxy + IAT/vtable hooks; this project
// has its own complete rendering pipeline, and the host (MikuDanceStudio.exe) directly
// calls this API at the corresponding stages. Each semantic matches an original MMHack interception point:
//
//   Host call site                    Original counterpart (MMHack interception)
//   ------------------------------    -------------------------------------
//   MmeHostSetMainWindow              Main-window discovery along CreateDevice's owner chain
//   MmeHostSetStandardEffect          Hooked_D3DXCreateEffectFromResourceA
//   MmeHostSetDrawnWindow             Presentation window recorded by Present
//   MmeHostClear                      Device Clear slot 43
//   MmeHostBeginScene                 Device BeginScene slot 41 (including lazy Initialize,
//                                     object addition/removal differences, OnBeginScene)
//   MmeHostDrawPrimitive              Device DrawPrimitive slot 81
//   MmeHostDrawIndexedPrimitive       Device DrawIndexedPrimitive slot 82
//   MmeHostPreRenderTargetCopy        UpdateSurface/GetRenderTargetData/
//                                     Early triggering at StretchRect slots 30/32/34
//   MmeHostEndScene                   Device EndScene slot 42 (including OnEndScene)
//   MmeHostOnLost/OnResetDevice       Before/after device Reset slot 16
//   MmeHostDestroyDevice              Device Release-to-zero destruction path
//   MmeHostNotifyPmmLoaded/Saved      Hooked_CreateFileW .pmm tracking
//   MmeHostRecordTextureFile          Hooked_D3DXCreateTextureFromFileEx* records
//
// Drawing contract matches the original: after handing Draw* to this API, the host must not issue it again;
// the effect engine either reissues it through the assigned technique or forwards it unchanged.
// =========================================================================//
#ifndef MIKUDANCESTUDIO_MME_HOST_API_H_
#define MIKUDANCESTUDIO_MME_HOST_API_H_

#include <windows.h>
#include <d3d9.h>

#ifdef __cplusplus
extern "C" {
#endif

// Process lifetime, separate from per-device Initialize/Cleanup.
void __cdecl MmeHostInitializeRuntime(HINSTANCE instance);
void __cdecl MmeHostShutdownRuntime();

// Record MMD's main window (target for MME menu injection and subclassing). Call after device creation, before the first frame.
void __cdecl MmeHostSetMainWindow(HWND window);

// Supply wide paths directly so material and toon lookup retains Unicode names.
typedef const wchar_t* (__cdecl* MmeHostPathProviderFn)(int index);
void __cdecl MmeHostSetPathProviders(MmeHostPathProviderFn model_path,
                                     MmeHostPathProviderFn acs_path);

// Record the host's embedded standard effect (ID3DXEffect* compiled from resource 117/118, passed as an opaque
// pointer) and register 12 MME standard technique handles. Equivalent to original interception of
// the successful D3DXCreateEffectFromResourceA path.
void __cdecl MmeHostSetStandardEffect(void* effect);

// Calls sink once per material of a PMD / PMX file, in subset order, with the
// name MME shows (empty for a PMD without "<model>.txt").
typedef void (__cdecl* MmeHostNameSink)(void* context, const wchar_t* name);
void __cdecl MmeHostReadMaterialNames(const wchar_t* model_path, int english,
                                      MmeHostNameSink sink, void* context);

// Record the current presentation window (source for GetDrawnWindow; main window during normal rendering, recording window
// during AVI output; MME subclasses it to obtain mouse coordinates).
void __cdecl MmeHostSetDrawnWindow(HWND window);

// Frame clear. Compare with the tracked render target to identify the main target; main-target clears record the clear color and pass through
// OnClear (when effects are enabled, suppress the clear and let post-processing Clear). Returns the device Clear result.
HRESULT __cdecl MmeHostClear(IDirect3DDevice9* device, unsigned long rect_count,
                               const D3DRECT* rects, unsigned long flags,
                               D3DCOLOR color, float z, unsigned long stencil);

// Frame BeginScene state machine: sample edit mode, lazy Initialize, object addition/removal differences
// (OnCreateModel/OnDeleteModel), cache the world matrix, track render targets, OnBeginScene
// (render-pass planning occurs here). notEditMode != 0 means non-edit mode (AVI output/modal).
// Initialization failures report an error each time, retain pending initialization and return S_OK without
// calling real BeginScene, as in the original; after successful initialization, call real BeginScene and return its result.
HRESULT __cdecl MmeHostBeginScene(IDirect3DDevice9* device, int not_edit_mode);

// Draw forwarding: the effect engine takes over (reissues through assigned effects) or forwards unchanged. Returns draw HRESULT.
HRESULT __cdecl MmeHostDrawPrimitive(IDirect3DDevice9* device,
                                       D3DPRIMITIVETYPE type,
                                       unsigned int start_vertex,
                                       unsigned int primitive_count);
HRESULT __cdecl MmeHostDrawIndexedPrimitive(IDirect3DDevice9* device,
                                              D3DPRIMITIVETYPE type,
                                              int base_vertex_index,
                                              unsigned int min_vertex_index,
                                              unsigned int vertex_count,
                                              unsigned int start_index,
                                              unsigned int primitive_count);

// Call before main render-target readback ahead of EndScene (back-buffer capture/AVI sampling): if this frame's
// OnEndScene has not fired, trigger it first to ensure readback sees the post-processed result.
void __cdecl MmeHostPreRenderTargetCopy(IDirect3DDevice9* device,
                                        IDirect3DSurface9* source);

// Frame EndScene: trigger OnEndScene once (runs the post-processing chain), then call real EndScene.
HRESULT __cdecl MmeHostEndScene(IDirect3DDevice9* device);

// Device lost/reset pair (once before and after host Reset, matching original Reset slot 16 interception).
void __cdecl MmeHostOnLostDevice(IDirect3DDevice9* device);
void __cdecl MmeHostOnResetDevice(IDirect3DDevice9* device);

// Device destruction: Cleanup + release all tracked state (original device Release-to-zero path).
void __cdecl MmeHostDestroyDevice(IDirect3DDevice9* device);

// .pmm project load/save notifications (original Hooked_CreateFileW tracking). loaded is one-shot;
// saved notifications are queued and consumed in order.
void __cdecl MmeHostNotifyPmmLoaded(const wchar_t* path);
void __cdecl MmeHostNotifyPmmSaved(const wchar_t* path);

// A failed file load still registers the name. The optional shared table
// contains the host's toon slots 0..10.
void __cdecl MmeHostRecordTextureFile(const wchar_t* path, IDirect3DBaseTexture9* texture,
                                     IDirect3DTexture9* const* toonSlots);

// True when the effect engine is initialized and enabled (used by the host for accessory manual DrawSubset and other
// decisions to bypass ID3DXMesh's internal drawing). Can be 1 only after registering the standard effect.
int __cdecl MmeHostEffectsActive(void);

// MikuDanceStudio extension: assigns an effect file, or a .emd mapping, to the
// object with this id at the next BeginScene (a model that was just loaded is
// registered there first).
void __cdecl MmeHostAssignEffectFile(unsigned long long object_id, const wchar_t* path);

// MikuDanceStudio extension: edge settings of a model's material for effects.
// colour[4], and info[4] = {edge drawn (0/1), edge size, model edge scale, 1}.
// Returns 0 when the object is no model or has no such material.
int __cdecl MmeHostMaterialEdge(unsigned long long object_id, int material, float* colour, float* info);

// MikuDanceStudio extension: hide particle bodies in other effects' offscreen
// targets unless they are assigned there on purpose (on by default).
void __cdecl MmeHostSetParticleGuard(int enabled);

// MikuDanceStudio extension: what the effect of an object does.  Returns 0 while
// the engine does not know yet (before the object was drawn once).
//   scene_effect: 1 for pre- / post-processing effects
//   particle:     1 for the body of a particle effect
int __cdecl MmeHostObjectEffect(unsigned long long object_id, int* scene_effect, int* particle);

// MikuDanceStudio extension, for plug-ins.
// Assigns an effect to one material (-1: the whole object) like
// MmeHostAssignEffectFile; an empty path removes the effect.
void __cdecl MmeHostAssignMaterialEffect(unsigned long long object_id, int material, const wchar_t* path);
// Assigned file of the object / the material ("" for none).  Returns 1 when it
// is compiled and in use, 0 when not (yet), -1 for an unknown object.
int __cdecl MmeHostEffectState(unsigned long long object_id, int material, wchar_t* path, int capacity);
// The tabs of the assignment dialog; 0 is the main scene.  Returns their number;
// the texts are optional.  owner: id of the object whose effect has the target.
int __cdecl MmeHostEffectTab(int tab, unsigned long long* owner, wchar_t* name, int name_capacity,
                             wchar_t* description, int description_capacity, wchar_t* defaults,
                             int defaults_capacity);
// Like MmeHostEffectState for one tab, with the effect that is really used there.
int __cdecl MmeHostTabEffect(int tab, unsigned long long object_id, int material, int* shown,
                             wchar_t* path, int capacity);
// action 0: assign (empty: none), 1: show, 2: hide, 3: back to the default.
// Returns 1, 0 without such a tab or object, -1 for a pre- / post-effect, -2
// for a broken file.
int __cdecl MmeHostSetTabEffect(int tab, unsigned long long object_id, int material, int action,
                                const wchar_t* path);
// JSON with the techniques and the parameters (values as of the last draw) of
// the effect that the object uses in the tab.  Returns the length, 0 for none.
int __cdecl MmeHostDescribeEffect(int tab, unsigned long long object_id, int material, wchar_t* text, int capacity);
// Compiles a file without assigning it: the same JSON, or {"errors"}.
int __cdecl MmeHostCheckEffect(const wchar_t* path, int* compiled, wchar_t* text, int capacity);
// The pixels of a texture parameter as RGBA floats, rows from the top; null asks
// for the size only.  Returns 1, 0 when there is none, -1 when it cannot be read.
int __cdecl MmeHostReadTexture(int tab, unsigned long long object_id, int material, const wchar_t* name, int level,
                               int face, int* width, int* height, wchar_t (*format)[32], float* rgba, int capacity);
// The MMEffect menu's "update all".
void __cdecl MmeHostReloadEffects(void);
// Everything the error log window shows, in the system code page.
const char* __cdecl MmeHostLogText(void);

#ifdef __cplusplus
}
#endif

#endif  // MIKUDANCESTUDIO_MME_HOST_API_H_
