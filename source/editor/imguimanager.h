#pragma once

#include "science/presentation/naturalsciencecomponent.h"
#include "pch.h"
#include "ecs.h"
#include "materialasset.h"
#include "componentmanager.h"
#include <d3d12.h>
#include <filesystem>
#include <unordered_set>
#include <deque>
#include <mutex>
#include <cstdint>
#include <imgui.h>
#include <imgui_impl_dx12.h>
#include <imgui_impl_win32.h>

struct ID3D12Device;
struct ID3D12CommandQueue;
struct ID3D12GraphicsCommandList;
struct ID3D12DescriptorHeap;

namespace FieldSurface
{
    struct Mesh;
}

namespace Json
{
    class Value;
}

class ImGuiManager
{
    friend class RenderingValidation;
    friend class MaterialValidation;
    friend class TsrNeuralCapture; // 補助超解像の学習データ取得でシーンを直接読み込む
    friend class AnimationPreviewWindow;
    friend class SequencerEditorBridgeImpl;
    friend struct GeometryNodeWindowAccess; // グラフの配置・選択・Undo
    friend class EditorShell;
    friend class EditorQol; // 独自 QOL（選択履歴 / ブックマーク / ピン留め / 変更点 / PIE の変更保持）
    friend class MaterialGraphEditor; // マテリアルインスタンスの作成 / 親を開く
    friend class UnaBlueprintWindow;  // 選択中のエンティティへの割り当て（Undo 付き）

  private:
    inline static bool m_IsClosing = false;
    inline static int m_renderMode = -1;
    inline static int m_cameraPostProcess = -1;
    inline static const char* m_renderModeItems[] = {"フォワード", "ディファード"};
    inline static const char* m_cameraPostProcessModeItems[] = {"なし",           "ブラー", "セピア",
                                                                "グレースケール", "反転",   "ブルーム"};
    inline static int m_antiAliasingMode = 0;
    inline static const char* m_antiAliasingModeItems[] = {"なし", "FXAA", "TAA"};
    inline static EntityID m_SelectedEntity = g_kINVALID_ENTITY;
    inline static bool m_ShowSceneViewWindow = true;
    inline static bool m_ShowHierarchyWindow = true;
    inline static bool m_ShowInspectorWindow = true;
    inline static bool m_ResetEditorLayout = false;
    inline static bool m_RenameNeedsFocus = false;
    inline static bool m_ShowAdjustmentPanel = true;
    inline static bool m_ShowAssetBrowser = true;
    inline static bool m_ShowRenderDebugger = false;
    inline static bool m_ShowGpuSceneWindow = false;
    inline static bool m_ShowGpuDrivenWindow = false;
    inline static bool m_ShowVisibilityWindow = false;
    inline static bool m_ShowMeshShaderWindow = false;
    inline static bool m_ShowMeshNodesWindow = false;
    inline static bool m_ShowAssetStreamingWindow = false;
    inline static bool m_ShowVirtualGeometryWindow = false;
    inline static bool m_ShowCloudWindow = false;
    inline static bool m_ShowTextureListWindow = false;
    inline static bool m_ShowGBufferWindow = false;
    inline static bool m_ShowLogWindow = false;
    inline static bool m_LogAutoScroll = true;
    inline static bool m_ShowPerformanceWindow = false;
    inline static bool m_ShowMaterialEditorWindow = false;
    inline static bool m_ShowRimSettingsWindow = false;
    inline static bool m_ShowMeshOutlineWindow = false;
    inline static bool m_ShowMeshShadingWindow = false;
    inline static bool m_ShowAtmosphereWindow = false;
    inline static bool m_ShowProceduralWindow = false;
    inline static bool m_ShowProceduralStudioWindow = false;
    inline static bool m_ShowNiagaraWindow = false;
    inline static bool m_ShowUnaCodeSpaceWindow = false;
    inline static bool m_ShowUnaBlueprintWindow = false;
    inline static bool m_ShowChemistryWindow = false;
    inline static bool m_ShowScienceSettingsWindow = false;
    inline static bool m_ShowScienceStudioWindow = false;
    inline static bool m_ShowAnimationPreviewWindow = false;
    inline static bool m_ShowSequencerWindow = true;
    inline static bool m_ShowRaytracingWindow = false;
    inline static bool m_ShowProjectSettingsWindow = false;
    inline static bool m_ShowPhysicsSettingsWindow = false;
    inline static bool m_ProjectSettingsLoaded = false;
    inline static bool m_ShowLightDebug = false;
    inline static bool m_HdrEnabled = false;
    inline static bool m_ToneMapEnabled = true;
    inline static float m_Exposure = 1.0f;
    inline static int m_GizmoOperation = 0; // 0:移動 1:回転 2:スケール 3:ハンド
    inline static bool m_GizmoLocalSpace = false;
    inline static ImVec2 m_SceneViewPos = {0.0f, 0.0f};
    inline static ImVec2 m_SceneViewSize = {1.0f, 1.0f};
    // 右クリックの視点移動中、カーソルをビューポート内にとどめる（Update から毎フレーム）
    static void UpdateRightLookCursorLock();
    inline static bool m_IsSceneViewHovered = false;
    inline static bool m_SceneViewFocused = false; // シーンビュー（子を含む）にキーボードフォーカスがある
    inline static bool m_SceneGizmoCapturesMouse = false;
    inline static ImVec2 m_LastPickMouse = {-10000.0f, -10000.0f};
    inline static vector<EntityID> m_LastPickCandidates;
    inline static filesystem::path m_AssetRoot = "asset";
    inline static filesystem::path m_CurrentAssetDirectory = "asset";
    inline static filesystem::path m_SelectedAssetPath;
    inline static string m_NewFolderName = "NewFolder";
    inline static string m_NewFileName = "NewMaterial.txt";
    inline static string m_TexturePathInput;

