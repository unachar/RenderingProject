# ノード一覧

`geometry_nodes_render --reference` が実装（NodeLibrary）から作った文書。手で編集しない。

全 146 種類。「GPU」は、式の部分を GPU 用の命令列にできるノード（52 種類）。
入力の `*` は Field（要素ごとに違う値）を受け取れることを、（）は既定値を表す。

## Input / Output

| ノード | 説明 | 設定 | 入力 | 出力 |
|---|---|---|---|---|
| **Group Input** | グラフ（グループ）の外から渡される値。項目は右パネルの「グラフ」で編集します |  |  |  |
| **Group Output** | グラフの最終結果。ここにつないだ形状がシーンに表示されます |  |  |  |
| **Geometry Input** | このグラフを割り当てたオブジェクトの元の形状 |  |  | Geometry _Geometry_ |
| **Object Info** | シーンのオブジェクトの形状と変形を読み込みます | 座標: Original / Relative | Object _Object_ | Geometry _Geometry_<br>Location _Vector_<br>Rotation _Vector_<br>Scale _Vector_ |
| **Collection Info** | フォルダー内のオブジェクトをインスタンスとして読み込みます。Instance on Points の Instance に渡すと、点ごとに選び分けられます |  | Collection _Collection_ | Instances _Instances_ |
| **Scene Time** | 現在の時刻。つないだ部分は毎フレーム再評価されます |  |  | Seconds _Float_<br>Frame _Integer_ |
| **Graph Parameter** | ルートのグラフ入力を名前で読み出します。深いグループの中からも参照できます | 名前<br>型: Float / Integer / Boolean / Vector / Color |  | Value _Float_ |

## Group

| ノード | 説明 | 設定 | 入力 | 出力 |
|---|---|---|---|---|
| **Node Group** | まとめたノード。ダブルクリックで中を編集します |  |  |  |

## Utility

| ノード | 説明 | 設定 | 入力 | 出力 |
|---|---|---|---|---|
| **Switch** | 条件で入力を切り替えます。単一値の条件なら、選ばれない側は計算しません | 型: Geometry / Float / Integer / Boolean / Vector / Color / Material | Switch* _Boolean_（オフ）<br>False* _Geometry_<br>True* _Geometry_ | Output _Geometry_ |
| **Repeat Input** | 繰り返しの始まり。中のノードを指定回数だけ順に適用します |  | Iterations _Integer_（3） | Iteration _Integer_ |
| **Repeat Output** | 繰り返しの終わり。状態の項目は右パネルで追加します |  |  |  |
| **Simulation Input** | 前のフレームの状態を受け取ります |  |  | Delta Time _Float_ |
| **Simulation Output** | 次のフレームへ渡す状態。時刻を戻すと保存済みの状態を表示します |  |  |  |
| **Reroute** | 線を整理する中継点 |  | * _Any_ |  _Any_ |
| **Frame** | ノードを囲んで見出しを付けます |  |  |  |
| **Viewer** | 途中の結果をビューポートとスプレッドシートに表示します | 値の型: Float / Vector / Color<br>ドメイン: Point / Face / Face Corner / Edge / Instance / Spline | Geometry _Geometry_<br>Value* _Float_（0） |  |
| **Bake** | 結果をファイルに保存し、「保存済みを使う」の間は上流を計算しません | 保存済みを使う<br>ファイル | Geometry _Geometry_ | Geometry _Geometry_ |
| **Bounding Box** | 形状を囲む箱と、その最小・最大座標 |  | Geometry _Geometry_ | Bounding Box _Mesh_<br>Min _Vector_<br>Max _Vector_ |

## Mesh Primitive

| ノード | 説明 | 設定 | 入力 | 出力 |
|---|---|---|---|---|
| **Cube** | 直方体 |  | Size _Vector_（1, 1, 1）<br>Vertices X _Integer_（2）<br>Vertices Y _Integer_（2）<br>Vertices Z _Integer_（2） | Mesh _Mesh_ |
| **UV Sphere** | 緯度・経度で分割した球 |  | Radius _Float_（0.5）<br>Segments _Integer_（32）<br>Rings _Integer_（16） | Mesh _Mesh_ |
| **Icosphere** | ほぼ均等な三角形の球。惑星の土台に向きます |  | Radius _Float_（0.5）<br>Subdivisions _Integer_（3） | Mesh _Mesh_ |
| **Cylinder** | 円柱 |  | Radius _Float_（0.5）<br>Height _Float_（1）<br>Segments _Integer_（32）<br>Side Segments _Integer_（1）<br>Caps _Boolean_（オン） | Mesh _Mesh_ |
| **Cone** | 円錐。上の半径を与えると円錐台になります |  | Radius Bottom _Float_（0.5）<br>Radius Top _Float_（0）<br>Height _Float_（1）<br>Segments _Integer_（32）<br>Side Segments _Integer_（1） | Mesh _Mesh_ |
| **Torus** | ドーナツ形 |  | Major Radius _Float_（0.5）<br>Minor Radius _Float_（0.15）<br>Major Segments _Integer_（48）<br>Minor Segments _Integer_（16） | Mesh _Mesh_ |
| **Grid** | 分割した平面。地形の土台に使います |  | Size X _Float_（1）<br>Size Z _Float_（1）<br>Vertices X _Integer_（33）<br>Vertices Z _Integer_（33） | Mesh _Mesh_ |
| **Plane** | 分割の無い四角形 |  | Size X _Float_（1）<br>Size Z _Float_（1） | Mesh _Mesh_ |
| **Circle** | 円板 |  | Radius _Float_（0.5）<br>Segments _Integer_（32） | Mesh _Mesh_ |
| **Capsule** | 両端が半球の円柱 |  | Radius _Float_（0.25）<br>Height _Float_（1）<br>Segments _Integer_（32）<br>Cap Rings _Integer_（8） | Mesh _Mesh_ |

