# Architecture and compatibility boundaries

[中文](ARCHITECTURE.md) | English | [日本語](ARCHITECTURE.ja.md)

MikuDanceStudio is written in C++ with Win32 and DirectX 9 and includes Bullet 2.75. The main program uses Direct3D 9 directly by default; `-DMIKUDANCESTUDIO_EMBED_MME=ON` enables the built-in MME. For the behavior being targeted and the reference versions, see the [x64 compatibility baseline](X64_RECONSTRUCTION.md); for what is currently verified, see the [porting status](PORTING_STATUS.md).

## Modules

| Directory | Responsibility |
|---|---|
| `src/app`, `src/window` | Application state, playback, window messages and editing operations |
| `src/model`, `src/io` | Models, keyframes, skinning, and file reading and writing |
| `src/physics` | Rigid body creation, pose synchronization and physics stepping |
| `src/render` | DirectX 9 device, model drawing, shadows and overlays |
| `src/media`, `src/mmdxshow` | Audio, video recording and the separate MMDxShow.dll |
| `third_party/mmeffect` | Statically linked effect engine |
| `recipes/bullet275` | Unmodified original Bullet 2.75 sources, their checksum manifest, and separate CMake / Conan build configuration |

Frame copy and paste is handled by `src/window/frame_clipboard.cpp`. Registration of the camera, light, shadow and gravity tracks is in `src/model/global_key_registration.cpp`.

## Ownership and boundaries

The application still contains runtime records whose layout is constrained by compatibility. New code should prefer named members and clear ownership. Disk records, runtime objects and external COM / plug-in ABIs are maintained separately. `RawPad` marks a region kept for layout; do not guess its meaning from its position and use it directly in program logic.

The shared D3DX declarations are in `third_party/mmeffect/include/d3dx9.h`, and the host wrapper is `include/mikudancestudio/d3dx_api.hpp`. It calls the original runtime through ordinary PE imports, and effects, meshes, error buffers, palettes and image formats all use concrete types. Model vertex / index buffers and accessory slots / meshes / materials use concrete pointer types throughout, with the original layout and release order kept. Raw data, generic COM lock outputs and external opaque handles keep untyped pointers. Floating-point arrays in the original runtime records are adapted at the boundary of math calls, without changing the order of evaluation.

The status bar and the panel background are drawn by `PaintViewportStatus` and `PaintTimelinePanelBackground`. The PMM migration dialog is handled by `PmmMigrationDialogProc`. `SelectableBoneIndices` in the display group editor holds bone indices. `englishUI` in the model is a language flag kept in step with the localization of the interface; its former name `physicsFlags` did not match its purpose.

`MMDApp` uses the same `AppRuntimeState` ([definition](../include/mikudancestudio/app_runtime_state.hpp)) on x86 and x64. Dialog handles, callbacks, the clipboard, selections, matrices and device lights are all accessed through named interfaces. The ground shadow dialog and rendering share the shadow material components at their original offsets in `MMDAppState`. The corresponding `reserved*` members of `MMDAppState` only preserve the sizes and offsets of the old layout. `layout_pins.hpp` prevents accidental changes to compatible records; it does not mean that those reserved slots are still program state, nor does it prove that the whole program is equivalent. PMM files are still read and written field by field, and these two objects must not be serialized as a whole.

Rules for maintaining the runtime state:

- Pointers and work areas are initialized on construction. `InitDefaults` and `ResetAppState` update only the state each is responsible for; resetting the panel directly clears the 204 flags actually in use. A selection is expressed by its first and last columns and rows, with the right and bottom edges excluded, and no longer by buffer addresses.
- Frame copying and physics editing keep shared window handles; the ground shadow color is still accessed through the original staging area. Window creation, input callbacks, closing and mode switching all use the same set of interfaces.
- One object maintains the clipboard counts and pointers. When a project is reset or the program exits, `ReleaseClipboardBuffers` first releases the arrays nested in display records, then the various buffers, and finally clears everything. Each buffer keeps its existing allocator, paired with `free`, `operator delete` or `delete[]`.
- Each of the eight kinds of timeline selection owns its count and native pointer. Collecting a new selection, releasing the mouse button and exiting use a common release path that does not depend on a global side table. The release order of the seven kinds in the original is kept, with release of the gravity array added.
- `SceneLight` is a complete `D3DLIGHT9`. `LightColor()` directly returns its `Ambient.rgb`, shared by rendering and PMM. `ResetSceneLight` is called by window initialization, project reset and the light reset button. The matrices and the PMM light direction each have their own storage.

The light reset and the selection range are maintained separately so that their storage cannot overwrite each other. The original stores a cell range as the column, the row, and each of them plus one. The port used to write the hit type multiplied by the record length, and truncated keyframe addresses, here; this has been corrected. Initialization, instance isolation, the full light defaults and release are covered by the [runtime state regression](../tests/app_runtime_state_test.cpp); Shift selection, replacing a selection and clearing the tracks of each model are covered by the [selection regression](../tests/timeline_selection_test.cpp).

`MMEffect` is a static library, and the host calls bridge interfaces at the device, drawing, scene and file boundaries. The historical directory name `mmhack` does not mean that a proxy DLL, IAT patches or virtual table injection need to be brought back.

## Intentional deviations and historical comments (§8 in old comments)

The original behavior is kept for valid input. For out-of-range input, uninitialized reads and resource leaks, memory corruption is not reintroduced for the sake of a literal reproduction. The product title and version use this project's own identity.

Historical comments, test models and old reports do not replace current verification. Before reusing a conclusion, check the architecture, the reference version, the relevant read and write paths and the actual input again.
