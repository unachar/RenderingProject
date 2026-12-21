#pragma once
#include "materialgraphcompiler.h"
#include <array>
#include <cstdint>
#include <string>
#include <vector>
#include <d3dcompiler.h>
#include <wrl.h>

struct MaterialGraphShader
{
    Microsoft::WRL::ComPtr<ID3DBlob> Vertex;
    Microsoft::WRL::ComPtr<ID3DBlob> Pixel;
    std::string Error;
    uint64_t Hash = 0;

    bool Success() const
    {
        return Vertex && Pixel;
    }
};

class MaterialGraphShaderCompiler
{
  public:
    // CPU-only: safe to run on a shader worker. Uses the engine's thread-local DXC and DXIL cache.
    static MaterialGraphShader Compile(const MaterialGraphProgram& program);
};

// ============================================================================
// MaterialGraphGpu：マテリアルグラフを GPU で評価する（エディター用）
//  ・ノードプレビュー / Material Output のプレビュー（GPU のプレビュー表に描き、ImGui で表示）
//  ・テクスチャへのベイク、Convert To Texture / Solid の「作成」（GPU で評価 → 読み戻し → PNG 保存）
//  ・命令列は MaterialGraphVm::Compile（エンジンの描画時評価と同じ）。シェーダーは MaterialGraphGpuCS.hlsl
//  ・記録は RenderFrame::EndDraw（Execute）。対応外のノードを含むときは呼び出し側が CPU 評価に戻す
// ============================================================================
#include <array>
#include <atomic>
#include <memory>
#include <vector>

namespace MaterialGraphGpu
{
    using Texels = std::vector<std::array<float, 4>>;
    using Pipeline = Microsoft::WRL::ComPtr<ID3D12PipelineState>;
    Pipeline CompileCustom(const MaterialGraphProgram& program, std::string& error);

    enum class Mode : uint32_t
    {
        NodePlane = 0,
        NodeSphere = 1,
        OutputSphere = 2,
        Bake = 3,
        BakeNode = 4,
        DynamicEmission = 5,
        // 不透明度マスクの動的ベイク（DXR の影レイ用）。RGBA16F の a にマスク、rgb は 1
        DynamicOpacity = 6,
        NeuralReference = 7,
        FieldLattice = 8,
        FieldSplats = 9,
        SplatPreview = 10,
    };

    // ---- プレビュー（UI スレッド）
    struct PreviewRequest
    {
        const void* Owner = nullptr; // グラフ
        uint64_t Node = 0;
        const Texels* Program = nullptr;
        Pipeline Custom;
        uint64_t ProgramHash = 0;
        Mode PreviewMode = Mode::NodePlane;
        uint32_t Flags = 0;      // bit0 色, bit1 法線, bit4-6 成分数
        uint32_t OutputPins = 0; // Output：bit0 Normal, bit1 Opacity Mask, bit2 Transmission
        float Clip = 0.3333f;
        int Resolution = 64;
        bool Animated = false;
        float Time = 0.0f;
    };
    struct PreviewImage
    {
        uint64_t TextureId = 0; // ImTextureID（GPU ディスクリプタ）
        float U0 = 0, V0 = 0, U1 = 0, V1 = 0;
        bool Ready = false; // 1 回以上描いた
    };
    // このフレームで表示するプレビューを登録する（内容が変わった / 動くときだけ GPU で描き直す）
    bool RequestPreview(const PreviewRequest& request, PreviewImage& image);
    void ForgetOwner(const void* owner);

    // ---- ベイク（UI スレッドで Submit、ワーカースレッドで Wait）
    struct Job;
    struct BakeDesc
    {
        Texels Program;
        Pipeline Custom;
        Mode JobMode = Mode::Bake;
        std::array<float, 3> FieldBounds{}; // XZ size, Y height, Y depth
        int Resolution = 512;
        float Time = 0.0f;
        uint32_t Flags = 0;   // Bake：bit0-1 アルファ, bit2 旧グラフの色の法線 / BakeNode：1 = 法線
        uint32_t SlotMask = 0; // Bake：焼くスロット / BakeNode：bit4-6 成分数
    };
    std::shared_ptr<Job> Submit(BakeDesc desc);
    struct FieldMetrics
    {
        double DispatchMs = -1;
        uint64_t OutputBytes = 0;
    };
    FieldMetrics CompletedFieldMetrics(const std::shared_ptr<Job>& job);
    // 破棄する所有者の未記録ジョブだけを取り消す。記録済みのフェンスや他のジョブには触れない。
    void DiscardPending(const std::shared_ptr<Job>& job);
    bool WasDiscarded(const std::shared_ptr<Job>& job);
    // 完了まで待ち、スロットごとの値（線形 RGBA）を返す。失敗 / タイムアウトは false（CPU 評価に戻す）
    bool Wait(const std::shared_ptr<Job>& job, double timeoutSeconds, std::array<Texels, 6>& slices);

