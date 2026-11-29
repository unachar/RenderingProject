// =====================================================================================================
// 表示解像度のマテリアル再評価（逆の可変レートシェーディング）
//
//   Custom TSR は、色が変わり続ける面（時間で動くマテリアルグラフなど）でも、ゴーストを抑えるため
//   近傍の色の範囲へクリップした履歴を多く残す。動く模様の通った跡が範囲内に残り、細い線が点描の帯
//   （軌跡）になる。また、その画素の現在フレームは内部解像度の 1 フレームぶんの細部しか持たない。
//   そこで、TSR がアニメーションを記憶している動く面は、表示画素で評価した現在フレームの色へ寄せる。
//   静止マテリアルは、TSR の細部履歴に明滅が記録され、復元した面が浅い角度の画素を再評価する。
//
//   1. 表示画素の三角形を決める。
//        Visibility 版（コンピュート G-buffer）：表示画素を内部解像度（ジッター付き）へ写し、周りの
//          Visibility バッファの三角形から、表示画素の中心を内側に含むもの（一番手前）を選ぶ。
//        ラスター版（DISPLAY_DETAIL_RASTER_IDS）：表示解像度で描き直した三角形 ID（ジッターなしの投影）を読む。
//          描き直しは GPUDrivenDisplayDetailMask の深度で、内部解像度で見えていた面だけに絞ってある。
//        専用版（MaterialGraphSpecialization が時間で動くマテリアルごとにグラフを固定してコンパイル）は、
//        そのマテリアルの画素だけを受け持つ。汎用版は残りを受け持つ（IsHandledByThisDispatch）。
//   2. 細部のあるブロックで三角形があれば、表示画素の位置の属性を復元し、表示解像度の微分でマテリアルを
//      評価する（基本色・発光）。
//   3. 同じ面の内部解像度の値を表示画素の位置へ補間する（別の物体の画素は混ぜない。同じ面かどうかは、
//      Visibility 版は物体の番号、ラスター版は深度の近さで判断する）。
//        ・TSR の入力（内部解像度・表示変換後）：置き換え先の土台（トーンマップは本物のまま）
//        ・照明結果（Scene）・基本色・発光：照明 L ≈ (Scene - 発光) / 基本色
//   4. 置き換え先 = TSR 入力の補間 + 細部
//        細部 = 表示変換(Scene補間 + L ×（表示の基本色 - 補間の基本色）+（表示の発光 - 補間の発光）)
//             - 表示変換(Scene補間)        （表示変換の局所的な傾きは Reinhard で近似）
//      TSR の出力を、アニメーションの記憶に応じた重みで置き換え先へ寄せる。
//
//   マテリアルグラフの一部の演算（fwidth など）はハードウェアの微分を使うため、評価は 2x2 の quad 単位で揃える。
// =====================================================================================================
#define SHADER_GPU_DRIVEN
#define SHADER_VISIBILITY_RESOLVE
#define POM_LIGHT_CBV
#define SHADER_DISPLAY_MATERIAL_DETAIL
// 表示解像度の微分で読むので、アップスケール用の負のミップバイアスは掛けない
#define RP_NO_MATERIAL_MIP_BIAS
#define main EvaluateMaterial
#include "DeferredPS.hlsl"
#undef main
#include "VisibilityReconstruct.hlsli"
#include "DisplayDetailCommon.hlsli"

#ifdef DISPLAY_DETAIL_RASTER_IDS
Texture2D<uint4> DisplayIds : register(t36);      // 表示解像度の三角形 ID（ジッターなしの投影）
RWTexture2D<float> InternalDepth : register(u4); // 内部解像度の G-buffer 深度（逆 Z）
#else
Texture2D<uint4> Visibility : register(t36);
#endif
Texture2D<float4> SceneLighting : register(t45); // 内部解像度の照明結果（後処理の前）
RWTexture2D<float4> Output : register(u0);       // TSR の表示出力（その場で書き換える）
RWTexture2D<float4> InternalBaseColor : register(u1);
RWTexture2D<float4> InternalEmission : register(u2);
RWTexture2D<float4> TsrHistory : register(u3); // アルファ：TSR の履歴状態
RWTexture2D<float4> PreviousTsrHistory : register(u5);

