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

float NoiseBandLimitAttenuation_0(float cycles_0)
{
    float t_0 = 4.71238899230957031f * cycles_0;
    float _S17;
    if(t_0 < 0.00100000004749745f)
    {
        _S17 = 1.0f;
    }
    else
    {
        if(t_0 < 3.14159274101257324f)
        {
            _S17 = sin(t_0) / t_0;
        }
        else
        {
            _S17 = 0.0f;
        }
    }
    return _S17;
}

struct DiffPair_vectorx3Cfloatx2C2x3E_0
{
    float2 primal_0;
    float2 differential_0;
};

float s_primal_ctx_TextureNoise_GradientDot_0(uint h_2, float3 dpp_0)
{
    float _S18;
    switch(h_2 % 12U)
    {
    case 0U:
        {
            _S18 = dpp_0.x + dpp_0.y;
            break;
        }
    case 1U:
        {
            _S18 = - dpp_0.x + dpp_0.y;
            break;
        }
    case 2U:
        {
            _S18 = dpp_0.x - dpp_0.y;
            break;
        }
    case 3U:
        {
            _S18 = - dpp_0.x - dpp_0.y;
            break;
        }
    case 4U:
        {
            _S18 = dpp_0.x + dpp_0.z;
            break;
        }
    case 5U:
        {
            _S18 = - dpp_0.x + dpp_0.z;
            break;
        }
    case 6U:
        {
            _S18 = dpp_0.x - dpp_0.z;
            break;
        }
    case 7U:
        {
            _S18 = - dpp_0.x - dpp_0.z;
            break;
        }
    case 8U:
        {
            _S18 = dpp_0.y + dpp_0.z;
            break;
        }
    case 9U:
        {
            _S18 = - dpp_0.y + dpp_0.z;
            break;
        }
    case 10U:
        {
            _S18 = dpp_0.y - dpp_0.z;
            break;
        }
    default:
        {
            _S18 = - dpp_0.y - dpp_0.z;
            break;
        }
    }
    return _S18;
}

