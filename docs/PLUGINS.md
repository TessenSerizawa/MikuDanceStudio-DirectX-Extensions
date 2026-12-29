# プラグイン

MikuDanceStudio 専用のプラグイン（DLL）を読み込む仕組みです。DX9 / DX11 / DX12 のどれでも同じように動きます。

* 使う人は「[使い方](#使い方)」だけ読めば足ります。
* 作る人向けの定義は [mds_plugin.h](../include/mikudancestudio/plugin/mds_plugin.h) の 1 ファイルです（C 言語、標準ヘッダーだけを使用）。

## MMD 用プラグインとの違い

原版 MMD 用のプラグイン（MMDPlugin で読み込むもの、`d3d9.dll` や `dsound.dll` を差し替えるもの）の多くは、
MMD 本体のメモリの配置に依存しているので、そのままでは動きません。`plugins` フォルダーに入れても、
コードを実行せずに「MikuDanceStudio 用のプラグインではありません」と表示します。
使うには、この文書の窓口に合わせて作り直す必要があります。

## 使い方

1. `MikuDanceStudio-DirectX-Extensions.exe` と同じ場所の `plugins` フォルダーに DLL を置きます。
   `plugins\名前.dll` か `plugins\名前\名前.dll` のどちらかです。
2. 起動すると読み込まれ、メニューの「プラグイン」にそのプラグインの項目が並びます。
   起動中に置いたときは「プラグイン → フォルダーを再検索」を選びます。

| メニュー | 内容 |
|---|---|
| 有効 / 無効の切り替え | 選ぶたびに切り替わる。無効にすると DLL も解放され、次回も無効のまま。読み込めなかった理由もここに出る |
| フォルダーを再検索 | 新しく置いた DLL を読み込む |
| プラグインのフォルダーを開く | `plugins` を開く（なければ作る） |
| ログを開く | `Data\plugins.log` |

**プラグインは本体と同じ権限で動く、普通のプログラムです。** 入手元を信頼できるものだけを入れてください。

### 起動しなくなったとき

* プラグインの読み込み中に終了した場合は、次の起動でそのプラグインを自動で無効にします。
* `MikuDanceStudio-DirectX-Extensions.exe --no-plugins` で、プラグインを読み込まずに起動できます
  （環境変数 `MIKUDANCESTUDIO_NO_PLUGINS=1` でも同じ）。
* 動作中のプラグインで異常が起きた場合は、そのプラグインだけを止めて本体は続けます。ただし、メモリを壊している
  可能性は残るので、作業内容は別の名前で保存してください。

設定は `Data\Plugins.ini` に保存します。

## 作り方

`MdsPluginMain` を 1 つエクスポートする DLL を、本体と同じ 64bit（または 32bit）で作ります。

```cpp
#include <Windows.h>
#include "mikudancestudio/plugin/mds_plugin.h"

static const MdsHost* host;

static void MDS_CALL OnCommand(void*, int32_t command) {
    MdsModelInfo model = {sizeof(model)};
    const int slot = host->selected_model(host);
    if (slot >= 0 && host->model_info(host, slot, &model) == MDS_OK)
        MessageBoxW((HWND)host->window(host), model.path, model.name, MB_OK);
}

MDS_PLUGIN_EXPORT int MDS_CALL MdsPluginMain(const MdsHost* h, MdsPlugin* plugin) {
    if (h->api < MDS_PLUGIN_API)
        return 0; // 本体が古い
    host = h;
    plugin->api = MDS_PLUGIN_API;
    plugin->name = L"はじめてのプラグイン";
    plugin->command = OnCommand;
    host->add_command(host, 1, L"モデルの場所を表示");
    return 1;
}
```

上のコードを `my_plugin.cpp` として UTF-8 で保存し、同じフォルダーに次の `CMakeLists.txt` を置きます
（`include` の場所は、このソースを置いた場所に合わせる）。

```cmake
cmake_minimum_required(VERSION 3.20)
project(my_plugin CXX)
add_library(my_plugin SHARED my_plugin.cpp)
target_include_directories(my_plugin PRIVATE "C:/MikuDanceStudio/include")
target_compile_features(my_plugin PRIVATE cxx_std_17)
target_compile_options(my_plugin PRIVATE /utf-8)
```

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release
```

できた `build\Release\my_plugin.dll` を `plugins` フォルダーに置きます。

作り直すときは「有効 / 無効の切り替え」で無効にすると、本体を起動したまま DLL を上書きできます。

### 約束事

* 呼び出しはすべて本体のメインスレッドで行われる。本体の関数もメインスレッドから呼ぶ
  （ほかのスレッドから呼べるのは `log` と `post` だけ。結果を本体に渡すときは `post` を使う）。
* 文字列は UTF-16。ボーン名とモーフ名は、本体が 20 バイト（Shift-JIS）で持つので、長い名前は途中で切れている。
  番号は `find_bone` / `find_morph` で調べ、以後は番号で指定する。
* 戻り値は 0 以上が成功、負の値が `MDS_E_*`。
* `unload` では、自分で作ったスレッドとウィンドウを必ず片付ける。戻った後に DLL が解放される。
  終了時は、本体のウィンドウがすでになくなっている。

### できること

| 分類 | 関数・呼び出し |
|---|---|
| メニュー | `add_command` `set_command` → `command` |
| 時間 | `current_frame` `set_current_frame` `is_playing`、毎フレームの `idle` |
| モデル | `models` `selected_model` `model_info` `bone_info` `morph_info` |
| ポーズ | `bone_pose` `bone_matrix` `set_bone_poses` `set_morph_value` |
| キー | ボーン・モーフ・カメラの読み書きと削除（`bone_keys` `set_bone_keys` `delete_bone_keys` など） |
| 描画 | `render` に `IDirect3DDevice9*` が渡る |
| 通知 | `event`：フレームの変更、再生の開始と停止、モデルの増減、選択の変更、言語の変更 |

照明・セルフ影・重力・アクセサリー・表示 / IK のキーと、モデルやモーションのファイルの読み込みは、まだ窓口がない。

### キーの編集

* 1 回の `set_bone_keys` が「元に戻す」1 回分になる。まとめて渡すこと。
  モーフとカメラのキーは元に戻せない（本体の操作でも同じ）。
* 先にすべてのキーを確かめ、1 つでも誤りがあれば何も書かずにエラーを返す。
* 再生中と録画中は `MDS_E_BUSY` を返す。
* 捩りボーンのように軸が決まっているボーンは、本体での登録と同じく、軸に合わせて回転が直される。

### 描画

* `render` は、画面では最後（操作用の表示の後）に、動画・画像の出力では縮小の前に呼ばれる。
  出力に写したくないときは、`recording` が 1 なら何もしない。
* 呼ばれた時点の描画の設定は決まっていない。使うものはすべて指定する。終わった後は本体が元に戻す。
  描画先（レンダーターゲット）は変えない。
* DX11 / DX12 では、`IDirect3DDevice9` の動作を本体が再現している（[制限](DX11_DX12_PORTING.md)）。
* `D3DPOOL_DEFAULT` のリソースは `device_lost` で解放し、`device_reset` で作り直す。

### 版

`MDS_PLUGIN_API` は、窓口が増えるたびに 1 ずつ増える。構造体は末尾にだけ追加するので、
古いプラグインは新しい本体でもそのまま動く。新しいプラグインを古い本体に入れると、読み込まずに理由を表示する。

## テスト

`ctest -R plugin` で 2 本を実行する。

* `plugin_host`：実際の DLL で、読み込み、メニュー、無効化、異常時の切り離しを確かめる。
* `plugin_scene`：キーの読み書き、削除、元に戻す、誤った引数を、本体の登録処理を使って確かめる。
