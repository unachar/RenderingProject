// 生成ファイル。編集しないこと（tools/generate_procedural_gradient.ps1 が
// shader/slang/ProceduralTextureGradient.slang から Slang の自動微分で作る）。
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




uint TextureNoise_Hash_0(uint value_0)
{
    uint _S1 = (value_0 ^ (value_0 >> 16U)) * 2146121005U;
    uint _S2 = (_S1 ^ (_S1 >> 15U)) * 2221713035U;
    return _S2 ^ (_S2 >> 16U);
}

int TextureNoise_Wrap_0(int value_1, int period_0)
{
    if(period_0 <= int(0))
    {
        return value_1;
    }
    if(uint(value_1) < uint(period_0))
    {
        return value_1;
    }
    int remainder_0 = value_1 % period_0;
    int _S3;
    if(remainder_0 < int(0))
    {
        _S3 = remainder_0 + period_0;
    }
    else
    {
        _S3 = remainder_0;
    }
    return _S3;
}

int3 TextureNoise_WrapCell_0(int3 cell_0, int period_1)
{
    int _S4 = TextureNoise_Wrap_0(cell_0.x, period_1);
    int _S5 = TextureNoise_Wrap_0(cell_0.y, period_1);
    int _S6 = TextureNoise_Wrap_0(cell_0.z, period_1);
    return int3(_S4, _S5, _S6);
}

uint TextureNoise_Hash3_0(int3 cell_1, uint seed_0)
{
    return TextureNoise_Hash_0((uint(cell_1.x) * 2376512323U) ^ (TextureNoise_Hash_0((uint(cell_1.y) * 3625334849U) ^ (TextureNoise_Hash_0((uint(cell_1.z) * 3407524639U) ^ seed_0)))));
}

float TextureNoise_Unit_0(uint h_0)
{
    return float(h_0 >> 8U) / 1.6777216e+07f;
}

float TextureNoise_GradientDot_0(uint h_1, float3 p_0)
{
    switch(h_1 % 12U)
    {
    case 0U:
        {
            return p_0.x + p_0.y;
        }
    case 1U:
        {
            return - p_0.x + p_0.y;
        }
    case 2U:
        {
            return p_0.x - p_0.y;
        }
    case 3U:
        {
            return - p_0.x - p_0.y;
        }
    case 4U:
        {
            return p_0.x + p_0.z;
        }
    case 5U:
        {
            return - p_0.x + p_0.z;
        }
    case 6U:
        {
            return p_0.x - p_0.z;
        }
    case 7U:
        {
            return - p_0.x - p_0.z;
        }
    case 8U:
        {
            return p_0.y + p_0.z;
        }
    case 9U:
        {
            return - p_0.y + p_0.z;
        }
    case 10U:
        {
            return p_0.y - p_0.z;
        }
    default:
        {
            return - p_0.y - p_0.z;
        }
    }
}

float TextureNoise_LatticeCorner_0(uint basis_0, uint hash_0, float3 offset_0)
{
    float _S7;
    if(basis_0 == 1U)
    {
        _S7 = TextureNoise_Unit_0(hash_0) * 2.0f - 1.0f;
    }
    else
    {
        _S7 = TextureNoise_GradientDot_0(hash_0, offset_0);
    }
    return _S7;
}

float3 TextureNoise_LatticeFade_0(float3 local_0)
{
    return local_0 * local_0 * local_0 * (local_0 * (local_0 * 6.0f - 15.0f) + 10.0f);
}

struct DiffPair_float_0
{
    float primal_0;
    float differential_0;
};

void _d_lerp_0(inout DiffPair_float_0 dpx_0, inout DiffPair_float_0 dpy_0, inout DiffPair_float_0 dps_0, float dOut_0)
{
    float _S8 = (1.0f - dps_0.primal_0) * dOut_0;
    dpx_0.primal_0 = dpx_0.primal_0;
    dpx_0.differential_0 = _S8;
    DiffPair_float_0 _S9 = dpy_0;
    float _S10 = dps_0.primal_0 * dOut_0;
    dpy_0.primal_0 = dpy_0.primal_0;
    dpy_0.differential_0 = _S10;
    float _S11 = (_S9.primal_0 - dpx_0.primal_0) * dOut_0;
    dps_0.primal_0 = _S9.primal_0;
    dps_0.differential_0 = _S11;
    return;
}

DiffPair_float_0 _d_lerp_1(DiffPair_float_0 dpx_1, DiffPair_float_0 dpy_1, DiffPair_float_0 dps_1)
{
    DiffPair_float_0 _S12 = { lerp(dpx_1.primal_0, dpy_1.primal_0, dps_1.primal_0), (1.0f - dps_1.primal_0) * dpx_1.differential_0 + dps_1.primal_0 * dpy_1.differential_0 + (dpy_1.primal_0 - dpx_1.primal_0) * dps_1.differential_0 };
    return _S12;
}

float TextureNoise_LatticeBilinear_0(float4 corners_0, float2 fade_0)
{
    float _S13 = fade_0.x;
    return lerp(lerp(corners_0.x, corners_0.y, _S13), lerp(corners_0.z, corners_0.w, _S13), fade_0.y);
}

float LatticeNoiseXY_0(uint basis_1, float2 position_0, uint4 hashes_0)
{
    float4 corners_1;
    float3 _S14 = float3(position_0, 0.0f);
    corners_1[int(0)] = TextureNoise_LatticeCorner_0(basis_1, hashes_0[int(0)], _S14);
    corners_1[int(1)] = TextureNoise_LatticeCorner_0(basis_1, hashes_0[int(1)], float3(position_0 - float2(1.0f, 0.0f), 0.0f));
    corners_1[int(2)] = TextureNoise_LatticeCorner_0(basis_1, hashes_0[int(2)], float3(position_0 - float2(0.0f, 1.0f), 0.0f));
    corners_1[int(3)] = TextureNoise_LatticeCorner_0(basis_1, hashes_0[int(3)], float3(position_0 - float2(1.0f, 1.0f), 0.0f));
    return TextureNoise_LatticeBilinear_0(corners_1, TextureNoise_LatticeFade_0(_S14).xy);
}

float NoiseSecantFractionBelow_0(float x_0, float halfRange_0, float edge_0)
{
    if(halfRange_0 > 0.0f)
    {
        return saturate((edge_0 - (x_0 - halfRange_0)) / (2.0f * halfRange_0));
    }
    float _S15;
    if(x_0 < edge_0)
    {
        _S15 = 1.0f;
    }
    else
    {
        if(x_0 > edge_0)
        {
            _S15 = 0.0f;
        }
        else
        {
            _S15 = 0.5f;
        }
    }
    return _S15;
}

float2 LatticeSecantClip_0(float value_2, float2 derivative_0, float2 footprint_0, float low_0, float high_0)
{
    float2 _S16 = abs(derivative_0) * footprint_0;
    float2 slope_0;
    slope_0[int(0)] = (NoiseSecantFractionBelow_0(value_2, _S16[int(0)], high_0) - NoiseSecantFractionBelow_0(value_2, _S16[int(0)], low_0)) * derivative_0[int(0)];
    slope_0[int(1)] = (NoiseSecantFractionBelow_0(value_2, _S16[int(1)], high_0) - NoiseSecantFractionBelow_0(value_2, _S16[int(1)], low_0)) * derivative_0[int(1)];
    return slope_0;
}

DiffPair_float_0 _d_cos_0(DiffPair_float_0 dpx_2)
{
    DiffPair_float_0 _S17 = { cos(dpx_2.primal_0), - sin(dpx_2.primal_0) * dpx_2.differential_0 };
    return _S17;
}

DiffPair_float_0 _d_sin_0(DiffPair_float_0 dpx_3)
{
    DiffPair_float_0 _S18 = { sin(dpx_3.primal_0), cos(dpx_3.primal_0) * dpx_3.differential_0 };
    return _S18;
}

float NoiseBandLimitAttenuation_0(float cycles_0)
{
    float t_0 = 4.71238899230957031f * cycles_0;
    float _S19;
    if(t_0 < 0.00100000004749745f)
    {
        _S19 = 1.0f;
    }
    else
    {
        if(t_0 < 3.14159274101257324f)
        {
            _S19 = sin(t_0) / t_0;
        }
        else
        {
            _S19 = 0.0f;
        }
    }
    return _S19;
}

struct DiffPair_vectorx3Cfloatx2C2x3E_0
{
    float2 primal_0;
    float2 differential_0;
};

float s_primal_ctx_TextureNoise_GradientDot_0(uint h_2, float3 dpp_0)
{
    float _S20;
    switch(h_2 % 12U)
    {
    case 0U:
        {
            _S20 = dpp_0.x + dpp_0.y;
            break;
        }
    case 1U:
        {
            _S20 = - dpp_0.x + dpp_0.y;
            break;
        }
    case 2U:
        {
            _S20 = dpp_0.x - dpp_0.y;
            break;
        }
    case 3U:
        {
            _S20 = - dpp_0.x - dpp_0.y;
            break;
        }
    case 4U:
        {
            _S20 = dpp_0.x + dpp_0.z;
            break;
        }
    case 5U:
        {
            _S20 = - dpp_0.x + dpp_0.z;
            break;
        }
    case 6U:
        {
            _S20 = dpp_0.x - dpp_0.z;
            break;
        }
    case 7U:
        {
            _S20 = - dpp_0.x - dpp_0.z;
            break;
        }
    case 8U:
        {
            _S20 = dpp_0.y + dpp_0.z;
            break;
        }
    case 9U:
        {
            _S20 = - dpp_0.y + dpp_0.z;
            break;
        }
    case 10U:
        {
            _S20 = dpp_0.y - dpp_0.z;
            break;
        }
    default:
        {
            _S20 = - dpp_0.y - dpp_0.z;
            break;
        }
    }
    return _S20;
}

float s_primal_ctx_TextureNoise_LatticeCorner_0(uint basis_2, uint hash_1, float3 dpoffset_0)
{
    float _S21;
    if(basis_2 == 1U)
    {
        _S21 = TextureNoise_Unit_0(hash_1) * 2.0f - 1.0f;
    }
    else
    {
        _S21 = s_primal_ctx_TextureNoise_GradientDot_0(hash_1, dpoffset_0);
    }
    return _S21;
}

float3 s_primal_ctx_TextureNoise_LatticeFade_0(float3 dplocal_0)
{
    return dplocal_0 * dplocal_0 * dplocal_0 * (dplocal_0 * (dplocal_0 * 6.0f - 15.0f) + 10.0f);
}

struct DiffPair_vectorx3Cfloatx2C4x3E_0
{
    float4 primal_0;
    float4 differential_0;
};

float s_primal_ctx_lerp_0(float _S22, float _S23, float _S24)
{
    return lerp(_S22, _S23, _S24);
}

void s_bwd_prop_lerp_0(inout DiffPair_float_0 _S25, inout DiffPair_float_0 _S26, inout DiffPair_float_0 _S27, float _S28)
{
    _d_lerp_0(_S25, _S26, _S27, _S28);
    return;
}

void s_bwd_prop_TextureNoise_LatticeBilinear_0(inout DiffPair_vectorx3Cfloatx2C4x3E_0 dpcorners_0, inout DiffPair_vectorx3Cfloatx2C2x3E_0 dpfade_0, float _s_dOut_0)
{
    float _S29 = dpcorners_0.primal_0.x;
    float _S30 = dpcorners_0.primal_0.y;
    float _S31 = dpfade_0.primal_0.x;
    float _S32 = dpcorners_0.primal_0.z;
    float _S33 = dpcorners_0.primal_0.w;
    float _S34 = s_primal_ctx_lerp_0(_S32, _S33, _S31);
    float _S35 = dpfade_0.primal_0.y;
    DiffPair_float_0 _S36;
    _S36.primal_0 = s_primal_ctx_lerp_0(_S29, _S30, _S31);
    _S36.differential_0 = 0.0f;
    DiffPair_float_0 _S37;
    _S37.primal_0 = _S34;
    _S37.differential_0 = 0.0f;
    DiffPair_float_0 _S38;
    _S38.primal_0 = _S35;
    _S38.differential_0 = 0.0f;
    s_bwd_prop_lerp_0(_S36, _S37, _S38, _s_dOut_0);
    DiffPair_float_0 _S39;
    _S39.primal_0 = _S32;
    _S39.differential_0 = 0.0f;
    DiffPair_float_0 _S40;
    _S40.primal_0 = _S33;
    _S40.differential_0 = 0.0f;
    DiffPair_float_0 _S41;
    _S41.primal_0 = _S31;
    _S41.differential_0 = 0.0f;
    s_bwd_prop_lerp_0(_S39, _S40, _S41, _S37.differential_0);
    DiffPair_float_0 _S42;
    _S42.primal_0 = _S29;
    _S42.differential_0 = 0.0f;
    DiffPair_float_0 _S43;
    _S43.primal_0 = _S30;
    _S43.differential_0 = 0.0f;
    DiffPair_float_0 _S44;
    _S44.primal_0 = _S31;
    _S44.differential_0 = 0.0f;
    s_bwd_prop_lerp_0(_S42, _S43, _S44, _S36.differential_0);
    float2 _S45 = float2(_S41.differential_0 + _S44.differential_0, _S38.differential_0);
    dpfade_0.primal_0 = dpfade_0.primal_0;
    dpfade_0.differential_0 = _S45;
    float4 _S46 = float4(_S42.differential_0, _S43.differential_0, _S39.differential_0, _S40.differential_0);
    dpcorners_0.primal_0 = dpcorners_0.primal_0;
    dpcorners_0.differential_0 = _S46;
    return;
}

struct DiffPair_vectorx3Cfloatx2C3x3E_0
{
    float3 primal_0;
    float3 differential_0;
};

void s_bwd_prop_TextureNoise_LatticeFade_0(inout DiffPair_vectorx3Cfloatx2C3x3E_0 dplocal_1, float3 _s_dOut_1)
{
    float3 _S47 = dplocal_1.primal_0;
    float3 _S48 = _S47 * _S47;
    float3 _S49 = dplocal_1.primal_0 * 6.0f - 15.0f;
    float3 _S50 = _S48 * dplocal_1.primal_0 * _s_dOut_1;
    float3 _S51 = (dplocal_1.primal_0 * _S49 + 10.0f) * _s_dOut_1;
    float3 _S52 = dplocal_1.primal_0 * (dplocal_1.primal_0 * _S51);
    float3 _S53 = _S49 * _S50 + (float3)6.0f * (dplocal_1.primal_0 * _S50) + _S48 * _S51 + _S52 + _S52;
    dplocal_1.primal_0 = dplocal_1.primal_0;
    dplocal_1.differential_0 = _S53;
    return;
}

void s_bwd_prop_TextureNoise_GradientDot_0(uint h_3, inout DiffPair_vectorx3Cfloatx2C3x3E_0 dpp_1, float _s_dOut_2)
{
    float3 _S54;
    switch(h_3 % 12U)
    {
    case 0U:
        {
            _S54 = float3(_s_dOut_2, _s_dOut_2, 0.0f);
            break;
        }
    case 1U:
        {
            _S54 = float3(- _s_dOut_2, _s_dOut_2, 0.0f);
            break;
        }
    case 2U:
        {
            _S54 = float3(_s_dOut_2, - _s_dOut_2, 0.0f);
            break;
        }
    case 3U:
        {
            float _S55 = - _s_dOut_2;
            _S54 = float3(_S55, _S55, 0.0f);
            break;
        }
    case 4U:
        {
            _S54 = float3(_s_dOut_2, 0.0f, _s_dOut_2);
            break;
        }
    case 5U:
        {
            _S54 = float3(- _s_dOut_2, 0.0f, _s_dOut_2);
            break;
        }
    case 6U:
        {
            _S54 = float3(_s_dOut_2, 0.0f, - _s_dOut_2);
            break;
        }
    case 7U:
        {
            float _S56 = - _s_dOut_2;
            _S54 = float3(_S56, 0.0f, _S56);
            break;
        }
    case 8U:
        {
            _S54 = float3(0.0f, _s_dOut_2, _s_dOut_2);
            break;
        }
    case 9U:
        {
            _S54 = float3(0.0f, - _s_dOut_2, _s_dOut_2);
            break;
        }
    case 10U:
        {
            _S54 = float3(0.0f, _s_dOut_2, - _s_dOut_2);
            break;
        }
    default:
        {
            float _S57 = - _s_dOut_2;
            _S54 = float3(0.0f, _S57, _S57);
            break;
        }
    }
    dpp_1.primal_0 = dpp_1.primal_0;
    dpp_1.differential_0 = _S54;
    return;
}

void s_bwd_prop_TextureNoise_LatticeCorner_0(uint basis_3, uint hash_2, inout DiffPair_vectorx3Cfloatx2C3x3E_0 dpoffset_1, float _s_dOut_3)
{
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S58 = dpoffset_1;
    float3 _S59 = (float3)0.0f;
    float3 _S60;
    if(basis_3 == 1U)
    {
        _S60 = _S59;
    }
    else
    {
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S61;
        _S61.primal_0 = _S58.primal_0;
        _S61.differential_0 = _S59;
        s_bwd_prop_TextureNoise_GradientDot_0(hash_2, _S61, _s_dOut_3);
        _S60 = _S61.differential_0;
    }
    dpoffset_1.primal_0 = dpoffset_1.primal_0;
    dpoffset_1.differential_0 = _S60;
    return;
}

void s_bwd_prop_LatticeNoiseXY_0(uint basis_4, inout DiffPair_vectorx3Cfloatx2C2x3E_0 dpposition_0, uint4 hashes_1, float _s_dOut_4)
{
    float4 corners_2 = (float4)0.0f;
    float3 _S62 = float3(dpposition_0.primal_0, 0.0f);
    float _S63 = s_primal_ctx_TextureNoise_LatticeCorner_0(basis_4, hashes_1[int(0)], _S62);
    float4 _S64 = corners_2;
    _S64[int(0)] = _S63;
    float3 _S65 = float3(dpposition_0.primal_0 - float2(1.0f, 0.0f), 0.0f);
    _S64[int(1)] = s_primal_ctx_TextureNoise_LatticeCorner_0(basis_4, hashes_1[int(1)], _S65);
    float3 _S66 = float3(dpposition_0.primal_0 - float2(0.0f, 1.0f), 0.0f);
    _S64[int(2)] = s_primal_ctx_TextureNoise_LatticeCorner_0(basis_4, hashes_1[int(2)], _S66);
    float3 _S67 = float3(dpposition_0.primal_0 - float2(1.0f, 1.0f), 0.0f);
    _S64[int(3)] = s_primal_ctx_TextureNoise_LatticeCorner_0(basis_4, hashes_1[int(3)], _S67);
    float2 _S68 = s_primal_ctx_TextureNoise_LatticeFade_0(_S62).xy;
    DiffPair_vectorx3Cfloatx2C4x3E_0 _S69;
    _S69.primal_0 = _S64;
    _S69.differential_0 = corners_2;
    float2 _S70 = (float2)0.0f;
    DiffPair_vectorx3Cfloatx2C2x3E_0 _S71;
    _S71.primal_0 = _S68;
    _S71.differential_0 = _S70;
    s_bwd_prop_TextureNoise_LatticeBilinear_0(_S69, _S71, _s_dOut_4);
    float3 _S72 = float3(_S71.differential_0[int(0)], _S71.differential_0[int(1)], 0.0f);
    float3 _S73 = (float3)0.0f;
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S74;
    _S74.primal_0 = _S62;
    _S74.differential_0 = _S73;
    s_bwd_prop_TextureNoise_LatticeFade_0(_S74, _S72);
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S75;
    _S75.primal_0 = _S67;
    _S75.differential_0 = _S73;
    s_bwd_prop_TextureNoise_LatticeCorner_0(basis_4, hashes_1[int(3)], _S75, _S69.differential_0[int(3)]);
    float2 _S76 = _S75.differential_0.xy;
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S77;
    _S77.primal_0 = _S66;
    _S77.differential_0 = _S73;
    s_bwd_prop_TextureNoise_LatticeCorner_0(basis_4, hashes_1[int(2)], _S77, _S69.differential_0[int(2)]);
    float2 _S78 = _S77.differential_0.xy;
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S79;
    _S79.primal_0 = _S65;
    _S79.differential_0 = _S73;
    s_bwd_prop_TextureNoise_LatticeCorner_0(basis_4, hashes_1[int(1)], _S79, _S69.differential_0[int(1)]);
    float2 _S80 = _S79.differential_0.xy;
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S81;
    _S81.primal_0 = _S62;
    _S81.differential_0 = _S73;
    s_bwd_prop_TextureNoise_LatticeCorner_0(basis_4, hashes_1[int(0)], _S81, _S69.differential_0[int(0)]);
    float2 _S82 = _S76 + _S78 + _S80 + (_S74.differential_0 + _S81.differential_0).xy;
    dpposition_0.primal_0 = dpposition_0.primal_0;
    dpposition_0.differential_0 = _S82;
    return;
}

void s_bwd_LatticeNoiseXY_0(uint _S83, inout DiffPair_vectorx3Cfloatx2C2x3E_0 _S84, uint4 _S85, float _S86)
{
    s_bwd_prop_LatticeNoiseXY_0(_S83, _S84, _S85, _S86);
    return;
}

float3 LatticeTextureValueGradient_0(ProceduralTexture_Parameters_0 params_0, float2 uv_0, float2 footprint_1)
{
    bool tileable_0 = (params_0.Tileable_0) != 0U;
    bool singleOctave_0 = (params_0.Fractal_0) == 6U;
    float _S87 = max(params_0.Frequency_0, 0.00100000004749745f);
    float _S88;
    if(tileable_0)
    {
        _S88 = max(1.0f, floor(params_0.Lacunarity_0 + 0.5f));
    }
    else
    {
        _S88 = params_0.Lacunarity_0;
    }
    int _S89;
    if(singleOctave_0)
    {
        _S89 = int(1);
    }
    else
    {
        _S89 = clamp(params_0.Octaves_0, int(1), int(12));
    }
    float2 slope_1;
    float3 _S90 = (float3)0.0f;
    int octave_0 = int(0);
    float frequency_0 = _S87;
    float3 sum_0 = _S90;
    float normalization_0 = 0.0f;
    float amplitude_0 = 1.0f;
    [loop]
    for(;;)
    {
        if(octave_0 < _S89)
        {
        }
        else
        {
            break;
        }
        int period_2;
        if(tileable_0)
        {
            period_2 = max(int(1), int(floor(frequency_0 + 0.5f)));
        }
        else
        {
            period_2 = int(0);
        }
        float scale_0;
        if(tileable_0)
        {
            scale_0 = float(period_2);
        }
        else
        {
            scale_0 = frequency_0;
        }
        uint _S91 = TextureNoise_Hash_0(params_0.Seed_0 + uint(octave_0 * int(1013)));
        float2 position_1 = uv_0 * scale_0;
        int2 _S92 = int2(floor(position_1));
        uint4 hashes_2;
        int3 _S93 = TextureNoise_WrapCell_0(int3(_S92, int(0)), period_2);
        hashes_2[int(0)] = TextureNoise_Hash3_0(_S93, _S91);
        int3 _S94 = TextureNoise_WrapCell_0(int3(_S92 + int2(int(1), int(0)), int(0)), period_2);
        hashes_2[int(1)] = TextureNoise_Hash3_0(_S94, _S91);
        int3 _S95 = TextureNoise_WrapCell_0(int3(_S92 + int2(int(0), int(1)), int(0)), period_2);
        hashes_2[int(2)] = TextureNoise_Hash3_0(_S95, _S91);
        int3 _S96 = TextureNoise_WrapCell_0(int3(_S92 + int2(int(1), int(1)), int(0)), period_2);
        hashes_2[int(3)] = TextureNoise_Hash3_0(_S96, _S91);
        float2 _S97 = (float2)0.0f;
        DiffPair_vectorx3Cfloatx2C2x3E_0 latticePosition_0;
        latticePosition_0.primal_0 = position_1 - float2(_S92);
        latticePosition_0.differential_0 = _S97;
        s_bwd_LatticeNoiseXY_0(params_0.BasisType_0, latticePosition_0, hashes_2, 1.0f);
        float value_3 = LatticeNoiseXY_0(params_0.BasisType_0, latticePosition_0.primal_0, hashes_2);
        float2 slope_2 = latticePosition_0.differential_0 * scale_0;
        float value_4;
        if((params_0.BasisType_0) == 0U)
        {
            float value_5 = value_3 * 0.94999998807907104f;
            float _S98 = clamp(value_5, -1.0f, 1.0f);
            slope_1 = LatticeSecantClip_0(value_5, slope_2 * 0.94999998807907104f, footprint_1, -1.0f, 1.0f);
            value_4 = _S98;
        }
        else
        {
            slope_1 = slope_2;
            value_4 = value_3;
        }
        float3 sum_1 = sum_0 + float3(value_4, slope_1 * float2(NoiseBandLimitAttenuation_0(scale_0 * footprint_1.x), NoiseBandLimitAttenuation_0(scale_0 * footprint_1.y))) * amplitude_0;
        float normalization_1 = normalization_0 + amplitude_0;
        float amplitude_1 = amplitude_0 * params_0.Gain_0;
        float frequency_1 = frequency_0 * _S88;
        octave_0 = octave_0 + int(1);
        frequency_0 = frequency_1;
        sum_0 = sum_1;
        normalization_0 = normalization_1;
        amplitude_0 = amplitude_1;
    }
    if(singleOctave_0)
    {
        sum_0 = sum_0 * 0.5f;
    }
    else
    {
        sum_0 = sum_0 / max(normalization_0, 0.00000999999974738f) * 0.80000001192092896f;
    }
    float _S99 = sum_0.x + 0.5f;
    float value_6 = (saturate(_S99) - 0.5f) * params_0.Contrast_0 + 0.5f + params_0.Bias_0;
    float2 slope_3 = LatticeSecantClip_0(_S99, sum_0.yz, footprint_1, 0.0f, 1.0f) * params_0.Contrast_0;
    if((0.5f * abs(params_0.Contrast_0) + abs(params_0.Bias_0)) > 0.5f)
    {
        slope_1 = LatticeSecantClip_0(value_6, slope_3, footprint_1, 0.0f, 1.0f);
    }
    else
    {
        bool _S100;
        if(value_6 <= 0.0f)
        {
            _S100 = true;
        }
        else
        {
            _S100 = value_6 >= 1.0f;
        }
        if(_S100)
        {
            slope_1 = (float2)0.0f;
        }
        else
        {
            slope_1 = slope_3;
        }
    }
    return float3(saturate(value_6), slope_1);
}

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
    TextureNoise_NoiseSettings_0 _S101;
    _S101.Frequency_1 = Frequency_2;
    _S101.Octaves_1 = Octaves_2;
    _S101.Lacunarity_1 = Lacunarity_2;
    _S101.Gain_1 = Gain_2;
    _S101.WarpStrength_1 = WarpStrength_2;
    _S101.RidgeOffset_1 = RidgeOffset_2;
    _S101.Tileable_1 = Tileable_2;
    _S101.Direction_1 = Direction_2;
    _S101.Anisotropy_1 = Anisotropy_2;
    _S101.KernelFrequency_1 = KernelFrequency_2;
    _S101.Phase_1 = Phase_2;
    return _S101;
}