float s_primal_ctx_TextureNoise_LatticeCorner_0(uint basis_2, uint hash_1, float3 dpoffset_0)
{
    float _S19;
    if(basis_2 == 1U)
    {
        _S19 = TextureNoise_Unit_0(hash_1) * 2.0f - 1.0f;
    }
    else
    {
        _S19 = s_primal_ctx_TextureNoise_GradientDot_0(hash_1, dpoffset_0);
    }
    return _S19;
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

float s_primal_ctx_lerp_0(float _S20, float _S21, float _S22)
{
    return lerp(_S20, _S21, _S22);
}

void s_bwd_prop_lerp_0(inout DiffPair_float_0 _S23, inout DiffPair_float_0 _S24, inout DiffPair_float_0 _S25, float _S26)
{
    _d_lerp_0(_S23, _S24, _S25, _S26);
    return;
}

void s_bwd_prop_TextureNoise_LatticeBilinear_0(inout DiffPair_vectorx3Cfloatx2C4x3E_0 dpcorners_0, inout DiffPair_vectorx3Cfloatx2C2x3E_0 dpfade_0, float _s_dOut_0)
{
    float _S27 = dpcorners_0.primal_0.x;
    float _S28 = dpcorners_0.primal_0.y;
    float _S29 = dpfade_0.primal_0.x;
    float _S30 = dpcorners_0.primal_0.z;
    float _S31 = dpcorners_0.primal_0.w;
    float _S32 = s_primal_ctx_lerp_0(_S30, _S31, _S29);
    float _S33 = dpfade_0.primal_0.y;
    DiffPair_float_0 _S34;
    _S34.primal_0 = s_primal_ctx_lerp_0(_S27, _S28, _S29);
    _S34.differential_0 = 0.0f;
    DiffPair_float_0 _S35;
    _S35.primal_0 = _S32;
    _S35.differential_0 = 0.0f;
    DiffPair_float_0 _S36;
    _S36.primal_0 = _S33;
    _S36.differential_0 = 0.0f;
    s_bwd_prop_lerp_0(_S34, _S35, _S36, _s_dOut_0);
    DiffPair_float_0 _S37;
    _S37.primal_0 = _S30;
    _S37.differential_0 = 0.0f;
    DiffPair_float_0 _S38;
    _S38.primal_0 = _S31;
    _S38.differential_0 = 0.0f;
    DiffPair_float_0 _S39;
    _S39.primal_0 = _S29;
    _S39.differential_0 = 0.0f;
    s_bwd_prop_lerp_0(_S37, _S38, _S39, _S35.differential_0);
    DiffPair_float_0 _S40;
    _S40.primal_0 = _S27;
    _S40.differential_0 = 0.0f;
    DiffPair_float_0 _S41;
    _S41.primal_0 = _S28;
    _S41.differential_0 = 0.0f;
    DiffPair_float_0 _S42;
    _S42.primal_0 = _S29;
    _S42.differential_0 = 0.0f;
    s_bwd_prop_lerp_0(_S40, _S41, _S42, _S34.differential_0);
    float2 _S43 = float2(_S39.differential_0 + _S42.differential_0, _S36.differential_0);
    dpfade_0.primal_0 = dpfade_0.primal_0;
    dpfade_0.differential_0 = _S43;
    float4 _S44 = float4(_S40.differential_0, _S41.differential_0, _S37.differential_0, _S38.differential_0);
    dpcorners_0.primal_0 = dpcorners_0.primal_0;
    dpcorners_0.differential_0 = _S44;
    return;
}

struct DiffPair_vectorx3Cfloatx2C3x3E_0
{
    float3 primal_0;
    float3 differential_0;
};

void s_bwd_prop_TextureNoise_LatticeFade_0(inout DiffPair_vectorx3Cfloatx2C3x3E_0 dplocal_1, float3 _s_dOut_1)
{
    float3 _S45 = dplocal_1.primal_0;
    float3 _S46 = _S45 * _S45;
    float3 _S47 = dplocal_1.primal_0 * 6.0f - 15.0f;
    float3 _S48 = _S46 * dplocal_1.primal_0 * _s_dOut_1;
    float3 _S49 = (dplocal_1.primal_0 * _S47 + 10.0f) * _s_dOut_1;
    float3 _S50 = dplocal_1.primal_0 * (dplocal_1.primal_0 * _S49);
    float3 _S51 = _S47 * _S48 + (float3)6.0f * (dplocal_1.primal_0 * _S48) + _S46 * _S49 + _S50 + _S50;
    dplocal_1.primal_0 = dplocal_1.primal_0;
    dplocal_1.differential_0 = _S51;
    return;
}

void s_bwd_prop_TextureNoise_GradientDot_0(uint h_3, inout DiffPair_vectorx3Cfloatx2C3x3E_0 dpp_1, float _s_dOut_2)
{
    float3 _S52;
    switch(h_3 % 12U)
    {
    case 0U:
        {
            _S52 = float3(_s_dOut_2, _s_dOut_2, 0.0f);
            break;
        }
    case 1U:
        {
            _S52 = float3(- _s_dOut_2, _s_dOut_2, 0.0f);
            break;
        }
    case 2U:
        {
            _S52 = float3(_s_dOut_2, - _s_dOut_2, 0.0f);
            break;
        }
    case 3U:
        {
            float _S53 = - _s_dOut_2;
            _S52 = float3(_S53, _S53, 0.0f);
            break;
        }
    case 4U:
        {
            _S52 = float3(_s_dOut_2, 0.0f, _s_dOut_2);
            break;
        }
    case 5U:
        {
            _S52 = float3(- _s_dOut_2, 0.0f, _s_dOut_2);
            break;
        }
    case 6U:
        {
            _S52 = float3(_s_dOut_2, 0.0f, - _s_dOut_2);
            break;
        }
    case 7U:
        {
            float _S54 = - _s_dOut_2;
            _S52 = float3(_S54, 0.0f, _S54);
            break;
        }
    case 8U:
        {
            _S52 = float3(0.0f, _s_dOut_2, _s_dOut_2);
            break;
        }
    case 9U:
        {
            _S52 = float3(0.0f, - _s_dOut_2, _s_dOut_2);
            break;
        }
    case 10U:
        {
            _S52 = float3(0.0f, _s_dOut_2, - _s_dOut_2);
            break;
        }
    default:
        {
            float _S55 = - _s_dOut_2;
            _S52 = float3(0.0f, _S55, _S55);
            break;
        }
    }
    dpp_1.primal_0 = dpp_1.primal_0;
    dpp_1.differential_0 = _S52;
    return;
}

void s_bwd_prop_TextureNoise_LatticeCorner_0(uint basis_3, uint hash_2, inout DiffPair_vectorx3Cfloatx2C3x3E_0 dpoffset_1, float _s_dOut_3)
{
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S56 = dpoffset_1;
    float3 _S57 = (float3)0.0f;
    float3 _S58;
    if(basis_3 == 1U)
    {
        _S58 = _S57;
    }
    else
    {
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S59;
        _S59.primal_0 = _S56.primal_0;
        _S59.differential_0 = _S57;
        s_bwd_prop_TextureNoise_GradientDot_0(hash_2, _S59, _s_dOut_3);
        _S58 = _S59.differential_0;
    }
    dpoffset_1.primal_0 = dpoffset_1.primal_0;
    dpoffset_1.differential_0 = _S58;
    return;
}

void s_bwd_prop_LatticeNoiseXY_0(uint basis_4, inout DiffPair_vectorx3Cfloatx2C2x3E_0 dpposition_0, uint4 hashes_1, float _s_dOut_4)
{
    float4 corners_2 = (float4)0.0f;
    float3 _S60 = float3(dpposition_0.primal_0, 0.0f);
    float _S61 = s_primal_ctx_TextureNoise_LatticeCorner_0(basis_4, hashes_1[int(0)], _S60);
    float4 _S62 = corners_2;
    _S62[int(0)] = _S61;
    float3 _S63 = float3(dpposition_0.primal_0 - float2(1.0f, 0.0f), 0.0f);
    _S62[int(1)] = s_primal_ctx_TextureNoise_LatticeCorner_0(basis_4, hashes_1[int(1)], _S63);
    float3 _S64 = float3(dpposition_0.primal_0 - float2(0.0f, 1.0f), 0.0f);
    _S62[int(2)] = s_primal_ctx_TextureNoise_LatticeCorner_0(basis_4, hashes_1[int(2)], _S64);
    float3 _S65 = float3(dpposition_0.primal_0 - float2(1.0f, 1.0f), 0.0f);
    _S62[int(3)] = s_primal_ctx_TextureNoise_LatticeCorner_0(basis_4, hashes_1[int(3)], _S65);
    float2 _S66 = s_primal_ctx_TextureNoise_LatticeFade_0(_S60).xy;
    DiffPair_vectorx3Cfloatx2C4x3E_0 _S67;
    _S67.primal_0 = _S62;
    _S67.differential_0 = corners_2;
    float2 _S68 = (float2)0.0f;
    DiffPair_vectorx3Cfloatx2C2x3E_0 _S69;
    _S69.primal_0 = _S66;
    _S69.differential_0 = _S68;
    s_bwd_prop_TextureNoise_LatticeBilinear_0(_S67, _S69, _s_dOut_4);
    float3 _S70 = float3(_S69.differential_0[int(0)], _S69.differential_0[int(1)], 0.0f);
    float3 _S71 = (float3)0.0f;
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S72;
    _S72.primal_0 = _S60;
    _S72.differential_0 = _S71;
    s_bwd_prop_TextureNoise_LatticeFade_0(_S72, _S70);
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S73;
    _S73.primal_0 = _S65;
    _S73.differential_0 = _S71;
    s_bwd_prop_TextureNoise_LatticeCorner_0(basis_4, hashes_1[int(3)], _S73, _S67.differential_0[int(3)]);
    float2 _S74 = _S73.differential_0.xy;
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S75;
    _S75.primal_0 = _S64;
    _S75.differential_0 = _S71;
    s_bwd_prop_TextureNoise_LatticeCorner_0(basis_4, hashes_1[int(2)], _S75, _S67.differential_0[int(2)]);
    float2 _S76 = _S75.differential_0.xy;
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S77;
    _S77.primal_0 = _S63;
    _S77.differential_0 = _S71;
    s_bwd_prop_TextureNoise_LatticeCorner_0(basis_4, hashes_1[int(1)], _S77, _S67.differential_0[int(1)]);
    float2 _S78 = _S77.differential_0.xy;
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S79;
    _S79.primal_0 = _S60;
    _S79.differential_0 = _S71;
    s_bwd_prop_TextureNoise_LatticeCorner_0(basis_4, hashes_1[int(0)], _S79, _S67.differential_0[int(0)]);
    float2 _S80 = _S74 + _S76 + _S78 + (_S72.differential_0 + _S79.differential_0).xy;
    dpposition_0.primal_0 = dpposition_0.primal_0;
    dpposition_0.differential_0 = _S80;
    return;
}

void s_bwd_LatticeNoiseXY_0(uint _S81, inout DiffPair_vectorx3Cfloatx2C2x3E_0 _S82, uint4 _S83, float _S84)
{
    s_bwd_prop_LatticeNoiseXY_0(_S81, _S82, _S83, _S84);
    return;
}

float3 LatticeTextureValueGradient_0(ProceduralTexture_Parameters_0 params_0, float2 uv_0, float2 footprint_1)
{
    bool tileable_0 = (params_0.Tileable_0) != 0U;
    bool singleOctave_0 = (params_0.Fractal_0) == 6U;
    float _S85 = max(params_0.Frequency_0, 0.00100000004749745f);
    float _S86;
    if(tileable_0)
    {
        _S86 = max(1.0f, floor(params_0.Lacunarity_0 + 0.5f));
    }
    else
    {
        _S86 = params_0.Lacunarity_0;
    }
    int _S87;
    if(singleOctave_0)
    {
        _S87 = int(1);
    }
    else
    {
        _S87 = clamp(params_0.Octaves_0, int(1), int(12));
    }
    float2 slope_1;
    float3 _S88 = (float3)0.0f;
    int octave_0 = int(0);
    float frequency_0 = _S85;
    float3 sum_0 = _S88;
    float normalization_0 = 0.0f;
    float amplitude_0 = 1.0f;
    [loop]
    for(;;)
    {
        if(octave_0 < _S87)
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
        uint _S89 = TextureNoise_Hash_0(params_0.Seed_0 + uint(octave_0 * int(1013)));
        float2 position_1 = uv_0 * scale_0;
        int2 _S90 = int2(floor(position_1));
        uint4 hashes_2;
        int3 _S91 = TextureNoise_WrapCell_0(int3(_S90, int(0)), period_2);
        hashes_2[int(0)] = TextureNoise_Hash3_0(_S91, _S89);
        int3 _S92 = TextureNoise_WrapCell_0(int3(_S90 + int2(int(1), int(0)), int(0)), period_2);
        hashes_2[int(1)] = TextureNoise_Hash3_0(_S92, _S89);
        int3 _S93 = TextureNoise_WrapCell_0(int3(_S90 + int2(int(0), int(1)), int(0)), period_2);
        hashes_2[int(2)] = TextureNoise_Hash3_0(_S93, _S89);
        int3 _S94 = TextureNoise_WrapCell_0(int3(_S90 + int2(int(1), int(1)), int(0)), period_2);
        hashes_2[int(3)] = TextureNoise_Hash3_0(_S94, _S89);
        float2 _S95 = (float2)0.0f;
        DiffPair_vectorx3Cfloatx2C2x3E_0 latticePosition_0;
        latticePosition_0.primal_0 = position_1 - float2(_S90);
        latticePosition_0.differential_0 = _S95;
        s_bwd_LatticeNoiseXY_0(params_0.BasisType_0, latticePosition_0, hashes_2, 1.0f);
        float value_3 = LatticeNoiseXY_0(params_0.BasisType_0, latticePosition_0.primal_0, hashes_2);
        float2 slope_2 = latticePosition_0.differential_0 * scale_0;
        float value_4;
        if((params_0.BasisType_0) == 0U)
        {
            float value_5 = value_3 * 0.94999998807907104f;
            float _S96 = clamp(value_5, -1.0f, 1.0f);
            slope_1 = LatticeSecantClip_0(value_5, slope_2 * 0.94999998807907104f, footprint_1, -1.0f, 1.0f);
            value_4 = _S96;
        }
        else
        {
            slope_1 = slope_2;
            value_4 = value_3;
        }
        float3 sum_1 = sum_0 + float3(value_4, slope_1 * float2(NoiseBandLimitAttenuation_0(scale_0 * footprint_1.x), NoiseBandLimitAttenuation_0(scale_0 * footprint_1.y))) * amplitude_0;
        float normalization_1 = normalization_0 + amplitude_0;
        float amplitude_1 = amplitude_0 * params_0.Gain_0;
        float frequency_1 = frequency_0 * _S86;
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
    float _S97 = sum_0.x + 0.5f;
    float value_6 = (saturate(_S97) - 0.5f) * params_0.Contrast_0 + 0.5f + params_0.Bias_0;
    float2 slope_3 = LatticeSecantClip_0(_S97, sum_0.yz, footprint_1, 0.0f, 1.0f) * params_0.Contrast_0;
    if((0.5f * abs(params_0.Contrast_0) + abs(params_0.Bias_0)) > 0.5f)
    {
        slope_1 = LatticeSecantClip_0(value_6, slope_3, footprint_1, 0.0f, 1.0f);
    }
    else
    {
        bool _S98;
        if(value_6 <= 0.0f)
        {
            _S98 = true;
        }
        else
        {
            _S98 = value_6 >= 1.0f;
        }
        if(_S98)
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
    TextureNoise_NoiseSettings_0 _S99;
    _S99.Frequency_1 = Frequency_2;
    _S99.Octaves_1 = Octaves_2;
    _S99.Lacunarity_1 = Lacunarity_2;
    _S99.Gain_1 = Gain_2;
    _S99.WarpStrength_1 = WarpStrength_2;
    _S99.RidgeOffset_1 = RidgeOffset_2;
    _S99.Tileable_1 = Tileable_2;
    _S99.Direction_1 = Direction_2;
    _S99.Anisotropy_1 = Anisotropy_2;
    _S99.KernelFrequency_1 = KernelFrequency_2;
    _S99.Phase_1 = Phase_2;
    return _S99;
}

float NoiseSecantHalfRange_0(float derivative_1)
{
    return abs(derivative_1) * NoiseSecantHalfStep_0;
}

DiffPair_float_0 NoiseSecantMaxForward_0(DiffPair_float_0 a_0, DiffPair_float_0 b_0)
{
    float chooseA_0 = 1.0f - NoiseSecantFractionBelow_0(a_0.primal_0 - b_0.primal_0, NoiseSecantHalfRange_0(a_0.differential_0 - b_0.differential_0), 0.0f);
    DiffPair_float_0 _S100 = { max(a_0.primal_0, b_0.primal_0), chooseA_0 * a_0.differential_0 + (1.0f - chooseA_0) * b_0.differential_0 };
    return _S100;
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
    DiffPair_float_0 _S101 = { saturate(x_2.primal_0), (NoiseSecantFractionBelow_0(x_2.primal_0, halfRange_1, 1.0f) - NoiseSecantFractionBelow_0(x_2.primal_0, halfRange_1, 0.0f)) * x_2.differential_0 };
    return _S101;
}

DiffPair_float_0 _d_dot_0(DiffPair_vectorx3Cfloatx2C3x3E_0 dpx_2, DiffPair_vectorx3Cfloatx2C3x3E_0 dpy_2)
{
    DiffPair_float_0 _S102 = { dpx_2.primal_0[int(0)] * dpy_2.primal_0[int(0)] + dpx_2.primal_0[int(1)] * dpy_2.primal_0[int(1)] + dpx_2.primal_0[int(2)] * dpy_2.primal_0[int(2)], dpx_2.primal_0[int(0)] * dpy_2.differential_0[int(0)] + dpy_2.primal_0[int(0)] * dpx_2.differential_0[int(0)] + dpx_2.primal_0[int(1)] * dpy_2.differential_0[int(1)] + dpy_2.primal_0[int(1)] * dpx_2.differential_0[int(1)] + dpx_2.primal_0[int(2)] * dpy_2.differential_0[int(2)] + dpy_2.primal_0[int(2)] * dpx_2.differential_0[int(2)] };
    return _S102;
}

DiffPair_float_0 NoiseSecantMinForward_0(DiffPair_float_0 a_2, DiffPair_float_0 b_2)
{
    float chooseA_1 = NoiseSecantFractionBelow_0(a_2.primal_0 - b_2.primal_0, NoiseSecantHalfRange_0(a_2.differential_0 - b_2.differential_0), 0.0f);
    DiffPair_float_0 _S103 = { min(a_2.primal_0, b_2.primal_0), chooseA_1 * a_2.differential_0 + (1.0f - chooseA_1) * b_2.differential_0 };
    return _S103;
}

DiffPair_float_0 _d_sqrt_0(DiffPair_float_0 dpx_3)
{
    DiffPair_float_0 _S104 = { sqrt(dpx_3.primal_0), 0.5f / sqrt(max(1.00000001168609742e-07f, dpx_3.primal_0)) * dpx_3.differential_0 };
    return _S104;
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
    DiffPair_float_0 _S105 = { value_7, derivative_2 };
    return _S105;
}

DiffPair_float_0 NoiseSecantClampForward_0(DiffPair_float_0 x_4, DiffPair_float_0 low_2, DiffPair_float_0 high_2)
{
    float halfRange_2 = NoiseSecantHalfRange_0(x_4.differential_0);
    float below_0 = NoiseSecantFractionBelow_0(x_4.primal_0, halfRange_2, low_2.primal_0);
    float above_0 = 1.0f - NoiseSecantFractionBelow_0(x_4.primal_0, halfRange_2, high_2.primal_0);
    DiffPair_float_0 _S106 = { clamp(x_4.primal_0, low_2.primal_0, high_2.primal_0), max(1.0f - below_0 - above_0, 0.0f) * x_4.differential_0 + below_0 * low_2.differential_0 + above_0 * high_2.differential_0 };
    return _S106;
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
        float _S107;
        if(insideBand_0)
        {
            _S107 = slopeT_0 * value_9.differential_0 / width_0;
        }
        else
        {
            _S107 = 0.0f;
        }
        derivative_3 = derivative_3 + _S107;
    }
    DiffPair_float_0 _S108 = { NoiseSmoothValue_0(a_4.primal_0, b_4.primal_0, value_9.primal_0), derivative_3 };
    return _S108;
}

float NoiseSecantSinc_0(float s_0)
{
    float _S109;
    if((abs(s_0)) < 0.00009999999747379f)
    {
        _S109 = 1.0f;
    }
    else
    {
        _S109 = sin(s_0) / s_0;
    }
    return _S109;
}

DiffPair_float_0 NoiseSecantCosForward_0(DiffPair_float_0 x_6)
{
    DiffPair_float_0 _S110 = { cos(x_6.primal_0), - sin(x_6.primal_0) * x_6.differential_0 * NoiseSecantSinc_0(x_6.differential_0 * NoiseSecantHalfStep_0) };
    return _S110;
}

DiffPair_float_0 NoiseSecantSinForward_0(DiffPair_float_0 x_7)
{
    DiffPair_float_0 _S111 = { sin(x_7.primal_0), cos(x_7.primal_0) * x_7.differential_0 * NoiseSecantSinc_0(x_7.differential_0 * NoiseSecantHalfStep_0) };
    return _S111;
}

DiffPair_float_0 _d_exp_0(DiffPair_float_0 dpx_4)
{
    float _S112 = exp(dpx_4.primal_0);
    DiffPair_float_0 _S113 = { _S112, _S112 * dpx_4.differential_0 };
    return _S113;
}

DiffPair_float_0 NoiseSecantAbsForward_0(DiffPair_float_0 x_8)
{
    float halfRange_3 = NoiseSecantHalfRange_0(x_8.differential_0);
    float slope_4;
    if(halfRange_3 > 0.0f)
    {
        slope_4 = clamp(x_8.primal_0 / halfRange_3, -1.0f, 1.0f);
    }
    else
    {
        slope_4 = float(sign(x_8.primal_0));
    }
    DiffPair_float_0 _S114 = { abs(x_8.primal_0), slope_4 * x_8.differential_0 };
    return _S114;
}

DiffPair_vectorx3Cfloatx2C3x3E_0 _d_lerp_vector_0(DiffPair_vectorx3Cfloatx2C3x3E_0 dpx_5, DiffPair_vectorx3Cfloatx2C3x3E_0 dpy_3, DiffPair_vectorx3Cfloatx2C3x3E_0 dpz_0)
{
    DiffPair_float_0 _S115 = { dpx_5.primal_0[int(0)], dpx_5.differential_0[int(0)] };
    DiffPair_float_0 _S116 = { dpy_3.primal_0[int(0)], dpy_3.differential_0[int(0)] };
    DiffPair_float_0 _S117 = { dpz_0.primal_0[int(0)], dpz_0.differential_0[int(0)] };
    DiffPair_float_0 dp_elem_0 = _d_lerp_1(_S115, _S116, _S117);
    float3 result_0;
    result_0[int(0)] = dp_elem_0.primal_0;
    float3 d_result_0;
    d_result_0[int(0)] = dp_elem_0.differential_0;
    DiffPair_float_0 _S118 = { dpx_5.primal_0[int(1)], dpx_5.differential_0[int(1)] };
    DiffPair_float_0 _S119 = { dpy_3.primal_0[int(1)], dpy_3.differential_0[int(1)] };
    DiffPair_float_0 _S120 = { dpz_0.primal_0[int(1)], dpz_0.differential_0[int(1)] };
    DiffPair_float_0 dp_elem_1 = _d_lerp_1(_S118, _S119, _S120);
    result_0[int(1)] = dp_elem_1.primal_0;
    d_result_0[int(1)] = dp_elem_1.differential_0;
    DiffPair_float_0 _S121 = { dpx_5.primal_0[int(2)], dpx_5.differential_0[int(2)] };
    DiffPair_float_0 _S122 = { dpy_3.primal_0[int(2)], dpy_3.differential_0[int(2)] };
    DiffPair_float_0 _S123 = { dpz_0.primal_0[int(2)], dpz_0.differential_0[int(2)] };
    DiffPair_float_0 dp_elem_2 = _d_lerp_1(_S121, _S122, _S123);
    result_0[int(2)] = dp_elem_2.primal_0;
    d_result_0[int(2)] = dp_elem_2.differential_0;
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S124 = { result_0, d_result_0 };
    return _S124;
}

int2 NoiseSecantClamp_1(int2 x_9, int2 low_3, int2 high_3)
{
    return clamp(x_9, low_3, high_3);
}

DiffPair_float_0 _d_frac_0(DiffPair_float_0 dpx_6)
{
    DiffPair_float_0 _S125 = { frac(dpx_6.primal_0), dpx_6.differential_0 };
    return _S125;
}

DiffPair_vectorx3Cfloatx2C2x3E_0 _d_frac_vector_0(DiffPair_vectorx3Cfloatx2C2x3E_0 dpx_7)
{
    DiffPair_vectorx3Cfloatx2C2x3E_0 _S126 = { frac(dpx_7.primal_0), dpx_7.differential_0 };
    return _S126;
}

DiffPair_float_0 NoiseSecantPowForward_0(DiffPair_float_0 x_10, DiffPair_float_0 y_1)
{
    float value_10 = pow(x_10.primal_0, y_1.primal_0);
    float step_2 = x_10.differential_0 * NoiseSecantHalfStep_0;
    bool _S127 = (x_10.primal_0) > 0.0f;
    float derivative_4;
    if(_S127)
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
    if(_S127)
    {
        derivative_4 = derivative_4 + value_10 * log(x_10.primal_0) * y_1.differential_0;
    }
    DiffPair_float_0 _S128 = { value_10, derivative_4 };
    return _S128;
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
    float _S129 = saturate(x_11.primal_0);
    float _S130;
    if(inside_0)
    {
        _S130 = x_11.differential_0;
    }
    else
    {
        _S130 = 0.0f;
    }
    DiffPair_float_0 _S131 = { _S129, _S130 };
    return _S131;
}

DiffPair_vectorx3Cfloatx2C2x3E_0 s_fwd_NoiseSecantSqrt_0(DiffPair_vectorx3Cfloatx2C2x3E_0 dpx_8)
{
    DiffPair_float_0 _S132 = { dpx_8.primal_0.x, dpx_8.differential_0.x };
    DiffPair_float_0 _S133 = NoiseSecantSqrtForward_0(_S132);
    DiffPair_float_0 _S134 = { dpx_8.primal_0.y, dpx_8.differential_0.y };
    DiffPair_float_0 _S135 = NoiseSecantSqrtForward_0(_S134);
    DiffPair_vectorx3Cfloatx2C2x3E_0 _S136 = { float2(_S133.primal_0, _S135.primal_0), float2(_S133.differential_0, _S135.differential_0) };
    return _S136;
}

DiffPair_vectorx3Cfloatx2C2x3E_0 s_fwd_TextureNoise_Worley_0(DiffPair_vectorx3Cfloatx2C3x3E_0 dpp_2, uint seed_2, int period_3)
{
    int3 _S137 = int3(floor(dpp_2.primal_0));
    float3 _S138 = dpp_2.primal_0 - float3(_S137);
    float2 _S139 = (float2)1.0e+09f;
    float2 _S140 = (float2)0.0f;
    int z_1 = int(-1);
    float2 distances_0 = _S139;
    float2 s_diff_distances_0 = _S140;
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
                int3 offset_1 = int3(x_12, y_2, z_1);
                int3 _S141 = TextureNoise_WrapCell_0(_S137 + offset_1, period_3);
                uint h_4 = TextureNoise_Hash3_0(_S141, seed_2);
                DiffPair_vectorx3Cfloatx2C3x3E_0 _S142 = { float3(offset_1) - _S138 + float3(TextureNoise_Unit_0(h_4), TextureNoise_Unit_0(TextureNoise_Hash_0(h_4 ^ 1757159915U)), TextureNoise_Unit_0(TextureNoise_Hash_0(h_4 ^ 48610963U))), (float3)0.0f - dpp_2.differential_0 };
                DiffPair_float_0 _S143 = _d_dot_0(_S142, _S142);
                float _S144 = distances_1.x;
                float _S145 = s_diff_distances_1.x;
                float2 distances_2;
                float2 s_diff_distances_2;
                if((_S143.primal_0) < _S144)
                {
                    distances_2 = distances_1;
                    distances_2[int(1)] = _S144;
                    s_diff_distances_2 = s_diff_distances_1;
                    s_diff_distances_2[int(1)] = _S145;
                    distances_2[int(0)] = _S143.primal_0;
                    s_diff_distances_2[int(0)] = _S143.differential_0;
                    distances_1 = distances_2;
                    s_diff_distances_1 = s_diff_distances_2;
                }
                else
                {
                    if((_S143.primal_0) < (distances_1.y))
                    {
                        distances_2 = distances_1;
                        distances_2[int(1)] = _S143.primal_0;
                        s_diff_distances_2 = s_diff_distances_1;
                        s_diff_distances_2[int(1)] = _S143.differential_0;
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
    DiffPair_float_0 _S146 = { distances_0.x, s_diff_distances_0.x };
    DiffPair_float_0 _S147 = { distances_0.y, s_diff_distances_0.y };
    DiffPair_float_0 _S148 = NoiseSecantMinForward_0(_S146, _S147);
    DiffPair_float_0 _S149 = NoiseSecantMaxForward_0(_S146, _S147);
    DiffPair_vectorx3Cfloatx2C2x3E_0 _S150 = { float2(_S148.primal_0, _S149.primal_0), float2(_S148.differential_0, _S149.differential_0) };
    DiffPair_vectorx3Cfloatx2C2x3E_0 _S151 = s_fwd_NoiseSecantSqrt_0(_S150);
    DiffPair_vectorx3Cfloatx2C2x3E_0 _S152 = { _S151.primal_0, _S151.differential_0 };
    return _S152;
}

DiffPair_vectorx3Cfloatx2C3x3E_0 s_fwd_TextureNoise_LatticeFade_0(DiffPair_vectorx3Cfloatx2C3x3E_0 dplocal_2)
{
    float3 _S153 = dplocal_2.primal_0;
    float3 _S154 = _S153 * _S153;
    float3 _S155 = dplocal_2.differential_0 * dplocal_2.primal_0;
    float3 _S156 = _S154 * dplocal_2.primal_0;
    float3 _S157 = dplocal_2.primal_0 * 6.0f - 15.0f;
    float3 _S158 = dplocal_2.primal_0 * _S157 + 10.0f;
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S159 = { _S156 * _S158, ((_S155 + _S155) * dplocal_2.primal_0 + dplocal_2.differential_0 * _S154) * _S158 + (dplocal_2.differential_0 * _S157 + dplocal_2.differential_0 * 6.0f * dplocal_2.primal_0) * _S156 };
    return _S159;
}

DiffPair_float_0 s_fwd_TextureNoise_GradientDot_0(uint h_5, DiffPair_vectorx3Cfloatx2C3x3E_0 dpp_3)
{
    switch(h_5 % 12U)
    {
    case 0U:
        {
            DiffPair_float_0 _S160 = { dpp_3.primal_0.x + dpp_3.primal_0.y, dpp_3.differential_0.x + dpp_3.differential_0.y };
            return _S160;
        }
    case 1U:
        {
            DiffPair_float_0 _S161 = { - dpp_3.primal_0.x + dpp_3.primal_0.y, - dpp_3.differential_0.x + dpp_3.differential_0.y };
            return _S161;
        }
    case 2U:
        {
            DiffPair_float_0 _S162 = { dpp_3.primal_0.x - dpp_3.primal_0.y, dpp_3.differential_0.x - dpp_3.differential_0.y };
            return _S162;
        }
    case 3U:
        {
            DiffPair_float_0 _S163 = { - dpp_3.primal_0.x - dpp_3.primal_0.y, - dpp_3.differential_0.x - dpp_3.differential_0.y };
            return _S163;
        }
    case 4U:
        {
            DiffPair_float_0 _S164 = { dpp_3.primal_0.x + dpp_3.primal_0.z, dpp_3.differential_0.x + dpp_3.differential_0.z };
            return _S164;
        }
    case 5U:
        {
            DiffPair_float_0 _S165 = { - dpp_3.primal_0.x + dpp_3.primal_0.z, - dpp_3.differential_0.x + dpp_3.differential_0.z };
            return _S165;
        }
    case 6U:
        {
            DiffPair_float_0 _S166 = { dpp_3.primal_0.x - dpp_3.primal_0.z, dpp_3.differential_0.x - dpp_3.differential_0.z };
            return _S166;
        }
    case 7U:
        {
            DiffPair_float_0 _S167 = { - dpp_3.primal_0.x - dpp_3.primal_0.z, - dpp_3.differential_0.x - dpp_3.differential_0.z };
            return _S167;
        }
    case 8U:
        {
            DiffPair_float_0 _S168 = { dpp_3.primal_0.y + dpp_3.primal_0.z, dpp_3.differential_0.y + dpp_3.differential_0.z };
            return _S168;
        }
    case 9U:
        {
            DiffPair_float_0 _S169 = { - dpp_3.primal_0.y + dpp_3.primal_0.z, - dpp_3.differential_0.y + dpp_3.differential_0.z };
            return _S169;
        }
    case 10U:
        {
            DiffPair_float_0 _S170 = { dpp_3.primal_0.y - dpp_3.primal_0.z, dpp_3.differential_0.y - dpp_3.differential_0.z };
            return _S170;
        }
    default:
        {
            DiffPair_float_0 _S171 = { - dpp_3.primal_0.y - dpp_3.primal_0.z, - dpp_3.differential_0.y - dpp_3.differential_0.z };
            return _S171;
        }
    }
}

DiffPair_float_0 s_fwd_TextureNoise_LatticeCorner_0(uint basis_5, uint hash_3, DiffPair_vectorx3Cfloatx2C3x3E_0 dpoffset_2)
{
    float _S172;
    float _S173;
    if(basis_5 == 1U)
    {
        _S172 = TextureNoise_Unit_0(hash_3) * 2.0f - 1.0f;
        _S173 = 0.0f;
    }
    else
    {
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S174 = { dpoffset_2.primal_0, dpoffset_2.differential_0 };
        DiffPair_float_0 _S175 = s_fwd_TextureNoise_GradientDot_0(hash_3, _S174);
        _S172 = _S175.primal_0;
        _S173 = _S175.differential_0;
    }
    DiffPair_float_0 _S176 = { _S172, _S173 };
    return _S176;
}

DiffPair_float_0 s_fwd_TextureNoise_LatticeBilinear_0(DiffPair_vectorx3Cfloatx2C4x3E_0 dpcorners_1, DiffPair_vectorx3Cfloatx2C2x3E_0 dpfade_1)
{
    DiffPair_float_0 _S177 = { dpcorners_1.primal_0.x, dpcorners_1.differential_0.x };
    DiffPair_float_0 _S178 = { dpcorners_1.primal_0.y, dpcorners_1.differential_0.y };
    DiffPair_float_0 _S179 = { dpfade_1.primal_0.x, dpfade_1.differential_0.x };
    DiffPair_float_0 _S180 = _d_lerp_1(_S177, _S178, _S179);
    DiffPair_float_0 _S181 = { dpcorners_1.primal_0.z, dpcorners_1.differential_0.z };
    DiffPair_float_0 _S182 = { dpcorners_1.primal_0.w, dpcorners_1.differential_0.w };
    DiffPair_float_0 _S183 = _d_lerp_1(_S181, _S182, _S179);
    DiffPair_float_0 _S184 = { _S180.primal_0, _S180.differential_0 };
    DiffPair_float_0 _S185 = { _S183.primal_0, _S183.differential_0 };
    DiffPair_float_0 _S186 = { dpfade_1.primal_0.y, dpfade_1.differential_0.y };
    DiffPair_float_0 _S187 = _d_lerp_1(_S184, _S185, _S186);
    DiffPair_float_0 _S188 = { _S187.primal_0, _S187.differential_0 };
    return _S188;
}

DiffPair_float_0 s_fwd_TextureNoise_InterpolateLatticeNoise_0(uint basis_6, DiffPair_vectorx3Cfloatx2C3x3E_0 dpp_4, uint seed_3, int period_4)
{
    int3 _S189 = int3(floor(dpp_4.primal_0));
    float3 local_1 = dpp_4.primal_0 - float3(_S189);
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S190 = { local_1, dpp_4.differential_0 };
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S191 = s_fwd_TextureNoise_LatticeFade_0(_S190);
    int x0_0 = TextureNoise_Wrap_0(_S189.x, period_4);
    int y0_0 = TextureNoise_Wrap_0(_S189.y, period_4);
    int z0_0 = TextureNoise_Wrap_0(_S189.z, period_4);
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
    DiffPair_float_0 _S192 = s_fwd_TextureNoise_LatticeCorner_0(basis_6, TextureNoise_Hash_0(mx0_0 ^ hy00_0), _S190);
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S193 = { local_1 - float3(1.0f, 0.0f, 0.0f), dpp_4.differential_0 };
    DiffPair_float_0 _S194 = s_fwd_TextureNoise_LatticeCorner_0(basis_6, TextureNoise_Hash_0(mx1_0 ^ hy00_0), _S193);
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S195 = { local_1 - float3(0.0f, 1.0f, 0.0f), dpp_4.differential_0 };
    DiffPair_float_0 _S196 = s_fwd_TextureNoise_LatticeCorner_0(basis_6, TextureNoise_Hash_0(mx0_0 ^ hy10_0), _S195);
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S197 = { local_1 - float3(1.0f, 1.0f, 0.0f), dpp_4.differential_0 };
    DiffPair_float_0 _S198 = s_fwd_TextureNoise_LatticeCorner_0(basis_6, TextureNoise_Hash_0(mx1_0 ^ hy10_0), _S197);
    DiffPair_vectorx3Cfloatx2C4x3E_0 _S199 = { float4(_S192.primal_0, _S194.primal_0, _S196.primal_0, _S198.primal_0), float4(_S192.differential_0, _S194.differential_0, _S196.differential_0, _S198.differential_0) };
    DiffPair_vectorx3Cfloatx2C2x3E_0 _S200 = { _S191.primal_0.xy, _S191.differential_0.xy };
    DiffPair_float_0 _S201 = s_fwd_TextureNoise_LatticeBilinear_0(_S199, _S200);
    float _S202 = _S191.primal_0.z;
    float _S203 = _S191.differential_0.z;
    if(_S202 == 0.0f)
    {
        DiffPair_float_0 _S204 = { _S201.primal_0, _S201.differential_0 };
        return _S204;
    }
    uint hz1_0 = TextureNoise_Hash_0((uint(z1_1) * 3407524639U) ^ seed_3);
    uint hy01_0 = TextureNoise_Hash_0(my0_0 ^ hz1_0);
    uint hy11_0 = TextureNoise_Hash_0(my1_0 ^ hz1_0);
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S205 = { local_1 - float3(0.0f, 0.0f, 1.0f), dpp_4.differential_0 };
    DiffPair_float_0 _S206 = s_fwd_TextureNoise_LatticeCorner_0(basis_6, TextureNoise_Hash_0(mx0_0 ^ hy01_0), _S205);
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S207 = { local_1 - float3(1.0f, 0.0f, 1.0f), dpp_4.differential_0 };
    DiffPair_float_0 _S208 = s_fwd_TextureNoise_LatticeCorner_0(basis_6, TextureNoise_Hash_0(mx1_0 ^ hy01_0), _S207);
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S209 = { local_1 - float3(0.0f, 1.0f, 1.0f), dpp_4.differential_0 };
    DiffPair_float_0 _S210 = s_fwd_TextureNoise_LatticeCorner_0(basis_6, TextureNoise_Hash_0(mx0_0 ^ hy11_0), _S209);
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S211 = { local_1 - float3(1.0f, 1.0f, 1.0f), dpp_4.differential_0 };
    DiffPair_float_0 _S212 = s_fwd_TextureNoise_LatticeCorner_0(basis_6, TextureNoise_Hash_0(mx1_0 ^ hy11_0), _S211);
    DiffPair_vectorx3Cfloatx2C4x3E_0 _S213 = { float4(_S206.primal_0, _S208.primal_0, _S210.primal_0, _S212.primal_0), float4(_S206.differential_0, _S208.differential_0, _S210.differential_0, _S212.differential_0) };
    DiffPair_float_0 _S214 = s_fwd_TextureNoise_LatticeBilinear_0(_S213, _S200);
    DiffPair_float_0 _S215 = { _S201.primal_0, _S201.differential_0 };
    DiffPair_float_0 _S216 = { _S214.primal_0, _S214.differential_0 };
    DiffPair_float_0 _S217 = { _S202, _S203 };
    DiffPair_float_0 _S218 = _d_lerp_1(_S215, _S216, _S217);
    DiffPair_float_0 _S219 = { _S218.primal_0, _S218.differential_0 };
    return _S219;
}

DiffPair_float_0 s_fwd_TextureNoise_LatticeBasisNoise_0(uint basis_7, DiffPair_vectorx3Cfloatx2C3x3E_0 dpp_5, uint seed_4, int period_5)
{
    bool _S220 = basis_7 == 2U;
    bool _S221;
    if(_S220)
    {
        _S221 = true;
    }
    else
    {
        _S221 = basis_7 == 3U;
    }
    float value_11;
    float s_diff_value_0;
    if(_S221)
    {
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S222 = { dpp_5.primal_0, dpp_5.differential_0 };
        DiffPair_vectorx3Cfloatx2C2x3E_0 _S223 = s_fwd_TextureNoise_Worley_0(_S222, seed_4, period_5);
        if(_S220)
        {
            DiffPair_float_0 _S224 = { _S223.primal_0.x * 1.20000004768371582f, _S223.differential_0.x * 1.20000004768371582f };
            DiffPair_float_0 _S225 = NoiseSecantSaturateForward_0(_S224);
            value_11 = _S225.primal_0;
            s_diff_value_0 = _S225.differential_0;
        }
        else
        {
            DiffPair_float_0 _S226 = { (_S223.primal_0.y - _S223.primal_0.x) * 2.0f, (_S223.differential_0.y - _S223.differential_0.x) * 2.0f };
            DiffPair_float_0 _S227 = NoiseSecantSaturateForward_0(_S226);
            value_11 = _S227.primal_0;
            s_diff_value_0 = _S227.differential_0;
        }
        DiffPair_float_0 _S228 = { value_11 * 2.0f - 1.0f, s_diff_value_0 * 2.0f };
        return _S228;
    }
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S229 = { dpp_5.primal_0, dpp_5.differential_0 };
    DiffPair_float_0 _S230 = s_fwd_TextureNoise_InterpolateLatticeNoise_0(basis_7, _S229, seed_4, period_5);
    if(basis_7 == 1U)
    {
        value_11 = _S230.primal_0;
        s_diff_value_0 = _S230.differential_0;
    }
    else
    {
        DiffPair_float_0 _S231 = { _S230.primal_0 * 0.94999998807907104f, _S230.differential_0 * 0.94999998807907104f };
        DiffPair_float_0 _S232 = { -1.0f, 0.0f };
        DiffPair_float_0 _S233 = { 1.0f, 0.0f };
        DiffPair_float_0 _S234 = NoiseSecantClampForward_0(_S231, _S232, _S233);
        value_11 = _S234.primal_0;
        s_diff_value_0 = _S234.differential_0;
    }
    DiffPair_float_0 _S235 = { value_11, s_diff_value_0 };
    return _S235;
}

DiffPair_float_0 s_fwd_TextureNoise_ValueNoise_0(DiffPair_float_0 dpx_9, DiffPair_float_0 dpy_4, DiffPair_float_0 dpz_1, uint seed_5, int period_6)
{
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S236 = { float3(dpx_9.primal_0, dpy_4.primal_0, dpz_1.primal_0), float3(dpx_9.differential_0, dpy_4.differential_0, dpz_1.differential_0) };
    DiffPair_float_0 _S237 = s_fwd_TextureNoise_LatticeBasisNoise_0(1U, _S236, seed_5, period_6);
    DiffPair_float_0 _S238 = { _S237.primal_0, _S237.differential_0 };
    return _S238;
}

DiffPair_float_0 s_fwd_TextureNoise_SimplexRaw_0(DiffPair_float_0 dpx_10, DiffPair_float_0 dpy_5, DiffPair_float_0 dpz_2, uint seed_6)
{
    float skew_0 = (dpx_10.primal_0 + dpy_5.primal_0 + dpz_2.primal_0) / 3.0f;
    int i_0 = int(floor(dpx_10.primal_0 + skew_0));
    int j_0 = int(floor(dpy_5.primal_0 + skew_0));
    int k_0 = int(floor(dpz_2.primal_0 + skew_0));
    float unskew_0 = float(i_0 + j_0 + k_0) / 6.0f;
    float a_5 = dpx_10.primal_0 - (float(i_0) - unskew_0);
    float b_5 = dpy_5.primal_0 - (float(j_0) - unskew_0);
    float c_0 = dpz_2.primal_0 - (float(k_0) - unskew_0);
    bool _S239 = a_5 >= b_5;
    bool _S240;
    if(_S239)
    {
        _S240 = a_5 >= c_0;
    }
    else
    {
        _S240 = false;
    }
    int _S241;
    if(_S240)
    {
        _S241 = int(1);
    }
    else
    {
        _S241 = int(0);
    }
    bool _S242 = b_5 > a_5;
    if(_S242)
    {
        _S240 = b_5 >= c_0;
    }
    else
    {
        _S240 = false;
    }
    int _S243;
    if(_S240)
    {
        _S243 = int(1);
    }
    else
    {
        _S243 = int(0);
    }
    bool _S244 = c_0 > a_5;
    if(_S244)
    {
        _S240 = c_0 > b_5;
    }
    else
    {
        _S240 = false;
    }
    int _S245;
    if(_S240)
    {
        _S245 = int(1);
    }
    else
    {
        _S245 = int(0);
    }
    if(_S239)
    {
        _S240 = true;
    }
    else
    {
        _S240 = a_5 >= c_0;
    }
    int _S246;
    if(_S240)
    {
        _S246 = int(1);
    }
    else
    {
        _S246 = int(0);
    }
    if(_S242)
    {
        _S240 = true;
    }
    else
    {
        _S240 = b_5 >= c_0;
    }
    int _S247;
    if(_S240)
    {
        _S247 = int(1);
    }
    else
    {
        _S247 = int(0);
    }
    if(_S244)
    {
        _S240 = true;
    }
    else
    {
        _S240 = c_0 > b_5;
    }
    int _S248;
    if(_S240)
    {
        _S248 = int(1);
    }
    else
    {
        _S248 = int(0);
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
        bool _S249 = corner_0 == int(0);
        int dx_0;
        if(_S249)
        {
            dx_0 = int(0);
        }
        else
        {
            if(corner_0 == int(1))
            {
                dx_0 = _S241;
            }
            else
            {
                if(corner_0 == int(2))
                {
                    dx_0 = _S246;
                }
                else
                {
                    dx_0 = int(1);
                }
            }
        }
        int dy_0;
        if(_S249)
        {
            dy_0 = int(0);
        }
        else
        {
            if(corner_0 == int(1))
            {
                dy_0 = _S243;
            }
            else
            {
                if(corner_0 == int(2))
                {
                    dy_0 = _S247;
                }
                else
                {
                    dy_0 = int(1);
                }
            }
        }
        int dz_0;
        if(_S249)
        {
            dz_0 = int(0);
        }
        else
        {
            if(corner_0 == int(1))
            {
                dz_0 = _S245;
            }
            else
            {
                if(corner_0 == int(2))
                {
                    dz_0 = _S248;
                }
                else
                {
                    dz_0 = int(1);
                }
            }
        }
        float _S250 = float(corner_0);
        float px_0 = a_5 - float(dx_0) + _S250 / 6.0f;
        float py_0 = b_5 - float(dy_0) + _S250 / 6.0f;
        float pz_0 = c_0 - float(dz_0) + _S250 / 6.0f;
        float _S251 = dpx_10.differential_0 * px_0;
        float _S252 = dpy_5.differential_0 * py_0;
        float _S253 = dpz_2.differential_0 * pz_0;
        DiffPair_float_0 _S254 = { 0.0f, 0.0f };
        DiffPair_float_0 _S255 = { 0.60000002384185791f - px_0 * px_0 - py_0 * py_0 - pz_0 * pz_0, 0.0f - (_S251 + _S251) - (_S252 + _S252) - (_S253 + _S253) };
        DiffPair_float_0 _S256 = NoiseSecantMaxForward_0(_S254, _S255);
        float _S257 = _S256.primal_0;
        float _S258 = _S257 * _S257;
        float _S259 = _S256.differential_0 * _S256.primal_0;
        float _S260 = _S258 * _S256.primal_0;
        float _S261 = _S260 * _S256.primal_0;
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S262 = { float3(px_0, py_0, pz_0), float3(dpx_10.differential_0, dpy_5.differential_0, dpz_2.differential_0) };
        DiffPair_float_0 _S263 = s_fwd_TextureNoise_GradientDot_0(TextureNoise_HashXYZ_0(i_0 + dx_0, j_0 + dy_0, k_0 + dz_0, seed_6), _S262);
        float sum_3 = sum_2 + _S261 * _S263.primal_0;
        float s_diff_sum_1 = s_diff_sum_0 + ((((_S259 + _S259) * _S256.primal_0 + _S256.differential_0 * _S258) * _S256.primal_0 + _S256.differential_0 * _S260) * _S263.primal_0 + _S263.differential_0 * _S261);
        corner_0 = corner_0 + int(1);
        sum_2 = sum_3;
        s_diff_sum_0 = s_diff_sum_1;
    }
    DiffPair_float_0 _S264 = { 32.0f * sum_2, s_diff_sum_0 * 32.0f };
    DiffPair_float_0 _S265 = { -1.0f, 0.0f };
    DiffPair_float_0 _S266 = { 1.0f, 0.0f };
    DiffPair_float_0 _S267 = NoiseSecantClampForward_0(_S264, _S265, _S266);
    DiffPair_float_0 _S268 = { _S267.primal_0, _S267.differential_0 };
    return _S268;
}

DiffPair_float_0 s_fwd_TextureNoise_Fade_0(DiffPair_float_0 dpt_0)
{
    float _S269 = dpt_0.primal_0;
    float _S270 = _S269 * _S269;
    float _S271 = dpt_0.differential_0 * dpt_0.primal_0;
    float _S272 = _S270 * dpt_0.primal_0;
    float _S273 = dpt_0.primal_0 * 6.0f - 15.0f;
    float _S274 = dpt_0.primal_0 * _S273 + 10.0f;
    DiffPair_float_0 _S275 = { _S272 * _S274, ((_S271 + _S271) * dpt_0.primal_0 + dpt_0.differential_0 * _S270) * _S274 + (dpt_0.differential_0 * _S273 + dpt_0.differential_0 * 6.0f * dpt_0.primal_0) * _S272 };
    return _S275;
}

DiffPair_float_0 s_fwd_TextureNoise_Simplex_0(DiffPair_float_0 dpx_11, DiffPair_float_0 dpy_6, DiffPair_float_0 dpz_3, uint seed_7, int period_7)
{
    if(period_7 <= int(0))
    {
        DiffPair_float_0 _S276 = { dpx_11.primal_0, dpx_11.differential_0 };
        DiffPair_float_0 _S277 = { dpy_6.primal_0, dpy_6.differential_0 };
        DiffPair_float_0 _S278 = { dpz_3.primal_0, dpz_3.differential_0 };
        DiffPair_float_0 _S279 = s_fwd_TextureNoise_SimplexRaw_0(_S276, _S277, _S278, seed_7);
        DiffPair_float_0 _S280 = { _S279.primal_0, _S279.differential_0 };
        return _S280;
    }
    float _S281 = float(period_7);
    float px_1 = dpx_11.primal_0 - floor(dpx_11.primal_0 / _S281) * _S281;
    float py_1 = dpy_6.primal_0 - floor(dpy_6.primal_0 / _S281) * _S281;
    float pz_1 = dpz_3.primal_0 - floor(dpz_3.primal_0 / _S281) * _S281;
    DiffPair_float_0 _S282 = { px_1 / _S281, dpx_11.differential_0 / _S281 };
    DiffPair_float_0 _S283 = s_fwd_TextureNoise_Fade_0(_S282);
    DiffPair_float_0 _S284 = { py_1 / _S281, dpy_6.differential_0 / _S281 };
    DiffPair_float_0 _S285 = s_fwd_TextureNoise_Fade_0(_S284);
    DiffPair_float_0 _S286 = { pz_1 / _S281, dpz_3.differential_0 / _S281 };
    DiffPair_float_0 _S287 = s_fwd_TextureNoise_Fade_0(_S286);
    float _S288 = 1.0f - _S283.primal_0;
    float _S289 = 0.0f - _S283.differential_0;
    float _S290 = 1.0f - _S285.primal_0;
    float _S291 = 0.0f - _S285.differential_0;
    float _S292 = 1.0f - _S287.primal_0;
    float _S293 = 0.0f - _S287.differential_0;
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
        float _S294 = pz_1 - float(dz_1 * period_7);
        bool _S295 = dz_1 == int(0);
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
            float _S296 = py_1 - float(dy_1 * period_7);
            bool _S297 = dy_1 == int(0);
            int dx_1 = int(0);
            float sum_5 = sum_4;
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
                DiffPair_float_0 _S298 = { px_1 - float(dx_1 * period_7), dpx_11.differential_0 };
                DiffPair_float_0 _S299 = { _S296, dpy_6.differential_0 };
                DiffPair_float_0 _S300 = { _S294, dpz_3.differential_0 };
                DiffPair_float_0 _S301 = s_fwd_TextureNoise_SimplexRaw_0(_S298, _S299, _S300, seed_7);
                float _S302;
                float _S303;
                if(dx_1 == int(0))
                {
                    _S302 = _S288;
                    _S303 = _S289;
                }
                else
                {
                    _S302 = _S283.primal_0;
                    _S303 = _S283.differential_0;
                }
                float _S304 = _S301.primal_0 * _S302;
                float _S305 = _S301.differential_0 * _S302 + _S303 * _S301.primal_0;
                float _S306;
                float _S307;
                if(_S297)
                {
                    _S306 = _S290;
                    _S307 = _S291;
                }
                else
                {
                    _S306 = _S285.primal_0;
                    _S307 = _S285.differential_0;
                }
                float _S308 = _S304 * _S306;
                float _S309 = _S305 * _S306 + _S307 * _S304;
                float _S310;
                float _S311;
                if(_S295)
                {
                    _S310 = _S292;
                    _S311 = _S293;
                }
                else
                {
                    _S310 = _S287.primal_0;
                    _S311 = _S287.differential_0;
                }
                float sum_6 = sum_5 + _S308 * _S310;
                float s_diff_sum_4 = s_diff_sum_3 + (_S309 * _S310 + _S311 * _S308);
                dx_1 = dx_1 + int(1);
                sum_5 = sum_6;
                s_diff_sum_3 = s_diff_sum_4;
            }
            dy_1 = dy_1 + int(1);
            sum_4 = sum_5;
            s_diff_sum_2 = s_diff_sum_3;
        }
        dz_1 = dz_1 + int(1);
    }
    DiffPair_float_0 _S312 = { sum_4, s_diff_sum_2 };
    return _S312;
}

DiffPair_float_0 s_fwd_TextureNoise_VoronoiCell_0(DiffPair_float_0 dpx_12, DiffPair_float_0 dpy_7, DiffPair_float_0 dpz_4, uint seed_8, int period_8)
{
    int ix_0 = int(floor(dpx_12.primal_0));
    int iy_0 = int(floor(dpy_7.primal_0));
    int iz_0 = int(floor(dpz_4.primal_0));
    float localX_0 = dpx_12.primal_0 - float(ix_0);
    float localY_0 = dpy_7.primal_0 - float(iy_0);
    float localZ_0 = dpz_4.primal_0 - float(iz_0);
    int _S313 = TextureNoise_Wrap_0(ix_0, period_8);
    int _S314 = TextureNoise_Wrap_0(iy_0, period_8);
    int _S315 = TextureNoise_Wrap_0(iz_0, period_8);
    uint nearestHash_0 = TextureNoise_HashXYZ_0(_S313, _S314, _S315, seed_8);
    float centerX_0 = TextureNoise_Unit_0(nearestHash_0) - localX_0;
    float s_diff_centerX_0 = 0.0f - dpx_12.differential_0;
    float centerY_0 = TextureNoise_Unit_0(TextureNoise_Hash_0(nearestHash_0 ^ 1757159915U)) - localY_0;
    float s_diff_centerY_0 = 0.0f - dpy_7.differential_0;
    float centerZ_0 = TextureNoise_Unit_0(TextureNoise_Hash_0(nearestHash_0 ^ 48610963U)) - localZ_0;
    float s_diff_centerZ_0 = 0.0f - dpz_4.differential_0;
    float _S316 = s_diff_centerX_0 * centerX_0;
    float _S317 = s_diff_centerY_0 * centerY_0;
    float _S318 = s_diff_centerZ_0 * centerZ_0;
    float _S319 = _S316 + _S316 + (_S317 + _S317) + (_S318 + _S318);
    float nearest_0 = centerX_0 * centerX_0 + centerY_0 * centerY_0 + centerZ_0 * centerZ_0;
    float s_diff_nearest_0 = _S319;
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
        float _S320 = float(dz_2) - localZ_0;
        int _S321 = dz_2 + int(1);
        DiffPair_float_0 _S322 = { _S320, s_diff_centerZ_0 };
        DiffPair_float_0 _S323 = { localZ_0 - float(_S321), dpz_4.differential_0 };
        DiffPair_float_0 _S324 = NoiseSecantMaxForward_0(_S322, _S323);
        DiffPair_float_0 _S325 = { 0.0f, 0.0f };
        DiffPair_float_0 _S326 = { _S324.primal_0, _S324.differential_0 };
        float _S327 = NoiseSecantMaxForward_0(_S325, _S326).primal_0;
        float distanceZ_0 = _S327 * _S327;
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
            dz_2 = _S321;
            continue;
        }
        int wrappedZ_0 = TextureNoise_Wrap_0(iz_0 + dz_2, period_8);
        uint _S328 = TextureNoise_Hash_0((uint(wrappedZ_0) * 3407524639U) ^ seed_8);
        int _S329 = (dz_2 + int(2)) * int(25);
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
            float _S330 = float(dy_2) - localY_0;
            int _S331 = dy_2 + int(1);
            DiffPair_float_0 _S332 = { _S330, s_diff_centerY_0 };
            DiffPair_float_0 _S333 = { localY_0 - float(_S331), dpy_7.differential_0 };
            DiffPair_float_0 _S334 = NoiseSecantMaxForward_0(_S332, _S333);
            DiffPair_float_0 _S335 = { _S334.primal_0, _S334.differential_0 };
            float _S336 = NoiseSecantMaxForward_0(_S325, _S335).primal_0;
            float distanceYZ_0 = _S336 * _S336 + distanceZ_0;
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
                dy_2 = _S331;
                continue;
            }
            int wrappedY_0 = TextureNoise_Wrap_0(iy_0 + dy_2, period_8);
            uint _S337 = TextureNoise_Hash_0((uint(wrappedY_0) * 3625334849U) ^ _S328);
            int _S338 = _S329 + (dy_2 + int(2)) * int(5);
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
                float _S339 = float(dx_2) - localX_0;
                int _S340 = dx_2 + int(1);
                DiffPair_float_0 _S341 = { _S339, s_diff_centerX_0 };
                DiffPair_float_0 _S342 = { localX_0 - float(_S340), dpx_12.differential_0 };
                DiffPair_float_0 _S343 = NoiseSecantMaxForward_0(_S341, _S342);
                DiffPair_float_0 _S344 = { _S343.primal_0, _S343.differential_0 };
                float _S345 = NoiseSecantMaxForward_0(_S325, _S344).primal_0;
                if((_S345 * _S345 + distanceYZ_0) > (nearest_1 + 9.99999997475242708e-07f))
                {
                    dx_2 = _S340;
                    continue;
                }
                int _S346 = TextureNoise_Wrap_0(ix_0 + dx_2, period_8);
                uint h_6 = TextureNoise_Hash_0((uint(_S346) * 2376512323U) ^ _S337);
                float a_6 = _S339 + TextureNoise_Unit_0(h_6);
                float b_6 = _S330 + TextureNoise_Unit_0(TextureNoise_Hash_0(h_6 ^ 1757159915U));
                float c_1 = _S320 + TextureNoise_Unit_0(TextureNoise_Hash_0(h_6 ^ 48610963U));
                float _S347 = s_diff_centerX_0 * a_6;
                float _S348 = s_diff_centerY_0 * b_6;
                float _S349 = s_diff_centerZ_0 * c_1;
                float d_0 = a_6 * a_6 + b_6 * b_6 + c_1 * c_1;
                float s_diff_d_0 = _S347 + _S347 + (_S348 + _S348) + (_S349 + _S349);
                int order_0 = _S338 + dx_2 + int(2);
                bool _S350;
                if(d_0 < nearest_1)
                {
                    _S350 = true;
                }
                else
                {
                    if(d_0 == nearest_1)
                    {
                        _S350 = order_0 < nearestOrder_1;
                    }
                    else
                    {
                        _S350 = false;
                    }
                }
                float nearest_3;
                float s_diff_nearest_3;
                int nearestOrder_3;
                uint nearestHash_4;
                if(_S350)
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
                dx_2 = _S340;
            }
            nearest_2 = nearest_1;
            s_diff_nearest_2 = s_diff_nearest_1;
            nearestOrder_2 = nearestOrder_1;
            nearestHash_3 = nearestHash_2;
            dy_2 = _S331;
        }
        nearest_1 = nearest_2;
        s_diff_nearest_1 = s_diff_nearest_2;
        nearestOrder_1 = nearestOrder_2;
        nearestHash_2 = nearestHash_3;
        nearest_0 = nearest_1;
        s_diff_nearest_0 = s_diff_nearest_1;
        nearestOrder_0 = nearestOrder_1;
        nearestHash_1 = nearestHash_2;
        dz_2 = _S321;
    }
    DiffPair_float_0 _S351 = { TextureNoise_Unit_0(TextureNoise_Hash_0(nearestHash_1 ^ 3039394381U)) * 2.0f - 1.0f, 0.0f };
    return _S351;
}

