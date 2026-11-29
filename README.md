# Render

DirectX 12 レンダラー。Visual Studio の `DirectX12.sln` から x64 の Debug / Release をビルドします。

初回ビルドの前に `powershell -ExecutionPolicy Bypass -File .\tools\restore_shader_toolchain.ps1` を実行します。
Neural BRDF / GGX の LinAlg FP16 推論には、Windows の開発者モードと SM 6.10／LinAlg 対応 GPU ドライバーが必要です。
対応環境ではプレビューの `LinAlg FP16 inference` が自動で有効になり、学習済みモデルの行列積を GPU で実行します。

| フォルダ | 内容 |
| --- | --- |
| `source` | アプリケーションの C++ ソース |
| `shader` | シェーダーのソースとコンパイル結果 |
| `asset` | モデル・テクスチャ・シーンなどの素材 |
| `External` | 外部ライブラリと SDK。Assimp ヘッダーは `include/assimp` |
| `packages` | NuGet パッケージ |
| `config/msbuild` | MSBuild の詳細設定。ルートの Directory.Build.* から読み込む |
| `tools` | ソース収集ツールと起動用 EXE のソース |
| `bin/x64/Release` | Release の起動用 `DirectX12.exe` |
| `bin/x64/Debug` | Debug の起動用 `DirectX12.exe` |
| `build/obj` | コンパイラの中間ファイル |
| `build/symbols` | デバッグ情報・リンク用ファイル |
| `build/logs` | 今回のビルド検証ログ |
| `build/archive` | 過去のログ・補助スクリプト・バックアップ・検証成果物 |
| `Data/Cache` | 実行時に生成するキャッシュ |
| `Data/Docs` | 設計・調査資料。ルートにあった調査資料は `archive` |
| `Data/Logs` | 初期化ログ・デバイス障害ログ |
| `Save` | エディター設定・保存データ |


起動用 EXE は、同じ場所の `runtime/DirectX12.exe` を実行し、終了コードを引き継ぎます。
DLL と Agility SDK は `runtime`、配布ライセンスは `licenses` に置きます。
Visual Studio のデバッグ実行では、デバッガーが本体 EXE を直接起動します。

`build` に残る機能別フォルダは、既存の検証機能が固定パスで使用する出力、または過去の調査資料です。
外部 SDK 内部と NuGet のフォルダ構成は各ツールの参照を保つため維持しています。
`.git` はバージョン履歴、`.vs` は Visual Studio の作業状態です。

ソースを一つのテキストへ集約する場合は `tools/bundle_render.ps1` を実行します。
出力は `build/reports/render_bundle.txt` です。

## 化学シミュレーション

エディターの「ウィンドウ」メニューを開き、「制作ツール」欄の「化学シミュレーション」を選ぶと、静止した希薄食塩水の拡散を濃度マップで確認できます。初期状態から 5 秒ずつ進めるか、再生倍率を指定して連続再生できます。マップ上で各セルの濃度を確認でき、下部には濃度範囲と全物質量が表示されます。

モデルは 16 × 12 × 1 mm の閉容器で、厚さ方向の濃度は一様と仮定しています。25 °C の相互拡散係数 1.65 × 10⁻⁹ m²/s を使い、初期濃度 10 mol/m³ の円形領域からの拡散を二次元格子で計算します。モデルの対象は一定温度・無流束境界での拡散です。[拡散係数の測定論文（Table I）](https://www.fisica.unam.mx/grupos/liquids2/papers/22.pdf)

## プロシージャル雲の凝結条件

「ウィンドウ」メニューの「プロシージャルクラウド」で、レイヤーごとに「凝結条件から雲を生成」を有効にできます。出発点の気温・水面基準の相対湿度・気圧から、空気が断熱上昇して飽和する高さ（LCL）を求めます。上昇できる高さが LCL を超える場合に、LCL を雲底、指定した上昇の上限を雲頂として描画します。[Romps (2017)](https://doi.org/10.1175/JAS-D-17-0102.1)

出発点の高さはシーンの Y 座標で指定し、「高度換算」で 1 ワールド単位あたりのメートル数を設定します。被覆率・密度・形状はエディターで調整します。対象は液滴が生じる断熱上昇で、上昇距離は地形や気流を計算して求める代わりに入力します。既存の環境設定では、各レイヤーの凝結モードは初期値でオフです。
