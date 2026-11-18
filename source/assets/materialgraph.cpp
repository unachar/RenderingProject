#include "pch.h"
#include "materialgraph.h"
#include <json/json.h>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>
#include <unordered_set>
#include <cstdlib>
#include <limits>

namespace
{
    using Type = MaterialGraphType;
    using Kind = MaterialNodeKind;
    constexpr size_t MaxNodes = 2048;
    constexpr size_t MaxLinks = 8192;
    constexpr uint64_t MaxIdentity = (uint64_t{1} << 53) - 1;
    const std::vector<MaterialNodeDefinition> NodeDefinitions = {
        // 定数：入力ピンは成分ごと（未接続 = ノード上の値 node.Value[i]。接続 = 入力の値）
        {Kind::Constant, "Constant", Type::Scalar, {{"Value", Type::Scalar}}},
        {Kind::ScalarParameter, "Scalar Parameter", Type::Scalar, {}},
        {Kind::VectorParameter, "Vector Parameter", Type::Vector3, {}},
        {Kind::ColorParameter, "Color Parameter", Type::Vector4, {}},
        {Kind::TextureSample, "Texture Sample", Type::Vector4, {{"UV", Type::Vector2}}},
        {Kind::Add, "Add", Type::Numeric, {{"A", Type::Numeric}, {"B", Type::Numeric}}},
        {Kind::Subtract, "Subtract", Type::Numeric, {{"A", Type::Numeric}, {"B", Type::Numeric}}},
        {Kind::Multiply,
         "Multiply",
         Type::Numeric,
         {{"A", Type::Numeric, {1, 1, 1, 1}}, {"B", Type::Numeric, {1, 1, 1, 1}}}},
        {Kind::Divide, "Divide", Type::Numeric, {{"A", Type::Numeric}, {"B", Type::Numeric, {1, 1, 1, 1}}}},
        {Kind::Lerp,
         "Lerp",
         Type::Numeric,
         {{"A", Type::Numeric}, {"B", Type::Numeric, {1, 1, 1, 1}}, {"Alpha", Type::Scalar, {0.5f}}}},
        {Kind::Clamp,
         "Clamp",
         Type::Numeric,
         {{"Value", Type::Numeric}, {"Min", Type::Numeric}, {"Max", Type::Numeric, {1, 1, 1, 1}}}},
        {Kind::Smoothstep,
         "Smoothstep",
         Type::Numeric,
         {{"Min", Type::Numeric}, {"Max", Type::Numeric, {1, 1, 1, 1}}, {"Value", Type::Numeric}}},
        {Kind::Normalize, "Normalize", Type::Vector3, {{"Vector", Type::Vector3, {0, 0, 1}}}},
        {Kind::Dot, "Dot Product", Type::Scalar, {{"A", Type::Vector3, {0, 0, 1}}, {"B", Type::Vector3, {0, 0, 1}}}},
        {Kind::Fresnel, "Fresnel", Type::Scalar, {{"Exponent", Type::Scalar, {5}}}},
        {Kind::UV, "UV", Type::Vector2, {}},
        {Kind::WorldPosition, "World Position", Type::Vector3, {}},
        {Kind::WorldNormal, "World Normal", Type::Vector3, {}},
        {Kind::CameraVector, "Camera Vector", Type::Vector3, {}},
        {Kind::Time, "Time", Type::Scalar, {}},
        {Kind::Output,
         "Material Output",
         Type::Numeric,
         {{"Base Color", Type::Vector4, {1, 1, 1, 1}},
          {"Metallic", Type::Scalar},
          {"Roughness", Type::Scalar, {0.5f}},
          {"Normal", Type::Vector3, {0, 0, 1}},
          {"Emissive", Type::Vector3},
          {"Opacity", Type::Scalar, {1}},
          {"Opacity Mask", Type::Scalar, {1}},
          {"AO", Type::Scalar, {1}},
          // ---- エンジンのマテリアルパラメーター（2026-11 追加。未接続ならマテリアルアセットの値を保持する）
          {"Height", Type::Scalar, {1}},
          {"Normal Intensity", Type::Scalar, {1}},
          {"Parallax Depth", Type::Scalar, {0.05f}},
          {"Parallax Steps", Type::Scalar, {32}},
          {"IOR", Type::Scalar, {1.5f}},
          {"Transmission", Type::Scalar},
          {"Transmission Roughness", Type::Scalar, {0.02f}},
          {"Thickness", Type::Scalar, {0.1f}},
          {"Absorption", Type::Vector3},
          {"Shading Model Strength", Type::Scalar, {1}},
          {"Shading", Type::Shading},
          {"POM", Type::Vector2},
           {"Displacement Mapping", Type::Numeric},
           {"Displacement Scale", Type::Scalar, {0.1f}},
           {"Displacement Scroll", Type::Vector2},
           {"Cave Void", Type::Scalar}}},
        {Kind::Group, "Comment Group", Type::Numeric, {}},
        {Kind::Constant2Vector, "Constant2Vector", Type::Vector2, {{"R", Type::Scalar}, {"G", Type::Scalar}}},
        {Kind::Constant3Vector,
         "Constant3Vector",
         Type::Vector3,
         {{"R", Type::Scalar}, {"G", Type::Scalar}, {"B", Type::Scalar}}},
        {Kind::Constant4Vector,
         "Constant4Vector",
         Type::Vector4,
         {{"R", Type::Scalar}, {"G", Type::Scalar}, {"B", Type::Scalar}, {"A", Type::Scalar, {1, 1, 1, 1}}}},
        {Kind::TextureCoordinate, "TexCoord", Type::Vector2, {}},
        {Kind::Panner,
         "Panner",
         Type::Vector2,
         {{"Coordinate", Type::Vector2}, {"Time", Type::Scalar}, {"Speed", Type::Vector2, {0.1f, 0.0f}}}},
        {Kind::Rotator,
         "Rotator",
         Type::Vector2,
         {{"Coordinate", Type::Vector2},
          {"Time", Type::Scalar},
          {"Speed", Type::Scalar, {0.25f}},
          {"Center", Type::Vector2, {0.5f, 0.5f}}}},
        {Kind::Abs, "Abs", Type::Numeric, {{"Input", Type::Numeric}}},
        {Kind::Ceil, "Ceil", Type::Numeric, {{"Input", Type::Numeric}}},
        {Kind::Floor, "Floor", Type::Numeric, {{"Input", Type::Numeric}}},
        {Kind::Frac, "Frac", Type::Numeric, {{"Input", Type::Numeric}}},
        {Kind::Round, "Round", Type::Numeric, {{"Input", Type::Numeric}}},
        {Kind::Truncate, "Truncate", Type::Numeric, {{"Input", Type::Numeric}}},
        {Kind::Sign, "Sign", Type::Numeric, {{"Input", Type::Numeric}}},
        {Kind::OneMinus, "OneMinus", Type::Numeric, {{"Input", Type::Numeric}}},
        {Kind::Saturate, "Saturate", Type::Numeric, {{"Input", Type::Numeric}}},
        {Kind::SquareRoot, "SquareRoot", Type::Numeric, {{"Input", Type::Numeric, {1, 1, 1, 1}}}},
        {Kind::Sine, "Sine", Type::Numeric, {{"Input", Type::Numeric}}},
        {Kind::Cosine, "Cosine", Type::Numeric, {{"Input", Type::Numeric}}},
        {Kind::Tangent, "Tangent", Type::Numeric, {{"Input", Type::Numeric}}},
        {Kind::Arcsine, "Arcsine", Type::Numeric, {{"Input", Type::Numeric}}},
        {Kind::Arccosine, "Arccosine", Type::Numeric, {{"Input", Type::Numeric}}},
        {Kind::Arctangent, "Arctangent", Type::Numeric, {{"Input", Type::Numeric}}},
        {Kind::Exponential, "Exponential", Type::Numeric, {{"Input", Type::Numeric}}},
        {Kind::Logarithm2, "Logarithm2", Type::Numeric, {{"Input", Type::Numeric, {1, 1, 1, 1}}}},
        {Kind::DDX, "DDX", Type::Numeric, {{"Input", Type::Numeric}}},
        {Kind::DDY, "DDY", Type::Numeric, {{"Input", Type::Numeric}}},
        {Kind::Power, "Power", Type::Numeric, {{"Base", Type::Numeric, {1, 1, 1, 1}}, {"Exp", Type::Scalar, {2}}}},
        {Kind::Min, "Min", Type::Numeric, {{"A", Type::Numeric}, {"B", Type::Numeric}}},
        {Kind::Max, "Max", Type::Numeric, {{"A", Type::Numeric}, {"B", Type::Numeric}}},
        {Kind::Fmod, "Fmod", Type::Numeric, {{"A", Type::Numeric}, {"B", Type::Numeric, {1, 1, 1, 1}}}},
        {Kind::Step, "Step", Type::Numeric, {{"Y", Type::Numeric, {0.5f, 0.5f, 0.5f, 0.5f}}, {"X", Type::Numeric}}},
        {Kind::Arctangent2, "Arctangent2", Type::Numeric, {{"Y", Type::Numeric}, {"X", Type::Numeric, {1, 1, 1, 1}}}},
        {Kind::ConstantBiasScale,
         "ConstantBiasScale",
         Type::Numeric,
         {{"Input", Type::Numeric}, {"Bias", Type::Scalar, {1}}, {"Scale", Type::Scalar, {0.5f}}}},
        {Kind::CrossProduct,
         "Cross Product",
         Type::Vector3,
         {{"A", Type::Vector3, {1, 0, 0}}, {"B", Type::Vector3, {0, 1, 0}}}},
        {Kind::Distance, "Distance", Type::Scalar, {{"A", Type::Vector3}, {"B", Type::Vector3}}},
        {Kind::Length, "Length", Type::Scalar, {{"Input", Type::Numeric}}},
        {Kind::AppendVector, "Append", Type::Numeric, {{"A", Type::Numeric}, {"B", Type::Numeric}}},
        {Kind::ComponentMask, "Component Mask", Type::Numeric, {{"Input", Type::Numeric}}},
        {Kind::ReflectionVector, "Reflection Vector", Type::Vector3, {}},
        {Kind::Desaturation,
         "Desaturation",
         Type::Vector3,
         {{"Input", Type::Vector3, {1, 1, 1}}, {"Fraction", Type::Scalar, {1}}}},
        {Kind::If,
         "If",
         Type::Numeric,
         {{"A", Type::Scalar},
          {"B", Type::Scalar},
          {"A > B", Type::Numeric, {1, 1, 1, 1}},
          {"A == B", Type::Numeric},
          {"A < B", Type::Numeric}}},
        {Kind::SphereMask,
         "Sphere Mask",
         Type::Scalar,
         {{"A", Type::Vector3},
          {"B", Type::Vector3},
          {"Radius", Type::Scalar, {0.5f}},
          {"Hardness", Type::Scalar, {0.5f}}}},
        {Kind::CheapContrast, "Cheap Contrast", Type::Scalar, {{"In", Type::Scalar}, {"Contrast", Type::Scalar, {1}}}},
        {Kind::Noise, "Noise", Type::Scalar, {{"Position", Type::Vector3}, {"Scale", Type::Scalar, {4}}}},
        {Kind::Reroute, "Reroute", Type::Numeric, {{"In", Type::Numeric}}},
        // ---- 2026-11 追加（UE のノード / マテリアル関数）
        {Kind::StaticSwitch,
         "Static Switch",
         Type::Numeric,
         {{"True", Type::Numeric, {1, 1, 1, 1}}, {"False", Type::Numeric}}},
        {Kind::Pi, "Pi", Type::Scalar, {}},
        {Kind::RemapValueRange,
         "Remap Value Range",
         Type::Numeric,
         {{"Input", Type::Numeric},
          {"Input Low", Type::Scalar},
          {"Input High", Type::Scalar, {1}},
          {"Target Low", Type::Scalar},
          {"Target High", Type::Scalar, {1}}}},
        {Kind::Posterize, "Posterize", Type::Numeric, {{"Input", Type::Numeric}, {"Steps", Type::Scalar, {4}}}},
        {Kind::HueShift, "Hue Shift", Type::Vector3, {{"Color", Type::Vector3, {1, 0, 0}}, {"Shift", Type::Scalar}}},
        {Kind::Blend,
         "Blend",
         Type::Vector3,
         {{"Base", Type::Vector3, {0.5f, 0.5f, 0.5f}},
          {"Blend", Type::Vector3, {0.5f, 0.5f, 0.5f}},
          {"Opacity", Type::Scalar, {1}}}},
        {Kind::LinearGradient, "Linear Gradient", Type::Scalar, {{"UV", Type::Vector2}}},
        {Kind::RadialGradient,
         "Radial Gradient",
         Type::Scalar,
         {{"UV", Type::Vector2},
          {"Center", Type::Vector2, {0.5f, 0.5f}},
          {"Radius", Type::Scalar, {0.5f}},
          {"Density", Type::Scalar, {2}}}},
        {Kind::Voronoi,
         "Voronoi",
         Type::Scalar,
         {{"UV", Type::Vector2}, {"Scale", Type::Scalar, {8}}, {"Jitter", Type::Scalar, {1}}}},
        {Kind::NormalFromHeight,
         "Normal From Height",
         Type::Vector3,
         {{"Height", Type::Scalar, {0.5f}}, {"Strength", Type::Scalar, {0.05f}}}},
        {Kind::BlendAngleCorrectedNormals,
         "Blend Angle Corrected Normals",
         Type::Vector3,
         {{"Base Normal", Type::Vector3, {0, 0, 1}}, {"Additional Normal", Type::Vector3, {0, 0, 1}}}},
        {Kind::FlattenNormal,
         "Flatten Normal",
         Type::Vector3,
         {{"Normal", Type::Vector3, {0, 0, 1}}, {"Flatness", Type::Scalar}}},
        {Kind::BumpOffset,
         "Bump Offset",
         Type::Vector2,
         {{"Height", Type::Scalar, {0.5f}},
          {"Height Ratio", Type::Scalar, {0.05f}},
          {"Reference Plane", Type::Scalar, {0.5f}},
          {"Coordinate", Type::Vector2}}},
        {Kind::RotateAboutAxis,
         "Rotate About Axis",
         Type::Vector3,
         {{"Rotation Axis", Type::Vector3, {0, 0, 1}},
          {"Rotation Angle", Type::Scalar},
          {"Pivot Point", Type::Vector3},
          {"Position", Type::Vector3}}},
        {Kind::BlackBody, "Black Body", Type::Vector3, {{"Temp", Type::Scalar, {6500}}}},
        // ---- プロシージャルスタジオのノイズ
        {Kind::ProceduralNoise,
         "Procedural Noise",
         Type::Scalar,
         {{"UV", Type::Vector2},
          {"Z", Type::Scalar},
          {"Frequency", Type::Scalar, {4}},
          {"Direction", Type::Scalar},
          {"Anisotropy", Type::Scalar, {4}},
          {"Kernel Frequency", Type::Scalar, {2}},
          {"Phase", Type::Scalar}}},
        {Kind::FractalNoise,
         "Fractal Noise",
         Type::Scalar,
         {{"UV", Type::Vector2},
          {"Z", Type::Scalar},
          {"Frequency", Type::Scalar, {4}},
          {"Octaves", Type::Scalar, {5}},
          {"Lacunarity", Type::Scalar, {2}},
          {"Gain", Type::Scalar, {0.5f}},
          {"Warp Strength", Type::Scalar, {0.6f}},
          {"Ridge Offset", Type::Scalar, {1}}}},
        {Kind::NoiseCombine,
         "Noise Combine",
         Type::Scalar,
         {{"A", Type::Scalar, {0.5f}}, {"B", Type::Scalar, {0.5f}}, {"Factor", Type::Scalar, {0.5f}}}},
        {Kind::ConvertToNormalHeight,
         "Convert To Normal / Height",
         Type::Numeric, // 出力の切り替えで Scalar（Height）/ Vector3（Normal）
         {{"UV", Type::Vector2},
          {"Contrast", Type::Scalar, {1}},
          {"Bias", Type::Scalar, {0}},
          {"Normal Strength", Type::Scalar, {8}},
          {"Radius (UV)", Type::Scalar, {0.001f}}}},
        {Kind::ConvertToHeight,
         "Convert To Height",
         Type::Scalar,
         {{"UV", Type::Vector2}, {"Contrast", Type::Scalar, {1}}, {"Bias", Type::Scalar, {0}}}},
        {Kind::ConvertToNormal,
         "Convert To Normal",
         Type::Vector3,
         {{"UV", Type::Vector2},
          {"Contrast", Type::Scalar, {1}},
          {"Bias", Type::Scalar, {0}},
          {"Normal Strength", Type::Scalar, {8}},
          {"Radius (UV)", Type::Scalar, {0.001f}}}},
        {Kind::BreakVector, "Break Vector", Type::Numeric, {{"Vector", Type::Numeric}}},
        {Kind::ConvertToTexture,
         "Convert To Texture",
         Type::Vector4,
         {{"Value", Type::Numeric}, {"UV", Type::Vector2}}},
        // ---- ソリッドテクスチャ（入力の並びは Solid Texture / Solid Pattern で共通。色は Solid Texture のみ）
        {Kind::SolidTexture,
         "Solid Texture",
         Type::Vector3,
         {{"Position", Type::Vector3},
          {"Frequency", Type::Scalar, {3}},
          {"Octaves", Type::Scalar, {5}},
          {"Lacunarity", Type::Scalar, {2}},
          {"Gain", Type::Scalar, {0.5f}},
          {"Warp Strength", Type::Scalar, {0.6f}},
          {"Ridge Offset", Type::Scalar, {1}},
          {"Turbulence", Type::Scalar, {4}},
          {"Ring Count", Type::Scalar, {8}},
          {"Coverage", Type::Scalar, {0.5f}},
          {"Softness", Type::Scalar, {0.25f}},
          {"Contrast", Type::Scalar, {1}},
          {"Bias", Type::Scalar, {0}},
          {"Color A", Type::Vector3, {0.12f, 0.12f, 0.14f, 0}},
          {"Color B", Type::Vector3, {0.92f, 0.91f, 0.88f, 0}},
          {"Color C", Type::Vector3, {0.60f, 0.62f, 0.66f, 0}}}},
        {Kind::SolidPattern,
         "Solid Pattern",
         Type::Scalar,
         {{"Position", Type::Vector3},
          {"Frequency", Type::Scalar, {3}},
          {"Octaves", Type::Scalar, {5}},
          {"Lacunarity", Type::Scalar, {2}},
          {"Gain", Type::Scalar, {0.5f}},
          {"Warp Strength", Type::Scalar, {0.6f}},
          {"Ridge Offset", Type::Scalar, {1}},
          {"Turbulence", Type::Scalar, {4}},
          {"Ring Count", Type::Scalar, {8}},
          {"Coverage", Type::Scalar, {0.5f}},
          {"Softness", Type::Scalar, {0.25f}},
          {"Contrast", Type::Scalar, {1}},
          {"Bias", Type::Scalar, {0}}}},
        {Kind::SolidCoordinate,
         "Solid Coordinate",
         Type::Vector3,
         {{"Position", Type::Vector3}, {"Scale", Type::Scalar, {1}}, {"Offset", Type::Vector3}}},
        {Kind::ConvertToSolid,
         "Convert To Solid",
         Type::Vector4,
         {{"Value", Type::Numeric},
          {"Position", Type::Vector3},
          {"Scale", Type::Scalar, {1}},
          {"Octaves", Type::Scalar, {3}},
          {"Vertical Variation", Type::Scalar, {0.5f}},
          {"Sharpness", Type::Scalar, {4}},
          {"Randomness", Type::Scalar, {1}}}},
        {Kind::ThreeColorRamp,
         "Three Color Ramp",
         Type::Vector3,
         {{"T", Type::Scalar, {0.5f}},
          {"Color A", Type::Vector3, {0.05f, 0.07f, 0.12f, 0}},
          {"Color B", Type::Vector3, {0.85f, 0.82f, 0.76f, 0}},
          {"Color C", Type::Vector3, {0.45f, 0.28f, 0.12f, 0}}}},
        // ---- マテリアルシェーディング用の便利ノード
        {Kind::LocalPosition, "Local Position", Type::Vector3, {}},
        // ---- オブジェクト / カメラの情報
        {Kind::ObjectPosition, "Object Position", Type::Vector3, {}},
        {Kind::ObjectScale, "Object Scale", Type::Vector3, {}},
        {Kind::ObjectOrientation, "Object Orientation", Type::Vector3, {}},
        {Kind::ObjectRadius, "Object Radius", Type::Scalar, {}},
        {Kind::ObjectBounds, "Object Bounds", Type::Vector3, {}},
        {Kind::BoundingBoxUVW, "Bounding Box UVW", Type::Vector3, {}},
        {Kind::PerInstanceRandom, "Per Instance Random", Type::Scalar, {}},
        {Kind::TransformVector, "Transform Vector", Type::Vector3, {{"Vector", Type::Vector3, {0, 1, 0, 0}}}},
        {Kind::TransformPosition, "Transform Position", Type::Vector3, {{"Position", Type::Vector3}}},
        {Kind::CameraPosition, "Camera Position", Type::Vector3, {}},
        {Kind::PixelDepth, "Pixel Depth", Type::Scalar, {}},
        {Kind::ScreenPosition, "Screen Position", Type::Vector2, {}},
        {Kind::DitherOpacity, "Dither Opacity", Type::Scalar, {{"Opacity", Type::Scalar, {0.5f}}}},
        {Kind::DistanceFade,
         "Distance Fade",
         Type::Scalar,
         {{"Start", Type::Scalar, {5}}, {"End", Type::Scalar, {20}}}},
        {Kind::HeightGradient,
         "Height Gradient",
         Type::Scalar,
         {{"Start", Type::Scalar, {0}}, {"End", Type::Scalar, {1}}}},
        {Kind::VertexColor, "Vertex Color", Type::Vector4, {}},
        {Kind::CameraDistance, "Camera Distance", Type::Scalar, {}},
        {Kind::SlopeMask,
         "Slope Mask",
         Type::Scalar,
         {{"Up", Type::Vector3, {0, 1, 0, 0}},
          {"Threshold", Type::Scalar, {0.7f}},
          {"Softness", Type::Scalar, {0.1f}}}},
        {Kind::HeightLerp,
         "Height Lerp",
         Type::Numeric,
         {{"A", Type::Numeric},
          {"B", Type::Numeric, {1, 1, 1, 1}},
          {"Height", Type::Scalar, {0.5f}},
          {"Transition Phase", Type::Scalar, {0.5f}},
          {"Contrast", Type::Scalar, {0.5f}}}},
        {Kind::ColorAdjust,
         "Color Adjust",
         Type::Vector3,
         {{"Color", Type::Vector3, {1, 1, 1, 0}},
          {"Brightness", Type::Scalar, {1}},
          {"Contrast", Type::Scalar, {1}},
          {"Saturation", Type::Scalar, {1}}}},
        {Kind::TriplanarTexture,
         "Triplanar Texture",
         Type::Vector4,
         {{"Position", Type::Vector3}, {"Scale", Type::Scalar, {1}}, {"Sharpness", Type::Scalar, {4}}}},
        {Kind::NoiseLayers,
         "Noise Layers",
         Type::Scalar,
         {{"Layer 1", Type::Scalar},
          {"Weight 1", Type::Scalar, {1}},
          {"Layer 2", Type::Scalar},
          {"Weight 2", Type::Scalar, {1}},
          {"Layer 3", Type::Scalar},
          {"Weight 3", Type::Scalar, {1}},
          {"Layer 4", Type::Scalar},
          {"Weight 4", Type::Scalar, {1}}}},
        {Kind::Vector2Parameter, "Vector2 Parameter", Type::Vector2, {}},
        {Kind::Logarithm10, "Logarithm10", Type::Numeric, {{"Input", Type::Numeric, {1, 1, 1, 1}}}},
        {Kind::Exponential2, "Exponential2", Type::Numeric, {{"Input", Type::Numeric}}},
        {Kind::InverseLerp,
         "Inverse Lerp",
         Type::Numeric,
         {{"Value", Type::Numeric}, {"Min", Type::Scalar}, {"Max", Type::Scalar, {1}}}},
        {Kind::ReflectVector,
         "Reflect Vector",
         Type::Vector3,
         {{"Incident", Type::Vector3, {0, -1, 0}}, {"Normal", Type::Vector3, {0, 1, 0}}}},
        {Kind::RenderSoftBand,
         "Render Soft Band",
         Type::Scalar,
         {{"Value", Type::Scalar},
          {"Center", Type::Scalar, {0.5f}},
          {"Half Width", Type::Scalar, {0.1f}},
          {"Feather", Type::Scalar, {0.05f}}}},
        {Kind::RenderRadialPulse,
         "Render Radial Pulse",
         Type::Scalar,
         {{"Position", Type::Vector3},
          {"Phase", Type::Scalar},
          {"Frequency", Type::Scalar, {1}},
          {"Half Width", Type::Scalar, {0.1f}}}},
        {Kind::RenderFlowUV,
         "Render Flow UV",
         Type::Vector2,
         {{"UV", Type::Vector2},
          {"Flow", Type::Vector2, {0.1f, 0}},
          {"Time", Type::Scalar},
          {"Distortion", Type::Scalar, {0.025f}}}},
        {Kind::ToonShading, "Toon Shading", Type::Shading, {}},
        {Kind::LiveToonShading, "LiveToon Shading", Type::Shading, {}},
        {Kind::FlipbookUV, "Flipbook UV", Type::Vector2,
         {{"UV", Type::Vector2}, {"Columns", Type::Scalar, {4}}, {"Rows", Type::Scalar, {4}},
          {"Frame", Type::Scalar}}},
        {Kind::DissolveEdge, "Dissolve Edge", Type::Vector2,
         {{"Mask", Type::Scalar}, {"Progress", Type::Scalar, {0.5f}}, {"Edge Width", Type::Scalar, {0.05f}}}},
        {Kind::PingPong, "Ping Pong", Type::Scalar, {{"Cycles", Type::Scalar}}},
        {Kind::AtlasFrameBlend, "Atlas Frame Blend", Type::Vector3,
         {{"Frame", Type::Scalar}, {"Frame Count", Type::Scalar, {16}}}},
        {Kind::DeriveNormalZ, "Derive Normal Z", Type::Vector3, {{"XY", Type::Vector2}}},
        {Kind::DepthFade, "Depth Fade", Type::Scalar,
         {{"Opacity", Type::Scalar, {1}}, {"Fade Distance", Type::Scalar, {1}}}},
        {Kind::TwoSidedSign, "Two Sided Sign", Type::Scalar, {}},
        {Kind::AntialiasedTextureMask, "Antialiased Texture Mask", Type::Scalar,
         {{"Mask", Type::Scalar}, {"Threshold", Type::Scalar, {0.5f}}}},
        {Kind::LiveToonFaceShadow, "LiveToon Face Shadow", Type::Scalar,
         {{"SDF Left", Type::Scalar, {0.5f}}, {"SDF Right", Type::Scalar, {0.5f}},
          {"Light in Face Space", Type::Vector3, {0, 0, 1}}, {"Softness", Type::Scalar, {0.05f}}}},
        {Kind::LiveToonHairHighlight, "LiveToon Hair Highlight", Type::Scalar,
         {{"Strand Direction", Type::Vector3, {0, 1, 0}}, {"View Direction", Type::Vector3, {0, 0, 1}},
          {"Light Direction", Type::Vector3, {0, 0, 1}}, {"Shift", Type::Scalar},
          {"Width", Type::Scalar, {0.25f}}, {"Softness", Type::Scalar, {0.05f}}}},
        {Kind::ParallaxOcclusionMapping, "Parallax Occlusion Mapping", Type::Vector2,
         {{"UV", Type::Vector2}, {"Tangent View", Type::Vector3, {0, 0, 1}},
          {"Depth", Type::Scalar, {0.05f}}, {"Steps", Type::Scalar, {24}}}},
        {Kind::DisplacementMapping, "Displacement Mapping", Type::Vector3,
         {{"Scale", Type::Scalar, {0.1f}}, {"Scroll U", Type::Scalar}, {"Scroll V", Type::Scalar}}},
        {Kind::ParticleAttribute, "Particle Attribute", Type::Vector4, {}},
        {Kind::CustomHLSL, "CustomHLSL", Type::Scalar, {}},
        {Kind::TextureObject, "Texture Object", Type::TextureObject, {}},
        {Kind::TerrainErosion, "Terrain Erosion", Type::Scalar,
         {{"UV", Type::Vector2}, {"Height", Type::Scalar, {0.5f}}, {"Channel Scale", Type::Scalar, {8}},
          {"Depth", Type::Scalar, {0.15f}}}},
        {Kind::TerrainCliff, "Terrain Cliff", Type::Scalar,
         {{"Height", Type::Scalar, {0.5f}}, {"Steps", Type::Scalar, {4}},
          {"Edge Width", Type::Scalar, {0.15f}}, {"Strength", Type::Scalar, {1}}}},
        {Kind::TerrainTemperature, "Terrain Temperature", Type::Scalar,
         {{"UV", Type::Vector2}, {"Height", Type::Scalar}, {"Scale", Type::Scalar, {3}},
          {"Cooling", Type::Scalar, {0.25f}}}},
        {Kind::TerrainMoisture, "Terrain Moisture", Type::Scalar,
         {{"UV", Type::Vector2}, {"Scale", Type::Scalar, {4}}, {"Bias", Type::Scalar}}},
        {Kind::TerrainBiome, "Terrain Biome Weights", Type::Vector4,
         {{"Temperature", Type::Scalar, {0.6f}}, {"Moisture", Type::Scalar, {0.5f}},
          {"Height", Type::Scalar, {0.5f}}, {"Transition", Type::Scalar, {0.12f}}}},
        {Kind::TerrainBiomeColor, "Terrain Biome Color", Type::Vector3,
         {{"Biome Weights", Type::Vector4, {0, 1, 0, 0}}, {"Desert", Type::Vector3, {0.61f, 0.38f, 0.16f}},
          {"Grassland", Type::Vector3, {0.16f, 0.32f, 0.075f}}, {"Snow", Type::Vector3, {0.82f, 0.89f, 0.96f}},
          {"Mountain", Type::Vector3, {0.28f, 0.25f, 0.23f}}}},
        {Kind::CaveTunnel, "Cave Tunnel", Type::Scalar,
         {{"Position", Type::Vector3}, {"Start", Type::Vector3, {-5.5f, 0.85f, -1.0f}},
          {"End", Type::Vector3, {0, 0.85f, 0}}, {"Radius", Type::Scalar, {0.65f}}}},
        {Kind::CaveChamber, "Cave Chamber", Type::Scalar,
         {{"Position", Type::Vector3}, {"Center", Type::Vector3, {0, 0.85f, 0}},
          {"Radii", Type::Vector3, {1.65f, 0.95f, 1.3f}}}},
        {Kind::CaveRockDetail, "Cave Rock Detail", Type::Scalar,
         {{"Position", Type::Vector3}, {"Void", Type::Scalar, {1000}}, {"Scale", Type::Scalar, {3}},
          {"Strength", Type::Scalar, {0.18f}}, {"Seed", Type::Scalar, {1337}}}},
        {Kind::CaveUnion, "Cave Union", Type::Scalar,
         {{"A", Type::Scalar, {1000}}, {"B", Type::Scalar, {1000}}, {"Blend Radius", Type::Scalar, {0.35f}}}},
        {Kind::ProceduralUVWarp, "Procedural UV Warp", Type::Vector2,
         {{"UV", Type::Vector2}, {"Scale", Type::Scalar, {4}}, {"Strength", Type::Scalar, {0.12f}},
          {"Seed", Type::Scalar, {1337}}}},
        {Kind::ProceduralCellEdges, "Procedural Cell Edges", Type::Scalar,
         {{"UV", Type::Vector2}, {"Scale", Type::Scalar, {8}}, {"Width", Type::Scalar, {0.09f}},
          {"Jitter", Type::Scalar, {0.85f}}}},
        {Kind::ProceduralRockStrata, "Procedural Rock Strata", Type::Scalar,
         {{"Position", Type::Vector3}, {"Layers per Unit", Type::Scalar, {4}}, {"Width", Type::Scalar, {0.26f}},
          {"Undulation", Type::Scalar, {0.45f}}}},
        {Kind::TilingAndOffset, "Tiling and Offset", Type::Vector2,
         {{"UV", Type::Vector2}, {"Tiling U", Type::Scalar, {1}}, {"Tiling V", Type::Scalar, {1}},
          {"Offset U", Type::Scalar}, {"Offset V", Type::Scalar}}},
        {Kind::Luminance, "Luminance", Type::Scalar, {{"Color", Type::Vector3}}},
        {Kind::PackORM, "Pack ORM", Type::Vector3,
         {{"Occlusion (R)", Type::Scalar, {1}}, {"Roughness (G)", Type::Scalar, {0.5f}},
          {"Metallic (B)", Type::Scalar}}},
        {Kind::WorldHeight, "World Height", Type::Scalar, {{"Position", Type::Vector3}}},
        {Kind::HeightColorRamp, "Height Color Ramp", Type::Vector3,
         {{"Position", Type::Vector3}, {"Start Height", Type::Scalar}, {"End Height", Type::Scalar, {1}},
          {"Start Color", Type::Vector3, {0.09f, 0.05f, 0.025f}},
          {"Middle Color", Type::Vector3, {0.16f, 0.32f, 0.08f}},
          {"End Color", Type::Vector3, {0.88f, 0.93f, 1.0f}}}},
        {Kind::HeightBandMask, "Height Band Mask", Type::Scalar,
         {{"Position", Type::Vector3}, {"Bottom", Type::Scalar}, {"Top", Type::Scalar, {1}},
          {"Feather", Type::Scalar, {0.1f}}}},
        {Kind::WorldBoxMask, "World Box Mask", Type::Scalar,
         {{"Position", Type::Vector3}, {"Center", Type::Vector3}, {"Half Extents", Type::Vector3, {1, 1, 1}},
          {"Feather", Type::Scalar, {0.1f}}}},
        {Kind::WorldChecker, "World Checker", Type::Scalar,
         {{"Position", Type::Vector3}, {"Cell Size", Type::Scalar, {1}}}},
        {Kind::LoopPhase, "Loop Phase", Type::Scalar,
         {{"Time", Type::Scalar}, {"Period (s)", Type::Scalar, {1}}, {"Phase Offset", Type::Scalar}}},
        {Kind::SinePulse, "Sine Pulse", Type::Scalar,
         {{"Time", Type::Scalar}, {"Period (s)", Type::Scalar, {1}}, {"Phase Offset", Type::Scalar}}},
        {Kind::SteppedTime, "Stepped Time", Type::Scalar,
         {{"Time", Type::Scalar}, {"Step Duration (s)", Type::Scalar, {0.1f}}}},
        {Kind::Levels, "Levels", Type::Numeric,
         {{"Input", Type::Numeric}, {"Input Black", Type::Scalar}, {"Input White", Type::Scalar, {1}},
          {"Gamma", Type::Scalar, {1}}, {"Output Black", Type::Scalar}, {"Output White", Type::Scalar, {1}}}},
        {Kind::ColorMask, "Color Mask", Type::Scalar,
         {{"Color", Type::Vector3}, {"Target Color", Type::Vector3, {1, 1, 1}},
          {"Tolerance", Type::Scalar, {0.1f}}, {"Feather", Type::Scalar, {0.1f}}}},
        {Kind::NormalStrength, "Normal Strength", Type::Vector3,
         {{"Normal", Type::Vector3, {0, 0, 1}}, {"Strength", Type::Scalar, {1}}}},
        {Kind::UnpackORM, "Unpack ORM", Type::Vector3,
         {{"ORM (Linear RGB)", Type::Vector3, {1, 0.5f, 0}}}},
        {Kind::FlowMap, "Flow Map", Type::Vector4,
         {{"UV", Type::Vector2}, {"Flow RG", Type::Vector2, {0.5f, 0.5f}}, {"Time", Type::Scalar},
          {"Speed (Cycles/s)", Type::Scalar, {0.5f}}, {"Strength", Type::Scalar, {0.15f}},
          {"Phase Offset", Type::Scalar}}},
        {Kind::NamedRerouteDeclaration, "Named Reroute Declaration", Type::Numeric, {{"In", Type::Numeric}}},
        {Kind::NamedRerouteUsage, "Named Reroute Usage", Type::Numeric, {}},
        {Kind::FunctionCall, "Material Function", Type::Numeric, {}},
        {Kind::FunctionInput, "Function Input", Type::Numeric, {{"Value", Type::Numeric}}},
        {Kind::FunctionOutput, "Function Output", Type::Numeric, {{"Value", Type::Numeric}}}};

