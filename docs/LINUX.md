# Linux で動かす

DX9 と DX11 の描画は DXVK が、DX12 の描画は VKD3D-Proton が Vulkan に変換します。

## 必要なもの

| 項目 | 補足 |
| --- | --- |
| x86_64 の Linux と Vulkan ドライバー | Mesa 25 以降、または NVIDIA 550 以降が目安 |
| Wine 11 以降 | 9.0 では DX11 / DX12 の画面が表示されない |
| ロケール `ja_JP.UTF-8` | 日本語のボーン名・ファイル名に必要 |
| `curl` `tar` `gzip` `zstd` `winetricks` `cabextract` | 初回の準備だけで使う |
| 日本語フォント | IPA フォントか Takao フォントがあると、文字の幅が Windows に近くなる |
| `ffmpeg`（x264 / x265 入り） | MP4 出力に使う。なくても起動はできる |

## 使い方

`mikudancestudio.sh` を `MikuDanceStudio-DirectX-Extensions.exe` と同じフォルダーに置きます
（リポジトリから使うときは `linux/` のままで構いません）。

```sh
./mikudancestudio.sh --check              # 動くかどうかの確認。何も変更しない
./mikudancestudio.sh                      # 起動。初回は数分の準備が入る
./mikudancestudio.sh --renderer dx12 モデル.pmx
./mikudancestudio.sh --desktop 1600x900   # 1 つのウィンドウの中で動かす
./mikudancestudio.sh --help
```

初回の準備で次のものを取得します。DXVK と VKD3D-Proton は SHA-256 を照合します。

| 項目 | 取得元 |
| --- | --- |
| DXVK 2.7.1 | GitHub の doitsujin/dxvk |
| VKD3D-Proton 3.0.1 | GitHub の HansKristian-Work/vkd3d-proton |
| `d3dx9_43.dll` `d3dcompiler_43.dll` | winetricks 経由で Microsoft の DirectX ランタイム |
| `d3dcompiler_47.dll` | winetricks 経由。配布元は mozilla/fxc2 |

Microsoft の DLL は MikuDanceStudio には同梱していません。自分で用意した 64 ビット版を使うときは、
3 つを入れたフォルダーを `MIKUDANCESTUDIO_DLL_DIR` に指定します。

作られるフォルダーは `~/.local/share/mikudancestudio/prefix`（Wine の環境）と
`~/.cache/mikudancestudio`（ダウンロード）の 2 つです。普段使っている `~/.wine` は変更しません。
やり直すときは `--setup` を付け、完全に消すときはこの 2 つのフォルダーを削除します。

## Windows 版との相違点

* AVI 出力: Wine の DirectShow は AVI ファイルを書けないため、組み込みの書き出し処理を使います。
  無圧縮で、コーデックは選べません。1 GB ごとに区切る OpenDML 形式なので、2 GB を超えても読めます。
* MP4 出力: Wine に H.264 エンコーダーがないときは、Linux 側の ffmpeg にフレームを渡して作ります。
  使う ffmpeg は `MIKUDANCESTUDIO_FFMPEG` で変えられます。
* 物理演算: 三角関数の丸めを Windows と揃えるため、C ランタイムを EXE に組み込んでいます
  （CMake の `MIKUDANCESTUDIO_STATIC_CRT`、x64 の既定は ON）。

## トラブルシューティング

* 起動直後に落ちる: 画面のリフレッシュレートが 0 Hz と報告される環境（リモート画面など）では
  DXVK が落ちます。`--desktop 1600x900` を付けてください。
* 「DirectSound が生成できません」と表示される: 音声デバイスがありません。OK を押せば音なしで使えます。
* エフェクトがコンパイルできない: `--setup` で DirectX 部品を入れ直してください。
  Wine 自身の `d3dx9_43` / `d3dcompiler` では MMD のエフェクトをコンパイルできません。
* SM6 のエフェクトを使う: `dxcompiler.dll` と `dxil.dll` を EXE と同じフォルダーに置きます（Windows と同じ）。
* 詳しい記録がほしい: `WINEDEBUG=err+all DXVK_LOG_LEVEL=info VKD3D_DEBUG=warn ./mikudancestudio.sh` で起動します。
