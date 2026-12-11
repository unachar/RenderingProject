#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

// UNA Blueprint エディター（Unreal Engine のブループリントエディターと同じ構成）
//  左：My Blueprint（グラフ・関数・変数）  中央：グラフ  右：詳細  下：コンパイラ結果 / 検索 / 生成コード
class UnaBlueprintWindow
{
  public:
    static void OpenFile(const std::filesystem::path& path);
    static void Draw(bool* open);
    static bool HasFocus();
    // 未保存の変更があれば確認を出して false を返す
    static bool CanQuit();
    static void Shutdown();
    // 既定の内容（BeginPlay / Tick）で新しいブループリントを作る
    static bool CreateAsset(const std::filesystem::path& path, std::string& outError);

    // ImGuiManager の非公開機能（Undo 付きの割り当て・表示名）を使う窓口。エディター内部専用
    // 戻り値：割り当てた（失敗時は outMessage に理由）
    static bool AssignToEntity(uint32_t entity, const std::filesystem::path& path, std::string& outMessage);
    static const char* EntityDisplayName(uint32_t entity);
};
