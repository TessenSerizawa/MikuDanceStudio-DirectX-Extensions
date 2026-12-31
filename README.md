# MikuDanceStudio DirectX Extensions

[日本語](#日本語) | [English](#english)

---

## 日本語

[MikuDanceStudio](https://github.com/jstzwj/MikuDanceStudio)（10.19）を基に、**DirectX 11 / 12 での描画**と
**Shader Model 5 / 6 のエフェクト**に対応させた非公式フォークです。

MikuDanceStudio は、MikuMikuDance（MMD）v9.32 の動作を C++ で再現した 3D ダンスアニメーション制作ソフトです。
PMD / PMX モデル、VMDモーション、PMMプロジェクトを読み込めます。MikuMikuEffect（MME）を内蔵しているので、
MME用のエフェクトも追加のインストールなしで使えます。

> MMD、MME、MikuDanceStudio の作者とは関係のない、個人による改造版です。
> このフォークで起きた不具合は、元の作者ではなくこのリポジトリの Issues へお知らせください。

![DirectX 12 で動作中の画面](docs/images/screenshot.png)

### このフォークで加えた機能

**描画**

- DirectX 9 / 11 / 12 の切り替え、DX11 / DX12 上での従来の MME エフェクト（SM2 / SM3）の動作
- 使用する GPU の選択、アンチエイリアス、垂直同期、フレームレート上限
- 10bit / HDR 出力とトーンマップ
- モデルとアクセサリの描画順の自動調整
- 透明な材質を奥から順に描く並べ替え（モデルごとに切り替え）
- 平滑法線による途切れにくい輪郭線、GPU（DX11 / DX12）でのモデル変形

**エフェクト**

- SM5（DX11 / DX12）と SM6（DX12）のエフェクト
- ジオメトリ、ハル、ドメイン、コンピュートシェーダー
- タンジェント、法線、ボーンの向きなどの追加の頂点入力
- 粒子エフェクトの四角形が連なって映る「連凧」の自動防止
- パスごとの GPU 処理時間の表示、RenderDoc での取り込み

**本体**

- 専用プラグイン（DLL）
- MP4（H.264 / H.265）、連番 PNG、連番 EXR の出力
- 自動保存と、異常終了後の復元
- PMM の読み込みと保存の高速化、壊れた PMM / PMX への対策
- カメラ、照明、アクセサリ、表情も元に戻せる履歴（既定 60 回）
- 再生速度の変更、1 つの PMM での複数シーンと全シーンの連続出力、外部親にカメラを指定
- モデルの改名・複製・差し替え、選択キーの補正、ボーンの表面への貼り付け
- MP3 などの音声と、MP4 などの背景動画の読み込み、背景動画の開始位置の調整
- 追加した機能のショートカットキーの変更
- Linux（Wine）用の起動スクリプト

### 動作環境

| | |
|---|---|
| OS | Windows 10 / 11（64bit） |
| GPU | DX11 / DX12 は機能レベル 11_0 以上を推奨。SM6 のエフェクトには SM6 対応の GPU とドライバーが必要 |
| 必要なもの | [DirectX エンドユーザーランタイム（June 2010）](https://www.microsoft.com/en-us/download/details.aspx?id=8109) |
| Linux | Wine 11 以降（[詳細](docs/LINUX.md)） |

### 使い方

1. [Releases](../../releases) から zip をダウンロードし、**フォルダーごと**展開します。
2. `MikuDanceStudio-DirectX-Extensions.exe` を起動します。
3. **最初は DirectX 9 で動きます。** 「ファイル → 描画API」で DirectX 11 か 12 を選び、再起動します。
   使用中の API は、タイトルバーに `[DX12]` のように表示されます。

画質や出力形式は「ファイル → 描画設定」、GPU は「ファイル → GPU」で変えられます。
コマンドラインでも指定できます。

```powershell
.\MikuDanceStudio-DirectX-Extensions.exe --renderer=dx12 "C:\path\scene.pmm"
```

### エフェクトの対応

| エフェクト | DX9 | DX11 | DX12 |
|---|:-:|:-:|:-:|
| SM2 / SM3（従来の MME 用） | ○ | ○ | ○ |
| SM4 / SM5 | - | ○ | ○ |
| SM6 | - | - | ○ |

書き方の例を [docs/examples](docs/examples) に入れています（zip では `effects` フォルダー）。

| ファイル | 内容 | 割り当て先 |
|---|---|---|
| `full_v1_4_2_sm5.fx` / `full_v1_4_2_sm6.fx` | full.fx の SM5 / SM6 版 | モデル |
| `sm6_basic.fx` | SM6 の基本形 | モデル |
| `sm5_outline.fx` / `sm5_outline_smooth.fx` | 画面上で太さが一定の輪郭線 | モデル |
| `sm5_hair_highlight.fx` | 髪の天使の輪 | 髪の材質 |
| `sm5_tessellation_gs.fx` | テッセレーションとジオメトリシェーダーの輪郭 | モデル |
| `sm5_adjacency_lines.fx` | 隣の面を調べて引く輪郭線 | モデル |
| `sm5_tangent_check.fx` | タンジェントと法線マップの確認用 | モデル |
| `sm5_compute_softfocus.fx` | コンピュートシェーダーのソフトフォーカス | アクセサリ（.x） |
| `sm5_compute_histogram.fx` | 画面の明るさの分布を表示 | アクセサリ（.x） |
| `sm5_indirect_snow.fx` | 雪を降らせる | アクセサリ（.x） |
| `sm5_layered_viewports.fx` | 画面を 4 分割して見比べる | アクセサリ（.x） |

### 制限

- **MMD用のプラグインは動きません。** 使うには、このソフト用に作り直す必要があります（[作り方](docs/PLUGINS.md)）。
- NVIDIA 3D Vision の立体視は DX9 だけで動きます。
- そのほかの DX11 / DX12 の制限は[こちら](docs/DX11_DX12_PORTING.md#制限ネイティブ-dx11--dx12)にまとめています。

### 不具合の報告

Issues に次のものを添えてください。モデルやモーションは、配布元の規約で再配布できる場合だけ添付してください。

- 使った API（DX9 / DX11 / DX12）と、「描画設定 → 描画情報」の内容
- 再現する手順と、使ったエフェクトの名前
- 異常終了した場合は、`Data\CrashDumps` の `.dmp` ファイル（ファイルの場所など、PC の情報が含まれることがあります）

### ビルド

Visual Studio 2022 以降（C++ によるデスクトップ開発）、CMake 3.21 以降、Python 3 を入れて、次を実行します。

```powershell
python scripts\build.py              # 準備、ビルド、テスト
python scripts\build.py --package    # 続けて配布用の zip も作る
```

Conan がない場合は `out\tools` に自動で入れます（ほかの環境には影響しません）。個別の手順は
[英語の節](#building-from-source)、zip の内容は [RELEASES.md](docs/RELEASES.md) を参照してください。

### 文書

- [DX11 / DX12 対応](docs/DX11_DX12_PORTING.md)：設定、エフェクトの書き方、制限
- [プラグイン](docs/PLUGINS.md)：使い方と作り方
- [Linux で動かす](docs/LINUX.md)
- [そのほかの文書](docs/README.md)（主に中国語）

### 謝辞

- [MikuDanceStudio](https://github.com/jstzwj/MikuDanceStudio)：このフォークの基になったソフト
- [MikuMikuDance](https://learnmmd.com/downloads/)：樋口優 氏
- MikuMikuEffect：舞力介入P 氏
- `full.fx`：舞力介入P 氏、改変 beat32lop 氏
- [Bullet Physics](https://github.com/bulletphysics/bullet3)、
  [DirectX Shader Compiler](https://github.com/microsoft/DirectXShaderCompiler)

### ライセンス

独自のコードは [MIT ライセンス](LICENSE)です。次のものは MIT ライセンスの対象外で、それぞれの条件に従います。

- MMD 由来の素材（アイコン、toon など。[許諾文](licenses/MikuMikuDance.txt)、[一覧](res/README.md)）
- `full.fx` を基にしたエフェクト（`full_v1_4_2_*.fx`、`sm5_outline*.fx`）
- Bullet Physics（zlib）、DirectX Shader Compiler、DirectX SDK / Windows SDK

---

## English

An unofficial fork of [MikuDanceStudio](https://github.com/jstzwj/MikuDanceStudio) (based on 10.19) that adds
**DirectX 11 / 12 renderers** and **Shader Model 5 / 6 effects**.

MikuDanceStudio is a C++ reconstruction of MikuMikuDance (MMD) v9.32. It loads PMD / PMX models, VMD motions and
PMM projects, and has MikuMikuEffect (MME) built in.

> This fork is not affiliated with the authors of MMD, MME or MikuDanceStudio.
> Please report problems with it here, not to them.

![Running with DirectX 12](docs/images/screenshot.png)

### What this fork adds

- DirectX 9 / 11 / 12 renderers; existing SM2 / SM3 MME effects also run on DX11 and DX12
- SM5 (DX11 / DX12) and SM6 (DX12) effects with geometry, hull, domain and compute shaders
- Extra vertex inputs for effects: tangents, smooth normals, bone directions and more
- GPU selection, MSAA, VSync, frame limit, 10-bit / HDR output, per-material tessellation
- Automatic draw order for models and accessories; far-to-near sorting of transparent materials, per model
- Outlines without gaps at hard edges (smoothed normals), and optional GPU skinning on DX11 / DX12
- Keeps particle effects from showing up as a chain of squares in other effects
- Per-pass GPU timing and RenderDoc capture
- Plug-ins, MP4 / PNG / EXR export, automatic saving, and a launcher for Linux (Wine)
- Faster project loading and saving, with checks against damaged PMM / PMX files
- Undo for camera, light, accessories and morphs; playback speed; several scenes in one project, written one after another
- Model rename, duplicate and replace; key correction; pasting a bone onto a surface; MP3 and MP4 input

### Requirements and use

Windows 10 / 11 (64-bit) and the
[DirectX End-User Runtimes (June 2010)](https://www.microsoft.com/en-us/download/details.aspx?id=8109).
SM6 effects need a GPU and driver with SM6 support.

1. Download the ZIP from [Releases](../../releases) and extract the entire folder.
2. Run `MikuDanceStudio-DirectX-Extensions.exe`.
3. **It starts with DirectX 9.** Choose DirectX 11 or 12 in the File menu and restart, or pass `--renderer=dx12`.

Example effects are in [docs/examples](docs/examples) (`effects` in the ZIP). Plug-ins made for MMD do not work.
See [DirectX 11 / 12](docs/DX11_DX12_PORTING.md), [plug-ins](docs/PLUGINS.md) and [Linux](docs/LINUX.md)
(in Japanese) for details.

### Building from Source

You need Windows 10 / 11, Visual Studio 2022 or later with the "Desktop development with C++" workload,
[CMake](https://cmake.org/) 3.21 or later and Python 3.

```powershell
python scripts/build.py              # prepare, build and test
python scripts/build.py --package    # and build the distribution ZIP
```

The script installs [Conan](https://conan.io/) 2.x into `out/tools` when it is not on the PATH. The same steps by hand:

```powershell
conan profile detect --force
conan create recipes/bullet275 --profile:all profiles/x64 -s compiler.cppstd=17 -s build_type=Release --build=missing --lockfile=""
conan install . --profile:all profiles/x64 -s compiler.cppstd=17 -s build_type=Release --build=missing --lockfile="" --output-folder=out/ci
cmake -S . -B out/ci/build -A x64 -DCMAKE_TOOLCHAIN_FILE="$PWD/out/ci/build/generators/conan_toolchain.cmake"
cmake --build out/ci/build --config Release
ctest --test-dir out/ci/build -C Release --output-on-failure
```

The program is `out/ci/build/Release/MikuDanceStudio-DirectX-Extensions.exe`. To use AVI output, copy `MMDxShow.dll`
from the same folder into a `Data` folder beside the EXE. `python scripts/release.py --build-dir out/ci/build --arch x64`
builds the distribution ZIP; see [RELEASES.md](docs/RELEASES.md).

### License

The project's own code is under the [MIT License](LICENSE). Material taken from MikuMikuDance
([notice](licenses/MikuMikuDance.txt), [list](res/README.md)), effects derived from `full.fx`, Bullet Physics (zlib),
the DirectX Shader Compiler and the Microsoft SDKs keep their own terms.

Thanks to the authors of [MikuDanceStudio](https://github.com/jstzwj/MikuDanceStudio),
[MikuMikuDance](https://learnmmd.com/downloads/) (Yu Higuchi), MikuMikuEffect and `full.fx`, and
[Bullet Physics](https://github.com/bulletphysics/bullet3).
