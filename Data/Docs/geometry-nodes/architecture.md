# 設計

## 全体

```
.geograph (JSON) ─ Document ─ Evaluator（ワーカー） ─ GeometrySet ─ BuildRenderOutput ─ 部品（頂点 + 行列）
                      ▲               │ Field → Program ─ CPU 256 個ずつ / GPU 命令列            │
        GeometryNodeEditor            └ 内容ハッシュのキャッシュ                                 ▼
                      └────────────── GeometryGraphRuntime ─ 子エンティティ / ProceduralInstanceSet
```

| 場所 | 役割 | 依存 |
|---|---|---|
| `source/geometrynodes/` | データ・ノード・評価・SDF・GPU 手順 | 標準 C++ と jsoncpp だけ |
| `source/procedural/geometrygraphruntime.*` | シーンとの橋渡し | エンジン |
| `source/rendering/proceduralinstances.*` | 大量インスタンスの登録簿 | D3D12 |
| `source/rendering/geometrygpudevice.*` | GPU 評価の D3D12 実装 | D3D12 |
| `source/editor/geometrynode*.cpp` | ノード編集画面 | ImGui だけ（window を除く） |
| `tools/geometry_nodes/` | 検証（CPU テスト・Vulkan・UI・計測） | Linux / Windows |

核がエンジンに依存しないので、GPU もウィンドウも無い環境で試験できる。

## データ

- **GeometrySet**：Mesh / Points / Curves / Instances / Volume / SDF をまとめて持つ。配列はコピーオンライトなので、受け渡しは軽い。
- **属性**：名前・ドメイン（点・辺・面・面の角・線・インスタンス）・型を持つ。ドメインの変換は読むときに行う。
- 行列は行ベクトル（v' = v·M）、左手系、Y が上。表は cross(b-a, c-a) の向き。エンジンと同じ。

## 評価

1. Group Output から必要なノードだけをたどる（遅延評価。Switch の使わない側は計算しない）。
2. ノードのキー = 種類・設定・入力の**内容**のハッシュ。同じキーが既にあれば再利用する。
3. Field は計算せずに式の木として運び、使う場所で命令列（Program）にして一括で計算する。
4. 評価はワーカーで行う。新しい依頼が来たら古い依頼を取り消す。ドラッグ中は取り消さず、終わったら最新の値で計算し直す。

ゾーンは Repeat（回数）と Simulation（フレーム → 状態の表）。グループは入れ子にでき、循環は接続の時点で拒否する。

## GPU

命令の番号は `GeometryNodesOps.hlsli` 1 か所にあり、C++ と HLSL の両方が読む。CPU と GPU で同じ Program を実行する。
手順（累積和・表面抽出・散布・詰め直し・カリング）は `geometrygpu.cpp` に 1 つだけあり、`GpuDevice` の実装が D3D12 と Vulkan で違う。

現在エンジンの評価で GPU を使うのは、大きな Field（131,072 要素以上・4 オクターブ以上のノイズ）だけ。
既定はオフで、`DX12_GEOMETRY_GPU=1` のときに、CPU と結果が一致することを確かめてから有効になる。
表面抽出と散布の GPU 版は Vulkan で CPU と一致を確認したが、エンジンの評価にはまだ組み込んでいない。

## エンジンとの接続

- `GeometryGraphComponent` がアセットのパスと、変えた値だけを持つ。シーンに保存するのもこれだけ。
- 生成物は `TerrainChunkComponent` を付けた子エンティティ。既存の地形チャンクと同じく、保存・選択・履歴の対象から外れる。
- 形が同じ部品は頂点を転送し直さない。新しい部品がすべて用意できてから古い部品を消し、失敗したら前の表示を残す。
- 単体のメッシュは、メッシュレットと LOD をワーカーで作り、Virtual Geometry・DXR・GPU Driven の既存経路に載る。
- 32 個を超えるインスタンスは `ProceduralInstanceSet`。行列は形か位置が変わったときだけ送り、カリングは既存の `GpuInstanceCullLodCS` を使う。メイン・影の両方で描き、VSM のページ更新にも登録する。

## Render Graph

既存の寿命計算・エイリアス・バリアのまとめに、次を加えた。

- `EnableCulling()`：結果を誰も使わないパスを除く。グラフごとに明示して使う。外部リソースへ書くパス、書き込みの無いパス、`Export` した結果を作るパスは残る。
- `RenderGraphInspector`：開いている間だけ、実行したグラフのパス・寿命・バリア・一時メモリを記録する。

既存のグラフは外部リソースへ書くパスだけなので、有効にしても今は減るパスが無い。一時リソースを使うグラフを増やすときのための機能。
