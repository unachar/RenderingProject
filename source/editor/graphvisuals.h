#pragma once
#include "../assets/materialgraph.h"
#include "../../External/imgui-node-editor/imgui_node_editor.h"
#include <imgui.h>
#include <imgui_internal.h>
#include <algorithm>

// マテリアルとNiagaraでノード・ピンの視覚表現を共有する。
namespace GraphVisuals
{
    struct CategoryInfo
    {
        const char* Name;
        ImU32 Color;
    };

    inline CategoryInfo Category(MaterialNodeKind kind)
    {
        switch (kind)
        {
            case MaterialNodeKind::NamedRerouteDeclaration:
            case MaterialNodeKind::NamedRerouteUsage:
            case MaterialNodeKind::FunctionCall:
            case MaterialNodeKind::FunctionInput:
            case MaterialNodeKind::FunctionOutput:
                return {"Graph", IM_COL32(92, 75, 152, 255)};
            case MaterialNodeKind::ToonShading:
            case MaterialNodeKind::LiveToonShading:
                return {"Shading", IM_COL32(105, 92, 160, 255)};
            case MaterialNodeKind::Output:
                return {"Output", IM_COL32(84, 76, 68, 255)}; // UE の Material Result（灰褐色）
            case MaterialNodeKind::Constant:
            case MaterialNodeKind::Constant2Vector:
            case MaterialNodeKind::Constant3Vector:
            case MaterialNodeKind::Constant4Vector:
            case MaterialNodeKind::Time:
                return {"Constants", IM_COL32(56, 118, 70, 255)};
            case MaterialNodeKind::ScalarParameter:
            case MaterialNodeKind::Vector2Parameter:
            case MaterialNodeKind::VectorParameter:
            case MaterialNodeKind::ColorParameter:
                return {"Parameters", IM_COL32(42, 140, 96, 255)};
            case MaterialNodeKind::TextureSample:
            case MaterialNodeKind::FlowMap:
            case MaterialNodeKind::TriplanarTexture:
            case MaterialNodeKind::ConvertToTexture:
            case MaterialNodeKind::ConvertToHeight:
            case MaterialNodeKind::ConvertToNormal:
            case MaterialNodeKind::PackORM:
            case MaterialNodeKind::UnpackORM:
                return {"Texture", IM_COL32(48, 92, 168, 255)};
            case MaterialNodeKind::ConvertToNormalHeight:
                return {"Legacy", IM_COL32(48, 92, 168, 255)}; // 追加メニューには出さない
            case MaterialNodeKind::UV:
            case MaterialNodeKind::TextureCoordinate:
            case MaterialNodeKind::TilingAndOffset:
            case MaterialNodeKind::Panner:
            case MaterialNodeKind::Rotator:
            case MaterialNodeKind::WorldPosition:
            case MaterialNodeKind::WorldHeight:
            case MaterialNodeKind::WorldNormal:
            case MaterialNodeKind::CameraVector:
            case MaterialNodeKind::ReflectionVector:
            case MaterialNodeKind::SolidCoordinate:
            case MaterialNodeKind::LocalPosition:
            case MaterialNodeKind::VertexColor:
            case MaterialNodeKind::CameraDistance:
            case MaterialNodeKind::CameraPosition:
            case MaterialNodeKind::PixelDepth:
            case MaterialNodeKind::ScreenPosition:
                return {"Coordinates", IM_COL32(150, 62, 62, 255)};
            case MaterialNodeKind::ObjectPosition:
            case MaterialNodeKind::ObjectScale:
            case MaterialNodeKind::ObjectOrientation:
            case MaterialNodeKind::ObjectRadius:
            case MaterialNodeKind::ObjectBounds:
            case MaterialNodeKind::BoundingBoxUVW:
            case MaterialNodeKind::PerInstanceRandom:
            case MaterialNodeKind::TransformVector:
            case MaterialNodeKind::TransformPosition:
                return {"Object", IM_COL32(170, 110, 50, 255)};
            case MaterialNodeKind::Normalize:
            case MaterialNodeKind::Dot:
            case MaterialNodeKind::CrossProduct:
            case MaterialNodeKind::Distance:
            case MaterialNodeKind::Length:
            case MaterialNodeKind::AppendVector:
            case MaterialNodeKind::ComponentMask:
            case MaterialNodeKind::Swizzle:
            case MaterialNodeKind::BreakVector:
                return {"Vector", IM_COL32(108, 78, 146, 255)};
            case MaterialNodeKind::Fresnel:
            case MaterialNodeKind::Desaturation:
            case MaterialNodeKind::If:
            case MaterialNodeKind::SphereMask:
            case MaterialNodeKind::CheapContrast:
            case MaterialNodeKind::Noise:
            case MaterialNodeKind::Reroute:
            case MaterialNodeKind::StaticSwitch:
            case MaterialNodeKind::SlopeMask:
            case MaterialNodeKind::HeightLerp:
            case MaterialNodeKind::DitherOpacity:
            case MaterialNodeKind::DistanceFade:
            case MaterialNodeKind::HeightGradient:
            case MaterialNodeKind::HeightBandMask:
            case MaterialNodeKind::WorldBoxMask:
                return {"Utility", IM_COL32(140, 104, 40, 255)};
            case MaterialNodeKind::Pi:
                return {"Constants", IM_COL32(56, 118, 70, 255)};
            case MaterialNodeKind::HueShift:
            case MaterialNodeKind::Blend:
            case MaterialNodeKind::ColorAdjust:
            case MaterialNodeKind::Levels:
            case MaterialNodeKind::ColorMask:
            case MaterialNodeKind::HeightColorRamp:
            case MaterialNodeKind::Luminance:
            case MaterialNodeKind::BlackBody:
                return {"Color", IM_COL32(170, 70, 120, 255)};
            case MaterialNodeKind::MoteTerrain:
            case MaterialNodeKind::MoteStone:
                return {"Mote", IM_COL32(80, 136, 102, 255)};
            case MaterialNodeKind::LinearGradient:
            case MaterialNodeKind::RadialGradient:
            case MaterialNodeKind::Voronoi:
            case MaterialNodeKind::ProceduralNoise:
            case MaterialNodeKind::TerrainErosion:
            case MaterialNodeKind::TerrainCliff:
            case MaterialNodeKind::TerrainTemperature:
            case MaterialNodeKind::TerrainMoisture:
            case MaterialNodeKind::TerrainBiome:
            case MaterialNodeKind::TerrainBiomeColor:
            case MaterialNodeKind::CaveTunnel:
            case MaterialNodeKind::CaveChamber:
            case MaterialNodeKind::CaveRockDetail:
            case MaterialNodeKind::CaveUnion:
            case MaterialNodeKind::ProceduralUVWarp:
            case MaterialNodeKind::ProceduralCellEdges:
            case MaterialNodeKind::WorldChecker:
            case MaterialNodeKind::ProceduralRockStrata:
            case MaterialNodeKind::FractalNoise:
            case MaterialNodeKind::NoiseCombine:
            case MaterialNodeKind::NoiseLayers:
            case MaterialNodeKind::SolidTexture:
            case MaterialNodeKind::SolidPattern:
            case MaterialNodeKind::ThreeColorRamp:
            case MaterialNodeKind::ConvertToSolid:
                return {"Procedural", IM_COL32(60, 128, 140, 255)};
            case MaterialNodeKind::RenderSoftBand:
            case MaterialNodeKind::RenderRadialPulse:
            case MaterialNodeKind::RenderFlowUV:
            case MaterialNodeKind::LoopPhase:
            case MaterialNodeKind::SinePulse:
            case MaterialNodeKind::SteppedTime:
                return {"Render / Original", IM_COL32(42, 128, 126, 255)};
            case MaterialNodeKind::NormalFromHeight:
            case MaterialNodeKind::BlendAngleCorrectedNormals:
            case MaterialNodeKind::FlattenNormal:
            case MaterialNodeKind::NormalStrength:
            case MaterialNodeKind::BumpOffset:
                return {"Normal / Height", IM_COL32(86, 96, 170, 255)};
            case MaterialNodeKind::ReflectVector:
            case MaterialNodeKind::RotateAboutAxis:
                return {"Vector", IM_COL32(108, 78, 146, 255)};
            case MaterialNodeKind::Group:
                return {"Comment", IM_COL32(80, 100, 130, 255)};
            case MaterialNodeKind::SceneTexture:
            case MaterialNodeKind::ViewSize:
            case MaterialNodeKind::SceneTexelSize:
                return {"Post Process", IM_COL32(150, 92, 48, 255)};
            default:
                return {"Math", IM_COL32(74, 88, 106, 255)}; // UE の演算ノード（青灰色）
        }
    }

