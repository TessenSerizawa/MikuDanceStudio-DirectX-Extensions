# プラグイン

MikuDanceStudio 専用のプラグイン（DLL）を読み込む仕組みです。DX9 / DX11 / DX12 のどれでも動作します。

* 開発者向けドキュメント：[mds_plugin.h](../include/mikudancestudio/plugin/mds_plugin.h)
* 付属のソース：[ダークモード化](../plugins/mm_jd/README.md)、[MCP](../plugins/mds_mcp/README.md)（どちらも別にビルドします）

## 使い方

1. `MikuDanceStudio-DirectX-Extensions.exe` と同じ場所の `plugins` フォルダーに DLL を置きます。
   `plugins\名前.dll` か `plugins\名前\名前.dll` のどちらかに配置してください。
2. 起動すると読み込まれ、メニューの「プラグイン」にそのプラグインの項目が並びます。

   起動中に DLL を置いたときは、「プラグイン → フォルダーを再検索」を選びます。

| メニュー | 内容 |
|---|---|
| 有効 / 無効の切り替え | 選択ごとに切り替え |
| フォルダーを再検索 | 新規配置の DLL を読み込む |
| プラグインのフォルダーを開く | `plugins` を開く（なければ作る） |
| ログを開く | `Data\plugins.log` |

注：入手元を信頼できるものだけを入れてください。

### 起動しなくなったとき

* プラグインの読み込み中に終了した場合は、次の起動でそのプラグインを自動で無効にします。
* `MikuDanceStudio-DirectX-Extensions.exe --no-plugins` で、プラグインを読み込まずに起動できます
  （環境変数 `MIKUDANCESTUDIO_NO_PLUGINS=1` でも同じです）。
* 動作中のプラグインで異常が起きた場合は、そのプラグインだけを強制終了します。念のため、作業内容は別の名前で保存してください。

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

上のコードを `my_plugin.cpp` として UTF-8 で保存し、同じフォルダーに次の `CMakeLists.txt` を置きます。
`include` の場所はこのソースを置いた場所に合わせてください。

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

### 注意事項

* 呼び出しはすべて本体のメインスレッドで行われます。本体の関数もメインスレッドから呼びます
  （ほかのスレッドから呼べるのは `log` と `post` だけです。結果を本体に渡すときは `post` を使います）。
* 文字列は UTF-16 です。ボーン名とモーフ名は本体が 20 バイト（Shift-JIS）で持つので、超える場合は破棄されます。
  番号は `find_bone` / `find_morph` で調べ、以後は番号で指定します。
* 戻り値は 0 以上が成功、負の値が `MDS_E_*` です。
* `unload` では、自分で作ったスレッドとウィンドウを必ず終了させてください。`unload` から戻ると DLL が解放されます。
  本体の終了時には、本体のウィンドウはすでに消去されています。

### できること

| 分類 | 関数・呼び出し |
|---|---|
| メニュー | `add_command` `set_command` → `command` |
| 時間 | `current_frame` `set_current_frame` `is_playing`、毎フレームの `idle` |
| モデル | `models` `selected_model` `model_info` `bone_info` `morph_info` |
| ポーズ | `bone_pose` `bone_matrix` `set_bone_poses` `set_morph_value` |
| キー | ボーン・モーフ・カメラの読み書きと削除（`bone_keys` `set_bone_keys` `delete_bone_keys` など） |
| 描画 | `render` に `IDirect3DDevice9*` が渡る |
| ファイル（API 2） | `open_file` `new_project` `modified` |
| エフェクト（API 2） | `set_effect` `effect_info` `reload_effects` `effect_log`、割り当て画面のタブごとの `effect_tab` `tab_effect` `set_tab_effect` |
| エフェクトの検証（API 2） | `check_effect` `describe_effect` `read_texture` `redraw` |
| 照明（API 2） | `light` `set_light`（キーには登録しない） |
| 再生・視点・画像（API 2） | `play` `view` `set_view` `save_picture` `saving_picture` |
| アクセサリー（API 2） | `accessories` `accessory_info` `accessory_state` `set_accessory_state` |
| 通知 | `event`：フレームの変更、再生の開始と停止、モデルの増減、選択の変更、言語の変更 |

照明・セルフ影・重力・アクセサリー・表示 / IK のキーは、まだ呼び出せません（解析中）。

### キーの編集

* 1 回の `set_bone_keys` が「元に戻す」1 回分になります。キーはまとめて渡してください。
  モーフとカメラのキーは元に戻せません（本体の操作でも同じです）。
* 先にすべてのキーを確かめ、1 つでも誤りがあれば何も書かずにエラーを返します。
* 再生中と録画中は `MDS_E_BUSY` を返します。
* 捩りボーンのように軸が決まっているボーンの回転は、本体での登録と同じく軸に合わせて直されます。

### 描画

* `render` は、画面では最後（操作用の表示の後）に、動画・画像の出力では縮小の前に呼ばれます。
  出力に写したくないときは、`recording` が 1 なら何もしないようにします。
* 呼ばれた時点の描画の設定は決まっていません。使うものはすべて指定してください。終わった後は本体が元に戻します。
  描画先（レンダーターゲット）は変えないでください。
* DX11 / DX12 では `IDirect3DDevice9` の動作を本体が再現しています（[制限](DX11_DX12_PORTING.md)）。
* `D3DPOOL_DEFAULT` のリソースは `device_lost` で解放し、`device_reset` で作り直します。

### API のバージョン

`MDS_PLUGIN_API` は、本体とプラグインがやり取りする構造体に項目が増えるたびに 1 ずつ増えます。構造体は末尾にだけ追加するので、
古いプラグインは新しい本体でもそのまま動きます。新しいプラグインを古い本体に入れると、読み込まずに理由を表示します。

## テスト

`ctest -R plugin` で次の 2 つを実行します。

* `plugin_host`：実際の DLL で、読み込み、メニュー、無効化、異常時の切り離しを確かめます。
* `plugin_scene`：キーの読み書き、削除、元に戻す、誤った引数を、本体の登録処理を使って確かめます。
