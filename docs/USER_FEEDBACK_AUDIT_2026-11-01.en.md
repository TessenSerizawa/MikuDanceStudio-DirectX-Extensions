# 2026-11-01 review of user feedback: comparison with the original MMD v9.32 x64

[中文](USER_FEEDBACK_AUDIT_2026-11-01.md) | English | [日本語](USER_FEEDBACK_AUDIT_2026-11-01.ja.md)

The tests on a real GPU, of AVI frames one by one and of PMM reloading, made after a user supplied the sdPBR480 archive, are in the [follow-up review](SDPBR480_AVI_AUDIT_2026-11-01.en.md). The text below keeps the history of the initial review and the committed fixes.

"The Japanese name field lacks the bone name", added later to Issue #12, still occurred in v10.16, because the Japanese branch left out the full-width colon and the bone name format. The fix and regression results are in the additional record at the end.

The follow-up review confirmed two differences: the object cache could not tell when geometry had been replaced, and the return value of the sphere map mode had the wrong width. The working tree was corrected. In the final GPU comparison, after the user restored the desktop, the stable previews, 31 recorded AVI frames and stopped images after reloading matched pixel for pixel between the two MMEs for Sour + sdPBR480. Targeted regressions passed 4/4 on both x64 and x86. See the latest conclusion of the follow-up review.

## Scope and conclusion

The initial review examined `v10.15`, HEAD `35d99c7`. The versions used by the people reporting are unknown and cannot be inferred. The table, the evidence for the differences and the initial test records below describe the state before the fixes. The fixes made afterwards at the user's request are in "Completed fixes and verification" at the end.

"Confirmed" below means that a specific implementation problem was found that can explain the feedback. It does not mean that a complete A/B comparison of GUI / AVI images between the original and the reimplementation was carried out.

| User feedback | Finding before the fixes | Original compared with the implementation before the fixes |
|---|---|---|
| No keyframes in "Display / IK / Outside parent" at the top | **Not confirmed** | Both have keyframe drawing and hit mapping for this track, so it cannot be said that it was never meant to have keyframes. The model, PMM, frame number and list state at the time are needed. |
| The MME interface is in Chinese; please support several languages | **Confirmed: resources of the Japanese branch differ** | The original Japanese menu is in Japanese; the reimplementation has Chinese in its Japanese resources. An English branch already exists, so language switching is not entirely absent. |
| Some effects lag; possibly an ordering problem | **Not confirmed** | The frame start, effect planning and scene end paths were checked. Without a specific effect and scene, the layer with the ordering or timing problem cannot be determined. |
| Morph left / right arrows use the wrong index | **Confirmed implementation error** | All four kinds of arrows call one helper, which always filters for the eyebrow category; the original filters for 1, 2, 3 and 4 respectively. |
| Clicking a bone / morph name selects it but does not turn it red | **Confirmed missing refresh call** | An ordinary name row does not rebuild the name bitmap after changing the selection. The original makes one common rebuild call before branching on the row type. |
| `Data\MMDxShow.dll` must be present or an error appears | **True, but the original has the same requirement** | The manifest and the message for a failed graph are the same in both. The release script packages it correctly; direct build output does not create this run-time directory layout automatically. |
| Some effects are disabled in AVI output | **No specific effect failure confirmed** | The current recording path still calls the MME scene end and the effect processing before the copy. Skipping the debug / gizmo overlays while recording is not the same as disabling MME. |
| Playback starts after the AVI is finished | **Not reproduced; normal completion matches the original** | On completion both clear the playback state and call stop. Other messages or a pending start state would have to be examined with the actual sequence of export operations. |
| An occasional black screen after loading PMMs many times | **Not reproduced** | Complete scene and effect resources are needed. In this round the scene reset test crashed and the GPU tests were skipped, so this neither rules the problem out nor lets the test crash count as a reproduction of the black screen. |

## Three confirmed differences

### Morph category arrows

`MorphStep` in the current [command_frame_register.cpp](../src/window/command_frame_register.cpp) receives `lane=0..3`, but the condition for leaving the filter loop is fixed:

```cpp
if (m->morphs[idx].panel == mdl::MorphPanel::eyebrow)
    break;
```