DiffPair_float_0 s_fwd_TextureNoise_CompactWavelet_0(DiffPair_float_0 dpr2_0)
{
    DiffPair_float_0 _S352 = { 0.0f, 0.0f };
    DiffPair_float_0 _S353 = { 1.0f - dpr2_0.primal_0, 0.0f - dpr2_0.differential_0 };
    DiffPair_float_0 _S354 = NoiseSecantMaxForward_0(_S352, _S353);
    float _S355 = _S354.primal_0;
    float _S356 = _S355 * _S355;
    float _S357 = _S354.differential_0 * _S354.primal_0;
    float _S358 = _S356 * _S354.primal_0;
    float _S359 = 1.0f - 3.66666674613952637f * dpr2_0.primal_0;
    DiffPair_float_0 _S360 = { _S358 * _S359, ((_S357 + _S357) * _S354.primal_0 + _S354.differential_0 * _S356) * _S359 + (0.0f - dpr2_0.differential_0 * 3.66666674613952637f) * _S358 };
    return _S360;
}

DiffPair_float_0 s_fwd_TextureNoise_KernelNoise_0(uint basis_8, DiffPair_float_0 dpx_13, DiffPair_float_0 dpy_8, DiffPair_float_0 dpz_5, uint seed_9, int period_9, DiffPair_float_0 dpdirection_0, DiffPair_float_0 dpanisotropy_0, DiffPair_float_0 dpkernelFrequency_0, DiffPair_float_0 dpphase_0)
{
    int ix_1 = int(floor(dpx_13.primal_0));
    int iy_1 = int(floor(dpy_8.primal_0));
    int iz_1 = int(floor(dpz_5.primal_0));
    float _S361 = dpx_13.primal_0 - float(ix_1);
    float _S362 = dpy_8.primal_0 - float(iy_1);
    float _S363 = dpz_5.primal_0 - float(iz_1);
    DiffPair_float_0 _S364 = { dpanisotropy_0.primal_0, dpanisotropy_0.differential_0 };
    DiffPair_float_0 _S365 = { 1.0f, 0.0f };
    DiffPair_float_0 _S366 = { 8.0f, 0.0f };
    DiffPair_float_0 _S367 = NoiseSecantClampForward_0(_S364, _S365, _S366);
    DiffPair_float_0 _S368 = { dpkernelFrequency_0.primal_0, dpkernelFrequency_0.differential_0 };
    DiffPair_float_0 _S369 = { 0.25f, 0.0f };
    DiffPair_float_0 _S370 = NoiseSecantClampForward_0(_S368, _S369, _S366);
    bool _S371 = basis_8 == 13U;
    bool _S372 = basis_8 == 9U;
    bool _S373 = basis_8 == 12U;
    bool _S374 = basis_8 == 18U;
    bool _S375 = basis_8 == 17U;
    float _S376 = 6.28318548202514648f * _S370.primal_0;
    float _S377 = _S370.differential_0 * 6.28318548202514648f;
    bool _S378 = basis_8 == 14U;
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
        int _S379 = iz_1 + dz_3;
        float _S380 = _S363 - float(dz_3);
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
            int _S381 = iy_1 + dy_3;
            float _S382 = _S362 - float(dy_3);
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
                int _S383 = TextureNoise_Wrap_0(ix_1 + dx_3, period_9);
                int _S384 = TextureNoise_Wrap_0(_S381, period_9);
                int _S385 = TextureNoise_Wrap_0(_S379, period_9);
                uint _S386 = TextureNoise_HashXYZ_0(_S383, _S384, _S385, seed_9);
                float _S387 = _S361 - float(dx_3);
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
                    uint h_7 = TextureNoise_Hash_0(_S386 + uint(impulse_0) * 2654435769U);
                    float a_7 = _S387 - TextureNoise_Unit_0(h_7);
                    float b_7 = _S382 - TextureNoise_Unit_0(TextureNoise_Hash_0(h_7 ^ 1757159915U));
                    float c_2 = _S380 - TextureNoise_Unit_0(TextureNoise_Hash_0(h_7 ^ 48610963U));
                    float _S388 = dpx_13.differential_0 * a_7;
                    float _S389 = dpy_8.differential_0 * b_7;
                    float _S390 = c_2 * c_2;
                    float _S391 = dpz_5.differential_0 * c_2;
                    float _S392 = _S391 + _S391;
                    float r2_0 = a_7 * a_7 + b_7 * b_7 + _S390;
                    float s_diff_r2_0 = _S388 + _S388 + (_S389 + _S389) + _S392;
                    if(r2_0 >= 1.0f)
                    {
                        impulse_0 = impulse_0 + int(1);
                        continue;
                    }
                    float t_3 = 1.0f - r2_0;
                    float s_diff_t_0 = 0.0f - s_diff_r2_0;
                    float weight_0 = TextureNoise_Unit_0(TextureNoise_Hash_0(h_7 ^ 3039394381U)) * 2.0f - 1.0f;
                    if(_S372)
                    {
                        DiffPair_float_0 _S393 = { r2_0, s_diff_r2_0 };
                        DiffPair_float_0 _S394 = s_fwd_TextureNoise_CompactWavelet_0(_S393);
                        float s_diff_real_3 = s_diff_real_2 + _S394.differential_0 * weight_0;
                        real_2 = real_2 + weight_0 * _S394.primal_0;
                        s_diff_real_2 = s_diff_real_3;
                        impulse_0 = impulse_0 + int(1);
                        continue;
                    }
                    if(_S373)
                    {
                        float _S395 = weight_0 * t_3;
                        float _S396 = _S395 * t_3;
                        float s_diff_real_4 = s_diff_real_2 + ((s_diff_t_0 * weight_0 * t_3 + s_diff_t_0 * _S395) * t_3 + s_diff_t_0 * _S396);
                        real_2 = real_2 + _S396 * t_3;
                        s_diff_real_2 = s_diff_real_4;
                        impulse_0 = impulse_0 + int(1);
                        continue;
                    }
                    if(_S371)
                    {
                        float radius_0 = 0.20000000298023224f + 0.34999999403953552f * TextureNoise_Unit_0(TextureNoise_Hash_0(h_7 ^ 458671337U));
                        DiffPair_float_0 _S397 = { r2_0, s_diff_r2_0 };
                        DiffPair_float_0 _S398 = NoiseSecantSqrtForward_0(_S397);
                        DiffPair_float_0 _S399 = { radius_0 * 0.60000002384185791f, 0.0f };
                        DiffPair_float_0 _S400 = { radius_0, 0.0f };
                        DiffPair_float_0 _S401 = { _S398.primal_0, _S398.differential_0 };
                        DiffPair_float_0 _S402 = NoiseSecantSmoothForward_0(_S399, _S400, _S401);
                        DiffPair_float_0 _S403 = { spots_2, s_diff_spots_2 };
                        DiffPair_float_0 _S404 = { 1.0f - _S402.primal_0, 0.0f - _S402.differential_0 };
                        DiffPair_float_0 _S405 = NoiseSecantMaxForward_0(_S403, _S404);
                        spots_2 = _S405.primal_0;
                        s_diff_spots_2 = _S405.differential_0;
                        impulse_0 = impulse_0 + int(1);
                        continue;
                    }
                    bool directed_0;
                    if(_S374)
                    {
                        directed_0 = true;
                    }
                    else
                    {
                        directed_0 = _S375;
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
                        angle_0 = 6.28318548202514648f * TextureNoise_Unit_0(TextureNoise_Hash_0(h_7 ^ 458671337U));
                        s_diff_angle_0 = 0.0f;
                    }
                    DiffPair_float_0 _S406 = { angle_0, s_diff_angle_0 };
                    DiffPair_float_0 _S407 = NoiseSecantCosForward_0(_S406);
                    DiffPair_float_0 _S408 = NoiseSecantSinForward_0(_S406);
                    float along_0 = a_7 * _S407.primal_0 + b_7 * _S408.primal_0;
                    float s_diff_along_0 = dpx_13.differential_0 * _S407.primal_0 + _S407.differential_0 * a_7 + (dpy_8.differential_0 * _S408.primal_0 + _S408.differential_0 * b_7);
                    float _S409 = - a_7;
                    float across_0 = _S409 * _S408.primal_0 + b_7 * _S407.primal_0;
                    float _S410 = along_0 * along_0;
                    float _S411 = s_diff_along_0 * along_0;
                    float _S412 = _S411 + _S411;
                    float _S413 = across_0 * across_0;
                    float _S414 = (- dpx_13.differential_0 * _S408.primal_0 + _S408.differential_0 * _S409 + (dpy_8.differential_0 * _S407.primal_0 + _S407.differential_0 * b_7)) * across_0;
                    float _S415 = _S414 + _S414;
                    float _S416;
                    float _S417;
                    if(directed_0)
                    {
                        _S416 = _S367.primal_0;
                        _S417 = _S367.differential_0;
                    }
                    else
                    {
                        _S416 = 1.0f;
                        _S417 = 0.0f;
                    }
                    DiffPair_float_0 _S418 = { -4.0f * (_S410 + _S413 * _S416 + _S390), (_S412 + (_S415 * _S416 + _S417 * _S413) + _S392) * -4.0f };
                    DiffPair_float_0 _S419 = _d_exp_0(_S418);
                    float _S420 = _S419.primal_0 * t_3;
                    float envelope_0 = _S420 * t_3;
                    float s_diff_envelope_0 = (_S419.differential_0 * t_3 + s_diff_t_0 * _S419.primal_0) * t_3 + s_diff_t_0 * _S420;
                    float _S421 = _S377 * along_0 + s_diff_along_0 * _S376 + dpphase_0.differential_0;
                    float theta_0 = _S376 * along_0 + dpphase_0.primal_0 + 6.28318548202514648f * TextureNoise_Unit_0(TextureNoise_Hash_0(h_7 ^ 2524612763U));
                    float real_3;
                    float s_diff_real_5;
                    float imaginary_3;
                    float s_diff_imaginary_3;
                    if(_S378)
                    {
                        DiffPair_float_0 _S422 = { theta_0, _S421 };
                        DiffPair_float_0 _S423 = NoiseSecantCosForward_0(_S422);
                        DiffPair_float_0 _S424 = { theta_0 * 1.9299999475479126f + float(h_7 % 17U), _S421 * 1.9299999475479126f };
                        DiffPair_float_0 _S425 = NoiseSecantCosForward_0(_S424);
                        float _S426 = _S423.primal_0 + 0.5f * _S425.primal_0;
                        float s_diff_real_6 = s_diff_real_2 + (s_diff_envelope_0 * _S426 + (_S423.differential_0 + _S425.differential_0 * 0.5f) * envelope_0);
                        real_3 = real_2 + envelope_0 * _S426;
                        s_diff_real_5 = s_diff_real_6;
                        imaginary_3 = imaginary_2;
                        s_diff_imaginary_3 = s_diff_imaginary_2;
                    }
                    else
                    {
                        DiffPair_float_0 _S427 = { theta_0, _S421 };
                        DiffPair_float_0 _S428 = NoiseSecantCosForward_0(_S427);
                        float s_diff_real_7 = s_diff_real_2 + (s_diff_envelope_0 * _S428.primal_0 + _S428.differential_0 * envelope_0);
                        DiffPair_float_0 _S429 = NoiseSecantSinForward_0(_S427);
                        float imaginary_4 = imaginary_2 + envelope_0 * _S429.primal_0;
                        float s_diff_imaginary_4 = s_diff_imaginary_2 + (s_diff_envelope_0 * _S429.primal_0 + _S429.differential_0 * envelope_0);
                        real_3 = real_2 + envelope_0 * _S428.primal_0;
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
    if(_S371)
    {
        DiffPair_float_0 _S430 = { spots_0 * 2.0f - 1.0f, s_diff_spots_0 * 2.0f };
        return _S430;
    }
    if(_S375)
    {
        float _S431 = s_diff_real_0 * real_0;
        float _S432 = s_diff_imaginary_0 * imaginary_0;
        DiffPair_float_0 _S433 = { real_0 * real_0 + imaginary_0 * imaginary_0, _S431 + _S431 + (_S432 + _S432) };
        DiffPair_float_0 _S434 = { 9.999999960041972e-13f, 0.0f };
        DiffPair_float_0 _S435 = NoiseSecantMaxForward_0(_S433, _S434);
        DiffPair_float_0 _S436 = { _S435.primal_0, _S435.differential_0 };
        DiffPair_float_0 _S437 = NoiseSecantSqrtForward_0(_S436);
        DiffPair_float_0 _S438 = { real_0 / _S437.primal_0, (s_diff_real_0 * _S437.primal_0 - real_0 * _S437.differential_0) / (_S437.primal_0 * _S437.primal_0) };
        return _S438;
    }
    DiffPair_float_0 _S439 = { real_0, s_diff_real_0 };
    DiffPair_float_0 _S440 = NoiseSecantAbsForward_0(_S439);
    float _S441 = 1.0f + _S440.primal_0;
    DiffPair_float_0 _S442 = { real_0 / _S441, (s_diff_real_0 * _S441 - real_0 * _S440.differential_0) / (_S441 * _S441) };
    return _S442;
}

DiffPair_vectorx3Cfloatx2C3x3E_0 s_fwd_TextureNoise_PerlinDerivative_0(DiffPair_vectorx3Cfloatx2C3x3E_0 dpp_6, uint seed_10, int period_10)
{
    int3 _S443 = int3(floor(dpp_6.primal_0));
    float3 local_2 = dpp_6.primal_0 - float3(_S443);
    DiffPair_float_0 _S444 = { local_2.x, dpp_6.differential_0.x };
    DiffPair_float_0 _S445 = s_fwd_TextureNoise_Fade_0(_S444);
    DiffPair_float_0 _S446 = { local_2.y, dpp_6.differential_0.y };
    DiffPair_float_0 _S447 = s_fwd_TextureNoise_Fade_0(_S446);
    DiffPair_float_0 _S448 = { local_2.z, dpp_6.differential_0.z };
    DiffPair_float_0 _S449 = s_fwd_TextureNoise_Fade_0(_S448);
    float3 _S450 = float3(_S445.primal_0, _S447.primal_0, _S449.primal_0);
    float3 _S451 = float3(_S445.differential_0, _S447.differential_0, _S449.differential_0);
    float3 _S452 = 1.0f - local_2;
    float3 edge_1 = local_2 * _S452;
    float3 s_diff_edge_0 = dpp_6.differential_0 * _S452 + (0.0f - dpp_6.differential_0) * local_2;
    float3 _S453 = 30.0f * edge_1;
    float3 _S454 = _S453 * edge_1;
    float3 _S455 = s_diff_edge_0 * 30.0f * edge_1 + s_diff_edge_0 * _S453;
    float3 _S456 = (float3)0.0f;
    float3 _S457 = (float3)0.0f;
    float3 _S458 = float3(1.0f, 0.0f, 0.0f);
    float3 _S459 = float3(0.0f, 0.0f, 0.0f);
    float3 _S460 = float3(0.0f, 1.0f, 0.0f);
    float3 _S461 = float3(0.0f, 0.0f, 1.0f);
    float3 _S462 = 1.0f - _S450;
    float3 _S463 = 0.0f - _S451;
    int index_0 = int(0);
    float value_12 = 0.0f;
    float s_diff_value_1 = 0.0f;
    float3 derivative_5 = _S456;
    float3 s_diff_derivative_0 = _S457;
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
        int3 _S464 = TextureNoise_WrapCell_0(_S443 + corner_1, period_10);
        uint h_8 = TextureNoise_Hash3_0(_S464, seed_10);
        float3 _S465 = float3(corner_1);
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S466 = { local_2 - _S465, dpp_6.differential_0 };
        DiffPair_float_0 _S467 = s_fwd_TextureNoise_GradientDot_0(h_8, _S466);
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S468 = { _S458, _S459 };
        DiffPair_float_0 _S469 = s_fwd_TextureNoise_GradientDot_0(h_8, _S468);
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S470 = { _S460, _S459 };
        DiffPair_float_0 _S471 = s_fwd_TextureNoise_GradientDot_0(h_8, _S470);
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S472 = { _S461, _S459 };
        DiffPair_float_0 _S473 = s_fwd_TextureNoise_GradientDot_0(h_8, _S472);
        float3 gradient_0 = float3(_S469.primal_0, _S471.primal_0, _S473.primal_0);
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S474 = { _S462, _S463 };
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S475 = { _S450, _S451 };
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S476 = { _S465, _S457 };
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S477 = _d_lerp_vector_0(_S474, _S475, _S476);
        float _S478 = _S477.primal_0.x;
        float _S479 = _S477.primal_0.y;
        float _S480 = _S478 * _S479;
        float _S481 = _S477.primal_0.z;
        float weight_1 = _S480 * _S481;
        float s_diff_weight_0 = (_S477.differential_0.x * _S479 + _S477.differential_0.y * _S478) * _S481 + _S477.differential_0.z * _S480;
        float value_13 = value_12 + _S467.primal_0 * weight_1;
        float s_diff_value_2 = s_diff_value_1 + (_S467.differential_0 * weight_1 + s_diff_weight_0 * _S467.primal_0);
        float3 _S482 = 2.0f * _S465 - 1.0f;
        float3 _S483 = _S467.primal_0 * _S482;
        float3 _S484 = _S483 * _S454;
        float3 _S485 = _S477.primal_0.yzx;
        float3 _S486 = _S484 * _S485;
        float3 _S487 = _S477.primal_0.zxy;
        float3 derivative_6 = derivative_5 + (gradient_0 * weight_1 + _S486 * _S487);
        float3 s_diff_derivative_1 = s_diff_derivative_0 + (float3(_S469.differential_0, _S471.differential_0, _S473.differential_0) * weight_1 + s_diff_weight_0 * gradient_0 + (((_S467.differential_0 * _S482 * _S454 + _S455 * _S483) * _S485 + _S477.differential_0.yzx * _S484) * _S487 + _S477.differential_0.zxy * _S486));
        index_0 = index_0 + int(1);
        value_12 = value_13;
        s_diff_value_1 = s_diff_value_2;
        derivative_5 = derivative_6;
        s_diff_derivative_0 = s_diff_derivative_1;
    }
    DiffPair_float_0 _S488 = { value_12 * 0.94999998807907104f, s_diff_value_1 * 0.94999998807907104f };
    if((NoiseSecantAbsForward_0(_S488).primal_0) >= 1.0f)
    {
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S489 = { _S456, _S457 };
        return _S489;
    }
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S490 = { derivative_5 * 0.94999998807907104f, s_diff_derivative_0 * 0.94999998807907104f };
    return _S490;
}

