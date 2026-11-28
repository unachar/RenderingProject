# Neural BRDF

マテリアルエディタのプレビュー設定で **Neural BRDF / GGX** を開く。**Start new** で固定シードから学習し、**Preview** で参照 GGX、ニューラル推論、左右比較、誤差ヒートマップを切り替える。左右比較は左が参照、右がニューラル推論。プレビュー球には選択中のアセットの Base Color、Metallic、Roughness を使う。ドラッグで光の向き、ホイールで倍率を調整できる。ニューラルパネルを閉じると通常のマテリアルプレビューに戻り、トレーニングの Dispatch は開いている間だけ行う。

**Pause** と **Resume** は同じ重みと Adam のモーメントから学習を継続する。**Save checkpoint** は最後に GPU フェンスで完了を確認したステップを `Save/Neural/ggx.nmodel` に保存する。チェックポイントにはネットワーク構造、入力変換、出力の定義、FP32 重みとバイアス、Adam の状態、ステップ、損失、学習率を含める。**Load checkpoint** は検証済みのモデルを次のフレームで GPU に転送し、停止状態で復元する。

## 実装の範囲

- `NeuralMlp.slang` の 1→8→1 MLP は、既存の等方 GGX 分布の分母を構成する二項の比から、対数空間の補正量を近似する。スミスの遮蔽項、フレネル項、拡散項は解析式で評価する。入力域の外側、モデルが未学習の場合、非有限値を検出した場合は参照式を使う。
- プレビューでは予測分布を参照 GGX 以下に制限する。同じ方向対を入れ替えても分布項は変わらず、鏡面項は対応する参照式のエネルギーを超えない。BSDF サンプリングと PDF の変更は後続工程に属する。
- 1 ステップは GPU 上で生成する 64 サンプルのバッチ。Slang の逆モード自動微分、ワークグループ内の勾配集約、個別勾配のクリップ、RTXNS の Adam を使う。独立した 64 点で対数補正の MSE を測る。別の材質、画像、実シーンへの汎化を測る指標には画像・シーンの検証が必要になる。
- GPU 時間は既存のグラフィックスキューのタイムスタンプから取得する。学習時間はそのフレームで記録した全学習 Dispatch、プレビュー時間は選択中の表示モードの Dispatch を含む。直近の学習時間を使って次のフレームのステップ数を調整する。最小 1 ステップのため厳密な時間上限ではない。表示するメモリは D3D12 が報告するモデルの既定ヒープ割当サイズで、プレビューターゲットは既存のものを使用する。
- 学習と BRDF の評価は FP32。ネイティブ FP16 と対応 PSO が利用できる場合、プレビューの MLP 演算を **FP16 inference** で切り替えられる。Cooperative Vector の旧プレビュー ABI の照会結果を表示する。Tensor Core、FP8、Shader Model 6.10 の Linear Algebra を使った実行経路は未導入。

## エンジンとの接続

`DirectX12.vcxproj` の既存 Slang ターゲットが学習とプレビューの DXIL を生成する。`RenderFrame::EndDraw` の既存マテリアルプレビュー呼び出しで GPU 処理を記録し、`FrameConstants` のヒープ、GraphicsDevice のフレームフェンス、既存のプロファイラ、`WriteAssetFile` のアトミック保存を利用する。可視プレビューの GPU リソースはレンダラー終了時に解放する。

シーンへの接続を検討する際の入口は、`framepipeline` / `rendergraph`、`SurfaceLighting.hlsli` と Deferred/GBuffer、`materialgraphcompiler` / `materialgraphshader`、`texturemanager`、`raytracing` と SHaRC、`temporalupscaler` / `spatialupscaler` / `dlssupscaler`。このプレビューのモデルをこれらの本番パスへ接続するには、用途ごとに入力と出力の契約、品質評価、GPU 予算を追加する必要がある。

## 実機での測定

GeForce RTX 3050 Laptop GPU（4 GiB）、ドライバー 617.14、Release x64。DX12 デバイスの Shader Model は 6.8 で、ネイティブ FP16 を確認した。同梱 RTXNS の旧 Cooperative Vector 向け構成は Agility SDK 1.717.0-preview と対応 DXC を想定しており、エンジンは SDK 715 と DXC 1.9.2602.24 を使用する。Microsoft の Linear Algebra プレビューの前提も異なる。[DirectX Linear Algebra の互換性要件](https://devblogs.microsoft.com/directx/d3d12-linalg-preview/)

| 項目 | 実測値 |
| --- | --- |
| GPU 検証 MSE（16 → 1,200 ステップ） | 0.04495621 → 0.00007987 |
| CPU 検証 MSE（保存時の重みで同じ 64 点を再評価） | 0.00007927 |
| CPU での等方 GGX 分布項の相対誤差（入力域 4,097 点、分母の下限を適用する前） | 平均 0.49%、最大 1.57%、非有限値 0 件 |
| GPU 学習（1 フレーム 16 ステップ） | 0.048–0.049 ms |
| GPU プレビュー（512×512） | FP32 左右比較 0.011–0.012 ms、FP16 誤差表示 0.016–0.017 ms |
| モデル用 D3D12 既定ヒープ割当 | 64 KiB |

CPU の検証には保存した 1,200 ステップ目の重みを使用した。GPU のログはそのステップで Adam を適用する直前の損失を記録するため、比較した重みが 1 ステップ異なる。固定シードで 2 回学習したチェックポイントは SHA-256 が一致した。保存、再読込、一時停止と再開、左右比較、FP16、誤差ヒートマップをエディタ上で確認した。学習・推論後に **GPU details → Report DirectX 12 errors** で取得した Debug Layer のエラーは 0 件だった。プレビュー時間には球のシェーディングと画像出力が含まれるため、MLP 単体や本番シーンの性能比較には別途計測が必要になる。

## 参照とライセンス

| 参照 | リビジョン | 利用箇所 |
| --- | --- | --- |
| [NVIDIA RTX Neural Shading SDK](https://github.com/NVIDIA-RTX/RTXNS/tree/1a2513120190a43f61c23590811a8b80ec914bd7) | 上流 v1.3.1 `1a2513120190a43f61c23590811a8b80ec914bd7`。ローカルの同梱ツリー `7d17def7f4f5543f1742f50dd4980945d04bbdf8` | `src/NeuralShading_Shaders/Optimizers.slang` の `AdamAccessor` を同梱版から import。`SimpleTraining_Training.slang`、`SimpleTraining_Optimizer.slang`、`ShaderTraining/computeTraining.slang` と NVRHI の `d3d12-device.cpp` を参照。モデル、学習サンプル生成、リソース連携はエンジン側の実装。NVIDIA RTX SDKs License。 |
| [Slang](https://github.com/shader-slang/slang/releases/tag/v2025.23.1) | v2025.23.1 `d022f0bd1320bd07c9fcc6af57afdd0dce79e92f` | 同梱の Slang コンパイラ、公式の `bwd_diff` と `IDifferentiable` の仕様、DXIL ターゲット。同梱ライセンスは Apache-2.0 with LLVM exception。 |
| [RenderingProject](https://github.com/unachar/RenderingProject/tree/dev_main) | 作業開始時 `074cdea9aa30fe146161ca2038fd42ddcd03110f` | `SurfaceLighting.hlsli` の等方 GGX を教師式の基準に使用。既存のマテリアルプレビュー、資源管理、アセット保存を呼び出す。 |

This software contains source code provided by NVIDIA Corporation.