## Geometry

| ノード | 説明 | 設定 | 入力 | 出力 |
|---|---|---|---|---|
| **Transform Geometry** | 形状全体を移動・回転・拡大します |  | Geometry _Geometry_<br>Translation _Vector_（0, 0, 0）<br>Rotation _Vector_（0, 0, 0）<br>Scale _Vector_（1, 1, 1） | Geometry _Geometry_ |
| **Join Geometry** | 複数の形状を 1 つにまとめます。入力には何本でもつなげます |  | Geometry _Geometry_ | Geometry _Geometry_ |
| **Separate Geometry** | 選択した部分と、それ以外に分けます | ドメイン: Point / Face / Instance / Spline | Geometry _Geometry_<br>Selection* _Boolean_（オン） | Selection _Geometry_<br>Inverted _Geometry_ |
| **Delete Geometry** | 選択した部分を消します | ドメイン: Point / Face / Instance / Spline | Geometry _Geometry_<br>Selection* _Boolean_（オン） | Geometry _Geometry_ |
| **Merge by Distance** | 近い頂点を 1 つにまとめます |  | Geometry _Geometry_<br>Selection* _Boolean_（オン）<br>Distance _Float_（0.001） | Geometry _Geometry_ |
| **Extrude Mesh** | 面を押し出します | 面ごとに押し出す | Mesh _Mesh_<br>Selection* _Boolean_（オン）<br>Offset* _Vector_（Normal）<br>Offset Scale* _Float_（0.2） | Mesh _Mesh_<br>Top _Boolean_<br>Side _Boolean_ |
| **Subdivide Mesh** | 面を細かく分けます。Smooth で丸みを付けます（Catmull–Clark） | Smooth | Mesh _Mesh_<br>Level _Integer_（1） | Mesh _Mesh_ |
| **Triangulate** | すべての面を三角形にします |  | Mesh _Mesh_ | Mesh _Mesh_ |
| **Set Position** `GPU` | 頂点・点・インスタンスの位置を変えます。変形の基本になるノードです |  | Geometry _Geometry_<br>Selection* _Boolean_（オン）<br>Position* _Vector_（Position）<br>Offset* _Vector_（0, 0, 0） | Geometry _Geometry_ |
| **Displacement** `GPU` | 法線の方向へ押し出します。ノイズをつなぐと表面に凹凸が付きます |  | Geometry _Geometry_<br>Selection* _Boolean_（オン）<br>Height* _Float_（0）<br>Midlevel _Float_（0.5）<br>Scale* _Float_（1） | Geometry _Geometry_ |
| **Set Normal** | 陰影の付き方（面ごと / なめらか）か、法線そのものを指定します | モード: Smooth / Flat / Custom | Geometry _Geometry_<br>Normal* _Vector_（Normal） | Geometry _Geometry_ |
| **Smooth Geometry** | 頂点を隣の平均へ近づけてなめらかにします | 体積を保つ | Mesh _Mesh_<br>Iterations _Integer_（5）<br>Factor* _Float_（0.5） | Mesh _Mesh_ |
| **Remesh** | ボクセルを経由して、均一な面のメッシュに作り直します。閉じた形状向けです | 角を残す | Mesh _Mesh_<br>Voxel Size _Float_（0.05） | Mesh _Mesh_ |
| **Mesh Boolean** | 2 つの閉じたメッシュの和・差・積。ボクセルを経由するので、穴や重なりがあっても壊れません（面は作り直され、UV は失われます） | 演算: Union / Difference / Intersect | Mesh A _Mesh_<br>Mesh B _Mesh_<br>Voxel Size _Float_（0.05）<br>Smoothness _Float_（0） | Mesh _Mesh_ |

## Point

