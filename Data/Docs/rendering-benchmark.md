# 固定条件の描画ベンチマーク

## 実行

通常の性能基準取得:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/measure-rendering.ps1 -Configuration Release
```

既に同じソースでビルド済みなら`-SkipBuild`を付ける。既定は各プロセスで120フレームの準備後に600フレームを測り、baseline→candidate、candidate→baselineの計4プロセスを実行する。指定しなければ両者は同じバイナリで、性能改善の主張ではなくA/Aのばらつき測定になる。

短い診断だけを行う場合:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/measure-rendering.ps1 -Configuration Debug -WarmupFrames 8 -MeasuredFrames 16 -Pairs 1
```

この短いDebug実行をReleaseの採用証拠には使わない。PowerShellのExecutionPolicy変更はこの子プロセスだけに適用し、マシンの設定は変更しない。

## 固定する条件

- 同じ起動シーンと保存設定をプロセスごとに読み直す。
- 出力1280×720、内部384×216（縦横とも30%）。実際の測定フレームが異なるサイズなら失敗する。
- シミュレーションのdeltaは1/60秒。カメラは保存された初期位置を基点に、フレーム番号から計算する同じ経路を通る。
- ユーザー入力によるカメラ操作とロックオンを止め、太陽の時刻進行を停止する。
- VSync、FPS上限、自動品質調整を無効化し、保存設定の初回読込後も毎フレーム再適用する。
- 通常の検証モードと同時実行しない。設定ファイルの自動保存を無効にし、スクリプト終了時に元の設定ファイルとプロセス環境を復元する。

シーン全体の画質 fixture は今後追加する。現在の再生署名はエンティティIDとTransformの位置・回転・スケールを検査するもので、全マテリアル、全テクスチャの常駐状態や画像一致を証明するものではない。

## 記録と解釈

出力先は`bin/validation/render-benchmark/<run-id>/`。

| ファイル | 内容 |
| --- | --- |
| `manifest.json` | バイナリSHA256、アダプター、ドライバー、ビルド構成、条件、設定SHA256 |
| `settings.cfg` | ファイル保存を伴わず取得したプロジェクト設定 |
| `frames.csv` | Serial、再生フレーム、フレーム間隔、CPUフレーム/描画、GPU、有効性、再生署名、実サイズ、VRAM |
| `passes.csv` | パスごとのinclusive/self、有効イベント数、欠落イベント数 |
| `summary.json` | 有効件数、平均時間、1% Low、収集完了フラグ |
| `init_log.txt` | そのプロセスのログだけを切り出したもの |

`FrameMs`はGame::Run終了点間の実時間で、ゲーム用deltaの100msクランプを使用しない。`CpuFrameMs`は更新・描画・Present待ちを含むGame::Runの経過時間であり、CPUのアクティブ命令実行時間ではない。`CpuRenderMs`は描画記録区間。いずれもGPU回収時点の値ではなく、同じSerialへ保存された値を使う。

GPUはdirect queueのフレームコマンド区間を測る。テクスチャ転送から最終UI・Present用バリアまで含める。別キューの独立した総実行時間や、キューをまたぐ全体のクリティカルパスをこの値だけで証明しない。P4でGPUタイムラインと実際の重なりを検証する。

1% Lowは最も遅い`max(1, ceil(N/100))`フレームの平均時間を取り、その逆数をFPSへ換算する。GPU欠落は0msにしない。同名パスの一部だけが有効な場合、パス全体のGPU集計は`null`にする。

VRAMはDXGIが返すプロセスのlocalメモリ使用量と予算。エンジンの管理割当量、実レイ数、NRD内部の棄却率は現在未取得のため`null`。GPU時間・VRAM・CPU時間は違う指標として比較する。

比較スクリプトは設定、実サイズ、再生署名、件数を確認し、平均と1% LowをCSVから独立に再計算する。条件が違う場合やGPUサンプルが足りない場合は比較を失敗させる。比較JSONの`AdoptionProven`は現在常にfalseであり、画質・ちらつき・残像の検証を置き換えない。