    int Dimensions(Type type)
    {
        return type == Type::Numeric ? 1 : static_cast<int>(type);
    }

    bool Compatible(Type source, Type target)
    {
        if (source == Type::TextureObject || target == Type::TextureObject ||
            source == Type::MaterialAttributes || target == Type::MaterialAttributes)
        {
            return source == target;
        }
        if (source == Type::Shading || target == Type::Shading)
        {
            return source == target;
        }
        // Vector3 → Vector4 はアルファ 1 を足して受け付ける（UE の Base Color に float3 を繋ぐのと同じ）
        return target == Type::Numeric || source == Type::Scalar || source == target ||
               (static_cast<int>(target) > 1 && static_cast<int>(source) > static_cast<int>(target)) ||
               (source == Type::Vector3 && target == Type::Vector4);
    }
}

std::span<const MaterialNodeDefinition> MaterialGraph::Definitions()
{
    return NodeDefinitions;
}

const MaterialNodeDefinition& MaterialGraph::Definition(MaterialNodeKind kind)
{
    for (const auto& definition : NodeDefinitions)
    {
        if (definition.Kind == kind)
        {
            return definition;
        }
    }
    return NodeDefinitions.front();
}

MaterialGraph MaterialGraph::FromMaterial(const MaterialAssetData& material)
{
    // マテリアルアセットの現在の値・テクスチャから、同じ見た目になるグラフを組み立てる
    // （テクスチャ / POM / 法線強度も含む。エンジン側はテクスチャを直接使うのでベイクは発生しない）
    MaterialGraph graph;
    const auto output = graph.AddNode(Kind::Output, 720, 40);
    std::string error;
    const auto pinOf = [&](MaterialOutputPin pin) {
        return graph.FindNode(output)->InputPins[static_cast<size_t>(pin)];
    };
    const auto add = [&](Kind kind, const char* name, std::array<float, 4> value, float x, float y) {
        const auto id = graph.AddNode(kind, x, y);
        if (auto* node = graph.FindNode(id))
        {
            if (name)
            {
                node->Name = name;
            }
            if (kind != Kind::TextureSample && kind != Kind::ComponentMask)
            {
                node->Value = value;
            }
        }
        return id;
    };
    const auto outputOf = [&](uint64_t node) {
        const auto* found = graph.FindNode(node);
        return found ? found->OutputPin : 0;
    };
    const auto inputOf = [&](uint64_t node, size_t index) {
        const auto* found = graph.FindNode(node);
        return found && index < found->InputPins.size() ? found->InputPins[index] : 0;
    };
    const auto link = [&](uint64_t sourceNode, uint64_t targetPin) {
        graph.Connect(outputOf(sourceNode), targetPin, error);
    };
    const auto texture = [&](MaterialTextureSlot slot, MaterialSamplerType sampler, const char* name,
                             float y) -> uint64_t {
        const AssetHandle handle = material.Textures[static_cast<size_t>(slot)];
        if (handle == 0)
        {
            return 0;
        }
        const auto id = add(Kind::TextureSample, name, {}, 40, y);
        if (auto* node = graph.FindNode(id))
        {
            node->Texture = handle;
            node->Value = {static_cast<float>(sampler), 0, 0, 0};
        }
        return id;
    };
    const auto mask = [&](uint64_t source, int channel, float y) {
        const auto id = add(Kind::ComponentMask, nullptr, {}, 300, y);
        if (auto* node = graph.FindNode(id))
        {
            node->Value = {channel == 0 ? 1.0f : 0.0f, channel == 1 ? 1.0f : 0.0f, channel == 2 ? 1.0f : 0.0f, 0.0f};
        }
        graph.Connect(outputOf(source), inputOf(id, 0), error);
        return id;
    };
    const auto multiply = [&](uint64_t a, uint64_t b, float y) {
        const auto id = add(Kind::Multiply, nullptr, {}, 480, y);
        graph.Connect(outputOf(a), inputOf(id, 0), error);
        graph.Connect(outputOf(b), inputOf(id, 1), error);
        return id;
    };

    float y = 0.0f;
    // Base Color（テクスチャ × 色）
    {
        const auto base = texture(MaterialTextureSlot::BaseColor, MaterialSamplerType::Color, "Base Color Texture", y);
        const auto color =
            add(Kind::ColorParameter, "Base Color", material.BaseColor, base ? 300.0f : 40.0f, base ? y + 120 : y);
        link(base ? multiply(base, color, y + 40) : color, pinOf(MaterialOutputPin::BaseColor));
        y += base ? 260.0f : 150.0f;
    }
    // Metallic / Roughness（エンジンの MR テクスチャは R = Metallic, G = Roughness）
    {
        const auto mr =
            texture(MaterialTextureSlot::MetallicRoughness, MaterialSamplerType::Linear, "Metallic Roughness", y);
        const auto metallic =
            add(Kind::ScalarParameter, "Metallic", {material.Metallic}, mr ? 300.0f : 40.0f, y + (mr ? 180.0f : 0.0f));
        const auto roughness = add(Kind::ScalarParameter, "Roughness", {material.Roughness}, mr ? 300.0f : 40.0f,
                                   y + (mr ? 260.0f : 100.0f));
        if (mr)
        {
            link(multiply(mask(mr, 0, y), metallic, y), pinOf(MaterialOutputPin::Metallic));
            link(multiply(mask(mr, 1, y + 90), roughness, y + 120), pinOf(MaterialOutputPin::Roughness));
            y += 340.0f;
        }
        else
        {
            link(metallic, pinOf(MaterialOutputPin::Metallic));
            link(roughness, pinOf(MaterialOutputPin::Roughness));
            y += 200.0f;
        }
    }
    // Normal（法線マップ）と強さ
    if (const auto normal = texture(MaterialTextureSlot::Normal, MaterialSamplerType::Normal, "Normal Map", y))
    {
        link(normal, pinOf(MaterialOutputPin::Normal));
        y += 200.0f;
    }
    if (material.NormalScale != 1.0f)
    {
        link(add(Kind::ScalarParameter, "Normal Intensity", {material.NormalScale}, 40, y),
             pinOf(MaterialOutputPin::NormalIntensity));
        y += 100.0f;
    }
    // Emissive（テクスチャ × 色 × 強度）
    {
        const auto emissiveTexture =
            texture(MaterialTextureSlot::Emissive, MaterialSamplerType::Color, "Emissive Texture", y);
        const std::array<float, 4> emissive = {material.EmissiveColor[0] * material.EmissiveIntensity,
                                               material.EmissiveColor[1] * material.EmissiveIntensity,
                                               material.EmissiveColor[2] * material.EmissiveIntensity, 0};
        const auto color = add(Kind::VectorParameter, "Emissive", emissive, emissiveTexture ? 300.0f : 40.0f,
                               emissiveTexture ? y + 120 : y);
        if (emissiveTexture)
        {
            const auto rgb = add(Kind::ComponentMask, nullptr, {}, 300, y);
            if (auto* node = graph.FindNode(rgb))
            {
                node->Value = {1, 1, 1, 0};
            }
            graph.Connect(outputOf(emissiveTexture), inputOf(rgb, 0), error);
            link(multiply(rgb, color, y + 40), pinOf(MaterialOutputPin::Emissive));
            y += 260.0f;
        }
        else
        {
            link(color, pinOf(MaterialOutputPin::Emissive));
            y += 120.0f;
        }
    }
    // AO
    if (const auto ao = texture(MaterialTextureSlot::AO, MaterialSamplerType::Linear, "Ambient Occlusion", y))
    {
        link(mask(ao, 0, y), pinOf(MaterialOutputPin::AO));
        y += 200.0f;
    }
    // Height（POM）と深さ / ステップ
    const auto height = texture(MaterialTextureSlot::Height, MaterialSamplerType::Linear, "Height", y);
    if (height)
    {
        link(mask(height, 0, y), pinOf(MaterialOutputPin::Height));
        y += 200.0f;
    }
    if (material.ParallaxDepth > 0.0f || material.Textures[static_cast<size_t>(MaterialTextureSlot::Height)] != 0)
    {
        link(add(Kind::ScalarParameter, "Parallax Depth", {material.ParallaxDepth}, 40, y),
             pinOf(MaterialOutputPin::ParallaxDepth));
        link(add(Kind::ScalarParameter, "Parallax Steps", {material.ParallaxSteps}, 40, y + 100),
             pinOf(MaterialOutputPin::ParallaxSteps));
        y += 200.0f;
    }
    // ---- マテリアルモード（Opaque / Masked / Translucent / Glass）と Details の設定
    const MaterialGraphMode mode = ModeFromMaterial(material);
    // Glass：屈折 / 透過 / 吸収（アセットの値をそのままパラメーターにする）
    if (mode == MaterialGraphMode::Glass)
    {
        link(add(Kind::ScalarParameter, "IOR", {material.IOR}, 40, y), pinOf(MaterialOutputPin::IOR));
        link(add(Kind::ScalarParameter, "Transmission", {material.Transmission}, 40, y + 100),
             pinOf(MaterialOutputPin::Transmission));
        link(add(Kind::ScalarParameter, "Transmission Roughness", {material.TransmissionRoughness}, 40, y + 200),
             pinOf(MaterialOutputPin::TransmissionRoughness));
        link(add(Kind::ScalarParameter, "Thickness", {material.Thickness}, 40, y + 300),
             pinOf(MaterialOutputPin::Thickness));
        link(add(Kind::VectorParameter, "Absorption",
                 {material.AbsorptionCoefficient[0], material.AbsorptionCoefficient[1],
                  material.AbsorptionCoefficient[2], 0},
                 40, y + 400),
             pinOf(MaterialOutputPin::Absorption));
        y += 520.0f;
    }
    // 拡張シェーディングモデル（クリアコート / 布 / 肌 / 髪 / 異方性）の強さ
    if (material.ShadingModel != 0)
    {
        link(add(Kind::ScalarParameter, "Shading Strength", {material.ShadingStrength}, 40, y),
             pinOf(MaterialOutputPin::ShadingStrength));
        y += 100.0f;
    }
    if (material.DisplacementMap)
    {
        auto id = height;
        if (!id || material.DisplacementMap != material.Textures[static_cast<size_t>(MaterialTextureSlot::Height)])
        {
            id = add(Kind::TextureSample, "Displacement Height", {}, 40, y);
            auto* displacement = graph.FindNode(id);
            displacement->Texture = material.DisplacementMap;
            displacement->Value[0] = static_cast<float>(MaterialSamplerType::Linear);
            y += 200;
        }
        link(id, pinOf(MaterialOutputPin::Displacement));
        auto& outputNode = *graph.FindNode(output);
        const float unset = std::numeric_limits<float>::quiet_NaN();
        outputNode.PinValues.resize(static_cast<size_t>(MaterialOutputPin::DisplacementScale) + 1, unset);
        outputNode.PinValues[static_cast<size_t>(MaterialOutputPin::DisplacementScale)] = material.DisplacementScale;
        outputNode.PinVectors.resize(static_cast<size_t>(MaterialOutputPin::Count), {unset, unset, unset, unset});
        outputNode.PinVectors[static_cast<size_t>(MaterialOutputPin::DisplacementScroll)] =
            {material.DisplacementScroll[0], material.DisplacementScroll[1], 0, 0};
    }
    if (material.ToonShading != 0)
    {
        Kind kind = Kind::ToonShading;
        if (material.ToonShading > 1)
        {
            kind = Kind::LiveToonShading;
        }
        float profile = 1.0f;
        if (material.ToonShading > 1)
        {
            profile = static_cast<float>(material.ToonShading - 2);
        }
        link(add(kind, Definition(kind).Name,
                 {profile, material.ToonShadowThreshold, material.ToonShadowSoftness, material.ToonShadowStrength}, 40,
                 y),
             pinOf(MaterialOutputPin::Shading));
    }
    graph.SetMode(mode);
    graph.Settings.Cull = static_cast<int>(material.Cull);
    graph.Settings.ShadingModel = static_cast<int>((std::min)(material.ShadingModel, 5u));
    graph.Settings.ShadowMode = static_cast<int>(material.ShadowMode);
    if (mode == MaterialGraphMode::Masked)
    {
        graph.Settings.AlphaCutoff = std::clamp(material.AlphaCutoff, 0.0f, 1.0f);
    }
    graph.Revision = 0;
    return graph;
}