| ノード | 説明 | 設定 | 入力 | 出力 |
|---|---|---|---|---|
| **Distribute Points on Faces** `GPU` | 面の上に点を散らします。Density に模様をつなぐと、場所ごとに密度を変えられます | 方式: Random / Poisson Disk | Mesh _Mesh_<br>Selection* _Boolean_（オン）<br>Density* _Float_（10）<br>Distance Min _Float_（0.1）<br>Seed _Integer_（0） | Points _Points_<br>Normal _Vector_<br>Rotation _Vector_ |
| **Distribute Points in Volume** | ボリューム・SDF・閉じたメッシュの内側に点を散らします | 方式: Random / Grid | Geometry _Geometry_<br>Density _Float_（10）<br>Spacing _Float_（0.2）<br>Seed _Integer_（0） | Points _Points_ |
| **Points** | 指定した個数の点を作ります。位置は Field で決められます |  | Count _Integer_（10）<br>Position* _Vector_（0, 0, 0）<br>Radius* _Float_（0.1） | Points _Points_ |
| **Mesh to Points** | 頂点または面の中心を点にします | ドメイン: Point / Face | Mesh _Mesh_<br>Selection* _Boolean_（オン） | Points _Points_ |

## Instance

| ノード | 説明 | 設定 | 入力 | 出力 |
|---|---|---|---|---|
| **Instance on Points** `GPU` | 点の位置に形状を並べます。形状は複製せず参照するので、大量に置いても軽く動きます |  | Points _Geometry_<br>Selection* _Boolean_（オン）<br>Instance _Geometry_<br>Pick Instance _Boolean_（オフ）<br>Instance Index* _Integer_（0）<br>Rotation* _Vector_（0, 0, 0）<br>Scale* _Vector_（1, 1, 1） | Instances _Instances_ |
| **Geometry to Instance** | 入力ごとに 1 個のインスタンスにします。Pick Instance で選び分ける部品を作るときに使います |  | Geometry _Geometry_ | Instances _Instances_ |
| **Realize Instances** | インスタンスを実際のメッシュに展開します。個別に変形したいときだけ使ってください |  | Geometry _Geometry_ | Geometry _Geometry_ |
| **Translate Instances** | インスタンスを動かします |  | Instances _Instances_<br>Selection* _Boolean_（オン）<br>Translation* _Vector_（0, 0, 0）<br>Local Space _Boolean_（オン） | Instances _Instances_ |
| **Rotate Instances** | インスタンスをそれぞれの中心で回します |  | Instances _Instances_<br>Selection* _Boolean_（オン）<br>Rotation* _Vector_（0, 0, 0）<br>Local Space _Boolean_（オン） | Instances _Instances_ |
| **Scale Instances** | インスタンスの大きさを変えます |  | Instances _Instances_<br>Selection* _Boolean_（オン）<br>Scale* _Vector_（1, 1, 1） | Instances _Instances_ |
| **Randomize Instances** | 位置・向き・大きさをまとめてばらつかせます |  | Instances _Instances_<br>Selection* _Boolean_（オン）<br>Offset Range _Vector_（0, 0, 0）<br>Rotation Range _Vector_（0, 3.142, 0）<br>Scale Min _Float_（0.8）<br>Scale Max _Float_（1.2）<br>Seed _Integer_（0） | Instances _Instances_ |
| **Instance Selection** | インスタンスを選ぶ条件（Field）を作ります。Delete Geometry や Scale Instances の Selection につなぎます | 条件: Probability / Prototype / Sphere | Probability _Float_（0.5）<br>Prototype _Integer_（0）<br>Center _Vector_（0, 0, 0）<br>Radius _Float_（1）<br>Seed _Integer_（0） | Selection _Boolean_ |
| **Instance Culling** | 基準点から離れるほど間引きます。視錐台と遮蔽のカリングは描画側が毎フレーム行います |  | Instances _Instances_<br>Selection* _Boolean_（オン）<br>Center _Vector_（0, 0, 0）<br>Start Distance _Float_（50）<br>End Distance _Float_（200）<br>Size Compensation _Float_（0.5） | Instances _Instances_ |

## Curve