    inline ImU32 TypeColor(MaterialGraphType type, float alpha = 1.0f)
    {
        ImVec4 color;
        switch (type)
        {
            case MaterialGraphType::MaterialAttributes:
                color = ImVec4(0.7f, 0.6f, 0.95f, 1.0f);
                break;
            case MaterialGraphType::TextureObject:
                color = ImVec4(0.4f, 0.7f, 0.9f, 1.0f);
                break;
            case MaterialGraphType::Shading:
                color = ImVec4(0.65f, 0.55f, 0.90f, 1.0f);
                break;
            case MaterialGraphType::Scalar:
                color = ImVec4(0.55f, 0.85f, 0.55f, 1.0f); // 緑
                break;
            case MaterialGraphType::Vector2:
                color = ImVec4(0.95f, 0.60f, 0.30f, 1.0f); // 橙
                break;
            case MaterialGraphType::Vector3:
                color = ImVec4(0.95f, 0.88f, 0.35f, 1.0f); // 黄
                break;
            case MaterialGraphType::Vector4:
                color = ImVec4(0.95f, 0.45f, 0.75f, 1.0f); // 桃
                break;
            default:
                color = ImVec4(0.78f, 0.78f, 0.80f, 1.0f); // 型未定
                break;
        }
        color.w = alpha;
        return ImGui::GetColorU32(color);
    }

