#pragma once
#include <array>
#include <cstdint>
#include <filesystem>
#include <string>

using AssetHandle = uint64_t;
enum class AssetType : uint32_t
{
    Unknown,
    Material,
    Texture,
    Mesh,
    Noise,
    Niagara,
    Prefab
};

struct AssetDragPayload
{
    AssetHandle Handle = 0;
    AssetType Type = AssetType::Unknown;
};

inline constexpr char AssetPayloadType[] = "ASSET_HANDLE";
std::string FormatAssetHandle(AssetHandle handle);
AssetHandle GenerateAssetHandle();
AssetHandle ParseAssetHandle(const std::string& text);
AssetHandle ParseAssetHandle(const char* first, const char* last);
bool SceneHasMaterialAssets();

enum class MaterialSurface : uint32_t
{
    Opaque,
    Masked,
    Transparent
};
enum class MaterialShadowMode : uint32_t
{
    None,
    Opaque,
    AlphaTest,
    Transmittance,
    Auto
};
enum class MaterialCull : uint32_t
{
    Back,
    None,
    Front
};
enum class MaterialTextureSlot : uint32_t
{
    BaseColor,
    Normal,
    MetallicRoughness,
    AO,
    Emissive,
    Height,
    Count
};

struct MaterialAssetData
{
    // 0 = PBR, 1 = Toon, 2 = LiveToon Hair, 3 = LiveToon Cloth, 4 = LiveToon Skin.
    uint32_t ToonShading = 0;
    float ToonShadowThreshold = 0.44f;
    float ToonShadowSoftness = 0.045f;
    float ToonShadowStrength = 1.0f;
    std::array<float, 4> BaseColor{1, 1, 1, 1};
    float Metallic = 0.0f;
    float Roughness = 0.5f;
    float NormalScale = 1.0f;
    float AOStrength = 1.0f;
    std::array<float, 3> EmissiveColor{0, 0, 0};
    float EmissiveIntensity = 0.0f;
    float ParallaxDepth = 0.0f; // UV units; zero disables POM.
    float ParallaxSteps = 32.0f;
    AssetHandle DisplacementMap = 0;
    float DisplacementScale = 0;
    std::array<float, 2> DisplacementScroll{};
    std::array<AssetHandle, static_cast<size_t>(MaterialTextureSlot::Count)> Textures{};
    MaterialSurface Surface = MaterialSurface::Opaque;
    MaterialCull Cull = MaterialCull::Back;
    bool DepthWrite = true;
    float AlphaCutoff = 0.5f;
    MaterialShadowMode ShadowMode = MaterialShadowMode::Auto;
    float ShadowCutoff = 0.5f;
    float IOR = 1.5f;
    float Transmission = 0.0f;
    float TransmissionRoughness = 0.02f;
    float Thickness = 0.1f;
    std::array<float, 3> AbsorptionCoefficient{0, 0, 0};
    // 拡張シェーディングモデル: 0 標準、1 クリアコート、2 布の光沢、3 肌、4 髪、5 異方性。
    // 薄膜は GBuffer の残り 2 モデルを使用し、ShadingStrength に膜厚 / 775 nm を格納する。
    static constexpr uint32_t ThinFilmLowIor = 6;  // n = 1.33
    static constexpr uint32_t ThinFilmHighIor = 7; // n = 2.00
    static constexpr uint32_t MaxShadingModel = ThinFilmHighIor;
    uint32_t ShadingModel = 0;
    float ShadingStrength = 1.0f;
    bool operator==(const MaterialAssetData&) const = default;
};

class MaterialSerializer
{
  public:
    static bool Validate(const MaterialAssetData& material, std::string& error);
    static bool Load(const std::filesystem::path& path, MaterialAssetData& material, std::string& error);
    static bool Save(const std::filesystem::path& path, const MaterialAssetData& material, std::string& error);
};

// 同じディレクトリ内でファイルをアトミックに置換する。書き込み失敗時は置換先を保持する。
bool WriteAssetFile(const std::filesystem::path& path, const std::string& contents, std::string& error);