float NoiseSecantHalfRange_0(float derivative_1)
{
    return abs(derivative_1) * NoiseSecantHalfStep_0;
}

DiffPair_float_0 NoiseSecantMaxForward_0(DiffPair_float_0 a_0, DiffPair_float_0 b_0)
{
    float chooseA_0 = 1.0f - NoiseSecantFractionBelow_0(a_0.primal_0 - b_0.primal_0, NoiseSecantHalfRange_0(a_0.differential_0 - b_0.differential_0), 0.0f);
    DiffPair_float_0 _S102 = { max(a_0.primal_0, b_0.primal_0), chooseA_0 * a_0.differential_0 + (1.0f - chooseA_0) * b_0.differential_0 };
    return _S102;
}

int NoiseSecantClamp_0(int x_1, int low_1, int high_1)
{
    return clamp(x_1, low_1, high_1);
}

int NoiseSecantMax_0(int a_1, int b_1)
{
    return max(a_1, b_1);
}

DiffPair_float_0 NoiseSecantSaturateForward_0(DiffPair_float_0 x_2)
{
    float halfRange_1 = NoiseSecantHalfRange_0(x_2.differential_0);
    DiffPair_float_0 _S103 = { saturate(x_2.primal_0), (NoiseSecantFractionBelow_0(x_2.primal_0, halfRange_1, 1.0f) - NoiseSecantFractionBelow_0(x_2.primal_0, halfRange_1, 0.0f)) * x_2.differential_0 };
    return _S103;
}

DiffPair_float_0 _d_dot_0(DiffPair_vectorx3Cfloatx2C3x3E_0 dpx_4, DiffPair_vectorx3Cfloatx2C3x3E_0 dpy_2)
{
    DiffPair_float_0 _S104 = { dpx_4.primal_0[int(0)] * dpy_2.primal_0[int(0)] + dpx_4.primal_0[int(1)] * dpy_2.primal_0[int(1)] + dpx_4.primal_0[int(2)] * dpy_2.primal_0[int(2)], dpx_4.primal_0[int(0)] * dpy_2.differential_0[int(0)] + dpy_2.primal_0[int(0)] * dpx_4.differential_0[int(0)] + dpx_4.primal_0[int(1)] * dpy_2.differential_0[int(1)] + dpy_2.primal_0[int(1)] * dpx_4.differential_0[int(1)] + dpx_4.primal_0[int(2)] * dpy_2.differential_0[int(2)] + dpy_2.primal_0[int(2)] * dpx_4.differential_0[int(2)] };
    return _S104;
}

DiffPair_float_0 NoiseSecantMinForward_0(DiffPair_float_0 a_2, DiffPair_float_0 b_2)
{
    float chooseA_1 = NoiseSecantFractionBelow_0(a_2.primal_0 - b_2.primal_0, NoiseSecantHalfRange_0(a_2.differential_0 - b_2.differential_0), 0.0f);
    DiffPair_float_0 _S105 = { min(a_2.primal_0, b_2.primal_0), chooseA_1 * a_2.differential_0 + (1.0f - chooseA_1) * b_2.differential_0 };
    return _S105;
}

DiffPair_float_0 _d_sqrt_0(DiffPair_float_0 dpx_5)
{
    DiffPair_float_0 _S106 = { sqrt(dpx_5.primal_0), 0.5f / sqrt(max(1.00000001168609742e-07f, dpx_5.primal_0)) * dpx_5.differential_0 };
    return _S106;
}

DiffPair_float_0 NoiseSecantSqrtForward_0(DiffPair_float_0 x_3)
{
    float value_7 = sqrt(x_3.primal_0);
    float step_0 = x_3.differential_0 * NoiseSecantHalfStep_0;
    float derivative_2;
    if((x_3.primal_0) > 0.0f)
    {
        derivative_2 = 0.5f * x_3.differential_0 / value_7;
    }
    else
    {
        derivative_2 = 0.0f;
    }
    if((abs(step_0)) > (0.00100000004749745f * abs(x_3.primal_0)))
    {
        derivative_2 = (sqrt(max(x_3.primal_0 + step_0, 0.0f)) - sqrt(max(x_3.primal_0 - step_0, 0.0f))) / (2.0f * NoiseSecantHalfStep_0);
    }
    DiffPair_float_0 _S107 = { value_7, derivative_2 };
    return _S107;
}

DiffPair_float_0 NoiseSecantClampForward_0(DiffPair_float_0 x_4, DiffPair_float_0 low_2, DiffPair_float_0 high_2)
{
    float halfRange_2 = NoiseSecantHalfRange_0(x_4.differential_0);
    float below_0 = NoiseSecantFractionBelow_0(x_4.primal_0, halfRange_2, low_2.primal_0);
    float above_0 = 1.0f - NoiseSecantFractionBelow_0(x_4.primal_0, halfRange_2, high_2.primal_0);
    DiffPair_float_0 _S108 = { clamp(x_4.primal_0, low_2.primal_0, high_2.primal_0), max(1.0f - below_0 - above_0, 0.0f) * x_4.differential_0 + below_0 * low_2.differential_0 + above_0 * high_2.differential_0 };
    return _S108;
}

uint TextureNoise_HashXYZ_0(int x_5, int y_0, int z_0, uint seed_1)
{
    return TextureNoise_Hash3_0(int3(x_5, y_0, z_0), seed_1);
}

float NoiseSmoothValue_0(float a_3, float b_3, float value_8)
{
    float t_1 = saturate((value_8 - a_3) / max(b_3 - a_3, 9.99999997475242708e-07f));
    return t_1 * t_1 * (3.0f - 2.0f * t_1);
}

DiffPair_float_0 NoiseSecantSmoothForward_0(DiffPair_float_0 a_4, DiffPair_float_0 b_4, DiffPair_float_0 value_9)
{
    float width_0 = max(b_4.primal_0 - a_4.primal_0, 9.99999997475242708e-07f);
    float linear_0 = (value_9.primal_0 - a_4.primal_0) / width_0;
    float t_2 = saturate(linear_0);
    float slopeT_0 = 6.0f * t_2 * (1.0f - t_2);
    bool insideBand_0;
    if(linear_0 > 0.0f)
    {
        insideBand_0 = linear_0 < 1.0f;
    }
    else
    {
        insideBand_0 = false;
    }
    float derivative_3;
    if(insideBand_0)
    {
        derivative_3 = slopeT_0 * (- a_4.differential_0 - linear_0 * (b_4.differential_0 - a_4.differential_0)) / width_0;
    }
    else
    {
        derivative_3 = 0.0f;
    }
    float step_1 = value_9.differential_0 * NoiseSecantHalfStep_0;
    if((abs(step_1)) > (0.00100000004749745f * width_0))
    {
        derivative_3 = derivative_3 + (NoiseSmoothValue_0(a_4.primal_0, b_4.primal_0, value_9.primal_0 + step_1) - NoiseSmoothValue_0(a_4.primal_0, b_4.primal_0, value_9.primal_0 - step_1)) / (2.0f * NoiseSecantHalfStep_0);
    }
    else
    {
        float _S109;
        if(insideBand_0)
        {
            _S109 = slopeT_0 * value_9.differential_0 / width_0;
        }
        else
        {
            _S109 = 0.0f;
        }
        derivative_3 = derivative_3 + _S109;
    }
    DiffPair_float_0 _S110 = { NoiseSmoothValue_0(a_4.primal_0, b_4.primal_0, value_9.primal_0), derivative_3 };
    return _S110;
}

DiffPair_float_0 _d_exp_0(DiffPair_float_0 dpx_6)
{
    float _S111 = exp(dpx_6.primal_0);
    DiffPair_float_0 _S112 = { _S111, _S111 * dpx_6.differential_0 };
    return _S112;
}

float NoiseSecantSinc_0(float s_0)
{
    float _S113;
    if((abs(s_0)) < 0.00009999999747379f)
    {
        _S113 = 1.0f;
    }
    else
    {
        _S113 = sin(s_0) / s_0;
    }
    return _S113;
}

DiffPair_float_0 NoiseSecantCosForward_0(DiffPair_float_0 x_6)
{
    DiffPair_float_0 _S114 = { cos(x_6.primal_0), - sin(x_6.primal_0) * x_6.differential_0 * NoiseSecantSinc_0(x_6.differential_0 * NoiseSecantHalfStep_0) };
    return _S114;
}

DiffPair_float_0 NoiseSecantAbsForward_0(DiffPair_float_0 x_7)
{
    float halfRange_3 = NoiseSecantHalfRange_0(x_7.differential_0);
    float slope_4;
    if(halfRange_3 > 0.0f)
    {
        slope_4 = clamp(x_7.primal_0 / halfRange_3, -1.0f, 1.0f);
    }
    else
    {
        slope_4 = float(sign(x_7.primal_0));
    }
    DiffPair_float_0 _S115 = { abs(x_7.primal_0), slope_4 * x_7.differential_0 };
    return _S115;
}

DiffPair_float_0 NoiseSecantSinForward_0(DiffPair_float_0 x_8)
{
    DiffPair_float_0 _S116 = { sin(x_8.primal_0), cos(x_8.primal_0) * x_8.differential_0 * NoiseSecantSinc_0(x_8.differential_0 * NoiseSecantHalfStep_0) };
    return _S116;
}

int2 NoiseSecantClamp_1(int2 x_9, int2 low_3, int2 high_3)
{
    return clamp(x_9, low_3, high_3);
}

DiffPair_float_0 _d_frac_0(DiffPair_float_0 dpx_7)
{
    DiffPair_float_0 _S117 = { frac(dpx_7.primal_0), dpx_7.differential_0 };
    return _S117;
}

DiffPair_vectorx3Cfloatx2C2x3E_0 _d_frac_vector_0(DiffPair_vectorx3Cfloatx2C2x3E_0 dpx_8)
{
    DiffPair_vectorx3Cfloatx2C2x3E_0 _S118 = { frac(dpx_8.primal_0), dpx_8.differential_0 };
    return _S118;
}

DiffPair_float_0 NoiseSecantPowForward_0(DiffPair_float_0 x_10, DiffPair_float_0 y_1)
{
    float value_10 = pow(x_10.primal_0, y_1.primal_0);
    float step_2 = x_10.differential_0 * NoiseSecantHalfStep_0;
    bool _S119 = (x_10.primal_0) > 0.0f;
    float derivative_4;
    if(_S119)
    {
        derivative_4 = y_1.primal_0 * pow(x_10.primal_0, y_1.primal_0 - 1.0f) * x_10.differential_0;
    }
    else
    {
        derivative_4 = 0.0f;
    }
    if((abs(step_2)) > (0.00100000004749745f * abs(x_10.primal_0)))
    {
        derivative_4 = (pow(max(x_10.primal_0 + step_2, 0.0f), y_1.primal_0) - pow(max(x_10.primal_0 - step_2, 0.0f), y_1.primal_0)) / (2.0f * NoiseSecantHalfStep_0);
    }
    if(_S119)
    {
        derivative_4 = derivative_4 + value_10 * log(x_10.primal_0) * y_1.differential_0;
    }
    DiffPair_float_0 _S120 = { value_10, derivative_4 };
    return _S120;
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
    float _S121 = saturate(x_11.primal_0);
    float _S122;
    if(inside_0)
    {
        _S122 = x_11.differential_0;
    }
    else
    {
        _S122 = 0.0f;
    }
    DiffPair_float_0 _S123 = { _S121, _S122 };
    return _S123;
}

DiffPair_vectorx3Cfloatx2C2x3E_0 s_fwd_NoiseSecantSqrt_0(DiffPair_vectorx3Cfloatx2C2x3E_0 dpx_9)
{
    DiffPair_float_0 _S124 = { dpx_9.primal_0.x, dpx_9.differential_0.x };
    DiffPair_float_0 _S125 = NoiseSecantSqrtForward_0(_S124);
    DiffPair_float_0 _S126 = { dpx_9.primal_0.y, dpx_9.differential_0.y };
    DiffPair_float_0 _S127 = NoiseSecantSqrtForward_0(_S126);
    DiffPair_vectorx3Cfloatx2C2x3E_0 _S128 = { float2(_S125.primal_0, _S127.primal_0), float2(_S125.differential_0, _S127.differential_0) };
    return _S128;
}

DiffPair_vectorx3Cfloatx2C2x3E_0 s_fwd_TextureNoise_Worley_0(DiffPair_vectorx3Cfloatx2C3x3E_0 dpp_2, uint seed_2, int period_3)
{
    int3 _S129 = int3(floor(dpp_2.primal_0));
    float3 _S130 = dpp_2.primal_0 - float3(_S129);
    int _S131 = _S129.x;
    int _S132 = TextureNoise_Wrap_0(_S131 - int(1), period_3);
    uint _S133 = uint(_S132) * 2376512323U;
    int _S134 = TextureNoise_Wrap_0(_S131, period_3);
    uint _S135 = uint(_S134) * 2376512323U;
    int _S136 = TextureNoise_Wrap_0(_S131 + int(1), period_3);
    uint  _S137[int(3)] = { _S133, _S135, uint(_S136) * 2376512323U };
    int _S138 = _S129.y;
    int _S139 = TextureNoise_Wrap_0(_S138 - int(1), period_3);
    uint _S140 = uint(_S139) * 3625334849U;
    int _S141 = TextureNoise_Wrap_0(_S138, period_3);
    uint _S142 = uint(_S141) * 3625334849U;
    int _S143 = TextureNoise_Wrap_0(_S138 + int(1), period_3);
    uint  _S144[int(3)] = { _S140, _S142, uint(_S143) * 3625334849U };
    float2 _S145 = (float2)1.0e+09f;
    float2 _S146 = (float2)0.0f;
    int _S147 = _S129.z;
    int z_1 = int(-1);
    float2 distances_0 = _S145;
    float2 s_diff_distances_0 = _S146;
    for(;;)
    {
        if(z_1 <= int(1))
        {
        }
        else
        {
            break;
        }
        int _S148 = TextureNoise_Wrap_0(_S147 + z_1, period_3);
        uint _S149 = TextureNoise_Hash_0((uint(_S148) * 3407524639U) ^ seed_2);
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
            int _S150 = y_2 + int(1);
            uint _S151 = TextureNoise_Hash_0((_S144[_S150]) ^ _S149);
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
                int _S152 = x_12 + int(1);
                uint h_4 = TextureNoise_Hash_0((_S137[_S152]) ^ _S151);
                DiffPair_vectorx3Cfloatx2C3x3E_0 _S153 = { float3(int3(x_12, y_2, z_1)) - _S130 + float3(TextureNoise_Unit_0(h_4), TextureNoise_Unit_0(TextureNoise_Hash_0(h_4 ^ 1757159915U)), TextureNoise_Unit_0(TextureNoise_Hash_0(h_4 ^ 48610963U))), (float3)0.0f - dpp_2.differential_0 };
                DiffPair_float_0 _S154 = _d_dot_0(_S153, _S153);
                float _S155 = distances_1.x;
                float _S156 = s_diff_distances_1.x;
                float2 distances_2;
                float2 s_diff_distances_2;
                if((_S154.primal_0) < _S155)
                {
                    distances_2 = distances_1;
                    distances_2[int(1)] = _S155;
                    s_diff_distances_2 = s_diff_distances_1;
                    s_diff_distances_2[int(1)] = _S156;
                    distances_2[int(0)] = _S154.primal_0;
                    s_diff_distances_2[int(0)] = _S154.differential_0;
                    distances_1 = distances_2;
                    s_diff_distances_1 = s_diff_distances_2;
                }
                else
                {
                    if((_S154.primal_0) < (distances_1.y))
                    {
                        distances_2 = distances_1;
                        distances_2[int(1)] = _S154.primal_0;
                        s_diff_distances_2 = s_diff_distances_1;
                        s_diff_distances_2[int(1)] = _S154.differential_0;
                    }
                    else
                    {
                        distances_2 = distances_1;
                        s_diff_distances_2 = s_diff_distances_1;
                    }
                    distances_1 = distances_2;
                    s_diff_distances_1 = s_diff_distances_2;
                }
                x_12 = _S152;
            }
            y_2 = _S150;
            distances_0 = distances_1;
            s_diff_distances_0 = s_diff_distances_1;
        }
        z_1 = z_1 + int(1);
    }
    DiffPair_float_0 _S157 = { distances_0.x, s_diff_distances_0.x };
    DiffPair_float_0 _S158 = { distances_0.y, s_diff_distances_0.y };
    DiffPair_float_0 _S159 = NoiseSecantMinForward_0(_S157, _S158);
    DiffPair_float_0 _S160 = NoiseSecantMaxForward_0(_S157, _S158);
    DiffPair_vectorx3Cfloatx2C2x3E_0 _S161 = { float2(_S159.primal_0, _S160.primal_0), float2(_S159.differential_0, _S160.differential_0) };
    DiffPair_vectorx3Cfloatx2C2x3E_0 _S162 = s_fwd_NoiseSecantSqrt_0(_S161);
    DiffPair_vectorx3Cfloatx2C2x3E_0 _S163 = { _S162.primal_0, _S162.differential_0 };
    return _S163;
}

DiffPair_vectorx3Cfloatx2C3x3E_0 s_fwd_TextureNoise_LatticeFade_0(DiffPair_vectorx3Cfloatx2C3x3E_0 dplocal_2)
{
    float3 _S164 = dplocal_2.primal_0;
    float3 _S165 = _S164 * _S164;
    float3 _S166 = dplocal_2.differential_0 * dplocal_2.primal_0;
    float3 _S167 = _S165 * dplocal_2.primal_0;
    float3 _S168 = dplocal_2.primal_0 * 6.0f - 15.0f;
    float3 _S169 = dplocal_2.primal_0 * _S168 + 10.0f;
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S170 = { _S167 * _S169, ((_S166 + _S166) * dplocal_2.primal_0 + dplocal_2.differential_0 * _S165) * _S169 + (dplocal_2.differential_0 * _S168 + dplocal_2.differential_0 * 6.0f * dplocal_2.primal_0) * _S167 };
    return _S170;
}

DiffPair_float_0 s_fwd_TextureNoise_GradientDot_0(uint h_5, DiffPair_vectorx3Cfloatx2C3x3E_0 dpp_3)
{
    switch(h_5 % 12U)
    {
    case 0U:
        {
            DiffPair_float_0 _S171 = { dpp_3.primal_0.x + dpp_3.primal_0.y, dpp_3.differential_0.x + dpp_3.differential_0.y };
            return _S171;
        }
    case 1U:
        {
            DiffPair_float_0 _S172 = { - dpp_3.primal_0.x + dpp_3.primal_0.y, - dpp_3.differential_0.x + dpp_3.differential_0.y };
            return _S172;
        }
    case 2U:
        {
            DiffPair_float_0 _S173 = { dpp_3.primal_0.x - dpp_3.primal_0.y, dpp_3.differential_0.x - dpp_3.differential_0.y };
            return _S173;
        }
    case 3U:
        {
            DiffPair_float_0 _S174 = { - dpp_3.primal_0.x - dpp_3.primal_0.y, - dpp_3.differential_0.x - dpp_3.differential_0.y };
            return _S174;
        }
    case 4U:
        {
            DiffPair_float_0 _S175 = { dpp_3.primal_0.x + dpp_3.primal_0.z, dpp_3.differential_0.x + dpp_3.differential_0.z };
            return _S175;
        }
    case 5U:
        {
            DiffPair_float_0 _S176 = { - dpp_3.primal_0.x + dpp_3.primal_0.z, - dpp_3.differential_0.x + dpp_3.differential_0.z };
            return _S176;
        }
    case 6U:
        {
            DiffPair_float_0 _S177 = { dpp_3.primal_0.x - dpp_3.primal_0.z, dpp_3.differential_0.x - dpp_3.differential_0.z };
            return _S177;
        }
    case 7U:
        {
            DiffPair_float_0 _S178 = { - dpp_3.primal_0.x - dpp_3.primal_0.z, - dpp_3.differential_0.x - dpp_3.differential_0.z };
            return _S178;
        }
    case 8U:
        {
            DiffPair_float_0 _S179 = { dpp_3.primal_0.y + dpp_3.primal_0.z, dpp_3.differential_0.y + dpp_3.differential_0.z };
            return _S179;
        }
    case 9U:
        {
            DiffPair_float_0 _S180 = { - dpp_3.primal_0.y + dpp_3.primal_0.z, - dpp_3.differential_0.y + dpp_3.differential_0.z };
            return _S180;
        }
    case 10U:
        {
            DiffPair_float_0 _S181 = { dpp_3.primal_0.y - dpp_3.primal_0.z, dpp_3.differential_0.y - dpp_3.differential_0.z };
            return _S181;
        }
    default:
        {
            DiffPair_float_0 _S182 = { - dpp_3.primal_0.y - dpp_3.primal_0.z, - dpp_3.differential_0.y - dpp_3.differential_0.z };
            return _S182;
        }
    }
}

DiffPair_float_0 s_fwd_TextureNoise_LatticeCorner_0(uint basis_5, uint hash_3, DiffPair_vectorx3Cfloatx2C3x3E_0 dpoffset_2)
{
    float _S183;
    float _S184;
    if(basis_5 == 1U)
    {
        _S183 = TextureNoise_Unit_0(hash_3) * 2.0f - 1.0f;
        _S184 = 0.0f;
    }
    else
    {
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S185 = { dpoffset_2.primal_0, dpoffset_2.differential_0 };
        DiffPair_float_0 _S186 = s_fwd_TextureNoise_GradientDot_0(hash_3, _S185);
        _S183 = _S186.primal_0;
        _S184 = _S186.differential_0;
    }
    DiffPair_float_0 _S187 = { _S183, _S184 };
    return _S187;
}

DiffPair_float_0 s_fwd_TextureNoise_LatticeBilinear_0(DiffPair_vectorx3Cfloatx2C4x3E_0 dpcorners_1, DiffPair_vectorx3Cfloatx2C2x3E_0 dpfade_1)
{
    DiffPair_float_0 _S188 = { dpcorners_1.primal_0.x, dpcorners_1.differential_0.x };
    DiffPair_float_0 _S189 = { dpcorners_1.primal_0.y, dpcorners_1.differential_0.y };
    DiffPair_float_0 _S190 = { dpfade_1.primal_0.x, dpfade_1.differential_0.x };
    DiffPair_float_0 _S191 = _d_lerp_1(_S188, _S189, _S190);
    DiffPair_float_0 _S192 = { dpcorners_1.primal_0.z, dpcorners_1.differential_0.z };
    DiffPair_float_0 _S193 = { dpcorners_1.primal_0.w, dpcorners_1.differential_0.w };
    DiffPair_float_0 _S194 = _d_lerp_1(_S192, _S193, _S190);
    DiffPair_float_0 _S195 = { _S191.primal_0, _S191.differential_0 };
    DiffPair_float_0 _S196 = { _S194.primal_0, _S194.differential_0 };
    DiffPair_float_0 _S197 = { dpfade_1.primal_0.y, dpfade_1.differential_0.y };
    DiffPair_float_0 _S198 = _d_lerp_1(_S195, _S196, _S197);
    DiffPair_float_0 _S199 = { _S198.primal_0, _S198.differential_0 };
    return _S199;
}

