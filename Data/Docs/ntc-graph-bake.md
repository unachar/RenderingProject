# Graph Bake のニューラル圧縮を試す（オフライン、任意）

不透明マテリアルのベイク結果をまとめて NVIDIA RTXNTC で圧縮し、保存した NTC から通常のミップ付き DDS に戻す比較用ツールです。エンジンや既存のアセットは書き換えません。現状のランタイムは NTC を直接読みません。DDS を使った場合の VRAM は通常の BCn 相当であり、NTC のファイルサイズまで減るわけではありません。

## 試し方

リポジトリ直下の PowerShell で実行します。最初は Python 3.10 以降の標準ライブラリだけで、対象ファイルとチャンネルを確認できます。`--plan` は書き込みも GPU 処理も行いません。

```powershell
$base = 'asset/Material/Obsidian_GraphBake/Obsidian_BaseColor.png'
python -B tools/ntc_graph_bake.py $base --plan
```

実変換には別途 [RTXNTC v0.10.1-beta](https://github.com/NVIDIA-RTX/RTXNTC/releases/tag/v0.10.1-beta) の公式 ntc-cli.exe と付属ライブラリ、CUDA 対応の NVIDIA GPU、BCn 出力用の Vulkan または DX12 が必要です。実行ファイルは信頼できる配布元から取得し、その場所にパスを合わせてください。自動取得は行いません。

```powershell
python -B tools/ntc_graph_bake.py $base --cli 'C:\RTXNTC\ntc-cli.exe' --output build/ntc/Obsidian --bpp 5 --backend vk
```

- `--bpp` は全マップをまとめた目標レート（1～20、既定 5）。GPU メモリの少ない環境では最初に小さな画像を試してください。`--backend` は DDS 出力用で、既定は `vk`、別の選択肢は `dx12` です。
- `--no-coopVec` を明示すると、DDS を書き出す復元段だけで Cooperative Vector を使わず、DP4a の互換経路を選びます。DX12 LinAlg のプレビュー要件を満たさない環境や、Vulkan の Cooperative Vector を使わずに比較するときに指定できます。未指定なら従来どおりです。圧縮段の CUDA 要件は変わらず、CLI・DLL の自動導入や失敗時の自動再試行も行いません。[NVIDIA の対応方式と既知の問題](https://github.com/NVIDIA-RTX/RTXNTC/blob/v0.10.1-beta/README.md#choosing-the-inference-interface)
- 出力先は入力と同じドライブ上の**未作成のフォルダ**を指定します。変換中に CLI が失敗した場合や DDS の形式・寸法・ミップデータ長に問題がある場合は、結果フォルダを公開しません。
- 入力は同じフォルダ、同じ接頭辞、同じ解像度の RGB/RGBA 8-bit PNG。BaseColor は必須で、他は存在するものだけを使います。サイズが違う場合は同じ解像度で再ベイクしてください。

| Bake 名 | 使用チャンネル | 出力 |
|---|---|---|
| BaseColor | RGB（sRGB） | BC7 sRGB |
| Normal | RG（法線 XY） | BC5 |
| MetallicRoughness | R＝金属度、G＝粗さ（このエンジンの配列） | BC5 |
| AO | R | BC4 |

**アルファは保存しません。** 透過・切り抜き用途には使わないでください。16-bit Height、Emissive とその強度情報も対象外です。

## 出力と比較

- `manifest.json`: 元画像への相対パスとチャンネル設定。`material.ntc`: 非可逆圧縮したテクスチャセット。
- `dds/*.dds`: NTC から復元した BCn 画像。比較するときはマテリアルを複製して各スロットに手動で割り当て、光沢や法線・色のずれを見てください。元の PNG とアセット GUID は変更しません。
- `report.json`: `input_png_bytes` は使用した PNG、`ntc_bytes` は NTC 単体、`dds_bytes` は DDS の合計、`combined_bytes` は NTC と DDS を両方残した場合の合計です。JSON は集計外です。NTC 単体とミップ付き DDS の差が保存容量の比較対象です。両方を配布すれば DDS 単独より大きくなります。

## 検証範囲

```powershell
python -B tools/ntc_graph_bake_test.py -v
```

テストは一時フォルダで CLI 呼び出しをスタブに置き換え、引数、形式検査、集計と異常終了時の処理を確認します。実際の圧縮・復元、画質やエンジン上の表示を保証するものではありません。GPU で確認するには上記の変換コマンドで生成した DDS とレポートを確認してください。

参照：[公式 CLI 手順](https://github.com/NVIDIA-RTX/RTXNTC/blob/v0.10.1-beta/docs/CommandLineTool.md) / [Manifest 仕様](https://github.com/NVIDIA-RTX/RTXNTC/blob/v0.10.1-beta/docs/Manifest.md) / [BCn 自動選択](https://github.com/NVIDIA-RTX/RTXNTC/blob/v0.10.1-beta/tools/cli/NtcCommandLine.cpp#L631-L652) / [DDS ヘッダー](https://github.com/NVIDIA-RTX/RTXNTC/blob/v0.10.1-beta/tools/cli/Utils.cpp#L49-L71)
