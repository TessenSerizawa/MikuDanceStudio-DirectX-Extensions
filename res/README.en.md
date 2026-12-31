# res/: resource directory

[中文](README.md) | English | [日本語](README.ja.md)

This directory holds the Win32 resources of the host; for the resources of the built-in MME see [MMEffect](../third_party/mmeffect/README.en.md).
`scripts/gen_resources.py` packs the resources into COFF `.res` files (`gen_resources.res` for x86 and
`gen_resources_x64.res` for x64; only the manifest differs). They are checked in, and CMake passes them directly to the linker, which embeds them in
`MikuDanceStudio.exe`. At run time they are loaded with `FindResource` / `LoadMenu` / `LoadBitmap` and so on.

## Origin of the assets

All of the assets below are part of a **behavior-level port** and were extracted from the `.rsrc` section of the original
MikuMikuDance v9.32 executable (the asset bytes are kept as they are; template resources are now held as `.rc` source,
which rc.exe compiles back to the same bytes). They remain copyrighted works of their original author, and
this project claims no ownership of them. Before distributing them, make sure that you have the necessary permission, or replace them with assets of your own.

These original assets are not covered by the [MIT license](../LICENSE) of the project's own code.
The permission statement and disclaimer from the original readme are preserved verbatim in
[licenses/MikuMikuDance.txt](../licenses/MikuMikuDance.txt).

## Directory layout

```
assets/     Assets in native formats (readable and editable; embedding restores the same bytes)
templates/  Template .rc sources (dialogs.rc / menus.rc, compiled by rc.exe and embedded by gen)
gen_resources*.res   Generated output (checked in; the script can rebuild it at any time)
mmd_manifest*.xml    RT_MANIFEST sources (one each for x86 / x64)
```

## assets/ (native formats, 21 leaf resources)

| File | Resource ID | Purpose |
|---|---|---|
| `sidebar_icon_sheet.bmp` | BITMAP 101 | 11×11 row icons of the frame panel (bone / morph / IK switches, five-column mask) |
| `playing_indicator.bmp` | BITMAP 119 | "再生中" (playing) status badge (49×24 blit) |
| `hud_sprites.png` | PNG 102 | Sprite sheet of the viewport HUD (camera / bone icons and so on) |
| `toon00.png` … `toon10.png` | PNG 103–113 | Embedded toon ramps; the fallback when `data/toonNN.bmp` is missing |
| `accessory_helper.png` | PNG 114 | Helper texture for placing accessories |
| `app.ico` | GROUP_ICON 100 + ICON 1–6 | Application icon (six sizes: 128/64/48/32/24/16) |
| `axis.x` | XFILE 115 | DirectX text mesh of the coordinate axis gizmo |
| `skin_effect_sm2.fx` | RCDATA 117 | Shader Model 2 skinning shader (HLSL source) |
| `skin_effect_sm3.fx` | RCDATA 118 | Shader Model 3 skinning shader (HLSL source) |

All of the formats are restored by lossless, equivalent conversions. `python scripts/gen_resources.py verify` can prove
that the repacked `.res` matches the original extraction byte for byte:

- PNG / X / .fx / .xml: the bytes as they were (only the extension was wrong when extracted)
- BMP: `RT_BITMAP` is a bare DIB, so the file on disk is the DIB plus a 14-byte `BITMAPFILEHEADER`
- ICO: the images in `RT_ICON` and the directory entries in `RT_GROUP_ICON` can be joined back into a multi-size `.ico` without loss

## templates/ (.rc sources, 50 templates)

`dialog/dialogs.rc` (48 `DIALOGEX`, IDs 600–817) and `menu/menus.rc`
(`SAMPLE02` / `SAMPLE02E`) are the **only source form** of the template resources. They contain styles,
IDs, classes, text, fonts and coordinates; separate `.bin` templates are no longer kept.

For gen / verify, `gen_resources.py` compiles these two `.rc` files with rc.exe (Windows SDK; `RC_EXE` can
override the path) and embeds the resulting templates into the `.res` in the original `.rsrc` record order.
The template bytes emitted by rc.exe (verified with both 10.0.19041 and 10.0.26100) match the original **byte for
byte**, 50/50. `dialog_rc.py verify` checks this chain independently (the `.rc` compilation output == the templates
embedded in the checked-in `gen_resources.res`, which serves as the byte reference).

> The earlier conclusion that re-rendering the `.rc` was lossy (different control flags) was caused by shorthand statements:
> for statements such as `EDITTEXT` / `PUSHBUTTON`, rc.exe ORs in implicit default
> styles that cannot be removed. The generic `CONTROL` with numeric styles is not normalized in any way, and it is
> the statement form that must be kept when editing these two files.

To change a dialog or menu: edit the `.rc` → `gen_resources.py gen` (rebuilds the
`.res`) → get `dialog_rc.py verify` to pass → commit the `.rc` and `.res` together.

## Regenerating

```sh
python scripts/gen_resources.py gen   # Rebuild gen_resources*.res (requires rc.exe)
python scripts/gen_resources.py verify # Verify byte-for-byte equality with the checked-in version
python scripts/dialog_rc.py verify    # .rc compilation output == templates in the reference .res
```
