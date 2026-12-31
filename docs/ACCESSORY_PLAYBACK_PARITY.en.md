# Issue #7: accessory playback capacity compared with the original x64

[中文](ACCESSORY_PLAYBACK_PARITY.md) | English | [日本語](ACCESSORY_PLAYBACK_PARITY.ja.md)

2026-10-30: accessory playback was compared with MikuMikuDanceE v9.32 x64. The original initialization, advance and stop code runs in a separate test process and is A/B compared byte for byte with the port. The test does not start the original GUI.

SHA-256 of the reference file: `07516fd3bf1e6b1339836b6773a156f61bdd6f848eeb621fdda012375df313a1`.

## Root cause and evidence for the capacity

The correct capacity is **255 accessory slots, with valid indices 0..254**. Initialization, advance and stop must all cover every slot; objects, keyframes, cursors and active flags use the same slot number.

| Playback stage | Compatibility requirement | Implementation |
|---|---|---|
| Initialize | Clear the active flags of all 255 slots and set up keyframe cursors for the slots that are not empty | `UpdateBoneFrames` / `InitAccessoryTracks` |
| Advance | Advance cursors, keyframes and active flags together, including the last slot | `PlaybackPoseAdvance` |
| Stop | Scan all 255 object slots and apply the stop frame to those that are not empty | `StopPlayback` / `ApplyAccessoryTrack` |

The port had two wrong array lengths:

- `AppRuntimeState::accessoryTrackActive[55]`: initialization clears all 255 slots, so it writes out of bounds even when the scene has no accessories. A crash on exit can be the delayed effect of this earlier memory corruption.
- `MMDAppState::accessoryTrackCursor[55]`: the 800 bytes after it are really the other **200 cursors**. Even if the writes stay inside the whole application object, crossing the declared array bound is undefined behavior in C++.

After the fix, the object table, keyframe table, cursors, active flags and the three playback loops all use `mdl::kAccessorySlotCount`. The active flags are still held by the existing `AppRuntimeState`; the historical flags in the compatibility area are no longer the live storage of production code. The accessors keep the behavior of valid calls and assert on invalid indices in debug builds.

## Further correction of the contiguous layout

Once all 255 historical flags were restored, the original x64 padding turned out to be one byte short, which also made the offsets of three adjacent members wrong.

The adjacent fields are, in order: 255 four-byte cursors, 255 one-byte historical active flags, the enabled states of 7 controls, the model transparency mode, the blink phase and, after natural alignment, the capture texture pointer. Layout assertions constrain both the array capacities and the boundaries between adjacent fields.

The x64 layout assertions and the padding before the capture pointer were corrected accordingly. The offsets of the capture texture and later fields, and the full size `0xA55E0` of the compatible object, are unchanged; so are the original x86 offsets of the adjacent fields. An offset assertion was also added for the last array element, so that the full array cannot be mistakenly split into an array and padding again.

## Accessory track logic that was kept

1. Playback initialization: the active flag of each slot is cleared first, and an empty slot is skipped. A slot that is not empty becomes active with its cursor at zero; `next` is followed to the first keyframe that is not before the current frame. If the last keyframe has been passed, the track is deactivated and the state of the last keyframe is copied.
2. Advance: with `advance != 0` the function returns after advancing the models; only the final settle call updates accessories. Inactive accessories are skipped. The list is followed forward; hitting the last keyframe exactly leaves the track active, and it is deactivated only once that keyframe has really been passed.
3. On an exact keyframe hit, or past the last keyframe, the keyframe data is copied. Between two keyframes only scale and opacity are interpolated linearly; visibility, shadow, parent model / bone, position and rotation come from the previous keyframe.
4. Stop: the edit frame is chosen according to the stop option and applied to every accessory that is not empty, and the saved enabled states of the controls are restored.

The original x64 uses single precision for seconds times 30, for quantization to thousandths of a frame and for the accessory interpolation ratio; on stop it truncates the single-precision product of seconds and 30. The port used double in some of these stages. The first A/B run after fixing only the capacity found **9,583 slot state differences**. The fix keeps the intermediate float steps on x64 and the existing double path on x86.

For example, at `0.277925014f` seconds with keyframes 0/7/31 and scales 0.1/0.2/1.1, the bit pattern of the original scale is `0x3E8016F1`. This is now a fixed regression case that does not depend on the original file.

## Verification and reproduction

The regular regression `accessory_playback` covers no accessories, a sparse scene with slots 0/54/55/254, all 255 accessories, repeated start / stop, interpolation, hitting the last keyframe, passing it, and starting after it. It checks that cursor writes do not overwrite the compatibility flags and the UI snapshot, and checks the capacity of each table at compile time.

```powershell
cmake --build build-x64/build --config Release --target accessory_playback_test
ctest --test-dir build-x64/build -C Release -R '^accessory_playback$' --output-on-failure
cmake --build build-x86/build --config Release --target accessory_playback_test
ctest --test-dir build-x86/build -C Release -R '^accessory_playback$' --output-on-failure
```

Run `accessory_playback_native` after setting `MDS_ORIGINAL_MMD_EXE` of the matching architecture for each build directory. The test uses a hidden Win32 window, verifies the original file and calls its seek, initialize, advance and stop functions. On x86, CTest uses the loader for the original program.

```powershell
foreach ($arch in 'x64', 'x86') {
    cmake --build "build-$arch/build" --config Release --target accessory_playback_reference_test
    ctest --test-dir "build-$arch/build" -C Release -R '^accessory_playback_native$' --output-on-failure
}
```

Each architecture covers two slot densities and two stop modes. Each combination first seeks to 10 frame numbers, then initializes, advances 181 times and stops from each of 5 start times. In total there are **3,700 observation points and 943,500 slot state checks**. Cursors, active flags and complete accessory records are compared byte for byte, and the stop frame, 7 controls, transparency mode and blink phase are checked. Frame 7 switches to model slot 7 and frame 31 removes the binding; between them only scale and transparency are interpolated.

A dedicated MSVC ASan run passed on x86/x64: the test, `playback_state.cpp`, `timeline_advance.cpp` and `app_ctor.cpp` were compiled with `/fsanitize=address /Zi`, with the ordinary Release libraries for everything else. In isolated copies where only the runtime active flags were changed back to 55 entries, both architectures reported a one-byte heap out-of-bounds write at `playback_state.cpp:228` in `InitAccessoryTracks`; this reproduction does not need an accessory to be loaded. The copies are in `out/issue7/asan-old-*` and were not written back to the working tree.

The full Release builds of both architectures passed. Full CTest: x64 **97/97** (104.86 seconds) and x86 **94/94** (151.56 seconds), with no failures and no skips. The test output and JUnit files are `out/issue7/ctest-x{64,86}.{log,xml}`. The new C++ tests pass the clang-format check, and `git diff --check` passes.

The conclusion of this comparison is limited to the valid accessory tracks and playback paths above. It is not a proof of equivalence for the whole application, for bone / physics trajectories or for the complete GUI. Local builds, ASan and test logs are kept in `out/issue7/`, which is not under version control.