uint64_t MaterialGraph::AddNode(MaterialNodeKind kind, float x, float y)
{
    if (Nodes.size() >= MaxNodes || m_NextId + 32 >= MaxIdentity || !std::isfinite(x) || !std::isfinite(y))
    {
        return 0;
    }
    if (kind == Kind::Output && std::any_of(Nodes.begin(), Nodes.end(), [](const auto& node) {
            return node.Kind == Kind::Output;
        }))
    {
        return 0;
    }
    const auto& definition = Definition(kind);
    MaterialGraphNode node;
    node.Id = m_NextId++;
    node.Kind = kind;
    node.Name = definition.Name;
    node.Position = {x, y};
    switch (kind)
    {
        case Kind::ToonShading:
        case Kind::LiveToonShading:
            node.Value = {1.0f, 0.44f, 0.045f, 1.0f}; // Profile, threshold, softness, strength.
            break;
        case Kind::TextureCoordinate:
            node.Value = {1, 1, 0, 0}; // UTiling, VTiling
            break;
        case Kind::ComponentMask:
            node.Value = {1, 1, 0, 0}; // R, G
            break;
        case Kind::Constant4Vector:
            node.Value = {0, 0, 0, 1};
            break;
        case Kind::Group:
            node.Name = "Comment";
            node.Value = {0.30f, 0.42f, 0.60f, 1.0f}; // コメント色
            break;
        case Kind::StaticSwitch:
            node.Value = {1, 0, 0, 0}; // 既定は True
            break;
        case Kind::Pi:
            node.Value = {1, 0, 0, 0}; // Multiplier
            break;
        case Kind::Blend:
            node.Value = {static_cast<float>(MaterialBlendMode::Overlay), 0, 0, 0};
            break;
        case Kind::ProceduralNoise:
            node.Value = {0, 1337, 0, 0}; // Perlin、シード、タイルなし
            break;
        case Kind::FractalNoise:
            node.Value = {0, 0, 1337, 0}; // Perlin、fBm、シード、タイルなし
            break;
        case Kind::NoiseCombine:
            node.Value = {static_cast<float>(MaterialNoiseCombineMode::Mix), 1, 0, 0}; // Mix、0..1 に収める
            break;
        case Kind::ConvertToNormalHeight:
        case Kind::ConvertToHeight:
            node.Value = {0, 0, 0, 1}; // Height、輝度、反転なし
            break;
        case Kind::ConvertToNormal:
            node.Value = {1, 0, 0, 1}; // Normal、輝度、反転なし、Sobel
            break;
        case Kind::SolidTexture:
        case Kind::SolidPattern:
            node.Value = {static_cast<float>(MaterialSolidKind::Marble), 0, 0, 1337}; // 大理石、Perlin、fBm
            break;
        case Kind::TriplanarTexture:
            node.Value = {static_cast<float>(MaterialSamplerType::Color), 0, 0, 0};
            break;
        case Kind::ConvertToSolid:
            node.Value = {static_cast<float>(MaterialSolidConvertMethod::Stochastic),
                          static_cast<float>(MaterialSamplerType::Color), 1337, 0};
            break;
        case Kind::ConvertToTexture:
            node.Value = {static_cast<float>(MaterialSamplerType::Linear), 1, 0, 0}; // Linear、512px
            break;
        default:
            break;
    }
    for (size_t i = 0; i < definition.Inputs.size(); ++i)
    {
        node.InputPins.push_back(m_NextId++);
    }
    if (kind != Kind::Output && kind != Kind::Group)
    {
        node.OutputPin = m_NextId++;
    }
    if (kind == Kind::BreakVector || kind == Kind::DissolveEdge || kind == Kind::AtlasFrameBlend ||
        kind == Kind::ParticleAttribute || kind == Kind::UnpackORM)
    {
        const auto type = definition.OutputType == Type::Numeric ? Type::Vector4 : definition.OutputType;
        const int count = static_cast<int>(type);
        for (int component = 0; component < count; ++component)
        {
            node.SplitPins.push_back(m_NextId++);
        }
    }
    const auto id = node.Id;
    Nodes.push_back(std::move(node));
    ++Revision;
    return id;
}