    struct DroppedFile
    {
        string Path;
        bool HasPoint = false;
        ImVec2 Point{0.0f, 0.0f};
    };

    inline static vector<DroppedFile> m_DroppedFiles;

    struct LiveMonitorDropTarget
    {
        EntityID Entity = g_kINVALID_ENTITY;
        size_t MonitorIndex = 0;
        ImVec2 Min, Max;
        int Frame = 0;
    };

    inline static vector<LiveMonitorDropTarget> m_LiveMonitorDropTargets;

    struct TimelineAnimationDropTarget
    {
        EntityID Entity = g_kINVALID_ENTITY;
        size_t TrackIndex = 0;
        ImVec2 Min, Max;
        int Frame = 0;
    };

    inline static vector<TimelineAnimationDropTarget> m_TimelineAnimationDropTargets;

    // ---- ログ（コンソール）：重要度・時刻・連続重複のまとめ表示。ワーカースレッドからも安全に追加できる
    struct LogEntry
    {
        string Text;
        uint8_t Level = 0; // EditorShell::LogLevel
        uint32_t Repeat = 1;
        double Time = 0.0;
        char Clock[9]{};
    };

    static constexpr size_t kMaxLogEntries = 2000;
    inline static deque<LogEntry> m_Logs;
    inline static std::recursive_mutex m_LogMutex;
    inline static uint64_t m_LogRevision = 0;
    inline static uint32_t m_LogCounts[4]{};
    inline static bool m_ShowHistoryWindow = false;
    inline static bool m_ShowPreferencesWindow = false;
    inline static EntityID m_RenamingEntity = g_kINVALID_ENTITY;
    inline static string m_RenameBuffer;

