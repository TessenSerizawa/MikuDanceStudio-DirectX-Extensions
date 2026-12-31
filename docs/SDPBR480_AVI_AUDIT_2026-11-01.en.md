# Follow-up review of sdPBR480, AVI and repeated PMM loading

[中文](SDPBR480_AVI_AUDIT_2026-11-01.md) | English | [日本語](SDPBR480_AVI_AUDIT_2026-11-01.ja.md)

## Latest conclusion: two differences from the original confirmed and corrected

This round confirmed that the object cache lacked a **check of the lifetime of geometry resources**. When a PMM is unloaded and reloaded between two rendered frames, a new model / accessory may reuse the address of an old object. The old implementation checked only whether that address was still in the scene, so it did not send `OnDeleteModel` / `OnCreateModel` and kept the old materials, effects and offscreen assignments. This is a clear difference in the reimplementation.

It is fixed in the working tree: the cache holds COM references to model vertex buffers / accessory meshes. Every frame checks both the object ID and the current geometry resource; when the resource has been replaced, the old MME object is deleted first and then registered again. MME as a whole is not rebuilt, and the effects of objects that are still alive are not cleared.

The same Sour Miku + sdPBR480 project was tested again with hardware vertex processing. After 10 consecutive reloads with the current engine and 3 with the original MMEffect.dll connected, the image after each playback warm-up matched the respective first stable preview pixel for pixel, with 0 error messages in both groups. See "Object lifetime fix" at the end.

Comparing every draw call of the two engines then led to the hair materials of Sour and to a second difference: `GetSphereMapMode` returns a 32-bit enumeration in the original, but was wrongly declared as 8-bit here. The original MMEffect.dll reads a 32-bit return type, so the sphere map mode was read incorrectly. The return type was corrected, and all four modes 0/1/2/3 were verified through the real import entry of the original DLL.

**After the user restored the desktop, the final GPU test was completed: the stable previews, all 31 recorded AVI frames and the stable images after 3 reloads each, 37 pairs of RGB samples in total, are identical pixel for pixel between the two MMEs, and the difference in the hair materials is gone. The targeted regressions passed 4/4 on both x64 and x86, with no skips.** This conclusion is for this Sour + sdPBR480 scene and the two MME engines in the reimplemented host. It is not extended to a compatibility guarantee for all effect packs or the complete original MMD.

The records of the rounds before the fixes are kept below. Statements such as "difference from the original not confirmed" or "production code not modified" describe the progress at that time; this section and the end of the document have the latest assessment.

Version reviewed: `11a76cb` (2026-11-01, pushed to `origin/main`). The version used by the person reporting is unknown. The results below cannot prove in retrospect whether that version had the same problem.

After the user specified Sour Miku, a test with hardware vertex processing was added, matching the device mode that the real program prefers; see "Sour Miku retested with hardware vertex processing" at the end. **With a different model, the persistent color change caused by reloading still reproduced; a completely black image, additional effects missing from the AVI and automatic playback after normal completion did not.** The darkness seen earlier with software vertex processing cannot be used directly as evidence of how the real program looks.

## Conclusion of the first tests (software vertex processing)

| Feedback | Result of this round | Limits of the finding |
|---|---|---|
| Some effects of sdPBR480 are disabled in AVI | **No additional loss of effects in the export was reproduced** | Three uncompressed AVIs of 512×512, 31 frames, 30 fps were actually generated. The RGB of every decoded frame equals the rendered image that was passed to the export. However, the appearance clearly changes between preview and the playback / recording state, so full compatibility cannot be claimed. |
| Playback starts automatically after the AVI is finished | **Not reproduced in this round** | After normal completion, `playbackActive=0`, `frameStepPlayback=0`, `recordPlaybackStartPending=0`. The complete GUI message loop, all output settings, and the cancel and failure paths were not covered. |
| Occasionally completely black after loading PMMs many times | **A related image anomaly on reload was reproduced; not confirmed as a difference from the original** | When the current engine loads the same PMM repeatedly, the output varies and large parts of the model turn black. With the original MMEffect.dll connected there were anomalies as well, and some reloads were completely black. Both groups share the scene loader and bridge host of the reimplementation, so this cannot be written up as "the original MMD has this bug too". |