| ノード | 説明 | 設定 | 入力 | 出力 |
|---|---|---|---|---|
| **Curve Line** | 2 点を結ぶ直線 |  | Start _Vector_（0, 0, 0）<br>End _Vector_（0, 1, 0）<br>Points _Integer_（2） | Curve _Curve_ |
| **Curve Circle** | 円。Curve to Mesh の断面にも使います |  | Radius _Float_（0.5）<br>Resolution _Integer_（24） | Curve _Curve_ |
| **Bezier Curve** | 2 つの端点と 2 つの制御点で決まる曲線 |  | Start _Vector_（-1, 0, 0）<br>Start Handle _Vector_（-0.5, 1, 0）<br>End Handle _Vector_（0.5, 1, 0）<br>End _Vector_（1, 0, 0）<br>Resolution _Integer_（24） | Curve _Curve_ |
| **Resample Curve** | 点を等間隔に置き直します | モード: Count / Length | Curve _Curve_<br>Count _Integer_（10）<br>Length _Float_（0.1） | Curve _Curve_ |
| **Trim Curve** | 線の一部を切り出します（0〜1 の割合）。伸びる線のアニメーションにも使えます |  | Curve _Curve_<br>Start _Float_（0）<br>End _Float_（1） | Curve _Curve_ |
| **Curve to Mesh** | 断面を線に沿って伸ばします。断面が無ければ辺だけの線になるため、必ず Profile をつないでください |  | Curve _Curve_<br>Profile Curve _Curve_<br>Fill Caps _Boolean_（オン） | Mesh _Mesh_ |
| **Curve to Points** | 線の上に等間隔の点を置き、向きも出力します |  | Curve _Curve_<br>Count _Integer_（10） | Points _Points_<br>Tangent _Vector_<br>Rotation _Vector_ |
| **Set Curve Radius** | 線の太さ。Curve to Mesh の断面に掛かります |  | Curve _Curve_<br>Selection* _Boolean_（オン）<br>Radius* _Float_（1） | Curve _Curve_ |
| **Spline Parameter** | 線の始点からの割合と距離。根元から先端への変化を付けるときに使います |  |  | Factor _Float_<br>Length _Float_ |
| **Curve Length** | すべての線の合計の長さ |  | Curve _Curve_ | Length _Float_ |
| **Sample Curve** | 割合を指定して、線の上の位置と向きを読み取ります |  | Curve _Curve_<br>Factor* _Float_（0）<br>Spline Index* _Integer_（0） | Position _Vector_<br>Tangent _Vector_ |

## Field Input

| ノード | 説明 | 設定 | 入力 | 出力 |
|---|---|---|---|---|
| **Position** | 要素の位置 |  |  | Position _Vector_ |
| **Normal** | 要素の法線（向き） |  |  | Normal _Vector_ |
| **Index** | 要素の番号（0 から） |  |  | Index _Integer_ |
| **ID** | 安定した番号。"id" 属性が無ければ Index と同じ |  |  | ID _Integer_ |

## Constant

| ノード | 説明 | 設定 | 入力 | 出力 |
|---|---|---|---|---|
| **Value** | 固定の値。複数のノードで同じ値を使うときに便利です |  | Value _Float_（0） | Value _Float_ |
| **Integer** | 固定の値。複数のノードで同じ値を使うときに便利です |  | Integer _Integer_（0） | Integer _Integer_ |
| **Boolean** | 固定の値。複数のノードで同じ値を使うときに便利です |  | Boolean _Boolean_（オフ） | Boolean _Boolean_ |
| **Vector** | 固定の値。複数のノードで同じ値を使うときに便利です |  | Vector _Vector_（0, 0, 0） | Vector _Vector_ |
| **Color** | 固定の値。複数のノードで同じ値を使うときに便利です |  | Color _Color_ | Color _Color_ |

## Math

| ノード | 説明 | 設定 | 入力 | 出力 |
|---|---|---|---|---|
| **Math** `GPU` | 数値の計算。0 で割ると 0 になります | 演算: Add / Subtract / Multiply / Divide / Multiply Add / Power / Square Root / Absolute / Minimum / Maximum / Less Than / Greater Than / Sign / Round / Floor / Ceil / Fraction / Modulo / Sine / Cosine / Tangent / Arcsine / Arccosine / Arctan2 / Exponent / Logarithm / Smoothstep<br>結果を 0〜1 に収める | A* _Float_（0.5）<br>B* _Float_（0.5）<br>C* _Float_（0） | Value _Float_ |
| **Vector Math** `GPU` | ベクトルの計算 | 演算: Add / Subtract / Multiply / Divide / Cross Product / Dot Product / Length / Distance / Normalize / Scale / Absolute / Minimum / Maximum / Floor / Fraction / Modulo / Sine / Rotate / Project / Reflect | A* _Vector_（0, 0, 0）<br>B* _Vector_（0, 0, 0）<br>Scale* _Float_（1） | Vector _Vector_<br>Value _Float_ |
| **Boolean Math** `GPU` | 条件の組み合わせ | 演算: And / Or / Not / Xor | A* _Boolean_（オフ）<br>B* _Boolean_（オフ） | Value _Boolean_ |
| **Compare** `GPU` | 2 つの値を比べます。Selection を作るときに使います | 比較: Less Than / Less or Equal / Greater Than / Greater or Equal / Equal / Not Equal | A* _Float_（0）<br>B* _Float_（0）<br>Epsilon _Float_（0.001） | Result _Boolean_ |
| **Map Range** `GPU` | ある範囲の値を別の範囲へ写します | 補間: Linear / Smoothstep<br>範囲に収める | Value* _Float_（0）<br>From Min* _Float_（0）<br>From Max* _Float_（1）<br>To Min* _Float_（0）<br>To Max* _Float_（1） | Result _Float_ |
| **Clamp** `GPU` | 値を範囲に収めます |  | Value* _Float_（0）<br>Min* _Float_（0）<br>Max* _Float_（1） | Result _Float_ |
| **Mix** `GPU` | 2 つの値を割合で混ぜます | 型: Float / Vector / Color | Factor* _Float_（0.5）<br>A* _Float_（0）<br>B* _Float_（1） | Result _Float_ |
| **Random Value** `GPU` | 要素ごとに決まった乱数。同じ ID と Seed なら常に同じ値です | 型: Float / Integer / Vector / Boolean | Min* _Vector_（0, 0, 0）<br>Max* _Vector_（1, 1, 1）<br>Probability* _Float_（0.5）<br>ID* _Integer_（ID）<br>Seed _Integer_（0） | Value _Float_ |
| **Float Curve** `GPU` | カーブで値を変換します（入力は 0〜1） | カーブ | Value* _Float_（1）<br>Factor* _Float_（1） | Value _Float_ |
| **Color Ramp** `GPU` | 値を色のグラデーションに置き換えます | 補間: Linear / Constant / Ease<br>カラーランプ | Factor* _Float_（0.5） | Color _Color_ |
| **Separate XYZ** `GPU` | ベクトルを成分に分けます |  | Vector* _Vector_（0, 0, 0） | X _Float_<br>Y _Float_<br>Z _Float_ |
| **Combine XYZ** `GPU` | 成分からベクトルを作ります |  | X* _Float_（0）<br>Y* _Float_（0）<br>Z* _Float_（0） | Vector _Vector_ |
| **Align Rotation to Vector** | Y 軸を指定した向きに合わせる回転を作ります。法線に沿って物を立てるときに使います |  | Vector* _Vector_（0, 1, 0）<br>Factor* _Float_（1）<br>Spin* _Float_（0°） | Rotation _Vector_ |