    struct EntitySnapshot
    {
        EntityID Entity = g_kINVALID_ENTITY;
        bool WasAlive = false;
        bool HasName = false;
        NameComponent Name{};
        bool HasTransform = false;
        TransformComponent Transform{};
        bool HasShader = false;
        ShaderComponent Shader{};
        bool HasStaticModel = false;
        StaticModelComponent StaticModel{};
        bool HasAnimationModel = false;
        AnimationModelComponent AnimationModel{};
        bool HasLight = false;
        LightComponent Light{};
        bool HasSun = false;
        SunComponent Sun{};
        bool HasProceduralTerrain = false;
        ProceduralTerrainComponent ProceduralTerrain{};
        bool HasPlaneChunk = false;
        PlaneChunkComponent PlaneChunk{};
        bool HasGeometryGraph = false;
        GeometryGraphComponent GeometryGraph{};
        bool HasProceduralMotion = false;
        ProceduralMotionComponent ProceduralMotion{};
        bool HasMaterial = false;
        MaterialComponent Material{};
        bool HasAabb = false;
        AABBComponent Aabb{};
        bool HasSprite = false;
        SpriteComponent Sprite{};
        bool HasMesh = false;
        MeshComponent Mesh{};
        bool HasCamera = false;
        CameraComponent Camera{};
        bool HasPostProcess = false;
        PostProcessComponent PostProcess{};
        bool HasInput = false;
        InputComponent Input{};
        bool HasMove = false;
        MoveComponent Move{};
        bool HasPhysics = false;
        PhysicsComponent Physics{};
        bool HasNiagara = false;
        NiagaraComponent Niagara{};
        bool HasScript = false;
        ScriptComponent Script{};
        bool HasNaturalScience = false;
        Science::NaturalScienceComponent NaturalScience{};
        bool HasTimeline = false;
        TimelineComponent Timeline{};
        bool HasObb = false;
        OBBComponent Obb{};
        bool HasLod = false;
        LODComponent Lod{};
    };

    inline static vector<vector<EntitySnapshot>> m_UndoStack;
    inline static vector<vector<EntitySnapshot>> m_RedoStack;
    inline static bool m_HasPendingUndo = false;
    inline static vector<EntitySnapshot> m_PendingUndo;
    static void ReleaseGeneratedIds(const vector<EntitySnapshot>& snapshots);

