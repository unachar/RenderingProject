#pragma once
#include "ecs.h"
#include "materialasset.h"
#include "procedural/proceduraltextureparams.h"
#include "rendertypes.h"
#include "light.h"
#include "animationplayback.h"
#include "lookatsettings.h"
#include "physicscomponent.h"
#include "timelinecomponent.h"
#include "proceduralcomponents.h"
#include "geometrygraphcomponent.h"
#include "effects/niagaracomponent.h"
#include "scripting/scriptcomponent.h"
#include "visibility/visibilitytypes.h"
#include <cassert>
#include <array>
#include <cstdlib>
#include <limits>
#include <tuple>
#include <typeindex>
#include <type_traits>
#include <memory>

enum class PostProcessType;
class AnimationModelResource;

struct TransformComponent
{
    XMFLOAT3 Position = {0.0f, 0.0f, 0.0f};
    XMFLOAT3 Scale = {1.0f, 1.0f, 1.0f};
    XMFLOAT3 Rotation = {0.0f, 0.0f, 0.0f};
    XMFLOAT4X4 WorldMatrix{};
    XMFLOAT4X4 PreviousWorldMatrix{};
    // Position/Rotation/Scale remain world-space for rendering, physics and existing tools.
    EntityID Parent = g_kINVALID_ENTITY;
    XMFLOAT4X4 ParentWorldMatrix{};
    bool HasParentWorld = false;
    // Preserve affine child matrices when a rotated hierarchy has non-uniform scale.
    bool HasAffineWorld = false;
    XMFLOAT3 AffinePosition{};
    XMFLOAT3 AffineRotation{};
    XMFLOAT3 AffineScale{};
    bool HasPreviousWorld = false;
    bool IsDirty = true;
};

struct StaticMeshData;

struct MeshComponent
{
    void* MeshData = nullptr;
    ComPtr<ID3D12Resource> VertexBuffer;
    D3D12_VERTEX_BUFFER_VIEW VertexBufferView{};
    UINT VertexCount = 0;
    uint64_t GeometryHash = 0;
    XMFLOAT3 LocalBoundsCenter{};
    XMFLOAT3 LocalBoundsExtents{};
    bool HasLocalBounds = false;
    bool IsEnvironment = false;
    shared_ptr<StaticMeshData> NaniteMesh;
    // シーン保存用：プリミティブから作られたメッシュの再生成情報（0 = プリミティブ以外）
    int PrimitiveType = 0;  // オブジェクト種別（ObjectType）
    int PrimitiveColor = 0; // 色（Color）
    float PrimitiveRadius = 0.5f;
    float PrimitiveHeight = 1.0f;
    float PrimitiveWidth = 1.0f;
    float PrimitiveDepth = 1.0f;
    int PrimitiveSegments = 32;
    int PrimitiveRings = 16;
    int PrimitiveFaceDivisions = 1;
};

struct InputComponent
{
    bool MoveLeft = false;
    bool MoveRight = false;
    bool MoveForward = false;
    bool MoveBackward = false;
    bool MoveUp = false;
    bool MoveDown = false;
    bool RotateLeft = false;
    bool RotateRight = false;
    bool RotateUp = false;
    bool RotateDown = false;
    bool PostProcessNone = false;
    bool PostProcessBlur = false;
    bool PostProcessSepia = false;
    bool PostProcessGrayscale = false;
    bool PostProcessInvert = false;
    bool IntensityUp = false;
    bool IntensityDown = false;
    bool IsActive = false;
};

struct AABBComponent
{
    XMFLOAT3 Min = {0.0f, 0.0f, 0.0f};
    XMFLOAT3 Max = {0.0f, 0.0f, 0.0f};
    XMFLOAT3 Center = {0.0f, 0.0f, 0.0f};
    XMFLOAT3 Extents = {0.0f, 0.0f, 0.0f};
    bool DrawDebug = false;
};