## Noise

| ノード | 説明 | 設定 | 入力 | 出力 |
|---|---|---|---|---|
| **Perlin Noise** `GPU` | なめらかな起伏。値は 0.5 を中心に振れます |  | Vector* _Vector_（Position）<br>Scale* _Float_（1）<br>Seed _Integer_（0）<br>Detail _Integer_（5）<br>Roughness _Float_（0.5）<br>Lacunarity _Float_（2） | Value _Float_ |
| **Simplex Noise** `GPU` | 方向の偏りが少ないノイズ |  | Vector* _Vector_（Position）<br>Scale* _Float_（1）<br>Seed _Integer_（0）<br>Detail _Integer_（5）<br>Roughness _Float_（0.5）<br>Lacunarity _Float_（2） | Value _Float_ |
| **Gradient Noise** `GPU` | 値ノイズと勾配ノイズを合わせた、柔らかい起伏 |  | Vector* _Vector_（Position）<br>Scale* _Float_（1）<br>Seed _Integer_（0）<br>Detail _Integer_（5）<br>Roughness _Float_（0.5）<br>Lacunarity _Float_（2） | Value _Float_ |
| **Worley Noise** `GPU` | 最も近い点までの距離。石畳や細胞の模様になります |  | Vector* _Vector_（Position）<br>Scale* _Float_（1）<br>Seed _Integer_（0） | Distance _Float_<br>Edge _Float_ |
| **Voronoi** `GPU` | 空間をセルに分け、セルごとの乱数と距離を返します |  | Vector* _Vector_（Position）<br>Scale* _Float_（1）<br>Seed _Integer_（0） | Cell Value _Float_<br>Distance _Float_ |
| **FBM** `GPU` | ノイズを何段も重ねた自然な起伏 | 基底: Perlin / Simplex / Value / Worley<br>重ね方: FBM / Billow / Turbulence / Hybrid Multifractal | Vector* _Vector_（Position）<br>Scale* _Float_（1）<br>Seed _Integer_（0）<br>Detail _Integer_（5）<br>Roughness _Float_（0.5）<br>Lacunarity _Float_（2） | Value _Float_ |
| **Ridged Noise** `GPU` | 尾根の立った山脈のような起伏 |  | Vector* _Vector_（Position）<br>Scale* _Float_（1）<br>Seed _Integer_（0）<br>Detail _Integer_（5）<br>Roughness _Float_（0.5）<br>Lacunarity _Float_（2）<br>Offset _Float_（1） | Value _Float_ |
| **Domain Warp** `GPU` | 座標をノイズでゆがめます。Vector を別のノイズにつなぐと、流れるような形になります |  | Vector* _Vector_（Position）<br>Scale* _Float_（1）<br>Seed _Integer_（0）<br>Detail _Integer_（5）<br>Roughness _Float_（0.5）<br>Lacunarity _Float_（2）<br>Strength* _Float_（0.5） | Vector _Vector_<br>Value _Float_ |
| **Curl Noise** `GPU` | 発散の無い流れの向き。煙や粒子の動きに使います |  | Vector* _Vector_（Position）<br>Scale* _Float_（1）<br>Seed _Integer_（0） | Vector _Vector_ |

