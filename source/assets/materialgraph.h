#pragma once
#include "materialasset.h"
#include <array>
#include <filesystem>
#include <cstdint>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

enum class MaterialGraphType
{
    Scalar = 1,
    Vector2 = 2,
    Vector3 = 3,
    Vector4 = 4,
    Numeric = 0,
    Shading = 5,
    TextureObject = 6,
    MaterialAttributes = 7
};
enum class MaterialNodeKind
{
    Constant,
    ScalarParameter,
    VectorParameter,
    ColorParameter,
    TextureSample,
    Add,
    Subtract,
    Multiply,
    Divide,
    Lerp,
    Clamp,
    Smoothstep,
    Normalize,
    Dot,
    Fresnel,
    UV,
    WorldPosition,
    WorldNormal,
    CameraVector,
    Time,
    Output,
    Group,
    // ---- 以下は UE のマテリアルノードに合わせて追加（シリアライズは名前で行うので末尾に追加する）
    Constant2Vector,
    Constant3Vector,
    Constant4Vector,
    TextureCoordinate,
    Panner,
    Rotator,
    // 単項演算（Abs〜DDY は連続していること）
    Abs,
    Ceil,
    Floor,
    Frac,
    Round,
    Truncate,
    Sign,
    OneMinus,
    Saturate,
    SquareRoot,
    Sine,
    Cosine,
    Tangent,
    Arcsine,
    Arccosine,
    Arctangent,
    Exponential,
    Logarithm2,
    DDX,
    DDY,
    // 二項演算（Power〜Arctangent2 は連続していること）
    Power,
    Min,
    Max,
    Fmod,
    Step,
    Arctangent2,
    ConstantBiasScale,
    CrossProduct,
    Distance,
    Length,
    AppendVector,
    ComponentMask,
    ReflectionVector,
    Desaturation,
    If,
    SphereMask,
    CheapContrast,
    Noise,
    Reroute,
    // ---- 2026-11 追加（UE のマテリアルノード / マテリアル関数）。シリアライズは名前なので末尾に追加する
    StaticSwitch,
    Pi,
    RemapValueRange,
    Posterize,
    HueShift,
    Blend,
    LinearGradient,
    RadialGradient,
    Voronoi,
    NormalFromHeight,
    BlendAngleCorrectedNormals,
    FlattenNormal,
    BumpOffset,
    RotateAboutAxis,
    BlackBody,
    // ---- プロシージャルスタジオのノイズ（ProcStudio::FractalNoise / TextureNoise::Noise と同じ計算）
    ProceduralNoise, // 単体ノイズ（フラクタルなし）。Value = {基底, シード, タイル, 0}
    FractalNoise,    // フラクタルノイズ。Value = {基底, フラクタル種別, シード, タイル}
    NoiseCombine,    // 2 つのノイズの合成。Value = {合成モード, 0..1 に収める, 0, 0}
    NoiseLayers,     // 最大 4 層の重み付き平均（スタジオの Composite と同じ）
    // ---- テクスチャ（色画像 → 高さ / 法線。プロシージャルスタジオの「画像から高さ・法線」と同じ式）
    ConvertToNormalHeight, // 旧（1 ノードで切り替え）。読み込み互換のためだけに残す（追加メニューには出さない）
    ConvertToHeight,       // 色画像 → 高さ（Scalar）。Value = {0, チャンネル, 反転, 0}
    ConvertToNormal,       // 色画像 → 接空間法線（Vector3）。Value = {1, チャンネル, 反転, Sobel}
    BreakVector,           // ベクトルを X / Y / Z / W に分ける（UE の BreakOutFloat4Components）。出力は常に分割
    ConvertToTexture,      // 入力（ノイズなど）をテクスチャに焼いて使う。Value = {サンプラー, 解像度, 0, 0}
                           // Texture が空のあいだは入力をそのまま通す
    // ---- ソリッドテクスチャ（プロシージャルスタジオの立体テクスチャ。3D 座標で評価する）
    SolidTexture,    // 色（Vector3）。Value = {種類, 基底, フラクタル, シード}
    SolidPattern,    // 値 0〜1（Scalar）。Value = {種類, 基底, フラクタル, シード}
    SolidCoordinate, // 立体テクスチャ用の 0〜1 座標（Vector3）= (Position * 0.5 + 0.5) * Scale + Offset
    ThreeColorRamp,  // 値 → A / B / C の 3 色ランプ（スタジオの配色と同じ）
    // 普通のテクスチャ / ノイズ（2D）からソリッドテクスチャ（3D）を作る。Texture = 元画像（ドロップ / Value から作成）
    // Value = {方式（MaterialSolidConvertMethod）, サンプラー（Color / Linear）, シード, グレースケール}
    ConvertToSolid,
    // ---- マテリアルシェーディング用の便利ノード（2026-11）
    LocalPosition,    // 表面の点のローカル（オブジェクト）空間の位置（UE の Local Position）。旧名 Object Position
    VertexColor,      // 頂点カラー（RGBA）
    CameraDistance,   // カメラからの距離（ワールド単位）
    SlopeMask,        // 面の向き（法線と Up の角度）のマスク。雪・苔・砂の積もり
    HeightLerp,       // 高さで 2 つを混ぜる（UE の HeightLerp）
    ColorAdjust,      // 明るさ / コントラスト / 彩度
    TriplanarTexture, // テクスチャを 3 方向から投影（UV 不要、継ぎ目なし）。Value = {サンプラー, 0, 0, 0}
    // ---- オブジェクト / カメラの情報（UE の Object / Coordinates ノード）
    ObjectPosition,    // オブジェクト原点のワールド座標（オブジェクトごとに 1 つ）
    ObjectScale,       // ワールドでのスケール（XYZ）
    ObjectOrientation, // オブジェクトのローカル +Y（上）方向（ワールド）
    ObjectRadius,      // 範囲の半径（ワールド）
    ObjectBounds,      // ローカルの範囲。Value[0] = 出力：0 大きさ / 1 中心 / 2 最小 / 3 最大
    BoundingBoxUVW,    // 範囲内の 0〜1 座標（ローカル。UE の BoundingBoxBased_0-1_UVW）
    PerInstanceRandom, // オブジェクトごとに固定の 0〜1 の乱数
    TransformVector,   // 方向の変換。Value[0] = 0 ローカル→ワールド / 1 ワールド→ローカル / 2 ワールド→ビュー / 3
                       // ビュー→ワールド
    TransformPosition, // 位置の変換。Value[0] = 0 ローカル→ワールド / 1 ワールド→ローカル
    CameraPosition,    // カメラのワールド座標
    PixelDepth,        // カメラからの奥行き（ビュー空間の Z）
    ScreenPosition,    // 画面上の 0〜1 座標
    DitherOpacity,     // ディザ（4x4）で不透明度を 0 / 1 にする（Masked のフェード）
    DistanceFade,      // カメラ距離で 0（Start）→ 1（End）
    HeightGradient,    // 高さで 0（Start）→ 1（End）。Value[0] = 0 ワールド Y / 1 ローカル Y / 2 範囲内 0〜1
    Vector2Parameter,
    // 既存の保存番号は変えず、拡張は末尾に追加する。
    Logarithm10,
    Exponential2,
    InverseLerp,
    ReflectVector,
    RenderSoftBand,
    RenderRadialPulse,
    RenderFlowUV,
    ToonShading,
    LiveToonShading,
    FlipbookUV,
    DissolveEdge,
    PingPong,
    AtlasFrameBlend,
    DeriveNormalZ,
    DepthFade,
    TwoSidedSign,
    AntialiasedTextureMask,
    LiveToonFaceShadow,
    LiveToonHairHighlight,
    ParallaxOcclusionMapping,
    DisplacementMapping,
    ParticleAttribute,
    CustomHLSL,
    TextureObject,
    TerrainErosion,
    TerrainCliff,
    TerrainTemperature,
    TerrainMoisture,
    TerrainBiome,
    TerrainBiomeColor,
    CaveTunnel,
    CaveChamber,
    CaveRockDetail,
    CaveUnion,
    ProceduralUVWarp,
    ProceduralCellEdges,
    ProceduralRockStrata,
    TilingAndOffset,
    Luminance,
    PackORM,
    WorldHeight,
    HeightColorRamp,
    HeightBandMask,
    WorldBoxMask,
    WorldChecker,
    LoopPhase,
    SinePulse,
    SteppedTime,
    Levels,
    ColorMask,
    NormalStrength,
    UnpackORM,
    FlowMap,
    NamedRerouteDeclaration,
    NamedRerouteUsage,
    FunctionCall,
    FunctionInput,
    FunctionOutput,
    // ---- 2026-11 QoL
    Swizzle, // 成分の並べ替え（.zyx / .xxy など）。Value[i] = 出力 i の元成分（0〜3）、-1 = なし（出力はそこまで）
    MatterProperties, // Temperature [K], iron oxide mass fraction in solids, liquid fraction, liquid water fraction.
    // ---- ポストプロセス（UE の Material Domain = Post Process 用ノード）
    SceneTexture,   // 画面のテクスチャ（UE の SceneTexture）。Value[0] = MaterialSceneTextureId
    ViewSize,       // 描画解像度（ピクセル）
    SceneTexelSize, // 1 ピクセルの UV 幅（1 / ViewSize）
    MoteTerrain,
    MoteStone
};