    static void StyleModernSlim();
    static void DrawDockSpace();
    static void InitializeWorkspaces();
    static void DrawAdjustmentPanel();
    static void DrawSceneViewWindow();
    static void UpdateSceneNavigation();
    static void DrawTransformGizmo();
    static void DrawEditorMainMenu();
    static void DrawHierarchyWindow();
    static EntityID CreatePrimitiveEntity(const char* name, ObjectType type);
    static EntityID CreateEmptyEntity();
    static EntityID CreateGameCameraEntity();
    static void DrawPrimitiveSettingsWindow();
    static void DrawInspectorWindow();
    static bool DrawLiveMonitorFrames(EntityID entity, size_t monitorIndex, LiveMonitorBinding& monitor);
    static bool AppendLiveMonitorImages(LiveMonitorBinding& monitor, const vector<filesystem::path>& sources);
    static bool AcceptLiveMonitorFileDrop(const DroppedFile& file);
    static bool DrawTimelineAnimations(EntityID entity, size_t trackIndex, TimelineTrackData& track);
    static bool AppendTimelineAnimations(TimelineTrackData& track, const vector<filesystem::path>& paths);
    static bool AcceptTimelineAnimationFileDrop(const DroppedFile& file);
    static void DrawAssetBrowserWindow();
    static void DrawRenderDebuggerWindow();
    static void DrawRenderFeatureWindows();
    static void DrawTextureListContent();
    static void DrawGBufferWindow();
    static void DrawLogWindow();
    static void DrawPerformanceWindow();
    static void DrawMaterialEditorWindow();
    static void DrawLegacyMaterialEditorWindow();
    static void OpenMaterialAsset(AssetHandle handle);
    static void DrawMaterialAssetSlots(EntityID entity);
    static void DrawMaterialAssetClosePrompt();
    static void MaterialEditorUndo(bool redo);
    static bool MaterialEditorHasFocus();
    static void BeginMaterialEditorFrame();
    static void AssignMaterialAsset(EntityID entity, size_t slot, AssetHandle handle);
    static void DrawMaterialDropTarget();
    static void DrawRimSettingsWindow();
    static void DrawMeshOutlineWindow();
    static void DrawMeshShadingWindow();
    static void DrawAtmosphereWindow();
    static void DrawChemistryWindow();
    static void DrawScienceSettingsWindow();
    static void DrawScienceStudioWindow();
    static void DrawNaturalScienceInspector(EntityID entity);
    static void DrawProceduralWindow();
    static void DrawRaytracingWindow();
    static void DrawProjectSettingsWindow();
    static void DrawGlobalPostProcessSettings(bool hasPostProcessComponent, PostProcessComponent* postProcess,
                                              bool& changed);
    static void DrawPhysicsSettingsWindow();
    static bool LoadProjectSettings();
    static bool PersistentSettings(std::ostream* output, const string& key = {}, const string& value = {});
    inline static string m_LastSavedProjectSettings;
    static void DrawMaterialInspector(EntityID entity);
    static void ApplyMeshShadingOverridesToModel(EntityID entity);
    static void DrawToonMeshOutlineInspector(EntityID entity, bool embeddedInInspector = true);
    static void DrawMeshShadingInspector(EntityID entity, bool embeddedInInspector = true);
    static void DrawLightInspector(EntityID entity);
    static void DrawComponentInspector(EntityID entity);
    static bool DrawRemovableComponentHeader(EntityID entity, ComponentType type, const char* label);
    inline static vector<EntityID> m_SelectedEntities;
    inline static EntityID m_EntitySelectionAnchor = g_kINVALID_ENTITY;
    static void SyncEntitySelection();
    static void SelectEntity(EntityID entity, bool toggle = false);
    static void SelectEntityRange(EntityID entity, const vector<EntityID>& visible);
    static bool IsEntitySelected(EntityID entity);
    static void ReparentSelection(EntityID parent);
    static void DrawParentSelector();
    static bool IsPrefabFile(const filesystem::path& path);
    static EntityID GetPrefabRoot(EntityID entity);
    static bool SavePrefabAsset(EntityID root, const filesystem::path& path, bool createOnly = false);
    static Registry::EntityRef CapturePrefabDragRoot();
    static filesystem::path CreatePrefabFromDrop(const Registry::EntityRef& root, const filesystem::path& directory);
    static EntityID LoadPrefabInstance(const filesystem::path& path, EntityID existing = g_kINVALID_ENTITY,
                                       const TransformComponent* placement = nullptr,
                                       const XMFLOAT3* position = nullptr, vector<EntitySnapshot>* history = nullptr);
    static bool DrawPrefabInspector();
    // インスペクターの見出し（種類アイコン・名前・⋯ の操作メニュー）と、未選択時の案内
    static bool DrawInspectorHeader();
    static bool DrawInspectorActionsMenu();
    static void DrawInspectorEmptyState();
    static void SelectAllEditableEntities();
    // 選択（ルートが 1 つ）からプレハブを作る。作れたら true（呼び出し側は以降の描画をやめる）
    static bool CreatePrefabFromSelection();
    static bool CanCreatePrefabFromSelection();
    // アウトライナーと同じ種類アイコンを描き、種類名（Mesh / Camera など）を返す
    static const char* DrawEntityTypeIcon(EntityID entity);
    static void ValidateEditorObjects();

