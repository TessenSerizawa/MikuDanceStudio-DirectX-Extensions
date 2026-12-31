# res/：リソースのフォルダー

[中文](README.md) | [English](README.en.md) | 日本語

このフォルダーには、本体の Win32 リソースがあります。内蔵 MME のリソースは [MMEffect](../third_party/mmeffect/README.ja.md) を参照してください。リソースは
`scripts/gen_resources.py` で COFF 形式の `.res` にまとめます（`gen_resources.res` は x86 用、
`gen_resources_x64.res` は x64 用で、違いは manifest だけです）。`.res` はリポジトリにコミットしておき、CMake がそのままリンカーに渡して
`MikuDanceStudio.exe` に埋め込みます。実行時は `FindResource` / `LoadMenu` / `LoadBitmap` などで読み込みます。

## 素材の出どころ

以下の素材はすべて**動作レベルの移植**プロジェクトの一部で、オリジナルの MikuMikuDance v9.32
の実行ファイルの `.rsrc` セクションから取り出したものです（素材のバイト列は元のままです。テンプレートのリソースは `.rc` のソースとして
保持し、rc.exe でコンパイルすると同じバイト列に戻ります）。これらは今も原作者の著作物であり、
このプロジェクトは所有権を主張しません。配布する前に、必要な許諾を得ていることを確かめるか、自作の素材に置き換えてください。

オリジナルの素材は、プロジェクト独自のコードの [MIT ライセンス](../LICENSE) の対象外です。
オリジナルの readme にある許諾と免責事項の原文は
[licenses/MikuMikuDance.txt](../licenses/MikuMikuDance.txt) にあります。

## フォルダーの構成

```
assets/     元の形式の素材（人が読んで編集でき、埋め込むと同じバイト列に戻る）
templates/  テンプレートの .rc ソース（dialogs.rc / menus.rc。gen で rc.exe がコンパイルして埋め込む）
gen_resources*.res   生成物（コミット済み。スクリプトでいつでも作り直せる）
mmd_manifest*.xml    RT_MANIFEST のソース（x86 / x64 に 1 つずつ）
```

## assets/（元の形式、21 個のリソース）

| ファイル | リソース ID | 用途 |
|---|---|---|
| `sidebar_icon_sheet.bmp` | BITMAP 101 | フレームパネルの 11×11 の行アイコン（ボーン / 表情 / IK の切り替え、5 列のマスク） |
| `playing_indicator.bmp` | BITMAP 119 | 「再生中」の表示（49×24 で転送） |
| `hud_sprites.png` | PNG 102 | ビューポートの HUD のスプライト集（カメラ / ボーンのアイコンなど） |
| `toon00.png` … `toon10.png` | PNG 103–113 | 内蔵のトゥーンのグラデーション。`data/toonNN.bmp` がないときに使う |
| `accessory_helper.png` | PNG 114 | アクセサリの配置を補助するテクスチャ |
| `app.ico` | GROUP_ICON 100 + ICON 1–6 | アプリケーションのアイコン（128/64/48/32/24/16 の 6 段階） |
| `axis.x` | XFILE 115 | 座標軸のギズモの DirectX テキスト形式メッシュ |
| `skin_effect_sm2.fx` | RCDATA 117 | Shader Model 2 のスキニング用シェーダー（HLSL ソース） |
| `skin_effect_sm3.fx` | RCDATA 118 | Shader Model 3 のスキニング用シェーダー（HLSL ソース） |

形式の復元は、どれも情報が失われない等価な変換です。`python scripts/gen_resources.py verify` で、
作り直した `.res` が最初に取り出した結果とバイト単位で一致することを確かめられます。

- PNG / X / .fx / .xml：バイト列は元のままです（取り出したときに拡張子だけが間違っていました）
- BMP：`RT_BITMAP` はヘッダーのない DIB なので、ディスク上のファイルは DIB に 14 バイトの `BITMAPFILEHEADER` を付けたものです
- ICO：`RT_ICON` の各サイズの画像と `RT_GROUP_ICON` のディレクトリ項目から、複数サイズの `.ico` を損失なく組み立てられます

## templates/（.rc ソース、50 個のテンプレート）

`dialog/dialogs.rc`（48 個の `DIALOGEX`、ID 600–817）と `menu/menus.rc`
（`SAMPLE02` / `SAMPLE02E`）が、テンプレートのリソースの**唯一のソース**です。スタイル、
ID、クラス、文字、フォント、座標が入っています。`.bin` のテンプレートは別に残していません。

`gen_resources.py` は gen / verify のときに、この 2 つの `.rc` を rc.exe（Windows SDK。`RC_EXE` で
パスを指定できます）でコンパイルし、できたテンプレートを元の `.rsrc` のレコード順に `.res` へ埋め込みます。
rc.exe（10.0.19041 / 10.0.26100 の両方で検証）が出力するテンプレートは、50 個すべてがオリジナルと**バイト単位で
一致**します。`dialog_rc.py verify` は、この流れを別に確かめます（`.rc` のコンパイル結果と、
コミット済みの `gen_resources.res` に埋め込まれたテンプレートが一致するか）。

> 以前の「`.rc` からの再生成では情報が失われる（コントロールのフラグが違う）」という結論は、短縮形の文が原因でした。
> `EDITTEXT` / `PUSHBUTTON` などの文には、rc.exe が外せない既定のスタイルを暗黙に
> OR で加えます。汎用の `CONTROL` と数値のスタイルは、何も正規化されません。この 2 つの
> ファイルを編集するときは、必ずこの形の文を使ってください。

ダイアログやメニューを変更する手順は、`.rc` を編集 → `gen_resources.py gen`（`.res` を
作り直す）→ `dialog_rc.py verify` が通ることを確認 → `.rc` と `.res` を一緒にコミット、です。

## 作り直し

```sh
python scripts/gen_resources.py gen   # Rebuild gen_resources*.res (requires rc.exe)
python scripts/gen_resources.py verify # Verify byte-for-byte equality with the checked-in version
python scripts/dialog_rc.py verify    # .rc compilation output == templates in the reference .res
```