**There are no grounds for concluding that these three items are "fixed" or that "none of them exist".** The renderer and reload logic were not changed on guesswork in this round.

## Scene and method

The `sdPBR480.zip` supplied by the user was used. The archive contains 2,082 entries and no PMM / EMM examples. The EXEs, DLLs and batch tools in it were not run after extraction.

The scene was built following `html/basic.html` in the package and saved in the editor:

- Ordinary model: the local `sdef_miku.pmx`.
- Controller model: `sdPBR.pmx`, automatically associated with `sdPBR.fx` of the same name.
- `sdPBRGBuffer.x` comes before the models; the separator between accessories and models is at 1.
- The ordinary model is assigned `material/body/sdPBR_skinEX.fx`.
- `skybox/skybox.x` and `posteffect/ToneMapper/sdToneMapper.x` come after the models.

The actual ToneMapper path in the current v480 includes a `ToneMapper` subdirectory; the old path `posteffect/sdToneMapper.x` in the tutorial does not exist. Applying one material to the whole model is only for checking the pipeline and is not an artistic configuration per material.

The saved PMM / EMM, extracted resources, source of the temporary GPU integration program, build scripts, per-frame PNGs, AVIs and logs are all in the local ignored directory `out/sdpbr480-audit/`. Third-party models and effect packs were not committed to the repository. `baseline.pmm` / `baseline.emm` are copies of the saved scene.

The GPU integration program uses the project's existing real D3D9 test fixture and production code, and does not replace shader execution or frame readback. The device was verified as HAL; the MME log reports NVIDIA TITAN Xp, vs_3_0 / ps_3_0. It is not a test of the complete application GUI.

## Specific evidence for AVI

The first group generated `port-avi/capture.avi` through the production MME scene callbacks, shadow and model rendering, `BuildRecordingGraph`, `RecordingReadbackPass` and `FinishAviRecord`.

The second group also used the production `RenderFrameScene`, set the recording window state, and went through the branch with `DownsampleCaptureSurface` / the MME callback before the copy for `multisampleAvailable=0`, generating `production-avi/capture.avi`.

The first two groups are pipeline diagnostics at a fixed time and do not fully simulate the detection of edit mode. The third group added to the second a window of class `RecWindow`, disabled the current frame edit box and advanced `PlaybackCursorSeconds` frame by frame, so that MME obtained the time according to the playback / recording state. It generated `production-timed-avi/capture.avi`.

ffprobe confirmed all three outputs as `rawvideo`, 512×512, 31 frames, about 1.033332 seconds long. Each decoded frame was compared with its `record_N.png`: in every group, the maximum error of each RGB channel was 0 for 31/31 frames. The data is in `avi-pixels.json` in each output directory; for the first group there is also an earlier `avi-pixels.json` outside the directory.

In the first group, the hash of the preview, the 31 recorded frames and the image after completion is always `D0B910F559EDF934`. In the second group there are pixel differences between the preview and the recording state, so "the encoded result matches the input" cannot be extended to "preview and recording match completely"; the recording surface switch, the ground / overlays and the effect history still need to be isolated. In both groups large parts of the model were already dark in the preview before the test, so they cannot serve as a reference for the correct sdPBR appearance.

In the third group, after going from the dark preview into the playback / recording state, the model was clearly shaded again, and recorded frames 3 to 30 were stable at `3E2349D27556D135`. The preview after completion was still shaded, with hash `3C46C9FF6CF5B755`. This suggests that the time input or the effect history plays a part in the change of appearance; the change has not been traced to a particular sdPBR sub-effect. The fixed-time diagnostics of the first two groups must not be taken as the final appearance during real playback.

The additional `port-play.log` / `native-play.log` create no AVI. They switch directly from the edit state to the playback time input, sample 5 consecutive frames and stop. For the current engine and the original MMEffect.dll, these 5 frames and the image after stopping are **identical pixel for pixel**. Both recover their shading from the initial darkness, and frames 3 / 4 and the stopped image all have the hash `A6E81B6E4BAB6090`. The phenomenon occurs without an AVI, and no difference between the two MME engines was found under these conditions with the public host bridge.