// 照明 L を求めるときの基本色の下限（暗い基本色で割り算が発散しないように）
static const float kMinimumAlbedo = 0.04f;
// ラスター版：内部解像度の画素を同じ面とみなす深度の差（逆 Z の深度に対する割合 ≈ 視点距離の割合）
static const float kSameSurfaceDepthRatio = 0.05f;
// 視線と面がなす約 7〜19 度の範囲で、静止面の再評価を滑らかに弱める。
static const float kFullGrazingWeight = 0.12f;
static const float kNoGrazingWeight = 0.32f;
static const float kMinimumOutputChange = 2.0f / 255.0f;

// TSR の入力（内部解像度・露出とトーンマップの後）。ルート引数に空きが無いので、ヒープの番号で読む
Texture2D<float4> InternalDisplayColor()
{
    return ResourceDescriptorHeap[DisplayDetailInputIndex()];
}

bool IsTriangleId(uint4 id)
{
    return (id.w & 0xc0000000u) == 0x40000000u;
}

// 三角形のマテリアルが時間で動くマテリアルグラフか（プログラムの先頭の texel の w の bit 0 = 時間を使う）
bool MaterialAnimatesWithTime(uint materialIndex)
{
    const uint programSlot = MaterialGraphProgramSlot(LoadAssetMaterial(materialIndex));
    if (programSlot == 0u)
    {
        return false;
    }
    const float4 header = LoadMaterialTexture(programSlot - 1u).Load(int3(0, 0, 0));
    return ((uint)header.w & 1u) != 0u;
}

// この dispatch が受け持つ画素か（定数の並びは GPUDrivenRenderer の DisplayDetailConstants）
//   専用版（DisplayDetailIndices.w = マテリアル番号 + 1）：そのマテリアルの三角形の画素だけ
//   汎用版（w = 0）：専用版が受け持つマテリアル（y・z に 16 ビットずつ、番号 + 1）以外の画素すべて
bool IsHandledByThisDispatch(uint material)
{
    const uint packedMaterial = material + 1u;
    if (DisplayDetailIndices.w != 0u)
    {
        return packedMaterial == DisplayDetailIndices.w;
    }
    const uint2 packed = DisplayDetailIndices.yz;
    return packedMaterial != (packed.x & 0xffffu) && packedMaterial != (packed.x >> 16u) &&
           packedMaterial != (packed.y & 0xffffu) && packedMaterial != (packed.y >> 16u);
}

// 表示上（露出・トーンマップ後の近似）でこれ未満の明るさの差しか無い所は、細部が無いとみなす（約 3/255）
static const float kMinimumDisplayContrast = 0.012f;

// 表示解像度の 2x2 ブロックの中心の周り（内部解像度の 2x2）の照明結果に、表示上の差があるか
bool BlockHasDetail(uint2 block, uint2 displayExtent, uint2 internalExtent)
{
    const float2 uv = (float2(block) + 1.0f) / float2(displayExtent);
    const int2 internalBase = (int2)floor(InternalPositionForDisplayUv(uv, internalExtent));
    const int2 lastInternal = int2(internalExtent) - 1;
    const float exposure = DisplayDetailExposure();
    float lowest = 1.0f, highest = 0.0f;
    [unroll] for (uint i = 0; i < 4u; ++i)
    {
        const int2 samplePixel = clamp(internalBase + int2(i & 1u, i >> 1u), 0, lastInternal);
        const float3 display = DisplayApprox(SceneLighting.Load(int3(samplePixel, 0)).rgb, exposure);
        const float luminance = dot(display, float3(0.2126f, 0.7152f, 0.0722f));
        lowest = min(lowest, luminance);
        highest = max(highest, luminance);
    }
    return highest - lowest >= kMinimumDisplayContrast;
}