// マテリアルの用途（UE の Material Domain）
enum class MaterialGraphDomain : int
{
    Surface = 0,     // メッシュの表面
    PostProcess = 1, // 画面全体のポストプロセス（Material Output の Emissive Color が最終色）
    Field = 2,
    Count
};

// ポストプロセスを挿入する位置（UE の Blendable Location）
enum class MaterialBlendableLocation : int
{
    BeforeTonemapping = 0, // 線形 HDR のシーンを受け取り、出力をエンジンがトーンマップする
    AfterTonemapping = 1,  // トーンマップ済みの色を受け取り、出力をそのまま表示する
    Count
};

// Scene Texture ノードの種類（node.Value[0]。UE の SceneTextureId）
enum class MaterialSceneTextureId : int
{
    PostProcessInput0 = 0, // 直前までのシーンの色（レンズ効果が有効なら色収差込み）
    SceneColor = 1,        // シーンの色（色収差なし）
    PostProcessInput1 = 2, // ブルームのバッファ（無ければシーンの色）
    Count
};

// ポストプロセス専用ノードか（Surface ドメインでは画面のテクスチャを読めないため、プレビュー用の値になる）
inline bool IsPostProcessNode(MaterialNodeKind kind)
{
    return kind == MaterialNodeKind::SceneTexture || kind == MaterialNodeKind::ViewSize ||
           kind == MaterialNodeKind::SceneTexelSize;
}

