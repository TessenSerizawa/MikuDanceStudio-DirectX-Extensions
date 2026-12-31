# DX11 / DX12 対応

描画コードは `IDirect3DDevice9` を 500 か所以上で直接呼び、内蔵 MMEffect（約 1 MB）は
`ID3DXEffect` を前提にしています。

```text
 model_renderers / accessory / sprite_overlay / MMEffect / D3DX（無改変）
                 │ IDirect3D9 / IDirect3DDevice9
   ┌─────────────┼───────────────────────────┬──────────────────────────┐
   │ dx9         │ 9on12                     │ dx11 / dx12（ネイティブ）  │
   │ d3d9.dll    │ D3D9On12（Windows 標準）  │ src/d3d9rhi → src/rhi      │
   └─────────────┴───────────────────────────┴──────────────────────────┘
```

| 項目 | 内容 |
|---|---|
| `src/rhi/` | DX11 / DX12 バックエンド。D3D9 と同じ概念（c レジスタ定数、スロット単位のテクスチャ・サンプラ、D3D9 列挙値のステート）を持つ即時モード API |
| `src/d3d9rhi/sm3_translator.*` | D3D9 シェーダバイトコード（vs_1_1〜3_0、ps_2_0〜3_0）→ HLSL → SM5。D3DX エフェクトや `D3DXCompileShader` の出力をそのまま受け付ける |
| `src/d3d9rhi/ffp.*` | 固定機能パイプライン（変換・ライト 8 灯・マテリアル・色ソース・テクスチャ座標生成と行列・ステージ演算・アルファテスト）をキー化して HLSL 生成 |
| `src/d3d9rhi/d3d9rhi_*.cpp` | `IDirect3D9` / `IDirect3DDevice9` と全リソース（テクスチャ・サーフェス・VB/IB・頂点宣言・シェーダ・クエリ・ステートブロック）、`Present`・`Reset`・`StretchRect`・`GetRenderTargetData`・`GetDC` |
| `src/effect/` | `.fx` の解析とエフェクト実行系 `FxEffect`、SM6 エフェクト用の `ID3DXEffect` 実装 |

D3D9 と D3D10 以降の違いは変換層で吸収しています。

* 画素中心の半画素ずれ：頂点シェーダ出力に補正を入れます（`c276`）。変換済み頂点（XYZRHW）も同じ規則です。
* アルファテスト：ピクセルシェーダ末尾で `discard` します（`c277`）。
* 三角形ファン：インデックス付きリストに変換します。`DrawPrimitiveUP` 系は内部の動的バッファを経由します。
* L8 / A8 / A8L8 / 16 ビット形式 / R8G8B8：アップロード時に BGRA8 へ変換します。DXT1〜5 は BC1〜3 のまま使います。
* 深度バッファがレンダーターゲットより大きい場合（D3D9 は許しますが DX11/12 では使えません）：同サイズの代理深度を使います。
* 頂点宣言に無い入力を読む頂点シェーダ：既定値 (0,0,0,1) を与えます。

## 使い方

```text
MikuDanceStudio-DirectX-Extensions.exe --renderer=dx12 "C:\path\scene.pmm"   # コマンドライン（先頭のオプションのみ）
set MIKUDANCESTUDIO_RENDERER=dx11                           # 環境変数
Data\Renderer.ini   [Renderer] Backend=dx12                 # EXE 隣の設定ファイル
```

| 値 | 動作 |
|---|---|
| `dx9`（既定） | 従来どおり d3d9.dll |
| `dx11` | ネイティブ Direct3D 11（失敗時 DX9） |
| `dx12` | ネイティブ Direct3D 12（失敗時 D3D9On12 → DX9） |
| `9on12` | D3D9On12 を明示 |

タイトルバーに `[DX12]` `[DX11]` `[DX12 (D3D9On12)]`、代替した場合は `[DX12 -> DX9]` のように表示します。
メニューの「ファイル → 描画API」でも DirectX 9 / 11 / 12 を選べます。選んだ内容は `Data\Renderer.ini` に保存し、
再起動で反映します。コマンドラインと環境変数の指定がこの設定より優先されます。

### GPU の選択

「ファイル → GPU」で描画に使う GPU を選べます（`Data\Renderer.ini` の `[Renderer] Gpu`、再起動で反映）。

| 値 | 内容 |
|---|---|
| `auto`（既定） | Windows の既定（「設定 → ディスプレイ → グラフィック」の指定に従う） |
| `high` | 高パフォーマンス GPU（ノートPCなら通常は外付け GPU） |
| `low` | 省電力 GPU（通常は CPU 内蔵 GPU） |
| `pci:VVVV:DDDD:SSSSSSSS` | メニューに一覧表示される GPU を個別に指定（PCI のベンダー / デバイス / サブシステム ID） |

環境変数 `MIKUDANCESTUDIO_GPU` に同じ値を入れると、設定ファイルより優先されます。
DX11 / DX12 / D3D9On12 は選んだ GPU で動きます。DX9 は Direct3D 9 がその GPU を列挙した場合だけ
切り替わり、列挙されない場合（外付け GPU が画面に接続されていないノートPCなど）は既定のアダプタ
（Windows のグラフィック設定）に従います。指定した GPU が見つからないときは `auto` として動作します。
選んだ GPU 名はタイトルバーに表示されます。

### 描画設定

「ファイル → 描画設定」で次の項目を変えられます（`Data\Renderer.ini` の `[Renderer]`）。

| 項目 | キー | 反映 |
|---|---|---|
| アンチエイリアス（自動=最大 / オフ / 2x / 4x / 8x） | `MSAA=auto\|0\|2\|4\|8` | 再起動 |
| 垂直同期 | `VSync=0\|1` | 再起動 |
| フレームレート上限（なし / 30 / 60 / 120 / 144） | `FrameLimit=0\|30\|...` | すぐ |
| シェーダキャッシュを使う | `ShaderCache=1\|0` | 再起動 |
| シェーダキャッシュを削除 | — | すぐ（`%LOCALAPPDATA%\MikuDanceStudio\ShaderCache` の `*.bin` を削除） |
| 不具合調査用ログを出力 | `Log=0\|1` | 再起動（`MIKUDANCESTUDIO_RHI_LOG=1` と同じ） |
| DirectX 検証レイヤー | `Debug=0\|1` | 再起動（`MIKUDANCESTUDIO_RHI_DEBUG=1` と同じ。非常に重い） |
| 出力形式（DX11/DX12）：8bit / 10bit / HDR (scRGB) | `Output=8\|10\|hdr` | 再起動 |
| HDR の白：100 / 200 / 300 nits | `HdrNits=100\|200\|300` | 再起動 |
| 輪郭線の途切れを防ぐ（平滑法線） | `SmoothOutline=0\|1`（初期値 0） | すぐ |
| モデルの変形を GPU で計算 (DX11/DX12) | `GpuSkinning=0\|1`（初期値 0） | すぐ |
| モデル・アクセサリの描画順... | `SceneOrderAuto=0\|1`（追加時の自動配置、初期値 1） | すぐ |
| 連凧を防ぐ | `ParticleGuard=0\|1`（初期値 1） | すぐ |
| 選択モデルの透明材質の描画順... | モデルの隣の `.draworder` | すぐ |
| RenderDoc を起動時に読み込む | `RenderDoc=0\|1` | 再起動 |
| RenderDoc で 1 フレーム取り込む / 最新の取り込みを開く | — | すぐ |
| パスごとの GPU 処理時間... | — | すぐ（DX11 / DX12） |
| 描画情報 | — | 使用中の API / GPU / 機能レベル / SM / SM5・SM6 エフェクトの可否 / AA / 出力形式 / キャッシュ |

アンチエイリアス・垂直同期・フレームレート上限は DX9 / DX11 / DX12 のすべてで有効です。
垂直同期を ON にすると AVI 出力もリフレッシュレートで頭打ちになります（フレームレート上限は
AVI 出力中は自動的に無効になります）。環境変数が設定されている場合は環境変数が優先されます。