All three groups recorded this on normal completion:

```text
finished active=0 step=0 pending=0
```

## Reloading and comparison with the original MME

`port-reload.log`: one process made the initial load and 10 complete reloads with the production `LoadSceneFile`, saving the first two frames each time. With the same PMM, material assignment and frame number, the output was not stable. For example, the two frames of the second reload have the hashes `0EC320BF28FF4F90` and `D3929D7E554DF0B2`; in the images the model goes from largely black to clearly shaded. No error dialog appeared.

`native-reload.log`: the MME engine was replaced with the specified original `MMEffect.dll`, with the same fixture, loader and public host query bridge. The initial stable preview has the same hash as the current engine, `D0B910F559EDF934`. In 5 reloads, the output was completely black several times (`lit=0, unique=1`) and MikuMikuEffect error dialogs appeared. This group therefore had run-time errors and cannot serve as a passing reference for the original.

SHA-256 of the original DLL: `74b3f5882a3bad28131cbc57994e2f960938e6ca850fc7139018ce4822bd87dc`.

`port-recreated.log`: when the whole MME host was destroyed and rebuilt before each load for diagnosis, the second frame of all 5 reloads was stable at `AB6222D9F66254C2`, but still dark. This shows that retained state is related to the instability on reload, but it is not enough to distinguish between object ID reuse, old material / offscreen target assignments, effect history and scene state. **Restarting the whole MME is not the fix committed in this round.**

`pose-preview.log`, with a bone transformation stage added, still reproduced the same initial darkness and changes on reload in the SDEF scene.

`sour-preview.log`, for another local model `sour miku/miku/miku.pmx`, made the initial load and 3 reloads. The stable preview and the first two frames of each reload were all `8C163DF559A87C40`, with no new image changes or error dialogs, but the preview was still dark. This group only replaced the fixed-width model path in the PMM and let the production loader reconcile bones and other data; it is not the original project of the person reporting.

Connecting the original MMEffect.dll is not the same as running the complete original MMD + MMHack. The complete original GUI could not be started for a scene A/B comparison in this round, so differences in the original host remain undecided.

## Other checks

- `mme_ray_smoke_test.exe sdPBR.fx` passed on a real device, with 13 Buffer draws and no script execution failures. This test does not contain a complete scene and does not prove sdPBR compatibility on its own.
- The two CTests `scene_reset` and `mme_buffer_pass_gpu` passed in this round. The unavailable GPU / test crash of the earlier review stay on record, and their cause is not inferred from the passes in this round.
- The locally built `MMDxShow.dll` was placed in the `Data/` directory of the EXE to build real AVI graphs. The system COM registration was not changed.

Further investigation should start from the playback time input, which restores the appearance reliably, and isolate the complete original host, effect assignment, offscreen target history and recording surface switching one at a time. A targeted fix should follow only after finding a chain of cause and effect that is repeatable and differs from the original.

## Sour Miku retested with hardware vertex processing

This section answers the user's request to test again with `C:\Users\jstzw\Downloads\sour miku\miku\miku.pmx`. The internal model name is `Sour_Miku_White`, with 139,692 vertices, 131,141 triangles and 25 materials; all 16 referenced texture paths exist. The source model and textures were not modified.

D3D9 HAL with `D3DCREATE_HARDWARE_VERTEXPROCESSING` (`0x40`) was used, the same as the preferred creation mode of the production `d3d_init.cpp`. The fixture of the previous round used software vertex processing by default, so results of the two modes must not be mixed as if they came from the same device conditions. In hardware mode, Sour Miku is shaded normally in the preview from the start and is stable after an 8-frame warm-up.

To stay comparable with the old model, `sdPBR_skinEX.fx` was still assigned to the whole ordinary model, and the sdPBR controller model, GBuffer, Skybox, ToneMapper and original draw order were kept. This is a compatibility scene, not a finished artistic project tuned separately for skin / hair / clothes.

All files of this section are in `out/sdpbr480-audit/`:

