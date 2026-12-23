#include "pch.h"
#include "editorpreferences.h"
#include "../cachepaths.h"
#include "../cachefile.h"
#include "graphvisuals.h"
#include "graphui.h"
#include "editormenus.h"
#include "backgroundtasks.h"
#include <cstdarg>
#include <imgui_internal.h>
#include <limits>
#include <functional>
#include "neuralmaterial.h"
#include "materialgrapheditor.h"
#include "materialgraph.h"
#include "materialgraphcompiler.h"
#include "materialgraphshader.h"
#include "materialmanager.h"
#include "materialgraphpreview.h"
#include "materialgraphtextures.h"
#include "materialgraphevaluator.h"
#include "materialpreview.h"
#include "materialgraphbake.h"
#include "proceduralio.h"
#include "imguimanager.h"
#include "proceduralscene.h"
#include "cloud/cloudrenderer.h"
#include "materialgraphmath.h"
#include "assetthumbnailmanager.h"
#include "texturemanager.h"
#include "../../External/imgui-node-editor/imgui_node_editor.h"
#include <json/json.h>
#include <fstream>
#include <optional>
#include <future>
#include <chrono>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <tuple>

namespace
{
    namespace Nodes = ax::NodeEditor;
    using Kind = MaterialNodeKind;

    bool IsInterfaceNode(Kind kind)
    {
        return kind == Kind::Output || kind == Kind::FunctionInput || kind == Kind::FunctionOutput;
    }

    // 関数グラフの Function Input / Output（関数グラフ内では追加・削除できる）
    bool IsFunctionPort(Kind kind)
    {
        return kind == Kind::FunctionInput || kind == Kind::FunctionOutput;
    }

    // 削除できるか：Material Output は不可。Function Input / Output は関数グラフの中だけ
    bool IsDeletableNode(const MaterialGraph& graph, const MaterialGraphNode& node)
    {
        if (IsFunctionPort(node.Kind))
        {
            return graph.FunctionId != 0 && node.Reference == 0;
        }
        return !IsInterfaceNode(node.Kind);
    }

    bool DeleteGraphNode(MaterialGraph& graph, uint64_t id, std::string& error)
    {
        const auto* node = graph.FindNode(id);
        if (!node)
        {
            return false;
        }
        if (IsFunctionPort(node->Kind))
        {
            return graph.FunctionId != 0 && graph.RemoveFunctionPort(id, error);
        }
        return graph.RemoveNode(id);
    }

    const char* InputName(const MaterialGraphNode& node, size_t index)
    {
        if (node.Kind == Kind::FunctionCall)
        {
            return node.FunctionInputs[index].Name.c_str();
        }
        if (node.Kind == Kind::CustomHLSL)
        {
            return node.Custom.Inputs[index].c_str();
        }
        return MaterialGraph::Definition(node.Kind).Inputs[index].Name;
    }

    struct FrameInfo : MaterialGraphPinIndex
    {
        std::unordered_set<uint64_t> ConnectedPins;
        std::unordered_set<uint64_t> Selected;
        uint64_t Hovered = 0;
    };

    struct GraphDocument
    {
        MaterialGraph Graph;
        MaterialGraph SavedGraph;
        std::vector<MaterialGraph> Undo;
        std::vector<MaterialGraph> Redo;
        std::optional<MaterialGraph> PendingEdit;
        std::optional<MaterialGraph> PendingMove;
        ImVec2 ResizeStartMouse{};
        ImVec2 ResizeStartSize{};
        FrameInfo CanvasFrame;
        uint64_t CanvasSignature = ~0ull;
        const MaterialGraphNode* CanvasNodeStorage = nullptr;
        // 選択ノードに連なる上流 / 下流リンクのキャッシュ（トポロジまたは選択が変わったときだけ再構築する）
        uint64_t ChainLinksSignature = ~0ull;
        std::unordered_set<uint64_t> ChainLinksSelected;
        std::unordered_set<uint64_t> ChainLinks;
        ImVec2 CanvasVisibleMin{-1e9f, -1e9f};
        ImVec2 CanvasVisibleMax{1e9f, 1e9f};
        std::filesystem::path Path;
        std::filesystem::path RecoveryPath;
        Nodes::EditorContext* Context = nullptr;
        std::string Layout;
        std::string Error;
        std::string Status;
        bool Dirty = false;
        bool RecoveryDirty = false;
        bool LoadFailed = false;
        bool RestorePositions = true;
        int FramesUntilFit = 2;
        bool ValueChanged = false;
        uint64_t PendingValueNode = 0;
        char Search[128]{};
        char Rename[256]{};
        char ReplaceSearch[64]{};
        // 診断（警告 / エラー）とノードの負荷の目安。グラフの Revision が変わったら作り直す
        uint64_t DiagnosticRevision = ~0ull;
        std::string DiagnosticProgramError;
        std::unordered_map<uint64_t, std::vector<MaterialGraphDiagnostic>> Diagnostics;
        std::unordered_map<uint64_t, MaterialNodeCost> Costs;
        MaterialNodeCost TotalCost;
        int DiagnosticErrors = 0;
        int DiagnosticWarnings = 0;
        size_t DiagnosticCursor = 0; // ツールバーの「次の問題へ」
        ImVec2 ViewCenter{};          // キャンバス中央（キャンバス座標）
        std::optional<MaterialGraph> InstanceBase; // インスタンス：親のグラフ（上書き前）
        uint64_t InsertLinkHint = 0;  // ドラッグ中のノードを落とすと挿入される線（前フレーム）
        uint64_t DraggedNode = 0;
        bool AltExtracted = false;     // Alt ドラッグで抜き取り済み
        uint64_t ContextNode = 0;
        uint64_t ContextPin = 0; // 右クリックしたピン
        uint64_t OpenFunction = 0;
        std::vector<uint64_t> FoldingSelection;
        char FunctionName[256]{};
        uint64_t NavigateToNode = 0;
        std::vector<std::unique_ptr<GraphDocument>> FunctionTabs;
        std::vector<uint64_t> FunctionPath;
        uint64_t SyncedRevision = ~0ull;
        // 同期したときの関数本体のシリアライズ結果と、そのときのタブのグラフの内容署名（同期の比較を1回で済ませる）
        std::string SyncedSerialized;
        uint64_t SyncedContent = 0;
        bool SelectTab = false;
        bool TabOpen = true;
        GraphDocument* ActiveFunctionTab = nullptr;
        MaterialGraphProgram Program;
        MaterialGraphShader Shader;
        std::future<MaterialGraphShader> ShaderJob;
        uint64_t CompilingRevision = 0;
        std::vector<uint64_t> PendingSelection;
        ImVec2 AddPosition{};
        // プレビュー
        uint64_t SelectedNode = 0;
        // ノード整理 / コメント / 追加メニュー
        std::unordered_map<uint64_t, float> PinY; // ピン → キャンバス上の高さ（このフレーム）
        int PendingArrange = 0;
        uint64_t PendingConnectPin = 0;
        bool OpenAddMenu = false;
        uint64_t EditingComment = 0;
        uint64_t RenamingNode = 0;    // F2 で名前を編集中のノード（Named Reroute Usage は宣言を指す）
        bool OpenRenamePopup = false;
        char CommentBuffer[512]{};
        std::vector<uint64_t> NewGroups;
        // マテリアルアセットへの反映
        bool AutoApply = true;
        bool ApplyInitialized = false;
        uint64_t AppliedSignature = 0;
        double LastApplyTime = -1.0;  // 最後にマテリアルへ反映した時刻（ドラッグ中の反映を間引く）
        int SignatureFrame = -1;      // ContentSignature を計算したフレーム（1 フレームに 2 回呼ばれるため）
        uint64_t FrameSignature = 0;
        uint32_t ManagedSlots = 0;
        std::vector<std::string> ApplyNotes;
        // ピクセルごとの式 → エンジン用テクスチャのベイク
        MaterialGraphPreview::BakedTextures Baked;
        std::future<MaterialGraphBake::Result> BakeJob;
        uint64_t BakeJobSignature = 0;
        std::array<uint64_t, MaterialGraphBake::kSlotCount> BakeJobSlotSignatures{}; // 投入時のスロット署名
        uint32_t BakeJobMask = 0;                                                    // 投入したスロット
        uint64_t FailedBakeSignature = 0;
        // スロットごとのベイク署名（内容かアルファの扱いが変わったときだけ計算し直す）
        std::array<uint64_t, MaterialGraphBake::kSlotCount> SlotSignatures{};
        uint64_t SlotSignaturesKey = ~0ull;
        uint64_t LastContentSignature = 0;
        double LastContentChange = 0.0;
        uint32_t PendingBakeMask = 0;
        MaterialGraphPreview::AlphaSource PendingAlpha = MaterialGraphPreview::AlphaSource::BaseColor;
        bool BakeRequested = false;
        std::string BakeStatus;
        std::vector<std::string> BakeWarnings;
        // ライブ更新（Time を使う式を実行中に動かす）
        uint64_t LiveSignature = 0;
        // Convert To Texture の変換
        AssetHandle Material = 0;
        std::future<MaterialGraphBake::NodeResult> NodeJob;
        uint64_t NodeJobNode = 0;
        std::string NodeStatus;
        // Displacement Mapping に直接繋いだ式（Noise など）→ 16 ビット高さマップ
        bool PendingDisplacementBake = false;
        std::future<MaterialGraphBake::NodeResult> DisplacementJob;
        uint64_t DisplacementJobSignature = 0;
        uint64_t FailedDisplacementSignature = 0;
        std::string DisplacementStatus;
        bool SolidTerrainRequested = false;
        bool SplatExportRequested = false;
        bool SplatPreviewOnly = false;
        bool OpaqueSplats = false;
        int FieldQuality = 2;
        int SplatResolution = 48;
        MaterialGraphGpu::FieldMetrics LastFieldMetrics;
        uint64_t SplatRevision = 0;
        MaterialGraphGpu::Texels SplatPreview;
        std::future<MaterialGraphBake::NodeResult> SolidTerrainJob;
        std::string SolidTerrainStatus;
        int SolidTerrainResolution = 256;
        float SolidTerrainSize = 10.0f;
        float FieldProbe[3]{};
        float FieldStep = 0.01f;
        float SolidTerrainHeight = 2.5f;
        float SolidTerrainBaseDepth = 0.5f;
        bool CloudApplyRequested = false;
        std::future<MaterialGraphBake::CloudVolumeResult> CloudJob;
        std::string CloudJobLabel;
        std::string CloudStatus;
        int CloudResolution = 1; // 0 = 64^3, 1 = 128^3
        int CloudChannel = static_cast<int>(MaterialGraphBake::CloudVolumeChannel::Auto);
        int CloudSampling = static_cast<int>(MaterialGraphBake::CloudVolumeSampling::Auto);
        float CloudScale = 1.0f;

        ~GraphDocument()
        {
            if (CloudJob.valid())
            {
                CloudJob.wait();
            }
            if (SolidTerrainJob.valid())
            {
                SolidTerrainJob.wait();
            }
            if (NodeJob.valid())
            {
                NodeJob.wait();
            }
            if (DisplacementJob.valid())
            {
                DisplacementJob.wait();
            }
            if (BakeJob.valid())
            {
                BakeJob.wait(); // ワーカーはグラフのコピーで動くので、待つだけでよい
            }
            MaterialGraphPreview::Forget(Graph);
            if (Context)
            {
                Nodes::DestroyEditor(Context);
            }
        }
    };

    std::unordered_map<AssetHandle, std::unique_ptr<GraphDocument>> documents;
    AssetHandle focusedMaterial = 0;
    std::vector<MaterialGraphNode> copiedNodes;
    std::vector<MaterialGraphLink> copiedLinks;
    std::unordered_map<uint64_t, MaterialGraph> copiedFunctions;
    const Nodes::EditorContext* clipboardContext = nullptr;
    double nextRecoverySave = 0;
    bool showNodePreviews = true; // ノードプレビューの表示（ツールバーで切り替え）
    bool showMinimap = true;      // キャンバス右下のミニマップ
    bool graphMaximized = false;  // グラフ以外のパネル（左のプレビュー / 右の詳細 / 関数ライブラリ）を隠す
    bool showDetailsPanel = true; // 右の詳細パネル（選択ノード / マテリアル設定）
    bool showDiagnosticsList = false; // グラフの下の「エラー / 警告」一覧
    bool showAllOutputPins = false;   // Material Output の、使っていない詳細ピンも表示する

    bool IsDetailsPanelVisible()
    {
        return showDetailsPanel && !graphMaximized;
    }

    void CreateCanvasContext(GraphDocument& document)
    {
        Nodes::Config config;
        config.SettingsFile = nullptr;
        config.UserPointer = &document;
        config.SaveSettings = [](const char* data, size_t size, Nodes::SaveReasonFlags, void* user) {
            auto& target = *static_cast<GraphDocument*>(user);
            target.Layout.assign(data, size);
            target.RecoveryDirty = true;
            return true;
        };
        config.LoadSettings = [](char* data, void* user) {
            const auto& layout = static_cast<GraphDocument*>(user)->Layout;
            if (data)
            {
                memcpy(data, layout.data(), layout.size());
            }
            return layout.size();
        };
        config.CanvasSizeMode = Nodes::CanvasSizeMode::CenterOnly;
        document.Context = Nodes::CreateEditor(&config);
        document.FramesUntilFit = document.Layout.empty() ? 2 : 0;
    }

    // ツールバーの部品は Niagara と共有する（graphui.h）
    using GraphUI::ContinueToolbar;
    using GraphUI::ToolbarDivider;
    using GraphUI::ToolbarToggle;

    void AppendHistory(GraphDocument& document, const MaterialGraph& before)
    {
        if (document.Undo.size() >= 64)
        {
            document.Undo.erase(document.Undo.begin());
        }
        document.Undo.push_back(before);
        document.Redo.clear();
        document.Dirty = true;
        document.RecoveryDirty = true;
    }

    void FinishValueEdit(GraphDocument& document)
    {
        if (!document.PendingEdit)
        {
            return;
        }
        auto before = std::move(*document.PendingEdit);
        document.PendingEdit.reset();
        document.PendingValueNode = 0;
        const bool changed = document.ValueChanged;
        document.ValueChanged = false;
        if (changed)
        {
            AppendHistory(document, before);
        }
    }

    void FinishMove(GraphDocument& document)
    {
        if (!document.PendingMove)
        {
            return;
        }
        auto before = std::move(*document.PendingMove);
        document.PendingMove.reset();
        AppendHistory(document, before);
    }

    void FinishEdits(GraphDocument& document)
    {
        FinishValueEdit(document);
        FinishMove(document);
    }

    void PushHistory(GraphDocument& document, const MaterialGraph& before)
    {
        FinishEdits(document);
        AppendHistory(document, before);
    }

    bool WriteDocument(GraphDocument& document, const std::filesystem::path& path)
    {
        if (!document.Graph.Validate(document.Error))
        {
            return false;
        }
        Json::Value value;
        Json::CharReaderBuilder reader;
        std::istringstream graph(document.Graph.Serialize());
        if (!Json::parseFromStream(reader, graph, &value, &document.Error))
        {
            return false;
        }
        value["editor"] = document.Layout;
        Json::StreamWriterBuilder writer;
        writer["indentation"] = "  ";
        std::error_code error;
        std::filesystem::create_directories(path.parent_path(), error);
        if (error)
        {
            document.Error = error.message();
            return false;
        }
        const std::string contents = Json::writeString(writer, value);
        if (path == document.RecoveryPath)
        {
            if (!CacheFile::Store(path, contents))
            {
                document.Error = "グラフの復旧キャッシュを保存できませんでした。";
                return false;
            }
            return true;
        }
        return WriteAssetFile(path, contents, document.Error);
    }

    bool ReadDocument(const std::filesystem::path& path, MaterialGraph& graph, std::string& layout, std::string& error)
    {
        std::vector<char> bytes;
        if (!CacheFile::Load(path, bytes, 64 * 1024 * 1024))
        {
            error = "グラフを読み込めませんでした。";
            return false;
        }
        const std::string contents(bytes.begin(), bytes.end());
        if (!MaterialGraph::Deserialize(contents, graph, error))
        {
            return false;
        }
        std::istringstream input(contents);
        Json::Value value;
        Json::CharReaderBuilder reader;
        if (!Json::parseFromStream(reader, input, &value, &error))
        {
            return false;
        }
        if (value["editor"].isString())
        {
            layout = value["editor"].asString();
        }
        return true;
    }

    bool RebuildInstance(GraphDocument& document);

    GraphDocument& Document(AssetHandle material)
    {
        auto& slot = documents[material];
        if (slot)
        {
            return *slot;
        }
        slot = std::make_unique<GraphDocument>();
        auto& document = *slot;
        document.Material = material;
        document.Path = MaterialManager::Registry().Resolve(material);
        document.Path += ".graph.json";
        document.RecoveryPath = CachePaths::Directory("MaterialGraphs") / (std::to_string(material) + ".recovery.json");
        document.Graph = MaterialGraph::FromMaterial(MaterialManager::GetRuntime(material).Editing);
        std::error_code error;
        if (std::filesystem::exists(document.Path, error))
        {
            document.LoadFailed = !ReadDocument(document.Path, document.Graph, document.Layout, document.Error);
        }
        // 旧グラフ（マテリアルモード未設定）：マテリアルの値からモードを決める（ピンの有効 / 無効に使う）
        const auto& asset = MaterialManager::GetRuntime(material).Editing;
        const auto migrateMode = [&](MaterialGraph& graph) {
            if (graph.Settings.Mode >= 0)
            {
                return;
            }
            MaterialGraphMode mode = MaterialGraph::ModeFromMaterial(asset);
            if (graph.Settings.Surface == 0)
            {
                mode = MaterialGraphMode::Opaque;
            }
            else if (graph.Settings.Surface == 1)
            {
                mode = MaterialGraphMode::Masked;
            }
            else if (graph.Settings.Surface == 2 && mode != MaterialGraphMode::Glass)
            {
                mode = MaterialGraphMode::Translucent;
            }
            graph.Settings.Mode = static_cast<int>(mode);
        };
        if (!document.LoadFailed)
        {
            migrateMode(document.Graph);
        }
        document.SavedGraph = document.Graph;
        if (!document.LoadFailed && std::filesystem::exists(document.RecoveryPath, error))
        {
            MaterialGraph recovered;
            std::string recoveredLayout;
            if (ReadDocument(document.RecoveryPath, recovered, recoveredLayout, document.Error))
            {
                migrateMode(recovered);
                document.Graph = std::move(recovered);
                document.Layout = std::move(recoveredLayout);
                document.Dirty = document.Graph.Serialize() != document.SavedGraph.Serialize();
                document.Status = "前回の未保存グラフを復元しました。";
            }
        }
        if (!document.LoadFailed && document.Graph.InstanceParent)
        {
            // インスタンス：親の最新の保存状態に上書きを当て直す
            const bool dirty = document.Dirty;
            const auto saved = document.Graph.Serialize();
            RebuildInstance(document);
            document.Dirty = dirty || document.Graph.Serialize() != saved;
        }
        CreateCanvasContext(document);
        return document;
    }

    void RestorePositions(GraphDocument& document)
    {
        for (const auto& node : document.Graph.Nodes)
        {
            Nodes::SetNodePosition(Nodes::NodeId(node.Id), ImVec2(node.Position[0], node.Position[1]));
            if (node.Kind == Kind::Group && document.Layout.empty())
            {
                Nodes::SetGroupSize(Nodes::NodeId(node.Id), ImVec2(node.GroupSize[0], node.GroupSize[1]));
            }
        }
        document.RestorePositions = false;
    }

    void TrackValueEdit(GraphDocument& document, MaterialGraphNode& node, const std::array<float, 4>& before,
                        bool changed)
    {
        if (ImGui::IsItemActivated())
        {
            FinishValueEdit(document);
            document.PendingEdit = document.Graph;
            document.PendingEdit->FindNode(node.Id)->Value = before;
            document.PendingValueNode = node.Id;
            document.ValueChanged = false;
        }
        if (changed)
        {
            // Some pop-up widgets report activation on their child rather than the enclosing item.
            if (!document.PendingEdit)
            {
                document.PendingEdit = document.Graph;
                document.PendingEdit->FindNode(node.Id)->Value = before;
                document.PendingValueNode = node.Id;
            }
            document.ValueChanged = true;
            document.Dirty = true;
            document.RecoveryDirty = true;
            ++document.Graph.ParameterRevision;
        }
        if (document.PendingEdit && document.PendingValueNode == node.Id &&
            (ImGui::IsItemDeactivatedAfterEdit() ||
             (!ImGui::IsAnyItemActive() && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId))))
        {
            FinishValueEdit(document);
        }
    }

    // ============================================================ 見た目（UE のマテリアルエディター風）
    using GraphVisuals::Category;
    using GraphVisuals::TypeColor;
    using GraphVisuals::TypeName;
    using GraphVisuals::ComponentName;
    using GraphVisuals::ComponentColor;

    // 成分（X / Y / Z / W）の入力欄：枠は他の欄と同じ落ち着いた色にし、左端の細い色の印だけで成分を示す。
    // Push と Pop の間に欄を 1 つだけ置く（Pop で直前の欄に印を描く）
    size_t g_ComponentField = 0;

    void PushComponentFieldStyle(size_t component)
    {
        g_ComponentField = component;
    }

    void PopComponentFieldStyle()
    {
        const ImVec2 min = ImGui::GetItemRectMin();
        const ImVec2 max = ImGui::GetItemRectMax();
        ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(min.x, min.y + 1.0f), ImVec2(min.x + 2.5f, max.y - 1.0f),
                                                  ImGui::ColorConvertFloat4ToU32(ComponentColor(g_ComponentField)), 1.0f);
    }

    float NodeWidth(const MaterialGraphNode& node)
    {
        if (node.Width > 0.0f)
        {
            return std::clamp(node.Width, 96.0f, 512.0f);
        }
        if (node.Kind == Kind::ComponentMask || node.Kind == Kind::VectorParameter || node.Kind == Kind::Vector2Parameter ||
            (MaterialGraph::IsComponentConstant(node.Kind) && node.Kind != Kind::Constant))
        {
            return 176.0f;
        }
        return node.Kind == Kind::Output ? 168.0f : 128.0f;
    }

    ImVec4 CommentColor(const MaterialGraphNode& node)
    {
        const bool unset = node.Value[0] == 0.0f && node.Value[1] == 0.0f && node.Value[2] == 0.0f;
        return unset ? ImVec4(0.30f, 0.42f, 0.60f, 1.0f) : ImVec4(node.Value[0], node.Value[1], node.Value[2], 1.0f);
    }

    // 1 フレーム分の描画情報（接続状態・型・強調）
    FrameInfo BuildFrameInfo(const MaterialGraph& graph)
    {
        FrameInfo info{graph.BuildPinIndex(), {}, {}};
        if (!graph.Links.empty())
        {
            info.ConnectedPins.reserve(graph.Links.size() * 2);
        }
        for (const auto& link : graph.Links)
        {
            info.ConnectedPins.insert(link.SourcePin);
            info.ConnectedPins.insert(link.TargetPin);
        }
        return info;
    }

    void UpdateFrameSelection(FrameInfo& info)
    {
        info.Selected.clear();
        const int selectedCount = Nodes::GetSelectedObjectCount();
        if (selectedCount > 0)
        {
            std::vector<Nodes::NodeId> selected(static_cast<size_t>(selectedCount));
            const int count = Nodes::GetSelectedNodes(selected.data(), selectedCount);
            for (int i = 0; i < count; ++i)
            {
                info.Selected.insert(static_cast<uint64_t>(selected[i].Get()));
            }
        }
        info.Hovered = static_cast<uint64_t>(Nodes::GetHoveredNode().Get());
    }

    // UE と同じ：未接続は中抜きの円、接続済みは塗りつぶしの円
    using GraphVisuals::PinIcon;
    using GraphVisuals::PinIconWidth;

    ImU32 PinColor(MaterialGraphType type)
    {
        switch (type)
        {
            case MaterialGraphType::MaterialAttributes:
            case MaterialGraphType::TextureObject:
            case MaterialGraphType::Shading:
                return TypeColor(type);
            default:
                return IM_COL32(226, 226, 226, 255);
        }
    }

    float PinCenterY()
    {
        return (ImGui::GetItemRectMin().y + ImGui::GetItemRectMax().y) * 0.5f;
    }

    void ValidateAfterEdit(GraphDocument& document, MaterialGraphNode& node, const std::array<float, 4>& before)
    {
        std::string error;
        if (!document.Graph.Validate(error))
        {
            node.Value = before; // 接続と矛盾する変更（成分数など）は取り消す
            document.Error = "変更できません: " + error;
        }
        else
        {
            ++document.Graph.Revision;
        }
    }

    std::string SlotList(uint32_t mask)
    {
        std::string text;
        for (size_t slot = 0; slot < MaterialGraphBake::kSlotCount; ++slot)
        {
            if (mask & (1u << slot))
            {
                text += (text.empty() ? "" : ", ") + std::string(MaterialGraphBake::SlotName(static_cast<MaterialTextureSlot>(slot)));
            }
        }
        return text;
    }

    // グラフ設定の編集を 1 回の Undo にまとめる（ドラッグ中は確定しない）
    constexpr uint64_t kSettingsEditNode = ~0ull;

    void TrackSettingsEdit(GraphDocument& document, const MaterialGraphSettings& before, bool changed)
    {
        if (ImGui::IsItemActivated())
        {
            FinishValueEdit(document);
            document.PendingEdit = document.Graph;
            document.PendingEdit->Settings = before;
            document.PendingValueNode = kSettingsEditNode;
            document.ValueChanged = false;
        }
        if (changed)
        {
            if (!document.PendingEdit || document.PendingValueNode != kSettingsEditNode)
            {
                FinishValueEdit(document);
                document.PendingEdit = document.Graph;
                document.PendingEdit->Settings = before;
                document.PendingValueNode = kSettingsEditNode;
            }
            document.ValueChanged = true;
            document.Dirty = true;
            document.RecoveryDirty = true;
            ++document.Graph.Revision;
        }
        if (document.PendingEdit && document.PendingValueNode == kSettingsEditNode &&
            (ImGui::IsItemDeactivatedAfterEdit() ||
             (!ImGui::IsAnyItemActive() && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId))))
        {
            FinishValueEdit(document);
        }
    }

    // UE のマテリアル Details に相当する設定（グラフに保存。「マテリアルの設定」はアセット側の値を使う）
    const MaterialGraphLink* TerrainOutputLink(const MaterialGraph& graph, MaterialOutputPin outputPin)
    {
        const size_t pin = static_cast<size_t>(outputPin);
        for (const auto& node : graph.Nodes)
        {
            if (node.Kind == Kind::Output && pin < node.InputPins.size())
            {
                return graph.InputLink(node.InputPins[pin]);
            }
        }
        return nullptr;
    }

    // Material Domain / マテリアルモード / 両面 / シェーディングモデル / 影 / マスクのしきい値
    void DrawGraphSettings(GraphDocument& document, AssetHandle material)
    {
        auto& settings = document.Graph.Settings;
        const float width = ImGui::GetContentRegionAvail().x * 0.55f;
        // ---- Material Domain（UE と同じ）。Post Process は画面全体のポストプロセスになる
        {
            static const char* domains[] = {"Surface", "Post Process", "Field"};
            const MaterialGraphSettings before = settings;
            int domain = std::clamp(settings.Domain, 0, static_cast<int>(MaterialGraphDomain::Count) - 1);
            bool changed = false;
            ImGui::SetNextItemWidth(width);
            if (ImGui::BeginCombo("Material Domain", domains[domain]))
            {
                for (int i = 0; i < static_cast<int>(MaterialGraphDomain::Count); ++i)
                {
                    if (ImGui::Selectable(domains[i], i == domain) && i != domain)
                    {
                        settings.Domain = i;
                        changed = true;
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::SetItemTooltip("Field：Density（正が内部）または Signed Distance（負が内部）のゼロ面をソリッド化\n"
                                  "Surface：メッシュの表面\n"
                                  "Post Process：画面全体のポストプロセス。Material Output の Emissive Color が最終色になり、\n"
                                  "Scene Texture ノードで画面を読みます。カメラの「ポストマテリアル」にドロップして使います");
            TrackSettingsEdit(document, before, changed);
        }
        if (settings.IsPostProcess())
        {
            {
                static const char* locations[] = {"Before Tonemapping", "After Tonemapping"};
                const MaterialGraphSettings before = settings;
                int location = std::clamp(settings.BlendableLocation, 0,
                                          static_cast<int>(MaterialBlendableLocation::Count) - 1);
                bool changed = false;
                ImGui::SetNextItemWidth(width);
                if (ImGui::BeginCombo("Blendable Location", locations[location]))
                {
                    for (int i = 0; i < static_cast<int>(MaterialBlendableLocation::Count); ++i)
                    {
                        if (ImGui::Selectable(locations[i], i == location) && i != location)
                        {
                            settings.BlendableLocation = i;
                            changed = true;
                        }
                    }
                    ImGui::EndCombo();
                }
                ImGui::SetItemTooltip("Before Tonemapping：線形 HDR のシーンを読み、出力をエンジンが露出・トーンマップします\n"
                                      "After Tonemapping：トーンマップ済みの色を読み、出力をそのまま表示します");
                TrackSettingsEdit(document, before, changed);
            }
            {
                const MaterialGraphSettings before = settings;
                const bool changed = ImGui::Checkbox("レンズ効果", &settings.PostLensEffects);
                ImGui::SetItemTooltip("エンジンのビネット / フィルムグレイン / 色収差（PostProcessInput0）を掛けます");
                TrackSettingsEdit(document, before, changed);
            }
            ImGui::TextDisabled("Scalar Parameter の Intensity / BloomThreshold / BloomSoftKnee / BloomRadius は\n"
                                "カメラの PostProcess 設定の値で上書きされます");
            return; // 表面用の設定（Blend Mode / Shading Model / ベイクなど）は使わない
        }
        // ---- マテリアルモード（UE の Blend Mode に相当）。Material Output の使えるピンが変わる
        {
            static const char* modes[] = {"Opaque（不透明）", "Masked（切り抜き）", "Translucent（半透明）",
                                          "Glass（屈折・透過）"};
            static const char* tooltips[] = {
                "不透明。Opacity / Opacity Mask / 屈折系のピンは使えません",
                "アルファで切り抜き。Opacity Mask と Opacity Mask Clip を使います",
                "半透明。Opacity を使います（POM は使えません）",
                "ガラス。IOR / Transmission / Transmission Roughness / Thickness / Absorption を使います"};
            const MaterialGraphSettings before = settings;
            const int current = settings.Mode;
            ImGui::SetNextItemWidth(width);
            bool changed = false;
            if (ImGui::BeginCombo("マテリアルモード", current >= 0 && current <= 3 ? modes[current] : "（未設定：すべてのピン）"))
            {
                for (int i = 0; i < 4; ++i)
                {
                    if (ImGui::Selectable(modes[i], i == current))
                    {
                        if (i != current)
                        {
                            document.Graph.SetMode(static_cast<MaterialGraphMode>(i));
                            if (i == static_cast<int>(MaterialGraphMode::Masked) && settings.AlphaCutoff < 0.0f)
                            {
                                settings.AlphaCutoff = 0.3333f;
                            }
                            changed = true;
                        }
                    }
                    ImGui::SetItemTooltip("%s", tooltips[i]);
                }
                ImGui::EndCombo();
            }
            ImGui::SetItemTooltip("UE の Blend Mode と同じく、モードに合わない Material Output のピンは灰色になり接続できません。\n"
                                  "既存の接続は残り、モードを戻すと再び有効になります。");
            TrackSettingsEdit(document, before, changed);
        }
        const auto combo = [&](const char* label, int& value, const char* const* names, int count, const char* tooltip) {
            const MaterialGraphSettings before = settings;
            int index = value + 1; // 0 = マテリアルの設定
            ImGui::SetNextItemWidth(width);
            bool changed = false;
            if (ImGui::BeginCombo(label, index >= 0 && index <= count ? names[index] : names[0]))
            {
                for (int i = 0; i <= count; ++i)
                {
                    if (ImGui::Selectable(names[i], i == index))
                    {
                        changed = i != index;
                        value = i - 1;
                    }
                }
                ImGui::EndCombo();
            }
            if (tooltip)
            {
                ImGui::SetItemTooltip("%s", tooltip);
            }
            TrackSettingsEdit(document, before, changed);
        };
        static const char* surfaces[] = {"マテリアルの設定", "Opaque", "Masked", "Translucent"};
        static const char* culls[] = {"マテリアルの設定", "片面（Back）", "両面（Two Sided）", "Front"};
        static const char* models[] = {"マテリアルの設定", "Default Lit", "Clear Coat", "Cloth", "Subsurface (Skin)", "Hair",
                                       "Anisotropic", "Thin Film (IOR 1.33)", "Thin Film (IOR 2.00)"};
        static const char* shadows[] = {"マテリアルの設定", "None", "Opaque", "Alpha Test", "Transmittance", "Auto"};
        if (settings.Mode < 0)
        {
            // 旧グラフ（マテリアルモード未設定）だけ、従来の Blend Mode を直接選べる
            combo("Blend Mode", settings.Surface, surfaces, 3, "Opacity / Opacity Mask を繋ぐと自動で Translucent / Masked になります");
        }
        combo("Two Sided", settings.Cull, culls, 3, nullptr);
        combo("Shading Model", settings.ShadingModel, models, MaterialAssetData::MaxShadingModel + 1,
              "Thin Film: Shading Model Strength に膜厚 / 775 nm を指定（25 nm 刻み、0 で無効）。\n"
              "例: 0.516 = 400 nm。透過用の IOR / Thickness ピンとは別設定です。");
        combo("Shadow", settings.ShadowMode, shadows, 5, nullptr);
        {
            const MaterialGraphSettings before = settings;
            bool useClip = settings.AlphaCutoff >= 0.0f;
            bool changed = ImGui::Checkbox("##UseClip", &useClip);
            if (changed)
            {
                settings.AlphaCutoff = useClip ? 0.3333f : -1.0f;
            }
            TrackSettingsEdit(document, before, changed);
            ImGui::SameLine();
            ImGui::BeginDisabled(!useClip);
            float clip = useClip ? settings.AlphaCutoff : 0.3333f;
            ImGui::SetNextItemWidth(width - ImGui::GetFrameHeight() - ImGui::GetStyle().ItemSpacing.x);
            changed = ImGui::SliderFloat("Opacity Mask Clip", &clip, 0.0f, 1.0f, "%.4f");
            if (changed && useClip)
            {
                settings.AlphaCutoff = clip;
            }
            TrackSettingsEdit(document, before, changed && useClip);
            ImGui::EndDisabled();
        }
    }

    // 描画時評価（GPU）/ テクスチャベイク / ライブ更新。左パネルで、セクションごとに開閉する
    void DrawFieldProbe(GraphDocument& document)
    {
        using Pin = MaterialOutputPin;
        if (!document.Graph.Settings.IsField() ||
            !EditorPreferences::SectionHeader("Field Sample", ImGuiTreeNodeFlags_DefaultOpen))
            return;

        ImGui::DragFloat3("Position", document.FieldProbe, 0.01f);
        ImGui::DragFloat("Step", &document.FieldStep, 0.001f, 0.0001f, 10.0f, "%.4f", ImGuiSliderFlags_AlwaysClamp);
        MaterialGraph graph;
        std::string error;
        if (!document.Graph.Expand(graph, error))
        {
            ImGui::TextWrapped("%s", error.c_str());
            return;
        }
        const auto* density = TerrainOutputLink(graph, Pin::Density);
        const auto* distance = TerrainOutputLink(graph, Pin::SignedDistance);
        if (bool(density) == bool(distance))
        {
            ImGui::TextWrapped("Connect exactly one of Density or Signed Distance.");
            return;
        }
        const auto* output = graph.FindPinNode((density ? density : distance)->TargetPin);
        if (!output)
            return;
        for (const auto pin : {Pin::Density, Pin::SignedDistance, Pin::FieldGradient, Pin::MaterialId})
        {
            const auto* source = MaterialGraphEval::ResolveSource(graph, *output, static_cast<size_t>(pin));
            if (source && graph.UsesCustomHlsl(source->Id))
            {
                ImGui::TextWrapped("CPU field sampling cannot evaluate CustomHLSL.");
                return;
            }
        }
        MaterialGraphEval::Topology topology;
        MaterialGraphEval::BuildTopology(graph, topology);
        MaterialGraphEval::Evaluator evaluator(graph, topology,
            [](AssetHandle texture, float u, float v, bool raw, float out[4]) {
                return MaterialGraphTextures::Sample(texture, u, v, raw, out);
            });
        const auto sample = [&](int axis, float offset) {
            MaterialGraphEval::Context context;
            context.Time = graph.Settings.BakeTime;
            context.Normal[1] = 1;
            context.Normal[2] = 0;
            for (int i = 0; i < 3; ++i)
                context.Position[i] = document.FieldProbe[i] + (axis == i ? offset : 0.0f);
            context.UV[0] = context.Position[0] / document.SolidTerrainSize + 0.5f;
            context.UV[1] = context.Position[2] / document.SolidTerrainSize + 0.5f;
            evaluator.Reset(context);
            return evaluator.Input(*output, static_cast<size_t>(density ? Pin::Density : Pin::SignedDistance)).V[0];
        };
        const float center = sample(-1, 0);
        const float id = evaluator.Input(*output, static_cast<size_t>(Pin::MaterialId)).V[0];
        auto gradient = evaluator.Input(*output, static_cast<size_t>(Pin::FieldGradient));
        if (!TerrainOutputLink(graph, Pin::FieldGradient))
        {
            const float h = document.FieldStep;
            for (int i = 0; i < 3; ++i)
            {
                const float positive = sample(i, h);
                const float negative = sample(i, -h);
                gradient.V[i] = (positive - negative) / (2 * h);
            }
        }
        ImGui::Text("%s %.5g", density ? "Density" : "Signed Distance", center);
        ImGui::Text("Gradient (%.3g, %.3g, %.3g)", gradient.V[0], gradient.V[1], gradient.V[2]);
        ImGui::Text("Material ID %.0f", id);
        ImGui::BeginDisabled(document.SolidTerrainJob.valid() || document.SolidTerrainRequested);
        if (ImGui::Combo("Splat quality", &document.FieldQuality, "Low\0Medium\0High\0Ultra\0Custom\0"))
        {
            constexpr int quality[] = {16, 32, 48, 64};
            if (document.FieldQuality < 4)
                document.SplatResolution = quality[document.FieldQuality];
        }
        if (document.FieldQuality == 4)
            ImGui::SliderInt("XZ cells", &document.SplatResolution, 16, 64, "%d", ImGuiSliderFlags_AlwaysClamp);
        if (ImGui::Button("Preview GPU Splats"))
        {
            document.SolidTerrainRequested = true;
            document.SplatExportRequested = true;
            document.SplatPreviewOnly = true;
        }
        ImGui::EndDisabled();
        if (!document.SolidTerrainStatus.empty())
            ImGui::TextWrapped("%s", document.SolidTerrainStatus.c_str());
        if (document.LastFieldMetrics.DispatchMs >= 0)
            ImGui::Text("Dispatch %.3f ms | UAV %.2f MiB", document.LastFieldMetrics.DispatchMs,
                        document.LastFieldMetrics.OutputBytes / 1048576.0);
        if (!document.SplatPreview.empty())
        {
            ImGui::Checkbox("Opaque discs", &document.OpaqueSplats);
            MaterialGraphGpu::PreviewRequest preview;
            preview.Owner = &document.Graph;
            preview.Node = UINT64_MAX;
            preview.Program = &document.SplatPreview;
            preview.ProgramHash = document.SplatRevision;
            preview.PreviewMode = MaterialGraphGpu::Mode::SplatPreview;
            preview.Resolution = 96;
            preview.Flags = static_cast<uint32_t>(document.SplatPreview.size());
            preview.OutputPins = document.OpaqueSplats ? 1u : 0u;
            MaterialGraphGpu::PreviewImage image;
            if (MaterialGraphGpu::RequestPreview(preview, image) && image.Ready)
            {
                const float size = std::min(ImGui::GetContentRegionAvail().x, 224.0f);
                ImGui::Image(static_cast<ImTextureID>(image.TextureId), ImVec2(size, size),
                             ImVec2(image.U0, image.V0), ImVec2(image.U1, image.V1));
                ImGui::SetItemTooltip("Last GPU extraction. %u samples shown. Refresh after graph edits.", preview.Flags);
            }
        }
    }

    void DrawEvaluationSettings(GraphDocument& document, AssetHandle material)
    {
        auto& settings = document.Graph.Settings;
        const float width = ImGui::GetContentRegionAvail().x * 0.55f;
        DrawFieldProbe(document);
        if (EditorPreferences::SectionHeader("描画時評価（GPU）", ImGuiTreeNodeFlags_DefaultOpen))
        {
            {
                const MaterialGraphSettings before = settings;
                bool changed = ImGui::Checkbox("描画時に評価する", &settings.RuntimeEvaluation);
                ImGui::SetItemTooltip("グラフをエンジンのシェーダーで画素ごとに評価します（UE と同じ）。\n"
                                      "3D 位置で計算するので、ソリッドテクスチャ / ノイズに UV の継ぎ目や伸びが出ません。\n"
                                      "値を変えてもシェーダーの再コンパイルは不要です。\n"
                                      "オフ、または対応外のノードがあるときは、ベイクしたテクスチャを使います。");
                static const char* spaces[] = {"オブジェクト空間", "ワールド空間"};
                int space = std::clamp(settings.SolidSpace, 0, 1);
                ImGui::SetNextItemWidth(width);
                if (ImGui::BeginCombo("ソリッドの座標", spaces[space]))
                {
                    for (int i = 0; i < 2; ++i)
                    {
                        if (ImGui::Selectable(spaces[i], i == space) && i != space)
                        {
                            settings.SolidSpace = i;
                            changed = true;
                        }
                    }
                    ImGui::EndCombo();
                }
                ImGui::SetItemTooltip("Solid / Noise / Convert To Solid / Triplanar の Position が未接続のときの座標。\n"
                                      "オブジェクト空間：動かしても模様が付いてくる（既定）\n"
                                      "ワールド空間：複数のオブジェクトで模様がつながる（動かすと模様が流れる）");
                TrackSettingsEdit(document, before, changed);
            }
            if (const auto* runtime = MaterialManager::FindRuntime(material))
            {
                if (runtime->GraphActive)
                {
                    ImGui::TextColored(ImVec4(0.45f, 0.82f, 0.50f, 1.0f), "● GPU で評価中（命令 %d / レジスタ %d%s）",
                                       runtime->GraphInstructions, runtime->GraphRegisters,
                                       runtime->GraphUsesTime ? " / Time" : "");
                }
                else if (!runtime->GraphStatus.empty())
                {
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.98f, 0.72f, 0.20f, 1.0f));
                    ImGui::TextWrapped("ベイクを使用：%s", runtime->GraphStatus.c_str());
                    ImGui::PopStyleColor();
                }
            }
            if (ImGui::Button("マテリアルの値からグラフを再生成"))
            {
                ImGui::OpenPopup("RegenerateGraph");
            }
            ImGui::SetItemTooltip("マテリアルアセットの現在の値（色 / テクスチャ / POM / ガラスの屈折・透過 / モード）から\n"
                                  "グラフを作り直します（元に戻す: Ctrl+Z）");
            if (ImGui::BeginPopup("RegenerateGraph"))
            {
                ImGui::TextUnformatted("今のグラフを、マテリアルの値から作り直しますか？");
                if (ImGui::Button("再生成"))
                {
                    const MaterialGraph before = document.Graph;
                    MaterialGraph regenerated = MaterialGraph::FromMaterial(MaterialManager::GetRuntime(material).Editing);
                    regenerated.Settings.BakeResolution = before.Settings.BakeResolution;
                    regenerated.Settings.BakeTime = before.Settings.BakeTime;
                    regenerated.Settings.AutoBake = before.Settings.AutoBake;
                    PushHistory(document, before);
                    document.Graph = std::move(regenerated);
                    ++document.Graph.Revision;
                    document.Dirty = true;
                    document.RecoveryDirty = true;
                    document.RestorePositions = true;
                    document.FramesUntilFit = 2;
                    document.Status = "マテリアルの値からグラフを再生成しました。";
                    ImGui::CloseCurrentPopup();
                }
                ImGui::SameLine();
                if (ImGui::Button("キャンセル"))
                {
                    ImGui::CloseCurrentPopup();
                }
                ImGui::EndPopup();
            }
        }
        if (EditorPreferences::SectionHeader("テクスチャベイク（エンジン反映）"))
        {
            {
                // 4096 はディスプレイスメント（地形）向け。16 ビットで 32MB + ミップ、ベイクにも時間がかかる
                static const int resolutions[] = {128, 256, 512, 1024, 2048, 4096};
                static const char* resolutionNames[] = {"128", "256", "512", "1024", "2048", "4096"};
                int current = 2;
                for (int i = 0; i < 6; ++i)
                {
                    if (resolutions[i] == settings.BakeResolution)
                    {
                        current = i;
                    }
                }
                const MaterialGraphSettings before = settings;
                ImGui::SetNextItemWidth(width);
                bool changed = false;
                if (ImGui::BeginCombo("解像度", resolutionNames[current]))
                {
                    for (int i = 0; i < 6; ++i)
                    {
                        if (ImGui::Selectable(resolutionNames[i], i == current))
                        {
                            changed = i != current;
                            settings.BakeResolution = resolutions[i];
                        }
                    }
                    ImGui::EndCombo();
                }
                ImGui::SetItemTooltip("ピクセルごとの式（UV 演算 / Noise / Blend / Normal From Height など）を焼くテクスチャの解像度\n"
                                      "ディスプレイスメント（地形）の細かさはこの解像度で決まります（4096 推奨）");
                TrackSettingsEdit(document, before, changed);
            }
            {
                settings.RealtimeDetail = true;
                ImGui::TextDisabled("超解像のリアルタイム計算: 常時有効");
                ImGui::SetItemTooltip("ベイク解像度の粗さが目立ち始める中近景から、Displacement に繋いだ式を\n"
                                      "ピクセルごとに評価して本物の起伏の法線を作ります（非チャンク Plane にも対応）\n"
                                      "・頂点の形とテクスチャベイクは今までどおり（高さマップの解像度で決まる）\n"
                                      "・効き始める距離は Mesh Shader ウィンドウの Super resolution distance で調整できます\n"
                                      "・手続き式を Displacement に繋いだマテリアルも自動で専用シェーダーへ最適化されます");
                const auto* runtime = MaterialManager::FindRuntime(material);
                if (runtime && !runtime->DetailProgramStatus.empty())
                {
                    ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f), "%s", runtime->DetailProgramStatus.c_str());
                }
            }
            {
                const MaterialGraphSettings before = settings;
                ImGui::SetNextItemWidth(width);
                const bool changed = ImGui::DragFloat("ベイク時刻 (秒)", &settings.BakeTime, 0.05f, 0.0f, 3600.0f, "%.2f");
                ImGui::SetItemTooltip("Time / Panner / Rotator を含む式は、この時刻の値で焼かれます");
                TrackSettingsEdit(document, before, changed);
            }
            {
                const MaterialGraphSettings before = settings;
                const bool changed = ImGui::Checkbox("自動ベイク", &settings.AutoBake);
                ImGui::SetItemTooltip("グラフの変更が 0.5 秒落ち着いたら自動で焼き直します");
                TrackSettingsEdit(document, before, changed);
            }
            ImGui::SameLine();
            ImGui::BeginDisabled((document.PendingBakeMask == 0 && !document.PendingDisplacementBake) ||
                                 document.BakeJob.valid() || document.DisplacementJob.valid());
            if (ImGui::Button("今すぐベイク"))
            {
                document.BakeRequested = true;
            }
            ImGui::EndDisabled();
            if (document.PendingBakeMask != 0 || document.PendingDisplacementBake)
            {
                std::string targets = document.PendingBakeMask != 0 ? SlotList(document.PendingBakeMask) : std::string();
                if (document.PendingDisplacementBake)
                {
                    targets += targets.empty() ? "Displacement" : ", Displacement";
                }
                ImGui::TextDisabled("対象: %s", targets.c_str());
            }
            else
            {
                ImGui::TextDisabled("ベイク不要（定数 / テクスチャを直接使用）");
            }
            if (!document.BakeStatus.empty() && document.PendingBakeMask != 0)
            {
                ImGui::TextWrapped("%s", document.BakeStatus.c_str());
            }
            if (!document.DisplacementStatus.empty() && document.PendingDisplacementBake)
            {
                ImGui::TextWrapped("%s", document.DisplacementStatus.c_str());
            }
            const bool field = settings.IsField();
            const bool hasCave = field || TerrainOutputLink(document.Graph, MaterialOutputPin::CaveVoid) != nullptr;
            if ((hasCave || TerrainOutputLink(document.Graph, MaterialOutputPin::Displacement)) &&
                EditorPreferences::SectionHeader("地形をソリッド化"))
            {
                if (field)
                {
                    ImGui::TextWrapped("Density（正が内部）または Signed Distance（負が内部）の一方を接続してください。X/Z は幅の半分ずつ、Y は底面から起伏の高さまでを評価します。");
                }
                else if (hasCave)
                {
                    ImGui::TextWrapped("Cave Void で岩をくり抜きます。座標は地形の中央が X・Z の原点、Y が上方向です。");
                }
                else
                {
                    ImGui::TextDisabled("Displacement Mapping の高さから側面・底面付きのソリッドを作成します");
                }
                int resolution = std::min(document.SolidTerrainResolution, hasCave ? 128 : 512);
                if (ImGui::SliderInt("メッシュ解像度", &resolution, 16, hasCave ? 128 : 512))
                {
                    document.SolidTerrainResolution = resolution;
                }
                ImGui::DragFloat("幅・奥行き", &document.SolidTerrainSize, 0.1f, 0.01f, 10000.0f, "%.2f",
                                 ImGuiSliderFlags_AlwaysClamp);
                ImGui::DragFloat("起伏の高さ", &document.SolidTerrainHeight, 0.1f, 0.0f, 10000.0f, "%.2f",
                                 ImGuiSliderFlags_AlwaysClamp);
                ImGui::DragFloat("底面の深さ", &document.SolidTerrainBaseDepth, 0.01f, 0.01f, 10000.0f, "%.2f",
                                 ImGuiSliderFlags_AlwaysClamp);
                if (ImGui::Button("ライブソリッドをシーンに追加"))
                {
                    PlaneChunkComponent chunks;
                    chunks.Solid = true;
                    chunks.SolidSize = document.SolidTerrainSize;
                    chunks.SolidHeight = document.SolidTerrainHeight;
                    chunks.SolidDepth = document.SolidTerrainBaseDepth;
                    chunks.SolidResolution = std::clamp(resolution, 16, 128);
                    document.SolidTerrainStatus = ProceduralScene::CreateSolid(material, chunks) != g_kINVALID_ENTITY
                        ? "ライブソリッドをシーンに追加しました" : "ライブソリッドを追加できませんでした";
                }
                ImGui::SetItemTooltip("配置したソリッドはグラフ編集に追従します。ライブ解像度は最大128です。");
                ImGui::BeginDisabled(document.SolidTerrainJob.valid() || document.SolidTerrainRequested);
                if (ImGui::Button("ソリッド地形を書き出す"))
                {
                    document.SolidTerrainRequested = true;
                    document.SplatExportRequested = false;
                }
                if (field && ImGui::Button("Export GPU Gaussian PLY"))
                {
                    document.SolidTerrainRequested = true;
                    document.SplatExportRequested = true;
                    document.SplatPreviewOnly = false;
                }
                ImGui::EndDisabled();
            }
            if (!document.SolidTerrainStatus.empty())
            {
                ImGui::TextWrapped("%s", document.SolidTerrainStatus.c_str());
            }
            for (const auto& warning : document.BakeWarnings)
            {
                ImGui::TextColored(ImVec4(0.98f, 0.72f, 0.20f, 1.0f), "⚠ %s", warning.c_str());
            }
        }
        // ---- フラクタル雲（プロシージャルクラウドのベースノイズとして配置）
        if (EditorPreferences::SectionHeader("フラクタル雲に適用"))
        {
            ImGui::TextWrapped("このマテリアルグラフを 3D 雲ベースノイズとして生成し、プロシージャルクラウドへ配置します。");
            const auto currentChannel = static_cast<MaterialGraphBake::CloudVolumeChannel>(document.CloudChannel);
            ImGui::SetNextItemWidth(width);
            if (ImGui::BeginCombo("参照チャンネル##GraphCloud",
                                  MaterialGraphBake::CloudVolumeChannelName(currentChannel)))
            {
                constexpr int kChannelCount = static_cast<int>(MaterialGraphBake::CloudVolumeChannel::Count);
                for (int i = 0; i < kChannelCount; ++i)
                {
                    const auto option = static_cast<MaterialGraphBake::CloudVolumeChannel>(i);
                    const bool selected = (i == document.CloudChannel);
                    if (ImGui::Selectable(MaterialGraphBake::CloudVolumeChannelName(option), selected))
                    {
                        document.CloudChannel = i;
                    }
                    if (selected)
                    {
                        ImGui::SetItemDefaultFocus();
                    }
                }
                ImGui::EndCombo();
            }
            const auto currentSampling = static_cast<MaterialGraphBake::CloudVolumeSampling>(document.CloudSampling);
            ImGui::SetNextItemWidth(width);
            if (ImGui::BeginCombo("評価方式##GraphCloud",
                                  MaterialGraphBake::CloudVolumeSamplingName(currentSampling)))
            {
                constexpr int kSamplingCount = static_cast<int>(MaterialGraphBake::CloudVolumeSampling::Count);
                for (int i = 0; i < kSamplingCount; ++i)
                {
                    const auto option = static_cast<MaterialGraphBake::CloudVolumeSampling>(i);
                    const bool selected = (i == document.CloudSampling);
                    if (ImGui::Selectable(MaterialGraphBake::CloudVolumeSamplingName(option), selected))
                    {
                        document.CloudSampling = i;
                    }
                    if (selected)
                    {
                        ImGui::SetItemDefaultFocus();
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::SetNextItemWidth(width);
            ImGui::Combo("解像度##GraphCloud", &document.CloudResolution, "64^3 (高速)\000128^3\0");
            ImGui::SetNextItemWidth(width);
            ImGui::DragFloat("評価スケール##GraphCloud", &document.CloudScale, 0.05f, 0.1f, 16.0f, "%.2f",
                             ImGuiSliderFlags_AlwaysClamp);
            const bool cloudRunning = document.CloudJob.valid() || document.CloudApplyRequested;
            ImGui::BeginDisabled(cloudRunning);
            const char* buttonText = "フラクタル雲に適用";
            if (cloudRunning)
            {
                buttonText = "雲ノイズを生成中...";
            }
            if (ImGui::Button(buttonText, ImVec2(width, 0.0f)))
            {
                document.CloudApplyRequested = true;
            }
            ImGui::EndDisabled();
            ImGui::SetItemTooltip("編集中のグラフ（保存前でも可）を評価し、プロシージャルクラウドのベース形状へ適用します。");
            if (!document.CloudStatus.empty())
            {
                ImGui::TextWrapped("%s", document.CloudStatus.c_str());
            }
        }
        // ---- ライブ更新（Time を使う式をマテリアル上で動かす）
        if (EditorPreferences::SectionHeader("ライブ更新（Time で動かす）"))
        {
            {
                const MaterialGraphSettings before = settings;
                bool changed = ImGui::Checkbox("ライブ更新", &settings.LiveUpdate);
                ImGui::SetItemTooltip("Time を使う式を、実行中に焼いたテクスチャへ書き込み続けてマテリアルを動かします\n"
                                      "（ワーカースレッドで評価。保存したベイク画像は「ベイク時刻」の値のまま）");
                static const int resolutions[] = {64, 128, 256, 512, 1024};
                static const char* resolutionNames[] = {"64", "128", "256", "512", "1024"};
                int current = 2;
                for (int i = 0; i < 5; ++i)
                {
                    current = resolutions[i] == settings.LiveResolution ? i : current;
                }
                ImGui::SetNextItemWidth(width);
                if (ImGui::BeginCombo("ライブ解像度", resolutionNames[current]))
                {
                    for (int i = 0; i < 5; ++i)
                    {
                        if (ImGui::Selectable(resolutionNames[i], i == current) && i != current)
                        {
                            settings.LiveResolution = resolutions[i];
                            changed = true;
                        }
                    }
                    ImGui::EndCombo();
                }
                ImGui::SetItemTooltip("大きいほど細かいが CPU 負荷が増えます（ベイク解像度とは別）");
                ImGui::SetNextItemWidth(width);
                changed |= ImGui::SliderFloat("更新レート (回/秒)", &settings.LiveRate, 1.0f, 120.0f, "%.0f",
                                              ImGuiSliderFlags_AlwaysClamp);
                TrackSettingsEdit(document, before, changed);
            }
            const uint32_t liveSlots = MaterialGraphLive::ActiveSlots(material);
            const bool liveDisplacement = MaterialGraphLive::DisplacementActive(material);
            if (liveSlots != 0 || liveDisplacement)
            {
                std::string targets = SlotList(liveSlots);
                if (liveDisplacement)
                {
                    targets += targets.empty() ? "Displacement" : ", Displacement";
                }
                ImGui::TextColored(ImVec4(0.45f, 0.82f, 0.50f, 1.0f), "● 更新中: %s（%.1f ms / 回）", targets.c_str(),
                                   MaterialGraphLive::LastSeconds(material) * 1000.0);
            }
            else if (MaterialGraphBake::TimeDependentSlots(document.Graph, document.PendingAlpha) != 0 ||
                     MaterialGraphBake::DisplacementTimeDependent(document.Graph))
            {
                ImGui::TextDisabled(settings.LiveUpdate ? "ベイクが終わると動き始めます" : "ライブ更新はオフです");
            }
            else
            {
                ImGui::TextDisabled("Time を使う式はありません");
            }
        }
    }

    std::shared_ptr<MaterialGraphGpu::Job> SubmitNodeBake(MaterialGraphBake::NodeRequest& request);
    std::shared_ptr<MaterialGraphGpu::Job> SubmitBake(MaterialGraphBake::Request& request);

    // ============================================================ ズームしても文字をくっきり描く
    // ノードエディターはキャンバスを頂点の拡大で描くので、文字は等倍で作ったグリフの拡大（ぼやけたラスター）になる。
    // ImGui 1.92 の動的フォントで、ズーム率に合わせた密度でグリフを作り直す（ベクターのアウトラインから再ラスター化）
    float CanvasFontDensity()
    {
        // 少しずつ変わるズームのたびにアトラスへ新しい大きさを焼かないよう、1/4 刻みに丸める
        // GetCurrentZoom は「1 画面画素あたりのキャンバス単位」（1 未満 = 拡大表示）なので、拡大率はその逆数
        const float zoom = Nodes::GetCurrentZoom();
        const float magnification = std::isfinite(zoom) && zoom > 1e-4f ? 1.0f / zoom : 1.0f;
        return std::clamp(std::ceil(magnification * 4.0f) / 4.0f, 1.0f, 4.0f);
    }

    void SetCanvasFontDensity(float density)
    {
#if defined(IMGUI_VERSION_NUM) && IMGUI_VERSION_NUM >= 19200
        ImGui::SetFontRasterizerDensity(density);
#else
        (void)density;
#endif
    }

    // ============================================================ ノード内のプルダウン / ツールチップ
    // ノードエディターのキャンバスは座標変換（パン / ズーム）されているので、ノードの中で
    // BeginCombo / SetItemTooltip を開くと、ウィンドウがキャンバス座標の位置（画面の別の場所）に出てしまう。
    // ノード内では「開く要求」だけを記録し、Nodes::Suspend() の後（画面座標）で実際に開く。
    struct CanvasPopupRequest
    {
        bool Open = false;
        uint64_t Node = 0;
        ImVec2 Position{};
        float Width = 0.0f;
        float MaxHeight = 0.0f;    // 0 = 16 行（プルダウン）。カラーピッカーなどは FLT_MAX（内容に合わせる）
        float AnchorHeight = 0.0f; // 開いたボタンの高さ（画面の下で上に出すとき用）
        std::function<void(GraphDocument&, MaterialGraphNode&)> Body;
    };
    CanvasPopupRequest g_CanvasPopup;
    std::string g_CanvasTooltip;
    constexpr const char* kCanvasPopupId = "##MaterialNodeCombo";

    // ノード内のツールチップ（SetItemTooltip の代わり）
    void CanvasTooltip(const char* format, ...)
    {
        if (!ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
        {
            return;
        }
        char buffer[1024];
        va_list arguments;
        va_start(arguments, format);
        vsnprintf(buffer, sizeof(buffer), format, arguments);
        va_end(arguments);
        g_CanvasTooltip = buffer;
    }

    // ノード内のプルダウン。ボタンを押したら、項目の一覧を画面座標のポップアップで開く
    void NodeCombo(MaterialGraphNode& node, const char* id, size_t valueIndex, int count, const char* (*name)(int),
                   const char* prefix, float width)
    {
        const int current = std::clamp(static_cast<int>(node.Value[valueIndex]), 0, count - 1);
        const std::string label = std::string(prefix) + name(current) + "  ▾##" + id;
        ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.0f, 0.5f));
        const bool clicked = ImGui::Button(label.c_str(), ImVec2(width, 0.0f));
        ImGui::PopStyleVar();
        if (!clicked)
        {
            return;
        }
        const ImVec2 min = Nodes::CanvasToScreen(ImGui::GetItemRectMin());
        const ImVec2 max = Nodes::CanvasToScreen(ImGui::GetItemRectMax());
        g_CanvasPopup.Open = true;
        g_CanvasPopup.Node = node.Id;
        g_CanvasPopup.Position = ImVec2(min.x, max.y);
        g_CanvasPopup.Width = max.x - min.x;
        g_CanvasPopup.MaxHeight = 0.0f;
        g_CanvasPopup.AnchorHeight = max.y - min.y;
        g_CanvasPopup.Body = [valueIndex, count, name](GraphDocument& document, MaterialGraphNode& target) {
            const int selected = std::clamp(static_cast<int>(target.Value[valueIndex]), 0, count - 1);
            for (int i = 0; i < count; ++i)
            {
                if (ImGui::Selectable(name(i), i == selected) && i != selected)
                {
                    PushHistory(document, document.Graph);
                    target.Value[valueIndex] = static_cast<float>(i);
                    ++document.Graph.Revision;
                    ++document.Graph.ParameterRevision;
                    document.Dirty = true;
                    document.RecoveryDirty = true;
                }
                if (i == selected && ImGui::IsWindowAppearing())
                {
                    ImGui::SetScrollHereY();
                }
            }
        };
    }

    // Nodes::Suspend() と Resume() の間（画面座標）で呼ぶ
    void DrawCanvasOverlays(GraphDocument& document)
    {
        if (g_CanvasPopup.Open)
        {
            g_CanvasPopup.Open = false;
            ImGui::OpenPopup(kCanvasPopupId);
            ImGui::SetNextWindowPos(g_CanvasPopup.Position, ImGuiCond_Always);
        }
        const float maxHeight =
            g_CanvasPopup.MaxHeight > 0.0f ? g_CanvasPopup.MaxHeight : ImGui::GetTextLineHeightWithSpacing() * 16.0f;
        ImGui::SetNextWindowSizeConstraints(ImVec2(g_CanvasPopup.Width, 0.0f), ImVec2(FLT_MAX, maxHeight));
        if (ImGui::BeginPopup(kCanvasPopupId, ImGuiWindowFlags_AlwaysAutoResize))
        {
            // 位置を API で指定したポップアップは ImGui が画面内へ押し戻さないので、ここで収める
            // （画面の下 / 右端のノードからカラーピッカーを開くと見切れていた）
#ifdef IMGUI_HAS_VIEWPORT
            const ImGuiViewport* viewport = ImGui::GetWindowViewport();
#else
            const ImGuiViewport* viewport = ImGui::GetMainViewport();
#endif
            if (viewport)
            {
                const ImVec2 size = ImGui::GetWindowSize();
                const ImVec2 position = ImGui::GetWindowPos();
                const ImVec2 workMin = viewport->WorkPos;
                const ImVec2 workMax(viewport->WorkPos.x + viewport->WorkSize.x,
                                     viewport->WorkPos.y + viewport->WorkSize.y);
                ImVec2 clamped = position;
                if (clamped.y + size.y > workMax.y)
                {
                    // 下に入らなければ、開いたボタンの上に出す
                    const float above = g_CanvasPopup.Position.y - g_CanvasPopup.AnchorHeight - size.y;
                    clamped.y = above >= workMin.y ? above : workMax.y - size.y;
                }
                clamped.x = (std::min)(clamped.x, workMax.x - size.x);
                clamped.x = (std::max)(clamped.x, workMin.x);
                clamped.y = (std::max)(clamped.y, workMin.y);
                if (clamped.x != position.x || clamped.y != position.y)
                {
                    ImGui::SetWindowPos(clamped);
                }
            }
            auto* node = document.Graph.FindNode(g_CanvasPopup.Node);
            if (node && g_CanvasPopup.Body)
            {
                g_CanvasPopup.Body(document, *node);
            }
            else
            {
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
        else if (document.PendingEdit && document.PendingValueNode == g_CanvasPopup.Node && !ImGui::IsAnyItemActive())
        {
            FinishValueEdit(document); // ポップアップ（カラーピッカー）を閉じた：編集を 1 回の Undo にまとめる
        }
        if (!g_CanvasTooltip.empty())
        {
            if (!ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId))
            {
                ImGui::SetTooltip("%s", g_CanvasTooltip.c_str());
            }
            g_CanvasTooltip.clear();
        }
    }

    // 分割した出力ピン 1 行分（右寄せ：「名前 ○」）。sameRow = 入力ピンと同じ行に置く
    void DrawSplitOutputPin(GraphDocument& document, const MaterialGraphNode& node, size_t component,
                            const FrameInfo& frame, float nodeLeft, float width, float rowY, bool sameRow)
    {
        const uint64_t pin = node.SplitPins[component];
        static constexpr const char* biomeNames[] = {"Desert", "Grassland", "Snow", "Mountain"};
        const char* name = node.Kind == Kind::TerrainBiome ? biomeNames[component] : ComponentName(component);
        if (node.Kind == Kind::DissolveEdge && component < 2)
        {
            name = component == 0 ? "Mask" : "Edge";
        }
        else if (node.Kind == Kind::ParticleAttribute && component < 4)
        {
            constexpr const char* labels[] = {"Normalized Age", "Speed", "Custom X", "Custom Y"};
            name = labels[component];
        }
        else if (node.Kind == Kind::AtlasFrameBlend && component < 3)
        {
            constexpr const char* labels[] = {"Frame A", "Frame B", "Blend"};
            name = labels[component];
        }
        else if (node.Kind == Kind::UnpackORM && component < 3)
        {
            constexpr const char* labels[] = {"Occlusion (R)", "Roughness (G)", "Metallic (B)"};
            name = labels[component];
        }
        const bool custom = node.Kind == Kind::CustomHLSL;
        const bool function = node.Kind == Kind::FunctionCall;
        if (custom)
        {
            name = node.Custom.Outputs[component].Name.c_str();
        }
        if (function)
        {
            name = node.FunctionOutputs[component + 1].Name.c_str();
        }
        const auto type = custom ? node.Custom.Outputs[component].Type :
                          function ? node.FunctionOutputs[component + 1].Type : MaterialGraphType::Scalar;
        const bool namedOutput = custom || function;
        const int available = static_cast<int>(document.Graph.ResolveOutputType(node.Id));
        const bool missing = !namedOutput && ( node.Kind != Kind::BreakVector ? component >= static_cast<size_t>((std::max)(available, 1))
                                                            : available > 1 && component >= static_cast<size_t>(available));
        const float iconWidth = PinIconWidth();
        const float labelWidth = ImGui::CalcTextSize(name).x;
        const float right = nodeLeft + width;
        float x = right - labelWidth - 4.0f - iconWidth;
        if (sameRow)
        {
            ImGui::SameLine(0.0f, 0.0f);
            x = (std::max)(x, ImGui::GetCursorScreenPos().x + 12.0f);
        }
        ImGui::SetCursorScreenPos(ImVec2(x, rowY));
        Nodes::BeginPin(Nodes::PinId(pin), Nodes::PinKind::Output);
        Nodes::PinPivotAlignment(ImVec2(1.0f, 0.5f));
        Nodes::PinPivotSize(ImVec2(0, 0));
        const bool connected = frame.ConnectedPins.contains(pin);
        if (missing)
        {
            ImGui::TextDisabled("%s", name);
        }
        else
        {
            ImGui::TextColored(connected ? ImVec4(0.95f, 0.95f, 0.95f, 1.0f) : ImVec4(0.80f, 0.80f, 0.80f, 1.0f), "%s", name);
        }
        ImGui::SameLine(0.0f, 4.0f);
        PinIcon(missing ? IM_COL32(90, 90, 96, 255) : (namedOutput ? PinColor(type) : ImGui::ColorConvertFloat4ToU32(ComponentColor(component))), connected);
        document.PinY[pin] = PinCenterY();
        Nodes::EndPin();
        const bool fixedChannels = node.Kind == Kind::BreakVector || node.Kind == Kind::UnpackORM || namedOutput;
        CanvasTooltip("%s（%s）%s%s", name, TypeName(type), missing ? "\n今の出力にはこの成分がありません（0 になります）" : "",
                      fixedChannels ? "" : "\n右クリック →「ピンを統合」で元に戻します");
    }

    // 入力ピン横の数値ボックス。ドラッグ / ダブルクリックで入力。既定に戻すのはピンの右クリックメニュー
    // 未接続の入力ピンの値を編集する（ノード内のボックスと詳細パネルで共有）。既定値のままなら灰色で表示する
    // 編集の開始で 1 回だけ履歴の元を取る（ドラッグ中の全フレームを Undo に積まない）
    void EditPinValue(GraphDocument& document, MaterialGraphNode& node, size_t input, float width)
    {
        const auto& definition = MaterialGraph::Definition(node.Kind);
        const float defaultValue = definition.Inputs[input].Default[0];
        const bool overridden = MaterialGraph::HasPinValue(node, input);
        float value = overridden ? node.PinValues[input] : defaultValue;
        const float before = value;
        ImGui::PushID(static_cast<int>(input));
        ImGui::SetNextItemWidth(width);
        if (!overridden)
        {
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        }
        const bool changed = ImGui::DragFloat("##PinValue", &value, 0.01f, 0.0f, 0.0f, "%.3g");
        if (!overridden)
        {
            ImGui::PopStyleColor();
        }
        if (ImGui::IsItemActivated())
        {
            FinishEdits(document);
            document.PendingEdit = document.Graph;
            if (auto* original = document.PendingEdit->FindNode(node.Id); original && original->PinValues.size() > input)
            {
                original->PinValues[input] = overridden ? before : std::numeric_limits<float>::quiet_NaN();
            }
            document.PendingValueNode = node.Id;
            document.ValueChanged = false;
        }
        if (changed && std::isfinite(value))
        {
            if (!document.PendingEdit)
            {
                document.PendingEdit = document.Graph;
                document.PendingValueNode = node.Id;
            }
            if (node.PinValues.size() <= input)
            {
                node.PinValues.resize(input + 1, std::numeric_limits<float>::quiet_NaN());
            }
            node.PinValues[input] = value;
            ++document.Graph.Revision;
            document.ValueChanged = true;
            document.Dirty = true;
            document.RecoveryDirty = true;
        }
        if (document.PendingEdit && document.PendingValueNode == node.Id && ImGui::IsItemDeactivated())
        {
            FinishValueEdit(document);
        }
        ImGui::PopID();
    }

    void DrawPinValueBox(GraphDocument& document, MaterialGraphNode& node, size_t input)
    {
        ImGui::SameLine(0.0f, 6.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4.0f, 0.0f));
        EditPinValue(document, node, input, ImGui::GetFontSize() * 3.6f);
        ImGui::PopStyleVar();
        const auto& definition = MaterialGraph::Definition(node.Kind);
        CanvasTooltip("%s: 未接続のときの値（既定 %.3g）\nドラッグ / ダブルクリックで入力。ピンの右クリックで既定に戻す",
                      definition.Inputs[input].Name, definition.Inputs[input].Default[0]);
    }

    // ノード内の色ボタン。ノードの中で ColorEdit のピッカーを開くと、キャンバスの座標変換のせいで
    // ポップアップが別の場所に出て見切れ、マウスも当たらない。ボタンだけをノード内に描き、
    // ピッカーは Nodes::Suspend() の後（画面座標）のポップアップで開く（NodeCombo と同じ仕組み）
    void NodeColorButton(GraphDocument& document, MaterialGraphNode& node, bool alpha, bool hdr, float width)
    {
        const ImVec4 color(node.Value[0], node.Value[1], node.Value[2], alpha ? node.Value[3] : 1.0f);
        ImGuiColorEditFlags buttonFlags = ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoDragDrop;
        buttonFlags |= alpha ? ImGuiColorEditFlags_AlphaPreviewHalf : ImGuiColorEditFlags_NoAlpha;
        const bool clicked =
            ImGui::ColorButton("##Swatch", color, buttonFlags, ImVec2(width, ImGui::GetFrameHeight()));
        CanvasTooltip("クリックでカラーピッカーを開く\nR %.3f  G %.3f  B %.3f%s", node.Value[0], node.Value[1],
                      node.Value[2], alpha ? "（A はピッカーで編集）" : "");
        if (!clicked)
        {
            return;
        }
        FinishEdits(document);
        const ImVec2 min = Nodes::CanvasToScreen(ImGui::GetItemRectMin());
        const ImVec2 max = Nodes::CanvasToScreen(ImGui::GetItemRectMax());
        g_CanvasPopup.Open = true;
        g_CanvasPopup.Node = node.Id;
        g_CanvasPopup.Position = ImVec2(min.x, max.y + 2.0f);
        g_CanvasPopup.Width = 0.0f;
        g_CanvasPopup.MaxHeight = FLT_MAX;
        g_CanvasPopup.AnchorHeight = max.y - min.y + 4.0f;
        const std::array<float, 4> original = node.Value; // 「Original」（クリックで元に戻せる）
        g_CanvasPopup.Body = [alpha, hdr, original](GraphDocument& target, MaterialGraphNode& edited) {
            // 表示形式は指定しない（ピッカーの既定 = RGB / HSV / Hex の入力欄をすべて出す）
            ImGuiColorEditFlags flags = ImGuiColorEditFlags_Float | ImGuiColorEditFlags_PickerHueBar;
            flags |= alpha ? (ImGuiColorEditFlags_AlphaBar | ImGuiColorEditFlags_AlphaPreviewHalf)
                           : ImGuiColorEditFlags_NoAlpha;
            if (hdr)
            {
                flags |= ImGuiColorEditFlags_HDR; // 数値入力は 1 を超えてもよい（発光色など）
            }
            const auto before = edited.Value;
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 13.0f);
            bool changed = ImGui::ColorPicker4("##NodeColorPicker", edited.Value.data(), flags, original.data());
            // ピッカーは複数の部品からなるので、開始 / 終了は TrackValueEdit と下の判定の両方で拾う
            for (auto& component : edited.Value)
            {
                if (!std::isfinite(component))
                {
                    edited.Value = before;
                    changed = false;
                    break;
                }
            }
            if (!alpha)
            {
                edited.Value[3] = before[3];
            }
            TrackValueEdit(target, edited, before, changed);
            if (target.PendingEdit && target.PendingValueNode == edited.Id && !ImGui::IsAnyItemActive())
            {
                FinishValueEdit(target); // ドラッグ 1 回 = Undo 1 回
            }
            ImGui::Separator();
            if (ImGui::Button("閉じる"))
            {
                ImGui::CloseCurrentPopup();
            }
        };
    }

    // 定数入力と Vector Parameter に共通の成分編集。値と Undo は node.Value を使う。
    void DrawComponentValueBox(GraphDocument& document, MaterialGraphNode& node, size_t input)
    {
        if (input >= node.Value.size())
        {
            return;
        }
        const auto before = node.Value;
        ImGui::SameLine(0.0f, 6.0f);
        ImGui::PushID(static_cast<int>(input) + 1000);
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 4.2f);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4.0f, 0.0f));
        const bool vectorComponent = node.Kind != Kind::Constant;
        if (vectorComponent)
        {
            PushComponentFieldStyle(input);
        }
        bool changed = ImGui::DragFloat("##Component", &node.Value[input], 0.01f, 0.0f, 0.0f, "%.3f");
        if (vectorComponent)
        {
            PopComponentFieldStyle();
        }
        ImGui::PopStyleVar();
        if (!std::isfinite(node.Value[input]))
        {
            node.Value = before;
            changed = false;
        }
        TrackValueEdit(document, node, before, changed);
        if (node.Kind == Kind::VectorParameter || node.Kind == Kind::Vector2Parameter)
        {
            CanvasTooltip("%s の値\nドラッグ / ダブルクリックで入力。", ComponentName(input));
        }
        else
        {
            CanvasTooltip("未接続のときの値\nドラッグ / ダブルクリックで入力。ノードを繋ぐとその値を使います");
        }
        ImGui::PopID();
    }

    // ---- ベクトルピンの直値（色 / 法線 / UV の速度・中心 / 洞窟の座標）
    // ポップアップを開いてから閉じるまでの編集は Undo 1 回にまとめる
    void DrawPinVectorBox(GraphDocument& document, MaterialGraphNode& node, size_t input)
    {
        const auto& definition = MaterialGraph::Definition(node.Kind);
        const bool overridden = MaterialGraph::HasPinVector(node, input);
        const auto current = MaterialGraph::UnconnectedInputValue(node, input);
        const bool normal = node.Kind == Kind::Output && input == static_cast<size_t>(MaterialOutputPin::Normal);
        const bool xy = definition.Inputs[input].Type == MaterialGraphType::Vector2;
        const bool coordinate =
            xy || node.Kind == Kind::CaveTunnel || node.Kind == Kind::CaveChamber || node.Kind == Kind::WorldBoxMask;
        const bool alpha = definition.Inputs[input].Type == MaterialGraphType::Vector4;
        ImVec4 swatch(current[0], current[1], current[2], alpha ? current[3] : 1.0f);
        if (normal)
        {
            // 法線は法線マップと同じ色（* 0.5 + 0.5）で見せる
            swatch = ImVec4(current[0] * 0.5f + 0.5f, current[1] * 0.5f + 0.5f, current[2] * 0.5f + 0.5f, 1.0f);
        }
        if (!overridden)
        {
            swatch.w *= 0.35f; // 未設定（既定値 / マテリアルの値）は薄く
        }
        ImGui::SameLine(0.0f, 6.0f);
        ImGui::PushID(static_cast<int>(input) + 2000);
        ImGuiColorEditFlags flags = ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoDragDrop;
        flags |= alpha || !overridden ? ImGuiColorEditFlags_AlphaPreviewHalf : ImGuiColorEditFlags_NoAlpha;
        const float height = ImGui::GetFrameHeight();
        const bool clicked = coordinate
            ? ImGui::SmallButton(xy ? "XY##PinVector" : "XYZ##PinVector")
            : ImGui::ColorButton("##PinVector", swatch, flags, ImVec2(height * 1.8f, height * 0.8f));
        const char* pinName = definition.Inputs[input].Name;
        const char* suffix = overridden ? "" : "（未設定 = 既定値）";
        if (xy)
        {
            CanvasTooltip("%s: 未接続のときの値%s\nX %.3f  Y %.3f\nクリックで編集。ピンの右クリックで既定に戻す",
                          pinName, suffix, current[0], current[1]);
        }
        else
        {
            CanvasTooltip(normal || coordinate
                              ? "%s: 未接続のときの値%s\nX %.3f  Y %.3f  Z %.3f\nクリックで編集。ピンの右クリックで既定に戻す"
                              : "%s: 未接続のときの値%s\nR %.3f  G %.3f  B %.3f\nクリックで編集。ピンの右クリックで既定に戻す",
                          pinName, suffix, current[0], current[1], current[2]);
        }
        ImGui::PopID();
        if (!clicked)
        {
            return;
        }
        FinishEdits(document);
        document.PendingEdit = document.Graph; // 開く前の状態（閉じたときに変更があれば Undo に積む）
        document.PendingValueNode = node.Id;
        document.ValueChanged = false;
        const ImVec2 min = Nodes::CanvasToScreen(ImGui::GetItemRectMin());
        const ImVec2 max = Nodes::CanvasToScreen(ImGui::GetItemRectMax());
        g_CanvasPopup.Open = true;
        g_CanvasPopup.Node = node.Id;
        g_CanvasPopup.Position = ImVec2(min.x, max.y + 2.0f);
        g_CanvasPopup.Width = 0.0f;
        g_CanvasPopup.MaxHeight = FLT_MAX;
        g_CanvasPopup.AnchorHeight = max.y - min.y + 4.0f;
        const auto original = current;
        g_CanvasPopup.Body = [input, normal, alpha, coordinate, xy, original](GraphDocument& target,
                                                                             MaterialGraphNode& edited) {
            const auto& pin = MaterialGraph::Definition(edited.Kind).Inputs[input];
            ImGui::TextUnformatted(pin.Name);
            ImGui::Separator();
            auto value = MaterialGraph::UnconnectedInputValue(edited, input);
            bool changed = false;
            if (normal || coordinate)
            {
                const float speed = (normal || xy) ? 0.005f : 0.05f;
                for (size_t component = 0; component < (xy ? 2u : 3u); ++component)
                {
                    ImGui::PushID(static_cast<int>(component));
                    ImGui::TextColored(ComponentColor(component), "%s", ComponentName(component));
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8.0f);
                    PushComponentFieldStyle(component);
                    changed |= ImGui::DragFloat("##VectorComponent", &value[component], speed,
                                                normal ? -1.0f : 0.0f, normal ? 1.0f : 0.0f, "%.3f");
                    PopComponentFieldStyle();
                    ImGui::PopID();
                }
                if (normal && ImGui::Button("正規化"))
                {
                    const float length = sqrtf(value[0] * value[0] + value[1] * value[1] + value[2] * value[2]);
                    if (length > 1e-6f)
                    {
                        value[0] /= length;
                        value[1] /= length;
                        value[2] /= length;
                        changed = true;
                    }
                }
                if (normal)
                {
                    ImGui::SameLine();
                    if (ImGui::Button("平ら (0, 0, 1)"))
                    {
                        value = {0.0f, 0.0f, 1.0f, 0.0f};
                        changed = true;
                    }
                }
            }
            else
            {
                ImGuiColorEditFlags flags = ImGuiColorEditFlags_Float | ImGuiColorEditFlags_PickerHueBar;
                flags |= alpha ? (ImGuiColorEditFlags_AlphaBar | ImGuiColorEditFlags_AlphaPreviewHalf)
                               : ImGuiColorEditFlags_NoAlpha;
                if (input != static_cast<size_t>(MaterialOutputPin::BaseColor))
                {
                    flags |= ImGuiColorEditFlags_HDR; // Emissive / Absorption は 1 を超えてよい
                }
                ImGui::SetNextItemWidth(ImGui::GetFontSize() * 13.0f);
                changed |= ImGui::ColorPicker4("##PinColor", value.data(), flags, original.data());
            }
            for (const float component : value)
            {
                changed &= std::isfinite(component);
            }
            if (changed)
            {
                if (!target.PendingEdit)
                {
                    target.PendingEdit = target.Graph;
                    target.PendingValueNode = edited.Id;
                }
                if (edited.PinVectors.size() <= input)
                {
                    std::array<float, 4> unset;
                    unset.fill(std::numeric_limits<float>::quiet_NaN());
                    edited.PinVectors.resize(input + 1, unset);
                }
                edited.PinVectors[input] = value;
                ++target.Graph.Revision;
                target.ValueChanged = true;
                target.Dirty = true;
                target.RecoveryDirty = true;
            }
            ImGui::Separator();
            ImGui::BeginDisabled(!MaterialGraph::HasPinVector(edited, input));
            if (ImGui::Button("既定に戻す"))
            {
                if (!target.PendingEdit)
                {
                    target.PendingEdit = target.Graph;
                    target.PendingValueNode = edited.Id;
                }
                MaterialGraph::ClearPinOverride(edited, input);
                ++target.Graph.Revision;
                target.ValueChanged = true;
                target.Dirty = true;
                target.RecoveryDirty = true;
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::Button("閉じる"))
            {
                ImGui::CloseCurrentPopup();
            }
        };
    }

    bool EditCustomText(const char* label, std::string& value, bool multiline = false)
    {
        const auto resize = [](ImGuiInputTextCallbackData* data) {
            auto& text = *static_cast<std::string*>(data->UserData);
            text.resize(data->BufTextLen);
            data->Buf = text.data();
            return 0;
        };
        constexpr auto flags = ImGuiInputTextFlags_CallbackResize;
        return multiline
            ? ImGui::InputTextMultiline(label, value.data(), value.capacity() + 1, ImVec2(480, 180), flags, resize, &value)
            : ImGui::InputText(label, value.data(), value.capacity() + 1, flags, resize, &value);
    }

    void DrawCustomHlslEditor(GraphDocument& document, MaterialGraphNode& node)
    {
        auto properties = node.Custom;
        auto description = node.Name;
        bool changed = EditCustomText("Description", description);
        changed |= EditCustomText("Code", properties.Code, true);
        auto outputType = [](const char* label, MaterialGraphType& type) {
            constexpr MaterialGraphType outputTypes[] = {MaterialGraphType::Scalar, MaterialGraphType::Vector2,
                MaterialGraphType::Vector3, MaterialGraphType::Vector4, MaterialGraphType::MaterialAttributes};
            int index = static_cast<int>(std::find(std::begin(outputTypes), std::end(outputTypes), type) -
                                         std::begin(outputTypes));
            const char* types[] = {"Float 1", "Float 2", "Float 3", "Float 4", "Material Attributes"};
            if (!ImGui::Combo(label, &index, types, IM_ARRAYSIZE(types)))
            {
                return false;
            }
            type = outputTypes[index];
            return true;
        };
        changed |= outputType("Output Type", properties.OutputType);
        changed |= ImGui::Checkbox("Contains clip / discard", &properties.PixelDiscard);

        auto drawList = [&](const char* label, auto& items, auto draw) {
            int action = -2;
            if (ImGui::TreeNode(label))
            {
                for (size_t i = 0; i < items.size(); ++i)
                {
                    ImGui::PushID(static_cast<int>(i));
                    draw(items[i]);
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Remove"))
                    {
                        action = static_cast<int>(i);
                    }
                    ImGui::PopID();
                }
                if (ImGui::SmallButton("Add"))
                {
                    action = -1;
                }
                ImGui::TreePop();
            }
            return action;
        };
        const int input = drawList("Inputs", properties.Inputs, [&](auto& name) {
            changed |= EditCustomText("Input Name", name);
        });
        const int output = drawList("Additional Outputs", properties.Outputs, [&](auto& pin) {
            changed |= EditCustomText("Output Name", pin.Name);
            changed |= outputType("Type", pin.Type);
        });
        const int define = drawList("Additional Defines", properties.Defines, [&](auto& item) {
            changed |= EditCustomText("Define Name", item.Name);
            changed |= EditCustomText("Define Value", item.Value);
        });
        const int include = drawList("Include File Paths", properties.Includes, [&](auto& path) {
            changed |= EditCustomText("Path", path);
        });

        if (changed || input >= -1 || output >= -1 || define >= -1 || include >= -1)
        {
            document.ValueChanged = true;
            document.Dirty = true;
            document.RecoveryDirty = true;
            ++document.Graph.Revision;
            node.Name = std::move(description);
            node.Custom = std::move(properties);
            auto updatePins = [&](int action, bool isOutput) {
                if (action == -1)
                {
                    document.Graph.AddCustomPin(node, isOutput);
                }
                else if (action >= 0)
                {
                    document.Graph.RemoveCustomPin(node, isOutput, action);
                }
            };
            updatePins(input, false);
            updatePins(output, true);
            if (define == -1)
            {
                node.Custom.Defines.push_back({"CUSTOM_VALUE", "1"});
            }
            else if (define >= 0)
            {
                node.Custom.Defines.erase(node.Custom.Defines.begin() + define);
            }
            if (include == -1)
            {
                node.Custom.Includes.emplace_back();
            }
            else if (include >= 0)
            {
                node.Custom.Includes.erase(node.Custom.Includes.begin() + include);
            }
            std::erase_if(document.Graph.Links, [&](const MaterialGraphLink& link) {
                if (!node.OwnsOutput(link.SourcePin))
                {
                    return false;
                }
                std::string error;
                return !document.Graph.CanConnect(link.SourcePin, link.TargetPin, error);
            });
        }
    }

    void DrawValueEditors(GraphDocument& document, MaterialGraphNode& node, float width)
    {
        const auto before = node.Value;
        bool changed = false;
        ImGui::SetNextItemWidth(width);
        switch (node.Kind)
        {
            case Kind::CustomHLSL:
                if (ImGui::Button("Edit HLSL"))
                {
                    FinishEdits(document);
                    document.PendingEdit = document.Graph;
                    document.PendingValueNode = node.Id;
                    document.ValueChanged = false;
                    const ImVec2 min = Nodes::CanvasToScreen(ImGui::GetItemRectMin());
                    const ImVec2 max = Nodes::CanvasToScreen(ImGui::GetItemRectMax());
                    g_CanvasPopup = {true, node.Id, ImVec2(min.x, max.y + 2.0f), 0.0f,
                                     FLT_MAX, max.y - min.y + 2.0f, DrawCustomHlslEditor};
                }
                return;
            case Kind::ToonShading:
            case Kind::LiveToonShading: {
                if (node.Kind == Kind::LiveToonShading)
                {
                    NodeCombo(
                        node, "Profile", 0, 3,
                        [](int profile) {
                            switch (profile)
                            {
                                case 0:
                                    return "Hair";
                                case 1:
                                    return "Cloth";
                                default:
                                    return "Skin";
                            }
                        },
                        "", width);
                }
                const auto slider = [&](const char* label, size_t component, float minimum) {
                    ImGui::TextUnformatted(label);
                    ImGui::SetNextItemWidth(width);
                    const auto previous = node.Value;
                    ImGui::PushID(static_cast<int>(component));
                    const bool edited = ImGui::SliderFloat("##Value", &node.Value[component], minimum, 1.0f);
                    TrackValueEdit(document, node, previous, edited);
                    ImGui::PopID();
                };
                slider("Shadow Threshold", 1, 0.0f);
                slider("Shadow Softness", 2, 0.001f);
                slider("Shadow Strength", 3, 0.0f);
                ImGui::TextDisabled("Connect to Output > Shading");
                break;
            }
            case Kind::ScalarParameter:
                changed = ImGui::DragFloat("##Value", node.Value.data(), 0.01f);
                TrackValueEdit(document, node, before, changed);
                break;
            case Kind::Constant:
            case Kind::Constant2Vector:
                break; // 値は成分ピンの横のボックスで編集する
            case Kind::Vector2Parameter:
            case Kind::VectorParameter:
                for (size_t component = 0; component < static_cast<size_t>(MaterialGraph::Definition(node.Kind).OutputType); ++component)
                {
                    ImGui::TextColored(ComponentColor(component), "%s", ComponentName(component));
                    DrawComponentValueBox(document, node, component);
                }
                break;
            // 色：ボタンだけノード内に描き、ピッカーは画面座標のポップアップで開く（NodeColorButton）
            case Kind::Constant3Vector:
                NodeColorButton(document, node, false, true, width);
                break;
            case Kind::ColorParameter:
                NodeColorButton(document, node, true, false, width);
                break;
            case Kind::Constant4Vector:
                NodeColorButton(document, node, true, true, width);
                break;
            case Kind::TextureCoordinate:
                changed = ImGui::DragFloat2("Tiling", node.Value.data(), 0.01f);
                TrackValueEdit(document, node, before, changed);
                break;
            case Kind::ComponentMask: {
                for (int i = 0; i < 4; ++i)
                {
                    if (i % 2 != 0)
                    {
                        ImGui::SameLine(0.0f, 2.0f);
                    }
                    bool enabled = node.Value[i] > 0.5f;
                    ImGui::PushStyleColor(ImGuiCol_CheckMark, ComponentColor(i));
                    ImGui::PushStyleColor(ImGuiCol_Text, ComponentColor(i));
                    const bool toggled = ImGui::Checkbox(ComponentName(i), &enabled);
                    ImGui::PopStyleColor(2);
                    if (toggled)
                    {
                        PushHistory(document, document.Graph);
                        node.Value[i] = enabled ? 1.0f : 0.0f;
                        ValidateAfterEdit(document, node, before);
                    }
                }
                break;
            }
            case Kind::Swizzle: {
                // 出力成分ごとのボタン：左クリックで次の成分、右クリックで前の成分（"-" = ここで終わり）
                static const char* letters[] = {"X", "Y", "Z", "W"};
                int count = 0;
                while (count < 4 && node.Value[count] >= -0.5f)
                {
                    ++count;
                }
                count = (std::max)(count, 1);
                for (int i = 0; i < 4 && i <= count; ++i)
                {
                    if (i > 0)
                    {
                        ImGui::SameLine(0.0f, 2.0f);
                    }
                    const bool used = i < count;
                    const int channel = used ? std::clamp(static_cast<int>(std::lround(node.Value[i])), 0, 3) : -1;
                    ImGui::PushID(i);
                    if (used)
                    {
                        ImGui::PushStyleColor(ImGuiCol_Text, ComponentColor(static_cast<size_t>(channel)));
                    }
                    const bool clicked = ImGui::Button(used ? letters[channel] : "+", ImVec2(22.0f, 0.0f));
                    const bool back = ImGui::IsItemClicked(ImGuiMouseButton_Right);
                    if (used)
                    {
                        ImGui::PopStyleColor();
                    }
                    ImGui::PopID();
                    if (clicked || back)
                    {
                        // 順番：X → Y → Z → W → -（2 番目以降のみ）→ X
                        const int states = i == 0 ? 4 : 5;
                        int state = used ? channel : 4;
                        state = (state + (back ? states - 1 : 1)) % states;
                        PushHistory(document, document.Graph);
                        if (state == 4)
                        {
                            for (int j = i; j < 4; ++j)
                            {
                                node.Value[j] = -1.0f;
                            }
                        }
                        else
                        {
                            node.Value[i] = static_cast<float>(state);
                        }
                        ++document.Graph.Revision;
                        ValidateAfterEdit(document, node, before);
                    }
                }
                CanvasTooltip("出力の成分（左クリック: 次 / 右クリック: 前。\"-\" で終わり）");
                break;
            }
            case Kind::TextureObject:
            case Kind::TextureSample:
            case Kind::FlowMap:
            case Kind::ParallaxOcclusionMapping:
            case Kind::DisplacementMapping:
            case Kind::TriplanarTexture: {
                auto path = MaterialManager::Registry().Resolve(node.Texture).filename().string();
                if (path.empty())
                {
                    path = node.Kind == Kind::FlowMap ? "流したいテクスチャをドロップ" : "Textureをドロップ";
                }
                ImGui::Button(path.c_str(), ImVec2(width, 0));
                CanvasTooltip("Content Browser からテクスチャをドロップ");
                if (ImGui::BeginDragDropTarget())
                {
                    if (const auto* payload = ImGui::AcceptDragDropPayload(AssetPayloadType))
                    {
                        if (payload->DataSize == sizeof(AssetDragPayload))
                        {
                            const auto& asset = *static_cast<const AssetDragPayload*>(payload->Data);
                            if (asset.Type == AssetType::Texture &&
                                MaterialManager::Registry().TypeOf(asset.Handle) == AssetType::Texture)
                            {
                                PushHistory(document, document.Graph);
                                node.Texture = asset.Handle;
                                ++document.Graph.Revision;
                            }
                        }
                    }
                    ImGui::EndDragDropTarget();
                }
                if (node.Kind == Kind::ParallaxOcclusionMapping)
                {
                    ImGui::TextDisabled("高さマップを設定し、Material Output > POM に接続");
                    CanvasTooltip("POM ピンへ接続すると、マテリアルの UV と視線を使って高さマップを評価します。");
                    break;
                }
                if (node.Kind == Kind::DisplacementMapping)
                {
                    ImGui::TextDisabled("Material Output > Displacement Mapping に接続");
                    break;
                }
                // UE の Sampler Type（Color = sRGB / Normal = 法線マップ / Linear = マスク・高さ）
                static const char* samplers[] = {"Sampler: Color", "Sampler: Normal", "Sampler: Linear"};
                int sampler = std::clamp(static_cast<int>(node.Value[0]), 0, 2);
                ImGui::SetNextItemWidth(width);
                changed = ImGui::SliderInt("##Sampler", &sampler, 0, 2, samplers[sampler]);
                if (changed)
                {
                    node.Value[0] = static_cast<float>(sampler);
                }
                TrackValueEdit(document, node, before, changed);
                CanvasTooltip("Color: カラー（sRGB）\nNormal: 法線マップ（-1〜1 に展開）\nLinear: マスク / 高さ / ラフネス");
                break;
            }
            // ---- ポストプロセス
            case Kind::SceneTexture:
                NodeCombo(node, "SceneTextureId", 0, static_cast<int>(MaterialSceneTextureId::Count),
                          &MaterialGraphMath::SceneTextureIdName, "", width);
                CanvasTooltip("UE の SceneTexture。Material Domain = Post Process で画面のテクスチャを読みます。\n"
                              "PostProcessInput0：直前までのシーン（レンズ効果が有効なら色収差込み）\n"
                              "SceneColor：シーンの色（色収差なし）\n"
                              "PostProcessInput1：ブルームのバッファ（無ければシーン）\n"
                              "プレビューでは代わりの画像を使います");
                break;
            // ---- オブジェクト / カメラ
            case Kind::ObjectBounds:
                NodeCombo(node, "BoundsOutput", 0, 4, &MaterialGraphMath::ObjectBoundsOutputName, "出力: ", width);
                CanvasTooltip("オブジェクトのローカルの範囲（AABB）。プレビューでは -1〜1 として評価します");
                break;
            case Kind::TransformVector:
                NodeCombo(node, "TransformVectorMode", 0, 4, &MaterialGraphMath::TransformVectorModeName, "", width);
                CanvasTooltip("方向（法線など）を変換します（平行移動は含まない）。プレビューでは変換しません");
                break;
            case Kind::TransformPosition:
                NodeCombo(node, "TransformPositionMode", 0, 2, &MaterialGraphMath::TransformPositionModeName, "", width);
                CanvasTooltip("位置を変換します（平行移動を含む）。プレビューでは変換しません");
                break;
            case Kind::HeightGradient:
                NodeCombo(node, "HeightSpace", 0, 3, &MaterialGraphMath::HeightGradientSpaceName, "基準: ", width);
                CanvasTooltip("ワールド Y：地面からの高さ\nローカル Y：オブジェクトの原点からの高さ\n"
                              "範囲内 0〜1：オブジェクトの下端 = 0、上端 = 1（Start 0 / End 1 で根元→先端）");
                break;
            case Kind::ConvertToSolid: {
                // 元画像：Content Browser からドロップ、または Value の入力から作成
                auto path = MaterialManager::Registry().Resolve(node.Texture).filename().string();
                if (path.empty())
                {
                    path = "Textureをドロップ";
                }
                ImGui::Button(path.c_str(), ImVec2(width, 0));
                CanvasTooltip("元にする 2D テクスチャ（Content Browser からドロップ）\n"
                              "ノイズなどは Value に繋いで「Value から作成」を押してください");
                if (ImGui::BeginDragDropTarget())
                {
                    if (const auto* payload = ImGui::AcceptDragDropPayload(AssetPayloadType))
                    {
                        if (payload->DataSize == sizeof(AssetDragPayload))
                        {
                            const auto& asset = *static_cast<const AssetDragPayload*>(payload->Data);
                            if (asset.Type == AssetType::Texture &&
                                MaterialManager::Registry().TypeOf(asset.Handle) == AssetType::Texture)
                            {
                                PushHistory(document, document.Graph);
                                node.Texture = asset.Handle;
                                ++document.Graph.Revision;
                                document.Dirty = true;
                                document.RecoveryDirty = true;
                            }
                        }
                    }
                    ImGui::EndDragDropTarget();
                }
                NodeCombo(node, "SolidMethod", 0, static_cast<int>(MaterialSolidConvertMethod::Count),
                          &MaterialGraphMath::SolidConvertMethodName, "", width);
                CanvasTooltip("ストキャスティック（既定）: 3 方向から投影し、各面をヘックス タイルでランダムにずらして混ぜる。\n"
                              "  拡大しても同じ模様が並ばず、面による縞も出ない（Sharpness / Randomness / Seed を使用）\n"
                              "トライプラナー: 3 方向から投影して法線で混ぜる。元画像の見た目を保つが、拡大すると繰り返す\n"
                              "ボリューム（スタジオ互換）: スタジオの「画像からボリューム」と同じ。繰り返し・面による縞が出る\n"
                              "  （Octaves / Vertical Variation / Seed を使用）");
                {
                    // Normal は立体にすると向きが崩れるので Color / Linear のみ
                    const auto beforeSampler = node.Value;
                    int sampler = static_cast<int>(node.Value[1]) == static_cast<int>(MaterialSamplerType::Color) ? 0 : 1;
                    static const char* samplers[] = {"形式: Color（sRGB）", "形式: Linear"};
                    ImGui::SetNextItemWidth(width);
                    const bool samplerChanged = ImGui::SliderInt("##SolidSampler", &sampler, 0, 1, samplers[sampler]);
                    if (samplerChanged)
                    {
                        node.Value[1] = static_cast<float>(sampler == 0 ? MaterialSamplerType::Color : MaterialSamplerType::Linear);
                    }
                    TrackValueEdit(document, node, beforeSampler, samplerChanged);
                    CanvasTooltip("Color: 色の画像（sRGB）\nLinear: ノイズ / マスク / 高さ");
                }
                if (static_cast<int>(node.Value[0]) != static_cast<int>(MaterialSolidConvertMethod::Triplanar))
                {
                    const auto beforeSeed = node.Value;
                    int seed = static_cast<int>((std::max)(node.Value[2], 0.0f));
                    ImGui::SetNextItemWidth(width);
                    const bool seedChanged = ImGui::DragInt("##ConvertSolidSeed", &seed, 1.0f, 0, 16777215, "Seed %d");
                    if (seedChanged)
                    {
                        node.Value[2] = static_cast<float>(std::clamp(seed, 0, 16777215));
                    }
                    TrackValueEdit(document, node, beforeSeed, seedChanged);
                }
                {
                    bool gray = node.Value[3] > 0.5f;
                    if (ImGui::Checkbox("グレースケール", &gray))
                    {
                        PushHistory(document, document.Graph);
                        node.Value[3] = gray ? 1.0f : 0.0f;
                        ++document.Graph.Revision;
                        document.Dirty = true;
                        document.RecoveryDirty = true;
                    }
                    CanvasTooltip("RGB の平均（スタジオのボリューム = 密度と同じ）");
                }
                // Value（ノイズなど）→ 元画像を作る（UV 0〜1 で焼く。タイルできるノイズだと継ぎ目が出ない）
                const bool running = document.NodeJob.valid() && document.NodeJobNode == node.Id;
                ImGui::BeginDisabled(document.NodeJob.valid() || !document.Graph.InputLink(node.InputPins[0]));
                if (ImGui::Button(running ? "作成中..." : "Value から作成", ImVec2(width, 0)))
                {
                    const auto materialPath = MaterialManager::Registry().Resolve(document.Material);
                    if (materialPath.empty())
                    {
                        document.NodeStatus = "作成失敗: マテリアルのパスが見つかりません";
                    }
                    else
                    {
                        MaterialGraphBake::NodeRequest request;
                        request.Graph = document.Graph;
                        request.Node = node.Id;
                        request.Resolution = std::clamp(document.Graph.Settings.BakeResolution, 128, 4096);
                        request.Time = document.Graph.Settings.BakeTime;
                        request.Sampler = static_cast<int>(node.Value[1]) == static_cast<int>(MaterialSamplerType::Color)
                                              ? MaterialSamplerType::Color
                                              : MaterialSamplerType::Linear;
                        const auto stem = materialPath.stem().string();
                        request.File = materialPath.parent_path() / (stem + "_GraphBake") /
                                       (stem + "_Solid" + std::to_string(node.Id) + ".png");
                        if (auto* self = request.Graph.FindNode(node.Id))
                        {
                            self->Texture = 0;
                        }
                        for (const auto& item : request.Graph.Nodes)
                        {
                            if (UsesNodeTexture(item.Kind) && item.Texture != 0 &&
                                !request.TexturePaths.contains(item.Texture))
                            {
                                const auto texturePath = MaterialManager::Registry().Resolve(item.Texture);
                                if (!texturePath.empty())
                                {
                                    request.TexturePaths[item.Texture] = texturePath;
                                }
                            }
                        }
                        document.NodeJobNode = node.Id;
                        document.NodeStatus = "作成中...";
                        request.Gpu = SubmitNodeBake(request);
                        document.NodeJob = std::async(std::launch::async, [request = std::move(request)] {
                            BackgroundTasks::Scope task("テクスチャの作成");
                            return MaterialGraphBake::RunNode(request);
                        });
                    }
                }
                ImGui::EndDisabled();
                CanvasTooltip("Value に繋いだノイズなどを、UV 0〜1 の 2D 画像（ベイク解像度）に焼いて元画像にします\n"
                              "（入力を変えたら押し直し。タイル可能なノイズにすると継ぎ目が出ません）");
                if (node.Texture != 0)
                {
                    if (ImGui::Button("元画像を外す", ImVec2(width, 0)))
                    {
                        PushHistory(document, document.Graph);
                        node.Texture = 0;
                        ++document.Graph.Revision;
                        document.Dirty = true;
                        document.RecoveryDirty = true;
                    }
                }
                else
                {
                    ImGui::TextDisabled("元画像なし（Value をそのまま通す）");
                }
                if (document.NodeJobNode == node.Id && !document.NodeStatus.empty())
                {
                    ImGui::TextDisabled("%s", document.NodeStatus.c_str());
                }
                break;
            }
            case Kind::SolidTexture:
            case Kind::SolidPattern: {
                // プロシージャルスタジオの「立体テクスチャ」と同じ種類 / 基底 / フラクタル / シード
                NodeCombo(node, "SolidKind", 0, static_cast<int>(MaterialSolidKind::Count),
                          &MaterialGraphMath::SolidKindName, "", width);
                CanvasTooltip("立体テクスチャの種類（スタジオで立体に対応している 6 種）\n"
                              "大理石 / 木目: Turbulence・Ring Count、雲: Coverage・Softness を使います");
                const int kind = static_cast<int>(node.Value[0]);
                if (kind != static_cast<int>(MaterialSolidKind::Voronoi))
                {
                    NodeCombo(node, "SolidBasis", 1, MaterialGraphMath::kNoiseBasisCount,
                              &MaterialGraphMath::NoiseBasisName, "基底: ", width);
                    CanvasTooltip("ノイズの基底（御影石の粒、雲の形に使います）");
                    if (kind != static_cast<int>(MaterialSolidKind::Cloud))
                    {
                        NodeCombo(node, "SolidFractal", 2, MaterialGraphMath::kNoiseFractalCount,
                                  &MaterialGraphMath::NoiseFractalName, "フラクタル: ", width);
                    }
                }
                {
                    const auto beforeSeed = node.Value;
                    int seed = static_cast<int>((std::max)(node.Value[3], 0.0f));
                    ImGui::SetNextItemWidth(width);
                    const bool seedChanged = ImGui::DragInt("##SolidSeed", &seed, 1.0f, 0, 16777215, "Seed %d");
                    if (seedChanged)
                    {
                        node.Value[3] = static_cast<float>(std::clamp(seed, 0, 16777215));
                    }
                    TrackValueEdit(document, node, beforeSeed, seedChanged);
                }
                break;
            }
            case Kind::ConvertToTexture: {
                static const auto samplerName = [](int index) -> const char* {
                    static const char* names[] = {"Color（sRGB）", "Normal", "Linear"};
                    return names[std::clamp(index, 0, 2)];
                };
                static const auto resolutionName = [](int index) -> const char* {
                    static const char* names[] = {"256", "512", "1024", "2048"};
                    return names[std::clamp(index, 0, 3)];
                };
                NodeCombo(node, "ConvertSampler", 0, 3, +samplerName, "形式: ", width);
                CanvasTooltip("Color: 色（sRGB で保存）\nNormal: 法線（-1〜1 → 0〜1 で保存し、法線として読む）\n"
                              "Linear: ノイズ / マスク / 高さ（そのまま保存）");
                NodeCombo(node, "ConvertResolution", 1, 4, +resolutionName, "解像度: ", width);
                const bool running = document.NodeJob.valid() && document.NodeJobNode == node.Id;
                ImGui::BeginDisabled(document.NodeJob.valid());
                if (ImGui::Button(running ? "変換中..." : (node.Texture ? "テクスチャを更新" : "テクスチャに変換"),
                                  ImVec2(width, 0)))
                {
                    const auto materialPath = MaterialManager::Registry().Resolve(document.Material);
                    if (materialPath.empty())
                    {
                        document.NodeStatus = "変換失敗: マテリアルのパスが見つかりません";
                    }
                    else
                    {
                        static const int resolutions[] = {256, 512, 1024, 2048};
                        MaterialGraphBake::NodeRequest request;
                        request.Graph = document.Graph;
                        request.Node = node.Id;
                        request.Resolution = resolutions[std::clamp(static_cast<int>(node.Value[1]), 0, 3)];
                        request.Time = document.Graph.Settings.BakeTime;
                        request.Sampler =
                            static_cast<MaterialSamplerType>(std::clamp(static_cast<int>(node.Value[0]), 0, 2));
                        const auto stem = materialPath.stem().string();
                        request.File = materialPath.parent_path() / (stem + "_GraphBake") /
                                       (stem + "_Node" + std::to_string(node.Id) + ".png");
                        // 入力側は「未変換」として焼く（自分自身のテクスチャを読まない）
                        if (auto* self = request.Graph.FindNode(node.Id))
                        {
                            self->Texture = 0;
                        }
                        for (const auto& item : request.Graph.Nodes)
                        {
                            if (UsesNodeTexture(item.Kind) &&
                                item.Texture != 0 && !request.TexturePaths.contains(item.Texture))
                            {
                                const auto path = MaterialManager::Registry().Resolve(item.Texture);
                                if (!path.empty())
                                {
                                    request.TexturePaths[item.Texture] = path;
                                }
                            }
                        }
                        document.NodeJobNode = node.Id;
                        document.NodeStatus = "変換中...";
                        request.Gpu = SubmitNodeBake(request);
                        document.NodeJob = std::async(std::launch::async, [request = std::move(request)] {
                            BackgroundTasks::Scope task("テクスチャの作成");
                            return MaterialGraphBake::RunNode(request);
                        });
                    }
                }
                ImGui::EndDisabled();
                CanvasTooltip("Value の入力を UV 0〜1 でテクスチャに焼き、以後はそのテクスチャを読みます\n"
                              "（重いノイズを 1 枚の画像にする。Time は「ベイク時刻」の値で固定）");
                if (node.Texture != 0)
                {
                    if (ImGui::Button("変換を解除", ImVec2(width, 0)))
                    {
                        PushHistory(document, document.Graph);
                        node.Texture = 0;
                        ++document.Graph.Revision;
                        document.Dirty = true;
                        document.RecoveryDirty = true;
                    }
                    CanvasTooltip("テクスチャを使わず、入力をそのまま通します");
                }
                else
                {
                    ImGui::TextDisabled("未変換（入力をそのまま通す）");
                }
                if (document.NodeJobNode == node.Id && !document.NodeStatus.empty())
                {
                    ImGui::TextDisabled("%s", document.NodeStatus.c_str());
                }
                break;
            }
            case Kind::ConvertToNormalHeight:
            case Kind::ConvertToHeight:
            case Kind::ConvertToNormal: {
                // テクスチャのドロップ（Texture Sample と同じ）
                auto path = MaterialManager::Registry().Resolve(node.Texture).filename().string();
                if (path.empty())
                {
                    path = "Textureをドロップ";
                }
                ImGui::Button(path.c_str(), ImVec2(width, 0));
                CanvasTooltip("Content Browser から色画像（アルベドなど）をドロップ");
                if (ImGui::BeginDragDropTarget())
                {
                    if (const auto* payload = ImGui::AcceptDragDropPayload(AssetPayloadType))
                    {
                        if (payload->DataSize == sizeof(AssetDragPayload))
                        {
                            const auto& asset = *static_cast<const AssetDragPayload*>(payload->Data);
                            if (asset.Type == AssetType::Texture &&
                                MaterialManager::Registry().TypeOf(asset.Handle) == AssetType::Texture)
                            {
                                PushHistory(document, document.Graph);
                                node.Texture = asset.Handle;
                                ++document.Graph.Revision;
                                document.Dirty = true;
                                document.RecoveryDirty = true;
                            }
                        }
                    }
                    ImGui::EndDragDropTarget();
                }
                if (node.Kind == Kind::ConvertToNormalHeight)
                {
                    ImGui::TextDisabled("旧ノード: %s", node.Value[0] > 0.5f ? "Normal 出力" : "Height 出力");
                    CanvasTooltip("今は Convert To Height / Convert To Normal に分かれています。\n"
                                  "このノードは読み込み互換のために残しています");
                }
                NodeCombo(node, "ConvertChannel", 1, MaterialGraphMath::kConvertChannelCount,
                          &MaterialGraphMath::ConvertChannelName, "チャンネル: ", width);
                CanvasTooltip("高さの元にするチャンネル（プロシージャルスタジオと同じ）");
                const auto toggle = [&](const char* label, size_t index, const char* tooltip) {
                    bool value = node.Value[index] > 0.5f;
                    if (ImGui::Checkbox(label, &value))
                    {
                        PushHistory(document, document.Graph);
                        node.Value[index] = value ? 1.0f : 0.0f;
                        ++document.Graph.Revision;
                        document.Dirty = true;
                        document.RecoveryDirty = true;
                    }
                    CanvasTooltip("%s", tooltip);
                };
                toggle("反転", 2, "明るい所を低く（凹）する");
                const bool normal = node.Kind == Kind::ConvertToNormal ||
                                    (node.Kind == Kind::ConvertToNormalHeight && node.Value[0] > 0.5f);
                if (normal)
                {
                    ImGui::SameLine();
                    toggle("Sobel", 3, "オン: 3x3（ノイズに強い） / オフ: 中央差分（鋭い）");
                }
                break;
            }
            case Kind::FunctionInput:
            case Kind::FunctionOutput: {
                static const char* types[] = {"Scalar", "Vector2", "Vector3", "Vector4"};
                const int count = std::clamp(static_cast<int>(node.PortType), 1, 4);
                ImGui::TextDisabled("%s", types[count - 1]);
                if (node.Kind == Kind::FunctionInput && node.Reference == 0)
                {
                    // 呼び出し側で未接続のときの既定値（関数タブのプレビューにも使う）
                    ImGui::SetNextItemWidth(width);
                    changed = ImGui::DragScalarN("##Default", ImGuiDataType_Float, node.Value.data(), count, 0.01f);
                    CanvasTooltip("既定値：呼び出しノードのピンが未接続のときに使う値");
                    TrackValueEdit(document, node, before, changed);
                }
                break;
            }
            case Kind::StaticSwitch: {
                bool value = node.Value[0] > 0.5f;
                changed = ImGui::Checkbox("Value", &value);
                if (changed)
                {
                    node.Value[0] = value ? 1.0f : 0.0f;
                }
                TrackValueEdit(document, node, before, changed);
                break;
            }
            case Kind::Pi:
                changed = ImGui::DragFloat("##Multiplier", node.Value.data(), 0.01f, 0.0f, 0.0f, "x %.3f");
                TrackValueEdit(document, node, before, changed);
                break;
            case Kind::Blend: {
                int mode = std::clamp(static_cast<int>(node.Value[0]), 0, static_cast<int>(MaterialBlendMode::Count) - 1);
                changed = ImGui::SliderInt("##BlendMode", &mode, 0, static_cast<int>(MaterialBlendMode::Count) - 1,
                                           MaterialGraphMath::BlendModeName(mode));
                if (changed)
                {
                    node.Value[0] = static_cast<float>(mode);
                }
                TrackValueEdit(document, node, before, changed);
                break;
            }
            case Kind::LinearGradient: {
                static const char* directions[] = {"方向: U（横）", "方向: V（縦）"};
                int direction = node.Value[0] > 0.5f ? 1 : 0;
                changed = ImGui::SliderInt("##Direction", &direction, 0, 1, directions[direction]);
                if (changed)
                {
                    node.Value[0] = static_cast<float>(direction);
                }
                TrackValueEdit(document, node, before, changed);
                break;
            }
            case Kind::ProceduralNoise:
            case Kind::FractalNoise: {
                // プロシージャルスタジオと同じ基底 / フラクタル / シード / タイル
                const bool fractal = node.Kind == Kind::FractalNoise;
                NodeCombo(node, "Basis", 0, MaterialGraphMath::kNoiseBasisCount, &MaterialGraphMath::NoiseBasisName, "",
                          width);
                CanvasTooltip("ノイズの基底（プロシージャルスタジオと同じ）");
                if (fractal)
                {
                    NodeCombo(node, "Fractal", 1, MaterialGraphMath::kNoiseFractalCount,
                              &MaterialGraphMath::NoiseFractalName, "", width);
                    CanvasTooltip("フラクタルの種類（Domain Warp は Warp Strength、Ridged 系は Ridge Offset を使います）");
                }
                {
                    const size_t seedIndex = fractal ? 2 : 1;
                    const auto beforeSeed = node.Value;
                    int seed = static_cast<int>((std::max)(node.Value[seedIndex], 0.0f));
                    ImGui::SetNextItemWidth(width);
                    const bool seedChanged = ImGui::DragInt("##Seed", &seed, 1.0f, 0, 16777215, "Seed %d");
                    if (seedChanged)
                    {
                        node.Value[seedIndex] = static_cast<float>(std::clamp(seed, 0, 16777215));
                    }
                    TrackValueEdit(document, node, beforeSeed, seedChanged);
                }
                {
                    const size_t tileIndex = fractal ? 3 : 2;
                    bool tileable = node.Value[tileIndex] > 0.5f;
                    if (ImGui::Checkbox("タイル", &tileable))
                    {
                        PushHistory(document, document.Graph);
                        node.Value[tileIndex] = tileable ? 1.0f : 0.0f;
                        ++document.Graph.Revision;
                        document.Dirty = true;
                        document.RecoveryDirty = true;
                    }
                    CanvasTooltip("UV 0〜1 で継ぎ目なく繰り返す（Frequency / Lacunarity は整数に丸めます）");
                }
                break;
            }
            case Kind::NoiseCombine: {
                int mode = std::clamp(static_cast<int>(node.Value[0]), 0, static_cast<int>(MaterialNoiseCombineMode::Count) - 1);
                changed = ImGui::SliderInt("##CombineMode", &mode, 0, static_cast<int>(MaterialNoiseCombineMode::Count) - 1,
                                           MaterialGraphMath::NoiseCombineModeName(mode));
                if (changed)
                {
                    node.Value[0] = static_cast<float>(mode);
                }
                TrackValueEdit(document, node, before, changed);
                CanvasTooltip("Mix: Factor で A→B\nAdd〜Difference: A に B を合成し、Factor で効き具合\n"
                                      "Height Blend: 高い方を残す（Factor = 境界の幅）");
                bool clampResult = node.Value[1] > 0.5f;
                if (ImGui::Checkbox("0〜1 に収める", &clampResult))
                {
                    PushHistory(document, document.Graph);
                    node.Value[1] = clampResult ? 1.0f : 0.0f;
                    ++document.Graph.Revision;
                    document.Dirty = true;
                    document.RecoveryDirty = true;
                }
                break;
            }
            case Kind::Voronoi: {
                static const char* outputs[] = {"出力: 距離 (F1)", "出力: セル値"};
                int output = node.Value[0] > 0.5f ? 1 : 0;
                changed = ImGui::SliderInt("##VoronoiOutput", &output, 0, 1, outputs[output]);
                if (changed)
                {
                    node.Value[0] = static_cast<float>(output);
                }
                TrackValueEdit(document, node, before, changed);
                break;
            }
            default:
                break;
        }
    }

    float NodeHeight(const MaterialGraphNode& node)
    {
        return node.Height > 0.0f ? std::clamp(node.Height, 48.0f, 2048.0f) : 0.0f;
    }

    // 右下の斜めグリップで、幅と高さを独立に変更する。
    void DrawResizeHandles(GraphDocument& document, MaterialGraphNode& node, ImVec2 contentMin, float contentBottom)
    {
        const float corner = 12.0f;
        const float width = NodeWidth(node);
        const ImVec2 savedCursor = ImGui::GetCursorScreenPos();
        const ImVec2 max(contentMin.x + width, contentBottom);
        ImGui::SetCursorScreenPos(ImVec2(max.x - corner, max.y - corner));
        ImGui::InvisibleButton("##ResizeCorner", ImVec2(corner, corner));
        const bool hot = ImGui::IsItemHovered() || ImGui::IsItemActive();
        if (hot)
        {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNWSE);
        }
        if (ImGui::IsItemActivated())
        {
            if (!document.PendingMove)
            {
                document.PendingMove = document.Graph;
            }
            document.ResizeStartMouse = ImGui::GetMousePos();
            document.ResizeStartSize = ImVec2(width, contentBottom - contentMin.y);
        }
        if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
        {
            node.Width = 0.0f;
            node.Height = 0.0f;
            document.Dirty = true;
            document.RecoveryDirty = true;
        }
        else if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left))
        {
            // 掴んだ位置からの移動量を使い、押した瞬間のサイズの跳ねを防ぐ。
            const ImVec2 mouse = ImGui::GetMousePos();
            const float newWidth =
                std::clamp(document.ResizeStartSize.x + mouse.x - document.ResizeStartMouse.x, 96.0f, 512.0f);
            const float newHeight =
                std::clamp(document.ResizeStartSize.y + mouse.y - document.ResizeStartMouse.y, 48.0f, 2048.0f);
            if (fabsf(newWidth - NodeWidth(node)) > 0.5f || fabsf(newHeight - NodeHeight(node)) > 0.5f)
            {
                node.Width = newWidth;
                node.Height = newHeight;
                document.Dirty = true;
                document.RecoveryDirty = true;
            }
        }
        CanvasTooltip("ドラッグ: 幅と高さを変更 / ダブルクリック: 既定のサイズ");
        ImDrawList* draw = ImGui::GetWindowDrawList();
        const ImU32 color = hot ? IM_COL32(255, 190, 60, 255) : IM_COL32(150, 150, 150, 160);
        for (int i = 1; i <= 3; ++i)
        {
            const float offset = i * 3.5f;
            draw->AddLine(ImVec2(max.x - offset, max.y - 1.0f), ImVec2(max.x - 1.0f, max.y - offset), color, 1.2f);
        }
        ImGui::SetCursorScreenPos(savedCursor);
        ImGui::Dummy(ImVec2(0.0f, 0.0f)); // カーソル復帰後にレイアウトの境界を確定する。
    }

    void DrawNodeComment(const MaterialGraphNode& node)
    {
        // UE のノードコメント：ノードの上に吹き出しで表示
        if (node.Comment.empty())
        {
            return;
        }
        const ImVec2 position = Nodes::GetNodePosition(Nodes::NodeId(node.Id));
        const ImVec2 size = Nodes::GetNodeSize(Nodes::NodeId(node.Id));
        const float wrap = (std::max)(size.x, 120.0f);
        const ImVec2 text = ImGui::CalcTextSize(node.Comment.c_str(), nullptr, false, wrap - 12.0f);
        const ImVec2 max(position.x + (std::min)(text.x + 12.0f, wrap), position.y - 6.0f);
        const ImVec2 min(position.x, max.y - text.y - 8.0f);
        ImDrawList* draw = ImGui::GetWindowDrawList();
        draw->AddRectFilled(min, max, IM_COL32(240, 240, 220, 235), 4.0f);
        draw->AddTriangleFilled(ImVec2(min.x + 10.0f, max.y), ImVec2(min.x + 20.0f, max.y),
                                ImVec2(min.x + 12.0f, max.y + 5.0f), IM_COL32(240, 240, 220, 235));
        draw->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(min.x + 6.0f, min.y + 4.0f),
                      IM_COL32(30, 30, 30, 255), node.Comment.c_str(), nullptr, wrap - 12.0f);
    }

    void DrawCommentGroup(GraphDocument& document, MaterialGraphNode& node)
    {
        const ImVec4 color = CommentColor(node);
        Nodes::PushStyleColor(Nodes::StyleColor_NodeBg, ImVec4(color.x, color.y, color.z, 0.22f));
        Nodes::PushStyleColor(Nodes::StyleColor_NodeBorder, ImVec4(color.x, color.y, color.z, 0.85f));
        Nodes::PushStyleColor(Nodes::StyleColor_GroupBg, ImVec4(color.x, color.y, color.z, 0.22f));
        Nodes::PushStyleColor(Nodes::StyleColor_GroupBorder, ImVec4(color.x, color.y, color.z, 0.85f));
        Nodes::BeginNode(Nodes::NodeId(node.Id));
        ImGui::PushID(std::to_string(node.Id).c_str());
        if (document.EditingComment == node.Id)
        {
            ImGui::SetNextItemWidth((std::max)(node.GroupSize[0] - 16.0f, 120.0f));
            if (ImGui::IsWindowAppearing() || !ImGui::IsAnyItemActive())
            {
                ImGui::SetKeyboardFocusHere();
            }
            if (ImGui::InputText("##CommentTitle", document.CommentBuffer, sizeof(document.CommentBuffer),
                                 ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll))
            {
                PushHistory(document, document.Graph);
                node.Name = document.CommentBuffer;
                document.EditingComment = 0;
            }
            if (ImGui::IsItemDeactivated() && !ImGui::IsItemDeactivatedAfterEdit())
            {
                document.EditingComment = 0;
            }
        }
        else
        {
            ImGui::PushFont(nullptr, ImGui::GetFontSize() * 1.3f);
            ImGui::TextUnformatted(node.Name.c_str());
            ImGui::PopFont();
        }
        Nodes::Group(ImVec2(node.GroupSize[0], node.GroupSize[1]));
        ImGui::PopID();
        Nodes::EndNode();
        Nodes::PopStyleColor(4);

        // ズームアウト時も読めるように、タイトルを大きく表示（UE と同じ）
        if (Nodes::BeginGroupHint(Nodes::NodeId(node.Id)))
        {
            const float alpha = std::clamp((Nodes::GetCurrentZoom() - 1.2f) * 2.0f, 0.0f, 1.0f);
            if (alpha > 0.01f)
            {
                const ImVec2 min = Nodes::GetGroupMin();
                ImDrawList* draw = Nodes::GetHintForegroundDrawList();
                const float size = ImGui::GetFontSize() * 1.6f;
                draw->AddText(ImGui::GetFont(), size, ImVec2(min.x + 8.0f, min.y - size - 6.0f),
                              ImGui::GetColorU32(ImVec4(1, 1, 1, alpha)), node.Name.c_str());
            }
        }
        Nodes::EndGroupHint();
    }

    void DrawRerouteNode(GraphDocument& document, MaterialGraphNode& node, const FrameInfo& frame)
    {
        // 中継ノード（UE の Reroute）：ピンだけの小さなノード
        const ImU32 color = PinColor(frame.PinType(node.OutputPin));
        Nodes::PushStyleVar(Nodes::StyleVar_NodePadding, ImVec4(3, 2, 3, 2));
        Nodes::PushStyleVar(Nodes::StyleVar_NodeRounding, 8.0f);
        Nodes::BeginNode(Nodes::NodeId(node.Id));
        ImGui::PushID(std::to_string(node.Id).c_str());
        Nodes::BeginPin(Nodes::PinId(node.InputPins[0]), Nodes::PinKind::Input);
        Nodes::PinPivotAlignment(ImVec2(0.0f, 0.5f));
        Nodes::PinPivotSize(ImVec2(0, 0));
        PinIcon(color, frame.ConnectedPins.contains(node.InputPins[0]));
        document.PinY[node.InputPins[0]] = PinCenterY();
        Nodes::EndPin();
        ImGui::SameLine(0.0f, 1.0f);
        Nodes::BeginPin(Nodes::PinId(node.OutputPin), Nodes::PinKind::Output);
        Nodes::PinPivotAlignment(ImVec2(1.0f, 0.5f));
        Nodes::PinPivotSize(ImVec2(0, 0));
        PinIcon(color, frame.ConnectedPins.contains(node.OutputPin));
        document.PinY[node.OutputPin] = PinCenterY();
        Nodes::EndPin();
        ImGui::PopID();
        Nodes::EndNode();
        Nodes::PopStyleVar(2);
    }

    // ---- 診断とノードの負荷（2026-11 QoL）
    bool showNodeCosts = true;

    MaterialNodeCost FunctionCost(const MaterialGraph& graph, uint64_t function, int depth)
    {
        MaterialNodeCost total;
        const auto* body = graph.FindFunction(function);
        if (!body || depth > 16)
        {
            return total;
        }
        for (const auto& inner : body->Nodes)
        {
            const auto cost = inner.Kind == Kind::FunctionCall ? FunctionCost(*body, inner.Reference, depth + 1)
                                                               : MaterialGraph::EstimateCost(inner);
            total.Instructions += cost.Instructions;
            total.Samples += cost.Samples;
        }
        return total;
    }

    // コンパイルエラーの文中の「node 123」からノード ID を取り出す
    uint64_t ErrorNodeId(const std::string& message)
    {
        for (size_t at = message.find("node "); at != std::string::npos; at = message.find("node ", at + 5))
        {
            size_t end = at + 5;
            uint64_t id = 0;
            while (end < message.size() && message[end] >= '0' && message[end] <= '9')
            {
                id = id * 10 + static_cast<uint64_t>(message[end] - '0');
                ++end;
            }
            if (end > at + 5)
            {
                return id;
            }
        }
        return 0;
    }

    void RefreshDiagnostics(GraphDocument& document)
    {
        if (document.DiagnosticRevision == document.Graph.Revision &&
            document.DiagnosticProgramError == document.Program.Error)
        {
            return;
        }
        document.DiagnosticRevision = document.Graph.Revision;
        document.DiagnosticProgramError = document.Program.Error;
        document.Diagnostics.clear();
        document.Costs.clear();
        document.TotalCost = {};
        document.DiagnosticErrors = 0;
        document.DiagnosticWarnings = 0;
        for (auto& diagnostic : document.Graph.Diagnose())
        {
            (diagnostic.Error ? document.DiagnosticErrors : document.DiagnosticWarnings)++;
            document.Diagnostics[diagnostic.Node].push_back(std::move(diagnostic));
        }
        if (const uint64_t failed = ErrorNodeId(document.Program.Error); failed && document.Graph.FindNode(failed))
        {
            document.Diagnostics[failed].push_back({failed, true, document.Program.Error});
            ++document.DiagnosticErrors;
        }
        for (const auto& node : document.Graph.Nodes)
        {
            const auto cost = node.Kind == Kind::FunctionCall ? FunctionCost(document.Graph, node.Reference, 0)
                                                              : MaterialGraph::EstimateCost(node);
            document.Costs[node.Id] = cost;
            document.TotalCost.Instructions += cost.Instructions;
            document.TotalCost.Samples += cost.Samples;
        }
    }

    // ノードの外側：診断の枠とアイコン、負荷の目安（右上）
    void DrawNodeAnnotations(GraphDocument& document, const MaterialGraphNode& node, const FrameInfo& frame)
    {
        const auto id = Nodes::NodeId(node.Id);
        const ImVec2 position = Nodes::GetNodePosition(id);
        const ImVec2 size = Nodes::GetNodeSize(id);
        if (size.x <= 0.0f)
        {
            return;
        }
        const auto& style = Nodes::GetStyle();
        const auto diagnostics = document.Diagnostics.find(node.Id);
        if (diagnostics != document.Diagnostics.end() && !diagnostics->second.empty())
        {
            bool error = false;
            std::string text;
            for (const auto& item : diagnostics->second)
            {
                error |= item.Error;
                text += (item.Error ? "[エラー] " : "[警告] ") + item.Message + "\n";
            }
            const bool bypassOnly = !error && diagnostics->second.size() == 1 && node.Bypassed;
            const ImU32 color = error ? IM_COL32(235, 64, 52, 255) : (bypassOnly ? IM_COL32(230, 150, 40, 200)
                                                                                 : IM_COL32(240, 190, 40, 255));
            ImDrawList* background = Nodes::GetNodeBackgroundDrawList(id);
            background->AddRect(ImVec2(position.x - 3.0f, position.y - 3.0f),
                                ImVec2(position.x + size.x + 3.0f, position.y + size.y + 3.0f), color,
                                style.NodeRounding + 3.0f, 0, error ? 2.5f : 1.5f);
            if (!bypassOnly)
            {
                ImDrawList* draw = ImGui::GetWindowDrawList();
                const ImVec2 center(position.x + size.x, position.y);
                draw->AddCircleFilled(center, 8.0f, color);
                draw->AddText(ImVec2(center.x - ImGui::CalcTextSize("!").x * 0.5f, center.y - ImGui::GetFontSize() * 0.5f),
                              IM_COL32(20, 20, 20, 255), "!");
            }
            if (frame.Hovered == node.Id)
            {
                text.pop_back();
                CanvasTooltip("%s", text.c_str());
            }
        }
        if (showNodeCosts)
        {
            const auto cost = document.Costs.find(node.Id);
            if (cost != document.Costs.end() && (cost->second.Instructions > 0 || cost->second.Samples > 0))
            {
                char label[48];
                if (cost->second.Samples > 0)
                {
                    snprintf(label, sizeof(label), "~%d  T%d", cost->second.Instructions, cost->second.Samples);
                }
                else
                {
                    snprintf(label, sizeof(label), "~%d", cost->second.Instructions);
                }
                const int weight = cost->second.Instructions + cost->second.Samples * 8;
                const ImU32 color = weight >= 100 ? IM_COL32(255, 90, 80, 255)
                                  : weight >= 25  ? IM_COL32(240, 200, 80, 255)
                                                  : IM_COL32(150, 150, 150, 220);
                const ImVec2 textSize = ImGui::CalcTextSize(label);
                const float right = position.x + size.x - (diagnostics != document.Diagnostics.end() ? 12.0f : 0.0f);
                ImGui::GetWindowDrawList()->AddText(ImVec2(right - textSize.x, position.y - textSize.y - 2.0f), color, label);
            }
        }
    }

    void DrawNode(GraphDocument& document, MaterialGraphNode& node, const FrameInfo& frame)
    {
        if (node.Kind == Kind::Group)
        {
            DrawCommentGroup(document, node);
            return;
        }
        if (node.Kind == Kind::Reroute)
        {
            DrawRerouteNode(document, node, frame);
            return;
        }
        const auto& definition = MaterialGraph::Definition(node.Kind);
        const float width = NodeWidth(node);
        const auto id = Nodes::NodeId(node.Id);
        const bool bypassed = node.Bypassed && document.Graph.CanBypass(node.Id);
        if (bypassed)
        {
            Nodes::PushStyleColor(Nodes::StyleColor_NodeBg, ImVec4(0.09f, 0.09f, 0.09f, 0.80f));
            Nodes::PushStyleColor(Nodes::StyleColor_NodeBorder, ImVec4(0.90f, 0.58f, 0.15f, 0.95f));
        }
        Nodes::BeginNode(id);
        ImGui::PushID(std::to_string(node.Id).c_str());
        const ImVec2 start = ImGui::GetCursorScreenPos();
        const float lineHeight = ImGui::GetTextLineHeight();

        // ---- ヘッダー（UE：色帯にタイトル。改名したノードは下段に種類名。右端にプレビューの開閉）
        const bool hasPreview = showNodePreviews && MaterialGraphPreview::HasPreview(node);
        // Material Output は既定でたたむ（反転の扱いは IsNodePreviewCollapsed 側でまとめて行う）
        const bool previewCollapsed = MaterialGraphPreview::IsNodePreviewCollapsed(document.Graph, node.Id);
        const auto* declaration = node.Kind == Kind::NamedRerouteUsage ? document.Graph.FindNode(node.Reference) : nullptr;
        const char* title = node.Kind == Kind::NamedRerouteUsage
            ? (declaration ? declaration->Name.c_str() : "未接続の Named Reroute") : node.Name.c_str();
        std::string titleText = title;
        if (bypassed)
        {
            titleText += " (Bypass)";
        }
        else if (node.Kind == Kind::NamedRerouteDeclaration && node.PortType >= MaterialGraphType::Scalar &&
                 node.PortType <= MaterialGraphType::Vector4)
        {
            static const char* fixed[] = {"", "Scalar", "Vector2", "Vector3", "Vector4"};
            titleText += std::string(" : ") + fixed[static_cast<int>(node.PortType)];
        }
        ImGui::Dummy(ImVec2(0.0f, 1.0f));
        GraphVisuals::HeaderText(titleText.c_str(), bypassed ? IM_COL32(150, 150, 150, 255) : IM_COL32(255, 255, 255, 255));
        if (node.Kind == Kind::FunctionCall)
        {
            CanvasTooltip("ダブルクリックで関数を開く");
        }
        else if (node.Kind == Kind::NamedRerouteUsage)
        {
            CanvasTooltip(declaration ? "ダブルクリックで宣言元へ移動" : "右クリックから宣言元を選択");
        }
        else if (node.Name != definition.Name)
        {
            CanvasTooltip("%s", definition.Name);
        }
        float headerBottom = ImGui::GetItemRectMax().y;
        if (node.Kind != Kind::NamedRerouteUsage && node.Name != definition.Name)
        {
            // 改名したノードの種類名は、小さく薄く（主役は名前）
            ImGui::SetCursorScreenPos(ImVec2(start.x, headerBottom));
            ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 0.82f);
            GraphVisuals::HeaderText(definition.Name, bypassed ? IM_COL32(110, 110, 110, 255) : IM_COL32(150, 165, 182, 200));
            ImGui::PopFont();
            headerBottom = ImGui::GetItemRectMax().y;
        }
        if (hasPreview)
        {
            const float buttonSize = lineHeight + 2.0f;
            ImGui::SetCursorScreenPos(ImVec2(start.x + width - buttonSize + 2.0f, start.y));
            if (ImGui::InvisibleButton("##PreviewToggle", ImVec2(buttonSize, buttonSize)))
            {
                MaterialGraphPreview::ToggleNodePreview(document.Graph, node.Id);
                // 開閉はグラフに保存する（保存し忘れても復元データに残る）
                document.Dirty = true;
                document.RecoveryDirty = true;
            }
            const ImVec2 buttonMin = ImGui::GetItemRectMin();
            const ImVec2 center(buttonMin.x + buttonSize * 0.5f, buttonMin.y + buttonSize * 0.5f + 1.0f);
            const float half = buttonSize * 0.22f;
            const ImU32 chevron = ImGui::IsItemHovered() ? IM_COL32(255, 255, 255, 255) : IM_COL32(200, 200, 200, 220);
            const float direction = previewCollapsed ? 1.0f : -1.0f;
            ImDrawList* draw = ImGui::GetWindowDrawList();
            draw->AddLine(ImVec2(center.x - half, center.y - direction * half * 0.5f),
                          ImVec2(center.x, center.y + direction * half * 0.5f), chevron, 1.8f);
            draw->AddLine(ImVec2(center.x, center.y + direction * half * 0.5f),
                          ImVec2(center.x + half, center.y - direction * half * 0.5f), chevron, 1.8f);
            CanvasTooltip(previewCollapsed ? "プレビューを表示" : "プレビューを隠す");
            headerBottom = (std::max)(headerBottom, ImGui::GetItemRectMax().y - 2.0f);
        }
        ImGui::SetCursorScreenPos(ImVec2(start.x, headerBottom));
        ImGui::Dummy(ImVec2(width, 6.0f)); // ヘッダーの下の余白（ノード幅もここで確定）

        // ---- ピンの行（UE：入力は左、出力は右。最初の出力は 1 行目の入力と同じ高さ）
        const bool functionCall = node.Kind == Kind::FunctionCall;
        // 出力ピンを持たないノード：Function Output（関数の出口）と Named Reroute の宣言（入力専用。出力は Usage 側）
        const bool mainOutput = node.Kind != Kind::FunctionOutput && node.Kind != Kind::NamedRerouteDeclaration &&
                                node.OutputPin && (node.Kind == Kind::CustomHLSL || functionCall || node.SplitPins.empty());
        const bool functionInput = node.Kind == Kind::FunctionInput;
        const size_t inputRows = functionInput ? 0 : node.InputPins.size();
        const size_t outputRows = (mainOutput ? 1 : 0) + (functionInput ? 0 : node.SplitPins.size());
        const size_t rowCount = (std::max)(inputRows, outputRows);
        // Material Output：AO より後ろの詳細ピンは、未接続なら「詳細ピン」にまとめる（使うときだけ開く）
        const auto isFoldedOutputPin = [&](size_t input) {
            if (node.Kind != Kind::Output || showAllOutputPins || input >= node.InputPins.size())
            {
                return false;
            }
            if (input >= static_cast<size_t>(MaterialOutputPin::Density) && document.Graph.Settings.IsField())
                return false;
            return input > static_cast<size_t>(MaterialOutputPin::AO) && !frame.ConnectedPins.contains(node.InputPins[input]);
        };
        size_t foldedPins = 0;
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 6.0f));
        for (size_t row = 0; row < rowCount; ++row)
        {
            if (row >= outputRows && isFoldedOutputPin(row))
            {
                ++foldedPins;
                continue;
            }
            const float rowY = ImGui::GetCursorScreenPos().y;
            const bool hasInput = row < inputRows;
            if (hasInput)
            {
                const size_t i = row;
                const uint64_t pin = node.InputPins[i];
                const bool connected = frame.ConnectedPins.contains(pin);
                MaterialGraphType type = MaterialGraph::InputType(node, i);
                if (connected)
                {
                    const auto source = frame.InputSource.find(pin);
                    if (source != frame.InputSource.end())
                    {
                        type = frame.PinType(source->second, type);
                    }
                }
                // Material Output：マテリアルモードで使えないピンは灰色（接続も不可。既存の接続は無効になる）
                const char* inactiveReason =
                    node.Kind == Kind::Output && i < static_cast<size_t>(MaterialOutputPin::Count)
                        ? MaterialGraph::OutputPinInactiveReason(static_cast<MaterialOutputPin>(i), document.Graph.Settings)
                        : nullptr;
                Nodes::BeginPin(Nodes::PinId(pin), Nodes::PinKind::Input);
                Nodes::PinPivotAlignment(ImVec2(0.0f, 0.5f));
                Nodes::PinPivotSize(ImVec2(0, 0));
                const bool componentInput = MaterialGraph::IsComponentConstant(node.Kind) && node.Kind != Kind::Constant;
                const char* inputName = componentInput ? ComponentName(i) : InputName(node, i);
                // 未接続の汎用ピンは UE と同じく灰色、接続すると白
                const ImU32 inputColor = componentInput ? ImGui::ColorConvertFloat4ToU32(ComponentColor(i))
                                         : connected   ? PinColor(type)
                                                       : GraphVisuals::ShadeColor(PinColor(type), 0.68f);
                PinIcon(inactiveReason ? IM_COL32(90, 90, 96, 255) : inputColor, connected);
                document.PinY[pin] = PinCenterY();
                ImGui::SameLine(0.0f, 4.0f);
                if (inactiveReason)
                {
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.42f, 0.42f, 0.45f, 1.0f));
                    ImGui::TextUnformatted(inputName);
                    ImGui::PopStyleColor();
                }
                else if (componentInput)
                {
                    ImGui::TextColored(ComponentColor(i), "%s", inputName);
                }
                else
                {
                    ImGui::TextColored(connected ? ImVec4(0.95f, 0.95f, 0.95f, 1.0f) : ImVec4(0.74f, 0.74f, 0.74f, 1.0f), "%s",
                                       inputName);
                }
                Nodes::EndPin();
                if (inactiveReason)
                {
                    CanvasTooltip("%s%s", inactiveReason, connected ? "\n（接続は残っていますが使われません）" : "");
                }
                else if (node.Kind == Kind::Output && i == static_cast<size_t>(MaterialOutputPin::Displacement))
                {
                    CanvasTooltip("高さマップの Texture Sample、または Noise / Fractal Noise などの式を直接接続します。\n"
                                  "式は高さマップ（16 ビット、ベイク解像度）に自動で焼かれます。\n"
                                  "値（0〜1）に Displacement Scale を掛け、頂点を法線方向に動かします（Nanite で動的に細分化）。");
                }
                else if (node.Kind == Kind::FlowMap && i == 1)
                {
                    CanvasTooltip("Linear の Texture Sample を接続します。R は U、G は V の流れです。\n"
                                  "0.5 で停止、0.5 より小さいと負方向、大きいと正方向に流れます。");
                }
                // 未接続の Scalar ピン：横に数値ボックス（UE と同じ。接続すると隠れる）
                if (!connected && MaterialGraph::IsComponentConstant(node.Kind))
                {
                    DrawComponentValueBox(document, node, i); // 定数の成分（UE の Constant の値）
                }
                else if (!connected && !inactiveReason && MaterialGraph::IsPinVectorEditable(node.Kind, i))
                {
                    DrawPinVectorBox(document, node, i);
                }
                else if (!connected && !inactiveReason && MaterialGraph::IsPinValueEditable(node.Kind, i))
                {
                    DrawPinValueBox(document, node, i);
                }
            }
            if (row >= outputRows)
            {
                continue;
            }
            if (!(mainOutput && row == 0))
            {
                DrawSplitOutputPin(document, node, row - (mainOutput ? 1 : 0), frame, start.x, width, rowY, hasInput);
                continue;
            }
            const auto type = frame.PinType(node.OutputPin);
            const char* outputName = functionCall ? node.FunctionOutputs[0].Name.c_str() : nullptr;
            const float outputLabelWidth = outputName ? ImGui::CalcTextSize(outputName).x + 4.0f : 0.0f;
            float x = start.x + width - PinIconWidth() - outputLabelWidth;
            if (hasInput)
            {
                ImGui::SameLine(0.0f, 0.0f);
                x = (std::max)(x, ImGui::GetCursorScreenPos().x + 12.0f);
            }
            ImGui::SetCursorScreenPos(ImVec2(x, rowY));
            Nodes::BeginPin(Nodes::PinId(node.OutputPin), Nodes::PinKind::Output);
            Nodes::PinPivotAlignment(ImVec2(1.0f, 0.5f));
            Nodes::PinPivotSize(ImVec2(0, 0));
            if (outputName)
            {
                ImGui::TextUnformatted(outputName);
                ImGui::SameLine(0.0f, 4.0f);
            }
            PinIcon(PinColor(type), frame.ConnectedPins.contains(node.OutputPin));
            document.PinY[node.OutputPin] = PinCenterY();
            Nodes::EndPin();
            CanvasTooltip("出力: %s%s", TypeName(type),
                          document.Graph.CanSplitOutput(node.Id) ? "\n右クリック →「ピンを分割」で X / Y / Z / W に分けられます" : "");
        }
        ImGui::PopStyleVar();
        if (foldedPins > 0 || (node.Kind == Kind::Output && showAllOutputPins))
        {
            char label[64];
            snprintf(label, sizeof(label), foldedPins > 0 ? "▸ 詳細ピン (%zu)" : "▾ 詳細ピンをたたむ", foldedPins);
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
            if (ImGui::SmallButton(label))
            {
                showAllOutputPins = !showAllOutputPins;
            }
            ImGui::PopStyleColor(2);
            CanvasTooltip("Height / POM / 透過 / ディスプレイスメントなど、使っていないピンの表示を切り替えます");
        }

        if (rowCount > 0)
        {
            ImGui::Dummy(ImVec2(0.0f, 1.0f));
        }
        DrawValueEditors(document, node, width);

        // ---- プレビュー（高さを指定している場合は、残りの高さをプレビュー / 余白に使う）
        const float fixedHeight = NodeHeight(node);
        const float used = ImGui::GetCursorScreenPos().y - start.y;
        if (hasPreview && !previewCollapsed)
        {
            ImGui::Dummy(ImVec2(0.0f, 2.0f));
            const float previewHeight = fixedHeight > 0.0f ? (std::max)(fixedHeight - used - 8.0f, 24.0f) : width;
            MaterialGraphPreview::DrawNodePreview(document.Graph, node, width, previewHeight);
        }
        else
        {
            const float pad = fixedHeight > 0.0f ? (std::max)(fixedHeight - used, 6.0f) : 6.0f;
            ImGui::Dummy(ImVec2(width, pad));
        }
        DrawResizeHandles(document, node, start, ImGui::GetCursorScreenPos().y - ImGui::GetStyle().ItemSpacing.y);
        ImGui::PopID();
        Nodes::EndNode();
        if (bypassed)
        {
            Nodes::PopStyleColor(2);
        }

        // ---- ヘッダーの色帯（画面外のノードは影とヘッダー装飾の頂点生成を省略する）
        const ImVec2 position = Nodes::GetNodePosition(id);
        const ImVec2 size = Nodes::GetNodeSize(id);
        const float cullMargin = 24.0f;
        const bool nodeVisible = position.x + size.x + cullMargin >= document.CanvasVisibleMin.x &&
                                 position.x - cullMargin <= document.CanvasVisibleMax.x &&
                                 position.y + size.y + cullMargin >= document.CanvasVisibleMin.y &&
                                 position.y - cullMargin <= document.CanvasVisibleMax.y;
        if (size.x > 0.0f && nodeVisible)
        {
            const auto& style = Nodes::GetStyle();
            ImDrawList* background = Nodes::GetNodeBackgroundDrawList(id);
            const float inset = style.NodeBorderWidth * 0.5f;
            const ImVec2 headerMin(position.x + inset, position.y + inset);
            const ImVec2 headerMax(position.x + size.x - inset, headerBottom + 4.0f);
            ImU32 color = Category(node.Kind).Color;
            if (bypassed)
            {
                color = IM_COL32(70, 70, 70, 255);
            }
            GraphVisuals::DrawNodeShadow(background, position, ImVec2(position.x + size.x, position.y + size.y),
                                         style.NodeRounding);
            GraphVisuals::PaintHeader(background, headerMin, headerMax, color, style.NodeRounding);
        }
        if (nodeVisible)
        {
            DrawNodeComment(node);
            DrawNodeAnnotations(document, node, frame);
        }
    }

    // ピンの右クリックメニュー（UE と同じ：出力は「ピンを分割 / 統合」、入力は「既定値に戻す」）
    uint64_t AddNodeAt(GraphDocument& document, Kind kind, ImVec2 position, uint64_t reference = 0);

    const char* NodeSearchAliases(Kind kind);

    std::vector<uint64_t> SelectedNodeIds()
    {
        std::vector<Nodes::NodeId> selection(static_cast<size_t>((std::max)(Nodes::GetSelectedObjectCount(), 0)));
        const int count = selection.empty() ? 0 : Nodes::GetSelectedNodes(selection.data(), static_cast<int>(selection.size()));
        std::vector<uint64_t> result;
        for (int i = 0; i < count; ++i)
        {
            result.push_back(selection[i].Get());
        }
        return result;
    }

    // バイパスの切り替え（選択中のノードすべて。1 つでも無効なら有効化、全部有効なら解除）
    void ToggleBypass(GraphDocument& document, std::span<const uint64_t> nodes)
    {
        bool enable = false;
        for (const auto id : nodes)
        {
            const auto* node = document.Graph.FindNode(id);
            enable |= node && document.Graph.CanBypass(id) && !node->Bypassed;
        }
        const auto before = document.Graph;
        bool changed = false;
        for (const auto id : nodes)
        {
            changed |= document.Graph.SetBypassed(id, enable);
        }
        if (changed)
        {
            PushHistory(document, before);
        }
    }

    bool IsReplaceableKind(Kind kind)
    {
        const char* category = Category(kind).Name;
        return !IsInterfaceNode(kind) && kind != Kind::Group && kind != Kind::DisplacementMapping &&
               kind != Kind::FunctionCall && kind != Kind::NamedRerouteUsage && kind != Kind::NamedRerouteDeclaration &&
               strcmp(category, "Legacy") != 0;
    }

    // ノードの右クリック：バイパス / 置き換え / 選択範囲の線を無線化
    void DrawQualityOfLifeNodeMenu(GraphDocument& document)
    {
        const auto* node = document.Graph.FindNode(document.ContextNode);
        const auto selection = SelectedNodeIds();
        if (node && document.Graph.CanBypass(node->Id))
        {
            if (EditorMenus::MenuItem(VectorIcons::Icon::Hidden, "バイパス", "Ctrl+B", node->Bypassed))
            {
                const std::vector<uint64_t> targets = selection.empty() ? std::vector<uint64_t>{node->Id} : selection;
                ToggleBypass(document, targets);
            }
            ImGui::SetItemTooltip("入力 0 をそのまま出力へ通します（効果の有無を比べるとき用）");
        }
        if (node && IsReplaceableKind(node->Kind) && node->Kind != Kind::CustomHLSL &&
            EditorMenus::Menu(VectorIcons::Icon::Refresh, "別ノードに置き換え", true))
        {
            if (ImGui::IsWindowAppearing())
            {
                document.ReplaceSearch[0] = '\0';
                ImGui::SetKeyboardFocusHere();
            }
            ImGui::SetNextItemWidth(200.0f);
            const bool enter = ImGui::InputTextWithHint("##ReplaceSearch", "ノードを検索", document.ReplaceSearch,
                                                        sizeof(document.ReplaceSearch), ImGuiInputTextFlags_EnterReturnsTrue);
            ImGuiTextFilter filter(document.ReplaceSearch);
            // 同じカテゴリを先に出す
            const char* ownCategory = Category(node->Kind).Name;
            int shown = 0;
            Kind chosenKind = node->Kind;
            for (int pass = 0; pass < 2 && shown < 40; ++pass)
            {
                for (const auto& definition : MaterialGraph::Definitions())
                {
                    if (!IsReplaceableKind(definition.Kind) || definition.Kind == node->Kind ||
                        (strcmp(Category(definition.Kind).Name, ownCategory) == 0) != (pass == 0))
                    {
                        continue;
                    }
                    const std::string text = std::string(definition.Name) + " " + NodeSearchAliases(definition.Kind);
                    if (!filter.PassFilter(text.c_str()) || (pass == 1 && !filter.IsActive()))
                    {
                        continue;
                    }
                    if (EditorMenus::MenuItem(VectorIcons::Icon::Node, definition.Name, Category(definition.Kind).Name,
                                              false, true, Category(definition.Kind).Color) ||
                        (enter && shown == 0))
                    {
                        chosenKind = definition.Kind;
                    }
                    if (++shown >= 40)
                    {
                        break;
                    }
                }
            }
            if (!filter.IsActive())
            {
                ImGui::TextDisabled("（検索すると他のカテゴリも出ます）");
            }
            ImGui::EndMenu();
            if (chosenKind != node->Kind)
            {
                const auto before = document.Graph;
                const uint64_t replaced = document.Graph.ReplaceNode(document.ContextNode, chosenKind);
                if (replaced)
                {
                    PushHistory(document, before);
                    document.RestorePositions = true;
                    document.PendingSelection = {replaced};
                    document.ContextNode = replaced;
                    ImGui::CloseCurrentPopup();
                }
                else
                {
                    document.Error = "このノードには置き換えられません。";
                }
            }
        }
        if (selection.size() > 1)
        {
            const auto boundary = document.Graph.BoundaryLinks(selection);
            if (EditorMenus::MenuItem(VectorIcons::Icon::Reroute, "選択範囲の外への線を Named Reroute に変換", nullptr,
                                      false, !boundary.empty()))
            {
                const auto before = document.Graph;
                const auto declarations = document.Graph.ConvertLinksToNamedReroute(boundary);
                if (!declarations.empty())
                {
                    PushHistory(document, before);
                    document.RestorePositions = true;
                }
            }
            ImGui::SetItemTooltip("選択したノードと外側をつなぐ長い線を、宣言 + Usage の無線に置き換えます");
        }
    }

    // ---- 名前の変更（右クリックメニュー / F2 共通）
    // Named Reroute Usage は宣言の名前を変える（全 Usage に反映）。Material Function は定義と全呼び出しを変える
    uint64_t RenameTarget(const MaterialGraph& graph, uint64_t id)
    {
        const auto* node = graph.FindNode(id);
        if (!node || node->Kind == Kind::Output)
        {
            return 0;
        }
        if (node->Kind == Kind::NamedRerouteUsage)
        {
            const auto* declaration = graph.FindNode(node->Reference);
            return declaration && declaration->Kind == Kind::NamedRerouteDeclaration ? declaration->Id : 0;
        }
        return id;
    }

    bool RenameGraphNode(GraphDocument& document, uint64_t id, const char* text)
    {
        auto* node = document.Graph.FindNode(id);
        if (!node || !text || text[0] == '\0' || node->Name == text)
        {
            return false;
        }
        PushHistory(document, document.Graph);
        if (node->Kind == Kind::FunctionCall)
        {
            document.Graph.RenameFunction(node->Reference, text);
            return true;
        }
        node = document.Graph.FindNode(id);
        node->Name = node->Kind == Kind::NamedRerouteDeclaration ? document.Graph.UniqueRerouteName(text, id)
                                                                   : std::string(text);
        ++document.Graph.Revision;
        return true;
    }

    // F2：選択中の 1 ノードの名前を編集する（コメントはタイトルをその場で編集）
    void BeginRenameSelected(GraphDocument& document)
    {
        Nodes::NodeId selected[2];
        if (Nodes::GetSelectedNodes(selected, 2) != 1)
        {
            return;
        }
        const auto* node = document.Graph.FindNode(selected[0].Get());
        if (!node)
        {
            return;
        }
        if (node->Kind == Kind::Group)
        {
            document.EditingComment = node->Id;
            snprintf(document.CommentBuffer, sizeof(document.CommentBuffer), "%s", node->Name.c_str());
            return;
        }
        const uint64_t target = RenameTarget(document.Graph, node->Id);
        if (const auto* renamed = document.Graph.FindNode(target))
        {
            document.RenamingNode = target;
            snprintf(document.Rename, sizeof(document.Rename), "%s", renamed->Name.c_str());
            document.OpenRenamePopup = true;
        }
    }

    void DrawRenamePopup(GraphDocument& document)
    {
        if (document.OpenRenamePopup)
        {
            document.OpenRenamePopup = false;
            ImGui::OpenPopup("RenameMaterialNode");
        }
        if (!ImGui::BeginPopup("RenameMaterialNode"))
        {
            document.RenamingNode = 0;
            return;
        }
        const auto* node = document.Graph.FindNode(document.RenamingNode);
        if (!node)
        {
            ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
            return;
        }
        ImGui::TextDisabled("%s", node->Kind == Kind::NamedRerouteDeclaration ? "Named Reroute の名前（全 Usage に反映）"
                                  : node->Kind == Kind::FunctionCall           ? "Material Function の名前"
                                                                               : "ノード名");
        if (ImGui::IsWindowAppearing())
        {
            ImGui::SetKeyboardFocusHere();
        }
        ImGui::SetNextItemWidth(260.0f);
        if (ImGui::InputText("##RenameNode", document.Rename, sizeof(document.Rename),
                             ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll))
        {
            RenameGraphNode(document, document.RenamingNode, document.Rename);
            document.RenamingNode = 0;
            ImGui::CloseCurrentPopup();
        }
        else if (ImGui::IsKeyPressed(ImGuiKey_Escape, false))
        {
            document.RenamingNode = 0;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    // 関数ライブラリ（定義は後半）
    constexpr char kFunctionPayload[] = "MATERIAL_FUNCTION_FILE";
    uint64_t PlaceLibraryFunction(GraphDocument& document, const std::filesystem::path& path, ImVec2 position);
    bool SaveFunctionToLibrary(GraphDocument& document, uint64_t function);

    // ---- Material Function / Named Reroute のノードメニュー（右クリック）
    // contextNode はこの関数の中で無効になることがあるので、操作後は ID から引き直す
    void DrawGraphStructureMenu(GraphDocument& document, MaterialGraphNode* contextNode)
    {
        if (!contextNode)
        {
            return;
        }
        const uint64_t nodeId = contextNode->Id;
        const auto apply = [&](const MaterialGraph& before, bool ok) {
            if (ok)
            {
                PushHistory(document, before);
                document.RestorePositions = true;
            }
        };
        switch (contextNode->Kind)
        {
            case Kind::FunctionCall: {
                const uint64_t function = contextNode->Reference;
                const size_t uses = document.Graph.FunctionUseCount(function);
                if (EditorMenus::Menu(VectorIcons::Icon::Function, "Material Function", true))
                {
                    if (EditorMenus::MenuItem(VectorIcons::Icon::Graph, "関数をインライン展開", nullptr, false, function != 0))
                    {
                        FinishEdits(document);
                        const auto before = document.Graph;
                        apply(before, document.Graph.InlineFunctionCall(nodeId, document.Error));
                    }
                    if (EditorMenus::MenuItem(VectorIcons::Icon::Duplicate, "この呼び出し専用に複製", nullptr, false, uses > 1))
                    {
                        const auto before = document.Graph;
                        const uint64_t copy = document.Graph.MakeFunctionCallUnique(nodeId);
                        apply(before, copy != 0);
                        if (copy)
                        {
                            document.OpenFunction = copy;
                        }
                    }
                    if (EditorMenus::MenuItem(VectorIcons::Icon::Duplicate, "関数を複製して配置"))
                    {
                        const auto before = document.Graph;
                        const uint64_t copy = document.Graph.DuplicateFunction(function);
                        if (copy)
                        {
                            AppendHistory(document, before);
                            const auto* call = document.Graph.FindNode(nodeId);
                            const ImVec2 at = call ? ImVec2(call->Position[0] + 40.0f, call->Position[1] + 40.0f)
                                                   : document.AddPosition;
                            if (AddNodeAt(document, Kind::FunctionCall, at, copy))
                            {
                                document.Undo.pop_back();
                            }
                        }
                    }
                    if (EditorMenus::MenuItem(VectorIcons::Icon::Save, "ファイルへ書き出す (*.mfunc)..."))
                    {
                        const auto* body = document.Graph.FindFunction(function);
                        std::filesystem::path path;
                        const std::wstring name =
                            body ? std::filesystem::u8path(body->FunctionName).wstring() : std::wstring(L"MaterialFunction");
                        if (body && ProceduralIO::SaveFileDialog(L"Material Function (*.mfunc)\0*.mfunc\0", L"mfunc", name, path))
                        {
                            if (document.Graph.ExportFunction(function, path, document.Error))
                            {
                                const auto file = path.filename().u8string();
                                document.Status = "Material Function を書き出しました: " + std::string(file.begin(), file.end());
                            }
                        }
                    }
                    ImGui::Separator();
                    if (EditorMenus::MenuItem(VectorIcons::Icon::Save, "関数ライブラリに保存"))
                    {
                        SaveFunctionToLibrary(document, function);
                    }
                    ImGui::SetItemTooltip("<アセット>/MaterialFunctions に *.mfunc として保存し、他のマテリアルから使えるようにします");
                    {
                        const auto* body = document.Graph.FindFunction(function);
                        const std::filesystem::path source =
                            body && !body->FunctionSource.empty() ? std::filesystem::u8path(body->FunctionSource)
                                                                  : std::filesystem::path();
                        std::error_code missing;
                        const bool available = !source.empty() && std::filesystem::exists(source, missing);
                        const std::string sourceText = body ? body->FunctionSource : std::string();
                        if (EditorMenus::MenuItem(VectorIcons::Icon::Refresh, "ライブラリの最新版で更新", nullptr,
                                                  false, available))
                        {
                            const auto before = document.Graph;
                            const bool reloaded = document.Graph.ReloadFunctionFromFile(function, source, document.Error);
                            apply(before, reloaded);
                            if (reloaded)
                            {
                                document.Status = "関数をライブラリの最新版に更新しました（呼び出し " +
                                                  std::to_string(uses) + " 個）";
                            }
                        }
                        ImGui::SetItemTooltip("%s", available ? sourceText.c_str()
                                                              : "ライブラリから取り込んだ関数ではありません");
                    }
                    ImGui::Separator();
                    const std::string remove = "関数定義を削除（呼び出し " + std::to_string(uses) + " 個も削除）";
                    if (EditorMenus::MenuItem(VectorIcons::Icon::Delete, remove.c_str()))
                    {
                        const auto before = document.Graph;
                        apply(before, document.Graph.RemoveFunction(function));
                    }
                    ImGui::EndMenu();
                }
                break;
            }
            case Kind::FunctionInput:
            case Kind::FunctionOutput: {
                if (contextNode->Reference != 0 || document.Graph.FunctionId == 0)
                {
                    break;
                }
                static const char* types[] = {"Scalar", "Vector2", "Vector3", "Vector4"};
                if (EditorMenus::Menu(VectorIcons::Icon::Variable, "ポートの型", true))
                {
                    for (int i = 0; i < 4; ++i)
                    {
                        const auto type = static_cast<MaterialGraphType>(i + 1);
                        if (EditorMenus::MenuItem(VectorIcons::Icon::Variable, types[i], nullptr,
                                                  contextNode->PortType == type))
                        {
                            const auto before = document.Graph;
                            apply(before, document.Graph.SetFunctionPortType(nodeId, type));
                            break;
                        }
                    }
                    ImGui::EndMenu();
                }
                if (EditorMenus::MenuItem(VectorIcons::Icon::ArrowUp, "ピン順を上へ"))
                {
                    const auto before = document.Graph;
                    apply(before, document.Graph.MoveFunctionPort(nodeId, -1));
                }
                if (EditorMenus::MenuItem(VectorIcons::Icon::ArrowDown, "ピン順を下へ"))
                {
                    const auto before = document.Graph;
                    apply(before, document.Graph.MoveFunctionPort(nodeId, 1));
                }
                break;
            }
            case Kind::NamedRerouteDeclaration: {
                const auto usages = document.Graph.NamedRerouteUsages(nodeId);
                if (EditorMenus::Menu(VectorIcons::Icon::Variable, "型を固定", true))
                {
                    static const char* types[] = {"自動（入力に合わせる）", "Scalar", "Vector2", "Vector3", "Vector4"};
                    for (int i = 0; i < 5; ++i)
                    {
                        const auto type = static_cast<MaterialGraphType>(i);
                        const auto* declaration = document.Graph.FindNode(nodeId);
                        if (declaration && EditorMenus::MenuItem(VectorIcons::Icon::Variable, types[i], nullptr,
                                                                 declaration->PortType == type))
                        {
                            PushHistory(document, document.Graph);
                            document.Graph.FindNode(nodeId)->PortType = type;
                            ++document.Graph.Revision;
                        }
                    }
                    ImGui::EndMenu();
                }
                ImGui::SetItemTooltip("固定した型と違う値が流れたら、ノードに警告を出します");
                if (EditorMenus::MenuItem(VectorIcons::Icon::Add, "Usage ノードを追加"))
                {
                    const auto* declaration = document.Graph.FindNode(nodeId);
                    const ImVec2 at = declaration
                        ? ImVec2(declaration->Position[0] + 220.0f, declaration->Position[1] + 60.0f * static_cast<float>(usages.size() + 1))
                        : document.AddPosition;
                    AddNodeAt(document, Kind::NamedRerouteUsage, at, nodeId);
                }
                const std::string select = "Usage をすべて選択（" + std::to_string(usages.size()) + " 個）";
                if (EditorMenus::MenuItem(VectorIcons::Icon::SelectAll, select.c_str(), nullptr, false,
                                          !usages.empty()))
                {
                    document.PendingSelection = usages;
                    document.PendingSelection.push_back(nodeId);
                }
                if (EditorMenus::MenuItem(VectorIcons::Icon::Reroute, "通常の Reroute に戻す（線で接続）"))
                {
                    const auto before = document.Graph;
                    apply(before, document.Graph.ConvertNamedToReroute(nodeId));
                }
                break;
            }
            case Kind::Reroute: {
                if (EditorMenus::MenuItem(VectorIcons::Icon::Reroute, "Named Reroute に変換"))
                {
                    const auto before = document.Graph;
                    const std::string name = contextNode->Name == MaterialGraph::Definition(Kind::Reroute).Name
                        ? std::string("Reroute") : contextNode->Name;
                    apply(before, document.Graph.ConvertRerouteToNamed(nodeId, name) != 0);
                }
                break;
            }
            default:
                break;
        }
    }

    void DrawPinMenu(GraphDocument& document)
    {
        bool input = false;
        size_t index = 0;
        const auto* pinNode = document.Graph.FindPinNode(document.ContextPin, &input, &index);
        if (!pinNode)
        {
            ImGui::CloseCurrentPopup();
            return;
        }
        const uint64_t nodeId = pinNode->Id;
        EditorMenus::Section("ピンの操作");
        if (!input)
        {
            const auto type = document.Graph.PinOutputType(document.ContextPin);
            if (type >= MaterialGraphType::Scalar && type <= MaterialGraphType::Vector4 &&
                EditorMenus::MenuItem(VectorIcons::Icon::Reroute, "Named Reroute の宣言を作成"))
            {
                document.PendingConnectPin = document.ContextPin;
                AddNodeAt(document, Kind::NamedRerouteDeclaration, document.AddPosition);
                return;
            }
            if (index == 0)
            {
                const int count = static_cast<int>(document.Graph.ResolveOutputType(nodeId));
                static const char* labels[] = {"ピンを分割", "ピンを分割", "ピンを分割（X / Y）", "ピンを分割（X / Y / Z）",
                                               "ピンを分割（X / Y / Z / W）"};
                if (EditorMenus::MenuItem(VectorIcons::Icon::Unlink, labels[std::clamp(count, 0, 4)], nullptr, false,
                                          document.Graph.CanSplitOutput(nodeId)))
                {
                    const auto before = document.Graph;
                    if (document.Graph.SplitOutput(nodeId, document.Error))
                    {
                        PushHistory(document, before);
                        document.Dirty = true;
                        document.RecoveryDirty = true;
                    }
                }
                ImGui::SetItemTooltip("float2 以上の出力を、同じノードの X / Y / Z / W ピンに分けます\n"
                                      "（今の出力の接続は外れます。Ctrl+Z で戻せます）");
            }
            else
            {
                const bool fixedChannels = pinNode->Kind == Kind::BreakVector || pinNode->Kind == Kind::UnpackORM ||
                                           pinNode->Kind == Kind::FunctionCall;
                if (EditorMenus::MenuItem(VectorIcons::Icon::Link, "ピンを統合", nullptr, false, !fixedChannels))
                {
                    const auto before = document.Graph;
                    if (document.Graph.RecombineOutput(nodeId))
                    {
                        PushHistory(document, before);
                        document.Dirty = true;
                        document.RecoveryDirty = true;
                    }
                }
                ImGui::SetItemTooltip(fixedChannels ? "このノードの出力はチャンネルごとに固定されています"
                                                    : "X / Y / Z / W を 1 つの出力に戻します\n"
                                                      "（成分ピンの接続は外れます）");
            }
        }
        else if (EditorMenus::MenuItem(VectorIcons::Icon::Undo, "既定値に戻す", nullptr, false,
                                       MaterialGraph::HasPinValue(*pinNode, index) ||
                                           MaterialGraph::HasPinVector(*pinNode, index)))
        {
            PushHistory(document, document.Graph);
            if (auto* node = document.Graph.FindNode(nodeId))
            {
                MaterialGraph::ClearPinOverride(*node, index);
            }
            ++document.Graph.Revision;
            document.Dirty = true;
            document.RecoveryDirty = true;
        }
        bool linked = false;
        std::vector<uint64_t> pinLinks;
        for (const auto& link : document.Graph.Links)
        {
            if (link.SourcePin == document.ContextPin || link.TargetPin == document.ContextPin)
            {
                linked = true;
                pinLinks.push_back(link.Id);
            }
        }
        // 入力ピンの今の値をパラメーターにする（UE の Promote to Parameter）
        if (input && !linked && pinNode->Kind != Kind::FunctionCall && pinNode->Kind != Kind::CustomHLSL &&
            pinNode->Kind != Kind::Reroute && EditorMenus::MenuItem(VectorIcons::Icon::Variable, "パラメーターに変換"))
        {
            const auto before = document.Graph;
            const uint64_t parameter = document.Graph.PromoteInputToParameter(nodeId, index, "");
            if (parameter)
            {
                PushHistory(document, before);
                document.RestorePositions = true;
                document.PendingSelection = {parameter};
                // そのまま名前を付けられるようにする
                document.RenamingNode = parameter;
                snprintf(document.Rename, sizeof(document.Rename), "%s", document.Graph.FindNode(parameter)->Name.c_str());
                document.OpenRenamePopup = true;
            }
        }
        if (linked && EditorMenus::MenuItem(VectorIcons::Icon::Reroute, "線を Named Reroute に変換"))
        {
            const auto before = document.Graph;
            const auto declarations = document.Graph.ConvertLinksToNamedReroute(pinLinks);
            if (!declarations.empty())
            {
                PushHistory(document, before);
                document.RestorePositions = true;
                document.PendingSelection = declarations;
            }
        }
        if (EditorMenus::MenuItem(VectorIcons::Icon::Unlink, "接続を切る", nullptr, false, linked))
        {
            const auto before = document.Graph;
            std::erase_if(document.Graph.Links, [&](const auto& link) {
                return link.SourcePin == document.ContextPin || link.TargetPin == document.ContextPin;
            });
            ++document.Graph.Revision;
            PushHistory(document, before);
            document.Dirty = true;
            document.RecoveryDirty = true;
        }
    }

    void CopySelection(GraphDocument& document)
    {
        copiedNodes.clear();
        copiedLinks.clear();
        copiedFunctions.clear();
        clipboardContext = document.Context;
        std::unordered_set<uint64_t> pins;
        for (const auto& node : document.Graph.Nodes)
        {
            if (!IsInterfaceNode(node.Kind) && Nodes::IsNodeSelected(Nodes::NodeId(node.Id)))
            {
                copiedNodes.push_back(node);
                if (node.Kind == Kind::FunctionCall)
                {
                    if (const auto* definition = document.Graph.FindFunction(node.Reference))
                    {
                        copiedFunctions.try_emplace(node.Reference, *definition);
                    }
                }
                pins.insert(node.OutputPin);
                pins.insert(node.InputPins.begin(), node.InputPins.end());
                pins.insert(node.SplitPins.begin(), node.SplitPins.end());
            }
        }
        for (const auto& link : document.Graph.Links)
        {
            if (pins.contains(link.SourcePin) && pins.contains(link.TargetPin))
            {
                copiedLinks.push_back(link);
            }
        }
    }

    void PasteSelection(GraphDocument& document)
    {
        if (copiedNodes.empty())
        {
            return;
        }
        MaterialGraph candidate = document.Graph;
        std::unordered_map<uint64_t, uint64_t> remappedPins;
        std::unordered_map<uint64_t, uint64_t> remappedNodes;
        std::unordered_map<uint64_t, uint64_t> remappedFunctions;
        std::vector<uint64_t> selection;
        for (const auto& source : copiedNodes)
        {
            const float x = source.Position[0] + 40;
            const float y = source.Position[1] + 40;
            uint64_t id = 0;
            if (source.Kind == Kind::FunctionCall)
            {
                auto [entry, inserted] = remappedFunctions.try_emplace(source.Reference, source.Reference);
                if (inserted && (clipboardContext != document.Context || !candidate.FindFunction(source.Reference)))
                {
                    const auto definition = copiedFunctions.find(source.Reference);
                    entry->second = definition != copiedFunctions.end() ? candidate.ImportFunction(definition->second) : 0;
                }
                id = candidate.AddFunctionCall(entry->second, x, y);
            }
            else
            {
                id = candidate.AddNode(source.Kind, x, y);
            }
            auto* destination = candidate.FindNode(id);
            if (!destination)
            {
                document.Error = "ノードの追加上限に達しました。";
                return;
            }
            destination->Name = source.Name;
            destination->Value = source.Value;
            destination->Texture = source.Texture;
            destination->GroupSize = source.GroupSize;
            destination->Width = source.Width;
            destination->Height = source.Height;
            destination->Comment = source.Comment;
            destination->PreviewCollapsed = source.PreviewCollapsed;
            destination->PinValues = source.PinValues;
            destination->PinVectors = source.PinVectors;
            if (source.Kind == Kind::CustomHLSL)
            {
                for (size_t i = 0; i < source.InputPins.size(); ++i)
                {
                    candidate.AddCustomPin(*destination, false);
                }
                for (size_t i = 0; i < source.SplitPins.size(); ++i)
                {
                    candidate.AddCustomPin(*destination, true);
                }
                destination->Custom = source.Custom;
            }
            else if (source.Kind != Kind::FunctionCall && !source.SplitPins.empty() && destination->SplitPins.empty())
            {
                // 分割をそのまま複製する（接続前で型が決まっていなくても、同じ成分数で分ける）
                std::string splitError;
                candidate.SplitOutput(id, splitError, static_cast<int>(source.SplitPins.size()));
                destination = candidate.FindNode(id);
            }
            remappedPins[source.OutputPin] = destination->OutputPin;
            for (size_t i = 0; i < source.SplitPins.size() && i < destination->SplitPins.size(); ++i)
            {
                remappedPins[source.SplitPins[i]] = destination->SplitPins[i];
            }
            for (size_t i = 0; i < source.InputPins.size(); ++i)
            {
                remappedPins[source.InputPins[i]] = destination->InputPins[i];
            }
            remappedNodes.emplace(source.Id, id);
            selection.push_back(id);
        }
        for (const auto& source : copiedNodes)
        {
            if (source.Kind != Kind::NamedRerouteUsage)
            {
                continue;
            }
            auto* usage = candidate.FindNode(remappedNodes.at(source.Id));
            if (const auto found = remappedNodes.find(source.Reference); found != remappedNodes.end())
            {
                usage->Reference = found->second;
            }
            else if (clipboardContext == document.Context)
            {
                const auto* declaration = candidate.FindNode(source.Reference);
                if (declaration && declaration->Kind == Kind::NamedRerouteDeclaration)
                {
                    usage->Reference = declaration->Id;
                }
            }
        }
        for (const auto& link : copiedLinks)
        {
            const auto sourcePin = remappedPins.find(link.SourcePin);
            const auto targetPin = remappedPins.find(link.TargetPin);
            if (sourcePin == remappedPins.end() || targetPin == remappedPins.end())
            {
                continue; // 複製先で成分数が合わなかった分割ピン
            }
            if (!candidate.Connect(sourcePin->second, targetPin->second, document.Error))
            {
                return;
            }
        }
        if (!candidate.Validate(document.Error))
        {
            return;
        }
        PushHistory(document, document.Graph);
        document.Graph = std::move(candidate);
        document.RestorePositions = true;
        document.PendingSelection = std::move(selection);
    }

    // ドラッグ中のノードが重なっている線（ノードを落とすと、その線の間に挿入する）
    uint64_t FindInsertLink(const GraphDocument& document, uint64_t nodeId)
    {
        const auto* node = document.Graph.FindNode(nodeId);
        if (!node || node->OutputPin == 0 || node->InputPins.empty() || node->Kind == Kind::Group ||
            node->Kind == Kind::NamedRerouteDeclaration || node->Kind == Kind::Output || !node->SplitPins.empty())
        {
            return 0;
        }
        std::unordered_set<uint64_t> pins(node->InputPins.begin(), node->InputPins.end());
        pins.insert(node->OutputPin);
        for (const auto& link : document.Graph.Links)
        {
            if (pins.contains(link.SourcePin) || pins.contains(link.TargetPin))
            {
                return 0; // 既に繋がっているノードは挿入しない
            }
        }
        const ImVec2 position = Nodes::GetNodePosition(Nodes::NodeId(nodeId));
        const ImVec2 size = Nodes::GetNodeSize(Nodes::NodeId(nodeId));
        const ImVec2 min(position.x + 6.0f, position.y + 6.0f);
        const ImVec2 max(position.x + size.x - 6.0f, position.y + size.y - 6.0f);
        if (max.x <= min.x || max.y <= min.y)
        {
            return 0;
        }
        const float strength = 120.0f; // DrawCanvas の LinkStrength と同じ
        const auto pinY = [&](uint64_t pin, const MaterialGraphNode& owner) {
            const auto found = document.PinY.find(pin);
            return found != document.PinY.end() ? found->second
                                                 : Nodes::GetNodePosition(Nodes::NodeId(owner.Id)).y + 12.0f;
        };
        for (const auto& link : document.Graph.Links)
        {
            const auto* source = document.Graph.FindPinNode(link.SourcePin);
            const auto* target = document.Graph.FindPinNode(link.TargetPin);
            if (!source || !target)
            {
                continue;
            }
            const ImVec2 sourcePosition = Nodes::GetNodePosition(Nodes::NodeId(source->Id));
            const ImVec2 sourceSize = Nodes::GetNodeSize(Nodes::NodeId(source->Id));
            const ImVec2 p0(sourcePosition.x + sourceSize.x, pinY(link.SourcePin, *source));
            const ImVec2 p3(Nodes::GetNodePosition(Nodes::NodeId(target->Id)).x, pinY(link.TargetPin, *target));
            const ImVec2 p1(p0.x + strength, p0.y);
            const ImVec2 p2(p3.x - strength, p3.y);
            for (int i = 1; i < 32; ++i)
            {
                const float t = static_cast<float>(i) / 32.0f;
                const float u = 1.0f - t;
                const float a = u * u * u, b = 3.0f * u * u * t, c = 3.0f * u * t * t, d = t * t * t;
                const ImVec2 point(a * p0.x + b * p1.x + c * p2.x + d * p3.x, a * p0.y + b * p1.y + c * p2.y + d * p3.y);
                if (point.x >= min.x && point.x <= max.x && point.y >= min.y && point.y <= max.y)
                {
                    return link.Id;
                }
            }
        }
        return 0;
    }

    void TrackPositions(GraphDocument& document)
    {
        bool moved = false;
        for (const auto& node : document.Graph.Nodes)
        {
            const auto position = Nodes::GetNodePosition(Nodes::NodeId(node.Id));
            moved |= std::abs(position.x - node.Position[0]) > 0.1f || std::abs(position.y - node.Position[1]) > 0.1f;
        }
        if (moved && !document.PendingMove)
        {
            document.PendingMove = document.Graph;
            // 1 つだけドラッグしているとき：線への挿入 / Alt で抜き取り
            const auto selection = SelectedNodeIds();
            document.DraggedNode = selection.size() == 1 && ImGui::IsMouseDown(ImGuiMouseButton_Left) ? selection[0] : 0;
            document.AltExtracted = false;
            if (document.DraggedNode && ImGui::GetIO().KeyAlt && document.Graph.ExtractNode(document.DraggedNode))
            {
                document.AltExtracted = true;
                document.Status = "ノードを抜き取りました（前後の線は繋ぎ直しました）";
            }
        }
        if (moved)
        {
            for (auto& node : document.Graph.Nodes)
            {
                const auto position = Nodes::GetNodePosition(Nodes::NodeId(node.Id));
                node.Position = {position.x, position.y};
            }
            document.Dirty = true;
            document.RecoveryDirty = true;
        }
        if (document.PendingMove && document.DraggedNode && ImGui::IsMouseDown(ImGuiMouseButton_Left))
        {
            document.InsertLinkHint = FindInsertLink(document, document.DraggedNode);
        }
        if (document.PendingMove && !ImGui::IsMouseDown(ImGuiMouseButton_Left))
        {
            if (document.InsertLinkHint && document.DraggedNode &&
                document.Graph.InsertNodeIntoLink(document.DraggedNode, document.InsertLinkHint))
            {
                document.Status = "ノードを線の間に挿入しました";
            }
            document.InsertLinkHint = 0;
            document.DraggedNode = 0;
            FinishMove(document);
        }
    }

    // ============================================================ ノード整理（UE の Alignment / Straighten / Comment）
    enum class ArrangeOp
    {
        None,
        AlignTop,
        AlignMiddle,
        AlignBottom,
        AlignLeft,
        AlignCenter,
        AlignRight,
        DistributeHorizontal,
        DistributeVertical,
        Straighten,
        AutoLayout,
        CommentSelection,
        SelectUnused,
        RemoveUnused,
    };

    struct NodeRect
    {
        MaterialGraphNode* Node;
        ImVec2 Position;
        ImVec2 Size;
    };

    std::vector<NodeRect> SelectedRects(GraphDocument& document, bool includeGroups = false)
    {
        std::vector<NodeRect> rects;
        for (auto& node : document.Graph.Nodes)
        {
            const auto id = Nodes::NodeId(node.Id);
            if ((!includeGroups && node.Kind == Kind::Group) || !Nodes::IsNodeSelected(id))
            {
                continue;
            }
            rects.push_back({&node, Nodes::GetNodePosition(id), Nodes::GetNodeSize(id)});
        }
        return rects;
    }

    void MoveNode(MaterialGraphNode& node, ImVec2 position)
    {
        position.x = roundf(position.x);
        position.y = roundf(position.y);
        Nodes::SetNodePosition(Nodes::NodeId(node.Id), position);
        node.Position = {position.x, position.y};
    }

    void AutoLayout(GraphDocument& document)
    {
        // Material Output から上流へ層（深さ）を求め、右から左へ列に並べる
        auto& graph = document.Graph;
        const MaterialGraphNode* output = nullptr;
        for (const auto& node : graph.Nodes)
        {
            if (node.Kind == Kind::Output)
            {
                output = &node;
            }
        }
        if (!output || graph.Links.empty())
        {
            return;
        }
        // 配置中に接続は変わらない。FindPinNode と同じく 0 は無効で、重複時は先頭の所有者を使う。
        struct LayoutPin
        {
            uint64_t Owner;
            float Order = 1e9f;
        };
        std::unordered_map<uint64_t, LayoutPin> pins;
        for (const auto& node : graph.Nodes)
        {
            const auto add = [&](uint64_t pin) {
                if (pin != 0)
                    pins.try_emplace(pin, LayoutPin{node.Id});
            };
            add(node.OutputPin);
            for (const auto pin : node.SplitPins)
                add(pin);
            for (const auto pin : node.InputPins)
                add(pin);
        }

        std::vector<std::pair<uint64_t, uint64_t>> edges;
        edges.reserve(graph.Links.size());
        for (const auto& link : graph.Links)
        {
            const auto source = pins.find(link.SourcePin);
            if (source == pins.end())
                continue;
            // ピン高さはリンク先の所有者がなくても使う。分割ピンも個別に最小値を保持する。
            if (const auto height = document.PinY.find(link.TargetPin); height != document.PinY.end())
                source->second.Order = (std::min)(source->second.Order, height->second);
            if (const auto target = pins.find(link.TargetPin); target != pins.end())
                edges.emplace_back(source->second.Owner, target->second.Owner);
        }

        std::unordered_map<uint64_t, int> depth;
        depth[output->Id] = 0;
        // 最長経路で深さを決める（グラフは非巡回）
        bool changed = true;
        for (int iteration = 0; changed && iteration < 512; ++iteration)
        {
            changed = false;
            for (const auto& [source, target] : edges)
            {
                const auto found = depth.find(target);
                if (found == depth.end())
                {
                    continue;
                }
                const int candidate = found->second + 1;
                auto& current = depth[source];
                if (current < candidate)
                {
                    current = candidate;
                    changed = true;
                }
            }
        }
        int maxDepth = 0;
        for (const auto& [id, d] : depth)
        {
            maxDepth = (std::max)(maxDepth, d);
        }
        struct LayoutEntry
        {
            MaterialGraphNode* Node;
            float Order;
        };
        std::vector<std::vector<LayoutEntry>> layers(maxDepth + 1);
        for (auto& node : graph.Nodes)
        {
            const auto found = depth.find(node.Id);
            if (found != depth.end())
            {
                float order = 1e9f;
                const auto include = [&](uint64_t pin) {
                    if (const auto item = pins.find(pin); item != pins.end())
                        order = (std::min)(order, item->second.Order);
                };
                include(node.OutputPin);
                for (const auto pin : node.SplitPins)
                    include(pin);
                layers[found->second].push_back({&node, order});
            }
        }
        // 各層の並び：接続先のピンの高さ順（交差を減らす）
        const ImVec2 outputPosition = Nodes::GetNodePosition(Nodes::NodeId(output->Id));
        const ImVec2 outputSize = Nodes::GetNodeSize(Nodes::NodeId(output->Id));
        float columnRight = outputPosition.x - 90.0f;
        const float centerY = outputPosition.y + outputSize.y * 0.5f;
        for (int layer = 1; layer <= maxDepth; ++layer)
        {
            auto& nodes = layers[layer];
            std::stable_sort(nodes.begin(), nodes.end(),
                             [](const auto& a, const auto& b) { return a.Order < b.Order; });
            float columnWidth = 0.0f;
            float totalHeight = 0.0f;
            for (const auto& entry : nodes)
            {
                const ImVec2 size = Nodes::GetNodeSize(Nodes::NodeId(entry.Node->Id));
                columnWidth = (std::max)(columnWidth, size.x);
                totalHeight += size.y + 32.0f;
            }
            float y = centerY - totalHeight * 0.5f;
            for (const auto& entry : nodes)
            {
                const ImVec2 size = Nodes::GetNodeSize(Nodes::NodeId(entry.Node->Id));
                MoveNode(*entry.Node, ImVec2(columnRight - size.x, y));
                y += size.y + 32.0f;
            }
            columnRight -= columnWidth + 90.0f;
        }
    }

    void ApplyArrange(GraphDocument& document, ArrangeOp op)
    {
        if (op == ArrangeOp::None)
        {
            return;
        }
        if (op == ArrangeOp::SelectUnused)
        {
            Nodes::ClearSelection();
            for (const auto id : document.Graph.UnusedNodes())
            {
                Nodes::SelectNode(Nodes::NodeId(id), true);
            }
            return;
        }
        const auto before = document.Graph;
        bool applied = false;
        if (op == ArrangeOp::RemoveUnused)
        {
            for (const auto id : document.Graph.UnusedNodes())
            {
                applied |= document.Graph.RemoveNode(id);
            }
        }
        else if (op == ArrangeOp::AutoLayout)
        {
            AutoLayout(document);
            applied = true;
        }
        else if (op == ArrangeOp::CommentSelection)
        {
            // UE の C キー：選択ノードを囲むコメントを作る（未選択ならマウス位置に作る）
            auto rects = SelectedRects(document);
            ImVec2 min(FLT_MAX, FLT_MAX);
            ImVec2 max(-FLT_MAX, -FLT_MAX);
            for (const auto& rect : rects)
            {
                min = ImVec2((std::min)(min.x, rect.Position.x), (std::min)(min.y, rect.Position.y));
                max = ImVec2((std::max)(max.x, rect.Position.x + rect.Size.x),
                             (std::max)(max.y, rect.Position.y + rect.Size.y));
            }
            if (rects.empty())
            {
                min = Nodes::ScreenToCanvas(ImGui::GetMousePos());
                max = ImVec2(min.x + 320.0f, min.y + 200.0f);
            }
            const float pad = 24.0f;
            const auto id = document.Graph.AddNode(Kind::Group, min.x - pad, min.y - pad - 36.0f);
            if (auto* comment = document.Graph.FindNode(id))
            {
                comment->GroupSize = {max.x - min.x + pad * 2.0f, max.y - min.y + pad * 2.0f};
                document.NewGroups.push_back(id);
                document.RestorePositions = true;
                document.EditingComment = id;
                snprintf(document.CommentBuffer, sizeof(document.CommentBuffer), "%s", comment->Name.c_str());
                applied = true;
            }
        }
        else if (op == ArrangeOp::Straighten)
        {
            // UE の Q：選択ノードと接続先のピンの高さを揃える
            for (auto& rect : SelectedRects(document))
            {
                auto& node = *rect.Node;
                const MaterialGraphLink* outgoing = nullptr;
                for (const auto& link : document.Graph.Links)
                {
                    if (node.OwnsOutput(link.SourcePin))
                    {
                        outgoing = &link;
                        break;
                    }
                }
                const auto pinY = [&](uint64_t pin) {
                    const auto found = document.PinY.find(pin);
                    return found != document.PinY.end() ? found->second : NAN;
                };
                if (outgoing)
                {
                    const float target = pinY(outgoing->TargetPin);
                    const float source = pinY(outgoing->SourcePin);
                    if (std::isfinite(target) && std::isfinite(source))
                    {
                        MoveNode(node, ImVec2(rect.Position.x, rect.Position.y + (target - source)));
                        applied = true;
                    }
                    continue;
                }
                for (const auto pin : node.InputPins)
                {
                    const auto* link = document.Graph.InputLink(pin);
                    auto* upstream = link ? const_cast<MaterialGraphNode*>(document.Graph.FindPinNode(link->SourcePin))
                                          : nullptr;
                    if (!upstream || Nodes::IsNodeSelected(Nodes::NodeId(upstream->Id)))
                    {
                        continue;
                    }
                    const float target = pinY(pin);
                    const float source = pinY(link->SourcePin);
                    if (std::isfinite(target) && std::isfinite(source))
                    {
                        const ImVec2 position = Nodes::GetNodePosition(Nodes::NodeId(upstream->Id));
                        MoveNode(*upstream, ImVec2(position.x, position.y + (target - source)));
                        applied = true;
                    }
                }
            }
        }
        else
        {
            auto rects = SelectedRects(document);
            const bool distribute = op == ArrangeOp::DistributeHorizontal || op == ArrangeOp::DistributeVertical;
            if (rects.size() >= (distribute ? 3u : 2u))
            {
                float minX = FLT_MAX, minY = FLT_MAX, maxX = -FLT_MAX, maxY = -FLT_MAX;
                for (const auto& rect : rects)
                {
                    minX = (std::min)(minX, rect.Position.x);
                    minY = (std::min)(minY, rect.Position.y);
                    maxX = (std::max)(maxX, rect.Position.x + rect.Size.x);
                    maxY = (std::max)(maxY, rect.Position.y + rect.Size.y);
                }
                if (distribute)
                {
                    const bool horizontal = op == ArrangeOp::DistributeHorizontal;
                    std::sort(rects.begin(), rects.end(), [&](const auto& a, const auto& b) {
                        return horizontal ? a.Position.x < b.Position.x : a.Position.y < b.Position.y;
                    });
                    float total = 0.0f;
                    for (const auto& rect : rects)
                    {
                        total += horizontal ? rect.Size.x : rect.Size.y;
                    }
                    const float span = horizontal ? maxX - minX : maxY - minY;
                    const float gap = (span - total) / static_cast<float>(rects.size() - 1);
                    float cursor = horizontal ? minX : minY;
                    for (auto& rect : rects)
                    {
                        MoveNode(*rect.Node, horizontal ? ImVec2(cursor, rect.Position.y) : ImVec2(rect.Position.x, cursor));
                        cursor += (horizontal ? rect.Size.x : rect.Size.y) + gap;
                    }
                }
                else
                {
                    for (auto& rect : rects)
                    {
                        ImVec2 p = rect.Position;
                        switch (op)
                        {
                            case ArrangeOp::AlignTop:
                                p.y = minY;
                                break;
                            case ArrangeOp::AlignMiddle:
                                p.y = (minY + maxY) * 0.5f - rect.Size.y * 0.5f;
                                break;
                            case ArrangeOp::AlignBottom:
                                p.y = maxY - rect.Size.y;
                                break;
                            case ArrangeOp::AlignLeft:
                                p.x = minX;
                                break;
                            case ArrangeOp::AlignCenter:
                                p.x = (minX + maxX) * 0.5f - rect.Size.x * 0.5f;
                                break;
                            case ArrangeOp::AlignRight:
                                p.x = maxX - rect.Size.x;
                                break;
                            default:
                                break;
                        }
                        MoveNode(*rect.Node, p);
                    }
                }
                applied = true;
            }
            else
            {
                document.Status = distribute ? "等間隔に並べるには 3 つ以上のノードを選択してください。"
                                             : "整列するには 2 つ以上のノードを選択してください。";
            }
        }
        if (applied)
        {
            PushHistory(document, before);
        }
    }

    void DrawArrangeMenuItems(GraphDocument& document)
    {
        struct Item
        {
            const char* Label;
            const char* Shortcut;
            ArrangeOp Op;
        };
        static const Item items[] = {
            {"上揃え", "Shift+W", ArrangeOp::AlignTop},
            {"上下中央揃え", "Alt+Shift+W", ArrangeOp::AlignMiddle},
            {"下揃え", "Shift+S", ArrangeOp::AlignBottom},
            {"左揃え", "Shift+A", ArrangeOp::AlignLeft},
            {"左右中央揃え", "Alt+Shift+S", ArrangeOp::AlignCenter},
            {"右揃え", "Shift+D", ArrangeOp::AlignRight},
            {nullptr, nullptr, ArrangeOp::None},
            {"横に等間隔", "", ArrangeOp::DistributeHorizontal},
            {"縦に等間隔", "", ArrangeOp::DistributeVertical},
            {nullptr, nullptr, ArrangeOp::None},
            {"接続を真っすぐにする", "Q", ArrangeOp::Straighten},
            {"選択をコメントで囲む", "C", ArrangeOp::CommentSelection},
            {"グラフ全体を自動整列", "Ctrl+Shift+L", ArrangeOp::AutoLayout},
            {nullptr, nullptr, ArrangeOp::None},
            {"出力につながっていないノードを選択", "", ArrangeOp::SelectUnused},
            {"出力につながっていないノードを削除", "", ArrangeOp::RemoveUnused},
        };
        for (const auto& item : items)
        {
            if (!item.Label)
            {
                ImGui::Separator();
                continue;
            }
            if (ImGui::MenuItem(item.Label, item.Shortcut))
            {
                document.PendingArrange = static_cast<int>(item.Op);
            }
        }
    }

    // ============================================================ ノード追加（UE のパレット）
    const char* const kCategoryOrder[] = {"Graph", "Parameters", "Constants", "Texture", "Coordinates", "Object", "Math",
                                          "Vector",     "Color",     "Normal / Height", "Procedural", "Render / Original", "Utility",
                                          "Mote",
                                          "Shading", "Comment"};

    uint64_t AddNodeAt(GraphDocument& document, Kind kind, ImVec2 position, uint64_t reference)
    {
        const auto before = document.Graph;
        uint64_t id = 0;
        // Named Reroute は宣言（In）と Usage（Out）を 1 組で作る。
        // 入力ピンからドラッグして作った場合は、Usage をその入力に繋ぎ、宣言は左側に置く。
        uint64_t rerouteInputPin = 0;
        if (kind == Kind::NamedRerouteDeclaration && document.PendingConnectPin)
        {
            bool input = false;
            if (document.Graph.FindPinNode(document.PendingConnectPin, &input) && input)
            {
                rerouteInputPin = document.PendingConnectPin;
                document.PendingConnectPin = 0;
                position.x -= 220.0f;
            }
        }
        if (kind == Kind::FunctionCall)
        {
            id = document.Graph.AddFunctionCall(reference, position.x, position.y);
        }
        else if (kind == Kind::NamedRerouteUsage)
        {
            id = document.Graph.AddNamedRerouteUsage(reference, position.x, position.y);
        }
        else if (IsFunctionPort(kind))
        {
            id = document.Graph.AddFunctionPort(kind, position.x, position.y);
        }
        else
        {
            id = document.Graph.AddNode(kind, position.x, position.y);
        }
        if (!id)
        {
            document.Error = "ノードを追加できません（上限に達しています）。";
            return 0;
        }
        if (kind == Kind::Group)
        {
            document.NewGroups.push_back(id);
        }
        // ピンからドラッグして離した場合は、新しいノードと自動で接続する（UE と同じ）
        if (document.PendingConnectPin)
        {
            bool input = false;
            const auto* pinNode = document.Graph.FindPinNode(document.PendingConnectPin, &input);
            const auto* added = document.Graph.FindNode(id);
            std::string error;
            if (pinNode && added)
            {
                if (!input)
                {
                    for (const auto target : added->InputPins)
                    {
                        if (document.Graph.CanConnectActive(document.PendingConnectPin, target, error))
                        {
                            document.Graph.Connect(document.PendingConnectPin, target, error);
                            break;
                        }
                    }
                }
                else
                {
                    // 分割ノード（Break Vector）は X から順に、それ以外はまとめた出力から繋ぐ
                    std::vector<uint64_t> outputs = added->SplitPins;
                    if ((added->Kind == Kind::CustomHLSL || added->Kind == Kind::FunctionCall ||
                         added->SplitPins.empty()) && added->OutputPin)
                    {
                        outputs.push_back(added->OutputPin);
                    }
                    for (const auto output : outputs)
                    {
                        if (document.Graph.CanConnectActive(output, document.PendingConnectPin, error))
                        {
                            document.Graph.Connect(output, document.PendingConnectPin, error);
                            break;
                        }
                    }
                }
            }
            document.PendingConnectPin = 0;
        }
        std::vector<uint64_t> selection{id};
        if (kind == Kind::NamedRerouteDeclaration)
        {
            const uint64_t usage = document.Graph.AddNamedRerouteUsage(id, position.x + 220.0f, position.y);
            if (const auto* out = document.Graph.FindNode(usage))
            {
                selection.push_back(usage);
                std::string error;
                if (rerouteInputPin && document.Graph.CanConnectActive(out->OutputPin, rerouteInputPin, error))
                {
                    document.Graph.Connect(out->OutputPin, rerouteInputPin, error);
                }
            }
        }
        PushHistory(document, before);
        document.RestorePositions = true;
        document.PendingSelection = std::move(selection);
        return id;
    }

    const char* NodeSearchAliases(Kind kind)
    {
        switch (kind)
        {
            case Kind::Add:
                return "plus addition 加算 足す";
            case Kind::Subtract:
                return "sub minus subtraction 減算 引く";
            case Kind::Multiply:
                return "mul mult times multiplication 乗算 掛ける";
            case Kind::Divide:
                return "div division 除算 割る";
            case Kind::Power:
                return "pow exponent 累乗";
            case Kind::Fmod:
                return "mod modulo remainder 余り 剰余";
            case Kind::OneMinus:
                return "oneminus invert inverse 反転";
            case Kind::Lerp:
                return "mix interpolate interpolation 補間";
            case Kind::TextureSample:
                return "tex texture sample テクスチャ";
            case Kind::FlowMap:
                return "flowmap vector field water lava magma energy advection フローマップ ベクタフィールド 水 マグマ 溶岩 流れ";
            case Kind::NamedRerouteDeclaration:
                return "named reroute namedreroute wireless declaration 配線 無線 リルート 宣言";
            case Kind::Swizzle:
                return "swizzle shuffle reorder channel component xyzw rgba 並べ替え 成分 入れ替え";
            case Kind::TextureCoordinate:
                return "uv texcoord texture coordinate テクスチャ座標";
            case Kind::TilingAndOffset:
                return "uv scale repeat translate タイリング 繰り返し オフセット";
            case Kind::Luminance:
                return "grayscale greyscale mask 輝度 グレースケール マスク";
            case Kind::PackORM:
                return "channel pack ao occlusion roughness metallic チャンネル 粗さ 金属度";
            case Kind::WorldHeight:
                return "position elevation altitude y ワールド座標 高さ 標高";
            case Kind::HeightColorRamp:
                return "altitude gradient terrain snow height 高さ 標高 グラデーション 配色";
            case Kind::HeightBandMask:
                return "altitude interval waterline layer 高さ 標高 範囲 水位 帯 マスク";
            case Kind::WorldBoxMask:
                return "volume region position bounds ワールド座標 領域 ボックス マスク";
            case Kind::WorldChecker:
                return "world space grid tiles 3d ワールド座標 格子 チェッカー 市松模様";
            case Kind::LoopPhase:
                return "time animation cycle period 時間 アニメーション 周期 ループ";
            case Kind::SinePulse:
                return "time animation breath oscillate 時間 アニメーション 脈動 明滅";
            case Kind::SteppedTime:
                return "time animation quantize fps stutter 時間 アニメーション コマ送り フレーム";
            case Kind::Levels:
                return "black white gamma contrast range レベル補正 ガンマ 階調";
            case Kind::ColorMask:
                return "key isolate select rgb 色抽出 色選択 マスク";
            case Kind::NormalStrength:
                return "normal map intensity tangent 法線 ノーマル 強度 凹凸";
            case Kind::UnpackORM:
                return "channel unpack ao occlusion roughness metallic チャンネル 分解 粗さ 金属度";
            case Kind::MoteTerrain:
                return "procedural field height ridge 地形 尾根 高さ";
            case Kind::MoteStone:
                return "procedural field gravel rock 礫 岩 高さ";
            case Kind::TerrainErosion:
                return "displacement 地形 侵食 浸食";
            case Kind::TerrainCliff:
                return "displacement terrace 地形 崖 段丘";
            case Kind::TerrainTemperature:
                return "climate map 地形 気温 気候";
            case Kind::TerrainMoisture:
                return "environment map humidity 地形 環境 湿度";
            case Kind::TerrainBiome:
            case Kind::TerrainBiomeColor:
                return "climate desert grassland snow mountain 地形 バイオーム 砂漠 草原 雪原 山脈";
            case Kind::CaveTunnel:
                return "cave passage 地形 洞窟 通路 トンネル";
            case Kind::CaveChamber:
                return "cave cavern 地形 洞窟 空洞 広間";
            case Kind::CaveRockDetail:
                return "cave stone noise 地形 洞窟 岩肌 凹凸";
            case Kind::CaveUnion:
                return "cave merge 地形 洞窟 合成 分岐";
            case Kind::ProceduralUVWarp:
                return "domain warp noise UV 歪み ゆがみ ノイズ";
            case Kind::ProceduralCellEdges:
                return "voronoi cellular crack mask ひび割れ 亀裂 セル 境界";
            case Kind::ProceduralRockStrata:
                return "rock stone layers sediment mask 地層 岩肌 断層 マスク";
            case Kind::Constant:
                return "const float value 定数";
            case Kind::Constant2Vector:
                return "vec2 float2 constant2 vector2";
            case Kind::Constant3Vector:
                return "vec3 float3 constant3 vector3 rgb";
            case Kind::Constant4Vector:
                return "vec4 float4 constant4 vector4 rgba";
            case Kind::ScalarParameter:
                return "sp scalarparam scalar parameter スカラー パラメータ";
            case Kind::Vector2Parameter:
            case Kind::VectorParameter:
                return "vp vectorparam vector parameter ベクトル パラメータ";
            case Kind::ComponentMask:
                return "mask swizzle component チャンネル マスク";
            case Kind::AppendVector:
                return "append combine join make float2 float3 float4 結合 連結";
            case Kind::BreakVector:
                return "split break separate 分割";
            case Kind::Normalize:
                return "norm normalize 正規化";
            case Kind::Dot:
                return "dot 内積";
            case Kind::CrossProduct:
                return "cross 外積";
            case Kind::Group:
                return "comment group コメント グループ";
            default:
                return "";
        }
    }

    std::optional<Kind> SymbolSearchKind(const char* text)
    {
        std::string query(text);
        const size_t first = query.find_first_not_of(" \t");
        if (first == std::string::npos)
        {
            return std::nullopt;
        }
        query = query.substr(first, query.find_last_not_of(" \t") - first + 1);
        // 「-」は ImGuiTextFilter では除外条件になるため、記号の完全一致を先に扱う。
        static const std::pair<const char*, Kind> symbols[] = {
            {"+", Kind::Add}, {"-", Kind::Subtract}, {"−", Kind::Subtract},
            {"*", Kind::Multiply}, {"×", Kind::Multiply}, {"/", Kind::Divide}, {"÷", Kind::Divide},
            {"^", Kind::Power}, {"**", Kind::Power}, {"%", Kind::Fmod}, {"1-x", Kind::OneMinus},
            {"1", Kind::Constant}, {"2", Kind::Constant2Vector},
            {"3", Kind::Constant3Vector}, {"4", Kind::Constant4Vector}};
        for (const auto& [symbol, kind] : symbols)
        {
            if (query == symbol)
            {
                return kind;
            }
        }
        return std::nullopt;
    }

    void DrawAddNodeMenu(GraphDocument& document)
    {
        if (ImGui::IsWindowAppearing())
        {
            ImGui::SetKeyboardFocusHere();
        }
        ImGui::SetNextItemWidth(240.0f);
        const bool enter = ImGui::InputTextWithHint("##Search", "ノードを検索（例: +, mul, tex, uv）", document.Search,
                                                    sizeof(document.Search), ImGuiInputTextFlags_EnterReturnsTrue);
        ImGuiTextFilter filter(document.Search);
        const auto symbolKind = SymbolSearchKind(document.Search);
        const auto label = [](const MaterialNodeDefinition& definition) {
            return definition.Kind == Kind::Group ? "Comment" : definition.Name;
        };
        const bool functionGraph = document.Graph.FunctionId != 0;
        const auto isPaletteNode = [functionGraph](Kind kind) {
            if (IsFunctionPort(kind))
            {
                return functionGraph; // 関数グラフの中では Function Input / Output を追加できる
            }
            return !IsInterfaceNode(kind) && kind != Kind::DisplacementMapping &&
                   kind != Kind::FunctionCall && kind != Kind::NamedRerouteUsage;
        };
        const auto drawReferences = [&] {
            if (!filter.IsActive())
            {
                if (EditorMenus::MenuItem(VectorIcons::Icon::Add, "新しい Material Function を作成"))
                {
                    const auto before = document.Graph;
                    const uint64_t function = document.Graph.CreateFunction("Material Function");
                    if (function)
                    {
                        AppendHistory(document, before);
                        if (AddNodeAt(document, Kind::FunctionCall, document.AddPosition, function))
                        {
                            document.Undo.pop_back(); // 作成と配置を 1 回の Undo にまとめる
                        }
                        document.OpenFunction = function;
                    }
                    ImGui::CloseCurrentPopup();
                    return;
                }
                if (EditorMenus::MenuItem(VectorIcons::Icon::Import, "Material Function を読み込む (*.mfunc)..."))
                {
                    std::filesystem::path path;
                    if (ProceduralIO::OpenFileDialog(L"Material Function (*.mfunc)\0*.mfunc\0", path))
                    {
                        const auto before = document.Graph;
                        const uint64_t function = document.Graph.ImportFunctionFile(path, document.Error);
                        if (function)
                        {
                            AppendHistory(document, before);
                            if (AddNodeAt(document, Kind::FunctionCall, document.AddPosition, function))
                            {
                                document.Undo.pop_back();
                            }
                        }
                    }
                    ImGui::CloseCurrentPopup();
                    return;
                }
                if (!document.Graph.Functions.empty())
                {
                    ImGui::Separator();
                }
            }
            for (const auto& function : document.Graph.Functions)
            {
                const std::string search = function.FunctionName + " Material Function MaterialFunction 関数";
                if (filter.PassFilter(search.c_str()))
                {
                    ImGui::PushID(std::to_string(function.FunctionId).c_str());
                    const bool chosen = EditorMenus::MenuItem(VectorIcons::Icon::Function,
                                                              function.FunctionName.c_str(), "Material Function");
                    ImGui::PopID();
                    if (chosen || (enter && filter.IsActive()))
                    {
                        AddNodeAt(document, Kind::FunctionCall, document.AddPosition, function.FunctionId);
                        ImGui::CloseCurrentPopup();
                        return;
                    }
                }
            }
            for (const auto& node : document.Graph.Nodes)
            {
                if (node.Kind != Kind::NamedRerouteDeclaration)
                {
                    continue;
                }
                const std::string search = node.Name + " Named Reroute NamedReroute Usage 無線 参照";
                if (filter.PassFilter(search.c_str()))
                {
                    ImGui::PushID(std::to_string(node.Id).c_str());
                    const bool chosen =
                        EditorMenus::MenuItem(VectorIcons::Icon::Reroute, node.Name.c_str(), "Named Reroute");
                    ImGui::PopID();
                    if (chosen || (enter && filter.IsActive()))
                    {
                        AddNodeAt(document, Kind::NamedRerouteUsage, document.AddPosition, node.Id);
                        ImGui::CloseCurrentPopup();
                        return;
                    }
                }
            }
        };
        if (filter.IsActive())
        {
            // 検索中はカテゴリを開かずに一覧表示
            bool first = true;
            for (const auto& definition : MaterialGraph::Definitions())
            {
                if (!isPaletteNode(definition.Kind) || definition.Kind == Kind::ConvertToNormalHeight)
                {
                    continue;
                }
                const std::string searchText = std::string(label(definition)) + " " + NodeSearchAliases(definition.Kind);
                const bool matches = symbolKind ? definition.Kind == *symbolKind : filter.PassFilter(searchText.c_str());
                if (!matches)
                {
                    continue;
                }
                const bool chosen =
                    EditorMenus::MenuItem(VectorIcons::Icon::Node, label(definition), Category(definition.Kind).Name,
                                          false, true, Category(definition.Kind).Color);
                if (chosen || (enter && first))
                {
                    AddNodeAt(document, definition.Kind, document.AddPosition);
                    ImGui::CloseCurrentPopup();
                    return;
                }
                first = false;
            }
            drawReferences();
            return;
        }
        if (!document.PendingConnectPin && EditorMenus::Menu(VectorIcons::Icon::Node, "Procedural Field"))
        {
            struct FieldPreset
            {
                const char* Name;
                Kind Source;
                float Scale;
                float Detail;
                Kind Output;
                int HeightInput;
            };
            const FieldPreset presets[] = {
                {"Mote Mountain", Kind::MoteTerrain, 3, 7, Kind::TerrainErosion, 1},
                {"Mote Cliff", Kind::MoteTerrain, 5, 6, Kind::TerrainCliff, 0},
                {"Mote Rocky Ground", Kind::MoteTerrain, 4, 4, Kind::Add, 0},
                {"Mote Gravel", Kind::MoteStone, 40, 0.95f, Kind::Multiply, 0},
                {"Mote Desert", Kind::MoteTerrain, 2, 2, Kind::Multiply, 0},
                {"Mote Stratified Rock", Kind::MoteStone, 6, 0.85f, Kind::Add, 0},
                {"Mote Density Field", Kind::MoteTerrain, 4, 5, Kind::Subtract, 0},
            };
            for (const auto& preset : presets)
            {
                if (!EditorMenus::MenuItem(VectorIcons::Icon::Node, preset.Name, nullptr, false, true,
                                           Category(preset.Source).Color))
                    continue;

                // Build off-document so a failed connection never leaves a partial preset.
                auto graph = document.Graph;
                const auto pos = document.AddPosition;
                const auto source = graph.AddNode(preset.Source, pos.x, pos.y);
                const auto output = graph.AddNode(preset.Output, pos.x + 320, pos.y);
                std::vector<uint64_t> nodes{source, output};
                if (preset.Output == Kind::Add || preset.Output == Kind::Subtract)
                {
                    const Kind other = preset.Output == Kind::Subtract ? Kind::WorldHeight :
                        (preset.Source == Kind::MoteStone ? Kind::ProceduralRockStrata : Kind::MoteStone);
                    nodes.push_back(graph.AddNode(other, pos.x, pos.y + 320));
                }
                if (std::find(nodes.begin(), nodes.end(), uint64_t(0)) != nodes.end())
                {
                    document.Error = "Field preset exceeds the node limit.";
                    break;
                }
                auto* field = graph.FindNode(source);
                field->PinValues[2] = preset.Scale;
                field->PinValues[3] = preset.Detail;
                auto* target = graph.FindNode(output);
                if (preset.Output == Kind::Multiply)
                    target->PinValues[1] = preset.Source == Kind::MoteStone ? 0.12f : 0.35f;
                const auto pins = target->InputPins;
                if (!graph.Connect(field->OutputPin, pins[preset.HeightInput], document.Error) ||
                    (nodes.size() == 3 && !graph.Connect(graph.FindNode(nodes.back())->OutputPin, pins[1], document.Error)))
                    break;

                const auto before = document.Graph;
                document.Graph = std::move(graph);
                PushHistory(document, before);
                document.RestorePositions = true;
                document.PendingSelection = std::move(nodes);
                ImGui::CloseCurrentPopup();
                break;
            }
            ImGui::EndMenu();
        }
        EditorMenus::Section("すべてのノード");
        for (const char* category : kCategoryOrder)
        {
            // カテゴリの色（UE のノードの見出しの色）をアイコンに付ける
            ImU32 categoryColor = 0;
            for (const auto& definition : MaterialGraph::Definitions())
            {
                if (isPaletteNode(definition.Kind) && strcmp(Category(definition.Kind).Name, category) == 0)
                {
                    categoryColor = Category(definition.Kind).Color;
                    break;
                }
            }
            if (!EditorMenus::Menu(VectorIcons::Icon::Node, category, true, categoryColor))
            {
                continue;
            }
            for (const auto& definition : MaterialGraph::Definitions())
            {
                if (!isPaletteNode(definition.Kind) ||
                    strcmp(Category(definition.Kind).Name, category) != 0)
                {
                    continue;
                }
                if (EditorMenus::MenuItem(VectorIcons::Icon::Node, label(definition), nullptr, false, true,
                                          Category(definition.Kind).Color))
                {
                    AddNodeAt(document, definition.Kind, document.AddPosition);
                }
            }
            if (strcmp(category, "Graph") == 0)
            {
                drawReferences();
            }
            ImGui::EndMenu();
        }
        ImGui::Separator();
        ImGui::TextDisabled("ヒント: キー + 左クリックで配置（1〜4 / A / M / L / T / U / S / V ...）");
    }

    // UE と同じく「キーを押しながら背景を左クリック」でノードを置く
    Kind PlacementKind(bool& found)
    {
        struct Binding
        {
            ImGuiKey Key;
            Kind NodeKind;
        };
        static const Binding bindings[] = {
            {ImGuiKey_1, Kind::Constant},          {ImGuiKey_2, Kind::Constant2Vector},
            {ImGuiKey_3, Kind::Constant3Vector},   {ImGuiKey_4, Kind::Constant4Vector},
            {ImGuiKey_A, Kind::Add},               {ImGuiKey_M, Kind::Multiply},
            {ImGuiKey_D, Kind::Divide},            {ImGuiKey_L, Kind::Lerp},
            {ImGuiKey_O, Kind::OneMinus},          {ImGuiKey_E, Kind::Power},
            {ImGuiKey_P, Kind::Panner},            {ImGuiKey_T, Kind::TextureSample},
            {ImGuiKey_U, Kind::TextureCoordinate}, {ImGuiKey_S, Kind::ScalarParameter},
            {ImGuiKey_V, Kind::VectorParameter},   {ImGuiKey_N, Kind::Normalize},
            {ImGuiKey_R, Kind::ReflectionVector},  {ImGuiKey_I, Kind::If},
            {ImGuiKey_F, Kind::Fresnel},           {ImGuiKey_B, Kind::Reroute},
        };
        for (const auto& binding : bindings)
        {
            if (ImGui::IsKeyDown(binding.Key))
            {
                found = true;
                return binding.NodeKind;
            }
        }
        found = false;
        return Kind::Constant;
    }

    void HandleCanvasShortcuts(GraphDocument& document, bool canvasHovered, bool canvasFocused)
    {
        ImGuiIO& io = ImGui::GetIO();
        if (io.WantTextInput || ImGui::IsAnyItemActive() || !(canvasHovered || canvasFocused))
        {
            return;
        }
        auto pressed = [](ImGuiKey key) {
            return ImGui::IsKeyPressed(key, false);
        };
        if (io.KeyShift && !io.KeyCtrl)
        {
            if (pressed(ImGuiKey_W))
                document.PendingArrange = static_cast<int>(io.KeyAlt ? ArrangeOp::AlignMiddle : ArrangeOp::AlignTop);
            if (pressed(ImGuiKey_S))
                document.PendingArrange = static_cast<int>(io.KeyAlt ? ArrangeOp::AlignCenter : ArrangeOp::AlignBottom);
            if (pressed(ImGuiKey_A) && !io.KeyAlt)
                document.PendingArrange = static_cast<int>(ArrangeOp::AlignLeft);
            if (pressed(ImGuiKey_D) && !io.KeyAlt)
                document.PendingArrange = static_cast<int>(ArrangeOp::AlignRight);
        }
        if (io.KeyCtrl && io.KeyShift && pressed(ImGuiKey_L))
        {
            document.PendingArrange = static_cast<int>(ArrangeOp::AutoLayout);
        }
        if (io.KeyCtrl && !io.KeyShift && !io.KeyAlt && pressed(ImGuiKey_B))
        {
            const auto selection = SelectedNodeIds();
            ToggleBypass(document, selection);
        }
        if (!io.KeyCtrl && !io.KeyShift && !io.KeyAlt)
        {
            if (pressed(ImGuiKey_Q))
                document.PendingArrange = static_cast<int>(ArrangeOp::Straighten);
            if (pressed(ImGuiKey_C) && Nodes::GetSelectedObjectCount() > 0)
                document.PendingArrange = static_cast<int>(ArrangeOp::CommentSelection);
            if (pressed(ImGuiKey_F2))
                BeginRenameSelected(document);
            if (pressed(ImGuiKey_Tab))
            {
                document.PendingConnectPin = 0; // Tab：検索つきの追加パレットをマウス位置に開く
                document.OpenAddMenu = true;
            }
        }
    }

    // キャンバス右上の操作ボタンと、右下のミニマップ（Nodes::End() の直後に描く）
    void DrawCanvasControls(GraphDocument& document, ImVec2 canvasMin, ImVec2 canvasMax)
    {
        switch (GraphUI::CanvasOverlay(canvasMin, canvasMax, showMinimap, graphMaximized))
        {
            case GraphUI::OverlayAction::Frame:
                Nodes::NavigateToContent();
                break;
            case GraphUI::OverlayAction::ToggleMinimap:
                showMinimap = !showMinimap;
                break;
            case GraphUI::OverlayAction::ToggleMaximize:
                graphMaximized = !graphMaximized;
                break;
            case GraphUI::OverlayAction::None:
                break;
        }
        if (!showMinimap)
        {
            return;
        }
        // ノードの色はカテゴリの色。コメントは薄く
        static std::unordered_map<uint64_t, ImU32> colors;
        colors.clear();
        for (const auto& node : document.Graph.Nodes)
        {
            colors[node.Id] = node.Kind == Kind::Group ? IM_COL32(80, 100, 130, 90) : Category(node.Kind).Color;
        }
        GraphUI::Minimap(canvasMin, canvasMax, [](uint64_t id) {
            const auto found = colors.find(id);
            return found != colors.end() ? found->second : 0u;
        });
    }

    void DrawCanvas(GraphDocument& document)
    {
        RefreshDiagnostics(document);
        std::optional<std::pair<uint64_t, uint64_t>> connection;
        bool openFoldDialog = false;
        // UE のマテリアルエディタの配色（灰色の方眼、黒い細枠のノード、オレンジの選択枠）
        GraphVisuals::PushCanvasStyle(); // Bg / Grid / NodeBg / NodeBorder / HovNodeBorder / SelNodeBorder
        Nodes::PushStyleColor(Nodes::StyleColor_SelLinkBorder, ImVec4(0.97f, 0.64f, 0.0f, 1.0f));
        Nodes::PushStyleColor(Nodes::StyleColor_Flow, ImVec4(1.0f, 0.80f, 0.35f, 1.0f));
        Nodes::PushStyleColor(Nodes::StyleColor_FlowMarker, ImVec4(1.0f, 0.80f, 0.35f, 1.0f));
        Nodes::PushStyleVar(Nodes::StyleVar_NodePadding, ImVec4(7, 4, 7, 6));
        Nodes::PushStyleVar(Nodes::StyleVar_NodeRounding, 5.0f);
        Nodes::PushStyleVar(Nodes::StyleVar_NodeBorderWidth, 1.0f);
        Nodes::PushStyleVar(Nodes::StyleVar_HoveredNodeBorderWidth, 1.5f);
        Nodes::PushStyleVar(Nodes::StyleVar_SelectedNodeBorderWidth, 2.0f);
        Nodes::PushStyleVar(Nodes::StyleVar_LinkStrength, 110.0f);
        Nodes::PushStyleVar(Nodes::StyleVar_FlowDuration, 1.2f);
        const ImVec2 canvasScreenMin = ImGui::GetCursorScreenPos();
        const ImVec2 canvasAvail = ImGui::GetContentRegionAvail();
        const ImVec2 canvasScreenMax(canvasScreenMin.x + (std::max)(canvasAvail.x, 1.0f),
                                     canvasScreenMin.y + (std::max)(canvasAvail.y, 1.0f));
        Nodes::Begin("MaterialGraphCanvas");
        document.CanvasVisibleMin = Nodes::ScreenToCanvas(canvasScreenMin);
        document.CanvasVisibleMax = Nodes::ScreenToCanvas(canvasScreenMax);
        const float canvasFontDensity = CanvasFontDensity();
        SetCanvasFontDensity(canvasFontDensity); // キャンバス内の文字（ノード名 / ピン名 / 数値）
        const bool canvasHovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);
        const bool canvasFocused = ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows);
        if (document.RestorePositions)
        {
            RestorePositions(document);
        }
        // 型の解決は上流ノードも辿るため、内容が変わったときだけ行う。
        // Undo / 読み直しでノード配列が置き換わった場合も、ポインターを作り直す。
        // 適用処理が直近（前フレームか今フレーム）に計算したシグネチャがあれば、それを使う。
        // キャンバスの比較は描画（編集）の前に行うので、もともと 1 フレーム遅れの内容を見ている。
        const int canvasFrame = ImGui::GetFrameCount();
        const uint64_t canvasSignature = (document.SignatureFrame >= 0 && document.SignatureFrame >= canvasFrame - 1)
                                             ? document.FrameSignature
                                             : MaterialGraphPreview::ContentSignature(document.Graph);
        if (document.CanvasSignature != canvasSignature || document.CanvasNodeStorage != document.Graph.Nodes.data())
        {
            document.CanvasFrame = BuildFrameInfo(document.Graph);
            document.CanvasSignature = canvasSignature;
            document.CanvasNodeStorage = document.Graph.Nodes.data();
        }
        auto& frame = document.CanvasFrame;
        UpdateFrameSelection(frame);
        document.PinY.clear();
        // コメントを先に描く（ノードの後ろに来るように）
        for (auto& node : document.Graph.Nodes)
        {
            if (node.Kind == Kind::Group)
            {
                DrawNode(document, node, frame);
            }
        }
        for (auto& node : document.Graph.Nodes)
        {
            if (node.Kind != Kind::Group)
            {
                DrawNode(document, node, frame);
            }
        }
        for (const auto id : document.NewGroups)
        {
            if (const auto* group = document.Graph.FindNode(id))
            {
                Nodes::SetGroupSize(Nodes::NodeId(id), ImVec2(group->GroupSize[0], group->GroupSize[1]));
            }
        }
        document.NewGroups.clear();
        if (!document.PendingSelection.empty())
        {
            Nodes::ClearSelection();
            for (const auto id : document.PendingSelection)
            {
                Nodes::SelectNode(Nodes::NodeId(id), true);
            }
            document.PendingSelection.clear();
        }

        // ---- 接続線：出力の型で色分け、選択 / ホバー中のノードに繋がる線を太く強調し、流れを表示する
        const bool selectionChanged = Nodes::HasSelectionChanged();
        // 選択ノードの上流（入力側）と下流（出力側）の線をキャッシュし、グラフまたは選択変化時のみ再探索する
        if (document.ChainLinksSignature != document.CanvasSignature || document.ChainLinksSelected != frame.Selected)
        {
            document.ChainLinksSignature = document.CanvasSignature;
            document.ChainLinksSelected = frame.Selected;
            document.ChainLinks.clear();
            if (!frame.Selected.empty())
            {
                // 線をノードごとに引けるようにしておく（direction 0 = 入力側から、1 = 出力側から）
                static std::array<std::unordered_map<uint64_t, std::vector<const MaterialGraphLink*>>, 2> adjacency;
                static std::unordered_set<uint64_t> visited;
                static std::vector<uint64_t> pending;
                adjacency[0].clear();
                adjacency[1].clear();
                for (const auto& link : document.Graph.Links)
                {
                    const auto source = frame.PinOwner.find(link.SourcePin);
                    const auto target = frame.PinOwner.find(link.TargetPin);
                    if (source != frame.PinOwner.end() && target != frame.PinOwner.end())
                    {
                        adjacency[0][target->second->Id].push_back(&link);
                        adjacency[1][source->second->Id].push_back(&link);
                    }
                }
                for (int direction = 0; direction < 2; ++direction)
                {
                    visited.clear();
                    pending.clear();
                    for (uint64_t selectedId : frame.Selected)
                    {
                        visited.insert(selectedId);
                        pending.push_back(selectedId);
                    }
                    while (!pending.empty())
                    {
                        const uint64_t current = pending.back();
                        pending.pop_back();
                        const auto edges = adjacency[direction].find(current);
                        if (edges != adjacency[direction].end())
                        {
                            for (const auto* link : edges->second)
                            {
                                uint64_t to = 0;
                                if (direction == 0)
                                {
                                    to = frame.PinOwner.at(link->SourcePin)->Id;
                                }
                                else
                                {
                                    to = frame.PinOwner.at(link->TargetPin)->Id;
                                }
                                document.ChainLinks.insert(link->Id);
                                // Named Reroute は Usage → 宣言へも辿る
                                uint64_t next = to;
                                if (const auto* usage = document.Graph.FindNode(to);
                                    direction == 0 && usage && usage->Kind == Kind::NamedRerouteUsage)
                                {
                                    next = usage->Reference;
                                    visited.insert(to);
                                }
                                if (visited.insert(next).second)
                                {
                                    pending.push_back(next);
                                }
                            }
                        }
                        if (direction == 1)
                        {
                            if (const auto* declaration = document.Graph.FindNode(current);
                                declaration && declaration->Kind == Kind::NamedRerouteDeclaration)
                            {
                                for (const auto usage : document.Graph.NamedRerouteUsages(current))
                                {
                                    if (visited.insert(usage).second)
                                    {
                                        pending.push_back(usage);
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
        const auto& chainLinks = document.ChainLinks;
        for (const auto& link : document.Graph.Links)
        {
            const auto source = frame.PinOwner.find(link.SourcePin);
            const auto target = frame.PinOwner.find(link.TargetPin);
            const uint64_t sourceNode = source != frame.PinOwner.end() ? source->second->Id : 0;
            const uint64_t targetNode = target != frame.PinOwner.end() ? target->second->Id : 0;
            const auto type = frame.PinType(link.SourcePin);
            const bool adjacent = frame.Selected.contains(sourceNode) || frame.Selected.contains(targetNode) ||
                                  (frame.Hovered != 0 && (frame.Hovered == sourceNode || frame.Hovered == targetNode));
            const bool chained = chainLinks.contains(link.Id);
            const bool highlight = adjacent || chained;
            const bool dim = !frame.Selected.empty() && !highlight;
            ImVec4 color = ImGui::ColorConvertU32ToFloat4(PinColor(type));
            if (source != frame.PinOwner.end())
            {
                const auto& components = source->second->SplitPins;
                const auto component = std::find(components.begin(), components.end(), link.SourcePin);
                if (component != components.end())
                {
                    color = ComponentColor(static_cast<size_t>(component - components.begin()));
                }
            }
            // 選択中は、関係する線（隣接 / 上流 / 下流）だけをはっきり見せ、ほかは大きく薄める
            color.w = dim ? 0.16f : (highlight ? 1.0f : 0.78f);
            float thickness = adjacent ? 3.0f : (chained ? 2.5f : 1.75f); // UE のワイヤーは細め
            if (link.Id == document.InsertLinkHint)
            {
                color = ImVec4(1.0f, 0.85f, 0.2f, 1.0f); // ここに挿入される
                thickness = 5.0f;
            }
            Nodes::Link(Nodes::LinkId(link.Id), Nodes::PinId(link.SourcePin), Nodes::PinId(link.TargetPin), color,
                        thickness);
            if (selectionChanged && highlight && !frame.Selected.empty())
            {
                Nodes::Flow(Nodes::LinkId(link.Id));
            }
        }

        // ---- ノード整理（ツールバー / メニュー / ショートカットからの要求）
        HandleCanvasShortcuts(document, canvasHovered, canvasFocused);
        if (document.PendingArrange != 0)
        {
            ApplyArrange(document, static_cast<ArrangeOp>(document.PendingArrange));
            document.PendingArrange = 0;
        }

        // ---- 接続の作成（ピンからドラッグ。何もない所で離すと追加メニュー → 自動接続）
        if (Nodes::BeginCreate(ImVec4(1.0f, 0.8f, 0.35f, 1.0f), 2.5f))
        {
            Nodes::PinId first;
            Nodes::PinId second;
            if (Nodes::QueryNewLink(&first, &second) && first && second)
            {
                uint64_t source = first.Get();
                uint64_t target = second.Get();
                bool input = false;
                document.Graph.FindPinNode(source, &input);
                if (input)
                {
                    std::swap(source, target);
                }
                std::string error;
                if (document.Graph.CanConnectActive(source, target, error))
                {
                    if (Nodes::AcceptNewItem(ImVec4(0.45f, 0.9f, 0.45f, 1.0f), 3.0f))
                    {
                        const auto before = document.Graph;
                        if (document.Graph.Connect(source, target, document.Error))
                        {
                            PushHistory(document, before);
                        }
                    }
                }
                else
                {
                    Nodes::RejectNewItem(ImVec4(0.9f, 0.25f, 0.2f, 1), 2.0f);
                    document.Error = error;
                }
            }
            Nodes::PinId pin;
            if (Nodes::QueryNewNode(&pin) && pin)
            {
                if (Nodes::AcceptNewItem(ImVec4(1.0f, 0.8f, 0.35f, 1.0f), 2.0f))
                {
                    document.PendingConnectPin = pin.Get();
                    document.OpenAddMenu = true;
                }
            }
        }
        Nodes::EndCreate();
        if (Nodes::BeginDelete())
        {
            Nodes::LinkId link;
            while (Nodes::QueryDeletedLink(&link))
            {
                if (Nodes::AcceptDeletedItem())
                {
                    const auto before = document.Graph;
                    if (document.Graph.RemoveLink(link.Get()))
                    {
                        PushHistory(document, before);
                    }
                }
            }
            Nodes::NodeId node;
            while (Nodes::QueryDeletedNode(&node))
            {
                const auto* value = document.Graph.FindNode(node.Get());
                if (value && IsDeletableNode(document.Graph, *value))
                {
                    if (Nodes::AcceptDeletedItem())
                    {
                        const auto before = document.Graph;
                        if (DeleteGraphNode(document.Graph, node.Get(), document.Error))
                        {
                            PushHistory(document, before);
                        }
                    }
                }
                else
                {
                    Nodes::RejectDeletedItem();
                }
            }
        }
        Nodes::EndDelete();
        if (Nodes::BeginShortcut())
        {
            if (Nodes::AcceptCopy())
            {
                CopySelection(document);
            }
            if (Nodes::AcceptPaste())
            {
                PasteSelection(document);
            }
            if (Nodes::AcceptDuplicate())
            {
                CopySelection(document);
                PasteSelection(document);
            }
        }
        Nodes::EndShortcut();

        // ---- 線のダブルクリックで中継点 / コメントのダブルクリックで名前変更
        if (const auto doubleLink = Nodes::GetDoubleClickedLink())
        {
            const auto it = std::find_if(document.Graph.Links.begin(), document.Graph.Links.end(),
                                         [&](const auto& link) { return link.Id == doubleLink.Get(); });
            if (it != document.Graph.Links.end())
            {
                const auto link = *it;
                MaterialGraph candidate = document.Graph;
                const ImVec2 at = Nodes::ScreenToCanvas(ImGui::GetMousePos());
                const auto reroute = candidate.AddNode(Kind::Reroute, at.x - 10.0f, at.y - 8.0f);
                const auto* added = candidate.FindNode(reroute);
                std::string error;
                if (added && candidate.RemoveLink(link.Id) &&
                    candidate.Connect(link.SourcePin, added->InputPins[0], error))
                {
                    const auto outputPin = candidate.FindNode(reroute)->OutputPin;
                    if (candidate.Connect(outputPin, link.TargetPin, error))
                    {
                        PushHistory(document, document.Graph);
                        document.Graph = std::move(candidate);
                        document.RestorePositions = true;
                    }
                }
            }
        }
        if (const auto doubleNode = Nodes::GetDoubleClickedNode())
        {
            if (const auto* node = document.Graph.FindNode(doubleNode.Get()))
            {
                if (node->Kind == Kind::Group)
                {
                    document.EditingComment = node->Id;
                    snprintf(document.CommentBuffer, sizeof(document.CommentBuffer), "%s", node->Name.c_str());
                }
                else if (node->Kind == Kind::FunctionCall)
                {
                    document.OpenFunction = node->Reference;
                }
                else if (node->Kind == Kind::NamedRerouteUsage)
                {
                    document.NavigateToNode = node->Reference;
                }
            }
        }

        Nodes::NodeId context;
        const bool nodeMenu = Nodes::ShowNodeContextMenu(&context);
        const bool backgroundMenu = Nodes::ShowBackgroundContextMenu();
        Nodes::PinId contextPin;
        const bool pinMenu = Nodes::ShowPinContextMenu(&contextPin);
        Nodes::Suspend();
        SetCanvasFontDensity(1.0f); // ポップアップ / ツールチップは画面座標（等倍）
        DrawCanvasOverlays(document);
        DrawRenamePopup(document);
        if (pinMenu)
        {
            document.ContextPin = contextPin.Get();
            document.AddPosition = Nodes::ScreenToCanvas(ImGui::GetMousePos());
            ImGui::OpenPopup("MaterialPinMenu");
        }
        if (ImGui::BeginPopup("MaterialPinMenu"))
        {
            DrawPinMenu(document);
            ImGui::EndPopup();
        }
        if (backgroundMenu || document.OpenAddMenu)
        {
            if (backgroundMenu)
            {
                document.PendingConnectPin = 0;
            }
            document.OpenAddMenu = false;
            document.AddPosition = Nodes::ScreenToCanvas(ImGui::GetMousePos());
            document.Search[0] = '\0';
            ImGui::OpenPopup("AddMaterialNode");
        }
        if (nodeMenu)
        {
            document.ContextNode = context.Get();
            if (const auto* node = document.Graph.FindNode(document.ContextNode))
            {
                snprintf(document.Rename, sizeof(document.Rename), "%s", node->Name.c_str());
                snprintf(document.CommentBuffer, sizeof(document.CommentBuffer), "%s", node->Comment.c_str());
                if (!Nodes::IsNodeSelected(context))
                {
                    Nodes::SelectNode(context);
                }
                ImGui::OpenPopup("MaterialNodeMenu");
            }
        }
        if (ImGui::BeginPopup("AddMaterialNode"))
        {
            DrawAddNodeMenu(document);
            ImGui::EndPopup();
        }
        else if (!ImGui::IsPopupOpen("AddMaterialNode"))
        {
            // メニューを閉じたら、保留中の自動接続も破棄する
            if (!document.OpenAddMenu)
            {
                document.PendingConnectPin = 0;
            }
        }
        if (ImGui::BeginPopup("MaterialNodeMenu"))
        {
            auto* contextNode = document.Graph.FindNode(document.ContextNode);
            const bool isComment = contextNode && contextNode->Kind == Kind::Group;
            EditorMenus::Section(isComment ? "コメント" : "ノードの操作");
            if (contextNode && contextNode->Kind != Kind::Output && contextNode->Kind != Kind::NamedRerouteUsage &&
                ImGui::InputText(isComment ? "タイトル" : "名前", document.Rename, sizeof(document.Rename),
                                 ImGuiInputTextFlags_EnterReturnsTrue))
            {
                RenameGraphNode(document, contextNode->Id, document.Rename);
                contextNode = document.Graph.FindNode(document.ContextNode);
                ImGui::CloseCurrentPopup();
            }
            if (contextNode && contextNode->Kind != Kind::Group && RenameTarget(document.Graph, contextNode->Id) &&
                EditorMenus::MenuItem(VectorIcons::Icon::Rename, "名前を変更...", "F2"))
            {
                const uint64_t target = RenameTarget(document.Graph, contextNode->Id);
                document.RenamingNode = target;
                snprintf(document.Rename, sizeof(document.Rename), "%s", document.Graph.FindNode(target)->Name.c_str());
                document.OpenRenamePopup = true;
            }
            if (contextNode && contextNode->Kind == Kind::FunctionCall &&
                EditorMenus::MenuItem(VectorIcons::Icon::Function, "関数を開く"))
            {
                document.OpenFunction = contextNode->Reference;
            }
            if (contextNode && contextNode->Kind == Kind::NamedRerouteUsage)
            {
                if (EditorMenus::MenuItem(VectorIcons::Icon::Browse, "宣言元へ移動", nullptr, false,
                                          contextNode->Reference != 0))
                {
                    document.NavigateToNode = contextNode->Reference;
                }
                if (EditorMenus::Menu(VectorIcons::Icon::Reroute, "宣言元を選択", true))
                {
                    for (const auto& declaration : document.Graph.Nodes)
                    {
                        if (declaration.Kind != Kind::NamedRerouteDeclaration)
                        {
                            continue;
                        }
                        ImGui::PushID(std::to_string(declaration.Id).c_str());
                        const bool chosen = EditorMenus::MenuItem(VectorIcons::Icon::Reroute, declaration.Name.c_str(),
                                                                  nullptr, contextNode->Reference == declaration.Id);
                        ImGui::PopID();
                        if (chosen && contextNode->Reference != declaration.Id)
                        {
                            const auto before = document.Graph;
                            const uint64_t previous = contextNode->Reference;
                            contextNode->Reference = declaration.Id;
                            if (document.Graph.Validate(document.Error))
                            {
                                ++document.Graph.Revision;
                                PushHistory(document, before);
                            }
                            else
                            {
                                contextNode->Reference = previous;
                            }
                            break;
                        }
                    }
                    ImGui::EndMenu();
                }
            }
            DrawGraphStructureMenu(document, contextNode);
            contextNode = document.Graph.FindNode(document.ContextNode); // 構造の変更でノードが消える / 移ることがある
            if (contextNode && isComment)
            {
                ImVec4 color = CommentColor(*contextNode);
                if (ImGui::ColorEdit3("色", &color.x, ImGuiColorEditFlags_NoInputs))
                {
                    if (!document.PendingEdit)
                    {
                        document.PendingEdit = document.Graph;
                    }
                    contextNode->Value = {color.x, color.y, color.z, 1.0f};
                    document.ValueChanged = true;
                    document.Dirty = true;
                }
                if (ImGui::IsItemDeactivatedAfterEdit())
                {
                    FinishValueEdit(document);
                }
            }
            else if (contextNode)
            {
                if (ImGui::InputTextWithHint("ノードコメント", "ノードの上に表示（Enter で確定）", document.CommentBuffer,
                                             sizeof(document.CommentBuffer), ImGuiInputTextFlags_EnterReturnsTrue))
                {
                    PushHistory(document, document.Graph);
                    contextNode->Comment = document.CommentBuffer;
                    ImGui::CloseCurrentPopup();
                }
                if (!contextNode->Comment.empty() && EditorMenus::MenuItem(VectorIcons::Icon::Delete, "ノードコメントを削除"))
                {
                    PushHistory(document, document.Graph);
                    contextNode->Comment.clear();
                }
                if (MaterialGraphPreview::HasPreview(*contextNode) &&
                    EditorMenus::MenuItem(
                        VectorIcons::Icon::Visible, "プレビューの表示 / 非表示", nullptr,
                        !MaterialGraphPreview::IsNodePreviewCollapsed(document.Graph, contextNode->Id)))
                {
                    MaterialGraphPreview::ToggleNodePreview(document.Graph, contextNode->Id);
                    document.Dirty = true;
                    document.RecoveryDirty = true;
                }
                if ((contextNode->Width > 0.0f || contextNode->Height > 0.0f) &&
                    EditorMenus::MenuItem(VectorIcons::Icon::Undo, "サイズを既定に戻す"))
                {
                    PushHistory(document, document.Graph);
                    contextNode->Width = 0.0f;
                    contextNode->Height = 0.0f;
                }
            }
            EditorMenus::Section("整理");
            if (Nodes::GetSelectedObjectCount() > 1)
            {
                std::vector<Nodes::NodeId> selection(static_cast<size_t>(Nodes::GetSelectedObjectCount()));
                const int count = Nodes::GetSelectedNodes(selection.data(), static_cast<int>(selection.size()));
                if (count > 1 && EditorMenus::MenuItem(VectorIcons::Icon::Function, "選択ノードを関数に折りたたむ"))
                {
                    document.FoldingSelection.clear();
                    for (int i = 0; i < count; ++i)
                    {
                        document.FoldingSelection.push_back(selection[i].Get());
                    }
                    snprintf(document.FunctionName, sizeof(document.FunctionName), "%s", "Material Function");
                    openFoldDialog = true;
                }
            }
            if (EditorMenus::Menu(VectorIcons::Icon::Arrange, "整列", true))
            {
                DrawArrangeMenuItems(document);
                ImGui::EndMenu();
            }
            EditorMenus::Section("編集");
            if (EditorMenus::MenuItem(VectorIcons::Icon::Copy, "コピー", "Ctrl+C"))
            {
                CopySelection(document);
            }
            if (EditorMenus::MenuItem(VectorIcons::Icon::Duplicate, "複製", "Ctrl+D"))
            {
                CopySelection(document);
                PasteSelection(document);
            }
            const MaterialGraphNode* sourceNode = document.Graph.FindNode(document.ContextNode);
            if (sourceNode && sourceNode->Kind != Kind::FunctionOutput && sourceNode->OutputPin &&
                (sourceNode->Kind == Kind::CustomHLSL || sourceNode->Kind == Kind::FunctionCall ||
                 sourceNode->SplitPins.empty()) && EditorMenus::Menu(VectorIcons::Icon::Link, "出力の接続先", true))
            {
                const auto sourcePin = sourceNode->OutputPin;
                for (const auto& target : document.Graph.Nodes)
                {
                    for (size_t i = 0; i < target.InputPins.size(); ++i)
                    {
                        const auto pin = target.InputPins[i];
                        std::string error;
                        const bool compatible = document.Graph.CanConnectActive(sourcePin, pin, error);
                        const auto label = target.Name + " / " + InputName(target, i);
                        ImGui::PushID(std::to_string(pin).c_str());
                        if (EditorMenus::MenuItem(VectorIcons::Icon::Link, label.c_str(), nullptr, false, compatible))
                        {
                            connection = std::make_pair(sourcePin, pin);
                        }
                        ImGui::PopID();
                    }
                }
                ImGui::EndMenu();
            }
            DrawQualityOfLifeNodeMenu(document);
            sourceNode = document.Graph.FindNode(document.ContextNode);
            if (sourceNode && IsDeletableNode(document.Graph, *sourceNode) &&
                EditorMenus::MenuItem(VectorIcons::Icon::Delete, "削除", "Delete"))
            {
                const auto before = document.Graph;
                if (DeleteGraphNode(document.Graph, document.ContextNode, document.Error))
                {
                    PushHistory(document, before);
                }
            }
            ImGui::EndPopup();
        }
        if (openFoldDialog)
        {
            ImGui::OpenPopup("関数に折りたたむ");
        }
        if (ImGui::BeginPopupModal("関数に折りたたむ", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
        {
            if (ImGui::IsWindowAppearing())
            {
                ImGui::SetKeyboardFocusHere();
            }
            const bool entered = ImGui::InputText("関数名", document.FunctionName, sizeof(document.FunctionName),
                                                  ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
            if (ImGui::Button("折りたたむ") || entered)
            {
                FinishEdits(document);
                const auto before = document.Graph;
                const uint64_t id = document.Graph.CollapseFunction(document.FoldingSelection, document.FunctionName,
                                                                    document.Error);
                if (id)
                {
                    PushHistory(document, before);
                    document.RestorePositions = true;
                    document.PendingSelection = {id};
                    document.FoldingSelection.clear();
                    ImGui::CloseCurrentPopup();
                }
                else
                {
                    ImGui::CloseCurrentPopup();
                }
            }
            ImGui::SameLine();
            if (ImGui::Button("キャンセル"))
            {
                document.FoldingSelection.clear();
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
        if (connection)
        {
            const auto before = document.Graph;
            if (document.Graph.Connect(connection->first, connection->second, document.Error))
            {
                PushHistory(document, before);
            }
        }
        Nodes::Resume();
        SetCanvasFontDensity(canvasFontDensity);
        Nodes::End();
        // キャンバスの上に重ねる操作ボタンとミニマップ（ノードより前に出すため End の後に描く）
        SetCanvasFontDensity(1.0f);
        DrawCanvasControls(document, canvasScreenMin, canvasScreenMax);
        if (document.NavigateToNode)
        {
            if (document.Graph.FindNode(document.NavigateToNode))
            {
                Nodes::SelectNode(Nodes::NodeId(document.NavigateToNode));
                Nodes::NavigateToSelection(true, 0.25f);
            }
            document.NavigateToNode = 0;
        }
        // 背景クリックは End() 内で確定する。同じフレームのキー状態と画面座標を使う。
        const auto& io = ImGui::GetIO();
        if (Nodes::GetBackgroundClickButtonIndex() == ImGuiMouseButton_Left &&
            !io.WantTextInput && !io.KeyCtrl && !io.KeyShift && !io.KeyAlt &&
            !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel))
        {
            bool found = false;
            const Kind kind = PlacementKind(found);
            if (found)
            {
                document.PendingConnectPin = 0;
                AddNodeAt(document, kind, Nodes::ScreenToCanvas(ImGui::GetMousePos()));
            }
        }
        // End() が画面座標に戻し、キャンバス全体をアイテムとして提出する。
        // ノード内の既存ドロップ先は矩形が小さいため、そちらの割り当てが優先される。
        {
            const ImVec2 min = ImGui::GetItemRectMin();
            const ImVec2 max = ImGui::GetItemRectMax();
            document.ViewCenter = Nodes::ScreenToCanvas(ImVec2((min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f));
        }
        if (ImGui::BeginDragDropTarget())
        {
            if (const auto* payload = ImGui::AcceptDragDropPayload(kFunctionPayload))
            {
                const std::string text(static_cast<const char*>(payload->Data));
                PlaceLibraryFunction(document, std::filesystem::u8path(text), Nodes::ScreenToCanvas(ImGui::GetMousePos()));
            }
            if (const auto* payload = ImGui::AcceptDragDropPayload(AssetPayloadType))
            {
                if (payload->DataSize == sizeof(AssetDragPayload))
                {
                    const auto& asset = *static_cast<const AssetDragPayload*>(payload->Data);
                    if (asset.Type == AssetType::Texture &&
                        MaterialManager::Registry().TypeOf(asset.Handle) == AssetType::Texture)
                    {
                        document.PendingConnectPin = 0;
                        const ImVec2 position = Nodes::ScreenToCanvas(ImGui::GetMousePos());
                        const auto id = AddNodeAt(document, Kind::TextureSample, position);
                        if (auto* node = document.Graph.FindNode(id))
                        {
                            node->Texture = asset.Handle;
                        }
                    }
                }
            }
            ImGui::EndDragDropTarget();
        }
        SetCanvasFontDensity(1.0f);
        Nodes::PopStyleVar(7);
        Nodes::PopStyleColor(9);
        if (document.FramesUntilFit > 0 && --document.FramesUntilFit == 0)
        {
            Nodes::NavigateToContent(0);
        }
        if (!document.RestorePositions)
        {
            TrackPositions(document);
        }
    }
}

namespace
{
    uint64_t MixHash(uint64_t hash, uint64_t value)
    {
        hash ^= value + 0x9E3779B97F4A7C15ull + (hash << 6) + (hash >> 2);
        return hash;
    }

    // 焼いたスロットの署名をまとめたもの（ライブ更新の登録し直しの判定に使う）
    uint64_t CombineBakedSignature(const MaterialGraphPreview::BakedTextures& baked)
    {
        uint64_t signature = MixHash(0xBA4Eull, baked.Mask);
        for (size_t slot = 0; slot < MaterialGraphBake::kSlotCount; ++slot)
        {
            signature = MixHash(signature, baked.SlotSignatures[slot]);
        }
        return signature;
    }

    // ---- ベイク署名の保存：<マテリアル>_GraphBake/<マテリアル>_signatures.json
    // 次のセッションで、署名が変わっていないスロットは焼き直さずに、焼いてあるテクスチャを使い続ける。
    std::filesystem::path BakeSignatureFile(const std::filesystem::path& materialPath)
    {
        const auto stem = materialPath.stem().string();
        return materialPath.parent_path() / (stem + "_GraphBake") / (stem + "_signatures.json");
    }

    std::string SignatureToHex(uint64_t value)
    {
        char text[17];
        snprintf(text, sizeof(text), "%016llx", static_cast<unsigned long long>(value));
        return text;
    }

    void SaveBakeSignatures(const std::filesystem::path& materialPath, const MaterialGraphPreview::BakedTextures& baked)
    {
        if (materialPath.empty())
        {
            return;
        }
        Json::Value root(Json::objectValue);
        root["version"] = 1;
        Json::Value slots(Json::objectValue);
        for (size_t slot = 0; slot < MaterialGraphBake::kSlotCount; ++slot)
        {
            if ((baked.Mask & (1u << slot)) && baked.Textures[slot] != 0 && baked.SlotSignatures[slot] != 0)
            {
                slots[std::to_string(slot)] = SignatureToHex(baked.SlotSignatures[slot]);
            }
        }
        root["slots"] = slots;
        Json::StreamWriterBuilder writer;
        std::string error;
        WriteAssetFile(BakeSignatureFile(materialPath), Json::writeString(writer, root), error); // 失敗しても焼き直すだけ
    }

    std::array<uint64_t, MaterialGraphBake::kSlotCount> LoadBakeSignatures(const std::filesystem::path& materialPath)
    {
        std::array<uint64_t, MaterialGraphBake::kSlotCount> signatures{};
        std::ifstream stream(BakeSignatureFile(materialPath));
        if (!stream)
        {
            return signatures;
        }
        Json::Value root;
        Json::CharReaderBuilder reader;
        std::string error;
        if (!Json::parseFromStream(reader, stream, &root, &error) || !root.isObject() || root["version"].asInt() != 1 ||
            !root["slots"].isObject())
        {
            return signatures;
        }
        for (size_t slot = 0; slot < MaterialGraphBake::kSlotCount; ++slot)
        {
            const auto& value = root["slots"][std::to_string(slot)];
            if (value.isString())
            {
                signatures[slot] = std::strtoull(value.asString().c_str(), nullptr, 16);
            }
        }
        return signatures;
    }

    // ベイク結果を受け取り、テクスチャアセットとして登録してエンジンに再読み込みさせる
    bool PollBakeJob(AssetHandle material, GraphDocument& document)
    {
        if (!document.BakeJob.valid() ||
            document.BakeJob.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        {
            return false;
        }
        MaterialGraphBake::Result result = document.BakeJob.get();
        document.BakeWarnings = result.Warnings;
        if (!result.Success)
        {
            document.FailedBakeSignature = result.Signature;
            document.BakeStatus = "ベイク失敗: " + result.Error;
            return false;
        }
        // 焼いたスロットだけを差し替え、焼かなかったスロットは前回の結果を残す。
        // ベイク中に不要になったスロット（定数に戻った式など）は捨てる。
        MaterialGraphPreview::BakedTextures baked = document.Baked;
        auto& registry = MaterialManager::Registry();
        for (size_t slot = 0; slot < MaterialGraphBake::kSlotCount; ++slot)
        {
            const uint32_t bit = 1u << slot;
            if (!(result.Mask & bit) && !(document.PendingBakeMask & bit))
            {
                baked.Textures[slot] = 0;
                baked.SlotSignatures[slot] = 0;
                baked.Mask &= ~bit;
                continue;
            }
            if (result.Files[slot].empty())
            {
                continue;
            }
            std::string error;
            const AssetHandle handle = registry.Register(result.Files[slot], AssetType::Texture, error);
            if (handle == 0)
            {
                document.BakeWarnings.push_back(std::string(MaterialGraphBake::SlotName(static_cast<MaterialTextureSlot>(slot))) +
                                                ": " + error);
                baked.Textures[slot] = 0;
                baked.SlotSignatures[slot] = 0;
                baked.Mask &= ~bit;
                continue;
            }
            baked.Textures[slot] = handle;
            baked.SlotSignatures[slot] = document.BakeJobSlotSignatures[slot];
            baked.Mask |= bit;
            // 同じパス・同じ SRV のまま中身だけ差し替える（SRV を消費しない）
            TextureManager::RequestReload(result.Files[slot]);
            MaterialGraphTextures::Invalidate(handle);
            AssetThumbnailManager::MarkDirty(handle);
        }
        if (result.Mask & (1u << static_cast<uint32_t>(MaterialTextureSlot::Emissive)))
        {
            baked.EmissivePeak = result.EmissivePeak; // Emissive を焼き直したときだけ更新する
        }
        // 全体の署名：ライブ更新の登録し直しの判定に使う（焼いたスロットの署名をまとめたもの）
        baked.Signature = CombineBakedSignature(baked);
        // ディスプレイスメントは別のジョブで焼く。スロットのベイク結果で消さない
        baked.Displacement = document.Baked.Displacement;
        baked.DisplacementSignature = document.Baked.DisplacementSignature;
        document.Baked = baked;
        SaveBakeSignatures(MaterialManager::Registry().Resolve(material), baked);
        AssetThumbnailManager::MarkDirty(material);
        char status[160];
        snprintf(status, sizeof(status), "ベイク完了: %s（%dpx / %.2f 秒 / %s）", SlotList(result.Mask).c_str(),
                 result.Resolution, result.Seconds, result.Gpu ? "GPU" : "CPU");
        document.BakeStatus = status;
        return true;
    }

    // スロットごとのベイク署名（グラフの内容かアルファの扱いが変わったときだけ計算し直す）
    const std::array<uint64_t, MaterialGraphBake::kSlotCount>& SlotSignaturesOf(GraphDocument& document,
                                                                                 uint64_t contentSignature)
    {
        const uint64_t key = MixHash(contentSignature, static_cast<uint64_t>(document.PendingAlpha) + 1);
        if (document.SlotSignaturesKey != key)
        {
            document.SlotSignatures = MaterialGraphPreview::BakeSlotSignatures(document.Graph, document.PendingAlpha);
            document.SlotSignaturesKey = key;
        }
        return document.SlotSignatures;
    }

    // ---- GPU 評価（ベイク / ノードの作成）。命令列を作れないグラフ（対応外のノード）は nullptr = CPU で評価
    std::shared_ptr<MaterialGraphGpu::Job> SubmitNodeBake(MaterialGraphBake::NodeRequest& request)
    {
        if (!MaterialGraphGpu::IsAvailable())
        {
            return nullptr;
        }
        MaterialGraphVm::Options options;
        options.TargetNode = request.Node; // 自分自身のテクスチャは外してあるので、入力（Value）がそのまま出る
        const auto program = MaterialGraphVm::Compile(request.Graph, &MaterialManager::ResolveGraphTexture, options);
        MaterialGraphGpu::BakeDesc desc;
        int dimensions = program.TargetDims;
        if (request.Graph.UsesCustomHlsl(request.Node))
        {
            const auto custom = MaterialGraphCompiler::GenerateGpu(request.Graph, &MaterialManager::ResolveGraphTexture, request.Node);
            desc.Custom = MaterialGraphGpu::CompileCustom(custom, request.GpuError);
            dimensions = custom.TargetDimensions;
            if (!desc.Custom)
            {
                return nullptr;
            }
        }
        else if (!program.Success)
        {
            return nullptr;
        }
        desc.Program = program.Texels;
        if (request.SolidTerrain && request.Graph.Settings.IsField())
        {
            desc.JobMode = request.ExportSplats ? MaterialGraphGpu::Mode::FieldSplats : MaterialGraphGpu::Mode::FieldLattice;
            desc.FieldBounds = {request.TerrainSize, request.TerrainHeight, request.TerrainBaseDepth};
            desc.Flags = request.FieldColumns() + 3;
            desc.SlotMask = request.FieldLayers() + 3;
            desc.Resolution = static_cast<int>(std::ceil(std::sqrt(double(request.FieldSampleCount()))));
            desc.Time = request.Time;
            return MaterialGraphGpu::Submit(std::move(desc));
        }
        desc.JobMode = MaterialGraphGpu::Mode::BakeNode;
        desc.Resolution = request.Resolution;
        desc.Time = request.Time;
        desc.Flags = request.Sampler == MaterialSamplerType::Normal ? 1u : 0u;
        desc.SlotMask = static_cast<uint32_t>(dimensions) << 4u;
        return MaterialGraphGpu::Submit(std::move(desc));
    }

    std::shared_ptr<MaterialGraphGpu::Job> SubmitBake(MaterialGraphBake::Request& request)
    {
        if (!MaterialGraphGpu::IsAvailable() || request.Mask == 0)
        {
            return nullptr;
        }
        MaterialGraphVm::Options options;
        options.IncludeDefaults = true; // 未接続の出力も CPU のベイクと同じ既定値にする
        // 焼くスロットに必要な出力ピンだけをコンパイルする（焼かないスロットの式は GPU で評価しない）
        options.PinMask = MaterialGraphPreview::BakePinMask(request.Mask, request.Alpha);
        const auto program = MaterialGraphVm::Compile(request.Graph, &MaterialManager::ResolveGraphTexture, options);
        MaterialGraphGpu::BakeDesc desc;
        if (request.Graph.UsesCustomHlsl())
        {
            const auto custom = MaterialGraphCompiler::GenerateGpu(request.Graph, &MaterialManager::ResolveGraphTexture);
            desc.Custom = MaterialGraphGpu::CompileCustom(custom, request.GpuError);
            if (!desc.Custom)
            {
                return nullptr;
            }
        }
        else if (!program.Success)
        {
            return nullptr;
        }
        // 旧グラフの「Color サンプラーの法線マップ」（CPU のベイクと同じ判定）
        bool legacyColorNormal = false;
        for (const auto& node : request.Graph.Nodes)
        {
            if (node.Kind != Kind::Output)
            {
                continue;
            }
            const auto* source = MaterialGraphEval::ResolveSource(request.Graph, node, static_cast<size_t>(MaterialOutputPin::Normal));
            legacyColorNormal = source && source->SplitPins.empty() && source->Kind == Kind::TextureSample &&
                                static_cast<int>(source->Value[0]) == static_cast<int>(MaterialSamplerType::Color);
            break;
        }
        desc.Program = program.Texels;
        desc.JobMode = MaterialGraphGpu::Mode::Bake;
        desc.Resolution = request.Resolution;
        desc.Time = request.Time;
        desc.Flags = static_cast<uint32_t>(request.Alpha) | (legacyColorNormal ? 4u : 0u);
        desc.SlotMask = request.Mask;
        return MaterialGraphGpu::Submit(std::move(desc));
    }

    // 変更が落ち着いたら（または手動で）ピクセルごとの式をテクスチャへ焼く
    void ScheduleBake(AssetHandle material, GraphDocument& document, uint64_t contentSignature)
    {
        if (document.PendingBakeMask == 0)
        {
            document.BakeRequested = false;
            return;
        }
        // スロットごとに、前回のベイク時と署名が同じ（= 元になる式が変わっていない）なら焼き直さない
        const auto& slotSignatures = SlotSignaturesOf(document, contentSignature);
        uint32_t staleMask = 0;
        for (size_t slot = 0; slot < MaterialGraphBake::kSlotCount; ++slot)
        {
            const uint32_t bit = 1u << slot;
            if (!(document.PendingBakeMask & bit))
            {
                continue;
            }
            const bool fresh = (document.Baked.Mask & bit) && document.Baked.Textures[slot] != 0 &&
                               document.Baked.SlotSignatures[slot] == slotSignatures[slot];
            if (!fresh)
            {
                staleMask |= bit;
            }
        }
        // 「今すぐベイク」は、古いスロットが無くても全スロットを焼き直す（従来どおり）
        const uint32_t bakeMask = staleMask != 0 ? staleMask : document.PendingBakeMask;
        uint64_t signature = MixHash(0x5C4EDull, bakeMask);
        for (size_t slot = 0; slot < MaterialGraphBake::kSlotCount; ++slot)
        {
            if (bakeMask & (1u << slot))
            {
                signature = MixHash(signature, slotSignatures[slot]);
            }
        }
        if (document.BakeJob.valid() || (staleMask == 0 && !document.BakeRequested))
        {
            return;
        }
        if (signature == document.FailedBakeSignature && !document.BakeRequested)
        {
            return; // 同じ内容で失敗したものは自動では繰り返さない
        }
        const auto& settings = document.Graph.Settings;
        const bool idle = ImGui::GetTime() - document.LastContentChange >= 0.5 && !ImGui::IsAnyItemActive();
        if (!document.BakeRequested && !(settings.AutoBake && idle))
        {
            if (!settings.AutoBake)
            {
                document.BakeStatus = "未ベイクの変更があります（「今すぐベイク」で反映）";
            }
            return;
        }
        const auto materialPath = MaterialManager::Registry().Resolve(material);
        if (materialPath.empty())
        {
            document.BakeStatus = "ベイク失敗: マテリアルのパスが見つかりません";
            document.FailedBakeSignature = signature;
            document.BakeRequested = false;
            return;
        }
        MaterialGraphBake::Request request;
        request.Graph = document.Graph;
        request.Mask = bakeMask;
        request.Alpha = document.PendingAlpha;
        request.Resolution = std::clamp(settings.BakeResolution, 64, 4096);
        request.Time = settings.BakeTime;
        request.Signature = signature;
        request.Stem = materialPath.stem().string();
        request.Directory = materialPath.parent_path() / (request.Stem + "_GraphBake");
        for (const auto& node : document.Graph.Nodes)
        {
            if (UsesNodeTexture(node.Kind) &&
                node.Texture != 0 && !request.TexturePaths.contains(node.Texture))
            {
                const auto path = MaterialManager::Registry().Resolve(node.Texture);
                if (!path.empty())
                {
                    request.TexturePaths[node.Texture] = path;
                }
            }
        }
        document.BakeJobSignature = signature;
        document.BakeJobSlotSignatures = slotSignatures;
        document.BakeJobMask = bakeMask;
        document.BakeRequested = false;
        document.BakeStatus = "ベイク中: " + SlotList(request.Mask) + "...";
        request.Gpu = SubmitBake(request); // GPU で評価（できないグラフは CPU）
        document.BakeJob = std::async(std::launch::async, [request = std::move(request)] {
            BackgroundTasks::Scope task("マテリアルのベイク");
            return MaterialGraphBake::Run(request);
        });
    }

    // Convert To Texture の変換結果を受け取り、ノードにテクスチャを割り当てる
    void PollNodeJob(GraphDocument& document)
    {
        if (!document.NodeJob.valid() ||
            document.NodeJob.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        {
            return;
        }
        const auto result = document.NodeJob.get();
        if (!result.Success)
        {
            document.NodeStatus = "変換失敗: " + result.Error;
            return;
        }
        std::string error;
        const AssetHandle handle = MaterialManager::Registry().Register(result.File, AssetType::Texture, error);
        if (handle == 0)
        {
            document.NodeStatus = "変換失敗: " + error;
            return;
        }
        TextureManager::RequestReload(result.File); // 再変換：同じパス・同じ SRV のまま中身を差し替える
        MaterialGraphTextures::Invalidate(handle);
        AssetThumbnailManager::MarkDirty(handle);
        if (auto* node = document.Graph.FindNode(result.Node))
        {
            PushHistory(document, document.Graph);
            node->Texture = handle;
            ++document.Graph.Revision;
            ++document.Graph.ParameterRevision;
            document.Dirty = true;
            document.RecoveryDirty = true;
        }
        char status[128];
        snprintf(status, sizeof(status), "変換完了（%.2f 秒）", result.Seconds);
        document.NodeStatus = status;
    }

    // ---- Displacement Mapping に直接繋いだ式（Noise など）を高さマップに焼く
    std::filesystem::path DisplacementBakeFile(const std::filesystem::path& materialPath)
    {
        const auto stem = materialPath.stem().string();
        return materialPath.parent_path() / (stem + "_GraphBake") / (stem + "_Displacement.png");
    }

    uint64_t DisplacementBakeSignature(const GraphDocument& document, uint64_t contentSignature)
    {
        return MixHash(contentSignature, 0xD15B1ACE0000ull + static_cast<uint64_t>(
                                                           std::clamp(document.Graph.Settings.BakeResolution, 64, 4096)));
    }

    // 焼き上がった高さマップをテクスチャアセットとして登録する。登録できたら true（マテリアルへ反映し直す）
    bool PollDisplacementJob(GraphDocument& document)
    {
        if (!document.DisplacementJob.valid() ||
            document.DisplacementJob.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        {
            return false;
        }
        const auto result = document.DisplacementJob.get();
        if (!result.Success)
        {
            document.FailedDisplacementSignature = document.DisplacementJobSignature;
            document.DisplacementStatus = "ディスプレイスメントのベイク失敗: " + result.Error;
            return false;
        }
        std::string error;
        const AssetHandle handle = MaterialManager::Registry().Register(result.File, AssetType::Texture, error);
        if (handle == 0)
        {
            document.FailedDisplacementSignature = document.DisplacementJobSignature;
            document.DisplacementStatus = "ディスプレイスメントのベイク失敗: " + error;
            return false;
        }
        // 同じパス・同じ SRV のまま中身だけ差し替える
        TextureManager::RequestReload(result.File);
        MaterialGraphTextures::Invalidate(handle);
        AssetThumbnailManager::MarkDirty(handle);
        document.Baked.Displacement = handle;
        document.Baked.DisplacementSignature = document.DisplacementJobSignature;
        char status[128];
        snprintf(status, sizeof(status), "ディスプレイスメントのベイク完了（%.2f 秒）", result.Seconds);
        document.DisplacementStatus = status;
        return true;
    }

    void PollSolidTerrainJob(GraphDocument& document)
    {
        if (!document.SolidTerrainJob.valid() ||
            document.SolidTerrainJob.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        {
            return;
        }
        auto result = document.SolidTerrainJob.get();
        if (!result.Success)
        {
            document.SolidTerrainStatus = "ソリッド地形の書き出し失敗: " + result.Error;
            return;
        }
        std::string error;
        document.LastFieldMetrics = result.Metrics;
        if (result.SplatCount)
        {
            document.SplatPreview = std::move(result.SplatPreview);
            ++document.SplatRevision;
            if (document.SplatPreviewOnly)
            {
                document.SolidTerrainStatus = std::to_string(result.SplatCount) + " GPU splats";
                return;
            }
            const auto file = result.File.filename().u8string();
            document.SolidTerrainStatus = std::to_string(result.SplatCount) + " GPU splats: " +
                                          std::string(file.begin(), file.end());
            return;
        }
        const auto handle = MaterialManager::Registry().Register(result.File, AssetType::Mesh, error);
        const auto filename = result.File.filename().u8string();
        const std::string displayName(filename.begin(), filename.end());
        document.SolidTerrainStatus = handle ? (result.FieldGpu ? "GPU Field: " : "書き出し完了: ") + displayName
                                            : "OBJ を書き出しました。アセット登録失敗: " + error;
    }

    void PollCloudJob(GraphDocument& document)
    {
        if (!document.CloudJob.valid())
        {
            return;
        }
        if (document.CloudJob.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        {
            return;
        }
        const MaterialGraphBake::CloudVolumeResult result = document.CloudJob.get();
        if (!result.Success)
        {
            document.CloudStatus = "フラクタル雲への適用失敗: " + result.Error;
            return;
        }
        CloudRenderer::SetCustomBaseNoise(result.Density, result.Extent, document.CloudJobLabel);
        const char* modeText = "2D→3D変換";
        if (result.EvaluatedIn3D)
        {
            modeText = "3D直接評価";
        }
        char timing[64]{};
        snprintf(timing, sizeof(timing), "%.2f 秒", result.Seconds);
        std::string status = "フラクタル雲に適用しました (" +
                             std::string(MaterialGraphBake::CloudVolumeChannelName(result.ResolvedChannel)) + " / " +
                             modeText + " / " + timing + ")";
        if (!CloudRenderer::GetSettings().Enabled)
        {
            status += "（プロシージャルクラウドで Enable clouds を有効にしてください）";
        }
        document.CloudStatus = std::move(status);
    }

    void StartCloudApplyJob(AssetHandle material, GraphDocument& document)
    {
        if (document.CloudJob.valid())
        {
            return;
        }
        MaterialGraphBake::CloudVolumeRequest request;
        request.Graph = document.Graph;
        if (document.CloudResolution == 0)
        {
            request.Extent = 64;
        }
        else
        {
            request.Extent = 128;
        }
        request.Time = document.Graph.Settings.BakeTime;
        request.Scale = document.CloudScale;
        request.Channel = static_cast<MaterialGraphBake::CloudVolumeChannel>(document.CloudChannel);
        request.Sampling = static_cast<MaterialGraphBake::CloudVolumeSampling>(document.CloudSampling);
        request.Seed = CloudRenderer::GetSettings().Seed;
        request.TexturePaths = MaterialGraphBake::CollectTexturePaths(request.Graph);

        std::string displayName = "マテリアル";
        const std::filesystem::path materialPath = MaterialManager::Registry().Resolve(material);
        if (!materialPath.empty())
        {
            displayName = ProceduralIO::ToUtf8(materialPath.stem());
        }
        document.CloudJobLabel = "マテリアルグラフ: " + displayName;
        document.CloudStatus = "フラクタル雲ノイズを生成中...";
        document.CloudJob = std::async(std::launch::async, [request = std::move(request)]() {
            BackgroundTasks::Scope task("フラクタル雲ノイズの生成");
            return MaterialGraphBake::GenerateCloudVolume(request);
        });
    }

    bool PrepareHeightNode(const MaterialGraph& graph, bool solidTerrain, MaterialGraphBake::NodeRequest& request,
                           std::string& status)
    {
        const bool field = solidTerrain && graph.Settings.IsField();
        if (field && bool(TerrainOutputLink(graph, MaterialOutputPin::Density)) ==
                     bool(TerrainOutputLink(graph, MaterialOutputPin::SignedDistance)))
        {
            status = "Field requires exactly one of Density or Signed Distance.";
            return false;
        }
        const auto* link = field ? nullptr : TerrainOutputLink(graph, MaterialOutputPin::Displacement);
        const bool hasCave = solidTerrain && TerrainOutputLink(graph, MaterialOutputPin::CaveVoid);
        if (!field && !link && !hasCave)
        {
            status = "Material Output の Displacement Mapping に高さを接続してください";
            return false;
        }
        // グラフのコピーに一時的な Convert To Texture を足し、Displacement の式をその Value へ繋いで焼く
        // （CPU / GPU の評価・保存は Convert To Texture の「Value から作成」と同じ処理）
        if (field)
        {
            if (!graph.Expand(request.Graph, status))
                return false;
        }
        else
            request.Graph = graph;
        uint64_t sourcePin = link ? link->SourcePin : 0;
        if (field)
        {
            const auto* scalar = TerrainOutputLink(request.Graph, MaterialOutputPin::Density);
            if (!scalar)
                scalar = TerrainOutputLink(request.Graph, MaterialOutputPin::SignedDistance);
            if (!scalar)
            {
                status = "Field source unavailable after expansion.";
                return false;
            }
            sourcePin = scalar->SourcePin;
        }
        const auto* source = graph.FindPinNode(sourcePin);
        if (solidTerrain && source && source->Kind == Kind::DisplacementMapping)
        {
            if (!source->Texture)
            {
                status = "Displacement Mapping に高さマップを設定してください";
                return false;
            }
            const uint64_t sampleId = request.Graph.AddNode(Kind::TextureSample, 0.0f, 0.0f);
            auto* sample = request.Graph.FindNode(sampleId);
            sample->Texture = source->Texture;
            sample->Value[0] = static_cast<float>(MaterialSamplerType::Linear);
            sourcePin = sample->OutputPin;
        }
        const uint64_t bakeNode = request.Graph.AddNode(Kind::ConvertToTexture, 0.0f, 0.0f);
        auto* node = request.Graph.FindNode(bakeNode);
        std::string error;
        if (!node || node->InputPins.empty() ||
            (sourcePin && !request.Graph.Connect(sourcePin, node->InputPins[0], error)))
        {
            status = error.empty() ? "高さ式を接続できません" : error;
            return false;
        }
        if (!sourcePin)
        {
            node->PinValues = {1.0f}; // Cave-only graphs carve a block with a flat top.
        }
        node->Texture = 0;
        request.Node = bakeNode;
        return true;
    }

    void ScheduleDisplacementBake(AssetHandle material, GraphDocument& document, uint64_t contentSignature,
                                  bool solidTerrain = false)
    {
        if (!solidTerrain && (!document.PendingDisplacementBake || document.DisplacementJob.valid()))
        {
            return;
        }
        auto& status = solidTerrain ? document.SolidTerrainStatus : document.DisplacementStatus;
        const uint64_t signature = DisplacementBakeSignature(document, contentSignature);
        const bool upToDate = document.Baked.Displacement != 0 && document.Baked.DisplacementSignature == signature;
        if (!solidTerrain && (upToDate || (signature == document.FailedDisplacementSignature && !document.BakeRequested)))
        {
            return;
        }
        const auto& settings = document.Graph.Settings;
        const bool idle = ImGui::GetTime() - document.LastContentChange >= 0.5 && !ImGui::IsAnyItemActive();
        // まだ一度も焼いていないときは、自動ベイクが無効でも焼く（焼かないと起伏が出ない）
        const bool first = document.Baked.Displacement == 0;
        if (!solidTerrain && !document.BakeRequested && !((settings.AutoBake || first) && idle))
        {
            if (!settings.AutoBake)
            {
                document.DisplacementStatus = "ディスプレイスメントに未ベイクの変更があります（「今すぐベイク」で反映）";
            }
            return;
        }
        const auto materialPath = MaterialManager::Registry().Resolve(material);
        if (materialPath.empty())
        {
            status = "マテリアルのパスが見つかりません";
            if (!solidTerrain)
            {
                document.FailedDisplacementSignature = signature;
            }
            return;
        }
        MaterialGraphBake::NodeRequest request;
        if (!PrepareHeightNode(document.Graph, solidTerrain, request, status))
        {
            if (!solidTerrain)
            {
                document.FailedDisplacementSignature = signature;
            }
            return;
        }
        const bool hasCave = solidTerrain && (document.Graph.Settings.IsField() ||
                                             TerrainOutputLink(document.Graph, MaterialOutputPin::CaveVoid));
        request.Resolution = std::clamp(settings.BakeResolution, 64, 4096);
        request.Time = settings.BakeTime;
        request.Sampler = MaterialSamplerType::Linear;
        request.HeightEncoding = true; // 16 ビット（8 ビットだと起伏が段々になる）
        request.File = DisplacementBakeFile(materialPath);
        if (solidTerrain)
        {
            request.SolidTerrain = true;
            request.ExportSplats = document.SplatExportRequested && settings.IsField();
            request.PreviewOnly = request.ExportSplats && document.SplatPreviewOnly;
            request.Resolution = request.ExportSplats ? document.SplatResolution :
                                 std::min(document.SolidTerrainResolution, hasCave ? 128 : 512);
            request.TerrainSize = document.SolidTerrainSize;
            request.TerrainHeight = document.SolidTerrainHeight;
            request.TerrainBaseDepth = document.SolidTerrainBaseDepth;
            const auto directory = materialPath.parent_path();
            const auto stem = materialPath.stem().wstring() + (request.ExportSplats ? L"_Splats" : L"_SolidTerrain");
            std::error_code pathError;
            for (unsigned int suffix = 0; ; ++suffix)
            {
                const auto name = suffix == 0 ? stem : stem + L"_" + std::to_wstring(suffix);
                request.File = directory / (name + (request.ExportSplats ? L".ply" : L".obj"));
                bool exists = std::filesystem::exists(request.File, pathError);
                if (!exists && !pathError)
                {
                    exists = std::filesystem::exists(directory / (name + L".mtl"), pathError);
                }
                if (pathError)
                {
                    status = pathError.message();
                    return;
                }
                if (!exists)
                {
                    break;
                }
            }
        }
        for (const auto& item : request.Graph.Nodes)
        {
            if (UsesNodeTexture(item.Kind) && item.Texture != 0 && !request.TexturePaths.contains(item.Texture))
            {
                const auto texturePath = MaterialManager::Registry().Resolve(item.Texture);
                if (!texturePath.empty())
                {
                    request.TexturePaths[item.Texture] = texturePath;
                }
            }
        }
        if (!solidTerrain)
        {
            document.DisplacementJobSignature = signature;
        }
        status = solidTerrain ? "ソリッド地形を作成中..." : "ディスプレイスメントをベイク中...";
        request.Gpu = SubmitNodeBake(request);
        auto& job = solidTerrain ? document.SolidTerrainJob : document.DisplacementJob;
        job = std::async(std::launch::async, [request = std::move(request)] {
            BackgroundTasks::Scope task(request.SolidTerrain ? "ソリッド地形の書き出し" : "ディスプレイスメントのベイク");
            return MaterialGraphBake::RunNode(request);
        });
    }

    // グラフ → マテリアルアセット（エンジンが描画に使う値）へ焼き込む
    void ApplyGraphToMaterial(AssetHandle material, GraphDocument& document, bool force)
    {
        if (document.LoadFailed)
        {
            return;
        }
        auto& runtime = MaterialManager::GetRuntime(material);
        if (!document.ApplyInitialized)
        {
            // 既存のテクスチャのうち、グラフの Texture Sample と同じものは「グラフ管理」とみなす
            for (size_t slot = 0; slot < runtime.Editing.Textures.size(); ++slot)
            {
                const AssetHandle texture = runtime.Editing.Textures[slot];
                for (const auto& node : document.Graph.Nodes)
                {
                    if (texture != 0 && node.Kind == Kind::TextureSample && node.Texture == texture)
                    {
                        document.ManagedSlots |= 1u << slot;
                    }
                }
            }
            // 以前のセッションで焼いたテクスチャがあれば、それもグラフ管理（ベイクし直すまで使い続ける）
            const auto materialPath = MaterialManager::Registry().Resolve(material);
            if (!materialPath.empty())
            {
                const auto stem = materialPath.stem().string();
                const auto directory = materialPath.parent_path() / (stem + "_GraphBake");
                const auto savedSignatures = LoadBakeSignatures(materialPath);
                for (size_t slot = 0; slot < MaterialGraphBake::kSlotCount; ++slot)
                {
                    const auto file =
                        directory / (stem + "_" + MaterialGraphBake::SlotName(static_cast<MaterialTextureSlot>(slot)) + ".png");
                    std::error_code exists;
                    if (runtime.Editing.Textures[slot] == 0 || !std::filesystem::exists(file, exists))
                    {
                        continue;
                    }
                    std::string error;
                    const AssetHandle handle = MaterialManager::Registry().Register(file, AssetType::Texture, error);
                    if (handle != 0 && handle == runtime.Editing.Textures[slot])
                    {
                        document.Baked.Textures[slot] = handle;
                        // 保存した署名：現在のグラフの署名と同じなら、ScheduleBake が焼き直さずに使い続ける
                        document.Baked.SlotSignatures[slot] = savedSignatures[slot];
                        document.Baked.Mask |= 1u << slot;
                        document.ManagedSlots |= 1u << slot;
                        if (slot == static_cast<size_t>(MaterialTextureSlot::Emissive))
                        {
                            document.Baked.EmissivePeak = runtime.Editing.EmissiveIntensity;
                        }
                    }
                }
            }
            document.Baked.Signature = CombineBakedSignature(document.Baked);
            // 以前のセッションで焼いたディスプレイスメント（焼き直すまで使い続ける）
            if (!materialPath.empty() && runtime.Editing.DisplacementMap != 0)
            {
                const auto file = DisplacementBakeFile(materialPath);
                std::error_code exists;
                if (std::filesystem::exists(file, exists))
                {
                    std::string error;
                    const AssetHandle handle = MaterialManager::Registry().Register(file, AssetType::Texture, error);
                    if (handle != 0 && handle == runtime.Editing.DisplacementMap)
                    {
                        document.Baked.Displacement = handle;
                    }
                }
            }
            document.ApplyInitialized = true;
        }
        if (PollBakeJob(material, document))
        {
            force = true; // 焼き上がったテクスチャを割り当てる
        }
        if (PollDisplacementJob(document))
        {
            force = true; // 焼き上がった高さマップをディスプレイスメントに割り当てる
        }
        // 同じフレームの 2 回目（Draw と DrawPreviewPanel）は、強制でなく何も変わっていなければ何もしない
        const int frame = ImGui::GetFrameCount();
        if (!force && document.SignatureFrame == frame && document.AppliedSignature == document.FrameSignature)
        {
            return;
        }
        const uint64_t signature = MaterialGraphPreview::ContentSignature(document.Graph);
        document.SignatureFrame = frame;
        document.FrameSignature = signature;
        MaterialGraphPreview::ShareContentSignature(document.Graph, signature);
        const double now = ImGui::GetTime();
        if (signature != document.LastContentSignature)
        {
            document.LastContentSignature = signature;
            document.LastContentChange = now;
        }
        // ドラッグ / カラーピッカー操作中は毎フレーム値が変わる。反映（CPU 評価・VM コンパイル・
        // マテリアル更新・サムネイル再描画）は 20Hz に間引き、手を離したら次のフレームで必ず反映する
        constexpr double kEditingApplyInterval = 1.0 / 20.0;
        const bool editing = ImGui::IsAnyItemActive();
        const bool due = !editing || document.LastApplyTime < 0.0 || now - document.LastApplyTime >= kEditingApplyInterval;
        if (force || (signature != document.AppliedSignature && due))
        {
            document.AppliedSignature = signature;
            document.LastApplyTime = now;
            auto baked = MaterialGraphPreview::BakeToMaterial(document.Graph, runtime.Editing, document.ManagedSlots,
                                                             &document.Baked);
            document.ManagedSlots = baked.ManagedSlots;
            document.ApplyNotes = std::move(baked.Notes);
            document.PendingBakeMask = baked.TextureBakeMask;
            document.PendingDisplacementBake = baked.DisplacementBake;
            document.PendingAlpha = baked.Alpha;
            if (baked.HasOutput && !(baked.Data == runtime.Editing))
            {
                MaterialManager::SetEditing(material, baked.Data);
            }
            // 描画時評価（GPU）：グラフをプログラムにしてエンジンのシェーダーへ渡す（値の変更でも再コンパイル不要）
            MaterialManager::SetGraphProgram(material, &document.Graph);
        }
        const bool manualBake = document.BakeRequested;
        ScheduleBake(material, document, signature);
        document.BakeRequested = document.BakeRequested || (manualBake && document.PendingDisplacementBake);
        ScheduleDisplacementBake(material, document, signature);
        if (manualBake && document.PendingDisplacementBake)
        {
            document.BakeRequested = false;
        }
        PollNodeJob(document);
        // ライブ更新：Time を使う式を、ベイク済みテクスチャへ書き込み続ける（内容かベイクが変わったときだけ登録し直す）
        // 登録はグラフ全体のシリアライズを伴うので、操作中は行わず、反映が追いついてから 1 回だけ行う
        const uint64_t liveSignature =
            MixHash(MixHash(MixHash(signature, document.Baked.Signature), document.Baked.DisplacementSignature),
                    static_cast<uint64_t>(document.PendingAlpha) + 1);
        if (liveSignature != document.LiveSignature && !document.BakeJob.valid() && !editing &&
            document.AppliedSignature == signature)
        {
            document.LiveSignature = liveSignature;
            std::array<std::filesystem::path, MaterialGraphBake::kSlotCount> files{};
            for (size_t slot = 0; slot < MaterialGraphBake::kSlotCount; ++slot)
            {
                if ((document.Baked.Mask & (1u << slot)) && document.Baked.Textures[slot] != 0)
                {
                    files[slot] = MaterialManager::Registry().Resolve(document.Baked.Textures[slot]);
                }
            }
            const std::filesystem::path displacementFile =
                document.Baked.Displacement != 0 ? MaterialManager::Registry().Resolve(document.Baked.Displacement)
                                                 : std::filesystem::path{};
            MaterialGraphLive::Register(material, document.Graph, files, document.Baked.EmissivePeak,
                                        document.PendingAlpha, displacementFile);
        }
    }

    MaterialGraph* FindFunctionBody(MaterialGraph& graph, std::span<const uint64_t> path)
    {
        auto* body = &graph;
        for (const auto id : path)
        {
            body = body->FindFunction(id);
            if (!body)
            {
                return nullptr;
            }
        }
        return body;
    }

    void SyncFunctionTab(GraphDocument& root, GraphDocument& tab, const MaterialGraph& body)
    {
        if (tab.SyncedRevision == root.Graph.Revision)
        {
            return;
        }
        const std::string bodyText = body.Serialize();
        // 編集中でなく、内容も前回の同期から変わっていなければ、前回のシリアライズ結果と比べるだけで済む
        const bool cacheValid = !tab.SyncedSerialized.empty() && !tab.Dirty && !tab.PendingEdit && !tab.PendingMove &&
                                MaterialGraphPreview::ContentSignature(tab.Graph) == tab.SyncedContent;
        const bool differs = cacheValid ? tab.SyncedSerialized != bodyText : tab.Graph.Serialize() != bodyText;
        if (differs)
        {
            tab.Graph = body;
            tab.RestorePositions = true;
            tab.CanvasSignature = ~0ull;
            tab.PendingEdit.reset();
            tab.PendingMove.reset();
            tab.Dirty = false;
        }
        // ここでタブのグラフは関数本体と同じ内容になっている
        tab.SyncedSerialized = bodyText;
        tab.SyncedContent = MaterialGraphPreview::ContentSignature(tab.Graph);
        tab.SyncedRevision = root.Graph.Revision;
    }

    void CommitFunctionTab(GraphDocument& root, GraphDocument& tab)
    {
        if (!tab.Dirty || tab.PendingEdit || tab.PendingMove)
        {
            return;
        }
        const auto* current = FindFunctionBody(root.Graph, tab.FunctionPath);
        if (!current)
        {
            tab.Dirty = false;
            return;
        }
        MaterialGraph candidate = root.Graph;
        auto* body = FindFunctionBody(candidate, tab.FunctionPath);
        const auto name = body->FunctionName;
        *body = tab.Graph;
        body->FunctionName = name;
        const auto path = std::span<const uint64_t>(tab.FunctionPath);
        auto* parent = FindFunctionBody(candidate, path.first(path.size() - 1));
        parent->RefreshFunctionPorts(path.back());
        MaterialGraph expanded;
        if (!candidate.Validate(tab.Error) || !candidate.Expand(expanded, tab.Error) || !expanded.Validate(tab.Error))
        {
            tab.Graph = *current;
            tab.RestorePositions = true;
            tab.CanvasSignature = ~0ull;
        }
        else
        {
            PushHistory(root, root.Graph);
            ++candidate.Revision;
            root.Graph = std::move(candidate);
        }
        tab.SyncedRevision = root.Graph.Revision;
        tab.SyncedSerialized.clear(); // コミットで内容が変わったので、次の同期では完全に比べ直す
        tab.Dirty = false;
        tab.Undo.clear();
        tab.Redo.clear();
    }

    void FlushFunctionEdits(GraphDocument& root)
    {
        if (auto* tab = root.ActiveFunctionTab)
        {
            FinishEdits(*tab);
            CommitFunctionTab(root, *tab);
        }
    }

    void DrawGraphTabs(GraphDocument& root)
    {
        auto* previous = root.ActiveFunctionTab;
        root.ActiveFunctionTab = nullptr;
        GraphDocument* canvas = nullptr;
        std::vector<uint64_t> openPath;
        const bool hasFunctionTabs = std::any_of(root.FunctionTabs.begin(), root.FunctionTabs.end(), [&](const auto& tab) {
            return tab->TabOpen && FindFunctionBody(root.Graph, tab->FunctionPath);
        });
        if (!hasFunctionTabs)
        {
            // 関数タブを開いていないときはタブの行を出さず、グラフを広く使う
            if (previous)
            {
                FinishEdits(*previous);
                CommitFunctionTab(root, *previous);
            }
            Nodes::SetCurrentEditor(root.Context);
            DrawCanvas(root);
            canvas = &root;
        }
        else if (ImGui::BeginTabBar("MaterialGraphTabs", ImGuiTabBarFlags_AutoSelectNewTabs))
        {
            const auto rootFlags = root.SelectTab ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
            root.SelectTab = false;
            if (ImGui::BeginTabItem("Material Graph", nullptr, rootFlags))
            {
                if (previous)
                {
                    FinishEdits(*previous);
                    CommitFunctionTab(root, *previous);
                }
                Nodes::SetCurrentEditor(root.Context);
                DrawCanvas(root);
                canvas = &root;
                ImGui::EndTabItem();
            }
            for (auto& tab : root.FunctionTabs)
            {
                const auto* body = FindFunctionBody(root.Graph, tab->FunctionPath);
                if (!body)
                {
                    tab->TabOpen = false;
                }
                if (!tab->TabOpen)
                {
                    continue;
                }
                std::string label = body->FunctionName + "###Function";
                for (const auto id : tab->FunctionPath)
                {
                    label += "/" + std::to_string(id);
                }
                const auto flags = tab->SelectTab ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
                tab->SelectTab = false;
                if (ImGui::BeginTabItem(label.c_str(), &tab->TabOpen, flags))
                {
                    if (previous && previous != tab.get())
                    {
                        FinishEdits(*previous);
                        CommitFunctionTab(root, *previous);
                        body = FindFunctionBody(root.Graph, tab->FunctionPath);
                    }
                    if (body)
                    {
                        SyncFunctionTab(root, *tab, *body);
                        root.ActiveFunctionTab = tab.get();
                        // パンくずリスト：押した段（マテリアル本体 / 親の関数）へ移る
                        std::vector<std::string> crumbs{"Material"};
                        std::vector<uint64_t> crumbPath;
                        for (const auto id : tab->FunctionPath)
                        {
                            crumbPath.push_back(id);
                            const auto* crumb = FindFunctionBody(root.Graph, crumbPath);
                            crumbs.push_back(crumb ? crumb->FunctionName : std::string("?"));
                        }
                        if (const int clicked = GraphUI::Breadcrumb(crumbs); clicked == 0)
                        {
                            root.SelectTab = true;
                        }
                        else if (clicked > 0)
                        {
                            openPath.assign(tab->FunctionPath.begin(), tab->FunctionPath.begin() + clicked);
                        }
                        if (!tab->Error.empty())
                        {
                            ImGui::TextWrapped("%s", tab->Error.c_str());
                        }
                        Nodes::SetCurrentEditor(tab->Context);
                        DrawCanvas(*tab);
                        PollNodeJob(*tab);
                        CommitFunctionTab(root, *tab);
                        canvas = tab.get();
                    }
                    ImGui::EndTabItem();
                }
            }
            ImGui::EndTabBar();
        }
        if (previous && !canvas)
        {
            FinishEdits(*previous);
            CommitFunctionTab(root, *previous);
        }
        if (canvas && canvas->OpenFunction && openPath.empty())
        {
            openPath = canvas->FunctionPath;
            openPath.push_back(canvas->OpenFunction);
            canvas->OpenFunction = 0;
        }
        if (!openPath.empty() && FindFunctionBody(root.Graph, openPath))
        {
            auto found = std::find_if(root.FunctionTabs.begin(), root.FunctionTabs.end(),
                                      [&](const auto& tab) { return tab->FunctionPath == openPath; });
            if (found == root.FunctionTabs.end())
            {
                auto tab = std::make_unique<GraphDocument>();
                tab->FunctionPath = std::move(openPath);
                tab->Material = root.Material;
                CreateCanvasContext(*tab);
                root.FunctionTabs.push_back(std::move(tab));
                found = std::prev(root.FunctionTabs.end());
            }
            (*found)->TabOpen = true;
            (*found)->SelectTab = true;
        }
        root.SelectedNode = 0;
        if (canvas == &root)
        {
            Nodes::NodeId selected[2];
            if (Nodes::GetSelectedNodes(selected, 2) == 1)
            {
                root.SelectedNode = selected[0].Get();
            }
        }
        Nodes::SetCurrentEditor(root.Context);
    }
} // namespace

uint64_t MaterialGraphEditor::SolidGraphRevision(AssetHandle material)
{
    return Document(material).FrameSignature;
}

bool MaterialGraphEditor::PrepareSolid(AssetHandle material, MaterialGraphBake::NodeRequest& request, std::string& error)
{
    auto& document = Document(material);
    if (document.LoadFailed)
    {
        error = document.Error;
        return false;
    }
    if (!PrepareHeightNode(document.Graph, true, request, error))
    {
        return false;
    }
    request.SolidTerrain = true;
    request.Time = document.Graph.Settings.BakeTime;
    for (const auto& node : request.Graph.Nodes)
    {
        if (UsesNodeTexture(node.Kind) && node.Texture)
        {
            request.TexturePaths.try_emplace(node.Texture, MaterialManager::Registry().Resolve(node.Texture));
        }
    }
    request.Gpu = SubmitNodeBake(request);
    return true;
}

void MaterialGraphEditor::BeginFrame()
{
    focusedMaterial = 0;
    for (auto& [handle, document] : documents)
    {
        PollNodeJob(*document); // Convert To Texture の変換結果（エディターを描いていないフレームでも受け取る）
        // エディターを描いていないフレームでもベイク結果を受け取って反映する
        if ((document->BakeJob.valid() &&
             document->BakeJob.wait_for(std::chrono::seconds(0)) == std::future_status::ready) ||
            (document->DisplacementJob.valid() &&
             document->DisplacementJob.wait_for(std::chrono::seconds(0)) == std::future_status::ready))
        {
            ApplyGraphToMaterial(handle, *document, true);
        }
        if (document->ShaderJob.valid() &&
            document->ShaderJob.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
        {
            auto result = document->ShaderJob.get();
            if (result.Success())
            {
                document->Shader = std::move(result);
                document->Error.clear();
                if (document->CompilingRevision == document->Graph.Revision)
                {
                    document->Status = "DXCでシェーダーをコンパイルしました。";
                }
                else
                {
                    document->Status = "コンパイル中にグラフが変更されました。再コンパイルしてください。";
                }
            }
            else
            {
                document->Error = result.Error;
            }
        }
    }
}

namespace
{
    // ============================================================ 関数ライブラリ（<アセット>/MaterialFunctions/*.mfunc）
    struct FunctionLibraryEntry
    {
        std::filesystem::path Path;
        std::string Name;
        std::string Folder;
    };
    std::vector<FunctionLibraryEntry> libraryEntries;
    double libraryScanTime = -1000.0;
    bool showFunctionLibrary = false;
    char librarySearch[64]{};

    std::string Utf8(const std::filesystem::path& path)
    {
        const auto text = path.u8string();
        return std::string(text.begin(), text.end());
    }

    // '/' 区切りの UTF-8（FunctionSource の保存 / 比較用）
    std::string GenericUtf8(const std::filesystem::path& path)
    {
        const auto text = path.generic_u8string();
        return std::string(text.begin(), text.end());
    }

    std::filesystem::path LibraryDirectory()
    {
        return MaterialManager::Registry().Root() / "MaterialFunctions";
    }

    void ScanFunctionLibrary(bool force)
    {
        const double now = ImGui::GetTime();
        if (!force && now - libraryScanTime < 3.0)
        {
            return;
        }
        libraryScanTime = now;
        libraryEntries.clear();
        const auto root = LibraryDirectory();
        std::error_code error;
        if (!std::filesystem::is_directory(root, error))
        {
            return;
        }
        for (std::filesystem::recursive_directory_iterator it(root, error), end; !error && it != end; it.increment(error))
        {
            if (!it->is_regular_file(error) || it->path().extension() != ".mfunc")
            {
                continue;
            }
            FunctionLibraryEntry entry;
            entry.Path = it->path();
            entry.Name = Utf8(it->path().stem());
            entry.Folder = Utf8(std::filesystem::relative(it->path().parent_path(), root, error));
            if (entry.Folder == ".")
            {
                entry.Folder.clear();
            }
            libraryEntries.push_back(std::move(entry));
        }
        std::sort(libraryEntries.begin(), libraryEntries.end(), [](const auto& a, const auto& b) {
            return std::tie(a.Folder, a.Name) < std::tie(b.Folder, b.Name);
        });
    }

    uint64_t PlaceLibraryFunction(GraphDocument& document, const std::filesystem::path& path, ImVec2 position)
    {
        const auto before = document.Graph;
        const uint64_t function = document.Graph.ImportFunctionFile(path, document.Error);
        if (!function)
        {
            return 0;
        }
        AppendHistory(document, before);
        document.PendingConnectPin = 0;
        const uint64_t call = AddNodeAt(document, Kind::FunctionCall, position, function);
        if (call)
        {
            document.Undo.pop_back(); // 取り込みと配置を 1 回の Undo にまとめる
            document.Status = "関数ライブラリから配置しました: " + Utf8(path.filename());
        }
        return call;
    }

    // 関数を、ライブラリに保存する（同名は上書き）。保存後は呼び出し元の FunctionSource を更新
    bool SaveFunctionToLibrary(GraphDocument& document, uint64_t function)
    {
        auto* body = document.Graph.FindFunction(function);
        if (!body)
        {
            return false;
        }
        std::string name = body->FunctionName;
        for (char& c : name)
        {
            if (std::strchr("\\\\/:*?\"<>|", c))
            {
                c = '_';
            }
        }
        const auto directory = LibraryDirectory();
        std::error_code error;
        std::filesystem::create_directories(directory, error);
        const auto path = directory / std::filesystem::u8path(name + ".mfunc");
        if (!document.Graph.ExportFunction(function, path, document.Error))
        {
            return false;
        }
        body = document.Graph.FindFunction(function);
        body->FunctionSource = GenericUtf8(path);
        document.Dirty = true;
        document.RecoveryDirty = true;
        document.Status = "関数ライブラリに保存しました: " + Utf8(path.filename());
        ScanFunctionLibrary(true);
        return true;
    }

    void DrawFunctionLibrary(GraphDocument& canvas)
    {
        ScanFunctionLibrary(false);
        ImGui::TextUnformatted("関数ライブラリ");
        ImGui::SameLine();
        if (ImGui::SmallButton("更新"))
        {
            ScanFunctionLibrary(true);
        }
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputTextWithHint("##LibrarySearch", "検索", librarySearch, sizeof(librarySearch));
        ImGuiTextFilter filter(librarySearch);
        ImGui::TextDisabled("ドラッグでグラフに配置 / ダブルクリックで中央に配置");
        ImGui::Separator();
        if (libraryEntries.empty())
        {
            ImGui::TextWrapped("まだ関数がありません。関数ノードを右クリック →「Material Function」→"
                               "「関数ライブラリに保存」で追加できます。");
            ImGui::TextDisabled("%s", Utf8(LibraryDirectory()).c_str());
            return;
        }
        std::string folder = "\x01";
        for (size_t i = 0; i < libraryEntries.size(); ++i)
        {
            const auto& entry = libraryEntries[i];
            const std::string search = entry.Folder + " " + entry.Name;
            if (!filter.PassFilter(search.c_str()))
            {
                continue;
            }
            if (entry.Folder != folder)
            {
                folder = entry.Folder;
                if (!folder.empty())
                {
                    ImGui::SeparatorText(folder.c_str());
                }
            }
            ImGui::PushID(static_cast<int>(i));
            bool used = false;
            const std::string source = GenericUtf8(entry.Path);
            for (const auto& function : canvas.Graph.Functions)
            {
                used |= function.FunctionSource == source;
            }
            if (ImGui::Selectable(entry.Name.c_str(), used, ImGuiSelectableFlags_AllowDoubleClick) &&
                ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
            {
                PlaceLibraryFunction(canvas, entry.Path, canvas.ViewCenter);
                canvas.RestorePositions = true;
            }
            ImGui::SetItemTooltip("%s%s", Utf8(entry.Path).c_str(), used ? "\n（このグラフで使用中）" : "");
            if (ImGui::BeginDragDropSource())
            {
                ImGui::SetDragDropPayload(kFunctionPayload, source.c_str(), source.size() + 1);
                ImGui::Text("Material Function: %s", entry.Name.c_str());
                ImGui::EndDragDropSource();
            }
            ImGui::PopID();
        }
    }

    // ============================================================ マテリアルインスタンス
    // 親のグラフ（開いていれば保存済みの状態、閉じていれば .graph.json）
    bool LoadParentGraph(AssetHandle parent, MaterialGraph& graph, std::string& error)
    {
        if (const auto found = documents.find(parent); found != documents.end() && !found->second->LoadFailed)
        {
            graph = found->second->SavedGraph;
            return true;
        }
        auto path = MaterialManager::Registry().Resolve(parent);
        if (path.empty())
        {
            error = "親マテリアルが見つかりません。";
            return false;
        }
        path += ".graph.json";
        return MaterialGraph::Load(path, graph, error);
    }

    // 上書きを当て直す（Revision は増やし続ける）
    void ApplyInstanceOverrides(GraphDocument& document, std::vector<MaterialParameterOverride> overrides)
    {
        if (!document.InstanceBase)
        {
            return;
        }
        const auto revision = document.Graph.Revision;
        const auto parameterRevision = document.Graph.ParameterRevision;
        document.Graph = MaterialGraph::BuildInstance(*document.InstanceBase, document.Graph.InstanceParent, overrides);
        document.Graph.Revision = revision + 1;
        document.Graph.ParameterRevision = parameterRevision + 1;
        document.Dirty = true;
        document.RecoveryDirty = true;
    }

    bool RebuildInstance(GraphDocument& document)
    {
        if (!document.Graph.InstanceParent)
        {
            return false;
        }
        MaterialGraph parent;
        std::string error;
        if (!LoadParentGraph(document.Graph.InstanceParent, parent, error))
        {
            document.Status = "親マテリアルのグラフを読めません（保存済みの値を使います）: " + error;
            return false;
        }
        document.InstanceBase = std::move(parent);
        ApplyInstanceOverrides(document, document.Graph.InstanceOverrides);
        return true;
    }

    // 親を保存したとき：インスタンス（開いている / 閉じている）を作り直す
    int UpdateInstancesOf(AssetHandle parent, const MaterialGraph& parentGraph, int depth)
    {
        if (depth > 8)
        {
            return 0;
        }
        int updated = 0;
        for (auto& [handle, document] : documents)
        {
            if (handle != parent && document && document->Graph.InstanceParent == parent)
            {
                document->InstanceBase = parentGraph;
                ApplyInstanceOverrides(*document, document->Graph.InstanceOverrides);
                ++updated;
            }
        }
        auto& registry = MaterialManager::Registry();
        for (const auto handle : registry.HandlesOfType(AssetType::Material))
        {
            if (handle == parent || documents.contains(handle))
            {
                continue;
            }
            auto path = registry.Resolve(handle);
            if (path.empty())
            {
                continue;
            }
            path += ".graph.json";
            std::vector<char> bytes;
            if (!CacheFile::Load(path, bytes, 64 * 1024 * 1024))
            {
                continue;
            }
            const std::string contents(bytes.begin(), bytes.end());
            if (contents.find("\"instance\"") == std::string::npos)
            {
                continue;
            }
            MaterialGraph child;
            std::string error;
            if (!MaterialGraph::Deserialize(contents, child, error) || child.InstanceParent != parent)
            {
                continue;
            }
            auto rebuilt = MaterialGraph::BuildInstance(parentGraph, parent, child.InstanceOverrides);
            if (rebuilt.Save(path, error))
            {
                MaterialManager::GetRuntime(handle).GraphChecked = false; // 描画時評価を読み直す
                ++updated;
                updated += UpdateInstancesOf(handle, rebuilt, depth + 1);
            }
        }
        return updated;
    }

    enum class InstancePathState
    {
        Unused,
        Occupied,
        Error
    };

    InstancePathState ProbeInstancePath(const std::filesystem::path& path, std::string& error)
    {
        // Attributes describe the directory entry itself, including dangling reparse points.
        if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES)
        {
            return InstancePathState::Occupied;
        }
        const DWORD reason = GetLastError();
        if (reason == ERROR_FILE_NOT_FOUND)
        {
            return InstancePathState::Unused;
        }
        error = "インスタンスの保存先を確認できません: " + Utf8(path.filename()) +
                " (" + std::to_string(reason) + ")";
        return InstancePathState::Error;
    }

    std::filesystem::path FindInstancePath(const std::filesystem::path& parent, std::string& error)
    {
        const auto directory = parent.parent_path();
        const auto base = parent.stem().wstring() + L"_Inst";
        const auto extension = parent.extension().wstring();
        // Include the temporary files used by WriteAssetFile as well as existing asset data.
        constexpr std::array suffixes{L"", L".meta", L".graph.json", L".graph.json.meta", L".graph.recovery.json",
                                      L".tmp", L".meta.tmp", L".graph.json.tmp"};
        for (int index = 1; index < 1000; ++index)
        {
            const auto stem = base + (index == 1 ? std::wstring() : std::to_wstring(index));
            const auto target = directory / (stem + extension);
            auto state = InstancePathState::Unused;
            for (const auto* suffix : suffixes)
            {
                auto path = target;
                path += suffix;
                state = ProbeInstancePath(path, error);
                if (state != InstancePathState::Unused)
                {
                    break;
                }
            }
            if (state == InstancePathState::Unused)
            {
                state = ProbeInstancePath(directory / (stem + L"_GraphBake"), error);
            }
            if (state == InstancePathState::Error)
            {
                return {};
            }
            if (state == InstancePathState::Unused)
            {
                return target;
            }
        }
        error = "空いているインスタンス名がありません。別の名前の親マテリアルを使うか保存先を整理してください。";
        return {};
    }

    bool CreateMaterialInstance(AssetHandle parent, GraphDocument& parentDocument)
    {
        auto& registry = MaterialManager::Registry();
        const auto parentPath = registry.Resolve(parent);
        if (parentPath.empty())
        {
            parentDocument.Error = "親マテリアルのパスが分かりません。";
            return false;
        }
        if (parentDocument.Dirty)
        {
            parentDocument.Error = "先に親マテリアルのグラフを保存してください（インスタンスは保存済みの状態を使います）。";
            return false;
        }
        const auto target = FindInstancePath(parentPath, parentDocument.Error);
        if (target.empty())
        {
            return false;
        }
        std::string message;
        if (!MaterialSerializer::Save(target, MaterialManager::GetRuntime(parent).Editing, message))
        {
            parentDocument.Error = "インスタンスを作れません: " + message;
            return false;
        }
        const auto handle = registry.Register(target, AssetType::Material, message);
        if (!handle)
        {
            parentDocument.Error = "インスタンスを登録できません: " + message;
            return false;
        }
        const auto graph = MaterialGraph::BuildInstance(parentDocument.SavedGraph, parent, {});
        if (!graph.Save(std::filesystem::path(target.wstring() + L".graph.json"), message))
        {
            parentDocument.Error = "インスタンスのグラフを保存できません: " + message;
            return false;
        }
        MaterialGraphEditor::ForgetMaterial(handle);
        MaterialManager::Revert(handle);
        MaterialManager::Discard(handle);
        parentDocument.Status = "マテリアルインスタンスを作成しました: " + Utf8(target.filename());
        MaterialGraphEditor::OpenMaterial(handle);
        return true;
    }

    // インスタンスのパラメーター一覧（名前ごとに 1 つ。親グラフの並び順）
    void DrawInstancePanel(AssetHandle material, GraphDocument& document)
    {
        auto& graph = document.Graph;
        auto& registry = MaterialManager::Registry();
        const auto parentPath = registry.Resolve(graph.InstanceParent);
        ImGui::SeparatorText("マテリアルインスタンス");
        ImGui::Text("親: %s", parentPath.empty() ? "（見つかりません）" : Utf8(parentPath.filename()).c_str());
        ImGui::SameLine();
        ImGui::BeginDisabled(parentPath.empty());
        if (ImGui::SmallButton("親を開く"))
        {
            MaterialGraphEditor::OpenMaterial(graph.InstanceParent);
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("親から読み直す"))
        {
            PushHistory(document, document.Graph);
            RebuildInstance(document);
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::SmallButton("すべての上書きを解除"))
        {
            PushHistory(document, document.Graph);
            ApplyInstanceOverrides(document, {});
        }
        ImGui::TextDisabled("チェックした項目だけ親の値を上書きします。グラフは親を編集してください"
                            "（親を保存するとインスタンスにも反映）。");
        if (!document.InstanceBase)
        {
            RebuildInstance(document);
        }
        if (!document.InstanceBase)
        {
            return;
        }
        if (document.PendingEdit && !ImGui::IsAnyItemActive() &&
            !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel))
        {
            FinishValueEdit(document);
        }
        auto overrides = graph.InstanceOverrides;
        bool changed = false;
        bool discrete = false;
        std::unordered_set<std::string> seen;
        if (!ImGui::BeginTable("InstanceParameters", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV |
                                                            ImGuiTableFlags_SizingStretchProp))
        {
            return;
        }
        ImGui::TableSetupColumn("##Override", ImGuiTableColumnFlags_WidthFixed, 24.0f);
        ImGui::TableSetupColumn("パラメーター", ImGuiTableColumnFlags_WidthStretch, 0.4f);
        ImGui::TableSetupColumn("値", ImGuiTableColumnFlags_WidthStretch, 0.6f);
        ImGui::TableHeadersRow();
        for (const auto& baseNode : document.InstanceBase->Nodes)
        {
            if (!MaterialGraph::IsInstanceParameter(baseNode) || !seen.insert(baseNode.Name).second)
            {
                continue;
            }
            const bool texture = baseNode.Kind != Kind::ScalarParameter && baseNode.Kind != Kind::VectorParameter &&
                                 baseNode.Kind != Kind::Vector2Parameter && baseNode.Kind != Kind::ColorParameter &&
                                 baseNode.Kind != Kind::StaticSwitch;
            auto found = std::find_if(overrides.begin(), overrides.end(),
                                      [&](const auto& item) { return item.Name == baseNode.Name; });
            bool active = found != overrides.end() && (!texture || found->HasTexture);
            ImGui::PushID(baseNode.Name.c_str());
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            if (ImGui::Checkbox("##On", &active))
            {
                if (active)
                {
                    MaterialParameterOverride item;
                    item.Name = baseNode.Name;
                    item.Value = baseNode.Value;
                    item.Texture = baseNode.Texture;
                    item.HasTexture = texture;
                    overrides.push_back(item);
                }
                else
                {
                    std::erase_if(overrides, [&](const auto& item) { return item.Name == baseNode.Name; });
                }
                changed = discrete = true;
                found = std::find_if(overrides.begin(), overrides.end(),
                                     [&](const auto& item) { return item.Name == baseNode.Name; });
            }
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(baseNode.Name.c_str());
            ImGui::SetItemTooltip("%s", MaterialGraph::Definition(baseNode.Kind).Name);
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-FLT_MIN);
            ImGui::BeginDisabled(!active);
            MaterialParameterOverride shown;
            shown.Value = active ? found->Value : baseNode.Value;
            shown.Texture = active ? found->Texture : baseNode.Texture;
            bool edited = false;
            switch (baseNode.Kind)
            {
                case Kind::ScalarParameter:
                    edited = ImGui::DragFloat("##Value", shown.Value.data(), 0.01f);
                    break;
                case Kind::Vector2Parameter:
                    edited = ImGui::DragFloat2("##Value", shown.Value.data(), 0.01f);
                    break;
                case Kind::VectorParameter:
                    edited = ImGui::ColorEdit3("##Value", shown.Value.data(),
                                               ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR);
                    break;
                case Kind::ColorParameter:
                    edited = ImGui::ColorEdit4("##Value", shown.Value.data(),
                                               ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR);
                    break;
                case Kind::StaticSwitch: {
                    bool value = shown.Value[0] > 0.5f;
                    if (ImGui::Checkbox("##Value", &value))
                    {
                        shown.Value[0] = value ? 1.0f : 0.0f;
                        edited = discrete = true;
                    }
                    break;
                }
                default: {
                    const auto name = registry.Resolve(shown.Texture).filename();
                    ImGui::Button(name.empty() ? "（テクスチャをドロップ）" : Utf8(name).c_str(), ImVec2(-FLT_MIN, 0.0f));
                    if (active && ImGui::BeginDragDropTarget())
                    {
                        const auto* payload = ImGui::AcceptDragDropPayload(AssetPayloadType);
                        if (payload && payload->DataSize == sizeof(AssetDragPayload))
                        {
                            const auto& asset = *static_cast<const AssetDragPayload*>(payload->Data);
                            if (asset.Type == AssetType::Texture)
                            {
                                shown.Texture = asset.Handle;
                                edited = discrete = true;
                            }
                        }
                        ImGui::EndDragDropTarget();
                    }
                    break;
                }
            }
            if (edited && !discrete)
            {
                // ドラッグ / カラーピッカーの連続した変更は、操作を終えたときに 1 回の Undo にまとめる
                if (!document.PendingEdit)
                {
                    document.PendingEdit = document.Graph;
                }
                document.ValueChanged = true;
            }
            ImGui::EndDisabled();
            if (edited && active)
            {
                found->Value = shown.Value;
                found->Texture = shown.Texture;
                changed = true;
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
        if (changed)
        {
            if (discrete)
            {
                PushHistory(document, document.Graph);
            }
            ApplyInstanceOverrides(document, std::move(overrides));
        }
    }
}

namespace
{
    // 詳細パネルの文字入力。選択が変わったときと、編集していないときだけ元の値を読み直す。
    // 編集を終えたら（フォーカスを外す / Enter）true を返し、edited に入れる
    bool DetailsTextField(const char* label, uint64_t owner, const std::string& current, std::string& edited,
                          bool multiline)
    {
        struct FieldState
        {
            uint64_t Owner = 0;
            bool Active = false;
            char Buffer[512]{};
        };
        static std::unordered_map<std::string, FieldState> fields;
        auto& field = fields[label];
        if (field.Owner != owner || !field.Active)
        {
            field.Owner = owner;
            snprintf(field.Buffer, sizeof(field.Buffer), "%s", current.c_str());
        }
        if (multiline)
        {
            ImGui::InputTextMultiline(label, field.Buffer, sizeof(field.Buffer),
                                      ImVec2(-FLT_MIN, ImGui::GetTextLineHeight() * 3.5f));
        }
        else
        {
            ImGui::SetNextItemWidth(-FLT_MIN);
            ImGui::InputText(label, field.Buffer, sizeof(field.Buffer));
        }
        field.Active = ImGui::IsItemActive();
        if (ImGui::IsItemDeactivatedAfterEdit())
        {
            edited = field.Buffer;
            return true;
        }
        return false;
    }

    bool IsParameterKind(Kind kind)
    {
        return kind == Kind::ScalarParameter || kind == Kind::Vector2Parameter || kind == Kind::VectorParameter ||
               kind == Kind::ColorParameter;
    }

    // 定数 / パラメーターの値（成分の数は出力の型に合わせる）
    void DrawNodeValueDetails(GraphDocument& canvas, MaterialGraphNode& node)
    {
        const auto& definition = MaterialGraph::Definition(node.Kind);
        const std::array<float, 4> before = node.Value;
        bool changed = false;
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (node.Kind == Kind::ColorParameter)
        {
            changed = ImGui::ColorEdit4("##DetailsColor", node.Value.data(),
                                        ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR);
        }
        else
        {
            const int components = std::clamp(static_cast<int>(definition.OutputType), 1, 4);
            changed = ImGui::DragScalarN("##DetailsValue", ImGuiDataType_Float, node.Value.data(), components, 0.01f,
                                         nullptr, nullptr, "%.3f");
        }
        TrackValueEdit(canvas, node, before, changed);
    }

    // 入力ピンの一覧：接続元、または未接続のときの値
    void DrawNodeInputDetails(GraphDocument& canvas, MaterialGraphNode& node)
    {
        const auto& frame = canvas.CanvasFrame;
        if (!ImGui::BeginTable("DetailsInputs", 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg))
        {
            return;
        }
        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch, 0.45f);
        ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch, 0.55f);
        for (size_t i = 0; i < node.InputPins.size(); ++i)
        {
            const uint64_t pin = node.InputPins[i];
            const char* inactiveReason =
                node.Kind == Kind::Output && i < static_cast<size_t>(MaterialOutputPin::Count)
                    ? MaterialGraph::OutputPinInactiveReason(static_cast<MaterialOutputPin>(i), canvas.Graph.Settings)
                    : nullptr;
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::AlignTextToFramePadding();
            if (inactiveReason)
            {
                ImGui::TextDisabled("%s", InputName(node, i));
                ImGui::SetItemTooltip("%s", inactiveReason);
            }
            else
            {
                ImGui::TextUnformatted(InputName(node, i));
            }
            ImGui::TableSetColumnIndex(1);
            const auto source = frame.InputSource.find(pin);
            if (source != frame.InputSource.end())
            {
                const auto owner = frame.PinOwner.find(source->second);
                ImGui::TextDisabled("← %s", owner != frame.PinOwner.end() ? owner->second->Name.c_str() : "接続あり");
            }
            else if (!inactiveReason && MaterialGraph::IsPinValueEditable(node.Kind, i))
            {
                EditPinValue(canvas, node, i, -FLT_MIN);
            }
            else
            {
                ImGui::TextDisabled("未接続");
            }
        }
        ImGui::EndTable();
    }

    // 右の詳細パネル：選択中のノード 1 つのプロパティ
    void DrawNodeDetails(GraphDocument& canvas, MaterialGraphNode& node)
    {
        const auto& definition = MaterialGraph::Definition(node.Kind);
        const auto category = Category(node.Kind);

        // 見出し：カテゴリ色の細い帯、名前、種類
        const ImVec2 min = ImGui::GetCursorScreenPos();
        const float headerHeight = ImGui::GetTextLineHeightWithSpacing() * 2.0f;
        ImGui::GetWindowDrawList()->AddRectFilled(min, ImVec2(min.x + 3.0f, min.y + headerHeight), category.Color, 1.0f);
        ImGui::Indent(9.0f);
        ImGui::TextUnformatted(node.Kind == Kind::Group ? "Comment" : node.Name.c_str());
        ImGui::TextDisabled("%s · %s", definition.Name, category.Name);
        ImGui::Unindent(9.0f);
        ImGui::Spacing();

        if (node.Kind != Kind::Output && node.Kind != Kind::NamedRerouteUsage)
        {
            ImGui::SeparatorText("名前");
            std::string name;
            if (DetailsTextField("##DetailsName", node.Id, node.Name, name, false))
            {
                RenameGraphNode(canvas, node.Id, name.c_str());
                return; // 改名で関数の配列が変わることがあるので、このフレームはここまで
            }
        }
        if (canvas.Graph.CanBypass(node.Id))
        {
            bool bypassed = node.Bypassed;
            if (ImGui::Checkbox("バイパス（入力をそのまま通す）", &bypassed))
            {
                const uint64_t id = node.Id;
                ToggleBypass(canvas, std::span<const uint64_t>(&id, 1));
                return;
            }
        }
        if (MaterialGraph::IsComponentConstant(node.Kind) || IsParameterKind(node.Kind))
        {
            ImGui::SeparatorText("値");
            DrawNodeValueDetails(canvas, node);
        }
        if (!node.InputPins.empty() && node.Kind != Kind::FunctionInput)
        {
            ImGui::SeparatorText("入力");
            DrawNodeInputDetails(canvas, node);
        }
        if (node.OutputPin != 0)
        {
            ImGui::SeparatorText("出力");
            ImGui::TextDisabled("型: %s", TypeName(canvas.CanvasFrame.PinType(node.OutputPin)));
        }
        if (const auto cost = canvas.Costs.find(node.Id); cost != canvas.Costs.end() && cost->second.Instructions > 0)
        {
            ImGui::TextDisabled("負荷の目安: ~%d 命令 / テクスチャ %d 回", cost->second.Instructions, cost->second.Samples);
        }
        if (const auto found = canvas.Diagnostics.find(node.Id); found != canvas.Diagnostics.end())
        {
            ImGui::SeparatorText("問題");
            for (const auto& diagnostic : found->second)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, diagnostic.Error ? GraphUI::kErrorColor : GraphUI::kWarningColor);
                ImGui::TextWrapped("%s %s", diagnostic.Error ? "✕" : "⚠", diagnostic.Message.c_str());
                ImGui::PopStyleColor();
            }
        }
        ImGui::SeparatorText("ノードコメント");
        std::string comment;
        if (DetailsTextField("##DetailsComment", node.Id, node.Comment, comment, true) && comment != node.Comment)
        {
            PushHistory(canvas, canvas.Graph);
            node.Comment = comment;
        }
        if (node.Kind != Kind::Group)
        {
            ImGui::Spacing();
            ImGui::TextDisabled("ほかの設定はノード上で編集します");
        }
    }

    // 右の詳細パネル（UE の Details）：ノードを 1 つ選ぶとそのプロパティ、未選択ならマテリアル設定
    void DrawDetailsPanel(GraphDocument& document, GraphDocument& canvas, AssetHandle material)
    {
        const auto& selected = canvas.CanvasFrame.Selected;
        if (selected.size() == 1)
        {
            if (auto* node = canvas.Graph.FindNode(*selected.begin()))
            {
                DrawNodeDetails(canvas, *node);
                return;
            }
        }
        if (selected.size() > 1)
        {
            ImGui::TextDisabled("%zu 個のノードを選択中", selected.size());
            ImGui::Spacing();
        }
        ImGui::SeparatorText("マテリアル設定");
        DrawGraphSettings(document, material);
        ImGui::Spacing();
        ImGui::TextDisabled("ノードを選ぶと、そのプロパティを表示します");
    }

    // グラフの下の「エラー / 警告」一覧。行を押すとそのノードへ移動する
    void DrawDiagnosticsList(GraphDocument& canvas)
    {
        std::vector<uint64_t> nodes;
        nodes.reserve(canvas.Diagnostics.size());
        for (const auto& entry : canvas.Diagnostics)
        {
            nodes.push_back(entry.first);
        }
        std::sort(nodes.begin(), nodes.end());
        for (const auto id : nodes)
        {
            const auto* node = canvas.Graph.FindNode(id);
            for (const auto& diagnostic : canvas.Diagnostics[id])
            {
                ImGui::PushID(&diagnostic);
                ImGui::PushStyleColor(ImGuiCol_Text, diagnostic.Error ? GraphUI::kErrorColor : GraphUI::kWarningColor);
                char label[640];
                snprintf(label, sizeof(label), "%s  %s：%s", diagnostic.Error ? "✕" : "⚠",
                         node ? node->Name.c_str() : "?", diagnostic.Message.c_str());
                if (ImGui::Selectable(label))
                {
                    canvas.NavigateToNode = id;
                }
                ImGui::PopStyleColor();
                ImGui::PopID();
            }
        }
    }

    GraphUI::StatusInfo BuildStatus(GraphDocument& document, GraphDocument& canvas, AssetHandle material)
    {
        GraphUI::StatusInfo status;
        status.Dirty = document.Dirty;
        status.Message = document.Status;
        status.Error = document.Error;
        if (document.LoadFailed)
        {
            return status;
        }
        status.NodeCount = static_cast<int>(canvas.Graph.Nodes.size());
        status.LinkCount = static_cast<int>(canvas.Graph.Links.size());
        if (document.Graph.InstanceParent)
        {
            return status;
        }
        RefreshDiagnostics(canvas);
        status.Errors = canvas.DiagnosticErrors;
        status.Warnings = canvas.DiagnosticWarnings;
        char text[160];
        snprintf(text, sizeof(text), "~%d 命令 · T%d", canvas.TotalCost.Instructions, canvas.TotalCost.Samples);
        status.Cost = text;
        snprintf(text, sizeof(text), "負荷の目安: ~%d 命令 / テクスチャ %d 回", canvas.TotalCost.Instructions,
                 canvas.TotalCost.Samples);
        status.CostTooltip = text;
        const auto& runtime = MaterialManager::GetRuntime(material);
        if (runtime.GraphActive)
        {
            snprintf(text, sizeof(text), " · VM %d/%d", runtime.GraphInstructions, runtime.GraphRegisters);
            status.Cost += text;
            snprintf(text, sizeof(text), "\n描画時評価 VM: %d 命令 / %d レジスタ", runtime.GraphInstructions,
                     runtime.GraphRegisters);
            status.CostTooltip += text;
        }
        return status;
    }
} // namespace

bool MaterialGraphEditor::IsGraphMaximized()
{
    return graphMaximized;
}

void MaterialGraphEditor::Draw(AssetHandle material)
{
    auto& document = Document(material);
    auto& canvas = document.ActiveFunctionTab ? *document.ActiveFunctionTab : document;
    ImGui::PushID(FormatAssetHandle(material).c_str());
    Nodes::SetCurrentEditor(document.Context);
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows))
    {
        focusedMaterial = material;
    }

    // ---- ツールバー（1 行にまとめ、グラフの表示領域を広く取る。状態は下のステータスバーへ）
    bool openGeneratedHlsl = false;
    {
        GraphUI::ToolbarScope toolbar;
        using VectorIcons::Icon;
        if (GraphUI::IconButton("Save", Icon::Save, "Save", document.Dirty))
        {
            FlushFunctionEdits(document);
            // グラフとマテリアル（反映済みの値）を両方保存する
            ApplyGraphToMaterial(material, document, true);
            if (Save(material))
            {
                MaterialManager::Save(material);
            }
        }
        ImGui::SetItemTooltip("グラフ（.graph.json）とマテリアル（.material）を保存します (Ctrl+S)");
        ContinueToolbar();
        ImGui::BeginDisabled(document.LoadFailed || document.ShaderJob.valid());
        // UE と同じく、コンパイルボタンの右下に状態の丸印（緑：成功 / 黄：コンパイル中 / 赤：エラー）
        ImU32 compileBadge = 0;
        if (!document.Error.empty())
        {
            compileBadge = IM_COL32(235, 80, 70, 255);
        }
        else if (document.ShaderJob.valid())
        {
            compileBadge = IM_COL32(240, 190, 60, 255);
        }
        else if (document.Program.Success)
        {
            compileBadge = IM_COL32(90, 200, 100, 255);
        }
        if (GraphUI::IconButton("Compile", Icon::Compile, "Compile", false, 0, compileBadge))
        {
            FlushFunctionEdits(document);
            Nodes::NodeId selection[2];
            const auto* selected = Nodes::GetSelectedNodes(selection, 2) == 1
                ? document.Graph.FindNode(static_cast<uint64_t>(selection[0].Get())) : nullptr;
            const uint64_t target = selected && selected->Kind == Kind::CustomHLSL ? selected->Id : 0;
            document.Program = MaterialGraphCompiler::Generate(document.Graph, target);
            document.Error = document.Program.Error;
            if (document.Program.Success)
            {
                document.CompilingRevision = document.Graph.Revision;
                document.ShaderJob = std::async(std::launch::async, [program = document.Program] {
                    BackgroundTasks::Scope task("シェーダーのコンパイル");
                    return MaterialGraphShaderCompiler::Compile(program);
                });
                document.Status = "シェーダーをコンパイル中...";
            }
        }
        ImGui::EndDisabled();
        ImGui::SetItemTooltip("グラフをシェーダーへコンパイルします（Custom HLSL ノードを 1 つ選択中はそのノードだけ）");

        ToolbarDivider();
        ImGui::BeginDisabled(document.Undo.empty());
        if (GraphUI::IconButton("Undo", Icon::Undo, ""))
        {
            focusedMaterial = material;
            Undo(false);
        }
        ImGui::EndDisabled();
        ImGui::SetItemTooltip("元に戻す (Ctrl+Z)");
        ContinueToolbar();
        ImGui::BeginDisabled(document.Redo.empty());
        if (GraphUI::IconButton("Redo", Icon::Redo, ""))
        {
            focusedMaterial = material;
            Undo(true);
        }
        ImGui::EndDisabled();
        ImGui::SetItemTooltip("やり直す (Ctrl+Y)");

        ToolbarDivider();
        if (GraphUI::IconButton("Arrange", Icon::Arrange, "整列 ▾"))
        {
            ImGui::OpenPopup("GraphArrangeMenu");
        }
        ImGui::SetItemTooltip("UE と同じノード整理（Shift+W/A/S/D、Q、C）");
        if (ImGui::BeginPopup("GraphArrangeMenu"))
        {
            DrawArrangeMenuItems(canvas);
            ImGui::EndPopup();
        }
        ContinueToolbar();
        if (GraphUI::IconButton("Comment", Icon::Comment, "コメント"))
        {
            canvas.PendingArrange = static_cast<int>(ArrangeOp::CommentSelection);
        }
        ImGui::SetItemTooltip("選択ノードをコメントで囲む (C)");
        ContinueToolbar();
        if (GraphUI::IconButton("View", Icon::Visible, "表示 ▾"))
        {
            ImGui::OpenPopup("GraphViewMenu");
        }
        ImGui::SetItemTooltip("ノードプレビュー / 負荷表示 / パネルの表示を切り替えます");
        if (ImGui::BeginPopup("GraphViewMenu"))
        {
            ImGui::MenuItem("ノードプレビュー", nullptr, &showNodePreviews);
            ImGui::MenuItem("負荷表示", nullptr, &showNodeCosts);
            ImGui::SetItemTooltip("ノードの右上に、命令数（~N）とテクスチャサンプル数（T）の目安を表示します");
            ImGui::MenuItem("Material Output の全ピン", nullptr, &showAllOutputPins);
            ImGui::SetItemTooltip("オフのときは、使っていない詳細ピンを「詳細ピン」にまとめます");
            ImGui::Separator();
            ImGui::MenuItem("詳細パネル", nullptr, &showDetailsPanel);
            ImGui::MenuItem("関数ライブラリ", nullptr, &showFunctionLibrary);
            ImGui::MenuItem("ミニマップ", nullptr, &showMinimap);
            ImGui::MenuItem("グラフを最大化", nullptr, &graphMaximized);
            ImGui::EndPopup();
        }

        ToolbarDivider();
        ToolbarToggle("自動反映", document.AutoApply);
        ImGui::SetItemTooltip("オンのとき、グラフの変更をすぐにマテリアル（シーン上のオブジェクト）へ反映します");
        if (!document.AutoApply)
        {
            ContinueToolbar();
            if (GraphUI::IconButton("Apply", Icon::Check, "反映"))
            {
                FlushFunctionEdits(document);
                ApplyGraphToMaterial(material, document, true);
            }
            ImGui::SetItemTooltip("グラフの内容をマテリアルに反映します");
        }
        ContinueToolbar();
        if (GraphUI::IconButton("More", Icon::Settings, "その他 ▾"))
        {
            ImGui::OpenPopup("GraphMoreMenu");
        }
        if (ImGui::BeginPopup("GraphMoreMenu"))
        {
            if (!document.Graph.InstanceParent && !document.ActiveFunctionTab)
            {
                if (ImGui::MenuItem("インスタンスを作成"))
                {
                    FlushFunctionEdits(document);
                    CreateMaterialInstance(material, document);
                }
                ImGui::SetItemTooltip("このマテリアルのパラメーターだけを差し替えた派生マテリアル（*_Inst）を作ります\n"
                                      "（保存済みのグラフが元になります）");
                ImGui::Separator();
            }
            if (ImGui::MenuItem("HLSL を生成", nullptr, false, !document.LoadFailed))
            {
                FlushFunctionEdits(document);
                document.Program = MaterialGraphCompiler::Generate(document.Graph, 0, true);
                document.Error = document.Program.Error;
                if (document.Program.Success)
                {
                    auto path = document.RecoveryPath;
                    path.replace_extension("hlsl");
                    std::error_code error;
                    std::filesystem::create_directories(path.parent_path(), error);
                    if (error)
                    {
                        document.Error = error.message();
                    }
                    else if (WriteAssetFile(path, document.Program.Hlsl, document.Error))
                    {
                        document.Status = "HLSLを生成しました: " + path.generic_string();
                    }
                }
            }
            if (ImGui::MenuItem("生成した HLSL を表示", nullptr, false, !document.Program.Hlsl.empty()))
            {
                openGeneratedHlsl = true;
            }
            ImGui::EndPopup();
        }
    }

    if (openGeneratedHlsl)
    {
        ImGui::OpenPopup("Generated HLSL");
    }
    ImGui::SetNextWindowSize(ImVec2(800, 480), ImGuiCond_Appearing);
    if (ImGui::BeginPopupModal("Generated HLSL", nullptr))
    {
        ImGui::InputTextMultiline("##HlslSource", document.Program.Hlsl.data(), document.Program.Hlsl.size() + 1,
                                  ImVec2(-1, -ImGui::GetFrameHeightWithSpacing()), ImGuiInputTextFlags_ReadOnly);
        if (ImGui::Button("閉じる"))
        {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    // ---- 本体（グラフ / 関数ライブラリ / 詳細）、問題の一覧、ステータスバー
    const bool listDiagnostics = showDiagnosticsList && !document.LoadFailed && !document.Graph.InstanceParent &&
                                 canvas.DiagnosticErrors + canvas.DiagnosticWarnings > 0;
    const float diagnosticsHeight = listDiagnostics ? ImGui::GetTextLineHeightWithSpacing() * 5.0f + 8.0f : 0.0f;
    const float bodyHeight = -(GraphUI::StatusBarHeight() + diagnosticsHeight);
    if (!document.LoadFailed && document.Graph.InstanceParent)
    {
        ImGui::BeginChild("GraphBody", ImVec2(0.0f, bodyHeight));
        DrawInstancePanel(material, document);
        ImGui::EndChild();
        if (document.AutoApply)
        {
            ApplyGraphToMaterial(material, document, false);
        }
    }
    else if (!document.LoadFailed)
    {
        const bool library = showFunctionLibrary && !graphMaximized;
        const bool details = IsDetailsPanelVisible();
        const float libraryWidth = library ? 260.0f : 0.0f;
        const float detailsWidth = details ? 290.0f : 0.0f;
        const float spacing = ImGui::GetStyle().ItemSpacing.x;
        const float graphWidth = (std::max)(ImGui::GetContentRegionAvail().x - libraryWidth - detailsWidth -
                                                (library ? spacing : 0.0f) - (details ? spacing : 0.0f),
                                            100.0f);
        ImGui::BeginChild("GraphArea", ImVec2(graphWidth, bodyHeight));
        DrawGraphTabs(document);
        ImGui::EndChild();
        // 本体を描いた後のタブ（関数タブの切り替えを反映）
        auto& active = document.ActiveFunctionTab ? *document.ActiveFunctionTab : document;
        if (library)
        {
            ImGui::SameLine();
            ImGui::BeginChild("FunctionLibraryPanel", ImVec2(libraryWidth, bodyHeight), ImGuiChildFlags_Borders);
            DrawFunctionLibrary(active);
            ImGui::EndChild();
        }
        if (details)
        {
            ImGui::SameLine();
            ImGui::BeginChild("GraphDetailsPanel", ImVec2(detailsWidth, bodyHeight), ImGuiChildFlags_Borders);
            DrawDetailsPanel(document, active, material);
            ImGui::EndChild();
        }
        PollSolidTerrainJob(document);
        if (document.SolidTerrainRequested)
        {
            document.SolidTerrainRequested = false;
            ScheduleDisplacementBake(material, document, 0, true);
        }
        PollCloudJob(document);
        if (document.CloudApplyRequested)
        {
            document.CloudApplyRequested = false;
            StartCloudApplyJob(material, document);
        }
        // 左パネルの「選択ノードをプレビュー」用に、単一選択のノードを記録する
        if (document.AutoApply)
        {
            ApplyGraphToMaterial(material, document, false);
        }
    }
    else
    {
        ImGui::BeginChild("GraphBody", ImVec2(0.0f, bodyHeight));
        ImGui::TextWrapped("グラフを読み込めませんでした。既存ファイルを保持しています: %s",
                           document.Path.string().c_str());
        ImGui::EndChild();
    }
    auto& shown = document.ActiveFunctionTab ? *document.ActiveFunctionTab : document;
    if (listDiagnostics)
    {
        ImGui::BeginChild("GraphDiagnostics", ImVec2(0.0f, diagnosticsHeight), ImGuiChildFlags_Borders);
        DrawDiagnosticsList(shown);
        ImGui::EndChild();
    }
    if (GraphUI::StatusBar(BuildStatus(document, shown, material)))
    {
        showDiagnosticsList = !showDiagnosticsList;
    }
    Nodes::SetCurrentEditor(nullptr);
    ImGui::PopID();
}

void MaterialGraphEditor::DrawPreviewPanel(AssetHandle material)
{
    auto& document = Document(material);
    ImGui::PushID("GraphPreviewPanel");
    // エンジンのマテリアルプレビュー（実際のシェーダーで描画）。グラフの変更は自動反映で即座に映る
    if (document.AutoApply)
    {
        ApplyGraphToMaterial(material, document, false); // 同じフレームでプレビューに反映させる
    }
    const float width = ImGui::GetContentRegionAvail().x;
    ImGui::BeginChild("EnginePreviewImage", ImVec2(width, width), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    MaterialPreview::DrawImage(material);
    ImGui::EndChild();
    MaterialPreview::DrawControls();

    // プレビューより下はスクロールする。各セクションは開閉でき、開閉状態はエディターを閉じるまで保たれる
    ImGui::BeginChild("GraphPreviewDetails", ImVec2(0.0f, 0.0f));
    if (!document.LoadFailed)
    {
        NeuralMaterial::Draw(material, document.Graph);
    }
    if (!document.LoadFailed && document.Graph.InstanceParent)
    {
        ImGui::TextDisabled("マテリアル設定は親マテリアルで変更します（インスタンス）");
    }
    else if (!document.LoadFailed)
    {
        // 右の詳細パネルを隠しているときは、マテリアル設定をこちらに出す
        if (!IsDetailsPanelVisible() &&
            EditorPreferences::SectionHeader("マテリアル設定（Details）", ImGuiTreeNodeFlags_DefaultOpen))
        {
            DrawGraphSettings(document, material);
        }
        DrawEvaluationSettings(document, material);
    }
    if (!document.ApplyNotes.empty() &&
        EditorPreferences::SectionHeader("マテリアルへの反映", ImGuiTreeNodeFlags_DefaultOpen))
    {
        for (const auto& note : document.ApplyNotes)
        {
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.98f, 0.72f, 0.20f, 1.0f));
            ImGui::TextWrapped("⚠ %s", note.c_str());
            ImGui::PopStyleColor();
        }
    }
    ImGui::EndChild();
    ImGui::PopID();
}

bool MaterialGraphEditor::HasFocus()
{
    return focusedMaterial != 0;
}

bool MaterialGraphEditor::HasUnsavedChanges(AssetHandle material)
{
    const auto found = documents.find(material);
    return found != documents.end() && found->second->Dirty;
}

bool MaterialGraphEditor::Save(AssetHandle material)
{
    const auto found = documents.find(material);
    if (found == documents.end())
    {
        return true;
    }
    auto& document = *found->second;
    FinishEdits(document);
    FlushFunctionEdits(document);
    if (document.LoadFailed || !WriteDocument(document, document.Path))
    {
        return false;
    }
    document.SavedGraph = document.Graph;
    document.Dirty = false;
    document.RecoveryDirty = false;
    document.Status = "グラフを保存しました。";
    std::error_code ignored;
    std::filesystem::remove(document.RecoveryPath, ignored);
    // このマテリアルを親にしているインスタンスへ反映する
    if (const int updated = UpdateInstancesOf(material, document.SavedGraph, 0); updated > 0)
    {
        document.Status += " インスタンス " + std::to_string(updated) +
                           " 個にも反映しました（閉じているインスタンスのベイクは、開いたときに更新されます）。";
    }
    return true;
}

const char* MaterialGraphEditor::LastError(AssetHandle material)
{
    const auto found = documents.find(material);
    if (found == documents.end())
    {
        return "";
    }
    return found->second->Error.c_str();
}

void MaterialGraphEditor::Revert(AssetHandle material)
{
    const auto found = documents.find(material);
    if (found == documents.end())
    {
        return;
    }
    auto& document = *found->second;
    FinishEdits(document);
    FlushFunctionEdits(document);
    PushHistory(document, document.Graph);
    const auto revision = document.Graph.Revision;
    const auto parameterRevision = document.Graph.ParameterRevision;
    document.Graph = document.SavedGraph;
    document.Graph.Revision = revision + 1;
    document.Graph.ParameterRevision = parameterRevision + 1;
    document.RestorePositions = true;
    document.Dirty = false;
    document.RecoveryDirty = false;
    std::error_code ignored;
    std::filesystem::remove(document.RecoveryPath, ignored);
}

void MaterialGraphEditor::Undo(bool redo)
{
    const auto found = documents.find(focusedMaterial);
    if (found == documents.end())
    {
        return;
    }
    auto& document = *found->second;
    FinishEdits(document);
    FlushFunctionEdits(document);
    auto* source = &document.Undo;
    auto* target = &document.Redo;
    if (redo)
    {
        std::swap(source, target);
    }
    if (source->empty())
    {
        return;
    }
    const auto revision = document.Graph.Revision;
    target->push_back(document.Graph);
    document.Graph = std::move(source->back());
    source->pop_back();
    document.Graph.Revision = revision + 1;
    document.RestorePositions = true;
    document.Dirty = document.Graph.Serialize() != document.SavedGraph.Serialize();
    document.RecoveryDirty = true;
    document.PendingEdit.reset();
    document.PendingMove.reset();
}

void MaterialGraphEditor::SaveRecovery()
{
    // 毎フレーム呼ばれるので、ここでライブ更新（Time で動くマテリアル）も進める
    MaterialGraphLive::Update(ImGui::GetTime());
    if (ImGui::GetTime() < nextRecoverySave || ImGui::IsAnyItemActive())
    {
        return;
    }
    nextRecoverySave = ImGui::GetTime() + 2.0;
    for (auto& [handle, document] : documents)
    {
        if (document->RecoveryDirty && !document->LoadFailed && WriteDocument(*document, document->RecoveryPath))
        {
            document->RecoveryDirty = false;
        }
    }
}

void MaterialGraphEditor::OpenMaterial(AssetHandle material)
{
    ImGuiManager::OpenMaterialAsset(material);
}

void MaterialGraphEditor::ForgetMaterial(AssetHandle material)
{
    if (material == 0)
    {
        return;
    }
    MaterialGraphLive::Unregister(material);
    const auto found = documents.find(material);
    if (found != documents.end())
    {
        documents.erase(found); // デストラクタが実行中のジョブを待つ
    }
    std::error_code ignored;
    std::filesystem::remove(CachePaths::Directory("MaterialGraphs") / (std::to_string(material) + ".recovery.json"),
                            ignored);
    if (focusedMaterial == material)
    {
        focusedMaterial = 0;
    }
}

void MaterialGraphEditor::FlushRecoveryForExit()
{
    for (auto& [handle, document] : documents)
    {
        FinishEdits(*document);
        FlushFunctionEdits(*document);
        if (document->Dirty && !document->LoadFailed)
        {
            WriteDocument(*document, document->RecoveryPath);
        }
    }
}

void MaterialGraphEditor::Shutdown()
{
    FlushRecoveryForExit();
    // 順序が重要：先に GPU ジョブを取り消してから、ライブ評価 / ベイクのワーカーを待つ。
    // 以前は MaterialGraphLive::Shutdown が先で、メインループ停止により記録されない GPU ジョブを
    // ワーカーが Wait のタイムアウト（ライブ 5 秒 / ベイク 30 秒）まで待ち続け、終了が止まっていた。
    MaterialGraphGpu::CancelAll();
    MaterialGraphLive::Shutdown();
    MaterialGraphGpu::Shutdown(); // GPU 待ちのワーカーを解放してから、ドキュメント（ジョブの future）を破棄する
    NeuralMaterial::Shutdown();
    documents.clear();
    MaterialGraphTextures::Clear();
    focusedMaterial = 0;
    nextRecoverySave = 0;
}