struct OBBComponent
{
    XMFLOAT3 Center = {0.0f, 0.0f, 0.0f};
    XMFLOAT3 Extents = {0.0f, 0.0f, 0.0f};
    XMFLOAT3 Axes[3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    bool DrawDebug = false;
};

struct CameraComponent
{
    XMFLOAT3 Position = {0.0f, 0.0f, 0.0f};
    XMFLOAT3 Target = {0.0f, 0.0f, 0.0f};
    XMFLOAT3 Up = {0.0f, 1.0f, 0.0f};
    CameraAnimationPlayback Animation{};
    float Fov = XM_PIDIV4;
    float NearClip = 0.1f;
    float FarClip = 100.0f; // エフェクトの距離設定。カメラの透視投影自体は無限遠。
    bool EnablePostProcess = false;
    bool IsGameCamera = false;
    bool IsMainGameCamera = false;
    bool AllowUserControl = true;
    int Priority = 0;
    EntityID LockOnTarget = g_kINVALID_ENTITY;
    XMFLOAT3 LockOnOffset = {0.0f, 0.0f, 0.0f};
    XMFLOAT4X4 ViewMatrix{};
    XMFLOAT4X4 ProjectionMatrix{};
    bool IsOrthographic = false;
    float OrthographicHeight = 10.0f;
};

struct FaceCorrectionSettings
{
    bool Enabled = false;
    int Morph = 0;
    int Direction = 0;
    float StartAngle = 45.0f;
    float FullAngle = 90.0f;
    float Strength = 1.0f;
    float FrontYaw = 0.0f;
    float CurvePower = 1.0f;
    string HeadBone;
};

struct AnimationModelComponent
{
    FaceCorrectionSettings FaceCorrection{};
    EntityID FaceCorrectionOwner = g_kINVALID_ENTITY;
    int FaceCorrectionModel = -1;
    int AppliedFaceMorph = -1;
    float AppliedFaceWeight = 0.0f;
    LookAtRuntime LookAt{};
    int ModelId = -1;
    string ModelPath;
    bool IsConvert = true;
    vector<string> AnimationPaths{};
    bool UseIndependentPose = false;
    // Runtime-only ownership; scene snapshots keep independently edited poses alive for Undo.
    shared_ptr<AnimationModelResource> PoseOwner;
    vector<string> Animations{};
    vector<AnimationPlaybackLayer> ActiveAnimationLayers{};
    string CurrentAnimation{};
    string NextAnimation{};
    float CurrentTime = 0.0f;
    float NextTime = 0.0f;
    float BlendRate = 0.0f;
    float Speed = 1.0f;
    bool IsPlaying = true;
    bool TimelineDriven = false;
};

struct ShaderComponent
{
    string VsPath;
    string PsPath;
    ComPtr<ID3D12PipelineState> Pso = nullptr;
};

struct StaticModelComponent
{
    int ModelId = -1;
    string ModelPath;
    bool IsConvert = true;
};

enum class MaterialMode : int
{
    Auto = 0,
    Manual = 1,
};

enum class ShaderClass : int
{
    Transparent = 0,
    Hair = 1,
    Cloth = 2,
    Skin = 3,
    Toon = 4,
    Shadow = 5,
    Metallic = 6,
    SelfShadow = 7,
    Lit = 8,
    Eye = 9,
    Unlit = 10,
    PBR = 11,
    BRDF = 12,
    BTDF = 13,
    BSDF = 14,
};

enum class ToonOutlineMode : int
{
    Extrude = 0,
    TEO = 1,
    Mix = 2,
};

enum class ToonOutlineWidthMode : int
{
    World = 0,
    ScreenPixels = 1,
};

enum class ToonTeoMode : int
{
    Balanced = 0,
    Boundary = 1,
    HardEdge = 2,
    Clean = 3,
};

enum class MeshOutlineOverride : int
{
    Auto = 0,
    ForceOn = 1,
    ForceOff = 2,
};

enum class MeshShadingOverride : int
{
    Auto = -1,
    Transparent = 0,
    Hair = 1,
    Cloth = 2,
    Skin = 3,
    Toon = 4,
    Shadow = 5,
    Metallic = 6,
    SelfShadow = 7,
    Lit = 8,
    Eye = 9,
    Unlit = 10,
    PBR = 11,
    BRDF = 12,
    BTDF = 13,
    BSDF = 14,
    ToonSclera = 15,
    ToonIris = 16,
    ToonEyeHighlight = 17,
};

static constexpr int kMaterialPartParamCount = 15;

struct MaterialPartParams
{
    float Metallic = 0.0f;
    float Roughness = 0.5f;
    float Fresnel = 0.04f;
    float NormalBlend = 0.0f;
    float NormalBias = 0.0f;
    float BaseSaturation = 1.2f;
    float BaseBrightness = 1.0f;
    float ShadowThreshold = 0.44f;
    float ShadowSoftness = 0.045f;
    float ShadowStrength = 1.0f;
    float MidStrength = 1.0f;
    float LitStrength = 1.0f;
    float RimStrength = 0.45f;
    float RimThreshold = 0.70f;
    float RimSoftness = 0.055f;
    float RimPower = 1.0f;
    XMFLOAT3 RimColor = {0.38f, 0.48f, 0.80f};
    float RimAlbedoBlend = 0.20f;
    float RimLightBlend = 0.35f;
    float SpecularStrength = 0.35f;
    float SpecularThreshold = 0.35f;
    float KawaiiBlend = 1.0f;
    float SkinScatterStrength = 1.0f;
    float SkinScatterWrap = 0.42f;
    float SkinBacklightStrength = 1.0f;
    float SkinRimScatterStrength = 1.0f;
    float SkinOilSpecularStrength = 1.0f;
    float SkinShadowScatter = 0.54f;
    float CastShadowThreshold = 0.28f;
    float CastShadowSoftness = 0.10f;
};

// メカクレのパーツ別設定。透け具合〜フェードはパーツごとに個別に持つ（共通設定は廃止）。
// Initialized が false のパーツ（古いシーン）は、旧共通設定（MekakureOpacity など）を初期値として引き継ぐ。
// 並びは MekakurePart と一致させる（シーンファイルにはこの順で保存）。
enum MekakurePart : int
{
    MekakurePart_Eye = 0,      // 白目 / 瞳 / 虹彩
    MekakurePart_EyeHighlight, // 目のハイライト
    MekakurePart_Brow,         // 眉
    MekakurePart_Lash,         // まつ毛 / アイライン
    MekakurePart_Face,         // 顔
    MekakurePart_Other,        // 追加対象名で指定したメッシュ
    MekakurePart_Count
};

struct MekakurePartParams
{
    bool Initialized = false;   // false: 旧共通設定から未移行（描画時・編集時に旧共通値を使う）
    float Opacity = 0.55f;      // 透け具合
    float Depth = 0.06f;        // 透過する奥行き（ワールド単位）
    float FadeStart = 0.35f;    // N・V がこの値以上で完全に表示
    float FadeEnd = 0.05f;      // N・V がこの値以下で非表示
    float MaskStrength = 1.0f;  // 透過マスクの効き（共通の「マスクの効き」に乗算）
    bool SkinOcclusion = true;  // 目より手前の皮膚（瞼・頬）で隠す
};

struct MaterialComponent
{
    vector<AssetHandle> MaterialSlots;
    AssetHandle MaterialSceneIdentity = 0;
    AssetHandle RuntimeHandle = 0;
    bool LiveSurfaceOverride = false; // Per-entity live emission/monitor binding; not an asset mutation.
    XMFLOAT4 BaseColor{1, 1, 1, 1};
    float NormalScale = 1.0f;
    float AOStrength = 1.0f;
    XMFLOAT3 EmissiveColor{};
    float EmissiveIntensity = 0.0f;
    int MetallicRoughnessID = -1;
    int AOTextureID = -1;
    int EmissiveTextureID = -1;
    int HeightTextureID = -1;
    // マテリアルグラフの描画時評価プログラム（テクスチャ表の SRV。-1 = なし）。実行時のみ（保存しない）
    int GraphProgramID = -1;
    std::array<ProcStudio::TextureGpuParams, 3> Noise{}; // Base Color, Normal, Height; Width=enabled.
    float ParallaxDepth = 0.0f;
    float ParallaxSteps = 32.0f;
    MaterialSurface AssetSurface = MaterialSurface::Opaque;
    uint32_t ShadingModel = 0; // MaterialAssetData::ShadingModel を参照。
    float ShadingStrength = 1.0f;
    MaterialCull AssetCull = MaterialCull::Back;
    bool AssetDepthWrite = true;
    float AlphaCutoff = 0.5f;
    int TextureID = -1;
    string TexturePath;
    int NormalMapID = -1;
    string NormalMapPath;
    float Metallic = 0.0f;
    float Roughness = 0.5f;
    float Fresnel = 0.04f;
    float NormalBlend = 0.0f;
    float NormalBias = 0.0f;
    float BaseSaturation = 1.2f;
    float BaseBrightness = 1.0f;
    float ShadowThreshold = 0.44f;
    float ShadowSoftness = 0.045f;
    float ShadowStrength = 1.0f;
    float MidStrength = 1.0f;
    float LitStrength = 1.0f;
    float RimStrength = 0.45f;
    float RimThreshold = 0.70f;
    float RimSoftness = 0.055f;
    float RimPower = 1.0f;
    XMFLOAT3 RimColor = {0.38f, 0.48f, 0.80f};
    float RimAlbedoBlend = 0.20f;
    float RimLightBlend = 0.35f;
    float SpecularStrength = 0.35f;
    float SpecularThreshold = 0.35f;
    float KawaiiBlend = 1.0f;
    float SkinScatterStrength = 1.0f;
    float SkinScatterWrap = 0.42f;
    float SkinBacklightStrength = 1.0f;
    float SkinRimScatterStrength = 1.0f;
    float SkinOilSpecularStrength = 1.0f;
    float SkinShadowScatter = 0.54f;
    float CastShadowThreshold = 0.28f;
    float CastShadowSoftness = 0.10f;
    MaterialPartParams PartParams[kMaterialPartParamCount]{};
    MaterialMode ShaderClassMode = MaterialMode::Auto;
    ShaderClass ShaderClass = ShaderClass::Unlit;
    float ToonOutlineWidth = 0.035f;
    XMFLOAT3 ToonOutlineColor = {0.0f, 0.0f, 0.0f};
    float ToonOutlineScreenWidth = 3.0f;
    ToonOutlineMode ToonOutlineRenderMode = ToonOutlineMode::Extrude;
    ToonOutlineWidthMode ToonOutlineWidthModeSetting = ToonOutlineWidthMode::World;
    ToonTeoMode ToonTeoRenderMode = ToonTeoMode::Balanced;
    float ToonOutlineTeoWidthScale = 1.0f;
    vector<MeshOutlineOverride> ToonMeshOutlineOverrides{};
    vector<float> ToonMeshOutlineWidthScales{};
    vector<MeshShadingOverride> MeshShadingOverrides{};
    // メカクレ（前髪越しに目・眉を透かす）。PMX / VRM / FBX 共通。対象メッシュは読み込み時の
    // 名前分類（MeshSemanticFlags）と下の名前フィルターで決まる。
    bool MekakureEnabled = false;
    // ↓ 旧共通設定（読み込み互換・未移行パーツの初期値専用。UI には出さない）
    float MekakureOpacity = 0.55f;      // 髪越しに見える目の不透明度
    float MekakureDepth = 0.06f;        // 透過を許す奥行き（ワールド単位）。後頭部越しには透けない
    float MekakureFadeStart = 0.35f;    // N・V がこの値以上で完全に表示
    float MekakureFadeEnd = 0.05f;      // N・V がこの値以下で非表示（横顔・後ろ向きで消える）
    int MekakureTargetMask = 60;        // MeshSemantic_Eye | EyeHighlight | Brow | Lash
    string MekakureIncludeNames;        // 追加対象（カンマ区切り・部分一致）
    string MekakureExcludeNames;        // 除外（カンマ区切り・部分一致）
    // 透過マスク：前髪のどこから目を透かすか（学マス方式：髪テクスチャのアルファで範囲と透け具合を制御）
    int MekakureMaskSource = 0;         // 0: なし, 1: 髪テクスチャのアルファ, 2: 専用マスク画像（R）
    string MekakureMaskPath;            // 専用マスク画像（髪の UV 空間）
    float MekakureMaskStrength = 1.0f;  // マスクの効き
    bool MekakureMaskInvert = false;    // 白黒を反転
    MekakurePartParams MekakureParts[MekakurePart_Count]{}; // パーツ別（透け具合・奥行き・フェード・マスクの効き・皮膚で隠す）
    // ライブトゥーンのマテリアルテクスチャ（トゥーン系クラスのみ）
    string LiveToonDefPath;             // Def：R = 影しきい値の補正(0.5 で変化なし), G = 境界のぼかし倍率, B = 質感ランプのマスク
    float LiveToonDefStrength = 1.0f;
    bool LiveToonDefSmoothness = false;
    string LiveToonFacePath;            // 顔陰影反転：R = 影側でも光を残す領域（頬など）
    float LiveToonFaceStrength = 1.0f;
    string LiveToonTextureRampPath;     // 質感ランプ：横軸 = 視線角度（正面→縁）
    float LiveToonTextureRampMultiply = 1.0f;
    float LiveToonTextureRampAdd = 0.0f;
    // 学マス方式の拡張（LiveToonMaterial.hlsli）
    string LiveToonShadeColorPath;          // シェードカラー：RGB = 影色（落ち影も同じ色）、A = 肌領域のマスク
    float LiveToonShadeColorStrength = 1.0f;
    string LiveToonShadowRampPath;          // キャラ別の陰影ランプ（1024x4。RGB = 肌の乗算、A = 肌以外のカラー↔シェード補間）
    bool LiveToonDefGakumasLayout = false;  // Def を R = 陰影オフセット & リム, G = スムースネス, B = メタリック, A = スペキュラマスクで読む
    float LiveToonRimMaskStrength = 1.0f;   // Def の R（0-0.5 → 0-1）をリムマスクにする量
    float LiveToonSpecularMaskStrength = 1.0f;
    int LiveToonTextureRampRow = 0;         // 質感ランプの行（0 = マテリアルクラスから自動、1..7）
    string LiveToonLayerPath;               // レイヤー（汗・髪の乱れ）：左半分 = カラー（A = ブレンド）、右半分 = Def
    float LiveToonLayerBlend = 0.0f;        // レイヤーの適用量（0 で無効。ライブ中の汗の進行に使う）