All eight left and right buttons go through this helper. For the eye, mouth and other categories it can therefore write an eyebrow index to `selectedMorphs[lane]`, while `SyncMorphRow` still moves the cursor in the combo box of the original category, so the name, value and internal selected index disagree. The eyebrow category itself is not affected by this error.

The fix is to filter by the caller's category and to verify that the internal index, the combo box cursor and the slider / text agree. `tests/morph_navigation_test.cpp` covers jumping between keyframes on the timeline, not these category arrows, so its passing does not prove this behavior correct.

### Ordinary name rows are not redrawn in the selected color

`HandleLButtonDown_NameColumnHit` in the current [ui_editor_click.cpp](../src/window/ui_editor_click.cpp) changes the bone selection array or `selected` in the morph display item. For ordinary rows, `type <= 0`, it then calls only `InvalidateSelectionReadouts` and returns; only a few header / group row branches call `RebuildTimelineTrackPanel`.

`InvalidateSelectionReadouts`, in [ui_view_refresh.cpp](../src/window/ui_view_refresh.cpp), updates the viewport readout area and does not rebuild the timeline name bitmap. [ui_panel_sweep.cpp](../src/window/ui_panel_sweep.cpp) already draws selected items correctly with `themeColors[34]`, red in the default configuration. The problem is that this drawing path does not run after a click on an ordinary row.

The missing refresh of the name panel explains "the selection works but the name does not turn red"; the correct color may appear once another operation triggers a refresh. The fix should refresh ordinary rows and Shift multi-selection immediately and make sure that group switching is not triggered twice.

### The Japanese MME resources are actually in Chinese

The menu marked `LANG_JAPANESE` in [MMEffect.rc](../third_party/mmeffect/res/MMEffect.rc) contains Chinese text such as "特效配置", "自动更新", "文件" and "编辑", and the mapping window mixes in a Japanese title. The English menu and switching the controls to English at run time already exist.

In this round the binary resources were loaded read-only with `LoadLibraryExW(..., LOAD_LIBRARY_AS_DATAFILE)`, and the actual compiled result was checked with `LoadMenuW` / `GetMenuStringW`:

| Resource / item | Original DLL | Current EXE |
|---|---|---|
| Japanese menu: effect mapping | `エフェクト割当(&M)` | `特效配置(&M)` |
| Japanese menu: automatic update | `自動更新(&O)` | `自动更新(&O)` |
| English menu: effect mapping | `Effect Mapping(&M)` | `Effect Mapping(&M)` |

The resource IDs embedded in the EXE are 50101 / 50107. [mme_ui.cpp](../third_party/mmeffect/src/mmeffect/mme_ui.cpp) chooses the menu of the matching language with `ExpGetEnglishMode`.

It is therefore confirmed that the Japanese experience differs from the original, but "no multi-language support at all" is not accurate. The fix is to restore the Japanese text of the Japanese branch. If Chinese is added, it should use separate resources / a separate language choice instead of occupying the Japanese branch.

## Evidence and limits for the other feedback

### Display / IK / Outside parent track at the top

The `displayKeys` branch of the current [ui_panel_paint.cpp](../src/window/ui_panel_paint.cpp) contains the keyframe traversal, the `boneListSelLine != 0` condition and hit sentinels. [ui_panel_sweep.cpp](../src/window/ui_panel_sweep.cpp) also sets this row number for display group 1. Static inspection found no evidence that "this track is not implemented at all", but the load result and UI state of the model used in the feedback have not been covered yet.

### Directory requirement of MMDxShow

The run-time manifest requires `Data\\MMDxShow.dll` and the CLSID `{2F1713B8-DD1F-4186-93BE-FDA50BF687C7}`. If the source filter cannot be created, building the recording graph shows an error message, cleans up and returns failure.

This corresponds to the recording graph built in the current [dshow_record_graph.cpp](../src/app/dshow_record_graph.cpp). That the editor remains usable does not mean that AVI output will succeed. CMake generates the DLL as `Release/MMDxShow.dll` and does not copy it to `Data/` under the EXE; [release.py](../scripts/release.py) already packages it as `Data/MMDxShow.dll`. This is a matter of arranging the run-time directory after a direct build, not a DLL dependency that the original lacks.