    static void ApplySelectionTransform(const TransformComponent& before, const TransformComponent& after);
    static void PushUndoGroup(const vector<EntitySnapshot>& snapshots);
    static void RestoreHistoryGroupAfterGpuIdle(const vector<EntitySnapshot>& snapshots);
    static void DeleteSelectedEntity();
    static EntityID DuplicateSelectedEntity();
    static string MakeDuplicateName(const string& sourceName);
    static EntityID CreateLightEntity(LightType type);
    static void ProcessDroppedFiles();
    // destinationDirectory が空なら表示中のフォルダへ取り込む
    static void ImportAssetFile(const filesystem::path& sourcePath,
                                const filesystem::path& destinationDirectory = {});
    static void CreateAssetFile(const filesystem::path& path);
    static void DeleteAssetPath(const filesystem::path& path);
    // ---- アセットブラウザ：作成 / D&D移動
    static filesystem::path MakeUniqueAssetPath(const filesystem::path& directory, const filesystem::path& stem,
                                                const filesystem::path& extension);
    static void CreateMaterialAsset(const filesystem::path& directory);
    static void CreateSceneAsset(const filesystem::path& directory);
    static void CreateFolderAsset(const filesystem::path& directory);
    static void CreateNiagaraAsset(const filesystem::path& directory);
    static void CreateUnaScriptAsset(const filesystem::path& directory);
    static void CreateBlueprintAsset(const filesystem::path& directory);
    static bool IsInsideAssetRoot(const filesystem::path& path);
    static bool MoveAssetPath(const filesystem::path& source, const filesystem::path& destinationDirectory);
    static filesystem::path AcceptAssetMoveDrop(const filesystem::path& destinationDirectory);
    static void BeginAssetDragSource(const filesystem::path& path, bool isDirectory);
    static void DrawAssetCreateMenuItems(const filesystem::path& directory);
    inline static bool m_AssetBrowserRescan = false;
    // ---- アセットブラウザ：F2 リネーム
    static void BeginAssetRename(const filesystem::path& path);
    static void DrawAssetRenameField(const filesystem::path& path, bool isDirectory, const ImVec2& position,
                                     float width);
    static bool RenameAssetPath(const filesystem::path& source, const string& newNameUtf8, bool isDirectory);
    static bool RelocateAssetPath(const filesystem::path& from, const filesystem::path& target, bool isDirectory,
                                  const char* verb);
    inline static filesystem::path m_RenamingAssetPath;
    inline static char m_AssetRenameBuffer[256]{};
    inline static int m_AssetRenameFrames = 0;
    inline static bool m_AssetBrowserFocused = false;
    // ---- アセットブラウザ：複数選択（Ctrl / Shift クリック、範囲選択、Ctrl+A など）
    //  m_SelectedAssetPath は「フォーカス項目（最後に操作した項目）」。複数選択は m_SelectedAssetPaths。
    //  不変条件：m_SelectedAssetPath が空 ⇔ 選択なし、m_SelectedAssetPath は必ず選択に含まれる。
    inline static vector<filesystem::path> m_SelectedAssetPaths;
    inline static unordered_set<wstring> m_SelectedAssetKeys;
    inline static filesystem::path m_AssetSelectionAnchor;   // Shift 範囲選択の起点
    inline static vector<filesystem::path> m_AssetClipboard; // コピー／切り取り（Ctrl+C / Ctrl+X）
    inline static bool m_AssetClipboardCut = false;
    inline static vector<filesystem::path> m_DraggedAssetPaths; // 複数ドラッグ中の項目
    inline static filesystem::path m_LastRelocatedAssetPath;    // 直近の移動 / リネーム先
    static wstring AssetSelectionKey(const filesystem::path& path);
    static bool IsAssetSelected(const filesystem::path& path);
    static void ClearAssetSelection();
    static void SelectAssetOnly(const filesystem::path& path);
    static void AddAssetToSelection(const filesystem::path& path);
    static void RemoveAssetFromSelection(const filesystem::path& path);
    static void SyncAssetSelection();
    static vector<filesystem::path> GetSelectedAssetPaths();
    static void CopyAssetsToClipboard(bool cut);
    static void PasteAssetClipboard(const filesystem::path& destinationDirectory);
    static void DuplicateSelectedAssets();
    static bool CopyAssetPath(const filesystem::path& source, const filesystem::path& destinationDirectory,
                              filesystem::path* outTarget);
    static void OpenAssetItem(const filesystem::path& path);
    static void PlaceAssetInScene(const filesystem::path& path, const ImVec2& sceneMouse);
    static bool PlaceFieldMesh(const FieldSurface::Mesh& mesh, const char* name, const float* position);
    static bool GetAssetPlacementPosition(const ImVec2& sceneMouse, XMFLOAT3& position);
    static EntityID PlaceStaticModelInScene(const filesystem::path& path, const string& relative,
                                           const TransformComponent& transform, bool convert);
    static void BeginSceneAssetDragFrame();
    static void AcceptSceneAssetDrop(const XMMATRIX* viewProjection);
    static EntityID UpdateSceneModelDrag(const ImVec2& mouse, bool delivery, const XMMATRIX* viewProjection);
    static void ValidateSceneModelDrag(const XMMATRIX& viewProjection);
    static bool GetSceneViewRay(const ImVec2& sceneMouse, XMVECTOR& outOrigin, XMVECTOR& outDirection);
    static bool IsTextureFile(const filesystem::path& path);
    static bool IsModelFile(const filesystem::path& path);
    static string MakeRelativeAssetPath(const filesystem::path& path);
    static void PickEntityFromMouse();
    // Ctrl+Alt+左ドラッグの矩形選択（画面座標）。additive なら今の選択に加える
    static void BoxSelectEntities(ImVec2 screenMin, ImVec2 screenMax, bool additive);
    // End：選択を真下の面（無ければ Y=0）へ接地させる（UE）
    static void DropSelectionToFloor();
    // Alt+ギズモドラッグの複製（UE）：選択全体を複製し、複製側を選択する
    static void DuplicateSelectionForGizmoDrag();
    inline static bool m_GizmoWasUsing = false;
    // ---- アウトライナーのフォルダー（NameComponent::EditorFolder）
    static void MoveSelectionToFolder(const string& folder);
    static void RenameOutlinerFolder(const string& from, const string& to);
    static void DeleteOutlinerFolder(const string& folder);
    inline static vector<string> m_EmptyOutlinerFolders; // 中身の無いフォルダー（シーンには保存しない）
    // ---- 変更点の可視化（保存 / 読み込み時点との差分）
    enum class EntityChangeState : uint8_t
    {
        None,
        Added,
        Modified,
    };
    static EntityChangeState GetEntityChangeState(EntityID entity);
    static void RefreshSceneChangeCache();
    static size_t GetSceneChangeCount();
    static void CollectSceneChanges(vector<EntityID>& added, vector<EntityID>& modified, vector<string>& removed);
    static vector<string> GetModifiedComponents(EntityID entity);
    static bool RevertEntityToSaved(EntityID entity, const string& componentKey = {});
    static const char* SceneComponentLabel(const string& key);
    static bool IsEditableEntity(EntityID entity);
    static void BeginRename(EntityID entity);
    static void CommitRename();
    static void CancelRename();
    static bool DrawRenameInput(EntityID entity);
    static EntitySnapshot CaptureEntity(EntityID entity);
    static void ApplySnapshot(const EntitySnapshot& snapshot);
    // Batch callers fence before the first component release, not between independent snapshots.
    static void ApplySnapshotAfterGpuIdle(const EntitySnapshot& snapshot);
    static void BeginUndoCapture(EntityID entity, const EntitySnapshot& before);
    static void BeginTransformUndoBatch(const vector<EntityID>& roots, const vector<EntityID>& undoOrder);
    static void FinalizeUndoCaptureIfIdle(bool force = false);
    static void PushUndoSnapshot(const EntitySnapshot& snapshot);
    static void Undo();
    static void Redo();
    static const char* GetEntityDisplayName(EntityID entity);
    static const char* GetLightTypeName(LightType type);

