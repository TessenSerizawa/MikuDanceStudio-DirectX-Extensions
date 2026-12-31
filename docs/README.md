# 文档索引 / Documentation / ドキュメント

[中文](#中文) | [English](#english) | [日本語](#日本語)

## 中文

构建步骤见项目 [README](../README.md#building-from-source)，版本、打包与发布流程见 [RELEASES](RELEASES.md)。

### 当前维护文档

| 文档 | 内容 |
|---|---|
| [版本与发布规范](RELEASES.md) | 版本、双架构构建与回归、英文发布说明、打包和发布后核验 |
| [架构](ARCHITECTURE.md) | 子系统、模块边界与有意保留的兼容偏差 |
| [移植与验证状态](PORTING_STATUS.md) | 最近验证结果和仍未覆盖的行为 |
| [x64 兼容性基准](X64_RECONSTRUCTION.md) | 参考版本、数值兼容要求与验证记录 |
| [插件](PLUGINS.md)（日语） | `plugins` 文件夹中的 DLL 与开发用头文件 |
| [DX11 / DX12](DX11_DX12_PORTING.md)（日语） | 渲染后端（dx9/dx11/dx12）、D3D9 兼容层、SM6 效果、限制与验证 |
| [源码格式](FORMATTING.md) | clang-format、VS Code formatter 和批量格式检查命令 |
| [资源目录](../res/README.md) | 资源来源、格式与重新生成方法 |
| [内置 MMEffect](../third_party/mmeffect/README.md) | 集成方式、目录与验证边界 |
| [诊断工具](../tools/README.md)（英语） | 保留的手动审计、数据对比和 PageHeap 工具及其适用范围 |

维护规则集中在上述文档中，最新验证结果更新到移植状态。历史调查、重构过程和对齐台账可通过 Git 历史查阅；复用旧结论前须重新核对架构、参考版本和实际输入。

## English

For build steps see the project [README](../README.md#building-from-source); for versions, packaging and releases see [RELEASES](RELEASES.md).

### Maintained documents

| Document | Contents |
|---|---|
| [Versions and releases](RELEASES.md) | Versions, builds and regressions for both architectures, English release notes, packaging and checks after publication |
| [Architecture](ARCHITECTURE.en.md) | Subsystems, module boundaries and intentional deviations |
| [Porting and verification status](PORTING_STATUS.md) (Chinese) | Latest verification results and behavior not covered yet |
| [x64 compatibility baseline](X64_RECONSTRUCTION.md) (Chinese) | Reference versions, numeric compatibility requirements and verification records |
| [Plug-ins](PLUGINS.md) (Japanese) | DLLs in the `plugins` folder and the header for developers |
| [DX11 / DX12](DX11_DX12_PORTING.md) (Japanese) | Rendering backends (dx9/dx11/dx12), D3D9 layer, SM6 effects, limits and verification |
| [Source formatting](FORMATTING.en.md) | clang-format, the VS Code formatter and the batch check command |
| [Resource directory](../res/README.en.md) | Origin and formats of the resources and how to regenerate them |
| [Built-in MMEffect](../third_party/mmeffect/README.en.md) | Integration, directories and verification boundaries |
| [Diagnostic tools](../tools/README.md) | Manual audit, data comparison and PageHeap tools that were kept, and when they apply |

Audit records: [accessory playback](ACCESSORY_PLAYBACK_PARITY.en.md), [user feedback](USER_FEEDBACK_AUDIT_2026-11-01.en.md), [sdPBR480 and AVI](SDPBR480_AVI_AUDIT_2026-11-01.en.md), [internal interfaces](TYPED_INTERFACE_NATIVE_AUDIT_2026-11-02.en.md).

The maintenance rules are in the documents above, and the latest verification results go into the porting status. Earlier investigations, refactoring and alignment records can be found in the Git history. Before reusing an old conclusion, check the architecture, reference version and actual input again. Translations follow the Chinese originals; where they differ, the original applies.

## 日本語

ビルドの手順はプロジェクトの [README](../README.md#ビルド) を、バージョン、パッケージ、リリースの手順は [RELEASES](RELEASES.md) を参照してください。

### 保守している文書

| 文書 | 内容 |
|---|---|
| [バージョンとリリース](RELEASES.md)（英語・中国語） | バージョン、両アーキテクチャのビルドと回帰テスト、英語のリリースノート、パッケージ、公開後の確認 |
| [アーキテクチャ](ARCHITECTURE.ja.md) | サブシステム、モジュールの境界、意図的に残した違い |
| [移植と検証の状況](PORTING_STATUS.md)（中国語） | 最近の検証結果と、まだ検証の対象にしていない動作 |
| [x64 互換性の基準](X64_RECONSTRUCTION.md)（中国語） | 参照するバージョン、数値の互換性の要件、検証の記録 |
| [プラグイン](PLUGINS.md) | `plugins` フォルダーの DLL、開発用ヘッダー |
| [DX11 / DX12 対応](DX11_DX12_PORTING.md) | 描画バックエンド（dx9/dx11/dx12）、D3D9 互換層、SM6 エフェクト、制限と検証 |
| [ソースコードの書式](FORMATTING.ja.md) | clang-format、VS Code の整形、一括の書式検査のコマンド |
| [リソースのフォルダー](../res/README.ja.md) | リソースの出どころ、形式、作り直す方法 |
| [内蔵 MMEffect](../third_party/mmeffect/README.ja.md) | 組み込みの方法、フォルダー、検証の範囲 |
| [診断ツール](../tools/README.md)（英語） | 残してあるツール（手動の調査、データの比較、PageHeap）と、それを使う場面 |

調査の記録：[アクセサリの再生](ACCESSORY_PLAYBACK_PARITY.ja.md)、[利用者からの報告](USER_FEEDBACK_AUDIT_2026-11-01.ja.md)、[sdPBR480 と AVI](SDPBR480_AVI_AUDIT_2026-11-01.ja.md)、[内部インターフェース](TYPED_INTERFACE_NATIVE_AUDIT_2026-11-02.ja.md)。

保守の規則は上の文書にまとめ、最新の検証結果は移植の状況に反映します。過去の調査、リファクタリングの過程、一致を確認した記録は Git の履歴で確認できます。以前の結論を再利用する前に、アーキテクチャ、参照するバージョン、実際の入力を確認し直してください。翻訳は中国語の原文に合わせています。内容が違うときは、原文を優先します。