// Convert To Solid の方式（node.Value[0]）
enum class MaterialSolidConvertMethod : int
{
    Stochastic =
        0, // 3 方向投影 + ヘックス タイル（タイルごとにランダムな位置 / 回転で混ぜる）：繰り返し・縞が出ない（既定）
    Triplanar = 1, // 3 方向（YZ / XZ / XY）から投影し、法線で混ぜる（元画像の見た目を保つ。拡大すると繰り返す）
    Volume = 2,    // スタジオの「画像からボリューム」と同じ（互換用。拡大すると繰り返し、面によって縞が出る）
    Count
};
// 旧ファイル（solidMethods < 2）の値 0 は Volume だったが、繰り返しの問題があるため Stochastic として読む

// ソリッドテクスチャの種類（node.Value[0]）。スタジオの IsSolidCapable と同じ 6 種
enum class MaterialSolidKind : int
{
    FractalNoise = 0,
    Marble,
    Wood,
    Granite,
    Voronoi,
    Cloud,
    Count
};

// ノードがテクスチャ（node.Texture）を持つ / 読むか
inline bool IsConvertTextureNode(MaterialNodeKind kind);

inline bool UsesNodeTexture(MaterialNodeKind kind)
{
    return kind == MaterialNodeKind::TextureObject || kind == MaterialNodeKind::TextureSample || kind == MaterialNodeKind::ConvertToTexture ||
           kind == MaterialNodeKind::ConvertToSolid || kind == MaterialNodeKind::TriplanarTexture ||
           kind == MaterialNodeKind::FlowMap ||
           kind == MaterialNodeKind::ParallaxOcclusionMapping || kind == MaterialNodeKind::DisplacementMapping ||
           IsConvertTextureNode(kind);
}

// Convert ノードか（新旧どちらも）
inline bool IsConvertTextureNode(MaterialNodeKind kind)
{
    return kind == MaterialNodeKind::ConvertToNormalHeight || kind == MaterialNodeKind::ConvertToHeight ||
           kind == MaterialNodeKind::ConvertToNormal;
}

// Convert To Normal / Height の出力（node.Value[0]）
enum class MaterialConvertOutput : int
{
    Height = 0, // Scalar（POM の Height へ）
    Normal = 1  // Vector3 接空間法線（Normal へ）
};

// Noise Combine の合成モード（node.Value[0]）
enum class MaterialNoiseCombineMode : int
{
    Mix,
    Add,
    Subtract,
    Multiply,
    Screen,
    Overlay,
    Min,
    Max,
    Difference,
    HeightBlend,
    Count
};

// マテリアルモード（UE の Blend Mode + 屈折に相当）。Material Output の接続できるピンが変わる
enum class MaterialGraphMode : int
{
    Opaque = 0,
    Masked = 1,
    Translucent = 2,
    Glass = 3, // Translucent + 屈折 / 透過 / 吸収
    Count
};