    // ---------------------------------------------------------------- シーンシステム（editorscene.cpp）
    enum class SceneAction
    {
        None,
        Open,
        New,
        Quit
    };
    inline static filesystem::path m_ScenePath;        // 空 = 未保存の新規シーン
    inline static filesystem::path m_StartupScenePath; // cfg の scene=
    inline static uint64_t m_SceneSavedHash = 0;       // 最後に保存/読み込みした時点
    inline static uint64_t m_SceneCurrentHash = 0;
    inline static bool m_SceneTracking = false;
    inline static double m_SceneNextHashTime = 0.0;
    inline static double m_SceneSettleUntil = 0.0;
    inline static uint64_t m_EditRevision = 0; // Undoに積まれる編集のたびに増える
    inline static uint64_t m_FieldGraphSceneEpoch = 1; // Explicit cut; even a reload of the same path invalidates a drop.
    inline static uint64_t m_SceneSettleRevision = 0;
    inline static SceneAction m_PendingSceneAction = SceneAction::None;
    inline static filesystem::path m_PendingScenePath;
    inline static bool m_ExecuteSceneAction = false;
    inline static bool m_RequestSaveChangesPopup = false;
    inline static bool m_RequestSaveAsPopup = false;
    inline static bool m_ContinueAfterSaveAs = false;
    inline static char m_SaveAsName[128] = "NewScene";
    inline static char m_SaveAsDirectory[260] = "asset/Scenes";
    inline static wstring m_LastWindowTitle;