    // 球面法線補間 (SNI) パラメータ
    XMFLOAT3 SniSphereCenter = {0.0f, 1.5f, 0.0f};  // ワールド空間の球中心（毎フレーム更新推奨）
    XMFLOAT3 SniSphereRadius = {1.0f, 1.0f, 1.0f};  // 楕円球対応の半径
    float SniEnabled = 0.0f;                        // 0=無効, 1=有効

    float Alpha = 1.0f;
    MaterialShadowMode ShadowMode = MaterialShadowMode::Auto;
    float ShadowCutoff = 0.5f;

    float IOR = 1.50f;
    float Transmission = 0.0f;
    float TransmissionRoughness = 0.02f;
    float RefractionStrength = 0.035f;
    float Thickness = 0.10f;
    XMFLOAT3 AbsorptionCoefficient = {0.02f, 0.01f, 0.005f};
    bool IsTransparent = false;
    bool DoubleSided = false; // 静的不透明 Mesh Shader のラスタライズとコーン判定の方針。
    bool ReceivingPostProcess = true;
    bool UseTexture = false;
};

struct PostProcessComponent
{
    PostProcessType Type = PostProcessType::NONE;
    float Intensity = 1.0f;
    float BloomThreshold = 2.0f;
    float BloomSoftKnee = 0.5f;
    float BloomRadius = 1.0f;
    // ポストプロセスマテリアル（Material Domain = Post Process の *.material）。
    // 空なら Type に対応する組み込みのマテリアル（asset/PostEffect）を使う
    string Material;
};

struct NameComponent
{
    string Name = "EntityName";
    string PrefabAssetPath;
    uint32_t PrefabLocalId = g_kINVALID_ENTITY;
    bool IsPrefabRoot = false;
    // エディター専用：アウトライナーのフォルダー（'/' 区切り。空ならルート）。実行時の動作には影響しない
    string EditorFolder;
};

struct MoveComponent
{
    XMFLOAT3 Direction = {0.0f, 0.0f, 0.0f};
    float Speed = 0.0f;
    bool UseCameraRelativeMovement = false;
    bool CanMove = true;
    float RotationSpeed = 0.0f;
};

struct SpriteComponent
{
    bool Is3D = false;
    bool UseUvTransform = false;
    XMFLOAT2 UvOffset = {0.0f, 0.0f};
    XMFLOAT2 UvScale = {1.0f, 1.0f};