DiffPair_float_0 s_fwd_TextureNoise_InterpolateLatticeNoise_0(uint basis_6, DiffPair_vectorx3Cfloatx2C3x3E_0 dpp_4, uint seed_3, int period_4)
{
    int3 _S200 = int3(floor(dpp_4.primal_0));
    float3 local_1 = dpp_4.primal_0 - float3(_S200);
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S201 = { local_1, dpp_4.differential_0 };
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S202 = s_fwd_TextureNoise_LatticeFade_0(_S201);
    int x0_0 = TextureNoise_Wrap_0(_S200.x, period_4);
    int y0_0 = TextureNoise_Wrap_0(_S200.y, period_4);
    int z0_0 = TextureNoise_Wrap_0(_S200.z, period_4);
    int x1_0 = x0_0 + int(1);
    int y1_0 = y0_0 + int(1);
    int z1_0 = z0_0 + int(1);
    int x1_1;
    int y1_1;
    int z1_1;
    if(period_4 > int(0))
    {
        if(x1_0 >= period_4)
        {
            x1_1 = int(0);
        }
        else
        {
            x1_1 = x1_0;
        }
        if(y1_0 >= period_4)
        {
            y1_1 = int(0);
        }
        else
        {
            y1_1 = y1_0;
        }
        if(z1_0 >= period_4)
        {
            z1_1 = int(0);
        }
        else
        {
            z1_1 = z1_0;
        }
    }
    else
    {
        x1_1 = x1_0;
        y1_1 = y1_0;
        z1_1 = z1_0;
    }
    uint mx0_0 = uint(x0_0) * 2376512323U;
    uint mx1_0 = uint(x1_1) * 2376512323U;
    uint my0_0 = uint(y0_0) * 3625334849U;
    uint my1_0 = uint(y1_1) * 3625334849U;
    uint hz0_0 = TextureNoise_Hash_0((uint(z0_0) * 3407524639U) ^ seed_3);
    uint hy00_0 = TextureNoise_Hash_0(my0_0 ^ hz0_0);
    uint hy10_0 = TextureNoise_Hash_0(my1_0 ^ hz0_0);
    DiffPair_float_0 _S203 = s_fwd_TextureNoise_LatticeCorner_0(basis_6, TextureNoise_Hash_0(mx0_0 ^ hy00_0), _S201);
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S204 = { local_1 - float3(1.0f, 0.0f, 0.0f), dpp_4.differential_0 };
    DiffPair_float_0 _S205 = s_fwd_TextureNoise_LatticeCorner_0(basis_6, TextureNoise_Hash_0(mx1_0 ^ hy00_0), _S204);
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S206 = { local_1 - float3(0.0f, 1.0f, 0.0f), dpp_4.differential_0 };
    DiffPair_float_0 _S207 = s_fwd_TextureNoise_LatticeCorner_0(basis_6, TextureNoise_Hash_0(mx0_0 ^ hy10_0), _S206);
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S208 = { local_1 - float3(1.0f, 1.0f, 0.0f), dpp_4.differential_0 };
    DiffPair_float_0 _S209 = s_fwd_TextureNoise_LatticeCorner_0(basis_6, TextureNoise_Hash_0(mx1_0 ^ hy10_0), _S208);
    DiffPair_vectorx3Cfloatx2C4x3E_0 _S210 = { float4(_S203.primal_0, _S205.primal_0, _S207.primal_0, _S209.primal_0), float4(_S203.differential_0, _S205.differential_0, _S207.differential_0, _S209.differential_0) };
    DiffPair_vectorx3Cfloatx2C2x3E_0 _S211 = { _S202.primal_0.xy, _S202.differential_0.xy };
    DiffPair_float_0 _S212 = s_fwd_TextureNoise_LatticeBilinear_0(_S210, _S211);
    float _S213 = _S202.primal_0.z;
    float _S214 = _S202.differential_0.z;
    if(_S213 == 0.0f)
    {
        DiffPair_float_0 _S215 = { _S212.primal_0, _S212.differential_0 };
        return _S215;
    }
    uint hz1_0 = TextureNoise_Hash_0((uint(z1_1) * 3407524639U) ^ seed_3);
    uint hy01_0 = TextureNoise_Hash_0(my0_0 ^ hz1_0);
    uint hy11_0 = TextureNoise_Hash_0(my1_0 ^ hz1_0);
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S216 = { local_1 - float3(0.0f, 0.0f, 1.0f), dpp_4.differential_0 };
    DiffPair_float_0 _S217 = s_fwd_TextureNoise_LatticeCorner_0(basis_6, TextureNoise_Hash_0(mx0_0 ^ hy01_0), _S216);
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S218 = { local_1 - float3(1.0f, 0.0f, 1.0f), dpp_4.differential_0 };
    DiffPair_float_0 _S219 = s_fwd_TextureNoise_LatticeCorner_0(basis_6, TextureNoise_Hash_0(mx1_0 ^ hy01_0), _S218);
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S220 = { local_1 - float3(0.0f, 1.0f, 1.0f), dpp_4.differential_0 };
    DiffPair_float_0 _S221 = s_fwd_TextureNoise_LatticeCorner_0(basis_6, TextureNoise_Hash_0(mx0_0 ^ hy11_0), _S220);
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S222 = { local_1 - float3(1.0f, 1.0f, 1.0f), dpp_4.differential_0 };
    DiffPair_float_0 _S223 = s_fwd_TextureNoise_LatticeCorner_0(basis_6, TextureNoise_Hash_0(mx1_0 ^ hy11_0), _S222);
    DiffPair_vectorx3Cfloatx2C4x3E_0 _S224 = { float4(_S217.primal_0, _S219.primal_0, _S221.primal_0, _S223.primal_0), float4(_S217.differential_0, _S219.differential_0, _S221.differential_0, _S223.differential_0) };
    DiffPair_float_0 _S225 = s_fwd_TextureNoise_LatticeBilinear_0(_S224, _S211);
    DiffPair_float_0 _S226 = { _S212.primal_0, _S212.differential_0 };
    DiffPair_float_0 _S227 = { _S225.primal_0, _S225.differential_0 };
    DiffPair_float_0 _S228 = { _S213, _S214 };
    DiffPair_float_0 _S229 = _d_lerp_1(_S226, _S227, _S228);
    DiffPair_float_0 _S230 = { _S229.primal_0, _S229.differential_0 };
    return _S230;
}

DiffPair_float_0 s_fwd_TextureNoise_LatticeBasisNoise_0(uint basis_7, DiffPair_vectorx3Cfloatx2C3x3E_0 dpp_5, uint seed_4, int period_5)
{
    bool _S231 = basis_7 == 2U;
    bool _S232;
    if(_S231)
    {
        _S232 = true;
    }
    else
    {
        _S232 = basis_7 == 3U;
    }
    float value_11;
    float s_diff_value_0;
    if(_S232)
    {
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S233 = { dpp_5.primal_0, dpp_5.differential_0 };
        DiffPair_vectorx3Cfloatx2C2x3E_0 _S234 = s_fwd_TextureNoise_Worley_0(_S233, seed_4, period_5);
        if(_S231)
        {
            DiffPair_float_0 _S235 = { _S234.primal_0.x * 1.20000004768371582f, _S234.differential_0.x * 1.20000004768371582f };
            DiffPair_float_0 _S236 = NoiseSecantSaturateForward_0(_S235);
            value_11 = _S236.primal_0;
            s_diff_value_0 = _S236.differential_0;
        }
        else
        {
            DiffPair_float_0 _S237 = { (_S234.primal_0.y - _S234.primal_0.x) * 2.0f, (_S234.differential_0.y - _S234.differential_0.x) * 2.0f };
            DiffPair_float_0 _S238 = NoiseSecantSaturateForward_0(_S237);
            value_11 = _S238.primal_0;
            s_diff_value_0 = _S238.differential_0;
        }
        DiffPair_float_0 _S239 = { value_11 * 2.0f - 1.0f, s_diff_value_0 * 2.0f };
        return _S239;
    }
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S240 = { dpp_5.primal_0, dpp_5.differential_0 };
    DiffPair_float_0 _S241 = s_fwd_TextureNoise_InterpolateLatticeNoise_0(basis_7, _S240, seed_4, period_5);
    if(basis_7 == 1U)
    {
        value_11 = _S241.primal_0;
        s_diff_value_0 = _S241.differential_0;
    }
    else
    {
        DiffPair_float_0 _S242 = { _S241.primal_0 * 0.94999998807907104f, _S241.differential_0 * 0.94999998807907104f };
        DiffPair_float_0 _S243 = { -1.0f, 0.0f };
        DiffPair_float_0 _S244 = { 1.0f, 0.0f };
        DiffPair_float_0 _S245 = NoiseSecantClampForward_0(_S242, _S243, _S244);
        value_11 = _S245.primal_0;
        s_diff_value_0 = _S245.differential_0;
    }
    DiffPair_float_0 _S246 = { value_11, s_diff_value_0 };
    return _S246;
}

DiffPair_float_0 s_fwd_TextureNoise_ValueNoise_0(DiffPair_float_0 dpx_10, DiffPair_float_0 dpy_3, DiffPair_float_0 dpz_0, uint seed_5, int period_6)
{
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S247 = { float3(dpx_10.primal_0, dpy_3.primal_0, dpz_0.primal_0), float3(dpx_10.differential_0, dpy_3.differential_0, dpz_0.differential_0) };
    DiffPair_float_0 _S248 = s_fwd_TextureNoise_LatticeBasisNoise_0(1U, _S247, seed_5, period_6);
    DiffPair_float_0 _S249 = { _S248.primal_0, _S248.differential_0 };
    return _S249;
}

DiffPair_float_0 s_fwd_TextureNoise_SimplexRaw_0(DiffPair_float_0 dpx_11, DiffPair_float_0 dpy_4, DiffPair_float_0 dpz_1, uint seed_6)
{
    float skew_0 = (dpx_11.primal_0 + dpy_4.primal_0 + dpz_1.primal_0) / 3.0f;
    int i_0 = int(floor(dpx_11.primal_0 + skew_0));
    int j_0 = int(floor(dpy_4.primal_0 + skew_0));
    int k_0 = int(floor(dpz_1.primal_0 + skew_0));
    float unskew_0 = float(i_0 + j_0 + k_0) / 6.0f;
    float a_5 = dpx_11.primal_0 - (float(i_0) - unskew_0);
    float b_5 = dpy_4.primal_0 - (float(j_0) - unskew_0);
    float c_0 = dpz_1.primal_0 - (float(k_0) - unskew_0);
    bool _S250 = a_5 >= b_5;
    bool _S251;
    if(_S250)
    {
        _S251 = a_5 >= c_0;
    }
    else
    {
        _S251 = false;
    }
    int _S252;
    if(_S251)
    {
        _S252 = int(1);
    }
    else
    {
        _S252 = int(0);
    }
    bool _S253 = b_5 > a_5;
    if(_S253)
    {
        _S251 = b_5 >= c_0;
    }
    else
    {
        _S251 = false;
    }
    int _S254;
    if(_S251)
    {
        _S254 = int(1);
    }
    else
    {
        _S254 = int(0);
    }
    bool _S255 = c_0 > a_5;
    if(_S255)
    {
        _S251 = c_0 > b_5;
    }
    else
    {
        _S251 = false;
    }
    int _S256;
    if(_S251)
    {
        _S256 = int(1);
    }
    else
    {
        _S256 = int(0);
    }
    if(_S250)
    {
        _S251 = true;
    }
    else
    {
        _S251 = a_5 >= c_0;
    }
    int _S257;
    if(_S251)
    {
        _S257 = int(1);
    }
    else
    {
        _S257 = int(0);
    }
    if(_S253)
    {
        _S251 = true;
    }
    else
    {
        _S251 = b_5 >= c_0;
    }
    int _S258;
    if(_S251)
    {
        _S258 = int(1);
    }
    else
    {
        _S258 = int(0);
    }
    if(_S255)
    {
        _S251 = true;
    }
    else
    {
        _S251 = c_0 > b_5;
    }
    int _S259;
    if(_S251)
    {
        _S259 = int(1);
    }
    else
    {
        _S259 = int(0);
    }
    int corner_0 = int(0);
    float sum_2 = 0.0f;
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
        bool _S260 = corner_0 == int(0);
        int dx_0;
        if(_S260)
        {
            dx_0 = int(0);
        }
        else
        {
            if(corner_0 == int(1))
            {
                dx_0 = _S252;
            }
            else
            {
                if(corner_0 == int(2))
                {
                    dx_0 = _S257;
                }
                else
                {
                    dx_0 = int(1);
                }
            }
        }
        int dy_0;
        if(_S260)
        {
            dy_0 = int(0);
        }
        else
        {
            if(corner_0 == int(1))
            {
                dy_0 = _S254;
            }
            else
            {
                if(corner_0 == int(2))
                {
                    dy_0 = _S258;
                }
                else
                {
                    dy_0 = int(1);
                }
            }
        }
        int dz_0;
        if(_S260)
        {
            dz_0 = int(0);
        }
        else
        {
            if(corner_0 == int(1))
            {
                dz_0 = _S256;
            }
            else
            {
                if(corner_0 == int(2))
                {
                    dz_0 = _S259;
                }
                else
                {
                    dz_0 = int(1);
                }
            }
        }
        float _S261 = float(corner_0);
        float px_0 = a_5 - float(dx_0) + _S261 / 6.0f;
        float py_0 = b_5 - float(dy_0) + _S261 / 6.0f;
        float pz_0 = c_0 - float(dz_0) + _S261 / 6.0f;
        float _S262 = dpx_11.differential_0 * px_0;
        float _S263 = dpy_4.differential_0 * py_0;
        float _S264 = dpz_1.differential_0 * pz_0;
        DiffPair_float_0 _S265 = { 0.0f, 0.0f };
        DiffPair_float_0 _S266 = { 0.60000002384185791f - px_0 * px_0 - py_0 * py_0 - pz_0 * pz_0, 0.0f - (_S262 + _S262) - (_S263 + _S263) - (_S264 + _S264) };
        DiffPair_float_0 _S267 = NoiseSecantMaxForward_0(_S265, _S266);
        float _S268 = _S267.primal_0;
        float _S269 = _S268 * _S268;
        float _S270 = _S267.differential_0 * _S267.primal_0;
        float _S271 = _S269 * _S267.primal_0;
        float _S272 = _S271 * _S267.primal_0;
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S273 = { float3(px_0, py_0, pz_0), float3(dpx_11.differential_0, dpy_4.differential_0, dpz_1.differential_0) };
        DiffPair_float_0 _S274 = s_fwd_TextureNoise_GradientDot_0(TextureNoise_HashXYZ_0(i_0 + dx_0, j_0 + dy_0, k_0 + dz_0, seed_6), _S273);
        float sum_3 = sum_2 + _S272 * _S274.primal_0;
        float s_diff_sum_1 = s_diff_sum_0 + ((((_S270 + _S270) * _S267.primal_0 + _S267.differential_0 * _S269) * _S267.primal_0 + _S267.differential_0 * _S271) * _S274.primal_0 + _S274.differential_0 * _S272);
        corner_0 = corner_0 + int(1);
        sum_2 = sum_3;
        s_diff_sum_0 = s_diff_sum_1;
    }
    DiffPair_float_0 _S275 = { 32.0f * sum_2, s_diff_sum_0 * 32.0f };
    DiffPair_float_0 _S276 = { -1.0f, 0.0f };
    DiffPair_float_0 _S277 = { 1.0f, 0.0f };
    DiffPair_float_0 _S278 = NoiseSecantClampForward_0(_S275, _S276, _S277);
    DiffPair_float_0 _S279 = { _S278.primal_0, _S278.differential_0 };
    return _S279;
}

DiffPair_float_0 s_fwd_TextureNoise_Fade_0(DiffPair_float_0 dpt_0)
{
    float _S280 = dpt_0.primal_0;
    float _S281 = _S280 * _S280;
    float _S282 = dpt_0.differential_0 * dpt_0.primal_0;
    float _S283 = _S281 * dpt_0.primal_0;
    float _S284 = dpt_0.primal_0 * 6.0f - 15.0f;
    float _S285 = dpt_0.primal_0 * _S284 + 10.0f;
    DiffPair_float_0 _S286 = { _S283 * _S285, ((_S282 + _S282) * dpt_0.primal_0 + dpt_0.differential_0 * _S281) * _S285 + (dpt_0.differential_0 * _S284 + dpt_0.differential_0 * 6.0f * dpt_0.primal_0) * _S283 };
    return _S286;
}

DiffPair_float_0 s_fwd_TextureNoise_Simplex_0(DiffPair_float_0 dpx_12, DiffPair_float_0 dpy_5, DiffPair_float_0 dpz_2, uint seed_7, int period_7)
{
    if(period_7 <= int(0))
    {
        DiffPair_float_0 _S287 = { dpx_12.primal_0, dpx_12.differential_0 };
        DiffPair_float_0 _S288 = { dpy_5.primal_0, dpy_5.differential_0 };
        DiffPair_float_0 _S289 = { dpz_2.primal_0, dpz_2.differential_0 };
        DiffPair_float_0 _S290 = s_fwd_TextureNoise_SimplexRaw_0(_S287, _S288, _S289, seed_7);
        DiffPair_float_0 _S291 = { _S290.primal_0, _S290.differential_0 };
        return _S291;
    }
    float _S292 = float(period_7);
    float px_1 = dpx_12.primal_0 - floor(dpx_12.primal_0 / _S292) * _S292;
    float py_1 = dpy_5.primal_0 - floor(dpy_5.primal_0 / _S292) * _S292;
    float pz_1 = dpz_2.primal_0 - floor(dpz_2.primal_0 / _S292) * _S292;
    DiffPair_float_0 _S293 = { px_1 / _S292, dpx_12.differential_0 / _S292 };
    DiffPair_float_0 _S294 = s_fwd_TextureNoise_Fade_0(_S293);
    DiffPair_float_0 _S295 = { py_1 / _S292, dpy_5.differential_0 / _S292 };
    DiffPair_float_0 _S296 = s_fwd_TextureNoise_Fade_0(_S295);
    DiffPair_float_0 _S297 = { pz_1 / _S292, dpz_2.differential_0 / _S292 };
    DiffPair_float_0 _S298 = s_fwd_TextureNoise_Fade_0(_S297);
    float _S299 = 1.0f - _S298.primal_0;
    float _S300 = 0.0f - _S298.differential_0;
    float _S301 = 1.0f - _S296.primal_0;
    float _S302 = 0.0f - _S296.differential_0;
    float _S303 = 1.0f - _S294.primal_0;
    float _S304 = 0.0f - _S294.differential_0;
    int dz_1 = int(0);
    float sum_4 = 0.0f;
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
        float wz_0;
        float s_diff_wz_0;
        if(dz_1 == int(0))
        {
            wz_0 = _S299;
            s_diff_wz_0 = _S300;
        }
        else
        {
            wz_0 = _S298.primal_0;
            s_diff_wz_0 = _S298.differential_0;
        }
        float sum_5;
        float s_diff_sum_3;
        if(wz_0 == 0.0f)
        {
            sum_5 = sum_4;
            s_diff_sum_3 = s_diff_sum_2;
            dz_1 = dz_1 + int(1);
            sum_4 = sum_5;
            s_diff_sum_2 = s_diff_sum_3;
            continue;
        }
        float _S305 = pz_1 - float(dz_1 * period_7);
        int dy_1 = int(0);
        float sum_6 = sum_4;
        float s_diff_sum_4 = s_diff_sum_2;
        for(;;)
        {
            if(dy_1 < int(2))
            {
            }
            else
            {
                break;
            }
            float wy_0;
            float s_diff_wy_0;
            if(dy_1 == int(0))
            {
                wy_0 = _S301;
                s_diff_wy_0 = _S302;
            }
            else
            {
                wy_0 = _S296.primal_0;
                s_diff_wy_0 = _S296.differential_0;
            }
            if(wy_0 == 0.0f)
            {
                sum_5 = sum_6;
                s_diff_sum_3 = s_diff_sum_4;
                dy_1 = dy_1 + int(1);
                sum_6 = sum_5;
                s_diff_sum_4 = s_diff_sum_3;
                continue;
            }
            float _S306 = wy_0 * wz_0;
            float _S307 = s_diff_wy_0 * wz_0 + s_diff_wz_0 * wy_0;
            float _S308 = py_1 - float(dy_1 * period_7);
            int dx_1 = int(0);
            sum_5 = sum_6;
            s_diff_sum_3 = s_diff_sum_4;
            for(;;)
            {
                if(dx_1 < int(2))
                {
                }
                else
                {
                    break;
                }
                float wx_0;
                float s_diff_wx_0;
                if(dx_1 == int(0))
                {
                    wx_0 = _S303;
                    s_diff_wx_0 = _S304;
                }
                else
                {
                    wx_0 = _S294.primal_0;
                    s_diff_wx_0 = _S294.differential_0;
                }
                if(wx_0 == 0.0f)
                {
                    dx_1 = dx_1 + int(1);
                    continue;
                }
                DiffPair_float_0 _S309 = { px_1 - float(dx_1 * period_7), dpx_12.differential_0 };
                DiffPair_float_0 _S310 = { _S308, dpy_5.differential_0 };
                DiffPair_float_0 _S311 = { _S305, dpz_2.differential_0 };
                DiffPair_float_0 _S312 = s_fwd_TextureNoise_SimplexRaw_0(_S309, _S310, _S311, seed_7);
                float _S313 = _S312.primal_0 * wx_0;
                float s_diff_sum_5 = s_diff_sum_3 + ((_S312.differential_0 * wx_0 + s_diff_wx_0 * _S312.primal_0) * _S306 + _S307 * _S313);
                sum_5 = sum_5 + _S313 * _S306;
                s_diff_sum_3 = s_diff_sum_5;
                dx_1 = dx_1 + int(1);
            }
            dy_1 = dy_1 + int(1);
            sum_6 = sum_5;
            s_diff_sum_4 = s_diff_sum_3;
        }
        sum_5 = sum_6;
        s_diff_sum_3 = s_diff_sum_4;
        dz_1 = dz_1 + int(1);
        sum_4 = sum_5;
        s_diff_sum_2 = s_diff_sum_3;
    }
    DiffPair_float_0 _S314 = { sum_4, s_diff_sum_2 };
    return _S314;
}