const MaterialGraph* MaterialGraph::FindFunction(uint64_t id) const
{
    const auto found = std::find_if(Functions.begin(), Functions.end(),
                                    [id](const auto& function) { return function.FunctionId == id; });
    return found == Functions.end() ? nullptr : &*found;
}

MaterialGraph* MaterialGraph::FindFunction(uint64_t id)
{
    return const_cast<MaterialGraph*>(std::as_const(*this).FindFunction(id));
}

uint64_t MaterialGraph::ImportFunction(const MaterialGraph& body)
{
    if (Functions.size() >= MaxNodes || m_NextId >= MaxIdentity)
    {
        return 0;
    }
    const uint64_t id = m_NextId++;
    Functions.push_back(body);
    Functions.back().FunctionId = id;
    ++Revision;
    return id;
}

static void ReadFunctionPorts(const MaterialGraph& body, std::vector<MaterialFunctionPort>& inputs,
                              std::vector<MaterialFunctionPort>& outputs)
{
    inputs.clear();
    outputs.clear();
    for (const auto& port : body.Nodes)
    {
        if (port.Kind == Kind::FunctionInput)
        {
            inputs.push_back({port.Name, port.PortType});
        }
        else if (port.Kind == Kind::FunctionOutput)
        {
            outputs.push_back({port.Name, port.PortType});
        }
    }
}

void MaterialGraph::RefreshFunctionPorts(uint64_t id)
{
    if (const auto* body = FindFunction(id))
    {
        for (auto& call : Nodes)
        {
            if (call.Kind == Kind::FunctionCall && call.Reference == id)
            {
                ReadFunctionPorts(*body, call.FunctionInputs, call.FunctionOutputs);
            }
        }
    }
}

uint64_t MaterialGraph::AddFunctionCall(uint64_t function, float x, float y)
{
    const auto* body = FindFunction(function);
    if (!body)
    {
        return 0;
    }
    std::vector<MaterialFunctionPort> inputs;
    std::vector<MaterialFunctionPort> outputs;
    ReadFunctionPorts(*body, inputs, outputs);
    if (outputs.empty() || m_NextId + inputs.size() + outputs.size() + 32 >= MaxIdentity)
    {
        return 0;
    }
    const uint64_t id = AddNode(Kind::FunctionCall, x, y);
    auto* call = FindNode(id);
    if (!call)
    {
        return 0;
    }
    call->Reference = function;
    call->Name = body->FunctionName;
    call->FunctionInputs = std::move(inputs);
    call->FunctionOutputs = std::move(outputs);
    for (size_t i = 0; i < call->FunctionInputs.size(); ++i)
    {
        call->InputPins.push_back(m_NextId++);
    }
    for (size_t i = 1; i < call->FunctionOutputs.size(); ++i)
    {
        call->SplitPins.push_back(m_NextId++);
    }
    return id;
}

uint64_t MaterialGraph::AddNamedRerouteUsage(uint64_t declaration, float x, float y)
{
    const auto* source = FindNode(declaration);
    if (!source || source->Kind != Kind::NamedRerouteDeclaration)
    {
        return 0;
    }
    const uint64_t id = AddNode(Kind::NamedRerouteUsage, x, y);
    if (auto* usage = FindNode(id))
    {
        usage->Reference = declaration;
    }
    return id;
}

bool MaterialGraph::NeedsExpansion() const
{
    return std::any_of(Nodes.begin(), Nodes.end(), [](const auto& node) {
        return node.Kind == Kind::FunctionCall || node.Kind == Kind::NamedRerouteDeclaration ||
               node.Kind == Kind::NamedRerouteUsage;
    });
}

void MaterialGraph::CollectTextures(std::vector<AssetHandle>& textures) const
{
    for (const auto& node : Nodes)
    {
        if (UsesNodeTexture(node.Kind) && node.Texture)
        {
            textures.push_back(node.Texture);
        }
    }
    for (const auto& function : Functions)
    {
        function.CollectTextures(textures);
    }
}

bool MaterialGraph::Expand(MaterialGraph& result, std::string& error) const
{
    result = {};
    result.Nodes = Nodes;
    result.Links = Links;
    result.Settings = Settings;
    result.Revision = Revision;
    result.ParameterRevision = ParameterRevision;
    result.FunctionId = FunctionId;
    result.FunctionName = FunctionName;
    result.m_NextId = m_NextId;
    // Keep the parent node indices and pins stable for previews and for callers using the original graph.
    for (size_t i = 0; i < Nodes.size(); ++i)
    {
        const auto& node = Nodes[i];
        if (node.Kind == Kind::NamedRerouteDeclaration || node.Kind == Kind::NamedRerouteUsage)
        {
            auto& reroute = result.Nodes[i];
            reroute.Kind = Kind::Reroute;
            if (node.Kind == Kind::NamedRerouteUsage)
            {
                reroute.InputPins.push_back(result.m_NextId++);
                const auto* declaration = FindNode(node.Reference);
                if (declaration && declaration->Kind == Kind::NamedRerouteDeclaration)
                {
                    result.Links.push_back({result.m_NextId++, declaration->OutputPin, reroute.InputPins[0]});
                }
            }
            continue;
        }
        if (node.Kind != Kind::FunctionCall)
        {
            continue;
        }
        const auto* definition = FindFunction(node.Reference);
        MaterialGraph body;
        if (!definition || !definition->Expand(body, error))
        {
            if (error.empty())
            {
                error = "Material Function definition is missing.";
            }
            return false;
        }
        if (result.Nodes.size() + body.Nodes.size() - 1 > MaxNodes ||
            result.Links.size() + body.Links.size() > MaxLinks ||
            result.m_NextId + body.m_NextId >= MaxIdentity)
        {
            error = "The expanded material graph exceeds the node or link limit.";
            return false;
        }

        std::unordered_map<uint64_t, uint64_t> pins;
        size_t input = 0;
        size_t output = 0;
        for (auto& inner : body.Nodes)
        {
            inner.Id = result.m_NextId++;
            const bool localPort = inner.Reference == 0;
            const bool boundaryInput = inner.Kind == Kind::FunctionInput && localPort;
            const bool boundaryOutput = inner.Kind == Kind::FunctionOutput && localPort;
            if ((boundaryInput && input >= node.InputPins.size()) ||
                (boundaryOutput && output >= node.FunctionOutputs.size()))
            {
                error = "Material Function ports do not match the definition.";
                return false;
            }
            for (auto& pin : inner.InputPins)
            {
                const auto replacement = boundaryInput ? node.InputPins[input++] : result.m_NextId++;
                pins.emplace(pin, replacement);
                pin = replacement;
            }
            if (inner.OutputPin)
            {
                const auto replacement = boundaryOutput
                    ? (output == 0 ? node.OutputPin : node.SplitPins[output - 1]) : result.m_NextId++;
                pins.emplace(inner.OutputPin, replacement);
                inner.OutputPin = replacement;
            }
            for (auto& pin : inner.SplitPins)
            {
                const auto replacement = result.m_NextId++;
                pins.emplace(pin, replacement);
                pin = replacement;
            }
            if (boundaryInput || boundaryOutput)
            {
                inner.Reference = node.Id;
            }
            if (boundaryOutput && output++ == 0)
            {
                inner.Id = node.Id;
                result.Nodes[i] = std::move(inner);
            }
            else
            {
                result.Nodes.push_back(std::move(inner));
            }
        }
        for (const auto& link : body.Links)
        {
            result.Links.push_back({result.m_NextId++, pins.at(link.SourcePin), pins.at(link.TargetPin)});
        }
    }
    if (result.Nodes.size() > MaxNodes || result.Links.size() > MaxLinks || result.m_NextId > MaxIdentity)
    {
        error = "The expanded material graph exceeds the node or link limit.";
        return false;
    }
    return true;
}