## Attribute

| ノード | 説明 | 設定 | 入力 | 出力 |
|---|---|---|---|---|
| **Store Named Attribute** | 計算した値に名前を付けて形状に保存します。"uv" と "color" は描画にも使われます | 属性名<br>型: Float / Integer / Boolean / Vector / Color<br>ドメイン: Point / Edge / Face / Face Corner / Spline / Instance | Geometry _Geometry_<br>Selection* _Boolean_（オン）<br>Value* _Float_（0） | Geometry _Geometry_ |
| **Named Attribute** | 名前を付けて保存した値を読み出します。無い場合は 0 です | 属性名<br>型: Float / Integer / Boolean / Vector / Color |  | Value _Float_ |
| **Capture Attribute** | この時点の値を記録します。後で形が変わっても、記録した値を使えます | 型: Float / Integer / Boolean / Vector / Color<br>ドメイン: Point / Edge / Face / Face Corner / Spline / Instance | Geometry _Geometry_<br>Value* _Float_（0） | Geometry _Geometry_<br>Value _Float_ |
| **Remove Attribute** | 保存した値を消します | 属性名 | Geometry _Geometry_ | Geometry _Geometry_ |
| **Sample Index** | 別の形状から、番号で値を読み取ります | 型: Float / Integer / Boolean / Vector / Color<br>ドメイン: Point / Edge / Face / Face Corner / Spline / Instance | Geometry _Geometry_<br>Value* _Float_（0）<br>Index* _Integer_（0） | Value _Float_ |
| **Sample Nearest** | 別の形状の、最も近い点または面の上の値を読み取ります | 対象: Surface / Points<br>型: Float / Integer / Boolean / Vector / Color | Geometry _Geometry_<br>Value* _Float_（0）<br>Sample Position* _Vector_（Position） | Value _Float_ |
| **Geometry Proximity** | 別の形状までの距離と、最も近い位置を求めます | 対象: Surface / Points | Geometry _Geometry_<br>Source Position* _Vector_（Position） | Position _Vector_<br>Distance _Float_<br>Normal _Vector_ |
| **Attribute Statistic** | 値の平均・最小・最大などを求めます。出力は単一値です | ドメイン: Point / Edge / Face / Face Corner / Spline / Instance | Geometry _Geometry_<br>Selection* _Boolean_（オン）<br>Value* _Float_（0） | Mean _Float_<br>Min _Float_<br>Max _Float_<br>Sum _Float_<br>Standard Deviation _Float_<br>Count _Integer_ |

## Material

| ノード | 説明 | 設定 | 入力 | 出力 |
|---|---|---|---|---|
| **Set Material** | 面にマテリアルを割り当てます |  | Geometry _Geometry_<br>Selection* _Boolean_（オン）<br>Material _Material_ | Geometry _Geometry_ |
| **Replace Material** | 使われているマテリアルを別のものに差し替えます |  | Geometry _Geometry_<br>Old _Material_<br>New _Material_ | Geometry _Geometry_ |
| **Material Selection** | 指定したマテリアルの面を選びます |  | Geometry _Geometry_<br>Material _Material_ | Selection _Boolean_ |
| **Material Index** | 面のマテリアル番号 |  |  | Index _Integer_ |
| **Attribute to Material Parameter** | 値を頂点カラーか UV に書き込みます。Material Graph の Vertex Color / Texture Coordinate ノードから読めます | 書き込み先: Vertex Color RGB / Vertex Color Alpha / UV | Geometry _Geometry_<br>Color* _Color_<br>Value* _Float_（1）<br>UV* _Vector_（0, 0, 0） | Geometry _Geometry_ |

## SDF

