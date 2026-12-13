# エディターウィンドウ点検表（2026-12-13）

対象は `dev_main` の Dear ImGui 製エンジン内 UI。登録と描画処理の**ソース点検**であり、39 画面を実機で目視確認した結果ではない。独立したランチャー、外部ツール、各ウィンドウ内の子領域・右クリックメニューは登録数に含めない。

## 今回の共通ルール

- **領域**（29）：`EditorWindowRegistry::BeginEditorWindow`。タブ右クリックとオプションのヘッダーで同じ分類を使用。最大化・復元・閉じるをタイプ一覧の前に置く。選択中の項目へ初期フォーカスを合わせるのはコンボのみ。ヘッダー幅はパネルの残り幅を上限とし、名前をツールチップで補う。
- **専用**（9）：`DrawRenderFeatureWindows`。初回サイズを UI 倍率と作業領域に合わせる。テクスチャ以外の 8 枠は長い統計行やラベルのため横スクロールを許可。テクスチャ一覧はクリッパーで表示行が変わっても横幅を揺らさないようパスをツールチップで補う。
- **独自**（1）：Niagara は独自のタイトル・未保存制御を維持。共通領域に置き換えていない。
- 画面の優先順位は「作業対象 → 操作 → 補足」。既存のテーマ、フォント、コンパクト設定、余白を使用。プロパティは値の欄が 6 文字高未満ならラベルを上へ。XYZ はラベルを上に、それでも狭いときは軸ごとに改行。検索の説明はホバーでも表示。ツール列は次のボタンの実幅と余白を見て改行する。
- 保存キー `###EditorArea_<id>`、DockTitle、`###EditorDrawer`、レイアウト改訂番号、既定のパネルヘッダー非表示は変更しない。

## 登録順の点検表

「領域」「専用」は上記の共通変更。個別に変更していない内部レイアウトは確認点として記す。特記のないソースは `source/editor/` 配下。

| 登録 ID | 画面 | 経路・ソース | 今回の対応／実画面での確認点 |
|---|---|---|---|
| `scene` | ビューポート | 領域・editorscene | 映像の中央配置とギズモ座標はそのまま。ヘッダー切替後の映像とクリック位置を照合。 |
| `hierarchy` | アウトライナー | 領域・editorscene | 検索の説明を補完。長いシーン名と右寄せ「＋追加」、F2 を確認。 |
| `inspector` | インスペクター | 領域・editorinspectors / editorwidgets | プロパティ、XYZ、カテゴリを可変配置。最長カテゴリが入らないときはコンボ。選択は背景の塗り替えでなく上辺の印で示す。 |
| `assets` | コンテンツブラウザー | 領域・editorassets | 検索の説明を補完。フォルダー列を表示した状態で「上へ／再スキャン／ルート／作成」の列幅を確認。 |
| `console` | 出力ログ | 領域・editordebugwindows | レベル別件数、追従、コピーを実幅で改行。絞り込みとクリップボードの対象を維持。 |
| `history` | 操作履歴 | 領域・editorshell | 戻す・やり直し・件数が一列。履歴上限を増やして末尾の表示を確認。 |
| `changes` | 変更一覧 | 領域・editorqol | 件数を折り返し、保存ボタンは入らなければ次行。ダブルクリックのフォーカスは維持。 |
| `material` | マテリアルエディター | 領域・editormaterialassets / editorinspectors | アセット編集中と旧選択モデル表示の 2 経路。未保存時の閉じる動作とグラフ両脇の幅を確認。 |
| `procedural_studio` | プロシージャルスタジオ | 領域・proceduralstudiowindow | 可変 2 列。設定側の方式選択とプレビュー最小幅、列幅の復元を確認。 |
| `procedural` | プロシージャルパラメーター | 領域・editorprocedural | TerrainControls 内の「共通パラメータを全ノイズに反映」が長い。縮小時の横幅を確認。 |
| `animation` | アニメーションプレビュー | 領域・animationpreviewwindow | 可変 3 列。設定欄のメッシュ・ボーン・表情数と中央のプレビュー幅を確認。 |
| `niagara` | Niagara | 独自・niagarawindow | 左右パネルの有無でテーブル ID が変わる。最小化／最大化・未保存の確認を含む独自制御は変更なし。 |
| `una_codespace` | UNA Code Space | 領域・unacodespacewindow | API サイドバーと下部診断の固定寸法がある。縮小時の本文・入力候補・状態行を確認。 |
| `una_blueprint` | UNA Blueprint | 領域・unablueprintwindow | 未選択の長い案内文とノード一覧の固定幅を確認。グラフのドラッグ座標は変更なし。 |
| `chemistry` | 化学シミュレーション | 領域・editorchemistry | 再生／1 ステップ／リセットの並びと物理時間の単位を確認。 |
| `science_settings` | 科学設定 | 領域・editorscience | 説明は折り返し、NaturalScience への誘導は固定行。高倍率で誘導の末尾を確認。 |
| `science_studio` | ScienceStudio | 領域・editorsciencestudio | タブはスクロール対応。気体場の寸法・物理時間の長い統計行を確認。 |
| `sequencer` | シーケンサー | 領域・sequencerwindow | 保存されたツリー幅と検査欄の余白を確保する実装。狭い幅で再生ヘッド・分割線を確認。 |
| `textures` | テクスチャ一覧 | 専用・editordebugwindows | 空の説明とパスのツールチップを追加。行の高さは固定のまま。 |
| `render_settings` | レンダー設定 | 領域・imguimanager / editorwidgets | 固定の Deferred 表示を実際の描画モードに修正。解像度・FPS・ACES・FPS 固定を幅に追従。 |
| `atmosphere` | 大気シミュレーション | 領域・editordebugwindows | 時間帯プリセットと Sun の XYZ を可変配置。高さフォグの単位付きスライダーを確認。 |
| `clouds` | プロシージャルクラウド | 専用・rendering/cloud/cloudrenderer | 雲影連動時の光芒スライダーの長いラベルと無効状態を確認。 |
| `raytracing` | レイトレーシング | 領域・editorprocedural | 状態説明は既に折り返し。NRD バージョンと GPU パス数の同時表示を確認。 |
| `rim` | リム設定 | 領域・editorinspectors | 選択名とタブ下のリセットを確認。タブの状態は維持。 |
| `outline` | メッシュ単位のアウトライン | 領域・editordebugwindows | 未選択時はアウトライナーを案内。長い選択名は折り返し。 |
| `mesh_shading` | メッシュ単位のシェーディング | 領域・editordebugwindows | アウトラインと同じ選択案内・折り返し。モデル以外の選択も区別。 |
| `project_settings` | 環境設定 | 領域・editorsettings | バックバッファとシーン解像度が別行。両者が異なる設定で表示を照合。 |
| `physics_settings` | 物理設定 | 領域・editorsettings | 状態と Fixed Update の見出しが別。PMX リグのボディ・ジョイント件数を確認。 |
| `preferences` | エディター設定 | 領域・editorshell / editorpreferences | テーマ・倍率・フォントの設定タブ。倍率変更直後も選択項目が残るか確認。 |
| `render_debug` | 描画の概要 | 領域・editordebugwindows | 対応状況と実行可否の注意を分離し、日本語と折り返しに統一。 |
| `performance` | パフォーマンス | 領域・editordebugwindows | 負荷とフレーム制御に分類。計測値を維持し、超過表示と FPS バーをテーマ色に。ドック内は統計行を折り返す。 |
| `gbuffer` | G バッファー表示 | 領域・editordebugwindows | プレビューをフォント高と幅で 1／2 列に。Forward では切替先を案内。 |
| `gpu_scene` | GPU Scene | 専用・rendering/gpuscene/gpuscene | スロット数・容量・アップロード量の桁が増えたときに行末を確認。 |
| `gpu_driven` | GPU Driven Rendering | 専用・rendering/gpudriven/gpudrivenrenderer | パス選択、CPU フォールバック、初期化失敗の区別を確認。 |
| `visibility` | Visibility | 専用・rendering/visibility/gpuvisibility | 強制 LOD の自動値（-1）と右のラベルを確認。 |
| `mesh_shader` | Mesh Shader | 専用・rendering/meshshader/meshshaderrenderer | 地形詳細の見出しと各強度・スケールの末尾を確認。 |
| `mesh_nodes` | Mesh Nodes | 専用・rendering/meshnodes/meshnoderenderer | 非対応時に無効になるプレビューと説明文を確認。 |
| `asset_streaming` | Asset Streaming | 専用・models/staticmeshbake | ベイク統計の長い行とバックグラウンド処理中の無効ボタンを確認。 |
| `virtual_geometry` | Nanite / LOD | 専用・virtualgeometry/virtualgeometrydebug | 三角形数・超過件数の大きい値、計測待ちの表示を確認。 |