// Material Output の入力ピン（順番はシリアライズ済みグラフのピン順なので変更しない。追加は末尾）
enum class MaterialOutputPin : size_t
{
    BaseColor,
    Metallic,
    Roughness,
    Normal,
    Emissive,
    Opacity,
    OpacityMask,
    AO,
    Height,          // POM の高さ（白 = 元の面、黒 = 最深部）
    NormalIntensity, // 法線マップの強さ（NormalScale）
    ParallaxDepth,   // POM の深さ（UV 単位）
    ParallaxSteps,   // POM の最大ステップ数
    IOR,
    Transmission,
    TransmissionRoughness,
    Thickness,
    Absorption,
    ShadingStrength,
    Shading,
    POM,
    Displacement,
    DisplacementScale,
    DisplacementScroll,
    CaveVoid,
    Density,
    SignedDistance,
    MaterialId,
    FieldGradient,
    Count
};

// Texture Sample のサンプラー種別（UE の Sampler Type）。node.Value[0] に入れる
enum class MaterialSamplerType : int
{
    Color = 0,  // sRGB → 線形
    Normal = 1, // 格納値 * 2 - 1（BC5 の Z 再構成込み）
    Linear = 2  // 格納値そのまま（Masks / Linear Color）
};

// Blend ノードのモード（node.Value[0]）
enum class MaterialBlendMode : int
{
    Normal,
    Multiply,
    Screen,
    Overlay,
    SoftLight,
    HardLight,
    ColorDodge,
    ColorBurn,
    LinearDodge,
    LinearBurn,
    Difference,
    Darken,
    Lighten,
    Subtract,
    Count
};

// グラフ全体の設定（UE のマテリアルの Details に相当）。-1 / 負値は「マテリアルアセットの設定を使う」
struct MaterialGraphSettings
{
    int Mode = -1;             // MaterialGraphMode（-1 = 旧グラフ：すべてのピンを使える）
    int Surface = -1;          // 0 Opaque / 1 Masked / 2 Transparent
    int Cull = -1;             // 0 Back / 1 None（両面）/ 2 Front
    int ShadingModel = -1;     // 0 標準 / 1 クリアコート / 2 布 / 3 肌 / 4 髪 / 5 異方性 / 6・7 薄膜
    int ShadowMode = -1;       // 0 None / 1 Opaque / 2 AlphaTest / 3 Transmittance / 4 Auto
    float AlphaCutoff = -1.0f; // Opacity Mask Clip Value（負値 = UE 既定 0.3333）
    int BakeResolution = 512;  // ピクセルごとの式をテクスチャへ焼くときの解像度
    float BakeTime = 0.0f;     // Time ノードを焼くときの時刻（秒）
    bool AutoBake = true;      // グラフ変更後に自動でテクスチャを焼き直す
    // ライブ更新：Time を使う式を、実行中に焼いたテクスチャへ連続で書き込む（マテリアルが動く）
    bool LiveUpdate = true;
    int LiveResolution = 256; // ライブ更新の解像度（ベイク解像度とは別。CPU 負荷とのトレードオフ）
    float LiveRate = 30.0f;   // 1 秒あたりの更新回数（上限）
    // 描画時評価（GPU）：グラフを GPU プログラムにして、エンジンのシェーダーが画素ごとに 3D 位置で評価する。
    // ソリッドテクスチャ / ノイズが UV に依存せず継ぎ目なく貼られる。対応外のノードがあるとベイクに戻る
    bool RuntimeEvaluation = true;
    // 超解像のリアルタイム計算：ピクセルがベイクした高さマップのテクセルより細かくなる帯域で、Displacement に繋いだ式を
    // ピクセルごとに評価して法線を作る（合成の細部の代わりに本物の起伏）。静的な式が接続されていれば常時有効
    bool RealtimeDetail = true;
    int SolidSpace = 0; // ソリッドテクスチャ / ノイズの既定の座標：0 オブジェクト空間 / 1 ワールド空間
    // ---- ポストプロセス（UE の Material Domain / Blendable Location）
    int Domain = 0;            // MaterialGraphDomain
    int BlendableLocation = 0; // MaterialBlendableLocation（Domain = PostProcess のときだけ使う）
    // エンジンのレンズ効果（ビネット / フィルムグレイン / PostProcessInput0 の色収差）を掛けるか
    bool PostLensEffects = true;
    bool IsField() const { return Domain == static_cast<int>(MaterialGraphDomain::Field); }

    bool IsPostProcess() const
    {
        return Domain == static_cast<int>(MaterialGraphDomain::PostProcess);
    }
    bool operator==(const MaterialGraphSettings&) const = default;
};