DiffPair_vectorx3Cfloatx2C3x3E_0 s_fwd_TextureNoise_CurlVector_0(DiffPair_float_0 dpx_14, DiffPair_float_0 dpy_9, DiffPair_float_0 dpz_6, uint seed_11, int period_11)
{
    uint sy_0 = seed_11 ^ 1757159915U;
    uint sz_0 = seed_11 ^ 48610963U;
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S491 = { float3(dpx_14.primal_0, dpy_9.primal_0, dpz_6.primal_0), float3(dpx_14.differential_0, dpy_9.differential_0, dpz_6.differential_0) };
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S492 = s_fwd_TextureNoise_PerlinDerivative_0(_S491, seed_11, period_11);
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S493 = s_fwd_TextureNoise_PerlinDerivative_0(_S491, sy_0, period_11);
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S494 = s_fwd_TextureNoise_PerlinDerivative_0(_S491, sz_0, period_11);
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S495 = { float3(_S494.primal_0.y - _S493.primal_0.z, _S492.primal_0.z - _S494.primal_0.x, _S493.primal_0.x - _S492.primal_0.y), float3(_S494.differential_0.y - _S493.differential_0.z, _S492.differential_0.z - _S494.differential_0.x, _S493.differential_0.x - _S492.differential_0.y) };
    return _S495;
}