DiffPair_float_0 s_fwd_TextureNoise_VoronoiCell_0(DiffPair_float_0 dpx_13, DiffPair_float_0 dpy_6, DiffPair_float_0 dpz_3, uint seed_8, int period_8)
{
    int ix_0 = int(floor(dpx_13.primal_0));
    int iy_0 = int(floor(dpy_6.primal_0));
    int iz_0 = int(floor(dpz_3.primal_0));
    float localX_0 = dpx_13.primal_0 - float(ix_0);
    float localY_0 = dpy_6.primal_0 - float(iy_0);
    float localZ_0 = dpz_3.primal_0 - float(iz_0);
    int _S315 = TextureNoise_Wrap_0(ix_0, period_8);
    int _S316 = TextureNoise_Wrap_0(iy_0, period_8);
    int _S317 = TextureNoise_Wrap_0(iz_0, period_8);
    uint nearestHash_0 = TextureNoise_HashXYZ_0(_S315, _S316, _S317, seed_8);
    float centerX_0 = TextureNoise_Unit_0(nearestHash_0) - localX_0;
    float s_diff_centerX_0 = 0.0f - dpx_13.differential_0;
    float centerY_0 = TextureNoise_Unit_0(TextureNoise_Hash_0(nearestHash_0 ^ 1757159915U)) - localY_0;
    float s_diff_centerY_0 = 0.0f - dpy_6.differential_0;
    float centerZ_0 = TextureNoise_Unit_0(TextureNoise_Hash_0(nearestHash_0 ^ 48610963U)) - localZ_0;
    float s_diff_centerZ_0 = 0.0f - dpz_3.differential_0;
    float _S318 = s_diff_centerX_0 * centerX_0;
    float _S319 = s_diff_centerY_0 * centerY_0;
    float _S320 = s_diff_centerZ_0 * centerZ_0;
    float _S321 = _S318 + _S318 + (_S319 + _S319) + (_S320 + _S320);
    float nearest_0 = centerX_0 * centerX_0 + centerY_0 * centerY_0 + centerZ_0 * centerZ_0;
    float s_diff_nearest_0 = _S321;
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
        float _S322 = float(dz_2) - localZ_0;
        int _S323 = dz_2 + int(1);
        DiffPair_float_0 _S324 = { _S322, s_diff_centerZ_0 };
        DiffPair_float_0 _S325 = { localZ_0 - float(_S323), dpz_3.differential_0 };
        DiffPair_float_0 _S326 = NoiseSecantMaxForward_0(_S324, _S325);
        DiffPair_float_0 _S327 = { 0.0f, 0.0f };
        DiffPair_float_0 _S328 = { _S326.primal_0, _S326.differential_0 };
        float _S329 = NoiseSecantMaxForward_0(_S327, _S328).primal_0;
        float distanceZ_0 = _S329 * _S329;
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
            dz_2 = _S323;
            continue;
        }
        int wrappedZ_0 = TextureNoise_Wrap_0(iz_0 + dz_2, period_8);
        uint _S330 = TextureNoise_Hash_0((uint(wrappedZ_0) * 3407524639U) ^ seed_8);
        int _S331 = (dz_2 + int(2)) * int(25);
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
            float _S332 = float(dy_2) - localY_0;
            int _S333 = dy_2 + int(1);
            DiffPair_float_0 _S334 = { _S332, s_diff_centerY_0 };
            DiffPair_float_0 _S335 = { localY_0 - float(_S333), dpy_6.differential_0 };
            DiffPair_float_0 _S336 = NoiseSecantMaxForward_0(_S334, _S335);
            DiffPair_float_0 _S337 = { _S336.primal_0, _S336.differential_0 };
            float _S338 = NoiseSecantMaxForward_0(_S327, _S337).primal_0;
            float distanceYZ_0 = _S338 * _S338 + distanceZ_0;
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
                dy_2 = _S333;
                continue;
            }
            int wrappedY_0 = TextureNoise_Wrap_0(iy_0 + dy_2, period_8);
            uint _S339 = TextureNoise_Hash_0((uint(wrappedY_0) * 3625334849U) ^ _S330);
            int _S340 = _S331 + (dy_2 + int(2)) * int(5);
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
                float _S341 = float(dx_2) - localX_0;
                int _S342 = dx_2 + int(1);
                DiffPair_float_0 _S343 = { _S341, s_diff_centerX_0 };
                DiffPair_float_0 _S344 = { localX_0 - float(_S342), dpx_13.differential_0 };
                DiffPair_float_0 _S345 = NoiseSecantMaxForward_0(_S343, _S344);
                DiffPair_float_0 _S346 = { _S345.primal_0, _S345.differential_0 };
                float _S347 = NoiseSecantMaxForward_0(_S327, _S346).primal_0;
                if((_S347 * _S347 + distanceYZ_0) > (nearest_1 + 9.99999997475242708e-07f))
                {
                    dx_2 = _S342;
                    continue;
                }
                int _S348 = TextureNoise_Wrap_0(ix_0 + dx_2, period_8);
                uint h_6 = TextureNoise_Hash_0((uint(_S348) * 2376512323U) ^ _S339);
                float a_6 = _S341 + TextureNoise_Unit_0(h_6);
                float b_6 = _S332 + TextureNoise_Unit_0(TextureNoise_Hash_0(h_6 ^ 1757159915U));
                float c_1 = _S322 + TextureNoise_Unit_0(TextureNoise_Hash_0(h_6 ^ 48610963U));
                float _S349 = s_diff_centerX_0 * a_6;
                float _S350 = s_diff_centerY_0 * b_6;
                float _S351 = s_diff_centerZ_0 * c_1;
                float d_0 = a_6 * a_6 + b_6 * b_6 + c_1 * c_1;
                float s_diff_d_0 = _S349 + _S349 + (_S350 + _S350) + (_S351 + _S351);
                int order_0 = _S340 + dx_2 + int(2);
                bool _S352;
                if(d_0 < nearest_1)
                {
                    _S352 = true;
                }
                else
                {
                    if(d_0 == nearest_1)
                    {
                        _S352 = order_0 < nearestOrder_1;
                    }
                    else
                    {
                        _S352 = false;
                    }
                }
                float nearest_3;
                float s_diff_nearest_3;
                int nearestOrder_3;
                uint nearestHash_4;
                if(_S352)
                {
                    nearest_3 = d_0;
                    s_diff_nearest_3 = s_diff_d_0;
                    nearestOrder_3 = order_0;
                    nearestHash_4 = h_6;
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
                dx_2 = _S342;
            }
            nearest_2 = nearest_1;
            s_diff_nearest_2 = s_diff_nearest_1;
            nearestOrder_2 = nearestOrder_1;
            nearestHash_3 = nearestHash_2;
            dy_2 = _S333;
        }
        nearest_1 = nearest_2;
        s_diff_nearest_1 = s_diff_nearest_2;
        nearestOrder_1 = nearestOrder_2;
        nearestHash_2 = nearestHash_3;
        nearest_0 = nearest_1;
        s_diff_nearest_0 = s_diff_nearest_1;
        nearestOrder_0 = nearestOrder_1;
        nearestHash_1 = nearestHash_2;
        dz_2 = _S323;
    }
    DiffPair_float_0 _S353 = { TextureNoise_Unit_0(TextureNoise_Hash_0(nearestHash_1 ^ 3039394381U)) * 2.0f - 1.0f, 0.0f };
    return _S353;
}

void s_fwd_sincos_impl_0(DiffPair_float_0 dpx_14, out DiffPair_float_0 dps_2, out DiffPair_float_0 dpc_0)
{
    DiffPair_float_0 _S354 = { dpx_14.primal_0, dpx_14.differential_0 };
    DiffPair_float_0 _S355 = _d_sin_0(_S354);
    DiffPair_float_0 _S356 = _d_cos_0(_S354);
    dps_2.primal_0 = _S355.primal_0;
    dps_2.differential_0 = _S355.differential_0;
    dpc_0.primal_0 = _S356.primal_0;
    dpc_0.differential_0 = _S356.differential_0;
    return;
}

DiffPair_float_0 s_fwd_TextureNoise_CompactWavelet_0(DiffPair_float_0 dpr2_0)
{
    DiffPair_float_0 _S357 = { 0.0f, 0.0f };
    DiffPair_float_0 _S358 = { 1.0f - dpr2_0.primal_0, 0.0f - dpr2_0.differential_0 };
    DiffPair_float_0 _S359 = NoiseSecantMaxForward_0(_S357, _S358);
    float _S360 = _S359.primal_0;
    float _S361 = _S360 * _S360;
    float _S362 = _S359.differential_0 * _S359.primal_0;
    float _S363 = _S361 * _S359.primal_0;
    float _S364 = 1.0f - 3.66666674613952637f * dpr2_0.primal_0;
    DiffPair_float_0 _S365 = { _S363 * _S364, ((_S362 + _S362) * _S359.primal_0 + _S359.differential_0 * _S361) * _S364 + (0.0f - dpr2_0.differential_0 * 3.66666674613952637f) * _S363 };
    return _S365;
}

DiffPair_float_0 s_fwd_TextureNoise_KernelNoise_0(uint basis_8, DiffPair_float_0 dpx_15, DiffPair_float_0 dpy_7, DiffPair_float_0 dpz_4, uint seed_9, int period_9, DiffPair_float_0 dpdirection_0, DiffPair_float_0 dpanisotropy_0, DiffPair_float_0 dpkernelFrequency_0, DiffPair_float_0 dpphase_0)
{
    int ix_1 = int(floor(dpx_15.primal_0));
    int iy_1 = int(floor(dpy_7.primal_0));
    int iz_1 = int(floor(dpz_4.primal_0));
    float _S366 = dpx_15.primal_0 - float(ix_1);
    float _S367 = dpy_7.primal_0 - float(iy_1);
    float localZ_1 = dpz_4.primal_0 - float(iz_1);
    DiffPair_float_0 _S368 = { dpanisotropy_0.primal_0, dpanisotropy_0.differential_0 };
    DiffPair_float_0 _S369 = { 1.0f, 0.0f };
    DiffPair_float_0 _S370 = { 8.0f, 0.0f };
    DiffPair_float_0 _S371 = NoiseSecantClampForward_0(_S368, _S369, _S370);
    DiffPair_float_0 _S372 = { dpkernelFrequency_0.primal_0, dpkernelFrequency_0.differential_0 };
    DiffPair_float_0 _S373 = { 0.25f, 0.0f };
    DiffPair_float_0 _S374 = NoiseSecantClampForward_0(_S372, _S373, _S370);
    bool directed_0;
    if(basis_8 == 18U)
    {
        directed_0 = true;
    }
    else
    {
        directed_0 = basis_8 == 17U;
    }
    float _S375;
    float _S376;
    if(directed_0)
    {
        _S375 = _S371.primal_0;
        _S376 = _S371.differential_0;
    }
    else
    {
        _S375 = 1.0f;
        _S376 = 0.0f;
    }
    float dirSin_0;
    float s_diff_dirSin_0;
    float dirCos_0;
    float s_diff_dirCos_0;
    if(directed_0)
    {
        DiffPair_float_0 _S377 = { dpdirection_0.primal_0, dpdirection_0.differential_0 };
        DiffPair_float_0 _S378;
        DiffPair_float_0 _S379;
        s_fwd_sincos_impl_0(_S377, _S378, _S379);
        dirSin_0 = _S378.primal_0;
        s_diff_dirSin_0 = _S378.differential_0;
        dirCos_0 = _S379.primal_0;
        s_diff_dirCos_0 = _S379.differential_0;
    }
    else
    {
        dirSin_0 = 0.0f;
        s_diff_dirSin_0 = 0.0f;
        dirCos_0 = 1.0f;
        s_diff_dirCos_0 = 0.0f;
    }
    int _S380 = TextureNoise_Wrap_0(ix_1 - int(1), period_9);
    uint _S381 = uint(_S380) * 2376512323U;
    int _S382 = TextureNoise_Wrap_0(ix_1, period_9);
    uint _S383 = uint(_S382) * 2376512323U;
    int _S384 = TextureNoise_Wrap_0(ix_1 + int(1), period_9);
    uint  _S385[int(3)] = { _S381, _S383, uint(_S384) * 2376512323U };
    int _S386 = TextureNoise_Wrap_0(iy_1 - int(1), period_9);
    uint _S387 = uint(_S386) * 3625334849U;
    int _S388 = TextureNoise_Wrap_0(iy_1, period_9);
    uint _S389 = uint(_S388) * 3625334849U;
    int _S390 = TextureNoise_Wrap_0(iy_1 + int(1), period_9);
    uint  _S391[int(3)] = { _S387, _S389, uint(_S390) * 3625334849U };
    int _S392;
    if(localZ_1 == 0.0f)
    {
        _S392 = int(0);
    }
    else
    {
        _S392 = int(1);
    }
    bool _S393 = basis_8 == 13U;
    bool _S394 = basis_8 == 9U;
    bool _S395 = basis_8 == 12U;
    bool _S396 = !directed_0;
    float _S397 = 6.28318548202514648f * _S374.primal_0;
    float _S398 = _S374.differential_0 * 6.28318548202514648f;
    bool _S399 = basis_8 == 14U;
    bool _S400 = basis_8 == 17U;
    float spots_0 = 0.0f;
    float s_diff_spots_0 = 0.0f;
    int dz_3 = int(-1);
    float real_0 = 0.0f;
    float s_diff_real_0 = 0.0f;
    float imaginary_0 = 0.0f;
    float s_diff_imaginary_0 = 0.0f;
    for(;;)
    {
        if(dz_3 <= _S392)
        {
        }
        else
        {
            break;
        }
        int _S401 = TextureNoise_Wrap_0(iz_1 + dz_3, period_9);
        uint _S402 = TextureNoise_Hash_0((uint(_S401) * 3407524639U) ^ seed_9);
        float _S403 = localZ_1 - float(dz_3);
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
            int _S404 = dy_3 + int(1);
            uint _S405 = TextureNoise_Hash_0((_S391[_S404]) ^ _S402);
            float _S406 = _S367 - float(dy_3);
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
                int _S407 = dx_3 + int(1);
                uint _S408 = TextureNoise_Hash_0((_S385[_S407]) ^ _S405);
                float _S409 = _S366 - float(dx_3);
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
                    uint h_7 = TextureNoise_Hash_0(_S408 + uint(impulse_0) * 2654435769U);
                    float a_7 = _S409 - TextureNoise_Unit_0(h_7);
                    float b_7 = _S406 - TextureNoise_Unit_0(TextureNoise_Hash_0(h_7 ^ 1757159915U));
                    float c_2 = _S403 - TextureNoise_Unit_0(TextureNoise_Hash_0(h_7 ^ 48610963U));
                    float _S410 = dpx_15.differential_0 * a_7;
                    float _S411 = dpy_7.differential_0 * b_7;
                    float _S412 = c_2 * c_2;
                    float _S413 = dpz_4.differential_0 * c_2;
                    float _S414 = _S413 + _S413;
                    float r2_0 = a_7 * a_7 + b_7 * b_7 + _S412;
                    float s_diff_r2_0 = _S410 + _S410 + (_S411 + _S411) + _S414;
                    float real_3;
                    float s_diff_real_3;
                    float imaginary_3;
                    float s_diff_imaginary_3;
                    if(r2_0 >= 1.0f)
                    {
                        real_3 = real_2;
                        s_diff_real_3 = s_diff_real_2;
                        imaginary_3 = imaginary_2;
                        s_diff_imaginary_3 = s_diff_imaginary_2;
                        impulse_0 = impulse_0 + int(1);
                        real_2 = real_3;
                        s_diff_real_2 = s_diff_real_3;
                        imaginary_2 = imaginary_3;
                        s_diff_imaginary_2 = s_diff_imaginary_3;
                        continue;
                    }
                    float t_3 = 1.0f - r2_0;
                    float s_diff_t_0 = 0.0f - s_diff_r2_0;
                    float weight_0 = TextureNoise_Unit_0(TextureNoise_Hash_0(h_7 ^ 3039394381U)) * 2.0f - 1.0f;
                    if(_S394)
                    {
                        DiffPair_float_0 _S415 = { r2_0, s_diff_r2_0 };
                        DiffPair_float_0 _S416 = s_fwd_TextureNoise_CompactWavelet_0(_S415);
                        float s_diff_real_4 = s_diff_real_2 + _S416.differential_0 * weight_0;
                        real_3 = real_2 + weight_0 * _S416.primal_0;
                        s_diff_real_3 = s_diff_real_4;
                        imaginary_3 = imaginary_2;
                        s_diff_imaginary_3 = s_diff_imaginary_2;
                        impulse_0 = impulse_0 + int(1);
                        real_2 = real_3;
                        s_diff_real_2 = s_diff_real_3;
                        imaginary_2 = imaginary_3;
                        s_diff_imaginary_2 = s_diff_imaginary_3;
                        continue;
                    }
                    if(_S395)
                    {
                        float _S417 = weight_0 * t_3;
                        float _S418 = _S417 * t_3;
                        float s_diff_real_5 = s_diff_real_2 + ((s_diff_t_0 * weight_0 * t_3 + s_diff_t_0 * _S417) * t_3 + s_diff_t_0 * _S418);
                        real_3 = real_2 + _S418 * t_3;
                        s_diff_real_3 = s_diff_real_5;
                        imaginary_3 = imaginary_2;
                        s_diff_imaginary_3 = s_diff_imaginary_2;
                        impulse_0 = impulse_0 + int(1);
                        real_2 = real_3;
                        s_diff_real_2 = s_diff_real_3;
                        imaginary_2 = imaginary_3;
                        s_diff_imaginary_2 = s_diff_imaginary_3;
                        continue;
                    }
                    if(_S393)
                    {
                        float radius_0 = 0.20000000298023224f + 0.34999999403953552f * TextureNoise_Unit_0(TextureNoise_Hash_0(h_7 ^ 458671337U));
                        DiffPair_float_0 _S419 = { r2_0, s_diff_r2_0 };
                        DiffPair_float_0 _S420 = NoiseSecantSqrtForward_0(_S419);
                        DiffPair_float_0 _S421 = { radius_0 * 0.60000002384185791f, 0.0f };
                        DiffPair_float_0 _S422 = { radius_0, 0.0f };
                        DiffPair_float_0 _S423 = { _S420.primal_0, _S420.differential_0 };
                        DiffPair_float_0 _S424 = NoiseSecantSmoothForward_0(_S421, _S422, _S423);
                        DiffPair_float_0 _S425 = { spots_2, s_diff_spots_2 };
                        DiffPair_float_0 _S426 = { 1.0f - _S424.primal_0, 0.0f - _S424.differential_0 };
                        DiffPair_float_0 _S427 = NoiseSecantMaxForward_0(_S425, _S426);
                        spots_2 = _S427.primal_0;
                        s_diff_spots_2 = _S427.differential_0;
                        real_3 = real_2;
                        s_diff_real_3 = s_diff_real_2;
                        imaginary_3 = imaginary_2;
                        s_diff_imaginary_3 = s_diff_imaginary_2;
                        impulse_0 = impulse_0 + int(1);
                        real_2 = real_3;
                        s_diff_real_2 = s_diff_real_3;
                        imaginary_2 = imaginary_3;
                        s_diff_imaginary_2 = s_diff_imaginary_3;
                        continue;
                    }
                    float cosAngle_0;
                    float s_diff_cosAngle_0;
                    float sinAngle_0;
                    float s_diff_sinAngle_0;
                    if(_S396)
                    {
                        DiffPair_float_0 _S428 = { 6.28318548202514648f * TextureNoise_Unit_0(TextureNoise_Hash_0(h_7 ^ 458671337U)), 0.0f };
                        DiffPair_float_0 _S429;
                        DiffPair_float_0 _S430;
                        s_fwd_sincos_impl_0(_S428, _S429, _S430);
                        cosAngle_0 = _S430.primal_0;
                        s_diff_cosAngle_0 = _S430.differential_0;
                        sinAngle_0 = _S429.primal_0;
                        s_diff_sinAngle_0 = _S429.differential_0;
                    }
                    else
                    {
                        cosAngle_0 = dirCos_0;
                        s_diff_cosAngle_0 = s_diff_dirCos_0;
                        sinAngle_0 = dirSin_0;
                        s_diff_sinAngle_0 = s_diff_dirSin_0;
                    }
                    float along_0 = a_7 * cosAngle_0 + b_7 * sinAngle_0;
                    float s_diff_along_0 = dpx_15.differential_0 * cosAngle_0 + s_diff_cosAngle_0 * a_7 + (dpy_7.differential_0 * sinAngle_0 + s_diff_sinAngle_0 * b_7);
                    float _S431 = - a_7;
                    float across_0 = _S431 * sinAngle_0 + b_7 * cosAngle_0;
                    float _S432 = s_diff_along_0 * along_0;
                    float _S433 = across_0 * across_0;
                    float _S434 = (- dpx_15.differential_0 * sinAngle_0 + s_diff_sinAngle_0 * _S431 + (dpy_7.differential_0 * cosAngle_0 + s_diff_cosAngle_0 * b_7)) * across_0;
                    DiffPair_float_0 _S435 = { -4.0f * (along_0 * along_0 + _S433 * _S375 + _S412), (_S432 + _S432 + ((_S434 + _S434) * _S375 + _S376 * _S433) + _S414) * -4.0f };
                    DiffPair_float_0 _S436 = _d_exp_0(_S435);
                    float _S437 = _S436.primal_0 * t_3;
                    float envelope_0 = _S437 * t_3;
                    float s_diff_envelope_0 = (_S436.differential_0 * t_3 + s_diff_t_0 * _S436.primal_0) * t_3 + s_diff_t_0 * _S437;
                    float _S438 = _S398 * along_0 + s_diff_along_0 * _S397 + dpphase_0.differential_0;
                    float theta_0 = _S397 * along_0 + dpphase_0.primal_0 + 6.28318548202514648f * TextureNoise_Unit_0(TextureNoise_Hash_0(h_7 ^ 2524612763U));
                    if(_S399)
                    {
                        DiffPair_float_0 _S439 = { theta_0, _S438 };
                        DiffPair_float_0 _S440 = NoiseSecantCosForward_0(_S439);
                        DiffPair_float_0 _S441 = { theta_0 * 1.9299999475479126f + float(h_7 % 17U), _S438 * 1.9299999475479126f };
                        DiffPair_float_0 _S442 = NoiseSecantCosForward_0(_S441);
                        float _S443 = _S440.primal_0 + 0.5f * _S442.primal_0;
                        float s_diff_real_6 = s_diff_real_2 + (s_diff_envelope_0 * _S443 + (_S440.differential_0 + _S442.differential_0 * 0.5f) * envelope_0);
                        real_3 = real_2 + envelope_0 * _S443;
                        s_diff_real_3 = s_diff_real_6;
                        imaginary_3 = imaginary_2;
                        s_diff_imaginary_3 = s_diff_imaginary_2;
                    }
                    else
                    {
                        if(_S400)
                        {
                            DiffPair_float_0 _S444 = { theta_0, _S438 };
                            DiffPair_float_0 _S445;
                            DiffPair_float_0 _S446;
                            s_fwd_sincos_impl_0(_S444, _S445, _S446);
                            float s_diff_real_7 = s_diff_real_2 + (s_diff_envelope_0 * _S446.primal_0 + _S446.differential_0 * envelope_0);
                            float imaginary_4 = imaginary_2 + envelope_0 * _S445.primal_0;
                            float s_diff_imaginary_4 = s_diff_imaginary_2 + (s_diff_envelope_0 * _S445.primal_0 + _S445.differential_0 * envelope_0);
                            real_3 = real_2 + envelope_0 * _S446.primal_0;
                            s_diff_real_3 = s_diff_real_7;
                            imaginary_3 = imaginary_4;
                            s_diff_imaginary_3 = s_diff_imaginary_4;
                        }
                        else
                        {
                            DiffPair_float_0 _S447 = { theta_0, _S438 };
                            DiffPair_float_0 _S448 = NoiseSecantCosForward_0(_S447);
                            float s_diff_real_8 = s_diff_real_2 + (s_diff_envelope_0 * _S448.primal_0 + _S448.differential_0 * envelope_0);
                            real_3 = real_2 + envelope_0 * _S448.primal_0;
                            s_diff_real_3 = s_diff_real_8;
                            imaginary_3 = imaginary_2;
                            s_diff_imaginary_3 = s_diff_imaginary_2;
                        }
                    }
                    impulse_0 = impulse_0 + int(1);
                    real_2 = real_3;
                    s_diff_real_2 = s_diff_real_3;
                    imaginary_2 = imaginary_3;
                    s_diff_imaginary_2 = s_diff_imaginary_3;
                }
                spots_1 = spots_2;
                s_diff_spots_1 = s_diff_spots_2;
                dx_3 = _S407;
                real_1 = real_2;
                s_diff_real_1 = s_diff_real_2;
                imaginary_1 = imaginary_2;
                s_diff_imaginary_1 = s_diff_imaginary_2;
            }
            spots_0 = spots_1;
            s_diff_spots_0 = s_diff_spots_1;
            dy_3 = _S404;
            real_0 = real_1;
            s_diff_real_0 = s_diff_real_1;
            imaginary_0 = imaginary_1;
            s_diff_imaginary_0 = s_diff_imaginary_1;
        }
        dz_3 = dz_3 + int(1);
    }
    if(_S393)
    {
        DiffPair_float_0 _S449 = { spots_0 * 2.0f - 1.0f, s_diff_spots_0 * 2.0f };
        return _S449;
    }
    if(_S400)
    {
        float _S450 = s_diff_real_0 * real_0;
        float _S451 = s_diff_imaginary_0 * imaginary_0;
        DiffPair_float_0 _S452 = { real_0 * real_0 + imaginary_0 * imaginary_0, _S450 + _S450 + (_S451 + _S451) };
        DiffPair_float_0 _S453 = { 9.999999960041972e-13f, 0.0f };
        DiffPair_float_0 _S454 = NoiseSecantMaxForward_0(_S452, _S453);
        DiffPair_float_0 _S455 = { _S454.primal_0, _S454.differential_0 };
        DiffPair_float_0 _S456 = NoiseSecantSqrtForward_0(_S455);
        DiffPair_float_0 _S457 = { real_0 / _S456.primal_0, (s_diff_real_0 * _S456.primal_0 - real_0 * _S456.differential_0) / (_S456.primal_0 * _S456.primal_0) };
        return _S457;
    }
    DiffPair_float_0 _S458 = { real_0, s_diff_real_0 };
    DiffPair_float_0 _S459 = NoiseSecantAbsForward_0(_S458);
    float _S460 = 1.0f + _S459.primal_0;
    DiffPair_float_0 _S461 = { real_0 / _S460, (s_diff_real_0 * _S460 - real_0 * _S459.differential_0) / (_S460 * _S460) };
    return _S461;
}

