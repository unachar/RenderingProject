#include "pch.h"
#include "unablueprintwindow.h"
#include "imguimanager.h"
#include "editorworkspace.h"
#include "graphvisuals.h"
#include "graphui.h"
#include "editormenus.h"
#include "editorvectoricons.h"
#include "proceduralio.h"
#include "projectmanager.h"
#include "componentmanager.h"
#include "world.h"
#include "systems/scriptsystem.h"
#include "scripting/unablueprint.h"
#include "scripting/unavm.h"
#include "../../External/imgui-node-editor/imgui_node_editor.h"
#include <imgui.h>
#include <imgui_internal.h>
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <map>
#include <set>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

// ============================================================================
// UNA Blueprint エディター
//  ・Unreal Engine のブループリントエディターと同じ配置・操作
//    右クリック / Tab：ノード追加（検索・状況に合わせた絞り込み）、ピンから線を引いて離す：つながるノードだけを表示
//    Alt + クリック：ピンの線を切る、線をダブルクリック：中継点、C：コメントで囲む、Q：上端をそろえる
//    B / S / D / F / G / M / N / O / P を押しながらクリック：Branch / Sequence / Delay / For Loop / Gate /
//    MultiGate / DoN / DoOnce / BeginPlay を置く
//    変数を My Blueprint からドラッグ：Ctrl で Get、Alt で Set
//    F7：コンパイル、Ctrl+S：保存、Ctrl+F：検索、Ctrl+C / V / X / D：コピー / 貼り付け / 切り取り / 複製
//  ・再生中は「デバッグ対象」のエンティティの変数の値を表示し、実行されたノードと線を光らせる
// ============================================================================
namespace
{
    namespace Nodes = ax::NodeEditor;
    namespace BP = Una::Blueprint;

    const ImVec4 kErrorColor{1.0f, 0.36f, 0.32f, 1.0f};
    const ImVec4 kWarningColor{0.98f, 0.78f, 0.25f, 1.0f};
    const ImVec4 kOkColor{0.42f, 0.86f, 0.46f, 1.0f};

    // ------------------------------------------------------------------ 色（UE のピンの色に合わせる）
    ImVec4 PinColorVec(BP::PinType type)
    {
        if (BP::IsArrayPinType(type)) // 配列は要素と同じ色。形で区別する
        {
            type = BP::ArrayElementPinType(type);
        }
        switch (type)
        {
            case BP::PinType::Exec:
                return {0.95f, 0.95f, 0.95f, 1.0f};
            case BP::PinType::Bool:
                return {0.58f, 0.0f, 0.0f, 1.0f};
            case BP::PinType::Int:
                return {0.12f, 0.88f, 0.68f, 1.0f};
            case BP::PinType::Float:
                return {0.56f, 0.95f, 0.26f, 1.0f};
            case BP::PinType::Float2:
                return {0.80f, 0.60f, 1.0f, 1.0f};
            case BP::PinType::Float3:
                return {1.0f, 0.78f, 0.04f, 1.0f};
            case BP::PinType::Float4:
                return {0.05f, 0.38f, 0.95f, 1.0f};
            case BP::PinType::String:
                return {0.98f, 0.0f, 0.82f, 1.0f};
            case BP::PinType::Entity:
                return {0.0f, 0.66f, 0.96f, 1.0f};
            case BP::PinType::Transform:
                return {0.95f, 0.48f, 0.0f, 1.0f};
            case BP::PinType::Physics:
                return {0.22f, 0.50f, 1.0f, 1.0f};
            case BP::PinType::Light:
                return {0.40f, 0.82f, 1.0f, 1.0f};
            case BP::PinType::Material:
                return {0.45f, 0.62f, 0.95f, 1.0f};
            case BP::PinType::Camera:
                return {0.10f, 0.76f, 0.86f, 1.0f};
            case BP::PinType::Move:
                return {0.48f, 0.56f, 0.92f, 1.0f};
            case BP::PinType::AnimationModel:
                return {0.58f, 0.50f, 1.0f, 1.0f};
            case BP::PinType::Wildcard:
                return {0.62f, 0.62f, 0.64f, 1.0f};
            default:
                return {1, 1, 1, 1};
        }
    }

    ImU32 PinColor(BP::PinType type, float alpha = 1.0f)
    {
        ImVec4 color = PinColorVec(type);
        color.w = alpha;
        return ImGui::ColorConvertFloat4ToU32(color);
    }

    bool IsOriginal(const BP::Node& node)
    {
        const BP::NodeDefinition* def = BP::FindDefinition(node.Key);
        return def && def->Category == "UNA Original";
    }

    ImU32 HeaderColor(const BP::Node& node, BP::NodeStyle style)
    {
        if (IsOriginal(node) && style != BP::NodeStyle::Event)
        {
            return IM_COL32(18, 122, 118, 255);
        }
        switch (style)
        {
            case BP::NodeStyle::Event:
                return IsOriginal(node) ? IM_COL32(150, 50, 30, 255) : IM_COL32(150, 22, 22, 255);
            case BP::NodeStyle::Function:
            case BP::NodeStyle::Latent:
                return IM_COL32(42, 92, 158, 255);
            case BP::NodeStyle::PureFunction:
                return IM_COL32(64, 124, 62, 255);
            case BP::NodeStyle::FlowControl:
                return IM_COL32(96, 96, 100, 255);
            case BP::NodeStyle::FunctionEntry:
            case BP::NodeStyle::FunctionResult:
                return IM_COL32(112, 62, 156, 255);
            case BP::NodeStyle::VariableSet:
                return IM_COL32(60, 64, 76, 255);
            case BP::NodeStyle::Original:
                return IM_COL32(18, 122, 118, 255);
            default:
                return IM_COL32(80, 80, 80, 255);
        }
    }

    // ------------------------------------------------------------------ ピンのアイコン
    float PinIconWidth()
    {
        return GraphVisuals::PinIconWidth();
    }

    // 実行ピン：右向きの五角形（未接続は枠だけ）
    void ExecPinIcon(bool connected, ImU32 color)
    {
        const float lineHeight = ImGui::GetTextLineHeight();
        ImGui::Dummy(ImVec2(PinIconWidth(), lineHeight));
        const ImVec2 min = ImGui::GetItemRectMin();
        const float size = lineHeight * 0.72f;
        const float x0 = min.x + 1.0f;
        const float y0 = min.y + (lineHeight - size) * 0.5f;
        const ImVec2 points[5] = {{x0, y0},
                                  {x0 + size * 0.55f, y0},
                                  {x0 + size * 0.95f, y0 + size * 0.5f},
                                  {x0 + size * 0.55f, y0 + size},
                                  {x0, y0 + size}};
        ImDrawList* draw = ImGui::GetWindowDrawList();
        if (connected)
        {
            draw->AddConvexPolyFilled(points, 5, color);
        }
        else
        {
            draw->AddPolyline(points, 5, color, ImDrawFlags_Closed, 1.6f);
        }
    }

    // 配列ピン：3×3 の格子（未接続は中央を抜く）
    void ArrayPinIcon(bool connected, ImU32 color)
    {
        const float lineHeight = ImGui::GetTextLineHeight();
        ImGui::Dummy(ImVec2(PinIconWidth(), lineHeight));
        const ImVec2 min = ImGui::GetItemRectMin();
        const float size = lineHeight * 0.66f;
        const float cell = size / 3.0f;
        const float x0 = min.x + 1.0f;
        const float y0 = min.y + (lineHeight - size) * 0.5f;
        for (int i = 0; i < 9; ++i)
        {
            if (i == 4 && !connected)
            {
                continue;
            }
            const ImVec2 corner(x0 + static_cast<float>(i % 3) * cell, y0 + static_cast<float>(i / 3) * cell);
            ImGui::GetWindowDrawList()->AddRectFilled(corner, {corner.x + cell * 0.72f, corner.y + cell * 0.72f}, color);
        }
    }

    void PinIcon(const BP::Pin& pin, bool connected)
    {
        if (BP::IsArrayPinType(pin.Type))
        {
            ArrayPinIcon(connected, PinColor(pin.Type));
            return;
        }
        if (pin.Type == BP::PinType::Exec)
        {
            ExecPinIcon(connected, PinColor(pin.Type));
        }
        else
        {
            GraphVisuals::PinIcon(PinColor(pin.Type), connected);
        }
    }

    // ------------------------------------------------------------------ 状態
    struct GraphView
    {
        Nodes::EditorContext* Context = nullptr;
        std::unordered_set<uint32_t> Placed; // 位置を Nodes に渡したノード
        int FramesUntilFit = 2;
    };

    enum class DetailsKind
    {
        None,
        Variable,
        Function,
    };

    enum class CompileStatus
    {
        NeedsCompile,
        UpToDate,
        Warning,
        Error,
    };

    struct PaletteAction
    {
        std::string Title;
        std::string Category;
        std::string Tooltip;
        std::string Search; // 小文字にした検索用の文字列
        std::string Key;
        std::string Name;
        BP::PinType ValueType = BP::PinType::Wildcard;
        // 状況に合わせた絞り込み用：ピンの型と向き（Wildcard は WildTypes のどれにでもなる）
        std::vector<std::pair<BP::PinType, bool>> Pins;
        std::vector<BP::PinType> WildTypes;
        bool AcceptsAnyString = false;
    };

    struct FindResult
    {
        std::string Graph;
        uint32_t Node = 0;
        std::string Text;
    };

    struct State
    {
        std::filesystem::path Path;
        BP::Asset Asset;
        bool Loaded = false;
        bool Dirty = false;
        int ActiveGraph = 0;
        std::vector<std::string> OpenTabs;
        std::string SelectTab;
        std::map<std::string, GraphView> Views;

        // 元に戻す（アセット全体のスナップショット）
        std::vector<std::string> UndoStack;
        std::vector<std::string> RedoStack;
        std::string Stable;
        bool Changed = false;

        // コンパイル
        CompileStatus Status = CompileStatus::NeedsCompile;
        BP::GeneratedSource LastCompile;
        std::unordered_map<uint32_t, std::pair<bool, std::string>> NodeProblems; // ノード → (警告か, 文言)

        // 詳細パネル
        DetailsKind Details = DetailsKind::None;
        std::string DetailsName;
        char RenameBuffer[128]{};
        std::vector<uint32_t> Selection;

        // ノード追加メニュー
        char Search[128]{};
        ImVec2 PalettePosition{};
        uint32_t PaletteFromPin = 0;
        bool PaletteContextSensitive = true;
        bool OpenPalette = false;
        int PaletteCursor = 0;
        std::vector<PaletteAction> Actions;

        // My Blueprint
        char MyBlueprintFilter[64]{};
        // 検索
        char FindText[128]{};
        std::vector<FindResult> FindResults;
        bool FocusFind = false;
        int BottomTab = 0; // 0: コンパイラ結果, 1: 検索結果, 2: 生成コード
        bool ShowBottom = true;
        int RequestBottomTab = -1;

        // 移動・選択の予約（次のフレームで適用）
        std::string FocusGraph;
        uint32_t FocusNode = 0;
        int FocusDelay = 0;
        std::vector<uint32_t> PendingSelect;
        std::vector<uint32_t> PendingCollapse; // 関数にまとめるノード

        // 変数のドロップ（Get / Set を選ぶ）
        std::string DropVariable;
        ImVec2 DropPosition{};
        bool OpenDropMenu = false;

        // コメントの名前変更
        uint32_t EditingComment = 0;
        char CommentBuffer[256]{};

        // デバッグ
        EntityID DebugEntity = g_kINVALID_ENTITY;
        const Una::CompiledProgram* CachedProgram = nullptr;
        std::unordered_map<std::string, uint16_t> GlobalSlots;
        std::unordered_map<uint32_t, int32_t> LastCounts;
        std::unordered_map<uint32_t, double> FlashTimes;
        std::unordered_set<uint32_t> ExecutedThisFrame;

        bool ShowMinimap = false;
        bool Maximized = false;
        bool Focused = false;
        bool PendingFocusWindow = false;
        std::string Message;
        std::string ConnectHint;

        // 未保存の確認
        bool ConfirmOpen = false;
        std::filesystem::path PendingOpen;
        bool PendingQuit = false;
    };

    State s;

    double Now()
    {
        return ImGui::GetTime();
    }