    inline const char* TypeName(MaterialGraphType type)
    {
        switch (type)
        {
            case MaterialGraphType::MaterialAttributes:
                return "Material Attributes";
            case MaterialGraphType::TextureObject:
                return "Texture2D";
            case MaterialGraphType::Shading:
                return "Shading";
            case MaterialGraphType::Scalar:
                return "float";
            case MaterialGraphType::Vector2:
                return "float2";
            case MaterialGraphType::Vector3:
                return "float3";
            case MaterialGraphType::Vector4:
                return "float4";
            default:
                return "auto";
        }
    }

    inline const char* ComponentName(size_t component)
    {
        static const char* names[] = {"X (R)", "Y (G)", "Z (B)", "W (A)"};
        return names[(std::min)(component, size_t{3})];
    }

    inline ImVec4 ComponentColor(size_t component)
    {
        static const ImVec4 colors[] = {{0.96f, 0.32f, 0.28f, 1.0f},
                                        {0.35f, 0.85f, 0.38f, 1.0f},
                                        {0.35f, 0.60f, 1.0f, 1.0f},
                                        {0.85f, 0.85f, 0.88f, 1.0f}};
        return colors[(std::min)(component, size_t{3})];
    }

    // ピンのアイコン幅（UE：円＋右向きの小さな三角）。右寄せのレイアウト計算にも使う
    inline float PinIconWidth()
    {
        return ImGui::GetTextLineHeight() * 0.92f + 1.0f;
    }

    inline ImU32 ShadeColor(ImU32 color, float scale, float alpha = -1.0f)
    {
        ImVec4 c = ImGui::ColorConvertU32ToFloat4(color);
        c.x *= scale;
        c.y *= scale;
        c.z *= scale;
        if (alpha >= 0.0f)
        {
            c.w = alpha;
        }
        return ImGui::ColorConvertFloat4ToU32(c);
    }

    // UE と同じピン：未接続は中抜きの円、接続済みは塗りつぶしの円。右に向きを示す小さな三角
    inline void PinIcon(ImU32 color, bool connected)
    {
        const float lineHeight = ImGui::GetTextLineHeight();
        ImGui::Dummy(ImVec2(PinIconWidth(), lineHeight));
        const ImVec2 min = ImGui::GetItemRectMin();
        const float radius = lineHeight * 0.30f;
        const ImVec2 center(min.x + radius + 1.0f, min.y + lineHeight * 0.5f);
        ImDrawList* draw = ImGui::GetWindowDrawList();
        constexpr int kPinCircleSegments = 12;
        if (connected)
        {
            draw->AddCircleFilled(center, radius, color, kPinCircleSegments);
        }
        else
        {
            draw->AddCircleFilled(center, radius - 0.5f, IM_COL32(16, 16, 16, 255), kPinCircleSegments);
            draw->AddCircle(center, radius - 0.8f, color, kPinCircleSegments, 1.6f);
        }
        const float arrowX = center.x + radius + lineHeight * 0.12f;
        const float arrowHalf = radius * 0.72f;
        draw->AddTriangleFilled(ImVec2(arrowX, center.y - arrowHalf), ImVec2(arrowX + arrowHalf * 0.95f, center.y),
                                ImVec2(arrowX, center.y + arrowHalf), color);
    }

