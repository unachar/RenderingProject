#pragma once
#include "assetregistry.h"
#include "noiseasset.h"
#include "componentmanager.h"
#include <functional>
#include <array>
#include <memory>

class MaterialGraph;
enum class MaterialSamplerType : int;

struct MaterialRuntime
{
    AssetHandle Handle = 0;
    MaterialAssetData Saved;
    MaterialAssetData Editing;
    MaterialAssetData BoundData;
    array<filesystem::path, static_cast<size_t>(MaterialTextureSlot::Count)> TexturePaths;
    array<int, static_cast<size_t>(MaterialTextureSlot::Count)> TextureDescriptors{-1, -1, -1, -1, -1, -1};
    int DisplacementTextureDescriptor = -1;
    std::filesystem::path DisplacementTexturePath;
    // マテリアルグラフのライブ更新が、高さマップ（Displacement）を毎フレーム書き換えている（頂点が動く）
    bool LiveDisplacement = false;
    bool LiveBakedSurface = false;
    MaterialNoiseSources NoiseSources;
    MaterialComponent Binding;
    uint64_t Revision = 0;
    uint64_t PipelineRevision = 0;
    bool Dirty = false;
    bool Missing = false;
    string Error;
    string SourceError;
    // グラフィックスのフェンス完了後、終了処理まで生存させる。
    ComPtr<ID3D12Resource> Constants;
    uint8_t* MappedConstants = nullptr;
    array<uint64_t, 3> UploadedRevision{};
    // ---- マテリアルグラフの描画時評価（MaterialGraphVM.hlsli）
    int GraphProgramSrv = -1;           // プログラムのデータテクスチャ（テクスチャ表の SRV）
    // 描画時評価のプログラムが読むテクスチャ（テクスチャ表の番号 0〜511）。DXR 反射が同じ番号で表を作るのに使う
    std::vector<int> GraphTextureSlots;
    uint64_t GraphProgramHash = 0;      // 書き込み済みのプログラム
    // 適用済みモデルの描画経路を、編集中のグラフから切り替えるために保持する。
    std::shared_ptr<const MaterialGraph> NeuralGraph;
    std::array<float, 4> GraphHeader{}; // [0] テクセル（毎フレーム時刻を書き換える）
    bool GraphUsesTime = false;
    bool GraphUsesView = false; // グラフ全体が視点で変わる
    bool GraphEmissionUsesView = false;
    bool GraphEmissionUsesTime = false;
    uint64_t GraphEmissionHash = 0;
    bool GraphEmissive = false;                    // Material Output の Emissive が繋がっている
    std::vector<std::array<float, 4>> GraphTexels; // 発光だけを評価する動的ベイク用プログラム
    // 不透明度マスクの動的ベイク用（描画時評価と同じプログラム全体）。Opacity Mask が繋がっていないときは空
    std::vector<std::array<float, 4>> GraphOpacityTexels;
    uint64_t GraphOpacityHash = 0;
    bool GraphActive = false;                      // プログラムあり（コンパイル成功）
    bool GraphPublished = false; // Binding.GraphProgramID に反映済み
    bool GraphChecked = false;   // .graph.json を読んだ / エディターから受け取った
    uint64_t GraphLastUsedFrame = 0; // 描画（SetMaterial / GPU シーン）で最後に使われたグラフのフレーム番号
    int GraphInstructions = 0;
    int GraphRegisters = 0;
    // マテリアルごとの専用シェーダー（MaterialGraphSpecialization）の構造キー。0 = 専用化しない
    uint64_t GraphSpecializationKey = 0;
    // 書き込み待ちの構造キー（プログラムの書き込みが GPU に届くまで、専用 PSO には切り替えない）
    uint64_t GraphPendingSpecializationKey = 0;
    uint64_t GraphPendingSpecializationFrame = 0;
    // 値キー（パラメーターの値も定数にした 2 段目）。値の編集が止まって一定フレーム経ったら使う
    uint64_t GraphValueKey = 0;
    uint64_t GraphValueChangedFrame = 0;
    bool GraphValuesStable = false;
    string GraphStatus; // 空 = 正常。描画時評価できない理由
    // ---- 超解像のリアルタイム計算（MaterialGraphSettings::RealtimeDetail）
    //  Displacement に繋いだ式だけをコンパイルした VM プログラム。DeferredPS（GPU 駆動のチャンク Plane）が、
    //  ピクセルがテクセルより細かい帯域で評価する（DisplacementDetail.hlsli の DisplacementRealtimeGradient）。
    //  出力は Out0.x（= Base Color の x）
    int DetailProgramSrv = -1;            // プログラムのデータテクスチャ（テクスチャ表の SRV）
    bool DetailProgramActive = false;     // コンパイル済み
    uint64_t DetailProgramHash = 0;       // 書き込んだプログラム
    uint64_t DetailProgramPendingFrame = 0;
    bool DetailProgramPublished = false;  // GPU に届き、マテリアルの GPU 記録に反映済み
    uint64_t DetailSpecializationKey = 0;
    uint64_t DetailPendingSpecializationKey = 0;
    uint64_t DetailPendingSpecializationFrame = 0;
    uint64_t DetailValueKey = 0;
    uint64_t DetailValueChangedFrame = 0;
    bool DetailInitialLoad = true;
    bool DetailValuesStable = false;
    string DetailProgramStatus;           // 空 = 正常。リアルタイム計算できない理由
    bool HasRealtimeDetail() const
    {
        return DetailProgramActive && DetailProgramPublished && DetailProgramSrv >= 0;
    }
};