// 置き換えの判断に使う三角形（評価に使う三角形より安く求める。Visibility 版は一番近い内部画素のもの）
uint4 CandidateTriangle(uint2 pixel, uint2 displayExtent, uint2 internalExtent)
{
#ifdef DISPLAY_DETAIL_RASTER_IDS
    return DisplayIds.Load(int3(pixel, 0));
#else
    const float2 uv = (float2(pixel) + 0.5f) / float2(displayExtent);
    const int2 nearest =
        clamp((int2)round(InternalPositionForDisplayUv(uv, internalExtent)), 0, int2(internalExtent) - 1);
    return Visibility.Load(int3(nearest, 0));
#endif
}

// 2x2 の quad のどれかで条件が成り立つか（quad の中で一様な値になる）
bool QuadAny(bool value)
{
    uint bits = value ? 1u : 0u;
    bits |= QuadReadAcrossX(bits);
    bits |= QuadReadAcrossY(bits);
    bits |= QuadReadAcrossDiagonal(bits);
    return bits != 0u;
}

// 1. 表示画素の三角形。見つからなければ false
bool FindDisplayTriangle(uint2 pixel, uint2 displayExtent, uint2 internalExtent, out uint4 chosenId,
                         out float2 shadePosition)
{
    chosenId = 0;
    const float2 uv = (float2(pixel) + 0.5f) / float2(displayExtent);
#ifdef DISPLAY_DETAIL_RASTER_IDS
    // 描き直しはジッターなしの投影なので、表示画素の中心そのもので評価する
    shadePosition = float2(pixel) + 0.5f;
    chosenId = DisplayIds.Load(int3(pixel, 0));
    return IsTriangleId(chosenId);
#else
    // Visibility バッファの三角形はジッター付きの投影なので、表示画素の中心をジッター付きの位置へ写す
    shadePosition = (uv + DisplayDetailParams.xy) * float2(displayExtent);
    const int2 internalBase = (int2)floor(InternalPositionForDisplayUv(uv, internalExtent));
    const int2 lastInternal = int2(internalExtent) - 1;
    float chosenDepth = -1.0f;
    [unroll] for (uint i = 0; i < 4u; ++i)
    {
        const int2 candidatePixel = clamp(internalBase + int2(i & 1u, i >> 1u), 0, lastInternal);
        const uint4 id = Visibility.Load(int3(candidatePixel, 0));
        if (!IsTriangleId(id) || (chosenDepth >= 0.0f && all(id.xyz == chosenId.xyz)))
        {
            continue;
        }
        PSInput3D input;
        float3 bary;
        if (!ReconstructWithBarycentrics(id, shadePosition, displayExtent, input, bary) || any(bary < -1.0e-4f))
        {
            continue;
        }
        if (input.Position.z > chosenDepth) // 一番手前（逆 Z の最大）
        {
            chosenId = id;
            chosenDepth = input.Position.z;
        }
    }
    return chosenDepth >= 0.0f;
#endif
}

// 3. 内部解像度の画素が、基準の面と同じ面か
bool IsSameSurface(int2 internalPixel, uint4 surfaceId, float surfaceDepth)
{
#ifdef DISPLAY_DETAIL_RASTER_IDS
    const float depth = InternalDepth[internalPixel];
    return abs(depth - surfaceDepth) <= kSameSurfaceDepthRatio * max(surfaceDepth, 1.0e-6f);
#else
    const uint4 id = Visibility.Load(int3(internalPixel, 0));
    return IsTriangleId(id) && id.x == surfaceId.x;
#endif
}

// 同じ面の内部解像度の値を、表示画素の位置へ双一次補間したもの
struct InternalSurface
{
    float3 DisplayColor; // TSR の入力（表示変換後）
    float3 Scene;        // 照明結果
    float3 Albedo;
    float3 Emission;
    float3 Lighting; // L ≈ (Scene - 発光) / 基本色
};

