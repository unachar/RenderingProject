# Material Graph で地形と立体を作る

## 表面を確認する

コンテンツブラウザーの asset/Material で MoteRockyGround を開き、Graph タブで Mote Stone Field の Density を 0.7 と 1 の間で変える。平面で分布を、球で UV の伸びを確認できる。色と粗さを編集する場合は MoteSurfaceSkin の Basalt、Weathered、Moss と Lerp を使う。

| ノード | 入力 | 出力 |
| --- | --- | --- |
| Mote Terrain Field | UV、Seed、Scale、Octaves（1～10） | 尾根を含む高さ。範囲は 0～1 に限定しない |
| Mote Stone Field | UV、Seed、Scale、Density（0～1） | 近傍9セルの岩の上面高さの最大値 |

UV を省略するとメッシュの UV を使う。Seed は 0～16777215 の整数。Scale は UV 上の周波数。色やマスクとして範囲を制限する場合は Saturate を挟む。どちらの高さも球面追跡用の距離には使えない。

## 立体を評価する

1. MoteHybridSDF を開く。新規グラフの場合は何も選択していない状態で Material Domain を Field にする。
2. Material Output の Density（正が内部）または Signed Distance（負が内部）の一方を接続する。Field Gradient と Material ID は任意。表面の色は Base Color に接続する。
3. 左側の Field Sample で Position を変更する。Field Gradient を省略すると Step を間隔とする中心差分でスカラー場の勾配を表示する。密度が内側ほど大きい場合、勾配は内向きになる。球の中心では距離の微分は定義されない。
4. 「テクスチャベイク（エンジン反映）」内の「地形をソリッド化」で幅、起伏の高さ、底面の深さを設定する。X と Z は幅の半分ずつ、Y は底面の深さの負値から起伏の高さまで。UV は XZ を幅で割って 0.5 を足した値になる。球や惑星が切れる場合は底面の深さを増やす。
5. ライブソリッドを追加するか OBJ に書き出す。OBJ の格子評価には GPU VM を使い、対応できない場合は CPU で評価する。三角形は CPU で生成する。CustomHLSL を使う場は対象外。

## Gaussian Splat

MoteProceduralSplat を開き、Field Sample の Preview GPU Splats を押す。変更後は再度押して更新する。Opaque discs をオンにすると各画素で最も近いディスクが表示される。オフでは中心の奥行き順に半透明の楕円を合成する。プレビューは固定視点、96×96、最大1024個。元のマテリアル球は表面表現の確認用。

「地形をソリッド化」の Export GPU Gaussian PLY でマテリアルの隣にファイルを作成する。既存ファイルがあれば連番になる。Field Sample の Splat quality で X/Z の分割数を指定する。Low は16、Medium は32、High は48（初期値）、Ultra は64、Custom は16〜64。変更後は Preview GPU Splats で再生成する。

GPU は4×4×4セルの8隅にあたる格子点を共有メモリにまとめ、125点を評価する。符号が変わる辺の交点の平均と勾配から位置と向きを求める。小さすぎる形状は格子点にかからず消えるため、評価範囲を狭めて確認する。メッシュと違い、切断面には蓋を付けない。

Dispatch は D3D12 タイムスタンプで測った抽出時間。読み戻し、CPU の色評価、プレビュー描画、ファイル出力は含まない。UAV は出力リソースの確保サイズを示す。

CPU で Base Color を評価し、次数0の球面調和係数、対数スケール、回転、ロジット不透明度を little-endian PLY に格納する。法線方向の厚みは接線方向の15%、不透明度は0.95。現在の出力では Material ID と明示的な Field Gradient はプレビューの数値確認用であり、Splat の向きは格子から計算する。

## 実装と参照元

参照した [mote bd31d2a](https://github.com/3merillon/mote/tree/bd31d2a) の MIT 表示は MaterialGraphTerrain.hlsli に収録。

| 参照先 | このエンジンでの扱い |
| --- | --- |
| field.wgsl の lift、octave、steepness | 起伏の二乗と尾根の混合をローカル UV 向けに調整。既存の格子ノイズを使用。計算量はオクターブ数に比例 |
| stones.wgsl の stone_at | 指数4の超楕円体を上面高さに変換。配置とサイズは既存ハッシュから決定 |
| skin.wgsl の stone_tint、paint | 岩色、苔色、粗さを編集可能なグラフに展開。地表の傾きと高さから混合率を計算 |
| src/world/ground.ts と emit.wgsl | 原典の間接実行による階層更新、親子の補間、半精度の格子と異なり、現在は指定範囲の均一格子。GPU から読み戻して処理 |
| splat.wgsl と hull.wgsl | 原典の逆深度と識別子のアトミック比較、遮蔽用の内側の殻は未移植。エディタでは画素ごとに候補を走査 |

格子評価の GPU 出力は1点16バイト、Splat 抽出は候補ごとに32バイト。正方形テクスチャの余白、読み戻し、行アラインメントを別途要する。抽出の計算量はセル数とグラフ評価コストの積、プレビューは画素数と表示件数の積。実測 VRAM や GPU 時間とは区別する。