DiffPair_float_0 s_fwd_TextureNoise_Perlin_0(DiffPair_float_0 dpx_15, DiffPair_float_0 dpy_10, DiffPair_float_0 dpz_7, uint seed_12, int period_12)
{
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S496 = { float3(dpx_15.primal_0, dpy_10.primal_0, dpz_7.primal_0), float3(dpx_15.differential_0, dpy_10.differential_0, dpz_7.differential_0) };
    DiffPair_float_0 _S497 = s_fwd_TextureNoise_LatticeBasisNoise_0(0U, _S496, seed_12, period_12);
    DiffPair_float_0 _S498 = { _S497.primal_0, _S497.differential_0 };
    return _S498;
}

DiffPair_float_0 s_fwd_TextureNoise_Spectral_0(DiffPair_float_0 dpx_16, DiffPair_float_0 dpy_11, DiffPair_float_0 dpz_8, uint seed_13, int period_13, bool harmonic_0)
{
    uint _S499 = TextureNoise_Hash_0(seed_13);
    bool _S500 = period_13 > int(0);
    float _S501 = float(period_13);
    int wave_0 = int(0);
    float sum_7 = 0.0f;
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
        uint h_9;
        if(harmonic_0)
        {
            h_9 = _S499;
        }
        else
        {
            h_9 = TextureNoise_Hash_0(seed_13 + uint(wave_0) * 1013U);
        }
        float a_8 = TextureNoise_Unit_0(h_9) * 2.0f - 1.0f;
        float b_8 = TextureNoise_Unit_0(TextureNoise_Hash_0(h_9 ^ 1757159915U)) * 2.0f - 1.0f;
        float c_3 = TextureNoise_Unit_0(TextureNoise_Hash_0(h_9 ^ 48610963U)) * 2.0f - 1.0f;
        float a_9;
        float b_9;
        float c_4;
        if(_S500)
        {
            float a_10 = floor(a_8 * _S501 + 0.5f) / _S501;
            float b_10 = floor(b_8 * _S501 + 0.5f) / _S501;
            float c_5 = floor(c_3 * _S501 + 0.5f) / _S501;
            bool _S502;
            if(a_10 == 0.0f)
            {
                _S502 = b_10 == 0.0f;
            }
            else
            {
                _S502 = false;
            }
            bool _S503;
            if(_S502)
            {
                _S503 = c_5 == 0.0f;
            }
            else
            {
                _S503 = false;
            }
            if(_S503)
            {
                a_9 = 1.0f / _S501;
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
        float amplitude_2;
        if(harmonic_0)
        {
            amplitude_2 = 1.0f / (multiple_0 * multiple_0);
        }
        else
        {
            amplitude_2 = 1.0f;
        }
        float _S504 = 6.28318548202514648f * multiple_0;
        DiffPair_float_0 _S505 = { _S504 * (a_9 * dpx_16.primal_0 + b_9 * dpy_11.primal_0 + c_4 * dpz_8.primal_0) + 6.28318548202514648f * TextureNoise_Unit_0(TextureNoise_Hash_0(seed_13 + uint(wave_0) * 7919U)), (dpx_16.differential_0 * a_9 + dpy_11.differential_0 * b_9 + dpz_8.differential_0 * c_4) * _S504 };
        DiffPair_float_0 _S506 = NoiseSecantSinForward_0(_S505);
        float sum_8 = sum_7 + _S506.primal_0 * amplitude_2;
        float s_diff_sum_6 = s_diff_sum_5 + _S506.differential_0 * amplitude_2;
        float norm_1 = norm_0 + amplitude_2;
        wave_0 = wave_0 + int(1);
        sum_7 = sum_8;
        s_diff_sum_5 = s_diff_sum_6;
        norm_0 = norm_1;
    }
    DiffPair_float_0 _S507 = { sum_7 / norm_0, s_diff_sum_5 * norm_0 / (norm_0 * norm_0) };
    return _S507;
}

DiffPair_float_0 s_fwd_TextureNoise_Flow_0(DiffPair_float_0 dpx_17, DiffPair_float_0 dpy_12, DiffPair_float_0 dpz_9, uint seed_14, int period_14, DiffPair_float_0 dpphase_1)
{
    int ix_2 = int(floor(dpx_17.primal_0));
    int iy_2 = int(floor(dpy_12.primal_0));
    int iz_2 = int(floor(dpz_9.primal_0));
    float a_11 = dpx_17.primal_0 - float(ix_2);
    float b_11 = dpy_12.primal_0 - float(iy_2);
    float c_6 = dpz_9.primal_0 - float(iz_2);
    DiffPair_float_0 _S508 = { a_11, dpx_17.differential_0 };
    DiffPair_float_0 _S509 = s_fwd_TextureNoise_Fade_0(_S508);
    DiffPair_float_0 _S510 = { b_11, dpy_12.differential_0 };
    DiffPair_float_0 _S511 = s_fwd_TextureNoise_Fade_0(_S510);
    DiffPair_float_0 _S512 = { c_6, dpz_9.differential_0 };
    DiffPair_float_0 _S513 = s_fwd_TextureNoise_Fade_0(_S512);
    DiffPair_float_0 _S514 = { dpphase_1.primal_0, dpphase_1.differential_0 };
    DiffPair_float_0 _S515 = NoiseSecantCosForward_0(_S514);
    DiffPair_float_0 _S516 = NoiseSecantSinForward_0(_S514);
    float _S517 = - _S516.primal_0;
    float _S518 = - _S516.differential_0;
    float _S519 = 1.0f - _S509.primal_0;
    float _S520 = 0.0f - _S509.differential_0;
    float _S521 = 1.0f - _S511.primal_0;
    float _S522 = 0.0f - _S511.differential_0;
    float _S523 = 1.0f - _S513.primal_0;
    float _S524 = 0.0f - _S513.differential_0;
    int dz_4 = int(0);
    float sum_9 = 0.0f;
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
        int _S525 = iz_2 + dz_4;
        float pz_2 = c_6 - float(dz_4);
        bool _S526 = dz_4 == int(0);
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
            int _S527 = iy_2 + dy_5;
            float py_2 = b_11 - float(dy_5);
            float _S528 = _S516.primal_0 * py_2;
            float _S529 = _S516.differential_0 * py_2 + dpy_12.differential_0 * _S516.primal_0;
            float _S530 = _S515.primal_0 * py_2;
            float _S531 = _S515.differential_0 * py_2 + dpy_12.differential_0 * _S515.primal_0;
            bool _S532 = dy_5 == int(0);
            int dx_5 = int(0);
            float sum_10 = sum_9;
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
                int _S533 = TextureNoise_Wrap_0(ix_2 + dx_5, period_14);
                int _S534 = TextureNoise_Wrap_0(_S527, period_14);
                int _S535 = TextureNoise_Wrap_0(_S525, period_14);
                float px_2 = a_11 - float(dx_5);
                DiffPair_vectorx3Cfloatx2C3x3E_0 _S536 = { float3(_S515.primal_0 * px_2 + _S528, _S517 * px_2 + _S530, pz_2), float3(_S515.differential_0 * px_2 + dpx_17.differential_0 * _S515.primal_0 + _S529, _S518 * px_2 + dpx_17.differential_0 * _S517 + _S531, dpz_9.differential_0) };
                DiffPair_float_0 _S537 = s_fwd_TextureNoise_GradientDot_0(TextureNoise_HashXYZ_0(_S533, _S534, _S535, seed_14), _S536);
                float _S538;
                float _S539;
                if(dx_5 == int(0))
                {
                    _S538 = _S519;
                    _S539 = _S520;
                }
                else
                {
                    _S538 = _S509.primal_0;
                    _S539 = _S509.differential_0;
                }
                float _S540 = _S537.primal_0 * _S538;
                float _S541 = _S537.differential_0 * _S538 + _S539 * _S537.primal_0;
                float _S542;
                float _S543;
                if(_S532)
                {
                    _S542 = _S521;
                    _S543 = _S522;
                }
                else
                {
                    _S542 = _S511.primal_0;
                    _S543 = _S511.differential_0;
                }
                float _S544 = _S540 * _S542;
                float _S545 = _S541 * _S542 + _S543 * _S540;
                float _S546;
                float _S547;
                if(_S526)
                {
                    _S546 = _S523;
                    _S547 = _S524;
                }
                else
                {
                    _S546 = _S513.primal_0;
                    _S547 = _S513.differential_0;
                }
                float sum_11 = sum_10 + _S544 * _S546;
                float s_diff_sum_9 = s_diff_sum_8 + (_S545 * _S546 + _S547 * _S544);
                dx_5 = dx_5 + int(1);
                sum_10 = sum_11;
                s_diff_sum_8 = s_diff_sum_9;
            }
            dy_5 = dy_5 + int(1);
            sum_9 = sum_10;
            s_diff_sum_7 = s_diff_sum_8;
        }
        dz_4 = dz_4 + int(1);
    }
    DiffPair_float_0 _S548 = { sum_9 * 0.94999998807907104f, s_diff_sum_7 * 0.94999998807907104f };
    DiffPair_float_0 _S549 = { -1.0f, 0.0f };
    DiffPair_float_0 _S550 = { 1.0f, 0.0f };
    DiffPair_float_0 _S551 = NoiseSecantClampForward_0(_S548, _S549, _S550);
    DiffPair_float_0 _S552 = { _S551.primal_0, _S551.differential_0 };
    return _S552;
}