uint64_t MaterialGraph::CollapseFunction(std::span<const uint64_t> selection, const std::string& name,
                                         std::string& error)
{
    std::unordered_set<uint64_t> selected(selection.begin(), selection.end());
    if (selected.size() < 2 || name.find_first_not_of(" \t\r\n") == std::string::npos)
    {
        error = "Select at least two nodes and enter a function name.";
        return 0;
    }
    MaterialGraph body;
    body.FunctionName = name;
    body.m_NextId = m_NextId;
    body.Settings = Settings;
    std::unordered_set<uint64_t> pins;
    std::unordered_set<uint64_t> outerDeclarations;
    std::vector<MaterialGraphLink> edges = Links;
    float left = std::numeric_limits<float>::max();
    float top = left;
    float right = -left;
    for (const auto& node : Nodes)
    {
        const bool inside = selected.contains(node.Id);
        if (!inside)
        {
            if (node.Kind == Kind::NamedRerouteUsage && selected.contains(node.Reference))
            {
                outerDeclarations.insert(node.Reference);
            }
            continue;
        }
        if (node.Kind == Kind::Output || node.Kind == Kind::FunctionInput || node.Kind == Kind::FunctionOutput)
        {
            error = "Graph interface nodes cannot be folded into a function.";
            return 0;
        }
        body.Nodes.push_back(node);
        if (node.Kind == Kind::NamedRerouteUsage && node.Reference && !selected.contains(node.Reference))
        {
            if (const auto* declaration = FindNode(node.Reference))
            {
                auto& usage = body.Nodes.back();
                usage.Kind = Kind::Reroute;
                usage.Reference = 0;
                usage.Name = declaration->Name;
                usage.InputPins.push_back(body.m_NextId++);
                pins.insert(usage.InputPins[0]);
                edges.push_back({0, declaration->OutputPin, usage.InputPins[0]});
            }
        }
        pins.insert(node.OutputPin);
        pins.insert(node.InputPins.begin(), node.InputPins.end());
        pins.insert(node.SplitPins.begin(), node.SplitPins.end());
        left = (std::min)(left, node.Position[0]);
        top = (std::min)(top, node.Position[1]);
        right = (std::max)(right, node.Position[0]);
        if (node.Kind == Kind::FunctionCall && !body.FindFunction(node.Reference))
        {
            if (const auto* nested = FindFunction(node.Reference))
            {
                body.Functions.push_back(*nested);
            }
        }
    }
    std::vector<uint64_t> inputs;
    std::vector<uint64_t> outputs;
    const auto appendUnique = [](auto& ports, uint64_t pin) {
        if (std::find(ports.begin(), ports.end(), pin) == ports.end())
        {
            ports.push_back(pin);
        }
    };
    for (const auto& link : edges)
    {
        const bool fromInside = pins.contains(link.SourcePin);
        const bool toInside = pins.contains(link.TargetPin);
        if (fromInside && toInside)
        {
            body.Links.push_back(link);
        }
        else if (fromInside)
        {
            appendUnique(outputs, link.SourcePin);
        }
        else if (toInside)
        {
            appendUnique(inputs, link.SourcePin);
        }
    }
    for (const auto& node : Nodes)
    {
        if (outerDeclarations.contains(node.Id))
        {
            appendUnique(outputs, node.OutputPin);
        }
    }
    if (outputs.empty())
    {
        // Disconnected selections expose their terminal values so they can be wired after folding.
        for (const auto& node : body.Nodes)
        {
            if (std::any_of(body.Links.begin(), body.Links.end(),
                            [&](const auto& link) { return node.OwnsOutput(link.SourcePin); }))
            {
                continue;
            }
            if (node.OutputPin && (node.SplitPins.empty() || node.Kind == Kind::CustomHLSL || node.Kind == Kind::FunctionCall))
            {
                if (PinOutputType(node.OutputPin) >= Type::Scalar && PinOutputType(node.OutputPin) <= Type::Vector4)
                {
                    outputs.push_back(node.OutputPin);
                }
            }
            outputs.insert(outputs.end(), node.SplitPins.begin(), node.SplitPins.end());
        }
    }
    if (outputs.empty())
    {
        error = "The selection has no numeric output.";
        return 0;
    }
    std::unordered_map<uint64_t, uint64_t> inputPorts;
    const auto addPorts = [&](const auto& ports, Kind kind, float x) {
        std::unordered_set<std::string> names;
        for (size_t i = 0; i < ports.size(); ++i)
        {
            const auto type = PinOutputType(ports[i]);
            if (type < Type::Scalar || type > Type::Vector4)
            {
                error = "Function boundaries support scalar and vector pins.";
                return false;
            }
            const uint64_t id = body.AddNode(kind, x, top + 92.0f * static_cast<float>(i));
            auto* port = body.FindNode(id);
            if (!port)
            {
                error = "The function exceeded the node limit.";
                return false;
            }
            port->PortType = type;
            const auto* source = FindPinNode(ports[i]);
            const std::string base = source ? source->Name : "Value";
            port->Name = base;
            for (size_t suffix = 2; !names.insert(port->Name).second; ++suffix)
            {
                port->Name = base + " " + std::to_string(suffix);
            }
            if (kind == Kind::FunctionInput)
            {
                inputPorts.emplace(ports[i], port->OutputPin);
            }
            else
            {
                body.Links.push_back({body.m_NextId++, ports[i], port->InputPins[0]});
            }
        }
        return true;
    };
    if (!addPorts(inputs, Kind::FunctionInput, left - 240.0f) ||
        !addPorts(outputs, Kind::FunctionOutput, right + 260.0f))
    {
        return 0;
    }
    for (const auto& link : edges)
    {
        const auto found = inputPorts.find(link.SourcePin);
        if (found != inputPorts.end() && pins.contains(link.TargetPin))
        {
            body.Links.push_back({body.m_NextId++, found->second, link.TargetPin});
        }
    }

    MaterialGraph candidate = *this;
    std::erase_if(candidate.Nodes, [&](const auto& node) { return selected.contains(node.Id); });
    std::erase_if(candidate.Links, [&](const auto& link) { return pins.contains(link.TargetPin); });
    const uint64_t definition = candidate.ImportFunction(body);
    const uint64_t callId = candidate.AddFunctionCall(definition, left, top);
    const auto* call = candidate.FindNode(callId);
    if (!call)
    {
        error = "The material graph exceeded the node limit.";
        return 0;
    }
    std::unordered_map<uint64_t, uint64_t> outputPins;
    for (size_t i = 0; i < outputs.size(); ++i)
    {
        outputPins.emplace(outputs[i], i == 0 ? call->OutputPin : call->SplitPins[i - 1]);
    }
    for (auto& link : candidate.Links)
    {
        if (const auto found = outputPins.find(link.SourcePin); found != outputPins.end())
        {
            link.SourcePin = found->second;
        }
    }
    for (size_t i = 0; i < inputs.size(); ++i)
    {
        candidate.Links.push_back({candidate.m_NextId++, inputs[i], call->InputPins[i]});
    }
    for (const auto& node : Nodes)
    {
        if (outerDeclarations.contains(node.Id))
        {
            candidate.Nodes.push_back(node);
            candidate.Links.push_back({candidate.m_NextId++, outputPins.at(node.OutputPin), node.InputPins[0]});
        }
    }
    MaterialGraph expanded;
    if (!candidate.Validate(error) || !candidate.Expand(expanded, error) || !expanded.Validate(error))
    {
        return 0;
    }
    *this = std::move(candidate);
    return callId;
}

MaterialGraphNode* MaterialGraph::FindNode(uint64_t id)
{
    for (auto& node : Nodes)
    {
        if (node.Id == id)
        {
            return &node;
        }
    }
    return nullptr;
}

const MaterialGraphNode* MaterialGraph::FindNode(uint64_t id) const
{
    for (const auto& node : Nodes)
    {
        if (node.Id == id)
        {
            return &node;
        }
    }
    return nullptr;
}

const MaterialGraphNode* MaterialGraph::FindPinNode(uint64_t pin, bool* input, size_t* index) const
{
    if (pin == 0)
    {
        return nullptr;
    }
    for (const auto& node : Nodes)
    {
        if (node.OutputPin == pin)
        {
            if (input)
            {
                *input = false;
            }
            if (index)
            {
                *index = 0;
            }
            return &node;
        }
        for (size_t i = 0; i < node.SplitPins.size(); ++i)
        {
            if (node.SplitPins[i] == pin)
            {
                if (input)
                {
                    *input = false;
                }
                if (index)
                {
                    *index = i + 1; // 0 = まとめた出力、1〜4 = 成分
                }
                return &node;
            }
        }
        for (size_t i = 0; i < node.InputPins.size(); ++i)
        {
            if (node.InputPins[i] == pin)
            {
                if (input)
                {
                    *input = true;
                }
                if (index)
                {
                    *index = i;
                }
                return &node;
            }
        }
    }
    return nullptr;
}

const MaterialGraphLink* MaterialGraph::RawInputLink(uint64_t pin) const
{
    for (const auto& link : Links)
    {
        if (link.TargetPin == pin)
        {
            return &link;
        }
    }
    return nullptr;
}

const MaterialGraphLink* MaterialGraph::InputLink(uint64_t pin) const
{
    const auto* link = RawInputLink(pin);
    if (!link || (Settings.Mode < 0 && Settings.ShadingModel != 0))
    {
        return link; // 旧グラフ（モード未設定）はすべてのピンが有効
    }
    for (const auto& node : Nodes)
    {
        if (node.Kind != Kind::Output)
        {
            continue;
        }
        for (size_t i = 0; i < node.InputPins.size(); ++i)
        {
            if (node.InputPins[i] == pin)
            {
                return IsOutputPinActive(i) ? link : nullptr;
            }
        }
        break;
    }
    return link;
}

MaterialGraphMode MaterialGraph::ModeFromMaterial(const MaterialAssetData& material)
{
    if (material.Transmission > 0.0f)
    {
        return MaterialGraphMode::Glass;
    }
    switch (material.Surface)
    {
        case MaterialSurface::Masked:
            return MaterialGraphMode::Masked;
        case MaterialSurface::Transparent:
            return MaterialGraphMode::Translucent;
        default:
            return MaterialGraphMode::Opaque;
    }
}

const char* MaterialGraph::OutputPinInactiveReason(MaterialOutputPin pin, const MaterialGraphSettings& settings)
{
    using Pin = MaterialOutputPin;
    if (pin == Pin::ShadingStrength && settings.ShadingModel == 0)
    {
        return "Shading Model が Default Lit のときは使えません";
    }
    if (settings.Mode < 0)
    {
        return nullptr;
    }
    const auto mode = static_cast<MaterialGraphMode>(std::clamp(settings.Mode, 0, 3));
    const bool glassPin = pin == Pin::IOR || pin == Pin::Transmission || pin == Pin::TransmissionRoughness ||
                          pin == Pin::Thickness || pin == Pin::Absorption;
    const bool pomPin = pin == Pin::Height || pin == Pin::ParallaxDepth || pin == Pin::ParallaxSteps || pin == Pin::POM;
    switch (mode)
    {
        case MaterialGraphMode::Opaque:
            if (pin == Pin::Opacity || pin == Pin::OpacityMask)
            {
                return "Opaque では使えません（Masked / Translucent / Glass にしてください）";
            }
            if (glassPin)
            {
                return "屈折 / 透過は Glass モードだけで使えます";
            }
            break;
        case MaterialGraphMode::Masked:
            if (pin == Pin::Opacity)
            {
                return "Masked では Opacity Mask を使います";
            }
            if (glassPin)
            {
                return "屈折 / 透過は Glass モードだけで使えます";
            }
            break;
        case MaterialGraphMode::Translucent:
            if (pin == Pin::OpacityMask)
            {
                return "Translucent では Opacity を使います";
            }
            if (pomPin)
            {
                return "POM（Height / Parallax）は不透明（Opaque / Masked）だけで使えます";
            }
            if (glassPin)
            {
                return "屈折 / 透過は Glass モードだけで使えます";
            }
            break;
        case MaterialGraphMode::Glass:
            if (pin == Pin::OpacityMask)
            {
                return "Glass では Opacity を使います";
            }
            if (pomPin)
            {
                return "POM（Height / Parallax）は不透明（Opaque / Masked）だけで使えます";
            }
            break;
        default:
            break;
    }
    return nullptr;
}

bool MaterialGraph::IsOutputPinActive(MaterialOutputPin pin, const MaterialGraphSettings& settings)
{
    return OutputPinInactiveReason(pin, settings) == nullptr;
}

bool MaterialGraph::IsOutputPinActive(size_t index) const
{
    return index >= static_cast<size_t>(MaterialOutputPin::Count) ||
           IsOutputPinActive(static_cast<MaterialOutputPin>(index), Settings);
}

void MaterialGraph::SetMode(MaterialGraphMode mode)
{
    Settings.Mode = std::clamp(static_cast<int>(mode), 0, 3);
    switch (mode)
    {
        case MaterialGraphMode::Opaque:
            Settings.Surface = 0;
            break;
        case MaterialGraphMode::Masked:
            Settings.Surface = 1;
            break;
        default:
            Settings.Surface = 2;
            break;
    }
    ++Revision;
}

bool MaterialGraph::RemoveNode(uint64_t id)
{
    const auto* node = FindNode(id);
    if (!node || node->Kind == Kind::Output || node->Kind == Kind::FunctionInput || node->Kind == Kind::FunctionOutput)
    {
        return false;
    }
    std::unordered_set<uint64_t> pins(node->InputPins.begin(), node->InputPins.end());
    pins.insert(node->OutputPin);
    pins.insert(node->SplitPins.begin(), node->SplitPins.end());
    std::erase_if(Links, [&](const auto& link) {
        return pins.contains(link.SourcePin) || pins.contains(link.TargetPin);
    });
    std::erase_if(Nodes, [&](const auto& candidate) {
        return candidate.Id == id;
    });
    for (auto& usage : Nodes)
    {
        if (usage.Kind == Kind::NamedRerouteUsage && usage.Reference == id)
        {
            usage.Reference = 0;
        }
    }
    ++Revision;
    return true;
}

bool MaterialGraph::RemoveLink(uint64_t id)
{
    if (std::erase_if(Links, [&](const auto& link) {
            return link.Id == id;
        }) == 0)
    {
        return false;
    }
    ++Revision;
    return true;
}

bool MaterialGraph::Reaches(uint64_t start, uint64_t target) const
{
    std::vector<uint64_t> pending{start};
    std::unordered_set<uint64_t> visited;
    while (!pending.empty())
    {
        const auto current = pending.back();
        pending.pop_back();
        if (current == target)
        {
            return true;
        }
        if (!visited.insert(current).second)
        {
            continue;
        }
        const auto* node = FindNode(current);
        if (!node)
        {
            continue;
        }
        if (node->Kind == Kind::NamedRerouteDeclaration)
        {
            for (const auto& usage : Nodes)
            {
                if (usage.Kind == Kind::NamedRerouteUsage && usage.Reference == current)
                {
                    pending.push_back(usage.Id);
                }
            }
        }
        for (const auto& link : Links)
        {
            if (node->OwnsOutput(link.SourcePin))
            {
                const auto* downstream = FindPinNode(link.TargetPin);
                if (downstream)
                {
                    pending.push_back(downstream->Id);
                }
            }
        }
    }
    return false;
}