    static bool SceneTrackingAllowed();
    static vector<EntityID> CollectSceneEntities();
    static uint64_t ComputeSceneHash();
    static string SerializeScene();
    static bool SaveScene(const filesystem::path& path);
    static void PollPendingSceneSave(bool wait);
    // Rejected leaves the prior scene intact; Partial replaces it but stays unnamed/unsaved.
    enum class SceneLoadResult { Rejected, Partial, Complete };
    static SceneLoadResult LoadSceneWithOutcome(const filesystem::path& path);
    static bool LoadScene(const filesystem::path& path);
    static bool DestroySceneEntities();
    static void CreateNewScene();
    static void RestoreLoadedEntityAfterGpuIdle(EntityID entity, Json::Value& record,
                                                const unordered_map<EntityID, EntityID>& entityMap);
    static void RebuildLoadedEntity(EntityID entity, const Json::Value& record);
    static void BeginSceneBaseline(double settleSeconds);
    static void UpdateSceneTracking();
    static void ProcessSceneAction();
    static void RequestSceneAction(SceneAction action, const filesystem::path& path = {});
    static void SaveCurrentScene(bool saveAs);
    static void DrawScenePopups();
    static void DrawSceneFileMenu();
    static bool IsSceneFile(const filesystem::path& path);
    static string GetSceneDisplayName();

  public:
    static void ShowNiagaraAsset(const filesystem::path& path);
    static EntityID PlaceNiagaraAsset(const filesystem::path& path);
    static void ShowUnaScriptAsset(const filesystem::path& path);
    static void OpenEntityInUnaCodeSpace(EntityID entity);
    // シーン操作（未保存なら「保存しますか？」を出してから実行する）
    static void RequestOpenScene(const filesystem::path& path)
    {
        RequestSceneAction(SceneAction::Open, path);
    }

    static void RequestNewScene()
    {
        RequestSceneAction(SceneAction::New);
    }

    static void RequestQuit();

    static bool IsSceneDirty()
    {
        return m_SceneTracking && m_SceneCurrentHash != m_SceneSavedHash;
    }

    static const filesystem::path& GetScenePath()
    {
        return m_ScenePath;
    }

    static void SaveProjectSettings();
    static bool StartupAssetBrowserReady();
    static string SerializeProjectSettings();
    static constexpr UINT kSrvDescriptorCount = 64;
    inline static bool m_AssetBrowserStandalone = false;

    static void SetAssetBrowserDirectory(const filesystem::path& directory, bool standalone = false)
    {
        m_CurrentAssetDirectory = directory;
        m_ShowAssetBrowser = true;
        m_AssetBrowserStandalone = standalone;
    }

    ImGuiManager() = delete;

    static bool Init(HWND hwnd, ID3D12Device* device, ID3D12CommandQueue* commandQueue, int numFrames,
                     DXGI_FORMAT rtvFormat, ID3D12DescriptorHeap* cbvHeap, D3D12_CPU_DESCRIPTOR_HANDLE cpuHandle,
                     D3D12_GPU_DESCRIPTOR_HANDLE gpuHandle);
    static void Uninit();
    // 高速終了用：終了時に失いたくない状態（環境設定・ワークスペース・グラフの復旧・保存中のシーン）だけを書き出す。
    // ImGui やエディターの資源は解放しない（直後にプロセスを終了するため）
    static void PrepareForExit();
    static void Update();
    static void Draw(ID3D12GraphicsCommandList* commandList);
    static bool HandleWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);
    // hasPoint/x/y: WM_DROPFILES のドロップ位置（クライアント座標）。
    static void HandleDroppedFile(const char* path, bool hasPoint = false, float x = 0.0f, float y = 0.0f);
    static void AddLog(const char* fmt, ...);

    static EntityID GetSelectedEntity()
    {
        return m_SelectedEntity;
    }

    static bool IsClosing()
    {
        return m_IsClosing;
    }

    static bool IsHdrEnabled()
    {
        return m_HdrEnabled;
    }

    static bool IsToneMapEnabled()
    {
        return m_ToneMapEnabled;
    }

    static float GetExposure()
    {
        return m_Exposure;
    }
};