    std::string ToLower(std::string text)
    {
        for (char& c : text)
        {
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        return text;
    }

    std::string PathToUtf8(const std::filesystem::path& path)
    {
        const auto text = path.generic_u8string();
        return std::string(text.begin(), text.end());
    }

    BP::Graph* ActiveGraph()
    {
        if (s.ActiveGraph < 0 || s.ActiveGraph >= static_cast<int>(s.Asset.Graphs.size()))
        {
            s.ActiveGraph = 0;
        }
        return s.Asset.Graphs.empty() ? nullptr : &s.Asset.Graphs[static_cast<size_t>(s.ActiveGraph)];
    }

    int GraphIndex(const std::string& name)
    {
        for (size_t i = 0; i < s.Asset.Graphs.size(); ++i)
        {
            if (s.Asset.Graphs[i].Name == name)
            {
                return static_cast<int>(i);
            }
        }
        return -1;
    }

    void DestroyViews()
    {
        for (auto& [name, view] : s.Views)
        {
            if (view.Context)
            {
                Nodes::DestroyEditor(view.Context);
            }
        }
        s.Views.clear();
    }

    GraphView& View(const std::string& graphName)
    {
        GraphView& view = s.Views[graphName];
        if (!view.Context)
        {
            Nodes::Config config;
            config.SettingsFile = nullptr;
            config.CanvasSizeMode = Nodes::CanvasSizeMode::CenterOnly;
            view.Context = Nodes::CreateEditor(&config);
            view.FramesUntilFit = 2;
        }
        return view;
    }

    // ノードの位置をもう一度 Nodes に渡す（元に戻す / 読み込みの後）
    void ResetPlacements()
    {
        for (auto& [name, view] : s.Views)
        {
            view.Placed.clear();
        }
    }

    void OpenTab(const std::string& graphName)
    {
        if (std::find(s.OpenTabs.begin(), s.OpenTabs.end(), graphName) == s.OpenTabs.end())
        {
            s.OpenTabs.push_back(graphName);
        }
        s.SelectTab = graphName;
        const int index = GraphIndex(graphName);
        if (index >= 0)
        {
            s.ActiveGraph = index;
        }
    }

    void MarkChanged()
    {
        s.Changed = true;
        s.Dirty = true;
        s.Status = CompileStatus::NeedsCompile;
    }

    void ResetHistory()
    {
        s.UndoStack.clear();
        s.RedoStack.clear();
        s.Stable = BP::Serialize(s.Asset);
        s.Changed = false;
    }

    // 変更をまとめて 1 つの「元に戻す」単位にする（ドラッグ中・入力中は待つ）
    void CommitHistory()
    {
        if (!s.Changed || ImGui::IsMouseDown(ImGuiMouseButton_Left) || ImGui::IsAnyItemActive())
        {
            return;
        }
        const std::string current = BP::Serialize(s.Asset);
        if (current != s.Stable)
        {
            s.UndoStack.push_back(std::move(s.Stable));
            if (s.UndoStack.size() > 200)
            {
                s.UndoStack.erase(s.UndoStack.begin());
            }
            s.RedoStack.clear();
            s.Stable = current;
        }
        s.Changed = false;
    }

    void RestoreSnapshot(const std::string& text)
    {
        BP::Asset restored;
        std::string error;
        if (!BP::Deserialize(text, restored, error))
        {
            s.Message = error;
            return;
        }
        s.Asset = std::move(restored);
        s.Stable = text;
        ResetPlacements();
        // なくなったグラフのタブを閉じる
        s.OpenTabs.erase(std::remove_if(s.OpenTabs.begin(), s.OpenTabs.end(),
                                        [](const std::string& name) { return GraphIndex(name) < 0; }),
                         s.OpenTabs.end());
        if (s.OpenTabs.empty() && !s.Asset.Graphs.empty())
        {
            s.OpenTabs.push_back(s.Asset.Graphs[0].Name);
        }
        s.Dirty = true;
        s.Status = CompileStatus::NeedsCompile;
    }

    void Undo()
    {
        // まだ履歴に積んでいない変更があれば、先に 1 つの単位として積む
        if (s.Changed)
        {
            const std::string current = BP::Serialize(s.Asset);
            if (current != s.Stable)
            {
                s.UndoStack.push_back(s.Stable);
                s.Stable = current;
            }
            s.Changed = false;
        }
        if (s.UndoStack.empty())
        {
            return;
        }
        s.RedoStack.push_back(s.Stable);
        const std::string previous = s.UndoStack.back();
        s.UndoStack.pop_back();
        RestoreSnapshot(previous);
        s.Message = "元に戻しました";
    }

    void Redo()
    {
        if (s.RedoStack.empty())
        {
            return;
        }
        s.UndoStack.push_back(s.Stable);
        const std::string next = s.RedoStack.back();
        s.RedoStack.pop_back();
        RestoreSnapshot(next);
        s.Message = "やり直しました";
    }

    // ------------------------------------------------------------------ 実行中のエンティティ
    bool SamePath(const std::string& assetPath)
    {
        if (assetPath.empty() || s.Path.empty())
        {
            return false;
        }
        const std::filesystem::path other = std::filesystem::u8path(assetPath);
        if (other.native() == s.Path.native() ||
            ToLower(PathToUtf8(other.lexically_normal())) == ToLower(PathToUtf8(s.Path.lexically_normal())))
        {
            return true;
        }
        // Distinct spellings can still identify the same file (relative paths, hard links or junctions).
        std::error_code error;
        return std::filesystem::exists(other, error) && std::filesystem::equivalent(other, s.Path, error);
    }

    std::vector<EntityID> EntitiesUsingBlueprint()
    {
        std::vector<EntityID> result;
        if (s.Path.empty())
        {
            return result;
        }
        // View keys borrow the script paths only during this read-only scan, never across a reload.
        std::unordered_map<std::string_view, bool> matches;
        for (EntityID entity : ComponentManager::GetDenseEntities<ScriptComponent>())
        {
            if (!Registry::IsAlive(entity) || !ComponentManager::HasComponent<ScriptComponent>(entity))
            {
                continue;
            }
            const auto& path = ComponentManager::GetComponentUnchecked<ScriptComponent>(entity).AssetPath;
            if (path.empty())
            {
                continue;
            }
            const auto [entry, fresh] = matches.try_emplace(path, false);
            if (fresh)
            {
                entry->second = SamePath(path);
            }
            if (entry->second)
            {
                result.push_back(entity);
            }
        }
        return result;
    }

    // コンパイルしたコードを、このブループリントを使うエンティティに反映する（UE の「コンパイル」と同じく保存は別）
    void ApplyToRuntime(const std::string& code)
    {
        for (EntityID entity : EntitiesUsingBlueprint())
        {
            auto& script = ComponentManager::GetComponentUnchecked<ScriptComponent>(entity);
            if (script.SourceCode != code)
            {
                script.SourceCode = code;
                ScriptSystem::EnsureCompiled(entity, script, false);
            }
        }
    }

    bool Compile(bool quiet = false)
    {
        s.LastCompile = BP::GenerateSource(s.Asset);
        const bool success = BP::CompileAndMap(s.LastCompile);
        s.NodeProblems.clear();
        bool warnings = false;
        for (const auto& diagnostic : s.LastCompile.Diagnostics)
        {
            warnings |= diagnostic.IsWarning;
            if (diagnostic.NodeId != 0)
            {
                auto& slot = s.NodeProblems[diagnostic.NodeId];
                if (slot.second.empty() || (slot.first && !diagnostic.IsWarning))
                {
                    slot = {diagnostic.IsWarning, diagnostic.Message};
                }
            }
        }
        if (!success)
        {
            s.Status = CompileStatus::Error;
            s.Message = "コンパイルエラー（" + std::to_string(s.LastCompile.Diagnostics.size()) + " 件）";
            s.ShowBottom = true;
            s.RequestBottomTab = 0;
            return false;
        }
        s.Status = warnings ? CompileStatus::Warning : CompileStatus::UpToDate;
        ApplyToRuntime(s.LastCompile.Code);
        if (!quiet)
        {
            s.Message = warnings ? "コンパイル完了（警告あり）" : "コンパイル完了";
        }
        return true;
    }

    bool Save()
    {
        if (s.Path.empty())
        {
            std::filesystem::path chosen;
            if (!ProceduralIO::SaveFileDialog(L"UNA Blueprint (*.unabp)\0*.unabp\0", L"unabp", L"NewBlueprint.unabp",
                                              chosen))
            {
                return false;
            }
            s.Path = chosen;
        }
        Compile(true); // UE の「保存時にコンパイル」と同じ
        std::string error;
        if (!BP::SaveToFile(s.Path, s.Asset, error))
        {
            s.Message = error;
            ImGuiManager::AddLog("UNA Blueprint 保存失敗: %s", error.c_str());
            return false;
        }
        s.Dirty = false;
        s.Message = "保存しました";
        ImGuiManager::AddLog("UNA Blueprint 保存: %s", PathToUtf8(s.Path).c_str());
        return true;
    }

    void LoadNow(const std::filesystem::path& path)
    {
        BP::Asset asset;
        std::string error;
        if (!BP::LoadFromFile(path, asset, error))
        {
            ImGuiManager::AddLog("%s", error.c_str());
            s.Message = error;
            return;
        }
        DestroyViews();
        s.Asset = std::move(asset);
        s.Path = path;
        s.Loaded = true;
        s.Dirty = false;
        s.ActiveGraph = 0;
        s.OpenTabs = {s.Asset.Graphs[0].Name};
        s.SelectTab = s.Asset.Graphs[0].Name;
        s.Details = DetailsKind::None;
        s.Selection.clear();
        s.DebugEntity = g_kINVALID_ENTITY;
        s.LastCounts.clear();
        s.FlashTimes.clear();
        s.FindResults.clear();
        ResetHistory();
        Compile(true);
        s.Message = "開きました: " + PathToUtf8(path.filename());
    }

    // ------------------------------------------------------------------ ノードの追加
    void SelectLater(std::vector<uint32_t> nodes)
    {
        s.PendingSelect = std::move(nodes);
    }

    // 新しいノードのピンのうち、from とつなげる最初のピンへつなぐ
    void AutoConnect(BP::Graph& graph, BP::Node& node, uint32_t fromPin)
    {
        const BP::Pin* source = nullptr;
        if (!graph.FindPinOwner(fromPin, &source) || !source)
        {
            return;
        }
        const bool sourceIsOutput = !source->IsInput;
        const auto& candidates = sourceIsOutput ? node.Inputs : node.Outputs;
        std::vector<uint32_t> ids;
        for (const auto& pin : candidates)
        {
            ids.push_back(pin.Id);
        }
        // 同じ型を優先し、なければ変換できるピン
        for (int pass = 0; pass < 2; ++pass)
        {
            for (const uint32_t id : ids)
            {
                const BP::Pin* pin = nullptr;
                graph.FindPinOwner(id, &pin);
                if (!pin)
                {
                    continue;
                }
                const bool sameType = pin->Type == source->Type || pin->Type == BP::PinType::Wildcard;
                if (pass == 0 && !sameType)
                {
                    continue;
                }
                std::string reason;
                const uint32_t out = sourceIsOutput ? fromPin : id;
                const uint32_t in = sourceIsOutput ? id : fromPin;
                if (BP::CanConnect(graph, out, in, reason) && BP::Connect(s.Asset, graph, out, in, reason))
                {
                    return;
                }
            }
        }
    }

    uint32_t AddNodeAt(BP::Graph& graph, const std::string& key, ImVec2 position, const std::string& name = {},
                       BP::PinType valueType = BP::PinType::Wildcard, uint32_t fromPin = 0)
    {
        BP::Node& node = BP::AddNode(s.Asset, graph, key, position.x, position.y, name, valueType);
        const uint32_t id = node.Id;
        if (fromPin != 0)
        {
            AutoConnect(graph, *graph.FindNode(id), fromPin);
        }
        MarkChanged();
        SelectLater({id});
        return id;
    }

    // ------------------------------------------------------------------ ノード追加メニュー（アクション）
    void AddPinsFromDefinition(PaletteAction& action, const BP::NodeDefinition& def)
    {
        for (const auto& pin : def.Inputs)
        {
            action.Pins.push_back({pin.Type == BP::PinType::Wildcard && action.ValueType != BP::PinType::Wildcard
                                       ? action.ValueType
                                       : pin.Type,
                                   true});
        }
        for (const auto& pin : def.Outputs)
        {
            action.Pins.push_back({pin.Type == BP::PinType::Wildcard && action.ValueType != BP::PinType::Wildcard
                                       ? action.ValueType
                                       : pin.Type,
                                   false});
        }
        if (def.DynamicPins)
        {
            action.Pins.push_back({BP::PinType::Exec, false});
        }
        if (def.UsesWildcard && action.ValueType == BP::PinType::Wildcard)
        {
            action.WildTypes = def.WildcardTypes.empty() ? BP::VariableTypes() : def.WildcardTypes;
        }
        action.AcceptsAnyString = def.Op == BP::NodeOp::PrintString || def.Op == BP::NodeOp::Append ||
                                  def.Op == BP::NodeOp::ToString ||
                                  (def.Static && def.Static->AcceptsAnySingleArgument);
    }

    void BuildActions(const BP::Graph& graph)
    {
        s.Actions.clear();
        const bool functionGraph = graph.Kind == BP::GraphKind::Function;
        const auto hasNode = [&graph](const std::string& key) {
            return std::any_of(graph.Nodes.begin(), graph.Nodes.end(), [&](const BP::Node& n) { return n.Key == key; });
        };
        const auto finish = [](PaletteAction& action, const std::string& keywords) {
            action.Search = ToLower(action.Title + " " + action.Category + " " + keywords);
        };
        for (const auto& def : BP::Definitions())
        {
            if (def.Category.empty())
            {
                continue;
            }
            if (functionGraph && def.EventGraphOnly)
            {
                continue;
            }
            if (!functionGraph && def.Op == BP::NodeOp::FunctionResult)
            {
                continue;
            }
            if (BP::IsSingletonEvent(def.Op) && hasNode(def.Key))
            {
                continue; // UE と同じく、同じイベントは 1 つだけ
            }
            const bool perComponent = def.Op == BP::NodeOp::GetComponent || def.Op == BP::NodeOp::HasComponent ||
                                      def.Op == BP::NodeOp::AddComponent;
            const bool perVector = def.Op == BP::NodeOp::MakeVector || def.Op == BP::NodeOp::BreakVector;
            const bool perLiteral = def.Op == BP::NodeOp::Literal;
            std::vector<BP::PinType> variants;
            if (perComponent)
            {
                for (BP::PinType type : BP::VariableTypes())
                {
                    if (BP::IsComponentPinType(type))
                    {
                        variants.push_back(type);
                    }
                }
            }
            else if (perVector || perLiteral)
            {
                variants = def.WildcardTypes;
            }
            else
            {
                variants.push_back(BP::PinType::Wildcard);
            }
            for (BP::PinType variant : variants)
            {
                PaletteAction action;
                action.Key = def.Key;
                action.Category = def.Category;
                action.Tooltip = def.Tooltip;
                action.ValueType = variant;
                if (perComponent)
                {
                    action.Title = def.Title + " (" + BP::PinTypeDisplayName(variant) + ")";
                }
                else if (perVector)
                {
                    action.Title = std::string(def.Op == BP::NodeOp::MakeVector ? "Make " : "Break ") +
                                   BP::PinTypeDisplayName(variant);
                }
                else if (perLiteral)
                {
                    action.Title = std::string("Make Literal ") + BP::PinTypeDisplayName(variant);
                }
                else
                {
                    action.Title = def.Title;
                    if (def.Style == BP::NodeStyle::Operator && def.Title.size() <= 3)
                    {
                        // 記号だけのノードは検索しやすいよう名前を添える（UE の「float + float」と同じ）
                        const std::string word = def.Key.substr(def.Key.find('.') + 1);
                        action.Title = def.Title + "  " + word;
                    }
                }
                if (perVector)
                {
                    const int dimension = Una::GetVectorDimension(BP::ToValueType(variant));
                    for (int i = 0; i < dimension; ++i)
                    {
                        action.Pins.push_back({BP::PinType::Float, def.Op == BP::NodeOp::MakeVector});
                    }
                    action.Pins.push_back({variant, def.Op != BP::NodeOp::MakeVector});
                }
                else if (perLiteral)
                {
                    action.Pins.push_back({variant, false});
                }
                else
                {
                    AddPinsFromDefinition(action, def);
                }
                finish(action, def.Keywords);
                s.Actions.push_back(std::move(action));
            }
        }
        // 変数
        for (const auto& variable : s.Asset.Variables)
        {
            PaletteAction get;
            get.Key = "Variable.Get";
            get.Name = variable.Name;
            get.Title = "Get " + variable.Name;
            get.Category = "Variables";
            get.Tooltip = variable.Tooltip.empty() ? std::string("変数の値を読みます") : variable.Tooltip;
            get.Pins = {{variable.Type, false}};
            finish(get, "変数 get 取得");
            s.Actions.push_back(get);
            PaletteAction set;
            set.Key = "Variable.Set";
            set.Name = variable.Name;
            set.Title = "Set " + variable.Name;
            set.Category = "Variables";
            set.Tooltip = "変数に値を入れます";
            set.Pins = {{BP::PinType::Exec, true}, {variable.Type, true}, {BP::PinType::Exec, false}, {variable.Type, false}};
            finish(set, "変数 set 代入");
            s.Actions.push_back(set);
        }
        // 関数
        for (const auto& function : s.Asset.Graphs)
        {
            if (function.Kind != BP::GraphKind::Function)
            {
                continue;
            }
            PaletteAction call;
            call.Key = "Function.Call";
            call.Name = function.Name;
            call.Title = function.Name;
            call.Category = "Functions";
            call.Tooltip = function.Description.empty() ? std::string("このブループリントの関数") : function.Description;
            if (!function.Pure)
            {
                call.Pins = {{BP::PinType::Exec, true}, {BP::PinType::Exec, false}};
            }
            for (const auto& parameter : function.Inputs)
            {
                call.Pins.push_back({parameter.Type, true});
            }
            if (function.HasOutput)
            {
                call.Pins.push_back({function.OutputType, false});
            }
            finish(call, "関数 function call");
            s.Actions.push_back(call);
        }
        // カスタムイベントの呼び出し
        if (!s.Asset.Graphs.empty())
        {
            for (const auto& node : s.Asset.Graphs[0].Nodes)
            {
                if (node.Key != "Event.Custom")
                {
                    continue;
                }
                PaletteAction call;
                call.Key = "Event.CallCustom";
                call.Name = node.Name;
                call.Title = "Call " + node.Name;
                call.Category = "Events|Custom";
                call.Tooltip = "カスタムイベント「" + node.Name + "」を呼び出します";
                call.Pins = {{BP::PinType::Exec, true}, {BP::PinType::Exec, false}};
                finish(call, "カスタムイベント 呼び出し call custom event");
                s.Actions.push_back(call);
            }
        }
    }

    bool ActionMatchesPin(const PaletteAction& action, BP::PinType type, bool fromOutput)
    {
        for (const auto& [pinType, isInput] : action.Pins)
        {
            if (fromOutput != isInput)
            {
                continue; // 出力から引いたら、相手は入力ピン
            }
            if (type == BP::PinType::Exec || pinType == BP::PinType::Exec)
            {
                if (type == pinType)
                {
                    return true;
                }
                continue;
            }
            if (pinType == BP::PinType::Wildcard || pinType == BP::PinType::WildcardArray)
            {
                const BP::PinType element = pinType == BP::PinType::Wildcard ? type : BP::ArrayElementPinType(type);
                if (std::find(action.WildTypes.begin(), action.WildTypes.end(), element) != action.WildTypes.end())
                {
                    return true;
                }
                continue;
            }
            const BP::PinType from = fromOutput ? type : pinType;
            const BP::PinType to = fromOutput ? pinType : type;
            if (from == to)
            {
                return true;
            }
            // 文字列への変換は何でもつながるので、文字列を受け取るためのノードだけに絞る
            if (to == BP::PinType::String && from != BP::PinType::String)
            {
                if (action.AcceptsAnyString)
                {
                    return true;
                }
                continue;
            }
            if (BP::CanConvert(from, to))
            {
                return true;
            }
        }
        return false;
    }

    void OpenPaletteAt(ImVec2 canvasPosition, uint32_t fromPin)
    {
        s.PalettePosition = canvasPosition;
        s.PaletteFromPin = fromPin;
        s.Search[0] = '\0';
        s.PaletteCursor = 0;
        s.OpenPalette = true;
    }

    void CreateFromAction(BP::Graph& graph, const PaletteAction& action)
    {
        if (action.Key == "Comment")
        {
            BP::Node& comment = BP::AddNode(s.Asset, graph, "Comment", s.PalettePosition.x, s.PalettePosition.y);
            (void)comment;
            MarkChanged();
            return;
        }
        AddNodeAt(graph, action.Key, s.PalettePosition, action.Name, action.ValueType, s.PaletteFromPin);
    }

    // カテゴリの並び（UE のアクションメニューに近い順）
    int CategoryRank(const std::string& category)
    {
        static const char* kOrder[] = {"Events", "Events|Custom", "Input", "Flow Control", "UNA Original", "Variables",
                                       "Functions", "Array", "Utilities", "Development", "Math", "Math|Comparison",
                                       "Math|Boolean", "Math|Vector", "Math|Integer", "Utilities|Conversion",
                                       "Utilities|String", "Transform", "Components"};
        for (size_t i = 0; i < std::size(kOrder); ++i)
        {
            if (category == kOrder[i])
            {
                return static_cast<int>(i);
            }
        }
        return 100;
    }

    // UE のアクションメニューと同じく、行の左に種類のアイコンを付ける
    // （イベント：赤い菱形、関数：青い f、純粋関数：緑、待ち：時計、変数：型の色）
    void ActionIcon(const PaletteAction& action, VectorIcons::Icon& icon, ImU32& color)
    {
        if (action.Key.rfind("Variable.", 0) == 0)
        {
            icon = VectorIcons::Icon::Variable;
            color = PinColor(action.ValueType);
            return;
        }
        const BP::NodeDefinition* definition = BP::FindDefinition(action.Key);
        const BP::NodeStyle style = definition ? definition->Style : BP::NodeStyle::Function;
        switch (style)
        {
            case BP::NodeStyle::Event:
                icon = VectorIcons::Icon::Event;
                color = IM_COL32(230, 90, 90, 255);
                return;
            case BP::NodeStyle::Latent:
                icon = VectorIcons::Icon::Clock;
                color = IM_COL32(150, 190, 245, 255);
                return;
            case BP::NodeStyle::PureFunction:
                icon = VectorIcons::Icon::Function;
                color = IM_COL32(120, 200, 110, 255);
                return;
            case BP::NodeStyle::FlowControl:
                icon = VectorIcons::Icon::Graph;
                color = IM_COL32(205, 205, 210, 255);
                return;
            case BP::NodeStyle::FunctionEntry:
            case BP::NodeStyle::FunctionResult:
                icon = VectorIcons::Icon::Graph;
                color = IM_COL32(190, 150, 235, 255);
                return;
            case BP::NodeStyle::VariableSet:
                icon = VectorIcons::Icon::Variable;
                color = IM_COL32(200, 200, 205, 255);
                return;
            case BP::NodeStyle::Original:
                icon = VectorIcons::Icon::Function;
                color = IM_COL32(60, 200, 190, 255);
                return;
            default:
                icon = VectorIcons::Icon::Function;
                color = IM_COL32(150, 190, 245, 255);
                return;
        }
    }

    bool ActionSelectable(const PaletteAction& action, bool selected)
    {
        VectorIcons::Icon icon = VectorIcons::Icon::Function;
        ImU32 color = 0;
        ActionIcon(action, icon, color);
        const std::string label = std::string(EditorMenus::IconSpace()) + action.Title;
        const bool pressed = ImGui::Selectable(label.c_str(), selected);
        const ImVec2 min = ImGui::GetItemRectMin();
        const float lineHeight = ImGui::GetTextLineHeight();
        const float size = lineHeight * 0.9f;
        VectorIcons::Draw(ImGui::GetWindowDrawList(), ImVec2(min.x + 1.0f, min.y + (lineHeight - size) * 0.5f), size, icon,
                          color);
        return pressed;
    }

    void DrawPalette(BP::Graph& graph)
    {
        BP::PinType fromType = BP::PinType::Wildcard;
        bool fromOutput = true;
        if (s.PaletteFromPin != 0)
        {
            const BP::Pin* pin = nullptr;
            if (graph.FindPinOwner(s.PaletteFromPin, &pin) && pin)
            {
                fromType = pin->Type;
                fromOutput = !pin->IsInput;
            }
            else
            {
                s.PaletteFromPin = 0;
            }
        }
        ImGui::TextDisabled(s.PaletteFromPin ? "%s ピンにつなげるアクション" : "このブループリントで使えるアクション",
                            BP::PinTypeDisplayName(fromType));
        if (s.PaletteFromPin)
        {
            ImGui::SameLine();
            ImGui::Checkbox("状況に合わせる", &s.PaletteContextSensitive);
            ImGui::SetItemTooltip("オフにすると、つながらないノードも表示します（UE の Context Sensitive）");
        }
        if (ImGui::IsWindowAppearing())
        {
            ImGui::SetKeyboardFocusHere();
        }
        ImGui::SetNextItemWidth(360.0f);
        if (ImGui::InputTextWithHint("##BlueprintActionSearch", "検索（例: branch, 移動, print, sin）", s.Search,
                                     sizeof(s.Search)))
        {
            s.PaletteCursor = 0;
        }
        const bool enter = ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter);
        if (ImGui::IsKeyPressed(ImGuiKey_DownArrow))
        {
            ++s.PaletteCursor;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_UpArrow))
        {
            s.PaletteCursor = (std::max)(0, s.PaletteCursor - 1);
        }