| Test | Output | Result |
|---|---|---|
| First AVI export with Sour | `sour-avi/`, `sour-avi.log` | 31 frames actually written; normal completion; no error dialog. |
| Warm-up, AVI, 10 consecutive complete PMM reloads, each followed by playing 5 frames and stopping | `sour-full/`, `sour-full.log` | AVI succeeded; never completely black, but material color / brightness changed after reloads, and some changes persisted after playback; no error dialog. |
| Same scene with the original MMEffect.dll, 3 reloads after the AVI | `sour-native-full/`, `sour-native-full.log` | AVI succeeded; hair color and other details of the first stable image differ from the current engine; 6 MME error messages on reload, test exit code 2. Cannot serve as a passing reference for the original. |
| Sour project saved again with the production save function, then reloaded 3 times and played in another process | `SourMiku-sdPBR480.pmm` / `.emm`, `sour-resaved/`, `sour-resaved.log` | Persistent color changes still appeared; no completely black image or error dialog. This rules out the explanation that the anomaly came only from replacing the model path / reconciling data in the old SDEF scene. |

All three Sour AVIs are uncompressed video of 512×512, 31 frames, about 30 fps; ffprobe confirmed a length of about 1.033332 seconds. The RGB of all 31/31 decoded frames matches the corresponding `record_N.png` exactly, with a maximum channel error of 0. Each output directory contains `avi-pixels.json`.

Both engines recorded `active=0 step=0 pending=0` after normal AVI completion. This round again called production code from the GPU integration program and did not cover the message loop of the complete application GUI or the failure / cancel paths.

For the current engine in `sour-full`, the stable preview is `8A1908940BD20E48` and the recorded frames are `CFDCB7ACA7E94938`; the preview after completion returned to the former. In the consecutive reloads, the image after the 9th reload and playback was `FA7E6DF02877D651`, visibly brighter / with changed colors; the 10th was `128436B5D1D9C4E1` and did not return to the initial appearance. For the project saved again, the image after the 3rd reload and playback was `E8984C88FE2B1583`, also different from the initial stable image.

### One-pixel shift between preview and recording

On the fallback path chosen in this round, with a recording surface / CPU downsampling, the stable preview and the recorded image look the same but are not completely equal in RGB. Further alignment showed that, for the warmed-up `sour-full` and `sour-native-full` and excluding the first row and the border, **column x+1 of the preview equals column x of the recording pixel for pixel**. Most rows are shifted left by 1 pixel; no effect has disappeared.

The horizontal sampling phase in the current `capture_downsample.cpp` is carried over between rows, which produces this shift on this path. The downsampling behavior was not changed in this round.

### Available artifacts and limits of the assessment

- `sour-comparison.png`: four images compared: warmed-up preview, AVI frame, reload anomaly, and the original MME connected.
- `sour-full/capture.avi`: actual output of Sour Miku with the current engine.
- `SourMiku-sdPBR480.pmm` / `.emm`: project generated by the production save function; it still refers to the local model directory and the locally extracted sdPBR resources.
- `sour-results.json`: per-frame verification, shift check and reload sampling statistics.

It can be confirmed that the tests of real AVI output and repeated PMM loading were completed for the Sour model with hardware vertex processing, and that the effect state is still unstable after reloading. **It cannot yet be claimed that the completely black screen in the feedback was reproduced, nor can the fixture with the original DLL be used to attribute the anomaly to the original MMD.** The comparison with the complete original host, the reload errors of the original DLL and the difference in initial material appearance between the two engines still need to be isolated, and differences from the original are undecided. Only the temporary test program and the review document were modified in this round; production rendering code was not changed on this basis.

## Object lifetime fix

The old code never assigned `texRef` and checked only whether the object ID was still in the scene. The ID is the address of the host object, and a PMM reload may reuse an address between two rendered frames. MME therefore missed the replacement of the object and kept the old materials, effects and offscreen assignments.

The fix is in `third_party/mmeffect/src/mme_host.cpp`, `third_party/mmeffect/src/mmhack/mmhack_state.h` and `third_party/mmeffect/include/mmeffect/host_object_cache.h`:

- `texRef` was renamed `geometryRef`. It holds a COM reference to the model vertex buffer / accessory mesh from registration and releases it on deletion and device cleanup.
- Every frame builds a snapshot of "host ID → current geometry resource". When an object disappears or its resource is replaced, the old MME object is deleted first; the material table is then rebuilt and the object registered again.
- Resource identity is compared, not the reference counts of real D3D resources, so that extra references held by device stream bindings or state blocks do not disturb the decision. The owning reference in the cache guarantees that the old resource address cannot be allocated again before the decision is made.

This is a lifetime fix per object; the whole MME is not rebuilt.

### Control experiments before and after the fix

This section uses a real HAL device, hardware vertex processing, the production PMM loader and `SourMiku-sdPBR480.pmm/.emm` generated by the production save function.

| Experiment | Result |
|---|---|
| Old host taken from `11a76cb`, adapted only for the cache field name and helper signatures, running the new regression that replaces an accessory at the same address | Exit code 1. The image of the old effect was still output after the replacement, failing with `same-address accessory replacement retained its old effect assignment`. Log: `cache-before-regression.log`. |
| The same old host with the original MMEffect.dll, loading and reloading the same Sour project saved again | The first reload reported `Failed to load effect mapping for the following objects: skybox.x`, and the process then exited with `0xC0000005`. Log: `sour-native-before-control.log`. This is a control experiment with the original DLL in the reimplemented host and cannot be called a crash of the complete original MMD. |
| Fixed host, current MME: warm-up, real AVI, 10 complete reloads, each playing 5 frames and stopping | 10/10 stopped images have the same RGB pixels as the first stable preview, all with hash `8A1908940BD20E48`; 0 error messages. Output: `sour-lifetime-fixed/`. |
| Fixed host, original MMEffect.dll: AVI exported in the same way, 3 complete reloads and playback | 3/3 stopped images have the same RGB pixels as this engine's first stable preview, all with hash `75B8AFCB16CF59D7`; 0 error messages. Output: `sour-native-lifetime-fixed/`. The return value width in the next section had not been corrected at this point. |

`verify_lifetime.py` reads the actual PNGs and compares RGB; the results are in `lifetime-results.json`. `lifetime-comparison.png` shows the first preview, the wrong colors of the 9th reload before the fix and the 10th reload after it.

In the first few frames after a reload, the sdPBR effect history is still converging. This fix addresses wrong states that persist after warm-up / playback; a first frame that differs from the stable preview does not count as a failure.

Both AVIs after the fix have 31 frames, and the RGB of each decoded frame equals the PNG passed to the export; after normal completion both show `active=0 step=0 pending=0`. This fix cannot be described as "automatic playback after AVI fixed", nor does it prove that every black screen situation of the person reporting has been covered.

### Regression coverage

- `mme_host_object_cache_test` covers "the ID is always present but the geometry has been replaced", simulates old D3D bindings holding extra references, and checks the reference balance, repeated frames and registration of the replaced object.
- `scene_mme_gpu_test` covers replacing an accessory mesh at the same address and unloading / reloading a model in place. It verifies that old assignments disappear and that the pixels return after assigning again, and keeps the original test "render an empty scene first, then load".
- Before the return value width was corrected, the full GPU regressions passed on x64 and x86, as did the x64 regression with the original MMEffect.dll. `scene_reset` passed on x64.

## ABI difference from the original in the sphere map return type

To investigate the different look of the hair, a temporary capture tool recorded the actual shaders, constants, texture specifications, render states and target pixels. sdPBR uses `D3DFMT_A16B16G16R16`, and support for this 8-byte format was added to the test capture tool.

`sour-port-trace/preview.passes` and `sour-native-trace/preview.passes` each have 335 draws:

- Vertex shaders and render states are the same. Some real-time `TIME` constants differ; these time values cannot simply be judged as errors.
- The pixel shaders and sampled textures of draws 222 and 223 differ. They belong to two hair materials: material indices 22 and 23, sphere mode 2, texture `spa/hair.png`.
- The sphere map boolean parameters of the same materials later on also differ, which narrowed the difference in appearance down to the sphere mode input.

Before the fix, the declaration and implementation returned `unsigned char`. An 8-bit return convention does not guarantee that the upper 24 bits are valid, and the 32-bit caller in the original DLL reads those invalid bits. The C++ caller in the built-in MME reads through the same 8-bit declaration and zero-extends, so the early tests, which compared only the low 8 bits, could not find the problem. The earlier hair difference with the original DLL connected cannot be attributed directly to the material rendering algorithm.