    // ノードの落ち影（UE のノードは背景から少し浮いて見える）。ノードの外側だけに描く
    inline void DrawNodeShadow(ImDrawList* draw, ImVec2 min, ImVec2 max, float rounding)
    {
        // 4 層の柔らかい減衰で見た目を保ちつつ頂点数を約 43% 削減する
        constexpr float kOffsets[4] = {1.5f, 3.0f, 5.0f, 7.0f};
        constexpr int kAlphas[4] = {62, 38, 18, 7};
        for (int i = 0; i < 4; ++i)
        {
            const float o = kOffsets[i];
            draw->AddRect(ImVec2(min.x - o * 0.8f, min.y - o * 0.5f), ImVec2(max.x + o * 1.1f, max.y + o * 1.5f),
                          IM_COL32(0, 0, 0, kAlphas[i]), rounding + o, 0, 1.8f);
        }
    }

    // タイトルバー：左がカテゴリ色で右へ暗くなるグラデーション。彩度と陰影は控えめにして、ノードの中身を主役にする
    inline void PaintHeader(ImDrawList* draw, ImVec2 min, ImVec2 max, ImU32 color, float rounding)
    {
        if (max.x <= min.x || max.y <= min.y)
        {
            return;
        }
        const int first = draw->VtxBuffer.Size;
        draw->AddRectFilled(min, max, color, rounding, ImDrawFlags_RoundCornersTop);
        ImGui::ShadeVertsLinearColorGradientKeepAlpha(draw, first, draw->VtxBuffer.Size, min, ImVec2(max.x, min.y),
                                                      ShadeColor(color, 0.92f), ShadeColor(color, 0.30f));
        const float middle = min.y + (max.y - min.y) * 0.45f;
        if (middle > min.y + rounding)
        {
            draw->AddRectFilledMultiColor(ImVec2(min.x, middle), max, IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, 0),
                                          IM_COL32(0, 0, 0, 50), IM_COL32(0, 0, 0, 50));
        }
        // 水平線は 1px 矩形で描くと AA ポリライン展開を避けて頂点数を 1/3 に抑えられる
        draw->AddRectFilled(ImVec2(min.x + rounding, min.y + 0.5f), ImVec2(max.x - rounding, min.y + 1.5f),
                            IM_COL32(255, 255, 255, 30));
        draw->AddRectFilled(ImVec2(min.x, max.y - 0.5f), ImVec2(max.x, max.y + 0.5f), IM_COL32(0, 0, 0, 170));
    }

    // ヘッダーの文字（UE と同じく 1px の影を付けて読みやすくする）
    inline void HeaderText(const char* text, ImU32 color)
    {
        const ImVec2 position = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddText(ImVec2(position.x + 1.0f, position.y + 1.0f), IM_COL32(0, 0, 0, 200), text);
        ImGui::PushStyleColor(ImGuiCol_Text, color);
        ImGui::TextUnformatted(text);
        ImGui::PopStyleColor();
    }

    // グラフエディタの配色（UE5 と同じく、暗い背景に背景より少し明るい細い方眼、黒い細枠のノード、オレンジの選択枠）
    inline void PushCanvasStyle()
    {
        namespace Nodes = ax::NodeEditor;
        Nodes::PushStyleColor(Nodes::StyleColor_Bg, {0.088f, 0.088f, 0.092f, 1.0f});
        Nodes::PushStyleColor(Nodes::StyleColor_Grid, {1.0f, 1.0f, 1.0f, 0.05f});
        Nodes::PushStyleColor(Nodes::StyleColor_NodeBg, {0.075f, 0.075f, 0.075f, 0.94f});
        Nodes::PushStyleColor(Nodes::StyleColor_NodeBorder, {0, 0, 0, 1.0f});
        Nodes::PushStyleColor(Nodes::StyleColor_HovNodeBorder, {0.75f, 0.75f, 0.75f, 0.55f});
        Nodes::PushStyleColor(Nodes::StyleColor_SelNodeBorder, {0.97f, 0.64f, 0.0f, 1});
    }

    inline void DrawHeader(ax::NodeEditor::NodeId id, float bottom, ImU32 color)
    {
        namespace Nodes = ax::NodeEditor;
        const auto position = Nodes::GetNodePosition(id);
        const auto size = Nodes::GetNodeSize(id);
        if (size.x <= 0.0f)
        {
            return;
        }
        const auto& style = Nodes::GetStyle();
        const float inset = style.NodeBorderWidth * 0.5f;
        const ImVec2 min(position.x + inset, position.y + inset);
        const ImVec2 max(position.x + size.x - inset, bottom + 3.0f);
        auto* draw = Nodes::GetNodeBackgroundDrawList(id);
        DrawNodeShadow(draw, position, ImVec2(position.x + size.x, position.y + size.y), style.NodeRounding);
        PaintHeader(draw, min, max, color, style.NodeRounding);
    }
}

