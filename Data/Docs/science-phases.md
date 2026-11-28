# 科学計算フェーズ 1–6（ScienceStudio）

雲以外の科学計算をフェーズごとにまとめる。雲解像モデルと水循環は [science-clouds.md](science-clouds.md) を参照。
操作・可視化・検証は Editor の **ScienceStudio** ウィンドウで行う。ワールド共通の大気と時間は **科学設定** ウィンドウで設定する。

## 時間の進め方

- 系はどれも `SimulationScheduler` に登録する。描画フレームとは独立した更新頻度（Multi-rate）で呼ばれる。
- 雲と熱伝導は、ワールドの時間倍率を掛けた物理時間で進む。
- 燃焼（ms）、腐食（年）、天体（日）などは実時間と尺度が大きく違う。これらは `UsesWallClock()` で実時間を受け取り、系ごとの「1 秒あたり」の倍率で進む。
- **Simulation LOD**：主スレッドの負荷が予算 [ms/s] を超えると、重要度の低い系から更新頻度を下げる（最小 0.1 倍）。予算は ScienceStudio の「プロファイラ」で設定する。

## フェーズとファイル

| Phase | 内容 | ファイル（`source/science/`） |
| --- | --- | --- |
| 1 | 場・単位・物質・依存グラフ・保存則 | `core/`（`scientificfield.h`, `unitsystem.h`, `simulationgraph.*`, `simulationscheduler.*`, `conservationvalidator.h`, `validationreport.h`, `fieldslice.h`）, `matter/` |
| 2 | 熱伝導・放射・蒸発/凝結・融解/凝固 | `thermodynamics/heatsolver.*`, `heatsimulation.*` |
| 3 | 移流・拡散・浮力、雲・雨・雪・霧・水循環、GPU | `meteorology/cloudsimulation.*`, `gpu/`（`transportreference.*`, `computesolver*`, `simulationlod.*`, `sparsefield.h`）, `shader/hlsl/ScienceTransportCS.hlsl` |
| 4 | 反応速度・燃焼・酸化・腐食・Science Material・反応拡散 | `chemistry/`（`thermochemistry.*`, `reactionkinetics.*`, `reactiondiffusion.*`, `corrosion.*`, `chemistrysimulation.*`）, `materials/sciencematerial.*` |
| 5 | 分光・薄膜干渉・コースティクス・蜃気楼・地形侵食 | `optics/spectral.*`, `optics/geometricoptics.*`, `geology/erosion.*` |
| 6 | 電磁場・プラズマ・天体・生物の成長・自動微分・代理モデル | `physics/electromagnetics.*`, `physics/gravity.*`, `biology/growth.*`, `learning/autodiff.*` |
| 統合 | Phase 5–6 の実験場、エンジン登録 | `core/laboratory.*`, `core/scienceengine.*` |

Editor 側は `source/editor/editorsciencestudio.cpp` に置く。中身は検証、FieldVisualizer、SimulationProfiler、物質の一覧。

## モデルと出典

| 現象 | モデル | 出典 |
| --- | --- | --- |
| 熱伝導・相変化 | エンタルピー法の有限体積法。面の熱コンダクタンスは調和平均。 | Incropera, *Fundamentals of Heat and Mass Transfer* |
| 表面の熱収支 | 対流、灰色体放射、日射、Lewis の類推による蒸発。結露は膜として保持する。 | 同上 |
| 熱化学 | Shomate 式（CH₄, O₂, N₂, CO₂, H₂O） | NIST WebBook（Chase 1998） |
| 燃焼 | CH₄ の 1 段総括反応。A = 1.3e8、Eₐ = 48.4 kcal/mol、次数 −0.3 / 1.3。断熱・定圧で扱う。 | Westbrook & Dryer (1981) |
| 反応拡散 | Gray–Scott。周期境界、拡散と反応の両方の安定条件で刻む。 | Pearson (1993) |
| 鋼の大気腐食 | 1 年目の腐食速度は線量応答関数で求める。長期は D = r t^0.523。 | ISO 9223:2012 / ISO 9224:2012 |
| シリコンの熱酸化 | Deal–Grove（乾燥 O₂）。初期膜厚を τ で扱う。 | Deal & Grove (1965) |
| Science Material | 鋼は錆の被覆率から色・粗さを決める。シリコンは酸化膜の薄膜干渉で色を決める。 | 本ドキュメント「制限」を参照 |
| 等色関数 | CIE 1931 の多峰ガウス近似 | Wyman, Sloan & Shirley (2013) |
| 薄膜干渉 | Airy の式（垂直入射、複素屈折率の基板） | Born & Wolf |
| ガラスの分散 | BK7 の Sellmeier 式 | SCHOTT データシート |
| コースティクス | 水面の高さ場から光子を追跡する。Snell の法則と Fresnel 透過率を使う。 | — |
| 蜃気楼 | 層状大気の光線方程式（RK4）。(n−1)·10⁶ = 77.6 p/T | Smith & Weintraub (1953) |
| 地形侵食 | 熱侵食（安息角）と格子上の流水・土砂運搬。境界は閉じている。 | 簡略モデル |
| 電磁場 | 2 次元 FDTD（TMz、Yee 格子）。真空で、外周は完全導体。 | Yee (1966)、Taflove & Hagness |
| プラズマ | 1 次元静電 PIC（CIC、蛙跳び法）。単位は規格化。 | Birdsall & Langdon |
| 天体 | N 体の速度 Verlet。内側の太陽系は円軌道・同一平面で近似する。 | NASA Planetary Fact Sheet |
| 生物の成長 | Monod 式と基質の拡散 | Monod (1949) |
| 自動微分 | 逆モードのテープ方式。微分可能な 1 次元熱伝導で逆問題を解く。 | — |
| 代理モデル | 1-16-1 の tanh ネットを Adam で学習し、ln e_s(T) を近似する。 | Bolton (1980)、Kingma & Ba (2015) |