    ComPtr<ID3D12Resource> VertexBuffer;
    D3D12_VERTEX_BUFFER_VIEW VertexBufferView{};
    UINT VertexCount = 0;
    uint64_t GeometryHash = 0;
    XMFLOAT3 LocalBoundsCenter{};
    XMFLOAT3 LocalBoundsExtents{};
    bool HasLocalBounds = false;
    bool UsePostProcess = false;
    // シーン保存用：スプライト形状の再生成情報（0 = 不明）
    int SourceShape = 0; // 形状種別（ShapeType）
    float SourceRadius = 0.5f;
    int SourceColor = 0; // 色（Color）
};

struct InstancingComponent
{
    bool UseInstancing = false;
    bool EnableFrustumCulling = true;

    uint32_t GroupId = 0;
};

struct LODComponent
{
    bool UseLOD = false;
    float Lod1Distance = 12.0f;
    float Lod2Distance = 28.0f;
    Visibility::LODMetadata ScreenLOD{};
    bool UseAssetSettings = true;
    // インポスター（静的モデルのみ）。切替距離より遠いとき、オクタヘドラル・インポスター1枚で描く。
    bool UseImpostor = false;
    float ImpostorDistance = 80.0f;
    uint32_t ImpostorFrames = 8;        // 1辺の視点数（4 / 8 / 16）
    uint32_t ImpostorResolution = 1024; // アトラス解像度（512 / 1024 / 2048）
    bool ImpostorHemisphere = false;    // 上半球のみ（地面に立つ物）
};

struct LightComponent
{
    XMFLOAT3 Position = {0.0f, 0.0f, 0.0f};
    XMFLOAT4 Color = {1.0f, 1.0f, 1.0f, 1.0f};
    float Intensity = 1.0f;
    bool PhysicallyBased = true;
    float CapsuleLength = 2.0f;
    float CapsuleRadius = 0.1f;
    float Range = 1.0f;
    XMFLOAT3 Direction = {0.0f, 1.0f, -1.0f};
    float OuterAngle = 0.0f;
    float InnerAngle = 0.0f;
    float VolumeDensity = 0.0f;
    int VolumeShape = 0;
    float AreaWidth = 1.0f; // 矩形ライトの寸法（メートル）。
    float AreaHeight = 1.0f;
    bool IsActive = true;
    bool DrawDebug = false;
    bool AffectsOpaque = true;
    bool AffectsForward = true;
    bool AffectsVolumetrics = false;
    bool CastShadow = false;
    bool AllowMegaLights = true; // ディファード時、MegaLights のクラスターグリッドで評価してよい（Point / Spot / Rect）
    float SourceRadius = 0.0f;   // Point / Spot のソフトシャドウに使う発光半径（m）
    string AreaTexturePath;      // Rect の発光面のテクスチャ（MegaLights M7。空 = 単色）
    string IesProfilePath;       // IES 配光。空の場合は従来の配光を使う。
    float IesRotationDegrees = 0.0f;
    float Priority = 0.0f;
    LightRenderMode RenderMode = LightRenderMode::Physical;
    EntityID ShotCamera = g_kINVALID_ENTITY;
    string ReflectionTexturePath;
    float ReflectionBlendDistance = 1.0f;
    float ReflectionDxrRoughness = 0.55f;
    // ライティングチャンネル（学マス方式のキャラ / 背景のライト分離）。bit0 = 背景（PBR など）、bit1 = キャラ（ライブトゥーン）
    int LightingChannels = 3;
    // スペキュラだけを弱める倍率（0..1）。ギラつきで絵が硬くなるのを抑える。ディフューズは変わらない。
    float SpecularScale = 1.0f;
    // 平行光源：シャドウマップを描く方向だけを別にする（セルフシャドウの角度をトゥーン陰影の向きと独立に調整）
    bool UseShadowDirection = false;
    XMFLOAT3 ShadowDirection = {0.0f, 1.0f, -1.0f};

