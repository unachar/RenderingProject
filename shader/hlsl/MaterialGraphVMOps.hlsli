// =====================================================================================================
// マテリアルグラフ VM の命令本体（MaterialGraphVM.hlsli から include する。単体では使わない）
//  ・インタープリター（MGVM_INTERPRETER = 1）：switch の case として展開される
//  ・専用シェーダー（MGVM_INTERPRETER = 0）：生成コードが命令ごとに MGVM_OP を定義して include し、
//    #if で該当する命令の本体だけを残す（switch もレジスタの動的添字も無くなる）
// 本体が使う名前：a b c d imm result R input materialSampler normal viewDirection localPos objectScale
//                 solidNormal time worldSolid、MGVM_ARGS1 / MGVM_ARGS2 / MGVM_IMM1（追加の引数・即値）
// 命令の意味を変えるときはここだけを直せば、インタープリターと専用シェーダーの両方に反映される。
// =====================================================================================================
#ifndef MGVM_INTERPRETER
#error MaterialGraphVMOps.hlsli is included only from MaterialGraphVM.hlsli or generated material shaders
#endif
#define MGVM_WANT(x) (MGVM_INTERPRETER || MGVM_OP == (x))
// 回数が即値で決まるループ：インタープリターでは展開しない（どの命令の本体も同じ大きさに抑える）。
// 専用シェーダーでは回数が定数になるので、コンパイラーが展開・畳み込みできるよう属性を付けない
#ifndef MGVM_LOOP
#if MGVM_INTERPRETER
#define MGVM_LOOP [loop]
#else
#define MGVM_LOOP
#endif
#define MGVM_LOOP_DEFINED_HERE 1
#endif

#if MGVM_WANT(MG_OP_CONST)
MGVM_CASE(MG_OP_CONST)
        result = imm;
        break;
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_INPUT)
MGVM_CASE(MG_OP_INPUT)
    {
        uint which = (uint)imm.x;
        if (which == 0u) result = float4(input.UV, 0, 0);
        else if (which == 1u) result = float4(input.WorldPos, 0);
        else if (which == 2u) result = float4(localPos, 0);
        else if (which == 3u) result = float4(worldSolid ? input.WorldPos : localPos, 0);
        else if (which == 4u) result = float4(normal, 0);
        else if (which == 5u) result = float4(viewDirection, 0);
        else if (which == 6u) result = time.xxxx;
        else if (which == 7u) result = float4(reflect(-viewDirection, normal), 0);
        else if (which == 8u) result = input.VertexColor;
#ifdef MG_VM_CAMERA_DISTANCE
        else if (which == 9u) result = MG_VM_CAMERA_DISTANCE(input).xxxx;
#else
        else if (which == 9u) result = length(input.WorldPos - input.CameraPos).xxxx;
#endif
        else if (which == 10u) result = float4(input.ObjectToWorld[3].xyz, 0);
        else if (which == 11u) result = float4(objectScale, 0);
        else if (which == 12u) result = float4(SafeNormalizeCommon(input.ObjectToWorld[1].xyz, float3(0, 1, 0)), 0);
        else if (which == 13u) result = length(input.BoundsExtents * objectScale).xxxx;
        else if (which == 14u) result = float4(input.BoundsCenter, 0);
        else if (which == 15u) result = float4(input.BoundsExtents * 2, 0);
        else if (which == 16u) result = float4(input.BoundsCenter - input.BoundsExtents, 0);
        else if (which == 17u) result = float4(input.BoundsCenter + input.BoundsExtents, 0);
        else if (which == 18u)
            result = float4((localPos - (input.BoundsCenter - input.BoundsExtents)) / (input.BoundsExtents * 2), 0);
        else if (which == 19u) result = input.InstanceRandom.xxxx;
        else if (which == 20u) result = float4(input.CameraPos, 0);
#ifdef MG_VM_PIXEL_DEPTH
        else if (which == 21u) result = MG_VM_PIXEL_DEPTH(input).xxxx;
#else
        else if (which == 21u) result = mul(float4(input.WorldPos, 1), MG_VM_VIEW_MATRIX).z.xxxx;
#endif
        else if (which == 23u) result = input.FaceSign.xxxx;
        else if (which == 24u) result = input.DepthSeparation.xxxx;
        else if (which == 25u) result = input.MatterProperties;
        else
        {
            float4 clip = MG_VM_CLIP_POSITION(input.WorldPos);
            float2 ndc = clip.xy / (abs(clip.w) > 1e-6f ? clip.w : 1e-6f);
            result = float4(ndc * float2(0.5f, -0.5f) + 0.5f, 0, 0);
        }
        break;
    }
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_ANTIALIASED_MASK)
MGVM_CASE(MG_OP_ANTIALIASED_MASK)
#ifdef MG_VM_STANDALONE
        result = step(b.x, a.x).xxxx;