    // ---- 発光の動的ベイク（GI / 反射 / Lumen 用）
    //  カメラ距離・Time などで変わる Emissive を、オブジェクト（エンティティ + スロット）ごとに RGBA16F へ焼く。
    //  毎フレーム要求し、入力（プログラム / カメラ / 時刻）が変わったときだけ GPU で焼き直す。
    //  Execute（フレームの最後）で記録するので、結果は次のフレームの GI から使われる（1 フレーム遅れ）。
    //  テクスチャは焼いていない間 PIXEL_SHADER_RESOURCE（RayReflections の発光テクスチャと同じ前提）
    struct DynamicEmissionRequest
    {
        uint64_t Key = 0;              // (エンティティ << 32) | スロット
        // DynamicEmission（発光）または DynamicOpacity（不透明度マスク。影レイ用）。Key は用途ごとに分けること
        Mode BakeMode = Mode::DynamicEmission;
        const Texels* Program = nullptr;
        uint64_t ProgramHash = 0;
        bool UsesTime = false;
        bool UsesView = false;
        float Time = 0.0f;
        std::array<float, 3> Camera{}; // 実カメラのワールド座標
        float Distance = 0.0f;         // カメラ → オブジェクトの距離
        float Depth = 0.0f;            // オブジェクトのビュー深度
    };
    struct DynamicEmissionTexture
    {
        Microsoft::WRL::ComPtr<ID3D12Resource> Texture;
        uint64_t Revision = 0; // 焼き直すたびに増える（GI / Lumen のキャッシュ判定用）
    };
    // 1 回以上焼いたテクスチャがあれば true（まだ無ければ false：呼び出し側は従来のベイク値を使う）
    bool RequestDynamicEmission(const DynamicEmissionRequest& request, DynamicEmissionTexture& result);

    // RenderFrame::EndDraw から呼ぶ（UI の後、ImGui の描画の前）
    void Execute(ID3D12GraphicsCommandList* commandList);
    bool IsAvailable();
    bool PrepareStartupAssets();
    const char* LastError();
    void Shutdown();
    // 終了処理の最初に呼ぶ：まだ記録されていないジョブをすべて失敗扱いにし、以後の Submit / Wait を即座に打ち切る。
    // （メインループが止まると Execute が呼ばれないため、ワーカーが Wait のタイムアウトまで待ち続けてしまうのを防ぐ）
    void CancelAll();
    // CancelAll 済みなら true（ワーカーは CPU フォールバックやファイル書き出しを行わずに抜ける）
    bool IsCancelled();
} // namespace MaterialGraphGpu

// ============================================================================
// MaterialGraphSpecialization：マテリアルごとの専用シェーダー / PSO
//  ・描画時評価のプログラム（MaterialGraphVm の命令列）は、どのマテリアルでも同じインタープリター
//    （MaterialGraphVM.hlsli）で解釈していた。命令の取り出し・switch・レジスタの動的添字の待ちが
//    画素ごとに積み重なり、画面を覆うほど GBuffer が重くなる（1.0ms → 4.7ms）
//  ・ここではプログラムの「構造」（命令・レジスタ・即値）を固定した HLSL を生成し、シーンの
//    ピクセルシェーダーをマテリアルごとにコンパイルし直して専用の PSO を作る（UE のマテリアルと同じ考え方）
//  ・命令の本体はインタープリターと同じファイル（MaterialGraphVMOps.hlsli）なので、結果は変わらない
//  ・パラメーターの値（Const 命令）と時刻は従来どおりプログラムのテクスチャから読むので、値の編集では
//    再コンパイルしない。構造を変えたときだけ裏で作り直し、できるまではインタープリターで描く
//  ・プログラムの末尾に構造キーのテクセルを置き、シェーダー側で一致を確かめてから使う（不一致なら従来の評価）
// ============================================================================
#include <functional>
#include <d3d12.h>