bool InterpolateInternalSurface(float2 internalPosition, uint2 internalExtent, uint4 surfaceId, float surfaceDepth,
                                out InternalSurface surface)
{
    surface = (InternalSurface)0;
    const Texture2D<float4> internalDisplay = InternalDisplayColor();
    const int2 internalBase = (int2)floor(internalPosition);
    const float2 fraction = internalPosition - float2(internalBase);
    const int2 lastInternal = int2(internalExtent) - 1;
    [unroll] for (uint j = 0; j < 4u; ++j)
    {
        const int2 offset = int2(j & 1u, j >> 1u);
        const int2 samplePixel = clamp(internalBase + offset, 0, lastInternal);
        if (!IsSameSurface(samplePixel, surfaceId, surfaceDepth))
        {
            // 輪郭では TSR が蓄積したサブピクセルの被覆を保つ。
            return false;
        }
        const float2 bilinear = lerp(1.0f - fraction, fraction, float2(offset));
        const float w = bilinear.x * bilinear.y;
        const float3 scene = SceneLighting.Load(int3(samplePixel, 0)).rgb;
        const float3 albedo = InternalBaseColor[samplePixel].rgb;
        const float3 emission = InternalEmission[samplePixel].rgb;
        surface.DisplayColor += internalDisplay.Load(int3(samplePixel, 0)).rgb * w;
        surface.Scene += scene * w;
        surface.Albedo += albedo * w;
        surface.Emission += emission * w;
        surface.Lighting += max(scene - emission, 0.0f) / max(albedo, kMinimumAlbedo) * w;
    }
    return true;
}