struct MaterialGraphInput
{
    const char* Name;
    MaterialGraphType Type;
    std::array<float, 4> Default{};
};

struct MaterialNodeDefinition
{
    MaterialNodeKind Kind;
    const char* Name;
    MaterialGraphType OutputType;
    std::vector<MaterialGraphInput> Inputs;
};

struct MaterialCustomOutput
{
    std::string Name;
    MaterialGraphType Type = MaterialGraphType::Scalar;
};

struct MaterialCustomDefine
{
    std::string Name;
    std::string Value;
};

struct MaterialCustomHlsl
{
    std::string Code = "return 0;";
    MaterialGraphType OutputType = MaterialGraphType::Scalar;
    std::vector<std::string> Inputs;
    std::vector<MaterialCustomOutput> Outputs;
    std::vector<MaterialCustomDefine> Defines;
    std::vector<std::string> Includes;
    bool PixelDiscard = false;
};

struct MaterialFunctionPort
{
    std::string Name;
    MaterialGraphType Type = MaterialGraphType::Scalar;
};

struct MaterialGraphNode
{
    uint64_t Id = 0;
    MaterialNodeKind Kind = MaterialNodeKind::Constant;
    std::string Name;
    std::array<float, 4> Value{};
    AssetHandle Texture = 0;
    std::vector<uint64_t> InputPins;
    uint64_t OutputPin = 0;
    MaterialCustomHlsl Custom;
    uint64_t Reference = 0; // Named Reroute の宣言、または Material Function の定義
    MaterialGraphType PortType = MaterialGraphType::Scalar;
    std::vector<MaterialFunctionPort> FunctionInputs;
    std::vector<MaterialFunctionPort> FunctionOutputs;
    std::array<float, 2> Position{};
    std::array<float, 2> GroupSize{400.0f, 250.0f};
    float Width = 0.0f;  // ノード本体の幅（0 = 既定）。右端 / 右下のグリップで変更する
    float Height = 0.0f; // ノード本体の高さ（0 = 内容に合わせる）。下端 / 右下のグリップで変更する
    std::string Comment; // ノードの上に表示するコメント（UE のノードコメント）
    // バイパス：入力 0 をそのまま出力へ通す（ノードを一時的に無効化。グラフと一緒に保存）
    bool Bypassed = false;
    // ノードのプレビューを閉じているか（グラフと一緒に保存。開き直しても閉じたまま。手動で開くまで閉じる）
    bool PreviewCollapsed = false;
    // 出力ピンの分割（UE の Split Struct Pin）。空 = 分割なし。要素 = X / Y / Z / W の出力ピン
    // 分割中は OutputPin（まとめた出力）は表示されず、接続もできない。
    // CustomHLSL は追加出力にこのピン ID 配列を使い、メイン出力も表示する。
    std::vector<uint64_t> SplitPins;
    // 未接続の入力ピンの値（UE と同じく、ピンの横のボックスで編集する）。添字 = 入力ピン。NaN = 定義の既定値
    std::vector<float> PinValues;
    // 未接続のベクトル入力ピンの直値（Material Output の Base Color / Normal / Emissive / Absorption）。
    // 添字 = 入力ピン。[0] が NaN = 未設定（定義の既定値 / マテリアルアセットの値を使う）
    std::vector<std::array<float, 4>> PinVectors;

    // pin がこのノードの出力（まとめた出力 / 分割した成分）か
    bool OwnsOutput(uint64_t pin) const
    {
        if (pin == 0)
        {
            return false;
        }
        if (pin == OutputPin)
        {
            return true;
        }
        for (const auto split : SplitPins)
        {
            if (split == pin)
            {
                return true;
            }
        }
        return false;
    }
};

// マテリアルインスタンスのパラメーター上書き（パラメーター名で親のノードに当てる）
struct MaterialParameterOverride
{
    std::string Name;
    std::array<float, 4> Value{};
    AssetHandle Texture = 0;
    bool HasTexture = false;
};

// グラフの診断（ノード上に表示する警告 / エラー）
struct MaterialGraphDiagnostic
{
    uint64_t Node = 0;
    bool Error = false; // false = 警告
    std::string Message;
};

// ノードの負荷の目安（シェーダー命令数とテクスチャサンプル数の推定）
struct MaterialNodeCost
{
    int Instructions = 0;
    int Samples = 0;
};

struct MaterialGraphLink
{
    uint64_t Id = 0;
    uint64_t SourcePin = 0;
    uint64_t TargetPin = 0;
};