DiffPair_float_0 s_fwd_TextureNoise_BasisNoiseConfigured_0(uint basis_9, DiffPair_float_0 dpx_18, DiffPair_float_0 dpy_13, DiffPair_float_0 dpz_10, uint seed_15, int period_15, DiffPair_float_0 dpdirection_1, DiffPair_float_0 dpanisotropy_1, DiffPair_float_0 dpkernelFrequency_1, DiffPair_float_0 dpphase_2)
{
    switch(basis_9)
    {
    case 1U:
        {
            DiffPair_float_0 _S553 = { dpx_18.primal_0, dpx_18.differential_0 };
            DiffPair_float_0 _S554 = { dpy_13.primal_0, dpy_13.differential_0 };
            DiffPair_float_0 _S555 = { dpz_10.primal_0, dpz_10.differential_0 };
            DiffPair_float_0 _S556 = s_fwd_TextureNoise_ValueNoise_0(_S553, _S554, _S555, seed_15, period_15);
            DiffPair_float_0 _S557 = { _S556.primal_0, _S556.differential_0 };
            return _S557;
        }
    case 2U:
    case 3U:
        {
            DiffPair_vectorx3Cfloatx2C3x3E_0 _S558 = { float3(dpx_18.primal_0, dpy_13.primal_0, dpz_10.primal_0), float3(dpx_18.differential_0, dpy_13.differential_0, dpz_10.differential_0) };
            DiffPair_float_0 _S559 = s_fwd_TextureNoise_LatticeBasisNoise_0(basis_9, _S558, seed_15, period_15);
            DiffPair_float_0 _S560 = { _S559.primal_0, _S559.differential_0 };
            return _S560;
        }
    case 4U:
        {
            int ix_3 = int(floor(dpx_18.primal_0));
            int iy_3 = int(floor(dpy_13.primal_0));
            int iz_3 = int(floor(dpz_10.primal_0));
            int _S561 = TextureNoise_Wrap_0(ix_3, period_15);
            int _S562 = TextureNoise_Wrap_0(iy_3, period_15);
            int _S563 = TextureNoise_Wrap_0(iz_3, period_15);
            DiffPair_float_0 _S564 = { TextureNoise_Unit_0(TextureNoise_HashXYZ_0(int((dpx_18.primal_0 - float(ix_3)) * 256.0f), int((dpy_13.primal_0 - float(iy_3)) * 256.0f), int((dpz_10.primal_0 - float(iz_3)) * 256.0f), TextureNoise_HashXYZ_0(_S561, _S562, _S563, seed_15))) * 2.0f - 1.0f, 0.0f };
            return _S564;
        }
    case 5U:
        {
            DiffPair_float_0 _S565 = { dpx_18.primal_0, dpx_18.differential_0 };
            DiffPair_float_0 _S566 = { dpy_13.primal_0, dpy_13.differential_0 };
            DiffPair_float_0 _S567 = { dpz_10.primal_0, dpz_10.differential_0 };
            DiffPair_float_0 _S568 = s_fwd_TextureNoise_Simplex_0(_S565, _S566, _S567, seed_15, period_15);
            DiffPair_float_0 _S569 = { _S568.primal_0, _S568.differential_0 };
            return _S569;
        }
    case 6U:
        {
            DiffPair_float_0 _S570 = { dpx_18.primal_0, dpx_18.differential_0 };
            DiffPair_float_0 _S571 = { dpy_13.primal_0, dpy_13.differential_0 };
            DiffPair_float_0 _S572 = { dpz_10.primal_0, dpz_10.differential_0 };
            DiffPair_float_0 _S573 = s_fwd_TextureNoise_VoronoiCell_0(_S570, _S571, _S572, seed_15, period_15);
            DiffPair_float_0 _S574 = { _S573.primal_0, _S573.differential_0 };
            return _S574;
        }
    case 7U:
        {
            int _S575 = TextureNoise_Wrap_0(int(floor(dpx_18.primal_0)), period_15);
            int _S576 = TextureNoise_Wrap_0(int(floor(dpy_13.primal_0)), period_15);
            int _S577 = TextureNoise_Wrap_0(int(floor(dpz_10.primal_0)), period_15);
            DiffPair_float_0 _S578 = { TextureNoise_Unit_0(TextureNoise_HashXYZ_0(_S575, _S576, _S577, seed_15)) * 2.0f - 1.0f, 0.0f };
            return _S578;
        }
    case 8U:
    case 18U:
    case 9U:
    case 12U:
    case 13U:
    case 14U:
    case 17U:
        {
            DiffPair_float_0 _S579 = { dpx_18.primal_0, dpx_18.differential_0 };
            DiffPair_float_0 _S580 = { dpy_13.primal_0, dpy_13.differential_0 };
            DiffPair_float_0 _S581 = { dpz_10.primal_0, dpz_10.differential_0 };
            DiffPair_float_0 _S582 = { dpdirection_1.primal_0, dpdirection_1.differential_0 };
            DiffPair_float_0 _S583 = { dpanisotropy_1.primal_0, dpanisotropy_1.differential_0 };
            DiffPair_float_0 _S584 = { dpkernelFrequency_1.primal_0, dpkernelFrequency_1.differential_0 };
            DiffPair_float_0 _S585 = { dpphase_2.primal_0, dpphase_2.differential_0 };
            DiffPair_float_0 _S586 = s_fwd_TextureNoise_KernelNoise_0(basis_9, _S579, _S580, _S581, seed_15, period_15, _S582, _S583, _S584, _S585);
            DiffPair_float_0 _S587 = { _S586.primal_0, _S586.differential_0 };
            return _S587;
        }
    case 10U:
        {
            DiffPair_float_0 _S588 = { dpx_18.primal_0, dpx_18.differential_0 };
            DiffPair_float_0 _S589 = { dpy_13.primal_0, dpy_13.differential_0 };
            DiffPair_float_0 _S590 = { dpz_10.primal_0, dpz_10.differential_0 };
            DiffPair_vectorx3Cfloatx2C3x3E_0 _S591 = s_fwd_TextureNoise_CurlVector_0(_S588, _S589, _S590, seed_15, period_15);
            DiffPair_float_0 _S592 = { _S591.primal_0[int(2)], _S591.differential_0[int(2)] };
            DiffPair_float_0 _S593 = NoiseSecantAbsForward_0(_S592);
            float _S594 = 1.0f + _S593.primal_0;
            DiffPair_float_0 _S595 = { _S591.primal_0[int(2)] / _S594, (_S591.differential_0[int(2)] * _S594 - _S591.primal_0[int(2)] * _S593.differential_0) / (_S594 * _S594) };
            return _S595;
        }
    case 11U:
        {
            DiffPair_float_0 _S596 = { dpx_18.primal_0, dpx_18.differential_0 };
            DiffPair_float_0 _S597 = { dpy_13.primal_0, dpy_13.differential_0 };
            DiffPair_float_0 _S598 = { dpz_10.primal_0, dpz_10.differential_0 };
            DiffPair_float_0 _S599 = s_fwd_TextureNoise_ValueNoise_0(_S596, _S597, _S598, seed_15, period_15);
            DiffPair_float_0 _S600 = s_fwd_TextureNoise_Perlin_0(_S596, _S597, _S598, seed_15, period_15);
            DiffPair_float_0 _S601 = { 0.5f * (_S599.primal_0 + _S600.primal_0), (_S599.differential_0 + _S600.differential_0) * 0.5f };
            return _S601;
        }
    case 15U:
        {
            float offset_2 = TextureNoise_Unit_0(TextureNoise_Hash_0(seed_15));
            float v_0 = dpy_13.primal_0 + offset_2;
            DiffPair_float_0 _S602 = { (v_0 - floor(v_0)) * 2.0f - 1.0f, dpy_13.differential_0 * 2.0f };
            DiffPair_float_0 _S603 = NoiseSecantAbsForward_0(_S602);
            DiffPair_float_0 _S604 = { 6.28318548202514648f * (dpx_18.primal_0 + _S603.primal_0 + offset_2 + dpphase_2.primal_0 / 6.28318548202514648f), (dpx_18.differential_0 + _S603.differential_0 + dpphase_2.differential_0 * 0.15915493667125702f) * 6.28318548202514648f };
            DiffPair_float_0 _S605 = NoiseSecantSinForward_0(_S604);
            DiffPair_float_0 _S606 = { _S605.primal_0, _S605.differential_0 };
            return _S606;
        }
    case 16U:
    case 19U:
        {
            DiffPair_float_0 _S607 = { dpx_18.primal_0, dpx_18.differential_0 };
            DiffPair_float_0 _S608 = { dpy_13.primal_0, dpy_13.differential_0 };
            DiffPair_float_0 _S609 = { dpz_10.primal_0, dpz_10.differential_0 };
            DiffPair_float_0 _S610 = s_fwd_TextureNoise_Spectral_0(_S607, _S608, _S609, seed_15, period_15, basis_9 == 19U);
            DiffPair_float_0 _S611 = { _S610.primal_0, _S610.differential_0 };
            return _S611;
        }
    case 20U:
        {
            DiffPair_float_0 _S612 = { dpx_18.primal_0, dpx_18.differential_0 };
            DiffPair_float_0 _S613 = { dpy_13.primal_0, dpy_13.differential_0 };
            DiffPair_float_0 _S614 = { dpz_10.primal_0, dpz_10.differential_0 };
            DiffPair_float_0 _S615 = { dpphase_2.primal_0, dpphase_2.differential_0 };
            DiffPair_float_0 _S616 = s_fwd_TextureNoise_Flow_0(_S612, _S613, _S614, seed_15, period_15, _S615);
            DiffPair_float_0 _S617 = { _S616.primal_0, _S616.differential_0 };
            return _S617;
        }
    case 21U:
        {
            DiffPair_float_0 _S618 = { dpx_18.primal_0, dpx_18.differential_0 };
            DiffPair_float_0 _S619 = { dpy_13.primal_0, dpy_13.differential_0 };
            DiffPair_float_0 _S620 = { dpz_10.primal_0, dpz_10.differential_0 };
            DiffPair_float_0 _S621 = s_fwd_TextureNoise_Perlin_0(_S618, _S619, _S620, seed_15, period_15);
            DiffPair_float_0 _S622 = { _S621.primal_0, _S621.differential_0 };
            DiffPair_float_0 _S623 = NoiseSecantAbsForward_0(_S622);
            DiffPair_float_0 _S624 = { 1.0f - 2.0f * _S623.primal_0, 0.0f - _S623.differential_0 * 2.0f };
            return _S624;
        }
    default:
        {
            DiffPair_float_0 _S625 = { dpx_18.primal_0, dpx_18.differential_0 };
            DiffPair_float_0 _S626 = { dpy_13.primal_0, dpy_13.differential_0 };
            DiffPair_float_0 _S627 = { dpz_10.primal_0, dpz_10.differential_0 };
            DiffPair_float_0 _S628 = s_fwd_TextureNoise_Perlin_0(_S625, _S626, _S627, seed_15, period_15);
            DiffPair_float_0 _S629 = { _S628.primal_0, _S628.differential_0 };
            return _S629;
        }
    }
}

DiffPair_float_0 s_fwd_NoiseBandLimitDerivative_0(DiffPair_float_0 dpvalue_0, float cycles_1)
{
    DiffPair_float_0 _S630 = { dpvalue_0.primal_0, dpvalue_0.differential_0 * NoiseBandLimitAttenuation_0(cycles_1) };
    return _S630;
}

DiffPair_float_0 s_fwd_TextureNoise_FractalSum_0(DiffPair_vectorx3Cfloatx2C3x3E_0 dpp_7, uint basis_10, uint fractal_0, uint seed_16, bool tileable_1, TextureNoise_NoiseSettings_0 settings_0, float footprint_2, float derivativeFootprint_0)
{
    DiffPair_float_0 _S631 = { settings_0.Frequency_1, 0.0f };
    DiffPair_float_0 _S632 = { 0.00100000004749745f, 0.0f };
    DiffPair_float_0 _S633 = NoiseSecantMaxForward_0(_S631, _S632);
    float _S634;
    float _S635;
    if(tileable_1)
    {
        DiffPair_float_0 _S636 = { 1.0f, 0.0f };
        DiffPair_float_0 _S637 = { floor(settings_0.Lacunarity_1 + 0.5f), 0.0f };
        DiffPair_float_0 _S638 = NoiseSecantMaxForward_0(_S636, _S637);
        _S634 = _S638.primal_0;
        _S635 = _S638.differential_0;
    }
    else
    {
        _S634 = settings_0.Lacunarity_1;
        _S635 = 0.0f;
    }
    bool _S639 = fractal_0 == 6U;
    int _S640;
    if(_S639)
    {
        _S640 = int(1);
    }
    else
    {
        _S640 = NoiseSecantClamp_0(settings_0.Octaves_1, int(1), int(12));
    }
    bool _S641 = footprint_2 > 0.0f;
    bool _S642 = fractal_0 == 0U;
    float _S643 = dpp_7.primal_0.x;
    float _S644 = dpp_7.differential_0.x;
    float _S645 = dpp_7.primal_0.y;
    float _S646 = dpp_7.differential_0.y;
    float _S647 = dpp_7.primal_0.z;
    float _S648 = dpp_7.differential_0.z;
    float _S649 = settings_0.RidgeOffset_1 * 0.69999998807907104f;
    int octave_1 = int(0);
    float frequency_2 = _S633.primal_0;
    float s_diff_frequency_0 = _S633.differential_0;
    float amplitude_3 = 1.0f;
    float s_diff_amplitude_0 = 0.0f;
    float norm_2 = 0.0f;
    float s_diff_norm_0 = 0.0f;
    float weight_2 = 1.0f;
    float s_diff_weight_1 = 0.0f;
    float sum_12 = 0.0f;
    float s_diff_sum_10 = 0.0f;
    for(;;)
    {
        if(octave_1 < _S640)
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
        bool _S650;
        if(_S641)
        {
            _S650 = _S642;
        }
        else
        {
            _S650 = false;
        }
        float bandFade_0;
        float s_diff_bandFade_0;
        if(_S650)
        {
            DiffPair_float_0 _S651 = { 2.0f - 2.0f * scale_1 * footprint_2, 0.0f - s_diff_scale_0 * 2.0f * footprint_2 };
            DiffPair_float_0 _S652 = NoiseSecantSaturateForward_0(_S651);
            if((_S652.primal_0) <= 0.0f)
            {
                float norm_3 = norm_2 + amplitude_3;
                float s_diff_norm_1 = s_diff_norm_0 + s_diff_amplitude_0;
                float amplitude_4 = amplitude_3 * settings_0.Gain_1;
                float _S653 = s_diff_amplitude_0 * settings_0.Gain_1;
                float s_diff_frequency_1 = s_diff_frequency_0 * _S634 + _S635 * frequency_2;
                frequency_2 = frequency_2 * _S634;
                s_diff_frequency_0 = s_diff_frequency_1;
                amplitude_3 = amplitude_4;
                s_diff_amplitude_0 = _S653;
                norm_2 = norm_3;
                s_diff_norm_0 = s_diff_norm_1;
                octave_1 = octave_1 + int(1);
                continue;
            }
            bandFade_0 = _S652.primal_0;
            s_diff_bandFade_0 = _S652.differential_0;
        }
        else
        {
            bandFade_0 = 1.0f;
            s_diff_bandFade_0 = 0.0f;
        }
        DiffPair_float_0 _S654 = { _S643 * scale_1, _S644 * scale_1 + s_diff_scale_0 * _S643 };
        DiffPair_float_0 _S655 = { _S645 * scale_1, _S646 * scale_1 + s_diff_scale_0 * _S645 };
        DiffPair_float_0 _S656 = { _S647 * scale_1, _S648 * scale_1 + s_diff_scale_0 * _S647 };
        DiffPair_float_0 _S657 = { settings_0.Direction_1, 0.0f };
        DiffPair_float_0 _S658 = { settings_0.Anisotropy_1, 0.0f };
        DiffPair_float_0 _S659 = { settings_0.KernelFrequency_1, 0.0f };
        DiffPair_float_0 _S660 = { settings_0.Phase_1, 0.0f };
        DiffPair_float_0 _S661 = s_fwd_TextureNoise_BasisNoiseConfigured_0(basis_10, _S654, _S655, _S656, TextureNoise_Hash_0(seed_16 + uint(octave_1 * int(1013))), period_16, _S657, _S658, _S659, _S660);
        DiffPair_float_0 _S662 = { _S661.primal_0, _S661.differential_0 };
        DiffPair_float_0 _S663 = s_fwd_NoiseBandLimitDerivative_0(_S662, scale_1 * derivativeFootprint_0);
        float weight_3;
        float s_diff_weight_2;
        float sum_13;
        float s_diff_sum_11;
        switch(fractal_0)
        {
        case 1U:
            {
                DiffPair_float_0 _S664 = { _S663.primal_0, _S663.differential_0 };
                DiffPair_float_0 _S665 = NoiseSecantAbsForward_0(_S664);
                float n_0 = settings_0.RidgeOffset_1 - _S665.primal_0;
                float s_diff_n_0 = 0.0f - _S665.differential_0;
                float _S666 = n_0 * weight_2;
                float n_1 = n_0 * _S666;
                float s_diff_n_1 = s_diff_n_0 * _S666 + (s_diff_n_0 * weight_2 + s_diff_weight_1 * n_0) * n_0;
                DiffPair_float_0 _S667 = { n_1 * 2.0f, s_diff_n_1 * 2.0f };
                DiffPair_float_0 _S668 = NoiseSecantSaturateForward_0(_S667);
                float sum_14 = sum_12 + n_1 * amplitude_3;
                float s_diff_sum_12 = s_diff_sum_10 + (s_diff_n_1 * amplitude_3 + s_diff_amplitude_0 * n_1);
                weight_3 = _S668.primal_0;
                s_diff_weight_2 = _S668.differential_0;
                sum_13 = sum_14;
                s_diff_sum_11 = s_diff_sum_12;
                break;
            }
        case 7U:
            {
                float _S669 = 1.0f + _S663.primal_0 * amplitude_3;
                float weight_4 = weight_2 * _S669;
                float s_diff_weight_3 = s_diff_weight_1 * _S669 + (_S663.differential_0 * amplitude_3 + s_diff_amplitude_0 * _S663.primal_0) * weight_2;
                float _S670 = weight_4 - 1.0f;
                weight_3 = weight_4;
                s_diff_weight_2 = s_diff_weight_3;
                sum_13 = _S670;
                s_diff_sum_11 = s_diff_weight_3;
                break;
            }
        case 8U:
            {
                float _S671 = _S663.primal_0 + settings_0.RidgeOffset_1;
                float signal_0 = _S671 * amplitude_3;
                float s_diff_signal_0 = _S663.differential_0 * amplitude_3 + s_diff_amplitude_0 * _S671;
                if(octave_1 == int(0))
                {
                    weight_3 = signal_0;
                    s_diff_weight_2 = s_diff_signal_0;
                }
                else
                {
                    float _S672 = s_diff_signal_0 * sum_12 + s_diff_sum_10 * signal_0;
                    weight_3 = signal_0 * sum_12;
                    s_diff_weight_2 = _S672;
                }
                float sum_15 = sum_12 + weight_3;
                float s_diff_sum_13 = s_diff_sum_10 + s_diff_weight_2;
                weight_3 = weight_2;
                s_diff_weight_2 = s_diff_weight_1;
                sum_13 = sum_15;
                s_diff_sum_11 = s_diff_sum_13;
                break;
            }
        case 2U:
            {
                DiffPair_float_0 _S673 = { _S663.primal_0, _S663.differential_0 };
                DiffPair_float_0 _S674 = NoiseSecantAbsForward_0(_S673);
                float _S675 = _S674.primal_0 * 2.0f - 1.0f;
                float sum_16 = sum_12 + _S675 * amplitude_3;
                float s_diff_sum_14 = s_diff_sum_10 + (_S674.differential_0 * 2.0f * amplitude_3 + s_diff_amplitude_0 * _S675);
                weight_3 = weight_2;
                s_diff_weight_2 = s_diff_weight_1;
                sum_13 = sum_16;
                s_diff_sum_11 = s_diff_sum_14;
                break;
            }
        case 3U:
            {
                DiffPair_float_0 _S676 = { _S663.primal_0, _S663.differential_0 };
                DiffPair_float_0 _S677 = NoiseSecantAbsForward_0(_S676);
                float sum_17 = sum_12 + _S677.primal_0 * amplitude_3;
                float s_diff_sum_15 = s_diff_sum_10 + (_S677.differential_0 * amplitude_3 + s_diff_amplitude_0 * _S677.primal_0);
                weight_3 = weight_2;
                s_diff_weight_2 = s_diff_weight_1;
                sum_13 = sum_17;
                s_diff_sum_11 = s_diff_sum_15;
                break;
            }
        case 4U:
            {
                float _S678 = _S663.primal_0 + _S649;
                float signal_1 = _S678 * amplitude_3;
                float s_diff_signal_1 = _S663.differential_0 * amplitude_3 + s_diff_amplitude_0 * _S678;
                if(octave_1 == int(0))
                {
                    weight_3 = signal_1;
                    s_diff_weight_2 = s_diff_signal_1;
                }
                else
                {
                    DiffPair_float_0 _S679 = { weight_2, s_diff_weight_1 };
                    DiffPair_float_0 _S680 = { 1.0f, 0.0f };
                    DiffPair_float_0 _S681 = NoiseSecantMinForward_0(_S679, _S680);
                    float _S682 = s_diff_signal_1 * _S681.primal_0 + _S681.differential_0 * signal_1;
                    weight_3 = signal_1 * _S681.primal_0;
                    s_diff_weight_2 = _S682;
                }
                float sum_18 = sum_12 + weight_3;
                float s_diff_sum_16 = s_diff_sum_10 + s_diff_weight_2;
                DiffPair_float_0 _S683 = { weight_2 * signal_1 * 2.0f, (s_diff_weight_1 * signal_1 + s_diff_signal_1 * weight_2) * 2.0f };
                DiffPair_float_0 _S684 = { 1.0f, 0.0f };
                DiffPair_float_0 _S685 = NoiseSecantMinForward_0(_S683, _S684);
                weight_3 = _S685.primal_0;
                s_diff_weight_2 = _S685.differential_0;
                sum_13 = sum_18;
                s_diff_sum_11 = s_diff_sum_16;
                break;
            }
        default:
            {
                float _S686 = _S663.primal_0 * amplitude_3;
                float sum_19 = sum_12 + _S686 * bandFade_0;
                float s_diff_sum_17 = s_diff_sum_10 + ((_S663.differential_0 * amplitude_3 + s_diff_amplitude_0 * _S663.primal_0) * bandFade_0 + s_diff_bandFade_0 * _S686);
                weight_3 = weight_2;
                s_diff_weight_2 = s_diff_weight_1;
                sum_13 = sum_19;
                s_diff_sum_11 = s_diff_sum_17;
                break;
            }
        }
        float norm_4 = norm_2 + amplitude_3;
        float s_diff_norm_2 = s_diff_norm_0 + s_diff_amplitude_0;
        float amplitude_5 = amplitude_3 * settings_0.Gain_1;
        float _S687 = s_diff_amplitude_0 * settings_0.Gain_1;
        float s_diff_frequency_2 = s_diff_frequency_0 * _S634 + _S635 * frequency_2;
        frequency_2 = frequency_2 * _S634;
        s_diff_frequency_0 = s_diff_frequency_2;
        amplitude_3 = amplitude_5;
        s_diff_amplitude_0 = _S687;
        norm_2 = norm_4;
        s_diff_norm_0 = s_diff_norm_2;
        weight_2 = weight_3;
        s_diff_weight_1 = s_diff_weight_2;
        sum_12 = sum_13;
        s_diff_sum_10 = s_diff_sum_11;
        octave_1 = octave_1 + int(1);
    }
    if(_S639)
    {
        DiffPair_float_0 _S688 = { sum_12 * 0.5f + 0.5f, s_diff_sum_10 * 0.5f };
        DiffPair_float_0 _S689 = NoiseSecantSaturateForward_0(_S688);
        DiffPair_float_0 _S690 = { _S689.primal_0, _S689.differential_0 };
        return _S690;
    }
    DiffPair_float_0 _S691 = { norm_2, s_diff_norm_0 };
    DiffPair_float_0 _S692 = { 0.00000999999974738f, 0.0f };
    DiffPair_float_0 _S693 = NoiseSecantMaxForward_0(_S691, _S692);
    float value_14 = sum_12 / _S693.primal_0;
    float s_diff_value_3 = (s_diff_sum_10 * _S693.primal_0 - sum_12 * _S693.differential_0) / (_S693.primal_0 * _S693.primal_0);
    switch(fractal_0)
    {
    case 1U:
        {
            DiffPair_float_0 _S694 = { settings_0.RidgeOffset_1 * settings_0.RidgeOffset_1, 0.0f };
            DiffPair_float_0 _S695 = { 0.25f, 0.0f };
            DiffPair_float_0 _S696 = NoiseSecantMaxForward_0(_S694, _S695);
            DiffPair_float_0 _S697 = { value_14 / _S696.primal_0, (s_diff_value_3 * _S696.primal_0 - value_14 * _S696.differential_0) / (_S696.primal_0 * _S696.primal_0) };
            DiffPair_float_0 _S698 = NoiseSecantSaturateForward_0(_S697);
            DiffPair_float_0 _S699 = { _S698.primal_0, _S698.differential_0 };
            return _S699;
        }
    case 3U:
        {
            DiffPair_float_0 _S700 = { value_14 * 1.60000002384185791f, s_diff_value_3 * 1.60000002384185791f };
            DiffPair_float_0 _S701 = NoiseSecantSaturateForward_0(_S700);
            DiffPair_float_0 _S702 = { _S701.primal_0, _S701.differential_0 };
            return _S702;
        }
    case 4U:
        {
            DiffPair_float_0 _S703 = { value_14 * 0.80000001192092896f, s_diff_value_3 * 0.80000001192092896f };
            DiffPair_float_0 _S704 = NoiseSecantSaturateForward_0(_S703);
            DiffPair_float_0 _S705 = { _S704.primal_0, _S704.differential_0 };
            return _S705;
        }
    case 7U:
        {
            float _S706 = 0.5f * sum_12;
            DiffPair_float_0 _S707 = { sum_12, s_diff_sum_10 };
            DiffPair_float_0 _S708 = NoiseSecantAbsForward_0(_S707);
            float _S709 = 1.0f + _S708.primal_0;
            DiffPair_float_0 _S710 = { 0.5f + _S706 / _S709, (s_diff_sum_10 * 0.5f * _S709 - _S706 * _S708.differential_0) / (_S709 * _S709) };
            DiffPair_float_0 _S711 = NoiseSecantSaturateForward_0(_S710);
            DiffPair_float_0 _S712 = { _S711.primal_0, _S711.differential_0 };
            return _S712;
        }
    case 8U:
        {
            DiffPair_float_0 _S713 = { sum_12, s_diff_sum_10 };
            DiffPair_float_0 _S714 = NoiseSecantAbsForward_0(_S713);
            float _S715 = 1.0f + _S714.primal_0;
            DiffPair_float_0 _S716 = { sum_12 / _S715, (s_diff_sum_10 * _S715 - sum_12 * _S714.differential_0) / (_S715 * _S715) };
            DiffPair_float_0 _S717 = NoiseSecantSaturateForward_0(_S716);
            DiffPair_float_0 _S718 = { _S717.primal_0, _S717.differential_0 };
            return _S718;
        }
    default:
        {
            DiffPair_float_0 _S719 = { value_14 * 0.80000001192092896f + 0.5f, s_diff_value_3 * 0.80000001192092896f };
            DiffPair_float_0 _S720 = NoiseSecantSaturateForward_0(_S719);
            DiffPair_float_0 _S721 = { _S720.primal_0, _S720.differential_0 };
            return _S721;
        }
    }
}

