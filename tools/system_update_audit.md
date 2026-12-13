# ECS 更新の実行順と負荷の確認範囲

`source/core/engine.cpp` から `source/systems/systemmanager.cpp` に入る **登録19系統** が対象。
所有者は `SystemManager::m_Systems`。型検索・描画用リストは非所有参照。
初期化・終了時は各システムの `Init` / `Uninit` を呼ぶ。
下表ではクラス名の末尾の System を省略。「実行中」は各呼び出しの直前に
`IsSimulationRunning()` を確認する6系統で、途中で停止しても後続の判定は変わる。

| 順番 | システム | 更新時期・責務 |
|---|---|---|
| 1 | Input | 実行中。入力フラグを再設定し、ビューポートの入力制限を適用。 |
| 2 | Script | 毎フレーム変更検出。プレイ開始・終了、前回の接触イベント、実行中の更新、物理ステップからの FixedUpdate を区別。 |
| 3 | Movement | 実行中。入力に応じて位置・カメラ目標または物理速度を変更。今回の変更箇所。 |
| 4–5 | CameraControl / PostProcessInput | 実行中。回転・注視点、ポストプロセス入力。 |
| 6–7 | TimeLine / Animation | 実行中。再生セッション・音声・トラック評価、視線補正の復元とアニメーション LOD。 |
| 8 | Procedural | 毎フレーム。動きと地形チャンクを更新。 |
| 9 | Physics | 毎フレーム。停止時の後始末・再生時の同期。ポーズ中は積分なし。固定時間で0〜複数回ステップ。 |
| 10–12 | Material / Light / Camera | 毎フレーム。未解決テクスチャ、昼夜・光源位置、カメラ履歴・カット処理。 |
| 13–14 | Transform / LookAt | 毎フレーム。親子順でワールド行列を更新。視線追従は実行中、表情補正は非実行中も処理。 |
| 15–19 | Grid / Render / Model / Instancing / Debug | 描画パスごとに Draw。通常 Update の実処理はなく、Model の委譲先も既定の空実装。 |

描画パスの発行元は `source/rendering/framepipeline.cpp` と `scenepasses.cpp`。
科学シミュレーション等の `Engine::Update` から直接呼ぶ処理は、この19系統とは別。
SystemManager の更新前の履歴行列コピーと更新後の新規 Transform 初期化は変更していない。

## Movement の回帰確認

変更前は移動キーがなくても有効な移動コンポーネントが Transform を dirty にしたため、
`SceneHierarchy::Update` で行列の再計算と Transform / Bounds の通知が発生した。
現在は入力なし・速度ゼロ・非物理で経過時間ゼロなら、その処理を省く。
他のシステムが設定した dirty は解除せず、物理入力は経過時間ゼロでも従来どおり加算する。

`tools/movement_idle_test.cpp` は実際の ECS、Movement、階層更新、CPU 側の変更キューを使用する。
時計とカメラ選択だけを固定し、64通りの方向入力、初回、親移動、入力解除、カメラ、物理速度を確認する。
`--bench` は平坦な独立した移動対象3,000体で、初期化を除く8回の予熱後101回の中央値を表示。
移動入力0%・10%・100%で、変更キューの件数は従来すべて3,000件から、それぞれ0・300・3,000件に。
他のシステムが変換を更新するシーンや実フレーム全体の短縮率は、このテストでは測れない。