// 描画前に一度構築する接続・型の索引。PinOwner は元の Nodes の要素を指す。
// グラフの変更 / Undo / 読み直しを越えて使わない（ドキュメント自体には保持しない）。
struct MaterialGraphPinIndex
{
    std::unordered_map<uint64_t, const MaterialGraphNode*> PinOwner;
    std::unordered_map<uint64_t, uint64_t> InputSource;
    std::unordered_map<uint64_t, MaterialGraphType> PinTypes;

    MaterialGraphType PinType(uint64_t pin, MaterialGraphType fallback = MaterialGraphType::Numeric) const
    {
        const auto found = PinTypes.find(pin);
        return found == PinTypes.end() ? fallback : found->second;
    }
};

// This is the material document, independent of ImGui/node-editor and GPU resources.
// The UI keeps undo snapshots of this value; shader jobs consume immutable copies.
namespace Json { class Value; }

class MaterialGraph
{
  public:
    std::vector<MaterialGraphNode> Nodes;
    std::vector<MaterialGraphLink> Links;
    std::vector<MaterialGraph> Functions;
    uint64_t FunctionId = 0;
    std::string FunctionName;
    MaterialGraphSettings Settings;
    uint64_t Revision = 0;
    uint64_t ParameterRevision = 0;
    // 関数ライブラリ（*.mfunc）から取り込んだ関数の元ファイル（関数グラフのみ。空 = ローカル）
    std::string FunctionSource;
    // マテリアルインスタンス：親マテリアル（0 = 通常のマテリアル）と上書き。
    // Nodes / Links は「親のグラフ + 上書き」を展開した結果（そのままベイク / 描画に使える）
    AssetHandle InstanceParent = 0;
    std::vector<MaterialParameterOverride> InstanceOverrides;