class MaterialManager
{
  public:
    static AssetRegistry& Registry();
    static void Init();
    static void PrepareStartupAssets();
    static void Shutdown();
    static void Refresh();
    static MaterialRuntime& GetRuntime(AssetHandle handle);
    static const MaterialRuntime* FindRuntime(AssetHandle handle);
    static std::vector<ID3D12Resource*> DisplacementTextures();
    static bool MayBeSurfaceTexture(int descriptor);
    static MaterialComponent BuildPreviewBinding(
        const MaterialAssetData& material,
        const array<int, static_cast<size_t>(MaterialTextureSlot::Count)>& descriptors);
    static const MaterialComponent& Resolve(const MaterialComponent& legacy, size_t slot = 0);
    static AssetHandle SlotHandle(const MaterialComponent& material, size_t slot);
    static bool SetEditing(AssetHandle handle, const MaterialAssetData& editing);
    static bool Save(AssetHandle handle);
    static bool Revert(AssetHandle handle);
    static void Discard(AssetHandle handle);
    static bool HasSurfaceForPass(EntityID entity, bool transparent);
    static size_t SlotCount(EntityID entity);
    static bool IsRenderable(EntityID entity);
    static bool Assign(EntityID entity, size_t slot, AssetHandle handle);
    static void NotifyAssignmentsChanged();
    // ECS の読み取りと文字列化はこのスレッドで行い、ファイルへの書き込み（WRITE_THROUGH を含む）は裏で行う。
    // 書き込みの失敗は次の保存・読み込み・FlushSceneReferenceWrites の error で返る
    static bool SaveSceneReferences(const filesystem::path& path, string& error);
    // 裏の書き込みが終わるまで待つ（終了時・読み込み前）。前回の書き込みが失敗していれば false
    static bool FlushSceneReferenceWrites(string& error);
    static bool LoadSceneReferences(const filesystem::path& path, string& error);
    // ---- マテリアルグラフの描画時評価（GPU）
    // グラフをプログラムにしてエンジンのシェーダーへ渡す（nullptr / 設定オフ / 未対応ノードで無効 = ベイクの値）
    static void SetGraphProgram(AssetHandle handle, const MaterialGraph* graph);
    static bool GetNeuralMaterialsEnabled();
    static void SetNeuralMaterialsEnabled(bool enabled);
    // 毎フレーム（描画の記録前）：保存済みグラフの読み込み、プログラムの反映、時刻の更新
    static void UpdateGraphPrograms();
    static bool IsGraphProgramActive(AssetHandle handle);
    // 描画で使われたことを記録する（Time を使うグラフの時刻更新を、使用中のマテリアルに絞るため）
    static void MarkUsed(MaterialRuntime& runtime);
    static void MarkUsed(AssetHandle handle);
    // グラフの時刻（Time ノード。描画時評価と同じ時計）
    static float GraphTime();
    // 検証用：0 以上を設定するとグラフの時刻をその値に固定する（負の値で通常の時計に戻す）
    static void SetGraphTimeOverride(float seconds);
    // 時刻で変わるグラフ（Time ノード）を、最近の描画で使っているマテリアルがあるか（UpdateGraphPrograms で更新）
    static bool IsAnimatedGraphInUse();
    // 発光が視点 / 時刻で変わるグラフ（GI・反射用の発光テクスチャを毎フレーム焼き直す対象）
    struct DynamicEmissionSource
    {
        const std::vector<std::array<float, 4>>* Program = nullptr;
        uint64_t Hash = 0;
        bool UsesTime = false;
        bool UsesView = false;
    };
    static bool GetDynamicEmissionSource(AssetHandle handle, DynamicEmissionSource& source);
    // 不透明度マスクがグラフで決まる（Opacity Mask が繋がっている）グラフ。DXR の影レイ用にマスクを焼き直す対象
    struct DynamicOpacitySource
    {
        const std::vector<std::array<float, 4>>* Program = nullptr;
        uint64_t Hash = 0;
        bool UsesTime = false;
    };
    static bool GetDynamicOpacitySource(AssetHandle handle, DynamicOpacitySource& source);
    // 公開済みの描画時評価プログラムが読むテクスチャ（テクスチャ表の番号）。プログラムが無ければ null
    static const std::vector<int>* GetGraphTextureSlots(AssetHandle handle);
    // グラフが参照するテクスチャを読み込み、マテリアルのテクスチャ表の番号（0〜511、失敗は -1）を返す
    static int ResolveGraphTexture(AssetHandle texture, MaterialSamplerType sampler);
    // マテリアルごとの専用シェーダーを使える（プログラムを公開済みの）グラフ
    struct SpecializedGraph
    {
        AssetHandle Handle = 0;
        uint32_t Slot = 0; // MaterialGraphVM のプログラム番号（テクスチャ番号 + 1。表面グラフなしなら 0）
        uint64_t Key = 0;  // 構造キー（表面グラフ。なしなら 0）
        uint64_t ValueKey = 0;     // 値キー（2 段目）
        bool ValuesStable = false; // 値の編集が止まっている（2 段目を使ってよい）
        uint64_t DetailKey = 0;    // リアルタイム変位細部の構造キー（なしなら 0）
        uint64_t DetailValueKey = 0;
        bool DetailValuesStable = false;
        uint32_t Features = 0xffffffffu; // SpecializationFeatures
        bool UsesTime = false;           // 時間で動くグラフ
    };
    // 専用シェーダーで使う機能のビット（MaterialSurface.hlsli の MGSPEC_*）。使うかもしれない機能は 1（安全側）
    static uint32_t SpecializationFeatures(const MaterialRuntime& runtime);
    static void CollectSpecializedGraphs(std::vector<SpecializedGraph>& graphs);

  private:
    static void UpdateBinding(MaterialRuntime& runtime, const MaterialAssetData& material, bool revalidatePaths = true);
};
