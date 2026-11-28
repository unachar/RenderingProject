# 科学ベースの雲（大気・雲解像モデル）

ワールド共通の大気状態から、雲の発生条件と形状を物理モデルで求める。設定はEditorの **科学設定** ウィンドウにまとめ、Procedural Cloud側には描画範囲・品質・光学の表示設定だけを残す。

## 構成

- `source/science/core/`
  - `unitsystem.h`: SI定数と単位変換。
  - `scientificfield.h`: 単位とスタッガー位置を持つ3Dスカラー場。
  - `conservationvalidator.h`: 保存量の残差。
  - `simulationgraph.*`: 依存関係のトポロジカル順序。
  - `simulationscheduler.*`: 系ごとの更新頻度（Multi-rate）と物理時間の再生倍率。
  - `scienceengine.*`: 共有状態と、ソルバーの登録先。
- `source/science/matter/substancedatabase.*`: 乾燥空気、水蒸気、液体の水の物性値と出典。飽和水蒸気圧と潜熱も扱う。
- `source/science/meteorology/atmospherestate.*`: 静水圧平衡の鉛直プロファイルと、地表空気塊の診断（LCL / LFC / EL / CAPE / CIN）。
- `source/science/meteorology/cloudsimulation.*`: 3D湿潤Boussinesq雲解像モデル（CPU、10 Hz、非同期）。
- `source/editor/editorscience.cpp`: 「科学設定」ウィンドウ。
- 描画への接続は以下の2ファイル。
  - `cloudrenderer.cpp`: スナップショットを R16F の3Dテクスチャ（消散係数 σ [1/m]）へアップロードし、Base Noiseのスロットへ差し替える。
  - `CloudMedium.hlsli`: シミュレーションのサンプリングと、近似Mie位相関数。

## モデルと出典

| 項目 | モデル | 出典 |
| --- | --- | --- |
| 飽和水蒸気圧・潜熱・LCL | 解析式 | Romps (2017) *J. Atmos. Sci.* 74, 3891 |
| 大気プロファイル | 混合層 → 自由対流圏 → 逆転層 → 対流圏界面（等温）。静水圧をHeun法で積分 | 標準的な構成 |
| 力学 | MAC格子 64×48×64、等方セル。RK2セミラグランジュ移流（Stam 1999）、全球質量補正、赤黒SOR圧力投影 | MicroHH / Stam |
| 乱流 | Smagorinsky–Lilly（Cs=0.18、Pr=1/3） | Lilly (1962) |
| 浮力 | θ_v' の水平平均からの偏差、凝結物の荷重 | Boussinesq近似 |
| 雲微物理 | Kessler暖かい雨（飽和調整、自動変換、併合、雨の蒸発、終端速度による落下） | Kessler (1969)、Klemp & Wilhelmson (1978)、WRF `module_mp_kessler` |
| 地表と放射 | 顕熱・潜熱フラックス（不均一パターン付き）と一様な放射冷却 | 設定値 |
| 光学 | σ = 3·LWC / (2 ρw r_e)。r_e は数濃度 N から k=0.8 で求め、雨は Marshall–Palmer 分布 | Martin et al. (1994) |
| 位相関数 | HG + Draine の近似Mie。有効粒径 d の関数 | Jendersie & d'Eon (2023) "An Approximate Mie Scattering Function for Fog and Cloud Rendering" |

## 更新頻度と時間

物理時間は描画フレームから切り離し、`TimeScale`（初期値30）で進める。雲モデルの目標は10 Hzで、1ステップは別スレッドで計算する。主スレッドは完成したスナップショットだけを読む。未処理の物理時間は120 sで打ち切る。大気設定を変更すると、モデルは初期化し直す。

## 検証（単体ハーネス、初期設定）

- LCLは約750 m。雲底は0.8〜1 km、雲頂は1.2〜2.3 kmで、逆転層に抑えられる。
- 上昇流は3〜6 m/s、雲量は2〜9%で、弱い霧雨が降る。
- 水の総量の相対残差は約1e-6（質量補正後）。
- 1ステップは約50〜60 ms（並列実行時）。

## 見た目の調整（繰り返しと角ばり）

- **繰り返し**
  - 計算領域は水平に周期境界なので、敷き詰めると領域幅（初期値 6.4 km）ごとに同じ雲が並ぶ。
  - 対策として「繰り返しのずらし」と「ずらしの周期」を用意した。周期の長いノイズで読み出し位置を水平にずらし、隣の領域と違う部分が見えるようにする。
  - ずらしは高さによらず同じにしているので、雲の柱は切れない。
  - ずらしの模様はワールドに固定している。そのため、風で流れる雲はゆっくり変形する。
- **角ばり**
  - 格子は 100 m（64 セル）で、小さな積雲は数セルしかない。線形補間では格子の面が見える。
  - 対策として、3 次 B スプライン補間（Sigg & Hadwiger 2005）と「水平セル数」（32〜128）を用意した。
  - 単体ハーネスでは 96 セルも同じ挙動だった（雲底 0.93 km、雲頂 2.3〜2.4 km、水の収支のずれ 3e-6）。1 ステップは 210〜300 ms で、64 セルの 3.5〜4 倍かかる。
- **輪郭とみなす消散係数**：格子より細かいノイズを強く効かせる範囲。以前は 0.05 /m に固定していた。

## 制限

- Boussinesq（浅い）近似のため、深い対流は定量的に扱えない。氷相も未実装。
- ソルバーはCPUで動く。GPU移植と、Sparse Grid / AMR は未着手。
- 多重散乱はオクターブ近似（Wrenninge）で、Ambientは経験的な項。
- Procedural Cloudの風は、従来の検証との互換性を保つため独立したまま。
