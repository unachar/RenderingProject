# 参考資料

考え方だけを参考にし、**外部のコードは取り込んでいない**。追加した依存ライブラリも無い。
「確認」は、今回の作業中に検索で存在を確かめたもの。

| 資料 | 使った理由 | 反映した場所 | ライセンスなど |
|---|---|---|---|
| [Blender Manual – Fields](https://docs.blender.org/manual/en/latest/modeling/geometry_nodes/fields.html)（確認） | Field の考え方と、ソケットの形で違いを示す方法 | `geometryfield.*`、ノード画面のひし形と破線 | 文書。ライセンスは今回確認できていない。文章・画像・コードは使っていない |
| [Blender Manual – Attributes](https://docs.blender.org/manual/en/dev/modeling/geometry_nodes/attributes_reference.html)（確認） | 属性のドメインと変換の規則 | `geometryset.*` | 同上 |
| [Yuriy O'Donnell, FrameGraph: Extensible Rendering Architecture in Frostbite](https://www.slideshare.net/DICEStudio/framegraph-extensible-rendering-architecture-in-frostbite)（確認） | 不要パスの除去、寿命の決め方 | `rendergraph.cpp` の `CullUnusedPasses` | 講演資料。コードは使っていない |
| [Unreal Engine – Render Dependency Graph](https://dev.epicgames.com/documentation/en-us/unreal-engine/render-dependency-graph-in-unreal-engine)（確認） | 可視化で見せる項目 | `rendergraphview.cpp` | 文書。コードは使っていない |
| [Gibson, Constrained Elastic SurfaceNets (MERL TR99-24)](https://merl.com/publications/TR99-24)（確認） | 表面の取り出し方。今回は、頂点を交点の平均に置く簡略版 | `geometrysdf.cpp`、`GeometryNodesSurface*.hlsl` | 論文。式から自作 |
| [Bridson, Fast Poisson Disk Sampling in Arbitrary Dimensions](https://www.cs.ubc.ca/~rbridson/docs/bridson-siggraph07-poissondisk.pdf)（確認） | 重ならない散布の背景。実装は候補を間引く別の方式 | `nodes_point.cpp` | 論文 |
| [Inigo Quilez – Distance functions](https://iquilezles.org/articles/distfunctions) / [smin](https://iquilezles.org/articles/smin)（確認） | SDF の基本形と、なめらかな合成 | `geometrysdf.cpp` | 解説記事。式を参考に自作 |
| [Microsoft – Using Resource Barriers](https://learn.microsoft.com/en-us/windows/win32/direct3d12/using-resource-barriers-to-synchronize-resource-states-in-direct3d-12)（確認） | バッファが COMMON から昇格・COMMON へ戻る規則 | `geometrygpudevice.cpp`、`instancingsystem.cpp` | 公式文書 |

リポジトリ内の既存コード（`noise.h`、`terrainhydraulic.h` など）は、同じ結果になるよう関数を直接呼んでいる。