| ノード | 説明 | 設定 | 入力 | 出力 |
|---|---|---|---|---|
| **SDF Sphere** `GPU` | 球の距離場 |  | Radius _Float_（0.5）<br>Center _Vector_（0, 0, 0） | SDF _SDF_ |
| **SDF Box** `GPU` | 直方体の距離場。角を丸められます |  | Size _Vector_（1, 1, 1）<br>Rounding _Float_（0）<br>Center _Vector_（0, 0, 0） | SDF _SDF_ |
| **SDF Capsule** `GPU` | カプセルの距離場 |  | Radius _Float_（0.25）<br>Height _Float_（1）<br>Center _Vector_（0, 0, 0） | SDF _SDF_ |
| **SDF Torus** `GPU` | ドーナツ形の距離場 |  | Major Radius _Float_（0.5）<br>Minor Radius _Float_（0.15）<br>Center _Vector_（0, 0, 0） | SDF _SDF_ |
| **SDF Cylinder** `GPU` | 円柱の距離場 |  | Radius _Float_（0.5）<br>Height _Float_（1）<br>Center _Vector_（0, 0, 0） | SDF _SDF_ |
| **SDF Union** `GPU` | 2 つの形を合わせます |  | A _SDF_<br>B _SDF_ | SDF _SDF_ |
| **SDF Intersection** `GPU` | 2 つの形の重なりを残します |  | A _SDF_<br>B _SDF_ | SDF _SDF_ |
| **SDF Subtraction** `GPU` | A から B を削ります |  | A _SDF_<br>B _SDF_ | SDF _SDF_ |
| **Smooth Boolean** `GPU` | 継ぎ目をなめらかにつなぐ合成 | 演算: Union / Intersect / Subtract | A _SDF_<br>B _SDF_<br>Smoothness _Float_（0.1） | SDF _SDF_ |
| **SDF Repetition** `GPU` | 形を格子状に繰り返します。間隔が 0 の軸は繰り返しません |  | SDF _SDF_<br>Spacing _Vector_（2, 0, 2）<br>Count per Side _Vector_（2, 0, 2） | SDF _SDF_ |
| **SDF Twist** `GPU` | Y 軸まわりにねじります |  | SDF _SDF_<br>Angle per Unit _Float_（57.3°） | SDF _SDF_ |
| **SDF Bend** `GPU` | X 方向に沿って曲げます |  | SDF _SDF_<br>Angle per Unit _Float_（28.65°） | SDF _SDF_ |
| **SDF Displacement** `GPU` | ノイズなどで表面に凹凸を付けます。Amount は凹凸の最大の深さです |  | SDF _SDF_<br>Height* _Float_（0.5）<br>Midlevel _Float_（0.5）<br>Amount _Float_（0.1） | SDF _SDF_ |
| **SDF Shell** `GPU` | 中を空洞にして殻だけにします。Offset で膨らませることもできます |  | SDF _SDF_<br>Offset _Float_（0）<br>Thickness _Float_（0） | SDF _SDF_ |
| **SDF from Field** `GPU` | 位置から計算した値を距離とみなして形にします。負の部分が中身です |  | Distance* _Float_（0）<br>Bounds Min _Vector_（-1, -1, -1）<br>Bounds Max _Vector_（1, 1, 1）<br>Step Scale _Float_（0.5） | SDF _SDF_ |
| **Mesh to SDF** | 閉じたメッシュを距離場に変換します |  | Mesh _Mesh_<br>Voxel Size _Float_（0.05） | SDF _SDF_ |
| **SDF to Mesh** `GPU` | 距離場の表面をメッシュにします | 方式: Smooth (Surface Nets) / Sharp (Dual Contouring) | SDF _SDF_<br>Voxel Size _Float_（0.05）<br>Threshold _Float_（0） | Mesh _Mesh_ |

## Volume

| ノード | 説明 | 設定 | 入力 | 出力 |
|---|---|---|---|---|
| **Density Field** `GPU` | 位置から計算した密度をボリュームにします |  | Density* _Float_（1）<br>Bounds Min _Vector_（-1, -1, -1）<br>Bounds Max _Vector_（1, 1, 1）<br>Voxel Size _Float_（0.05） | Volume _Volume_ |
| **Mesh to Volume** | 閉じたメッシュの内側を密度で満たします |  | Mesh _Mesh_<br>Density _Float_（1）<br>Voxel Size _Float_（0.05）<br>Falloff _Float_（0.05） | Volume _Volume_ |
| **Volume to Mesh** | 密度がしきい値を超える部分をメッシュにします |  | Volume _Volume_<br>Threshold _Float_（0.5） | Mesh _Mesh_ |
| **Volume Noise** | ボリュームの密度を Field で変えます | 合成: Multiply / Add / Subtract | Volume _Volume_<br>Value* _Float_（1）<br>Strength _Float_（1） | Volume _Volume_ |
| **Volume Boolean** | 2 つのボリュームを合成します。結果は A と同じ細かさです | 演算: Union / Intersect / Subtract | A _Volume_<br>B _Volume_ | Volume _Volume_ |
| **Gradient Field** | ボリュームの密度と、密度が増える向きを読み取ります |  | Volume _Volume_<br>Position* _Vector_（Position） | Density _Float_<br>Gradient _Vector_ |

## Terrain