## 登録外の入口

- `imguimanager`：DockSpace 本体は既存のドックと上部メニューバーを維持。`editorworkspace`：ワークスペースバーはオーバーフローあり。一時ドロワーはログとブラウザーで共有、通常の配置に保存しない。
- `editorshell`：メインツールバーは中央の再生ボタン、下部ステータスバーはドロワーと変更件数、F3 検索はカテゴリ列と検索結果、ショートカット一覧は 2 列を高倍率で確認。
- `editorscene`：シェイプ作成設定は自動サイズ。`unacodespacewindow`：補完候補はカーソルそばの独立ポップアップ。`rendering/renderprofiler.h`：F9 計測は独立した長いカウンター列。各々、画面端での見切れを確認。
- モーダル 9 件：アセットの移動・削除（長いパス）、シーンの変更保存・別名保存（保存先）、マテリアルの未保存（エラー文）、関数に折りたたむ（名前入力）、Generated HLSL（コード）、Niagara の保存確認・Blueprint の未保存（保存／破棄／キャンセル）。このパスでは確認順・確定キー・既定操作は変更しない。

## 再確認

1. 登録と入口を照合：`git grep -n -E 'RegisterWindow\(\{|BeginEditorWindow\(|ImGui::Begin\(|BeginViewportSideBar\(|BeginPopupModal\(' -- source`。追加登録時には表の ID と対応する描画担当を更新する。
2. x64 Visual Studio Developer Command Prompt で `python tools/editor_layout_test.py`。実際の共通関数を抽出して同梱 ImGui と一時フォルダーでビルド。幅 120 / 180 / 280 / 640 px、倍率 1 / 1.5 / 2 倍で行の折り返し、非表示ラベル、明示幅、SameLine、表、XYZ、カテゴリ列、ボタンとチェックボックスの配置を検査。描画バックエンド・ECS には接続しない。
3. **未実施の実画面確認**：保存済みワークスペースから開始。Original / Light、標準 / コンパクト、800×600 とフル HD、UI 倍率 1 / 1.5 / 2 倍を組み合わせて上表を確認。右クリックとヘッダーからの種類切替、Shift+Space 復帰、Tab / Enter / Esc、マウスドラッグ、再起動後の配置も確認。ヘッドレスの寸法テストは実画面や日本語の読みやすさの確認を代替しない。
