# ソースコードの書式

[中文](FORMATTING.md) | [English](FORMATTING.en.md) | 日本語

ルートの `.clang-format` では、4 つの空白によるインデント、100 桁、同じ行に置く波括弧に統一しています。Windows のヘッダーの依存関係やオリジナルのテキストのバイト列が変わらないように、include の順序、コメントの内容、文字列リテラルはそのまま残します。`.gitattributes` は、対象のソースの改行を LF に固定します。Windows の Git が改行を変換して、書式の検査が繰り返しエラーになるのを防ぐためです。

VS Code では Microsoft の C/C++ 拡張機能（`ms-vscode.cpptools`）の clang-format を使い、C/C++ ファイルを保存時に自動で整形します。`.inc` は C++ として扱います。リポジトリで共有するのは `.vscode/settings.json` と推奨する拡張機能だけで、ほかの個人用の IDE のファイルは引き続き無視します。

プロジェクトのルートで実行します。

```powershell
# Format sources under include/mikudancestudio and src (including .inc)
python scripts/format_sources.py

# Check only; return a nonzero exit code on formatting violations
python scripts/format_sources.py --check
```

スクリプトは VS Code の C/C++ 拡張機能に付属する clang-format を優先して使い、次に PATH と Visual Studio の C++ Clang ツールを探します。設定は clang-format 19 以降に対応しています。別のマシンでも出力を完全に一致させたい場合は、同じバージョンを使ってください。`--clang-format PATH` でプログラムを指定することもできます。今回は拡張機能に付属する clang-format 23.1.0 を使いました。

対象は `include/mikudancestudio` と `src` の 2 つのフォルダーにある C/C++ のヘッダー、実装ファイル、`.inc` だけです。サードパーティーのフォルダー、リソースファイル、`.def` のエクスポート表は対象に含みません。
