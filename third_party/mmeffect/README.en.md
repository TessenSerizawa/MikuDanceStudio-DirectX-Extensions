# Built-in MMEffect

[中文](README.md) | English | [日本語](README.ja.md)

The MME v0.37 effect engine is linked directly into MikuDanceStudio.exe as the MMEffect static library. The product does not depend on MMEffect.dll, MMHack.dll or a proxy d3d9.dll, and uses no injection, IAT patches or vtable patches. The system Direct3D 9 and the Microsoft D3DX9 runtime of the matching architecture are still required at run time.

## Integration and lifetime

- src/mme_host.cpp provides the MmeHost* interfaces that the host calls directly; src/render/mme/mme_bridge.cpp calls them at the actual rendering stages.
- Under MIKUDANCESTUDIO_MME_EMBEDDED, MMDExport.h declares the host functions directly, with no DLL import. The host keeps its 37 Exp* exports.
- WinMain explicitly calls runtime initialization and shutdown and manages GDI+; the effect engine is still initialized lazily at the rendering entry points.
- Menus and dialogs are compiled into the EXE and use the host HINSTANCE. Resource IDs are in include/mme_resources.h: menus / dialogs / icon groups use 501xx and icon images start at 50200, to avoid conflicts with the original MMD resources. Control and command IDs keep their own protocol.
- scripts/gen_mme_icon.py generates explicitly numbered icon resources at build time and requires Python 3.
- The host calls the effect callbacks directly. The host interface is in [mme_host_api.h](include/mme_host_api.h); no separate DLL export table or manifest is needed.

## Directories

| Directory | Responsibility |
|---|---|
| include/ | Host interface, effect interface, unified typed D3DX COM declarations, resource numbers |
| src/mmhack/ | State query layer with a historical name: object registration, materials, light matrices; implements no hooks |
| src/mmeffect/ | SAS, pass planning, material binding, EMM, UI, animated textures |
| src/mme_host.cpp | Adapts host rendering and resource events |
| cmake/D3dxRuntime.cmake (repository root) | Generates ordinary D3DX import libraries from the shared declarations, without a run-time forwarding DLL |
| res/ | MME menus, dialogs and icons |

## Verification boundaries

Name registration order and fallback, the reset to the identity matrix, mesh subset ranges and error propagation have been fixed, and typed Mesh / Effect calls are used throughout.

Ordinary D3DX imports are now used: if the runtime or a required export is missing, the Windows loader refuses to start the program before its entry point. If the standard effect is missing, the behavior of the original MMHack is kept: initialization is retried every frame, a message is shown each time, and failure returns S_OK without calling the real BeginScene. See the [initialization regression](../../tests/mme_initialization_test.cpp) for coverage.

The 32-bit index fallback for old hardware calls the typed D3DX DrawSubset directly, under the original capability / buffer size conditions, and keeps the software drawing behavior of the Microsoft library. See the [mesh fallback regression](../../tests/mesh_fallback_test.cpp) for coverage. Tests on old graphics cards and full comparisons of real GPU images, complex effect packs and device switching have not been completed.

CTest covers local semantics, the Mesh / Effect ABI with a real D3DX NULLREF device, coexistence of MMD / MME resources in the EXE, initialization retries, the software fallback branch and a check for ordinary imports. For results and coverage boundaries, see the [porting status](../../docs/PORTING_STATUS.md) and the [compatibility baseline](../../docs/X64_RECONSTRUCTION.md).