| 環境変数 | 内容 |
|---|---|
| `MIKUDANCESTUDIO_RHI_DEBUG=1` | DX11 / DX12 のデバッグレイヤーを有効化（Graphics Tools が必要）。CPU 負荷が大きく上がるので通常は使わない |
| `MIKUDANCESTUDIO_RHI_STATS=1` | 2 秒ごとの描画統計（描画数・転送量・読み戻し・シェーダーコンパイル）を `mikudancestudio_rhi.log` に出力 |
| `MIKUDANCESTUDIO_SHADER_CACHE=0` | シェーダー／PSO のディスクキャッシュを無効化 |
| `MIKUDANCESTUDIO_ASYNC_SHADERS=0` | DX9 シェーダーの先行コンパイル（作成時に別スレッドで開始）を無効化 |
| `MIKUDANCESTUDIO_CRASHDUMP=0` / `=full` | クラッシュダンプを出さない / 全メモリのダンプを出す |
| `MIKUDANCESTUDIO_RENDERDOC=1` | RenderDoc を読み込む（設定の `RenderDoc=1` と同じ） |

### 出力形式（10bit / HDR）

DX11 / DX12 で有効です（DX9 では常に 8bit です）。

* 10bit：スワップチェーンを `R10G10B10A2` にし、合成用のバックバッファを `RGBA16F` で持ちます。
  エフェクトの多段合成で生じる 8bit の段差（バンディング）が表示時に減ります。
* HDR (scRGB)：スワップチェーンを `RGBA16F` + scRGB 色空間にします。Windows の HDR 表示が
  オンのモニターで使います。MMD の画面（sRGB）はリニアに変換し、「HDR の白」の明るさで表示します
  （1.0 = 白 = 100/200/300 nits）。エフェクトが 1.0 を超える値を描いた場合、その分だけ明るく表示されます
  （バックバッファが `RGBA16F` のため）。
* トーンマップ（10bit / HDR）：「なし」は 1.0（HDR では白）を超える値をそのまま扱います
  （10bit では切り捨て、HDR ではモニターが表示できる範囲まで明るくします）。「ソフト」は白より明るい部分だけを
  なめらかに圧縮し、HDR ではモニターの最大輝度に、10bit では 1.0 に収めます。「ACES」は映画調の
  ACES フィルミックカーブです。最大輝度はモニターの報告値（不明なら 1000 nits）で、`Renderer.ini` の
  `HdrPeak=nits` で指定もできます。
* 画面を HDR (EXR) で保存：バックバッファを OpenEXR（half、非圧縮、リニア）で
  `Data\Captures\MikuDanceStudio_YYYYMMDD_HHMMSS.exr` に保存します。1.0 を超える値も残ります
  （8bit 出力のときは 0〜1 の範囲です）。DX11 / DX12 だけで使えます。
* AVI 出力・スクリーンショットは 8bit（D3D9 形式）に変換されます。10bit / HDR 出力でトーンマップを
  選んでいるときは、画面と同じ曲線（ソフト／ACES）を通してから 8bit にするので、録画が 1.0 で切れずに
  画面の見た目と揃います（「なし」のときは従来どおり 1.0 で切り捨てます）。

### テッセレーション

「描画設定 → 選択モデルのテッセレーション」で、モデルを選んで分割数（1～8、1 は分割なし）を指定します。
モデル全体の値と、材質ごとの値を指定できます。分割は Compute Shader で先に行い、通常描画・輪郭線・影・
MMEffect のすべてのパスが同じ分割後の頂点を使います。エフェクト側に HS / DS は要りません。

* 分割方法は PN triangles（法線に沿って丸める）か平面分割（形は変えず頂点だけ増やす）です。
* 設定はモデルファイルの隣の `<モデルファイル名>.tess` に保存し、読み込み時に自動で適用します。
  すべて 1 にするとファイルを削除します。DirectX 11 / 12 だけで有効です。

```
method=pn          # flat で平面分割
model=3            # 全材質の分割数
material.5=1       # 材質（Subset）番号ごとの指定
```

次の制限があります。

* 分割後の頂点は 500 万までです（超える指定は適用しません）。1 面は分割数の 2 乗に増えます。
* 穴の縁、法線が分かれている辺（ハードエッジ）、分割数が違う材質との境目は、隙間が出ないよう直線のままにします。
* 頂点番号をエフェクトへ渡す入力では、分割で増えた頂点に一番近い元の角の番号が入ります。
* 本体やプラグインが CPU で頂点を読む処理は、分割前の頂点を参照します。

### 平滑法線の輪郭線

MMD 標準の輪郭線は頂点を法線の方向へ押し出して作ります。角や UV の境目で頂点が分かれていると、別々の方向へ
押し出されて線が途切れます。オンにすると、同じ位置の頂点を同じ方向へ押し出します。DX9 / DX11 / DX12 で使えます。

* 方向は初期ポーズで 1 回だけ計算し、CPU と GPU のどちらのスキニングでも、法線と同じボーンの重みで回転させます。
* 同じ位置にある頂点の法線を、面の角度を重みにして平均します。分かれていない頂点の法線は変えません。
* 表と裏の面が同じ位置に重なるところ（布など）では、表裏を別々に扱います。
* 同じ位置でもボーンの重みやエッジ倍率が違う頂点は、動いたときに離れることがあります。
* 変わるのは輪郭線だけで、陰影は変わりません。MMD と同じ見た目にするときはオフにします。
* モデルの `_SMOOTHNORMAL` も同じ法線になります（設定に関係なく使えます）。

### GPU スキニング

DX11 / DX12 で、モデルの変形（BDEF1 / BDEF2 / BDEF4 / SDEF）をコンピュートシェーダーで計算します。頂点、輪郭線、
`_SMOOTHNORMAL` を 1 回の実行で書き出し、影や MME の各パスも同じ結果を使います。ボーンの姿勢、物理演算、モーフの計算は CPU のままです。

* CPU の計算とは丸めが違うので、結果は完全には一致しません。テストでの差は 10 万分の 2 以内（相対値）です。
* `TANGENT0` `_PREVPOSITION` `_BONETANGENT` を使うエフェクト、テッセレーション、頂点を読み出すプラグインには CPU 側の頂点が必要です。
  これらを使っている間、そのモデルは自動で CPU の計算に戻ります。
* 対応しない頂点（QDEF など）を含むモデルは CPU で計算します。
* モデルごとに最初の 1 回だけ CPU の結果と比べ、違っていればそのモデルは CPU で計算します。
* 使い始めてすぐに異常終了すると、次の起動時にこの設定を自動でオフにします。
* 速くなるかどうかは頂点数と CPU / GPU の組み合わせによります。

### モデル・アクセサリの描画順

追加したモデル（PMD / PMX）とアクセサリ（.x）を、種類に応じた順番に自動で入れます。すでにあるものどうしの順番と、
読み込んだ PMM の順番は変えません。全体を並べ替えるには「描画設定 → モデル・アクセサリの描画順」で提案を確認して適用します。

1. 空・背景：非常に大きいもの、名前に sky・空などを含む大きいもの
2. ステージ：幅が 80 以上のもの、名前に stage・ステージを含む幅 30 以上のもの
3. 不透明：キャラクター、小物
4. 半透明：三角形の 8 割以上が透けるもの（水、ガラスなど）
5. 粒子・加算：粒子エフェクト、加算合成
6. 画面エフェクト：プリ / ポストエフェクト（エフェクトどうしの順番は変えません）

* アクセサリは 1〜3 をモデルの前、4〜6 をモデルの後に描きます。MMD の仕組み上、モデルとモデルの間には入れられません。
* 変えるのは MMD 本来の描画順なので、PMM に保存され、MMD で開いても同じ順番になります。
* エフェクトによる半透明化は判定できません。順番が合わないときは、従来の描画順の設定で直してください。

### 連凧の防止

粒子エフェクトの .x には四角形が並んでいて、エフェクトがそれを動かして表示します。別のエフェクトのオフスクリーン描画がこの .x に
自分のエフェクトを割り当てると、四角形がそのまま連なって映ります（連凧）。該当する .x をそのオフスクリーンで自動的に非表示にします。

