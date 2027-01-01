# MCP プラグイン

Claude などの MCP クライアントから、本体を操作して画面を確認するためのプラグインです。
ファイルを開く、エフェクトを割り当てる、コンパイルエラーを読む、描画結果を撮る、といった確認を実機の GPU で行えます。
開発用です。普段の利用には要りません。

* `mds_mcp.dll`：本体に読み込まれるプラグイン
* `server.py`：MCP サーバー（Python 3.9 以降。追加のパッケージは不要）

本体は v1.10 より新しいもの（プラグイン API 2）が必要です。

## ビルドと配置

本体を終了してから実行します。

```powershell
cd C:\Users\donim\MikuDanceStudio-DirectX-Extensions\plugins\mds_mcp
cmake -S . -B build -A x64 -DMDS_PLUGINS_DIR="../../out/ci/build/Release/plugins"
cmake --build build --config Release
```

`MDS_PLUGINS_DIR` には、使う本体の `plugins` フォルダーを指定します。

## MCP クライアントへの登録

Claude デスクトップアプリには、次のコマンドで登録します。ほかの登録は残り、元の設定は `.bak` に控えます。

```powershell
python C:\Users\donim\MikuDanceStudio-DirectX-Extensions\out\ci\build\Release\plugins\mds_mcp\register.py
```

アプリをタスクトレイからも終了し、もう一度起動すると有効になります。
ほかの MCP クライアントには、`python` で `server.py` を起動する設定を追加します。

`server.py` は 2 つ上のフォルダーの EXE を起動します。別の EXE を使うときは、環境変数 `MDS_EXE` に場所を指定します。

## 操作の許可

初期状態では、外部からの操作を受け付けません。次のどちらかで有効になります。

* メニューの「プラグイン → MCP → この PC からの操作を受け付ける」をオンにする（次の起動でも有効）
* MCP の `app_start` で本体を起動する（その起動の間だけ有効）

接続は名前付きパイプで行い、本体を起動した Windows ユーザーと同じユーザーのプログラムだけが使えます。ネットワークからは接続できません。

## ツール

| ツール | 内容 |
|---|---|
| `app_start` `app_close` | 起動（DX9 / DX11 / DX12 を選べる）と終了 |
| `app_status` | 描画方式、フレーム、モデル、アクセサリー、エフェクトの状態 |
| `app_logs` | 本体のログと、最近のクラッシュダンプの一覧（本体が動いていなくても読める） |
| `open_file` `new_project` | ファイルを開く（ドロップと同じ）、新規作成 |
| `set_effect` `reload_effects` `effect_log` | エフェクトの割り当て、再読み込み、コンパイルエラーの取得 |
| `render_picture` | 画像出力と同じ描画結果を撮る |
| `capture_window` | パネルやダイアログを含む画面を撮る |
| `set_frame` `set_view` `play` | フレームと視点の移動、再生とフレームレートの計測 |
| `list_names` `set_bone` `set_morph` | ボーンとモーフ |
| `menu` `dialogs` `press` | メニューの実行、ダイアログの確認とボタン操作 |

* 保存していない変更があるときは、`discard_changes` を指定しない限り、プロジェクトを開く操作を断ります。
* モデルを開いたときの「モデル情報」は OK で閉じ、その文章をツールの結果として返します。
* `capture_window` で描画部分が黒くなるときは、`screen` を指定します。本体を一時的に前面に出し、画面から写し取ります。