bool MaterialGraph::UsesCustomHlsl(uint64_t target, bool pixelDiscardOnly) const
{
    if (NeedsExpansion())
    {
        MaterialGraph expanded;
        std::string error;
        return Expand(expanded, error) && expanded.UsesCustomHlsl(target, pixelDiscardOnly);
    }
    if (!target)
    {
        const auto output = std::find_if(Nodes.begin(), Nodes.end(), [](const auto& node) { return node.Kind == Kind::Output; });
        target = output == Nodes.end() ? 0 : output->Id;
    }
    std::vector<uint64_t> pending{target};
    std::unordered_set<uint64_t> visited;
    while (!pending.empty())
    {
        const auto id = pending.back();
        pending.pop_back();
        const auto* node = FindNode(id);
        if (!node || !visited.insert(id).second)
        {
            continue;
        }
        if (node->Kind == Kind::CustomHLSL && (!pixelDiscardOnly || node->Custom.PixelDiscard))
        {
            return true;
        }
        const size_t inputCount = node->Kind == Kind::Output
            ? (std::min)(node->InputPins.size(), static_cast<size_t>(MaterialOutputPin::Shading))
            : node->InputPins.size();
        for (size_t i = 0; i < inputCount; ++i)
        {
            if ((node->Kind == Kind::ConvertToTexture || node->Kind == Kind::ConvertToSolid) && node->Texture && i == 0)
            {
                continue;
            }
            if (node->Kind == Kind::StaticSwitch && i != (node->Value[0] > 0.5f ? 0u : 1u))
            {
                continue;
            }
            if (const auto* link = InputLink(node->InputPins[i]))
            {
                if (const auto* source = FindPinNode(link->SourcePin))
                {
                    pending.push_back(source->Id);
                }
            }
        }
    }
    return false;
}

void MaterialGraph::AddCustomPin(MaterialGraphNode& node, bool output)
{
    auto& pins = output ? node.SplitPins : node.InputPins;
    if (output)
    {
        node.Custom.Outputs.push_back({"Output" + std::to_string(m_NextId), Type::Scalar});
    }
    else
    {
        node.Custom.Inputs.push_back("Input" + std::to_string(m_NextId));
    }
    pins.push_back(m_NextId++);
}

void MaterialGraph::RemoveCustomPin(MaterialGraphNode& node, bool output, size_t index)
{
    auto& pins = output ? node.SplitPins : node.InputPins;
    const auto pin = pins[index];
    std::erase_if(Links, [pin](const auto& link) { return link.SourcePin == pin || link.TargetPin == pin; });
    pins.erase(pins.begin() + index);
    if (output)
    {
        node.Custom.Outputs.erase(node.Custom.Outputs.begin() + index);
    }
    else
    {
        node.Custom.Inputs.erase(node.Custom.Inputs.begin() + index);
    }
}

MaterialGraphType MaterialGraph::InputType(const MaterialGraphNode& node, size_t index)
{
    if (node.Kind == Kind::FunctionCall)
    {
        return node.FunctionInputs[index].Type;
    }
    if (node.Kind == Kind::FunctionInput || node.Kind == Kind::FunctionOutput)
    {
        return node.PortType;
    }
    return node.Kind == Kind::CustomHLSL ? Type::Numeric : Definition(node.Kind).Inputs[index].Type;
}

MaterialGraphType MaterialGraph::OutputType(uint64_t id, std::vector<uint64_t>& visiting) const
{
    const auto* node = FindNode(id);
    if (!node || std::find(visiting.begin(), visiting.end(), id) != visiting.end())
    {
        return Type::Numeric;
    }
    if (node->Kind == Kind::CustomHLSL)
    {
        return node->Custom.OutputType;
    }
    if (node->Kind == Kind::FunctionCall)
    {
        return node->FunctionOutputs.empty() ? Type::Scalar : node->FunctionOutputs[0].Type;
    }
    if (node->Kind == Kind::FunctionInput || node->Kind == Kind::FunctionOutput)
    {
        return node->PortType;
    }
    if (node->Kind == Kind::NamedRerouteUsage)
    {
        visiting.push_back(id);
        const auto* declaration = FindNode(node->Reference);
        const auto type = declaration && declaration->Kind == Kind::NamedRerouteDeclaration
            ? OutputType(declaration->Id, visiting) : Type::Scalar;
        visiting.pop_back();
        return type;
    }
    const auto& definition = Definition(node->Kind);
    if (definition.OutputType != Type::Numeric)
    {
        return definition.OutputType;
    }
    auto linkedType = [&](size_t input, Type fallback) {
        const auto* link = input < node->InputPins.size() ? InputLink(node->InputPins[input]) : nullptr;
        const auto* source = link ? FindPinNode(link->SourcePin) : nullptr;
        return source ? SourcePinType(link->SourcePin, visiting) : fallback;
    };
    if (node->Kind == Kind::ConvertToNormalHeight)
    {
        return node->Value[0] > 0.5f ? Type::Vector3 : Type::Scalar;
    }
    if (node->Kind == Kind::StaticSwitch)
    {
        visiting.push_back(id);
        const size_t selected = node->Value[0] > 0.5f ? 0 : 1;
        const Type result = linkedType(selected, Type::Scalar);
        visiting.pop_back();
        return result;
    }
    if (node->Kind == Kind::AppendVector)
    {
        visiting.push_back(id);
        const int count = Dimensions(linkedType(0, Type::Scalar)) + Dimensions(linkedType(1, Type::Scalar));
        visiting.pop_back();
        return static_cast<Type>(std::clamp(count, 1, 4));
    }
    if (node->Kind == Kind::ComponentMask)
    {
        int count = 0;
        for (float flag : node->Value)
        {
            count += flag > 0.5f ? 1 : 0;
        }
        return static_cast<Type>(std::clamp(count, 1, 4));
    }
    visiting.push_back(id);
    Type result = Type::Scalar;
    for (const auto pin : node->InputPins)
    {
        const auto* link = InputLink(pin);
        const auto* source = link ? FindPinNode(link->SourcePin) : nullptr;
        if (source)
        {
            result = static_cast<Type>(
                (std::max)(static_cast<int>(result), static_cast<int>(SourcePinType(link->SourcePin, visiting))));
        }
    }
    visiting.pop_back();
    return result;
}

MaterialGraphType MaterialGraph::ResolveOutputType(uint64_t node) const
{
    std::vector<uint64_t> visiting;
    return OutputType(node, visiting);
}

MaterialGraphType MaterialGraph::SourcePinType(uint64_t pin, std::vector<uint64_t>& visiting) const
{
    size_t index = 0;
    const auto* node = FindPinNode(pin, nullptr, &index);
    if (!node)
    {
        return Type::Numeric;
    }
    if (index > 0 && node->Kind == Kind::CustomHLSL)
    {
        return node->Custom.Outputs[index - 1].Type;
    }
    if (index > 0 && node->Kind == Kind::FunctionCall)
    {
        return node->FunctionOutputs[index].Type;
    }
    if (index > 0)
    {
        return Type::Scalar; // 分割した成分
    }
    return OutputType(node->Id, visiting);
}

int MaterialGraph::OutputComponent(uint64_t pin) const
{
    bool input = false;
    size_t index = 0;
    const auto* node = FindPinNode(pin, &input, &index);
    return node && node->Kind != Kind::CustomHLSL && node->Kind != Kind::FunctionCall && !input && index > 0
        ? static_cast<int>(index) - 1 : -1;
}

MaterialGraphType MaterialGraph::PinOutputType(uint64_t pin) const
{
    std::vector<uint64_t> visiting;
    return SourcePinType(pin, visiting);
}

bool MaterialGraph::CanSplitOutput(uint64_t id) const
{
    const auto* node = FindNode(id);
    if (node && (node->Kind == Kind::FunctionCall || node->Kind == Kind::FunctionInput ||
                 node->Kind == Kind::FunctionOutput || node->Kind == Kind::NamedRerouteDeclaration ||
                 node->Kind == Kind::NamedRerouteUsage))
    {
        return false;
    }
    if (!node || node->Kind == Kind::CustomHLSL || !node->SplitPins.empty() || node->OutputPin == 0 || node->Kind == Kind::Reroute ||
        node->Kind == Kind::Output || node->Kind == Kind::Group)
    {
        return false;
    }
    const int count = static_cast<int>(ResolveOutputType(id));
    return count >= 2 && count <= 4;
}

bool MaterialGraph::SplitOutput(uint64_t id, std::string& error, int forcedCount)
{
    const auto* target = FindNode(id);
    const bool forced = forcedCount >= 2 && forcedCount <= 4 && target && target->SplitPins.empty() &&
                        target->OutputPin != 0 && target->Kind != Kind::CustomHLSL && target->Kind != Kind::Reroute &&
                        Definition(target->Kind).OutputType != Type::Shading;
    if (!forced && !CanSplitOutput(id))
    {
        error = "float2 以上の出力だけ分割できます。";
        return false;
    }
    const int count = forced ? forcedCount : static_cast<int>(ResolveOutputType(id));
    if (m_NextId + count >= MaxIdentity)
    {
        error = "ピンの上限に達しています。";
        return false;
    }
    auto* node = FindNode(id);
    const uint64_t output = node->OutputPin;
    std::erase_if(Links, [&](const auto& link) {
        return link.SourcePin == output;
    });
    for (int component = 0; component < count; ++component)
    {
        node->SplitPins.push_back(m_NextId++);
    }
    ++Revision;
    return true;
}

bool MaterialGraph::RecombineOutput(uint64_t id)
{
    auto* node = FindNode(id);
    if (!node || node->SplitPins.empty() || node->Kind == Kind::BreakVector || node->Kind == Kind::UnpackORM ||
        node->Kind == Kind::FunctionCall ||
        node->Kind == Kind::CustomHLSL)
    {
        return false;
    }
    const std::unordered_set<uint64_t> pins(node->SplitPins.begin(), node->SplitPins.end());
    std::erase_if(Links, [&](const auto& link) {
        return pins.contains(link.SourcePin);
    });
    node->SplitPins.clear();
    ++Revision;
    return true;
}

bool MaterialGraph::IsPinValueEditable(MaterialNodeKind kind, size_t input)
{
    // 定数の成分ピンは node.Value[i] を直接編集する（PinValues は使わない）
    if (IsComponentConstant(kind) || kind == Kind::Reroute || kind == Kind::Group || kind == Kind::NoiseLayers ||
        kind == Kind::NamedRerouteDeclaration || kind == Kind::FunctionInput || kind == Kind::FunctionOutput ||
        kind == Kind::BreakVector)
    {
        return false;
    }
    const auto& definition = Definition(kind);
    if (input >= definition.Inputs.size())
    {
        return false;
    }
    const auto type = definition.Inputs[input].Type;
    if (type != Type::Scalar && type != Type::Numeric)
    {
        return false;
    }
    if (kind == Kind::Output && (input == static_cast<size_t>(MaterialOutputPin::Displacement) ||
                                 input == static_cast<size_t>(MaterialOutputPin::CaveVoid)))
    {
        return false;
    }
    // UV / Time / World Position を既定で使うピンには出さない（UE と同じ）
    switch (kind)
    {
        case Kind::Panner:
        case Kind::Rotator:
            return input >= 2;
        case Kind::RenderRadialPulse:
            return input >= 2;
        case Kind::RenderFlowUV:
        case Kind::FlowMap:
            return input != 2;
        case Kind::LoopPhase:
        case Kind::SinePulse:
        case Kind::SteppedTime:
        case Kind::TextureSample:
        case Kind::FlipbookUV:
        case Kind::ParallaxOcclusionMapping:
            return input != 0;
        case Kind::BumpOffset:
        case Kind::RotateAboutAxis:
            return input != 3;
        default:
            return true;
    }
}

bool MaterialGraph::IsComponentConstant(MaterialNodeKind kind)
{
    return kind == Kind::Constant || kind == Kind::Constant2Vector || kind == Kind::Constant3Vector ||
           kind == Kind::Constant4Vector;
}

bool MaterialGraph::HasConnectedComponent(const MaterialGraphNode& node) const
{
    if (!IsComponentConstant(node.Kind))
    {
        return false;
    }
    for (const auto pin : node.InputPins)
    {
        if (InputLink(pin))
        {
            return true;
        }
    }
    return false;
}

bool MaterialGraph::IsPinVectorEditable(MaterialNodeKind kind, size_t input)
{
    if (kind == Kind::CaveTunnel || kind == Kind::CaveChamber || kind == Kind::WorldBoxMask)
    {
        return input == 1 || input == 2;
    }
    if (kind == Kind::HeightColorRamp)
    {
        return input >= 3 && input <= 5;
    }
    if (kind == Kind::ColorMask)
    {
        return input == 1;
    }
    if (kind != Kind::Output || input == static_cast<size_t>(MaterialOutputPin::POM) ||
        input == static_cast<size_t>(MaterialOutputPin::Displacement))
    {
        return false;
    }
    const auto& definition = Definition(kind);
    if (input >= definition.Inputs.size())
    {
        return false;
    }
    const auto type = definition.Inputs[input].Type;
    return type == Type::Vector2 || type == Type::Vector3 || type == Type::Vector4;
}

bool MaterialGraph::HasPinVector(const MaterialGraphNode& node, size_t input)
{
    return input < node.PinVectors.size() && std::isfinite(node.PinVectors[input][0]);
}

bool MaterialGraph::ClearPinOverride(MaterialGraphNode& node, size_t input)
{
    bool cleared = false;
    if (HasPinValue(node, input))
    {
        node.PinValues[input] = std::numeric_limits<float>::quiet_NaN();
        cleared = true;
    }
    if (HasPinVector(node, input))
    {
        node.PinVectors[input].fill(std::numeric_limits<float>::quiet_NaN());
        cleared = true;
    }
    return cleared;
}

bool MaterialGraph::HasOutputDirectValue(const MaterialGraphNode& output, size_t input) const
{
    if (output.Kind != Kind::Output || input >= output.InputPins.size() || InputLink(output.InputPins[input]) ||
        !IsOutputPinActive(input))
    {
        return false;
    }
    return (IsPinValueEditable(output.Kind, input) && HasPinValue(output, input)) ||
           (IsPinVectorEditable(output.Kind, input) && HasPinVector(output, input));
}

bool MaterialGraph::HasPinValue(const MaterialGraphNode& node, size_t input)
{
    return input < node.PinValues.size() && std::isfinite(node.PinValues[input]);
}

std::array<float, 4> MaterialGraph::UnconnectedInputValue(const MaterialGraphNode& node, size_t input)
{
    if (node.Kind == Kind::FunctionCall)
    {
        return {};
    }
    const auto& definition = Definition(node.Kind);
    std::array<float, 4> value{};
    if (input < definition.Inputs.size())
    {
        value = definition.Inputs[input].Default;
    }
    if (IsComponentConstant(node.Kind) && input < definition.Inputs.size() && input < node.Value.size())
    {
        value.fill(node.Value[input]); // 未接続の成分 = ノード上の値
        return value;
    }
    if (HasPinVector(node, input) && IsPinVectorEditable(node.Kind, input))
    {
        value = node.PinVectors[input]; // Material Output の色 / 法線の直値
        return value;
    }
    if (HasPinValue(node, input) && IsPinValueEditable(node.Kind, input))
    {
        value.fill(node.PinValues[input]); // Numeric の入力はスカラーとしてブロードキャストされる
    }
    return value;
}