    bool IsActiveForCamera(EntityID camera) const
    {
        return IsActive && (ShotCamera == g_kINVALID_ENTITY || ShotCamera == camera);
    }

    LightType Type = LightType::Directional;
};

// シャドウマップを描く方向（平行光源の UseShadowDirection）。照明の向きは Direction のまま。
inline XMFLOAT3 ShadowCastDirection(const LightComponent& light)
{
    return light.Type == LightType::Directional && light.UseShadowDirection ? light.ShadowDirection : light.Direction;
}

// LightIesProfiles[i].w：整数部 = チャンネル（1..3）、小数部 = スペキュラ倍率 * 0.99。0 は従来（両方・1.0）。
inline float PackLightChannelsAndSpecular(const LightComponent& light)
{
    const int channels = (std::max)(1, (std::min)(light.LightingChannels & 3, 3));
    const float specular = (std::max)(0.0f, (std::min)(light.SpecularScale, 1.0f));
    if (channels == 3 && specular >= 0.999f)
    {
        return 0.0f;
    }
    return static_cast<float>(channels) + specular * 0.99f;
}

// Preserve legacy buffer layouts: stage attenuation is encoded in the density sign.
inline XMFLOAT4 PackLightExtra(const LightComponent& light)
{
    const float density =
        light.PhysicallyBased ? (std::max)(light.VolumeDensity, 0.0f) : -1.0f - (std::max)(light.VolumeDensity, 0.0f);
    if (light.Type == LightType::Capsule)
    {
        return {(std::max)(light.CapsuleLength, 0.0f), (std::max)(light.CapsuleRadius, 0.0f), density, 0.0f};
    }
    if (light.Type == LightType::Rect)
    {
        return {(std::max)(light.AreaWidth, 0.01f), (std::max)(light.AreaHeight, 0.01f), density, 0.0f};
    }
    return {cosf(light.InnerAngle * XM_PI / 180.0f), cosf(light.OuterAngle * XM_PI / 180.0f), density,
            static_cast<float>(light.VolumeShape)};
}

inline float LightInfluenceRadius(const LightComponent& light)
{
    return (std::max)(light.Range, 0.01f) +
           (light.Type == LightType::Capsule
                ? (std::max)(light.CapsuleLength, 0.0f) * 0.5f + (std::max)(light.CapsuleRadius, 0.0f)
                : 0.0f);
}

struct SunComponent
{
    XMFLOAT3 Target = {0.0f, 0.0f, 0.0f};
    float VisualRadius = 1.5f;
    bool SyncDirectionalLight = true;
};

template <typename T> struct ComponentStorage
{
    // Dense positions are in [0, g_kMAX_ENTITIES); reserve the largest value for missing entries.
    using SparseIndex = std::conditional_t<(g_kMAX_ENTITIES <= UINT16_MAX), uint16_t, uint32_t>;
    using SparseTable = array<SparseIndex, g_kMAX_ENTITIES>;
    static constexpr SparseIndex kInvalidIndex = numeric_limits<SparseIndex>::max();
    static_assert(g_kMAX_ENTITIES <= kInvalidIndex);

    static constexpr SparseTable MakeInvalidSparseIndices()
    {
        SparseTable indices{};
        indices.fill(kInvalidIndex);
        return indices;
    }

    // 関数内 static のスレッドセーフ初期化ガードを毎回の参照で踏まないよう、inline static メンバーに保持する。
    inline static vector<T> s_DenseData;
    inline static vector<EntityID> s_DenseEntities;
    inline static SparseTable s_SparseIndices = MakeInvalidSparseIndices();

    static vector<T>& DenseData()
    {
        return s_DenseData;
    }

    static vector<EntityID>& DenseEntities()
    {
        return s_DenseEntities;
    }

    static SparseTable& SparseIndices()
    {
        return s_SparseIndices;
    }

    static void CreateEntity(EntityID entity)
    {
        if (entity >= g_kMAX_ENTITIES || s_SparseIndices[entity] != kInvalidIndex)
        {
            return;
        }

        s_DenseEntities.push_back(entity);
        try
        {
            s_DenseData.emplace_back();
        }
        catch (...)
        {
            s_DenseEntities.pop_back();
            throw;
        }
        s_SparseIndices[entity] = static_cast<SparseIndex>(s_DenseData.size() - 1);
    }

    static bool Contains(EntityID entity)
    {
        return entity < g_kMAX_ENTITIES && s_SparseIndices[entity] != kInvalidIndex;
    }

    static T& Get(EntityID entity)
    {
        return s_DenseData[s_SparseIndices[entity]];
    }

    // entity < g_kMAX_ENTITIES が保証されているホットパス向けの 1 回参照ルックアップ。
    static T* TryGetUnchecked(EntityID entity)
    {
        const SparseIndex index = s_SparseIndices[entity];
        if (index == kInvalidIndex)
        {
            return nullptr;
        }
        return &s_DenseData[index];
    }

    static void ClearEntity(EntityID entity)
    {
        if (!Contains(entity))
        {
            return;
        }

        const SparseIndex index = s_SparseIndices[entity];
        const SparseIndex lastIndex = static_cast<SparseIndex>(s_DenseData.size() - 1);
        if (index != lastIndex)
        {
            s_DenseData[index] = move(s_DenseData[lastIndex]);
            const EntityID movedEntity = s_DenseEntities[lastIndex];
            s_DenseEntities[index] = movedEntity;
            s_SparseIndices[movedEntity] = index;
        }
        s_DenseData.pop_back();
        s_DenseEntities.pop_back();
        s_SparseIndices[entity] = kInvalidIndex;
    }

    static void Reset()
    {
        if (s_DenseEntities.size() < g_kMAX_ENTITIES / 8)
        {
            for (EntityID entity : s_DenseEntities)
            {
                s_SparseIndices[entity] = kInvalidIndex;
            }
        }
        else
        {
            s_SparseIndices.fill(kInvalidIndex);
        }
        s_DenseData.clear();
        s_DenseEntities.clear();
    }
};

template <typename T> inline ComponentType ComponentTypeRegistry::GetType()
{
    type_index key(typeid(T));
    auto& typeIds = TypeIds();
    auto it = typeIds.find(key);
    if (it != typeIds.end())
    {
        return ComponentType(it->second);
    }

    auto& nextTypeId = NextTypeId();
    assert(nextTypeId < g_kMAX_COMPONENTS && "Component type limit reached");
    ComponentTypeID id = nextTypeId++;
    typeIds.emplace(key, id);
    ComponentTypeRegistry::CreateCallbacks().push_back(&ComponentStorage<T>::CreateEntity);
    ClearCallbacks().push_back(&ComponentStorage<T>::ClearEntity);
    ComponentTypeRegistry::ResetCallbacks().push_back(&ComponentStorage<T>::Reset);
    return ComponentType(id);
}

template <typename T> struct ComponentTypeTraits
{
    // 型ごとに起動時 1 回だけ登録表を引き、以降はガードなしで直接返す。
    inline static const ComponentType Value = ComponentTypeRegistry::GetType<T>();

    static ComponentType value()
    {
        return Value;
    }
};

inline const ComponentType ComponentType::TRANSFORM = ComponentTypeRegistry::GetType<TransformComponent>();
inline const ComponentType ComponentType::MESH = ComponentTypeRegistry::GetType<MeshComponent>();
inline const ComponentType ComponentType::INPUT_CTRL = ComponentTypeRegistry::GetType<InputComponent>();
inline const ComponentType ComponentType::AABB = ComponentTypeRegistry::GetType<AABBComponent>();
inline const ComponentType ComponentType::OBB = ComponentTypeRegistry::GetType<OBBComponent>();
inline const ComponentType ComponentType::CAMERA = ComponentTypeRegistry::GetType<CameraComponent>();
inline const ComponentType ComponentType::ANIMATION_MODEL = ComponentTypeRegistry::GetType<AnimationModelComponent>();
inline const ComponentType ComponentType::SHADER = ComponentTypeRegistry::GetType<ShaderComponent>();
inline const ComponentType ComponentType::STATIC_MODEL = ComponentTypeRegistry::GetType<StaticModelComponent>();
inline const ComponentType ComponentType::MATERIAL = ComponentTypeRegistry::GetType<MaterialComponent>();
inline const ComponentType ComponentType::PHYSICS = ComponentTypeRegistry::GetType<PhysicsComponent>();
inline const ComponentType ComponentType::POST_PROCESS = ComponentTypeRegistry::GetType<PostProcessComponent>();
inline const ComponentType ComponentType::NAME = ComponentTypeRegistry::GetType<NameComponent>();
inline const ComponentType ComponentType::MOVE = ComponentTypeRegistry::GetType<MoveComponent>();
inline const ComponentType ComponentType::SPRITE = ComponentTypeRegistry::GetType<SpriteComponent>();
inline const ComponentType ComponentType::LIGHT = ComponentTypeRegistry::GetType<LightComponent>();
inline const ComponentType ComponentType::SUN = ComponentTypeRegistry::GetType<SunComponent>();
inline const ComponentType ComponentType::INSTANCING = ComponentTypeRegistry::GetType<InstancingComponent>();
inline const ComponentType ComponentType::LOD = ComponentTypeRegistry::GetType<LODComponent>();
inline const ComponentType ComponentType::TIMELINE = ComponentTypeRegistry::GetType<TimelineComponent>();
inline const ComponentType ComponentType::PROCEDURAL_TERRAIN =
    ComponentTypeRegistry::GetType<ProceduralTerrainComponent>();
inline const ComponentType ComponentType::PROCEDURAL_MOTION =
    ComponentTypeRegistry::GetType<ProceduralMotionComponent>();
inline const ComponentType ComponentType::NIAGARA = ComponentTypeRegistry::GetType<NiagaraComponent>();
inline const ComponentType ComponentType::SCRIPT = ComponentTypeRegistry::GetType<ScriptComponent>();

class ComponentManager
{
  private:
    friend class Registry;