The original x64 `Data/MMDxShow.dll` passed the `mmdxshow_protocol_test.exe` rebuilt in this round, with exit code 0; the same CTest item also passed with this project's DLL. The protocol test does not verify building a complete encoder graph / AVI output.

### Effect lag and effects missing in AVI

[callbacks.cpp](../third_party/mmeffect/src/mmeffect/callbacks.cpp) updates the time, cached transforms and effect plan at the start of a frame and runs post-processing at the end of the scene according to the global effect switch.

`MmeHostPreRenderTargetCopy` / `MmeHostEndScene` in [mme_host.cpp](../third_party/mmeffect/src/mme_host.cpp) make sure that the end-of-scene effect callback runs before the readback and is not called twice in one frame. [capture_downsample.cpp](../src/render/capture_downsample.cpp) calls this bridge before reading back the recording surface.

The recording branch of [frame_scene.cpp](../src/render/frame_scene.cpp) still runs `mme::EndScene` and then skips debug geometry, gizmos and the screen overlay. This alone cannot explain why a particular sdPBR material / post-process disappears, nor does it prove full sdPBR480 compatibility. The actual differences in time input, render target switching, device reset and effect script execution can only be examined with the specific effect files and their dependencies, the assignment order, the export settings and preview / AVI results for the same frame. No such A/B comparison was made in this round.

### Playback after the AVI ends

`FinishAviRecord` in the current [late_ports.cpp](../src/app/late_ports.cpp) clears the playback state, calls stop and clears the frame-stepping playback state. The frame loop has a separate `recordPlaybackStartPending` branch that starts playback for recording; its existence alone does not show that playback always starts by mistake after an export. Normal completion / cancellation, the first and last frames, looping and the message sequence after completion need to be recorded. The reported behavior was not reproduced in this round.

### Black screen after repeated PMM loads

The current PMM load resets the scene and notifies MME at the end. Eviction from and registration in the object cache happen at the start of a frame. The timing of object replacement and resource release needs to be checked; "there is an object cache" cannot by itself be judged an error.

There is no PMM or effect resource that triggers the black screen yet, and images of repeated loads of the same scene have not been compared. The existing `mme_host_object_cache` test covers cache eviction of objects that disappeared and reuse of their IDs afterwards, which is not full verification of PMM reload / render target / effect recovery. `scene_reset` mainly covers the state and controls after a reset and does not detect a black screen.

## Results of the initial review (before the fixes)

- The x64 Release main program and the related C++ test targets below were rebuilt from the current source with VS2022 / CMake. The build completed, with existing warnings such as zero-length arrays and signed comparisons.
- The targeted CTest after the rebuild selected 19 items: **14 passed, 1 failed, 4 skipped**, in 8.88 seconds.
- Passed: `key_registrars`, `mmdxshow_protocol`, `pmm_display_group_save`, `pmm_playback_options`, `model_ui_edit`, `model_ui_navigation`, `morph_navigation`, `mme_anime_timeline`, `mme_anime_recovery`, `mme_posteffect_message`, `mme_host_object_cache`, `gui_export_comparison`, `mme_initialization_test`, `embedded_mme_resources`.
- Failed: `scene_reset`. CTest reported `Exception: SegFault` without normal test output, and a separate rerun failed the same way after about 3.4 seconds. The crash stack has not been located. The scene reset check cannot be claimed as passed, nor can this crash be attributed directly to the occasional black screen in the feedback.
- Skipped: `mme_buffer_pass_gpu`, `mme_pass_readback_gpu`, `mme_assignment_graph_gpu`, `mme_snapshot_cache_gpu`. The log shows D3D9 HAL creation failures `0x8876086C` / `0x8876086A`, so this round has no valid GPU results for these four.
- `gui_export_comparison` is a Python test of the image comparison tool; it does not operate the original / the reimplementation to generate AVIs. `embedded_mme_resources` checks that the resources exist, not what the translations say.

The suggestion for the next steps is to fix the two located UI behavior errors and the Japanese resources first, then compare exports of the same frames and repeated loads of the complete reported scenes between the original and the reimplementation. The five items with unknown versions and missing assets should stay "to be reproduced" and should not be recorded as fixed or as faults shared by the original.