bool MaterialGraph::CanConnect(uint64_t source, uint64_t target, std::string& error) const
{
    error.clear();
    bool sourceInput = false;
    bool targetInput = false;
    size_t inputIndex = 0;
    const auto* sourceNode = FindPinNode(source, &sourceInput);
    const auto* targetNode = FindPinNode(target, &targetInput, &inputIndex);
    if (!sourceNode || !targetNode || sourceInput || !targetInput)
    {
        error = "Connect an output pin to an input pin.";
        return false;
    }
    if (sourceNode->Id == targetNode->Id || Reaches(targetNode->Id, sourceNode->Id))
    {
        // Inputs can feed different outputs of a call. Check the lowered dependencies if treating the call
        // as a single node makes a path appear cyclic.
        MaterialGraph expanded;
        if (Functions.empty() || !Expand(expanded, error))
        {
            if (error.empty())
            {
                error = "This connection would create a cycle.";
            }
            return false;
        }
        return expanded.CanConnect(source, target, error);
    }
    // 分割中のノードは成分ピンからだけ繋げる（まとめた出力は隠れている。Break Vector は常に分割）
    if (sourceNode->Kind != Kind::CustomHLSL && sourceNode->Kind != Kind::FunctionCall &&
        !sourceNode->SplitPins.empty() && source == sourceNode->OutputPin)
    {
        error = "This output is split. Connect from the X / Y / Z / W pins.";
        return false;
    }
    if ((targetNode->Kind == Kind::FunctionInput && targetNode->Reference == 0) ||
        (sourceNode->Kind == Kind::FunctionOutput && sourceNode->Reference == 0))
    {
        error = "Connect to the visible side of a function port.";
        return false;
    }
    const bool displacementPin = targetNode->Kind == Kind::Output &&
                                 inputIndex == static_cast<size_t>(MaterialOutputPin::Displacement);
    const bool displacementNode = sourceNode->Kind == Kind::DisplacementMapping;
    if (displacementNode && (!displacementPin || source != sourceNode->OutputPin))
    {
        error = "Connect the Displacement Mapping node directly to Material Output > Displacement Mapping.";
        return false;
    }
    if (targetNode->Kind == Kind::Output && inputIndex == static_cast<size_t>(MaterialOutputPin::POM) &&
        (sourceNode->Kind != Kind::ParallaxOcclusionMapping || source != sourceNode->OutputPin))
    {
        error = "Connect the Parallax Occlusion Mapping node directly to Material Output > POM.";
        return false;
    }
    std::vector<uint64_t> visiting;
    const Type sourceType = SourcePinType(source, visiting);
    const bool customObject = targetNode->Kind == Kind::CustomHLSL &&
                              (sourceType == Type::TextureObject || sourceType == Type::MaterialAttributes);
    if (!customObject &&
        !Compatible(sourceType, InputType(*targetNode, inputIndex)))
    {
        error = "Pin types are incompatible. Scalars may broadcast; vectors must have matching dimensions.";
        return false;
    }
    return true;
}

bool MaterialGraph::CanConnectActive(uint64_t source, uint64_t target, std::string& error) const
{
    if (!CanConnect(source, target, error))
    {
        return false;
    }
    size_t index = 0;
    const auto* node = FindPinNode(target, nullptr, &index);
    if (node && node->Kind == Kind::Output)
    {
        if (const char* reason = OutputPinInactiveReason(static_cast<MaterialOutputPin>(index), Settings))
        {
            error = reason;
            return false;
        }
    }
    return true;
}

bool MaterialGraph::Connect(uint64_t source, uint64_t target, std::string& error)
{
    if (Links.size() >= MaxLinks || m_NextId >= MaxIdentity || !CanConnect(source, target, error))
    {
        return false;
    }
    MaterialGraph candidate = *this;
    std::erase_if(candidate.Links, [&](const auto& link) {
        return link.TargetPin == target;
    });
    candidate.Links.push_back({candidate.m_NextId++, source, target});
    if (!candidate.Validate(error))
    {
        return false;
    }
    ++candidate.Revision;
    *this = std::move(candidate);
    return true;
}

void MaterialGraph::ApplyShading(MaterialAssetData& material) const
{
    material.ToonShading = 0;
    material.ToonShadowThreshold = 0.44f;
    material.ToonShadowSoftness = 0.045f;
    material.ToonShadowStrength = 1.0f;
    for (const auto& output : Nodes)
    {
        const size_t input = static_cast<size_t>(MaterialOutputPin::Shading);
        if (output.Kind != Kind::Output || input >= output.InputPins.size())
        {
            continue;
        }
        const auto* link = InputLink(output.InputPins[input]);
        const auto* node = link ? FindPinNode(link->SourcePin) : nullptr;
        if (!node || (node->Kind != Kind::ToonShading && node->Kind != Kind::LiveToonShading))
        {
            return;
        }
        material.ToonShading = 1;
        if (node->Kind == Kind::LiveToonShading)
        {
            material.ToonShading = 2 + static_cast<uint32_t>(std::clamp(node->Value[0], 0.0f, 2.0f));
        }
        material.ToonShadowThreshold = std::clamp(node->Value[1], 0.0f, 1.0f);
        material.ToonShadowSoftness = std::clamp(node->Value[2], 0.001f, 1.0f);
        material.ToonShadowStrength = std::clamp(node->Value[3], 0.0f, 1.0f);
        return;
    }
}

bool MaterialGraph::Validate(std::string& error) const
{
    error.clear();
    return ValidateGraph(error, 0);
}

bool MaterialGraph::ValidateGraph(std::string& error, int depth) const
{
    if (depth > 32)
    {
        error = "Material Functions are nested too deeply.";
        return false;
    }
    if (Nodes.size() > MaxNodes || Links.size() > MaxLinks || Functions.size() > MaxNodes)
    {
        error = "The material graph exceeds the node or link limit.";
        return false;
    }
    std::unordered_set<uint64_t> ids;
    size_t outputs = 0;
    const auto unique = [&](uint64_t id) {
        return id > 0 && id <= MaxIdentity && ids.insert(id).second;
    };
    for (const auto& function : Functions)
    {
        if (!unique(function.FunctionId) || !function.ValidateGraph(error, depth + 1))
        {
            if (error.empty())
            {
                error = "Invalid Material Function definition.";
            }
            return false;
        }
    }
    size_t functionOutputs = 0;
    for (const auto& node : Nodes)
    {
        const auto& definition = Definition(node.Kind);
        const bool custom = node.Kind == Kind::CustomHLSL;
        const bool call = node.Kind == Kind::FunctionCall;
        const auto inputCount = custom ? node.Custom.Inputs.size() :
                                call ? node.FunctionInputs.size() : definition.Inputs.size();
        if (!unique(node.Id) || node.InputPins.size() != inputCount || definition.Kind != node.Kind)
        {
            error = "Invalid node identity, kind or pin count.";
            return false;
        }
        if (node.Kind == Kind::Output)
        {
            ++outputs;
        }
        if (node.Kind == Kind::FunctionInput || node.Kind == Kind::FunctionOutput)
        {
            if (node.PortType < Type::Scalar || node.PortType > Type::Vector4 ||
                (node.Reference == 0 && FunctionId == 0))
            {
                error = "Invalid Material Function port type or scope.";
                return false;
            }
            functionOutputs += node.Kind == Kind::FunctionOutput && node.Reference == 0 ? 1 : 0;
        }
        if (node.Kind == Kind::NamedRerouteUsage && node.Reference)
        {
            const auto* declaration = FindNode(node.Reference);
            if (!declaration || declaration->Kind != Kind::NamedRerouteDeclaration)
            {
                error = "Invalid Named Reroute declaration.";
                return false;
            }
        }
        if ((node.Kind == Kind::Output || node.Kind == Kind::Group) && node.OutputPin != 0)
        {
            error = "Material Output and comment groups cannot have output pins.";
            return false;
        }
        for (const auto pin : node.InputPins)
        {
            if (!unique(pin))
            {
                error = "Duplicate input pin identity.";
                return false;
            }
        }
        if (node.Kind != Kind::Output && node.Kind != Kind::Group && !unique(node.OutputPin))
        {
            error = "Invalid output pin identity.";
            return false;
        }
        const auto customOutputType = [](Type type) {
            return (type >= Type::Scalar && type <= Type::Vector4) || type == Type::MaterialAttributes;
        };
        if (custom && (node.SplitPins.size() != node.Custom.Outputs.size() || !customOutputType(node.Custom.OutputType) ||
                       std::any_of(node.Custom.Outputs.begin(), node.Custom.Outputs.end(),
                                   [&](const auto& output) { return !customOutputType(output.Type); })))
        {
            error = "Invalid CustomHLSL output properties.";
            return false;
        }
        if (call)
        {
            const auto* body = FindFunction(node.Reference);
            std::vector<MaterialFunctionPort> inputs;
            std::vector<MaterialFunctionPort> outputs;
            if (body)
            {
                ReadFunctionPorts(*body, inputs, outputs);
            }
            const auto samePorts = [](const auto& a, const auto& b) {
                return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](const auto& first, const auto& second) {
                    return first.Name == second.Name && first.Type == second.Type;
                });
            };
            if (!body || outputs.empty() || node.SplitPins.size() + 1 != outputs.size() ||
                !samePorts(inputs, node.FunctionInputs) || !samePorts(outputs, node.FunctionOutputs))
            {
                error = "Material Function call ports do not match the definition.";
                return false;
            }
        }
        if (!custom && !call && (node.SplitPins.size() > 4 || ((node.Kind == Kind::Output || node.Kind == Kind::Group ||
                                           node.Kind == Kind::Reroute || definition.OutputType == Type::Shading) &&
                                          !node.SplitPins.empty())))
        {
            error = "Invalid split output pins.";
            return false;
        }
        if (node.Kind == Kind::UnpackORM && node.SplitPins.size() != 3)
        {
            error = "Unpack ORM requires three channel outputs.";
            return false;
        }
        for (const auto pin : node.SplitPins)
        {
            if (!unique(pin))
            {
                error = "Duplicate split pin identity.";
                return false;
            }
        }
        for (const float value : node.Value)
        {
            if (!std::isfinite(value))
            {
                error = "Non-finite node value.";
                return false;
            }
        }
        for (const float value : node.Position)
        {
            if (!std::isfinite(value))
            {
                error = "Non-finite node position.";
                return false;
            }
        }
        for (const float value : node.GroupSize)
        {
            if (!std::isfinite(value) || value <= 0)
            {
                error = "Invalid group size.";
                return false;
            }
        }
    }
    if ((!FunctionId && outputs != 1) || (FunctionId && (outputs != 0 || functionOutputs == 0)))
    {
        error = FunctionId ? "A function graph requires at least one Function Output."
                           : "A material graph must have exactly one Material Output.";
        return false;
    }
    std::unordered_set<uint64_t> targets;
    for (const auto& node : Nodes)
    {
        if (node.Kind == Kind::AppendVector)
        {
            std::vector<uint64_t> visiting;
            int count = 0;
            for (const auto pin : node.InputPins)
            {
                const auto* link = InputLink(pin);
                const auto* source = link ? FindPinNode(link->SourcePin) : nullptr;
                count += source ? Dimensions(SourcePinType(link->SourcePin, visiting)) : 1;
            }
            if (count > 4)
            {
                error = "Append: the combined vector exceeds 4 components.";
                return false;
            }
        }
    }
    for (const auto& link : Links)
    {
        if (!unique(link.Id) || !targets.insert(link.TargetPin).second ||
            !CanConnect(link.SourcePin, link.TargetPin, error))
        {
            if (error.empty())
            {
                error = "Duplicate link identity or multiple connections to one input.";
            }
            return false;
        }
    }
    for (const auto& node : Nodes)
    {
        if (Definition(node.Kind).OutputType != Type::Numeric || node.Kind == Kind::Output ||
            node.Kind == Kind::AppendVector || node.Kind == Kind::ComponentMask || IsConvertTextureNode(node.Kind))
        {
            continue;
        }
        Type vectorType = Type::Scalar;
        for (const auto pin : node.InputPins)
        {
            const auto* link = InputLink(pin);
            const auto* source = link ? FindPinNode(link->SourcePin) : nullptr;
            if (!source)
            {
                continue;
            }
            std::vector<uint64_t> visiting;
            const auto type = SourcePinType(link->SourcePin, visiting);
            if (type != Type::Scalar)
            {
                if (vectorType != Type::Scalar && vectorType != type)
                {
                    error = "Arithmetic vector inputs must have matching dimensions.";
                    return false;
                }
                vectorType = type;
            }
        }
    }
    return true;
}

Json::Value MaterialGraph::ToJson() const
{
    Json::Value document(Json::objectValue);
    document["version"] = 1;
    document["nodeNames"] = 2; // 2：Object Position = オブジェクト原点（旧 Object Position は Local Position）
    document["nodes"] = Json::Value(Json::arrayValue);
    document["links"] = Json::Value(Json::arrayValue);
    if (FunctionId)
    {
        document["functionId"] = Json::UInt64(FunctionId);
        document["functionName"] = FunctionName;
    }
    for (const auto& function : Functions)
    {
        document["functions"].append(function.ToJson());
    }
    for (const auto& node : Nodes)
    {
        Json::Value value(Json::objectValue);
        value["id"] = Json::UInt64(node.Id);
        value["kind"] = Definition(node.Kind).Name;
        value["name"] = node.Name;
        if (node.Reference)
        {
            value["reference"] = Json::UInt64(node.Reference);
        }
        if (node.Kind == Kind::FunctionInput || node.Kind == Kind::FunctionOutput)
        {
            value["portType"] = static_cast<int>(node.PortType);
        }
        value["texture"] = FormatAssetHandle(node.Texture);
        value["output"] = Json::UInt64(node.OutputPin);
        value["inputs"] = Json::Value(Json::arrayValue);
        for (const auto pin : node.InputPins)
        {
            value["inputs"].append(Json::UInt64(pin));
        }
        for (const float component : node.Value)
        {
            value["value"].append(component);
        }
        for (const float component : node.Position)
        {
            value["position"].append(component);
        }
        for (const float component : node.GroupSize)
        {
            value["size"].append(component);
        }
        if (node.Kind == Kind::CustomHLSL)
        {
            auto& custom = value["customHlsl"];
            custom["code"] = node.Custom.Code;
            custom["type"] = static_cast<int>(node.Custom.OutputType);
            custom["pixelDiscard"] = node.Custom.PixelDiscard;
            for (const auto& input : node.Custom.Inputs)
            {
                custom["inputs"].append(input);
            }
            for (const auto& output : node.Custom.Outputs)
            {
                Json::Value item(Json::objectValue);
                item["name"] = output.Name;
                item["type"] = static_cast<int>(output.Type);
                custom["outputs"].append(item);
            }
            for (const auto& define : node.Custom.Defines)
            {
                Json::Value item(Json::objectValue);
                item["name"] = define.Name;
                item["value"] = define.Value;
                custom["defines"].append(item);
            }
            for (const auto& include : node.Custom.Includes)
            {
                custom["includes"].append(include);
            }
        }
        if (node.Width > 0.0f)
        {
            value["width"] = node.Width;
        }
        if (node.Height > 0.0f)
        {
            value["height"] = node.Height;
        }
        if (!node.Comment.empty())
        {
            value["comment"] = node.Comment;
        }
        if (node.PreviewCollapsed)
        {
            value["preview_collapsed"] = true;
        }
        if (!node.SplitPins.empty())
        {
            value["split"] = Json::Value(Json::arrayValue);
            for (const auto pin : node.SplitPins)
            {
                value["split"].append(Json::UInt64(pin));
            }
        }
        {
            Json::Value pins(Json::objectValue);
            bool any = false;
            for (size_t i = 0; i < node.PinValues.size(); ++i)
            {
                if (std::isfinite(node.PinValues[i]))
                {
                    pins[std::to_string(i)] = node.PinValues[i];
                    any = true;
                }
            }
            Json::Value vectors(Json::objectValue);
            bool anyVector = false;
            for (size_t i = 0; i < node.PinVectors.size(); ++i)
            {
                if (HasPinVector(node, i))
                {
                    Json::Value components(Json::arrayValue);
                    for (const float component : node.PinVectors[i])
                    {
                        components.append(std::isfinite(component) ? component : 0.0f);
                    }
                    vectors[std::to_string(i)] = components;
                    anyVector = true;
                }
            }
            if (anyVector)
            {
                value["pinVectors"] = vectors;
            }
            if (any)
            {
                value["pinValues"] = pins;
            }
        }
        document["nodes"].append(std::move(value));
    }
    for (const auto& link : Links)
    {
        Json::Value value(Json::objectValue);
        value["id"] = Json::UInt64(link.Id);
        value["source"] = Json::UInt64(link.SourcePin);
        value["target"] = Json::UInt64(link.TargetPin);
        document["links"].append(std::move(value));
    }
    // グラフ設定（既定値と同じなら書かない：旧バージョンとの差分を最小にする）
    if (!(Settings == MaterialGraphSettings{}))
    {
        Json::Value settings(Json::objectValue);
        settings["materialMode"] = Settings.Mode;
        settings["surface"] = Settings.Surface;
        settings["cull"] = Settings.Cull;
        settings["shadingModel"] = Settings.ShadingModel;
        settings["shadowMode"] = Settings.ShadowMode;
        settings["alphaCutoff"] = Settings.AlphaCutoff;
        settings["bakeResolution"] = Settings.BakeResolution;
        settings["bakeTime"] = Settings.BakeTime;
        settings["autoBake"] = Settings.AutoBake;
        settings["liveUpdate"] = Settings.LiveUpdate;
        settings["runtimeEvaluation"] = Settings.RuntimeEvaluation;
        settings["solidSpace"] = Settings.SolidSpace;
        settings["liveResolution"] = Settings.LiveResolution;
        settings["liveRate"] = Settings.LiveRate;
        document["settings"] = std::move(settings);
    }
    return document;
}

