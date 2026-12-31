# ダークモード化プラグイン（MikuDanceStudio 版）

MikuDanceStudio DirectX Extensions の画面をダークモードにし、タイトルバーとメニューバーを 1 本にまとめる（スリムバー）プラグインです。
蛇色（hebiiro）さんの [mm_jd](https://github.com/hebiiro/mm_jd) r5 を移植しました。MMDPlugin は要りません。

## ビルド

Visual Studio の C++ と CMake を使います。本体とは別にビルドします。

```powershell
cd plugins\mm_jd
cmake -S . -B build -A x64
cmake --build build --config Release
```

`build\mm_jd` に、DLL と `assets` がまとまります。32bit 版の本体で使うときは `-A Win32` にします。

## 使い方

1. 本体の EXE と同じ場所の `plugins` フォルダーに、`build\mm_jd` をフォルダーごとコピーします。
2. 本体を起動します。設定は「プラグイン → ダークモード化 → 設定...」で変えられます。

設定は `plugins\mm_jd\config` に保存されます。配色は、その中の `style.conf` と `custom_color.conf` で変えられます。
設定項目と配色ファイルの書き方は [mm_jd の説明](https://github.com/hebiiro/mm_jd#readme)と同じです。

本体を起動したまま「有効 / 無効の切り替え」で元の表示に戻せます。ただし、DLL は本体を終了するまで解放されません。
DLL を入れ替えるときは、本体を終了してください。

## mm_jd から変えたところ

- MMDPlugin の代わりに、MikuDanceStudio のプラグイン API（`mds_plugin.h`）を使います。
- 本体はプラグインより先にウィンドウを作るため、作成済みのウィンドウにも配色を適用します。
- 本体を起動したまま無効と有効を切り替えられます。
- シーンの追加などでメニューバーの項目が増減したとき、スリムバーの配置を更新します。
- Detours はソースからビルドします。

## 制限

- 色が変わるのはメインスレッドのウィンドウだけです。
- タイムラインの行の色など、本体が自分の配色で描く部分は変わりません。
- 設定画面は日本語だけです。

## ライセンス

MIT License です。移植元の著作権表示は [LICENSE](LICENSE)、使用しているライブラリは [CREDITS.md](CREDITS.md) を参照してください。
