# 進み具合と未確認の項目

最終更新：2026-12-23

## 状態

| 項目 | 状態 |
|---|---|
| 評価の核・146 ノード・グループ・ゾーン・保存 | 完了。Linux で試験済み |
| ノード編集画面 | 完了。Vulkan 上で入力を合成して試験済み |
| サンプル 6 種 | 完了。Vulkan で描画を確認 |
| GPU 手順 | 完了。Vulkan で CPU との一致を確認。エンジンでは大きな Field だけに使用（既定オフ） |
| エンジン統合・インスタンス・DXR・保存・Undo | 実装済み。**型検査だけ。Windows での動作は未確認** |
| Render Graph の除去と可視化・地形ノイズの高速化 | 実装済み。論理は試験済み |
| エディターの再編 | 外枠・検索・プロファイラー・ノード画面は完了。各コンポーネントの内部は未着手 |

## 確認していないこと（Windows の実機が必要）

クラウドの Linux には MSVC・D3D12・GPU が無い。次は最初に確かめてほしい順。

1. `DirectX12.sln` のビルド。clang-cl による型検査では、変更前から失敗する 40 ファイル（clang と MSVC の違い）を除き新しいエラーは無い。リンクは試していない。
2. `GeometryNodes*.hlsl` の **DXC でのコンパイル**。確認は glslang（HLSL → SPIR-V）だけ。
3. サンプルをシーンに置いた表示。特に、33 個以上のインスタンスの描画・影（VSM と DXR）・カメラ移動時の表示。
4. シーンの保存 → 再読込、Undo / Redo、再生と停止、シーンの切り替え。
5. `DX12_GEOMETRY_GPU=1` での起動。
6. 以前の `Save/editor_workspaces.json` がある状態での起動。
7. RTX 3050 でのフレーム時間と VRAM。

問題が出たときは、`InstancingSystem` 側は `ProceduralInstances::Sets()` が空なら従来と同じ経路だけを通る。

既存の `tools/test_*.py` のうち、変更したファイルを参照する 48 本を変更前後で比べた。退行は無い。
うち 12 本は変更前からこの環境で失敗する（`cl` や `dxc` が無いことなどが原因）ので、Windows で実行してほしい。
3 本はソースを抜き出して代用品と組み合わせるテストで、新しく使った名前の代用品と検査を足した。

## 既知の問題と制限

- 大量インスタンスは LOD・オクルージョンカリング・インスタンスごとの色に対応していない（視錐台カリングだけ）。色を使うと警告を出す。
- 大量インスタンスの DXR は、近い 4,096 個まで。
- 大量インスタンスは、オブジェクトを動かしたフレームに、動きベクトルがインスタンスごとの回転を反映しない可能性がある（未確認）。
- SDF とボリュームは、シーンへ直接は描かない。`SDF to Mesh` / `Volume to Mesh` を通す。
- 生成物に物理コライダーは付かない。ベイクしてから付ける。
- Mesh Boolean / Remesh はボクセル方式。鋭い角は丸くなる。
- グラフの再生中の変更は、停止しても戻らない（再生前の値の控えに含めていない）。
- 1 つの部品は 800 万三角形（2,400 万頂点）まで。グラフ全体の計算にも、三角形 800 万・インスタンス 200 万の上限がある。

## 次にすること

1. 上の「確認していないこと」。
2. 大量インスタンスの LOD とオクルージョンカリング（既存の Hi-Z を使う）。
3. 表面抽出の GPU 版をエンジンの評価に組み込む。
4. インスペクターへの 3 段階表示の適用と、コンポーネントごとの見直し。

## 検証のやり方（Linux）

```sh
cmake -S tools/geometry_nodes -B build/gn -G Ninja && cmake --build build/gn
cd build/gn
./geometry_nodes_test                         # 評価の核（1,233 項目）
./geometry_nodes_gpu_test spv                 # GPU と CPU の一致（122 項目）
./geometry_nodes_studio spv test              # 画面の操作（26 項目）
./editor_ui_preview spv <保存先>               # 11 ワークスペースの画面
./geometry_nodes_render spv 03_rock rock.png  # サンプルの描画
python3 ../../tools/test_rendergraph_culling.py
```

必要なもの：g++ 12 以降、CMake、Ninja、Vulkan（llvmpipe で可）、glslang、zlib、Noto Sans CJK。