namespace MaterialGraphSpecialization
{
    // 専用 PSO を作る描画経路
    enum class Pipeline : uint32_t
    {
        GpuDriven = 0, // GPU 駆動（頂点シェーダー + ExecuteIndirect）
        Meshlet = 1,   // メッシュシェーダー（メッシュレット）
        Nanite = 2,    // ネイティブ階層（マテリアルビン）
        DisplayDetail = 3, // 表示解像度のマテリアル再評価（GPUDrivenDisplayDetailCS のラスター版。コンピュート）
        Count = 4,
    };

    struct Settings
    {
        bool Enabled = true;
        // 専用シェーダーで、画素より細かい FBm ノイズのオクターブを平均値に置き換えて省く（ちらつきも減る）
        bool NoiseLod = true;
    };
    Settings& GetSettings();

    // 経路ごとの PSO の作り方（ワーカースレッドから呼ばれる）。
    //  filter：GPU 駆動 = 絞り込み付き頂点シェーダー、メッシュレット = 絞り込み付きメッシュシェーダー、
    //          Nanite・DisplayDetail = nullptr
    //  pixel ：専用ピクセルシェーダー（DisplayDetail は専用コンピュートシェーダー）。
    //          nullptr なら経路の汎用ピクセルシェーダー（絞り込みだけを付けた汎用 PSO）
    using PipelineFactory = std::function<HRESULT(ID3DBlob* filter, ID3DBlob* pixel,
                                                  Microsoft::WRL::ComPtr<ID3D12PipelineState>& pipeline)>;
    // 経路の初期化時に登録する（作り直すと、その経路の PSO は捨てて作り直す）
    void SetPipelineFactory(Pipeline pipeline, PipelineFactory factory);

    // プログラム（MaterialGraphVm::Compile の Texels）を登録し、キーを返す。
    //  Key      ：構造キー（1 段目：命令・レジスタ・即値を固定。パラメーターの値は実行時に読む）
    //  ValueKey ：値キー（2 段目：パラメーターの値も定数にして、畳み込み・ループ展開を効かせる）
    // texels の末尾に照合用のテクセルを 2 つ足す（入らない / 未対応の形なら 0 を返し、texels は変えない）
    struct RegisterResult
    {
        uint64_t Key = 0;
        uint64_t ValueKey = 0;
    };
    //  dims：MaterialGraphVm::Program::InstructionDims（空でもよい。スカラーの最適化をしないだけ）
    RegisterResult Register(std::vector<std::array<float, 4>>& texels, const std::vector<uint8_t>& dims = {});

    // 準備できた専用 PSO（まだなら裏でコンパイルを依頼して nullptr）
    ID3D12PipelineState* SpecializedPipeline(uint64_t key, Pipeline pipeline);
    // 値が落ち着いていれば 2 段目、できていなければ 1 段目の PSO（どちらも無ければ nullptr）
    //  features：MaterialManager::SpecializationFeatures（使わない機能をコードごと消した版を作る。全ビット 1 = 消さない）
    inline constexpr uint32_t AllFeatures = 0xffffffffu;
    ID3D12PipelineState* SelectPipeline(uint64_t key, uint64_t valueKey, bool valuesStable, uint32_t features,
                                        Pipeline pipeline, uint64_t detailKey = 0, uint64_t detailValueKey = 0,
                                        bool detailValuesStable = false);
    // 専用 PSO を使うフレームの汎用パス（専用シェーダーのあるマテリアルを除外する版）。Nanite は不要
    ID3D12PipelineState* GenericPipeline(Pipeline pipeline);

    // CPU 経路（modelsystem）：アセットマテリアルの DeferredPS を専用版に差し替える。使えないときは psPath をそのまま返す
    const char* ResolveDeferredPixelShader(uint64_t runtimeHandle, const char* psPath);
    // ShaderPipelines::LoadShaderBlob から呼ぶ（"mgspec:" で始まる仮想パス）
    bool LoadVirtualShader(const char* path, ID3DBlob** blob);

    // uint の表を一時アップロードし、ルート SRV に渡す GPU アドレスを返す（そのフレームの間だけ有効。失敗は 0）
    D3D12_GPU_VIRTUAL_ADDRESS UploadTable(const std::vector<uint32_t>& values);