        // 絞り込み
        std::vector<const PaletteAction*> visible;
        const bool filterByPin = s.PaletteFromPin != 0 && s.PaletteContextSensitive;
        for (const auto& action : s.Actions)
        {
            if (filterByPin && !ActionMatchesPin(action, fromType, fromOutput))
            {
                continue;
            }
            visible.push_back(&action);
        }
        std::string query = ToLower(s.Search);
        ImGui::BeginChild("##BlueprintActionList", ImVec2(420.0f, 380.0f), ImGuiChildFlags_None);
        const PaletteAction* picked = nullptr;
        if (!query.empty())
        {
            // 単語ごとにすべて含むものを、見出しの先頭一致 → 見出しに含む → それ以外 の順に並べる
            std::vector<std::string> words;
            {
                std::string word;
                for (const char c : query + " ")
                {
                    if (c == ' ')
                    {
                        if (!word.empty())
                        {
                            words.push_back(word);
                        }
                        word.clear();
                    }
                    else
                    {
                        word += c;
                    }
                }
            }
            std::vector<std::pair<int, const PaletteAction*>> ranked;
            for (const PaletteAction* action : visible)
            {
                bool all = true;
                for (const auto& word : words)
                {
                    if (action->Search.find(word) == std::string::npos)
                    {
                        all = false;
                        break;
                    }
                }
                if (!all)
                {
                    continue;
                }
                const std::string title = ToLower(action->Title);
                int rank = 2;
                if (title.rfind(words.front(), 0) == 0)
                {
                    rank = 0;
                }
                else if (title.find(words.front()) != std::string::npos)
                {
                    rank = 1;
                }
                ranked.push_back({rank * 1000 + (std::min)(static_cast<int>(action->Title.size()), 999), action});
            }
            std::stable_sort(ranked.begin(), ranked.end(),
                             [](const auto& a, const auto& b) { return a.first < b.first; });
            s.PaletteCursor = std::clamp(s.PaletteCursor, 0, (std::max)(static_cast<int>(ranked.size()) - 1, 0));
            for (size_t i = 0; i < ranked.size() && i < 200; ++i)
            {
                const PaletteAction* action = ranked[i].second;
                ImGui::PushID(static_cast<int>(i));
                const bool current = static_cast<int>(i) == s.PaletteCursor;
                if (ActionSelectable(*action, current))
                {
                    picked = action;
                }
                if (current && (ImGui::IsKeyPressed(ImGuiKey_DownArrow) || ImGui::IsKeyPressed(ImGuiKey_UpArrow)))
                {
                    ImGui::SetScrollHereY();
                }
                if (!action->Tooltip.empty())
                {
                    ImGui::SetItemTooltip("%s", action->Tooltip.c_str());
                }
                ImGui::SameLine(300.0f);
                ImGui::TextDisabled("%s", action->Category.c_str());
                ImGui::PopID();
                if (current && enter)
                {
                    picked = action;
                }
            }
            if (ranked.empty())
            {
                ImGui::TextDisabled("見つかりません");
            }
        }
        else
        {
            // カテゴリの木（UE のアクションメニュー）
            std::vector<std::string> categories;
            for (const PaletteAction* action : visible)
            {
                if (std::find(categories.begin(), categories.end(), action->Category) == categories.end())
                {
                    categories.push_back(action->Category);
                }
            }
            std::stable_sort(categories.begin(), categories.end(), [](const std::string& a, const std::string& b) {
                const int ra = CategoryRank(a);
                const int rb = CategoryRank(b);
                return ra != rb ? ra < rb : a < b;
            });
            const bool openAll = filterByPin && visible.size() < 40;
            for (const auto& category : categories)
            {
                std::string label = category;
                std::replace(label.begin(), label.end(), '|', '/');
                if (category == "UNA Original")
                {
                    label += "  ★";
                }
                ImGui::SetNextItemOpen(openAll || category == "Flow Control" || category == "Events", ImGuiCond_Appearing);
                if (!ImGui::TreeNode(label.c_str()))
                {
                    continue;
                }
                for (const PaletteAction* action : visible)
                {
                    if (action->Category != category)
                    {
                        continue;
                    }
                    ImGui::PushID(action);
                    if (ActionSelectable(*action, false))
                    {
                        picked = action;
                    }
                    if (!action->Tooltip.empty())
                    {
                        ImGui::SetItemTooltip("%s", action->Tooltip.c_str());
                    }
                    ImGui::PopID();
                }
                ImGui::TreePop();
            }
        }
        ImGui::EndChild();
        if (picked)
        {
            CreateFromAction(graph, *picked);
            ImGui::CloseCurrentPopup();
        }
    }

    // ------------------------------------------------------------------ ピンの既定値の入力
    float InlineEditorWidth(const BP::Pin& pin)
    {
        switch (pin.Type)
        {
            case BP::PinType::Bool:
                return ImGui::GetFrameHeight();
            case BP::PinType::Int:
                return 48.0f;
            case BP::PinType::Float:
                return 56.0f;
            case BP::PinType::Float2:
                return 2 * 46.0f + 4.0f;
            case BP::PinType::Float3:
                return 3 * 46.0f + 8.0f;
            case BP::PinType::Float4:
                return 4 * 46.0f + 12.0f;
            case BP::PinType::String:
                return 96.0f;
            case BP::PinType::Entity:
                return pin.Name == "Target" ? ImGui::CalcTextSize("self").x : 96.0f;
            default:
                if (BP::IsComponentPinType(pin.Type) && pin.Name == "Target")
                {
                    return ImGui::CalcTextSize("self").x;
                }
                return 0.0f;
        }
    }

    std::vector<float> SplitFloats(const std::string& text, int count)
    {
        std::vector<float> values;
        size_t start = 0;
        while (start <= text.size() && static_cast<int>(values.size()) < count)
        {
            const size_t comma = text.find(',', start);
            values.push_back(static_cast<float>(std::atof(text.substr(start, comma - start).c_str())));
            if (comma == std::string::npos)
            {
                break;
            }
            start = comma + 1;
        }
        values.resize(static_cast<size_t>(count), 0.0f);
        return values;
    }

    std::string JoinFloats(const float* values, int count)
    {
        std::string text;
        for (int i = 0; i < count; ++i)
        {
            char buffer[32];
            snprintf(buffer, sizeof(buffer), "%g", values[i]);
            text += (i ? "," : "") + std::string(buffer);
        }
        return text;
    }

    // 値の編集欄。width はベクトルの 1 成分の幅など。戻り値：変更した
    bool ValueEditor(const char* id, BP::PinType type, std::string& value, float width, bool isTarget = false,
                     bool isColor = false)
    {
        bool changed = false;
        ImGui::PushID(id);
        switch (type)
        {
            case BP::PinType::Bool:
            {
                bool flag = value == "true" || value == "1";
                if (ImGui::Checkbox("##v", &flag))
                {
                    value = flag ? "true" : "false";
                    changed = true;
                }
                break;
            }
            case BP::PinType::Int:
            {
                int number = std::atoi(value.c_str());
                ImGui::SetNextItemWidth(width);
                if (ImGui::DragInt("##v", &number, 0.2f))
                {
                    value = std::to_string(number);
                    changed = true;
                }
                break;
            }
            case BP::PinType::Float:
            {
                float number = static_cast<float>(std::atof(value.c_str()));
                ImGui::SetNextItemWidth(width);
                if (ImGui::DragFloat("##v", &number, 0.01f, 0.0f, 0.0f, "%.3g"))
                {
                    value = JoinFloats(&number, 1);
                    changed = true;
                }
                break;
            }
            case BP::PinType::Float2:
            case BP::PinType::Float3:
            case BP::PinType::Float4:
            {
                const int dimension = Una::GetVectorDimension(BP::ToValueType(type));
                std::vector<float> values = SplitFloats(value, dimension);
                if (isColor && dimension >= 3)
                {
                    const bool edited = dimension == 3
                                            ? ImGui::ColorEdit3("##v", values.data(), ImGuiColorEditFlags_NoInputs)
                                            : ImGui::ColorEdit4("##v", values.data(), ImGuiColorEditFlags_NoInputs);
                    if (edited)
                    {
                        value = JoinFloats(values.data(), dimension);
                        changed = true;
                    }
                    break;
                }
                ImGui::PushItemWidth(width);
                for (int i = 0; i < dimension; ++i)
                {
                    if (i > 0)
                    {
                        ImGui::SameLine(0.0f, 4.0f);
                    }
                    ImGui::PushID(i);
                    if (ImGui::DragFloat("##c", &values[static_cast<size_t>(i)], 0.01f, 0.0f, 0.0f, "%.2f"))
                    {
                        value = JoinFloats(values.data(), dimension);
                        changed = true;
                    }
                    ImGui::PopID();
                }
                ImGui::PopItemWidth();
                break;
            }
            case BP::PinType::String:
            {
                char buffer[256];
                snprintf(buffer, sizeof(buffer), "%s", value.c_str());
                ImGui::SetNextItemWidth(width);
                if (ImGui::InputText("##v", buffer, sizeof(buffer)))
                {
                    value = buffer;
                    changed = true;
                }
                break;
            }
            case BP::PinType::Entity:
            {
                if (isTarget && value.empty())
                {
                    ImGui::TextDisabled("self");
                    break;
                }
                char buffer[128];
                snprintf(buffer, sizeof(buffer), "%s", value.c_str());
                ImGui::SetNextItemWidth(width);
                if (ImGui::InputTextWithHint("##v", "名前で検索", buffer, sizeof(buffer)))
                {
                    value = buffer;
                    changed = true;
                }
                ImGui::SetItemTooltip("エンティティの名前（World::FindEntity で探します）。空なら null");
                break;
            }
            default:
                if (BP::IsComponentPinType(type) && isTarget)
                {
                    ImGui::TextDisabled("self");
                }
                break;
        }
        ImGui::PopID();
        return changed;
    }

    // 配列変数の既定値。";" で区切った文字列を行ごとに編集する
    bool ArrayDefaultEditor(BP::PinType type, std::string& value)
    {
        const BP::PinType element = BP::ArrayElementPinType(type);
        std::vector<std::string> items;
        if (!value.empty())
        {
            const bool commas = element == BP::PinType::Bool || element == BP::PinType::Int || element == BP::PinType::Float;
            std::string item;
            for (const char c : value + ";")
            {
                if (c == ';' || (commas && c == ','))
                {
                    items.push_back(std::move(item));
                    item.clear();
                }
                else
                {
                    item.push_back(c);
                }
            }
        }
        bool changed = false;
        int remove = -1;
        const float buttonWidth = ImGui::GetFrameHeight();
        for (size_t i = 0; i < items.size(); ++i)
        {
            ImGui::PushID(static_cast<int>(i));
            ImGui::AlignTextToFramePadding();
            ImGui::TextDisabled("[%zu]", i);
            ImGui::SameLine(44.0f);
            const int components = (std::max)(1, Una::GetVectorDimension(BP::ToValueType(element)));
            const float available = ImGui::GetContentRegionAvail().x - buttonWidth - 8.0f;
            const float width = (available - static_cast<float>(components - 1) * 4.0f) / static_cast<float>(components);
            if (ValueEditor("item", element, items[i], (std::max)(width, 30.0f)))
            {
                std::erase(items[i], ';'); // 区切り文字は要素に入れられない
                changed = true;
            }
            ImGui::SameLine();
            if (ImGui::Button("×", {buttonWidth, 0.0f}))
            {
                remove = static_cast<int>(i);
            }
            ImGui::SetItemTooltip("この要素を取り除く");
            ImGui::PopID();
        }
        if (remove >= 0)
        {
            items.erase(items.begin() + remove);
            changed = true;
        }
        if (ImGui::Button("+ 要素を追加"))
        {
            items.push_back(items.empty() ? "0" : items.back());
            if (items.size() == 1 && (element == BP::PinType::String || element == BP::PinType::Entity))
            {
                items[0] = element == BP::PinType::String ? "Text" : "";
            }
            changed = true;
        }
        if (items.empty())
        {
            ImGui::SameLine();
            ImGui::TextDisabled("空の配列");
        }
        if (changed)
        {
            value.clear();
            for (size_t i = 0; i < items.size(); ++i)
            {
                value += (i ? ";" : "") + items[i];
            }
            if (items.size() == 1 && items[0].empty())
            {
                value = " "; // 空の要素1つと、空の配列を区別する
            }
        }
        return changed;
    }

    // キーをドラッグで動かし、ダブルクリックで追加、右クリックで削除する
    bool TimelineEditor(BP::Node& node)
    {
        auto keys = BP::TimelineKeys(node);
        bool changed = false;
        int mode = std::clamp(node.Count, 0, 2);
        if (ImGui::Combo("補間", &mode, "直線\0滑らか\0階段\0"))
        {
            node.Count = mode;
            changed = true;
        }
        const auto interpolation = static_cast<BP::TimelineInterpolation>(mode);

        float low = keys[0].Value, high = keys[0].Value;
        for (const auto& key : keys)
        {
            low = (std::min)(low, key.Value);
            high = (std::max)(high, key.Value);
        }
        // ドラッグ中に縮尺が変わると手元がずれるので、離すまで範囲を固定する
        static uint32_t dragNode = 0;
        static int dragKey = -1;
        static float viewLow = 0, viewHigh = 1, viewLength = 1;
        if (dragNode != node.Id || dragKey < 0)
        {
            const float margin = (std::max)((high - low) * 0.12f, 0.05f);
            viewLow = low - margin;
            viewHigh = high + margin;
            viewLength = (std::max)(keys.back().Time, 0.1f) * 1.05f;
        }

        const ImVec2 size((std::max)(ImGui::GetContentRegionAvail().x, 80.0f), 140.0f);
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        ImGui::InvisibleButton("##TimelineCurve", size, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
        const bool hovered = ImGui::IsItemHovered();
        ImDrawList* draw = ImGui::GetWindowDrawList();
        const auto toScreen = [&](float time, float value) {
            return ImVec2(origin.x + time / viewLength * size.x,
                          origin.y + size.y - (value - viewLow) / (viewHigh - viewLow) * size.y);
        };
        draw->AddRectFilled(origin, {origin.x + size.x, origin.y + size.y}, ImGui::GetColorU32(ImGuiCol_FrameBg), 4.0f);
        draw->PushClipRect(origin, {origin.x + size.x, origin.y + size.y}, true);
        const ImU32 grid = ImGui::GetColorU32(ImGuiCol_Border, 0.6f);
        for (int i = 1; i < 4; ++i)
        {
            const float y = origin.y + size.y * static_cast<float>(i) / 4.0f;
            const float x = origin.x + size.x * static_cast<float>(i) / 4.0f;
            draw->AddLine({origin.x, y}, {origin.x + size.x, y}, grid);
            draw->AddLine({x, origin.y}, {x, origin.y + size.y}, grid);
        }
        const ImU32 color = PinColor(BP::PinType::Float);
        ImVec2 previous = toScreen(0.0f, BP::EvaluateTimeline(keys, interpolation, 0.0f));
        constexpr int samples = 96;
        for (int i = 1; i <= samples; ++i)
        {
            const float time = viewLength * static_cast<float>(i) / samples;
            const ImVec2 point = toScreen(time, BP::EvaluateTimeline(keys, interpolation, time));
            draw->AddLine(previous, point, color, 2.0f);
            previous = point;
        }
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        int hot = -1;
        for (size_t i = 0; i < keys.size(); ++i)
        {
            const ImVec2 point = toScreen(keys[i].Time, keys[i].Value);
            const float dx = mouse.x - point.x, dy = mouse.y - point.y;
            if (hovered && dx * dx + dy * dy < 81.0f)
            {
                hot = static_cast<int>(i);
            }
            const bool active = dragNode == node.Id && dragKey == static_cast<int>(i);
            draw->AddCircleFilled(point, hot == static_cast<int>(i) || active ? 6.0f : 4.5f, color);
            draw->AddCircle(point, 6.5f, IM_COL32(0, 0, 0, 160));
        }
        draw->PopClipRect();

        const float mouseTime = std::clamp((mouse.x - origin.x) / size.x * viewLength, 0.0f, viewLength);
        const float mouseValue = viewLow + (origin.y + size.y - mouse.y) / size.y * (viewHigh - viewLow);
        if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && hot < 0)
        {
            keys.push_back({mouseTime, mouseValue});
            changed = true;
        }
        else if (hovered && hot >= 0 && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        {
            dragNode = node.Id;
            dragKey = hot;
        }
        else if (hovered && hot >= 0 && keys.size() > 1 && ImGui::IsMouseClicked(ImGuiMouseButton_Right))
        {
            keys.erase(keys.begin() + hot);
            changed = true;
        }
        if (dragNode == node.Id && dragKey >= 0)
        {
            if (!ImGui::IsMouseDown(ImGuiMouseButton_Left) || dragKey >= static_cast<int>(keys.size()))
            {
                dragKey = -1;
            }
            else if (ImGui::GetIO().MouseDelta.x != 0.0f || ImGui::GetIO().MouseDelta.y != 0.0f)
            {
                // 隣のキーを追い越さない
                const float before = dragKey > 0 ? keys[static_cast<size_t>(dragKey) - 1].Time : 0.0f;
                const float after = dragKey + 1 < static_cast<int>(keys.size()) ? keys[static_cast<size_t>(dragKey) + 1].Time
                                                                               : mouseTime;
                keys[static_cast<size_t>(dragKey)] = {std::clamp(mouseTime, before, (std::max)(before, after)), mouseValue};
                changed = true;
            }
        }
        if (hovered)
        {
            ImGui::SetTooltip("%.3g 秒 : %.3g\nダブルクリックでキーを追加、ドラッグで移動、右クリックで削除", mouseTime,
                              BP::EvaluateTimeline(keys, interpolation, mouseTime));
        }

        for (size_t i = 0; i < keys.size(); ++i)
        {
            ImGui::PushID(static_cast<int>(i));
            float pair[2] = {keys[i].Time, keys[i].Value};
            ImGui::SetNextItemWidth(-ImGui::GetFrameHeight() - 6.0f);
            ImGui::DragFloat2("##key", pair, 0.01f, 0.0f, 0.0f, "%.3g");
            if (ImGui::IsItemEdited())
            {
                keys[i] = {(std::max)(pair[0], 0.0f), pair[1]};
                changed = true;
            }
            ImGui::SetItemTooltip("時刻（秒）と値");
            ImGui::SameLine();
            ImGui::BeginDisabled(keys.size() < 2);
            if (ImGui::Button("×"))
            {
                keys.erase(keys.begin() + static_cast<std::ptrdiff_t>(i));
                changed = true;
            }
            ImGui::EndDisabled();
            ImGui::PopID();
        }
        if (ImGui::Button("+ キーを追加"))
        {
            keys.push_back({keys.back().Time + 1.0f, keys.back().Value});
            changed = true;
        }
        if (changed)
        {
            BP::SetTimelineKeys(node, keys);
        }
        return changed;
    }

    // ------------------------------------------------------------------ デバッグ（再生中）
    Una::ScriptRuntimeInstance* DebugRuntime()
    {
        if (!ProjectManager::IsPlaying())
        {
            return nullptr;
        }
        if (s.DebugEntity == g_kINVALID_ENTITY || !Registry::IsAlive(s.DebugEntity) ||
            !ComponentManager::HasComponent<ScriptComponent>(s.DebugEntity) ||
            !SamePath(ComponentManager::GetComponentUnchecked<ScriptComponent>(s.DebugEntity).AssetPath))
        {
            const auto entities = EntitiesUsingBlueprint();
            s.DebugEntity = entities.empty() ? g_kINVALID_ENTITY : entities.front();
        }
        if (s.DebugEntity == g_kINVALID_ENTITY)
        {
            return nullptr;
        }
        auto& script = ComponentManager::GetComponentUnchecked<ScriptComponent>(s.DebugEntity);
        if (!script.Runtime || !script.Runtime->Program || !script.Runtime->GlobalsInitialized)
        {
            return nullptr;
        }
        if (s.CachedProgram != script.Runtime->Program.get())
        {
            s.CachedProgram = script.Runtime->Program.get();
            s.GlobalSlots.clear();
            for (const auto& global : s.CachedProgram->Globals)
            {
                s.GlobalSlots[global.Name] = global.Slot;
            }
            s.LastCounts.clear();
        }
        return script.Runtime.get();
    }

    const Una::Value* DebugValue(Una::ScriptRuntimeInstance* runtime, const std::string& name)
    {
        if (!runtime)
        {
            return nullptr;
        }
        const auto found = s.GlobalSlots.find(name);
        if (found == s.GlobalSlots.end() || found->second >= runtime->Globals.size())
        {
            return nullptr;
        }
        return &runtime->Globals[found->second];
    }

    void UpdateExecutionFlash(Una::ScriptRuntimeInstance* runtime, const BP::Graph& graph)
    {
        s.ExecutedThisFrame.clear();
        if (!runtime)
        {
            return;
        }
        for (const auto& node : graph.Nodes)
        {
            const Una::Value* value = DebugValue(runtime, BP::ExecCounterName(node.Id));
            if (!value)
            {
                continue;
            }
            auto [entry, inserted] = s.LastCounts.try_emplace(node.Id, value->IntValue);
            if (!inserted && entry->second != value->IntValue)
            {
                entry->second = value->IntValue;
                s.FlashTimes[node.Id] = Now();
                s.ExecutedThisFrame.insert(node.Id);
            }
        }
    }

    // 再生中にピンへカーソルを乗せたときの値（実行ノードの出力と変数だけ読める）
    std::string DebugPinValue(Una::ScriptRuntimeInstance* runtime, const BP::Node& node, const BP::Pin& pin)
    {
        if (!runtime || pin.Type == BP::PinType::Exec)
        {
            return {};
        }
        std::string name;
        if (node.Key == "Variable.Get" || node.Key == "Variable.Set")
        {
            name = node.Name;
        }
        else if (node.Key == "Event.Tick")
        {
            name = "__bp_dt";
        }
        else if (!pin.IsInput && !BP::IsPureNode(node))
        {
            name = BP::OutputVariableName(node.Id, pin.Name);
        }
        const Una::Value* value = DebugValue(runtime, name);
        if (!value)
        {
            return {};
        }
        return Una::VirtualMachine::FormatValueToString(*runtime, *value);
    }

    // ------------------------------------------------------------------ ノードの描画
    struct FrameContext
    {
        struct Endpoint
        {
            uint32_t Owner = 0;
            BP::PinType Type{};
            bool Found = false;
        };
        std::unordered_map<uint32_t, Endpoint> Connected;

        // Both the pin widgets and the wires use this frame's pre-edit graph. Keep
        // dangling IDs in the set (linked widget), but omit their unresolved wires.
        explicit FrameContext(const BP::Graph& graph)
        {
            for (const auto& link : graph.Links)
            {
                Connected.try_emplace(link.From);
                Connected.try_emplace(link.To);
            }
            // Single wires in a large mostly unconnected graph need no index walk.
            if (Connected.size() <= 4)
            {
                for (auto& [id, endpoint] : Connected)
                {
                    const BP::Pin* pin = nullptr;
                    if (const auto* owner = graph.FindPinOwner(id, &pin))
                    {
                        endpoint = {owner->Id, pin->Type, true};
                    }
                }
                return;
            }
            size_t remaining = Connected.size();
            for (const auto& node : graph.Nodes)
            {
                // Match FindPinOwner's first match even for duplicate serialized IDs.
                for (const auto* pins : {&node.Inputs, &node.Outputs})
                {
                    for (const auto& pin : *pins)
                    {
                        const auto it = Connected.find(pin.Id);
                        if (it != Connected.end() && !it->second.Found)
                        {
                            it->second = {node.Id, pin.Type, true};
                            if (--remaining == 0)
                            {
                                return;
                            }
                        }
                    }
                }
            }
        }

        Una::ScriptRuntimeInstance* Runtime = nullptr;
        ImVec2 VisibleMin{};
        ImVec2 VisibleMax{};
    };

    const char* PinLabel(const BP::Pin& pin)
    {
        return pin.Label.empty() ? pin.Name.c_str() : pin.Label.c_str();
    }

    bool HidePinLabel(const BP::Node& node, const BP::Pin& pin)
    {
        if (pin.Type == BP::PinType::Exec)
        {
            return pin.Name == "exec" || pin.Name == "then";
        }
        const BP::NodeStyle style = BP::GetNodeStyle(node);
        return style == BP::NodeStyle::Operator || pin.Name == "ReturnValue" && node.Outputs.size() <= 2 ||
               (node.Key == "Variable.Set" && pin.Name == "Output");
    }

    std::string NodeSubtitle(const BP::Node& node, const BP::NodeDefinition* def)
    {
        if (!def)
        {
            return {};
        }
        switch (def->Op)
        {
            case BP::NodeOp::CallMethod:
            case BP::NodeOp::GetField:
            case BP::NodeOp::SetField:
                return std::string("Target is ") + Una::GetValueTypeName(def->OwnerType);
            case BP::NodeOp::CustomEvent:
                return "Custom Event";
            case BP::NodeOp::CallCustomEvent:
                return "カスタムイベントを呼ぶ";
            case BP::NodeOp::CallFunction:
                return "Target is self";
            case BP::NodeOp::FormatText:
                return node.Name.size() <= 48 ? node.Name : node.Name.substr(0, 45) + "...";
            case BP::NodeOp::Timeline:
            {
                char text[48];
                snprintf(text, sizeof(text), "%.3g 秒 / キー %zu 個", BP::TimelineKeys(node).back().Time, BP::TimelineKeys(node).size());
                return text;
            }
            case BP::NodeOp::CallStatic:
                return def->Static ? def->Static->NamespaceName + "::" + def->Static->FunctionName : std::string();
            default:
                break;
        }
        return {};
    }

    void DrawInputPin(BP::Node& node, BP::Pin& pin, const FrameContext& frame)
    {
        const bool connected = frame.Connected.count(pin.Id) > 0;
        Nodes::BeginPin(Nodes::PinId(pin.Id), Nodes::PinKind::Input);
        Nodes::PinPivotAlignment(ImVec2(0.0f, 0.5f));
        Nodes::PinPivotSize(ImVec2(0.0f, 0.0f));
        PinIcon(pin, connected);
        if (!HidePinLabel(node, pin))
        {
            ImGui::SameLine(0.0f, 4.0f);
            ImGui::TextUnformatted(PinLabel(pin));
        }
        Nodes::EndPin();
        if (!connected && pin.Type != BP::PinType::Exec && InlineEditorWidth(pin) > 0.0f &&
            BP::GetNodeStyle(node) != BP::NodeStyle::Operator)
        {
            ImGui::SameLine(0.0f, 4.0f);
            const bool isTarget = pin.Name == "Target";
            const float componentWidth = pin.Type == BP::PinType::Float2 || pin.Type == BP::PinType::Float3 ||
                                                 pin.Type == BP::PinType::Float4
                                             ? 46.0f
                                             : InlineEditorWidth(pin);
            if (ValueEditor(pin.Name.c_str(), pin.Type, pin.Default, componentWidth, isTarget))
            {
                MarkChanged();
            }
        }
        else if (!connected && pin.Type != BP::PinType::Exec && BP::GetNodeStyle(node) == BP::NodeStyle::Operator)
        {
            // 演算子ノードは幅が狭いので、値は小さく表示だけ（詳細パネルで編集）
            ImGui::SameLine(0.0f, 2.0f);
            const std::string preview = pin.Default.size() > 6 ? pin.Default.substr(0, 6) + "…" : pin.Default;
            ImGui::TextDisabled("%s", preview.c_str());
        }
    }

    void DrawOutputPin(BP::Node& node, BP::Pin& pin, const FrameContext& frame)
    {
        const bool connected = frame.Connected.count(pin.Id) > 0;
        Nodes::BeginPin(Nodes::PinId(pin.Id), Nodes::PinKind::Output);
        Nodes::PinPivotAlignment(ImVec2(1.0f, 0.5f));
        Nodes::PinPivotSize(ImVec2(0.0f, 0.0f));
        if (!HidePinLabel(node, pin))
        {
            ImGui::TextUnformatted(PinLabel(pin));
            ImGui::SameLine(0.0f, 4.0f);
        }
        PinIcon(pin, connected);
        Nodes::EndPin();
    }

    float InputRowWidth(const BP::Node& node, const BP::Pin& pin, const FrameContext& frame)
    {
        float width = PinIconWidth();
        if (!HidePinLabel(node, pin))
        {
            width += 4.0f + ImGui::CalcTextSize(PinLabel(pin)).x;
        }
        if (pin.Type != BP::PinType::Exec && !frame.Connected.count(pin.Id))
        {
            const float editor = BP::GetNodeStyle(node) == BP::NodeStyle::Operator
                                     ? ImGui::CalcTextSize("000000").x
                                     : InlineEditorWidth(pin);
            if (editor > 0.0f)
            {
                width += 4.0f + editor;
            }
        }
        return width;
    }

    float OutputRowWidth(const BP::Node& node, const BP::Pin& pin)
    {
        float width = PinIconWidth();
        if (!HidePinLabel(node, pin))
        {
            width += 4.0f + ImGui::CalcTextSize(PinLabel(pin)).x;
        }
        return width;
    }


    // ノードの外側に出す飾り（エラー表示・コメント吹き出し・実行中の光）
    void DrawNodeDecorations(const BP::Node& node, BP::NodeStyle style)
    {
        const Nodes::NodeId id(node.Id);
        const ImVec2 position = Nodes::GetNodePosition(id);
        const ImVec2 size = Nodes::GetNodeSize(id);
        if (size.x <= 0.0f)
        {
            return;
        }
        ImDrawList* draw = Nodes::GetNodeBackgroundDrawList(id);
        if (!draw)
        {
            return;
        }
        const ImVec2 max(position.x + size.x, position.y + size.y);
        // 実行された直後は光らせる（UE のデバッグ表示）
        const auto flash = s.FlashTimes.find(node.Id);
        if (flash != s.FlashTimes.end())
        {
            const float age = static_cast<float>(Now() - flash->second);
            if (age < 0.6f)
            {
                const int alpha = static_cast<int>(220.0f * (1.0f - age / 0.6f));
                draw->AddRect(ImVec2(position.x - 4.0f, position.y - 4.0f), ImVec2(max.x + 4.0f, max.y + 4.0f),
                              IM_COL32(255, 196, 64, alpha), 8.0f, 0, 3.0f);
            }
        }
        // エラー / 警告（UE と同じくノードの下に帯を出す）
        const auto problem = s.NodeProblems.find(node.Id);
        if (problem != s.NodeProblems.end())
        {
            const bool warning = problem->second.first;
            const char* label = warning ? "警告" : "エラー!";
            const ImVec2 textSize = ImGui::CalcTextSize(label);
            const ImVec2 bandMin(position.x, max.y + 2.0f);
            const ImVec2 bandMax(position.x + (std::max)(textSize.x + 16.0f, 60.0f), max.y + textSize.y + 6.0f);
            draw->AddRectFilled(bandMin, bandMax, warning ? IM_COL32(190, 140, 20, 235) : IM_COL32(190, 30, 30, 235), 3.0f);
            draw->AddText(ImVec2(bandMin.x + 8.0f, bandMin.y + 2.0f), IM_COL32(255, 255, 255, 255), label);
        }
        // ノードのコメント（吹き出し）
        if (!node.Comment.empty() && style != BP::NodeStyle::Comment)
        {
            const float wrap = (std::max)(size.x, 160.0f);
            const ImVec2 textSize = ImGui::CalcTextSize(node.Comment.c_str(), nullptr, false, wrap - 12.0f);
            const ImVec2 min(position.x, position.y - textSize.y - 14.0f);
            const ImVec2 bubbleMax(position.x + textSize.x + 12.0f, position.y - 6.0f);
            draw->AddRectFilled(min, bubbleMax, IM_COL32(240, 240, 220, 235), 4.0f);
            draw->AddTriangleFilled(ImVec2(min.x + 10.0f, bubbleMax.y), ImVec2(min.x + 20.0f, bubbleMax.y),
                                    ImVec2(min.x + 12.0f, bubbleMax.y + 5.0f), IM_COL32(240, 240, 220, 235));
            draw->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(min.x + 6.0f, min.y + 4.0f), IM_COL32(30, 30, 30, 255),
                          node.Comment.c_str(), nullptr, wrap - 12.0f);
        }
    }

    void DrawCommentNode(BP::Node& node)
    {
        const ImVec4 color = ImGui::ColorConvertU32ToFloat4(node.Color);
        Nodes::PushStyleColor(Nodes::StyleColor_NodeBg, ImVec4(color.x, color.y, color.z, 0.18f));
        Nodes::PushStyleColor(Nodes::StyleColor_NodeBorder, ImVec4(color.x, color.y, color.z, 0.7f));
        Nodes::PushStyleColor(Nodes::StyleColor_GroupBg, ImVec4(color.x, color.y, color.z, 0.18f));
        Nodes::PushStyleColor(Nodes::StyleColor_GroupBorder, ImVec4(color.x, color.y, color.z, 0.7f));
        Nodes::BeginNode(Nodes::NodeId(node.Id));
        ImGui::PushID(static_cast<int>(node.Id));
        if (s.EditingComment == node.Id)
        {
            ImGui::SetNextItemWidth((std::max)(node.Width - 16.0f, 120.0f));
            if (!ImGui::IsAnyItemActive())
            {
                ImGui::SetKeyboardFocusHere();
            }
            if (ImGui::InputText("##CommentTitle", s.CommentBuffer, sizeof(s.CommentBuffer),
                                 ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll))
            {
                node.Comment = s.CommentBuffer;
                s.EditingComment = 0;
                MarkChanged();
            }
            if (ImGui::IsItemDeactivated() && !ImGui::IsItemDeactivatedAfterEdit())
            {
                s.EditingComment = 0;
            }
        }
        else
        {
            ImGui::PushFont(nullptr, ImGui::GetFontSize() * 1.25f);
            ImGui::TextUnformatted(node.Comment.c_str());
            ImGui::PopFont();
        }
        Nodes::Group(ImVec2(node.Width, node.Height));
        // 端をドラッグして変えた大きさを保存する（配置前の最初のフレームは node の値のまま）
        const ImVec2 groupSize = ImGui::GetItemRectSize();
        if (std::fabs(groupSize.x - node.Width) > 1.0f || std::fabs(groupSize.y - node.Height) > 1.0f)
        {
            node.Width = groupSize.x;
            node.Height = groupSize.y;
            MarkChanged();
        }
        ImGui::PopID();
        Nodes::EndNode();
        Nodes::PopStyleColor(4);
        // ズームアウトしても読めるように、見出しを大きく出す
        if (Nodes::BeginGroupHint(Nodes::NodeId(node.Id)))
        {
            const float alpha = std::clamp((Nodes::GetCurrentZoom() - 1.2f) * 2.0f, 0.0f, 1.0f);
            if (alpha > 0.01f)
            {
                const ImVec2 min = Nodes::GetGroupMin();
                const float fontSize = ImGui::GetFontSize() * 1.6f;
                Nodes::GetHintForegroundDrawList()->AddText(ImGui::GetFont(), fontSize,
                                                            ImVec2(min.x + 8.0f, min.y - fontSize - 6.0f),
                                                            ImGui::GetColorU32(ImVec4(1, 1, 1, alpha)), node.Comment.c_str());
            }
        }
        Nodes::EndGroupHint();
    }

    void DrawRerouteNode(BP::Node& node, const FrameContext& frame)
    {
        Nodes::PushStyleVar(Nodes::StyleVar_NodePadding, ImVec4(2, 2, 2, 2));
        Nodes::PushStyleVar(Nodes::StyleVar_NodeRounding, 8.0f);
        Nodes::PushStyleColor(Nodes::StyleColor_NodeBg, ImVec4(0.1f, 0.1f, 0.1f, 0.6f));
        Nodes::BeginNode(Nodes::NodeId(node.Id));
        ImGui::PushID(static_cast<int>(node.Id));
        if (node.Inputs.size() == 1 && node.Outputs.size() == 1)
        {
            BP::Pin& in = node.Inputs[0];
            BP::Pin& out = node.Outputs[0];
            Nodes::BeginPin(Nodes::PinId(in.Id), Nodes::PinKind::Input);
            Nodes::PinPivotAlignment(ImVec2(0.5f, 0.5f));
            Nodes::PinPivotSize(ImVec2(0, 0));
            ImGui::Dummy(ImVec2(6.0f, ImGui::GetTextLineHeight()));
            Nodes::EndPin();
            ImGui::SameLine(0.0f, 0.0f);
            Nodes::BeginPin(Nodes::PinId(out.Id), Nodes::PinKind::Output);
            Nodes::PinPivotAlignment(ImVec2(0.5f, 0.5f));
            Nodes::PinPivotSize(ImVec2(0, 0));
            PinIcon(out, frame.Connected.count(out.Id) || frame.Connected.count(in.Id));
            Nodes::EndPin();
        }
        ImGui::PopID();
        Nodes::EndNode();
        Nodes::PopStyleColor();
        Nodes::PopStyleVar(2);
    }

    void DrawNode(BP::Graph& graph, BP::Node& node, const FrameContext& frame)
    {
        const BP::NodeDefinition* def = BP::FindDefinition(node.Key);
        const BP::NodeStyle style = BP::GetNodeStyle(node);
        if (style == BP::NodeStyle::Comment)
        {
            DrawCommentNode(node);
            return;
        }
        if (style == BP::NodeStyle::Reroute)
        {
            DrawRerouteNode(node, frame);
            return;
        }
        (void)graph;
        const std::string title = BP::NodeTitle(s.Asset, node);
        const std::string subtitle = NodeSubtitle(node, def);
        const bool compact = style == BP::NodeStyle::Operator || style == BP::NodeStyle::VariableGet;

        // 幅を決める（入力列 + 出力列、見出し）
        float inputWidth = 0.0f;
        float outputWidth = 0.0f;
        for (const auto& pin : node.Inputs)
        {
            inputWidth = (std::max)(inputWidth, InputRowWidth(node, pin, frame));
        }
        for (const auto& pin : node.Outputs)
        {
            outputWidth = (std::max)(outputWidth, OutputRowWidth(node, pin));
        }
        float titleWidth = ImGui::CalcTextSize(title.c_str()).x + ImGui::GetTextLineHeight() + 28.0f;
        if (!subtitle.empty())
        {
            titleWidth = (std::max)(titleWidth, ImGui::CalcTextSize(subtitle.c_str()).x * 0.85f + 20.0f);
        }
        if (style == BP::NodeStyle::Latent)
        {
            titleWidth += 20.0f;
        }
        float operatorWidth = 0.0f;
        if (style == BP::NodeStyle::Operator)
        {
            ImGui::PushFont(nullptr, ImGui::GetFontSize() * 1.6f);
            operatorWidth = ImGui::CalcTextSize(title.c_str()).x + 16.0f;
            ImGui::PopFont();
        }
        const float gap = 18.0f;
        float width = compact ? inputWidth + operatorWidth + outputWidth + (inputWidth > 0 && outputWidth > 0 ? gap : 0.0f)
                              : (std::max)(titleWidth, inputWidth + gap + outputWidth);
        if (style == BP::NodeStyle::VariableGet)
        {
            width = (std::max)(width, 60.0f);
        }

        ImU32 bodyTint = 0;
        if (style == BP::NodeStyle::VariableGet && !node.Outputs.empty())
        {
            bodyTint = PinColor(node.Outputs[0].Type, 0.22f);
        }
        if (bodyTint)
        {
            const ImVec4 tint = ImGui::ColorConvertU32ToFloat4(bodyTint);
            Nodes::PushStyleColor(Nodes::StyleColor_NodeBg, ImVec4(0.07f + tint.x * 0.18f, 0.07f + tint.y * 0.18f,
                                                                   0.07f + tint.z * 0.18f, 0.94f));
        }
        Nodes::PushStyleVar(Nodes::StyleVar_NodeRounding, compact ? 10.0f : 6.0f);
        Nodes::BeginNode(Nodes::NodeId(node.Id));
        ImGui::PushID(static_cast<int>(node.Id));
        const ImVec2 start = ImGui::GetCursorScreenPos();
        float headerBottom = start.y;
        if (!compact)
        {
            // 見出し
            ImGui::SetCursorScreenPos(ImVec2(start.x + 2.0f, start.y));
            // UE と同じく見出しの左に種類のアイコン（イベント：菱形、関数：f、フロー制御：分岐）
            if (style == BP::NodeStyle::Event)
            {
                VectorIcons::Inline(VectorIcons::Icon::Event, IM_COL32(255, 214, 214, 255));
                ImGui::SameLine(0.0f, 5.0f);
            }
            else if (style == BP::NodeStyle::Function || style == BP::NodeStyle::PureFunction ||
                     style == BP::NodeStyle::Original || style == BP::NodeStyle::Latent)
            {
                VectorIcons::Inline(VectorIcons::Icon::Function, IM_COL32(214, 232, 255, 235));
                ImGui::SameLine(0.0f, 5.0f);
            }
            else if (style == BP::NodeStyle::FunctionEntry || style == BP::NodeStyle::FunctionResult)
            {
                VectorIcons::Inline(VectorIcons::Icon::Graph, IM_COL32(232, 214, 255, 235));
                ImGui::SameLine(0.0f, 5.0f);
            }
            GraphVisuals::HeaderText(title.c_str(), IM_COL32(255, 255, 255, 255));
            if (!subtitle.empty())
            {
                ImGui::PushFont(nullptr, ImGui::GetFontSize() * 0.85f);
                ImGui::TextColored(ImVec4(0.85f, 0.85f, 0.85f, 0.75f), "%s", subtitle.c_str());
                ImGui::PopFont();
            }
            headerBottom = ImGui::GetItemRectMax().y + 2.0f;
            if (style == BP::NodeStyle::Latent)
            {
                // 遅延ノード（UE の時計マーク）
                const float iconSize = ImGui::GetTextLineHeight() * 0.85f;
                VectorIcons::Draw(ImGui::GetWindowDrawList(), ImVec2(start.x + width - iconSize - 2.0f, start.y + 1.0f),
                                  iconSize, VectorIcons::Icon::Clock, IM_COL32(255, 255, 255, 220));
            }
            if (IsOriginal(node))
            {
                // このエンジン独自のノードの目印
                const char* badge = "UNA";
                const ImVec2 badgeSize = ImGui::CalcTextSize(badge);
                const float right = start.x + width - (style == BP::NodeStyle::Latent ? 22.0f : 0.0f);
                const ImVec2 badgeMin(right - badgeSize.x * 0.8f - 6.0f, start.y + 1.0f);
                ImDrawList* draw = ImGui::GetWindowDrawList();
                draw->AddRectFilled(badgeMin, ImVec2(right, start.y + badgeSize.y * 0.8f + 3.0f), IM_COL32(0, 0, 0, 90), 3.0f);
                draw->AddText(ImGui::GetFont(), ImGui::GetFontSize() * 0.8f, ImVec2(badgeMin.x + 3.0f, badgeMin.y + 1.0f),
                              IM_COL32(170, 255, 240, 255), badge);
            }
            ImGui::SetCursorScreenPos(ImVec2(start.x, headerBottom + 4.0f));
        }

        const float rowStartX = start.x;
        const size_t rows = (std::max)(node.Inputs.size(), node.Outputs.size());
        const float rowHeight = (std::max)(ImGui::GetFrameHeight(), ImGui::GetTextLineHeight()) + 2.0f;
        const float firstRowY = ImGui::GetCursorScreenPos().y;
        if (style == BP::NodeStyle::Operator)
        {
            // 記号を中央に大きく
            const float centerY = firstRowY + rowHeight * static_cast<float>((std::max)(rows, size_t{1})) * 0.5f;
            ImGui::PushFont(nullptr, ImGui::GetFontSize() * 1.6f);
            const ImVec2 textSize = ImGui::CalcTextSize(title.c_str());
            ImGui::GetWindowDrawList()->AddText(ImVec2(rowStartX + inputWidth + (operatorWidth - textSize.x) * 0.5f +
                                                           (inputWidth > 0 ? gap * 0.5f : 0.0f),
                                                       centerY - textSize.y * 0.5f),
                                                IM_COL32(255, 255, 255, 150), title.c_str());
            ImGui::PopFont();
        }
        else if (style == BP::NodeStyle::VariableGet && node.Inputs.empty() && !node.Outputs.empty() &&
                 HidePinLabel(node, node.Outputs[0]))
        {
            ImGui::TextUnformatted(title.c_str());
            ImGui::SameLine();
        }
        for (size_t row = 0; row < rows; ++row)
        {
            const float y = firstRowY + rowHeight * static_cast<float>(row);
            if (row < node.Inputs.size())
            {
                ImGui::SetCursorScreenPos(ImVec2(rowStartX, y + (rowHeight - ImGui::GetFrameHeight()) * 0.5f));
                ImGui::AlignTextToFramePadding();
                DrawInputPin(node, node.Inputs[row], frame);
            }
            if (row < node.Outputs.size())
            {
                const float pinWidth = OutputRowWidth(node, node.Outputs[row]);
                ImGui::SetCursorScreenPos(ImVec2(rowStartX + width - pinWidth, y + (rowHeight - ImGui::GetFrameHeight()) * 0.5f));
                ImGui::AlignTextToFramePadding();
                DrawOutputPin(node, node.Outputs[row], frame);
            }
        }
        ImGui::SetCursorScreenPos(ImVec2(rowStartX, firstRowY + rowHeight * static_cast<float>(rows)));
        ImGui::Dummy(ImVec2(width, compact ? 0.0f : 2.0f));
        ImGui::PopID();
        Nodes::EndNode();
        Nodes::PopStyleVar();
        if (bodyTint)
        {
            Nodes::PopStyleColor();
        }

        const Nodes::NodeId nodeId(node.Id);
        const ImVec2 position = Nodes::GetNodePosition(nodeId);
        const ImVec2 size = Nodes::GetNodeSize(nodeId);
        const bool visible = position.x + size.x + 40.0f >= frame.VisibleMin.x && position.x - 40.0f <= frame.VisibleMax.x &&
                             position.y + size.y + 60.0f >= frame.VisibleMin.y && position.y - 60.0f <= frame.VisibleMax.y;
        if (visible)
        {
            if (!compact)
            {
                GraphVisuals::DrawHeader(nodeId, headerBottom, HeaderColor(node, style));
            }
            DrawNodeDecorations(node, style);
        }
    }

    // ------------------------------------------------------------------ 選択ノードの操作
    std::vector<uint32_t> SelectedNodes()
    {
        const int count = Nodes::GetSelectedObjectCount();
        std::vector<Nodes::NodeId> ids(static_cast<size_t>((std::max)(count, 1)));
        const int nodes = count > 0 ? Nodes::GetSelectedNodes(ids.data(), count) : 0;
        std::vector<uint32_t> result;
        for (int i = 0; i < nodes; ++i)
        {
            result.push_back(static_cast<uint32_t>(ids[static_cast<size_t>(i)].Get()));
        }
        return result;
    }

    void DeleteNodes(BP::Graph& graph, const std::vector<uint32_t>& ids)
    {
        for (const uint32_t id : ids)
        {
            const BP::Node* node = graph.FindNode(id);
            if (node && node->Key != "Function.Entry")
            {
                graph.RemoveNode(id);
                Nodes::DeleteNode(Nodes::NodeId(id));
            }
        }
        MarkChanged();
    }

    void CopySelection(BP::Graph& graph, const std::vector<uint32_t>& ids)
    {
        if (ids.empty())
        {
            return;
        }
        ImGui::SetClipboardText(BP::SerializeNodes(graph, ids).c_str());
        s.Message = std::to_string(ids.size()) + " 個のノードをコピーしました";
    }

    void PasteAt(BP::Graph& graph, ImVec2 canvasPosition)
    {
        const char* clipboard = ImGui::GetClipboardText();
        if (!clipboard || !BP::IsClipboardText(clipboard))
        {
            return;
        }
        std::vector<uint32_t> added = BP::PasteNodes(s.Asset, graph, clipboard, 0.0f, 0.0f);
        if (added.empty())
        {
            return;
        }
        // 貼り付けたノードの左上をマウスの位置へ
        float minX = 1e9f;
        float minY = 1e9f;
        for (const uint32_t id : added)
        {
            const BP::Node* node = graph.FindNode(id);
            minX = (std::min)(minX, node->X);
            minY = (std::min)(minY, node->Y);
        }
        for (const uint32_t id : added)
        {
            BP::Node* node = graph.FindNode(id);
            node->X += canvasPosition.x - minX;
            node->Y += canvasPosition.y - minY;
        }
        MarkChanged();
        SelectLater(added);
        s.Message = std::to_string(added.size()) + " 個のノードを貼り付けました";
    }

    void WrapInComment(BP::Graph& graph, const std::vector<uint32_t>& ids)
    {
        ImVec2 min(1e9f, 1e9f);
        ImVec2 max(-1e9f, -1e9f);
        int count = 0;
        for (const uint32_t id : ids)
        {
            const BP::Node* node = graph.FindNode(id);
            if (!node || node->Key == "Comment")
            {
                continue;
            }
            const ImVec2 position = Nodes::GetNodePosition(Nodes::NodeId(id));
            const ImVec2 size = Nodes::GetNodeSize(Nodes::NodeId(id));
            min = ImVec2((std::min)(min.x, position.x), (std::min)(min.y, position.y));
            max = ImVec2((std::max)(max.x, position.x + size.x), (std::max)(max.y, position.y + size.y));
            ++count;
        }
        const float pad = 24.0f;
        const ImVec2 position = count ? ImVec2(min.x - pad, min.y - pad - 30.0f) : Nodes::ScreenToCanvas(ImGui::GetMousePos());
        BP::Node& comment = BP::AddNode(s.Asset, graph, "Comment", position.x, position.y);
        if (count)
        {
            comment.Width = max.x - min.x + pad * 2.0f;
            comment.Height = max.y - min.y + pad * 2.0f;
        }
        s.EditingComment = comment.Id;
        snprintf(s.CommentBuffer, sizeof(s.CommentBuffer), "%s", comment.Comment.c_str());
        MarkChanged();
    }

    // Q：選んだノードの上端を最初のノードにそろえる（UE の Straighten / Align Top）
    void AlignNodes(BP::Graph& graph, const std::vector<uint32_t>& ids, int mode)
    {
        if (ids.size() < 2)
        {
            return;
        }
        const ImVec2 anchor = Nodes::GetNodePosition(Nodes::NodeId(ids[0]));
        float left = anchor.x;
        float centerY = anchor.y + Nodes::GetNodeSize(Nodes::NodeId(ids[0])).y * 0.5f;
        for (const uint32_t id : ids)
        {
            BP::Node* node = graph.FindNode(id);
            if (!node)
            {
                continue;
            }
            const ImVec2 position = Nodes::GetNodePosition(Nodes::NodeId(id));
            const ImVec2 size = Nodes::GetNodeSize(Nodes::NodeId(id));
            ImVec2 target = position;
            if (mode == 0)
            {
                target.y = anchor.y; // 上端
            }
            else if (mode == 1)
            {
                target.x = left; // 左端
            }
            else
            {
                target.y = centerY - size.y * 0.5f; // 中央
            }
            Nodes::SetNodePosition(Nodes::NodeId(id), target);
            node->X = target.x;
            node->Y = target.y;
        }
        MarkChanged();
    }

    // 線をダブルクリック：中継点を入れる
    void CollapsePending(const std::string& graphName)
    {
        const auto nodes = std::move(s.PendingCollapse);
        s.PendingCollapse.clear();
        std::string reason;
        const std::string function = BP::CollapseToFunction(s.Asset, graphName, nodes, "NewFunction", reason);
        if (function.empty())
        {
            s.Message = reason;
            return;
        }
        s.Message = "関数「" + function + "」にまとめました。名前は詳細パネルで変えられます";
        s.Details = DetailsKind::Function;
        s.DetailsName = function;
        s.Selection.clear();
        MarkChanged();
    }

    void InsertReroute(BP::Graph& graph, uint32_t linkId, ImVec2 canvasPosition)
    {
        const auto link = std::find_if(graph.Links.begin(), graph.Links.end(), [&](const BP::Link& l) { return l.Id == linkId; });
        if (link == graph.Links.end())
        {
            return;
        }
        const uint32_t from = link->From;
        const uint32_t to = link->To;
        graph.Links.erase(link);
        BP::Node& reroute = BP::AddNode(s.Asset, graph, "Flow.Reroute", canvasPosition.x - 8.0f, canvasPosition.y - 8.0f);
        const uint32_t in = reroute.Inputs[0].Id;
        const uint32_t out = reroute.Outputs[0].Id;
        std::string reason;
        BP::Connect(s.Asset, graph, from, in, reason);
        BP::Connect(s.Asset, graph, out, to, reason);
        MarkChanged();
    }

    // 変数に昇格（UE の Promote to Variable）
    void PromoteToVariable(BP::Graph& graph, uint32_t pinId)
    {
        const BP::Pin* pin = nullptr;
        const BP::Node* owner = graph.FindPinOwner(pinId, &pin);
        if (!owner || !pin || pin->Type == BP::PinType::Exec || pin->Type == BP::PinType::Wildcard)
        {
            return;
        }
        BP::Variable variable;
        std::string base = pin->Label.empty() ? pin->Name : pin->Label;
        base.erase(std::remove_if(base.begin(), base.end(), [](char c) { return !std::isalnum(static_cast<unsigned char>(c)); }),
                   base.end());
        if (base.empty() || std::isdigit(static_cast<unsigned char>(base[0])))
        {
            base = "NewVar";
        }
        variable.Name = s.Asset.MakeUniqueName(base);
        variable.Type = pin->Type;
        variable.Default = pin->IsInput ? pin->Default : std::string();
        const bool isInput = pin->IsInput;
        const float x = owner->X;
        const float y = owner->Y;
        s.Asset.Variables.push_back(variable);
        if (isInput)
        {
            BP::Node& get = BP::AddNode(s.Asset, graph, "Variable.Get", x - 200.0f, y, variable.Name);
            std::string reason;
            BP::Connect(s.Asset, graph, get.Outputs[0].Id, pinId, reason);
        }
        else
        {
            BP::Node& set = BP::AddNode(s.Asset, graph, "Variable.Set", x + 260.0f, y, variable.Name);
            uint32_t valuePin = 0;
            for (const auto& p : set.Inputs)
            {
                if (p.Name == "Value")
                {
                    valuePin = p.Id;
                }
            }
            std::string reason;
            BP::Connect(s.Asset, graph, pinId, valuePin, reason);
        }
        s.Details = DetailsKind::Variable;
        s.DetailsName = variable.Name;
        MarkChanged();
        s.Message = "変数「" + variable.Name + "」を作りました";
    }

    void FocusNode(const std::string& graphName, uint32_t nodeId)
    {
        if (GraphIndex(graphName) < 0)
        {
            return;
        }
        OpenTab(graphName);
        s.FocusGraph = graphName;
        s.FocusNode = nodeId;
        s.FocusDelay = 2;
    }

    // ------------------------------------------------------------------ キャンバス
    void DrawCanvas(BP::Graph& graph)
    {
        GraphView& view = View(graph.Name);
        Nodes::SetCurrentEditor(view.Context);
        Una::ScriptRuntimeInstance* runtime = DebugRuntime();
        UpdateExecutionFlash(runtime, graph);

        FrameContext frame(graph);
        frame.Runtime = runtime;

        GraphVisuals::PushCanvasStyle();
        Nodes::PushStyleVar(Nodes::StyleVar_LinkStrength, 120.0f);
        const float statusHeight = GraphUI::StatusBarHeight();
        const ImVec2 canvasMin = ImGui::GetCursorScreenPos();
        const ImVec2 available = ImGui::GetContentRegionAvail();
        const float canvasHeight = (std::max)(120.0f, available.y - statusHeight);
        const ImVec2 canvasMax(canvasMin.x + (std::max)(available.x, 1.0f), canvasMin.y + canvasHeight);
        Nodes::Begin("UnaBlueprintCanvas", ImVec2(0.0f, canvasHeight));
        const float canvasFontDensity = GraphUI::CanvasFontDensity();
        GraphUI::SetCanvasFontDensity(canvasFontDensity); // 拡大しても文字をくっきり
        const bool canvasHovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);
        frame.VisibleMin = Nodes::ScreenToCanvas(canvasMin);
        frame.VisibleMax = Nodes::ScreenToCanvas(canvasMax);

        // 位置を渡していないノード（新規・読み込み直後）を置く
        for (auto& node : graph.Nodes)
        {
            if (!view.Placed.count(node.Id))
            {
                Nodes::SetNodePosition(Nodes::NodeId(node.Id), ImVec2(node.X, node.Y));
                if (node.Key == "Comment")
                {
                    Nodes::SetGroupSize(Nodes::NodeId(node.Id), ImVec2(node.Width, node.Height));
                }
                view.Placed.insert(node.Id);
                // キャンバスは位置を整数に丸める。それをユーザーの移動とみなして履歴や未保存の印を増やさない
                const ImVec2 placed = Nodes::GetNodePosition(Nodes::NodeId(node.Id));
                if (std::isfinite(placed.x) && placed.x != FLT_MAX)
                {
                    node.X = placed.x;
                    node.Y = placed.y;
                }
            }
        }
        // コメント枠を先に描く（ノードの後ろに出す）
        for (auto& node : graph.Nodes)
        {
            if (node.Key == "Comment")
            {
                DrawNode(graph, node, frame);
            }
        }
        for (auto& node : graph.Nodes)
        {
            if (node.Key != "Comment")
            {
                DrawNode(graph, node, frame);
            }
        }

        // 線（実行ピンは白く太く。選んだノードにつながる線を強調）
        std::unordered_set<uint32_t> selected;
        for (const uint32_t id : SelectedNodes())
        {
            selected.insert(id);
        }
        for (const auto& link : graph.Links)
        {
            const auto& from = frame.Connected.at(link.From);
            const auto& to = frame.Connected.at(link.To);
            if (!from.Found || !to.Found)
            {
                continue;
            }
            const bool exec = from.Type == BP::PinType::Exec;
            ImVec4 color = PinColorVec(from.Type == BP::PinType::Wildcard ? to.Type : from.Type);
            float thickness = exec ? 3.0f : 2.2f;
            if (!selected.empty())
            {
                const bool adjacent = selected.count(from.Owner) || selected.count(to.Owner);
                color.w = adjacent ? 1.0f : 0.35f;
                thickness += adjacent ? 0.8f : 0.0f;
            }
            Nodes::Link(Nodes::LinkId(link.Id), Nodes::PinId(link.From), Nodes::PinId(link.To), color, thickness);
            // 実行された線を流す（UE の再生中のデバッグ表示）
            if (exec && s.ExecutedThisFrame.count(to.Owner))
            {
                const auto flash = s.FlashTimes.find(from.Owner);
                if (flash != s.FlashTimes.end() && Now() - flash->second < 0.25)
                {
                    Nodes::Flow(Nodes::LinkId(link.Id));
                }
            }
        }

        // 線をつなぐ・ピンから離してノードを追加
        if (Nodes::BeginCreate(ImVec4(1, 1, 1, 1), 2.5f))
        {
            Nodes::PinId first;
            Nodes::PinId second;
            if (Nodes::QueryNewLink(&first, &second) && first && second)
            {
                uint32_t out = static_cast<uint32_t>(first.Get());
                uint32_t in = static_cast<uint32_t>(second.Get());
                const BP::Pin* pin = nullptr;
                graph.FindPinOwner(out, &pin);
                if (pin && pin->IsInput)
                {
                    std::swap(out, in);
                }
                std::string reason;
                if (BP::CanConnect(graph, out, in, reason))
                {
                    s.ConnectHint = reason.empty() ? "つなぐ" : reason;
                    if (Nodes::AcceptNewItem(ImVec4(0.5f, 1.0f, 0.5f, 1.0f), 3.0f))
                    {
                        if (BP::Connect(s.Asset, graph, out, in, reason))
                        {
                            MarkChanged();
                        }
                    }
                }
                else
                {
                    s.ConnectHint = reason;
                    Nodes::RejectNewItem(ImVec4(1.0f, 0.3f, 0.3f, 1.0f), 2.0f);
                }
            }
            Nodes::PinId pinId;
            if (Nodes::QueryNewNode(&pinId) && pinId)
            {
                s.ConnectHint = "離すとノードを追加";
                if (Nodes::AcceptNewItem())
                {
                    OpenPaletteAt(Nodes::ScreenToCanvas(ImGui::GetMousePos()), static_cast<uint32_t>(pinId.Get()));
                }
            }
        }
        else
        {
            s.ConnectHint.clear();
        }
        Nodes::EndCreate();

        // 削除（Delete キー・選択の削除）
        if (Nodes::BeginDelete())
        {
            Nodes::LinkId linkId;
            while (Nodes::QueryDeletedLink(&linkId))
            {
                if (Nodes::AcceptDeletedItem())
                {
                    const uint32_t id = static_cast<uint32_t>(linkId.Get());
                    graph.Links.erase(std::remove_if(graph.Links.begin(), graph.Links.end(),
                                                     [id](const BP::Link& l) { return l.Id == id; }),
                                      graph.Links.end());
                    MarkChanged();
                }
            }
            Nodes::NodeId nodeId;
            while (Nodes::QueryDeletedNode(&nodeId))
            {
                const BP::Node* node = graph.FindNode(static_cast<uint32_t>(nodeId.Get()));
                if (node && node->Key == "Function.Entry")
                {
                    Nodes::RejectDeletedItem(); // 関数の入口は消せない（UE と同じ）
                    continue;
                }
                if (Nodes::AcceptDeletedItem())
                {
                    graph.RemoveNode(static_cast<uint32_t>(nodeId.Get()));
                    MarkChanged();
                }
            }
        }
        Nodes::EndDelete();

        // マウス・キーボード操作
        const ImGuiIO& io = ImGui::GetIO();
        const ImVec2 mouseCanvas = Nodes::ScreenToCanvas(io.MousePos);
        const Nodes::PinId hoveredPin = Nodes::GetHoveredPin();
        const Nodes::NodeId hoveredNode = Nodes::GetHoveredNode();
        const Nodes::LinkId hoveredLink = Nodes::GetHoveredLink();
        if (canvasHovered && io.KeyAlt && hoveredPin && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        {
            graph.RemoveLinksOfPin(static_cast<uint32_t>(hoveredPin.Get())); // Alt + クリック：線を切る
            MarkChanged();
        }
        if (const Nodes::LinkId doubleLink = Nodes::GetDoubleClickedLink())
        {
            InsertReroute(graph, static_cast<uint32_t>(doubleLink.Get()), mouseCanvas);
        }
        if (const Nodes::NodeId doubleNode = Nodes::GetDoubleClickedNode())
        {
            const BP::Node* node = graph.FindNode(static_cast<uint32_t>(doubleNode.Get()));
            if (node && node->Key == "Function.Call" && GraphIndex(node->Name) >= 0)
            {
                OpenTab(node->Name); // 関数を開く
            }
            else if (node && node->Key == "Event.CallCustom" && !s.Asset.Graphs.empty())
            {
                for (const auto& other : s.Asset.Graphs[0].Nodes)
                {
                    if (other.Key == "Event.Custom" && other.Name == node->Name)
                    {
                        FocusNode(s.Asset.Graphs[0].Name, other.Id);
                    }
                }
            }
            else if (node && (node->Key == "Variable.Get" || node->Key == "Variable.Set"))
            {
                s.Details = DetailsKind::Variable;
                s.DetailsName = node->Name;
            }
            else if (node && node->Key == "Comment")
            {
                s.EditingComment = node->Id;
                snprintf(s.CommentBuffer, sizeof(s.CommentBuffer), "%s", node->Comment.c_str());
            }
        }
        // キー + クリックでよく使うノードを置く（UE と同じ割り当て）
        if (canvasHovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !hoveredNode && !hoveredPin && !hoveredLink &&
            !io.WantTextInput)
        {
            static const std::pair<ImGuiKey, const char*> kHotkeys[] = {
                {ImGuiKey_B, "Flow.Branch"}, {ImGuiKey_S, "Flow.Sequence"},  {ImGuiKey_D, "Flow.Delay"},
                {ImGuiKey_F, "Flow.ForLoop"}, {ImGuiKey_G, "Flow.Gate"},     {ImGuiKey_M, "Flow.MultiGate"},
                {ImGuiKey_N, "Flow.DoN"},     {ImGuiKey_O, "Flow.DoOnce"},   {ImGuiKey_P, "Event.BeginPlay"}};
            for (const auto& [key, nodeKey] : kHotkeys)
            {
                if (!ImGui::IsKeyDown(key))
                {
                    continue;
                }
                const BP::NodeDefinition* def = BP::FindDefinition(nodeKey);
                const bool exists = std::any_of(graph.Nodes.begin(), graph.Nodes.end(),
                                                [&](const BP::Node& n) { return n.Key == nodeKey; });
                if (def && !(graph.Kind == BP::GraphKind::Function && def->EventGraphOnly) &&
                    !(BP::IsSingletonEvent(def->Op) && exists))
                {
                    AddNodeAt(graph, nodeKey, mouseCanvas);
                }
                break;
            }
        }
        const bool keys = canvasHovered && !io.WantTextInput && s.Focused;
        const std::vector<uint32_t> selection = SelectedNodes();
        s.Selection = selection;
        if (keys)
        {
            if (ImGui::IsKeyPressed(ImGuiKey_Tab, false) && !io.KeyCtrl)
            {
                OpenPaletteAt(mouseCanvas, 0);
            }
            if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_C, false))
            {
                CopySelection(graph, selection);
            }
            if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_X, false))
            {
                CopySelection(graph, selection);
                DeleteNodes(graph, selection);
            }
            if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_V, false))
            {
                PasteAt(graph, mouseCanvas);
            }
            if (io.KeyCtrl && (ImGui::IsKeyPressed(ImGuiKey_D, false) || ImGui::IsKeyPressed(ImGuiKey_W, false)) &&
                !selection.empty())
            {
                const std::string text = BP::SerializeNodes(graph, selection);
                const auto added = BP::PasteNodes(s.Asset, graph, text, 40.0f, 40.0f);
                SelectLater(added);
                MarkChanged();
            }
            if (!io.KeyCtrl && !io.KeyAlt && ImGui::IsKeyPressed(ImGuiKey_C, false) && !selection.empty())
            {
                WrapInComment(graph, selection);
            }
            if (!io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Q, false))
            {
                AlignNodes(graph, selection, 0);
            }
            if (ImGui::IsKeyPressed(ImGuiKey_Home, false))
            {
                Nodes::NavigateToContent();
            }
            if (!io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_F, false) && !selection.empty() && !ImGui::IsMouseDown(0))
            {
                Nodes::NavigateToSelection(false);
            }
        }

        // 予約した選択・移動
        if (!s.PendingSelect.empty())
        {
            bool allPlaced = true;
            for (const uint32_t id : s.PendingSelect)
            {
                allPlaced &= view.Placed.count(id) > 0;
            }
            if (allPlaced)
            {
                Nodes::ClearSelection();
                for (const uint32_t id : s.PendingSelect)
                {
                    Nodes::SelectNode(Nodes::NodeId(id), true);
                }
                s.PendingSelect.clear();
            }
        }
        if (s.FocusNode != 0 && s.FocusGraph == graph.Name)
        {
            if (s.FocusDelay > 0)
            {
                --s.FocusDelay;
            }
            else
            {
                Nodes::ClearSelection();
                Nodes::SelectNode(Nodes::NodeId(s.FocusNode));
                Nodes::NavigateToSelection(false);
                s.FocusNode = 0;
            }
        }
        if (view.FramesUntilFit > 0 && --view.FramesUntilFit == 0)
        {
            Nodes::NavigateToContent(0.0f);
        }

        // 右クリックメニュー
        static Nodes::NodeId contextNode;
        static Nodes::PinId contextPin;
        static Nodes::LinkId contextLink;
        Nodes::Suspend();
        GraphUI::SetCanvasFontDensity(1.0f); // ポップアップは画面座標（等倍）
        if (Nodes::ShowBackgroundContextMenu())
        {
            OpenPaletteAt(mouseCanvas, 0);
        }
        if (Nodes::ShowNodeContextMenu(&contextNode))
        {
            ImGui::OpenPopup("##BlueprintNodeMenu");
        }
        if (Nodes::ShowPinContextMenu(&contextPin))
        {
            ImGui::OpenPopup("##BlueprintPinMenu");
        }
        if (Nodes::ShowLinkContextMenu(&contextLink))
        {
            ImGui::OpenPopup("##BlueprintLinkMenu");
        }
        if (s.OpenPalette)
        {
            BuildActions(graph);
            ImGui::OpenPopup("##BlueprintActionMenu");
            s.OpenPalette = false;
        }
        if (ImGui::BeginPopup("##BlueprintActionMenu"))
        {
            DrawPalette(graph);
            ImGui::EndPopup();
        }
        if (ImGui::BeginPopup("##BlueprintNodeMenu"))
        {
            const uint32_t id = static_cast<uint32_t>(contextNode.Get());
            BP::Node* node = graph.FindNode(id);
            std::vector<uint32_t> targets = selection;
            if (std::find(targets.begin(), targets.end(), id) == targets.end())
            {
                targets = {id};
            }
            if (node)
            {
                ImGui::TextDisabled("%s", BP::NodeTitle(s.Asset, *node).c_str());
                EditorMenus::Section("ノードの操作");
                const BP::NodeDefinition* def = BP::FindDefinition(node->Key);
                if (node->Key == "Function.Call" && EditorMenus::MenuItem(VectorIcons::Icon::Function, "関数を開く"))
                {
                    OpenTab(node->Name);
                }
                if (def && def->DynamicPins && EditorMenus::MenuItem(VectorIcons::Icon::Add, "ピンを追加"))
                {
                    if (def->Op == BP::NodeOp::SwitchString)
                    {
                        node->Cases.push_back("Case" + std::to_string(node->Cases.size()));
                    }
                    else
                    {
                        ++node->Count;
                    }
                    BP::ReconstructNode(s.Asset, graph, *node);
                    MarkChanged();
                }
                if (def && def->DynamicPins && EditorMenus::MenuItem(VectorIcons::Icon::Remove, "最後のピンを削除"))
                {
                    if (def->Op == BP::NodeOp::SwitchString && !node->Cases.empty())
                    {
                        node->Cases.pop_back();
                    }
                    else if (node->Count > 1)
                    {
                        --node->Count;
                    }
                    BP::ReconstructNode(s.Asset, graph, *node);
                    MarkChanged();
                }
                if (EditorMenus::MenuItem(VectorIcons::Icon::Refresh, "ノードを更新"))
                {
                    BP::ReconstructNode(s.Asset, graph, *node);
                    MarkChanged();
                }
                EditorMenus::Section("編集");
                if (EditorMenus::MenuItem(VectorIcons::Icon::Copy, "コピー", "Ctrl+C"))
                {
                    CopySelection(graph, targets);
                }
                if (EditorMenus::MenuItem(VectorIcons::Icon::Cut, "切り取り", "Ctrl+X"))
                {
                    CopySelection(graph, targets);
                    DeleteNodes(graph, targets);
                }
                if (EditorMenus::MenuItem(VectorIcons::Icon::Duplicate, "複製", "Ctrl+D"))
                {
                    const auto added = BP::PasteNodes(s.Asset, graph, BP::SerializeNodes(graph, targets), 40.0f, 40.0f);
                    SelectLater(added);
                    MarkChanged();
                }
                if (EditorMenus::MenuItem(VectorIcons::Icon::Delete, "削除", "Delete", false,
                                          node->Key != "Function.Entry"))
                {
                    DeleteNodes(graph, targets);
                }
                EditorMenus::Section("整理");
                if (EditorMenus::MenuItem(VectorIcons::Icon::Comment, "コメントで囲む", "C"))
                {
                    WrapInComment(graph, targets);
                }
                if (EditorMenus::MenuItem(VectorIcons::Icon::Function, "関数にまとめる"))
                {
                    s.PendingCollapse = targets; // グラフの配列が作り直されるので、描画の後で行う
                }
                if (EditorMenus::Menu(VectorIcons::Icon::Arrange, "整列", targets.size() > 1))
                {
                    if (EditorMenus::MenuItem(VectorIcons::Icon::Arrange, "上端をそろえる", "Q"))
                    {
                        AlignNodes(graph, targets, 0);
                    }
                    if (EditorMenus::MenuItem(VectorIcons::Icon::Arrange, "中央をそろえる"))
                    {
                        AlignNodes(graph, targets, 2);
                    }
                    if (EditorMenus::MenuItem(VectorIcons::Icon::Arrange, "左端をそろえる"))
                    {
                        AlignNodes(graph, targets, 1);
                    }
                    ImGui::EndMenu();
                }
                if (EditorMenus::MenuItem(VectorIcons::Icon::Unlink, "すべての線を切る"))
                {
                    for (const auto* pins : {&node->Inputs, &node->Outputs})
                    {
                        for (const auto& pin : *pins)
                        {
                            graph.RemoveLinksOfPin(pin.Id);
                        }
                    }
                    MarkChanged();
                }
            }
            ImGui::EndPopup();
        }
        if (ImGui::BeginPopup("##BlueprintPinMenu"))
        {
            const uint32_t pinId = static_cast<uint32_t>(contextPin.Get());
            BP::Pin* pin = nullptr;
            BP::Node* owner = graph.FindPinOwner(pinId, &pin);
            if (owner && pin)
            {
                ImGui::TextDisabled("%s : %s", PinLabel(*pin), BP::PinTypeDisplayName(pin->Type));
                EditorMenus::Section("ピンの操作");
                if (EditorMenus::MenuItem(VectorIcons::Icon::Unlink, "線を切る", "Alt+クリック", false,
                                          graph.IsPinLinked(pinId)))
                {
                    graph.RemoveLinksOfPin(pinId);
                    MarkChanged();
                }
                if (EditorMenus::MenuItem(VectorIcons::Icon::Variable, "変数に昇格", nullptr, false,
                                          pin->Type != BP::PinType::Exec && pin->Type != BP::PinType::Wildcard))
                {
                    PromoteToVariable(graph, pinId);
                }
                if (pin->IsInput && pin->Type != BP::PinType::Exec &&
                    EditorMenus::MenuItem(VectorIcons::Icon::Undo, "既定値に戻す"))
                {
                    pin->Default.clear();
                    BP::ReconstructNode(s.Asset, graph, *owner);
                    for (auto& p : owner->Inputs)
                    {
                        if (p.Id == pinId && p.Default.empty())
                        {
                            const BP::NodeDefinition* def = BP::FindDefinition(owner->Key);
                            if (def)
                            {
                                for (const auto& spec : def->Inputs)
                                {
                                    if (spec.Name == p.Name)
                                    {
                                        p.Default = spec.Default;
                                    }
                                }
                            }
                        }
                    }
                    MarkChanged();
                }
            }
            ImGui::EndPopup();
        }
        if (ImGui::BeginPopup("##BlueprintLinkMenu"))
        {
            EditorMenus::Section("線の操作");
            if (EditorMenus::MenuItem(VectorIcons::Icon::Reroute, "中継点を追加"))
            {
                InsertReroute(graph, static_cast<uint32_t>(contextLink.Get()), mouseCanvas);
            }
            if (EditorMenus::MenuItem(VectorIcons::Icon::Delete, "線を削除"))
            {
                const uint32_t id = static_cast<uint32_t>(contextLink.Get());
                graph.Links.erase(std::remove_if(graph.Links.begin(), graph.Links.end(),
                                                 [id](const BP::Link& l) { return l.Id == id; }),
                                  graph.Links.end());
                MarkChanged();
            }
            ImGui::EndPopup();
        }
        // ピン・ノードの説明（再生中は値も出す）
        if (hoveredPin && !ImGui::IsAnyItemActive() && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId))
        {
            const BP::Pin* pin = nullptr;
            const BP::Node* owner = graph.FindPinOwner(static_cast<uint32_t>(hoveredPin.Get()), &pin);
            if (owner && pin)
            {
                ImGui::BeginTooltip();
                ImGui::TextColored(PinColorVec(pin->Type), "%s", PinLabel(*pin));
                ImGui::SameLine();
                ImGui::TextDisabled("%s", BP::PinTypeDisplayName(pin->Type));
                if (!pin->Tooltip.empty())
                {
                    ImGui::TextUnformatted(pin->Tooltip.c_str());
                }
                const std::string value = DebugPinValue(runtime, *owner, *pin);
                if (!value.empty())
                {
                    ImGui::TextColored(kWarningColor, "現在の値: %s", value.c_str());
                }
                if (!s.ConnectHint.empty())
                {
                    ImGui::TextDisabled("%s", s.ConnectHint.c_str());
                }
                ImGui::EndTooltip();
            }
        }
        else if (hoveredNode && !ImGui::IsAnyItemActive() && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId) &&
                 ImGui::GetIO().MouseDelta.x == 0.0f && ImGui::GetIO().MouseDelta.y == 0.0f)
        {
            const BP::Node* node = graph.FindNode(static_cast<uint32_t>(hoveredNode.Get()));
            const BP::NodeDefinition* def = node ? BP::FindDefinition(node->Key) : nullptr;
            const auto problem = node ? s.NodeProblems.find(node->Id) : s.NodeProblems.end();
            if (def && (problem != s.NodeProblems.end() || !def->Tooltip.empty()) &&
                ImGui::GetCurrentContext()->HoveredIdTimer > 0.6f)
            {
                ImGui::BeginTooltip();
                ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28.0f);
                if (problem != s.NodeProblems.end())
                {
                    ImGui::TextColored(problem->second.first ? kWarningColor : kErrorColor, "%s",
                                       problem->second.second.c_str());
                }
                if (!def->Tooltip.empty())
                {
                    ImGui::TextUnformatted(def->Tooltip.c_str());
                }
                ImGui::PopTextWrapPos();
                ImGui::EndTooltip();
            }
        }
        else if (!s.ConnectHint.empty() && ImGui::IsMouseDown(ImGuiMouseButton_Left))
        {
            ImGui::SetTooltip("%s", s.ConnectHint.c_str());
        }
        // 変数をドロップしたときの Get / Set
        if (s.OpenDropMenu)
        {
            ImGui::OpenPopup("##BlueprintDropVariable");
            s.OpenDropMenu = false;
        }
        if (ImGui::BeginPopup("##BlueprintDropVariable"))
        {
            EditorMenus::Section("変数");
            if (EditorMenus::MenuItem(VectorIcons::Icon::Variable, ("Get " + s.DropVariable).c_str()))
            {
                AddNodeAt(graph, "Variable.Get", s.DropPosition, s.DropVariable);
            }
            if (EditorMenus::MenuItem(VectorIcons::Icon::Variable, ("Set " + s.DropVariable).c_str()))
            {
                AddNodeAt(graph, "Variable.Set", s.DropPosition, s.DropVariable);
            }
            ImGui::EndPopup();
        }
        Nodes::Resume();
        GraphUI::SetCanvasFontDensity(canvasFontDensity);
        Nodes::End();
        GraphUI::SetCanvasFontDensity(1.0f);
        Nodes::PopStyleVar();

        // ノードの位置をモデルへ戻す
        for (auto& node : graph.Nodes)
        {
            // このフレームで追加したノードは、まだキャンバスに無い（位置を読むと FLT_MAX が返る）
            if (!view.Placed.count(node.Id))
            {
                continue;
            }
            const ImVec2 position = Nodes::GetNodePosition(Nodes::NodeId(node.Id));
            if (!std::isfinite(position.x) || position.x == FLT_MAX)
            {
                continue;
            }
            if (std::fabs(position.x - node.X) > 0.01f || std::fabs(position.y - node.Y) > 0.01f)
            {
                node.X = position.x;
                node.Y = position.y;
                MarkChanged();
            }
        }

        // My Blueprint からのドロップ
        if (ImGui::BeginDragDropTargetCustom(ImRect(canvasMin, canvasMax), ImGui::GetID("##UnaBlueprintCanvasDrop")))
        {
            const ImVec2 dropPosition = Nodes::ScreenToCanvas(ImGui::GetMousePos());
            if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("UNABP_VARIABLE"))
            {
                const std::string name(static_cast<const char*>(payload->Data));
                if (io.KeyCtrl)
                {
                    AddNodeAt(graph, "Variable.Get", dropPosition, name);
                }
                else if (io.KeyAlt)
                {
                    AddNodeAt(graph, "Variable.Set", dropPosition, name);
                }
                else
                {
                    s.DropVariable = name;
                    s.DropPosition = dropPosition;
                    s.OpenDropMenu = true;
                }
            }
            if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("UNABP_FUNCTION"))
            {
                AddNodeAt(graph, "Function.Call", dropPosition, std::string(static_cast<const char*>(payload->Data)));
            }
            ImGui::EndDragDropTarget();
        }

        // キャンバスに重ねる操作ボタンとミニマップ
        switch (GraphUI::CanvasOverlay(canvasMin, canvasMax, s.ShowMinimap, s.Maximized))
        {
            case GraphUI::OverlayAction::Frame:
                Nodes::NavigateToContent();
                break;
            case GraphUI::OverlayAction::ToggleMinimap:
                s.ShowMinimap = !s.ShowMinimap;
                break;
            case GraphUI::OverlayAction::ToggleMaximize:
                s.Maximized = !s.Maximized;
                break;
            case GraphUI::OverlayAction::None:
                break;
        }
        if (s.ShowMinimap)
        {
            GraphUI::Minimap(canvasMin, canvasMax, [&graph](uint64_t id) {
                const BP::Node* node = graph.FindNode(static_cast<uint32_t>(id));
                return node ? HeaderColor(*node, BP::GetNodeStyle(*node)) : 0u;
            });
        }
        // グラフの種類を左上に薄く表示（UE の「BLUEPRINT」透かし）
        {
            ImDrawList* draw = ImGui::GetWindowDrawList();
            const char* watermark = graph.Kind == BP::GraphKind::Event ? "BLUEPRINT" : "FUNCTION";
            ImGui::PushFont(nullptr, ImGui::GetFontSize() * 2.2f);
            draw->AddText(ImVec2(canvasMin.x + 14.0f, canvasMax.y - ImGui::GetFontSize() - 10.0f), IM_COL32(255, 255, 255, 22),
                          watermark);
            ImGui::PopFont();
        }
        Nodes::PopStyleColor(6);
        Nodes::SetCurrentEditor(nullptr);

        // ステータスバー
        GraphUI::StatusInfo status;
        status.Dirty = s.Dirty;
        status.NodeCount = static_cast<int>(graph.Nodes.size());
        status.LinkCount = static_cast<int>(graph.Links.size());
        for (const auto& diagnostic : s.LastCompile.Diagnostics)
        {
            (diagnostic.IsWarning ? status.Warnings : status.Errors) += 1;
        }
        status.Message = s.Message;
        if (GraphUI::StatusBar(status))
        {
            s.ShowBottom = true;
            s.RequestBottomTab = 0;
        }
    }

    // ------------------------------------------------------------------ My Blueprint
    // アイコン付きの選べる行（UE の My Blueprint の行と同じ：左にアイコン、続けて名前）
    bool IconRow(const char* id, VectorIcons::Icon icon, ImU32 iconColor, const std::string& text, bool selected,
                 ImGuiSelectableFlags flags = 0, float width = 0.0f, float indent = 8.0f)
    {
        const bool pressed = ImGui::Selectable(id, selected, flags, ImVec2(width, 0.0f));
        const ImVec2 min = ImGui::GetItemRectMin();
        const float iconSize = ImGui::GetTextLineHeight() * 0.9f;
        const float lineHeight = ImGui::GetTextLineHeight();
        ImDrawList* draw = ImGui::GetWindowDrawList();
        VectorIcons::Draw(draw, ImVec2(min.x + indent, min.y + (lineHeight - iconSize) * 0.5f), iconSize, icon, iconColor);
        draw->AddText(ImVec2(min.x + indent + iconSize + 6.0f, min.y), ImGui::GetColorU32(ImGuiCol_Text), text.c_str());
        return pressed;
    }

    bool PassesFilter(const std::string& name)
    {
        return s.MyBlueprintFilter[0] == '\0' || ToLower(name).find(ToLower(s.MyBlueprintFilter)) != std::string::npos;
    }

    void SectionHeader(const char* label, const char* addTooltip, bool& add)
    {
        ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.18f, 0.18f, 0.20f, 1.0f));
        const bool open = ImGui::CollapsingHeader(label, ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_AllowOverlap);
        ImGui::PopStyleColor();
        ImGui::SameLine(ImGui::GetContentRegionAvail().x - 18.0f + ImGui::GetCursorPosX() - ImGui::GetStyle().ItemSpacing.x);
        ImGui::PushID(label);
        add = ImGui::SmallButton("+");
        ImGui::SetItemTooltip("%s", addTooltip);
        ImGui::PopID();
        // 閉じているセクションの「+」は押しても何もしない
        if (!open)
        {
            add = false;
        }
        // ここで SetCursorPos を呼ぶと、後に項目が無いとき（空のセクション）に
        // ImGui の「SetCursorPos で親の領域を広げている」エラーになるので、位置は動かさない。
    }

    void TypePill(BP::PinType type)
    {
        const ImVec2 position = ImGui::GetCursorScreenPos();
        const float height = ImGui::GetTextLineHeight();
        if (BP::IsArrayPinType(type)) // 配列は 3 本に分けて見分けられるようにする
        {
            for (int i = 0; i < 3; ++i)
            {
                const float x = position.x + static_cast<float>(i) * 6.5f;
                ImGui::GetWindowDrawList()->AddRectFilled({x, position.y + height * 0.25f}, {x + 5.0f, position.y + height * 0.75f},
                                                          PinColor(type), 1.0f);
            }
            ImGui::Dummy(ImVec2(22.0f, height));
            ImGui::SameLine(0.0f, 2.0f);
            return;
        }
        ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(position.x, position.y + height * 0.25f),
                                                  ImVec2(position.x + 18.0f, position.y + height * 0.75f),
                                                  PinColor(type), height * 0.25f);
        ImGui::Dummy(ImVec2(22.0f, height));
        ImGui::SameLine(0.0f, 2.0f);
    }

    void RenameVariable(const std::string& oldName, const std::string& newName)
    {
        BP::Variable* variable = s.Asset.FindVariable(oldName);
        if (!variable || oldName == newName)
        {
            return;
        }
        if (s.Asset.IsNameUsed(newName))
        {
            s.Message = "「" + newName + "」はすでに使われています";
            return;
        }
        variable->Name = newName;
        for (auto& graph : s.Asset.Graphs)
        {
            for (auto& node : graph.Nodes)
            {
                if ((node.Key == "Variable.Get" || node.Key == "Variable.Set") && node.Name == oldName)
                {
                    node.Name = newName;
                    BP::ReconstructNode(s.Asset, graph, node);
                }
            }
        }
        s.DetailsName = newName;
        MarkChanged();
    }

    void RenameFunction(const std::string& oldName, const std::string& newName)
    {
        BP::Graph* function = s.Asset.FindGraph(oldName);
        if (!function || oldName == newName)
        {
            return;
        }
        if (s.Asset.IsNameUsed(newName))
        {
            s.Message = "「" + newName + "」はすでに使われています";
            return;
        }
        function->Name = newName;
        for (auto& graph : s.Asset.Graphs)
        {
            for (auto& node : graph.Nodes)
            {
                if (node.Key == "Function.Call" && node.Name == oldName)
                {
                    node.Name = newName;
                }
            }
        }
        // ビューとタブの名前も変える
        auto view = s.Views.find(oldName);
        if (view != s.Views.end())
        {
            s.Views[newName] = view->second;
            s.Views.erase(view);
        }
        for (auto& tab : s.OpenTabs)
        {
            if (tab == oldName)
            {
                tab = newName;
            }
        }
        s.DetailsName = newName;
        MarkChanged();
    }

    void DeleteVariable(const std::string& name)
    {
        s.Asset.Variables.erase(std::remove_if(s.Asset.Variables.begin(), s.Asset.Variables.end(),
                                               [&](const BP::Variable& v) { return v.Name == name; }),
                                s.Asset.Variables.end());
        // UE と同じく、使っていたノードも消す
        for (auto& graph : s.Asset.Graphs)
        {
            std::vector<uint32_t> remove;
            for (const auto& node : graph.Nodes)
            {
                if ((node.Key == "Variable.Get" || node.Key == "Variable.Set") && node.Name == name)
                {
                    remove.push_back(node.Id);
                }
            }
            for (const uint32_t id : remove)
            {
                graph.RemoveNode(id);
            }
        }
        ResetPlacements();
        if (s.Details == DetailsKind::Variable && s.DetailsName == name)
        {
            s.Details = DetailsKind::None;
        }
        MarkChanged();
    }

    void DeleteFunction(const std::string& name)
    {
        const int index = GraphIndex(name);
        if (index <= 0)
        {
            return;
        }
        s.Asset.Graphs.erase(s.Asset.Graphs.begin() + index);
        auto view = s.Views.find(name);
        if (view != s.Views.end())
        {
            if (view->second.Context)
            {
                Nodes::DestroyEditor(view->second.Context);
            }
            s.Views.erase(view);
        }
        s.OpenTabs.erase(std::remove(s.OpenTabs.begin(), s.OpenTabs.end(), name), s.OpenTabs.end());
        if (s.OpenTabs.empty())
        {
            s.OpenTabs.push_back(s.Asset.Graphs[0].Name);
        }
        s.ActiveGraph = 0;
        if (s.Details == DetailsKind::Function && s.DetailsName == name)
        {
            s.Details = DetailsKind::None;
        }
        MarkChanged(); // 呼び出しノードは残し、コンパイルでエラーにする（UE と同じ）
    }

    void DrawMyBlueprint()
    {
        ImGui::TextUnformatted("My Blueprint");
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputTextWithHint("##MyBlueprintFilter", "検索", s.MyBlueprintFilter, sizeof(s.MyBlueprintFilter));
        Una::ScriptRuntimeInstance* runtime = DebugRuntime();

        bool add = false;
        // グラフ
        SectionHeader("グラフ", "", add);
        {
            const BP::Graph& eventGraph = s.Asset.Graphs[0];
            if (IconRow("##EventGraphRow", VectorIcons::Icon::Graph, IM_COL32(150, 180, 230, 255), eventGraph.Name,
                        s.ActiveGraph == 0))
            {
                OpenTab(eventGraph.Name);
            }
            // イベントグラフの中のイベント（UE と同じく一覧からノードへ移動できる）
            for (const auto& node : eventGraph.Nodes)
            {
                const BP::NodeDefinition* def = BP::FindDefinition(node.Key);
                if (!def || def->Style != BP::NodeStyle::Event || !PassesFilter(BP::NodeTitle(s.Asset, node)))
                {
                    continue;
                }
                ImGui::PushID(static_cast<int>(node.Id));
                if (IconRow("##EventRow", VectorIcons::Icon::Event, IM_COL32(230, 90, 90, 255), BP::NodeTitle(s.Asset, node),
                            false, 0, 0.0f, 24.0f))
                {
                    FocusNode(eventGraph.Name, node.Id);
                }
                ImGui::PopID();
            }
        }
        // 関数
        SectionHeader("関数", "関数を追加", add);
        if (add)
        {
            const int index = BP::AddFunctionGraph(s.Asset, "NewFunction");
            OpenTab(s.Asset.Graphs[static_cast<size_t>(index)].Name);
            s.Details = DetailsKind::Function;
            s.DetailsName = s.Asset.Graphs[static_cast<size_t>(index)].Name;
            MarkChanged();
        }
        std::string deleteFunction;
        for (size_t i = 1; i < s.Asset.Graphs.size(); ++i)
        {
            const BP::Graph& graph = s.Asset.Graphs[i];
            if (graph.Kind != BP::GraphKind::Function || !PassesFilter(graph.Name))
            {
                continue;
            }
            ImGui::PushID(graph.Name.c_str());
            const bool selected = s.Details == DetailsKind::Function && s.DetailsName == graph.Name;
            if (IconRow("##FunctionRow", VectorIcons::Icon::Function, IM_COL32(150, 190, 245, 255), graph.Name, selected,
                        ImGuiSelectableFlags_AllowDoubleClick))
            {
                s.Details = DetailsKind::Function;
                s.DetailsName = graph.Name;
                if (ImGui::IsMouseDoubleClicked(0))
                {
                    OpenTab(graph.Name);
                }
            }
            if (ImGui::BeginDragDropSource())
            {
                ImGui::SetDragDropPayload("UNABP_FUNCTION", graph.Name.c_str(), graph.Name.size() + 1);
                ImGui::Text("関数 %s を呼ぶ", graph.Name.c_str());
                ImGui::EndDragDropSource();
            }
            ImGui::SetItemTooltip("ダブルクリックで開く / グラフへドラッグで呼び出しノード");
            if (ImGui::BeginPopupContextItem())
            {
                if (ImGui::MenuItem("開く"))
                {
                    OpenTab(graph.Name);
                }
                if (ImGui::MenuItem("削除"))
                {
                    deleteFunction = graph.Name;
                }
                ImGui::EndPopup();
            }
            ImGui::PopID();
        }
        if (!deleteFunction.empty())
        {
            DeleteFunction(deleteFunction);
        }
        // 変数
        SectionHeader("変数", "変数を追加", add);
        if (add)
        {
            BP::Variable variable;
            variable.Name = s.Asset.MakeUniqueName("NewVar");
            variable.Type = BP::PinType::Bool;
            variable.Default = "false";
            s.Asset.Variables.push_back(variable);
            s.Details = DetailsKind::Variable;
            s.DetailsName = variable.Name;
            snprintf(s.RenameBuffer, sizeof(s.RenameBuffer), "%s", variable.Name.c_str());
            MarkChanged();
        }
        std::string deleteVariable;
        for (auto& variable : s.Asset.Variables)
        {
            if (!PassesFilter(variable.Name))
            {
                continue;
            }
            ImGui::PushID(variable.Name.c_str());
            ImGui::Dummy(ImVec2(6.0f, 0.0f));
            ImGui::SameLine(0.0f, 0.0f);
            TypePill(variable.Type);
            const bool selected = s.Details == DetailsKind::Variable && s.DetailsName == variable.Name;
            // 右端の目のアイコンボタン（GraphUI::IconButton のアイコンだけの幅）
            const float eyeWidth = ImGui::GetTextLineHeight() + ImGui::GetStyle().FramePadding.x * 2.0f;
            if (ImGui::Selectable(variable.Name.c_str(), selected, ImGuiSelectableFlags_AllowOverlap,
                                  ImVec2(ImGui::GetContentRegionAvail().x - eyeWidth - 4.0f, 0.0f)))
            {
                s.Details = DetailsKind::Variable;
                s.DetailsName = variable.Name;
                snprintf(s.RenameBuffer, sizeof(s.RenameBuffer), "%s", variable.Name.c_str());
            }
            if (ImGui::BeginDragDropSource())
            {
                ImGui::SetDragDropPayload("UNABP_VARIABLE", variable.Name.c_str(), variable.Name.size() + 1);
                ImGui::Text("%s  （Ctrl: Get / Alt: Set）", variable.Name.c_str());
                ImGui::EndDragDropSource();
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
            {
                ImGui::BeginTooltip();
                ImGui::Text("%s : %s", variable.Name.c_str(), BP::PinTypeDisplayName(variable.Type));
                if (!variable.Tooltip.empty())
                {
                    ImGui::TextUnformatted(variable.Tooltip.c_str());
                }
                if (const Una::Value* value = DebugValue(runtime, variable.Name))
                {
                    ImGui::TextColored(kWarningColor, "現在の値: %s",
                                       Una::VirtualMachine::FormatValueToString(*runtime, *value).c_str());
                }
                ImGui::TextDisabled("グラフへドラッグ：Ctrl で Get、Alt で Set");
                ImGui::EndTooltip();
            }
            if (ImGui::BeginPopupContextItem())
            {
                if (ImGui::MenuItem("参照を検索"))
                {
                    snprintf(s.FindText, sizeof(s.FindText), "%s", variable.Name.c_str());
                    s.ShowBottom = true;
                    s.RequestBottomTab = 1;
                    s.FocusFind = true;
                }
                if (ImGui::MenuItem("削除"))
                {
                    deleteVariable = variable.Name;
                }
                ImGui::EndPopup();
            }
            // 再生中は値を表示
            if (const Una::Value* value = DebugValue(runtime, variable.Name))
            {
                ImGui::SameLine();
                const std::string text = Una::VirtualMachine::FormatValueToString(*runtime, *value);
                ImGui::TextColored(kWarningColor, "%s", text.c_str());
            }
            // 目のアイコン：インスタンスごとに編集できる（@editable）
            ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - eyeWidth);
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
            const ImU32 eyeColor = variable.Editable ? IM_COL32(255, 214, 80, 255) : IM_COL32(128, 128, 128, 200);
            if (GraphUI::IconButton("Editable", variable.Editable ? VectorIcons::Icon::Visible : VectorIcons::Icon::Hidden,
                                    "", false, eyeColor))
            {
                variable.Editable = !variable.Editable;
                MarkChanged();
            }
            ImGui::PopStyleColor();
            ImGui::SetItemTooltip(variable.Editable ? "インスタンス編集可能（インスペクターで値を変えられる）"
                                                    : "クリックでインスタンス編集可能にする（@editable）");
            ImGui::PopID();
        }
        if (!deleteVariable.empty())
        {
            DeleteVariable(deleteVariable);
        }
        // カスタムイベント
        SectionHeader("カスタムイベント", "カスタムイベントを追加", add);
        if (add)
        {
            BP::Graph& eventGraph = s.Asset.Graphs[0];
            OpenTab(eventGraph.Name);
            GraphView& view = View(eventGraph.Name);
            Nodes::SetCurrentEditor(view.Context);
            const ImVec2 center = Nodes::ScreenToCanvas(ImVec2(ImGui::GetIO().DisplaySize.x * 0.5f, ImGui::GetIO().DisplaySize.y * 0.5f));
            Nodes::SetCurrentEditor(nullptr);
            const uint32_t id = AddNodeAt(eventGraph, "Event.Custom", center);
            FocusNode(eventGraph.Name, id);
        }
        for (const auto& node : s.Asset.Graphs[0].Nodes)
        {
            if (node.Key != "Event.Custom" || !PassesFilter(node.Name))
            {
                continue;
            }
            ImGui::PushID(static_cast<int>(node.Id));
            if (IconRow("##CustomEventRow", VectorIcons::Icon::Event, IM_COL32(230, 90, 90, 255), node.Name, false))
            {
                FocusNode(s.Asset.Graphs[0].Name, node.Id);
            }
            ImGui::PopID();
        }
    }

    // ------------------------------------------------------------------ 詳細パネル
    bool TypeCombo(const char* label, BP::PinType& type, const std::vector<BP::PinType>& types)
    {
        bool changed = false;
        if (ImGui::BeginCombo(label, BP::PinTypeDisplayName(type)))
        {
            for (BP::PinType candidate : types)
            {
                TypePill(candidate);
                if (ImGui::Selectable(BP::PinTypeDisplayName(candidate), candidate == type))
                {
                    type = candidate;
                    changed = true;
                }
            }
            ImGui::EndCombo();
        }
        return changed;
    }

    void ReconstructReferences(const std::string& name)
    {
        for (auto& graph : s.Asset.Graphs)
        {
            for (auto& node : graph.Nodes)
            {
                if (node.Name == name || node.Key == "Function.Entry" || node.Key == "Function.Result")
                {
                    BP::ReconstructNode(s.Asset, graph, node);
                }
            }
        }
    }

    bool NameEditor(const char* label, const std::string& current, std::string& outNewName)
    {
        static std::string editing;
        static char buffer[128];
        if (editing != current)
        {
            editing = current;
            snprintf(buffer, sizeof(buffer), "%s", current.c_str());
        }
        ImGui::InputText(label, buffer, sizeof(buffer));
        if (ImGui::IsItemDeactivatedAfterEdit() && current != buffer && buffer[0] != '\0')
        {
            outNewName = buffer;
            editing.clear();
            return true;
        }
        return false;
    }

    void DrawVariableDetails(BP::Variable& variable)
    {
        ImGui::SeparatorText("変数");
        std::string newName;
        if (NameEditor("名前", variable.Name, newName))
        {
            RenameVariable(variable.Name, newName);
            return;
        }
        BP::PinType type = variable.Type;
        if (TypeCombo("型", type, BP::VariableTypes()))
        {
            variable.Type = type;
            variable.Default.clear();
            variable.HasRange = false;
            ReconstructReferences(variable.Name);
            MarkChanged();
        }
        if (BP::IsArrayPinType(variable.Type))
        {
            variable.Editable = false; // UNA の @editable は配列に使えない
        }
        ImGui::BeginDisabled(BP::IsArrayPinType(variable.Type));
        if (ImGui::Checkbox("インスタンス編集可能", &variable.Editable))
        {
            MarkChanged();
        }
        ImGui::EndDisabled();
        ImGui::SetItemTooltip("インスペクターでエンティティごとに値を変えられるようにします（UNA の @editable）");
        if (variable.Type == BP::PinType::Float || variable.Type == BP::PinType::Int)
        {
            if (ImGui::Checkbox("スライダーの範囲", &variable.HasRange))
            {
                MarkChanged();
            }
            if (variable.HasRange)
            {
                float range[2] = {variable.Min, variable.Max};
                if (ImGui::DragFloat2("最小 / 最大", range, 0.1f))
                {
                    variable.Min = range[0];
                    variable.Max = range[1];
                    MarkChanged();
                }
            }
        }
        if (variable.Type == BP::PinType::Float3 || variable.Type == BP::PinType::Float4)
        {
            if (ImGui::Checkbox("色として扱う", &variable.IsColor))
            {
                MarkChanged();
            }
        }
        char tooltip[256];
        snprintf(tooltip, sizeof(tooltip), "%s", variable.Tooltip.c_str());
        if (ImGui::InputText("説明", tooltip, sizeof(tooltip)))
        {
            variable.Tooltip = tooltip;
            MarkChanged();
        }
        ImGui::SeparatorText("既定値");
        if (BP::IsComponentPinType(variable.Type))
        {
            ImGui::TextDisabled("コンポーネントは既定値なし（null）。BeginPlay で Get Component などを入れます");
        }
        else if (BP::IsArrayPinType(variable.Type))
        {
            if (ArrayDefaultEditor(variable.Type, variable.Default))
            {
                MarkChanged();
            }
        }
        else if (ValueEditor("Default", variable.Type, variable.Default, 70.0f, false, variable.IsColor))
        {
            MarkChanged();
        }
        if (Una::ScriptRuntimeInstance* runtime = DebugRuntime())
        {
            if (const Una::Value* value = DebugValue(runtime, variable.Name))
            {
                ImGui::SeparatorText("再生中の値");
                ImGui::TextColored(kWarningColor, "%s", Una::VirtualMachine::FormatValueToString(*runtime, *value).c_str());
            }
        }
        ImGui::Spacing();
        if (ImGui::Button("参照を検索"))
        {
            snprintf(s.FindText, sizeof(s.FindText), "%s", variable.Name.c_str());
            s.ShowBottom = true;
            s.RequestBottomTab = 1;
            s.FocusFind = true;
        }
    }

    void DrawFunctionDetails(BP::Graph& function)
    {
        ImGui::SeparatorText("関数");
        std::string newName;
        if (NameEditor("名前", function.Name, newName))
        {
            RenameFunction(function.Name, newName);
            return;
        }
        char description[256];
        snprintf(description, sizeof(description), "%s", function.Description.c_str());
        if (ImGui::InputText("説明", description, sizeof(description)))
        {
            function.Description = description;
            MarkChanged();
        }
        if (ImGui::Checkbox("Pure（純粋関数）", &function.Pure))
        {
            ReconstructReferences(function.Name);
            MarkChanged();
        }
        ImGui::SetItemTooltip("実行ピンを持たず、値を使うたびに呼ばれる関数になります（UE の Pure）");
        ImGui::SeparatorText("入力");
        int remove = -1;
        bool signatureChanged = false;
        for (size_t i = 0; i < function.Inputs.size(); ++i)
        {
            auto& parameter = function.Inputs[i];
            ImGui::PushID(static_cast<int>(i));
            char name[64];
            snprintf(name, sizeof(name), "%s", parameter.Name.c_str());
            ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.45f);
            if (ImGui::InputText("##name", name, sizeof(name), ImGuiInputTextFlags_EnterReturnsTrue) ||
                (ImGui::IsItemDeactivatedAfterEdit()))
            {
                if (name[0] != '\0' && parameter.Name != name)
                {
                    // 呼び出し側の既定値とリンクを保つため、ピン名も合わせて変える
                    const std::string oldName = parameter.Name;
                    parameter.Name = name;
                    for (auto& graph : s.Asset.Graphs)
                    {
                        for (auto& node : graph.Nodes)
                        {
                            const bool call = node.Key == "Function.Call" && node.Name == function.Name;
                            const bool entry = node.Key == "Function.Entry" && &graph == &function;
                            for (auto& pin : call ? node.Inputs : entry ? node.Outputs : node.Inputs)
                            {
                                if ((call || entry) && pin.Name == oldName)
                                {
                                    pin.Name = name;
                                }
                            }
                        }
                    }
                    signatureChanged = true;
                }
            }
            ImGui::SameLine();
            ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - ImGui::GetFrameHeight() - 6.0f);
            if (TypeCombo("##type", parameter.Type, BP::VariableTypes()))
            {
                signatureChanged = true;
            }
            ImGui::SameLine();
            if (ImGui::Button("×"))
            {
                remove = static_cast<int>(i);
            }
            ImGui::PopID();
        }
        if (remove >= 0)
        {
            function.Inputs.erase(function.Inputs.begin() + remove);
            signatureChanged = true;
        }
        if (ImGui::Button("+ 入力を追加"))
        {
            std::string base = "Input";
            int index = 0;
            std::string candidate = base;
            while (std::any_of(function.Inputs.begin(), function.Inputs.end(),
                               [&](const BP::Parameter& p) { return p.Name == candidate; }))
            {
                candidate = base + std::to_string(++index);
            }
            function.Inputs.push_back({candidate, BP::PinType::Float});
            signatureChanged = true;
        }
        ImGui::SeparatorText("戻り値");
        bool hasOutput = function.HasOutput;
        if (ImGui::Checkbox("値を返す", &hasOutput))
        {
            function.HasOutput = hasOutput;
            signatureChanged = true;
        }
        if (function.HasOutput && TypeCombo("戻り値の型", function.OutputType, BP::VariableTypes()))
        {
            signatureChanged = true;
        }
        if (signatureChanged)
        {
            ReconstructReferences(function.Name);
            MarkChanged();
        }
    }

    void DrawNodeDetails(BP::Graph& graph, BP::Node& node)
    {
        const BP::NodeDefinition* def = BP::FindDefinition(node.Key);
        ImGui::SeparatorText(BP::NodeTitle(s.Asset, node).c_str());
        if (def && !def->Tooltip.empty())
        {
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextDisabled("%s", def->Tooltip.c_str());
            ImGui::PopTextWrapPos();
        }
        if (!def)
        {
            ImGui::TextColored(kErrorColor, "不明なノードです（%s）", node.Key.c_str());
            return;
        }
        const auto reconstruct = [&] {
            BP::ReconstructNode(s.Asset, graph, node);
            MarkChanged();
        };
        switch (def->Op)
        {
            case BP::NodeOp::InputKeyEvent:
            {
                char key[64];
                snprintf(key, sizeof(key), "%s", node.Name.c_str());
                if (ImGui::InputText("キー", key, sizeof(key)))
                {
                    node.Name = key;
                    MarkChanged();
                }
                if (ImGui::BeginCombo("よく使うキー", nullptr, ImGuiComboFlags_NoPreview))
                {
                    static const char* kKeys[] = {"Space", "Enter", "Escape", "Shift", "Ctrl", "Tab", "W",     "A",
                                                  "S",     "D",     "E",      "Q",     "R",    "F",   "Left",  "Right",
                                                  "Up",    "Down",  "1",      "2",     "3",    "F1",  "F2"};
                    for (const char* candidate : kKeys)
                    {
                        if (ImGui::Selectable(candidate, node.Name == candidate))
                        {
                            node.Name = candidate;
                            MarkChanged();
                        }
                    }
                    ImGui::EndCombo();
                }
                if (Una::ApiCatalog::ResolveVirtualKeyFromName(node.Name) == 0)
                {
                    ImGui::TextColored(kWarningColor, "このキー名は認識できません");
                }
                break;
            }
            case BP::NodeOp::MouseButtonEvent:
            {
                static const char* kButtons[] = {"左ボタン", "右ボタン", "中ボタン"};
                int button = std::clamp(node.Count, 0, 2);
                if (ImGui::Combo("ボタン", &button, kButtons, 3))
                {
                    node.Count = button;
                    MarkChanged();
                }
                break;
            }
            case BP::NodeOp::CustomEvent:
            {
                std::string newName;
                if (NameEditor("イベント名", node.Name, newName))
                {
                    if (s.Asset.IsNameUsed(newName))
                    {
                        s.Message = "「" + newName + "」はすでに使われています";
                    }
                    else
                    {
                        for (auto& other : s.Asset.Graphs)
                        {
                            for (auto& call : other.Nodes)
                            {
                                if (call.Key == "Event.CallCustom" && call.Name == node.Name)
                                {
                                    call.Name = newName;
                                }
                            }
                        }
                        node.Name = newName;
                        MarkChanged();
                    }
                }
                break;
            }
            case BP::NodeOp::CallCustomEvent:
                if (ImGui::BeginCombo("イベント", node.Name.c_str()))
                {
                    for (const auto& other : s.Asset.Graphs[0].Nodes)
                    {
                        if (other.Key == "Event.Custom" && ImGui::Selectable(other.Name.c_str(), other.Name == node.Name))
                        {
                            node.Name = other.Name;
                            MarkChanged();
                        }
                    }
                    ImGui::EndCombo();
                }
                break;
            case BP::NodeOp::Timeline:
                if (TimelineEditor(node))
                {
                    MarkChanged();
                }
                break;
            case BP::NodeOp::FormatText:
            {
                char text[512];
                snprintf(text, sizeof(text), "%s", node.Name.c_str());
                if (ImGui::InputTextMultiline("文章", text, sizeof(text), {0.0f, ImGui::GetTextLineHeight() * 4.0f}))
                {
                    node.Name = text;
                    reconstruct();
                }
                ImGui::TextDisabled("{名前} が入力ピンになります（英数字と _）");
                break;
            }
            case BP::NodeOp::ArrayMake:
            case BP::NodeOp::Sequence:
            case BP::NodeOp::MultiGate:
            case BP::NodeOp::SwitchInt:
            {
                int count = node.Count;
                const bool items = def->Op == BP::NodeOp::ArrayMake;
                if (ImGui::InputInt(items ? "要素の数" : "出力の数", &count))
                {
                    node.Count = std::clamp(count, items ? 0 : 1, items ? 64 : 32);
                    reconstruct();
                }
                break;
            }
            case BP::NodeOp::SwitchString:
            {
                int remove = -1;
                for (size_t i = 0; i < node.Cases.size(); ++i)
                {
                    ImGui::PushID(static_cast<int>(i));
                    char text[64];
                    snprintf(text, sizeof(text), "%s", node.Cases[i].c_str());
                    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - ImGui::GetFrameHeight() - 6.0f);
                    if (ImGui::InputText("##case", text, sizeof(text)))
                    {
                        node.Cases[i] = text;
                        reconstruct();
                    }
                    ImGui::SameLine();
                    if (ImGui::Button("×"))
                    {
                        remove = static_cast<int>(i);
                    }
                    ImGui::PopID();
                }
                if (remove >= 0)
                {
                    node.Cases.erase(node.Cases.begin() + remove);
                    reconstruct();
                }
                if (ImGui::Button("+ 候補を追加"))
                {
                    node.Cases.push_back("Case" + std::to_string(node.Cases.size()));
                    reconstruct();
                }
                break;
            }
            case BP::NodeOp::PrintString:
            {
                static const char* kLevels[] = {"Log（通常）", "Warning（警告）", "Error（エラー）"};
                int level = std::clamp(node.Count, 0, 2);
                if (ImGui::Combo("種類", &level, kLevels, 3))
                {
                    node.Count = level;
                    MarkChanged();
                }
                break;
            }
            default:
                break;
        }
        // 型を選ぶノード（コンポーネント・Wildcard）
        if (def->UsesWildcard && def->Op != BP::NodeOp::Reroute)
        {
            std::vector<BP::PinType> types = def->WildcardTypes;
            if (def->Op == BP::NodeOp::GetComponent || def->Op == BP::NodeOp::HasComponent ||
                def->Op == BP::NodeOp::AddComponent)
            {
                types.clear();
                for (BP::PinType type : BP::VariableTypes())
                {
                    if (BP::IsComponentPinType(type))
                    {
                        types.push_back(type);
                    }
                }
            }
            if (types.empty())
            {
                types = BP::VariableTypes();
            }
            BP::PinType type = node.ValueType;
            if (TypeCombo("型", type, types))
            {
                node.ValueType = type;
                reconstruct();
            }
        }
        if (def->Op == BP::NodeOp::Comment)
        {
            char text[256];
            snprintf(text, sizeof(text), "%s", node.Comment.c_str());
            if (ImGui::InputText("見出し", text, sizeof(text)))
            {
                node.Comment = text;
                MarkChanged();
            }
            ImVec4 color = ImGui::ColorConvertU32ToFloat4(node.Color);
            if (ImGui::ColorEdit3("色", &color.x))
            {
                node.Color = ImGui::ColorConvertFloat4ToU32(color);
                MarkChanged();
            }
            return;
        }
        // ピンの値（未接続の入力）
        bool header = false;
        for (auto& pin : node.Inputs)
        {
            if (pin.Type == BP::PinType::Exec || graph.IsPinLinked(pin.Id) ||
                (BP::IsComponentPinType(pin.Type) && pin.Name != "Target") || pin.Type == BP::PinType::Wildcard ||
                BP::IsArrayPinType(pin.Type))
            {
                continue;
            }
            if (!header)
            {
                ImGui::SeparatorText("入力の値");
                header = true;
            }
            ImGui::PushID(static_cast<int>(pin.Id));
            ImGui::TextColored(PinColorVec(pin.Type), "%s", PinLabel(pin));
            ImGui::SameLine(ImGui::GetContentRegionAvail().x * 0.38f);
            const float component =
                Una::IsVectorType(BP::ToValueType(pin.Type))
                    ? (ImGui::GetContentRegionAvail().x - 8.0f) / static_cast<float>(Una::GetVectorDimension(BP::ToValueType(pin.Type)))
                    : ImGui::GetContentRegionAvail().x;
            if (ValueEditor("value", pin.Type, pin.Default, component, pin.Name == "Target"))
            {
                MarkChanged();
            }
            ImGui::PopID();
        }
        ImGui::SeparatorText("ノードのコメント");
        char comment[256];
        snprintf(comment, sizeof(comment), "%s", node.Comment.c_str());
        if (ImGui::InputTextMultiline("##NodeComment", comment, sizeof(comment), ImVec2(-1.0f, ImGui::GetTextLineHeight() * 3.0f)))
        {
            node.Comment = comment;
            MarkChanged();
        }
        const auto problem = s.NodeProblems.find(node.Id);
        if (problem != s.NodeProblems.end())
        {
            ImGui::SeparatorText("問題");
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextColored(problem->second.first ? kWarningColor : kErrorColor, "%s", problem->second.second.c_str());
            ImGui::PopTextWrapPos();
        }
    }

    void DrawDetails()
    {
        ImGui::TextUnformatted("詳細");
        ImGui::Separator();
        BP::Graph* graph = ActiveGraph();
        if (s.Details == DetailsKind::Variable)
        {
            if (BP::Variable* variable = s.Asset.FindVariable(s.DetailsName))
            {
                DrawVariableDetails(*variable);
                return;
            }
            s.Details = DetailsKind::None;
        }
        if (s.Details == DetailsKind::Function)
        {
            if (BP::Graph* function = s.Asset.FindGraph(s.DetailsName); function && function->Kind == BP::GraphKind::Function)
            {
                DrawFunctionDetails(*function);
                return;
            }
            s.Details = DetailsKind::None;
        }
        if (graph && s.Selection.size() == 1)
        {
            if (BP::Node* node = graph->FindNode(s.Selection[0]))
            {
                DrawNodeDetails(*graph, *node);
                return;
            }
        }
        if (s.Selection.size() > 1)
        {
            ImGui::TextDisabled("%zu 個のノードを選択中", s.Selection.size());
            return;
        }
        // 何も選んでいないとき：ブループリント全体
        ImGui::SeparatorText("ブループリント");
        char description[512];
        snprintf(description, sizeof(description), "%s", s.Asset.Description.c_str());
        if (ImGui::InputTextMultiline("説明", description, sizeof(description), ImVec2(-1.0f, ImGui::GetTextLineHeight() * 4.0f)))
        {
            s.Asset.Description = description;
            MarkChanged();
        }
        ImGui::TextDisabled("変数 %zu · 関数 %zu", s.Asset.Variables.size(), s.Asset.Graphs.size() - 1);
        ImGui::Spacing();
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextDisabled("操作のヒント");
        ImGui::BulletText("右クリック / Tab：ノードを追加");
        ImGui::BulletText("ピンから線を引いて離す：つながるノードだけを表示");
        ImGui::BulletText("B / S / D / F / G を押しながらクリック：Branch / Sequence / Delay / For Loop / Gate");
        ImGui::BulletText("Alt + クリック：線を切る、線をダブルクリック：中継点");
        ImGui::BulletText("C：選んだノードをコメントで囲む、Q：上端をそろえる");
        ImGui::BulletText("F7：コンパイル、Ctrl+S：保存");
        ImGui::PopTextWrapPos();
    }

    // ------------------------------------------------------------------ 下のパネル
    void RunFind()
    {
        s.FindResults.clear();
        const std::string query = ToLower(s.FindText);
        if (query.empty())
        {
            return;
        }
        for (const auto& graph : s.Asset.Graphs)
        {
            for (const auto& node : graph.Nodes)
            {
                std::string text = BP::NodeTitle(s.Asset, node);
                std::string haystack = text + " " + node.Name + " " + node.Comment;
                for (const auto& pin : node.Inputs)
                {
                    haystack += " " + pin.Default;
                }
                if (ToLower(haystack).find(query) != std::string::npos)
                {
                    s.FindResults.push_back({graph.Name, node.Id, text});
                }
            }
        }
    }

    void DrawBottomPanel(float height)
    {
        ImGui::BeginChild("##UnaBlueprintBottom", ImVec2(0.0f, height), ImGuiChildFlags_Borders);
        if (ImGui::BeginTabBar("##UnaBlueprintBottomTabs"))
        {
            const auto tab = [](const char* label, int index) {
                ImGuiTabItemFlags flags = 0;
                if (s.RequestBottomTab == index)
                {
                    flags |= ImGuiTabItemFlags_SetSelected;
                }
                const bool open = ImGui::BeginTabItem(label, nullptr, flags);
                if (open)
                {
                    s.BottomTab = index;
                }
                return open;
            };
            char resultsLabel[64];
            snprintf(resultsLabel, sizeof(resultsLabel), "コンパイラ結果 (%zu)###Results", s.LastCompile.Diagnostics.size());
            if (tab(resultsLabel, 0))
            {
                if (s.LastCompile.Diagnostics.empty())
                {
                    if (s.Status == CompileStatus::NeedsCompile)
                    {
                        ImGui::TextDisabled("変更があります。F7 でコンパイルしてください");
                    }
                    else
                    {
                        ImGui::TextColored(kOkColor, "問題はありません");
                    }
                }
                for (size_t i = 0; i < s.LastCompile.Diagnostics.size(); ++i)
                {
                    const auto& diagnostic = s.LastCompile.Diagnostics[i];
                    ImGui::PushID(static_cast<int>(i));
                    ImGui::TextColored(diagnostic.IsWarning ? kWarningColor : kErrorColor,
                                       diagnostic.IsWarning ? "警告" : "エラー");
                    ImGui::SameLine();
                    std::string label = diagnostic.Message;
                    if (diagnostic.NodeId != 0)
                    {
                        const BP::Graph* graph = s.Asset.FindGraph(diagnostic.GraphName);
                        const BP::Node* node = graph ? graph->FindNode(diagnostic.NodeId) : nullptr;
                        if (node)
                        {
                            label = "[" + diagnostic.GraphName + " / " + BP::NodeTitle(s.Asset, *node) + "] " + label;
                        }
                    }
                    if (ImGui::Selectable(label.c_str()) && diagnostic.NodeId != 0)
                    {
                        FocusNode(diagnostic.GraphName, diagnostic.NodeId);
                    }
                    ImGui::PopID();
                }
                ImGui::EndTabItem();
            }
            if (tab("検索結果###Find", 1))
            {
                if (s.FocusFind)
                {
                    ImGui::SetKeyboardFocusHere();
                    s.FocusFind = false;
                    RunFind();
                }
                ImGui::SetNextItemWidth(280.0f);
                if (ImGui::InputTextWithHint("##FindText", "ノード名・変数名・コメントで検索", s.FindText, sizeof(s.FindText)))
                {
                    RunFind();
                }
                ImGui::SameLine();
                ImGui::TextDisabled("%zu 件", s.FindResults.size());
                for (size_t i = 0; i < s.FindResults.size(); ++i)
                {
                    const auto& result = s.FindResults[i];
                    ImGui::PushID(static_cast<int>(i));
                    if (ImGui::Selectable((result.Graph + "  ›  " + result.Text).c_str()))
                    {
                        FocusNode(result.Graph, result.Node);
                    }
                    ImGui::PopID();
                }
                ImGui::EndTabItem();
            }
            if (tab("生成された UNA コード###Code", 2))
            {
                ImGui::TextDisabled("ブループリントから作られた UNA スクリプト（読み取り専用）。コンパイルすると更新されます");
                ImGui::SameLine();
                if (ImGui::SmallButton("コピー"))
                {
                    ImGui::SetClipboardText(s.LastCompile.Code.c_str());
                }
                ImGui::InputTextMultiline("##GeneratedCode", const_cast<char*>(s.LastCompile.Code.c_str()),
                                          s.LastCompile.Code.size() + 1, ImVec2(-1.0f, -1.0f), ImGuiInputTextFlags_ReadOnly);
                ImGui::EndTabItem();
            }
            s.RequestBottomTab = -1;
            ImGui::EndTabBar();
        }
        ImGui::EndChild();
    }

    // ------------------------------------------------------------------ ツールバー
    void AssignToSelectedEntity()
    {
        const EntityID entity = ImGuiManager::GetSelectedEntity();
        if (entity == g_kINVALID_ENTITY || !Registry::IsAlive(entity))
        {
            s.Message = "シーンでエンティティを選んでください";
            return;
        }
        if (s.Path.empty() || s.Dirty)
        {
            if (!Save())
            {
                return;
            }
        }
        std::string message;
        UnaBlueprintWindow::AssignToEntity(entity, s.Path, message);
        s.Message = message;
    }

    void DrawToolbar()
    {
        GraphUI::ToolbarScope toolbar;
        using VectorIcons::Icon;
        // コンパイル：UE と同じく、アイコン右下の丸印で状態を示す（灰：未コンパイル / 緑 / 黄：警告 / 赤：エラー）
        ImU32 statusBadge = IM_COL32(150, 150, 150, 255);
        const char* statusText = "未コンパイル";
        switch (s.Status)
        {
            case CompileStatus::UpToDate:
                statusBadge = ImGui::ColorConvertFloat4ToU32(kOkColor);
                statusText = "最新";
                break;
            case CompileStatus::Warning:
                statusBadge = ImGui::ColorConvertFloat4ToU32(kWarningColor);
                statusText = "警告あり";
                break;
            case CompileStatus::Error:
                statusBadge = ImGui::ColorConvertFloat4ToU32(kErrorColor);
                statusText = "エラー";
                break;
            case CompileStatus::NeedsCompile:
                break;
        }
        if (GraphUI::IconButton("Compile", Icon::Compile, "コンパイル", s.Status == CompileStatus::NeedsCompile, 0,
                                statusBadge))
        {
            Compile();
        }
        ImGui::SetItemTooltip("グラフを UNA に変換して確認し、再生中のエンティティへ反映します（F7）\n状態: %s", statusText);
        GraphUI::ContinueToolbar();
        if (GraphUI::IconButton("Save", Icon::Save, "保存", s.Dirty))
        {
            Save();
        }
        ImGui::SetItemTooltip("コンパイルして .unabp を保存します（Ctrl+S）");
        GraphUI::ContinueToolbar();
        if (GraphUI::IconButton("Open", Icon::Browse, "開く"))
        {
            std::filesystem::path chosen;
            if (ProceduralIO::OpenFileDialog(L"UNA Blueprint (*.unabp)\0*.unabp\0", chosen))
            {
                UnaBlueprintWindow::OpenFile(chosen);
            }
        }
        ImGui::SetItemTooltip("別の .unabp を開きます");
        GraphUI::ToolbarDivider();
        if (GraphUI::IconButton("Find", Icon::Search, "検索"))
        {
            s.ShowBottom = true;
            s.RequestBottomTab = 1;
            s.FocusFind = true;
        }
        ImGui::SetItemTooltip("このブループリントの中を検索（Ctrl+F）");
        GraphUI::ContinueToolbar();
        if (GraphUI::IconButton("Code", Icon::Code, "生成コード"))
        {
            s.ShowBottom = true;
            s.RequestBottomTab = 2;
            if (s.Status == CompileStatus::NeedsCompile)
            {
                Compile(true);
            }
        }
        ImGui::SetItemTooltip("ブループリントから作られた UNA スクリプトを表示します");
        GraphUI::ContinueToolbar();
        if (GraphUI::IconButton("Bottom", Icon::Panel, "", s.ShowBottom, 0, 0,
                                ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive)))
        {
            s.ShowBottom = !s.ShowBottom;
        }
        ImGui::SetItemTooltip("下パネル（コンパイラ結果 / 検索 / 生成コード）の表示");
        GraphUI::ToolbarDivider();
        if (GraphUI::IconButton("Assign", Icon::Assign, "選択中に割り当て"))
        {
            AssignToSelectedEntity();
        }
        ImGui::SetItemTooltip("シーンで選んでいるエンティティに、このブループリントをスクリプトとして付けます");
        GraphUI::ContinueToolbar();
        // デバッグ対象（UE の Debug Object）
        {
            std::string preview = "なし";
            if (s.DebugEntity != g_kINVALID_ENTITY && Registry::IsAlive(s.DebugEntity))
            {
                preview = UnaBlueprintWindow::EntityDisplayName(s.DebugEntity);
            }
            ImGui::AlignTextToFramePadding();
            VectorIcons::Inline(VectorIcons::Icon::Debug, ImGui::GetColorU32(ImGuiCol_TextDisabled));
            ImGui::SameLine(0.0f, 4.0f);
            ImGui::TextDisabled("デバッグ対象");
            ImGui::SameLine();
            ImGui::SetNextItemWidth(170.0f);
            if (ImGui::BeginCombo("##DebugObject", preview.c_str()))
            {
                if (ImGui::Selectable("なし", s.DebugEntity == g_kINVALID_ENTITY))
                {
                    s.DebugEntity = g_kINVALID_ENTITY;
                }
                for (EntityID entity : EntitiesUsingBlueprint())
                {
                    ImGui::PushID(static_cast<int>(entity));
                    if (ImGui::Selectable(UnaBlueprintWindow::EntityDisplayName(entity), s.DebugEntity == entity))
                    {
                        s.DebugEntity = entity;
                        s.LastCounts.clear();
                    }
                    ImGui::PopID();
                }
                ImGui::EndCombo();
            }
            ImGui::SetItemTooltip("再生中、このエンティティの変数の値と実行中のノードを表示します");
            if (ProjectManager::IsPlaying())
            {
                ImGui::SameLine();
                ImGui::TextColored(kOkColor, "● 再生中");
            }
        }
    }

    void DrawTabs()
    {
        if (!ImGui::BeginTabBar("##UnaBlueprintGraphTabs", ImGuiTabBarFlags_Reorderable | ImGuiTabBarFlags_AutoSelectNewTabs))
        {
            return;
        }
        std::string closeTab;
        for (const auto& name : s.OpenTabs)
        {
            const int index = GraphIndex(name);
            if (index < 0)
            {
                continue;
            }
            bool open = true;
            ImGuiTabItemFlags flags = 0;
            if (s.SelectTab == name)
            {
                flags |= ImGuiTabItemFlags_SetSelected;
            }
            // 見出しの左にアイコン（イベントグラフ / 関数）を描くため、先頭に空白を入れて場所を空ける
            const bool eventGraph = s.Asset.Graphs[static_cast<size_t>(index)].Kind == BP::GraphKind::Event;
            const std::string label = "     " + name + "###tab_" + name;
            const bool tabOpen = ImGui::BeginTabItem(label.c_str(), index == 0 ? nullptr : &open, flags);
            {
                const ImVec2 tabMin = ImGui::GetItemRectMin();
                const float iconSize = ImGui::GetTextLineHeight() * 0.9f;
                const float y = tabMin.y + (ImGui::GetItemRectSize().y - iconSize) * 0.5f;
                VectorIcons::Draw(ImGui::GetWindowDrawList(), ImVec2(tabMin.x + ImGui::GetStyle().FramePadding.x, y), iconSize,
                                  eventGraph ? VectorIcons::Icon::Graph : VectorIcons::Icon::Function,
                                  eventGraph ? IM_COL32(150, 180, 230, 255) : IM_COL32(150, 190, 245, 255));
            }
            if (tabOpen)
            {
                s.ActiveGraph = index;
                ImGui::EndTabItem();
            }
            if (!open)
            {
                closeTab = name;
            }
        }
        s.SelectTab.clear();
        ImGui::EndTabBar();
        if (!closeTab.empty())
        {
            s.OpenTabs.erase(std::remove(s.OpenTabs.begin(), s.OpenTabs.end(), closeTab), s.OpenTabs.end());
            if (ActiveGraph() && ActiveGraph()->Name == closeTab)
            {
                s.ActiveGraph = 0;
                s.SelectTab = s.Asset.Graphs[0].Name;
            }
        }
    }

    void HandleWindowShortcuts()
    {
        const ImGuiIO& io = ImGui::GetIO();
        if (!s.Focused)
        {
            return;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_F7, false))
        {
            Compile();
        }
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S, false))
        {
            Save();
        }
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_F, false))
        {
            s.ShowBottom = true;
            s.RequestBottomTab = 1;
            s.FocusFind = true;
        }
        if (io.WantTextInput)
        {
            return;
        }
        if (io.KeyCtrl && !io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_Z, false))
        {
            Undo();
        }
        if (io.KeyCtrl && (ImGui::IsKeyPressed(ImGuiKey_Y, false) || (io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_Z, false))))
        {
            Redo();
        }
    }

    void DrawConfirmPopup()
    {
        if (s.ConfirmOpen)
        {
            ImGui::OpenPopup("未保存の変更##UnaBlueprint");
            s.ConfirmOpen = false;
        }
        if (ImGui::BeginPopupModal("未保存の変更##UnaBlueprint", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
        {
            ImGui::Text("「%s」に未保存の変更があります。", PathToUtf8(s.Path.filename()).c_str());
            ImGui::Spacing();
            const auto finish = [] {
                if (s.PendingQuit)
                {
                    s.PendingQuit = false;
                    ImGuiManager::RequestQuit();
                }
                else if (!s.PendingOpen.empty())
                {
                    const auto path = s.PendingOpen;
                    s.PendingOpen.clear();
                    LoadNow(path);
                }
            };
            if (ImGui::Button("保存する"))
            {
                if (Save())
                {
                    ImGui::CloseCurrentPopup();
                    finish();
                }
            }
            ImGui::SameLine();
            if (ImGui::Button("保存しない"))
            {
                s.Dirty = false;
                ImGui::CloseCurrentPopup();
                finish();
            }
            ImGui::SameLine();
            if (ImGui::Button("キャンセル"))
            {
                s.PendingQuit = false;
                s.PendingOpen.clear();
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
    }
}

// ============================================================================ 公開関数
void UnaBlueprintWindow::OpenFile(const std::filesystem::path& path)
{
    s.PendingFocusWindow = true;
    ImGuiManager::m_ShowUnaBlueprintWindow = true;
    if (s.Loaded && !s.Path.empty())
    {
        std::error_code error;
        if (std::filesystem::equivalent(path, s.Path, error))
        {
            return; // すでに開いている
        }
    }
    if (s.Loaded && s.Dirty)
    {
        s.PendingOpen = path;
        s.ConfirmOpen = true;
        return;
    }
    LoadNow(path);
}

bool UnaBlueprintWindow::CreateAsset(const std::filesystem::path& path, std::string& outError)
{
    BP::Asset asset = BP::MakeDefaultAsset();
    // はじめてでも動きが分かるよう、BeginPlay に Print String をつないでおく
    BP::Graph& graph = asset.Graphs[0];
    const uint32_t beginPlay = graph.Nodes[0].Id;
    BP::Node& print = BP::AddNode(asset, graph, "Utility.PrintString", 300.0f, 0.0f);
    for (auto& pin : print.Inputs)
    {
        if (pin.Name == "InString")
        {
            pin.Default = "Hello UNA Blueprint";
        }
    }
    const uint32_t printId = print.Id;
    std::string reason;
    BP::Connect(asset, graph, graph.FindNode(beginPlay)->Outputs[0].Id, graph.FindNode(printId)->Inputs[0].Id, reason);
    return BP::SaveToFile(path, asset, outError);
}

void UnaBlueprintWindow::Draw(bool* open)
{
    if (open && !*open)
    {
        s.Focused = false;
        return;
    }
    ImGui::SetNextWindowSize(ImVec2(1400.0f, 820.0f), ImGuiCond_FirstUseEver);
    if (s.PendingFocusWindow)
    {
        ImGui::SetNextWindowFocus();
        s.PendingFocusWindow = false;
    }
    std::string title = "UNA Blueprint";
    if (s.Loaded)
    {
        title += " - " + PathToUtf8(s.Path.filename()) + (s.Dirty ? " *" : "");
    }
    title += "###UnaBlueprintWindow";
    const bool expanded = EditorWindowRegistry::BeginEditorWindow(title.c_str(), open);
    const bool visible = open ? *open : true;
    s.Focused = expanded && visible && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    if (expanded && visible)
    {
        if (!s.Loaded)
        {
            ImGui::TextUnformatted("ブループリントが開かれていません。");
            ImGui::TextDisabled("コンテンツブラウザーで右クリック →「UNA ブループリント (.unabp)」で作るか、.unabp をダブルクリックしてください。");
            if (ImGui::Button("開く..."))
            {
                std::filesystem::path chosen;
                if (ProceduralIO::OpenFileDialog(L"UNA Blueprint (*.unabp)\0*.unabp\0", chosen))
                {
                    OpenFile(chosen);
                }
            }
            ImGui::SameLine();
            if (ImGui::Button("新規作成..."))
            {
                std::filesystem::path chosen;
                std::string error;
                if (ProceduralIO::SaveFileDialog(L"UNA Blueprint (*.unabp)\0*.unabp\0", L"unabp", L"NewBlueprint.unabp",
                                                 chosen))
                {
                    if (CreateAsset(chosen, error))
                    {
                        OpenFile(chosen);
                    }
                    else
                    {
                        ImGuiManager::AddLog("%s", error.c_str());
                    }
                }
            }
        }
        else
        {
            HandleWindowShortcuts();
            DrawToolbar();
            const float spacing = ImGui::GetStyle().ItemSpacing.y;
            const float bottomHeight = s.ShowBottom && !s.Maximized ? 170.0f : 0.0f;
            const float mainHeight = (std::max)(160.0f, ImGui::GetContentRegionAvail().y - bottomHeight - (bottomHeight > 0 ? spacing : 0.0f));
            if (!s.Maximized)
            {
                ImGui::BeginChild("##UnaBlueprintMyBlueprint", ImVec2(250.0f, mainHeight),
                                  ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeX);
                DrawMyBlueprint();
                ImGui::EndChild();
                ImGui::SameLine();
            }
            const float detailsWidth = s.Maximized ? 0.0f : 320.0f;
            ImGui::BeginChild("##UnaBlueprintGraphArea",
                              ImVec2(s.Maximized ? 0.0f : ImGui::GetContentRegionAvail().x - detailsWidth - ImGui::GetStyle().ItemSpacing.x,
                                     mainHeight),
                              ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
            DrawTabs();
            if (BP::Graph* graph = ActiveGraph())
            {
                std::vector<std::string> crumbs = {PathToUtf8(s.Path.stem()), graph->Name};
                GraphUI::Breadcrumb(crumbs);
                DrawCanvas(*graph);
                if (!s.PendingCollapse.empty())
                {
                    CollapsePending(std::string(graph->Name));
                }
            }
            ImGui::EndChild();
            if (!s.Maximized)
            {
                ImGui::SameLine();
                ImGui::BeginChild("##UnaBlueprintDetails", ImVec2(0.0f, mainHeight), ImGuiChildFlags_Borders);
                DrawDetails();
                ImGui::EndChild();
            }
            if (bottomHeight > 0.0f)
            {
                DrawBottomPanel(bottomHeight);
            }
            CommitHistory();
        }
        DrawConfirmPopup();
    }
    ImGui::End();
}

bool UnaBlueprintWindow::AssignToEntity(uint32_t entity, const std::filesystem::path& path, std::string& outMessage)
{
    std::string code;
    if (!ScriptSystem::LoadSourceFromFile(path, code, outMessage))
    {
        return false; // グラフにエラーがあると割り当てない（エンティティを壊さない）
    }
    const auto before = ImGuiManager::CaptureEntity(entity);
    if (!ComponentManager::HasComponent<ScriptComponent>(entity))
    {
        ComponentManager::AddComponent(entity, ComponentType::SCRIPT);
    }
    auto& script = ComponentManager::GetComponentUnchecked<ScriptComponent>(entity);
    script.AssetPath = ImGuiManager::MakeRelativeAssetPath(path);
    script.SyncWithAsset = true;
    script.SourceCode = std::move(code);
    ScriptSystem::EnsureCompiled(entity, script, true);
    ImGuiManager::BeginUndoCapture(entity, before);
    outMessage = std::string("「") + ImGuiManager::GetEntityDisplayName(entity) + "」に割り当てました";
    return true;
}

const char* UnaBlueprintWindow::EntityDisplayName(uint32_t entity)
{
    return ImGuiManager::GetEntityDisplayName(entity);
}

bool UnaBlueprintWindow::HasFocus()
{
    return s.Focused;
}

bool UnaBlueprintWindow::CanQuit()
{
    if (!s.Loaded || !s.Dirty)
    {
        return true;
    }
    s.PendingQuit = true;
    s.ConfirmOpen = true;
    s.PendingFocusWindow = true;
    ImGuiManager::m_ShowUnaBlueprintWindow = true;
    return false;
}

void UnaBlueprintWindow::Shutdown()
{
    DestroyViews();
    s = State{};
}