| ノード | 説明 | 設定 | 入力 | 出力 |
|---|---|---|---|---|
| **Height Field** `GPU` | 高さの Field から地形メッシュを作ります |  | Size _Float_（40）<br>Resolution _Integer_（257）<br>Height* _Float_（0）<br>Height Scale _Float_（1） | Terrain _Mesh_ |
| **Terrain Noise** `GPU` | 地形向けに組み合わせた起伏。Height Field の Height につなぎます | 種類: Hills / Ridges / Plains to Mountains / Terraces | Vector* _Vector_（Position）<br>Scale _Float_（0.05）<br>Detail _Integer_（7）<br>Roughness _Float_（0.5）<br>Seed _Integer_（0） | Height _Float_ |
| **Terrain Erosion** | 雨水による侵食と、急斜面の崩れを計算します。Grid か Height Field で作った格子の地形に使います |  | Terrain _Mesh_<br>Rain _Float_（1）<br>Erosion Rate _Float_（0.3）<br>Deposition Rate _Float_（0.3）<br>Sediment Capacity _Float_（4）<br>Talus Angle _Float_（40.11°）<br>Thermal Iterations _Integer_（10）<br>Seed _Integer_（0） | Terrain _Mesh_<br>Eroded _Float_ |
| **Slope Mask** `GPU` | 傾きが指定した範囲にある場所を 1 にします |  | Min Angle _Float_（0°）<br>Max Angle _Float_（34.38°）<br>Falloff _Float_（5.73°）<br>Up* _Vector_（0, 1, 0） | Mask _Float_ |
| **Altitude Mask** `GPU` | 高さが指定した範囲にある場所を 1 にします。Center を使うと惑星の標高になります | 高さの基準: World Y / Distance from Center | Min _Float_（0）<br>Max _Float_（1）<br>Falloff _Float_（0.1）<br>Sea Radius _Float_（1） | Mask _Float_<br>Altitude _Float_ |
| **Biome Distribution** `GPU` | 気温と湿度からバイオームの番号と色を決めます（0 海 / 1 砂浜 / 2 砂漠 / 3 草原 / 4 森林 / 5 ツンドラ / 6 岩 / 7 雪） |  | Altitude* _Float_（0）<br>Mountain Height _Float_（5）<br>Temperature* _Float_（0.6）<br>Moisture* _Float_（0.5）<br>Up* _Vector_（0, 1, 0） | Biome _Integer_<br>Color _Color_ |
| **Vegetation Distribution** `GPU` | 植物が育つ場所の密度。Distribute Points on Faces の Density につなぎます |  | Density _Float_（1）<br>Max Slope _Float_（34.38°）<br>Altitude Min _Float_（0.2）<br>Altitude Max _Float_（100）<br>Clumping _Float_（0.5）<br>Clump Scale _Float_（0.15）<br>Seed _Integer_（0）<br>Up* _Vector_（0, 1, 0） | Density _Float_ |
| **Rock Distribution** `GPU` | 岩が転がる場所の密度。緩い草地より斜面に多く置きます |  | Density _Float_（1）<br>Max Slope _Float_（57.3°）<br>Altitude Min _Float_（-100）<br>Altitude Max _Float_（100）<br>Clumping _Float_（0.5）<br>Clump Scale _Float_（0.15）<br>Seed _Integer_（0）<br>Up* _Vector_（0, 1, 0） | Density _Float_ |

## Planet

| ノード | 説明 | 設定 | 入力 | 出力 |
|---|---|---|---|---|
| **Planet Sphere** | 惑星の土台。視点からの距離に応じて細かさを自動で選べます |  | Radius _Float_（1）<br>Max Subdivisions _Integer_（6）<br>Distance LOD _Boolean_（オフ）<br>Viewer Position _Vector_（0, 0, 5）<br>Pixels per Edge _Float_（6） | Mesh _Mesh_<br>Level _Integer_ |
| **Planet Displacement** `GPU` | 大陸・海・山脈を持つ惑星の地形。中心から外側へ頂点を動かします | 海面を平らにする | Mesh _Mesh_<br>Continent Scale _Float_（1.6）<br>Sea Level _Float_（0.5）<br>Mountain Height _Float_（0.05）<br>Ocean Depth _Float_（0.03）<br>Detail _Integer_（8）<br>Seed _Integer_（0）<br>Extra Height* _Float_（0） | Mesh _Mesh_<br>Altitude _Float_<br>Ocean _Boolean_ |
| **Crater Generator** | クレーターの高さ。平面にも球にも使えます | 対象: Plane / Sphere | Count _Integer_（60）<br>Radius Min _Float_（0.02）<br>Radius Max _Float_（0.25）<br>Depth _Float_（0.2）<br>Rim _Float_（0.25）<br>Area Size _Float_（10）<br>Seed _Integer_（0） | Height _Float_ |
| **Mountain Generator** `GPU` | 1 つの山の高さ。Height Field や Set Position につなぎます |  | Vector* _Vector_（Position）<br>Center _Vector_（0, 0, 0）<br>Radius _Float_（10）<br>Height _Float_（6）<br>Ruggedness _Float_（0.5）<br>Crater Size _Float_（0）<br>Seed _Integer_（0） | Height _Float_ |
| **Cave Generator** `GPU` | つながった洞窟の空間（SDF）。岩の塊から SDF Subtraction で削って使います |  | Size _Vector_（8, 4, 8）<br>Tunnel Scale _Float_（0.35）<br>Tunnel Width _Float_（0.55）<br>Chambers _Float_（0.5）<br>Wall Detail _Float_（0.15）<br>Seed _Integer_（0） | SDF _SDF_ |
