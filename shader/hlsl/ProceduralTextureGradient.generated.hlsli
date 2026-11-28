// 生成ファイル。編集しないこと（tools/generate_procedural_gradient.ps1 が
// shader/slang/ProceduralTextureGradient.slang から Slang の前進モード自動微分で作る）。
// ProceduralTexture::ValueGradient(params, uv, footprint)：x = Scalar の値、yz = uv についての勾配。
// footprint は u・v それぞれの中心差分の半ステップで、導関数だけを同じ幅で帯域制限する。
#ifndef PROCEDURAL_TEXTURE_GRADIENT_GENERATED_HLSLI
#define PROCEDURAL_TEXTURE_GRADIENT_GENERATED_HLSLI

namespace ProceduralTextureGradientGenerated
{
struct ProceduralTexture_Parameters_0
{
    uint Width_0;
    uint Height_0;
    uint Kind_0;
    uint Output_0;
    uint BasisType_0;
    uint Fractal_0;
    uint Seed_0;
    uint Tileable_0;
    float Frequency_0;
    int Octaves_0;
    float Lacunarity_0;
    float Gain_0;
    float WarpStrength_0;
    float RidgeOffset_0;
    float Contrast_0;
    float Bias_0;
    float4 ColorA_0;
    float4 ColorB_0;
    float4 ColorC_0;
    float Turbulence_0;
    float RingCount_0;
    float Mortar_0;
    float Time_0;
    int BricksX_0;
    int BricksY_0;
    int Pattern_0;
    int RepeatX_0;
    int RepeatY_0;
    float PatternSize_0;
    float PatternSoftness_0;
    float NormalStrength_0;
    float Choppiness_0;
    float Coverage_0;
    float CloudSoftness_0;
    float Padding_0;
    uint PreviewSize_0;
    uint Tiles_0;
    uint Padding1_0;
    uint Padding2_0;
    float Direction_0;
    float Anisotropy_0;
    float KernelFrequency_0;
    float Phase_0;
};




static float NoiseSecantHalfStep_0 = 0.0f;

struct TextureNoise_NoiseSettings_0
{
    float Frequency_1;
    int Octaves_1;
    float Lacunarity_1;
    float Gain_1;
    float WarpStrength_1;
    float RidgeOffset_1;
    uint Tileable_1;
    float Direction_1;
    float Anisotropy_1;
    float KernelFrequency_1;
    float Phase_1;
};

TextureNoise_NoiseSettings_0 TextureNoise_NoiseSettings_x24init_0(float Frequency_2, int Octaves_2, float Lacunarity_2, float Gain_2, float WarpStrength_2, float RidgeOffset_2, uint Tileable_2, float Direction_2, float Anisotropy_2, float KernelFrequency_2, float Phase_2)
{
    TextureNoise_NoiseSettings_0 _S1;
    _S1.Frequency_1 = Frequency_2;
    _S1.Octaves_1 = Octaves_2;
    _S1.Lacunarity_1 = Lacunarity_2;
    _S1.Gain_1 = Gain_2;
    _S1.WarpStrength_1 = WarpStrength_2;
    _S1.RidgeOffset_1 = RidgeOffset_2;
    _S1.Tileable_1 = Tileable_2;
    _S1.Direction_1 = Direction_2;
    _S1.Anisotropy_1 = Anisotropy_2;
    _S1.KernelFrequency_1 = KernelFrequency_2;
    _S1.Phase_1 = Phase_2;
    return _S1;
}

float NoiseSecantHalfRange_0(float derivative_0)
{
    return abs(derivative_0) * NoiseSecantHalfStep_0;
}

float NoiseSecantFractionBelow_0(float x_0, float halfRange_0, float edge_0)
{
    if(halfRange_0 > 0.0f)
    {
        return saturate((edge_0 - (x_0 - halfRange_0)) / (2.0f * halfRange_0));
    }
    float _S2;
    if(x_0 < edge_0)
    {
        _S2 = 1.0f;
    }
    else
    {
        if(x_0 > edge_0)
        {
            _S2 = 0.0f;
        }
        else
        {
            _S2 = 0.5f;
        }
    }
    return _S2;
}

struct DiffPair_float_0
{
    float primal_0;
    float differential_0;
};

DiffPair_float_0 NoiseSecantMaxForward_0(DiffPair_float_0 a_0, DiffPair_float_0 b_0)
{
    float chooseA_0 = 1.0f - NoiseSecantFractionBelow_0(a_0.primal_0 - b_0.primal_0, NoiseSecantHalfRange_0(a_0.differential_0 - b_0.differential_0), 0.0f);
    DiffPair_float_0 _S3 = { max(a_0.primal_0, b_0.primal_0), chooseA_0 * a_0.differential_0 + (1.0f - chooseA_0) * b_0.differential_0 };
    return _S3;
}

int NoiseSecantClamp_0(int x_1, int low_0, int high_0)
{
    return clamp(x_1, low_0, high_0);
}

int NoiseSecantMax_0(int a_1, int b_1)
{
    return max(a_1, b_1);
}

DiffPair_float_0 NoiseSecantSaturateForward_0(DiffPair_float_0 x_2)
{
    float halfRange_1 = NoiseSecantHalfRange_0(x_2.differential_0);
    DiffPair_float_0 _S4 = { saturate(x_2.primal_0), (NoiseSecantFractionBelow_0(x_2.primal_0, halfRange_1, 1.0f) - NoiseSecantFractionBelow_0(x_2.primal_0, halfRange_1, 0.0f)) * x_2.differential_0 };
    return _S4;
}

uint TextureNoise_Hash_0(uint value_0)
{
    uint _S5 = (value_0 ^ (value_0 >> 16U)) * 2146121005U;
    uint _S6 = (_S5 ^ (_S5 >> 15U)) * 2221713035U;
    return _S6 ^ (_S6 >> 16U);
}

int TextureNoise_Wrap_0(int value_1, int period_0)
{
    if(period_0 <= int(0))
    {
        return value_1;
    }
    int remainder_0 = value_1 % period_0;
    int _S7;
    if(remainder_0 < int(0))
    {
        _S7 = remainder_0 + period_0;
    }
    else
    {
        _S7 = remainder_0;
    }
    return _S7;
}

int3 TextureNoise_WrapCell_0(int3 cell_0, int period_1)
{
    int _S8 = TextureNoise_Wrap_0(cell_0.x, period_1);
    int _S9 = TextureNoise_Wrap_0(cell_0.y, period_1);
    int _S10 = TextureNoise_Wrap_0(cell_0.z, period_1);
    return int3(_S8, _S9, _S10);
}

uint TextureNoise_Hash3_0(int3 cell_1, uint seed_0)
{
    return TextureNoise_Hash_0((uint(cell_1.x) * 2376512323U) ^ (TextureNoise_Hash_0((uint(cell_1.y) * 3625334849U) ^ (TextureNoise_Hash_0((uint(cell_1.z) * 3407524639U) ^ seed_0)))));
}

float TextureNoise_Unit_0(uint h_0)
{
    return float(h_0 >> 8U) / 1.6777216e+07f;
}

struct DiffPair_vectorx3Cfloatx2C3x3E_0
{
    float3 primal_0;
    float3 differential_0;
};

DiffPair_float_0 _d_dot_0(DiffPair_vectorx3Cfloatx2C3x3E_0 dpx_0, DiffPair_vectorx3Cfloatx2C3x3E_0 dpy_0)
{
    DiffPair_float_0 _S11 = { dpx_0.primal_0[int(0)] * dpy_0.primal_0[int(0)] + dpx_0.primal_0[int(1)] * dpy_0.primal_0[int(1)] + dpx_0.primal_0[int(2)] * dpy_0.primal_0[int(2)], dpx_0.primal_0[int(0)] * dpy_0.differential_0[int(0)] + dpy_0.primal_0[int(0)] * dpx_0.differential_0[int(0)] + dpx_0.primal_0[int(1)] * dpy_0.differential_0[int(1)] + dpy_0.primal_0[int(1)] * dpx_0.differential_0[int(1)] + dpx_0.primal_0[int(2)] * dpy_0.differential_0[int(2)] + dpy_0.primal_0[int(2)] * dpx_0.differential_0[int(2)] };
    return _S11;
}

DiffPair_float_0 NoiseSecantMinForward_0(DiffPair_float_0 a_2, DiffPair_float_0 b_2)
{
    float chooseA_1 = NoiseSecantFractionBelow_0(a_2.primal_0 - b_2.primal_0, NoiseSecantHalfRange_0(a_2.differential_0 - b_2.differential_0), 0.0f);
    DiffPair_float_0 _S12 = { min(a_2.primal_0, b_2.primal_0), chooseA_1 * a_2.differential_0 + (1.0f - chooseA_1) * b_2.differential_0 };
    return _S12;
}

DiffPair_float_0 _d_sqrt_0(DiffPair_float_0 dpx_1)
{
    DiffPair_float_0 _S13 = { sqrt(dpx_1.primal_0), 0.5f / sqrt(max(1.00000001168609742e-07f, dpx_1.primal_0)) * dpx_1.differential_0 };
    return _S13;
}

DiffPair_float_0 NoiseSecantSqrtForward_0(DiffPair_float_0 x_3)
{
    float value_2 = sqrt(x_3.primal_0);
    float step_0 = x_3.differential_0 * NoiseSecantHalfStep_0;
    float derivative_1;
    if((x_3.primal_0) > 0.0f)
    {
        derivative_1 = 0.5f * x_3.differential_0 / value_2;
    }
    else
    {
        derivative_1 = 0.0f;
    }
    if((abs(step_0)) > (0.00100000004749745f * abs(x_3.primal_0)))
    {
        derivative_1 = (sqrt(max(x_3.primal_0 + step_0, 0.0f)) - sqrt(max(x_3.primal_0 - step_0, 0.0f))) / (2.0f * NoiseSecantHalfStep_0);
    }
    DiffPair_float_0 _S14 = { value_2, derivative_1 };
    return _S14;
}

DiffPair_float_0 _d_lerp_0(DiffPair_float_0 dpx_2, DiffPair_float_0 dpy_1, DiffPair_float_0 dps_0)
{
    DiffPair_float_0 _S15 = { lerp(dpx_2.primal_0, dpy_1.primal_0, dps_0.primal_0), (1.0f - dps_0.primal_0) * dpx_2.differential_0 + dps_0.primal_0 * dpy_1.differential_0 + (dpy_1.primal_0 - dpx_2.primal_0) * dps_0.differential_0 };
    return _S15;
}

DiffPair_float_0 NoiseSecantClampForward_0(DiffPair_float_0 x_4, DiffPair_float_0 low_1, DiffPair_float_0 high_1)
{
    float halfRange_2 = NoiseSecantHalfRange_0(x_4.differential_0);
    float below_0 = NoiseSecantFractionBelow_0(x_4.primal_0, halfRange_2, low_1.primal_0);
    float above_0 = 1.0f - NoiseSecantFractionBelow_0(x_4.primal_0, halfRange_2, high_1.primal_0);
    DiffPair_float_0 _S16 = { clamp(x_4.primal_0, low_1.primal_0, high_1.primal_0), max(1.0f - below_0 - above_0, 0.0f) * x_4.differential_0 + below_0 * low_1.differential_0 + above_0 * high_1.differential_0 };
    return _S16;
}

uint TextureNoise_HashXYZ_0(int x_5, int y_0, int z_0, uint seed_1)
{
    return TextureNoise_Hash3_0(int3(x_5, y_0, z_0), seed_1);
}

float NoiseSmoothValue_0(float a_3, float b_3, float value_3)
{
    float t_0 = saturate((value_3 - a_3) / max(b_3 - a_3, 9.99999997475242708e-07f));
    return t_0 * t_0 * (3.0f - 2.0f * t_0);
}

DiffPair_float_0 NoiseSecantSmoothForward_0(DiffPair_float_0 a_4, DiffPair_float_0 b_4, DiffPair_float_0 value_4)
{
    float width_0 = max(b_4.primal_0 - a_4.primal_0, 9.99999997475242708e-07f);
    float linear_0 = (value_4.primal_0 - a_4.primal_0) / width_0;
    float t_1 = saturate(linear_0);
    float slopeT_0 = 6.0f * t_1 * (1.0f - t_1);
    bool insideBand_0;
    if(linear_0 > 0.0f)
    {
        insideBand_0 = linear_0 < 1.0f;
    }
    else
    {
        insideBand_0 = false;
    }
    float derivative_2;
    if(insideBand_0)
    {
        derivative_2 = slopeT_0 * (- a_4.differential_0 - linear_0 * (b_4.differential_0 - a_4.differential_0)) / width_0;
    }
    else
    {
        derivative_2 = 0.0f;
    }
    float step_1 = value_4.differential_0 * NoiseSecantHalfStep_0;
    if((abs(step_1)) > (0.00100000004749745f * width_0))
    {
        derivative_2 = derivative_2 + (NoiseSmoothValue_0(a_4.primal_0, b_4.primal_0, value_4.primal_0 + step_1) - NoiseSmoothValue_0(a_4.primal_0, b_4.primal_0, value_4.primal_0 - step_1)) / (2.0f * NoiseSecantHalfStep_0);
    }
    else
    {
        float _S17;
        if(insideBand_0)
        {
            _S17 = slopeT_0 * value_4.differential_0 / width_0;
        }
        else
        {
            _S17 = 0.0f;
        }
        derivative_2 = derivative_2 + _S17;
    }
    DiffPair_float_0 _S18 = { NoiseSmoothValue_0(a_4.primal_0, b_4.primal_0, value_4.primal_0), derivative_2 };
    return _S18;
}

DiffPair_float_0 _d_sin_0(DiffPair_float_0 dpx_3)
{
    DiffPair_float_0 _S19 = { sin(dpx_3.primal_0), cos(dpx_3.primal_0) * dpx_3.differential_0 };
    return _S19;
}

float NoiseSecantSinc_0(float s_0)
{
    float _S20;
    if((abs(s_0)) < 0.00009999999747379f)
    {
        _S20 = 1.0f;
    }
    else
    {
        _S20 = sin(s_0) / s_0;
    }
    return _S20;
}

DiffPair_float_0 NoiseSecantCosForward_0(DiffPair_float_0 x_6)
{
    DiffPair_float_0 _S21 = { cos(x_6.primal_0), - sin(x_6.primal_0) * x_6.differential_0 * NoiseSecantSinc_0(x_6.differential_0 * NoiseSecantHalfStep_0) };
    return _S21;
}

DiffPair_float_0 NoiseSecantSinForward_0(DiffPair_float_0 x_7)
{
    DiffPair_float_0 _S22 = { sin(x_7.primal_0), cos(x_7.primal_0) * x_7.differential_0 * NoiseSecantSinc_0(x_7.differential_0 * NoiseSecantHalfStep_0) };
    return _S22;
}

DiffPair_float_0 _d_exp_0(DiffPair_float_0 dpx_4)
{
    float _S23 = exp(dpx_4.primal_0);
    DiffPair_float_0 _S24 = { _S23, _S23 * dpx_4.differential_0 };
    return _S24;
}

DiffPair_float_0 NoiseSecantAbsForward_0(DiffPair_float_0 x_8)
{
    float halfRange_3 = NoiseSecantHalfRange_0(x_8.differential_0);
    float slope_0;
    if(halfRange_3 > 0.0f)
    {
        slope_0 = clamp(x_8.primal_0 / halfRange_3, -1.0f, 1.0f);
    }
    else
    {
        slope_0 = float(sign(x_8.primal_0));
    }
    DiffPair_float_0 _S25 = { abs(x_8.primal_0), slope_0 * x_8.differential_0 };
    return _S25;
}

DiffPair_vectorx3Cfloatx2C3x3E_0 _d_lerp_vector_0(DiffPair_vectorx3Cfloatx2C3x3E_0 dpx_5, DiffPair_vectorx3Cfloatx2C3x3E_0 dpy_2, DiffPair_vectorx3Cfloatx2C3x3E_0 dpz_0)
{
    DiffPair_float_0 _S26 = { dpx_5.primal_0[int(0)], dpx_5.differential_0[int(0)] };
    DiffPair_float_0 _S27 = { dpy_2.primal_0[int(0)], dpy_2.differential_0[int(0)] };
    DiffPair_float_0 _S28 = { dpz_0.primal_0[int(0)], dpz_0.differential_0[int(0)] };
    DiffPair_float_0 dp_elem_0 = _d_lerp_0(_S26, _S27, _S28);
    float3 result_0;
    result_0[int(0)] = dp_elem_0.primal_0;
    float3 d_result_0;
    d_result_0[int(0)] = dp_elem_0.differential_0;
    DiffPair_float_0 _S29 = { dpx_5.primal_0[int(1)], dpx_5.differential_0[int(1)] };
    DiffPair_float_0 _S30 = { dpy_2.primal_0[int(1)], dpy_2.differential_0[int(1)] };
    DiffPair_float_0 _S31 = { dpz_0.primal_0[int(1)], dpz_0.differential_0[int(1)] };
    DiffPair_float_0 dp_elem_1 = _d_lerp_0(_S29, _S30, _S31);
    result_0[int(1)] = dp_elem_1.primal_0;
    d_result_0[int(1)] = dp_elem_1.differential_0;
    DiffPair_float_0 _S32 = { dpx_5.primal_0[int(2)], dpx_5.differential_0[int(2)] };
    DiffPair_float_0 _S33 = { dpy_2.primal_0[int(2)], dpy_2.differential_0[int(2)] };
    DiffPair_float_0 _S34 = { dpz_0.primal_0[int(2)], dpz_0.differential_0[int(2)] };
    DiffPair_float_0 dp_elem_2 = _d_lerp_0(_S32, _S33, _S34);
    result_0[int(2)] = dp_elem_2.primal_0;
    d_result_0[int(2)] = dp_elem_2.differential_0;
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S35 = { result_0, d_result_0 };
    return _S35;
}

int2 NoiseSecantClamp_1(int2 x_9, int2 low_2, int2 high_2)
{
    return clamp(x_9, low_2, high_2);
}

DiffPair_float_0 _d_frac_0(DiffPair_float_0 dpx_6)
{
    DiffPair_float_0 _S36 = { frac(dpx_6.primal_0), dpx_6.differential_0 };
    return _S36;
}

struct DiffPair_vectorx3Cfloatx2C2x3E_0
{
    float2 primal_0;
    float2 differential_0;
};

DiffPair_vectorx3Cfloatx2C2x3E_0 _d_frac_vector_0(DiffPair_vectorx3Cfloatx2C2x3E_0 dpx_7)
{
    DiffPair_vectorx3Cfloatx2C2x3E_0 _S37 = { frac(dpx_7.primal_0), dpx_7.differential_0 };
    return _S37;
}

DiffPair_float_0 NoiseSecantPowForward_0(DiffPair_float_0 x_10, DiffPair_float_0 y_1)
{
    float value_5 = pow(x_10.primal_0, y_1.primal_0);
    float step_2 = x_10.differential_0 * NoiseSecantHalfStep_0;
    bool _S38 = (x_10.primal_0) > 0.0f;
    float derivative_3;
    if(_S38)
    {
        derivative_3 = y_1.primal_0 * pow(x_10.primal_0, y_1.primal_0 - 1.0f) * x_10.differential_0;
    }
    else
    {
        derivative_3 = 0.0f;
    }
    if((abs(step_2)) > (0.00100000004749745f * abs(x_10.primal_0)))
    {
        derivative_3 = (pow(max(x_10.primal_0 + step_2, 0.0f), y_1.primal_0) - pow(max(x_10.primal_0 - step_2, 0.0f), y_1.primal_0)) / (2.0f * NoiseSecantHalfStep_0);
    }
    if(_S38)
    {
        derivative_3 = derivative_3 + value_5 * log(x_10.primal_0) * y_1.differential_0;
    }
    DiffPair_float_0 _S39 = { value_5, derivative_3 };
    return _S39;
}

DiffPair_float_0 NoiseSaturateRangeForward_0(DiffPair_float_0 x_11, bool mayClip_0)
{
    if(mayClip_0)
    {
        return NoiseSecantSaturateForward_0(x_11);
    }
    bool inside_0;
    if((x_11.primal_0) > 0.0f)
    {
        inside_0 = (x_11.primal_0) < 1.0f;
    }
    else
    {
        inside_0 = false;
    }
    float _S40 = saturate(x_11.primal_0);
    float _S41;
    if(inside_0)
    {
        _S41 = x_11.differential_0;
    }
    else
    {
        _S41 = 0.0f;
    }
    DiffPair_float_0 _S42 = { _S40, _S41 };
    return _S42;
}

DiffPair_vectorx3Cfloatx2C2x3E_0 s_fwd_NoiseSecantSqrt_0(DiffPair_vectorx3Cfloatx2C2x3E_0 dpx_8)
{
    DiffPair_float_0 _S43 = { dpx_8.primal_0.x, dpx_8.differential_0.x };
    DiffPair_float_0 _S44 = NoiseSecantSqrtForward_0(_S43);
    DiffPair_float_0 _S45 = { dpx_8.primal_0.y, dpx_8.differential_0.y };
    DiffPair_float_0 _S46 = NoiseSecantSqrtForward_0(_S45);
    DiffPair_vectorx3Cfloatx2C2x3E_0 _S47 = { float2(_S44.primal_0, _S46.primal_0), float2(_S44.differential_0, _S46.differential_0) };
    return _S47;
}

DiffPair_vectorx3Cfloatx2C2x3E_0 s_fwd_TextureNoise_Worley_0(DiffPair_vectorx3Cfloatx2C3x3E_0 dpp_0, uint seed_2, int period_2)
{
    int3 _S48 = int3(floor(dpp_0.primal_0));
    float3 _S49 = dpp_0.primal_0 - float3(_S48);
    float2 _S50 = (float2)1.0e+09f;
    float2 _S51 = (float2)0.0f;
    int z_1 = int(-1);
    float2 distances_0 = _S50;
    float2 s_diff_distances_0 = _S51;
    for(;;)
    {
        if(z_1 <= int(1))
        {
        }
        else
        {
            break;
        }
        int y_2 = int(-1);
        for(;;)
        {
            if(y_2 <= int(1))
            {
            }
            else
            {
                break;
            }
            int x_12 = int(-1);
            float2 distances_1 = distances_0;
            float2 s_diff_distances_1 = s_diff_distances_0;
            for(;;)
            {
                if(x_12 <= int(1))
                {
                }
                else
                {
                    break;
                }
                int3 offset_0 = int3(x_12, y_2, z_1);
                int3 _S52 = TextureNoise_WrapCell_0(_S48 + offset_0, period_2);
                uint h_1 = TextureNoise_Hash3_0(_S52, seed_2);
                DiffPair_vectorx3Cfloatx2C3x3E_0 _S53 = { float3(offset_0) - _S49 + float3(TextureNoise_Unit_0(h_1), TextureNoise_Unit_0(TextureNoise_Hash_0(h_1 ^ 1757159915U)), TextureNoise_Unit_0(TextureNoise_Hash_0(h_1 ^ 48610963U))), (float3)0.0f - dpp_0.differential_0 };
                DiffPair_float_0 _S54 = _d_dot_0(_S53, _S53);
                float _S55 = distances_1.x;
                float _S56 = s_diff_distances_1.x;
                float2 distances_2;
                float2 s_diff_distances_2;
                if((_S54.primal_0) < _S55)
                {
                    distances_2 = distances_1;
                    distances_2[int(1)] = _S55;
                    s_diff_distances_2 = s_diff_distances_1;
                    s_diff_distances_2[int(1)] = _S56;
                    distances_2[int(0)] = _S54.primal_0;
                    s_diff_distances_2[int(0)] = _S54.differential_0;
                    distances_1 = distances_2;
                    s_diff_distances_1 = s_diff_distances_2;
                }
                else
                {
                    if((_S54.primal_0) < (distances_1.y))
                    {
                        distances_2 = distances_1;
                        distances_2[int(1)] = _S54.primal_0;
                        s_diff_distances_2 = s_diff_distances_1;
                        s_diff_distances_2[int(1)] = _S54.differential_0;
                    }
                    else
                    {
                        distances_2 = distances_1;
                        s_diff_distances_2 = s_diff_distances_1;
                    }
                    distances_1 = distances_2;
                    s_diff_distances_1 = s_diff_distances_2;
                }
                x_12 = x_12 + int(1);
            }
            y_2 = y_2 + int(1);
            distances_0 = distances_1;
            s_diff_distances_0 = s_diff_distances_1;
        }
        z_1 = z_1 + int(1);
    }
    DiffPair_float_0 _S57 = { distances_0.x, s_diff_distances_0.x };
    DiffPair_float_0 _S58 = { distances_0.y, s_diff_distances_0.y };
    DiffPair_float_0 _S59 = NoiseSecantMinForward_0(_S57, _S58);
    DiffPair_float_0 _S60 = NoiseSecantMaxForward_0(_S57, _S58);
    DiffPair_vectorx3Cfloatx2C2x3E_0 _S61 = { float2(_S59.primal_0, _S60.primal_0), float2(_S59.differential_0, _S60.differential_0) };
    DiffPair_vectorx3Cfloatx2C2x3E_0 _S62 = s_fwd_NoiseSecantSqrt_0(_S61);
    DiffPair_vectorx3Cfloatx2C2x3E_0 _S63 = { _S62.primal_0, _S62.differential_0 };
    return _S63;
}

DiffPair_float_0 s_fwd_TextureNoise_GradientDot_0(uint h_2, DiffPair_vectorx3Cfloatx2C3x3E_0 dpp_1)
{
    switch(h_2 % 12U)
    {
    case 0U:
        {
            DiffPair_float_0 _S64 = { dpp_1.primal_0.x + dpp_1.primal_0.y, dpp_1.differential_0.x + dpp_1.differential_0.y };
            return _S64;
        }
    case 1U:
        {
            DiffPair_float_0 _S65 = { - dpp_1.primal_0.x + dpp_1.primal_0.y, - dpp_1.differential_0.x + dpp_1.differential_0.y };
            return _S65;
        }
    case 2U:
        {
            DiffPair_float_0 _S66 = { dpp_1.primal_0.x - dpp_1.primal_0.y, dpp_1.differential_0.x - dpp_1.differential_0.y };
            return _S66;
        }
    case 3U:
        {
            DiffPair_float_0 _S67 = { - dpp_1.primal_0.x - dpp_1.primal_0.y, - dpp_1.differential_0.x - dpp_1.differential_0.y };
            return _S67;
        }
    case 4U:
        {
            DiffPair_float_0 _S68 = { dpp_1.primal_0.x + dpp_1.primal_0.z, dpp_1.differential_0.x + dpp_1.differential_0.z };
            return _S68;
        }
    case 5U:
        {
            DiffPair_float_0 _S69 = { - dpp_1.primal_0.x + dpp_1.primal_0.z, - dpp_1.differential_0.x + dpp_1.differential_0.z };
            return _S69;
        }
    case 6U:
        {
            DiffPair_float_0 _S70 = { dpp_1.primal_0.x - dpp_1.primal_0.z, dpp_1.differential_0.x - dpp_1.differential_0.z };
            return _S70;
        }
    case 7U:
        {
            DiffPair_float_0 _S71 = { - dpp_1.primal_0.x - dpp_1.primal_0.z, - dpp_1.differential_0.x - dpp_1.differential_0.z };
            return _S71;
        }
    case 8U:
        {
            DiffPair_float_0 _S72 = { dpp_1.primal_0.y + dpp_1.primal_0.z, dpp_1.differential_0.y + dpp_1.differential_0.z };
            return _S72;
        }
    case 9U:
        {
            DiffPair_float_0 _S73 = { - dpp_1.primal_0.y + dpp_1.primal_0.z, - dpp_1.differential_0.y + dpp_1.differential_0.z };
            return _S73;
        }
    case 10U:
        {
            DiffPair_float_0 _S74 = { dpp_1.primal_0.y - dpp_1.primal_0.z, dpp_1.differential_0.y - dpp_1.differential_0.z };
            return _S74;
        }
    default:
        {
            DiffPair_float_0 _S75 = { - dpp_1.primal_0.y - dpp_1.primal_0.z, - dpp_1.differential_0.y - dpp_1.differential_0.z };
            return _S75;
        }
    }
}

DiffPair_float_0 s_fwd_TextureNoise_LatticeBasisNoise_0(uint basis_0, DiffPair_vectorx3Cfloatx2C3x3E_0 dpp_2, uint seed_3, int period_3)
{
    bool _S76 = basis_0 == 2U;
    bool _S77;
    if(_S76)
    {
        _S77 = true;
    }
    else
    {
        _S77 = basis_0 == 3U;
    }
    float value_6;
    float s_diff_value_0;
    if(_S77)
    {
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S78 = { dpp_2.primal_0, dpp_2.differential_0 };
        DiffPair_vectorx3Cfloatx2C2x3E_0 _S79 = s_fwd_TextureNoise_Worley_0(_S78, seed_3, period_3);
        if(_S76)
        {
            DiffPair_float_0 _S80 = { _S79.primal_0.x * 1.20000004768371582f, _S79.differential_0.x * 1.20000004768371582f };
            DiffPair_float_0 _S81 = NoiseSecantSaturateForward_0(_S80);
            value_6 = _S81.primal_0;
            s_diff_value_0 = _S81.differential_0;
        }
        else
        {
            DiffPair_float_0 _S82 = { (_S79.primal_0.y - _S79.primal_0.x) * 2.0f, (_S79.differential_0.y - _S79.differential_0.x) * 2.0f };
            DiffPair_float_0 _S83 = NoiseSecantSaturateForward_0(_S82);
            value_6 = _S83.primal_0;
            s_diff_value_0 = _S83.differential_0;
        }
        DiffPair_float_0 _S84 = { value_6 * 2.0f - 1.0f, s_diff_value_0 * 2.0f };
        return _S84;
    }
    int3 _S85 = int3(floor(dpp_2.primal_0));
    float3 local_0 = dpp_2.primal_0 - float3(_S85);
    float3 _S86 = local_0 * local_0;
    float3 _S87 = dpp_2.differential_0 * local_0;
    float3 _S88 = _S86 * local_0;
    float3 _S89 = local_0 * 6.0f - 15.0f;
    float3 _S90 = local_0 * _S89 + 10.0f;
    float3 fade_0 = _S88 * _S90;
    float3 s_diff_fade_0 = ((_S87 + _S87) * local_0 + dpp_2.differential_0 * _S86) * _S90 + (dpp_2.differential_0 * _S89 + dpp_2.differential_0 * 6.0f * local_0) * _S88;
    bool _S91 = basis_0 == 1U;
    int3 offset_1 = int3(int(1), int(0), int(0));
    int3 _S92 = _S85 + offset_1;
    float3 _S93 = local_0 - float3(offset_1);
    int3 offset_2 = int3(int(0), int(1), int(0));
    int3 _S94 = _S85 + offset_2;
    float3 _S95 = local_0 - float3(offset_2);
    int3 offset_3 = int3(int(1), int(1), int(0));
    int3 _S96 = _S85 + offset_3;
    float3 _S97 = local_0 - float3(offset_3);
    int3 offset_4 = int3(int(0), int(0), int(1));
    int3 _S98 = _S85 + offset_4;
    float3 _S99 = local_0 - float3(offset_4);
    int3 offset_5 = int3(int(1), int(0), int(1));
    int3 _S100 = _S85 + offset_5;
    float3 _S101 = local_0 - float3(offset_5);
    int3 offset_6 = int3(int(0), int(1), int(1));
    int3 _S102 = _S85 + offset_6;
    float3 _S103 = local_0 - float3(offset_6);
    int3 offset_7 = int3(int(1), int(1), int(1));
    int3 _S104 = _S85 + offset_7;
    float3 _S105 = local_0 - float3(offset_7);
    float _S106 = fade_0.x;
    float _S107 = s_diff_fade_0.x;
    float _S108 = fade_0.y;
    float _S109 = s_diff_fade_0.y;
    float _S110 = fade_0.z;
    float _S111 = s_diff_fade_0.z;
    int3 _S112 = TextureNoise_WrapCell_0(_S85, period_3);
    uint h_3 = TextureNoise_Hash3_0(_S112, seed_3);
    if(_S91)
    {
        value_6 = TextureNoise_Unit_0(h_3) * 2.0f - 1.0f;
        s_diff_value_0 = 0.0f;
    }
    else
    {
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S113 = { local_0, dpp_2.differential_0 };
        DiffPair_float_0 _S114 = s_fwd_TextureNoise_GradientDot_0(h_3, _S113);
        value_6 = _S114.primal_0;
        s_diff_value_0 = _S114.differential_0;
    }
    int3 _S115 = TextureNoise_WrapCell_0(_S92, period_3);
    uint h_4 = TextureNoise_Hash3_0(_S115, seed_3);
    float _S116;
    float _S117;
    if(_S91)
    {
        _S116 = TextureNoise_Unit_0(h_4) * 2.0f - 1.0f;
        _S117 = 0.0f;
    }
    else
    {
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S118 = { _S93, dpp_2.differential_0 };
        DiffPair_float_0 _S119 = s_fwd_TextureNoise_GradientDot_0(h_4, _S118);
        _S116 = _S119.primal_0;
        _S117 = _S119.differential_0;
    }
    int3 _S120 = TextureNoise_WrapCell_0(_S94, period_3);
    uint h_5 = TextureNoise_Hash3_0(_S120, seed_3);
    float _S121;
    float _S122;
    if(_S91)
    {
        _S121 = TextureNoise_Unit_0(h_5) * 2.0f - 1.0f;
        _S122 = 0.0f;
    }
    else
    {
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S123 = { _S95, dpp_2.differential_0 };
        DiffPair_float_0 _S124 = s_fwd_TextureNoise_GradientDot_0(h_5, _S123);
        _S121 = _S124.primal_0;
        _S122 = _S124.differential_0;
    }
    int3 _S125 = TextureNoise_WrapCell_0(_S96, period_3);
    uint h_6 = TextureNoise_Hash3_0(_S125, seed_3);
    float _S126;
    float _S127;
    if(_S91)
    {
        _S126 = TextureNoise_Unit_0(h_6) * 2.0f - 1.0f;
        _S127 = 0.0f;
    }
    else
    {
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S128 = { _S97, dpp_2.differential_0 };
        DiffPair_float_0 _S129 = s_fwd_TextureNoise_GradientDot_0(h_6, _S128);
        _S126 = _S129.primal_0;
        _S127 = _S129.differential_0;
    }
    int3 _S130 = TextureNoise_WrapCell_0(_S98, period_3);
    uint h_7 = TextureNoise_Hash3_0(_S130, seed_3);
    float _S131;
    float _S132;
    if(_S91)
    {
        _S131 = TextureNoise_Unit_0(h_7) * 2.0f - 1.0f;
        _S132 = 0.0f;
    }
    else
    {
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S133 = { _S99, dpp_2.differential_0 };
        DiffPair_float_0 _S134 = s_fwd_TextureNoise_GradientDot_0(h_7, _S133);
        _S131 = _S134.primal_0;
        _S132 = _S134.differential_0;
    }
    int3 _S135 = TextureNoise_WrapCell_0(_S100, period_3);
    uint h_8 = TextureNoise_Hash3_0(_S135, seed_3);
    float _S136;
    float _S137;
    if(_S91)
    {
        _S136 = TextureNoise_Unit_0(h_8) * 2.0f - 1.0f;
        _S137 = 0.0f;
    }
    else
    {
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S138 = { _S101, dpp_2.differential_0 };
        DiffPair_float_0 _S139 = s_fwd_TextureNoise_GradientDot_0(h_8, _S138);
        _S136 = _S139.primal_0;
        _S137 = _S139.differential_0;
    }
    int3 _S140 = TextureNoise_WrapCell_0(_S102, period_3);
    uint h_9 = TextureNoise_Hash3_0(_S140, seed_3);
    float _S141;
    float _S142;
    if(_S91)
    {
        _S141 = TextureNoise_Unit_0(h_9) * 2.0f - 1.0f;
        _S142 = 0.0f;
    }
    else
    {
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S143 = { _S103, dpp_2.differential_0 };
        DiffPair_float_0 _S144 = s_fwd_TextureNoise_GradientDot_0(h_9, _S143);
        _S141 = _S144.primal_0;
        _S142 = _S144.differential_0;
    }
    int3 _S145 = TextureNoise_WrapCell_0(_S104, period_3);
    uint h_10 = TextureNoise_Hash3_0(_S145, seed_3);
    float _S146;
    float _S147;
    if(_S91)
    {
        _S146 = TextureNoise_Unit_0(h_10) * 2.0f - 1.0f;
        _S147 = 0.0f;
    }
    else
    {
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S148 = { _S105, dpp_2.differential_0 };
        DiffPair_float_0 _S149 = s_fwd_TextureNoise_GradientDot_0(h_10, _S148);
        _S146 = _S149.primal_0;
        _S147 = _S149.differential_0;
    }
    DiffPair_float_0 _S150 = { value_6, s_diff_value_0 };
    DiffPair_float_0 _S151 = { _S116, _S117 };
    DiffPair_float_0 _S152 = { _S106, _S107 };
    DiffPair_float_0 _S153 = _d_lerp_0(_S150, _S151, _S152);
    DiffPair_float_0 _S154 = { _S121, _S122 };
    DiffPair_float_0 _S155 = { _S126, _S127 };
    DiffPair_float_0 _S156 = _d_lerp_0(_S154, _S155, _S152);
    DiffPair_float_0 _S157 = { _S153.primal_0, _S153.differential_0 };
    DiffPair_float_0 _S158 = { _S156.primal_0, _S156.differential_0 };
    DiffPair_float_0 _S159 = { _S108, _S109 };
    DiffPair_float_0 _S160 = _d_lerp_0(_S157, _S158, _S159);
    DiffPair_float_0 _S161 = { _S131, _S132 };
    DiffPair_float_0 _S162 = { _S136, _S137 };
    DiffPair_float_0 _S163 = _d_lerp_0(_S161, _S162, _S152);
    DiffPair_float_0 _S164 = { _S141, _S142 };
    DiffPair_float_0 _S165 = { _S146, _S147 };
    DiffPair_float_0 _S166 = _d_lerp_0(_S164, _S165, _S152);
    DiffPair_float_0 _S167 = { _S163.primal_0, _S163.differential_0 };
    DiffPair_float_0 _S168 = { _S166.primal_0, _S166.differential_0 };
    DiffPair_float_0 _S169 = _d_lerp_0(_S167, _S168, _S159);
    DiffPair_float_0 _S170 = { _S160.primal_0, _S160.differential_0 };
    DiffPair_float_0 _S171 = { _S169.primal_0, _S169.differential_0 };
    DiffPair_float_0 _S172 = { _S110, _S111 };
    DiffPair_float_0 _S173 = _d_lerp_0(_S170, _S171, _S172);
    DiffPair_float_0 _S174 = { _S173.primal_0 * 0.94999998807907104f, _S173.differential_0 * 0.94999998807907104f };
    DiffPair_float_0 _S175 = { -1.0f, 0.0f };
    DiffPair_float_0 _S176 = { 1.0f, 0.0f };
    DiffPair_float_0 _S177 = NoiseSecantClampForward_0(_S174, _S175, _S176);
    if(_S91)
    {
        value_6 = _S173.primal_0;
        s_diff_value_0 = _S173.differential_0;
    }
    else
    {
        value_6 = _S177.primal_0;
        s_diff_value_0 = _S177.differential_0;
    }
    DiffPair_float_0 _S178 = { value_6, s_diff_value_0 };
    return _S178;
}

DiffPair_float_0 s_fwd_TextureNoise_ValueNoise_0(DiffPair_float_0 dpx_9, DiffPair_float_0 dpy_3, DiffPair_float_0 dpz_1, uint seed_4, int period_4)
{
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S179 = { float3(dpx_9.primal_0, dpy_3.primal_0, dpz_1.primal_0), float3(dpx_9.differential_0, dpy_3.differential_0, dpz_1.differential_0) };
    DiffPair_float_0 _S180 = s_fwd_TextureNoise_LatticeBasisNoise_0(1U, _S179, seed_4, period_4);
    DiffPair_float_0 _S181 = { _S180.primal_0, _S180.differential_0 };
    return _S181;
}

DiffPair_float_0 s_fwd_TextureNoise_SimplexRaw_0(DiffPair_float_0 dpx_10, DiffPair_float_0 dpy_4, DiffPair_float_0 dpz_2, uint seed_5)
{
    float skew_0 = (dpx_10.primal_0 + dpy_4.primal_0 + dpz_2.primal_0) / 3.0f;
    int i_0 = int(floor(dpx_10.primal_0 + skew_0));
    int j_0 = int(floor(dpy_4.primal_0 + skew_0));
    int k_0 = int(floor(dpz_2.primal_0 + skew_0));
    float unskew_0 = float(i_0 + j_0 + k_0) / 6.0f;
    float a_5 = dpx_10.primal_0 - (float(i_0) - unskew_0);
    float b_5 = dpy_4.primal_0 - (float(j_0) - unskew_0);
    float c_0 = dpz_2.primal_0 - (float(k_0) - unskew_0);
    bool _S182 = a_5 >= b_5;
    bool _S183;
    if(_S182)
    {
        _S183 = a_5 >= c_0;
    }
    else
    {
        _S183 = false;
    }
    int _S184;
    if(_S183)
    {
        _S184 = int(1);
    }
    else
    {
        _S184 = int(0);
    }
    bool _S185 = b_5 > a_5;
    if(_S185)
    {
        _S183 = b_5 >= c_0;
    }
    else
    {
        _S183 = false;
    }
    int _S186;
    if(_S183)
    {
        _S186 = int(1);
    }
    else
    {
        _S186 = int(0);
    }
    bool _S187 = c_0 > a_5;
    if(_S187)
    {
        _S183 = c_0 > b_5;
    }
    else
    {
        _S183 = false;
    }
    int _S188;
    if(_S183)
    {
        _S188 = int(1);
    }
    else
    {
        _S188 = int(0);
    }
    if(_S182)
    {
        _S183 = true;
    }
    else
    {
        _S183 = a_5 >= c_0;
    }
    int _S189;
    if(_S183)
    {
        _S189 = int(1);
    }
    else
    {
        _S189 = int(0);
    }
    if(_S185)
    {
        _S183 = true;
    }
    else
    {
        _S183 = b_5 >= c_0;
    }
    int _S190;
    if(_S183)
    {
        _S190 = int(1);
    }
    else
    {
        _S190 = int(0);
    }
    if(_S187)
    {
        _S183 = true;
    }
    else
    {
        _S183 = c_0 > b_5;
    }
    int _S191;
    if(_S183)
    {
        _S191 = int(1);
    }
    else
    {
        _S191 = int(0);
    }
    int corner_0 = int(0);
    float sum_0 = 0.0f;
    float s_diff_sum_0 = 0.0f;
    for(;;)
    {
        if(corner_0 < int(4))
        {
        }
        else
        {
            break;
        }
        bool _S192 = corner_0 == int(0);
        int dx_0;
        if(_S192)
        {
            dx_0 = int(0);
        }
        else
        {
            if(corner_0 == int(1))
            {
                dx_0 = _S184;
            }
            else
            {
                if(corner_0 == int(2))
                {
                    dx_0 = _S189;
                }
                else
                {
                    dx_0 = int(1);
                }
            }
        }
        int dy_0;
        if(_S192)
        {
            dy_0 = int(0);
        }
        else
        {
            if(corner_0 == int(1))
            {
                dy_0 = _S186;
            }
            else
            {
                if(corner_0 == int(2))
                {
                    dy_0 = _S190;
                }
                else
                {
                    dy_0 = int(1);
                }
            }
        }
        int dz_0;
        if(_S192)
        {
            dz_0 = int(0);
        }
        else
        {
            if(corner_0 == int(1))
            {
                dz_0 = _S188;
            }
            else
            {
                if(corner_0 == int(2))
                {
                    dz_0 = _S191;
                }
                else
                {
                    dz_0 = int(1);
                }
            }
        }
        float _S193 = float(corner_0);
        float px_0 = a_5 - float(dx_0) + _S193 / 6.0f;
        float py_0 = b_5 - float(dy_0) + _S193 / 6.0f;
        float pz_0 = c_0 - float(dz_0) + _S193 / 6.0f;
        float _S194 = dpx_10.differential_0 * px_0;
        float _S195 = dpy_4.differential_0 * py_0;
        float _S196 = dpz_2.differential_0 * pz_0;
        DiffPair_float_0 _S197 = { 0.0f, 0.0f };
        DiffPair_float_0 _S198 = { 0.60000002384185791f - px_0 * px_0 - py_0 * py_0 - pz_0 * pz_0, 0.0f - (_S194 + _S194) - (_S195 + _S195) - (_S196 + _S196) };
        DiffPair_float_0 _S199 = NoiseSecantMaxForward_0(_S197, _S198);
        float _S200 = _S199.primal_0;
        float _S201 = _S200 * _S200;
        float _S202 = _S199.differential_0 * _S199.primal_0;
        float _S203 = _S201 * _S199.primal_0;
        float _S204 = _S203 * _S199.primal_0;
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S205 = { float3(px_0, py_0, pz_0), float3(dpx_10.differential_0, dpy_4.differential_0, dpz_2.differential_0) };
        DiffPair_float_0 _S206 = s_fwd_TextureNoise_GradientDot_0(TextureNoise_HashXYZ_0(i_0 + dx_0, j_0 + dy_0, k_0 + dz_0, seed_5), _S205);
        float sum_1 = sum_0 + _S204 * _S206.primal_0;
        float s_diff_sum_1 = s_diff_sum_0 + ((((_S202 + _S202) * _S199.primal_0 + _S199.differential_0 * _S201) * _S199.primal_0 + _S199.differential_0 * _S203) * _S206.primal_0 + _S206.differential_0 * _S204);
        corner_0 = corner_0 + int(1);
        sum_0 = sum_1;
        s_diff_sum_0 = s_diff_sum_1;
    }
    DiffPair_float_0 _S207 = { 32.0f * sum_0, s_diff_sum_0 * 32.0f };
    DiffPair_float_0 _S208 = { -1.0f, 0.0f };
    DiffPair_float_0 _S209 = { 1.0f, 0.0f };
    DiffPair_float_0 _S210 = NoiseSecantClampForward_0(_S207, _S208, _S209);
    DiffPair_float_0 _S211 = { _S210.primal_0, _S210.differential_0 };
    return _S211;
}

DiffPair_float_0 s_fwd_TextureNoise_Fade_0(DiffPair_float_0 dpt_0)
{
    float _S212 = dpt_0.primal_0;
    float _S213 = _S212 * _S212;
    float _S214 = dpt_0.differential_0 * dpt_0.primal_0;
    float _S215 = _S213 * dpt_0.primal_0;
    float _S216 = dpt_0.primal_0 * 6.0f - 15.0f;
    float _S217 = dpt_0.primal_0 * _S216 + 10.0f;
    DiffPair_float_0 _S218 = { _S215 * _S217, ((_S214 + _S214) * dpt_0.primal_0 + dpt_0.differential_0 * _S213) * _S217 + (dpt_0.differential_0 * _S216 + dpt_0.differential_0 * 6.0f * dpt_0.primal_0) * _S215 };
    return _S218;
}

DiffPair_float_0 s_fwd_TextureNoise_Simplex_0(DiffPair_float_0 dpx_11, DiffPair_float_0 dpy_5, DiffPair_float_0 dpz_3, uint seed_6, int period_5)
{
    if(period_5 <= int(0))
    {
        DiffPair_float_0 _S219 = { dpx_11.primal_0, dpx_11.differential_0 };
        DiffPair_float_0 _S220 = { dpy_5.primal_0, dpy_5.differential_0 };
        DiffPair_float_0 _S221 = { dpz_3.primal_0, dpz_3.differential_0 };
        DiffPair_float_0 _S222 = s_fwd_TextureNoise_SimplexRaw_0(_S219, _S220, _S221, seed_6);
        DiffPair_float_0 _S223 = { _S222.primal_0, _S222.differential_0 };
        return _S223;
    }
    float _S224 = float(period_5);
    float px_1 = dpx_11.primal_0 - floor(dpx_11.primal_0 / _S224) * _S224;
    float py_1 = dpy_5.primal_0 - floor(dpy_5.primal_0 / _S224) * _S224;
    float pz_1 = dpz_3.primal_0 - floor(dpz_3.primal_0 / _S224) * _S224;
    DiffPair_float_0 _S225 = { px_1 / _S224, dpx_11.differential_0 / _S224 };
    DiffPair_float_0 _S226 = s_fwd_TextureNoise_Fade_0(_S225);
    DiffPair_float_0 _S227 = { py_1 / _S224, dpy_5.differential_0 / _S224 };
    DiffPair_float_0 _S228 = s_fwd_TextureNoise_Fade_0(_S227);
    DiffPair_float_0 _S229 = { pz_1 / _S224, dpz_3.differential_0 / _S224 };
    DiffPair_float_0 _S230 = s_fwd_TextureNoise_Fade_0(_S229);
    float _S231 = 1.0f - _S226.primal_0;
    float _S232 = 0.0f - _S226.differential_0;
    float _S233 = 1.0f - _S228.primal_0;
    float _S234 = 0.0f - _S228.differential_0;
    float _S235 = 1.0f - _S230.primal_0;
    float _S236 = 0.0f - _S230.differential_0;
    int dz_1 = int(0);
    float sum_2 = 0.0f;
    float s_diff_sum_2 = 0.0f;
    for(;;)
    {
        if(dz_1 < int(2))
        {
        }
        else
        {
            break;
        }
        float _S237 = pz_1 - float(dz_1 * period_5);
        bool _S238 = dz_1 == int(0);
        int dy_1 = int(0);
        for(;;)
        {
            if(dy_1 < int(2))
            {
            }
            else
            {
                break;
            }
            float _S239 = py_1 - float(dy_1 * period_5);
            bool _S240 = dy_1 == int(0);
            int dx_1 = int(0);
            float sum_3 = sum_2;
            float s_diff_sum_3 = s_diff_sum_2;
            for(;;)
            {
                if(dx_1 < int(2))
                {
                }
                else
                {
                    break;
                }
                DiffPair_float_0 _S241 = { px_1 - float(dx_1 * period_5), dpx_11.differential_0 };
                DiffPair_float_0 _S242 = { _S239, dpy_5.differential_0 };
                DiffPair_float_0 _S243 = { _S237, dpz_3.differential_0 };
                DiffPair_float_0 _S244 = s_fwd_TextureNoise_SimplexRaw_0(_S241, _S242, _S243, seed_6);
                float _S245;
                float _S246;
                if(dx_1 == int(0))
                {
                    _S245 = _S231;
                    _S246 = _S232;
                }
                else
                {
                    _S245 = _S226.primal_0;
                    _S246 = _S226.differential_0;
                }
                float _S247 = _S244.primal_0 * _S245;
                float _S248 = _S244.differential_0 * _S245 + _S246 * _S244.primal_0;
                float _S249;
                float _S250;
                if(_S240)
                {
                    _S249 = _S233;
                    _S250 = _S234;
                }
                else
                {
                    _S249 = _S228.primal_0;
                    _S250 = _S228.differential_0;
                }
                float _S251 = _S247 * _S249;
                float _S252 = _S248 * _S249 + _S250 * _S247;
                float _S253;
                float _S254;
                if(_S238)
                {
                    _S253 = _S235;
                    _S254 = _S236;
                }
                else
                {
                    _S253 = _S230.primal_0;
                    _S254 = _S230.differential_0;
                }
                float sum_4 = sum_3 + _S251 * _S253;
                float s_diff_sum_4 = s_diff_sum_3 + (_S252 * _S253 + _S254 * _S251);
                dx_1 = dx_1 + int(1);
                sum_3 = sum_4;
                s_diff_sum_3 = s_diff_sum_4;
            }
            dy_1 = dy_1 + int(1);
            sum_2 = sum_3;
            s_diff_sum_2 = s_diff_sum_3;
        }
        dz_1 = dz_1 + int(1);
    }
    DiffPair_float_0 _S255 = { sum_2, s_diff_sum_2 };
    return _S255;
}

DiffPair_float_0 s_fwd_TextureNoise_VoronoiCell_0(DiffPair_float_0 dpx_12, DiffPair_float_0 dpy_6, DiffPair_float_0 dpz_4, uint seed_7, int period_6)
{
    int ix_0 = int(floor(dpx_12.primal_0));
    int iy_0 = int(floor(dpy_6.primal_0));
    int iz_0 = int(floor(dpz_4.primal_0));
    float localX_0 = dpx_12.primal_0 - float(ix_0);
    float localY_0 = dpy_6.primal_0 - float(iy_0);
    float localZ_0 = dpz_4.primal_0 - float(iz_0);
    int _S256 = TextureNoise_Wrap_0(ix_0, period_6);
    int _S257 = TextureNoise_Wrap_0(iy_0, period_6);
    int _S258 = TextureNoise_Wrap_0(iz_0, period_6);
    uint nearestHash_0 = TextureNoise_HashXYZ_0(_S256, _S257, _S258, seed_7);
    float centerX_0 = TextureNoise_Unit_0(nearestHash_0) - localX_0;
    float s_diff_centerX_0 = 0.0f - dpx_12.differential_0;
    float centerY_0 = TextureNoise_Unit_0(TextureNoise_Hash_0(nearestHash_0 ^ 1757159915U)) - localY_0;
    float s_diff_centerY_0 = 0.0f - dpy_6.differential_0;
    float centerZ_0 = TextureNoise_Unit_0(TextureNoise_Hash_0(nearestHash_0 ^ 48610963U)) - localZ_0;
    float s_diff_centerZ_0 = 0.0f - dpz_4.differential_0;
    float _S259 = s_diff_centerX_0 * centerX_0;
    float _S260 = s_diff_centerY_0 * centerY_0;
    float _S261 = s_diff_centerZ_0 * centerZ_0;
    float _S262 = _S259 + _S259 + (_S260 + _S260) + (_S261 + _S261);
    float nearest_0 = centerX_0 * centerX_0 + centerY_0 * centerY_0 + centerZ_0 * centerZ_0;
    float s_diff_nearest_0 = _S262;
    int nearestOrder_0 = int(62);
    uint nearestHash_1 = nearestHash_0;
    int dz_2 = int(-2);
    for(;;)
    {
        if(dz_2 <= int(2))
        {
        }
        else
        {
            break;
        }
        float _S263 = float(dz_2) - localZ_0;
        int _S264 = dz_2 + int(1);
        DiffPair_float_0 _S265 = { _S263, s_diff_centerZ_0 };
        DiffPair_float_0 _S266 = { localZ_0 - float(_S264), dpz_4.differential_0 };
        DiffPair_float_0 _S267 = NoiseSecantMaxForward_0(_S265, _S266);
        DiffPair_float_0 _S268 = { 0.0f, 0.0f };
        DiffPair_float_0 _S269 = { _S267.primal_0, _S267.differential_0 };
        float _S270 = NoiseSecantMaxForward_0(_S268, _S269).primal_0;
        float distanceZ_0 = _S270 * _S270;
        float nearest_1;
        float s_diff_nearest_1;
        int nearestOrder_1;
        uint nearestHash_2;
        if(distanceZ_0 > (nearest_0 + 9.99999997475242708e-07f))
        {
            nearest_1 = nearest_0;
            s_diff_nearest_1 = s_diff_nearest_0;
            nearestOrder_1 = nearestOrder_0;
            nearestHash_2 = nearestHash_1;
            nearest_0 = nearest_1;
            s_diff_nearest_0 = s_diff_nearest_1;
            nearestOrder_0 = nearestOrder_1;
            nearestHash_1 = nearestHash_2;
            dz_2 = _S264;
            continue;
        }
        int wrappedZ_0 = TextureNoise_Wrap_0(iz_0 + dz_2, period_6);
        uint _S271 = TextureNoise_Hash_0((uint(wrappedZ_0) * 3407524639U) ^ seed_7);
        int _S272 = (dz_2 + int(2)) * int(25);
        float nearest_2 = nearest_0;
        float s_diff_nearest_2 = s_diff_nearest_0;
        int nearestOrder_2 = nearestOrder_0;
        uint nearestHash_3 = nearestHash_1;
        int dy_2 = int(-2);
        for(;;)
        {
            if(dy_2 <= int(2))
            {
            }
            else
            {
                break;
            }
            float _S273 = float(dy_2) - localY_0;
            int _S274 = dy_2 + int(1);
            DiffPair_float_0 _S275 = { _S273, s_diff_centerY_0 };
            DiffPair_float_0 _S276 = { localY_0 - float(_S274), dpy_6.differential_0 };
            DiffPair_float_0 _S277 = NoiseSecantMaxForward_0(_S275, _S276);
            DiffPair_float_0 _S278 = { _S277.primal_0, _S277.differential_0 };
            float _S279 = NoiseSecantMaxForward_0(_S268, _S278).primal_0;
            float distanceYZ_0 = _S279 * _S279 + distanceZ_0;
            if(distanceYZ_0 > (nearest_2 + 9.99999997475242708e-07f))
            {
                nearest_1 = nearest_2;
                s_diff_nearest_1 = s_diff_nearest_2;
                nearestOrder_1 = nearestOrder_2;
                nearestHash_2 = nearestHash_3;
                nearest_2 = nearest_1;
                s_diff_nearest_2 = s_diff_nearest_1;
                nearestOrder_2 = nearestOrder_1;
                nearestHash_3 = nearestHash_2;
                dy_2 = _S274;
                continue;
            }
            int wrappedY_0 = TextureNoise_Wrap_0(iy_0 + dy_2, period_6);
            uint _S280 = TextureNoise_Hash_0((uint(wrappedY_0) * 3625334849U) ^ _S271);
            int _S281 = _S272 + (dy_2 + int(2)) * int(5);
            nearest_1 = nearest_2;
            s_diff_nearest_1 = s_diff_nearest_2;
            nearestOrder_1 = nearestOrder_2;
            nearestHash_2 = nearestHash_3;
            int dx_2 = int(-2);
            for(;;)
            {
                if(dx_2 <= int(2))
                {
                }
                else
                {
                    break;
                }
                float _S282 = float(dx_2) - localX_0;
                int _S283 = dx_2 + int(1);
                DiffPair_float_0 _S284 = { _S282, s_diff_centerX_0 };
                DiffPair_float_0 _S285 = { localX_0 - float(_S283), dpx_12.differential_0 };
                DiffPair_float_0 _S286 = NoiseSecantMaxForward_0(_S284, _S285);
                DiffPair_float_0 _S287 = { _S286.primal_0, _S286.differential_0 };
                float _S288 = NoiseSecantMaxForward_0(_S268, _S287).primal_0;
                if((_S288 * _S288 + distanceYZ_0) > (nearest_1 + 9.99999997475242708e-07f))
                {
                    dx_2 = _S283;
                    continue;
                }
                int _S289 = TextureNoise_Wrap_0(ix_0 + dx_2, period_6);
                uint h_11 = TextureNoise_Hash_0((uint(_S289) * 2376512323U) ^ _S280);
                float a_6 = _S282 + TextureNoise_Unit_0(h_11);
                float b_6 = _S273 + TextureNoise_Unit_0(TextureNoise_Hash_0(h_11 ^ 1757159915U));
                float c_1 = _S263 + TextureNoise_Unit_0(TextureNoise_Hash_0(h_11 ^ 48610963U));
                float _S290 = s_diff_centerX_0 * a_6;
                float _S291 = s_diff_centerY_0 * b_6;
                float _S292 = s_diff_centerZ_0 * c_1;
                float d_0 = a_6 * a_6 + b_6 * b_6 + c_1 * c_1;
                float s_diff_d_0 = _S290 + _S290 + (_S291 + _S291) + (_S292 + _S292);
                int order_0 = _S281 + dx_2 + int(2);
                bool _S293;
                if(d_0 < nearest_1)
                {
                    _S293 = true;
                }
                else
                {
                    if(d_0 == nearest_1)
                    {
                        _S293 = order_0 < nearestOrder_1;
                    }
                    else
                    {
                        _S293 = false;
                    }
                }
                float nearest_3;
                float s_diff_nearest_3;
                int nearestOrder_3;
                uint nearestHash_4;
                if(_S293)
                {
                    nearest_3 = d_0;
                    s_diff_nearest_3 = s_diff_d_0;
                    nearestOrder_3 = order_0;
                    nearestHash_4 = h_11;
                }
                else
                {
                    nearest_3 = nearest_1;
                    s_diff_nearest_3 = s_diff_nearest_1;
                    nearestOrder_3 = nearestOrder_1;
                    nearestHash_4 = nearestHash_2;
                }
                nearest_1 = nearest_3;
                s_diff_nearest_1 = s_diff_nearest_3;
                nearestOrder_1 = nearestOrder_3;
                nearestHash_2 = nearestHash_4;
                dx_2 = _S283;
            }
            nearest_2 = nearest_1;
            s_diff_nearest_2 = s_diff_nearest_1;
            nearestOrder_2 = nearestOrder_1;
            nearestHash_3 = nearestHash_2;
            dy_2 = _S274;
        }
        nearest_1 = nearest_2;
        s_diff_nearest_1 = s_diff_nearest_2;
        nearestOrder_1 = nearestOrder_2;
        nearestHash_2 = nearestHash_3;
        nearest_0 = nearest_1;
        s_diff_nearest_0 = s_diff_nearest_1;
        nearestOrder_0 = nearestOrder_1;
        nearestHash_1 = nearestHash_2;
        dz_2 = _S264;
    }
    DiffPair_float_0 _S294 = { TextureNoise_Unit_0(TextureNoise_Hash_0(nearestHash_1 ^ 3039394381U)) * 2.0f - 1.0f, 0.0f };
    return _S294;
}

DiffPair_float_0 s_fwd_TextureNoise_CompactWavelet_0(DiffPair_float_0 dpr2_0)
{
    DiffPair_float_0 _S295 = { 0.0f, 0.0f };
    DiffPair_float_0 _S296 = { 1.0f - dpr2_0.primal_0, 0.0f - dpr2_0.differential_0 };
    DiffPair_float_0 _S297 = NoiseSecantMaxForward_0(_S295, _S296);
    float _S298 = _S297.primal_0;
    float _S299 = _S298 * _S298;
    float _S300 = _S297.differential_0 * _S297.primal_0;
    float _S301 = _S299 * _S297.primal_0;
    float _S302 = 1.0f - 3.66666674613952637f * dpr2_0.primal_0;
    DiffPair_float_0 _S303 = { _S301 * _S302, ((_S300 + _S300) * _S297.primal_0 + _S297.differential_0 * _S299) * _S302 + (0.0f - dpr2_0.differential_0 * 3.66666674613952637f) * _S301 };
    return _S303;
}

DiffPair_float_0 s_fwd_TextureNoise_KernelNoise_0(uint basis_1, DiffPair_float_0 dpx_13, DiffPair_float_0 dpy_7, DiffPair_float_0 dpz_5, uint seed_8, int period_7, DiffPair_float_0 dpdirection_0, DiffPair_float_0 dpanisotropy_0, DiffPair_float_0 dpkernelFrequency_0, DiffPair_float_0 dpphase_0)
{
    int ix_1 = int(floor(dpx_13.primal_0));
    int iy_1 = int(floor(dpy_7.primal_0));
    int iz_1 = int(floor(dpz_5.primal_0));
    float _S304 = dpx_13.primal_0 - float(ix_1);
    float _S305 = dpy_7.primal_0 - float(iy_1);
    float _S306 = dpz_5.primal_0 - float(iz_1);
    DiffPair_float_0 _S307 = { dpanisotropy_0.primal_0, dpanisotropy_0.differential_0 };
    DiffPair_float_0 _S308 = { 1.0f, 0.0f };
    DiffPair_float_0 _S309 = { 8.0f, 0.0f };
    DiffPair_float_0 _S310 = NoiseSecantClampForward_0(_S307, _S308, _S309);
    DiffPair_float_0 _S311 = { dpkernelFrequency_0.primal_0, dpkernelFrequency_0.differential_0 };
    DiffPair_float_0 _S312 = { 0.25f, 0.0f };
    DiffPair_float_0 _S313 = NoiseSecantClampForward_0(_S311, _S312, _S309);
    bool _S314 = basis_1 == 13U;
    bool _S315 = basis_1 == 9U;
    bool _S316 = basis_1 == 12U;
    bool _S317 = basis_1 == 18U;
    bool _S318 = basis_1 == 17U;
    float _S319 = 6.28318548202514648f * _S313.primal_0;
    float _S320 = _S313.differential_0 * 6.28318548202514648f;
    bool _S321 = basis_1 == 14U;
    float spots_0 = 0.0f;
    float s_diff_spots_0 = 0.0f;
    int dz_3 = int(-1);
    float real_0 = 0.0f;
    float s_diff_real_0 = 0.0f;
    float imaginary_0 = 0.0f;
    float s_diff_imaginary_0 = 0.0f;
    for(;;)
    {
        if(dz_3 <= int(1))
        {
        }
        else
        {
            break;
        }
        int _S322 = iz_1 + dz_3;
        float _S323 = _S306 - float(dz_3);
        int dy_3 = int(-1);
        for(;;)
        {
            if(dy_3 <= int(1))
            {
            }
            else
            {
                break;
            }
            int _S324 = iy_1 + dy_3;
            float _S325 = _S305 - float(dy_3);
            float spots_1 = spots_0;
            float s_diff_spots_1 = s_diff_spots_0;
            int dx_3 = int(-1);
            float real_1 = real_0;
            float s_diff_real_1 = s_diff_real_0;
            float imaginary_1 = imaginary_0;
            float s_diff_imaginary_1 = s_diff_imaginary_0;
            for(;;)
            {
                if(dx_3 <= int(1))
                {
                }
                else
                {
                    break;
                }
                int _S326 = TextureNoise_Wrap_0(ix_1 + dx_3, period_7);
                int _S327 = TextureNoise_Wrap_0(_S324, period_7);
                int _S328 = TextureNoise_Wrap_0(_S322, period_7);
                uint _S329 = TextureNoise_HashXYZ_0(_S326, _S327, _S328, seed_8);
                float _S330 = _S304 - float(dx_3);
                float spots_2 = spots_1;
                float s_diff_spots_2 = s_diff_spots_1;
                int impulse_0 = int(0);
                float real_2 = real_1;
                float s_diff_real_2 = s_diff_real_1;
                float imaginary_2 = imaginary_1;
                float s_diff_imaginary_2 = s_diff_imaginary_1;
                for(;;)
                {
                    if(impulse_0 < int(2))
                    {
                    }
                    else
                    {
                        break;
                    }
                    uint h_12 = TextureNoise_Hash_0(_S329 + uint(impulse_0) * 2654435769U);
                    float a_7 = _S330 - TextureNoise_Unit_0(h_12);
                    float b_7 = _S325 - TextureNoise_Unit_0(TextureNoise_Hash_0(h_12 ^ 1757159915U));
                    float c_2 = _S323 - TextureNoise_Unit_0(TextureNoise_Hash_0(h_12 ^ 48610963U));
                    float _S331 = dpx_13.differential_0 * a_7;
                    float _S332 = dpy_7.differential_0 * b_7;
                    float _S333 = c_2 * c_2;
                    float _S334 = dpz_5.differential_0 * c_2;
                    float _S335 = _S334 + _S334;
                    float r2_0 = a_7 * a_7 + b_7 * b_7 + _S333;
                    float s_diff_r2_0 = _S331 + _S331 + (_S332 + _S332) + _S335;
                    if(r2_0 >= 1.0f)
                    {
                        impulse_0 = impulse_0 + int(1);
                        continue;
                    }
                    float t_2 = 1.0f - r2_0;
                    float s_diff_t_0 = 0.0f - s_diff_r2_0;
                    float weight_0 = TextureNoise_Unit_0(TextureNoise_Hash_0(h_12 ^ 3039394381U)) * 2.0f - 1.0f;
                    if(_S315)
                    {
                        DiffPair_float_0 _S336 = { r2_0, s_diff_r2_0 };
                        DiffPair_float_0 _S337 = s_fwd_TextureNoise_CompactWavelet_0(_S336);
                        float s_diff_real_3 = s_diff_real_2 + _S337.differential_0 * weight_0;
                        real_2 = real_2 + weight_0 * _S337.primal_0;
                        s_diff_real_2 = s_diff_real_3;
                        impulse_0 = impulse_0 + int(1);
                        continue;
                    }
                    if(_S316)
                    {
                        float _S338 = weight_0 * t_2;
                        float _S339 = _S338 * t_2;
                        float s_diff_real_4 = s_diff_real_2 + ((s_diff_t_0 * weight_0 * t_2 + s_diff_t_0 * _S338) * t_2 + s_diff_t_0 * _S339);
                        real_2 = real_2 + _S339 * t_2;
                        s_diff_real_2 = s_diff_real_4;
                        impulse_0 = impulse_0 + int(1);
                        continue;
                    }
                    if(_S314)
                    {
                        float radius_0 = 0.20000000298023224f + 0.34999999403953552f * TextureNoise_Unit_0(TextureNoise_Hash_0(h_12 ^ 458671337U));
                        DiffPair_float_0 _S340 = { r2_0, s_diff_r2_0 };
                        DiffPair_float_0 _S341 = NoiseSecantSqrtForward_0(_S340);
                        DiffPair_float_0 _S342 = { radius_0 * 0.60000002384185791f, 0.0f };
                        DiffPair_float_0 _S343 = { radius_0, 0.0f };
                        DiffPair_float_0 _S344 = { _S341.primal_0, _S341.differential_0 };
                        DiffPair_float_0 _S345 = NoiseSecantSmoothForward_0(_S342, _S343, _S344);
                        DiffPair_float_0 _S346 = { spots_2, s_diff_spots_2 };
                        DiffPair_float_0 _S347 = { 1.0f - _S345.primal_0, 0.0f - _S345.differential_0 };
                        DiffPair_float_0 _S348 = NoiseSecantMaxForward_0(_S346, _S347);
                        spots_2 = _S348.primal_0;
                        s_diff_spots_2 = _S348.differential_0;
                        impulse_0 = impulse_0 + int(1);
                        continue;
                    }
                    bool directed_0;
                    if(_S317)
                    {
                        directed_0 = true;
                    }
                    else
                    {
                        directed_0 = _S318;
                    }
                    float angle_0;
                    float s_diff_angle_0;
                    if(directed_0)
                    {
                        angle_0 = dpdirection_0.primal_0;
                        s_diff_angle_0 = dpdirection_0.differential_0;
                    }
                    else
                    {
                        angle_0 = 6.28318548202514648f * TextureNoise_Unit_0(TextureNoise_Hash_0(h_12 ^ 458671337U));
                        s_diff_angle_0 = 0.0f;
                    }
                    DiffPair_float_0 _S349 = { angle_0, s_diff_angle_0 };
                    DiffPair_float_0 _S350 = NoiseSecantCosForward_0(_S349);
                    DiffPair_float_0 _S351 = NoiseSecantSinForward_0(_S349);
                    float along_0 = a_7 * _S350.primal_0 + b_7 * _S351.primal_0;
                    float s_diff_along_0 = dpx_13.differential_0 * _S350.primal_0 + _S350.differential_0 * a_7 + (dpy_7.differential_0 * _S351.primal_0 + _S351.differential_0 * b_7);
                    float _S352 = - a_7;
                    float across_0 = _S352 * _S351.primal_0 + b_7 * _S350.primal_0;
                    float _S353 = along_0 * along_0;
                    float _S354 = s_diff_along_0 * along_0;
                    float _S355 = _S354 + _S354;
                    float _S356 = across_0 * across_0;
                    float _S357 = (- dpx_13.differential_0 * _S351.primal_0 + _S351.differential_0 * _S352 + (dpy_7.differential_0 * _S350.primal_0 + _S350.differential_0 * b_7)) * across_0;
                    float _S358 = _S357 + _S357;
                    float _S359;
                    float _S360;
                    if(directed_0)
                    {
                        _S359 = _S310.primal_0;
                        _S360 = _S310.differential_0;
                    }
                    else
                    {
                        _S359 = 1.0f;
                        _S360 = 0.0f;
                    }
                    DiffPair_float_0 _S361 = { -4.0f * (_S353 + _S356 * _S359 + _S333), (_S355 + (_S358 * _S359 + _S360 * _S356) + _S335) * -4.0f };
                    DiffPair_float_0 _S362 = _d_exp_0(_S361);
                    float _S363 = _S362.primal_0 * t_2;
                    float envelope_0 = _S363 * t_2;
                    float s_diff_envelope_0 = (_S362.differential_0 * t_2 + s_diff_t_0 * _S362.primal_0) * t_2 + s_diff_t_0 * _S363;
                    float _S364 = _S320 * along_0 + s_diff_along_0 * _S319 + dpphase_0.differential_0;
                    float theta_0 = _S319 * along_0 + dpphase_0.primal_0 + 6.28318548202514648f * TextureNoise_Unit_0(TextureNoise_Hash_0(h_12 ^ 2524612763U));
                    float real_3;
                    float s_diff_real_5;
                    float imaginary_3;
                    float s_diff_imaginary_3;
                    if(_S321)
                    {
                        DiffPair_float_0 _S365 = { theta_0, _S364 };
                        DiffPair_float_0 _S366 = NoiseSecantCosForward_0(_S365);
                        DiffPair_float_0 _S367 = { theta_0 * 1.9299999475479126f + float(h_12 % 17U), _S364 * 1.9299999475479126f };
                        DiffPair_float_0 _S368 = NoiseSecantCosForward_0(_S367);
                        float _S369 = _S366.primal_0 + 0.5f * _S368.primal_0;
                        float s_diff_real_6 = s_diff_real_2 + (s_diff_envelope_0 * _S369 + (_S366.differential_0 + _S368.differential_0 * 0.5f) * envelope_0);
                        real_3 = real_2 + envelope_0 * _S369;
                        s_diff_real_5 = s_diff_real_6;
                        imaginary_3 = imaginary_2;
                        s_diff_imaginary_3 = s_diff_imaginary_2;
                    }
                    else
                    {
                        DiffPair_float_0 _S370 = { theta_0, _S364 };
                        DiffPair_float_0 _S371 = NoiseSecantCosForward_0(_S370);
                        float s_diff_real_7 = s_diff_real_2 + (s_diff_envelope_0 * _S371.primal_0 + _S371.differential_0 * envelope_0);
                        DiffPair_float_0 _S372 = NoiseSecantSinForward_0(_S370);
                        float imaginary_4 = imaginary_2 + envelope_0 * _S372.primal_0;
                        float s_diff_imaginary_4 = s_diff_imaginary_2 + (s_diff_envelope_0 * _S372.primal_0 + _S372.differential_0 * envelope_0);
                        real_3 = real_2 + envelope_0 * _S371.primal_0;
                        s_diff_real_5 = s_diff_real_7;
                        imaginary_3 = imaginary_4;
                        s_diff_imaginary_3 = s_diff_imaginary_4;
                    }
                    real_2 = real_3;
                    s_diff_real_2 = s_diff_real_5;
                    imaginary_2 = imaginary_3;
                    s_diff_imaginary_2 = s_diff_imaginary_3;
                    impulse_0 = impulse_0 + int(1);
                }
                int dx_4 = dx_3 + int(1);
                spots_1 = spots_2;
                s_diff_spots_1 = s_diff_spots_2;
                dx_3 = dx_4;
                real_1 = real_2;
                s_diff_real_1 = s_diff_real_2;
                imaginary_1 = imaginary_2;
                s_diff_imaginary_1 = s_diff_imaginary_2;
            }
            int dy_4 = dy_3 + int(1);
            spots_0 = spots_1;
            s_diff_spots_0 = s_diff_spots_1;
            dy_3 = dy_4;
            real_0 = real_1;
            s_diff_real_0 = s_diff_real_1;
            imaginary_0 = imaginary_1;
            s_diff_imaginary_0 = s_diff_imaginary_1;
        }
        dz_3 = dz_3 + int(1);
    }
    if(_S314)
    {
        DiffPair_float_0 _S373 = { spots_0 * 2.0f - 1.0f, s_diff_spots_0 * 2.0f };
        return _S373;
    }
    if(_S318)
    {
        float _S374 = s_diff_real_0 * real_0;
        float _S375 = s_diff_imaginary_0 * imaginary_0;
        DiffPair_float_0 _S376 = { real_0 * real_0 + imaginary_0 * imaginary_0, _S374 + _S374 + (_S375 + _S375) };
        DiffPair_float_0 _S377 = { 9.999999960041972e-13f, 0.0f };
        DiffPair_float_0 _S378 = NoiseSecantMaxForward_0(_S376, _S377);
        DiffPair_float_0 _S379 = { _S378.primal_0, _S378.differential_0 };
        DiffPair_float_0 _S380 = NoiseSecantSqrtForward_0(_S379);
        DiffPair_float_0 _S381 = { real_0 / _S380.primal_0, (s_diff_real_0 * _S380.primal_0 - real_0 * _S380.differential_0) / (_S380.primal_0 * _S380.primal_0) };
        return _S381;
    }
    DiffPair_float_0 _S382 = { real_0, s_diff_real_0 };
    DiffPair_float_0 _S383 = NoiseSecantAbsForward_0(_S382);
    float _S384 = 1.0f + _S383.primal_0;
    DiffPair_float_0 _S385 = { real_0 / _S384, (s_diff_real_0 * _S384 - real_0 * _S383.differential_0) / (_S384 * _S384) };
    return _S385;
}

DiffPair_vectorx3Cfloatx2C3x3E_0 s_fwd_TextureNoise_PerlinDerivative_0(DiffPair_vectorx3Cfloatx2C3x3E_0 dpp_3, uint seed_9, int period_8)
{
    int3 _S386 = int3(floor(dpp_3.primal_0));
    float3 local_1 = dpp_3.primal_0 - float3(_S386);
    DiffPair_float_0 _S387 = { local_1.x, dpp_3.differential_0.x };
    DiffPair_float_0 _S388 = s_fwd_TextureNoise_Fade_0(_S387);
    DiffPair_float_0 _S389 = { local_1.y, dpp_3.differential_0.y };
    DiffPair_float_0 _S390 = s_fwd_TextureNoise_Fade_0(_S389);
    DiffPair_float_0 _S391 = { local_1.z, dpp_3.differential_0.z };
    DiffPair_float_0 _S392 = s_fwd_TextureNoise_Fade_0(_S391);
    float3 _S393 = float3(_S388.primal_0, _S390.primal_0, _S392.primal_0);
    float3 _S394 = float3(_S388.differential_0, _S390.differential_0, _S392.differential_0);
    float3 _S395 = 1.0f - local_1;
    float3 edge_1 = local_1 * _S395;
    float3 s_diff_edge_0 = dpp_3.differential_0 * _S395 + (0.0f - dpp_3.differential_0) * local_1;
    float3 _S396 = 30.0f * edge_1;
    float3 _S397 = _S396 * edge_1;
    float3 _S398 = s_diff_edge_0 * 30.0f * edge_1 + s_diff_edge_0 * _S396;
    float3 _S399 = (float3)0.0f;
    float3 _S400 = (float3)0.0f;
    float3 _S401 = float3(1.0f, 0.0f, 0.0f);
    float3 _S402 = float3(0.0f, 0.0f, 0.0f);
    float3 _S403 = float3(0.0f, 1.0f, 0.0f);
    float3 _S404 = float3(0.0f, 0.0f, 1.0f);
    float3 _S405 = 1.0f - _S393;
    float3 _S406 = 0.0f - _S394;
    int index_0 = int(0);
    float value_7 = 0.0f;
    float s_diff_value_1 = 0.0f;
    float3 derivative_4 = _S399;
    float3 s_diff_derivative_0 = _S400;
    for(;;)
    {
        if(index_0 < int(8))
        {
        }
        else
        {
            break;
        }
        int3 corner_1 = int3(index_0 & int(1), (index_0 >> int(1)) & int(1), (index_0 >> int(2)) & int(1));
        int3 _S407 = TextureNoise_WrapCell_0(_S386 + corner_1, period_8);
        uint h_13 = TextureNoise_Hash3_0(_S407, seed_9);
        float3 _S408 = float3(corner_1);
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S409 = { local_1 - _S408, dpp_3.differential_0 };
        DiffPair_float_0 _S410 = s_fwd_TextureNoise_GradientDot_0(h_13, _S409);
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S411 = { _S401, _S402 };
        DiffPair_float_0 _S412 = s_fwd_TextureNoise_GradientDot_0(h_13, _S411);
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S413 = { _S403, _S402 };
        DiffPair_float_0 _S414 = s_fwd_TextureNoise_GradientDot_0(h_13, _S413);
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S415 = { _S404, _S402 };
        DiffPair_float_0 _S416 = s_fwd_TextureNoise_GradientDot_0(h_13, _S415);
        float3 gradient_0 = float3(_S412.primal_0, _S414.primal_0, _S416.primal_0);
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S417 = { _S405, _S406 };
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S418 = { _S393, _S394 };
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S419 = { _S408, _S400 };
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S420 = _d_lerp_vector_0(_S417, _S418, _S419);
        float _S421 = _S420.primal_0.x;
        float _S422 = _S420.primal_0.y;
        float _S423 = _S421 * _S422;
        float _S424 = _S420.primal_0.z;
        float weight_1 = _S423 * _S424;
        float s_diff_weight_0 = (_S420.differential_0.x * _S422 + _S420.differential_0.y * _S421) * _S424 + _S420.differential_0.z * _S423;
        float value_8 = value_7 + _S410.primal_0 * weight_1;
        float s_diff_value_2 = s_diff_value_1 + (_S410.differential_0 * weight_1 + s_diff_weight_0 * _S410.primal_0);
        float3 _S425 = 2.0f * _S408 - 1.0f;
        float3 _S426 = _S410.primal_0 * _S425;
        float3 _S427 = _S426 * _S397;
        float3 _S428 = _S420.primal_0.yzx;
        float3 _S429 = _S427 * _S428;
        float3 _S430 = _S420.primal_0.zxy;
        float3 derivative_5 = derivative_4 + (gradient_0 * weight_1 + _S429 * _S430);
        float3 s_diff_derivative_1 = s_diff_derivative_0 + (float3(_S412.differential_0, _S414.differential_0, _S416.differential_0) * weight_1 + s_diff_weight_0 * gradient_0 + (((_S410.differential_0 * _S425 * _S397 + _S398 * _S426) * _S428 + _S420.differential_0.yzx * _S427) * _S430 + _S420.differential_0.zxy * _S429));
        index_0 = index_0 + int(1);
        value_7 = value_8;
        s_diff_value_1 = s_diff_value_2;
        derivative_4 = derivative_5;
        s_diff_derivative_0 = s_diff_derivative_1;
    }
    DiffPair_float_0 _S431 = { value_7 * 0.94999998807907104f, s_diff_value_1 * 0.94999998807907104f };
    if((NoiseSecantAbsForward_0(_S431).primal_0) >= 1.0f)
    {
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S432 = { _S399, _S400 };
        return _S432;
    }
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S433 = { derivative_4 * 0.94999998807907104f, s_diff_derivative_0 * 0.94999998807907104f };
    return _S433;
}

DiffPair_vectorx3Cfloatx2C3x3E_0 s_fwd_TextureNoise_CurlVector_0(DiffPair_float_0 dpx_14, DiffPair_float_0 dpy_8, DiffPair_float_0 dpz_6, uint seed_10, int period_9)
{
    uint sy_0 = seed_10 ^ 1757159915U;
    uint sz_0 = seed_10 ^ 48610963U;
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S434 = { float3(dpx_14.primal_0, dpy_8.primal_0, dpz_6.primal_0), float3(dpx_14.differential_0, dpy_8.differential_0, dpz_6.differential_0) };
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S435 = s_fwd_TextureNoise_PerlinDerivative_0(_S434, seed_10, period_9);
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S436 = s_fwd_TextureNoise_PerlinDerivative_0(_S434, sy_0, period_9);
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S437 = s_fwd_TextureNoise_PerlinDerivative_0(_S434, sz_0, period_9);
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S438 = { float3(_S437.primal_0.y - _S436.primal_0.z, _S435.primal_0.z - _S437.primal_0.x, _S436.primal_0.x - _S435.primal_0.y), float3(_S437.differential_0.y - _S436.differential_0.z, _S435.differential_0.z - _S437.differential_0.x, _S436.differential_0.x - _S435.differential_0.y) };
    return _S438;
}

DiffPair_float_0 s_fwd_TextureNoise_Perlin_0(DiffPair_float_0 dpx_15, DiffPair_float_0 dpy_9, DiffPair_float_0 dpz_7, uint seed_11, int period_10)
{
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S439 = { float3(dpx_15.primal_0, dpy_9.primal_0, dpz_7.primal_0), float3(dpx_15.differential_0, dpy_9.differential_0, dpz_7.differential_0) };
    DiffPair_float_0 _S440 = s_fwd_TextureNoise_LatticeBasisNoise_0(0U, _S439, seed_11, period_10);
    DiffPair_float_0 _S441 = { _S440.primal_0, _S440.differential_0 };
    return _S441;
}

DiffPair_float_0 s_fwd_TextureNoise_Spectral_0(DiffPair_float_0 dpx_16, DiffPair_float_0 dpy_10, DiffPair_float_0 dpz_8, uint seed_12, int period_11, bool harmonic_0)
{
    uint _S442 = TextureNoise_Hash_0(seed_12);
    bool _S443 = period_11 > int(0);
    float _S444 = float(period_11);
    int wave_0 = int(0);
    float sum_5 = 0.0f;
    float s_diff_sum_5 = 0.0f;
    float norm_0 = 0.0f;
    for(;;)
    {
        if(wave_0 < int(16))
        {
        }
        else
        {
            break;
        }
        uint h_14;
        if(harmonic_0)
        {
            h_14 = _S442;
        }
        else
        {
            h_14 = TextureNoise_Hash_0(seed_12 + uint(wave_0) * 1013U);
        }
        float a_8 = TextureNoise_Unit_0(h_14) * 2.0f - 1.0f;
        float b_8 = TextureNoise_Unit_0(TextureNoise_Hash_0(h_14 ^ 1757159915U)) * 2.0f - 1.0f;
        float c_3 = TextureNoise_Unit_0(TextureNoise_Hash_0(h_14 ^ 48610963U)) * 2.0f - 1.0f;
        float a_9;
        float b_9;
        float c_4;
        if(_S443)
        {
            float a_10 = floor(a_8 * _S444 + 0.5f) / _S444;
            float b_10 = floor(b_8 * _S444 + 0.5f) / _S444;
            float c_5 = floor(c_3 * _S444 + 0.5f) / _S444;
            bool _S445;
            if(a_10 == 0.0f)
            {
                _S445 = b_10 == 0.0f;
            }
            else
            {
                _S445 = false;
            }
            bool _S446;
            if(_S445)
            {
                _S446 = c_5 == 0.0f;
            }
            else
            {
                _S446 = false;
            }
            if(_S446)
            {
                a_9 = 1.0f / _S444;
            }
            else
            {
                a_9 = a_10;
            }
            b_9 = b_10;
            c_4 = c_5;
        }
        else
        {
            a_9 = a_8;
            b_9 = b_8;
            c_4 = c_3;
        }
        float multiple_0;
        if(harmonic_0)
        {
            multiple_0 = float(wave_0 + int(1));
        }
        else
        {
            multiple_0 = 1.0f;
        }
        float amplitude_0;
        if(harmonic_0)
        {
            amplitude_0 = 1.0f / (multiple_0 * multiple_0);
        }
        else
        {
            amplitude_0 = 1.0f;
        }
        float _S447 = 6.28318548202514648f * multiple_0;
        DiffPair_float_0 _S448 = { _S447 * (a_9 * dpx_16.primal_0 + b_9 * dpy_10.primal_0 + c_4 * dpz_8.primal_0) + 6.28318548202514648f * TextureNoise_Unit_0(TextureNoise_Hash_0(seed_12 + uint(wave_0) * 7919U)), (dpx_16.differential_0 * a_9 + dpy_10.differential_0 * b_9 + dpz_8.differential_0 * c_4) * _S447 };
        DiffPair_float_0 _S449 = NoiseSecantSinForward_0(_S448);
        float sum_6 = sum_5 + _S449.primal_0 * amplitude_0;
        float s_diff_sum_6 = s_diff_sum_5 + _S449.differential_0 * amplitude_0;
        float norm_1 = norm_0 + amplitude_0;
        wave_0 = wave_0 + int(1);
        sum_5 = sum_6;
        s_diff_sum_5 = s_diff_sum_6;
        norm_0 = norm_1;
    }
    DiffPair_float_0 _S450 = { sum_5 / norm_0, s_diff_sum_5 * norm_0 / (norm_0 * norm_0) };
    return _S450;
}

DiffPair_float_0 s_fwd_TextureNoise_Flow_0(DiffPair_float_0 dpx_17, DiffPair_float_0 dpy_11, DiffPair_float_0 dpz_9, uint seed_13, int period_12, DiffPair_float_0 dpphase_1)
{
    int ix_2 = int(floor(dpx_17.primal_0));
    int iy_2 = int(floor(dpy_11.primal_0));
    int iz_2 = int(floor(dpz_9.primal_0));
    float a_11 = dpx_17.primal_0 - float(ix_2);
    float b_11 = dpy_11.primal_0 - float(iy_2);
    float c_6 = dpz_9.primal_0 - float(iz_2);
    DiffPair_float_0 _S451 = { a_11, dpx_17.differential_0 };
    DiffPair_float_0 _S452 = s_fwd_TextureNoise_Fade_0(_S451);
    DiffPair_float_0 _S453 = { b_11, dpy_11.differential_0 };
    DiffPair_float_0 _S454 = s_fwd_TextureNoise_Fade_0(_S453);
    DiffPair_float_0 _S455 = { c_6, dpz_9.differential_0 };
    DiffPair_float_0 _S456 = s_fwd_TextureNoise_Fade_0(_S455);
    DiffPair_float_0 _S457 = { dpphase_1.primal_0, dpphase_1.differential_0 };
    DiffPair_float_0 _S458 = NoiseSecantCosForward_0(_S457);
    DiffPair_float_0 _S459 = NoiseSecantSinForward_0(_S457);
    float _S460 = - _S459.primal_0;
    float _S461 = - _S459.differential_0;
    float _S462 = 1.0f - _S452.primal_0;
    float _S463 = 0.0f - _S452.differential_0;
    float _S464 = 1.0f - _S454.primal_0;
    float _S465 = 0.0f - _S454.differential_0;
    float _S466 = 1.0f - _S456.primal_0;
    float _S467 = 0.0f - _S456.differential_0;
    int dz_4 = int(0);
    float sum_7 = 0.0f;
    float s_diff_sum_7 = 0.0f;
    for(;;)
    {
        if(dz_4 < int(2))
        {
        }
        else
        {
            break;
        }
        int _S468 = iz_2 + dz_4;
        float pz_2 = c_6 - float(dz_4);
        bool _S469 = dz_4 == int(0);
        int dy_5 = int(0);
        for(;;)
        {
            if(dy_5 < int(2))
            {
            }
            else
            {
                break;
            }
            int _S470 = iy_2 + dy_5;
            float py_2 = b_11 - float(dy_5);
            float _S471 = _S459.primal_0 * py_2;
            float _S472 = _S459.differential_0 * py_2 + dpy_11.differential_0 * _S459.primal_0;
            float _S473 = _S458.primal_0 * py_2;
            float _S474 = _S458.differential_0 * py_2 + dpy_11.differential_0 * _S458.primal_0;
            bool _S475 = dy_5 == int(0);
            int dx_5 = int(0);
            float sum_8 = sum_7;
            float s_diff_sum_8 = s_diff_sum_7;
            for(;;)
            {
                if(dx_5 < int(2))
                {
                }
                else
                {
                    break;
                }
                int _S476 = TextureNoise_Wrap_0(ix_2 + dx_5, period_12);
                int _S477 = TextureNoise_Wrap_0(_S470, period_12);
                int _S478 = TextureNoise_Wrap_0(_S468, period_12);
                float px_2 = a_11 - float(dx_5);
                DiffPair_vectorx3Cfloatx2C3x3E_0 _S479 = { float3(_S458.primal_0 * px_2 + _S471, _S460 * px_2 + _S473, pz_2), float3(_S458.differential_0 * px_2 + dpx_17.differential_0 * _S458.primal_0 + _S472, _S461 * px_2 + dpx_17.differential_0 * _S460 + _S474, dpz_9.differential_0) };
                DiffPair_float_0 _S480 = s_fwd_TextureNoise_GradientDot_0(TextureNoise_HashXYZ_0(_S476, _S477, _S478, seed_13), _S479);
                float _S481;
                float _S482;
                if(dx_5 == int(0))
                {
                    _S481 = _S462;
                    _S482 = _S463;
                }
                else
                {
                    _S481 = _S452.primal_0;
                    _S482 = _S452.differential_0;
                }
                float _S483 = _S480.primal_0 * _S481;
                float _S484 = _S480.differential_0 * _S481 + _S482 * _S480.primal_0;
                float _S485;
                float _S486;
                if(_S475)
                {
                    _S485 = _S464;
                    _S486 = _S465;
                }
                else
                {
                    _S485 = _S454.primal_0;
                    _S486 = _S454.differential_0;
                }
                float _S487 = _S483 * _S485;
                float _S488 = _S484 * _S485 + _S486 * _S483;
                float _S489;
                float _S490;
                if(_S469)
                {
                    _S489 = _S466;
                    _S490 = _S467;
                }
                else
                {
                    _S489 = _S456.primal_0;
                    _S490 = _S456.differential_0;
                }
                float sum_9 = sum_8 + _S487 * _S489;
                float s_diff_sum_9 = s_diff_sum_8 + (_S488 * _S489 + _S490 * _S487);
                dx_5 = dx_5 + int(1);
                sum_8 = sum_9;
                s_diff_sum_8 = s_diff_sum_9;
            }
            dy_5 = dy_5 + int(1);
            sum_7 = sum_8;
            s_diff_sum_7 = s_diff_sum_8;
        }
        dz_4 = dz_4 + int(1);
    }
    DiffPair_float_0 _S491 = { sum_7 * 0.94999998807907104f, s_diff_sum_7 * 0.94999998807907104f };
    DiffPair_float_0 _S492 = { -1.0f, 0.0f };
    DiffPair_float_0 _S493 = { 1.0f, 0.0f };
    DiffPair_float_0 _S494 = NoiseSecantClampForward_0(_S491, _S492, _S493);
    DiffPair_float_0 _S495 = { _S494.primal_0, _S494.differential_0 };
    return _S495;
}

DiffPair_float_0 s_fwd_TextureNoise_BasisNoiseConfigured_0(uint basis_2, DiffPair_float_0 dpx_18, DiffPair_float_0 dpy_12, DiffPair_float_0 dpz_10, uint seed_14, int period_13, DiffPair_float_0 dpdirection_1, DiffPair_float_0 dpanisotropy_1, DiffPair_float_0 dpkernelFrequency_1, DiffPair_float_0 dpphase_2)
{
    switch(basis_2)
    {
    case 1U:
        {
            DiffPair_float_0 _S496 = { dpx_18.primal_0, dpx_18.differential_0 };
            DiffPair_float_0 _S497 = { dpy_12.primal_0, dpy_12.differential_0 };
            DiffPair_float_0 _S498 = { dpz_10.primal_0, dpz_10.differential_0 };
            DiffPair_float_0 _S499 = s_fwd_TextureNoise_ValueNoise_0(_S496, _S497, _S498, seed_14, period_13);
            DiffPair_float_0 _S500 = { _S499.primal_0, _S499.differential_0 };
            return _S500;
        }
    case 2U:
    case 3U:
        {
            DiffPair_vectorx3Cfloatx2C3x3E_0 _S501 = { float3(dpx_18.primal_0, dpy_12.primal_0, dpz_10.primal_0), float3(dpx_18.differential_0, dpy_12.differential_0, dpz_10.differential_0) };
            DiffPair_float_0 _S502 = s_fwd_TextureNoise_LatticeBasisNoise_0(basis_2, _S501, seed_14, period_13);
            DiffPair_float_0 _S503 = { _S502.primal_0, _S502.differential_0 };
            return _S503;
        }
    case 4U:
        {
            int ix_3 = int(floor(dpx_18.primal_0));
            int iy_3 = int(floor(dpy_12.primal_0));
            int iz_3 = int(floor(dpz_10.primal_0));
            int _S504 = TextureNoise_Wrap_0(ix_3, period_13);
            int _S505 = TextureNoise_Wrap_0(iy_3, period_13);
            int _S506 = TextureNoise_Wrap_0(iz_3, period_13);
            DiffPair_float_0 _S507 = { TextureNoise_Unit_0(TextureNoise_HashXYZ_0(int((dpx_18.primal_0 - float(ix_3)) * 256.0f), int((dpy_12.primal_0 - float(iy_3)) * 256.0f), int((dpz_10.primal_0 - float(iz_3)) * 256.0f), TextureNoise_HashXYZ_0(_S504, _S505, _S506, seed_14))) * 2.0f - 1.0f, 0.0f };
            return _S507;
        }
    case 5U:
        {
            DiffPair_float_0 _S508 = { dpx_18.primal_0, dpx_18.differential_0 };
            DiffPair_float_0 _S509 = { dpy_12.primal_0, dpy_12.differential_0 };
            DiffPair_float_0 _S510 = { dpz_10.primal_0, dpz_10.differential_0 };
            DiffPair_float_0 _S511 = s_fwd_TextureNoise_Simplex_0(_S508, _S509, _S510, seed_14, period_13);
            DiffPair_float_0 _S512 = { _S511.primal_0, _S511.differential_0 };
            return _S512;
        }
    case 6U:
        {
            DiffPair_float_0 _S513 = { dpx_18.primal_0, dpx_18.differential_0 };
            DiffPair_float_0 _S514 = { dpy_12.primal_0, dpy_12.differential_0 };
            DiffPair_float_0 _S515 = { dpz_10.primal_0, dpz_10.differential_0 };
            DiffPair_float_0 _S516 = s_fwd_TextureNoise_VoronoiCell_0(_S513, _S514, _S515, seed_14, period_13);
            DiffPair_float_0 _S517 = { _S516.primal_0, _S516.differential_0 };
            return _S517;
        }
    case 7U:
        {
            int _S518 = TextureNoise_Wrap_0(int(floor(dpx_18.primal_0)), period_13);
            int _S519 = TextureNoise_Wrap_0(int(floor(dpy_12.primal_0)), period_13);
            int _S520 = TextureNoise_Wrap_0(int(floor(dpz_10.primal_0)), period_13);
            DiffPair_float_0 _S521 = { TextureNoise_Unit_0(TextureNoise_HashXYZ_0(_S518, _S519, _S520, seed_14)) * 2.0f - 1.0f, 0.0f };
            return _S521;
        }
    case 8U:
    case 18U:
    case 9U:
    case 12U:
    case 13U:
    case 14U:
    case 17U:
        {
            DiffPair_float_0 _S522 = { dpx_18.primal_0, dpx_18.differential_0 };
            DiffPair_float_0 _S523 = { dpy_12.primal_0, dpy_12.differential_0 };
            DiffPair_float_0 _S524 = { dpz_10.primal_0, dpz_10.differential_0 };
            DiffPair_float_0 _S525 = { dpdirection_1.primal_0, dpdirection_1.differential_0 };
            DiffPair_float_0 _S526 = { dpanisotropy_1.primal_0, dpanisotropy_1.differential_0 };
            DiffPair_float_0 _S527 = { dpkernelFrequency_1.primal_0, dpkernelFrequency_1.differential_0 };
            DiffPair_float_0 _S528 = { dpphase_2.primal_0, dpphase_2.differential_0 };
            DiffPair_float_0 _S529 = s_fwd_TextureNoise_KernelNoise_0(basis_2, _S522, _S523, _S524, seed_14, period_13, _S525, _S526, _S527, _S528);
            DiffPair_float_0 _S530 = { _S529.primal_0, _S529.differential_0 };
            return _S530;
        }
    case 10U:
        {
            DiffPair_float_0 _S531 = { dpx_18.primal_0, dpx_18.differential_0 };
            DiffPair_float_0 _S532 = { dpy_12.primal_0, dpy_12.differential_0 };
            DiffPair_float_0 _S533 = { dpz_10.primal_0, dpz_10.differential_0 };
            DiffPair_vectorx3Cfloatx2C3x3E_0 _S534 = s_fwd_TextureNoise_CurlVector_0(_S531, _S532, _S533, seed_14, period_13);
            DiffPair_float_0 _S535 = { _S534.primal_0[int(2)], _S534.differential_0[int(2)] };
            DiffPair_float_0 _S536 = NoiseSecantAbsForward_0(_S535);
            float _S537 = 1.0f + _S536.primal_0;
            DiffPair_float_0 _S538 = { _S534.primal_0[int(2)] / _S537, (_S534.differential_0[int(2)] * _S537 - _S534.primal_0[int(2)] * _S536.differential_0) / (_S537 * _S537) };
            return _S538;
        }
    case 11U:
        {
            DiffPair_float_0 _S539 = { dpx_18.primal_0, dpx_18.differential_0 };
            DiffPair_float_0 _S540 = { dpy_12.primal_0, dpy_12.differential_0 };
            DiffPair_float_0 _S541 = { dpz_10.primal_0, dpz_10.differential_0 };
            DiffPair_float_0 _S542 = s_fwd_TextureNoise_ValueNoise_0(_S539, _S540, _S541, seed_14, period_13);
            DiffPair_float_0 _S543 = s_fwd_TextureNoise_Perlin_0(_S539, _S540, _S541, seed_14, period_13);
            DiffPair_float_0 _S544 = { 0.5f * (_S542.primal_0 + _S543.primal_0), (_S542.differential_0 + _S543.differential_0) * 0.5f };
            return _S544;
        }
    case 15U:
        {
            float offset_8 = TextureNoise_Unit_0(TextureNoise_Hash_0(seed_14));
            float v_0 = dpy_12.primal_0 + offset_8;
            DiffPair_float_0 _S545 = { (v_0 - floor(v_0)) * 2.0f - 1.0f, dpy_12.differential_0 * 2.0f };
            DiffPair_float_0 _S546 = NoiseSecantAbsForward_0(_S545);
            DiffPair_float_0 _S547 = { 6.28318548202514648f * (dpx_18.primal_0 + _S546.primal_0 + offset_8 + dpphase_2.primal_0 / 6.28318548202514648f), (dpx_18.differential_0 + _S546.differential_0 + dpphase_2.differential_0 * 0.15915493667125702f) * 6.28318548202514648f };
            DiffPair_float_0 _S548 = NoiseSecantSinForward_0(_S547);
            DiffPair_float_0 _S549 = { _S548.primal_0, _S548.differential_0 };
            return _S549;
        }
    case 16U:
    case 19U:
        {
            DiffPair_float_0 _S550 = { dpx_18.primal_0, dpx_18.differential_0 };
            DiffPair_float_0 _S551 = { dpy_12.primal_0, dpy_12.differential_0 };
            DiffPair_float_0 _S552 = { dpz_10.primal_0, dpz_10.differential_0 };
            DiffPair_float_0 _S553 = s_fwd_TextureNoise_Spectral_0(_S550, _S551, _S552, seed_14, period_13, basis_2 == 19U);
            DiffPair_float_0 _S554 = { _S553.primal_0, _S553.differential_0 };
            return _S554;
        }
    case 20U:
        {
            DiffPair_float_0 _S555 = { dpx_18.primal_0, dpx_18.differential_0 };
            DiffPair_float_0 _S556 = { dpy_12.primal_0, dpy_12.differential_0 };
            DiffPair_float_0 _S557 = { dpz_10.primal_0, dpz_10.differential_0 };
            DiffPair_float_0 _S558 = { dpphase_2.primal_0, dpphase_2.differential_0 };
            DiffPair_float_0 _S559 = s_fwd_TextureNoise_Flow_0(_S555, _S556, _S557, seed_14, period_13, _S558);
            DiffPair_float_0 _S560 = { _S559.primal_0, _S559.differential_0 };
            return _S560;
        }
    case 21U:
        {
            DiffPair_float_0 _S561 = { dpx_18.primal_0, dpx_18.differential_0 };
            DiffPair_float_0 _S562 = { dpy_12.primal_0, dpy_12.differential_0 };
            DiffPair_float_0 _S563 = { dpz_10.primal_0, dpz_10.differential_0 };
            DiffPair_float_0 _S564 = s_fwd_TextureNoise_Perlin_0(_S561, _S562, _S563, seed_14, period_13);
            DiffPair_float_0 _S565 = { _S564.primal_0, _S564.differential_0 };
            DiffPair_float_0 _S566 = NoiseSecantAbsForward_0(_S565);
            DiffPair_float_0 _S567 = { 1.0f - 2.0f * _S566.primal_0, 0.0f - _S566.differential_0 * 2.0f };
            return _S567;
        }
    default:
        {
            DiffPair_float_0 _S568 = { dpx_18.primal_0, dpx_18.differential_0 };
            DiffPair_float_0 _S569 = { dpy_12.primal_0, dpy_12.differential_0 };
            DiffPair_float_0 _S570 = { dpz_10.primal_0, dpz_10.differential_0 };
            DiffPair_float_0 _S571 = s_fwd_TextureNoise_Perlin_0(_S568, _S569, _S570, seed_14, period_13);
            DiffPair_float_0 _S572 = { _S571.primal_0, _S571.differential_0 };
            return _S572;
        }
    }
}

DiffPair_float_0 s_fwd_NoiseBandLimitDerivative_0(DiffPair_float_0 dpvalue_0, float cycles_0)
{
    float t_3 = 4.71238899230957031f * cycles_0;
    float attenuation_0;
    if(t_3 < 0.00100000004749745f)
    {
        attenuation_0 = 1.0f;
    }
    else
    {
        if(t_3 < 3.14159274101257324f)
        {
            DiffPair_float_0 _S573 = { t_3, 0.0f };
            attenuation_0 = _d_sin_0(_S573).primal_0 / t_3;
        }
        else
        {
            attenuation_0 = 0.0f;
        }
    }
    DiffPair_float_0 _S574 = { dpvalue_0.primal_0, dpvalue_0.differential_0 * attenuation_0 };
    return _S574;
}

DiffPair_float_0 s_fwd_TextureNoise_FractalSum_0(DiffPair_vectorx3Cfloatx2C3x3E_0 dpp_4, uint basis_3, uint fractal_0, uint seed_15, bool tileable_0, TextureNoise_NoiseSettings_0 settings_0, float footprint_0, float derivativeFootprint_0)
{
    DiffPair_float_0 _S575 = { settings_0.Frequency_1, 0.0f };
    DiffPair_float_0 _S576 = { 0.00100000004749745f, 0.0f };
    DiffPair_float_0 _S577 = NoiseSecantMaxForward_0(_S575, _S576);
    float _S578;
    float _S579;
    if(tileable_0)
    {
        DiffPair_float_0 _S580 = { 1.0f, 0.0f };
        DiffPair_float_0 _S581 = { floor(settings_0.Lacunarity_1 + 0.5f), 0.0f };
        DiffPair_float_0 _S582 = NoiseSecantMaxForward_0(_S580, _S581);
        _S578 = _S582.primal_0;
        _S579 = _S582.differential_0;
    }
    else
    {
        _S578 = settings_0.Lacunarity_1;
        _S579 = 0.0f;
    }
    bool _S583 = fractal_0 == 6U;
    int _S584;
    if(_S583)
    {
        _S584 = int(1);
    }
    else
    {
        _S584 = NoiseSecantClamp_0(settings_0.Octaves_1, int(1), int(12));
    }
    bool _S585 = footprint_0 > 0.0f;
    bool _S586 = fractal_0 == 0U;
    float _S587 = dpp_4.primal_0.x;
    float _S588 = dpp_4.differential_0.x;
    float _S589 = dpp_4.primal_0.y;
    float _S590 = dpp_4.differential_0.y;
    float _S591 = dpp_4.primal_0.z;
    float _S592 = dpp_4.differential_0.z;
    float _S593 = settings_0.RidgeOffset_1 * 0.69999998807907104f;
    int octave_0 = int(0);
    float frequency_0 = _S577.primal_0;
    float s_diff_frequency_0 = _S577.differential_0;
    float amplitude_1 = 1.0f;
    float s_diff_amplitude_0 = 0.0f;
    float norm_2 = 0.0f;
    float s_diff_norm_0 = 0.0f;
    float weight_2 = 1.0f;
    float s_diff_weight_1 = 0.0f;
    float sum_10 = 0.0f;
    float s_diff_sum_10 = 0.0f;
    for(;;)
    {
        if(octave_0 < _S584)
        {
        }
        else
        {
            break;
        }
        int period_14;
        if(tileable_0)
        {
            period_14 = NoiseSecantMax_0(int(1), int(floor(frequency_0 + 0.5f)));
        }
        else
        {
            period_14 = int(0);
        }
        float scale_0;
        float s_diff_scale_0;
        if(tileable_0)
        {
            scale_0 = float(period_14);
            s_diff_scale_0 = 0.0f;
        }
        else
        {
            scale_0 = frequency_0;
            s_diff_scale_0 = s_diff_frequency_0;
        }
        bool _S594;
        if(_S585)
        {
            _S594 = _S586;
        }
        else
        {
            _S594 = false;
        }
        float bandFade_0;
        float s_diff_bandFade_0;
        if(_S594)
        {
            DiffPair_float_0 _S595 = { 2.0f - 2.0f * scale_0 * footprint_0, 0.0f - s_diff_scale_0 * 2.0f * footprint_0 };
            DiffPair_float_0 _S596 = NoiseSecantSaturateForward_0(_S595);
            if((_S596.primal_0) <= 0.0f)
            {
                float norm_3 = norm_2 + amplitude_1;
                float s_diff_norm_1 = s_diff_norm_0 + s_diff_amplitude_0;
                float amplitude_2 = amplitude_1 * settings_0.Gain_1;
                float _S597 = s_diff_amplitude_0 * settings_0.Gain_1;
                float s_diff_frequency_1 = s_diff_frequency_0 * _S578 + _S579 * frequency_0;
                frequency_0 = frequency_0 * _S578;
                s_diff_frequency_0 = s_diff_frequency_1;
                amplitude_1 = amplitude_2;
                s_diff_amplitude_0 = _S597;
                norm_2 = norm_3;
                s_diff_norm_0 = s_diff_norm_1;
                octave_0 = octave_0 + int(1);
                continue;
            }
            bandFade_0 = _S596.primal_0;
            s_diff_bandFade_0 = _S596.differential_0;
        }
        else
        {
            bandFade_0 = 1.0f;
            s_diff_bandFade_0 = 0.0f;
        }
        DiffPair_float_0 _S598 = { _S587 * scale_0, _S588 * scale_0 + s_diff_scale_0 * _S587 };
        DiffPair_float_0 _S599 = { _S589 * scale_0, _S590 * scale_0 + s_diff_scale_0 * _S589 };
        DiffPair_float_0 _S600 = { _S591 * scale_0, _S592 * scale_0 + s_diff_scale_0 * _S591 };
        DiffPair_float_0 _S601 = { settings_0.Direction_1, 0.0f };
        DiffPair_float_0 _S602 = { settings_0.Anisotropy_1, 0.0f };
        DiffPair_float_0 _S603 = { settings_0.KernelFrequency_1, 0.0f };
        DiffPair_float_0 _S604 = { settings_0.Phase_1, 0.0f };
        DiffPair_float_0 _S605 = s_fwd_TextureNoise_BasisNoiseConfigured_0(basis_3, _S598, _S599, _S600, TextureNoise_Hash_0(seed_15 + uint(octave_0 * int(1013))), period_14, _S601, _S602, _S603, _S604);
        DiffPair_float_0 _S606 = { _S605.primal_0, _S605.differential_0 };
        DiffPair_float_0 _S607 = s_fwd_NoiseBandLimitDerivative_0(_S606, scale_0 * derivativeFootprint_0);
        float weight_3;
        float s_diff_weight_2;
        float sum_11;
        float s_diff_sum_11;
        switch(fractal_0)
        {
        case 1U:
            {
                DiffPair_float_0 _S608 = { _S607.primal_0, _S607.differential_0 };
                DiffPair_float_0 _S609 = NoiseSecantAbsForward_0(_S608);
                float n_0 = settings_0.RidgeOffset_1 - _S609.primal_0;
                float s_diff_n_0 = 0.0f - _S609.differential_0;
                float _S610 = n_0 * weight_2;
                float n_1 = n_0 * _S610;
                float s_diff_n_1 = s_diff_n_0 * _S610 + (s_diff_n_0 * weight_2 + s_diff_weight_1 * n_0) * n_0;
                DiffPair_float_0 _S611 = { n_1 * 2.0f, s_diff_n_1 * 2.0f };
                DiffPair_float_0 _S612 = NoiseSecantSaturateForward_0(_S611);
                float sum_12 = sum_10 + n_1 * amplitude_1;
                float s_diff_sum_12 = s_diff_sum_10 + (s_diff_n_1 * amplitude_1 + s_diff_amplitude_0 * n_1);
                weight_3 = _S612.primal_0;
                s_diff_weight_2 = _S612.differential_0;
                sum_11 = sum_12;
                s_diff_sum_11 = s_diff_sum_12;
                break;
            }
        case 7U:
            {
                float _S613 = 1.0f + _S607.primal_0 * amplitude_1;
                float weight_4 = weight_2 * _S613;
                float s_diff_weight_3 = s_diff_weight_1 * _S613 + (_S607.differential_0 * amplitude_1 + s_diff_amplitude_0 * _S607.primal_0) * weight_2;
                float _S614 = weight_4 - 1.0f;
                weight_3 = weight_4;
                s_diff_weight_2 = s_diff_weight_3;
                sum_11 = _S614;
                s_diff_sum_11 = s_diff_weight_3;
                break;
            }
        case 8U:
            {
                float _S615 = _S607.primal_0 + settings_0.RidgeOffset_1;
                float signal_0 = _S615 * amplitude_1;
                float s_diff_signal_0 = _S607.differential_0 * amplitude_1 + s_diff_amplitude_0 * _S615;
                if(octave_0 == int(0))
                {
                    weight_3 = signal_0;
                    s_diff_weight_2 = s_diff_signal_0;
                }
                else
                {
                    float _S616 = s_diff_signal_0 * sum_10 + s_diff_sum_10 * signal_0;
                    weight_3 = signal_0 * sum_10;
                    s_diff_weight_2 = _S616;
                }
                float sum_13 = sum_10 + weight_3;
                float s_diff_sum_13 = s_diff_sum_10 + s_diff_weight_2;
                weight_3 = weight_2;
                s_diff_weight_2 = s_diff_weight_1;
                sum_11 = sum_13;
                s_diff_sum_11 = s_diff_sum_13;
                break;
            }
        case 2U:
            {
                DiffPair_float_0 _S617 = { _S607.primal_0, _S607.differential_0 };
                DiffPair_float_0 _S618 = NoiseSecantAbsForward_0(_S617);
                float _S619 = _S618.primal_0 * 2.0f - 1.0f;
                float sum_14 = sum_10 + _S619 * amplitude_1;
                float s_diff_sum_14 = s_diff_sum_10 + (_S618.differential_0 * 2.0f * amplitude_1 + s_diff_amplitude_0 * _S619);
                weight_3 = weight_2;
                s_diff_weight_2 = s_diff_weight_1;
                sum_11 = sum_14;
                s_diff_sum_11 = s_diff_sum_14;
                break;
            }
        case 3U:
            {
                DiffPair_float_0 _S620 = { _S607.primal_0, _S607.differential_0 };
                DiffPair_float_0 _S621 = NoiseSecantAbsForward_0(_S620);
                float sum_15 = sum_10 + _S621.primal_0 * amplitude_1;
                float s_diff_sum_15 = s_diff_sum_10 + (_S621.differential_0 * amplitude_1 + s_diff_amplitude_0 * _S621.primal_0);
                weight_3 = weight_2;
                s_diff_weight_2 = s_diff_weight_1;
                sum_11 = sum_15;
                s_diff_sum_11 = s_diff_sum_15;
                break;
            }
        case 4U:
            {
                float _S622 = _S607.primal_0 + _S593;
                float signal_1 = _S622 * amplitude_1;
                float s_diff_signal_1 = _S607.differential_0 * amplitude_1 + s_diff_amplitude_0 * _S622;
                if(octave_0 == int(0))
                {
                    weight_3 = signal_1;
                    s_diff_weight_2 = s_diff_signal_1;
                }
                else
                {
                    DiffPair_float_0 _S623 = { weight_2, s_diff_weight_1 };
                    DiffPair_float_0 _S624 = { 1.0f, 0.0f };
                    DiffPair_float_0 _S625 = NoiseSecantMinForward_0(_S623, _S624);
                    float _S626 = s_diff_signal_1 * _S625.primal_0 + _S625.differential_0 * signal_1;
                    weight_3 = signal_1 * _S625.primal_0;
                    s_diff_weight_2 = _S626;
                }
                float sum_16 = sum_10 + weight_3;
                float s_diff_sum_16 = s_diff_sum_10 + s_diff_weight_2;
                DiffPair_float_0 _S627 = { weight_2 * signal_1 * 2.0f, (s_diff_weight_1 * signal_1 + s_diff_signal_1 * weight_2) * 2.0f };
                DiffPair_float_0 _S628 = { 1.0f, 0.0f };
                DiffPair_float_0 _S629 = NoiseSecantMinForward_0(_S627, _S628);
                weight_3 = _S629.primal_0;
                s_diff_weight_2 = _S629.differential_0;
                sum_11 = sum_16;
                s_diff_sum_11 = s_diff_sum_16;
                break;
            }
        default:
            {
                float _S630 = _S607.primal_0 * amplitude_1;
                float sum_17 = sum_10 + _S630 * bandFade_0;
                float s_diff_sum_17 = s_diff_sum_10 + ((_S607.differential_0 * amplitude_1 + s_diff_amplitude_0 * _S607.primal_0) * bandFade_0 + s_diff_bandFade_0 * _S630);
                weight_3 = weight_2;
                s_diff_weight_2 = s_diff_weight_1;
                sum_11 = sum_17;
                s_diff_sum_11 = s_diff_sum_17;
                break;
            }
        }
        float norm_4 = norm_2 + amplitude_1;
        float s_diff_norm_2 = s_diff_norm_0 + s_diff_amplitude_0;
        float amplitude_3 = amplitude_1 * settings_0.Gain_1;
        float _S631 = s_diff_amplitude_0 * settings_0.Gain_1;
        float s_diff_frequency_2 = s_diff_frequency_0 * _S578 + _S579 * frequency_0;
        frequency_0 = frequency_0 * _S578;
        s_diff_frequency_0 = s_diff_frequency_2;
        amplitude_1 = amplitude_3;
        s_diff_amplitude_0 = _S631;
        norm_2 = norm_4;
        s_diff_norm_0 = s_diff_norm_2;
        weight_2 = weight_3;
        s_diff_weight_1 = s_diff_weight_2;
        sum_10 = sum_11;
        s_diff_sum_10 = s_diff_sum_11;
        octave_0 = octave_0 + int(1);
    }
    if(_S583)
    {
        DiffPair_float_0 _S632 = { sum_10 * 0.5f + 0.5f, s_diff_sum_10 * 0.5f };
        DiffPair_float_0 _S633 = NoiseSecantSaturateForward_0(_S632);
        DiffPair_float_0 _S634 = { _S633.primal_0, _S633.differential_0 };
        return _S634;
    }
    DiffPair_float_0 _S635 = { norm_2, s_diff_norm_0 };
    DiffPair_float_0 _S636 = { 0.00000999999974738f, 0.0f };
    DiffPair_float_0 _S637 = NoiseSecantMaxForward_0(_S635, _S636);
    float value_9 = sum_10 / _S637.primal_0;
    float s_diff_value_3 = (s_diff_sum_10 * _S637.primal_0 - sum_10 * _S637.differential_0) / (_S637.primal_0 * _S637.primal_0);
    switch(fractal_0)
    {
    case 1U:
        {
            DiffPair_float_0 _S638 = { settings_0.RidgeOffset_1 * settings_0.RidgeOffset_1, 0.0f };
            DiffPair_float_0 _S639 = { 0.25f, 0.0f };
            DiffPair_float_0 _S640 = NoiseSecantMaxForward_0(_S638, _S639);
            DiffPair_float_0 _S641 = { value_9 / _S640.primal_0, (s_diff_value_3 * _S640.primal_0 - value_9 * _S640.differential_0) / (_S640.primal_0 * _S640.primal_0) };
            DiffPair_float_0 _S642 = NoiseSecantSaturateForward_0(_S641);
            DiffPair_float_0 _S643 = { _S642.primal_0, _S642.differential_0 };
            return _S643;
        }
    case 3U:
        {
            DiffPair_float_0 _S644 = { value_9 * 1.60000002384185791f, s_diff_value_3 * 1.60000002384185791f };
            DiffPair_float_0 _S645 = NoiseSecantSaturateForward_0(_S644);
            DiffPair_float_0 _S646 = { _S645.primal_0, _S645.differential_0 };
            return _S646;
        }
    case 4U:
        {
            DiffPair_float_0 _S647 = { value_9 * 0.80000001192092896f, s_diff_value_3 * 0.80000001192092896f };
            DiffPair_float_0 _S648 = NoiseSecantSaturateForward_0(_S647);
            DiffPair_float_0 _S649 = { _S648.primal_0, _S648.differential_0 };
            return _S649;
        }
    case 7U:
        {
            float _S650 = 0.5f * sum_10;
            DiffPair_float_0 _S651 = { sum_10, s_diff_sum_10 };
            DiffPair_float_0 _S652 = NoiseSecantAbsForward_0(_S651);
            float _S653 = 1.0f + _S652.primal_0;
            DiffPair_float_0 _S654 = { 0.5f + _S650 / _S653, (s_diff_sum_10 * 0.5f * _S653 - _S650 * _S652.differential_0) / (_S653 * _S653) };
            DiffPair_float_0 _S655 = NoiseSecantSaturateForward_0(_S654);
            DiffPair_float_0 _S656 = { _S655.primal_0, _S655.differential_0 };
            return _S656;
        }
    case 8U:
        {
            DiffPair_float_0 _S657 = { sum_10, s_diff_sum_10 };
            DiffPair_float_0 _S658 = NoiseSecantAbsForward_0(_S657);
            float _S659 = 1.0f + _S658.primal_0;
            DiffPair_float_0 _S660 = { sum_10 / _S659, (s_diff_sum_10 * _S659 - sum_10 * _S658.differential_0) / (_S659 * _S659) };
            DiffPair_float_0 _S661 = NoiseSecantSaturateForward_0(_S660);
            DiffPair_float_0 _S662 = { _S661.primal_0, _S661.differential_0 };
            return _S662;
        }
    default:
        {
            DiffPair_float_0 _S663 = { value_9 * 0.80000001192092896f + 0.5f, s_diff_value_3 * 0.80000001192092896f };
            DiffPair_float_0 _S664 = NoiseSecantSaturateForward_0(_S663);
            DiffPair_float_0 _S665 = { _S664.primal_0, _S664.differential_0 };
            return _S665;
        }
    }
}

DiffPair_float_0 s_fwd_TextureNoise_Noise_0(DiffPair_vectorx3Cfloatx2C3x3E_0 dpp_5, uint basis_4, uint fractal_1, uint seed_16, TextureNoise_NoiseSettings_0 settings_1, float footprint_1, float derivativeFootprint_1)
{
    bool _S666 = (settings_1.Tileable_1) != 0U;
    bool domainWarp_0 = fractal_1 == 5U;
    int _S667;
    if(domainWarp_0)
    {
        _S667 = int(3);
    }
    else
    {
        _S667 = int(1);
    }
    float2 _S668 = float2((int2)int(0));
    float3 position_0 = dpp_5.primal_0 + float3(5.19999980926513672f, 1.29999995231628418f, 2.70000004768371582f);
    float3 position_1 = dpp_5.primal_0 + float3(1.70000004768371582f, 9.19999980926513672f, 4.09999990463256836f);
    uint sampleSeed_0 = seed_16 ^ 2654435769U;
    DiffPair_float_0 _S669 = { settings_1.Frequency_1, 0.0f };
    DiffPair_float_0 _S670 = { 0.00100000004749745f, 0.0f };
    DiffPair_float_0 _S671 = NoiseSecantMaxForward_0(_S669, _S670);
    float2 _S672 = (float2)0.0f;
    float result_1 = 0.0f;
    float s_diff_result_0 = 0.0f;
    int sampleIndex_0 = int(0);
    float2 warp_0 = _S668;
    float2 s_diff_warp_0 = _S672;
    for(;;)
    {
        if(sampleIndex_0 < _S667)
        {
        }
        else
        {
            break;
        }
        float3 position_2;
        float3 s_diff_position_0;
        uint sampleFractal_0;
        uint sampleSeed_1;
        if(domainWarp_0)
        {
            if(sampleIndex_0 == int(0))
            {
                position_2 = position_0;
                s_diff_position_0 = dpp_5.differential_0;
                sampleFractal_0 = seed_16;
            }
            else
            {
                if(sampleIndex_0 == int(1))
                {
                    position_2 = position_1;
                    s_diff_position_0 = dpp_5.differential_0;
                    sampleFractal_0 = sampleSeed_0;
                }
                else
                {
                    float scale_1 = settings_1.WarpStrength_1 / _S671.primal_0;
                    float _S673 = warp_0.x;
                    float _S674 = s_diff_warp_0.x;
                    float _S675 = warp_0.y;
                    float _S676 = s_diff_warp_0.y;
                    float3 _S677 = float3(_S673, _S675, (_S673 - _S675) * 0.5f);
                    float3 s_diff_position_1 = dpp_5.differential_0 + (float3(_S674, _S676, (_S674 - _S676) * 0.5f) * scale_1 + (0.0f - settings_1.WarpStrength_1 * _S671.differential_0) / (_S671.primal_0 * _S671.primal_0) * _S677);
                    position_2 = dpp_5.primal_0 + _S677 * scale_1;
                    s_diff_position_0 = s_diff_position_1;
                    sampleFractal_0 = seed_16;
                }
            }
            uint _S678 = sampleFractal_0;
            sampleFractal_0 = 0U;
            sampleSeed_1 = _S678;
        }
        else
        {
            sampleFractal_0 = fractal_1;
            position_2 = dpp_5.primal_0;
            s_diff_position_0 = dpp_5.differential_0;
            sampleSeed_1 = seed_16;
        }
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S679 = { position_2, s_diff_position_0 };
        DiffPair_float_0 _S680 = s_fwd_TextureNoise_FractalSum_0(_S679, basis_4, sampleFractal_0, sampleSeed_1, _S666, settings_1, footprint_1, derivativeFootprint_1);
        float2 warp_1;
        float2 s_diff_warp_1;
        if(sampleIndex_0 == int(0))
        {
            float _S681 = _S680.differential_0 * 2.0f;
            float _S682 = _S680.primal_0 * 2.0f - 1.0f;
            warp_1 = warp_0;
            warp_1[int(0)] = _S682;
            s_diff_warp_1 = s_diff_warp_0;
            s_diff_warp_1[int(0)] = _S681;
        }
        else
        {
            warp_1 = warp_0;
            s_diff_warp_1 = s_diff_warp_0;
        }
        if(sampleIndex_0 == int(1))
        {
            float _S683 = _S680.differential_0 * 2.0f;
            float _S684 = _S680.primal_0 * 2.0f - 1.0f;
            float2 _S685 = warp_1;
            _S685[int(1)] = _S684;
            float2 _S686 = s_diff_warp_1;
            _S686[int(1)] = _S683;
            warp_0 = _S685;
            s_diff_warp_0 = _S686;
        }
        else
        {
            warp_0 = warp_1;
            s_diff_warp_0 = s_diff_warp_1;
        }
        int sampleIndex_1 = sampleIndex_0 + int(1);
        result_1 = _S680.primal_0;
        s_diff_result_0 = _S680.differential_0;
        sampleIndex_0 = sampleIndex_1;
    }
    DiffPair_float_0 _S687 = { result_1, s_diff_result_0 };
    return _S687;
}

DiffPair_float_0 s_fwd_length_impl_0(DiffPair_vectorx3Cfloatx2C2x3E_0 dpx_19)
{
    float _S688 = dpx_19.primal_0[int(0)];
    float _S689 = dpx_19.differential_0[int(0)] * dpx_19.primal_0[int(0)];
    float _S690 = dpx_19.primal_0[int(1)];
    float _S691 = dpx_19.differential_0[int(1)] * dpx_19.primal_0[int(1)];
    DiffPair_float_0 _S692 = { _S688 * _S688 + _S690 * _S690, _S689 + _S689 + (_S691 + _S691) };
    DiffPair_float_0 _S693 = _d_sqrt_0(_S692);
    DiffPair_float_0 _S694 = { _S693.primal_0, _S693.differential_0 };
    return _S694;
}

DiffPair_float_0 s_fwd_ProceduralTexture_GeometricMask_0(ProceduralTexture_Parameters_0 params_0, DiffPair_vectorx3Cfloatx2C2x3E_0 dpuv_0)
{
    float2 _S695 = float2(NoiseSecantClamp_1(int2(params_0.RepeatX_0, params_0.RepeatY_0), (int2)int(1), (int2)int(128)));
    DiffPair_vectorx3Cfloatx2C2x3E_0 _S696 = { dpuv_0.primal_0 * _S695, dpuv_0.differential_0 * _S695 };
    DiffPair_vectorx3Cfloatx2C2x3E_0 _S697 = _d_frac_vector_0(_S696);
    float2 local_2 = _S697.primal_0 - 0.5f;
    DiffPair_float_0 _S698 = { params_0.PatternSize_0, 0.0f };
    DiffPair_float_0 _S699 = { 0.05000000074505806f, 0.0f };
    DiffPair_float_0 _S700 = { 0.94999998807907104f, 0.0f };
    DiffPair_float_0 _S701 = NoiseSecantClampForward_0(_S698, _S699, _S700);
    DiffPair_float_0 _S702 = { params_0.PatternSoftness_0, 0.0f };
    DiffPair_float_0 _S703 = { 0.00100000004749745f, 0.0f };
    DiffPair_float_0 _S704 = { 0.15000000596046448f, 0.0f };
    DiffPair_float_0 _S705 = NoiseSecantClampForward_0(_S702, _S703, _S704);
    float distance_0;
    float s_diff_distance_0;
    switch(params_0.Pattern_0)
    {
    case int(0):
        {
            DiffPair_float_0 _S706 = { local_2.x, _S697.differential_0.x };
            DiffPair_float_0 _S707 = NoiseSecantAbsForward_0(_S706);
            float _S708 = _S707.differential_0 - _S701.differential_0 * 0.5f;
            distance_0 = _S707.primal_0 - _S701.primal_0 * 0.5f;
            s_diff_distance_0 = _S708;
            break;
        }
    case int(1):
        {
            DiffPair_float_0 _S709 = { local_2.x, _S697.differential_0.x };
            DiffPair_float_0 _S710 = NoiseSecantAbsForward_0(_S709);
            DiffPair_float_0 _S711 = { local_2.y, _S697.differential_0.y };
            DiffPair_float_0 _S712 = NoiseSecantAbsForward_0(_S711);
            DiffPair_float_0 _S713 = { 0.5f - _S710.primal_0, 0.0f - _S710.differential_0 };
            DiffPair_float_0 _S714 = { 0.5f - _S712.primal_0, 0.0f - _S712.differential_0 };
            DiffPair_float_0 _S715 = NoiseSecantMinForward_0(_S713, _S714);
            float _S716 = _S715.differential_0 - _S701.differential_0 * 0.5f;
            distance_0 = _S715.primal_0 - _S701.primal_0 * 0.5f;
            s_diff_distance_0 = _S716;
            break;
        }
    case int(2):
        {
            DiffPair_vectorx3Cfloatx2C2x3E_0 _S717 = { local_2, _S697.differential_0 };
            DiffPair_float_0 _S718 = s_fwd_length_impl_0(_S717);
            float _S719 = _S718.differential_0 - _S701.differential_0 * 0.5f;
            distance_0 = _S718.primal_0 - _S701.primal_0 * 0.5f;
            s_diff_distance_0 = _S719;
            break;
        }
    case int(3):
        {
            DiffPair_float_0 _S720 = { local_2.x, _S697.differential_0.x };
            DiffPair_float_0 _S721 = NoiseSecantAbsForward_0(_S720);
            DiffPair_float_0 _S722 = { local_2.y, _S697.differential_0.y };
            DiffPair_float_0 _S723 = NoiseSecantAbsForward_0(_S722);
            float _S724 = _S721.primal_0 + _S723.primal_0 - _S701.primal_0 * 0.5f;
            DiffPair_float_0 _S725 = { 2.0f, 0.0f };
            DiffPair_float_0 _S726 = NoiseSecantSqrtForward_0(_S725);
            float _S727 = ((_S721.differential_0 + _S723.differential_0 - _S701.differential_0 * 0.5f) * _S726.primal_0 - _S724 * _S726.differential_0) / (_S726.primal_0 * _S726.primal_0);
            distance_0 = _S724 / _S726.primal_0;
            s_diff_distance_0 = _S727;
            break;
        }
    case int(4):
        {
            DiffPair_float_0 _S728 = { local_2.x, _S697.differential_0.x };
            DiffPair_float_0 _S729 = NoiseSecantAbsForward_0(_S728);
            DiffPair_float_0 _S730 = { local_2.y, _S697.differential_0.y };
            DiffPair_float_0 _S731 = NoiseSecantAbsForward_0(_S730);
            DiffPair_float_0 _S732 = { _S729.primal_0 * 0.86602538824081421f + _S731.primal_0 * 0.5f, _S729.differential_0 * 0.86602538824081421f + _S731.differential_0 * 0.5f };
            DiffPair_float_0 _S733 = { _S731.primal_0, _S731.differential_0 };
            DiffPair_float_0 _S734 = NoiseSecantMaxForward_0(_S732, _S733);
            float _S735 = _S734.differential_0 - _S701.differential_0 * 0.4330126941204071f;
            distance_0 = _S734.primal_0 - _S701.primal_0 * 0.4330126941204071f;
            s_diff_distance_0 = _S735;
            break;
        }
    case int(5):
        {
            float2 triangleLocal_0 = local_2 + float2(int2(int(-1), int(-1)));
            float _S736 = _S697.differential_0.x;
            DiffPair_float_0 _S737 = { triangleLocal_0.x, _S736 };
            DiffPair_float_0 _S738 = NoiseSecantAbsForward_0(_S737);
            float _S739 = triangleLocal_0.y;
            float _S740 = _S697.differential_0.y;
            float _S741 = _S740 * 0.5f;
            float _S742 = - _S740;
            DiffPair_float_0 _S743 = { _S738.primal_0 * 0.86602538824081421f + _S739 * 0.5f, _S738.differential_0 * 0.86602538824081421f + _S741 };
            DiffPair_float_0 _S744 = { - _S739, _S742 };
            DiffPair_float_0 _S745 = NoiseSecantMaxForward_0(_S743, _S744);
            float _S746 = _S701.primal_0 * 0.25f;
            float _S747 = _S701.differential_0 * 0.25f;
            DiffPair_float_0 _S748 = { 1.0f, 0.0f };
            DiffPair_float_0 _S749 = { _S745.primal_0 - _S746, _S745.differential_0 - _S747 };
            DiffPair_float_0 _S750 = NoiseSecantMinForward_0(_S748, _S749);
            float2 triangleLocal_1 = local_2 + float2(int2(int(0), int(-1)));
            DiffPair_float_0 _S751 = { triangleLocal_1.x, _S736 };
            DiffPair_float_0 _S752 = NoiseSecantAbsForward_0(_S751);
            float _S753 = triangleLocal_1.y;
            DiffPair_float_0 _S754 = { _S752.primal_0 * 0.86602538824081421f + _S753 * 0.5f, _S752.differential_0 * 0.86602538824081421f + _S741 };
            DiffPair_float_0 _S755 = { - _S753, _S742 };
            DiffPair_float_0 _S756 = NoiseSecantMaxForward_0(_S754, _S755);
            DiffPair_float_0 _S757 = { _S750.primal_0, _S750.differential_0 };
            DiffPair_float_0 _S758 = { _S756.primal_0 - _S746, _S756.differential_0 - _S747 };
            DiffPair_float_0 _S759 = NoiseSecantMinForward_0(_S757, _S758);
            float2 triangleLocal_2 = local_2 + float2(int2(int(1), int(-1)));
            DiffPair_float_0 _S760 = { triangleLocal_2.x, _S736 };
            DiffPair_float_0 _S761 = NoiseSecantAbsForward_0(_S760);
            float _S762 = triangleLocal_2.y;
            DiffPair_float_0 _S763 = { _S761.primal_0 * 0.86602538824081421f + _S762 * 0.5f, _S761.differential_0 * 0.86602538824081421f + _S741 };
            DiffPair_float_0 _S764 = { - _S762, _S742 };
            DiffPair_float_0 _S765 = NoiseSecantMaxForward_0(_S763, _S764);
            DiffPair_float_0 _S766 = { _S759.primal_0, _S759.differential_0 };
            DiffPair_float_0 _S767 = { _S765.primal_0 - _S746, _S765.differential_0 - _S747 };
            DiffPair_float_0 _S768 = NoiseSecantMinForward_0(_S766, _S767);
            float2 triangleLocal_3 = local_2 + float2(int2(int(-1), int(0)));
            DiffPair_float_0 _S769 = { triangleLocal_3.x, _S736 };
            DiffPair_float_0 _S770 = NoiseSecantAbsForward_0(_S769);
            float _S771 = triangleLocal_3.y;
            DiffPair_float_0 _S772 = { _S770.primal_0 * 0.86602538824081421f + _S771 * 0.5f, _S770.differential_0 * 0.86602538824081421f + _S741 };
            DiffPair_float_0 _S773 = { - _S771, _S742 };
            DiffPair_float_0 _S774 = NoiseSecantMaxForward_0(_S772, _S773);
            DiffPair_float_0 _S775 = { _S768.primal_0, _S768.differential_0 };
            DiffPair_float_0 _S776 = { _S774.primal_0 - _S746, _S774.differential_0 - _S747 };
            DiffPair_float_0 _S777 = NoiseSecantMinForward_0(_S775, _S776);
            DiffPair_float_0 _S778 = { local_2.x, _S736 };
            DiffPair_float_0 _S779 = NoiseSecantAbsForward_0(_S778);
            float _S780 = local_2.y;
            DiffPair_float_0 _S781 = { _S779.primal_0 * 0.86602538824081421f + _S780 * 0.5f, _S779.differential_0 * 0.86602538824081421f + _S741 };
            DiffPair_float_0 _S782 = { - _S780, _S742 };
            DiffPair_float_0 _S783 = NoiseSecantMaxForward_0(_S781, _S782);
            DiffPair_float_0 _S784 = { _S777.primal_0, _S777.differential_0 };
            DiffPair_float_0 _S785 = { _S783.primal_0 - _S746, _S783.differential_0 - _S747 };
            DiffPair_float_0 _S786 = NoiseSecantMinForward_0(_S784, _S785);
            float2 triangleLocal_4 = local_2 + float2(int2(int(1), int(0)));
            DiffPair_float_0 _S787 = { triangleLocal_4.x, _S736 };
            DiffPair_float_0 _S788 = NoiseSecantAbsForward_0(_S787);
            float _S789 = triangleLocal_4.y;
            DiffPair_float_0 _S790 = { _S788.primal_0 * 0.86602538824081421f + _S789 * 0.5f, _S788.differential_0 * 0.86602538824081421f + _S741 };
            DiffPair_float_0 _S791 = { - _S789, _S742 };
            DiffPair_float_0 _S792 = NoiseSecantMaxForward_0(_S790, _S791);
            DiffPair_float_0 _S793 = { _S786.primal_0, _S786.differential_0 };
            DiffPair_float_0 _S794 = { _S792.primal_0 - _S746, _S792.differential_0 - _S747 };
            DiffPair_float_0 _S795 = NoiseSecantMinForward_0(_S793, _S794);
            float2 triangleLocal_5 = local_2 + float2(int2(int(-1), int(1)));
            DiffPair_float_0 _S796 = { triangleLocal_5.x, _S736 };
            DiffPair_float_0 _S797 = NoiseSecantAbsForward_0(_S796);
            float _S798 = triangleLocal_5.y;
            DiffPair_float_0 _S799 = { _S797.primal_0 * 0.86602538824081421f + _S798 * 0.5f, _S797.differential_0 * 0.86602538824081421f + _S741 };
            DiffPair_float_0 _S800 = { - _S798, _S742 };
            DiffPair_float_0 _S801 = NoiseSecantMaxForward_0(_S799, _S800);
            DiffPair_float_0 _S802 = { _S795.primal_0, _S795.differential_0 };
            DiffPair_float_0 _S803 = { _S801.primal_0 - _S746, _S801.differential_0 - _S747 };
            DiffPair_float_0 _S804 = NoiseSecantMinForward_0(_S802, _S803);
            float2 triangleLocal_6 = local_2 + float2(int2(int(0), int(1)));
            DiffPair_float_0 _S805 = { triangleLocal_6.x, _S736 };
            DiffPair_float_0 _S806 = NoiseSecantAbsForward_0(_S805);
            float _S807 = triangleLocal_6.y;
            DiffPair_float_0 _S808 = { _S806.primal_0 * 0.86602538824081421f + _S807 * 0.5f, _S806.differential_0 * 0.86602538824081421f + _S741 };
            DiffPair_float_0 _S809 = { - _S807, _S742 };
            DiffPair_float_0 _S810 = NoiseSecantMaxForward_0(_S808, _S809);
            DiffPair_float_0 _S811 = { _S804.primal_0, _S804.differential_0 };
            DiffPair_float_0 _S812 = { _S810.primal_0 - _S746, _S810.differential_0 - _S747 };
            DiffPair_float_0 _S813 = NoiseSecantMinForward_0(_S811, _S812);
            float2 triangleLocal_7 = local_2 + float2(int2(int(1), int(1)));
            DiffPair_float_0 _S814 = { triangleLocal_7.x, _S736 };
            DiffPair_float_0 _S815 = NoiseSecantAbsForward_0(_S814);
            float _S816 = triangleLocal_7.y;
            DiffPair_float_0 _S817 = { _S815.primal_0 * 0.86602538824081421f + _S816 * 0.5f, _S815.differential_0 * 0.86602538824081421f + _S741 };
            DiffPair_float_0 _S818 = { - _S816, _S742 };
            DiffPair_float_0 _S819 = NoiseSecantMaxForward_0(_S817, _S818);
            DiffPair_float_0 _S820 = { _S813.primal_0, _S813.differential_0 };
            DiffPair_float_0 _S821 = { _S819.primal_0 - _S746, _S819.differential_0 - _S747 };
            DiffPair_float_0 _S822 = NoiseSecantMinForward_0(_S820, _S821);
            distance_0 = _S822.primal_0;
            s_diff_distance_0 = _S822.differential_0;
            break;
        }
    default:
        {
            DiffPair_float_0 _S823 = { 0.0f, 0.0f };
            return _S823;
        }
    }
    DiffPair_float_0 _S824 = { - _S705.primal_0 * 0.5f, - _S705.differential_0 * 0.5f };
    DiffPair_float_0 _S825 = { _S705.primal_0 * 0.5f, _S705.differential_0 * 0.5f };
    DiffPair_float_0 _S826 = { distance_0, s_diff_distance_0 };
    DiffPair_float_0 _S827 = NoiseSecantSmoothForward_0(_S824, _S825, _S826);
    DiffPair_float_0 _S828 = { 1.0f - _S827.primal_0, 0.0f - _S827.differential_0 };
    return _S828;
}

DiffPair_float_0 s_fwd_ProceduralTexture_Scalar_0(ProceduralTexture_Parameters_0 params_1, DiffPair_vectorx3Cfloatx2C2x3E_0 dpuv_1, float derivativeFootprint_2)
{
    float3 p_0 = float3(dpuv_1.primal_0, 0.0f);
    float3 s_diff_p_0 = float3(dpuv_1.differential_0, 0.0f);
    float2 _S829 = float2((int2)int(0));
    bool _S830;
    if((params_1.Kind_0) == 4U)
    {
        _S830 = true;
    }
    else
    {
        _S830 = (params_1.Kind_0) == 6U;
    }
    if(_S830)
    {
        _S830 = true;
    }
    else
    {
        _S830 = (params_1.Kind_0) == 11U;
    }
    int noiseCount_0;
    if(_S830)
    {
        noiseCount_0 = int(0);
    }
    else
    {
        noiseCount_0 = int(1);
    }
    bool _S831 = (params_1.Kind_0) == 3U;
    if(_S831)
    {
        _S830 = true;
    }
    else
    {
        _S830 = (params_1.Kind_0) == 7U;
    }
    if(_S830)
    {
        _S830 = true;
    }
    else
    {
        _S830 = (params_1.Kind_0) == 8U;
    }
    if(_S830)
    {
        noiseCount_0 = int(2);
    }
    float positionScale_0;
    TextureNoise_NoiseSettings_0 _S832 = TextureNoise_NoiseSettings_x24init_0(params_1.Frequency_0, params_1.Octaves_0, params_1.Lacunarity_0, params_1.Gain_0, params_1.WarpStrength_0, params_1.RidgeOffset_0, params_1.Tileable_0, params_1.Direction_0, params_1.Anisotropy_0, params_1.KernelFrequency_0, params_1.Phase_0);
    bool _S833 = (params_1.Kind_0) == 7U;
    float3 position_3 = p_0 * 4.0f;
    float3 _S834 = s_diff_p_0 * 4.0f;
    float time_0 = params_1.Time_0 * 0.15000000596046448f;
    bool _S835 = (params_1.Kind_0) == 8U;
    float3 _S836 = float3(time_0, time_0 * 0.60000002384185791f, time_0 * 0.30000001192092896f);
    float _S837 = - time_0;
    float3 _S838 = float3(_S837 * 0.69999998807907104f, time_0 * 0.40000000596046448f, _S837 * 0.20000000298023224f);
    uint seed_17 = (params_1.Seed_0) ^ 2135587861U;
    uint seed_18 = (params_1.Seed_0) ^ 5369127U;
    float2 _S839 = (float2)0.0f;
    int sampleIndex_2 = int(0);
    float2 noiseValues_0 = _S829;
    float2 s_diff_noiseValues_0 = _S839;
    for(;;)
    {
        if(sampleIndex_2 < noiseCount_0)
        {
        }
        else
        {
            break;
        }
        uint basis_5;
        uint fractal_2;
        uint seed_19;
        float3 position_4;
        float3 s_diff_position_2;
        if(_S831)
        {
            if(sampleIndex_2 == int(0))
            {
                basis_5 = 2U;
                fractal_2 = 0U;
                positionScale_0 = 1.0f;
                position_4 = p_0;
                s_diff_position_2 = s_diff_p_0;
            }
            else
            {
                basis_5 = params_1.BasisType_0;
                fractal_2 = params_1.Fractal_0;
                positionScale_0 = 4.0f;
                position_4 = position_3;
                s_diff_position_2 = _S834;
            }
            seed_19 = params_1.Seed_0;
        }
        else
        {
            if(_S833)
            {
                bool _S840 = sampleIndex_2 == int(0);
                if(_S840)
                {
                    basis_5 = 0U;
                }
                else
                {
                    basis_5 = 1U;
                }
                if(_S840)
                {
                    position_4 = _S836;
                }
                else
                {
                    position_4 = _S838;
                }
                float3 position_5 = p_0 + position_4;
                if(sampleIndex_2 == int(1))
                {
                    fractal_2 = seed_18;
                }
                else
                {
                    fractal_2 = params_1.Seed_0;
                }
                uint _S841 = basis_5;
                uint _S842 = fractal_2;
                basis_5 = params_1.BasisType_0;
                fractal_2 = _S841;
                position_4 = position_5;
                seed_19 = _S842;
            }
            else
            {
                if(_S835)
                {
                    if(sampleIndex_2 == int(1))
                    {
                        basis_5 = 2U;
                        fractal_2 = seed_17;
                    }
                    else
                    {
                        basis_5 = params_1.BasisType_0;
                        fractal_2 = params_1.Seed_0;
                    }
                    uint _S843 = fractal_2;
                    fractal_2 = 0U;
                    seed_19 = _S843;
                }
                else
                {
                    basis_5 = params_1.BasisType_0;
                    fractal_2 = params_1.Fractal_0;
                    seed_19 = params_1.Seed_0;
                }
                position_4 = p_0;
            }
            positionScale_0 = 1.0f;
            s_diff_position_2 = s_diff_p_0;
        }
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S844 = { position_4, s_diff_position_2 };
        DiffPair_float_0 _S845 = s_fwd_TextureNoise_Noise_0(_S844, basis_5, fractal_2, seed_19, _S832, 0.0f, derivativeFootprint_2 * positionScale_0);
        noiseValues_0[sampleIndex_2] = _S845.primal_0;
        s_diff_noiseValues_0[sampleIndex_2] = _S845.differential_0;
        sampleIndex_2 = sampleIndex_2 + int(1);
    }
    float s_diff_value_4;
    switch(params_1.Kind_0)
    {
    case 11U:
        {
            DiffPair_vectorx3Cfloatx2C2x3E_0 _S846 = { dpuv_1.primal_0, dpuv_1.differential_0 };
            DiffPair_float_0 _S847 = s_fwd_ProceduralTexture_GeometricMask_0(params_1, _S846);
            positionScale_0 = _S847.primal_0;
            s_diff_value_4 = _S847.differential_0;
            break;
        }
    case 1U:
        {
            float _S848 = floor(params_1.RingCount_0 + 0.5f);
            DiffPair_float_0 _S849 = { (dpuv_1.primal_0.x * _S848 + noiseValues_0.x * params_1.Turbulence_0) * 2.0f * 3.14159274101257324f, (dpuv_1.differential_0.x * _S848 + s_diff_noiseValues_0.x * params_1.Turbulence_0) * 2.0f * 3.14159274101257324f };
            DiffPair_float_0 _S850 = NoiseSecantSinForward_0(_S849);
            DiffPair_float_0 _S851 = { 0.5f + 0.5f * _S850.primal_0, _S850.differential_0 * 0.5f };
            DiffPair_float_0 _S852 = { 0.60000002384185791f, 0.0f };
            DiffPair_float_0 _S853 = NoiseSecantPowForward_0(_S851, _S852);
            positionScale_0 = _S853.primal_0;
            s_diff_value_4 = _S853.differential_0;
            break;
        }
    case 2U:
        {
            DiffPair_vectorx3Cfloatx2C2x3E_0 _S854 = { dpuv_1.primal_0 - 0.5f, dpuv_1.differential_0 };
            DiffPair_float_0 _S855 = s_fwd_length_impl_0(_S854);
            DiffPair_float_0 _S856 = { _S855.primal_0 * params_1.RingCount_0 * 2.0f + noiseValues_0.x * params_1.Turbulence_0 * 0.5f, _S855.differential_0 * params_1.RingCount_0 * 2.0f + s_diff_noiseValues_0.x * params_1.Turbulence_0 * 0.5f };
            DiffPair_float_0 _S857 = _d_frac_0(_S856);
            DiffPair_float_0 _S858 = { 0.0f, 0.0f };
            DiffPair_float_0 _S859 = { 0.80000001192092896f, 0.0f };
            DiffPair_float_0 _S860 = { _S857.primal_0, _S857.differential_0 };
            DiffPair_float_0 _S861 = NoiseSecantSmoothForward_0(_S858, _S859, _S860);
            DiffPair_float_0 _S862 = { 0.85000002384185791f, 0.0f };
            DiffPair_float_0 _S863 = { 1.0f, 0.0f };
            DiffPair_float_0 _S864 = NoiseSecantSmoothForward_0(_S862, _S863, _S860);
            float _S865 = 1.0f - _S864.primal_0;
            float _S866 = _S861.differential_0 * _S865 + (0.0f - _S864.differential_0) * _S861.primal_0;
            positionScale_0 = _S861.primal_0 * _S865;
            s_diff_value_4 = _S866;
            break;
        }
    case 3U:
        {
            DiffPair_float_0 _S867 = { noiseValues_0.x * 0.60000002384185791f + noiseValues_0.y * 0.40000000596046448f, s_diff_noiseValues_0.x * 0.60000002384185791f + s_diff_noiseValues_0.y * 0.40000000596046448f };
            DiffPair_float_0 _S868 = NoiseSecantSaturateForward_0(_S867);
            if((_S868.primal_0) > 0.62000000476837158f)
            {
                positionScale_0 = 1.0f;
                s_diff_value_4 = 0.0f;
            }
            else
            {
                if((_S868.primal_0) < 0.30000001192092896f)
                {
                    positionScale_0 = 0.0f;
                    s_diff_value_4 = 0.0f;
                }
                else
                {
                    positionScale_0 = _S868.primal_0;
                    s_diff_value_4 = _S868.differential_0;
                }
            }
            break;
        }
    case 4U:
        {
            bool _S869 = (params_1.Tileable_0) != 0U;
            int period_15;
            if(_S869)
            {
                period_15 = NoiseSecantMax_0(int(1), int(floor(params_1.Frequency_0 + 0.5f)));
            }
            else
            {
                period_15 = int(0);
            }
            if(_S869)
            {
                positionScale_0 = float(period_15);
            }
            else
            {
                positionScale_0 = params_1.Frequency_0;
            }
            DiffPair_vectorx3Cfloatx2C3x3E_0 _S870 = { p_0 * positionScale_0, s_diff_p_0 * positionScale_0 };
            DiffPair_vectorx3Cfloatx2C2x3E_0 _S871 = s_fwd_TextureNoise_Worley_0(_S870, params_1.Seed_0, period_15);
            DiffPair_float_0 _S872 = { (_S871.primal_0.y - _S871.primal_0.x) * 3.0f, (_S871.differential_0.y - _S871.differential_0.x) * 3.0f };
            DiffPair_float_0 _S873 = NoiseSecantSaturateForward_0(_S872);
            positionScale_0 = _S873.primal_0;
            s_diff_value_4 = _S873.differential_0;
            break;
        }
    case 5U:
        {
            float2 _S874 = float2(int2(params_1.BricksX_0, params_1.BricksY_0));
            float2 brick_0 = dpuv_1.primal_0 * _S874;
            float2 _S875 = dpuv_1.differential_0 * _S874;
            float _S876 = brick_0.y;
            int row_0 = int(floor(_S876));
            float shifted_0 = brick_0.x + float(row_0 & int(1)) * 0.5f;
            DiffPair_float_0 _S877 = { shifted_0, _S875.x };
            DiffPair_float_0 _S878 = _d_frac_0(_S877);
            DiffPair_float_0 _S879 = { _S876, _S875.y };
            DiffPair_float_0 _S880 = _d_frac_0(_S879);
            DiffPair_float_0 _S881 = { _S878.primal_0, _S878.differential_0 };
            DiffPair_float_0 _S882 = { 1.0f - _S878.primal_0, 0.0f - _S878.differential_0 };
            DiffPair_float_0 _S883 = NoiseSecantMinForward_0(_S881, _S882);
            DiffPair_float_0 _S884 = { 0.0f, 0.0f };
            DiffPair_float_0 _S885 = { params_1.Mortar_0 * float(params_1.BricksX_0) * 0.5f, 0.0f };
            DiffPair_float_0 _S886 = { _S883.primal_0, _S883.differential_0 };
            DiffPair_float_0 _S887 = NoiseSecantSmoothForward_0(_S884, _S885, _S886);
            DiffPair_float_0 _S888 = { _S880.primal_0, _S880.differential_0 };
            DiffPair_float_0 _S889 = { 1.0f - _S880.primal_0, 0.0f - _S880.differential_0 };
            DiffPair_float_0 _S890 = NoiseSecantMinForward_0(_S888, _S889);
            DiffPair_float_0 _S891 = { params_1.Mortar_0 * float(params_1.BricksY_0) * 0.5f, 0.0f };
            DiffPair_float_0 _S892 = { _S890.primal_0, _S890.differential_0 };
            DiffPair_float_0 _S893 = NoiseSecantSmoothForward_0(_S884, _S891, _S892);
            DiffPair_float_0 _S894 = { _S887.primal_0, _S887.differential_0 };
            DiffPair_float_0 _S895 = { _S893.primal_0, _S893.differential_0 };
            DiffPair_float_0 _S896 = NoiseSecantMinForward_0(_S894, _S895);
            int _S897 = TextureNoise_Wrap_0(int(floor(shifted_0)), NoiseSecantMax_0(params_1.BricksX_0, int(1)));
            int _S898 = TextureNoise_Wrap_0(row_0, NoiseSecantMax_0(params_1.BricksY_0, int(1)));
            float _S899 = 0.60000002384185791f + 0.40000000596046448f * TextureNoise_Unit_0(TextureNoise_Hash3_0(int3(_S897, _S898, int(0)), params_1.Seed_0));
            float _S900 = _S896.primal_0 * _S899;
            float _S901 = 0.85000002384185791f + 0.15000000596046448f * noiseValues_0.x;
            float _S902 = _S896.differential_0 * _S899 * _S901 + s_diff_noiseValues_0.x * 0.15000000596046448f * _S900;
            positionScale_0 = _S900 * _S901;
            s_diff_value_4 = _S902;
            break;
        }
    case 6U:
        {
            float _S903 = float(params_1.BricksX_0);
            if(((int(floor(dpuv_1.primal_0.x * _S903)) + int(floor(dpuv_1.primal_0.y * _S903))) & int(1)) != int(0))
            {
                noiseCount_0 = int(1);
            }
            else
            {
                noiseCount_0 = int(0);
            }
            positionScale_0 = float(noiseCount_0);
            s_diff_value_4 = 0.0f;
            break;
        }
    case 7U:
        {
            DiffPair_float_0 _S904 = { noiseValues_0.x, s_diff_noiseValues_0.x };
            DiffPair_float_0 _S905 = { noiseValues_0.y, s_diff_noiseValues_0.y };
            DiffPair_float_0 _S906 = { params_1.Choppiness_0, 0.0f };
            DiffPair_float_0 _S907 = _d_lerp_0(_S904, _S905, _S906);
            if((params_1.Choppiness_0) < 0.0f)
            {
                _S830 = true;
            }
            else
            {
                _S830 = (params_1.Choppiness_0) > 1.0f;
            }
            DiffPair_float_0 _S908 = { _S907.primal_0, _S907.differential_0 };
            DiffPair_float_0 _S909 = NoiseSaturateRangeForward_0(_S908, _S830);
            positionScale_0 = _S909.primal_0;
            s_diff_value_4 = _S909.differential_0;
            break;
        }
    case 8U:
        {
            float _S910 = 1.0f - params_1.Coverage_0;
            float _S911 = params_1.CloudSoftness_0 * 0.5f;
            DiffPair_float_0 _S912 = { _S910 - _S911, 0.0f };
            DiffPair_float_0 _S913 = { _S910 + _S911, 0.0f };
            DiffPair_float_0 _S914 = { noiseValues_0.x * 0.64999997615814209f + (1.0f - noiseValues_0.y) * 0.34999999403953552f, s_diff_noiseValues_0.x * 0.64999997615814209f + (0.0f - s_diff_noiseValues_0.y) * 0.34999999403953552f };
            DiffPair_float_0 _S915 = NoiseSecantSmoothForward_0(_S912, _S913, _S914);
            positionScale_0 = _S915.primal_0;
            s_diff_value_4 = _S915.differential_0;
            break;
        }
    default:
        {
            float _S916 = s_diff_noiseValues_0.x;
            positionScale_0 = noiseValues_0.x;
            s_diff_value_4 = _S916;
            break;
        }
    }
    DiffPair_float_0 _S917 = { params_1.Contrast_0, 0.0f };
    DiffPair_float_0 _S918 = { params_1.Bias_0, 0.0f };
    DiffPair_float_0 _S919 = { (positionScale_0 - 0.5f) * params_1.Contrast_0 + 0.5f + params_1.Bias_0, s_diff_value_4 * params_1.Contrast_0 };
    DiffPair_float_0 _S920 = NoiseSaturateRangeForward_0(_S919, (0.5f * NoiseSecantAbsForward_0(_S917).primal_0 + NoiseSecantAbsForward_0(_S918).primal_0) > 0.5f);
    DiffPair_float_0 _S921 = { _S920.primal_0, _S920.differential_0 };
    return _S921;
}

float3 ProceduralTextureValueGradient_0(ProceduralTexture_Parameters_0 params_2, float2 uv_0, float2 footprint_2)
{
    float3 result_2 = float3((int3)int(0));
    int axis_0 = int(0);
    [loop]
    for(;;)
    {
        if(axis_0 < int(2))
        {
        }
        else
        {
            break;
        }
        bool _S922 = axis_0 == int(0);
        float2 direction_0;
        if(_S922)
        {
            direction_0 = float2(1.0f, 0.0f);
        }
        else
        {
            direction_0 = float2(0.0f, 1.0f);
        }
        float halfStep_0;
        if(_S922)
        {
            halfStep_0 = footprint_2.x;
        }
        else
        {
            halfStep_0 = footprint_2.y;
        }
        NoiseSecantHalfStep_0 = halfStep_0;
        DiffPair_vectorx3Cfloatx2C2x3E_0 _S923 = { uv_0, direction_0 };
        DiffPair_float_0 evaluated_0 = s_fwd_ProceduralTexture_Scalar_0(params_2, _S923, halfStep_0);
        result_2[int(0)] = evaluated_0.primal_0;
        result_2[int(1) + axis_0] = evaluated_0.differential_0;
        axis_0 = axis_0 + int(1);
    }
    return result_2;
}

} // namespace ProceduralTextureGradientGenerated

