# 研究バックログ

レンダリング担当とエンジン・言語担当が並列調査中。候補は一次資料、対象コード、RTX 3050 Laptop 4GBでの効果見込み、受け入れテストを添え、未採用も記録する。- RP-002の一次資料：[Shader Model 6.10 Group Wave Index](https://microsoft.github.io/hlsl-specs/proposals/0048-group-wave-index/)、[RTXDI Application Bridge](https://github.com/NVIDIA-RTX/RTXDI/blob/main/Doc/RtxdiApplicationBridge.md)。起動ログの機能回復を検証中で、常時有効化や高速化は別の判断。

## 第1便の候補（性能未測定）
- RP-005 P0 **UNA VMのスタック境界と初期メモリ調整**: 上限とゼロ引数の通常API呼び出しで安全な境界を先に確保してから初期容量を削減。1/1,000/3,000体・Wait/再帰/デバッガ/ASan。 [一次資料](https://www.lua.org/source/5.4/ldo.c.html)
- RP-006 P1 **Blueprintのグラフ隣接索引**: RP-004完了後。ピン・辺の索引、重複先勝ちと元の順序、診断・行マップを維持。 [一次資料](https://www.boost.org/doc/libs/1_89_0/libs/graph/doc/adjacency_list.html)
- RP-007 P1 **マテリアルVMコンパイラのレジスタ解析を密配列化**: 連番レジスタのlastUseとphysicalのハッシュ表を配列に変更、命令/出力ハッシュ、32〜2,000ノード、p50/p95と割当数。 [一次資料](https://llvm.org/docs/ProgrammersManual.html)
- RP-008 P2 **InputSystemの入力スナップショット**: 0/1/3,000体、押下/リリースとカメラ制限全フラグ同値。利益が薄ければ保留。 [一次資料](https://llvm.org/docs/Passes.html#licm-loop-invariant-code-motion)
- RP-009 P1 **RTXDI DIの履歴バッファ寿命再利用**: RP-002と同一設定の実機検証を先に完了。歴史バッファを一つにできるかUAV順序を証明、理論960×540 1spp 142.38→94.92MiB。画質・GPU時間は未測定。 [一次資料](https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ns-d3d12-d3d12_resource_barrier)

## 第2便
- RP-010 P0 **SSGIの4Kディスパッチを2次元化**: Windows D3D12 の Dispatch各軸65,535制限。合計タイル4Kで129,600、2048²で65,536。Ray Binning と SSGI を同条件で検証、原子操作削減は別件。 [一次資料](https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12graphicscommandlist-dispatch)
- RP-011 P0 **Blueprint生成の深い直列グラフでのクラッシュ防止**: 現行x64リリース相当の隔離テストで直列約128ノードにクラッシュ、閾値や原因は追試。既存の正当なグラフと診断を維持。
- RP-012 P1 **UNA補完の二重字句解析を省く**: 同じ入力prefixを1回だけ解析、未完式・UTF-8・スコープ隠蔽の候補一致。 [一次資料](https://clang.llvm.org/doxygen/classclang_1_1Preprocessor.html)
- RP-013 P1 **UNA BytecodeEmitterの名前検索を索引化**: 重複先勝ち、宣言順、文字列の空スロットを維持。生成物と診断を比較。 [一次資料](https://clang.llvm.org/doxygen/classclang_1_1IdentifierTable.html)
- RP-014 P2 **マテリアル関数ライブラリの走査を非同期化**: 現時点の追跡ファイル数が少なく、先に実機計測。大規模・遅いI/Oでは表示の応答性を測る。 [一次資料](https://docs.godotengine.org/en/stable/classes/class_editorfilesystem.html)
- RP-015 P2 **Unityビルドで頻繁に変更するファイルの分離**: 固定対象のみ試験。無変更・単体差分・フルビルド・PCH・リンクのA/B/B/A。 [一次資料](https://dev.epicgames.com/documentation/en-us/unreal-engine/build-configuration-for-unreal-engine)

## 第3便
- RP-016 P1 **ブルームのみのフレームで恒等コピーのディスパッチを省略**: fog/露出/MB/DOFなしに限定し、自己コピーを避ける。1080p HDRの理論読み書き−63.28 MiB/フレーム。GPU時間は未測定。HDR暗転再現、雲や天候、通常フォールバックを検証。 [一次資料](https://developer.nvidia.com/blog/advanced-api-performance-shaders/)
- RP-017 P1 **SSGI出力を直接書き込み中間16層を省略**: RP-010確認後。理論1080p HDR−15.82 MiB・1 dispatch。UAV型と過去キャッシュの互換、bin ON/OFF・alphaの画素同値を検証。 [一次資料](https://developer.nvidia.com/blog/advanced-api-performance-shaders/)
- RP-018 P0 **実行中のUNAスクリプトのライフタイムを保持**: 通常の自己・別エンティティ破棄処理で、処理終了まで実行中ランタイムを保持し、処理後は元参照を再取得・検証。根拠は静的確認段階。 [一次資料](https://isocpp.github.io/CppCoreGuidelines/CppCoreGuidelines#Rr-smartptrget)

## 第4便
- RP-019 P0 **UNAの生成エンティティ片付けに世代を導入**: 停止処理で再利用済みIDの別オブジェクトを削除しない。Registry EntityRef、既存復元テストを利用。 [一次資料](https://docs.unity.cn/Packages/com.unity.entities@1.0/api/Unity.Entities.Entity.html)
- RP-020 P1 **物理接触マップと配送バッファの再利用**: 順序、Enter/Stay/Exit、初回点、上限を維持。0/100/3,000ペアと入替率3種類で計測。 [一次資料](https://box2d.org/documentation/group__events.html)
- RP-021 P1 **接触イベントの遅延配送に世代確認**: 再利用IDに前フレームの接触を流さない。片側破棄時の有効な側のExitを維持。 [一次資料](https://box2d.org/documentation/group__events.html)
- RP-022 P1 **NRD鏡面反射の材質境界に2bit分類を試験**: 既存ガイドフォーマットを維持、opt-in A/Bで異材質間の漏れと静止ノイズを測る。同一材質内の流れには効果を期待しない。 [一次資料](https://github.com/NVIDIA-RTX/NRD/blob/master/README.md#integration)

## 第5便
- RP-023 P0 **ReSTIR GIの無効画素から古いリザーバ履歴が復活する経路を防ぐ**: 深度無効・奇数末尾でMを無効化し、非有限UVを再投影前に拒否。正当な現在データと既存NRD/反射を維持。 [一次資料](https://github.com/NVIDIA-RTX/RTXDI/blob/main/Doc/RestirGI.md)
- RP-024 P1 **テクスチャ昇格の予算チェックを先行しフットプリントを再利用**: 退避・昇格順を同値にし、フェンス維持。VRAM枯渇/解消、BC差替えと冷却タイマでp95・呼出数を測る。 [一次資料](https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12device-getcopyablefootprints)
- RP-025 P2 **Sampler Feedbackは観測専用から段階導入**: 対応検出と提出完了フェンス。観測SRVと本描画SRVを分離し、従来経路へフォールバック。最初から強制退避はしない。 [一次資料](https://microsoft.github.io/DirectX-Specs/d3d/SamplerFeedback.html)
- RP-026 P1 **Registryの型ごとのエンティティ索引を狭い型へ**: 既存ComponentStorageとは別。最大容量と欠損値で範囲を検証。理論索引領域2→1MiB、RSS未測定。 [一次資料](https://learn.microsoft.com/en-us/cpp/cpp/data-type-ranges?view=msvc-170)
- RP-027 P1 **マテリアルのベイク時刻だけの変更も変位を再アップロード**: 時間を使うグラフのみ時刻を差分判定。PSO構造キーは維持し、ベイクと描画比較。 [一次資料](https://bazel.build/remote/caching)
- RP-028 P1 **マテリアルプレビューの展開・検証を同じスナップショットで再利用**: 失敗とCustom HLSLの経路維持。既存23グラフでcold・1葉編集・親編集を計測。 [一次資料](https://llvm.org/docs/NewPassManager.html)
- RP-029 P2 **マテリアルVMのプレビュー用コンパイルをバッチ化**: 各処理の長大な仮想スタックは物理消費と混同しない。順次バッチでエラーの順序を保持。 [一次資料](https://learn.microsoft.com/en-us/windows/win32/procthread/thread-stack-size)
- RP-030 P1 **UNAの一時文字列回収で共有参照を一度だけ移動**: 同じ文字列番号の重複コピー回避、生存量に応じた回収閾値、Wait/debug/再読込みの参照保持。 [一次資料](https://www.lua.org/manual/5.4/manual.html#2.5.1)
- RP-031 P1 **UNAインスタンス間で不変の文字列リテラルを共有**: ホットリロード時の番号空間を保持。一時領域は個別、各インスタンスの上書きを混ぜない。 [一次資料](https://www.lua.org/source/5.4/lobject.h.html)

## 第6便と長期研究
- RP-032 queued **二段カリングのFirstとCombinedの可視データを共用**: 理論最大約91.55 MiB削減、同じ可視ID・速度・PSOフォールバックを実機検証 [一次資料](https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ns-d3d12-d3d12_resource_uav_barrier)
- RP-033 queued **可視クラスタ数からビニングを間接ディスパッチ**: 0/境界/満杯、phase別比率、疎・密でGPU p95測定 [一次資料](https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12graphicscommandlist-executeindirect)
- RP-034 queued **材質テクスチャの常駐状態取得とロックをまとめる**: 既存の同時取得APIを優先、3,000材質のCPU時間と同値 [一次資料](https://isocpp.github.io/CppCoreGuidelines/CppCoreGuidelines#Rconc-time)
- RP-035 queued **固定の隣接タップを層化低食い違い分布と比較**: 既定は固定のまま、静止分散・動くライト・時間と画質を測る [一次資料](https://github.com/NVIDIA-RTX/RTXDI/blob/main/ChangeLog.md)
- RP-036 deferred **LODをまたぐReSTIRの誤差測定**: UV対応と特許・利用条件を確認するまで移植なし [一次資料](https://research.nvidia.com/labs/rtr/publication/wang2026levelofdetail/)
- RP-037 queued **診断なしの再トークン化を省き行探索を二分化**: UTF-16位置、多言語、空診断の通知を完全維持 [一次資料](https://clangd.llvm.org/design/code)
- RP-038 queued **定数プールで型と値ビットが同じ定数を再利用**: 型・±0・実行結果・診断順を維持。値のpaddingは比較しない [一次資料](https://www.lua.org/source/5.4/lcode.c.html)
- RP-039 queued **不完全な復元を正常ロード扱いにせず、元のシーンを保全**: 部分復元で元ファイルへCtrl+Sしないことを一時ファイルで検証。収容容量の事前判定は別検証。 [一次資料](https://doc.qt.io/qt-6/qsavefile.html#cancelWriting)
- RP-040 queued **初回の中心サンプルに対する冗長な可視性レイを検証**: RP-023後、可視性レイ数と薄壁/深度差/POMの画素を同条件で確認 [一次資料](https://github.com/NVIDIA-RTX/RTXDI/blob/main/Doc/RestirGI.md)
- RP-042 P1 雲の位相を先にwrapしてから非整数倍率が掛かると折り返しで観測座標が不連続になる。倍率適用後にwrapし、影や反射を含め境界と無風を試験。[D3D12 Wrap](https://learn.microsoft.com/en-us/windows/desktop/api/d3d12/ne-d3d12-d3d12_texture_address_mode)
- RP-043 P1 **雲の履歴を設定の切替や風の移流に追従させる**: まず診断→通常とSeed/CustomVolume切替で履歴を切る。別段階でproceduralの前フレーム投影を巻き戻し前の風差分で補正。静止一致、雲縁誤差とGPU p95を比較。 [一次資料](https://github.com/Unity-Technologies/Graphics/blob/master/Packages/com.unity.render-pipelines.high-definition/Documentation~/volumetric-clouds-volume-override-reference.md)
- RP-044 P2 **地表の雲影透過率を画面間で共用する実験**: 現行積分と比較。512² R16Fの太陽投影1枚、最下層より下で全層を横切る太陽光のみ。その他の照明や雲内は現行。RTX3050で画質・光のちらつき・GPU p95の純改善が必要。 [一次資料](https://dev.epicgames.com/documentation/unreal-engine/volumetric-cloud-component-properties-in-unreal-engine?lang=en-US)
- RP-045 P1 **Assimpアニメーションの長いトラックのキー検索を高速化**: 有限かつ単調性を読込時検証し、重複キーの後ろを維持。合成256キー・4096検索で534,257→32,768比較、速度は未測定。 [一次資料](https://github.com/assimp/assimp/blob/master/include/assimp/anim.h)
- RP-046 P1 **サムネイルをフェンス完了前に過剰退避しない**: 解放予定量と実際の予算空きは別。次フレームまで処理を待つだけにし、未送信・別所有・表示中は維持する。 [一次資料](https://learn.microsoft.com/en-us/windows/win32/direct3d12/fence-based-resource-management)
- RP-047 P1 **メモリ不足時のグラフデータテクスチャの公開を安全にする**: upload/Map失敗時は旧ReadyとPendingを維持。コピー全件を準備後に公開し、先頭・途中・全失敗を注入。SRV差替の問題は別テスト。 [資料](https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12resource-map)
- RP-048 P1 **Blueprintデバッグ対象探しで同一パスのファイルI/Oを省く**: 従来の論理和を保ち文字列同一を先判定。不一致時はhardlink等のequivalent判定を維持。呼出単位で重複AssetPathの結果を再利用、API回数とp95を測定。 [資料](https://eel.is/c++draft/fs.op.equivalent)
- RP-049 P0 **マテリアルCPU評価器の未return経路を修正**: C4715を実ケースで確認。期待する色/ベクトル型の戻り値とCPU/GPU整合を検証して、breakで値未定義になる経路を修正。 [資料](https://learn.microsoft.com/en-us/cpp/error-messages/compiler-warnings/compiler-warning-level-1-c4715)
- RP-050 P0 **UNAの保存失敗で原本を失わないようにする**: 原本の直接truncをやめ、同じフォルダの一時ファイルの書き込みを確認後に置換。失敗時の原本バイト、Unicodeパスと読み込みを一時ファイルで検証。 [資料](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-movefileexw)
- RP-051 P0 **Blueprintの再置換失敗時に原本を残す**: 既存原本を削除してから再試行する経路を外す。初回・既存・置換拒否の回帰。 [資料](https://doc.qt.io/qt-6/qsavefile.html)
- RP-052 P1 **未知の将来版Blueprintを意図せず旧版で上書きしない**: version処理を明示して現行の互換性を保つ。未来版は失敗または読取専用、確実に原本を保護。
- RP-053 P0 **動的マテリアルテクスチャのリソース状態を正しく引き継ぐ**: PS|NON_PSのライブ更新をPS単独として遷移する候補をDebug Layerで再現。静的/動的ごとの状態、高度/発光/反射をテスト。 [資料](https://learn.microsoft.com/en-us/windows/win32/direct3d12/using-resource-barriers-to-synchronize-resource-states-in-direct3d-12)
- RP-054 P2 **世代復元後に旧free FIFOの順序が復活する境界条件を確認**: 削除→別ID削除→復元→再削除時に古いチケットで順序を追い越さないかを隔離fixtureで確認。RP-026とは独立。
- RP-055 P2 ReSTIR GIの空間候補を表面の適合度で選ぶ実験: 既存の可視性・MISを維持し、位置・法線の適合度だけを前選択に使用。薄壁や遮蔽解除の誤差・GPU p95・レジスタspillを同一設定で検証。 [一次資料](https://research.nvidia.com/labs/rtr/publication/junkins2026compatibility/)
- RP-056 P2 反射レイ配分のため遮蔽解除と時間変動を観測: まず計測のみ。安定タイルから動く輪郭への再配分が同一総レイ数で有効か。NRD hit距離・checkerboardは維持。 [一次資料](https://advances.realtimerendering.com/s2026/index.html)
- RP-057 P1 **極小のBloom画像で未書込の上位テクスチャを読まない**: 一段のときDownをプレビュー・最終合成に利用。2段以上と現行のHDR正規化を維持。
- RP-058 P0 **マテリアルインスタンス名の候補枯渇で別の既存資産を上書きしない**: 本体・メタ・グラフ・復旧用ファイルのいずれかがあれば候補を飛ばし、999候補枯渇や照会失敗は削除せず中止。純メモリモデル確認済み、実ファイル障害試験待ち。 [資料](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-createfilew)
- RP-059 P1 **OITの小さいアルファや強いHDR色の量子化誤差を検証**: 単層と複数レイヤをCPU基準・WARP/実機で比較。16bitで存続できる係数と色/重みを探索し、常時FP32は避ける。 [資料](https://jcgt.org/published/0002/02/09/)
- RP-060 P0 起動時の部分復元を既定シーンで上書きしない: RP-039後、パス空だけで既定シーンにしない。シーン置換前の失敗と、置換後の部分復元を区別し、残った内容を表示。dirty/trackingフラグに依存しない。 [資料](https://docs.godotengine.org/en/stable/classes/class_scenetree.html)
- RP-061 P1 使用をやめたTSR履歴とOITターゲットを安全に解放する: 明示OFFかつ猶予後、最終提出済みフェンス完了を条件に解放し再有効時の履歴初期化を検証。1080p等倍の理論上限約83.06MiB、実測前。 [資料](https://learn.microsoft.com/en-us/windows/win32/direct3d12/fence-based-resource-management)