    // GPU 駆動 / メッシュレットの 1 フレームの描き方。
    //  描画コマンド（可視メッシュレット）を GPU でマテリアルの区画に振り分け（MaterialGraphPartitionCS）、
    //  区画 0 を Generic、区画 n を Passes[n - 1] の PSO で、それぞれ 1 回だけ描く（形状の処理は重複しない）
    inline constexpr uint32_t MaxSegments = 64; // 区画数の上限（汎用を含む）。シェーダーの配置と一致させる
    struct DrawPlan
    {
        ID3D12PipelineState* Generic = nullptr;
        std::vector<ID3D12PipelineState*> Passes;  // 区画 1.. の PSO（同じ PSO のマテリアルは同じ区画）
        D3D12_GPU_VIRTUAL_ADDRESS Table = 0;       // GPU マテリアル番号 → 区画（uint）
        uint32_t TableSize = 0;
        bool Active() const
        {
            return Generic && Table != 0 && !Passes.empty();
        }
        uint32_t Segments() const
        {
            return static_cast<uint32_t>(Passes.size()) + 1u;
        }
    };
    // usageBits：GpuScene::MaterialPathUsage のビット（1 = 通常の形状、2 = ネイティブ階層）
    DrawPlan BuildDrawPlan(Pipeline pipeline, uint8_t usageBits);

    // 振り分けの出力（フレームごと）。Counters の配置は MaterialGraphPartitionCS.hlsl と同じ
    inline constexpr uint64_t PartitionCounts = 0, PartitionRecords = 512, PartitionArguments = 1536;
    struct PartitionOutput
    {
        ID3D12Resource* Items = nullptr;    // 区画ごとのコマンド / 可視メッシュレット
        ID3D12Resource* Counters = nullptr; // 件数・レコード・DispatchMesh 引数
    };
    // GPU 駆動：DrawIndexed コマンド（24 バイト）を区画ごとの固定領域（capacity 件ずつ）へ。
    // 入力は NON_PIXEL_SHADER_RESOURCE で読める状態であること。出力は INDIRECT_ARGUMENT | NON_PIXEL_SHADER_RESOURCE
    // で返る（コマンドは Items の segment * capacity * 24、件数は Counters の PartitionCounts + segment * 4）
    bool PartitionCommands(ID3D12GraphicsCommandList* list, const DrawPlan& plan, ID3D12Resource* commands,
                           ID3D12Resource* count, uint32_t countOffset, uint32_t capacity, PartitionOutput& output);
    // メッシュレット：可視メッシュレット（uint2）を区画ごとに並べ替える。区画 n のレコードは
    // Counters の PartitionRecords + n * 16（MeshletMS の Statistics：+4 件数、+8 先頭）、
    // DispatchMesh 引数は PartitionArguments + n * 12
    bool PartitionMeshlets(ID3D12GraphicsCommandList* list, const DrawPlan& plan, ID3D12Resource* visible,
                           ID3D12Resource* counters, uint32_t countOffset, uint32_t capacity,
                           PartitionOutput& output);

    // ネイティブ階層：専用 PSO で描ける GPU マテリアル番号と PSO
    struct NativeMaterial
    {
        uint32_t Material = 0;
        ID3D12PipelineState* Pso = nullptr;
    };
    std::vector<NativeMaterial> BuildNativeMaterials(size_t maximum);
    // メッシュレット：専用 PSO で描ける GPU マテリアル番号と PSO（mesh nodes の区画配列に組み込む）
    std::vector<NativeMaterial> BuildMeshletMaterials(size_t maximum);
    // GPU 駆動：専用 PSO で描ける GPU マテリアル番号と PSO（mesh nodes の区画配列に組み込む）
    std::vector<NativeMaterial> BuildGpuDrivenMaterials(size_t maximum);
    // 表示解像度のマテリアル再評価：時間で動くグラフのマテリアル（GPU 駆動・ネイティブ階層の形状で使われているもの）の
    // GPU マテリアル番号と専用 PSO。まだできていないマテリアルは入らない（汎用版が受け持つ）
    std::vector<NativeMaterial> BuildDisplayDetailMaterials(size_t maximum);

    // 毎フレーム（MaterialManager::UpdateGraphPrograms）：使われなくなった PSO の破棄など
    void Update();

    struct Statistics
    {
        uint32_t Programs = 0;
        uint32_t ReadyPipelines = 0;
        uint32_t PendingJobs = 0;
        uint32_t FailedShaders = 0;
        double LastCompileSeconds = 0.0;
        std::string LastError;
    };
    Statistics GetStatistics();
    void Shutdown();
} // namespace MaterialGraphSpecialization