## Completed fixes and verification

On 2026-11-01, at the user's request, the confirmed differences above were fixed one after another. The implementation behind problems that had not been reproduced was not changed:

1. `MorphStep` filters by the actual category for `lane + 1` and no longer always for eyebrows. The original wrap-around in both directions, the return after one full circle, the unselected index and the early exit rule for the PMD base morph are kept.
2. Name click handling again makes the original's common `RebuildTimelineTrackPanel` call after the selection and before branching on the row type. Ordinary bones, morphs and the root bone refresh their color immediately; group headers keep the original's second refresh after switching. The color still comes from the theme configuration.
3. The Japanese MME menu and mapping dialog again have the original Japanese text. Further checking showed that the initial size of the mapping dialog template was `373 × 215` in the original and `388 × 244` in the reimplementation; the original size and font name were restored as well. The English branch and command IDs keep the original definitions.

Targeted verification:

- A category arrow case was added. It operates real Win32 controls through the production `CommandDispatch` and covers interleaved morphs of all four categories, wrapping at both ends, keeping the indices of the other categories, synchronization of combo box / slider / value, a single entry and the base morph boundary. The old implementation failed this case and the fixed one passes.
- A name refresh case was added. It runs the production click handling and panel rebuild and observes only the final drawing parameters. It covers Japanese and English names, custom theme colors, bones / morphs / the root bone, adding / removing with Shift, and bone group / morph group / display headers. It detected the missing refresh in the old implementation and passes with the common call restored. The header case checks the final drawing result and keeps the order of the original's two rebuilds.
- The embedded resource test was extended to check key text in the Japanese and English menus, the text of the Japanese mapping dialog and the original template size. It failed with the old Chinese resources and passes after the restoration.
- The x64 and x86 Release main programs and related targets all built. The targeted CTest **passed 8/8 with no skips** on each, in 10.21 and 11.43 seconds: `key_registrars`, `input_sequence`, `model_ui_edit`, `model_ui_navigation`, `bone_pick`, `model_viewport`, `morph_navigation`, `embedded_mme_resources`.
- The four `RT_MENU` resources were extracted directly from the new EXEs of both architectures and compared byte for byte with 101 / 107 / 109 / 110 of the original MMEffect v0.37 x64: all identical. The raw bytes of the log dialog 105 are identical. For the mapping dialog 108, all bytes are identical, including control positions, text, font and styles, once the private menu reference 50109 used for embedding in the EXE is normalized to the original's 109.

This shows that behavior and resources within the scope of these fixes again follow the original rules. It does not mean that MME as a whole, sdPBR480 or AVI output has passed end-to-end compatibility acceptance. The `scene_reset` crash, the unavailable GPU and the other feedback still to be reproduced from the initial review stay as recorded; this work neither fixed nor ruled out those problems.

## Issue #12 follow-up: the Japanese name field lacks the bone name

The second symptom added by the user is real: in the Japanese interface of v10.16, the area above the viewport shows only the model name after a bone is selected, while the English branch can show the model name and bone name. This is a separate drawing problem from "timeline names do not turn red when selected" above. The former is in `HandlePaletteChanged2`; for the latter, the name bitmap refresh was already restored in v10.16.

### Fix and verification

The Japanese branch again tests the selected index and uses the complete CP932 format string `%s\x81\x46%s`, showing "model name：bone name". With no bone selected it still shows only the model name. The space and half-width colon of the original English text, and the font size, position and playback status text of each language, are kept.

The `model_ui_navigation` regression was extended to run the production timeline click handling and `HandlePaletteChanged2` and to observe the output only at the final `DrawGlyph` entry. It covers CP932 model and bone names, switching between Japanese and English, switching bones, the fixed root bone, the state with nothing selected and an empty bone table, and the playback status text.

- With the case added, the unfixed x64 implementation failed three assertions for the Japanese bone name; the English and unselected states passed.
- After the fix, the x64 and x86 Release main programs and test targets all built. `model_ui_navigation` **passed 1/1 with no skips** on each, and the existing regression coverage for names turning red is kept.
- This additional fix is part of v10.17. The v10.16 files published earlier do not contain it.