namespace ProceduralTexture
{
float3 ValueGradient(Parameters params, float2 uv, float2 footprint)
{
    ProceduralTextureGradientGenerated::ProceduralTexture_Parameters_0 converted;
    converted.Width_0 = params.Width;
    converted.Height_0 = params.Height;
    converted.Kind_0 = params.Kind;
    converted.Output_0 = params.Output;
    converted.BasisType_0 = params.BasisType;
    converted.Fractal_0 = params.Fractal;
    converted.Seed_0 = params.Seed;
    converted.Tileable_0 = params.Tileable;
    converted.Frequency_0 = params.Frequency;
    converted.Octaves_0 = params.Octaves;
    converted.Lacunarity_0 = params.Lacunarity;
    converted.Gain_0 = params.Gain;
    converted.WarpStrength_0 = params.WarpStrength;
    converted.RidgeOffset_0 = params.RidgeOffset;
    converted.Contrast_0 = params.Contrast;
    converted.Bias_0 = params.Bias;
    converted.ColorA_0 = params.ColorA;
    converted.ColorB_0 = params.ColorB;
    converted.ColorC_0 = params.ColorC;
    converted.Turbulence_0 = params.Turbulence;
    converted.RingCount_0 = params.RingCount;
    converted.Mortar_0 = params.Mortar;
    converted.Time_0 = params.Time;
    converted.BricksX_0 = params.BricksX;
    converted.BricksY_0 = params.BricksY;
    converted.Pattern_0 = params.Pattern;
    converted.RepeatX_0 = params.RepeatX;
    converted.RepeatY_0 = params.RepeatY;
    converted.PatternSize_0 = params.PatternSize;
    converted.PatternSoftness_0 = params.PatternSoftness;
    converted.NormalStrength_0 = params.NormalStrength;
    converted.Choppiness_0 = params.Choppiness;
    converted.Coverage_0 = params.Coverage;
    converted.CloudSoftness_0 = params.CloudSoftness;
    converted.Padding_0 = params.Padding;
    converted.PreviewSize_0 = params.PreviewSize;
    converted.Tiles_0 = params.Tiles;
    converted.Padding1_0 = params.Padding1;
    converted.Padding2_0 = params.Padding2;
    converted.Direction_0 = params.Direction;
    converted.Anisotropy_0 = params.Anisotropy;
    converted.KernelFrequency_0 = params.KernelFrequency;
    converted.Phase_0 = params.Phase;
    return ProceduralTextureGradientGenerated::ProceduralTextureValueGradient_0(converted, uv, footprint);
}
} // namespace ProceduralTexture

#endif