* 対象は自分のエフェクトを持ち、同じ大きさの平らな部品が 16 個以上 1 列（または 1 か所）に並ぶものです。1 列でなくても、
  8 個以上の同じ大きさの部品を持ち、エフェクトが浮動小数点のレンダーターゲットを使うものは対象になります。
* 非表示にするのは、`*` や `*.x` のような一括指定で割り当てられた場合だけです。ファイル名を含む指定と、
  エフェクト割当画面で選んだ設定を優先します。割当画面でチェックを入れれば表示に戻ります。
* 非表示の状態は .emm に保存されるので、MME でも有効です。保存後に設定をオフにしても、その .emm では非表示のままです。
* 粒子エフェクト自体が割り当てられていないときや、読み込みに失敗したときの四角形は対象外です。

### 透明材質の描画順

「描画設定 → 選択モデルの透明材質の描画順」で、モデルごとに切り替えます（初期設定はオフ）。DX9 / DX11 / DX12 で使えます。

MMD は材質をファイルの順に描くので、半透明の材質が先にあると、その奥の材質が消えて見えます。オンにすると、
不透明な材質を先に描き、透明な材質を最後に奥から順に描きます。オンのモデルが複数あれば、透明な材質をまとめて並べ替えます。

* 透明とみなす材質は、不透明度が 0.98 未満（材質モーフの変化も反映）か、テクスチャの半透明の部分が使用面積の
  2 割を超えるものです。まつげやレースのような切り抜きは不透明として扱います。
* 材質ごとに「順番を固定」「透明として並べ替える」を指定できます。髪越しに眉や目を見せるモデルなど、材質の順番を
  利用した表現が崩れるときは「順番を固定」にします。
* 距離は動いた後の頂点のうちカメラに近いもので比べます。差が 0.1（約 8 mm）以内の材質はファイルの順のままです。
  カメラが動いても順番が細かく入れ替わらないよう、差が 0.15 を超えるまでは前のフレームの順番を保ちます。
* 変わるのはモデル本体の描画だけで、輪郭線、影、アクセサリの順番は同じです。エフェクトの割り当て（Subset の番号）も変わりません。
* 1 つの材質の中での重なりと、互いに交差する材質は直りません。加算合成のモデルは対象外です。

設定はモデルファイルの隣の `<モデルファイル名>.draworder` に保存します。オフで、材質の指定もなければファイルを削除します。

```
sort=1
material.4=fixed         # 順番を固定
material.7=transparent   # 透明として並べ替える
```

### クラッシュダンプ

異常終了すると `Data\CrashDumps\MikuDanceStudio_YYYYMMDD_HHMMSS.dmp` を書き出し、その場所を
メッセージで表示します（標準はスタックと各スレッドの情報を含む数 MB のミニダンプです）。
不具合報告にはこのファイルと `Data\Renderer.ini` を添えてください。

DX11 / DX12 で GPU がリセットされたとき（TDR、ドライバーの停止・更新）は、その時点のダンプと
理由を書いた `..._gpu.txt` を同じフォルダーに保存し、メッセージで知らせます。画面はそれ以上
更新されないので、作業を保存して再起動してください。DX12 では DRED（Device Removed Extended
Data）を有効にしてあり、GPU が実行途中だった命令（Draw / Dispatch / Copy など）とページフォールトの
アドレスも記録されます。DRED は `MIKUDANCESTUDIO_DRED=0` で無効にできます。Visual Studio / WinDbg で
EXE と PDB を同じ場所に置いて開くと、落ちた場所が分かります。

### RenderDoc