[numthreads(8, 8, 1)] void main(uint3 thread : SV_DispatchThreadID)
{
    uint2 displayExtent, internalExtent;
    Output.GetDimensions(displayExtent.x, displayExtent.y);
    InternalBaseColor.GetDimensions(internalExtent.x, internalExtent.y);
    if (any(displayExtent == 0u) || any(internalExtent == 0u))
    {
        return; // 定数なのでグループ全体で一様
    }
    // 範囲外のスレッドも quad の微分の相手として最後まで付き合う（書き込みだけしない）
    const bool inside = all(thread.xy < displayExtent);
    const uint2 pixel = min(thread.xy, displayExtent - 1u);

    float animationWeight = 0.0f;
    float flickerWeight = 0.0f;
    float3 currentColor = 0.0f;
    float3 previousOffset = 0.0f;
    if (inside)
    {
        const float instability = DisplayDetailInstability(pixel) * DisplayDetailParams.z;
        const float4 current = (instability > 0.0f || DisplayDetailHasAnimatedGraph()) ? TsrHistory[pixel] : 0.0f;
        const float animation = DisplayDetailHasAnimatedGraph() ? DisplayDetailWeight(current.a) : 0.0f;
        if (max(instability, animation) > 0.0f)
        {
            currentColor = current.rgb;
            previousOffset = PreviousTsrHistory[pixel].rgb - currentColor;
            // 入力が明滅しても、TSR の出力が安定しているなら再評価は不要。
            if (dot(previousOffset, previousOffset) >= kMinimumOutputChange * kMinimumOutputChange)
            {
                const uint4 candidate = CandidateTriangle(pixel, displayExtent, internalExtent);
                if (IsTriangleId(candidate))
                {
                    const uint material = gSceneInstances[candidate.x].MaterialIndex;
                    if (IsHandledByThisDispatch(material))
                    {
                        flickerWeight = instability;
                        animationWeight = animation > 0.0f && MaterialAnimatesWithTime(material) ? animation : 0.0f;
                    }
                }
            }
        }
    }
    if (!QuadAny(max(animationWeight, flickerWeight) > 0.0f))
    {
        return;
    }

    // 1.〜2. 表示位置の三角形を復元し、quad 単位でマテリアルを評価する。
    uint4 chosenId;
    float2 shadePosition;
    bool found = FindDisplayTriangle(pixel, displayExtent, internalExtent, chosenId, shadePosition);
    // 表示の端でも補助レーンを隣の画素位置に置き、微分の間隔を保つ。
    shadePosition += float2(thread.xy - pixel);
    if (found && DisplayDetailIndices.w != 0u)
    {
        // 専用シェーダーの微分には、同じグラフを使う三角形の属性を渡す。
        found = gSceneInstances[chosenId.x].MaterialIndex + 1u == DisplayDetailIndices.w;
    }
    const bool animateWithDetail = QuadAny(animationWeight > 0.0f) &&
                                   BlockHasDetail(pixel & ~1u, displayExtent, internalExtent);
    GBufferOutput display = (GBufferOutput)0;
    InternalSurface low;
    bool applyDetail = false;
    float weight = 0.0f;
    [branch] if ((animateWithDetail || QuadAny(flickerWeight > 0.0f)) && QuadAny(found))
    {
        // 三角形の無いスレッドは、quad の隣の三角形を延長して評価する（微分の相手になるだけで、結果は使わない）
        uint4 shadeId = chosenId;
        const uint4 idX = QuadReadAcrossX(chosenId), idY = QuadReadAcrossY(chosenId),
                    idD = QuadReadAcrossDiagonal(chosenId);
        const uint foundBit = found ? 1u : 0u;
        const bool foundX = QuadReadAcrossX(foundBit) != 0u, foundY = QuadReadAcrossY(foundBit) != 0u;
        if (!found)
        {
            shadeId = foundX ? idX : (foundY ? idY : idD);
        }
        PSInput3D input;
        float3 bary;
        const bool reconstructed = ReconstructWithBarycentrics(shadeId, shadePosition, displayExtent, input, bary);
        float grazingWeight = 0.0f;
        if (found && reconstructed && flickerWeight > 0.0f)
        {
            const float3 viewDirection = SurfaceViewDirectionCommon(input.WorldPos, CameraPos);
            const float facing = abs(dot(input.Normal, viewDirection));
            grazingWeight = flickerWeight * (1.0f - smoothstep(kFullGrazingWeight, kNoGrazingWeight, facing));
        }
        weight = max(animateWithDetail ? animationWeight : 0.0f, grazingWeight);
        if (inside && found && reconstructed && weight > 0.0f)
        {
            // 輪郭を除外し、同じ面の内部解像度の色を表示画素の位置へ補間する。
            const float2 uv = (float2(pixel) + 0.5f) / float2(displayExtent);
            const float2 internalPosition = InternalPositionForDisplayUv(uv, internalExtent);
            applyDetail = InterpolateInternalSurface(internalPosition, internalExtent, chosenId, input.Position.z, low);
        }
        if (QuadAny(!reconstructed) || !QuadAny(applyDetail))
        {
            return;
        }
        display = Shade(input, shadeId, displayExtent);
    }
    if (!applyDetail)
    {
        return;
    }

    // 4. 置き換え先 = TSR 入力の補間 + 細部
    const float3 sceneDetailed = max(low.Scene + low.Lighting * (display.Color.rgb - low.Albedo) +
                                         (display.EmissionAO.rgb - low.Emission),
                                     0.0f);
    const float exposure = DisplayDetailExposure();
    const float3 target = low.DisplayColor + DisplayApprox(sceneDetailed, exposure) - DisplayApprox(low.Scene, exposure);
    const float4 tsr = Output[pixel];
    // 再評価色でも前フレームからの変化を小さくできる範囲だけ補正する。
    const float3 adjustment = target - currentColor;
    const float closest = dot(adjustment, previousOffset) / max(dot(adjustment, adjustment), 1.0e-8f);
    const float3 color = tsr.rgb + adjustment * (weight * saturate(closest));
    Output[pixel] = float4(max(color, 0.0f), tsr.a);
}