std::string MaterialGraph::Serialize() const
{
    Json::StreamWriterBuilder writer;
    writer["indentation"] = "  ";
    return Json::writeString(writer, ToJson());
}

bool MaterialGraph::Deserialize(const std::string& contents, MaterialGraph& graph, std::string& error)
{
    Json::Value document;
    Json::CharReaderBuilder reader;
    std::istringstream input(contents);
    if (contents.size() > 8 * 1024 * 1024 || !Json::parseFromStream(reader, input, &document, &error))
    {
        return false;
    }
    return FromJson(document, graph, error, 0);
}

bool MaterialGraph::FromJson(const Json::Value& document, MaterialGraph& graph, std::string& error, int depth)
{
    if (depth > 32 || !document.isObject() || !document["version"].isInt() || document["version"].asInt() != 1 ||
        !document["nodes"].isArray() || document["nodes"].size() > MaxNodes || !document["links"].isArray() ||
        document["links"].size() > MaxLinks)
    {
        error = "Invalid or unsupported material graph document. " + error;
        return false;
    }
    MaterialGraph loaded;
    if (document["functionId"].isUInt64() && document["functionName"].isString())
    {
        loaded.FunctionId = document["functionId"].asUInt64();
        loaded.FunctionName = document["functionName"].asString();
    }
    if (document.isMember("functions"))
    {
        if (!document["functions"].isArray() || document["functions"].size() > MaxNodes)
        {
            error = "Malformed Material Function definitions.";
            return false;
        }
        for (const auto& value : document["functions"])
        {
            MaterialGraph body;
            if (!FromJson(value, body, error, depth + 1))
            {
                return false;
            }
            loaded.Functions.push_back(std::move(body));
        }
    }
    const auto readArray = [&](const Json::Value& source, auto& destination) {
        if (!source.isArray() || source.size() != destination.size())
        {
            return false;
        }
        for (Json::ArrayIndex i = 0; i < source.size(); ++i)
        {
            if (!source[i].isNumeric())
            {
                return false;
            }
            destination[i] = source[i].asFloat();
        }
        return true;
    };
    const int nodeNames =
        document.isMember("nodeNames") && document["nodeNames"].isInt() ? document["nodeNames"].asInt() : 1;
    for (const auto& value : document["nodes"])
    {
        if (!value.isObject() || !value["id"].isUInt64() || !value["kind"].isString() || !value["name"].isString() ||
            !value["texture"].isString() || !value["output"].isUInt64() || !value["inputs"].isArray())
        {
            error = "Malformed material graph node.";
            return false;
        }
        // 旧ファイル（nodeNames < 2）の Object Position は、今の Local Position
        std::string kindName = value["kind"].asString();
        if (nodeNames < 2 && kindName == "Object Position")
        {
            kindName = "Local Position";
        }
        const auto definition = std::find_if(NodeDefinitions.begin(), NodeDefinitions.end(), [&](const auto& item) {
            return kindName == item.Name;
        });
        if (definition == NodeDefinitions.end())
        {
            error = "Unknown node kind.";
            return false;
        }
        MaterialGraphNode node;
        node.Id = value["id"].asUInt64();
        node.Kind = definition->Kind;
        node.Name = value["name"].asString();
        if ((node.Kind == Kind::NamedRerouteUsage || node.Kind == Kind::FunctionCall) && value["reference"].isUInt64())
        {
            node.Reference = value["reference"].asUInt64();
        }
        if (node.Kind == Kind::FunctionInput || node.Kind == Kind::FunctionOutput)
        {
            node.PortType = value["portType"].isInt() ? static_cast<Type>(value["portType"].asInt()) : Type::Numeric;
        }
        if (node.Kind == Kind::FunctionCall)
        {
            if (const auto* body = loaded.FindFunction(node.Reference))
            {
                ReadFunctionPorts(*body, node.FunctionInputs, node.FunctionOutputs);
            }
        }
        if (nodeNames < 2 && node.Kind == Kind::LocalPosition && node.Name == "Object Position")
        {
            node.Name = "Local Position";
        }
        node.Texture = ParseAssetHandle(value["texture"].asString());
        node.OutputPin = value["output"].asUInt64();
        if (!readArray(value["value"], node.Value) || !readArray(value["position"], node.Position) ||
            !readArray(value["size"], node.GroupSize))
        {
            error = "Malformed node values or position.";
            return false;
        }
        // 追加項目（旧バージョンのファイルには無い）
        if (value.isMember("width") && value["width"].isNumeric())
        {
            const float width = value["width"].asFloat();
            node.Width = std::isfinite(width) ? std::clamp(width, 0.0f, 1024.0f) : 0.0f;
        }
        if (value.isMember("height") && value["height"].isNumeric())
        {
            const float height = value["height"].asFloat();
            node.Height = std::isfinite(height) ? std::clamp(height, 0.0f, 2048.0f) : 0.0f;
        }
        if (value.isMember("comment") && value["comment"].isString())
        {
            node.Comment = value["comment"].asString();
        }
        if (value.isMember("preview_collapsed") && value["preview_collapsed"].isBool())
        {
            node.PreviewCollapsed = value["preview_collapsed"].asBool();
        }
        if (value.isMember("split") && value["split"].isArray())
        {
            for (const auto& pin : value["split"])
            {
                if (!pin.isUInt64())
                {
                    error = "Malformed split pin identity.";
                    return false;
                }
                node.SplitPins.push_back(pin.asUInt64());
            }
        }
        if (value.isMember("pinValues") && value["pinValues"].isObject())
        {
            const Json::Value& pins = value["pinValues"];
            for (const auto& key : pins.getMemberNames())
            {
                char* end = nullptr;
                const unsigned long index = std::strtoul(key.c_str(), &end, 10);
                if (!end || *end != '\0' || index >= definition->Inputs.size() || !pins[key].isNumeric())
                {
                    continue;
                }
                const float pinValue = pins[key].asFloat();
                if (!std::isfinite(pinValue))
                {
                    continue;
                }
                if (node.PinValues.size() <= index)
                {
                    node.PinValues.resize(index + 1, std::numeric_limits<float>::quiet_NaN());
                }
                node.PinValues[index] = pinValue;
            }
        }
        if (value.isMember("pinVectors") && value["pinVectors"].isObject())
        {
            const Json::Value& vectors = value["pinVectors"];
            for (const auto& key : vectors.getMemberNames())
            {
                char* end = nullptr;
                const unsigned long index = std::strtoul(key.c_str(), &end, 10);
                const Json::Value& components = vectors[key];
                if (!end || *end != '\0' || index >= definition->Inputs.size() || !components.isArray() ||
                    components.size() != 4)
                {
                    continue;
                }
                std::array<float, 4> vector{};
                bool valid = true;
                for (Json::ArrayIndex c = 0; c < 4; ++c)
                {
                    valid &= components[c].isNumeric() && std::isfinite(components[c].asFloat());
                    vector[c] = valid ? components[c].asFloat() : 0.0f;
                }
                if (!valid)
                {
                    continue;
                }
                if (node.PinVectors.size() <= index)
                {
                    std::array<float, 4> unset;
                    unset.fill(std::numeric_limits<float>::quiet_NaN());
                    node.PinVectors.resize(index + 1, unset);
                }
                node.PinVectors[index] = vector;
            }
        }
        for (const auto& pin : value["inputs"])
        {
            if (!pin.isUInt64())
            {
                error = "Malformed pin identity.";
                return false;
            }
            node.InputPins.push_back(pin.asUInt64());
        }
        if (node.Kind == Kind::CustomHLSL)
        {
            const auto& custom = value["customHlsl"];
            if (!custom.isObject() || !custom["code"].isString() || !custom["type"].isInt())
            {
                error = "Malformed CustomHLSL properties.";
                return false;
            }
            auto readStrings = [](const Json::Value& array, std::vector<std::string>& strings) {
                if (!array.isNull() && !array.isArray())
                {
                    return false;
                }
                for (const auto& item : array)
                {
                    if (!item.isString())
                    {
                        return false;
                    }
                    strings.push_back(item.asString());
                }
                return true;
            };
            node.Custom.Code = custom["code"].asString();
            node.Custom.OutputType = static_cast<Type>(custom["type"].asInt());
            node.Custom.PixelDiscard = custom["pixelDiscard"].isBool() && custom["pixelDiscard"].asBool();
            if (!readStrings(custom["inputs"], node.Custom.Inputs) || !readStrings(custom["includes"], node.Custom.Includes) ||
                (!custom["outputs"].isNull() && !custom["outputs"].isArray()) ||
                (!custom["defines"].isNull() && !custom["defines"].isArray()))
            {
                error = "Malformed CustomHLSL arrays.";
                return false;
            }
            for (const auto& item : custom["outputs"])
            {
                if (!item.isObject() || !item["name"].isString() || !item["type"].isInt())
                {
                    error = "Malformed CustomHLSL output.";
                    return false;
                }
                node.Custom.Outputs.push_back({item["name"].asString(), static_cast<Type>(item["type"].asInt())});
            }
            for (const auto& item : custom["defines"])
            {
                if (!item.isObject() || !item["name"].isString() || !item["value"].isString())
                {
                    error = "Malformed CustomHLSL define.";
                    return false;
                }
                node.Custom.Defines.push_back({item["name"].asString(), item["value"].asString()});
            }
        }
        loaded.Nodes.push_back(std::move(node));
    }
    for (const auto& value : document["links"])
    {
        if (!value.isObject() || !value["id"].isUInt64() || !value["source"].isUInt64() || !value["target"].isUInt64())
        {
            error = "Malformed material graph link.";
            return false;
        }
        loaded.Links.push_back({value["id"].asUInt64(), value["source"].asUInt64(), value["target"].asUInt64()});
    }
    if (document.isMember("settings") && document["settings"].isObject())
    {
        const auto& settings = document["settings"];
        const auto readInt = [&](const char* name, int& target, int minimum, int maximum) {
            if (settings[name].isInt())
            {
                target = std::clamp(settings[name].asInt(), minimum, maximum);
            }
        };
        const auto readFloat = [&](const char* name, float& target, float minimum, float maximum) {
            if (settings[name].isNumeric())
            {
                const float value = settings[name].asFloat();
                target = std::isfinite(value) ? std::clamp(value, minimum, maximum) : target;
            }
        };
        readInt("materialMode", loaded.Settings.Mode, -1, 3);
        readInt("surface", loaded.Settings.Surface, -1, 2);
        readInt("cull", loaded.Settings.Cull, -1, 2);
        readInt("shadingModel", loaded.Settings.ShadingModel, -1, 5);
        readInt("shadowMode", loaded.Settings.ShadowMode, -1, 4);
        readFloat("alphaCutoff", loaded.Settings.AlphaCutoff, -1.0f, 1.0f);
        readInt("bakeResolution", loaded.Settings.BakeResolution, 64, 4096);
        readFloat("bakeTime", loaded.Settings.BakeTime, 0.0f, 3600.0f);
        if (settings["runtimeEvaluation"].isBool())
        {
            loaded.Settings.RuntimeEvaluation = settings["runtimeEvaluation"].asBool();
        }
        readInt("solidSpace", loaded.Settings.SolidSpace, 0, 1);
        if (settings["liveUpdate"].isBool())
        {
            loaded.Settings.LiveUpdate = settings["liveUpdate"].asBool();
        }
        readInt("liveResolution", loaded.Settings.LiveResolution, 32, 1024);
        readFloat("liveRate", loaded.Settings.LiveRate, 1.0f, 120.0f);
        if (settings["autoBake"].isBool())
        {
            loaded.Settings.AutoBake = settings["autoBake"].asBool();
        }
    }
    uint64_t highest = 0;
    for (const auto& function : loaded.Functions)
    {
        highest = (std::max)(highest, function.FunctionId);
    }
    for (const auto& node : loaded.Nodes)
    {
        highest = (std::max)({highest, node.Id, node.OutputPin});
        for (const auto pin : node.InputPins)
        {
            highest = (std::max)(highest, pin);
        }
        for (const auto pin : node.SplitPins)
        {
            highest = (std::max)(highest, pin);
        }
    }
    for (const auto& link : loaded.Links)
    {
        highest = (std::max)(highest, link.Id);
    }
    // 旧バージョンのグラフ：後から入力ピンが増えたノード（Material Output の Height / POM など）にピンを足す
    for (auto& node : loaded.Nodes)
    {
        const auto& definition = Definition(node.Kind);
        while (node.InputPins.size() < definition.Inputs.size() && highest + 1 < MaxIdentity)
        {
            node.InputPins.push_back(++highest);
        }
        while (node.Kind == Kind::BreakVector && node.SplitPins.size() < 4 && highest + 1 < MaxIdentity)
        {
            node.SplitPins.push_back(++highest); // Break Vector は常に 4 成分
        }
    }
    loaded.m_NextId = highest + 1;
    if (!loaded.Validate(error))
    {
        return false;
    }
    graph = std::move(loaded);
    return true;
}

bool MaterialGraph::Save(const std::filesystem::path& path, std::string& error) const
{
    return Validate(error) && WriteAssetFile(path, Serialize(), error);
}

bool MaterialGraph::Load(const std::filesystem::path& path, MaterialGraph& graph, std::string& error)
{
    std::error_code filesystemError;
    const auto size = std::filesystem::file_size(path, filesystemError);
    if (filesystemError || size > 8 * 1024 * 1024)
    {
        error = "Cannot read material graph: " + path.generic_string();
        return false;
    }
    std::ifstream input(path, std::ios::binary);
    std::ostringstream contents;
    contents << input.rdbuf();
    if (!input)
    {
        error = "Failed to read material graph: " + path.generic_string();
        return false;
    }
    return Deserialize(contents.str(), graph, error);
}