  public:
    static void Init();
    static void Uninit();
    static void ClearEntity(EntityID entity);

    template <typename T> static T& GetComponent(EntityID entity)
    {
        if (entity >= g_kMAX_ENTITIES)
        {
            ReportMissingComponentError(entity, "Invalid Entity");
            assert(false && "GetComponent called on invalid entity id");
            abort();
        }

        if (!Registry::HasComponent(entity, ComponentTypeTraits<T>::value()))
        {
            ReportMissingComponentError(entity, typeid(T).name());
            assert(false && "GetComponent called for a missing component");
            abort();
        }

        if constexpr (is_same_v<T, MeshComponent> || is_same_v<T, StaticModelComponent> ||
                      is_same_v<T, AnimationModelComponent> || is_same_v<T, MaterialComponent> ||
                      is_same_v<T, SpriteComponent> || is_same_v<T, AABBComponent> || is_same_v<T, LODComponent> ||
                      is_same_v<T, InstancingComponent> || is_same_v<T, ShaderComponent> ||
                      is_same_v<T, NameComponent> || is_same_v<T, ProceduralMotionComponent>)
        {
            GpuSceneChanges::Notify(entity);
        }
        return ComponentStorage<T>::Get(entity);
    }

    template <typename T> static T& GetComponentUnchecked(EntityID entity)
    {
        assert(entity < g_kMAX_ENTITIES && Registry::IsAlive(entity));
        assert(ComponentStorage<T>::Contains(entity));
        return ComponentStorage<T>::Get(entity);
    }

