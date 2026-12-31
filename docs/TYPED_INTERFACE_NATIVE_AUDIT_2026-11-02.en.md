# Compatibility check and regressions for internal interfaces

[中文](TYPED_INTERFACE_NATIVE_AUDIT_2026-11-02.md) | English | [日本語](TYPED_INTERFACE_NATIVE_AUDIT_2026-11-02.ja.md)

## Scope and conclusion

This round cleaned up the types, parameter names and comments of the D3DX, COM and model interfaces and checked field widths, buffer layouts, resource ownership and failure branches. On 2026-11-03 the compatibility fixes were completed for array construction order, PMD allocation, model destruction, the accessory parent model check, effect initialization and HRESULT tests.

Verification covers the interfaces and generated scenes listed below. It does not mean that the whole program is equivalent, and it does not replace full verification of real models, MME effects and AVI export.

## Implementation conventions

| Item | Current behavior |
|---|---|
| Array construction callback | The counter counts down and the element pointer moves up, calling the construction callback from the first to the last element; it is not called when the count is zero. The ten production call sites use `IdentityCtor`, which has no side effects. |
| PMD bone arrays | The bone table, the four-byte cursors and the single-byte state arrays are allocated for the actual number of bones. |
| Model destruction | The order in which the outline VB, main VB and IB are released and cleared is kept. The pose tracking storage and its count and recording state are not modified. |
| Accessory parent model | `parentModel == -1` means not attached. |
| Effect initialization | Creating an effect from a resource passes an empty error output. Cleanup is decided by HRESULT and releases the shadow surface, HDR texture and shadow depth in turn, then clears the post-processing flag. The SM2 format query and `SetInt` come before the return value check. |
| HRESULT tests | VB / IB creation, index locking, screenshot creation and blits test for exactly zero. Vertex locking, multisample probing and device creation keep the sign test. The device capability query ignores the return value. |
| PMX resource outputs | VB / IB creation writes directly to the model fields, so resources that were output can be reached by production destruction even when the return value is not zero. |

Some paths for abnormal input have no bounds protection. The conventions above do not mean complete protection against malformed models or invalid parent model indices.

## Types and data layout

- PMD main and outline vertices are 32 and 16 bytes, and the outline color is `0xFF000000`. Disk vertices are read as 38 bytes, and the CPU vertex records have a stride of 40 bytes.
- PMD GPU indices are 16-bit and the expanded CPU indices are 32-bit; each is accessed through its own type.
- With 0..4 additional PMX UVs, the main vertex stride is 32, 48, 64, 80 and 96 bytes; outline vertices stay at 16 bytes.
- Bone / morph keyframe cursors take four bytes per item; active / selected / physics states take a single byte per item.
- `englishUI` is the interface language flag. Accessory materials use the 68-byte `D3DMATERIAL9`, and signed index comparisons are kept.
- Screenshot formats use `D3DXIMAGE_FILEFORMAT` with a fixed underlying type of `int`; the branch for unknown extensions explicitly keeps the existing raw 32-bit format value.
- Mesh loading outputs use concrete mesh and buffer types; material scaling uses single precision. The NVAPI device parameter is `IDirect3DDevice9*`, and external handles stay opaque.

## Regression coverage

`model_ui_edit` uses construction callbacks whose order can be observed and covers zero calls, three calls and the exit condition of the signed counter. The four construction order comparisons in the x64 `native_host_query_test` pass, with counts of `0`, `1`, `3` and `0xFFFFFFFF`; **7536 comparisons pass** for the host query interface.

`model_lifetime_test` and `kinect_tracking` check that destruction keeps the pose tracking pointers and state; the test fixture releases the kept allocations itself. `pmx_buffer_failure` uses a device with CPU buffers and covers creation / locking failures with negative values, slot cleanup after a failed load, and five `S_FALSE` cases: main VB, outline VB, IB, and 16 / 32-bit index locking. The positive-value cases also check who owns the pointers output by the API and cleanup by production destruction.

The full Release builds of both architectures passed. The final selected CPU regressions are **x64 80/80 (87.59 seconds) and x86 76/76 (62.06 seconds)**, with no failures or skips. Another 23 cases per architecture that depend on a GPU were explicitly excluded, so these results cannot be called a full CTest pass. After assertions for the ownership of API output pointers were added, `pmx_buffer_failure` was built separately on both architectures, rerun, and passed. The modified C++ files pass the format check, and `git diff --check` passes.

The generated PMD and PMX each cover two views and three outline strengths, and the main / outline buffers all match byte for byte. Each of the two scenes has only three vertices. They are fixtures with specific coverage goals and do not represent full coverage of real, complex models.

In this round the native D3D9 device reported `HAL=0x8876086A` and `NULLREF=0x8876086C`, so the numeric scene checks used CPU buffers. Screenshot file output, compilation during effect initialization, final pixels and AVI output have not been verified again.

The JUnit results are in `alignment-cpu-final-{x64,x86}.xml` in each build directory.