DiffPair_float_0 s_fwd_TextureNoise_Noise_0(DiffPair_vectorx3Cfloatx2C3x3E_0 dpp_8, uint basis_11, uint fractal_1, uint seed_17, TextureNoise_NoiseSettings_0 settings_1, float footprint_3, float derivativeFootprint_1)
{
    bool _S722 = (settings_1.Tileable_1) != 0U;
    bool domainWarp_0 = fractal_1 == 5U;
    int _S723;
    if(domainWarp_0)
    {
        _S723 = int(3);
    }
    else
    {
        _S723 = int(1);
    }
    float2 _S724 = float2((int2)int(0));
    float3 position_2 = dpp_8.primal_0 + float3(5.19999980926513672f, 1.29999995231628418f, 2.70000004768371582f);
    float3 position_3 = dpp_8.primal_0 + float3(1.70000004768371582f, 9.19999980926513672f, 4.09999990463256836f);
    uint sampleSeed_0 = seed_17 ^ 2654435769U;
    DiffPair_float_0 _S725 = { settings_1.Frequency_1, 0.0f };
    DiffPair_float_0 _S726 = { 0.00100000004749745f, 0.0f };
    DiffPair_float_0 _S727 = NoiseSecantMaxForward_0(_S725, _S726);
    float2 _S728 = (float2)0.0f;
    float result_1 = 0.0f;
    float s_diff_result_0 = 0.0f;
    int sampleIndex_0 = int(0);
    float2 warp_0 = _S724;
    float2 s_diff_warp_0 = _S728;
    for(;;)
    {
        if(sampleIndex_0 < _S723)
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
                    float scale_2 = settings_1.WarpStrength_1 / _S727.primal_0;
                    float _S729 = warp_0.x;
                    float _S730 = s_diff_warp_0.x;
                    float _S731 = warp_0.y;
                    float _S732 = s_diff_warp_0.y;
                    float3 _S733 = float3(_S729, _S731, (_S729 - _S731) * 0.5f);
                    float3 s_diff_position_1 = dpp_8.differential_0 + (float3(_S730, _S732, (_S730 - _S732) * 0.5f) * scale_2 + (0.0f - settings_1.WarpStrength_1 * _S727.differential_0) / (_S727.primal_0 * _S727.primal_0) * _S733);
                    position_4 = dpp_8.primal_0 + _S733 * scale_2;
                    s_diff_position_0 = s_diff_position_1;
                    sampleFractal_0 = seed_17;
                }
            }
            uint _S734 = sampleFractal_0;
            sampleFractal_0 = 0U;
            sampleSeed_1 = _S734;
        }
        else
        {
            sampleFractal_0 = fractal_1;
            position_4 = dpp_8.primal_0;
            s_diff_position_0 = dpp_8.differential_0;
            sampleSeed_1 = seed_17;
        }
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S735 = { position_4, s_diff_position_0 };
        DiffPair_float_0 _S736 = s_fwd_TextureNoise_FractalSum_0(_S735, basis_11, sampleFractal_0, sampleSeed_1, _S722, settings_1, footprint_3, derivativeFootprint_1);
        float2 warp_1;
        float2 s_diff_warp_1;
        if(sampleIndex_0 == int(0))
        {
            float _S737 = _S736.differential_0 * 2.0f;
            float _S738 = _S736.primal_0 * 2.0f - 1.0f;
            warp_1 = warp_0;
            warp_1[int(0)] = _S738;
            s_diff_warp_1 = s_diff_warp_0;
            s_diff_warp_1[int(0)] = _S737;
        }
        else
        {
            warp_1 = warp_0;
            s_diff_warp_1 = s_diff_warp_0;
        }
        if(sampleIndex_0 == int(1))
        {
            float _S739 = _S736.differential_0 * 2.0f;
            float _S740 = _S736.primal_0 * 2.0f - 1.0f;
            float2 _S741 = warp_1;
            _S741[int(1)] = _S740;
            float2 _S742 = s_diff_warp_1;
            _S742[int(1)] = _S739;
            warp_0 = _S741;
            s_diff_warp_0 = _S742;
        }
        else
        {
            warp_0 = warp_1;
            s_diff_warp_0 = s_diff_warp_1;
        }
        int sampleIndex_1 = sampleIndex_0 + int(1);
        result_1 = _S736.primal_0;
        s_diff_result_0 = _S736.differential_0;
        sampleIndex_0 = sampleIndex_1;
    }
    DiffPair_float_0 _S743 = { result_1, s_diff_result_0 };
    return _S743;
}

DiffPair_float_0 s_fwd_length_impl_0(DiffPair_vectorx3Cfloatx2C2x3E_0 dpx_19)
{
    float _S744 = dpx_19.primal_0[int(0)];
    float _S745 = dpx_19.differential_0[int(0)] * dpx_19.primal_0[int(0)];
    float _S746 = dpx_19.primal_0[int(1)];
    float _S747 = dpx_19.differential_0[int(1)] * dpx_19.primal_0[int(1)];
    DiffPair_float_0 _S748 = { _S744 * _S744 + _S746 * _S746, _S745 + _S745 + (_S747 + _S747) };
    DiffPair_float_0 _S749 = _d_sqrt_0(_S748);
    DiffPair_float_0 _S750 = { _S749.primal_0, _S749.differential_0 };
    return _S750;
}

DiffPair_float_0 s_fwd_ProceduralTexture_GeometricMask_0(ProceduralTexture_Parameters_0 params_1, DiffPair_vectorx3Cfloatx2C2x3E_0 dpuv_0)
{
    float2 _S751 = float2(NoiseSecantClamp_1(int2(params_1.RepeatX_0, params_1.RepeatY_0), (int2)int(1), (int2)int(128)));
    DiffPair_vectorx3Cfloatx2C2x3E_0 _S752 = { dpuv_0.primal_0 * _S751, dpuv_0.differential_0 * _S751 };
    DiffPair_vectorx3Cfloatx2C2x3E_0 _S753 = _d_frac_vector_0(_S752);
    float2 local_3 = _S753.primal_0 - 0.5f;
    DiffPair_float_0 _S754 = { params_1.PatternSize_0, 0.0f };
    DiffPair_float_0 _S755 = { 0.05000000074505806f, 0.0f };
    DiffPair_float_0 _S756 = { 0.94999998807907104f, 0.0f };
    DiffPair_float_0 _S757 = NoiseSecantClampForward_0(_S754, _S755, _S756);
    DiffPair_float_0 _S758 = { params_1.PatternSoftness_0, 0.0f };
    DiffPair_float_0 _S759 = { 0.00100000004749745f, 0.0f };
    DiffPair_float_0 _S760 = { 0.15000000596046448f, 0.0f };
    DiffPair_float_0 _S761 = NoiseSecantClampForward_0(_S758, _S759, _S760);
    float distance_0;
    float s_diff_distance_0;
    switch(params_1.Pattern_0)
    {
    case int(0):
        {
            DiffPair_float_0 _S762 = { local_3.x, _S753.differential_0.x };
            DiffPair_float_0 _S763 = NoiseSecantAbsForward_0(_S762);
            float _S764 = _S763.differential_0 - _S757.differential_0 * 0.5f;
            distance_0 = _S763.primal_0 - _S757.primal_0 * 0.5f;
            s_diff_distance_0 = _S764;
            break;
        }
    case int(1):
        {
            DiffPair_float_0 _S765 = { local_3.x, _S753.differential_0.x };
            DiffPair_float_0 _S766 = NoiseSecantAbsForward_0(_S765);
            DiffPair_float_0 _S767 = { local_3.y, _S753.differential_0.y };
            DiffPair_float_0 _S768 = NoiseSecantAbsForward_0(_S767);
            DiffPair_float_0 _S769 = { 0.5f - _S766.primal_0, 0.0f - _S766.differential_0 };
            DiffPair_float_0 _S770 = { 0.5f - _S768.primal_0, 0.0f - _S768.differential_0 };
            DiffPair_float_0 _S771 = NoiseSecantMinForward_0(_S769, _S770);
            float _S772 = _S771.differential_0 - _S757.differential_0 * 0.5f;
            distance_0 = _S771.primal_0 - _S757.primal_0 * 0.5f;
            s_diff_distance_0 = _S772;
            break;
        }
    case int(2):
        {
            DiffPair_vectorx3Cfloatx2C2x3E_0 _S773 = { local_3, _S753.differential_0 };
            DiffPair_float_0 _S774 = s_fwd_length_impl_0(_S773);
            float _S775 = _S774.differential_0 - _S757.differential_0 * 0.5f;
            distance_0 = _S774.primal_0 - _S757.primal_0 * 0.5f;
            s_diff_distance_0 = _S775;
            break;
        }
    case int(3):
        {
            DiffPair_float_0 _S776 = { local_3.x, _S753.differential_0.x };
            DiffPair_float_0 _S777 = NoiseSecantAbsForward_0(_S776);
            DiffPair_float_0 _S778 = { local_3.y, _S753.differential_0.y };
            DiffPair_float_0 _S779 = NoiseSecantAbsForward_0(_S778);
            float _S780 = _S777.primal_0 + _S779.primal_0 - _S757.primal_0 * 0.5f;
            DiffPair_float_0 _S781 = { 2.0f, 0.0f };
            DiffPair_float_0 _S782 = NoiseSecantSqrtForward_0(_S781);
            float _S783 = ((_S777.differential_0 + _S779.differential_0 - _S757.differential_0 * 0.5f) * _S782.primal_0 - _S780 * _S782.differential_0) / (_S782.primal_0 * _S782.primal_0);
            distance_0 = _S780 / _S782.primal_0;
            s_diff_distance_0 = _S783;
            break;
        }
    case int(4):
        {
            DiffPair_float_0 _S784 = { local_3.x, _S753.differential_0.x };
            DiffPair_float_0 _S785 = NoiseSecantAbsForward_0(_S784);
            DiffPair_float_0 _S786 = { local_3.y, _S753.differential_0.y };
            DiffPair_float_0 _S787 = NoiseSecantAbsForward_0(_S786);
            DiffPair_float_0 _S788 = { _S785.primal_0 * 0.86602538824081421f + _S787.primal_0 * 0.5f, _S785.differential_0 * 0.86602538824081421f + _S787.differential_0 * 0.5f };
            DiffPair_float_0 _S789 = { _S787.primal_0, _S787.differential_0 };
            DiffPair_float_0 _S790 = NoiseSecantMaxForward_0(_S788, _S789);
            float _S791 = _S790.differential_0 - _S757.differential_0 * 0.4330126941204071f;
            distance_0 = _S790.primal_0 - _S757.primal_0 * 0.4330126941204071f;
            s_diff_distance_0 = _S791;
            break;
        }
    case int(5):
        {
            float2 triangleLocal_0 = local_3 + float2(int2(int(-1), int(-1)));
            float _S792 = _S753.differential_0.x;
            DiffPair_float_0 _S793 = { triangleLocal_0.x, _S792 };
            DiffPair_float_0 _S794 = NoiseSecantAbsForward_0(_S793);
            float _S795 = triangleLocal_0.y;
            float _S796 = _S753.differential_0.y;
            float _S797 = _S796 * 0.5f;
            float _S798 = - _S796;
            DiffPair_float_0 _S799 = { _S794.primal_0 * 0.86602538824081421f + _S795 * 0.5f, _S794.differential_0 * 0.86602538824081421f + _S797 };
            DiffPair_float_0 _S800 = { - _S795, _S798 };
            DiffPair_float_0 _S801 = NoiseSecantMaxForward_0(_S799, _S800);
            float _S802 = _S757.primal_0 * 0.25f;
            float _S803 = _S757.differential_0 * 0.25f;
            DiffPair_float_0 _S804 = { 1.0f, 0.0f };
            DiffPair_float_0 _S805 = { _S801.primal_0 - _S802, _S801.differential_0 - _S803 };
            DiffPair_float_0 _S806 = NoiseSecantMinForward_0(_S804, _S805);
            float2 triangleLocal_1 = local_3 + float2(int2(int(0), int(-1)));
            DiffPair_float_0 _S807 = { triangleLocal_1.x, _S792 };
            DiffPair_float_0 _S808 = NoiseSecantAbsForward_0(_S807);
            float _S809 = triangleLocal_1.y;
            DiffPair_float_0 _S810 = { _S808.primal_0 * 0.86602538824081421f + _S809 * 0.5f, _S808.differential_0 * 0.86602538824081421f + _S797 };
            DiffPair_float_0 _S811 = { - _S809, _S798 };
            DiffPair_float_0 _S812 = NoiseSecantMaxForward_0(_S810, _S811);
            DiffPair_float_0 _S813 = { _S806.primal_0, _S806.differential_0 };
            DiffPair_float_0 _S814 = { _S812.primal_0 - _S802, _S812.differential_0 - _S803 };
            DiffPair_float_0 _S815 = NoiseSecantMinForward_0(_S813, _S814);
            float2 triangleLocal_2 = local_3 + float2(int2(int(1), int(-1)));
            DiffPair_float_0 _S816 = { triangleLocal_2.x, _S792 };
            DiffPair_float_0 _S817 = NoiseSecantAbsForward_0(_S816);
            float _S818 = triangleLocal_2.y;
            DiffPair_float_0 _S819 = { _S817.primal_0 * 0.86602538824081421f + _S818 * 0.5f, _S817.differential_0 * 0.86602538824081421f + _S797 };
            DiffPair_float_0 _S820 = { - _S818, _S798 };
            DiffPair_float_0 _S821 = NoiseSecantMaxForward_0(_S819, _S820);
            DiffPair_float_0 _S822 = { _S815.primal_0, _S815.differential_0 };
            DiffPair_float_0 _S823 = { _S821.primal_0 - _S802, _S821.differential_0 - _S803 };
            DiffPair_float_0 _S824 = NoiseSecantMinForward_0(_S822, _S823);
            float2 triangleLocal_3 = local_3 + float2(int2(int(-1), int(0)));
            DiffPair_float_0 _S825 = { triangleLocal_3.x, _S792 };
            DiffPair_float_0 _S826 = NoiseSecantAbsForward_0(_S825);
            float _S827 = triangleLocal_3.y;
            DiffPair_float_0 _S828 = { _S826.primal_0 * 0.86602538824081421f + _S827 * 0.5f, _S826.differential_0 * 0.86602538824081421f + _S797 };
            DiffPair_float_0 _S829 = { - _S827, _S798 };
            DiffPair_float_0 _S830 = NoiseSecantMaxForward_0(_S828, _S829);
            DiffPair_float_0 _S831 = { _S824.primal_0, _S824.differential_0 };
            DiffPair_float_0 _S832 = { _S830.primal_0 - _S802, _S830.differential_0 - _S803 };
            DiffPair_float_0 _S833 = NoiseSecantMinForward_0(_S831, _S832);
            DiffPair_float_0 _S834 = { local_3.x, _S792 };
            DiffPair_float_0 _S835 = NoiseSecantAbsForward_0(_S834);
            float _S836 = local_3.y;
            DiffPair_float_0 _S837 = { _S835.primal_0 * 0.86602538824081421f + _S836 * 0.5f, _S835.differential_0 * 0.86602538824081421f + _S797 };
            DiffPair_float_0 _S838 = { - _S836, _S798 };
            DiffPair_float_0 _S839 = NoiseSecantMaxForward_0(_S837, _S838);
            DiffPair_float_0 _S840 = { _S833.primal_0, _S833.differential_0 };
            DiffPair_float_0 _S841 = { _S839.primal_0 - _S802, _S839.differential_0 - _S803 };
            DiffPair_float_0 _S842 = NoiseSecantMinForward_0(_S840, _S841);
            float2 triangleLocal_4 = local_3 + float2(int2(int(1), int(0)));
            DiffPair_float_0 _S843 = { triangleLocal_4.x, _S792 };
            DiffPair_float_0 _S844 = NoiseSecantAbsForward_0(_S843);
            float _S845 = triangleLocal_4.y;
            DiffPair_float_0 _S846 = { _S844.primal_0 * 0.86602538824081421f + _S845 * 0.5f, _S844.differential_0 * 0.86602538824081421f + _S797 };
            DiffPair_float_0 _S847 = { - _S845, _S798 };
            DiffPair_float_0 _S848 = NoiseSecantMaxForward_0(_S846, _S847);
            DiffPair_float_0 _S849 = { _S842.primal_0, _S842.differential_0 };
            DiffPair_float_0 _S850 = { _S848.primal_0 - _S802, _S848.differential_0 - _S803 };
            DiffPair_float_0 _S851 = NoiseSecantMinForward_0(_S849, _S850);
            float2 triangleLocal_5 = local_3 + float2(int2(int(-1), int(1)));
            DiffPair_float_0 _S852 = { triangleLocal_5.x, _S792 };
            DiffPair_float_0 _S853 = NoiseSecantAbsForward_0(_S852);
            float _S854 = triangleLocal_5.y;
            DiffPair_float_0 _S855 = { _S853.primal_0 * 0.86602538824081421f + _S854 * 0.5f, _S853.differential_0 * 0.86602538824081421f + _S797 };
            DiffPair_float_0 _S856 = { - _S854, _S798 };
            DiffPair_float_0 _S857 = NoiseSecantMaxForward_0(_S855, _S856);
            DiffPair_float_0 _S858 = { _S851.primal_0, _S851.differential_0 };
            DiffPair_float_0 _S859 = { _S857.primal_0 - _S802, _S857.differential_0 - _S803 };
            DiffPair_float_0 _S860 = NoiseSecantMinForward_0(_S858, _S859);
            float2 triangleLocal_6 = local_3 + float2(int2(int(0), int(1)));
            DiffPair_float_0 _S861 = { triangleLocal_6.x, _S792 };
            DiffPair_float_0 _S862 = NoiseSecantAbsForward_0(_S861);
            float _S863 = triangleLocal_6.y;
            DiffPair_float_0 _S864 = { _S862.primal_0 * 0.86602538824081421f + _S863 * 0.5f, _S862.differential_0 * 0.86602538824081421f + _S797 };
            DiffPair_float_0 _S865 = { - _S863, _S798 };
            DiffPair_float_0 _S866 = NoiseSecantMaxForward_0(_S864, _S865);
            DiffPair_float_0 _S867 = { _S860.primal_0, _S860.differential_0 };
            DiffPair_float_0 _S868 = { _S866.primal_0 - _S802, _S866.differential_0 - _S803 };
            DiffPair_float_0 _S869 = NoiseSecantMinForward_0(_S867, _S868);
            float2 triangleLocal_7 = local_3 + float2(int2(int(1), int(1)));
            DiffPair_float_0 _S870 = { triangleLocal_7.x, _S792 };
            DiffPair_float_0 _S871 = NoiseSecantAbsForward_0(_S870);
            float _S872 = triangleLocal_7.y;
            DiffPair_float_0 _S873 = { _S871.primal_0 * 0.86602538824081421f + _S872 * 0.5f, _S871.differential_0 * 0.86602538824081421f + _S797 };
            DiffPair_float_0 _S874 = { - _S872, _S798 };
            DiffPair_float_0 _S875 = NoiseSecantMaxForward_0(_S873, _S874);
            DiffPair_float_0 _S876 = { _S869.primal_0, _S869.differential_0 };
            DiffPair_float_0 _S877 = { _S875.primal_0 - _S802, _S875.differential_0 - _S803 };
            DiffPair_float_0 _S878 = NoiseSecantMinForward_0(_S876, _S877);
            distance_0 = _S878.primal_0;
            s_diff_distance_0 = _S878.differential_0;
            break;
        }
    default:
        {
            DiffPair_float_0 _S879 = { 0.0f, 0.0f };
            return _S879;
        }
    }
    DiffPair_float_0 _S880 = { - _S761.primal_0 * 0.5f, - _S761.differential_0 * 0.5f };
    DiffPair_float_0 _S881 = { _S761.primal_0 * 0.5f, _S761.differential_0 * 0.5f };
    DiffPair_float_0 _S882 = { distance_0, s_diff_distance_0 };
    DiffPair_float_0 _S883 = NoiseSecantSmoothForward_0(_S880, _S881, _S882);
    DiffPair_float_0 _S884 = { 1.0f - _S883.primal_0, 0.0f - _S883.differential_0 };
    return _S884;
}