[RenderDoc](https://renderdoc.org/) をインストールしてあれば（または `renderdoc.dll` を EXE の隣に
置けば）、「RenderDoc を起動時に読み込む」をオンにして再起動すると取り込みが使えます（DX11 / DX12）。

* 「RenderDoc で 1 フレーム取り込む」：次に描くフレームを `Data\Captures\MikuDanceStudio_*.rdc` に保存します。
* 「最新の取り込みを開く」：RenderDoc（qrenderdoc）で開きます。各ドローコール、パイプライン状態、
  テクスチャ、エフェクトのシェーダー（HLSL / DXIL）を確認できます。
* オーバーレイ表示は出しません。RenderDoc から MikuDanceStudio を起動した場合も同じように動きます。

### パスごとの GPU 処理時間

「パスごとの GPU 処理時間...」で別ウィンドウを開くと、DX11 / DX12 のタイムスタンプクエリで
1 フレームの GPU 時間を区間ごとに測り、0.5 秒ごとの平均を多い順に表示します。

* 区間の名前は `エフェクトファイル名  テクニック/パス` です。MME（SM2/SM3）のエフェクトも
  シェーダーから元のパスを特定して表示します。コンピュートシェーダーには `(compute)` が付きます。
* エフェクト以外は `MMD (fixed function)`（標準描画）と `MMD / other shaders` にまとめます。
* 計測中だけクエリを発行します（ウィンドウを閉じると止まります）。画面が再描画されていないときは
  値が更新されません。再生するか、ビューを動かしてください。
* DX9（と D3D9On12）では D3D9 のタイムスタンプクエリで、MME のエフェクトのパスごとに測ります。
  それ以外の描画はまとめて `MMD (other)` になります（ドライバーが対応していない場合は表示されません）。

### エフェクト実行時のエラー

SM5 / SM6 エフェクトの実行中に見つかった問題（コンピュートシェーダーの書き込み先が使えない、
パスのパイプラインを作れないなど）は、MME のログに `Effect runtime error:` として書き、
同じ内容につき 1 回だけメッセージで表示します。

### エフェクトの自動再読み込み

MME のエフェクト割り当て中のファイルを保存すると、自動で読み込み直されます（従来の機能）。
これに加えて、`#include` しているファイル（再帰的に）の変更でも読み込み直します。

### コンパイルエラーの表示

* SM5 / SM6 エフェクトの構文エラーは `ファイル名(行): 内容` で表示します（`#include` 先の
  ファイル・行も正しく出ます）。
* FXC（SM2〜SM5）のエラーでは該当行のソースと桁位置（`^`）を最初の 8 件まで引用します。
  DXC（SM6）は自分で引用するため、そのまま表示します。
* 自動生成のラッパー関数でのエラーは `<MikuDanceStudio entry wrappers>` と表示されます。

### キャッシュ

DX9 シェーダーの変換結果（FXC/DXC のコンパイル結果）と DX12 のパイプライン（PSO）を
`%LOCALAPPDATA%\MikuDanceStudio\ShaderCache` に保存し、2 回目以降の起動ではコンパイルを省きます。
コンパイラや GPU ドライバーが更新されると該当エントリは自動的に作り直されます。フォルダーはいつ削除しても構いません。

* 固定機能（標準描画）と内部用のシェーダーは、使ったものの一覧（`d3d9rhi_warm.dat`、キャッシュ削除でも残る）を
  記録し、起動時に別スレッドでまとめてコンパイルしておきます。キャッシュ削除やコンパイラ更新の後でも、
  最初の数フレームの引っかかりが減ります。
* SM5 / SM6 エフェクトは読み込み時にすべてのシェーダーを並列にコンパイルします（最大 8 スレッド）。

## 制限（ネイティブ dx11 / dx12）

* マルチサンプリングは 2x / 4x / 8x です（GPU が対応する範囲）。表示・`StretchRect`・読み戻しの前にリゾルブします。
* キューブテクスチャ（ファイル読み込み・`RENDERCOLORTARGET` の各面への描画）と
  ボリュームテクスチャ（読み込み・サンプリングのみ。描画先にはできません）に対応しています。
  シェーダの `dcl_cube` / `dcl_volume` は `TextureCube` / `Texture3D` に変換します。
* `D3DUSAGE_AUTOGENMIPMAP`（MME の `MipLevels = 0` のオフスクリーン／描画先など）では、
  レベル 0 が書き換わった後、次にサンプリングされる直前に GPU でミップを再生成します。
  ボリュームテクスチャと圧縮形式は自動ミップ生成の対象外です。
* 追加フォーマットは `A16B16G16R16`、`G16R16`、`R16F`、`A2B10G10R10`、`A2R10G10B10` です。
* `StretchRect` はキューブ面・ミップレベル間でも動作します（同サイズはサブリソースコピー、
  拡縮は一時テクスチャ経由）。深度サーフェスは同サイズ・全面のコピーだけです（D3D9 と同じ制約）。
* `INTZ` / `DF24` / `DF16` / `RAWZ` と `D24S8` などの深度テクスチャを
  サンプリングできます（深度値が `.r` に入ります）。NVIDIA の「ハードウェアシャドウマップ」
  （深度比較サンプリング）は再現せず、生の深度を返します。
* フォグ（頂点フォグ・ピクセルフォグ、`FOGTABLEMODE` / `FOGVERTEXMODE` / `RANGEFOGENABLE`）と
  ユーザークリップ平面（最大 6 枚）に対応しています。D3D9 と同じく、フォグは ps_3_0 には適用されません。
* ps_1_1〜ps_1_4 を変換します（`tex` / `texcoord` / `texkill`、`texld` / `texcrd`、
  `texreg2ar/gb/rgb`、`texdp3(tex)`、`texm3x2*` / `texm3x3*`、`texbem(l)` / `bem`、`texdepth`、
  命令修飾子 `_x2` など）。
* `SetStreamSourceFreq` によるインスタンシング（`DrawIndexedPrimitive`）に対応しています。
* ポイントスプライト、頂点ブレンド（FFP）、追加スワップチェーン、
  ボリュームテクスチャへの描画（D3D9 自体に存在しない機能です）には未対応です。
* NVIDIA 3D Vision の立体視は DX9 だけで動作します。
* アンチエイリアス時の見た目は DX9（NVIDIA で確認）に合わせています。8 ビットの描画先は sRGB としてリゾルブし、
  線は幾何シェーダーで 1 ピクセル幅の四角形にします（DX11 / DX12 の線は 1.4 ピクセル幅になるため）。
  10 ビット / HDR 出力の描画先は単純平均のままです。

## タンジェントなどの追加の頂点入力

DX11 / DX12 では頂点シェーダーに次の入力を宣言すると本体が値を用意します
（SM2/SM3 と SM4～SM6 の両方）。宣言したエフェクトがあるときだけ計算します。
DX9 の描画（`--renderer=dx9`）では渡りません。

| 入力の書き方 | 型 | 内容 | 本家 MME | 渡る描画 |
|---|---|---|---|---|
| `TANGENT0` | float4 | タンジェント（下記） | なし | インデックス付き三角形リスト |
| `_INDEX`（= `PSIZE15`） | int / float | 頂点番号（頂点バッファー内の順） | あり | 頂点バッファーからの描画 |
| `_EDGESCALE`（= `PSIZE14`） | float | PMX の頂点ごとのエッジ倍率。PMD は 0 か 1 | なし | モデルのみ |
| `_SMOOTHNORMAL`（= `NORMAL1`） | float3 | 同じ位置の頂点で平均した法線（角度の重み） | なし | インデックス付き三角形リスト |
| `_PREVPOSITION`（= `POSITION1`） | float3 | 1 フレーム前（前回の Present まで）の位置 | なし | 頂点バッファーからの描画 |
| `_BONETANGENT`（= `TANGENT1`） | float4 | ボーンの向きを面に沿わせたもの。UV を使わない（下記） | なし | 頂点バッファーからの描画 |

```hlsl
VSOut VS(float4 Pos : POSITION, float3 Normal : NORMAL, float2 Tex : TEXCOORD0,
         float4 Tangent : TANGENT0, int Index : _INDEX
#ifdef _EDGESCALE
         , float EdgeScale : _EDGESCALE, float3 Smooth : _SMOOTHNORMAL,
         float3 Previous : _PREVPOSITION
#endif
         )
{
    float3 N = normalize(mul(Normal, (float3x3)WorldMatrix));
    float3 T = normalize(mul(Tangent.xyz, (float3x3)WorldMatrix));
    float3 B = cross(N, T) * Tangent.w;
    ...
}
```

- 渡らない描画では値が 0（SM2/SM3 の w は 1）になります。モデル以外の `_EDGESCALE` は 0 です。
- `_EDGESCALE` `_SMOOTHNORMAL` `_PREVPOSITION` `_BONETANGENT` は DX11 / DX12 だけで定義するので、
  本家でも使うエフェクトは `#ifdef` で分けます。`TANGENT0` では
  `dot(Tangent.xyz, Tangent.xyz) > 0` を確かめて代替を用意します。
- `TANGENT0` の `xyz` は UV の U が増える向きの単位ベクトル（法線に直交）です。`w` は ±1 で、
  `cross(N, T) * w` が V の増える向き（DirectX 形式の法線マップの向き）になります。
- 計算方法は MikkTSpace にならっています。位置・法線・UV が同じ頂点はまとめ、辺でつながり UV の向き
  （表裏）が同じ三角形どうしで、角度を重みにして平均します。テスト用の形状 3 種では、本家の
  MikkTSpace との差は向きが最大 0.04 度で、`w` は一致しました。
- 左右反転した UV の境界（体の中心線など）で 1 つの頂点が両側に使われていると、描画層が内部で
  頂点を複製し、それぞれに接線を持たせます。モデルのファイルと頂点数の表示は変わらず、`_INDEX` も
  元の番号のままです。分割するのは、`baseVertex` が 0 で、入力がすべてストリーム 0 にある
  インデックス付き三角形リストの描画です（モデルの描画はこれに当たります）。当たらない描画では分割せず、
  共有した頂点は片側の値になります。
- UV の切れ目（アトラスの島の境界）では、UV の向きが違えば接線も不連続になります。これは接線空間
  の法線マップの性質で、法線マップを同じ計算方法で焼けば打ち消されます。
- `_PREVPOSITION` はモデル座標です。カメラやワールド行列の前フレーム値は含まないので、
  必要ならエフェクト側で保存してください。一時停止中は現在の位置と同じになります。
- UV モーフで三角形の UV が裏返ったときは、頂点の複製をその場で作り直します。UV が動くだけなら
  作り直しません。大きいモデルでは作り直しのフレームに数十ミリ秒かかることがあります。
- モデルの `TANGENT0` は、エフェクトが最初に使うときに初期ポーズで 1 回だけ計算し、以後は法線と
  同じボーンの重みで回転させます。UV モーフで UV が動いたときだけ計算し直します。ボーンの回転は CPU の
  スキニングで済んでいるので、シェーダーで掛けるのは `WorldMatrix` だけで構いません。
- 初期ポーズの接線を回転させるので、強く曲げた関節や頂点モーフで大きく動いた面では、変形後の UV の
  向きと少しずれます。法線との直交は毎フレーム取り直します。
- モデルの `_SMOOTHNORMAL` も初期ポーズで 1 回だけ計算し、法線と同じボーンの重みで回転させます。
- モデル以外の `TANGENT0` と `_SMOOTHNORMAL` は、頂点が書き換わったフレームに CPU の
  複数スレッドで計算します。結果はスレッド数によらず同じです。
- `_BONETANGENT` の `xyz` は、頂点のボーンの向き（ボーンから接続先へ）を面に沿わせた単位ベクトル
  （法線に直交）です。`w` は 0～1 で、ボーンがどれだけ面に沿っているかを表します。0 に近いところは向きが
  決まらないので、`w` で効果を弱めてください。`TANGENT0` の `w`（±1）とは意味が違います。
- `_BONETANGENT` は軸として使います。根元から毛先への向きになるとは限りません。ボーンのない
  アクセサリでは縦（Y 軸）を面に沿わせた値になります。
- 法線マップには `TANGENT0`（UV と同じ向きが必要）、髪のハイライトなど毛の流れに沿う表現には
  `_BONETANGENT` を使います。使用例は `docs/examples/sm5_hair_highlight.fx` です。
- 接線や法線マップの表示がおかしいときは `docs/examples/sm5_tangent_check.fx` を割り当ててください。
  接線の向き、`w` の符号、UV とのずれ、ボーンの向きを色で確かめられます。
- これらは頂点シェーダーの入力です。ハル / ドメイン / ジオメトリで使うときは、頂点シェーダーの
  出力に含めて渡します。
- `_EDGESCALE` `_SMOOTHNORMAL` の使用例は `docs/examples/sm5_outline_smooth.fx` です。

### シェーダーステージごとに読めるもの

| 読むもの | 頂点 / ピクセル | ハル / ドメイン / ジオメトリ | コンピュート |
|---|---|---|---|
| エフェクトの変数・テクスチャ | 読める | 読める | 読める |
| 本体が設定するスロット（`Texture2D Shadow : register(t0);` など） | 読める（頂点は D3D9 の頂点テクスチャ） | 読める（ピクセルと同じ） | 読める（ピクセルと同じ） |

コンピュートシェーダーが読むのは、そのパスが始まった時点でピクセルシェーダーのスロットに
あるテクスチャとサンプラー（`sampler_state` のない `SamplerState`）です。
同じパスの出力先（UAV）にしたテクスチャは読めません。

### 壊れたモデルファイル

PMX / PMD は読み込む前にファイル全体を検査します。途中で切れている、要素数や番号が範囲外である
などの理由で読み込めないファイルは、場所と理由を表示して読み込みを中止します。存在しない
ボーン / モーフを指す表示枠の項目は無視して読み込みます。

## SM5 エフェクト（HLSL Shader Model 4.x / 5.0）

`compile vs_5_0` / `ps_5_0`（`vs_4_x` も可）を使うエフェクトは D3DX9 ではコンパイルできないため、
SM6 エフェクトと同じエフェクト実行部（FxEffect）で読み込みます。コンパイラは d3dcompiler_47.dll
（FXC）で、DX11 と DX12 の両方で動きます（DX9 では読み込めません）。書き方・制限は下の SM6 と同じで、
プリプロセッサで `MDS_SM5` が定義されます。例は `docs/examples/full_v1_4_2_sm5.fx` にあります。

### ジオメトリ / ハル / ドメインシェーダー

SM5 / SM6 エフェクトのパスには `GeometryShader = compile gs_5_0 GS();`、`HullShader = compile hs_5_0 HS();`、
`DomainShader = compile ds_5_0 DS();`（`SetGeometryShader(CompileShader(gs_5_0, GS()))` 形式も可）を書けます。
SM6 エフェクトでは `gs_6_0` / `hs_6_0` / `ds_6_0` を使います。

* ハルとドメインは必ず組で使います。パッチの制御点数はハルシェーダーの `InputPatch<T, N>`（1〜32）で決まります。
  * `N = 3`：MMD の三角形がそのまま 1 パッチになります（ストリップ／ファンは三角形リストに直して渡します）。
  * それ以外：描画の頂点（インデックス）列を順に `N` 個ずつパッチにします（端数は捨てます）。
    ポストエフェクトの四角形（4 頂点のストリップ）は `N = 4` で 1 パッチになります。
* 隣接情報：`triangleadj` を入力にするジオメトリシェーダーを書くと、本体が隣接付きのインデックスを作ります。
  辺は頂点位置で照合します（UV や法線の継ぎ目で分かれた頂点もつながります）。隣がない辺の隣接頂点には、
  その三角形自身の残りの頂点が入ります。`lineadj` とテッセレーションとの併用には未対応です。
* `SV_RenderTargetArrayIndex` / `SV_ViewportArrayIndex` は下の「描画方法を変える注釈」と組で使います。
* 各ステージで定数（パラメータ）、テクスチャ 32 枚（`t0`〜`t31`）、サンプラ 16 個を使えます。
* GS / HS / DS / CS の関数にも uniform 引数（`compile gs_5_0 GS(true)`）を付けられます。
* RW リソースへの書き込み：VS / HS / DS / GS / PS も `RWTexture2D`・`RWStructuredBuffer`・
  `RWByteAddressBuffer` などへ書けます。スロットは `register(u1)`〜`u7`（`u0` は描画先が使います）で、
  同じパスのステージどうしで同じスロットに別のリソースは置けません。
* ストリーム出力（`ConstructGSWithSO`）は下の「ストリーム出力」を参照してください。
* 例は `docs/examples/sm5_tessellation_gs.fx`（Phong テッセレーション + GS の輪郭）にあります。

### コンピュートシェーダー

パスに `ComputeShader = compile cs_5_0 CS();`（SM6 エフェクトでは `cs_6_0` 以降、DX12 のみ）を書くと、
そのパスの開始時（パスの描画より前）に 1 回実行します。

```hlsl
Texture2D<float4> OutMap : RENDERCOLORTARGET < float2 ViewPortRatio = {1,1}; string Format = "A16B16G16R16F"; >;
RWTexture2D<float4> OutUav : register(u0) < string Texture = "OutMap"; >;

[numthreads(8, 8, 1)]
void CS(uint3 id : SV_DispatchThreadID) { OutUav[id.xy] = ...; }

pass Filter < string Script = "Draw=Buffer;"; > { ComputeShader = compile cs_5_0 CS(); }
```

* MME のテクスチャへの書き込み：`RWTexture2D`（`u0`〜`u7`）に注釈 `string Texture = "名前"` を付け、
  同じエフェクトの `RENDERCOLORTARGET` を指定します。キューブの描画先は `RWTexture2DArray`（6 面）で書きます。
  `int MipLevel = n;` でミップを選べます（既定 0）。
* 書き込み先の形式：`A8R8G8B8` を含めほとんどの形式で書けます（GPU が BGRA に直接書けない場合は、
  そのテクスチャだけ内部で RGBA 順に持ちます）。マルチサンプル（`AntiAlias = true`）の描画先には書けません。
  書き込み先になるテクスチャだけを書き込み可能な形式で作り直すので、他の描画先には影響しません。
* エフェクトのリソース：`Texture` 注釈のない RW 宣言はエフェクト自身が持つリソースになり、
  内容はフレームをまたいで残ります。

  | 宣言 | 注釈 |
  |---|---|
  | `RWStructuredBuffer<T> X` | `int Count`（要素数） |
  | `RWByteAddressBuffer X` | `int Size`（バイト数） |
  | `RWTexture2D<float4> X` | `int Width; int Height; string Format; int MipLevels` |
  | `RWTexture3D<float4> X` | `int Width; int Height; int Depth; string Format` |

  注釈の数値は `BINS * 4` のような定数式でも構いません。読み出しはどのシェーダー（VS/PS/GS/HS/DS/CS）からでも
  `StructuredBuffer<T> Y < string Resource = "X"; >` / `ByteAddressBuffer` / `Texture2D` / `Texture3D` で行います。
  頂点シェーダーは `t0`〜`t3` の 4 スロットです。
* スレッドグループ数は既定で最初の書き込み先から決めます（テクスチャ：幅・高さ・奥行き（キューブは 6）÷ numthreads、
  バッファ：要素数 ÷ numthreads.x）。パスの注釈 `string Dispatch = "x,y,z";`（グループ数）か
  `string Dispatch = "ScnMap";`（そのテクスチャ／リソースの大きさ）で指定もできます。
* 入力には通常のパラメータ（定数）、テクスチャ・バッファ 32 個（`t0`〜`t31`）、サンプラ 16 個を使えます。`groupshared` も使えます。
  `cbuffer` は複数宣言できます（まとめて 1 つの定数領域になり、`packoffset` は無視します。合計 4 KB まで）。
* コンピュートシェーダーだけのパスは描画しません（`Draw=Buffer` / `Draw=Geometry` は飛ばされます）。
  頂点・ピクセルシェーダーと同じパスに書くと、計算してからそのパスを描きます。
* オブジェクト用エフェクトに書くとサブセット（材質）ごとに実行されるため、通常はポストエフェクトで使います。
* 追記・消費バッファとカウンタ：`AppendStructuredBuffer<T> X < int Count = n; >`、
  `ConsumeStructuredBuffer`（`string Resource = "X"` で同じリソースを指せます）、
  `RWStructuredBuffer` の `IncrementCounter()` / `DecrementCounter()` が使えます。
* 型付きバッファ：`RWBuffer<float4> X < int Count = n; string Format = "A32B32G32R32F"; >` が使えます。
* コンピュートのパスには次の注釈を付けられます。

  | 注釈 | 内容 |
  |---|---|
  | `int Iterations = n` | ディスパッチを n 回くり返す（1〜1024） |
  | `string ResetCounter = "A,B"` | 実行前にカウンタを 0 にする |
  | `string DispatchIndirect = "Args[,オフセット]"` | グループ数を `RWByteAddressBuffer`（`int Size`）の 3 つの uint から取る。そのパスは `Args` を読み書きできない |
  | `string CopyCount = "Buffer,Args[,オフセット]; ..."` | 実行後にカウンタの値をバイトバッファへ写す |

* 書き込み先にできる MME の描画先は 2D とキューブだけです（MME の `RENDERCOLORTARGET` がこの 2 種類のため）。
* 例は `docs/examples/sm5_compute_softfocus.fx`（groupshared のタイルでぼかしを作るソフトフォーカス。
  強さはアクセサリの Tr）と `docs/examples/sm5_compute_histogram.fx`（バッファで輝度ヒストグラムを集計して表示）にあります。

### ストリーム出力（ConstructGSWithSO）

```hlsl
RWByteAddressBuffer Captured < int Size = 1048576; >;
ByteAddressBuffer CapturedRead < string Resource = "Captured"; >;

pass Capture < string StreamOut = "Captured"; > {
    VertexShader = compile vs_5_0 VS();
    GeometryShader = ConstructGSWithSO(CompileShader(gs_5_0, GS()), "SV_Position.xyzw; TEXCOORD0.xy");
}
```

* ジオメトリシェーダーの出力を、パスの注釈 `string StreamOut` で指定した `RWByteAddressBuffer` に
  書きます。宣言は `セマンティクス.成分` を `;` で区切って書きます（隙間は `$SKIP.xy`）。
* 複数バッファ・複数ストリーム：`ConstructGSWithSO(shader, "0:A.xyzw", "1:B.xyzw")` のように宣言を
  最大 4 つ並べ（1 つ目から順にバッファ 0〜3）、`StreamOut = "First,Second"` で書き先を同じ順に指定します。
  `"n:"` はジオメトリシェーダーのストリーム番号です。複数ストリームは `PointStream` だけです（D3D の制限）。
  5 つ目の引数は画面に描くストリーム番号です（既定 0）。
* パスの最初の描画で先頭から書き、同じパスの以降の描画（材質ごと）は後ろに追加します。
* ピクセルシェーダーのないパスは画面に描きません（取り込み専用）。書いたデータは後のパスや
  コンピュートシェーダーから `ByteAddressBuffer` で読めます（`Load4(i * 16)` など）。

### 描画方法を変える注釈

本体（MMD）の描画命令はそのままに、そのパスの描き方を変える注釈です。パス内の描画（オブジェクトなら材質ごと）の
たびに適用されます。

| 注釈 | 内容 |
|---|---|
| `string DrawAuto = "Buffer"` | 本体の頂点の代わりに、前のパスがストリーム出力した `Buffer` を描く。頂点シェーダーの入力は取り込んだときのセマンティクス。点／線／三角形は書き込んだ GS の出力型に合わせる |
| `string DrawIndirect = "Args[,オフセット]"` | `Args`（`RWByteAddressBuffer`）の 4 つの uint（頂点数・インスタンス数・開始頂点・開始インスタンス）で描く。頂点は `SV_VertexID` でバッファから読む |
| `string Topology = "PointList"` | `DrawIndirect` の形状（`PointList` / `LineList` / `LineStrip` / `TriangleList` / `TriangleStrip`） |
| `string Viewports = "x,y,w,h; ..."` | 複数ビューポート（最大 8）。値は現在のビューポートに対する割合。GS が `SV_ViewportArrayIndex` で選ぶ |
| `string LayeredTarget = "CubeMap"` | キューブの `RENDERCOLORTARGET` の 6 面に一度に描く。GS が `SV_RenderTargetArrayIndex` で面を選ぶ |
| `bool LayeredClear = true` | `LayeredTarget` をパスの開始時に消去する |

```hlsl
TextureCube<float4> CubeMap : RENDERCOLORTARGET;
pass Env < string LayeredTarget = "CubeMap"; bool LayeredClear = true; > {
    VertexShader = compile vs_5_0 VS();
    GeometryShader = compile gs_5_0 SixFaces();
    PixelShader = compile ps_5_0 PS();
}
```

これらを使う例は `docs/examples/sm5_adjacency_lines.fx`（`triangleadj` の輪郭線）、
`docs/examples/sm5_indirect_snow.fx`（コンピュート + 間接描画の雪）、
`docs/examples/sm5_layered_viewports.fx`（キューブ一括描画と 4 分割表示）です。

### `shared` パラメーターによるエフェクト間の共有

`shared` を付けたテクスチャと数値は、MME のエフェクトプールに置かれ、エフェクトどうしで共有されます。
SM2 / SM3（D3DX）と SM4 〜 SM6 のエフェクトの間でも共有できます。

```hlsl
// 書き出す側（例：SM5）。テクスチャを作る側には注釈を付ける
shared Texture2D<float4> MaskMap : RENDERCOLORTARGET < float2 ViewPortRatio = {1,1}; >;
// 読む側（例：SM3）
shared texture2D MaskMap : RENDERCOLORTARGET;
```

共有の条件は D3DX と同じで、**名前・型（配列の要素数を含む）・セマンティクス**がすべて一致することです
（アノテーションは比べません）。

* MME と同じく、**注釈のない `shared` の描画先はそのエフェクトでは作りません**（ほかのエフェクトが
  作ったものを使います）。どれか 1 つのエフェクトは注釈を付けて宣言してください。
* テクスチャの型は宣言の語で区別されます。`texture` と `texture2D` は別の型なので、どちらかにそろえてください
  （SM4 以降の `Texture2D` は `texture2D` と同じ扱いです）。
* `: RENDERCOLORTARGET` の有無が違うと共有されません。
* テクスチャ配列など DX9 にない型は、SM4 以降のエフェクトどうしで `texture` として扱われます。

## SM6 エフェクト（HLSL Shader Model 6.x）

`FxEffect`（`include/mikudancestudio/effect/fx_effect.hpp`）は 1 つのエフェクト形式で
2 系統のシェーダを扱います。

| パスのプロファイル | コンパイラ | 出力 | 動くバックエンド |
|---|---|---|---|
| `vs_2_0`〜`ps_5_0`（既存 MME） | FXC（d3dcompiler_47.dll、後方互換モード） | SM5 DXBC | DX11 / DX12 |
| `vs_6_0`〜`ps_6_8` | DXC（dxcompiler.dll + dxil.dll） | 署名済み DXIL | DX12（GPU が報告する SM 以下） |

1 つのパスでも `_6_x` を使うエフェクトは全体を DXC でコンパイルします
（旧プロファイルのパスは `_6_0` に読み替え）。DX11 で SM6 エフェクトを読むと、
`--renderer=dx12` が必要だという理由を示して読み込みを拒否します。

書き方の見本は [examples/sm6_basic.fx](examples/sm6_basic.fx) にあります。要点は次のとおりです。

* 構造は MME と同じです（セマンティクス・アノテーション・`MMDPass`・`compile` の uniform 引数）。
  `technique11` / `SetVertexShader(CompileShader(...))` の書き方もできます。
* リソースは `Texture2D` + `SamplerState` と `Tex.Sample()` で書きます。DXC には `tex2D` / `sampler2D` がありません。
  `texture` / `texture2D` 型名は自動で `Texture2D` に置き換えます。
* サンプラは `sampler_state { Filter = MIN_MAG_MIP_LINEAR; AddressU = WRAP; }` または
  `SamplerState S { ... };` で書きます。D3D9 名（`MinFilter = LINEAR`）、`ComparisonFunc`（影用比較サンプラ）も使えます。
* 定数はグローバル変数か `cbuffer` で書きます（合計 4 KB まで）。`register(c#)` は不要です
  （コンパイラが決めたオフセットをリフレクションで取得して書き込みます）。
* テクスチャ／バッファは `t0`〜`t31`、サンプラは `s0`〜`s15`（頂点シェーダは `t0`〜`t3` / `s0`〜`s3`）、
  register space は 0 です。RW リソース、構造化バッファ、GS / HS / DS / CS の書き方は上の SM5 の節と同じです
  （コンパイラのプロファイルだけ `_6_x` になります）。
* セマンティクス無しで `register(tN)` / `register(sN)` だけを指定したテクスチャと、
  `sampler_state` の無い `SamplerState` は、MMD 側がそのスロットに設定したものを引き継ぎます
  （MME の `sampler DefSampler : register(s0);` と同じです。セルフシャドウのシャドウバッファは t0/s0 です）。
* 頂点シェーダが読む入力がモデルに無い場合（追加UV の無いモデルの `TEXCOORD1` など）は 0 が入ります。
* アルファテストは MMD の設定（アルファ 0 は描かない）を引き継ぎ、パスの `AlphaTestEnable` /
  `AlphaFunc` / `AlphaRef` でも指定できます（ピクセルシェーダに判定を自動で追加します）。`cbuffer` か
  `[earlydepthstencil]` を使うエフェクトには追加されないので `clip()` を使ってください。前処理中は `MDS_EFFECT` と `MDS_SM6` が定義されます。
* HLSL のバージョンは DXC の既定（2021）です。`FxEffectOptions::hlslVersion` で変更できます。

### DXC の配置

`dxcompiler.dll` と `dxil.dll`（署名用。無いと D3D12 が DXIL を拒否します）を EXE と同じフォルダに置きます。
CMake は `MIKUDANCESTUDIO_DXC_DIR` で指定したフォルダ、未指定ならビルドに使う Windows SDK の
`bin\<版>\x64` から自動でコピーします。配布用の ZIP には `scripts/release.py` が
NuGet の `Microsoft.Direct3D.DXC` から取り出した DLL とライセンスを入れます
（[手順](RELEASES.md#package-and-runtime--压缩包与运行环境)）。DXC 1.8.2505 以降は内蔵の検証機能で
署名するとされていますが、`dxil.dll` なしの構成はまだ確かめていません。

### アプリでの使い方

`--renderer=dx12`（ネイティブ）で起動し、MME と同じ手順（エフェクト割り当て・.emm・.fx 直接指定）で
SM6 エフェクトを割り当てます。MMEffect がファイル中の `compile *s_6_*` を見つけると、D3DX ではなく
`FxEffect` 版の `ID3DXEffect`（`src/effect/fx_d3dx_effect.cpp`）を作ります。描画は D3D9 互換デバイスの
「ネイティブパス」経由で、パイプライン・定数・テクスチャを FxEffect が直接設定します。
`dx9` / `dx11` / `9on12` で SM6 エフェクトを読むと、理由付きの読み込みエラーになります。

`GetPassDesc` の頂点シェーダ関数は DXIL の入力シグネチャから作った vs_3_0 の `dcl` 宣言だけの
トークン列です（MME の入力セマンティクス判定用で、命令は含みません）。
構造体パラメータのメンバーと配列要素ハンドル（`GetParameterElement`）、パラメータブロックには未対応です。

## 本体の拡張機能

Linux（Wine）での動かし方と、そこでの違いは [LINUX.md](LINUX.md) を参照してください。

* 動画出力: 「AVIファイルに出力」の保存画面で、ファイルの種類から MP4（H.264 / H.265）、
  連番 PNG（透過 / 背景つき）、連番 EXR（透過）を選べます。MP4 は Media Foundation を使い、
  対応 GPU ならハードウェアで変換します。音声は AAC になります。ビットレートは自動で、`Data\Renderer.ini` の
  `[Video]` `Mp4Mbps=20` で指定できます。連番は `名前_00000.png` から始まります。
  透過は背景（白または黒）を取り除いたもので、背景画像や背景 AVI、画面全体を塗るポストエフェクトがあると
  その部分は不透明になります。EXR はリニア・乗算済みアルファの half です（DX11 / DX12 では HDR の値も残ります）。
* 自動保存: 「ファイル → 自動保存」で設定します（既定 5 分）。未保存の変更があるときだけ
  `%LOCALAPPDATA%\MikuDanceStudio\AutoSave` に 3 世代まで書きます。元のファイルは変更しません。
  正常に終了しなかった場合は、次の起動時に復元するか確認します。
* 高DPI表示: 「描画設定 → 高DPI表示」（`Dpi=0|1|2`）で変えられます。再起動が必要です。既定は 0 です（MMD と同じ、Windows の拡大表示）。
* ウィンドウタイトル: 「描画設定 → タイトルを MikuMikuDance にする」（`MmdTitle=1`）で、
  タイトルを `MikuMikuDance [...]` にします。タイトルで MMD を探す外部ツールのための設定です。
* `d3d9.dll` を使うプラグイン: EXE と同じフォルダーの `d3d9.dll` は DX9 でだけ使われます。
  使われているかどうかは「描画情報」に表示します。MMD 本体の固定アドレスを書き換えるプラグインは、
  実行ファイルが別物なので対応できません。
  本体専用のプラグイン（DX9 / DX11 / DX12 共通）は [PLUGINS.md](PLUGINS.md) を参照してください。
* 物理演算: x64 では MMD v9.32 x64 と同じ順序で丸める Bullet を使います
  （[mmd-parity](../recipes/bullet275/mmd-parity/README.md)、CMake の `MIKUDANCESTUDIO_MMD_PHYSICS`、既定 ON）。
* ドラッグ&ドロップ: `.png` は背景画像として読み込み、`.fx` / `.fxsub` / `.emd` は選択中のモデルに割り当てます。
* 長いパス: 255 文字（PMM 内の Shift-JIS で 255 バイト）までのパスは MMD と同じくそのまま扱います。
  それを超えるパスは同じファイルを指す短いパス（8.3 形式のフォルダー名、または
  `%LOCALAPPDATA%\MikuDanceStudio\Links` のジャンクション）に置き換えて扱います。
  PMM にも短いパスが保存されるので、その PMM は他の PC では開けないことがあります。
* 材質のエッジ設定: エフェクトから次のセマンティクスで読めます（MikuDanceStudio 独自）。
  `float4 : MATERIALEDGECOLOR`（材質のエッジ色）、`float4 : MATERIALEDGE`
  （x: エッジの有無、y: エッジサイズ、z: モデルのエッジの太さ、w: 値が有効なら 1。アクセサリは全て 0）。

### 「拡張」メニュー

| 項目 | 内容 |
|---|---|
| 再生速度 | 0.25～2 倍。`Ctrl+Shift+,` / `Ctrl+Shift+.` で変更、`Ctrl+Shift+/` で等速。音の高さは変わらない（`[Edit]` `PlaybackSpeedKeepPitch=0` で変わる） |
| WAV の開始位置を調整 | ±30 フレーム。元の WAV は変更せず別名で書き出す（8 / 16 ビット PCM） |
| モデル名を変更 / モデルを複製 | 改名は PMM に保存し、PMX は変更しない |
| モデルを差し替えて新しい PMM を書き出す | 開いているシーンは変更しない |
| 別モデルへ外部親を移行 | 選択中のモデルの外部親を、同名のボーンを持つ別モデルに付け替える |
| 画面操作で選択キーを補正 | 画面でボーンやカメラを動かした分を、選択中のキー全部に加える |
| ボーンを表面に貼り付け | 選んだボーンを他のモデルの表面に固定し、キーとして書き込む。`Esc` で中止 |
| 背景動画の開始位置を調整 | 背景動画を遅く、または早く始める（フレーム単位）。PMM と同じ場所の `.pmm.scenes` に保存する |
| 表示中のシーン | 改名、単独の PMM としての書き出し、削除 |
| 全シーンを順に出力 | 動画や連番画像を「ファイル名_シーン名」で 1 シーンずつ書き出す。長さは、シーンごとに最後のキーまで、または指定した範囲 |
| 拡張機能の設定 | 元に戻す回数、音の高さ、MP4 のビットレート |
| ショートカットキー | 追加した機能に割り当てるキー。`Data\Renderer.ini` の `[Shortcuts]` に保存する |

ショートカットに選べるのは、MMD が使っていないキーだけです（`Ctrl+Shift+` または `Ctrl+Alt+` との組み合わせと、
`F2` `F5` `F8` `F12`）。既定で割り当てているのは再生速度とシーン 1～9 だけです。

* 処理時間: 「描画設定 → 描画情報」に、直前の PMM の読み込みと保存にかかった時間を内訳つきで表示します
  （確認画面を開いていた時間も含みます）。
* 複数シーン: メニューバーの「＋」で追加し、番号のボタンか `Ctrl+Shift+1`～`9` で切り替えます。
  シーン 1 は PMM に、シーン 2 以降は同じ場所の `<PMM名>.pmm.scenes` に保存します。PMM を移すときは一緒に移してください。
  MMD で開くとシーン 1 だけになります。`effects/scene_switch/scene_switch.pmx` を読み込むと、
  表情「シーン2」～「シーン9」のキーで再生中に切り替わります。
* 元に戻す: カメラ、照明、セルフ影、重力、アクセサリ、表情も `Ctrl+Z` / `Ctrl+X` で戻せます。
  「拡張機能の設定」か、`Data\Renderer.ini` の `[Edit]` で変更できます。回数は `ModelUndoSteps=60`（30～1000）と `CameraUndoSteps=60` で指定し、
  `CameraUndo=0`、`SceneUndo=0`、`MorphUndo=0`、`DisplayUndo=0`（表示・IK・外部親）でそれぞれ無効になります。
* 表示・IK・外親の展開: モデル編集のタイムラインで「表示・IK・外親」の行の「＋」をクリックすると、「表示」と、
  キーで値を変えている IK・外部親が 1 行ずつ開きます。外部親の行は「外親:ボーン名」です。
  値の登録は従来の操作パネルで行い、選択、移動、削除、コピー、貼り付け、矩形選択、元に戻すは行ごとに使えます。
  行に並ぶのは値が変わるフレームだけです。値の変わらないキーは元の行に表示します。
  保存されるキーは MMD と同じ形式です。開いた状態も PMM に保存します。
* 外部親にカメラ: 外部親の設定で「カメラ」を選べます。原版 MMD ではこの外部親は無効になります。
* 音声と動画: MP3 などは同じ場所に `<ファイル名>.wav` を作って読み込みます。MP4 / MOV などは背景 AVI と同じように使えます。
  どちらも Media Foundation を使うので、対応形式は Windows によります。
* 画面: ウィンドウは一番大きいモニターまで広げられます。タイムラインの名前の列は境目をドラッグして幅を変えられます。
  MME の割り当て画面のタブはマウスホイールで切り替えられます。
* 壊れた PMM: 範囲外の番号などは読み込み時に直します。保存に失敗したときは警告し、未保存のままにします。

## 原版 MMD との比較

MMD v9.32 x64 の EXE があれば、描画・物理を原版と直接比較できます（EXE は読み取るだけで変更しません）。

```powershell
./scripts/compare_with_mmd.ps1 -Mmd "C:\path\to\MikuMikuDance.exe" -Model "C:\path\to\model.pmx"
```

`-Mme` に原版 MMEffect v0.37 x64 のフォルダー（`MMHack.dll` と `MMEffect.dll`）を指定すると、
エフェクトつきの場面も比較します。

## DX11 / DX12 と DX9 の画像比較

`backend_compare_gpu` は同じ場面を DX9・DX11・DX12 で描き、DX9 を基準に比べます（DX9 は原版と全ピクセル一致）。
固定機能の材質と輪郭、標準シェーダー SM3 / SM2（セルフ影、光源、地面影、アクセサリ）、MME のオフスクリーンと
ポストエフェクト（ぼかし、ミップマップ）が対象です。アンチエイリアス 4 倍 / 8 倍（`msaa`）でも比べます。
実モデルやエフェクトも比べられます。

```powershell
.\out\ci\build\Release\backend_compare_gpu_test.exe --output out\backend-compare --model "C:\path\model.pmx" --effect "C:\path\main.fx" --scene-effect "C:\path\ray.fx"
```

`--effect` はモデルに、`--scene-effect` はポストエフェクトとしてアクセサリに割り当てます。どちらか片方でも構いません。
時間で変化するエフェクトは毎回絵が変わるので、DX9 で 2 回描いて差が出たものは `VARY` と表示し、失敗に数えません。

`index.html` に画像と差分（16 倍に強調）、`report.json` に数値が入ります。輪郭のピクセルが隣にずれるのは許し、
次のどれかを超えると失敗にします（`tests/image_compare.hpp`）：周囲 1 ピクセルにも同じ色が無いピクセルが 0.2 %、
8 段階を超えて違うピクセルが 3 %、平均の差が 1 段階。アンチエイリアスでは輪郭のサンプル位置が違ってよいので、64 段階（8 サンプル中 2 個分）を超えて違うピクセルが 0.5 %、
平均の差が 1.5 段階を超えると失敗にします。

## 検証

| テスト | 内容 | GPU |
|---|---|---|
| `render_backend` | オプション解析と各バックエンドの生成 | 要（無ければスキップ） |
| `sm3_translator` | D3D9 バイトコード → HLSL（入出力の対応、修飾子、定数、ループ／分岐、texkill） | 不要 |
| `ffp` | 固定機能の HLSL 生成（ライト、テクスチャステージ、座標生成、変換済み頂点） | 不要 |
| `d3d9rhi_gpu` | D3D9 API で描いて `GetRenderTargetData` で確認（固定機能＋ファン、FXC の vs/ps_3_0 ＋テクスチャ） | 要 |
| `rhi_smoke` | RHI 単体（DX11 / DX12） | 要 |
| `fx_parser` / `fx_states` | エフェクト解析とステート変換（`#line`、ComputeShader / RWTexture2D、ConstructGSWithSO を含む） | 不要 |
| `image_compare` | 画像比較の判定基準（色違い・ずれ・欠けを検出し、輪郭 1 ピクセルの差は許す） | 不要 |
| `backend_compare_gpu` | 同じ場面を DX9 / DX11 / DX12 で描いて比較 | 要 |
| `pmm_damaged` | 壊した PMM を読み込んでも異常終了しないこと | 要 |
| `display_lanes` | 「表示・IK・外親」の行ごとの選択、移動、削除、コピー、元に戻す | 要 |
| `edit_history` / `extras` / `scenes` | 元に戻す、「拡張」メニューの編集機能、複数シーン | 要 |
| `draw_cost` | 描画 1 回あたりの CPU 時間の表示と、直前の描画に結果が左右されないこと | 要 |
| `media_decode` | 圧縮音声と動画の読み込み（変換機能が無ければスキップ） | 不要 |
| `fx_effect_gpu` | SM3 エフェクト（DX11/12）、SM6.0 エフェクト（DX12）、コンピュート（描画先テクスチャ・バッファ・3D テクスチャ）、ストリーム出力、エラー表示、GPU 時間計測 | 要 |

最終確認では、同じ PMM を `dx9` と `dx11` / `dx12` で開き、画面・AVI 出力を比較してください
（`scripts/compare_mme_render.py` 系の比較手順を流用できます）。

## 要検証

* 実機での描画差の洗い出し（特に MME のポストエフェクト、セルフシャドウ、アクセサリ）
* 追加スワップチェーン
* 必要に応じて、重い経路（モデル描画）を D3D9 互換層を経ずに RHI へ直接移す最適化