別バイナリを指定する場合も、実行時のシェーダー・アセットは同じ作業ディレクトリから読む。過去のシェーダー版との比較には使わず、今後追加する同一バイナリ内の独立した機能切替、または完全な実行時アセット一式で比較する。

## Custom TSR のニューラル補助を比較する

シェーダーの小型 MLP（`shader/hlsl/TsrNeuralAssist.hlsli`）は、合成データで学習した重みを、エディターが実際に表示する視点の描画結果でファインチューニングしている。出力は履歴の重み補正と、既存の空間再構築へブレンドする補助 AA の強さ。履歴の深度検査を通過した画素の一部だけで計算し、追加のテクスチャや描画パスは使わない。エディターの Custom TSR 設定にある「ニューラル補助超解像・AA」で切り替えられる。

同じビルドの既存の時間安定性検証を 2 回実行する。測定結果は `build/temporal-lighting/neural-tsr-0/` と `build/temporal-lighting/neural-tsr-1/` に出力される。

```powershell
$env:DX12_GI_TEST = '4'
$env:DX12_VALIDATION_MODE = '1'
$env:DX12_STARTUP_SMOKE_FRAMES = '512'
foreach ($mode in '0', '1') {
    $env:DX12_TSR_NEURAL_ASSIST = $mode
    $env:DX12_TEMPORAL_RUN = "neural-tsr-$mode"
    $run = Start-Process .\bin\x64\Release\DirectX12.exe -WindowStyle Hidden -PassThru -Wait
    if ($run.ExitCode -ne 0) { throw "Temporal lighting validation failed ($mode)" }
}
```

### 補助の重みをファインチューニングする

`DX12_GI_TEST=6` の取得ハーネス（`source/core/tsrneuralcapture.cpp`）は、視点ごとに解像度 100%・ジッター 64 位相の平均を参照画像にし、解像度スケール 25% と 50% で TSR を収束させてから、補助を通った画素の特徴量と最終ブレンドの入力を `records.bin` に書き出す。全画素と補助画素の誤差（Reinhard 後の輝度 RMSE）は `summary.csv` に出る。カメラは静止させるため、動きの特徴量はデータに含まれない。

`DX12_TSR_CAPTURE_LIVE=1` では検証モードを使わずに起動し、エディターが復元した表示中のカメラ（視点 0）と、注視点の周りに ±8° 回した視点を使う。通常起動はエディターのレイアウトとプロジェクト設定を `Save/` に書き戻すため、実行前に `Save/` を退避し、終了後に戻す。要約を書いた後の終了処理が止まる場合があるので、`summary.csv` ができたらプロセスを終了してよい。

```powershell
Copy-Item -Recurse Save build\Save-backup
$env:DX12_GI_TEST = '6'
$env:DX12_TSR_CAPTURE_LIVE = '1'
$env:DX12_STARTUP_SMOKE_FRAMES = '1200'
$env:DX12_TSR_CAPTURE_OUTPUT = 'build/tsr-neural/live-base'
Start-Process .\bin\x64\Release\DirectX12.exe -WindowStyle Hidden
# summary.csv ができたらプロセスを終了し、Save/ を build\Save-backup から戻す。
python -I tools/tsr_neural_finetune.py build/tsr-neural/live-base --output shader/hlsl/TsrNeuralAssist.hlsli
```

シーンを指定する場合は `DX12_TSR_CAPTURE_LIVE` を外し、`DX12_VALIDATION_MODE=1` と `DX12_TSR_CAPTURE_SCENE`（例：`asset/Scenes/terra.scene`）を設定する。この場合はシーンに保存されたカメラを基準に ±20° の視点を使う。学習スクリプトは視点 2 を検証用に除外し、記録した履歴を固定した 1 フレームの近似で学習する。重みを変えたら同じ取得を再実行し、`summary.csv` の誤差で実際の効果を確かめる。

2026-11-29 の terra（エディターの表示視点）での結果を示す。RTX 3050 Laptop GPU、Release x64 で、各条件 2 回の平均。実行ごとのばらつきは約 0.6〜0.8%。