DiffPair_vectorx3Cfloatx2C3x3E_0 s_fwd_TextureNoise_GradientVector_0(uint h_8)
{
    switch(h_8 % 12U)
    {
    case 0U:
        {
            DiffPair_vectorx3Cfloatx2C3x3E_0 _S462 = { float3(1.0f, 1.0f, 0.0f), float3(0.0f, 0.0f, 0.0f) };
            return _S462;
        }
    case 1U:
        {
            DiffPair_vectorx3Cfloatx2C3x3E_0 _S463 = { float3(-1.0f, 1.0f, 0.0f), float3(0.0f, 0.0f, 0.0f) };
            return _S463;
        }
    case 2U:
        {
            DiffPair_vectorx3Cfloatx2C3x3E_0 _S464 = { float3(1.0f, -1.0f, 0.0f), float3(0.0f, 0.0f, 0.0f) };
            return _S464;
        }
    case 3U:
        {
            DiffPair_vectorx3Cfloatx2C3x3E_0 _S465 = { float3(-1.0f, -1.0f, 0.0f), float3(0.0f, 0.0f, 0.0f) };
            return _S465;
        }
    case 4U:
        {
            DiffPair_vectorx3Cfloatx2C3x3E_0 _S466 = { float3(1.0f, 0.0f, 1.0f), float3(0.0f, 0.0f, 0.0f) };
            return _S466;
        }
    case 5U:
        {
            DiffPair_vectorx3Cfloatx2C3x3E_0 _S467 = { float3(-1.0f, 0.0f, 1.0f), float3(0.0f, 0.0f, 0.0f) };
            return _S467;
        }
    case 6U:
        {
            DiffPair_vectorx3Cfloatx2C3x3E_0 _S468 = { float3(1.0f, 0.0f, -1.0f), float3(0.0f, 0.0f, 0.0f) };
            return _S468;
        }
    case 7U:
        {
            DiffPair_vectorx3Cfloatx2C3x3E_0 _S469 = { float3(-1.0f, 0.0f, -1.0f), float3(0.0f, 0.0f, 0.0f) };
            return _S469;
        }
    case 8U:
        {
            DiffPair_vectorx3Cfloatx2C3x3E_0 _S470 = { float3(0.0f, 1.0f, 1.0f), float3(0.0f, 0.0f, 0.0f) };
            return _S470;
        }
    case 9U:
        {
            DiffPair_vectorx3Cfloatx2C3x3E_0 _S471 = { float3(0.0f, -1.0f, 1.0f), float3(0.0f, 0.0f, 0.0f) };
            return _S471;
        }
    case 10U:
        {
            DiffPair_vectorx3Cfloatx2C3x3E_0 _S472 = { float3(0.0f, 1.0f, -1.0f), float3(0.0f, 0.0f, 0.0f) };
            return _S472;
        }
    default:
        {
            DiffPair_vectorx3Cfloatx2C3x3E_0 _S473 = { float3(0.0f, -1.0f, -1.0f), float3(0.0f, 0.0f, 0.0f) };
            return _S473;
        }
    }
}

DiffPair_vectorx3Cfloatx2C3x3E_0 s_fwd_TextureNoise_PerlinDerivative_0(DiffPair_vectorx3Cfloatx2C3x3E_0 dpp_6, uint seed_10, int period_10)
{
    int3 _S474 = int3(floor(dpp_6.primal_0));
    float3 local_2 = dpp_6.primal_0 - float3(_S474);
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S475 = { local_2, dpp_6.differential_0 };
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S476 = s_fwd_TextureNoise_LatticeFade_0(_S475);
    float3 _S477 = 1.0f - local_2;
    float3 edge_1 = local_2 * _S477;
    float3 s_diff_edge_0 = dpp_6.differential_0 * _S477 + (0.0f - dpp_6.differential_0) * local_2;
    float3 _S478 = 30.0f * edge_1;
    float3 slope_5 = _S478 * edge_1;
    float3 s_diff_slope_0 = s_diff_edge_0 * 30.0f * edge_1 + s_diff_edge_0 * _S478;
    int x0_1 = TextureNoise_Wrap_0(_S474.x, period_10);
    int y0_1 = TextureNoise_Wrap_0(_S474.y, period_10);
    int z0_1 = TextureNoise_Wrap_0(_S474.z, period_10);
    int x1_2 = x0_1 + int(1);
    int y1_2 = y0_1 + int(1);
    int z1_2 = z0_1 + int(1);
    int x1_3;
    int y1_3;
    int z1_3;
    if(period_10 > int(0))
    {
        if(x1_2 >= period_10)
        {
            x1_3 = int(0);
        }
        else
        {
            x1_3 = x1_2;
        }
        if(y1_2 >= period_10)
        {
            y1_3 = int(0);
        }
        else
        {
            y1_3 = y1_2;
        }
        if(z1_2 >= period_10)
        {
            z1_3 = int(0);
        }
        else
        {
            z1_3 = z1_2;
        }
    }
    else
    {
        x1_3 = x1_2;
        y1_3 = y1_2;
        z1_3 = z1_2;
    }
    uint  _S479[int(2)] = { uint(x0_1) * 2376512323U, uint(x1_3) * 2376512323U };
    uint  _S480[int(2)] = { uint(y0_1) * 3625334849U, uint(y1_3) * 3625334849U };
    uint  _S481[int(2)] = { uint(z0_1) * 3407524639U, uint(z1_3) * 3407524639U };
    float3 _S482 = (float3)0.0f;
    float3 _S483 = (float3)0.0f;
    float _S484 = _S476.primal_0.z;
    float _S485 = _S476.differential_0.z;
    bool _S486;
    if(_S484 == 0.0f)
    {
        _S486 = (slope_5.z) == 0.0f;
    }
    else
    {
        _S486 = false;
    }
    if(_S486)
    {
        x1_3 = int(1);
    }
    else
    {
        x1_3 = int(2);
    }
    float _S487 = 1.0f - _S484;
    float _S488 = 0.0f - _S485;
    float _S489 = slope_5.z;
    float _S490 = s_diff_slope_0.z;
    float _S491 = local_2.z;
    float _S492 = dpp_6.differential_0.z;
    float _S493 = _S476.primal_0.y;
    float _S494 = _S476.differential_0.y;
    float _S495 = 1.0f - _S493;
    float _S496 = 0.0f - _S494;
    float _S497 = slope_5.y;
    float _S498 = s_diff_slope_0.y;
    float _S499 = local_2.y;
    float _S500 = dpp_6.differential_0.y;
    float _S501 = local_2.x;
    float _S502 = dpp_6.differential_0.x;
    float _S503 = _S476.primal_0.x;
    float _S504 = _S476.differential_0.x;
    float _S505 = 1.0f - _S503;
    float _S506 = 0.0f - _S504;
    float _S507 = slope_5.x;
    float _S508 = s_diff_slope_0.x;
    int dz_4 = int(0);
    float value_12 = 0.0f;
    float s_diff_value_1 = 0.0f;
    float3 derivative_5 = _S482;
    float3 s_diff_derivative_0 = _S483;
    for(;;)
    {
        if(dz_4 < x1_3)
        {
        }
        else
        {
            break;
        }
        uint _S509 = TextureNoise_Hash_0((_S481[dz_4]) ^ seed_10);
        bool _S510 = dz_4 == int(0);
        float _S511;
        float _S512;
        if(_S510)
        {
            _S511 = _S487;
            _S512 = _S488;
        }
        else
        {
            _S511 = _S484;
            _S512 = _S485;
        }
        float _S513;
        if(_S510)
        {
            _S513 = -1.0f;
        }
        else
        {
            _S513 = 1.0f;
        }
        float _S514 = _S513 * _S489;
        float _S515 = _S490 * _S513;
        float _S516 = _S491 - float(dz_4);
        int dy_4 = int(0);
        for(;;)
        {
            if(dy_4 < int(2))
            {
            }
            else
            {
                break;
            }
            uint _S517 = TextureNoise_Hash_0((_S480[dy_4]) ^ _S509);
            bool _S518 = dy_4 == int(0);
            float _S519;
            float _S520;
            if(_S518)
            {
                _S519 = _S495;
                _S520 = _S496;
            }
            else
            {
                _S519 = _S493;
                _S520 = _S494;
            }
            float _S521;
            if(_S518)
            {
                _S521 = -1.0f;
            }
            else
            {
                _S521 = 1.0f;
            }
            float _S522 = _S521 * _S497;
            float _S523 = _S498 * _S521;
            float _S524 = _S499 - float(dy_4);
            int dx_4 = int(0);
            float value_13 = value_12;
            float s_diff_value_2 = s_diff_value_1;
            float3 derivative_6 = derivative_5;
            float3 s_diff_derivative_1 = s_diff_derivative_0;
            for(;;)
            {
                if(dx_4 < int(2))
                {
                }
                else
                {
                    break;
                }
                DiffPair_vectorx3Cfloatx2C3x3E_0 _S525 = s_fwd_TextureNoise_GradientVector_0(TextureNoise_Hash_0((_S479[dx_4]) ^ _S517));
                DiffPair_vectorx3Cfloatx2C3x3E_0 _S526 = { _S525.primal_0, _S525.differential_0 };
                DiffPair_vectorx3Cfloatx2C3x3E_0 _S527 = { float3(_S501 - float(dx_4), _S524, _S516), float3(_S502, _S500, _S492) };
                DiffPair_float_0 _S528 = _d_dot_0(_S526, _S527);
                bool _S529 = dx_4 == int(0);
                float wx_1;
                float s_diff_wx_1;
                if(_S529)
                {
                    wx_1 = _S505;
                    s_diff_wx_1 = _S506;
                }
                else
                {
                    wx_1 = _S503;
                    s_diff_wx_1 = _S504;
                }
                float _S530;
                if(_S529)
                {
                    _S530 = -1.0f;
                }
                else
                {
                    _S530 = 1.0f;
                }
                float sx_0 = _S530 * _S507;
                float _S531 = wx_1 * _S519;
                float weight_1 = _S531 * _S511;
                float s_diff_weight_0 = (s_diff_wx_1 * _S519 + _S520 * wx_1) * _S511 + _S512 * _S531;
                float value_14 = value_13 + _S528.primal_0 * weight_1;
                float s_diff_value_3 = s_diff_value_2 + (_S528.differential_0 * weight_1 + s_diff_weight_0 * _S528.primal_0);
                float _S532 = sx_0 * _S519;
                float _S533 = _S522 * wx_1;
                float _S534 = _S514 * wx_1;
                float3 _S535 = float3(_S532 * _S511, _S533 * _S511, _S534 * _S519);
                float3 derivative_7 = derivative_6 + (_S525.primal_0 * weight_1 + _S528.primal_0 * _S535);
                float3 s_diff_derivative_2 = s_diff_derivative_1 + (_S525.differential_0 * weight_1 + s_diff_weight_0 * _S525.primal_0 + (_S528.differential_0 * _S535 + float3((_S508 * _S530 * _S519 + _S520 * sx_0) * _S511 + _S512 * _S532, (_S523 * wx_1 + s_diff_wx_1 * _S522) * _S511 + _S512 * _S533, (_S515 * wx_1 + s_diff_wx_1 * _S514) * _S519 + _S520 * _S534) * _S528.primal_0));
                dx_4 = dx_4 + int(1);
                value_13 = value_14;
                s_diff_value_2 = s_diff_value_3;
                derivative_6 = derivative_7;
                s_diff_derivative_1 = s_diff_derivative_2;
            }
            dy_4 = dy_4 + int(1);
            value_12 = value_13;
            s_diff_value_1 = s_diff_value_2;
            derivative_5 = derivative_6;
            s_diff_derivative_0 = s_diff_derivative_1;
        }
        dz_4 = dz_4 + int(1);
    }
    DiffPair_float_0 _S536 = { value_12 * 0.94999998807907104f, s_diff_value_1 * 0.94999998807907104f };
    if((NoiseSecantAbsForward_0(_S536).primal_0) >= 1.0f)
    {
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S537 = { _S482, _S483 };
        return _S537;
    }
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S538 = { derivative_5 * 0.94999998807907104f, s_diff_derivative_0 * 0.94999998807907104f };
    return _S538;
}

DiffPair_vectorx3Cfloatx2C3x3E_0 s_fwd_TextureNoise_CurlVector_0(DiffPair_float_0 dpx_16, DiffPair_float_0 dpy_8, DiffPair_float_0 dpz_5, uint seed_11, int period_11)
{
    uint sy_0 = seed_11 ^ 1757159915U;
    uint sz_0 = seed_11 ^ 48610963U;
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S539 = { float3(dpx_16.primal_0, dpy_8.primal_0, dpz_5.primal_0), float3(dpx_16.differential_0, dpy_8.differential_0, dpz_5.differential_0) };
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S540 = s_fwd_TextureNoise_PerlinDerivative_0(_S539, seed_11, period_11);
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S541 = s_fwd_TextureNoise_PerlinDerivative_0(_S539, sy_0, period_11);
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S542 = s_fwd_TextureNoise_PerlinDerivative_0(_S539, sz_0, period_11);
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S543 = { float3(_S542.primal_0.y - _S541.primal_0.z, _S540.primal_0.z - _S542.primal_0.x, _S541.primal_0.x - _S540.primal_0.y), float3(_S542.differential_0.y - _S541.differential_0.z, _S540.differential_0.z - _S542.differential_0.x, _S541.differential_0.x - _S540.differential_0.y) };
    return _S543;
}

DiffPair_float_0 s_fwd_TextureNoise_Perlin_0(DiffPair_float_0 dpx_17, DiffPair_float_0 dpy_9, DiffPair_float_0 dpz_6, uint seed_12, int period_12)
{
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S544 = { float3(dpx_17.primal_0, dpy_9.primal_0, dpz_6.primal_0), float3(dpx_17.differential_0, dpy_9.differential_0, dpz_6.differential_0) };
    DiffPair_float_0 _S545 = s_fwd_TextureNoise_LatticeBasisNoise_0(0U, _S544, seed_12, period_12);
    DiffPair_float_0 _S546 = { _S545.primal_0, _S545.differential_0 };
    return _S546;
}

DiffPair_float_0 s_fwd_TextureNoise_Spectral_0(DiffPair_float_0 dpx_18, DiffPair_float_0 dpy_10, DiffPair_float_0 dpz_7, uint seed_13, int period_13, bool harmonic_0)
{
    float sum_7;
    float s_diff_sum_6;
    float norm_0;
    float a_8;
    float b_8;
    float c_3;
    int wave_0;
    bool _S547;
    if(harmonic_0)
    {
        uint fundamental_0 = TextureNoise_Hash_0(seed_13);
        float a_9 = TextureNoise_Unit_0(fundamental_0) * 2.0f - 1.0f;
        float b_9 = TextureNoise_Unit_0(TextureNoise_Hash_0(fundamental_0 ^ 1757159915U)) * 2.0f - 1.0f;
        float c_4 = TextureNoise_Unit_0(TextureNoise_Hash_0(fundamental_0 ^ 48610963U)) * 2.0f - 1.0f;
        if(period_13 > int(0))
        {
            float _S548 = float(period_13);
            float invPeriod_0 = 1.0f / _S548;
            float a_10 = floor(a_9 * _S548 + 0.5f) * invPeriod_0;
            float b_10 = floor(b_9 * _S548 + 0.5f) * invPeriod_0;
            float c_5 = floor(c_4 * _S548 + 0.5f) * invPeriod_0;
            if(a_10 == 0.0f)
            {
                _S547 = b_10 == 0.0f;
            }
            else
            {
                _S547 = false;
            }
            if(_S547)
            {
                _S547 = c_5 == 0.0f;
            }
            else
            {
                _S547 = false;
            }
            if(_S547)
            {
                a_8 = invPeriod_0;
            }
            else
            {
                a_8 = a_10;
            }
            b_8 = b_10;
            c_3 = c_5;
        }
        else
        {
            a_8 = a_9;
            b_8 = b_9;
            c_3 = c_4;
        }
        float _S549 = 6.28318548202514648f * (a_8 * dpx_18.primal_0 + b_8 * dpy_10.primal_0 + c_3 * dpz_7.primal_0);
        float _S550 = (dpx_18.differential_0 * a_8 + dpy_10.differential_0 * b_8 + dpz_7.differential_0 * c_3) * 6.28318548202514648f;
        wave_0 = int(0);
        sum_7 = 0.0f;
        s_diff_sum_6 = 0.0f;
        norm_0 = 0.0f;
        for(;;)
        {
            if(wave_0 < int(16))
            {
            }
            else
            {
                break;
            }
            int _S551 = wave_0 + int(1);
            float multiple_0 = float(_S551);
            float amplitude_2 = 1.0f / (multiple_0 * multiple_0);
            DiffPair_float_0 _S552 = { multiple_0 * _S549 + 6.28318548202514648f * TextureNoise_Unit_0(TextureNoise_Hash_0(seed_13 + uint(wave_0) * 7919U)), _S550 * multiple_0 };
            DiffPair_float_0 _S553 = NoiseSecantSinForward_0(_S552);
            float sum_8 = sum_7 + _S553.primal_0 * amplitude_2;
            float s_diff_sum_7 = s_diff_sum_6 + _S553.differential_0 * amplitude_2;
            float norm_1 = norm_0 + amplitude_2;
            wave_0 = _S551;
            sum_7 = sum_8;
            s_diff_sum_6 = s_diff_sum_7;
            norm_0 = norm_1;
        }
        DiffPair_float_0 _S554 = { sum_7 / norm_0, s_diff_sum_6 * norm_0 / (norm_0 * norm_0) };
        return _S554;
    }
    bool _S555 = period_13 > int(0);
    float _S556;
    if(_S555)
    {
        _S556 = 1.0f / float(period_13);
    }
    else
    {
        _S556 = 0.0f;
    }
    float _S557 = float(period_13);
    wave_0 = int(0);
    sum_7 = 0.0f;
    s_diff_sum_6 = 0.0f;
    norm_0 = 0.0f;
    for(;;)
    {
        if(wave_0 < int(16))
        {
        }
        else
        {
            break;
        }
        uint _S558 = uint(wave_0);
        uint h_9 = TextureNoise_Hash_0(seed_13 + _S558 * 1013U);
        float a_11 = TextureNoise_Unit_0(h_9) * 2.0f - 1.0f;
        float b_11 = TextureNoise_Unit_0(TextureNoise_Hash_0(h_9 ^ 1757159915U)) * 2.0f - 1.0f;
        float c_6 = TextureNoise_Unit_0(TextureNoise_Hash_0(h_9 ^ 48610963U)) * 2.0f - 1.0f;
        if(_S555)
        {
            float a_12 = floor(a_11 * _S557 + 0.5f) * _S556;
            float b_12 = floor(b_11 * _S557 + 0.5f) * _S556;
            float c_7 = floor(c_6 * _S557 + 0.5f) * _S556;
            if(a_12 == 0.0f)
            {
                _S547 = b_12 == 0.0f;
            }
            else
            {
                _S547 = false;
            }
            bool _S559;
            if(_S547)
            {
                _S559 = c_7 == 0.0f;
            }
            else
            {
                _S559 = false;
            }
            if(_S559)
            {
                a_8 = _S556;
            }
            else
            {
                a_8 = a_12;
            }
            b_8 = b_12;
            c_3 = c_7;
        }
        else
        {
            a_8 = a_11;
            b_8 = b_11;
            c_3 = c_6;
        }
        DiffPair_float_0 _S560 = { 6.28318548202514648f * (a_8 * dpx_18.primal_0 + b_8 * dpy_10.primal_0 + c_3 * dpz_7.primal_0) + 6.28318548202514648f * TextureNoise_Unit_0(TextureNoise_Hash_0(seed_13 + _S558 * 7919U)), (dpx_18.differential_0 * a_8 + dpy_10.differential_0 * b_8 + dpz_7.differential_0 * c_3) * 6.28318548202514648f };
        DiffPair_float_0 _S561 = NoiseSecantSinForward_0(_S560);
        float sum_9 = sum_7 + _S561.primal_0;
        float s_diff_sum_8 = s_diff_sum_6 + _S561.differential_0;
        float norm_2 = norm_0 + 1.0f;
        wave_0 = wave_0 + int(1);
        sum_7 = sum_9;
        s_diff_sum_6 = s_diff_sum_8;
        norm_0 = norm_2;
    }
    DiffPair_float_0 _S562 = { sum_7 / norm_0, s_diff_sum_6 * norm_0 / (norm_0 * norm_0) };
    return _S562;
}

