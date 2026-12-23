#pragma once
// プロファイラーの表示。計測の仕組みに依存しない写しを受け取るので、画面は単独で試せる
#include <cstdint>
#include <string>
#include <vector>

struct ProfilerSnapshot
{
    struct Event // GPU の区間。Depth は入れ子の深さ
    {
        std::string Name;
        double StartMs = 0, Ms = 0;
        uint32_t Depth = 0;
    };
    struct Pass
    {
        std::string Name;
        double CpuMs = 0, GpuMs = 0, GpuSelfMs = 0;
        uint64_t Draws = 0;
    };
    struct Memory
    {
        std::string Name;
        uint64_t Bytes = 0;
    };
    uint64_t Serial = 0;
    double FrameMs = 0, CpuMs = 0, GpuMs = 0;
    bool GpuValid = false;
    uint32_t DroppedEvents = 0;
    std::vector<Event> Events;
    std::vector<Pass> Passes;
    std::vector<std::pair<std::string, std::string>> Counters;
    uint64_t MemoryUsed = 0, MemoryBudget = 0;
    std::vector<Memory> MemoryParts; // 分かっている内訳
};

class ProfilerView
{
  public:
    void Push(const ProfilerSnapshot& snapshot); // 新しいフレームが届くたびに呼ぶ（Serial が同じなら無視する）
    void Draw();                                 // 現在のウィンドウの中に描く
    float BudgetMs = 1000.0f / 60;
    bool Paused = false;

  private:
    void DrawHistory(float height);
    void DrawTimeline();
    void DrawPasses();
    void DrawMemory();
    std::vector<ProfilerSnapshot> m_History; // 直近のフレーム。グラフをクリックすると、そのフレームを調べられる
    size_t m_Next = 0;
    int m_Selected = -1; // -1 = 最新
    int m_Tab = 0;
    float m_ZoomMs = 0, m_OffsetMs = 0; // 0 = 全体
    char m_Filter[64] = "";
    std::string m_Highlight;
    const ProfilerSnapshot* Current() const;
    const ProfilerSnapshot* At(size_t age) const; // 0 = 最新
};