| 解像度スケール | 全画素 RMSE（元 → 調整後） | 補助画素 RMSE（元 → 調整後） |
| --- | --- | --- |
| 25% | 0.01308 → 0.01268（−3.1%） | 0.02137 → 0.01976（−7.5%） |
| 50% | 0.01214 → 0.01179（−2.9%） | 0.02507 → 0.02393（−4.6%） |

学習に使っていない構図では、GlovalIlmination の補助画素が −3.6%、terra のシーンカメラが全画素 −4.8%・補助画素 −7.2% だった。Materials は全画素 +5.1%、補助画素 −0.6% で、このシーンの実行ごとのばらつき（全画素で約 5%）と区別できない。

DXR の比較では、環境変数 `DX12_NEURAL_RAY_SAMPLING` と `DX12_NEURAL_GI_VISIBILITY` をそれぞれ `0` または `1` に設定する。Ray Sampling は MegaLights のライト選択、有限サイズのローカルライトの影、粗い面の反射に適用する。GI Visibility は Realtime GI のバウンス先に適用する。両方を有効にした比較に加え、影・反射と GI の影響を個別に測定する。

## 単体検証

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/test-rendermeasurement.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/test-renderbenchmark-comparison.ps1
```

遅延/順序違い/重複Serial、ウォームアップ境界、最終GPU結果、欠落値、同名部分集計、1% Low、設定/サイズ/再生状態の不一致、偽の集計、ゼロGPU時間の相対比を検証する。

## GPU フレームの変更前後を直接比較する

`tools/render_gpu_frame_compare.py` はネイティブエンジンの GPU タイムスタンプを CSV から再集計する。外部 Python ライブラリは不要。変更前 / 後でそれぞれ完全にビルドした実行時ディレクトリを使うこと。exe だけを入れ替えて古い CSO や新しい CSO を共有してはならない。

1. 両方で同じシーン・描画設定を保存する。Forward+ と Deferred は別々の比較として実施する。
2. 両方を同じアダプター・ドライバー・電力設定で Release ビルドする。他の GPU 負荷を避ける。
3. 例えば実解像度 1920×1080、120 フレーム準備、600 フレーム測定なら、各ビルドのルートから以下を実行する。実行前に Save/ を自分でバックアップする。

```powershell
$env:DX12_RENDER_BENCHMARK = '1'
$env:DX12_RENDER_BENCHMARK_NATIVE = '1'
$env:DX12_RENDER_BENCHMARK_1080P = '1'
$env:DX12_RENDER_BENCHMARK_WARMUP = '120'
$env:DX12_RENDER_BENCHMARK_SAMPLES = '600'
$env:DX12_RENDER_BENCHMARK_CAPTURE_FRAMES = '8'
$env:DX12_BENCHMARK_LIGHTING_WORKLOAD = 'saved'
$env:DX12_RENDER_BENCHMARK_RUN = 'baseline-a'
$proc = Start-Process .\bin\x64\Release\DirectX12.exe -Wait -PassThru
if ($proc.ExitCode -ne 0) { throw 'Benchmark failed' }
```

変更後は `DX12_RENDER_BENCHMARK_RUN` を `candidate-a` など未使用の名前にして実行する。逆順でも測定して熱やクロックの偏りを確認する。同一 PowerShell 内で比較した後は設定した環境変数を削除する。

```powershell
python tools/render_gpu_frame_compare.py <baseline-run-dir> <candidate-run-dir>
python tools/render_quality_compare.py <baseline-run-dir> <candidate-run-dir> --output <new-quality-report-dir>
```

比較条件・有効件数・CSV と summary の整合性・各フレームのシーン署名と照明状態を確認する。GPU 平均、p95、最遅 1% の平均、GPU 3/5ms の到達有無と各パスの exclusive 時間差を出力する。ただしパスが存在しない/欠落したフレームを 0ms と仮定しない。パスは異なる区切りで記録される場合があり、差の合計はフレーム全体の差とは限らない。ドライバー、アセットの全内容、画質、複数キューのクリティカルパスはこの比較だけでは証明できない。結果に `quality_verified=false` と明示するため、画質比較は別ツールと実画面で確認する。
