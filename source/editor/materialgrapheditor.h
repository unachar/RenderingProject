#pragma once
#include "materialasset.h"

namespace MaterialGraphBake { struct NodeRequest; }
class MaterialGraphEditor
{
  public:
    static void BeginFrame();
    static uint64_t SolidGraphRevision(AssetHandle material);
    static bool PrepareSolid(AssetHandle material, MaterialGraphBake::NodeRequest& request, std::string& error);
    static void Draw(AssetHandle material);
    // UE 風の左パネル：ライブプレビュー（グラフ）/ エンジン描画プレビュー、選択ノードのプレビュー
    static void DrawPreviewPanel(AssetHandle material);
    // グラフを最大化中（左のプレビューパネルも隠す）
    static bool IsGraphMaximized();
    static bool HasFocus();
    static bool HasUnsavedChanges(AssetHandle material);
    static bool Save(AssetHandle material);
    static const char* LastError(AssetHandle material);
    static void Revert(AssetHandle material);
    static void Undo(bool redo);
    static void SaveRecovery();
    // 高速終了用：編集中の値を確定し、未保存のグラフを復旧キャッシュへ書く（ドキュメントもワーカーも破棄しない）
    static void FlushRecoveryForExit();
    static void Shutdown();
    // 新規作成などで、このハンドルの編集中グラフ / 未保存の復元データ / ライブ更新を破棄する
    // （同じ GUID が再利用されたとき、前のマテリアルのグラフが出てこないように）
    static void ForgetMaterial(AssetHandle material);
    // マテリアルをエディターで開く（インスタンスの作成 / 親を開く）
    static void OpenMaterial(AssetHandle material);
};