DiffPair_float_0 s_fwd_TextureNoise_Flow_0(DiffPair_float_0 dpx_19, DiffPair_float_0 dpy_11, DiffPair_float_0 dpz_8, uint seed_14, int period_14, DiffPair_float_0 dpphase_1)
{
    int ix_2 = int(floor(dpx_19.primal_0));
    int iy_2 = int(floor(dpy_11.primal_0));
    int iz_2 = int(floor(dpz_8.primal_0));
    float a_13 = dpx_19.primal_0 - float(ix_2);
    float b_13 = dpy_11.primal_0 - float(iy_2);
    float c_8 = dpz_8.primal_0 - float(iz_2);
    DiffPair_float_0 _S563 = { a_13, dpx_19.differential_0 };
    DiffPair_float_0 _S564 = s_fwd_TextureNoise_Fade_0(_S563);
    DiffPair_float_0 _S565 = { b_13, dpy_11.differential_0 };
    DiffPair_float_0 _S566 = s_fwd_TextureNoise_Fade_0(_S565);
    DiffPair_float_0 _S567 = { c_8, dpz_8.differential_0 };
    DiffPair_float_0 _S568 = s_fwd_TextureNoise_Fade_0(_S567);
    DiffPair_float_0 _S569 = { dpphase_1.primal_0, dpphase_1.differential_0 };
    DiffPair_float_0 _S570;
    DiffPair_float_0 _S571;
    s_fwd_sincos_impl_0(_S569, _S570, _S571);
    DiffPair_float_0 _S572 = _S570;
    DiffPair_float_0 _S573 = _S571;
    int x0_2 = TextureNoise_Wrap_0(ix_2, period_14);
    int y0_2 = TextureNoise_Wrap_0(iy_2, period_14);
    int z0_2 = TextureNoise_Wrap_0(iz_2, period_14);
    int x1_4 = x0_2 + int(1);
    int y1_4 = y0_2 + int(1);
    int z1_4 = z0_2 + int(1);
    int x1_5;
    int y1_5;
    int z1_5;
    if(period_14 > int(0))
    {
        if(x1_4 >= period_14)
        {
            x1_5 = int(0);
        }
        else
        {
            x1_5 = x1_4;
        }
        if(y1_4 >= period_14)
        {
            y1_5 = int(0);
        }
        else
        {
            y1_5 = y1_4;
        }
        if(z1_4 >= period_14)
        {
            z1_5 = int(0);
        }
        else
        {
            z1_5 = z1_4;
        }
    }
    else
    {
        x1_5 = x1_4;
        y1_5 = y1_4;
        z1_5 = z1_4;
    }
    uint mx0_1 = uint(x0_2) * 2376512323U;
    uint mx1_1 = uint(x1_5) * 2376512323U;
    uint my0_1 = uint(y0_2) * 3625334849U;
    uint my1_1 = uint(y1_5) * 3625334849U;
    uint hz0_1 = TextureNoise_Hash_0((uint(z0_2) * 3407524639U) ^ seed_14);
    uint hy00_1 = TextureNoise_Hash_0(my0_1 ^ hz0_1);
    uint hy10_1 = TextureNoise_Hash_0(my1_1 ^ hz0_1);
    float _S574 = _S573.primal_0 * a_13;
    float _S575 = dpx_19.differential_0 * _S573.primal_0;
    float _S576 = _S573.differential_0 * a_13 + _S575;
    float _S577 = _S572.primal_0 * b_13;
    float _S578 = dpy_11.differential_0 * _S572.primal_0;
    float _S579 = _S572.differential_0 * b_13 + _S578;
    float r00x_0 = _S574 + _S577;
    float _S580 = - _S572.primal_0;
    float _S581 = - _S572.differential_0;
    float _S582 = _S580 * a_13;
    float _S583 = dpx_19.differential_0 * _S580;
    float _S584 = _S581 * a_13 + _S583;
    float _S585 = _S573.primal_0 * b_13;
    float _S586 = dpy_11.differential_0 * _S573.primal_0;
    float _S587 = _S573.differential_0 * b_13 + _S586;
    float r00y_0 = _S582 + _S585;
    float _S588 = a_13 - 1.0f;
    float _S589 = _S573.primal_0 * _S588;
    float _S590 = _S573.differential_0 * _S588 + _S575;
    float r10x_0 = _S589 + _S577;
    float _S591 = _S580 * _S588;
    float _S592 = _S581 * _S588 + _S583;
    float r10y_0 = _S591 + _S585;
    float _S593 = b_13 - 1.0f;
    float _S594 = _S572.primal_0 * _S593;
    float _S595 = _S572.differential_0 * _S593 + _S578;
    float r01x_0 = _S574 + _S594;
    float _S596 = _S573.primal_0 * _S593;
    float _S597 = _S573.differential_0 * _S593 + _S586;
    float r01y_0 = _S582 + _S596;
    float r11x_0 = _S589 + _S594;
    float r11y_0 = _S591 + _S596;
    float3 _S598 = float3(_S576 + _S579, _S584 + _S587, dpz_8.differential_0);
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S599 = { float3(r00x_0, r00y_0, c_8), _S598 };
    DiffPair_float_0 _S600 = s_fwd_TextureNoise_GradientDot_0(TextureNoise_Hash_0(mx0_1 ^ hy00_1), _S599);
    float3 _S601 = float3(_S590 + _S579, _S592 + _S587, dpz_8.differential_0);
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S602 = { float3(r10x_0, r10y_0, c_8), _S601 };
    DiffPair_float_0 _S603 = s_fwd_TextureNoise_GradientDot_0(TextureNoise_Hash_0(mx1_1 ^ hy00_1), _S602);
    float3 _S604 = float3(_S576 + _S595, _S584 + _S597, dpz_8.differential_0);
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S605 = { float3(r01x_0, r01y_0, c_8), _S604 };
    DiffPair_float_0 _S606 = s_fwd_TextureNoise_GradientDot_0(TextureNoise_Hash_0(mx0_1 ^ hy10_1), _S605);
    float3 _S607 = float3(_S590 + _S595, _S592 + _S597, dpz_8.differential_0);
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S608 = { float3(r11x_0, r11y_0, c_8), _S607 };
    DiffPair_float_0 _S609 = s_fwd_TextureNoise_GradientDot_0(TextureNoise_Hash_0(mx1_1 ^ hy10_1), _S608);
    DiffPair_vectorx3Cfloatx2C4x3E_0 _S610 = { float4(_S600.primal_0, _S603.primal_0, _S606.primal_0, _S609.primal_0), float4(_S600.differential_0, _S603.differential_0, _S606.differential_0, _S609.differential_0) };
    DiffPair_vectorx3Cfloatx2C2x3E_0 _S611 = { float2(_S564.primal_0, _S566.primal_0), float2(_S564.differential_0, _S566.differential_0) };
    DiffPair_float_0 _S612 = s_fwd_TextureNoise_LatticeBilinear_0(_S610, _S611);
    if((_S568.primal_0) == 0.0f)
    {
        DiffPair_float_0 _S613 = { _S612.primal_0 * 0.94999998807907104f, _S612.differential_0 * 0.94999998807907104f };
        DiffPair_float_0 _S614 = { -1.0f, 0.0f };
        DiffPair_float_0 _S615 = { 1.0f, 0.0f };
        DiffPair_float_0 _S616 = NoiseSecantClampForward_0(_S613, _S614, _S615);
        DiffPair_float_0 _S617 = { _S616.primal_0, _S616.differential_0 };
        return _S617;
    }
    uint hz1_1 = TextureNoise_Hash_0((uint(z1_5) * 3407524639U) ^ seed_14);
    uint hy01_1 = TextureNoise_Hash_0(my0_1 ^ hz1_1);
    uint hy11_1 = TextureNoise_Hash_0(my1_1 ^ hz1_1);
    float c1_0 = c_8 - 1.0f;
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S618 = { float3(r00x_0, r00y_0, c1_0), _S598 };
    DiffPair_float_0 _S619 = s_fwd_TextureNoise_GradientDot_0(TextureNoise_Hash_0(mx0_1 ^ hy01_1), _S618);
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S620 = { float3(r10x_0, r10y_0, c1_0), _S601 };
    DiffPair_float_0 _S621 = s_fwd_TextureNoise_GradientDot_0(TextureNoise_Hash_0(mx1_1 ^ hy01_1), _S620);
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S622 = { float3(r01x_0, r01y_0, c1_0), _S604 };
    DiffPair_float_0 _S623 = s_fwd_TextureNoise_GradientDot_0(TextureNoise_Hash_0(mx0_1 ^ hy11_1), _S622);
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S624 = { float3(r11x_0, r11y_0, c1_0), _S607 };
    DiffPair_float_0 _S625 = s_fwd_TextureNoise_GradientDot_0(TextureNoise_Hash_0(mx1_1 ^ hy11_1), _S624);
    DiffPair_vectorx3Cfloatx2C4x3E_0 _S626 = { float4(_S619.primal_0, _S621.primal_0, _S623.primal_0, _S625.primal_0), float4(_S619.differential_0, _S621.differential_0, _S623.differential_0, _S625.differential_0) };
    DiffPair_float_0 _S627 = s_fwd_TextureNoise_LatticeBilinear_0(_S626, _S611);
    DiffPair_float_0 _S628 = { _S612.primal_0, _S612.differential_0 };
    DiffPair_float_0 _S629 = { _S627.primal_0, _S627.differential_0 };
    DiffPair_float_0 _S630 = { _S568.primal_0, _S568.differential_0 };
    DiffPair_float_0 _S631 = _d_lerp_1(_S628, _S629, _S630);
    DiffPair_float_0 _S632 = { _S631.primal_0 * 0.94999998807907104f, _S631.differential_0 * 0.94999998807907104f };
    DiffPair_float_0 _S633 = { -1.0f, 0.0f };
    DiffPair_float_0 _S634 = { 1.0f, 0.0f };
    DiffPair_float_0 _S635 = NoiseSecantClampForward_0(_S632, _S633, _S634);
    DiffPair_float_0 _S636 = { _S635.primal_0, _S635.differential_0 };
    return _S636;
}

DiffPair_float_0 s_fwd_TextureNoise_BasisNoiseConfigured_0(uint basis_9, DiffPair_float_0 dpx_20, DiffPair_float_0 dpy_12, DiffPair_float_0 dpz_9, uint seed_15, int period_15, DiffPair_float_0 dpdirection_1, DiffPair_float_0 dpanisotropy_1, DiffPair_float_0 dpkernelFrequency_1, DiffPair_float_0 dpphase_2)
{
    switch(basis_9)
    {
    case 1U:
        {
            DiffPair_float_0 _S637 = { dpx_20.primal_0, dpx_20.differential_0 };
            DiffPair_float_0 _S638 = { dpy_12.primal_0, dpy_12.differential_0 };
            DiffPair_float_0 _S639 = { dpz_9.primal_0, dpz_9.differential_0 };
            DiffPair_float_0 _S640 = s_fwd_TextureNoise_ValueNoise_0(_S637, _S638, _S639, seed_15, period_15);
            DiffPair_float_0 _S641 = { _S640.primal_0, _S640.differential_0 };
            return _S641;
        }
    case 2U:
    case 3U:
        {
            DiffPair_vectorx3Cfloatx2C3x3E_0 _S642 = { float3(dpx_20.primal_0, dpy_12.primal_0, dpz_9.primal_0), float3(dpx_20.differential_0, dpy_12.differential_0, dpz_9.differential_0) };
            DiffPair_float_0 _S643 = s_fwd_TextureNoise_LatticeBasisNoise_0(basis_9, _S642, seed_15, period_15);
            DiffPair_float_0 _S644 = { _S643.primal_0, _S643.differential_0 };
            return _S644;
        }
    case 4U:
        {
            int ix_3 = int(floor(dpx_20.primal_0));
            int iy_3 = int(floor(dpy_12.primal_0));
            int iz_3 = int(floor(dpz_9.primal_0));
            int _S645 = TextureNoise_Wrap_0(ix_3, period_15);
            int _S646 = TextureNoise_Wrap_0(iy_3, period_15);
            int _S647 = TextureNoise_Wrap_0(iz_3, period_15);
            DiffPair_float_0 _S648 = { TextureNoise_Unit_0(TextureNoise_HashXYZ_0(int((dpx_20.primal_0 - float(ix_3)) * 256.0f), int((dpy_12.primal_0 - float(iy_3)) * 256.0f), int((dpz_9.primal_0 - float(iz_3)) * 256.0f), TextureNoise_HashXYZ_0(_S645, _S646, _S647, seed_15))) * 2.0f - 1.0f, 0.0f };
            return _S648;
        }
    case 5U:
        {
            DiffPair_float_0 _S649 = { dpx_20.primal_0, dpx_20.differential_0 };
            DiffPair_float_0 _S650 = { dpy_12.primal_0, dpy_12.differential_0 };
            DiffPair_float_0 _S651 = { dpz_9.primal_0, dpz_9.differential_0 };
            DiffPair_float_0 _S652 = s_fwd_TextureNoise_Simplex_0(_S649, _S650, _S651, seed_15, period_15);
            DiffPair_float_0 _S653 = { _S652.primal_0, _S652.differential_0 };
            return _S653;
        }
    case 6U:
        {
            DiffPair_float_0 _S654 = { dpx_20.primal_0, dpx_20.differential_0 };
            DiffPair_float_0 _S655 = { dpy_12.primal_0, dpy_12.differential_0 };
            DiffPair_float_0 _S656 = { dpz_9.primal_0, dpz_9.differential_0 };
            DiffPair_float_0 _S657 = s_fwd_TextureNoise_VoronoiCell_0(_S654, _S655, _S656, seed_15, period_15);
            DiffPair_float_0 _S658 = { _S657.primal_0, _S657.differential_0 };
            return _S658;
        }
    case 7U:
        {
            int _S659 = TextureNoise_Wrap_0(int(floor(dpx_20.primal_0)), period_15);
            int _S660 = TextureNoise_Wrap_0(int(floor(dpy_12.primal_0)), period_15);
            int _S661 = TextureNoise_Wrap_0(int(floor(dpz_9.primal_0)), period_15);
            DiffPair_float_0 _S662 = { TextureNoise_Unit_0(TextureNoise_HashXYZ_0(_S659, _S660, _S661, seed_15)) * 2.0f - 1.0f, 0.0f };
            return _S662;
        }
    case 8U:
    case 18U:
    case 9U:
    case 12U:
    case 13U:
    case 14U:
    case 17U:
        {
            DiffPair_float_0 _S663 = { dpx_20.primal_0, dpx_20.differential_0 };
            DiffPair_float_0 _S664 = { dpy_12.primal_0, dpy_12.differential_0 };
            DiffPair_float_0 _S665 = { dpz_9.primal_0, dpz_9.differential_0 };
            DiffPair_float_0 _S666 = { dpdirection_1.primal_0, dpdirection_1.differential_0 };
            DiffPair_float_0 _S667 = { dpanisotropy_1.primal_0, dpanisotropy_1.differential_0 };
            DiffPair_float_0 _S668 = { dpkernelFrequency_1.primal_0, dpkernelFrequency_1.differential_0 };
            DiffPair_float_0 _S669 = { dpphase_2.primal_0, dpphase_2.differential_0 };
            DiffPair_float_0 _S670 = s_fwd_TextureNoise_KernelNoise_0(basis_9, _S663, _S664, _S665, seed_15, period_15, _S666, _S667, _S668, _S669);
            DiffPair_float_0 _S671 = { _S670.primal_0, _S670.differential_0 };
            return _S671;
        }
    case 10U:
        {
            DiffPair_float_0 _S672 = { dpx_20.primal_0, dpx_20.differential_0 };
            DiffPair_float_0 _S673 = { dpy_12.primal_0, dpy_12.differential_0 };
            DiffPair_float_0 _S674 = { dpz_9.primal_0, dpz_9.differential_0 };
            DiffPair_vectorx3Cfloatx2C3x3E_0 _S675 = s_fwd_TextureNoise_CurlVector_0(_S672, _S673, _S674, seed_15, period_15);
            DiffPair_float_0 _S676 = { _S675.primal_0[int(2)], _S675.differential_0[int(2)] };
            DiffPair_float_0 _S677 = NoiseSecantAbsForward_0(_S676);
            float _S678 = 1.0f + _S677.primal_0;
            DiffPair_float_0 _S679 = { _S675.primal_0[int(2)] / _S678, (_S675.differential_0[int(2)] * _S678 - _S675.primal_0[int(2)] * _S677.differential_0) / (_S678 * _S678) };
            return _S679;
        }
    case 11U:
        {
            DiffPair_float_0 _S680 = { dpx_20.primal_0, dpx_20.differential_0 };
            DiffPair_float_0 _S681 = { dpy_12.primal_0, dpy_12.differential_0 };
            DiffPair_float_0 _S682 = { dpz_9.primal_0, dpz_9.differential_0 };
            DiffPair_float_0 _S683 = s_fwd_TextureNoise_ValueNoise_0(_S680, _S681, _S682, seed_15, period_15);
            DiffPair_float_0 _S684 = s_fwd_TextureNoise_Perlin_0(_S680, _S681, _S682, seed_15, period_15);
            DiffPair_float_0 _S685 = { 0.5f * (_S683.primal_0 + _S684.primal_0), (_S683.differential_0 + _S684.differential_0) * 0.5f };
            return _S685;
        }
    case 15U:
        {
            float offset_1 = TextureNoise_Unit_0(TextureNoise_Hash_0(seed_15));
            float v_0 = dpy_12.primal_0 + offset_1;
            DiffPair_float_0 _S686 = { (v_0 - floor(v_0)) * 2.0f - 1.0f, dpy_12.differential_0 * 2.0f };
            DiffPair_float_0 _S687 = NoiseSecantAbsForward_0(_S686);
            DiffPair_float_0 _S688 = { 6.28318548202514648f * (dpx_20.primal_0 + _S687.primal_0 + offset_1 + dpphase_2.primal_0 / 6.28318548202514648f), (dpx_20.differential_0 + _S687.differential_0 + dpphase_2.differential_0 * 0.15915493667125702f) * 6.28318548202514648f };
            DiffPair_float_0 _S689 = NoiseSecantSinForward_0(_S688);
            DiffPair_float_0 _S690 = { _S689.primal_0, _S689.differential_0 };
            return _S690;
        }
    case 16U:
    case 19U:
        {
            DiffPair_float_0 _S691 = { dpx_20.primal_0, dpx_20.differential_0 };
            DiffPair_float_0 _S692 = { dpy_12.primal_0, dpy_12.differential_0 };
            DiffPair_float_0 _S693 = { dpz_9.primal_0, dpz_9.differential_0 };
            DiffPair_float_0 _S694 = s_fwd_TextureNoise_Spectral_0(_S691, _S692, _S693, seed_15, period_15, basis_9 == 19U);
            DiffPair_float_0 _S695 = { _S694.primal_0, _S694.differential_0 };
            return _S695;
        }
    case 20U:
        {
            DiffPair_float_0 _S696 = { dpx_20.primal_0, dpx_20.differential_0 };
            DiffPair_float_0 _S697 = { dpy_12.primal_0, dpy_12.differential_0 };
            DiffPair_float_0 _S698 = { dpz_9.primal_0, dpz_9.differential_0 };
            DiffPair_float_0 _S699 = { dpphase_2.primal_0, dpphase_2.differential_0 };
            DiffPair_float_0 _S700 = s_fwd_TextureNoise_Flow_0(_S696, _S697, _S698, seed_15, period_15, _S699);
            DiffPair_float_0 _S701 = { _S700.primal_0, _S700.differential_0 };
            return _S701;
        }
    case 21U:
        {
            DiffPair_float_0 _S702 = { dpx_20.primal_0, dpx_20.differential_0 };
            DiffPair_float_0 _S703 = { dpy_12.primal_0, dpy_12.differential_0 };
            DiffPair_float_0 _S704 = { dpz_9.primal_0, dpz_9.differential_0 };
            DiffPair_float_0 _S705 = s_fwd_TextureNoise_Perlin_0(_S702, _S703, _S704, seed_15, period_15);
            DiffPair_float_0 _S706 = { _S705.primal_0, _S705.differential_0 };
            DiffPair_float_0 _S707 = NoiseSecantAbsForward_0(_S706);
            DiffPair_float_0 _S708 = { 1.0f - 2.0f * _S707.primal_0, 0.0f - _S707.differential_0 * 2.0f };
            return _S708;
        }
    default:
        {
            DiffPair_float_0 _S709 = { dpx_20.primal_0, dpx_20.differential_0 };
            DiffPair_float_0 _S710 = { dpy_12.primal_0, dpy_12.differential_0 };
            DiffPair_float_0 _S711 = { dpz_9.primal_0, dpz_9.differential_0 };
            DiffPair_float_0 _S712 = s_fwd_TextureNoise_Perlin_0(_S709, _S710, _S711, seed_15, period_15);
            DiffPair_float_0 _S713 = { _S712.primal_0, _S712.differential_0 };
            return _S713;
        }
    }
}

DiffPair_float_0 s_fwd_NoiseBandLimitDerivative_0(DiffPair_float_0 dpvalue_0, float cycles_1)
{
    DiffPair_float_0 _S714 = { dpvalue_0.primal_0, dpvalue_0.differential_0 * NoiseBandLimitAttenuation_0(cycles_1) };
    return _S714;
}