    template <typename T> static const vector<T>& GetDenseComponents()
    {
        return ComponentStorage<T>::DenseData();
    }

    template <typename T> static const vector<EntityID>& GetDenseEntities()
    {
        return ComponentStorage<T>::DenseEntities();
    }

    template <typename T, typename Function> static void ForEachComponent(Function&& function)
    {
        auto& data = ComponentStorage<T>::DenseData();
        const auto& entities = ComponentStorage<T>::DenseEntities();
        const size_t count = data.size();
        for (size_t i = 0; i < count; ++i)
        {
            function(entities[i], data[i]);
        }
    }

    template <typename Primary, typename... Required, typename Function> static void ForEach(Function&& function)
    {
        auto& primaryData = ComponentStorage<Primary>::s_DenseData;
        const auto& entities = ComponentStorage<Primary>::s_DenseEntities;
        const size_t count = primaryData.size();
        for (size_t i = 0; i < count; ++i)
        {
            const EntityID entity = entities[i];
            if constexpr (sizeof...(Required) == 0)
            {
                function(entity, primaryData[i]);
            }
            else
            {
                const tuple<Required*...> requiredPtrs = {ComponentStorage<Required>::TryGetUnchecked(entity)...};
                const bool hasAllRequired = ((get<Required*>(requiredPtrs) != nullptr) && ...);
                if (hasAllRequired)
                {
                    function(entity, primaryData[i], *get<Required*>(requiredPtrs)...);
                }
            }
        }
    }

    static void ReportMissingComponentError(EntityID entity, const char* componentName);

    template <typename T> static bool HasComponent(EntityID entity)
    {
        return Registry::HasComponent(entity, ComponentTypeTraits<T>::value());
    }

    static bool HasComponent(EntityID entity, ComponentType type);

    template <typename... ComponentTypes> static void AddComponent(EntityID entity, ComponentTypes... types)
    {
        Registry::AddComponent(entity, types...);
    }

    template <typename... ComponentTypes> static void RemoveComponent(EntityID entity, ComponentTypes... types)
    {
        Registry::RemoveComponent(entity, types...);
    }
};





