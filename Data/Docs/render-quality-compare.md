# 描画ベンチマークの画質 A/B

既存の `DX12_RENDER_BENCHMARK=1` に次の任意設定を追加。指定しなければ従来の 1280×720・最終 PNG 1 枚。

- `DX12_RENDER_BENCHMARK_1080P=1`: 1920×1080 出力。内部は既定 576×324、`_NATIVE=1` で 1920×1080、`_250P=1` で 448×252 固定（両方有効なら 250P 優先）。
- `DX12_RENDER_BENCHMARK_CAPTURE_FRAMES=1..32`: 測定最終フレームの `final.png` を含む連続枚数。2 枚以上では `captures.csv` と `capture-1.png` 以降を追加。最初の読み戻しは最終測定フレームの描画終了後。追加フレームは時間・VRAM 集計に入れない。PNG 保存は同期するので、プロセス全体の実行時間を FPS と解釈しない。

## 例：ネイティブと低解像度からの復元を比較

プロジェクト直下、新しい PowerShell で、対応版をビルド済みの状態で実行。使用するアップスケーラーは事前にエディターで選ぶ。Python では NumPy と Pillow が必要。

```powershell
$r = 'bin/validation/render-benchmark'
$id = 'quality-' + (Get-Date -Format 'yyyyMMdd-HHmmss')
$env:DX12_RENDER_BENCHMARK = '1'
$env:DX12_RENDER_BENCHMARK_1080P = '1'
$env:DX12_RENDER_BENCHMARK_250P = '0'
$env:DX12_RENDER_BENCHMARK_CAPTURE_FRAMES = '8'
$env:DX12_RENDER_BENCHMARK_FIXED_CAMERA = '0'
$env:DX12_RENDER_BENCHMARK_WARMUP = '120'
$env:DX12_RENDER_BENCHMARK_SAMPLES = '16'
foreach ($native in '1','0') {
    $env:DX12_RENDER_BENCHMARK_NATIVE = $native
    $env:DX12_RENDER_BENCHMARK_RUN = "$id-$native"
    $p = Start-Process .\bin\x64\Release\DirectX12.exe -WindowStyle Hidden -PassThru -Wait
    if ($p.ExitCode -ne 0) { throw "Benchmark failed: $native" }
}
python -B tools/render_quality_compare.py "$r/$id-1" "$r/$id-0" --output "$r/$id-report"
```

既存の 1 枚だけの測定結果も比較できる。出力は未使用のディレクトリを指定する。候補の前後比較では共通の基準画像に対して 2 回実行する。短い測定を速度改善の根拠にしない。

- `metrics.json`: PNG の 8 bit RGB を 0～1 に正規化した MAE・RMSE・PSNR（dB、完全一致なら null）。HDR や知覚品質の評価ではない。
- `temporal_rmse`: 画素ごとの符号付き誤差（候補 − 基準）の隣接フレーム差の RMSE。単画像は null。静止時の揺れを調べるには両方で `DX12_RENDER_BENCHMARK_FIXED_CAMERA=1`。動きがある場合は輪郭のずれや残像も含み、ちらつきだけの値ではない。
- `heat-N.png` は空間誤差、`temporal-N.png` は時間差。RGB 最大絶対差を 8 倍、黒→赤→黄→白の固定スケールで表示。
- 完走、出力サイズ、フレーム、シーン署名等を照合する。連続取得では注視点も照合。単画像の注視点、材質や常駐状況、設定の一致は保証できない。同一シーン・同一アセット・同一カメラで条件を揃える。ネイティブは比較基準であり、パストレーシングの正解画像ではない。

テスト: `python -B tools/render_quality_compare_test.py`。C++ は VS 開発者プロンプトで `cl /std:c++20 /EHsc /utf-8 tools\render_quality_plan_test.cpp` 後に生成 EXE を実行する。