DiffPair_float_0 s_fwd_TextureNoise_FractalSum_0(DiffPair_vectorx3Cfloatx2C3x3E_0 dpp_7, uint basis_10, uint fractal_0, uint seed_16, bool tileable_1, TextureNoise_NoiseSettings_0 settings_0, float footprint_2, float derivativeFootprint_0)
{
    DiffPair_float_0 _S715 = { settings_0.Frequency_1, 0.0f };
    DiffPair_float_0 _S716 = { 0.00100000004749745f, 0.0f };
    DiffPair_float_0 _S717 = NoiseSecantMaxForward_0(_S715, _S716);
    float _S718;
    float _S719;
    if(tileable_1)
    {
        DiffPair_float_0 _S720 = { 1.0f, 0.0f };
        DiffPair_float_0 _S721 = { floor(settings_0.Lacunarity_1 + 0.5f), 0.0f };
        DiffPair_float_0 _S722 = NoiseSecantMaxForward_0(_S720, _S721);
        _S718 = _S722.primal_0;
        _S719 = _S722.differential_0;
    }
    else
    {
        _S718 = settings_0.Lacunarity_1;
        _S719 = 0.0f;
    }
    bool _S723 = fractal_0 == 6U;
    int _S724;
    if(_S723)
    {
        _S724 = int(1);
    }
    else
    {
        _S724 = NoiseSecantClamp_0(settings_0.Octaves_1, int(1), int(12));
    }
    bool _S725 = footprint_2 > 0.0f;
    bool _S726 = fractal_0 == 0U;
    float _S727 = dpp_7.primal_0.x;
    float _S728 = dpp_7.differential_0.x;
    float _S729 = dpp_7.primal_0.y;
    float _S730 = dpp_7.differential_0.y;
    float _S731 = dpp_7.primal_0.z;
    float _S732 = dpp_7.differential_0.z;
    float _S733 = settings_0.RidgeOffset_1 * 0.69999998807907104f;
    int octave_1 = int(0);
    float frequency_2 = _S717.primal_0;
    float s_diff_frequency_0 = _S717.differential_0;
    float amplitude_3 = 1.0f;
    float s_diff_amplitude_0 = 0.0f;
    float norm_3 = 0.0f;
    float s_diff_norm_0 = 0.0f;
    float weight_2 = 1.0f;
    float s_diff_weight_1 = 0.0f;
    float sum_10 = 0.0f;
    float s_diff_sum_9 = 0.0f;
    for(;;)
    {
        if(octave_1 < _S724)
        {
        }
        else
        {
            break;
        }
        int period_16;
        if(tileable_1)
        {
            period_16 = NoiseSecantMax_0(int(1), int(floor(frequency_2 + 0.5f)));
        }
        else
        {
            period_16 = int(0);
        }
        float scale_1;
        float s_diff_scale_0;
        if(tileable_1)
        {
            scale_1 = float(period_16);
            s_diff_scale_0 = 0.0f;
        }
        else
        {
            scale_1 = frequency_2;
            s_diff_scale_0 = s_diff_frequency_0;
        }
        bool _S734;
        if(_S725)
        {
            _S734 = _S726;
        }
        else
        {
            _S734 = false;
        }
        float bandFade_0;
        float s_diff_bandFade_0;
        if(_S734)
        {
            DiffPair_float_0 _S735 = { 2.0f - 2.0f * scale_1 * footprint_2, 0.0f - s_diff_scale_0 * 2.0f * footprint_2 };
            DiffPair_float_0 _S736 = NoiseSecantSaturateForward_0(_S735);
            if((_S736.primal_0) <= 0.0f)
            {
                float norm_4 = norm_3 + amplitude_3;
                float s_diff_norm_1 = s_diff_norm_0 + s_diff_amplitude_0;
                float amplitude_4 = amplitude_3 * settings_0.Gain_1;
                float _S737 = s_diff_amplitude_0 * settings_0.Gain_1;
                float s_diff_frequency_1 = s_diff_frequency_0 * _S718 + _S719 * frequency_2;
                frequency_2 = frequency_2 * _S718;
                s_diff_frequency_0 = s_diff_frequency_1;
                amplitude_3 = amplitude_4;
                s_diff_amplitude_0 = _S737;
                norm_3 = norm_4;
                s_diff_norm_0 = s_diff_norm_1;
                octave_1 = octave_1 + int(1);
                continue;
            }
            bandFade_0 = _S736.primal_0;
            s_diff_bandFade_0 = _S736.differential_0;
        }
        else
        {
            bandFade_0 = 1.0f;
            s_diff_bandFade_0 = 0.0f;
        }
        DiffPair_float_0 _S738 = { _S727 * scale_1, _S728 * scale_1 + s_diff_scale_0 * _S727 };
        DiffPair_float_0 _S739 = { _S729 * scale_1, _S730 * scale_1 + s_diff_scale_0 * _S729 };
        DiffPair_float_0 _S740 = { _S731 * scale_1, _S732 * scale_1 + s_diff_scale_0 * _S731 };
        DiffPair_float_0 _S741 = { settings_0.Direction_1, 0.0f };
        DiffPair_float_0 _S742 = { settings_0.Anisotropy_1, 0.0f };
        DiffPair_float_0 _S743 = { settings_0.KernelFrequency_1, 0.0f };
        DiffPair_float_0 _S744 = { settings_0.Phase_1, 0.0f };
        DiffPair_float_0 _S745 = s_fwd_TextureNoise_BasisNoiseConfigured_0(basis_10, _S738, _S739, _S740, TextureNoise_Hash_0(seed_16 + uint(octave_1 * int(1013))), period_16, _S741, _S742, _S743, _S744);
        DiffPair_float_0 _S746 = { _S745.primal_0, _S745.differential_0 };
        DiffPair_float_0 _S747 = s_fwd_NoiseBandLimitDerivative_0(_S746, scale_1 * derivativeFootprint_0);
        float weight_3;
        float s_diff_weight_2;
        float sum_11;
        float s_diff_sum_10;
        switch(fractal_0)
        {
        case 1U:
            {
                DiffPair_float_0 _S748 = { _S747.primal_0, _S747.differential_0 };
                DiffPair_float_0 _S749 = NoiseSecantAbsForward_0(_S748);
                float n_0 = settings_0.RidgeOffset_1 - _S749.primal_0;
                float s_diff_n_0 = 0.0f - _S749.differential_0;
                float _S750 = n_0 * weight_2;
                float n_1 = n_0 * _S750;
                float s_diff_n_1 = s_diff_n_0 * _S750 + (s_diff_n_0 * weight_2 + s_diff_weight_1 * n_0) * n_0;
                DiffPair_float_0 _S751 = { n_1 * 2.0f, s_diff_n_1 * 2.0f };
                DiffPair_float_0 _S752 = NoiseSecantSaturateForward_0(_S751);
                float sum_12 = sum_10 + n_1 * amplitude_3;
                float s_diff_sum_11 = s_diff_sum_9 + (s_diff_n_1 * amplitude_3 + s_diff_amplitude_0 * n_1);
                weight_3 = _S752.primal_0;
                s_diff_weight_2 = _S752.differential_0;
                sum_11 = sum_12;
                s_diff_sum_10 = s_diff_sum_11;
                break;
            }
        case 7U:
            {
                float _S753 = 1.0f + _S747.primal_0 * amplitude_3;
                float weight_4 = weight_2 * _S753;
                float s_diff_weight_3 = s_diff_weight_1 * _S753 + (_S747.differential_0 * amplitude_3 + s_diff_amplitude_0 * _S747.primal_0) * weight_2;
                float _S754 = weight_4 - 1.0f;
                weight_3 = weight_4;
                s_diff_weight_2 = s_diff_weight_3;
                sum_11 = _S754;
                s_diff_sum_10 = s_diff_weight_3;
                break;
            }
        case 8U:
            {
                float _S755 = _S747.primal_0 + settings_0.RidgeOffset_1;
                float signal_0 = _S755 * amplitude_3;
                float s_diff_signal_0 = _S747.differential_0 * amplitude_3 + s_diff_amplitude_0 * _S755;
                if(octave_1 == int(0))
                {
                    weight_3 = signal_0;
                    s_diff_weight_2 = s_diff_signal_0;
                }
                else
                {
                    float _S756 = s_diff_signal_0 * sum_10 + s_diff_sum_9 * signal_0;
                    weight_3 = signal_0 * sum_10;
                    s_diff_weight_2 = _S756;
                }
                float sum_13 = sum_10 + weight_3;
                float s_diff_sum_12 = s_diff_sum_9 + s_diff_weight_2;
                weight_3 = weight_2;
                s_diff_weight_2 = s_diff_weight_1;
                sum_11 = sum_13;
                s_diff_sum_10 = s_diff_sum_12;
                break;
            }
        case 2U:
            {
                DiffPair_float_0 _S757 = { _S747.primal_0, _S747.differential_0 };
                DiffPair_float_0 _S758 = NoiseSecantAbsForward_0(_S757);
                float _S759 = _S758.primal_0 * 2.0f - 1.0f;
                float sum_14 = sum_10 + _S759 * amplitude_3;
                float s_diff_sum_13 = s_diff_sum_9 + (_S758.differential_0 * 2.0f * amplitude_3 + s_diff_amplitude_0 * _S759);
                weight_3 = weight_2;
                s_diff_weight_2 = s_diff_weight_1;
                sum_11 = sum_14;
                s_diff_sum_10 = s_diff_sum_13;
                break;
            }
        case 3U:
            {
                DiffPair_float_0 _S760 = { _S747.primal_0, _S747.differential_0 };
                DiffPair_float_0 _S761 = NoiseSecantAbsForward_0(_S760);
                float sum_15 = sum_10 + _S761.primal_0 * amplitude_3;
                float s_diff_sum_14 = s_diff_sum_9 + (_S761.differential_0 * amplitude_3 + s_diff_amplitude_0 * _S761.primal_0);
                weight_3 = weight_2;
                s_diff_weight_2 = s_diff_weight_1;
                sum_11 = sum_15;
                s_diff_sum_10 = s_diff_sum_14;
                break;
            }
        case 4U:
            {
                float _S762 = _S747.primal_0 + _S733;
                float signal_1 = _S762 * amplitude_3;
                float s_diff_signal_1 = _S747.differential_0 * amplitude_3 + s_diff_amplitude_0 * _S762;
                if(octave_1 == int(0))
                {
                    weight_3 = signal_1;
                    s_diff_weight_2 = s_diff_signal_1;
                }
                else
                {
                    DiffPair_float_0 _S763 = { weight_2, s_diff_weight_1 };
                    DiffPair_float_0 _S764 = { 1.0f, 0.0f };
                    DiffPair_float_0 _S765 = NoiseSecantMinForward_0(_S763, _S764);
                    float _S766 = s_diff_signal_1 * _S765.primal_0 + _S765.differential_0 * signal_1;
                    weight_3 = signal_1 * _S765.primal_0;
                    s_diff_weight_2 = _S766;
                }
                float sum_16 = sum_10 + weight_3;
                float s_diff_sum_15 = s_diff_sum_9 + s_diff_weight_2;
                DiffPair_float_0 _S767 = { weight_2 * signal_1 * 2.0f, (s_diff_weight_1 * signal_1 + s_diff_signal_1 * weight_2) * 2.0f };
                DiffPair_float_0 _S768 = { 1.0f, 0.0f };
                DiffPair_float_0 _S769 = NoiseSecantMinForward_0(_S767, _S768);
                weight_3 = _S769.primal_0;
                s_diff_weight_2 = _S769.differential_0;
                sum_11 = sum_16;
                s_diff_sum_10 = s_diff_sum_15;
                break;
            }
        default:
            {
                float _S770 = _S747.primal_0 * amplitude_3;
                float sum_17 = sum_10 + _S770 * bandFade_0;
                float s_diff_sum_16 = s_diff_sum_9 + ((_S747.differential_0 * amplitude_3 + s_diff_amplitude_0 * _S747.primal_0) * bandFade_0 + s_diff_bandFade_0 * _S770);
                weight_3 = weight_2;
                s_diff_weight_2 = s_diff_weight_1;
                sum_11 = sum_17;
                s_diff_sum_10 = s_diff_sum_16;
                break;
            }
        }
        float norm_5 = norm_3 + amplitude_3;
        float s_diff_norm_2 = s_diff_norm_0 + s_diff_amplitude_0;
        float amplitude_5 = amplitude_3 * settings_0.Gain_1;
        float _S771 = s_diff_amplitude_0 * settings_0.Gain_1;
        float s_diff_frequency_2 = s_diff_frequency_0 * _S718 + _S719 * frequency_2;
        frequency_2 = frequency_2 * _S718;
        s_diff_frequency_0 = s_diff_frequency_2;
        amplitude_3 = amplitude_5;
        s_diff_amplitude_0 = _S771;
        norm_3 = norm_5;
        s_diff_norm_0 = s_diff_norm_2;
        weight_2 = weight_3;
        s_diff_weight_1 = s_diff_weight_2;
        sum_10 = sum_11;
        s_diff_sum_9 = s_diff_sum_10;
        octave_1 = octave_1 + int(1);
    }
    if(_S723)
    {
        DiffPair_float_0 _S772 = { sum_10 * 0.5f + 0.5f, s_diff_sum_9 * 0.5f };
        DiffPair_float_0 _S773 = NoiseSecantSaturateForward_0(_S772);
        DiffPair_float_0 _S774 = { _S773.primal_0, _S773.differential_0 };
        return _S774;
    }
    DiffPair_float_0 _S775 = { norm_3, s_diff_norm_0 };
    DiffPair_float_0 _S776 = { 0.00000999999974738f, 0.0f };
    DiffPair_float_0 _S777 = NoiseSecantMaxForward_0(_S775, _S776);
    float value_15 = sum_10 / _S777.primal_0;
    float s_diff_value_4 = (s_diff_sum_9 * _S777.primal_0 - sum_10 * _S777.differential_0) / (_S777.primal_0 * _S777.primal_0);
    switch(fractal_0)
    {
    case 1U:
        {
            DiffPair_float_0 _S778 = { settings_0.RidgeOffset_1 * settings_0.RidgeOffset_1, 0.0f };
            DiffPair_float_0 _S779 = { 0.25f, 0.0f };
            DiffPair_float_0 _S780 = NoiseSecantMaxForward_0(_S778, _S779);
            DiffPair_float_0 _S781 = { value_15 / _S780.primal_0, (s_diff_value_4 * _S780.primal_0 - value_15 * _S780.differential_0) / (_S780.primal_0 * _S780.primal_0) };
            DiffPair_float_0 _S782 = NoiseSecantSaturateForward_0(_S781);
            DiffPair_float_0 _S783 = { _S782.primal_0, _S782.differential_0 };
            return _S783;
        }
    case 3U:
        {
            DiffPair_float_0 _S784 = { value_15 * 1.60000002384185791f, s_diff_value_4 * 1.60000002384185791f };
            DiffPair_float_0 _S785 = NoiseSecantSaturateForward_0(_S784);
            DiffPair_float_0 _S786 = { _S785.primal_0, _S785.differential_0 };
            return _S786;
        }
    case 4U:
        {
            DiffPair_float_0 _S787 = { value_15 * 0.80000001192092896f, s_diff_value_4 * 0.80000001192092896f };
            DiffPair_float_0 _S788 = NoiseSecantSaturateForward_0(_S787);
            DiffPair_float_0 _S789 = { _S788.primal_0, _S788.differential_0 };
            return _S789;
        }
    case 7U:
        {
            float _S790 = 0.5f * sum_10;
            DiffPair_float_0 _S791 = { sum_10, s_diff_sum_9 };
            DiffPair_float_0 _S792 = NoiseSecantAbsForward_0(_S791);
            float _S793 = 1.0f + _S792.primal_0;
            DiffPair_float_0 _S794 = { 0.5f + _S790 / _S793, (s_diff_sum_9 * 0.5f * _S793 - _S790 * _S792.differential_0) / (_S793 * _S793) };
            DiffPair_float_0 _S795 = NoiseSecantSaturateForward_0(_S794);
            DiffPair_float_0 _S796 = { _S795.primal_0, _S795.differential_0 };
            return _S796;
        }
    case 8U:
        {
            DiffPair_float_0 _S797 = { sum_10, s_diff_sum_9 };
            DiffPair_float_0 _S798 = NoiseSecantAbsForward_0(_S797);
            float _S799 = 1.0f + _S798.primal_0;
            DiffPair_float_0 _S800 = { sum_10 / _S799, (s_diff_sum_9 * _S799 - sum_10 * _S798.differential_0) / (_S799 * _S799) };
            DiffPair_float_0 _S801 = NoiseSecantSaturateForward_0(_S800);
            DiffPair_float_0 _S802 = { _S801.primal_0, _S801.differential_0 };
            return _S802;
        }
    default:
        {
            DiffPair_float_0 _S803 = { value_15 * 0.80000001192092896f + 0.5f, s_diff_value_4 * 0.80000001192092896f };
            DiffPair_float_0 _S804 = NoiseSecantSaturateForward_0(_S803);
            DiffPair_float_0 _S805 = { _S804.primal_0, _S804.differential_0 };
            return _S805;
        }
    }
}

DiffPair_float_0 s_fwd_TextureNoise_Noise_0(DiffPair_vectorx3Cfloatx2C3x3E_0 dpp_8, uint basis_11, uint fractal_1, uint seed_17, TextureNoise_NoiseSettings_0 settings_1, float footprint_3, float derivativeFootprint_1)
{
    bool _S806 = (settings_1.Tileable_1) != 0U;
    bool domainWarp_0 = fractal_1 == 5U;
    int _S807;
    if(domainWarp_0)
    {
        _S807 = int(3);
    }
    else
    {
        _S807 = int(1);
    }
    float2 _S808 = float2((int2)int(0));
    float3 position_2 = dpp_8.primal_0 + float3(5.19999980926513672f, 1.29999995231628418f, 2.70000004768371582f);
    float3 position_3 = dpp_8.primal_0 + float3(1.70000004768371582f, 9.19999980926513672f, 4.09999990463256836f);
    uint sampleSeed_0 = seed_17 ^ 2654435769U;
    DiffPair_float_0 _S809 = { settings_1.Frequency_1, 0.0f };
    DiffPair_float_0 _S810 = { 0.00100000004749745f, 0.0f };
    DiffPair_float_0 _S811 = NoiseSecantMaxForward_0(_S809, _S810);
    float2 _S812 = (float2)0.0f;
    float result_0 = 0.0f;
    float s_diff_result_0 = 0.0f;
    int sampleIndex_0 = int(0);
    float2 warp_0 = _S808;
    float2 s_diff_warp_0 = _S812;
    for(;;)
    {
        if(sampleIndex_0 < _S807)
        {
        }
        else
        {
            break;
        }
        float3 position_4;
        float3 s_diff_position_0;
        uint sampleFractal_0;
        uint sampleSeed_1;
        if(domainWarp_0)
        {
            if(sampleIndex_0 == int(0))
            {
                position_4 = position_2;
                s_diff_position_0 = dpp_8.differential_0;
                sampleFractal_0 = seed_17;
            }
            else
            {
                if(sampleIndex_0 == int(1))
                {
                    position_4 = position_3;
                    s_diff_position_0 = dpp_8.differential_0;
                    sampleFractal_0 = sampleSeed_0;
                }
                else
                {
                    float scale_2 = settings_1.WarpStrength_1 / _S811.primal_0;
                    float _S813 = warp_0.x;
                    float _S814 = s_diff_warp_0.x;
                    float _S815 = warp_0.y;
                    float _S816 = s_diff_warp_0.y;
                    float3 _S817 = float3(_S813, _S815, (_S813 - _S815) * 0.5f);
                    float3 s_diff_position_1 = dpp_8.differential_0 + (float3(_S814, _S816, (_S814 - _S816) * 0.5f) * scale_2 + (0.0f - settings_1.WarpStrength_1 * _S811.differential_0) / (_S811.primal_0 * _S811.primal_0) * _S817);
                    position_4 = dpp_8.primal_0 + _S817 * scale_2;
                    s_diff_position_0 = s_diff_position_1;
                    sampleFractal_0 = seed_17;
                }
            }
            uint _S818 = sampleFractal_0;
            sampleFractal_0 = 0U;
            sampleSeed_1 = _S818;
        }
        else
        {
            sampleFractal_0 = fractal_1;
            position_4 = dpp_8.primal_0;
            s_diff_position_0 = dpp_8.differential_0;
            sampleSeed_1 = seed_17;
        }
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S819 = { position_4, s_diff_position_0 };
        DiffPair_float_0 _S820 = s_fwd_TextureNoise_FractalSum_0(_S819, basis_11, sampleFractal_0, sampleSeed_1, _S806, settings_1, footprint_3, derivativeFootprint_1);
        float2 warp_1;
        float2 s_diff_warp_1;
        if(sampleIndex_0 == int(0))
        {
            float _S821 = _S820.differential_0 * 2.0f;
            float _S822 = _S820.primal_0 * 2.0f - 1.0f;
            warp_1 = warp_0;
            warp_1[int(0)] = _S822;
            s_diff_warp_1 = s_diff_warp_0;
            s_diff_warp_1[int(0)] = _S821;
        }
        else
        {
            warp_1 = warp_0;
            s_diff_warp_1 = s_diff_warp_0;
        }
        if(sampleIndex_0 == int(1))
        {
            float _S823 = _S820.differential_0 * 2.0f;
            float _S824 = _S820.primal_0 * 2.0f - 1.0f;
            float2 _S825 = warp_1;
            _S825[int(1)] = _S824;
            float2 _S826 = s_diff_warp_1;
            _S826[int(1)] = _S823;
            warp_0 = _S825;
            s_diff_warp_0 = _S826;
        }
        else
        {
            warp_0 = warp_1;
            s_diff_warp_0 = s_diff_warp_1;
        }
        int sampleIndex_1 = sampleIndex_0 + int(1);
        result_0 = _S820.primal_0;
        s_diff_result_0 = _S820.differential_0;
        sampleIndex_0 = sampleIndex_1;
    }
    DiffPair_float_0 _S827 = { result_0, s_diff_result_0 };
    return _S827;
}

DiffPair_float_0 s_fwd_length_impl_0(DiffPair_vectorx3Cfloatx2C2x3E_0 dpx_21)
{
    float _S828 = dpx_21.primal_0[int(0)];
    float _S829 = dpx_21.differential_0[int(0)] * dpx_21.primal_0[int(0)];
    float _S830 = dpx_21.primal_0[int(1)];
    float _S831 = dpx_21.differential_0[int(1)] * dpx_21.primal_0[int(1)];
    DiffPair_float_0 _S832 = { _S828 * _S828 + _S830 * _S830, _S829 + _S829 + (_S831 + _S831) };
    DiffPair_float_0 _S833 = _d_sqrt_0(_S832);
    DiffPair_float_0 _S834 = { _S833.primal_0, _S833.differential_0 };
    return _S834;
}

DiffPair_float_0 s_fwd_ProceduralTexture_GeometricMask_0(ProceduralTexture_Parameters_0 params_1, DiffPair_vectorx3Cfloatx2C2x3E_0 dpuv_0)
{
    float2 _S835 = float2(NoiseSecantClamp_1(int2(params_1.RepeatX_0, params_1.RepeatY_0), (int2)int(1), (int2)int(128)));
    DiffPair_vectorx3Cfloatx2C2x3E_0 _S836 = { dpuv_0.primal_0 * _S835, dpuv_0.differential_0 * _S835 };
    DiffPair_vectorx3Cfloatx2C2x3E_0 _S837 = _d_frac_vector_0(_S836);
    float2 local_3 = _S837.primal_0 - 0.5f;
    DiffPair_float_0 _S838 = { params_1.PatternSize_0, 0.0f };
    DiffPair_float_0 _S839 = { 0.05000000074505806f, 0.0f };
    DiffPair_float_0 _S840 = { 0.94999998807907104f, 0.0f };
    DiffPair_float_0 _S841 = NoiseSecantClampForward_0(_S838, _S839, _S840);
    DiffPair_float_0 _S842 = { params_1.PatternSoftness_0, 0.0f };
    DiffPair_float_0 _S843 = { 0.00100000004749745f, 0.0f };
    DiffPair_float_0 _S844 = { 0.15000000596046448f, 0.0f };
    DiffPair_float_0 _S845 = NoiseSecantClampForward_0(_S842, _S843, _S844);
    float distance_0;
    float s_diff_distance_0;
    switch(params_1.Pattern_0)
    {
    case int(0):
        {
            DiffPair_float_0 _S846 = { local_3.x, _S837.differential_0.x };
            DiffPair_float_0 _S847 = NoiseSecantAbsForward_0(_S846);
            float _S848 = _S847.differential_0 - _S841.differential_0 * 0.5f;
            distance_0 = _S847.primal_0 - _S841.primal_0 * 0.5f;
            s_diff_distance_0 = _S848;
            break;
        }
    case int(1):
        {
            DiffPair_float_0 _S849 = { local_3.x, _S837.differential_0.x };
            DiffPair_float_0 _S850 = NoiseSecantAbsForward_0(_S849);
            DiffPair_float_0 _S851 = { local_3.y, _S837.differential_0.y };
            DiffPair_float_0 _S852 = NoiseSecantAbsForward_0(_S851);
            DiffPair_float_0 _S853 = { 0.5f - _S850.primal_0, 0.0f - _S850.differential_0 };
            DiffPair_float_0 _S854 = { 0.5f - _S852.primal_0, 0.0f - _S852.differential_0 };
            DiffPair_float_0 _S855 = NoiseSecantMinForward_0(_S853, _S854);
            float _S856 = _S855.differential_0 - _S841.differential_0 * 0.5f;
            distance_0 = _S855.primal_0 - _S841.primal_0 * 0.5f;
            s_diff_distance_0 = _S856;
            break;
        }
    case int(2):
        {
            DiffPair_vectorx3Cfloatx2C2x3E_0 _S857 = { local_3, _S837.differential_0 };
            DiffPair_float_0 _S858 = s_fwd_length_impl_0(_S857);
            float _S859 = _S858.differential_0 - _S841.differential_0 * 0.5f;
            distance_0 = _S858.primal_0 - _S841.primal_0 * 0.5f;
            s_diff_distance_0 = _S859;
            break;
        }
    case int(3):
        {
            DiffPair_float_0 _S860 = { local_3.x, _S837.differential_0.x };
            DiffPair_float_0 _S861 = NoiseSecantAbsForward_0(_S860);
            DiffPair_float_0 _S862 = { local_3.y, _S837.differential_0.y };
            DiffPair_float_0 _S863 = NoiseSecantAbsForward_0(_S862);
            float _S864 = _S861.primal_0 + _S863.primal_0 - _S841.primal_0 * 0.5f;
            DiffPair_float_0 _S865 = { 2.0f, 0.0f };
            DiffPair_float_0 _S866 = NoiseSecantSqrtForward_0(_S865);
            float _S867 = ((_S861.differential_0 + _S863.differential_0 - _S841.differential_0 * 0.5f) * _S866.primal_0 - _S864 * _S866.differential_0) / (_S866.primal_0 * _S866.primal_0);
            distance_0 = _S864 / _S866.primal_0;
            s_diff_distance_0 = _S867;
            break;
        }
    case int(4):
        {
            DiffPair_float_0 _S868 = { local_3.x, _S837.differential_0.x };
            DiffPair_float_0 _S869 = NoiseSecantAbsForward_0(_S868);
            DiffPair_float_0 _S870 = { local_3.y, _S837.differential_0.y };
            DiffPair_float_0 _S871 = NoiseSecantAbsForward_0(_S870);
            DiffPair_float_0 _S872 = { _S869.primal_0 * 0.86602538824081421f + _S871.primal_0 * 0.5f, _S869.differential_0 * 0.86602538824081421f + _S871.differential_0 * 0.5f };
            DiffPair_float_0 _S873 = { _S871.primal_0, _S871.differential_0 };
            DiffPair_float_0 _S874 = NoiseSecantMaxForward_0(_S872, _S873);
            float _S875 = _S874.differential_0 - _S841.differential_0 * 0.4330126941204071f;
            distance_0 = _S874.primal_0 - _S841.primal_0 * 0.4330126941204071f;
            s_diff_distance_0 = _S875;
            break;
        }
    case int(5):
        {
            float2 triangleLocal_0 = local_3 + float2(int2(int(-1), int(-1)));
            float _S876 = _S837.differential_0.x;
            DiffPair_float_0 _S877 = { triangleLocal_0.x, _S876 };
            DiffPair_float_0 _S878 = NoiseSecantAbsForward_0(_S877);
            float _S879 = triangleLocal_0.y;
            float _S880 = _S837.differential_0.y;
            float _S881 = _S880 * 0.5f;
            float _S882 = - _S880;
            DiffPair_float_0 _S883 = { _S878.primal_0 * 0.86602538824081421f + _S879 * 0.5f, _S878.differential_0 * 0.86602538824081421f + _S881 };
            DiffPair_float_0 _S884 = { - _S879, _S882 };
            DiffPair_float_0 _S885 = NoiseSecantMaxForward_0(_S883, _S884);
            float _S886 = _S841.primal_0 * 0.25f;
            float _S887 = _S841.differential_0 * 0.25f;
            DiffPair_float_0 _S888 = { 1.0f, 0.0f };
            DiffPair_float_0 _S889 = { _S885.primal_0 - _S886, _S885.differential_0 - _S887 };
            DiffPair_float_0 _S890 = NoiseSecantMinForward_0(_S888, _S889);
            float2 triangleLocal_1 = local_3 + float2(int2(int(0), int(-1)));
            DiffPair_float_0 _S891 = { triangleLocal_1.x, _S876 };
            DiffPair_float_0 _S892 = NoiseSecantAbsForward_0(_S891);
            float _S893 = triangleLocal_1.y;
            DiffPair_float_0 _S894 = { _S892.primal_0 * 0.86602538824081421f + _S893 * 0.5f, _S892.differential_0 * 0.86602538824081421f + _S881 };
            DiffPair_float_0 _S895 = { - _S893, _S882 };
            DiffPair_float_0 _S896 = NoiseSecantMaxForward_0(_S894, _S895);
            DiffPair_float_0 _S897 = { _S890.primal_0, _S890.differential_0 };
            DiffPair_float_0 _S898 = { _S896.primal_0 - _S886, _S896.differential_0 - _S887 };
            DiffPair_float_0 _S899 = NoiseSecantMinForward_0(_S897, _S898);
            float2 triangleLocal_2 = local_3 + float2(int2(int(1), int(-1)));
            DiffPair_float_0 _S900 = { triangleLocal_2.x, _S876 };
            DiffPair_float_0 _S901 = NoiseSecantAbsForward_0(_S900);
            float _S902 = triangleLocal_2.y;
            DiffPair_float_0 _S903 = { _S901.primal_0 * 0.86602538824081421f + _S902 * 0.5f, _S901.differential_0 * 0.86602538824081421f + _S881 };
            DiffPair_float_0 _S904 = { - _S902, _S882 };
            DiffPair_float_0 _S905 = NoiseSecantMaxForward_0(_S903, _S904);
            DiffPair_float_0 _S906 = { _S899.primal_0, _S899.differential_0 };
            DiffPair_float_0 _S907 = { _S905.primal_0 - _S886, _S905.differential_0 - _S887 };
            DiffPair_float_0 _S908 = NoiseSecantMinForward_0(_S906, _S907);
            float2 triangleLocal_3 = local_3 + float2(int2(int(-1), int(0)));
            DiffPair_float_0 _S909 = { triangleLocal_3.x, _S876 };
            DiffPair_float_0 _S910 = NoiseSecantAbsForward_0(_S909);
            float _S911 = triangleLocal_3.y;
            DiffPair_float_0 _S912 = { _S910.primal_0 * 0.86602538824081421f + _S911 * 0.5f, _S910.differential_0 * 0.86602538824081421f + _S881 };
            DiffPair_float_0 _S913 = { - _S911, _S882 };
            DiffPair_float_0 _S914 = NoiseSecantMaxForward_0(_S912, _S913);
            DiffPair_float_0 _S915 = { _S908.primal_0, _S908.differential_0 };
            DiffPair_float_0 _S916 = { _S914.primal_0 - _S886, _S914.differential_0 - _S887 };
            DiffPair_float_0 _S917 = NoiseSecantMinForward_0(_S915, _S916);
            DiffPair_float_0 _S918 = { local_3.x, _S876 };
            DiffPair_float_0 _S919 = NoiseSecantAbsForward_0(_S918);
            float _S920 = local_3.y;
            DiffPair_float_0 _S921 = { _S919.primal_0 * 0.86602538824081421f + _S920 * 0.5f, _S919.differential_0 * 0.86602538824081421f + _S881 };
            DiffPair_float_0 _S922 = { - _S920, _S882 };
            DiffPair_float_0 _S923 = NoiseSecantMaxForward_0(_S921, _S922);
            DiffPair_float_0 _S924 = { _S917.primal_0, _S917.differential_0 };
            DiffPair_float_0 _S925 = { _S923.primal_0 - _S886, _S923.differential_0 - _S887 };
            DiffPair_float_0 _S926 = NoiseSecantMinForward_0(_S924, _S925);
            float2 triangleLocal_4 = local_3 + float2(int2(int(1), int(0)));
            DiffPair_float_0 _S927 = { triangleLocal_4.x, _S876 };
            DiffPair_float_0 _S928 = NoiseSecantAbsForward_0(_S927);
            float _S929 = triangleLocal_4.y;
            DiffPair_float_0 _S930 = { _S928.primal_0 * 0.86602538824081421f + _S929 * 0.5f, _S928.differential_0 * 0.86602538824081421f + _S881 };
            DiffPair_float_0 _S931 = { - _S929, _S882 };
            DiffPair_float_0 _S932 = NoiseSecantMaxForward_0(_S930, _S931);
            DiffPair_float_0 _S933 = { _S926.primal_0, _S926.differential_0 };
            DiffPair_float_0 _S934 = { _S932.primal_0 - _S886, _S932.differential_0 - _S887 };
            DiffPair_float_0 _S935 = NoiseSecantMinForward_0(_S933, _S934);
            float2 triangleLocal_5 = local_3 + float2(int2(int(-1), int(1)));
            DiffPair_float_0 _S936 = { triangleLocal_5.x, _S876 };
            DiffPair_float_0 _S937 = NoiseSecantAbsForward_0(_S936);
            float _S938 = triangleLocal_5.y;
            DiffPair_float_0 _S939 = { _S937.primal_0 * 0.86602538824081421f + _S938 * 0.5f, _S937.differential_0 * 0.86602538824081421f + _S881 };
            DiffPair_float_0 _S940 = { - _S938, _S882 };
            DiffPair_float_0 _S941 = NoiseSecantMaxForward_0(_S939, _S940);
            DiffPair_float_0 _S942 = { _S935.primal_0, _S935.differential_0 };
            DiffPair_float_0 _S943 = { _S941.primal_0 - _S886, _S941.differential_0 - _S887 };
            DiffPair_float_0 _S944 = NoiseSecantMinForward_0(_S942, _S943);
            float2 triangleLocal_6 = local_3 + float2(int2(int(0), int(1)));
            DiffPair_float_0 _S945 = { triangleLocal_6.x, _S876 };
            DiffPair_float_0 _S946 = NoiseSecantAbsForward_0(_S945);
            float _S947 = triangleLocal_6.y;
            DiffPair_float_0 _S948 = { _S946.primal_0 * 0.86602538824081421f + _S947 * 0.5f, _S946.differential_0 * 0.86602538824081421f + _S881 };
            DiffPair_float_0 _S949 = { - _S947, _S882 };
            DiffPair_float_0 _S950 = NoiseSecantMaxForward_0(_S948, _S949);
            DiffPair_float_0 _S951 = { _S944.primal_0, _S944.differential_0 };
            DiffPair_float_0 _S952 = { _S950.primal_0 - _S886, _S950.differential_0 - _S887 };
            DiffPair_float_0 _S953 = NoiseSecantMinForward_0(_S951, _S952);
            float2 triangleLocal_7 = local_3 + float2(int2(int(1), int(1)));
            DiffPair_float_0 _S954 = { triangleLocal_7.x, _S876 };
            DiffPair_float_0 _S955 = NoiseSecantAbsForward_0(_S954);
            float _S956 = triangleLocal_7.y;
            DiffPair_float_0 _S957 = { _S955.primal_0 * 0.86602538824081421f + _S956 * 0.5f, _S955.differential_0 * 0.86602538824081421f + _S881 };
            DiffPair_float_0 _S958 = { - _S956, _S882 };
            DiffPair_float_0 _S959 = NoiseSecantMaxForward_0(_S957, _S958);
            DiffPair_float_0 _S960 = { _S953.primal_0, _S953.differential_0 };
            DiffPair_float_0 _S961 = { _S959.primal_0 - _S886, _S959.differential_0 - _S887 };
            DiffPair_float_0 _S962 = NoiseSecantMinForward_0(_S960, _S961);
            distance_0 = _S962.primal_0;
            s_diff_distance_0 = _S962.differential_0;
            break;
        }
    default:
        {
            DiffPair_float_0 _S963 = { 0.0f, 0.0f };
            return _S963;
        }
    }
    DiffPair_float_0 _S964 = { - _S845.primal_0 * 0.5f, - _S845.differential_0 * 0.5f };
    DiffPair_float_0 _S965 = { _S845.primal_0 * 0.5f, _S845.differential_0 * 0.5f };
    DiffPair_float_0 _S966 = { distance_0, s_diff_distance_0 };
    DiffPair_float_0 _S967 = NoiseSecantSmoothForward_0(_S964, _S965, _S966);
    DiffPair_float_0 _S968 = { 1.0f - _S967.primal_0, 0.0f - _S967.differential_0 };
    return _S968;
}