DiffPair_float_0 s_fwd_ProceduralTexture_Scalar_0(ProceduralTexture_Parameters_0 params_2, DiffPair_vectorx3Cfloatx2C2x3E_0 dpuv_1, float derivativeFootprint_2)
{
    float3 p_1 = float3(dpuv_1.primal_0, 0.0f);
    float3 s_diff_p_0 = float3(dpuv_1.differential_0, 0.0f);
    float2 _S885 = float2((int2)int(0));
    bool _S886;
    if((params_2.Kind_0) == 4U)
    {
        _S886 = true;
    }
    else
    {
        _S886 = (params_2.Kind_0) == 6U;
    }
    if(_S886)
    {
        _S886 = true;
    }
    else
    {
        _S886 = (params_2.Kind_0) == 11U;
    }
    int noiseCount_0;
    if(_S886)
    {
        noiseCount_0 = int(0);
    }
    else
    {
        noiseCount_0 = int(1);
    }
    bool _S887 = (params_2.Kind_0) == 3U;
    if(_S887)
    {
        _S886 = true;
    }
    else
    {
        _S886 = (params_2.Kind_0) == 7U;
    }
    if(_S886)
    {
        _S886 = true;
    }
    else
    {
        _S886 = (params_2.Kind_0) == 8U;
    }
    if(_S886)
    {
        noiseCount_0 = int(2);
    }
    float positionScale_0;
    TextureNoise_NoiseSettings_0 _S888 = TextureNoise_NoiseSettings_x24init_0(params_2.Frequency_0, params_2.Octaves_0, params_2.Lacunarity_0, params_2.Gain_0, params_2.WarpStrength_0, params_2.RidgeOffset_0, params_2.Tileable_0, params_2.Direction_0, params_2.Anisotropy_0, params_2.KernelFrequency_0, params_2.Phase_0);
    bool _S889 = (params_2.Kind_0) == 7U;
    float3 position_5 = p_1 * 4.0f;
    float3 _S890 = s_diff_p_0 * 4.0f;
    float time_0 = params_2.Time_0 * 0.15000000596046448f;
    bool _S891 = (params_2.Kind_0) == 8U;
    float3 _S892 = float3(time_0, time_0 * 0.60000002384185791f, time_0 * 0.30000001192092896f);
    float _S893 = - time_0;
    float3 _S894 = float3(_S893 * 0.69999998807907104f, time_0 * 0.40000000596046448f, _S893 * 0.20000000298023224f);
    uint seed_18 = (params_2.Seed_0) ^ 2135587861U;
    uint seed_19 = (params_2.Seed_0) ^ 5369127U;
    float2 _S895 = (float2)0.0f;
    int sampleIndex_2 = int(0);
    float2 noiseValues_0 = _S885;
    float2 s_diff_noiseValues_0 = _S895;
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
        if(_S887)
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
                s_diff_position_2 = _S890;
            }
            seed_20 = params_2.Seed_0;
        }
        else
        {
            if(_S889)
            {
                bool _S896 = sampleIndex_2 == int(0);
                if(_S896)
                {
                    basis_12 = 0U;
                }
                else
                {
                    basis_12 = 1U;
                }
                if(_S896)
                {
                    position_6 = _S892;
                }
                else
                {
                    position_6 = _S894;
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
                uint _S897 = basis_12;
                uint _S898 = fractal_2;
                basis_12 = params_2.BasisType_0;
                fractal_2 = _S897;
                position_6 = position_7;
                seed_20 = _S898;
            }
            else
            {
                if(_S891)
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
                    uint _S899 = fractal_2;
                    fractal_2 = 0U;
                    seed_20 = _S899;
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
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S900 = { position_6, s_diff_position_2 };
        DiffPair_float_0 _S901 = s_fwd_TextureNoise_Noise_0(_S900, basis_12, fractal_2, seed_20, _S888, 0.0f, derivativeFootprint_2 * positionScale_0);
        noiseValues_0[sampleIndex_2] = _S901.primal_0;
        s_diff_noiseValues_0[sampleIndex_2] = _S901.differential_0;
        sampleIndex_2 = sampleIndex_2 + int(1);
    }
    float s_diff_value_4;
    switch(params_2.Kind_0)
    {
    case 11U:
        {
            DiffPair_vectorx3Cfloatx2C2x3E_0 _S902 = { dpuv_1.primal_0, dpuv_1.differential_0 };
            DiffPair_float_0 _S903 = s_fwd_ProceduralTexture_GeometricMask_0(params_2, _S902);
            positionScale_0 = _S903.primal_0;
            s_diff_value_4 = _S903.differential_0;
            break;
        }
    case 1U:
        {
            float _S904 = floor(params_2.RingCount_0 + 0.5f);
            DiffPair_float_0 _S905 = { (dpuv_1.primal_0.x * _S904 + noiseValues_0.x * params_2.Turbulence_0) * 2.0f * 3.14159274101257324f, (dpuv_1.differential_0.x * _S904 + s_diff_noiseValues_0.x * params_2.Turbulence_0) * 2.0f * 3.14159274101257324f };
            DiffPair_float_0 _S906 = NoiseSecantSinForward_0(_S905);
            DiffPair_float_0 _S907 = { 0.5f + 0.5f * _S906.primal_0, _S906.differential_0 * 0.5f };
            DiffPair_float_0 _S908 = { 0.60000002384185791f, 0.0f };
            DiffPair_float_0 _S909 = NoiseSecantPowForward_0(_S907, _S908);
            positionScale_0 = _S909.primal_0;
            s_diff_value_4 = _S909.differential_0;
            break;
        }
    case 2U:
        {
            DiffPair_vectorx3Cfloatx2C2x3E_0 _S910 = { dpuv_1.primal_0 - 0.5f, dpuv_1.differential_0 };
            DiffPair_float_0 _S911 = s_fwd_length_impl_0(_S910);
            DiffPair_float_0 _S912 = { _S911.primal_0 * params_2.RingCount_0 * 2.0f + noiseValues_0.x * params_2.Turbulence_0 * 0.5f, _S911.differential_0 * params_2.RingCount_0 * 2.0f + s_diff_noiseValues_0.x * params_2.Turbulence_0 * 0.5f };
            DiffPair_float_0 _S913 = _d_frac_0(_S912);
            DiffPair_float_0 _S914 = { 0.0f, 0.0f };
            DiffPair_float_0 _S915 = { 0.80000001192092896f, 0.0f };
            DiffPair_float_0 _S916 = { _S913.primal_0, _S913.differential_0 };
            DiffPair_float_0 _S917 = NoiseSecantSmoothForward_0(_S914, _S915, _S916);
            DiffPair_float_0 _S918 = { 0.85000002384185791f, 0.0f };
            DiffPair_float_0 _S919 = { 1.0f, 0.0f };
            DiffPair_float_0 _S920 = NoiseSecantSmoothForward_0(_S918, _S919, _S916);
            float _S921 = 1.0f - _S920.primal_0;
            float _S922 = _S917.differential_0 * _S921 + (0.0f - _S920.differential_0) * _S917.primal_0;
            positionScale_0 = _S917.primal_0 * _S921;
            s_diff_value_4 = _S922;
            break;
        }
    case 3U:
        {
            DiffPair_float_0 _S923 = { noiseValues_0.x * 0.60000002384185791f + noiseValues_0.y * 0.40000000596046448f, s_diff_noiseValues_0.x * 0.60000002384185791f + s_diff_noiseValues_0.y * 0.40000000596046448f };
            DiffPair_float_0 _S924 = NoiseSecantSaturateForward_0(_S923);
            if((_S924.primal_0) > 0.62000000476837158f)
            {
                positionScale_0 = 1.0f;
                s_diff_value_4 = 0.0f;
            }
            else
            {
                if((_S924.primal_0) < 0.30000001192092896f)
                {
                    positionScale_0 = 0.0f;
                    s_diff_value_4 = 0.0f;
                }
                else
                {
                    positionScale_0 = _S924.primal_0;
                    s_diff_value_4 = _S924.differential_0;
                }
            }
            break;
        }
    case 4U:
        {
            bool _S925 = (params_2.Tileable_0) != 0U;
            int period_17;
            if(_S925)
            {
                period_17 = NoiseSecantMax_0(int(1), int(floor(params_2.Frequency_0 + 0.5f)));
            }
            else
            {
                period_17 = int(0);
            }
            if(_S925)
            {
                positionScale_0 = float(period_17);
            }
            else
            {
                positionScale_0 = params_2.Frequency_0;
            }
            DiffPair_vectorx3Cfloatx2C3x3E_0 _S926 = { p_1 * positionScale_0, s_diff_p_0 * positionScale_0 };
            DiffPair_vectorx3Cfloatx2C2x3E_0 _S927 = s_fwd_TextureNoise_Worley_0(_S926, params_2.Seed_0, period_17);
            DiffPair_float_0 _S928 = { (_S927.primal_0.y - _S927.primal_0.x) * 3.0f, (_S927.differential_0.y - _S927.differential_0.x) * 3.0f };
            DiffPair_float_0 _S929 = NoiseSecantSaturateForward_0(_S928);
            positionScale_0 = _S929.primal_0;
            s_diff_value_4 = _S929.differential_0;
            break;
        }
    case 5U:
        {
            float2 _S930 = float2(int2(params_2.BricksX_0, params_2.BricksY_0));
            float2 brick_0 = dpuv_1.primal_0 * _S930;
            float2 _S931 = dpuv_1.differential_0 * _S930;
            float _S932 = brick_0.y;
            int row_0 = int(floor(_S932));
            float shifted_0 = brick_0.x + float(row_0 & int(1)) * 0.5f;
            DiffPair_float_0 _S933 = { shifted_0, _S931.x };
            DiffPair_float_0 _S934 = _d_frac_0(_S933);
            DiffPair_float_0 _S935 = { _S932, _S931.y };
            DiffPair_float_0 _S936 = _d_frac_0(_S935);
            DiffPair_float_0 _S937 = { _S934.primal_0, _S934.differential_0 };
            DiffPair_float_0 _S938 = { 1.0f - _S934.primal_0, 0.0f - _S934.differential_0 };
            DiffPair_float_0 _S939 = NoiseSecantMinForward_0(_S937, _S938);
            DiffPair_float_0 _S940 = { 0.0f, 0.0f };
            DiffPair_float_0 _S941 = { params_2.Mortar_0 * float(params_2.BricksX_0) * 0.5f, 0.0f };
            DiffPair_float_0 _S942 = { _S939.primal_0, _S939.differential_0 };
            DiffPair_float_0 _S943 = NoiseSecantSmoothForward_0(_S940, _S941, _S942);
            DiffPair_float_0 _S944 = { _S936.primal_0, _S936.differential_0 };
            DiffPair_float_0 _S945 = { 1.0f - _S936.primal_0, 0.0f - _S936.differential_0 };
            DiffPair_float_0 _S946 = NoiseSecantMinForward_0(_S944, _S945);
            DiffPair_float_0 _S947 = { params_2.Mortar_0 * float(params_2.BricksY_0) * 0.5f, 0.0f };
            DiffPair_float_0 _S948 = { _S946.primal_0, _S946.differential_0 };
            DiffPair_float_0 _S949 = NoiseSecantSmoothForward_0(_S940, _S947, _S948);
            DiffPair_float_0 _S950 = { _S943.primal_0, _S943.differential_0 };
            DiffPair_float_0 _S951 = { _S949.primal_0, _S949.differential_0 };
            DiffPair_float_0 _S952 = NoiseSecantMinForward_0(_S950, _S951);
            int _S953 = TextureNoise_Wrap_0(int(floor(shifted_0)), NoiseSecantMax_0(params_2.BricksX_0, int(1)));
            int _S954 = TextureNoise_Wrap_0(row_0, NoiseSecantMax_0(params_2.BricksY_0, int(1)));
            float _S955 = 0.60000002384185791f + 0.40000000596046448f * TextureNoise_Unit_0(TextureNoise_Hash3_0(int3(_S953, _S954, int(0)), params_2.Seed_0));
            float _S956 = _S952.primal_0 * _S955;
            float _S957 = 0.85000002384185791f + 0.15000000596046448f * noiseValues_0.x;
            float _S958 = _S952.differential_0 * _S955 * _S957 + s_diff_noiseValues_0.x * 0.15000000596046448f * _S956;
            positionScale_0 = _S956 * _S957;
            s_diff_value_4 = _S958;
            break;
        }
    case 6U:
        {
            float _S959 = float(params_2.BricksX_0);
            if(((int(floor(dpuv_1.primal_0.x * _S959)) + int(floor(dpuv_1.primal_0.y * _S959))) & int(1)) != int(0))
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
            DiffPair_float_0 _S960 = { noiseValues_0.x, s_diff_noiseValues_0.x };
            DiffPair_float_0 _S961 = { noiseValues_0.y, s_diff_noiseValues_0.y };
            DiffPair_float_0 _S962 = { params_2.Choppiness_0, 0.0f };
            DiffPair_float_0 _S963 = _d_lerp_1(_S960, _S961, _S962);
            if((params_2.Choppiness_0) < 0.0f)
            {
                _S886 = true;
            }
            else
            {
                _S886 = (params_2.Choppiness_0) > 1.0f;
            }
            DiffPair_float_0 _S964 = { _S963.primal_0, _S963.differential_0 };
            DiffPair_float_0 _S965 = NoiseSaturateRangeForward_0(_S964, _S886);
            positionScale_0 = _S965.primal_0;
            s_diff_value_4 = _S965.differential_0;
            break;
        }
    case 8U:
        {
            float _S966 = 1.0f - params_2.Coverage_0;
            float _S967 = params_2.CloudSoftness_0 * 0.5f;
            DiffPair_float_0 _S968 = { _S966 - _S967, 0.0f };
            DiffPair_float_0 _S969 = { _S966 + _S967, 0.0f };
            DiffPair_float_0 _S970 = { noiseValues_0.x * 0.64999997615814209f + (1.0f - noiseValues_0.y) * 0.34999999403953552f, s_diff_noiseValues_0.x * 0.64999997615814209f + (0.0f - s_diff_noiseValues_0.y) * 0.34999999403953552f };
            DiffPair_float_0 _S971 = NoiseSecantSmoothForward_0(_S968, _S969, _S970);
            positionScale_0 = _S971.primal_0;
            s_diff_value_4 = _S971.differential_0;
            break;
        }
    default:
        {
            float _S972 = s_diff_noiseValues_0.x;
            positionScale_0 = noiseValues_0.x;
            s_diff_value_4 = _S972;
            break;
        }
    }
    DiffPair_float_0 _S973 = { params_2.Contrast_0, 0.0f };
    DiffPair_float_0 _S974 = { params_2.Bias_0, 0.0f };
    DiffPair_float_0 _S975 = { (positionScale_0 - 0.5f) * params_2.Contrast_0 + 0.5f + params_2.Bias_0, s_diff_value_4 * params_2.Contrast_0 };
    DiffPair_float_0 _S976 = NoiseSaturateRangeForward_0(_S975, (0.5f * NoiseSecantAbsForward_0(_S973).primal_0 + NoiseSecantAbsForward_0(_S974).primal_0) > 0.5f);
    DiffPair_float_0 _S977 = { _S976.primal_0, _S976.differential_0 };
    return _S977;
}

float3 ProceduralTextureValueGradient_0(ProceduralTexture_Parameters_0 params_3, float2 uv_1, float2 footprint_4)
{
    bool _S978;
    if((params_3.Kind_0) == 0U)
    {
        if((params_3.BasisType_0) == 0U)
        {
            _S978 = true;
        }
        else
        {
            _S978 = (params_3.BasisType_0) == 1U;
        }
    }
    else
    {
        _S978 = false;
    }
    if(_S978)
    {
        if((params_3.Fractal_0) == 6U)
        {
            _S978 = true;
        }
        else
        {
            _S978 = (params_3.Fractal_0) == 0U;
        }
    }
    else
    {
        _S978 = false;
    }
    [branch]
    if(_S978)
    {
        float3 _S979 = LatticeTextureValueGradient_0(params_3, uv_1, footprint_4);
        return _S979;
    }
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
        bool _S980 = axis_0 == int(0);
        float2 direction_0;
        if(_S980)
        {
            direction_0 = float2(1.0f, 0.0f);
        }
        else
        {
            direction_0 = float2(0.0f, 1.0f);
        }
        float halfStep_0;
        if(_S980)
        {
            halfStep_0 = footprint_4.x;
        }
        else
        {
            halfStep_0 = footprint_4.y;
        }
        NoiseSecantHalfStep_0 = halfStep_0;
        DiffPair_vectorx3Cfloatx2C2x3E_0 _S981 = { uv_1, direction_0 };
        DiffPair_float_0 evaluated_0 = s_fwd_ProceduralTexture_Scalar_0(params_3, _S981, halfStep_0);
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