The return type is now the 32-bit `MMH_SPHERE_MAP_MODE`, and an assertion for the ABI width was added to `mmh_host_parity_test`. A test that needs no GPU called the production function as a DWORD through the real import table entry of the original MMEffect.dll; the complete return values were 0, 1, 2 and 3 in turn. See `sphere-abi.log`.

### Verification record while the graphics session was interrupted

After both corrections, the x64 and x86 Release main programs and test targets all built, and the CPU regression of the object cache passed on both. In the final rerun, D3D9 devices could not be created: HAL returned `0x8876086A` / `0x8876086C`, and the CTests for the GPU / comparison with the original host were explicitly skipped. The NVIDIA TITAN Xp could still be enumerated, but `CheckDeviceType` for HAL reported both A8R8G8B8 and X8R8G8B8 as unavailable.

This records the state in which GPU testing could not continue. The user later restored the desktop, and the final results are in the next section. The device errors that occurred are kept here, and the skips of that time are not recorded as passes.

## Final GPU retest after the desktop was restored

The same x64 GPU integration program with both corrections ran the original MMEffect.dll and the built-in MME one after the other on NVIDIA TITAN Xp HAL with hardware vertex processing. The scene, camera, resolution, material assignment and draw order were the same. Each side warmed up for 8 frames, actually exported a 31-frame AVI and then reloaded the PMM completely 3 times, playing 5 frames and stopping each time.

The scripts for running and checking are the local `out/sdpbr480-audit/rerun_final.py` and `verify_final.py`; the summary data is in `final-run-results.json` and `final-verification.json`.

| Check | Final result |
|---|---|
| Stable preview, repeated preview, image after AVI completion, 31 recorded frames and 3 stopped images after reloading, for both engines | 37 pairs of RGB images in total are identical pixel for pixel, with a maximum channel error of 0. The stable preview and all stopped images after reloading have the hash `8A1908940BD20E48`. |
| Hair materials in the comparison with the original DLL | The sphere map look is back and the same as in the built-in MME, confirming that the earlier difference was caused by the wrong return value width. |
| 3 PMM reloads on each side | After warm-up, identical pixel for pixel to the first stable preview of that engine, with no persistent color change and no error messages. |
| Actual AVI files | On each side rawvideo, 512×512, 31 frames, about 30 fps, 1.033332 seconds. The RGB of each decoded frame equals the PNG exported by that side, with a maximum channel error of 0. Corresponding recorded frames of the two sides are also the same. |
| Normal AVI completion | `active=0 step=0 pending=0` on both sides; 0 error messages; process exit code 0 on both. |
| Targeted CTest on x64 | `mmh_host_parity`, `mmh_host_pmx_parity`, `scene_mme_gpu`, `mme_host_object_cache`: 4/4 passed, no skips, 19.18 seconds. |
| Targeted CTest on x86 | The same four: 4/4 passed, no skips, 25.38 seconds. The complete AVI comparison of the two engines with Sour was run on x64. |

Each capture contains 335 actual draws. Vertex / pixel shaders, sampled texture specifications, render states and depth target specifications are the same on both sides, and the earlier difference in the sphere mode / boolean parameters of the hair materials is gone. Differences remain in the real-time `TIME` constants (for example 3.181 seconds and 19.868 seconds) and in the hashes of the raw bytes of some intermediate targets. That the final RGB is the same does not mean that all internal state is identical byte for byte.

`final-native-port-comparison.png` (before the interface correction, the original DLL after it, and the built-in MME after it), `sour-final-native/capture.avi` and `sour-final-port/capture.avi` can be viewed.

This additional test completed the verification that had been blocked while HAL was unavailable. Both proven differences, object lifetime and return type, have been corrected and have GPU evidence. In this scene, neither additional disabled effects in the AVI nor automatic playback after normal completion was reproduced. The tests still ran through an integration program using production code and did not cover the complete GUI of the original MMD + MMHack, all effect configurations, or the cancel / failure paths.