DiffPair_float_0 s_fwd_ProceduralTexture_EvaluateScalar_0(ProceduralTexture_Parameters_0 params_2, DiffPair_vectorx3Cfloatx2C2x3E_0 dpuv_1, float valueFootprint_0, float derivativeFootprint_2)
{
    float3 p_1 = float3(dpuv_1.primal_0, 0.0f);
    float3 s_diff_p_0 = float3(dpuv_1.differential_0, 0.0f);
    float2 _S969 = float2((int2)int(0));
    bool _S970;
    if((params_2.Kind_0) == 4U)
    {
        _S970 = true;
    }
    else
    {
        _S970 = (params_2.Kind_0) == 6U;
    }
    if(_S970)
    {
        _S970 = true;
    }
    else
    {
        _S970 = (params_2.Kind_0) == 11U;
    }
    int noiseCount_0;
    if(_S970)
    {
        noiseCount_0 = int(0);
    }
    else
    {
        noiseCount_0 = int(1);
    }
    bool _S971 = (params_2.Kind_0) == 3U;
    if(_S971)
    {
        _S970 = true;
    }
    else
    {
        _S970 = (params_2.Kind_0) == 7U;
    }
    if(_S970)
    {
        _S970 = true;
    }
    else
    {
        _S970 = (params_2.Kind_0) == 8U;
    }
    if(_S970)
    {
        noiseCount_0 = int(2);
    }
    float positionScale_0;
    TextureNoise_NoiseSettings_0 _S972 = TextureNoise_NoiseSettings_x24init_0(params_2.Frequency_0, params_2.Octaves_0, params_2.Lacunarity_0, params_2.Gain_0, params_2.WarpStrength_0, params_2.RidgeOffset_0, params_2.Tileable_0, params_2.Direction_0, params_2.Anisotropy_0, params_2.KernelFrequency_0, params_2.Phase_0);
    bool _S973 = (params_2.Kind_0) == 7U;
    float3 position_5 = p_1 * 4.0f;
    float3 _S974 = s_diff_p_0 * 4.0f;
    float time_0 = params_2.Time_0 * 0.15000000596046448f;
    bool _S975 = (params_2.Kind_0) == 8U;
    float3 _S976 = float3(time_0, time_0 * 0.60000002384185791f, time_0 * 0.30000001192092896f);
    float _S977 = - time_0;
    float3 _S978 = float3(_S977 * 0.69999998807907104f, time_0 * 0.40000000596046448f, _S977 * 0.20000000298023224f);
    uint seed_18 = (params_2.Seed_0) ^ 2135587861U;
    uint seed_19 = (params_2.Seed_0) ^ 5369127U;
    float2 _S979 = (float2)0.0f;
    int sampleIndex_2 = int(0);
    float2 noiseValues_0 = _S969;
    float2 s_diff_noiseValues_0 = _S979;
    for(;;)
    {
        if(sampleIndex_2 < noiseCount_0)
        {
        }
        else
        {
            break;
        }
        uint basis_12;
        uint fractal_2;
        uint seed_20;
        float3 position_6;
        float3 s_diff_position_2;
        if(_S971)
        {
            if(sampleIndex_2 == int(0))
            {
                basis_12 = 2U;
                fractal_2 = 0U;
                positionScale_0 = 1.0f;
                position_6 = p_1;
                s_diff_position_2 = s_diff_p_0;
            }
            else
            {
                basis_12 = params_2.BasisType_0;
                fractal_2 = params_2.Fractal_0;
                positionScale_0 = 4.0f;
                position_6 = position_5;
                s_diff_position_2 = _S974;
            }
            seed_20 = params_2.Seed_0;
        }
        else
        {
            if(_S973)
            {
                bool _S980 = sampleIndex_2 == int(0);
                if(_S980)
                {
                    basis_12 = 0U;
                }
                else
                {
                    basis_12 = 1U;
                }
                if(_S980)
                {
                    position_6 = _S976;
                }
                else
                {
                    position_6 = _S978;
                }
                float3 position_7 = p_1 + position_6;
                if(sampleIndex_2 == int(1))
                {
                    fractal_2 = seed_19;
                }
                else
                {
                    fractal_2 = params_2.Seed_0;
                }
                uint _S981 = basis_12;
                uint _S982 = fractal_2;
                basis_12 = params_2.BasisType_0;
                fractal_2 = _S981;
                position_6 = position_7;
                seed_20 = _S982;
            }
            else
            {
                if(_S975)
                {
                    if(sampleIndex_2 == int(1))
                    {
                        basis_12 = 2U;
                        fractal_2 = seed_18;
                    }
                    else
                    {
                        basis_12 = params_2.BasisType_0;
                        fractal_2 = params_2.Seed_0;
                    }
                    uint _S983 = fractal_2;
                    fractal_2 = 0U;
                    seed_20 = _S983;
                }
                else
                {
                    basis_12 = params_2.BasisType_0;
                    fractal_2 = params_2.Fractal_0;
                    seed_20 = params_2.Seed_0;
                }
                position_6 = p_1;
            }
            positionScale_0 = 1.0f;
            s_diff_position_2 = s_diff_p_0;
        }
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S984 = { position_6, s_diff_position_2 };
        DiffPair_float_0 _S985 = s_fwd_TextureNoise_Noise_0(_S984, basis_12, fractal_2, seed_20, _S972, valueFootprint_0 * positionScale_0, derivativeFootprint_2 * positionScale_0);
        noiseValues_0[sampleIndex_2] = _S985.primal_0;
        s_diff_noiseValues_0[sampleIndex_2] = _S985.differential_0;
        sampleIndex_2 = sampleIndex_2 + int(1);
    }
    float s_diff_value_5;
    switch(params_2.Kind_0)
    {
    case 11U:
        {
            DiffPair_vectorx3Cfloatx2C2x3E_0 _S986 = { dpuv_1.primal_0, dpuv_1.differential_0 };
            DiffPair_float_0 _S987 = s_fwd_ProceduralTexture_GeometricMask_0(params_2, _S986);
            positionScale_0 = _S987.primal_0;
            s_diff_value_5 = _S987.differential_0;
            break;
        }
    case 1U:
        {
            float _S988 = floor(params_2.RingCount_0 + 0.5f);
            DiffPair_float_0 _S989 = { (dpuv_1.primal_0.x * _S988 + noiseValues_0.x * params_2.Turbulence_0) * 2.0f * 3.14159274101257324f, (dpuv_1.differential_0.x * _S988 + s_diff_noiseValues_0.x * params_2.Turbulence_0) * 2.0f * 3.14159274101257324f };
            DiffPair_float_0 _S990 = NoiseSecantSinForward_0(_S989);
            DiffPair_float_0 _S991 = { 0.5f + 0.5f * _S990.primal_0, _S990.differential_0 * 0.5f };
            DiffPair_float_0 _S992 = { 0.60000002384185791f, 0.0f };
            DiffPair_float_0 _S993 = NoiseSecantPowForward_0(_S991, _S992);
            positionScale_0 = _S993.primal_0;
            s_diff_value_5 = _S993.differential_0;
            break;
        }
    case 2U:
        {
            DiffPair_vectorx3Cfloatx2C2x3E_0 _S994 = { dpuv_1.primal_0 - 0.5f, dpuv_1.differential_0 };
            DiffPair_float_0 _S995 = s_fwd_length_impl_0(_S994);
            DiffPair_float_0 _S996 = { _S995.primal_0 * params_2.RingCount_0 * 2.0f + noiseValues_0.x * params_2.Turbulence_0 * 0.5f, _S995.differential_0 * params_2.RingCount_0 * 2.0f + s_diff_noiseValues_0.x * params_2.Turbulence_0 * 0.5f };
            DiffPair_float_0 _S997 = _d_frac_0(_S996);
            DiffPair_float_0 _S998 = { 0.0f, 0.0f };
            DiffPair_float_0 _S999 = { 0.80000001192092896f, 0.0f };
            DiffPair_float_0 _S1000 = { _S997.primal_0, _S997.differential_0 };
            DiffPair_float_0 _S1001 = NoiseSecantSmoothForward_0(_S998, _S999, _S1000);
            DiffPair_float_0 _S1002 = { 0.85000002384185791f, 0.0f };
            DiffPair_float_0 _S1003 = { 1.0f, 0.0f };
            DiffPair_float_0 _S1004 = NoiseSecantSmoothForward_0(_S1002, _S1003, _S1000);
            float _S1005 = 1.0f - _S1004.primal_0;
            float _S1006 = _S1001.differential_0 * _S1005 + (0.0f - _S1004.differential_0) * _S1001.primal_0;
            positionScale_0 = _S1001.primal_0 * _S1005;
            s_diff_value_5 = _S1006;
            break;
        }
    case 3U:
        {
            DiffPair_float_0 _S1007 = { noiseValues_0.x * 0.60000002384185791f + noiseValues_0.y * 0.40000000596046448f, s_diff_noiseValues_0.x * 0.60000002384185791f + s_diff_noiseValues_0.y * 0.40000000596046448f };
            DiffPair_float_0 _S1008 = NoiseSecantSaturateForward_0(_S1007);
            if((_S1008.primal_0) > 0.62000000476837158f)
            {
                positionScale_0 = 1.0f;
                s_diff_value_5 = 0.0f;
            }
            else
            {
                if((_S1008.primal_0) < 0.30000001192092896f)
                {
                    positionScale_0 = 0.0f;
                    s_diff_value_5 = 0.0f;
                }
                else
                {
                    positionScale_0 = _S1008.primal_0;
                    s_diff_value_5 = _S1008.differential_0;
                }
            }
            break;
        }
    case 4U:
        {
            bool _S1009 = (params_2.Tileable_0) != 0U;
            int period_17;
            if(_S1009)
            {
                period_17 = NoiseSecantMax_0(int(1), int(floor(params_2.Frequency_0 + 0.5f)));
            }
            else
            {
                period_17 = int(0);
            }
            if(_S1009)
            {
                positionScale_0 = float(period_17);
            }
            else
            {
                positionScale_0 = params_2.Frequency_0;
            }
            DiffPair_vectorx3Cfloatx2C3x3E_0 _S1010 = { p_1 * positionScale_0, s_diff_p_0 * positionScale_0 };
            DiffPair_vectorx3Cfloatx2C2x3E_0 _S1011 = s_fwd_TextureNoise_Worley_0(_S1010, params_2.Seed_0, period_17);
            DiffPair_float_0 _S1012 = { (_S1011.primal_0.y - _S1011.primal_0.x) * 3.0f, (_S1011.differential_0.y - _S1011.differential_0.x) * 3.0f };
            DiffPair_float_0 _S1013 = NoiseSecantSaturateForward_0(_S1012);
            positionScale_0 = _S1013.primal_0;
            s_diff_value_5 = _S1013.differential_0;
            break;
        }
    case 5U:
        {
            float2 _S1014 = float2(int2(params_2.BricksX_0, params_2.BricksY_0));
            float2 brick_0 = dpuv_1.primal_0 * _S1014;
            float2 _S1015 = dpuv_1.differential_0 * _S1014;
            float _S1016 = brick_0.y;
            int row_0 = int(floor(_S1016));
            float shifted_0 = brick_0.x + float(row_0 & int(1)) * 0.5f;
            DiffPair_float_0 _S1017 = { shifted_0, _S1015.x };
            DiffPair_float_0 _S1018 = _d_frac_0(_S1017);
            DiffPair_float_0 _S1019 = { _S1016, _S1015.y };
            DiffPair_float_0 _S1020 = _d_frac_0(_S1019);
            DiffPair_float_0 _S1021 = { _S1018.primal_0, _S1018.differential_0 };
            DiffPair_float_0 _S1022 = { 1.0f - _S1018.primal_0, 0.0f - _S1018.differential_0 };
            DiffPair_float_0 _S1023 = NoiseSecantMinForward_0(_S1021, _S1022);
            DiffPair_float_0 _S1024 = { 0.0f, 0.0f };
            DiffPair_float_0 _S1025 = { params_2.Mortar_0 * float(params_2.BricksX_0) * 0.5f, 0.0f };
            DiffPair_float_0 _S1026 = { _S1023.primal_0, _S1023.differential_0 };
            DiffPair_float_0 _S1027 = NoiseSecantSmoothForward_0(_S1024, _S1025, _S1026);
            DiffPair_float_0 _S1028 = { _S1020.primal_0, _S1020.differential_0 };
            DiffPair_float_0 _S1029 = { 1.0f - _S1020.primal_0, 0.0f - _S1020.differential_0 };
            DiffPair_float_0 _S1030 = NoiseSecantMinForward_0(_S1028, _S1029);
            DiffPair_float_0 _S1031 = { params_2.Mortar_0 * float(params_2.BricksY_0) * 0.5f, 0.0f };
            DiffPair_float_0 _S1032 = { _S1030.primal_0, _S1030.differential_0 };
            DiffPair_float_0 _S1033 = NoiseSecantSmoothForward_0(_S1024, _S1031, _S1032);
            DiffPair_float_0 _S1034 = { _S1027.primal_0, _S1027.differential_0 };
            DiffPair_float_0 _S1035 = { _S1033.primal_0, _S1033.differential_0 };
            DiffPair_float_0 _S1036 = NoiseSecantMinForward_0(_S1034, _S1035);
            int _S1037 = TextureNoise_Wrap_0(int(floor(shifted_0)), NoiseSecantMax_0(params_2.BricksX_0, int(1)));
            int _S1038 = TextureNoise_Wrap_0(row_0, NoiseSecantMax_0(params_2.BricksY_0, int(1)));
            float _S1039 = 0.60000002384185791f + 0.40000000596046448f * TextureNoise_Unit_0(TextureNoise_Hash3_0(int3(_S1037, _S1038, int(0)), params_2.Seed_0));
            float _S1040 = _S1036.primal_0 * _S1039;
            float _S1041 = 0.85000002384185791f + 0.15000000596046448f * noiseValues_0.x;
            float _S1042 = _S1036.differential_0 * _S1039 * _S1041 + s_diff_noiseValues_0.x * 0.15000000596046448f * _S1040;
            positionScale_0 = _S1040 * _S1041;
            s_diff_value_5 = _S1042;
            break;
        }
    case 6U:
        {
            float _S1043 = float(params_2.BricksX_0);
            if(((int(floor(dpuv_1.primal_0.x * _S1043)) + int(floor(dpuv_1.primal_0.y * _S1043))) & int(1)) != int(0))
            {
                noiseCount_0 = int(1);
            }
            else
            {
                noiseCount_0 = int(0);
            }
            positionScale_0 = float(noiseCount_0);
            s_diff_value_5 = 0.0f;
            break;
        }
    case 7U:
        {
            DiffPair_float_0 _S1044 = { noiseValues_0.x, s_diff_noiseValues_0.x };
            DiffPair_float_0 _S1045 = { noiseValues_0.y, s_diff_noiseValues_0.y };
            DiffPair_float_0 _S1046 = { params_2.Choppiness_0, 0.0f };
            DiffPair_float_0 _S1047 = _d_lerp_1(_S1044, _S1045, _S1046);
            if((params_2.Choppiness_0) < 0.0f)
            {
                _S970 = true;
            }
            else
            {
                _S970 = (params_2.Choppiness_0) > 1.0f;
            }
            DiffPair_float_0 _S1048 = { _S1047.primal_0, _S1047.differential_0 };
            DiffPair_float_0 _S1049 = NoiseSaturateRangeForward_0(_S1048, _S970);
            positionScale_0 = _S1049.primal_0;
            s_diff_value_5 = _S1049.differential_0;
            break;
        }
    case 8U:
        {
            float _S1050 = 1.0f - params_2.Coverage_0;
            float _S1051 = params_2.CloudSoftness_0 * 0.5f;
            DiffPair_float_0 _S1052 = { _S1050 - _S1051, 0.0f };
            DiffPair_float_0 _S1053 = { _S1050 + _S1051, 0.0f };
            DiffPair_float_0 _S1054 = { noiseValues_0.x * 0.64999997615814209f + (1.0f - noiseValues_0.y) * 0.34999999403953552f, s_diff_noiseValues_0.x * 0.64999997615814209f + (0.0f - s_diff_noiseValues_0.y) * 0.34999999403953552f };
            DiffPair_float_0 _S1055 = NoiseSecantSmoothForward_0(_S1052, _S1053, _S1054);
            positionScale_0 = _S1055.primal_0;
            s_diff_value_5 = _S1055.differential_0;
            break;
        }
    default:
        {
            float _S1056 = s_diff_noiseValues_0.x;
            positionScale_0 = noiseValues_0.x;
            s_diff_value_5 = _S1056;
            break;
        }
    }
    DiffPair_float_0 _S1057 = { params_2.Contrast_0, 0.0f };
    DiffPair_float_0 _S1058 = { params_2.Bias_0, 0.0f };
    DiffPair_float_0 _S1059 = { (positionScale_0 - 0.5f) * params_2.Contrast_0 + 0.5f + params_2.Bias_0, s_diff_value_5 * params_2.Contrast_0 };
    DiffPair_float_0 _S1060 = NoiseSaturateRangeForward_0(_S1059, (0.5f * NoiseSecantAbsForward_0(_S1057).primal_0 + NoiseSecantAbsForward_0(_S1058).primal_0) > 0.5f);
    DiffPair_float_0 _S1061 = { _S1060.primal_0, _S1060.differential_0 };
    return _S1061;
}

DiffPair_float_0 s_fwd_ProceduralTexture_Scalar_0(ProceduralTexture_Parameters_0 params_3, DiffPair_vectorx3Cfloatx2C2x3E_0 dpuv_2, float derivativeFootprint_3)
{
    DiffPair_vectorx3Cfloatx2C2x3E_0 _S1062 = { dpuv_2.primal_0, dpuv_2.differential_0 };
    DiffPair_float_0 _S1063 = s_fwd_ProceduralTexture_EvaluateScalar_0(params_3, _S1062, 0.0f, derivativeFootprint_3);
    DiffPair_float_0 _S1064 = { _S1063.primal_0, _S1063.differential_0 };
    return _S1064;
}

float3 ProceduralTextureValueGradient_0(ProceduralTexture_Parameters_0 params_4, float2 uv_1, float2 footprint_4)
{
    bool _S1065;
    if((params_4.Kind_0) == 0U)
    {
        if((params_4.BasisType_0) == 0U)
        {
            _S1065 = true;
        }
        else
        {
            _S1065 = (params_4.BasisType_0) == 1U;
        }
    }
    else
    {
        _S1065 = false;
    }
    if(_S1065)
    {
        if((params_4.Fractal_0) == 6U)
        {
            _S1065 = true;
        }
        else
        {
            _S1065 = (params_4.Fractal_0) == 0U;
        }
    }
    else
    {
        _S1065 = false;
    }
    [branch]
    if(_S1065)
    {
        float3 _S1066 = LatticeTextureValueGradient_0(params_4, uv_1, footprint_4);
        return _S1066;
    }
    float3 result_1 = float3((int3)int(0));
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
        bool _S1067 = axis_0 == int(0);
        float2 direction_0;
        if(_S1067)
        {
            direction_0 = float2(1.0f, 0.0f);
        }
        else
        {
            direction_0 = float2(0.0f, 1.0f);
        }
        float halfStep_0;
        if(_S1067)
        {
            halfStep_0 = footprint_4.x;
        }
        else
        {
            halfStep_0 = footprint_4.y;
        }
        NoiseSecantHalfStep_0 = halfStep_0;
        DiffPair_vectorx3Cfloatx2C2x3E_0 _S1068 = { uv_1, direction_0 };
        DiffPair_float_0 evaluated_0 = s_fwd_ProceduralTexture_Scalar_0(params_4, _S1068, halfStep_0);
        result_1[int(0)] = evaluated_0.primal_0;
        result_1[int(1) + axis_0] = evaluated_0.differential_0;
        axis_0 = axis_0 + int(1);
    }
    return result_1;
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