#else
        result = saturate(0.5f + (a.x - b.x) / max(fwidth(a.x), 1e-5f)).xxxx;
#endif
        break;
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_UNARY)
MGVM_CASE(MG_OP_UNARY)
    {
        uint kind = (uint)imm.x; // MaterialNodeKind::Abs からの番号
        if (kind == 0u) result = abs(a);
        else if (kind == 1u) result = ceil(a);
        else if (kind == 2u) result = floor(a);
        else if (kind == 3u) result = frac(a);
        else if (kind == 4u) result = round(a);
        else if (kind == 5u) result = trunc(a);
        else if (kind == 6u) result = sign(a);
        else if (kind == 7u) result = 1 - a;
        else if (kind == 8u) result = saturate(a);
        else if (kind == 9u) result = sqrt(max(a, 0.0f));
        else if (kind == 10u) result = sin(a);
        else if (kind == 11u) result = cos(a);
        else if (kind == 12u) result = tan(a);
        else if (kind == 13u) result = asin(clamp(a, -1.0f, 1.0f));
        else if (kind == 14u) result = acos(clamp(a, -1.0f, 1.0f));
        else if (kind == 15u) result = atan(a);
        else if (kind == 16u) result = exp(a);
        else result = log2(max(a, 1e-8f));
        break;
    }
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_BINARY)
MGVM_CASE(MG_OP_BINARY)
    {
        uint kind = (uint)imm.x; // MaterialNodeKind::Power からの番号
        if (kind == 0u) result = MGVM_SafePow(a, b);
        else if (kind == 1u) result = min(a, b);
        else if (kind == 2u) result = max(a, b);
        else if (kind == 3u) result = MGVM_SafeFmod(a, b);
        else if (kind == 4u) result = step(a, b);
        else result = MGVM_SafeAtan2(a, b);
        break;
    }
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_ARITH)
MGVM_CASE(MG_OP_ARITH)
    {
        uint kind = (uint)imm.x;
        if (kind == 0u) result = a + b;
        else if (kind == 1u) result = a - b;
        else if (kind == 2u) result = a * b;
        else if (kind == 3u) result = a / b;
        else if (kind == 4u) result = lerp(a, b, c);
        else if (kind == 5u) result = clamp(a, b, c);
        else if (kind == 6u) result = smoothstep(a, b, c);
        else if (kind == 7u) result = (a + b) * c;
        else if (kind == 9u) result = MGVM_SafeDivide(a, b); // Divide ノード
        else
        {
            // TextureNoise::Smooth と同じ（スタジオのソリッドテクスチャ）
            float4 t = saturate((c - a) / max(b - a, 1e-6f));
            result = t * t * (3 - 2 * t);
        }
        break;
    }
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_COMPONENT)
MGVM_CASE(MG_OP_COMPONENT)
    {
        uint component = min((uint)imm.x, 3u);
        result = a[component].xxxx;
        break;
    }
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_PROMOTE4)
MGVM_CASE(MG_OP_PROMOTE4)
        result = float4(a.xyz, 1);
        break;
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_ZEROFILL)
MGVM_CASE(MG_OP_ZEROFILL)
    {
        uint count = (uint)imm.x;
        result = float4(a.x, count > 1u ? a.y : 0, count > 2u ? a.z : 0, count > 3u ? a.w : 0);
        break;
    }
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_SWIZZLE)
MGVM_CASE(MG_OP_SWIZZLE)
    {
        uint4 s = (uint4)imm;
        float4 source = a;
        result = float4(s.x < 4u ? source[s.x] : 0, s.y < 4u ? source[s.y] : 0, s.z < 4u ? source[s.z] : 0,
                        s.w < 4u ? source[s.w] : 0);
        break;
    }
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_APPEND)
MGVM_CASE(MG_OP_APPEND)
    {
        uint na = (uint)imm.x;
        float values[8] = {a.x, a.y, a.z, a.w, b.x, b.y, b.z, b.w};
        [unroll] for (uint k = 0; k < 4u; ++k)
        {
            uint source = k < na ? k : 4u + (k - na);
            result[k] = k < na + (uint)imm.y ? values[min(source, 7u)] : 0.0f;
        }
        break;
    }
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_DOT3)
MGVM_CASE(MG_OP_DOT3)
        result = dot(a.xyz, b.xyz).xxxx;
        break;
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_CROSS)
MGVM_CASE(MG_OP_CROSS)
        result = float4(cross(a.xyz, b.xyz), 0);
        break;
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_LENGTH)
MGVM_CASE(MG_OP_LENGTH)
    {
        uint count = (uint)imm.x;
        float4 v = float4(a.x, count > 1u ? a.y : 0, count > 2u ? a.z : 0, count > 3u ? a.w : 0);
        result = length(v).xxxx;
        break;
    }
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_DISTANCE3)
MGVM_CASE(MG_OP_DISTANCE3)
        result = distance(a.xyz, b.xyz).xxxx;
        break;
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_NORMALIZE3)
MGVM_CASE(MG_OP_NORMALIZE3)
        result = float4(normalize(a.xyz), 0);
        break;
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_TEXCOORD)
MGVM_CASE(MG_OP_TEXCOORD)
        result = float4(input.UV * imm.xy, 0, 0);
        break;
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_ROTATE2)
MGVM_CASE(MG_OP_ROTATE2)
    {
        float s = 0.0f;
        float co = 1.0f;
        sincos(c.x, s, co);
        float2 delta = a.xy - b.xy;
        result = float4(b.xy + float2(delta.x * co - delta.y * s, delta.x * s + delta.y * co), 0, 0);
        break;
    }
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_DESATURATE)
MGVM_CASE(MG_OP_DESATURATE)
        result = float4(lerp(a.xyz, dot(a.xyz, float3(0.3f, 0.59f, 0.11f)).xxx, b.x), 0);
        break;
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_IF)
MGVM_CASE(MG_OP_IF)
    {
        uint4 i1 = MGVM_ARGS1;
        float4 lessValue = R[i1.x];
        result = a.x > b.x ? c : (a.x == b.x ? d : lessValue);
        break;
    }
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_SPHEREMASK)
MGVM_CASE(MG_OP_SPHEREMASK)
    {
        float dd = distance(a.xyz, b.xyz) / max(c.x, 1e-5f);
        result = saturate((1.0f - dd) / max(1.0f - d.x, 1e-5f)).xxxx;
        break;
    }
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_CHEAPCONTRAST)
MGVM_CASE(MG_OP_CHEAPCONTRAST)
        result = saturate(lerp(-b.x, 1 + b.x, a.x)).xxxx;
        break;
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_VALUENOISE)
MGVM_CASE(MG_OP_VALUENOISE)
        result = MGVM_ValueNoise(a.xyz * b.x).xxxx;
        break;
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_REMAP)
MGVM_CASE(MG_OP_REMAP)
    {
        uint4 i1 = MGVM_ARGS1;
        float4 outHigh = R[i1.x];
        result = d.x + (outHigh.x - d.x) * MGVM_SafeDivide(a - b.x, (c.x - b.x).xxxx);
        break;
    }
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_POSTERIZE)
MGVM_CASE(MG_OP_POSTERIZE)
    {
        float steps = max(b.x, 1.0f);
        result = floor(a * steps) * rcp(steps);
        break;
    }
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_HUESHIFT)
MGVM_CASE(MG_OP_HUESHIFT)
        result = float4(MGVM_HueShift(a.xyz, b.x), 0);
        break;
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_BLEND)
MGVM_CASE(MG_OP_BLEND)
        result = float4(a.xyz + (MGVM_Blend((int)imm.x, a.xyz, b.xyz) - a.xyz) * c.x, 0);
        break;
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_RADIALGRADIENT)
MGVM_CASE(MG_OP_RADIALGRADIENT)
        result = pow(saturate(1 - distance(a.xy, b.xy) / max(c.x, 1e-5f)), max(d.x, 1e-4f)).xxxx;
        break;
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_NOISE)
MGVM_CASE(MG_OP_NOISE)
    {
        // プロシージャルスタジオと同じ TextureNoise::Noise（呼び出しはここ 1 か所だけ）
        uint4 i1 = MGVM_ARGS1;
        uint4 i2 = MGVM_ARGS2;
        float4 imm1 = MGVM_IMM1;
        TextureNoise::NoiseSettings settings;
        settings.Frequency = max(b.x, 0.001f);
        settings.Octaves = clamp((int)c.x, 1, 12);
        settings.Lacunarity = d.x;
        settings.Gain = R[i1.x].x;
        settings.WarpStrength = R[i1.y].x;
        settings.RidgeOffset = R[i1.z].x;
        settings.Direction = R[i1.w].x;
        settings.Anisotropy = clamp(R[i2.x].x, 1.0f, 8.0f);
        settings.KernelFrequency = R[i2.y].x;
        settings.Phase = R[i2.z].x;
        settings.Tileable = imm1.x > 0.5f ? 1u : 0u;
        float3 p = clamp(a.xyz, -10000.0f, 10000.0f);
#if !MGVM_INTERPRETER && defined(MG_SPEC_NOISE_LOD)
        // 専用ピクセルシェーダーだけ：画素に収まらない細かいオクターブを省く（FBm のみ。noise.hlsl の FractalSum）
#ifdef MGVM_NOISE_FOOTPRINT
        // 生成コードが分岐の外で求めた値（分岐の中では微分が使えないため）。式は下と同じ
        const float noiseFootprint = MGVM_NOISE_FOOTPRINT;
#else
        const float noiseFootprint = max(length(ddx(p)), length(ddy(p)));
#endif
        result = TextureNoise::Noise(p, (uint)imm.x, (uint)imm.y, MGVM_Seed(imm.z, imm.w), settings, noiseFootprint).xxxx;
#elif MGVM_INTERPRETER
        result = TextureNoise::Noise(p, (uint)imm.x, (uint)imm.y, MGVM_Seed(imm.z, imm.w), settings, noiseFootprint).xxxx;
#else
        result = TextureNoise::Noise(p, (uint)imm.x, (uint)imm.y, MGVM_Seed(imm.z, imm.w), settings).xxxx;
#endif
        break;
    }
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_WORLEY)
MGVM_CASE(MG_OP_WORLEY)
        result = float4(TextureNoise::Worley(a.xyz, MGVM_Seed(imm.x, imm.y), 0), 0, 0);
        break;
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_NOISECOMBINE)
MGVM_CASE(MG_OP_NOISECOMBINE)
        result = MGVM_NoiseCombine((int)imm.x, a.x, b.x, c.x, imm.y > 0.5f).xxxx;
        break;
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_VORONOI)
MGVM_CASE(MG_OP_VORONOI)
        result = MGVM_Voronoi(a.xy, b.x, imm.x > 0.5f).xxxx;
        break;
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_MOTE_TERRAIN)
MGVM_CASE(MG_OP_MOTE_TERRAIN)
        result = MGMoteTerrain(a.x, a.y, b.x, c.x, d.x).xxxx;
        break;
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_MOTE_STONE)
MGVM_CASE(MG_OP_MOTE_STONE)
        result = MGMoteStone(a.x, a.y, b.x, c.x, d.x).xxxx;
        break;
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_TERRAIN_EROSION)
MGVM_CASE(MG_OP_TERRAIN_EROSION)
        result = MGTerrainErosion(a.x, a.y, b.x, c.x, d.x).xxxx;
        break;
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_TERRAIN_CLIFF)
MGVM_CASE(MG_OP_TERRAIN_CLIFF)
        result = MGTerrainCliff(a.x, b.x, c.x, d.x).xxxx;
        break;
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_TERRAIN_TEMPERATURE)
MGVM_CASE(MG_OP_TERRAIN_TEMPERATURE)
        result = MGTerrainTemperature(a.x, a.y, b.x, c.x, d.x).xxxx;
        break;
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_TERRAIN_MOISTURE)
MGVM_CASE(MG_OP_TERRAIN_MOISTURE)
        result = MGTerrainMoisture(a.x, a.y, b.x, c.x).xxxx;
        break;
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_TERRAIN_BIOME)
MGVM_CASE(MG_OP_TERRAIN_BIOME)
        result = MGTerrainBiomeVector(a.x, b.x, c.x, d.x);
        break;
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_TERRAIN_BIOME_COLOR)
MGVM_CASE(MG_OP_TERRAIN_BIOME_COLOR)
    {
        uint mountain = MGVM_ARGS1.x;
        result = float4(a.x * b.xyz + a.y * c.xyz + a.z * d.xyz + a.w * R[mountain].xyz, 0);
        break;
    }
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_PROCEDURAL_UV_WARP)
MGVM_CASE(MG_OP_PROCEDURAL_UV_WARP)
        result = float4(MGProceduralUVWarpVector(a.xy, b.x, c.x, d.x), 0, 0);
        break;
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_PROCEDURAL_CELL_EDGES)
MGVM_CASE(MG_OP_PROCEDURAL_CELL_EDGES)
        result = MGProceduralCellEdgesVector(a.xy, b.x, c.x, d.x).xxxx;
        break;
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_PROCEDURAL_ROCK_STRATA)
MGVM_CASE(MG_OP_PROCEDURAL_ROCK_STRATA)
        result = MGProceduralRockStrataVector(a.xyz, b.x, c.x, d.x).xxxx;
        break;
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_BLENDANGLE)
MGVM_CASE(MG_OP_BLENDANGLE)
    {
        float3 t = a.xyz + float3(0, 0, 1);
        float3 u = b.xyz * float3(-1, -1, 1);
        result = float4(normalize(t * dot(t, u) / max(t.z, 1e-5f) - u), 0);
        break;
    }
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_FLATTEN)
MGVM_CASE(MG_OP_FLATTEN)
        result = float4(normalize(a.xyz + (float3(0, 0, 1) - a.xyz) * b.x), 0);
        break;
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_ROTATEAXIS)
MGVM_CASE(MG_OP_ROTATEAXIS)
    {
        float3 axis = normalize(a.xyz);
        float3 closest = c.xyz + axis * dot(axis, d.xyz - c.xyz);
        float3 u = d.xyz - closest;
        float3 v = cross(axis, u);
        float angle = b.x * 6.28318531f;
        float sinAngle = 0.0f;
        float cosAngle = 1.0f;
        sincos(angle, sinAngle, cosAngle);
        result = float4(closest + u * cosAngle + v * sinAngle - d.xyz, 0);
        break;
    }
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_BLACKBODY)
MGVM_CASE(MG_OP_BLACKBODY)
        result = float4(MGVM_BlackBody(a.x), 0);
        break;
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_PARALLAX_UV)
MGVM_CASE(MG_OP_PARALLAX_UV)
    {
        result = a;
        if (b.z <= 0 || c.x <= 0) break;
        int steps = (int)clamp(d.x, 8, 64);
        // 正面から見るほど（b.z = 接空間の視線の z 成分が 1 に近いほど）少ないステップで足りる。斜めでは指定のステップ数のまま
        steps = max(8, (int)lerp((float)steps, (float)steps * 0.25f, saturate(b.z)));
        const float invSteps = rcp((float)steps);
        const float2 delta = b.xy * clamp(c.x, 0.0f, 0.2f) * rcp(max(b.z, 0.1f)) * invSteps;
        float previous = 0.0f;
        float layerDepth = 0.0f;
        float2 uv = a.xy;
        // 専用シェーダーで値が定数になっても展開しない（最大 65 回のサンプル + 早期終了。展開すると巨大になるだけ）
        [loop] for (int i = 0; i <= steps; ++i)
        {
            const float difference = layerDepth - (1.0f - saturate(MGVM_Sample((uint)imm.x, uv, materialSampler).r));
            if (difference >= 0.0f)
            {
                result.xy = uv + delta * saturate(difference * rcp(max(difference - previous, 1e-5f)));
                break;
            }
            previous = difference;
            layerDepth += invSteps;
            uv -= delta;
        }
        break;
    }
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_TEXSAMPLE)
MGVM_CASE(MG_OP_TEXSAMPLE)
    {
        result = MGVM_Sample((uint)imm.x, a.xy, materialSampler);
        if ((uint)imm.y == 1u)
        {
            result = MGVM_UnpackNormal(result);
        }
        break;
    }
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_FLOW_MAP)
MGVM_CASE(MG_OP_FLOW_MAP)
    {
        uint2 extra = MGVM_ARGS1.xy;
        float phaseA = frac(c.x * d.x + R[extra.y].x);
        float phaseB = frac(phaseA + 0.5f);
        float2 displacement = (b.xy * 2 - 1) * R[extra.x].x;
        float2 uvA = a.xy - displacement * (phaseA - 0.5f);
        float2 uvB = a.xy - displacement * (phaseB - 0.5f);
        float weightA = smoothstep(0, 1, 1 - abs(2 * phaseA - 1));
#if defined(SHADER_VISIBILITY_RESOLVE) || defined(MG_VM_STANDALONE)
        float4 sampleA = MGVM_Sample((uint)imm.x, uvA, materialSampler);
        float4 sampleB = MGVM_Sample((uint)imm.x, uvB, materialSampler);
#else
        // Use the base UV gradients so phase resets do not disturb mip selection.
        Texture2D<float4> source = LoadMaterialTexture((uint)imm.x);
        float2 dx = ddx(a.xy), dy = ddy(a.xy);
        float4 sampleA = source.SampleGrad(materialSampler, uvA, dx, dy);
        float4 sampleB = source.SampleGrad(materialSampler, uvB, dx, dy);
#endif
        if ((uint)imm.y == 1u)
        {
            float3 n = lerp(MGVM_UnpackNormal(sampleB).xyz, MGVM_UnpackNormal(sampleA).xyz, weightA);
            result = float4(SafeNormalizeCommon(n, float3(0, 0, 1)), 1);
        }
        else
        {
            result = lerp(sampleB, sampleA, weightA);
        }
        break;
    }
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_CONVERTHEIGHT)
MGVM_CASE(MG_OP_CONVERTHEIGHT)
        result = MGVM_ConvertTap((uint)imm.x, a.xy, materialSampler, (int)imm.y, imm.z > 0.5f, b.x, c.x).xxxx;
        break;
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_CONVERTNORMAL)
MGVM_CASE(MG_OP_CONVERTNORMAL)
    {
        uint4 i1 = MGVM_ARGS1;
        Texture2D source = LoadMaterialTexture((uint)imm.x);
        int channel = (int)imm.y;
        bool invert = imm.z > 0.5f;
        float contrast = b.x;
        float bias = c.x;
        float strength = d.x;
        float radius = max(R[i1.x].x, 1e-5f);
        float2 uv = a.xy;
        float l = MGVM_ConvertTapTexture(source, uv + float2(-radius, 0), materialSampler, channel, invert, contrast, bias);
        float rr = MGVM_ConvertTapTexture(source, uv + float2(radius, 0), materialSampler, channel, invert, contrast, bias);
        float up = MGVM_ConvertTapTexture(source, uv + float2(0, -radius), materialSampler, channel, invert, contrast, bias);
        float down = MGVM_ConvertTapTexture(source, uv + float2(0, radius), materialSampler, channel, invert, contrast, bias);
        float dx = rr - l;
        float dy = down - up;
        if (imm.w > 0.5f)
        {
            float lu = MGVM_ConvertTapTexture(source, uv + float2(-radius, -radius), materialSampler, channel, invert, contrast, bias);
            float ru = MGVM_ConvertTapTexture(source, uv + float2(radius, -radius), materialSampler, channel, invert, contrast, bias);
            float ld = MGVM_ConvertTapTexture(source, uv + float2(-radius, radius), materialSampler, channel, invert, contrast, bias);
            float rd = MGVM_ConvertTapTexture(source, uv + float2(radius, radius), materialSampler, channel, invert, contrast, bias);
            dx = ((ru - lu) + dx * 2.0f + (rd - ld)) * 0.25f;
            dy = ((ld - lu) + dy * 2.0f + (rd - ru)) * 0.25f;
        }
        result = float4(normalize(float3(-dx * strength, -dy * strength, 1.0f)), 0.0f);
        break;
    }
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_SOLIDVOLUME)
MGVM_CASE(MG_OP_SOLIDVOLUME)
    {
        // ProcStudio::VolumeFromImage と同じ重ね方（imm：テクスチャ, シード下位, シード上位, グレー）
        Texture2D source = LoadMaterialTexture((uint)imm.x);
        uint seed = MGVM_Seed(imm.y, imm.z);
        // 遠くでは細かいオクターブは寄与が小さく（振幅は 0.5^オクターブ）画素より細かくなるので、距離に応じて上限を下げる
        const float3 cameraDelta = input.WorldPos - input.CameraPos;
        const float cameraDistanceSq = dot(cameraDelta, cameraDelta);
        int octaveCap = 6;
        if (cameraDistanceSq > 3600.0f)
        {
            octaveCap = 3;
        }
        else if (cameraDistanceSq > 400.0f)
        {
            octaveCap = 4;
        }
        int octaves = clamp((int)b.x, 1, octaveCap);
        float3 p = a.xyz;
        float sinAngle = 0.0f;
        float cosAngle = 1.0f;
        sincos(p.y * 6.28318531f, sinAngle, cosAngle);
        const float baseSwing = round(c.x * 2.0f) * 0.5f;
        float4 sum = 0.0f;
        float norm = 0.0f;
        float amplitude = 1.0f;
        float scale = 1.0f;
        MGVM_LOOP for (int o = 0; o < octaves; ++o)
        {
            uint h = TextureNoise::Hash(seed + (uint)o * 977u);
            float swing = baseSwing * amplitude;
            float ox = swing * cosAngle + TextureNoise::Unit(h);
            float oz = swing * sinAngle + TextureNoise::Unit(TextureNoise::Hash(h));
            float4 first = source.SampleLevel(materialSampler, float2(p.x * scale + ox, p.z * scale + oz), 0);
            float4 second = source.SampleLevel(materialSampler, float2(p.z * scale - oz + 0.37f, p.y * scale + ox), 0);
            sum += (first * 0.7f + second * 0.3f) * amplitude;
            norm += amplitude;
            amplitude *= 0.5f;
            scale *= 2.0f;
        }
        result = sum * rcp(max(norm, 1e-5f));
        if (imm.w > 0.5f)
        {
            float gray = (result.r + result.g + result.b) * (1.0f / 3.0f);
            result = float4(gray, gray, gray, result.a);
        }
        break;
    }
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_SOLIDSTOCHASTIC)
MGVM_CASE(MG_OP_SOLIDSTOCHASTIC)
    {
        // imm：テクスチャ, シード下位, シード上位, グレー
        Texture2D source = LoadMaterialTexture((uint)imm.x);
        uint seed = MGVM_Seed(imm.y, imm.z);
        float3 w = pow(abs(solidNormal) + 1e-5f, max(b.x, 0.01f));
        w *= rcp(dot(w, 1.0f));
        float randomness = saturate(c.x);
        float3 p = a.xyz;
#if defined(__SHADER_TARGET_STAGE) && defined(__SHADER_STAGE_PIXEL) && !defined(SHADER_VISIBILITY_RESOLVE) && \
    !defined(MG_VM_STANDALONE)
#if __SHADER_TARGET_STAGE == __SHADER_STAGE_PIXEL
#define MGVM_STOCHASTIC_SKIP 1
#endif
#endif
#ifdef MGVM_STOCHASTIC_SKIP
        // Skip zero-weight projection axes uniformly across each 2x2 quad (up to 3x fewer hex taps).
        const float3 quadWeight = max(max(w, QuadReadAcrossX(w)), max(QuadReadAcrossY(w), QuadReadAcrossDiagonal(w)));
        const float2 dxYz = ddx(p.yz);
        const float2 dyYz = ddy(p.yz);
        const float2 dxXz = ddx(p.xz);
        const float2 dyXz = ddy(p.xz);
        const float2 dxXy = ddx(p.xy);
        const float2 dyXy = ddy(p.xy);
        float4 sampleX = 0.0f;
        float4 sampleY = 0.0f;
        float4 sampleZ = 0.0f;
        [branch] if (quadWeight.x > 0.0f)
        {
            sampleX = MGVM_HexSampleGrad(source, p.yz, dxYz, dyYz, materialSampler, TextureNoise::Hash(seed), randomness);
        }
        [branch] if (quadWeight.y > 0.0f)
        {
            sampleY = MGVM_HexSampleGrad(source, p.xz, dxXz, dyXz, materialSampler,
                                         TextureNoise::Hash(seed + 0x9E3779B9u), randomness);
        }
        [branch] if (quadWeight.z > 0.0f)
        {
            sampleZ = MGVM_HexSampleGrad(source, p.xy, dxXy, dyXy, materialSampler,
                                         TextureNoise::Hash(seed + 0x3C6EF372u), randomness);
        }
        result = sampleX * w.x + sampleY * w.y + sampleZ * w.z;
#undef MGVM_STOCHASTIC_SKIP
#else
        result = MGVM_HexSampleGrad(source, p.yz, float2(0.0f, 0.0f), float2(0.0f, 0.0f), materialSampler,
                                    TextureNoise::Hash(seed), randomness) * w.x +
                 MGVM_HexSampleGrad(source, p.xz, float2(0.0f, 0.0f), float2(0.0f, 0.0f), materialSampler,
                                    TextureNoise::Hash(seed + 0x9E3779B9u), randomness) * w.y +
                 MGVM_HexSampleGrad(source, p.xy, float2(0.0f, 0.0f), float2(0.0f, 0.0f), materialSampler,
                                    TextureNoise::Hash(seed + 0x3C6EF372u), randomness) * w.z;
#endif
        if (imm.w > 0.5f)
        {
            float gray = (result.r + result.g + result.b) * (1.0f / 3.0f);
            result = float4(gray, gray, gray, result.a);
        }
        break;
    }
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_TRIPLANAR)
MGVM_CASE(MG_OP_TRIPLANAR)
    {
        // imm：テクスチャ, グレー, サンプラー（1 = 法線）
        Texture2D source = LoadMaterialTexture((uint)imm.x);
        float3 w = pow(abs(solidNormal) + 1e-5f, max(b.x, 0.01f));
        w *= rcp(dot(w, 1.0f));
        float3 p = a.xyz;
#if defined(__SHADER_TARGET_STAGE) && defined(__SHADER_STAGE_PIXEL) && !defined(SHADER_VISIBILITY_RESOLVE) && \
    !defined(MG_VM_STANDALONE)
#if __SHADER_TARGET_STAGE == __SHADER_STAGE_PIXEL
#define MGVM_TRIPLANAR_SKIP 1
#endif
#endif
#ifdef MGVM_TRIPLANAR_SKIP
        // 重み 0 の投影軸は読まない。判定は 2x2 クアッド単位（クアッド内の誰かが使う軸は全員が読む）なので、
        // 暗黙微分（ミップ選択）は従来と同じ。読まない項は 0 * 重み 0 = 0 で、式の形も同じなので結果は変わらない
        float3 quadWeight = max(max(w, QuadReadAcrossX(w)), max(QuadReadAcrossY(w), QuadReadAcrossDiagonal(w)));
        // 分岐の中で暗黙微分（SampleBias）を使うと DXC が「wave 依存の制御フロー内の勾配演算」と警告するため、
        // 微分は分岐の外で取り、分岐の中は SampleGrad で読む（ミップバイアスは SampleMaterialGradCommon が反映する）
        const float2 dxYz = ddx(p.yz), dyYz = ddy(p.yz);
        const float2 dxXz = ddx(p.xz), dyXz = ddy(p.xz);
        const float2 dxXy = ddx(p.xy), dyXy = ddy(p.xy);
        float4 sampleX = 0, sampleY = 0, sampleZ = 0;
        [branch] if (quadWeight.x > 0)
        {
            sampleX = SampleMaterialGradCommon(source, materialSampler, p.yz, dxYz, dyYz);
        }
        [branch] if (quadWeight.y > 0)
        {
            sampleY = SampleMaterialGradCommon(source, materialSampler, p.xz, dxXz, dyXz);
        }
        [branch] if (quadWeight.z > 0)
        {
            sampleZ = SampleMaterialGradCommon(source, materialSampler, p.xy, dxXy, dyXy);
        }
        result = sampleX * w.x + sampleY * w.y + sampleZ * w.z;
#undef MGVM_TRIPLANAR_SKIP
#else
        result = MGVM_Sample((uint)imm.x, p.yz, materialSampler) * w.x +
                 MGVM_Sample((uint)imm.x, p.xz, materialSampler) * w.y +
                 MGVM_Sample((uint)imm.x, p.xy, materialSampler) * w.z;
#endif
        if (imm.y > 0.5f)
        {
            float gray = (result.r + result.g + result.b) * (1.0f / 3.0f);
            result = float4(gray, gray, gray, result.a);
        }
        if ((uint)imm.z == 1u)
        {
            result = MGVM_UnpackNormal(result);
        }
        break;
    }
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_THREERAMP)
MGVM_CASE(MG_OP_THREERAMP)
        result = float4(a.x < 0.5f ? lerp(b.xyz, c.xyz, a.x * 2) : lerp(c.xyz, d.xyz, (a.x - 0.5f) * 2), 0);
        break;
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_FRESNEL)
MGVM_CASE(MG_OP_FRESNEL)
        result = pow(1 - saturate(dot(normal, viewDirection)), max(a.x, 0.0f)).xxxx;
        break;
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_COLORADJUST)
MGVM_CASE(MG_OP_COLORADJUST)
    {
        float3 color = (a.xyz * b.x - 0.5f) * c.x + 0.5f;
        float luminance = dot(color, float3(0.2126f, 0.7152f, 0.0722f));
        result = float4(lerp(luminance.xxx, color, d.x), 0);
        break;
    }
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_SLOPEMASK)
MGVM_CASE(MG_OP_SLOPEMASK)
    {
        float softness = max(c.x, 1e-4f);
        float t = saturate((dot(normal, normalize(a.xyz)) - (b.x - softness)) / (2 * softness));
        result = (t * t * (3 - 2 * t)).xxxx;
        break;
    }
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_TRANSFORM)
MGVM_CASE(MG_OP_TRANSFORM)
    {
        uint mode = (uint)imm.x;
        float3x3 axes = (float3x3)input.ObjectToWorld;
        if (mode == 0u) result = float4(mul(a.xyz, axes), 0);
        else if (mode == 1u)
            result = float4(MaterialGraphObjectPosition(a.xyz + input.ObjectToWorld[3].xyz, input.ObjectToWorld), 0);
        else if (mode == 2u) result = float4(mul(float4(a.xyz, 1), input.ObjectToWorld).xyz, 0);
        else if (mode == 3u) result = float4(MaterialGraphObjectPosition(a.xyz, input.ObjectToWorld), 0);
        else if (mode == 4u) result = float4(mul(a.xyz, (float3x3)MG_VM_VIEW_MATRIX), 0);
        else result = float4(mul((float3x3)MG_VM_VIEW_MATRIX, a.xyz), 0);
        break;
    }
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_DITHER)
MGVM_CASE(MG_OP_DITHER)
    {
        uint2 p = (uint2)max(input.PixelPos, 0.0f) & 3u;
        const uint table[16] = {0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5};
        float threshold = (table[(p.y << 2u) | p.x] + 0.5f) / 16.0f;
        result = (a.x > threshold ? 1.0f : 0.0f).xxxx;
        break;
    }
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_EXPAND4)
MGVM_CASE(MG_OP_EXPAND4)
    {
        uint count = (uint)imm.x;
        result = count <= 1u ? float4(a.xxx, 1) : float4(a.x, a.y, count > 2u ? a.z : 0.0f, count > 3u ? a.w : 1.0f);
        break;
    }
MGVM_END_CASE
#endif
#if MGVM_WANT(MG_OP_HEIGHTLERPALPHA)
MGVM_CASE(MG_OP_HEIGHTLERPALPHA)
    {
        float x = saturate(a.x + b.x * 2 - 1);
        result = saturate(lerp(-c.x, 1 + c.x, x)).xxxx;
        break;
    }
MGVM_END_CASE
#endif
#if MGVM_INTERPRETER
MGVM_DEFAULT
        result = a;
        break;
MGVM_END_CASE
#endif
#undef MGVM_WANT
#ifdef MGVM_LOOP_DEFINED_HERE
#undef MGVM_LOOP
#undef MGVM_LOOP_DEFINED_HERE
#endif