    static std::span<const MaterialNodeDefinition> Definitions();
    static const MaterialNodeDefinition& Definition(MaterialNodeKind kind);
    static MaterialGraph FromMaterial(const MaterialAssetData& material);
    // マテリアルアセットの値からマテリアルモードを決める（Transmission > 0 = Glass）
    static MaterialGraphMode ModeFromMaterial(const MaterialAssetData& material);
    // ---- 入力ピン横の数値ボックス（UE と同じ）
    // Scalar / Numeric で、UV / Time / 位置などの特別な既定値が無いピンだけ
    static bool IsPinValueEditable(MaterialNodeKind kind, size_t input);
    // 未接続の入力ピンの値（ボックスで設定した値、無ければ定義の既定値）
    static std::array<float, 4> UnconnectedInputValue(const MaterialGraphNode& node, size_t input);
    static bool HasPinValue(const MaterialGraphNode& node, size_t input);
    // ---- ベクトルの直値（Material Output の色 / 法線ピン）
    static bool IsPinVectorEditable(MaterialNodeKind kind, size_t input);
    static bool HasPinVector(const MaterialGraphNode& node, size_t input);
    // 直値を消す（スカラー / ベクトルとも）。消したら true
    static bool ClearPinOverride(MaterialGraphNode& node, size_t input);
    // Material Output のピンが「未接続だが直値が入っている」か（マテリアルモードで使えないピンは false）
    bool HasOutputDirectValue(const MaterialGraphNode& output, size_t input) const;
    // ---- 定数ノード（Constant / Constant2〜4Vector）の成分ピン
    // 成分ごとに入力ピンを持ち、未接続の成分はノード上の値（node.Value[i]）、接続した成分は入力の値を使う
    static bool IsComponentConstant(MaterialNodeKind kind);
    // 成分ピンのどれかが接続されているか（false = 従来どおりの定数 / パラメーターとして扱う）
    bool HasConnectedComponent(const MaterialGraphNode& node) const;
    // ---- 出力ピンの分割（UE の Split Struct Pin / Recombine）
    // 出力ピンの成分番号：-1 = まとめた出力、0〜3 = X / Y / Z / W
    int OutputComponent(uint64_t pin) const;
    // 出力ピンの型（成分ピンは Scalar）
    MaterialGraphType PinOutputType(uint64_t pin) const;
    bool CanSplitOutput(uint64_t node) const;
    // 分割する（まとめた出力の接続は外れる）。成分数は今の出力の型から決まる
    // forcedCount > 0：成分数を指定して分割する（コピー＆ペーストで、接続前の型に関係なく同じ分割を作る）
    bool SplitOutput(uint64_t node, std::string& error, int forcedCount = 0);
    // 統合する（成分ピンの接続は外れる）。Break Vector は常に分割なので統合できない
    bool RecombineOutput(uint64_t node);
    // マテリアルモード / シェーディングモデルで Material Output のピンが使えるか（UE の灰色ピン）
    static bool IsOutputPinActive(MaterialOutputPin pin, const MaterialGraphSettings& settings);
    bool IsOutputPinActive(size_t index) const;
    // 使えない理由（ツールチップ用）。使えるなら nullptr
    static const char* OutputPinInactiveReason(MaterialOutputPin pin, const MaterialGraphSettings& settings);
    // マテリアルモードを設定する（Blend Mode も合わせる）
    void SetMode(MaterialGraphMode mode);
    uint64_t AddNode(MaterialNodeKind kind, float x, float y);
    uint64_t AddFunctionCall(uint64_t function, float x, float y);
    uint64_t AddNamedRerouteUsage(uint64_t declaration, float x, float y);
    uint64_t ImportFunction(const MaterialGraph& body);
    MaterialGraph* FindFunction(uint64_t id);
    const MaterialGraph* FindFunction(uint64_t id) const;
    void RefreshFunctionPorts(uint64_t id);
    uint64_t CollapseFunction(std::span<const uint64_t> selection, const std::string& name, std::string& error);
    // ---- Material Function の管理（2026-11 完成）
    // 空の関数を作る（Input 1 つ / Output 1 つのパススルー）。戻り値 = 関数 ID
    uint64_t CreateFunction(const std::string& name);
    // 関数を複製する（呼び出しはそのまま）。戻り値 = 新しい関数 ID
    uint64_t DuplicateFunction(uint64_t id);
    // 関数定義を削除する。呼び出しノードも一緒に削除する
    bool RemoveFunction(uint64_t id);
    // 関数名を変更する（呼び出しノードの表示名も更新）
    bool RenameFunction(uint64_t id, const std::string& name);
    // 呼び出しノードの数
    size_t FunctionUseCount(uint64_t id) const;
    // 呼び出しノードを、関数の中身に置き換える（インライン展開）
    bool InlineFunctionCall(uint64_t call, std::string& error);
    // 呼び出しノードだけを別の関数定義（複製）に切り替える（この呼び出しだけを編集したいとき）
    uint64_t MakeFunctionCallUnique(uint64_t call);
    // 関数をファイル（*.mfunc）へ書き出す / 読み込んで取り込む（マテリアル間で再利用）
    bool ExportFunction(uint64_t id, const std::filesystem::path& path, std::string& error) const;
    uint64_t ImportFunctionFile(const std::filesystem::path& path, std::string& error);
    // ---- 関数グラフ内の Function Input / Output（関数グラフでのみ有効）
    uint64_t AddFunctionPort(MaterialNodeKind kind, float x, float y);
    bool RemoveFunctionPort(uint64_t node, std::string& error);
    bool SetFunctionPortType(uint64_t node, MaterialGraphType type);
    // 並び順（= 呼び出しノードのピン順）を 1 つ上 / 下へ
    bool MoveFunctionPort(uint64_t node, int direction);
    // ライブラリの最新の *.mfunc で関数の中身を置き換える（呼び出しは保つ）
    bool ReloadFunctionFromFile(uint64_t id, const std::filesystem::path& path, std::string& error);
    // ---- 編集の便利機能（2026-11 QoL）
    // 入力ピンの今の値でパラメーターノードを作って繋ぐ（UE の Promote to Parameter）。戻り値 = パラメーター ID
    uint64_t PromoteInputToParameter(uint64_t node, size_t input, const std::string& name);
    // ノードを別の種類に置き換える（繋がる入出力は保つ）。戻り値 = 新しいノード ID
    uint64_t ReplaceNode(uint64_t node, MaterialNodeKind kind);
    // 未接続のノードを線の間に挿入する（source → node → target）
    bool InsertNodeIntoLink(uint64_t node, uint64_t link);
    // ノードを抜き取る：入力 0 の接続元と出力先を直接繋ぎ、ノードの線を外す
    bool ExtractNode(uint64_t node);
    // 線を Named Reroute に変換（接続元ごとに宣言 1 つ、接続先ごとに Usage 1 つ）。戻り値 = 作った宣言
    std::vector<uint64_t> ConvertLinksToNamedReroute(std::span<const uint64_t> links);
    // 選択範囲の外とつながる線（選択の内 ↔ 外）
    std::vector<uint64_t> BoundaryLinks(std::span<const uint64_t> selection) const;
    // バイパスできるノードか（入力 0 と出力を持ち、分割出力 / 関数呼び出し / 特殊ノードでない）
    bool CanBypass(uint64_t node) const;
    bool SetBypassed(uint64_t node, bool bypassed);
    // ---- 診断と負荷
    std::vector<MaterialGraphDiagnostic> Diagnose() const;
    // 結果に影響しないノード（Material Output / Function Output へつながっていない。コメントは含まない）。
    // マテリアルモードで使えないピンへの線も「つながっている」と数える（モードを戻すと使われるため）
    std::vector<uint64_t> UnusedNodes() const;
    static MaterialNodeCost EstimateCost(const MaterialGraphNode& node);
    // ---- マテリアルインスタンス
    // パラメーター（上書きできるノード）の名前一覧（Scalar / Vector / Color / Vector2 Parameter、Static Switch、
    // テクスチャを持つノード）
    static bool IsInstanceParameter(const MaterialGraphNode& node);
    // 親のグラフに上書きを当てた、インスタンスのグラフを作る（親の Functions / Settings を引き継ぐ）
    static MaterialGraph BuildInstance(const MaterialGraph& parent, AssetHandle parentHandle,
                                       const std::vector<MaterialParameterOverride>& overrides);
    // ---- Named Reroute（無線リルート）
    // 重複しない名前を作る（base が空なら "Reroute"）
    std::string UniqueRerouteName(const std::string& base, uint64_t ignore = 0) const;
    std::vector<uint64_t> NamedRerouteUsages(uint64_t declaration) const;
    // 通常の Reroute ⇔ Named Reroute の変換（UE の「Convert to Named Reroute」）
    // 中継ノードを宣言に変え、下流の各リンクを Usage ノードに置き換える。戻り値 = 宣言 ID
    uint64_t ConvertRerouteToNamed(uint64_t reroute, const std::string& name);
    // 宣言と Usage をすべて通常のリンクに戻す（宣言は Reroute になる）
    bool ConvertNamedToReroute(uint64_t declaration);
    bool NeedsExpansion() const;
    bool Expand(MaterialGraph& result, std::string& error) const;
    void CollectTextures(std::vector<AssetHandle>& textures) const;
    bool RemoveNode(uint64_t node);
    bool UsesCustomHlsl(uint64_t target = 0, bool pixelDiscardOnly = false) const;
    void AddCustomPin(MaterialGraphNode& node, bool output);
    void RemoveCustomPin(MaterialGraphNode& node, bool output, size_t index);
    static MaterialGraphType InputType(const MaterialGraphNode& node, size_t index);
    bool CanConnect(uint64_t source, uint64_t target, std::string& error) const;
    // エディターでの新規接続用：CanConnect に加えて、マテリアルモードで使えないピンを拒否する
    bool CanConnectActive(uint64_t source, uint64_t target, std::string& error) const;
    bool Connect(uint64_t source, uint64_t target, std::string& error);
    bool RemoveLink(uint64_t link);
    MaterialGraphNode* FindNode(uint64_t node);
    const MaterialGraphNode* FindNode(uint64_t node) const;
    const MaterialGraphNode* FindPinNode(uint64_t pin, bool* input = nullptr, size_t* index = nullptr) const;
    // 入力ピンに繋がっているリンク。マテリアルモードで使えない Material Output のピンへのリンクは
    // 「無いもの」として扱う（リンク自体は残す：モードを戻すと復活する。UE と同じ）
    const MaterialGraphLink* InputLink(uint64_t pin) const;
    // モードに関係なく、実際に存在するリンク
    const MaterialGraphLink* RawInputLink(uint64_t pin) const;
    // ノード出力の型（Numeric の演算は入力から決まる。Append / Component Mask は成分数から決まる）
    MaterialGraphType ResolveOutputType(uint64_t node) const;
    MaterialGraphPinIndex BuildPinIndex() const;
    // Shading is a material-level choice, evaluated independently of pixel expressions.
    void ApplyShading(MaterialAssetData& material) const;
    bool Validate(std::string& error) const;
    std::string Serialize() const;
    static bool Deserialize(const std::string& contents, MaterialGraph& graph, std::string& error);
    bool Save(const std::filesystem::path& path, std::string& error) const;
    static bool Load(const std::filesystem::path& path, MaterialGraph& graph, std::string& error);

  private:
    uint64_t m_NextId = 1;
    bool Reaches(uint64_t startNode, uint64_t targetNode) const;
    MaterialGraphType OutputType(uint64_t node, std::vector<uint64_t>& visiting) const;
    MaterialGraphType SourcePinType(uint64_t pin, std::vector<uint64_t>& visiting,
                                    MaterialGraphType missing = MaterialGraphType::Numeric) const;
    bool ValidateGraph(std::string& error, int depth) const;
    Json::Value ToJson() const;
    static bool FromJson(const Json::Value& document, MaterialGraph& graph, std::string& error, int depth);
};