## 検証（単体ハーネス、2026-11-28）

ScienceStudio の「検証」タブで同じ検証を実行できる。ハーネスでは全項目が合格した。

| 項目 | 計算値 | 期待値 |
| --- | --- | --- |
| 半無限固体の対流境界（5 cm） | 51.820 °C | 51.818 °C |
| Stefan 問題の融解前線（2 時間） | 16.73 mm | 16.62 mm |
| 断熱火炎温度（CH₄–空気、φ = 1） | 2327 K | 2328 K（解離なし） |
| 元素の保存（燃焼） | 0 | 0 |
| Gray–Scott（F = k = 0）の u + v の総量 | 3e-16 | 0 |
| ISO 9224 を日ごとに積分（10 年） | 54.525 µm | 54.525 µm（閉形式） |
| Deal–Grove 1000 °C の B | 0.0104 µm²/h | 0.0117（表、±15 %） |
| 黒体 6500 K の色度 | (0.3135, 0.3238) | (0.3135, 0.3236) |
| 4 分の 1 波長の反射防止膜 | 0.012601 | 0.012601 |
| 平らな水面の下の照度 | 0.97963 E | (1 − R) E = 0.97963 E |
| 正弦波の水面でコースティクスができる深さ | 4.561 m | 4.563 m（近軸） |
| 一様な勾配の光線（1 km） | 0.49986 m | 0.49986 m |
| 侵食の体積保存（熱・流水） | 1e-14 | 0 |
| 熱侵食後の最大斜面 | 33.0° | 33°（安息角） |
| FDTD の伝搬速度 | 1.026 c | c（±3 %） |
| プラズマ振動数 | 0.999 ω_p | ω_p |
| 太陽–地球の公転周期 | 365.2509 日 | 365.2508 日 |
| 太陽系 10 年のエネルギー変化 | 7e-11 | 0 |
| Monod の質量保存 | 2e-15 | 0 |
| 自動微分と中心差分 | 一致（1e-8 以内） | — |
| 熱伝導の逆問題 | 真値の 1.000 倍 | 1 |
| 代理モデル（e_s、−40..40 °C）の誤差 | RMS 0.12 % | — |

## GPU（Async Compute）

- `ScienceTransportCS.hlsl` は移流（セミラグランジュ）と拡散（7 点陽解法）を実行する。計算キューで動かし、同じ問題を解く CPU の float 参照実装と最大差を比べる。
- 比較は ScienceStudio の「プロファイラ」→「GPU で実行して比べる」から実行する。
- GPU での実行結果は、アプリでボタンを押したときにだけ確認できる。単体ハーネスは CPU だけで動く。

## 制限

- 燃焼は 1 段総括反応で、解離・中間生成物・汚染物質は扱わない。火炎温度は完全燃焼の値なので、平衡計算（約 2226 K）より高くなる。
- ISO 9223 の式は炭素鋼の 1 年目の平均で、ばらつきは ±30 % 程度ある。錆の被覆率（1 − exp(−D/5 µm)）と色は表示用の仮定。
- シリコンの酸化は 700 °C 以上だけで進める。室温の自然酸化膜は 2 nm で一定とする。
- 複素屈折率（鉄・シリコン）は 550 nm の値を全波長で使う。分散は無視する。
- 地形侵食の流水モデルは格子上の簡略モデルで、流速や慣性は扱わない。物理的な時間の尺度は持たない。
- FDTD は 2 次元で、吸収境界は使わない。完全導体の箱なので波は反射する。
- 天体の初期条件は円軌道・同一平面の近似で、実際の暦ではない。
- 代理モデルは学習した範囲（−40..40 °C）の外では使えない。
