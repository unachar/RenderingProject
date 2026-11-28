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
    int3 offset_2 = int3(int(1), int(0), int(0));
    int3 _S192 = _S189 + offset_2;
    float3 _S193 = local_1 - float3(offset_2);
    int3 offset_3 = int3(int(0), int(1), int(0));
    int3 _S194 = _S189 + offset_3;
    float3 _S195 = local_1 - float3(offset_3);
    int3 offset_4 = int3(int(1), int(1), int(0));
    int3 _S196 = _S189 + offset_4;
    float3 _S197 = local_1 - float3(offset_4);
    int3 offset_5 = int3(int(0), int(0), int(1));
    int3 _S198 = _S189 + offset_5;
    float3 _S199 = local_1 - float3(offset_5);
    int3 offset_6 = int3(int(1), int(0), int(1));
    int3 _S200 = _S189 + offset_6;
    float3 _S201 = local_1 - float3(offset_6);
    int3 offset_7 = int3(int(0), int(1), int(1));
    int3 _S202 = _S189 + offset_7;
    float3 _S203 = local_1 - float3(offset_7);
    int3 offset_8 = int3(int(1), int(1), int(1));
    int3 _S204 = _S189 + offset_8;
    float3 _S205 = local_1 - float3(offset_8);
    float2 _S206 = _S191.primal_0.xy;
    float2 _S207 = _S191.differential_0.xy;
    float _S208 = _S191.primal_0.z;
    float _S209 = _S191.differential_0.z;
    int3 _S210 = TextureNoise_WrapCell_0(_S189, period_4);
    DiffPair_float_0 _S211 = s_fwd_TextureNoise_LatticeCorner_0(basis_6, TextureNoise_Hash3_0(_S210, seed_3), _S190);
    int3 _S212 = TextureNoise_WrapCell_0(_S192, period_4);
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S213 = { _S193, dpp_4.differential_0 };
    DiffPair_float_0 _S214 = s_fwd_TextureNoise_LatticeCorner_0(basis_6, TextureNoise_Hash3_0(_S212, seed_3), _S213);
    int3 _S215 = TextureNoise_WrapCell_0(_S194, period_4);
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S216 = { _S195, dpp_4.differential_0 };
    DiffPair_float_0 _S217 = s_fwd_TextureNoise_LatticeCorner_0(basis_6, TextureNoise_Hash3_0(_S215, seed_3), _S216);
    int3 _S218 = TextureNoise_WrapCell_0(_S196, period_4);
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S219 = { _S197, dpp_4.differential_0 };
    DiffPair_float_0 _S220 = s_fwd_TextureNoise_LatticeCorner_0(basis_6, TextureNoise_Hash3_0(_S218, seed_3), _S219);
    int3 _S221 = TextureNoise_WrapCell_0(_S198, period_4);
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S222 = { _S199, dpp_4.differential_0 };
    DiffPair_float_0 _S223 = s_fwd_TextureNoise_LatticeCorner_0(basis_6, TextureNoise_Hash3_0(_S221, seed_3), _S222);
    int3 _S224 = TextureNoise_WrapCell_0(_S200, period_4);
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S225 = { _S201, dpp_4.differential_0 };
    DiffPair_float_0 _S226 = s_fwd_TextureNoise_LatticeCorner_0(basis_6, TextureNoise_Hash3_0(_S224, seed_3), _S225);
    int3 _S227 = TextureNoise_WrapCell_0(_S202, period_4);
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S228 = { _S203, dpp_4.differential_0 };
    DiffPair_float_0 _S229 = s_fwd_TextureNoise_LatticeCorner_0(basis_6, TextureNoise_Hash3_0(_S227, seed_3), _S228);
    int3 _S230 = TextureNoise_WrapCell_0(_S204, period_4);
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S231 = { _S205, dpp_4.differential_0 };
    DiffPair_float_0 _S232 = s_fwd_TextureNoise_LatticeCorner_0(basis_6, TextureNoise_Hash3_0(_S230, seed_3), _S231);
    DiffPair_vectorx3Cfloatx2C4x3E_0 _S233 = { float4(_S211.primal_0, _S214.primal_0, _S217.primal_0, _S220.primal_0), float4(_S211.differential_0, _S214.differential_0, _S217.differential_0, _S220.differential_0) };
    DiffPair_vectorx3Cfloatx2C2x3E_0 _S234 = { _S206, _S207 };
    DiffPair_float_0 _S235 = s_fwd_TextureNoise_LatticeBilinear_0(_S233, _S234);
    DiffPair_vectorx3Cfloatx2C4x3E_0 _S236 = { float4(_S223.primal_0, _S226.primal_0, _S229.primal_0, _S232.primal_0), float4(_S223.differential_0, _S226.differential_0, _S229.differential_0, _S232.differential_0) };
    DiffPair_float_0 _S237 = s_fwd_TextureNoise_LatticeBilinear_0(_S236, _S234);
    DiffPair_float_0 _S238 = { _S235.primal_0, _S235.differential_0 };
    DiffPair_float_0 _S239 = { _S237.primal_0, _S237.differential_0 };
    DiffPair_float_0 _S240 = { _S208, _S209 };
    DiffPair_float_0 _S241 = _d_lerp_1(_S238, _S239, _S240);
    DiffPair_float_0 _S242 = { _S241.primal_0, _S241.differential_0 };
    return _S242;
}

DiffPair_float_0 s_fwd_TextureNoise_LatticeBasisNoise_0(uint basis_7, DiffPair_vectorx3Cfloatx2C3x3E_0 dpp_5, uint seed_4, int period_5)
{
    bool _S243 = basis_7 == 2U;
    bool _S244;
    if(_S243)
    {
        _S244 = true;
    }
    else
    {
        _S244 = basis_7 == 3U;
    }
    float value_11;
    float s_diff_value_0;
    if(_S244)
    {
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S245 = { dpp_5.primal_0, dpp_5.differential_0 };
        DiffPair_vectorx3Cfloatx2C2x3E_0 _S246 = s_fwd_TextureNoise_Worley_0(_S245, seed_4, period_5);
        if(_S243)
        {
            DiffPair_float_0 _S247 = { _S246.primal_0.x * 1.20000004768371582f, _S246.differential_0.x * 1.20000004768371582f };
            DiffPair_float_0 _S248 = NoiseSecantSaturateForward_0(_S247);
            value_11 = _S248.primal_0;
            s_diff_value_0 = _S248.differential_0;
        }
        else
        {
            DiffPair_float_0 _S249 = { (_S246.primal_0.y - _S246.primal_0.x) * 2.0f, (_S246.differential_0.y - _S246.differential_0.x) * 2.0f };
            DiffPair_float_0 _S250 = NoiseSecantSaturateForward_0(_S249);
            value_11 = _S250.primal_0;
            s_diff_value_0 = _S250.differential_0;
        }
        DiffPair_float_0 _S251 = { value_11 * 2.0f - 1.0f, s_diff_value_0 * 2.0f };
        return _S251;
    }
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S252 = { dpp_5.primal_0, dpp_5.differential_0 };
    DiffPair_float_0 _S253 = s_fwd_TextureNoise_InterpolateLatticeNoise_0(basis_7, _S252, seed_4, period_5);
    if(basis_7 == 1U)
    {
        value_11 = _S253.primal_0;
        s_diff_value_0 = _S253.differential_0;
    }
    else
    {
        DiffPair_float_0 _S254 = { _S253.primal_0 * 0.94999998807907104f, _S253.differential_0 * 0.94999998807907104f };
        DiffPair_float_0 _S255 = { -1.0f, 0.0f };
        DiffPair_float_0 _S256 = { 1.0f, 0.0f };
        DiffPair_float_0 _S257 = NoiseSecantClampForward_0(_S254, _S255, _S256);
        value_11 = _S257.primal_0;
        s_diff_value_0 = _S257.differential_0;
    }
    DiffPair_float_0 _S258 = { value_11, s_diff_value_0 };
    return _S258;
}

DiffPair_float_0 s_fwd_TextureNoise_ValueNoise_0(DiffPair_float_0 dpx_9, DiffPair_float_0 dpy_4, DiffPair_float_0 dpz_1, uint seed_5, int period_6)
{
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S259 = { float3(dpx_9.primal_0, dpy_4.primal_0, dpz_1.primal_0), float3(dpx_9.differential_0, dpy_4.differential_0, dpz_1.differential_0) };
    DiffPair_float_0 _S260 = s_fwd_TextureNoise_LatticeBasisNoise_0(1U, _S259, seed_5, period_6);
    DiffPair_float_0 _S261 = { _S260.primal_0, _S260.differential_0 };
    return _S261;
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
    bool _S262 = a_5 >= b_5;
    bool _S263;
    if(_S262)
    {
        _S263 = a_5 >= c_0;
    }
    else
    {
        _S263 = false;
    }
    int _S264;
    if(_S263)
    {
        _S264 = int(1);
    }
    else
    {
        _S264 = int(0);
    }
    bool _S265 = b_5 > a_5;
    if(_S265)
    {
        _S263 = b_5 >= c_0;
    }
    else
    {
        _S263 = false;
    }
    int _S266;
    if(_S263)
    {
        _S266 = int(1);
    }
    else
    {
        _S266 = int(0);
    }
    bool _S267 = c_0 > a_5;
    if(_S267)
    {
        _S263 = c_0 > b_5;
    }
    else
    {
        _S263 = false;
    }
    int _S268;
    if(_S263)
    {
        _S268 = int(1);
    }
    else
    {
        _S268 = int(0);
    }
    if(_S262)
    {
        _S263 = true;
    }
    else
    {
        _S263 = a_5 >= c_0;
    }
    int _S269;
    if(_S263)
    {
        _S269 = int(1);
    }
    else
    {
        _S269 = int(0);
    }
    if(_S265)
    {
        _S263 = true;
    }
    else
    {
        _S263 = b_5 >= c_0;
    }
    int _S270;
    if(_S263)
    {
        _S270 = int(1);
    }
    else
    {
        _S270 = int(0);
    }
    if(_S267)
    {
        _S263 = true;
    }
    else
    {
        _S263 = c_0 > b_5;
    }
    int _S271;
    if(_S263)
    {
        _S271 = int(1);
    }
    else
    {
        _S271 = int(0);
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
        bool _S272 = corner_0 == int(0);
        int dx_0;
        if(_S272)
        {
            dx_0 = int(0);
        }
        else
        {
            if(corner_0 == int(1))
            {
                dx_0 = _S264;
            }
            else
            {
                if(corner_0 == int(2))
                {
                    dx_0 = _S269;
                }
                else
                {
                    dx_0 = int(1);
                }
            }
        }
        int dy_0;
        if(_S272)
        {
            dy_0 = int(0);
        }
        else
        {
            if(corner_0 == int(1))
            {
                dy_0 = _S266;
            }
            else
            {
                if(corner_0 == int(2))
                {
                    dy_0 = _S270;
                }
                else
                {
                    dy_0 = int(1);
                }
            }
        }
        int dz_0;
        if(_S272)
        {
            dz_0 = int(0);
        }
        else
        {
            if(corner_0 == int(1))
            {
                dz_0 = _S268;
            }
            else
            {
                if(corner_0 == int(2))
                {
                    dz_0 = _S271;
                }
                else
                {
                    dz_0 = int(1);
                }
            }
        }
        float _S273 = float(corner_0);
        float px_0 = a_5 - float(dx_0) + _S273 / 6.0f;
        float py_0 = b_5 - float(dy_0) + _S273 / 6.0f;
        float pz_0 = c_0 - float(dz_0) + _S273 / 6.0f;
        float _S274 = dpx_10.differential_0 * px_0;
        float _S275 = dpy_5.differential_0 * py_0;
        float _S276 = dpz_2.differential_0 * pz_0;
        DiffPair_float_0 _S277 = { 0.0f, 0.0f };
        DiffPair_float_0 _S278 = { 0.60000002384185791f - px_0 * px_0 - py_0 * py_0 - pz_0 * pz_0, 0.0f - (_S274 + _S274) - (_S275 + _S275) - (_S276 + _S276) };
        DiffPair_float_0 _S279 = NoiseSecantMaxForward_0(_S277, _S278);
        float _S280 = _S279.primal_0;
        float _S281 = _S280 * _S280;
        float _S282 = _S279.differential_0 * _S279.primal_0;
        float _S283 = _S281 * _S279.primal_0;
        float _S284 = _S283 * _S279.primal_0;
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S285 = { float3(px_0, py_0, pz_0), float3(dpx_10.differential_0, dpy_5.differential_0, dpz_2.differential_0) };
        DiffPair_float_0 _S286 = s_fwd_TextureNoise_GradientDot_0(TextureNoise_HashXYZ_0(i_0 + dx_0, j_0 + dy_0, k_0 + dz_0, seed_6), _S285);
        float sum_3 = sum_2 + _S284 * _S286.primal_0;
        float s_diff_sum_1 = s_diff_sum_0 + ((((_S282 + _S282) * _S279.primal_0 + _S279.differential_0 * _S281) * _S279.primal_0 + _S279.differential_0 * _S283) * _S286.primal_0 + _S286.differential_0 * _S284);
        corner_0 = corner_0 + int(1);
        sum_2 = sum_3;
        s_diff_sum_0 = s_diff_sum_1;
    }
    DiffPair_float_0 _S287 = { 32.0f * sum_2, s_diff_sum_0 * 32.0f };
    DiffPair_float_0 _S288 = { -1.0f, 0.0f };
    DiffPair_float_0 _S289 = { 1.0f, 0.0f };
    DiffPair_float_0 _S290 = NoiseSecantClampForward_0(_S287, _S288, _S289);
    DiffPair_float_0 _S291 = { _S290.primal_0, _S290.differential_0 };
    return _S291;
}

DiffPair_float_0 s_fwd_TextureNoise_Fade_0(DiffPair_float_0 dpt_0)
{
    float _S292 = dpt_0.primal_0;
    float _S293 = _S292 * _S292;
    float _S294 = dpt_0.differential_0 * dpt_0.primal_0;
    float _S295 = _S293 * dpt_0.primal_0;
    float _S296 = dpt_0.primal_0 * 6.0f - 15.0f;
    float _S297 = dpt_0.primal_0 * _S296 + 10.0f;
    DiffPair_float_0 _S298 = { _S295 * _S297, ((_S294 + _S294) * dpt_0.primal_0 + dpt_0.differential_0 * _S293) * _S297 + (dpt_0.differential_0 * _S296 + dpt_0.differential_0 * 6.0f * dpt_0.primal_0) * _S295 };
    return _S298;
}

DiffPair_float_0 s_fwd_TextureNoise_Simplex_0(DiffPair_float_0 dpx_11, DiffPair_float_0 dpy_6, DiffPair_float_0 dpz_3, uint seed_7, int period_7)
{
    if(period_7 <= int(0))
    {
        DiffPair_float_0 _S299 = { dpx_11.primal_0, dpx_11.differential_0 };
        DiffPair_float_0 _S300 = { dpy_6.primal_0, dpy_6.differential_0 };
        DiffPair_float_0 _S301 = { dpz_3.primal_0, dpz_3.differential_0 };
        DiffPair_float_0 _S302 = s_fwd_TextureNoise_SimplexRaw_0(_S299, _S300, _S301, seed_7);
        DiffPair_float_0 _S303 = { _S302.primal_0, _S302.differential_0 };
        return _S303;
    }
    float _S304 = float(period_7);
    float px_1 = dpx_11.primal_0 - floor(dpx_11.primal_0 / _S304) * _S304;
    float py_1 = dpy_6.primal_0 - floor(dpy_6.primal_0 / _S304) * _S304;
    float pz_1 = dpz_3.primal_0 - floor(dpz_3.primal_0 / _S304) * _S304;
    DiffPair_float_0 _S305 = { px_1 / _S304, dpx_11.differential_0 / _S304 };
    DiffPair_float_0 _S306 = s_fwd_TextureNoise_Fade_0(_S305);
    DiffPair_float_0 _S307 = { py_1 / _S304, dpy_6.differential_0 / _S304 };
    DiffPair_float_0 _S308 = s_fwd_TextureNoise_Fade_0(_S307);
    DiffPair_float_0 _S309 = { pz_1 / _S304, dpz_3.differential_0 / _S304 };
    DiffPair_float_0 _S310 = s_fwd_TextureNoise_Fade_0(_S309);
    float _S311 = 1.0f - _S306.primal_0;
    float _S312 = 0.0f - _S306.differential_0;
    float _S313 = 1.0f - _S308.primal_0;
    float _S314 = 0.0f - _S308.differential_0;
    float _S315 = 1.0f - _S310.primal_0;
    float _S316 = 0.0f - _S310.differential_0;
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
        float _S317 = pz_1 - float(dz_1 * period_7);
        bool _S318 = dz_1 == int(0);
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
            float _S319 = py_1 - float(dy_1 * period_7);
            bool _S320 = dy_1 == int(0);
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
                DiffPair_float_0 _S321 = { px_1 - float(dx_1 * period_7), dpx_11.differential_0 };
                DiffPair_float_0 _S322 = { _S319, dpy_6.differential_0 };
                DiffPair_float_0 _S323 = { _S317, dpz_3.differential_0 };
                DiffPair_float_0 _S324 = s_fwd_TextureNoise_SimplexRaw_0(_S321, _S322, _S323, seed_7);
                float _S325;
                float _S326;
                if(dx_1 == int(0))
                {
                    _S325 = _S311;
                    _S326 = _S312;
                }
                else
                {
                    _S325 = _S306.primal_0;
                    _S326 = _S306.differential_0;
                }
                float _S327 = _S324.primal_0 * _S325;
                float _S328 = _S324.differential_0 * _S325 + _S326 * _S324.primal_0;
                float _S329;
                float _S330;
                if(_S320)
                {
                    _S329 = _S313;
                    _S330 = _S314;
                }
                else
                {
                    _S329 = _S308.primal_0;
                    _S330 = _S308.differential_0;
                }
                float _S331 = _S327 * _S329;
                float _S332 = _S328 * _S329 + _S330 * _S327;
                float _S333;
                float _S334;
                if(_S318)
                {
                    _S333 = _S315;
                    _S334 = _S316;
                }
                else
                {
                    _S333 = _S310.primal_0;
                    _S334 = _S310.differential_0;
                }
                float sum_6 = sum_5 + _S331 * _S333;
                float s_diff_sum_4 = s_diff_sum_3 + (_S332 * _S333 + _S334 * _S331);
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
    DiffPair_float_0 _S335 = { sum_4, s_diff_sum_2 };
    return _S335;
}

DiffPair_float_0 s_fwd_TextureNoise_VoronoiCell_0(DiffPair_float_0 dpx_12, DiffPair_float_0 dpy_7, DiffPair_float_0 dpz_4, uint seed_8, int period_8)
{
    int ix_0 = int(floor(dpx_12.primal_0));
    int iy_0 = int(floor(dpy_7.primal_0));
    int iz_0 = int(floor(dpz_4.primal_0));
    float localX_0 = dpx_12.primal_0 - float(ix_0);
    float localY_0 = dpy_7.primal_0 - float(iy_0);
    float localZ_0 = dpz_4.primal_0 - float(iz_0);
    int _S336 = TextureNoise_Wrap_0(ix_0, period_8);
    int _S337 = TextureNoise_Wrap_0(iy_0, period_8);
    int _S338 = TextureNoise_Wrap_0(iz_0, period_8);
    uint nearestHash_0 = TextureNoise_HashXYZ_0(_S336, _S337, _S338, seed_8);
    float centerX_0 = TextureNoise_Unit_0(nearestHash_0) - localX_0;
    float s_diff_centerX_0 = 0.0f - dpx_12.differential_0;
    float centerY_0 = TextureNoise_Unit_0(TextureNoise_Hash_0(nearestHash_0 ^ 1757159915U)) - localY_0;
    float s_diff_centerY_0 = 0.0f - dpy_7.differential_0;
    float centerZ_0 = TextureNoise_Unit_0(TextureNoise_Hash_0(nearestHash_0 ^ 48610963U)) - localZ_0;
    float s_diff_centerZ_0 = 0.0f - dpz_4.differential_0;
    float _S339 = s_diff_centerX_0 * centerX_0;
    float _S340 = s_diff_centerY_0 * centerY_0;
    float _S341 = s_diff_centerZ_0 * centerZ_0;
    float _S342 = _S339 + _S339 + (_S340 + _S340) + (_S341 + _S341);
    float nearest_0 = centerX_0 * centerX_0 + centerY_0 * centerY_0 + centerZ_0 * centerZ_0;
    float s_diff_nearest_0 = _S342;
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
        float _S343 = float(dz_2) - localZ_0;
        int _S344 = dz_2 + int(1);
        DiffPair_float_0 _S345 = { _S343, s_diff_centerZ_0 };
        DiffPair_float_0 _S346 = { localZ_0 - float(_S344), dpz_4.differential_0 };
        DiffPair_float_0 _S347 = NoiseSecantMaxForward_0(_S345, _S346);
        DiffPair_float_0 _S348 = { 0.0f, 0.0f };
        DiffPair_float_0 _S349 = { _S347.primal_0, _S347.differential_0 };
        float _S350 = NoiseSecantMaxForward_0(_S348, _S349).primal_0;
        float distanceZ_0 = _S350 * _S350;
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
            dz_2 = _S344;
            continue;
        }
        int wrappedZ_0 = TextureNoise_Wrap_0(iz_0 + dz_2, period_8);
        uint _S351 = TextureNoise_Hash_0((uint(wrappedZ_0) * 3407524639U) ^ seed_8);
        int _S352 = (dz_2 + int(2)) * int(25);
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
            float _S353 = float(dy_2) - localY_0;
            int _S354 = dy_2 + int(1);
            DiffPair_float_0 _S355 = { _S353, s_diff_centerY_0 };
            DiffPair_float_0 _S356 = { localY_0 - float(_S354), dpy_7.differential_0 };
            DiffPair_float_0 _S357 = NoiseSecantMaxForward_0(_S355, _S356);
            DiffPair_float_0 _S358 = { _S357.primal_0, _S357.differential_0 };
            float _S359 = NoiseSecantMaxForward_0(_S348, _S358).primal_0;
            float distanceYZ_0 = _S359 * _S359 + distanceZ_0;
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
                dy_2 = _S354;
                continue;
            }
            int wrappedY_0 = TextureNoise_Wrap_0(iy_0 + dy_2, period_8);
            uint _S360 = TextureNoise_Hash_0((uint(wrappedY_0) * 3625334849U) ^ _S351);
            int _S361 = _S352 + (dy_2 + int(2)) * int(5);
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
                float _S362 = float(dx_2) - localX_0;
                int _S363 = dx_2 + int(1);
                DiffPair_float_0 _S364 = { _S362, s_diff_centerX_0 };
                DiffPair_float_0 _S365 = { localX_0 - float(_S363), dpx_12.differential_0 };
                DiffPair_float_0 _S366 = NoiseSecantMaxForward_0(_S364, _S365);
                DiffPair_float_0 _S367 = { _S366.primal_0, _S366.differential_0 };
                float _S368 = NoiseSecantMaxForward_0(_S348, _S367).primal_0;
                if((_S368 * _S368 + distanceYZ_0) > (nearest_1 + 9.99999997475242708e-07f))
                {
                    dx_2 = _S363;
                    continue;
                }
                int _S369 = TextureNoise_Wrap_0(ix_0 + dx_2, period_8);
                uint h_6 = TextureNoise_Hash_0((uint(_S369) * 2376512323U) ^ _S360);
                float a_6 = _S362 + TextureNoise_Unit_0(h_6);
                float b_6 = _S353 + TextureNoise_Unit_0(TextureNoise_Hash_0(h_6 ^ 1757159915U));
                float c_1 = _S343 + TextureNoise_Unit_0(TextureNoise_Hash_0(h_6 ^ 48610963U));
                float _S370 = s_diff_centerX_0 * a_6;
                float _S371 = s_diff_centerY_0 * b_6;
                float _S372 = s_diff_centerZ_0 * c_1;
                float d_0 = a_6 * a_6 + b_6 * b_6 + c_1 * c_1;
                float s_diff_d_0 = _S370 + _S370 + (_S371 + _S371) + (_S372 + _S372);
                int order_0 = _S361 + dx_2 + int(2);
                bool _S373;
                if(d_0 < nearest_1)
                {
                    _S373 = true;
                }
                else
                {
                    if(d_0 == nearest_1)
                    {
                        _S373 = order_0 < nearestOrder_1;
                    }
                    else
                    {
                        _S373 = false;
                    }
                }
                float nearest_3;
                float s_diff_nearest_3;
                int nearestOrder_3;
                uint nearestHash_4;
                if(_S373)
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
                dx_2 = _S363;
            }
            nearest_2 = nearest_1;
            s_diff_nearest_2 = s_diff_nearest_1;
            nearestOrder_2 = nearestOrder_1;
            nearestHash_3 = nearestHash_2;
            dy_2 = _S354;
        }
        nearest_1 = nearest_2;
        s_diff_nearest_1 = s_diff_nearest_2;
        nearestOrder_1 = nearestOrder_2;
        nearestHash_2 = nearestHash_3;
        nearest_0 = nearest_1;
        s_diff_nearest_0 = s_diff_nearest_1;
        nearestOrder_0 = nearestOrder_1;
        nearestHash_1 = nearestHash_2;
        dz_2 = _S344;
    }
    DiffPair_float_0 _S374 = { TextureNoise_Unit_0(TextureNoise_Hash_0(nearestHash_1 ^ 3039394381U)) * 2.0f - 1.0f, 0.0f };
    return _S374;
}

DiffPair_float_0 s_fwd_TextureNoise_CompactWavelet_0(DiffPair_float_0 dpr2_0)
{
    DiffPair_float_0 _S375 = { 0.0f, 0.0f };
    DiffPair_float_0 _S376 = { 1.0f - dpr2_0.primal_0, 0.0f - dpr2_0.differential_0 };
    DiffPair_float_0 _S377 = NoiseSecantMaxForward_0(_S375, _S376);
    float _S378 = _S377.primal_0;
    float _S379 = _S378 * _S378;
    float _S380 = _S377.differential_0 * _S377.primal_0;
    float _S381 = _S379 * _S377.primal_0;
    float _S382 = 1.0f - 3.66666674613952637f * dpr2_0.primal_0;
    DiffPair_float_0 _S383 = { _S381 * _S382, ((_S380 + _S380) * _S377.primal_0 + _S377.differential_0 * _S379) * _S382 + (0.0f - dpr2_0.differential_0 * 3.66666674613952637f) * _S381 };
    return _S383;
}

DiffPair_float_0 s_fwd_TextureNoise_KernelNoise_0(uint basis_8, DiffPair_float_0 dpx_13, DiffPair_float_0 dpy_8, DiffPair_float_0 dpz_5, uint seed_9, int period_9, DiffPair_float_0 dpdirection_0, DiffPair_float_0 dpanisotropy_0, DiffPair_float_0 dpkernelFrequency_0, DiffPair_float_0 dpphase_0)
{
    int ix_1 = int(floor(dpx_13.primal_0));
    int iy_1 = int(floor(dpy_8.primal_0));
    int iz_1 = int(floor(dpz_5.primal_0));
    float _S384 = dpx_13.primal_0 - float(ix_1);
    float _S385 = dpy_8.primal_0 - float(iy_1);
    float _S386 = dpz_5.primal_0 - float(iz_1);
    DiffPair_float_0 _S387 = { dpanisotropy_0.primal_0, dpanisotropy_0.differential_0 };
    DiffPair_float_0 _S388 = { 1.0f, 0.0f };
    DiffPair_float_0 _S389 = { 8.0f, 0.0f };
    DiffPair_float_0 _S390 = NoiseSecantClampForward_0(_S387, _S388, _S389);
    DiffPair_float_0 _S391 = { dpkernelFrequency_0.primal_0, dpkernelFrequency_0.differential_0 };
    DiffPair_float_0 _S392 = { 0.25f, 0.0f };
    DiffPair_float_0 _S393 = NoiseSecantClampForward_0(_S391, _S392, _S389);
    bool _S394 = basis_8 == 13U;
    bool _S395 = basis_8 == 9U;
    bool _S396 = basis_8 == 12U;
    bool _S397 = basis_8 == 18U;
    bool _S398 = basis_8 == 17U;
    float _S399 = 6.28318548202514648f * _S393.primal_0;
    float _S400 = _S393.differential_0 * 6.28318548202514648f;
    bool _S401 = basis_8 == 14U;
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
        int _S402 = iz_1 + dz_3;
        float _S403 = _S386 - float(dz_3);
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
            int _S404 = iy_1 + dy_3;
            float _S405 = _S385 - float(dy_3);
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
                int _S406 = TextureNoise_Wrap_0(ix_1 + dx_3, period_9);
                int _S407 = TextureNoise_Wrap_0(_S404, period_9);
                int _S408 = TextureNoise_Wrap_0(_S402, period_9);
                uint _S409 = TextureNoise_HashXYZ_0(_S406, _S407, _S408, seed_9);
                float _S410 = _S384 - float(dx_3);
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
                    uint h_7 = TextureNoise_Hash_0(_S409 + uint(impulse_0) * 2654435769U);
                    float a_7 = _S410 - TextureNoise_Unit_0(h_7);
                    float b_7 = _S405 - TextureNoise_Unit_0(TextureNoise_Hash_0(h_7 ^ 1757159915U));
                    float c_2 = _S403 - TextureNoise_Unit_0(TextureNoise_Hash_0(h_7 ^ 48610963U));
                    float _S411 = dpx_13.differential_0 * a_7;
                    float _S412 = dpy_8.differential_0 * b_7;
                    float _S413 = c_2 * c_2;
                    float _S414 = dpz_5.differential_0 * c_2;
                    float _S415 = _S414 + _S414;
                    float r2_0 = a_7 * a_7 + b_7 * b_7 + _S413;
                    float s_diff_r2_0 = _S411 + _S411 + (_S412 + _S412) + _S415;
                    if(r2_0 >= 1.0f)
                    {
                        impulse_0 = impulse_0 + int(1);
                        continue;
                    }
                    float t_3 = 1.0f - r2_0;
                    float s_diff_t_0 = 0.0f - s_diff_r2_0;
                    float weight_0 = TextureNoise_Unit_0(TextureNoise_Hash_0(h_7 ^ 3039394381U)) * 2.0f - 1.0f;
                    if(_S395)
                    {
                        DiffPair_float_0 _S416 = { r2_0, s_diff_r2_0 };
                        DiffPair_float_0 _S417 = s_fwd_TextureNoise_CompactWavelet_0(_S416);
                        float s_diff_real_3 = s_diff_real_2 + _S417.differential_0 * weight_0;
                        real_2 = real_2 + weight_0 * _S417.primal_0;
                        s_diff_real_2 = s_diff_real_3;
                        impulse_0 = impulse_0 + int(1);
                        continue;
                    }
                    if(_S396)
                    {
                        float _S418 = weight_0 * t_3;
                        float _S419 = _S418 * t_3;
                        float s_diff_real_4 = s_diff_real_2 + ((s_diff_t_0 * weight_0 * t_3 + s_diff_t_0 * _S418) * t_3 + s_diff_t_0 * _S419);
                        real_2 = real_2 + _S419 * t_3;
                        s_diff_real_2 = s_diff_real_4;
                        impulse_0 = impulse_0 + int(1);
                        continue;
                    }
                    if(_S394)
                    {
                        float radius_0 = 0.20000000298023224f + 0.34999999403953552f * TextureNoise_Unit_0(TextureNoise_Hash_0(h_7 ^ 458671337U));
                        DiffPair_float_0 _S420 = { r2_0, s_diff_r2_0 };
                        DiffPair_float_0 _S421 = NoiseSecantSqrtForward_0(_S420);
                        DiffPair_float_0 _S422 = { radius_0 * 0.60000002384185791f, 0.0f };
                        DiffPair_float_0 _S423 = { radius_0, 0.0f };
                        DiffPair_float_0 _S424 = { _S421.primal_0, _S421.differential_0 };
                        DiffPair_float_0 _S425 = NoiseSecantSmoothForward_0(_S422, _S423, _S424);
                        DiffPair_float_0 _S426 = { spots_2, s_diff_spots_2 };
                        DiffPair_float_0 _S427 = { 1.0f - _S425.primal_0, 0.0f - _S425.differential_0 };
                        DiffPair_float_0 _S428 = NoiseSecantMaxForward_0(_S426, _S427);
                        spots_2 = _S428.primal_0;
                        s_diff_spots_2 = _S428.differential_0;
                        impulse_0 = impulse_0 + int(1);
                        continue;
                    }
                    bool directed_0;
                    if(_S397)
                    {
                        directed_0 = true;
                    }
                    else
                    {
                        directed_0 = _S398;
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
                    DiffPair_float_0 _S429 = { angle_0, s_diff_angle_0 };
                    DiffPair_float_0 _S430 = NoiseSecantCosForward_0(_S429);
                    DiffPair_float_0 _S431 = NoiseSecantSinForward_0(_S429);
                    float along_0 = a_7 * _S430.primal_0 + b_7 * _S431.primal_0;
                    float s_diff_along_0 = dpx_13.differential_0 * _S430.primal_0 + _S430.differential_0 * a_7 + (dpy_8.differential_0 * _S431.primal_0 + _S431.differential_0 * b_7);
                    float _S432 = - a_7;
                    float across_0 = _S432 * _S431.primal_0 + b_7 * _S430.primal_0;
                    float _S433 = along_0 * along_0;
                    float _S434 = s_diff_along_0 * along_0;
                    float _S435 = _S434 + _S434;
                    float _S436 = across_0 * across_0;
                    float _S437 = (- dpx_13.differential_0 * _S431.primal_0 + _S431.differential_0 * _S432 + (dpy_8.differential_0 * _S430.primal_0 + _S430.differential_0 * b_7)) * across_0;
                    float _S438 = _S437 + _S437;
                    float _S439;
                    float _S440;
                    if(directed_0)
                    {
                        _S439 = _S390.primal_0;
                        _S440 = _S390.differential_0;
                    }
                    else
                    {
                        _S439 = 1.0f;
                        _S440 = 0.0f;
                    }
                    DiffPair_float_0 _S441 = { -4.0f * (_S433 + _S436 * _S439 + _S413), (_S435 + (_S438 * _S439 + _S440 * _S436) + _S415) * -4.0f };
                    DiffPair_float_0 _S442 = _d_exp_0(_S441);
                    float _S443 = _S442.primal_0 * t_3;
                    float envelope_0 = _S443 * t_3;
                    float s_diff_envelope_0 = (_S442.differential_0 * t_3 + s_diff_t_0 * _S442.primal_0) * t_3 + s_diff_t_0 * _S443;
                    float _S444 = _S400 * along_0 + s_diff_along_0 * _S399 + dpphase_0.differential_0;
                    float theta_0 = _S399 * along_0 + dpphase_0.primal_0 + 6.28318548202514648f * TextureNoise_Unit_0(TextureNoise_Hash_0(h_7 ^ 2524612763U));
                    float real_3;
                    float s_diff_real_5;
                    float imaginary_3;
                    float s_diff_imaginary_3;
                    if(_S401)
                    {
                        DiffPair_float_0 _S445 = { theta_0, _S444 };
                        DiffPair_float_0 _S446 = NoiseSecantCosForward_0(_S445);
                        DiffPair_float_0 _S447 = { theta_0 * 1.9299999475479126f + float(h_7 % 17U), _S444 * 1.9299999475479126f };
                        DiffPair_float_0 _S448 = NoiseSecantCosForward_0(_S447);
                        float _S449 = _S446.primal_0 + 0.5f * _S448.primal_0;
                        float s_diff_real_6 = s_diff_real_2 + (s_diff_envelope_0 * _S449 + (_S446.differential_0 + _S448.differential_0 * 0.5f) * envelope_0);
                        real_3 = real_2 + envelope_0 * _S449;
                        s_diff_real_5 = s_diff_real_6;
                        imaginary_3 = imaginary_2;
                        s_diff_imaginary_3 = s_diff_imaginary_2;
                    }
                    else
                    {
                        DiffPair_float_0 _S450 = { theta_0, _S444 };
                        DiffPair_float_0 _S451 = NoiseSecantCosForward_0(_S450);
                        float s_diff_real_7 = s_diff_real_2 + (s_diff_envelope_0 * _S451.primal_0 + _S451.differential_0 * envelope_0);
                        DiffPair_float_0 _S452 = NoiseSecantSinForward_0(_S450);
                        float imaginary_4 = imaginary_2 + envelope_0 * _S452.primal_0;
                        float s_diff_imaginary_4 = s_diff_imaginary_2 + (s_diff_envelope_0 * _S452.primal_0 + _S452.differential_0 * envelope_0);
                        real_3 = real_2 + envelope_0 * _S451.primal_0;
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
    if(_S394)
    {
        DiffPair_float_0 _S453 = { spots_0 * 2.0f - 1.0f, s_diff_spots_0 * 2.0f };
        return _S453;
    }
    if(_S398)
    {
        float _S454 = s_diff_real_0 * real_0;
        float _S455 = s_diff_imaginary_0 * imaginary_0;
        DiffPair_float_0 _S456 = { real_0 * real_0 + imaginary_0 * imaginary_0, _S454 + _S454 + (_S455 + _S455) };
        DiffPair_float_0 _S457 = { 9.999999960041972e-13f, 0.0f };
        DiffPair_float_0 _S458 = NoiseSecantMaxForward_0(_S456, _S457);
        DiffPair_float_0 _S459 = { _S458.primal_0, _S458.differential_0 };
        DiffPair_float_0 _S460 = NoiseSecantSqrtForward_0(_S459);
        DiffPair_float_0 _S461 = { real_0 / _S460.primal_0, (s_diff_real_0 * _S460.primal_0 - real_0 * _S460.differential_0) / (_S460.primal_0 * _S460.primal_0) };
        return _S461;
    }
    DiffPair_float_0 _S462 = { real_0, s_diff_real_0 };
    DiffPair_float_0 _S463 = NoiseSecantAbsForward_0(_S462);
    float _S464 = 1.0f + _S463.primal_0;
    DiffPair_float_0 _S465 = { real_0 / _S464, (s_diff_real_0 * _S464 - real_0 * _S463.differential_0) / (_S464 * _S464) };
    return _S465;
}

DiffPair_vectorx3Cfloatx2C3x3E_0 s_fwd_TextureNoise_PerlinDerivative_0(DiffPair_vectorx3Cfloatx2C3x3E_0 dpp_6, uint seed_10, int period_10)
{
    int3 _S466 = int3(floor(dpp_6.primal_0));
    float3 local_2 = dpp_6.primal_0 - float3(_S466);
    DiffPair_float_0 _S467 = { local_2.x, dpp_6.differential_0.x };
    DiffPair_float_0 _S468 = s_fwd_TextureNoise_Fade_0(_S467);
    DiffPair_float_0 _S469 = { local_2.y, dpp_6.differential_0.y };
    DiffPair_float_0 _S470 = s_fwd_TextureNoise_Fade_0(_S469);
    DiffPair_float_0 _S471 = { local_2.z, dpp_6.differential_0.z };
    DiffPair_float_0 _S472 = s_fwd_TextureNoise_Fade_0(_S471);
    float3 _S473 = float3(_S468.primal_0, _S470.primal_0, _S472.primal_0);
    float3 _S474 = float3(_S468.differential_0, _S470.differential_0, _S472.differential_0);
    float3 _S475 = 1.0f - local_2;
    float3 edge_1 = local_2 * _S475;
    float3 s_diff_edge_0 = dpp_6.differential_0 * _S475 + (0.0f - dpp_6.differential_0) * local_2;
    float3 _S476 = 30.0f * edge_1;
    float3 _S477 = _S476 * edge_1;
    float3 _S478 = s_diff_edge_0 * 30.0f * edge_1 + s_diff_edge_0 * _S476;
    float3 _S479 = (float3)0.0f;
    float3 _S480 = (float3)0.0f;
    float3 _S481 = float3(1.0f, 0.0f, 0.0f);
    float3 _S482 = float3(0.0f, 0.0f, 0.0f);
    float3 _S483 = float3(0.0f, 1.0f, 0.0f);
    float3 _S484 = float3(0.0f, 0.0f, 1.0f);
    float3 _S485 = 1.0f - _S473;
    float3 _S486 = 0.0f - _S474;
    int index_0 = int(0);
    float value_12 = 0.0f;
    float s_diff_value_1 = 0.0f;
    float3 derivative_5 = _S479;
    float3 s_diff_derivative_0 = _S480;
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
        int3 _S487 = TextureNoise_WrapCell_0(_S466 + corner_1, period_10);
        uint h_8 = TextureNoise_Hash3_0(_S487, seed_10);
        float3 _S488 = float3(corner_1);
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S489 = { local_2 - _S488, dpp_6.differential_0 };
        DiffPair_float_0 _S490 = s_fwd_TextureNoise_GradientDot_0(h_8, _S489);
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S491 = { _S481, _S482 };
        DiffPair_float_0 _S492 = s_fwd_TextureNoise_GradientDot_0(h_8, _S491);
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S493 = { _S483, _S482 };
        DiffPair_float_0 _S494 = s_fwd_TextureNoise_GradientDot_0(h_8, _S493);
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S495 = { _S484, _S482 };
        DiffPair_float_0 _S496 = s_fwd_TextureNoise_GradientDot_0(h_8, _S495);
        float3 gradient_0 = float3(_S492.primal_0, _S494.primal_0, _S496.primal_0);
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S497 = { _S485, _S486 };
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S498 = { _S473, _S474 };
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S499 = { _S488, _S480 };
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S500 = _d_lerp_vector_0(_S497, _S498, _S499);
        float _S501 = _S500.primal_0.x;
        float _S502 = _S500.primal_0.y;
        float _S503 = _S501 * _S502;
        float _S504 = _S500.primal_0.z;
        float weight_1 = _S503 * _S504;
        float s_diff_weight_0 = (_S500.differential_0.x * _S502 + _S500.differential_0.y * _S501) * _S504 + _S500.differential_0.z * _S503;
        float value_13 = value_12 + _S490.primal_0 * weight_1;
        float s_diff_value_2 = s_diff_value_1 + (_S490.differential_0 * weight_1 + s_diff_weight_0 * _S490.primal_0);
        float3 _S505 = 2.0f * _S488 - 1.0f;
        float3 _S506 = _S490.primal_0 * _S505;
        float3 _S507 = _S506 * _S477;
        float3 _S508 = _S500.primal_0.yzx;
        float3 _S509 = _S507 * _S508;
        float3 _S510 = _S500.primal_0.zxy;
        float3 derivative_6 = derivative_5 + (gradient_0 * weight_1 + _S509 * _S510);
        float3 s_diff_derivative_1 = s_diff_derivative_0 + (float3(_S492.differential_0, _S494.differential_0, _S496.differential_0) * weight_1 + s_diff_weight_0 * gradient_0 + (((_S490.differential_0 * _S505 * _S477 + _S478 * _S506) * _S508 + _S500.differential_0.yzx * _S507) * _S510 + _S500.differential_0.zxy * _S509));
        index_0 = index_0 + int(1);
        value_12 = value_13;
        s_diff_value_1 = s_diff_value_2;
        derivative_5 = derivative_6;
        s_diff_derivative_0 = s_diff_derivative_1;
    }
    DiffPair_float_0 _S511 = { value_12 * 0.94999998807907104f, s_diff_value_1 * 0.94999998807907104f };
    if((NoiseSecantAbsForward_0(_S511).primal_0) >= 1.0f)
    {
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S512 = { _S479, _S480 };
        return _S512;
    }
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S513 = { derivative_5 * 0.94999998807907104f, s_diff_derivative_0 * 0.94999998807907104f };
    return _S513;
}

DiffPair_vectorx3Cfloatx2C3x3E_0 s_fwd_TextureNoise_CurlVector_0(DiffPair_float_0 dpx_14, DiffPair_float_0 dpy_9, DiffPair_float_0 dpz_6, uint seed_11, int period_11)
{
    uint sy_0 = seed_11 ^ 1757159915U;
    uint sz_0 = seed_11 ^ 48610963U;
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S514 = { float3(dpx_14.primal_0, dpy_9.primal_0, dpz_6.primal_0), float3(dpx_14.differential_0, dpy_9.differential_0, dpz_6.differential_0) };
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S515 = s_fwd_TextureNoise_PerlinDerivative_0(_S514, seed_11, period_11);
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S516 = s_fwd_TextureNoise_PerlinDerivative_0(_S514, sy_0, period_11);
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S517 = s_fwd_TextureNoise_PerlinDerivative_0(_S514, sz_0, period_11);
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S518 = { float3(_S517.primal_0.y - _S516.primal_0.z, _S515.primal_0.z - _S517.primal_0.x, _S516.primal_0.x - _S515.primal_0.y), float3(_S517.differential_0.y - _S516.differential_0.z, _S515.differential_0.z - _S517.differential_0.x, _S516.differential_0.x - _S515.differential_0.y) };
    return _S518;
}

DiffPair_float_0 s_fwd_TextureNoise_Perlin_0(DiffPair_float_0 dpx_15, DiffPair_float_0 dpy_10, DiffPair_float_0 dpz_7, uint seed_12, int period_12)
{
    DiffPair_vectorx3Cfloatx2C3x3E_0 _S519 = { float3(dpx_15.primal_0, dpy_10.primal_0, dpz_7.primal_0), float3(dpx_15.differential_0, dpy_10.differential_0, dpz_7.differential_0) };
    DiffPair_float_0 _S520 = s_fwd_TextureNoise_LatticeBasisNoise_0(0U, _S519, seed_12, period_12);
    DiffPair_float_0 _S521 = { _S520.primal_0, _S520.differential_0 };
    return _S521;
}

DiffPair_float_0 s_fwd_TextureNoise_Spectral_0(DiffPair_float_0 dpx_16, DiffPair_float_0 dpy_11, DiffPair_float_0 dpz_8, uint seed_13, int period_13, bool harmonic_0)
{
    uint _S522 = TextureNoise_Hash_0(seed_13);
    bool _S523 = period_13 > int(0);
    float _S524 = float(period_13);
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
            h_9 = _S522;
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
        if(_S523)
        {
            float a_10 = floor(a_8 * _S524 + 0.5f) / _S524;
            float b_10 = floor(b_8 * _S524 + 0.5f) / _S524;
            float c_5 = floor(c_3 * _S524 + 0.5f) / _S524;
            bool _S525;
            if(a_10 == 0.0f)
            {
                _S525 = b_10 == 0.0f;
            }
            else
            {
                _S525 = false;
            }
            bool _S526;
            if(_S525)
            {
                _S526 = c_5 == 0.0f;
            }
            else
            {
                _S526 = false;
            }
            if(_S526)
            {
                a_9 = 1.0f / _S524;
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
        float _S527 = 6.28318548202514648f * multiple_0;
        DiffPair_float_0 _S528 = { _S527 * (a_9 * dpx_16.primal_0 + b_9 * dpy_11.primal_0 + c_4 * dpz_8.primal_0) + 6.28318548202514648f * TextureNoise_Unit_0(TextureNoise_Hash_0(seed_13 + uint(wave_0) * 7919U)), (dpx_16.differential_0 * a_9 + dpy_11.differential_0 * b_9 + dpz_8.differential_0 * c_4) * _S527 };
        DiffPair_float_0 _S529 = NoiseSecantSinForward_0(_S528);
        float sum_8 = sum_7 + _S529.primal_0 * amplitude_2;
        float s_diff_sum_6 = s_diff_sum_5 + _S529.differential_0 * amplitude_2;
        float norm_1 = norm_0 + amplitude_2;
        wave_0 = wave_0 + int(1);
        sum_7 = sum_8;
        s_diff_sum_5 = s_diff_sum_6;
        norm_0 = norm_1;
    }
    DiffPair_float_0 _S530 = { sum_7 / norm_0, s_diff_sum_5 * norm_0 / (norm_0 * norm_0) };
    return _S530;
}

DiffPair_float_0 s_fwd_TextureNoise_Flow_0(DiffPair_float_0 dpx_17, DiffPair_float_0 dpy_12, DiffPair_float_0 dpz_9, uint seed_14, int period_14, DiffPair_float_0 dpphase_1)
{
    int ix_2 = int(floor(dpx_17.primal_0));
    int iy_2 = int(floor(dpy_12.primal_0));
    int iz_2 = int(floor(dpz_9.primal_0));
    float a_11 = dpx_17.primal_0 - float(ix_2);
    float b_11 = dpy_12.primal_0 - float(iy_2);
    float c_6 = dpz_9.primal_0 - float(iz_2);
    DiffPair_float_0 _S531 = { a_11, dpx_17.differential_0 };
    DiffPair_float_0 _S532 = s_fwd_TextureNoise_Fade_0(_S531);
    DiffPair_float_0 _S533 = { b_11, dpy_12.differential_0 };
    DiffPair_float_0 _S534 = s_fwd_TextureNoise_Fade_0(_S533);
    DiffPair_float_0 _S535 = { c_6, dpz_9.differential_0 };
    DiffPair_float_0 _S536 = s_fwd_TextureNoise_Fade_0(_S535);
    DiffPair_float_0 _S537 = { dpphase_1.primal_0, dpphase_1.differential_0 };
    DiffPair_float_0 _S538 = NoiseSecantCosForward_0(_S537);
    DiffPair_float_0 _S539 = NoiseSecantSinForward_0(_S537);
    float _S540 = - _S539.primal_0;
    float _S541 = - _S539.differential_0;
    float _S542 = 1.0f - _S532.primal_0;
    float _S543 = 0.0f - _S532.differential_0;
    float _S544 = 1.0f - _S534.primal_0;
    float _S545 = 0.0f - _S534.differential_0;
    float _S546 = 1.0f - _S536.primal_0;
    float _S547 = 0.0f - _S536.differential_0;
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
        int _S548 = iz_2 + dz_4;
        float pz_2 = c_6 - float(dz_4);
        bool _S549 = dz_4 == int(0);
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
            int _S550 = iy_2 + dy_5;
            float py_2 = b_11 - float(dy_5);
            float _S551 = _S539.primal_0 * py_2;
            float _S552 = _S539.differential_0 * py_2 + dpy_12.differential_0 * _S539.primal_0;
            float _S553 = _S538.primal_0 * py_2;
            float _S554 = _S538.differential_0 * py_2 + dpy_12.differential_0 * _S538.primal_0;
            bool _S555 = dy_5 == int(0);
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
                int _S556 = TextureNoise_Wrap_0(ix_2 + dx_5, period_14);
                int _S557 = TextureNoise_Wrap_0(_S550, period_14);
                int _S558 = TextureNoise_Wrap_0(_S548, period_14);
                float px_2 = a_11 - float(dx_5);
                DiffPair_vectorx3Cfloatx2C3x3E_0 _S559 = { float3(_S538.primal_0 * px_2 + _S551, _S540 * px_2 + _S553, pz_2), float3(_S538.differential_0 * px_2 + dpx_17.differential_0 * _S538.primal_0 + _S552, _S541 * px_2 + dpx_17.differential_0 * _S540 + _S554, dpz_9.differential_0) };
                DiffPair_float_0 _S560 = s_fwd_TextureNoise_GradientDot_0(TextureNoise_HashXYZ_0(_S556, _S557, _S558, seed_14), _S559);
                float _S561;
                float _S562;
                if(dx_5 == int(0))
                {
                    _S561 = _S542;
                    _S562 = _S543;
                }
                else
                {
                    _S561 = _S532.primal_0;
                    _S562 = _S532.differential_0;
                }
                float _S563 = _S560.primal_0 * _S561;
                float _S564 = _S560.differential_0 * _S561 + _S562 * _S560.primal_0;
                float _S565;
                float _S566;
                if(_S555)
                {
                    _S565 = _S544;
                    _S566 = _S545;
                }
                else
                {
                    _S565 = _S534.primal_0;
                    _S566 = _S534.differential_0;
                }
                float _S567 = _S563 * _S565;
                float _S568 = _S564 * _S565 + _S566 * _S563;
                float _S569;
                float _S570;
                if(_S549)
                {
                    _S569 = _S546;
                    _S570 = _S547;
                }
                else
                {
                    _S569 = _S536.primal_0;
                    _S570 = _S536.differential_0;
                }
                float sum_11 = sum_10 + _S567 * _S569;
                float s_diff_sum_9 = s_diff_sum_8 + (_S568 * _S569 + _S570 * _S567);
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
    DiffPair_float_0 _S571 = { sum_9 * 0.94999998807907104f, s_diff_sum_7 * 0.94999998807907104f };
    DiffPair_float_0 _S572 = { -1.0f, 0.0f };
    DiffPair_float_0 _S573 = { 1.0f, 0.0f };
    DiffPair_float_0 _S574 = NoiseSecantClampForward_0(_S571, _S572, _S573);
    DiffPair_float_0 _S575 = { _S574.primal_0, _S574.differential_0 };
    return _S575;
}

DiffPair_float_0 s_fwd_TextureNoise_BasisNoiseConfigured_0(uint basis_9, DiffPair_float_0 dpx_18, DiffPair_float_0 dpy_13, DiffPair_float_0 dpz_10, uint seed_15, int period_15, DiffPair_float_0 dpdirection_1, DiffPair_float_0 dpanisotropy_1, DiffPair_float_0 dpkernelFrequency_1, DiffPair_float_0 dpphase_2)
{
    switch(basis_9)
    {
    case 1U:
        {
            DiffPair_float_0 _S576 = { dpx_18.primal_0, dpx_18.differential_0 };
            DiffPair_float_0 _S577 = { dpy_13.primal_0, dpy_13.differential_0 };
            DiffPair_float_0 _S578 = { dpz_10.primal_0, dpz_10.differential_0 };
            DiffPair_float_0 _S579 = s_fwd_TextureNoise_ValueNoise_0(_S576, _S577, _S578, seed_15, period_15);
            DiffPair_float_0 _S580 = { _S579.primal_0, _S579.differential_0 };
            return _S580;
        }
    case 2U:
    case 3U:
        {
            DiffPair_vectorx3Cfloatx2C3x3E_0 _S581 = { float3(dpx_18.primal_0, dpy_13.primal_0, dpz_10.primal_0), float3(dpx_18.differential_0, dpy_13.differential_0, dpz_10.differential_0) };
            DiffPair_float_0 _S582 = s_fwd_TextureNoise_LatticeBasisNoise_0(basis_9, _S581, seed_15, period_15);
            DiffPair_float_0 _S583 = { _S582.primal_0, _S582.differential_0 };
            return _S583;
        }
    case 4U:
        {
            int ix_3 = int(floor(dpx_18.primal_0));
            int iy_3 = int(floor(dpy_13.primal_0));
            int iz_3 = int(floor(dpz_10.primal_0));
            int _S584 = TextureNoise_Wrap_0(ix_3, period_15);
            int _S585 = TextureNoise_Wrap_0(iy_3, period_15);
            int _S586 = TextureNoise_Wrap_0(iz_3, period_15);
            DiffPair_float_0 _S587 = { TextureNoise_Unit_0(TextureNoise_HashXYZ_0(int((dpx_18.primal_0 - float(ix_3)) * 256.0f), int((dpy_13.primal_0 - float(iy_3)) * 256.0f), int((dpz_10.primal_0 - float(iz_3)) * 256.0f), TextureNoise_HashXYZ_0(_S584, _S585, _S586, seed_15))) * 2.0f - 1.0f, 0.0f };
            return _S587;
        }
    case 5U:
        {
            DiffPair_float_0 _S588 = { dpx_18.primal_0, dpx_18.differential_0 };
            DiffPair_float_0 _S589 = { dpy_13.primal_0, dpy_13.differential_0 };
            DiffPair_float_0 _S590 = { dpz_10.primal_0, dpz_10.differential_0 };
            DiffPair_float_0 _S591 = s_fwd_TextureNoise_Simplex_0(_S588, _S589, _S590, seed_15, period_15);
            DiffPair_float_0 _S592 = { _S591.primal_0, _S591.differential_0 };
            return _S592;
        }
    case 6U:
        {
            DiffPair_float_0 _S593 = { dpx_18.primal_0, dpx_18.differential_0 };
            DiffPair_float_0 _S594 = { dpy_13.primal_0, dpy_13.differential_0 };
            DiffPair_float_0 _S595 = { dpz_10.primal_0, dpz_10.differential_0 };
            DiffPair_float_0 _S596 = s_fwd_TextureNoise_VoronoiCell_0(_S593, _S594, _S595, seed_15, period_15);
            DiffPair_float_0 _S597 = { _S596.primal_0, _S596.differential_0 };
            return _S597;
        }
    case 7U:
        {
            int _S598 = TextureNoise_Wrap_0(int(floor(dpx_18.primal_0)), period_15);
            int _S599 = TextureNoise_Wrap_0(int(floor(dpy_13.primal_0)), period_15);
            int _S600 = TextureNoise_Wrap_0(int(floor(dpz_10.primal_0)), period_15);
            DiffPair_float_0 _S601 = { TextureNoise_Unit_0(TextureNoise_HashXYZ_0(_S598, _S599, _S600, seed_15)) * 2.0f - 1.0f, 0.0f };
            return _S601;
        }
    case 8U:
    case 18U:
    case 9U:
    case 12U:
    case 13U:
    case 14U:
    case 17U:
        {
            DiffPair_float_0 _S602 = { dpx_18.primal_0, dpx_18.differential_0 };
            DiffPair_float_0 _S603 = { dpy_13.primal_0, dpy_13.differential_0 };
            DiffPair_float_0 _S604 = { dpz_10.primal_0, dpz_10.differential_0 };
            DiffPair_float_0 _S605 = { dpdirection_1.primal_0, dpdirection_1.differential_0 };
            DiffPair_float_0 _S606 = { dpanisotropy_1.primal_0, dpanisotropy_1.differential_0 };
            DiffPair_float_0 _S607 = { dpkernelFrequency_1.primal_0, dpkernelFrequency_1.differential_0 };
            DiffPair_float_0 _S608 = { dpphase_2.primal_0, dpphase_2.differential_0 };
            DiffPair_float_0 _S609 = s_fwd_TextureNoise_KernelNoise_0(basis_9, _S602, _S603, _S604, seed_15, period_15, _S605, _S606, _S607, _S608);
            DiffPair_float_0 _S610 = { _S609.primal_0, _S609.differential_0 };
            return _S610;
        }
    case 10U:
        {
            DiffPair_float_0 _S611 = { dpx_18.primal_0, dpx_18.differential_0 };
            DiffPair_float_0 _S612 = { dpy_13.primal_0, dpy_13.differential_0 };
            DiffPair_float_0 _S613 = { dpz_10.primal_0, dpz_10.differential_0 };
            DiffPair_vectorx3Cfloatx2C3x3E_0 _S614 = s_fwd_TextureNoise_CurlVector_0(_S611, _S612, _S613, seed_15, period_15);
            DiffPair_float_0 _S615 = { _S614.primal_0[int(2)], _S614.differential_0[int(2)] };
            DiffPair_float_0 _S616 = NoiseSecantAbsForward_0(_S615);
            float _S617 = 1.0f + _S616.primal_0;
            DiffPair_float_0 _S618 = { _S614.primal_0[int(2)] / _S617, (_S614.differential_0[int(2)] * _S617 - _S614.primal_0[int(2)] * _S616.differential_0) / (_S617 * _S617) };
            return _S618;
        }
    case 11U:
        {
            DiffPair_float_0 _S619 = { dpx_18.primal_0, dpx_18.differential_0 };
            DiffPair_float_0 _S620 = { dpy_13.primal_0, dpy_13.differential_0 };
            DiffPair_float_0 _S621 = { dpz_10.primal_0, dpz_10.differential_0 };
            DiffPair_float_0 _S622 = s_fwd_TextureNoise_ValueNoise_0(_S619, _S620, _S621, seed_15, period_15);
            DiffPair_float_0 _S623 = s_fwd_TextureNoise_Perlin_0(_S619, _S620, _S621, seed_15, period_15);
            DiffPair_float_0 _S624 = { 0.5f * (_S622.primal_0 + _S623.primal_0), (_S622.differential_0 + _S623.differential_0) * 0.5f };
            return _S624;
        }
    case 15U:
        {
            float offset_9 = TextureNoise_Unit_0(TextureNoise_Hash_0(seed_15));
            float v_0 = dpy_13.primal_0 + offset_9;
            DiffPair_float_0 _S625 = { (v_0 - floor(v_0)) * 2.0f - 1.0f, dpy_13.differential_0 * 2.0f };
            DiffPair_float_0 _S626 = NoiseSecantAbsForward_0(_S625);
            DiffPair_float_0 _S627 = { 6.28318548202514648f * (dpx_18.primal_0 + _S626.primal_0 + offset_9 + dpphase_2.primal_0 / 6.28318548202514648f), (dpx_18.differential_0 + _S626.differential_0 + dpphase_2.differential_0 * 0.15915493667125702f) * 6.28318548202514648f };
            DiffPair_float_0 _S628 = NoiseSecantSinForward_0(_S627);
            DiffPair_float_0 _S629 = { _S628.primal_0, _S628.differential_0 };
            return _S629;
        }
    case 16U:
    case 19U:
        {
            DiffPair_float_0 _S630 = { dpx_18.primal_0, dpx_18.differential_0 };
            DiffPair_float_0 _S631 = { dpy_13.primal_0, dpy_13.differential_0 };
            DiffPair_float_0 _S632 = { dpz_10.primal_0, dpz_10.differential_0 };
            DiffPair_float_0 _S633 = s_fwd_TextureNoise_Spectral_0(_S630, _S631, _S632, seed_15, period_15, basis_9 == 19U);
            DiffPair_float_0 _S634 = { _S633.primal_0, _S633.differential_0 };
            return _S634;
        }
    case 20U:
        {
            DiffPair_float_0 _S635 = { dpx_18.primal_0, dpx_18.differential_0 };
            DiffPair_float_0 _S636 = { dpy_13.primal_0, dpy_13.differential_0 };
            DiffPair_float_0 _S637 = { dpz_10.primal_0, dpz_10.differential_0 };
            DiffPair_float_0 _S638 = { dpphase_2.primal_0, dpphase_2.differential_0 };
            DiffPair_float_0 _S639 = s_fwd_TextureNoise_Flow_0(_S635, _S636, _S637, seed_15, period_15, _S638);
            DiffPair_float_0 _S640 = { _S639.primal_0, _S639.differential_0 };
            return _S640;
        }
    case 21U:
        {
            DiffPair_float_0 _S641 = { dpx_18.primal_0, dpx_18.differential_0 };
            DiffPair_float_0 _S642 = { dpy_13.primal_0, dpy_13.differential_0 };
            DiffPair_float_0 _S643 = { dpz_10.primal_0, dpz_10.differential_0 };
            DiffPair_float_0 _S644 = s_fwd_TextureNoise_Perlin_0(_S641, _S642, _S643, seed_15, period_15);
            DiffPair_float_0 _S645 = { _S644.primal_0, _S644.differential_0 };
            DiffPair_float_0 _S646 = NoiseSecantAbsForward_0(_S645);
            DiffPair_float_0 _S647 = { 1.0f - 2.0f * _S646.primal_0, 0.0f - _S646.differential_0 * 2.0f };
            return _S647;
        }
    default:
        {
            DiffPair_float_0 _S648 = { dpx_18.primal_0, dpx_18.differential_0 };
            DiffPair_float_0 _S649 = { dpy_13.primal_0, dpy_13.differential_0 };
            DiffPair_float_0 _S650 = { dpz_10.primal_0, dpz_10.differential_0 };
            DiffPair_float_0 _S651 = s_fwd_TextureNoise_Perlin_0(_S648, _S649, _S650, seed_15, period_15);
            DiffPair_float_0 _S652 = { _S651.primal_0, _S651.differential_0 };
            return _S652;
        }
    }
}

DiffPair_float_0 s_fwd_NoiseBandLimitDerivative_0(DiffPair_float_0 dpvalue_0, float cycles_1)
{
    DiffPair_float_0 _S653 = { dpvalue_0.primal_0, dpvalue_0.differential_0 * NoiseBandLimitAttenuation_0(cycles_1) };
    return _S653;
}

DiffPair_float_0 s_fwd_TextureNoise_FractalSum_0(DiffPair_vectorx3Cfloatx2C3x3E_0 dpp_7, uint basis_10, uint fractal_0, uint seed_16, bool tileable_1, TextureNoise_NoiseSettings_0 settings_0, float footprint_2, float derivativeFootprint_0)
{
    DiffPair_float_0 _S654 = { settings_0.Frequency_1, 0.0f };
    DiffPair_float_0 _S655 = { 0.00100000004749745f, 0.0f };
    DiffPair_float_0 _S656 = NoiseSecantMaxForward_0(_S654, _S655);
    float _S657;
    float _S658;
    if(tileable_1)
    {
        DiffPair_float_0 _S659 = { 1.0f, 0.0f };
        DiffPair_float_0 _S660 = { floor(settings_0.Lacunarity_1 + 0.5f), 0.0f };
        DiffPair_float_0 _S661 = NoiseSecantMaxForward_0(_S659, _S660);
        _S657 = _S661.primal_0;
        _S658 = _S661.differential_0;
    }
    else
    {
        _S657 = settings_0.Lacunarity_1;
        _S658 = 0.0f;
    }
    bool _S662 = fractal_0 == 6U;
    int _S663;
    if(_S662)
    {
        _S663 = int(1);
    }
    else
    {
        _S663 = NoiseSecantClamp_0(settings_0.Octaves_1, int(1), int(12));
    }
    bool _S664 = footprint_2 > 0.0f;
    bool _S665 = fractal_0 == 0U;
    float _S666 = dpp_7.primal_0.x;
    float _S667 = dpp_7.differential_0.x;
    float _S668 = dpp_7.primal_0.y;
    float _S669 = dpp_7.differential_0.y;
    float _S670 = dpp_7.primal_0.z;
    float _S671 = dpp_7.differential_0.z;
    float _S672 = settings_0.RidgeOffset_1 * 0.69999998807907104f;
    int octave_1 = int(0);
    float frequency_2 = _S656.primal_0;
    float s_diff_frequency_0 = _S656.differential_0;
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
        if(octave_1 < _S663)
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
        bool _S673;
        if(_S664)
        {
            _S673 = _S665;
        }
        else
        {
            _S673 = false;
        }
        float bandFade_0;
        float s_diff_bandFade_0;
        if(_S673)
        {
            DiffPair_float_0 _S674 = { 2.0f - 2.0f * scale_1 * footprint_2, 0.0f - s_diff_scale_0 * 2.0f * footprint_2 };
            DiffPair_float_0 _S675 = NoiseSecantSaturateForward_0(_S674);
            if((_S675.primal_0) <= 0.0f)
            {
                float norm_3 = norm_2 + amplitude_3;
                float s_diff_norm_1 = s_diff_norm_0 + s_diff_amplitude_0;
                float amplitude_4 = amplitude_3 * settings_0.Gain_1;
                float _S676 = s_diff_amplitude_0 * settings_0.Gain_1;
                float s_diff_frequency_1 = s_diff_frequency_0 * _S657 + _S658 * frequency_2;
                frequency_2 = frequency_2 * _S657;
                s_diff_frequency_0 = s_diff_frequency_1;
                amplitude_3 = amplitude_4;
                s_diff_amplitude_0 = _S676;
                norm_2 = norm_3;
                s_diff_norm_0 = s_diff_norm_1;
                octave_1 = octave_1 + int(1);
                continue;
            }
            bandFade_0 = _S675.primal_0;
            s_diff_bandFade_0 = _S675.differential_0;
        }
        else
        {
            bandFade_0 = 1.0f;
            s_diff_bandFade_0 = 0.0f;
        }
        DiffPair_float_0 _S677 = { _S666 * scale_1, _S667 * scale_1 + s_diff_scale_0 * _S666 };
        DiffPair_float_0 _S678 = { _S668 * scale_1, _S669 * scale_1 + s_diff_scale_0 * _S668 };
        DiffPair_float_0 _S679 = { _S670 * scale_1, _S671 * scale_1 + s_diff_scale_0 * _S670 };
        DiffPair_float_0 _S680 = { settings_0.Direction_1, 0.0f };
        DiffPair_float_0 _S681 = { settings_0.Anisotropy_1, 0.0f };
        DiffPair_float_0 _S682 = { settings_0.KernelFrequency_1, 0.0f };
        DiffPair_float_0 _S683 = { settings_0.Phase_1, 0.0f };
        DiffPair_float_0 _S684 = s_fwd_TextureNoise_BasisNoiseConfigured_0(basis_10, _S677, _S678, _S679, TextureNoise_Hash_0(seed_16 + uint(octave_1 * int(1013))), period_16, _S680, _S681, _S682, _S683);
        DiffPair_float_0 _S685 = { _S684.primal_0, _S684.differential_0 };
        DiffPair_float_0 _S686 = s_fwd_NoiseBandLimitDerivative_0(_S685, scale_1 * derivativeFootprint_0);
        float weight_3;
        float s_diff_weight_2;
        float sum_13;
        float s_diff_sum_11;
        switch(fractal_0)
        {
        case 1U:
            {
                DiffPair_float_0 _S687 = { _S686.primal_0, _S686.differential_0 };
                DiffPair_float_0 _S688 = NoiseSecantAbsForward_0(_S687);
                float n_0 = settings_0.RidgeOffset_1 - _S688.primal_0;
                float s_diff_n_0 = 0.0f - _S688.differential_0;
                float _S689 = n_0 * weight_2;
                float n_1 = n_0 * _S689;
                float s_diff_n_1 = s_diff_n_0 * _S689 + (s_diff_n_0 * weight_2 + s_diff_weight_1 * n_0) * n_0;
                DiffPair_float_0 _S690 = { n_1 * 2.0f, s_diff_n_1 * 2.0f };
                DiffPair_float_0 _S691 = NoiseSecantSaturateForward_0(_S690);
                float sum_14 = sum_12 + n_1 * amplitude_3;
                float s_diff_sum_12 = s_diff_sum_10 + (s_diff_n_1 * amplitude_3 + s_diff_amplitude_0 * n_1);
                weight_3 = _S691.primal_0;
                s_diff_weight_2 = _S691.differential_0;
                sum_13 = sum_14;
                s_diff_sum_11 = s_diff_sum_12;
                break;
            }
        case 7U:
            {
                float _S692 = 1.0f + _S686.primal_0 * amplitude_3;
                float weight_4 = weight_2 * _S692;
                float s_diff_weight_3 = s_diff_weight_1 * _S692 + (_S686.differential_0 * amplitude_3 + s_diff_amplitude_0 * _S686.primal_0) * weight_2;
                float _S693 = weight_4 - 1.0f;
                weight_3 = weight_4;
                s_diff_weight_2 = s_diff_weight_3;
                sum_13 = _S693;
                s_diff_sum_11 = s_diff_weight_3;
                break;
            }
        case 8U:
            {
                float _S694 = _S686.primal_0 + settings_0.RidgeOffset_1;
                float signal_0 = _S694 * amplitude_3;
                float s_diff_signal_0 = _S686.differential_0 * amplitude_3 + s_diff_amplitude_0 * _S694;
                if(octave_1 == int(0))
                {
                    weight_3 = signal_0;
                    s_diff_weight_2 = s_diff_signal_0;
                }
                else
                {
                    float _S695 = s_diff_signal_0 * sum_12 + s_diff_sum_10 * signal_0;
                    weight_3 = signal_0 * sum_12;
                    s_diff_weight_2 = _S695;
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
                DiffPair_float_0 _S696 = { _S686.primal_0, _S686.differential_0 };
                DiffPair_float_0 _S697 = NoiseSecantAbsForward_0(_S696);
                float _S698 = _S697.primal_0 * 2.0f - 1.0f;
                float sum_16 = sum_12 + _S698 * amplitude_3;
                float s_diff_sum_14 = s_diff_sum_10 + (_S697.differential_0 * 2.0f * amplitude_3 + s_diff_amplitude_0 * _S698);
                weight_3 = weight_2;
                s_diff_weight_2 = s_diff_weight_1;
                sum_13 = sum_16;
                s_diff_sum_11 = s_diff_sum_14;
                break;
            }
        case 3U:
            {
                DiffPair_float_0 _S699 = { _S686.primal_0, _S686.differential_0 };
                DiffPair_float_0 _S700 = NoiseSecantAbsForward_0(_S699);
                float sum_17 = sum_12 + _S700.primal_0 * amplitude_3;
                float s_diff_sum_15 = s_diff_sum_10 + (_S700.differential_0 * amplitude_3 + s_diff_amplitude_0 * _S700.primal_0);
                weight_3 = weight_2;
                s_diff_weight_2 = s_diff_weight_1;
                sum_13 = sum_17;
                s_diff_sum_11 = s_diff_sum_15;
                break;
            }
        case 4U:
            {
                float _S701 = _S686.primal_0 + _S672;
                float signal_1 = _S701 * amplitude_3;
                float s_diff_signal_1 = _S686.differential_0 * amplitude_3 + s_diff_amplitude_0 * _S701;
                if(octave_1 == int(0))
                {
                    weight_3 = signal_1;
                    s_diff_weight_2 = s_diff_signal_1;
                }
                else
                {
                    DiffPair_float_0 _S702 = { weight_2, s_diff_weight_1 };
                    DiffPair_float_0 _S703 = { 1.0f, 0.0f };
                    DiffPair_float_0 _S704 = NoiseSecantMinForward_0(_S702, _S703);
                    float _S705 = s_diff_signal_1 * _S704.primal_0 + _S704.differential_0 * signal_1;
                    weight_3 = signal_1 * _S704.primal_0;
                    s_diff_weight_2 = _S705;
                }
                float sum_18 = sum_12 + weight_3;
                float s_diff_sum_16 = s_diff_sum_10 + s_diff_weight_2;
                DiffPair_float_0 _S706 = { weight_2 * signal_1 * 2.0f, (s_diff_weight_1 * signal_1 + s_diff_signal_1 * weight_2) * 2.0f };
                DiffPair_float_0 _S707 = { 1.0f, 0.0f };
                DiffPair_float_0 _S708 = NoiseSecantMinForward_0(_S706, _S707);
                weight_3 = _S708.primal_0;
                s_diff_weight_2 = _S708.differential_0;
                sum_13 = sum_18;
                s_diff_sum_11 = s_diff_sum_16;
                break;
            }
        default:
            {
                float _S709 = _S686.primal_0 * amplitude_3;
                float sum_19 = sum_12 + _S709 * bandFade_0;
                float s_diff_sum_17 = s_diff_sum_10 + ((_S686.differential_0 * amplitude_3 + s_diff_amplitude_0 * _S686.primal_0) * bandFade_0 + s_diff_bandFade_0 * _S709);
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
        float _S710 = s_diff_amplitude_0 * settings_0.Gain_1;
        float s_diff_frequency_2 = s_diff_frequency_0 * _S657 + _S658 * frequency_2;
        frequency_2 = frequency_2 * _S657;
        s_diff_frequency_0 = s_diff_frequency_2;
        amplitude_3 = amplitude_5;
        s_diff_amplitude_0 = _S710;
        norm_2 = norm_4;
        s_diff_norm_0 = s_diff_norm_2;
        weight_2 = weight_3;
        s_diff_weight_1 = s_diff_weight_2;
        sum_12 = sum_13;
        s_diff_sum_10 = s_diff_sum_11;
        octave_1 = octave_1 + int(1);
    }
    if(_S662)
    {
        DiffPair_float_0 _S711 = { sum_12 * 0.5f + 0.5f, s_diff_sum_10 * 0.5f };
        DiffPair_float_0 _S712 = NoiseSecantSaturateForward_0(_S711);
        DiffPair_float_0 _S713 = { _S712.primal_0, _S712.differential_0 };
        return _S713;
    }
    DiffPair_float_0 _S714 = { norm_2, s_diff_norm_0 };
    DiffPair_float_0 _S715 = { 0.00000999999974738f, 0.0f };
    DiffPair_float_0 _S716 = NoiseSecantMaxForward_0(_S714, _S715);
    float value_14 = sum_12 / _S716.primal_0;
    float s_diff_value_3 = (s_diff_sum_10 * _S716.primal_0 - sum_12 * _S716.differential_0) / (_S716.primal_0 * _S716.primal_0);
    switch(fractal_0)
    {
    case 1U:
        {
            DiffPair_float_0 _S717 = { settings_0.RidgeOffset_1 * settings_0.RidgeOffset_1, 0.0f };
            DiffPair_float_0 _S718 = { 0.25f, 0.0f };
            DiffPair_float_0 _S719 = NoiseSecantMaxForward_0(_S717, _S718);
            DiffPair_float_0 _S720 = { value_14 / _S719.primal_0, (s_diff_value_3 * _S719.primal_0 - value_14 * _S719.differential_0) / (_S719.primal_0 * _S719.primal_0) };
            DiffPair_float_0 _S721 = NoiseSecantSaturateForward_0(_S720);
            DiffPair_float_0 _S722 = { _S721.primal_0, _S721.differential_0 };
            return _S722;
        }
    case 3U:
        {
            DiffPair_float_0 _S723 = { value_14 * 1.60000002384185791f, s_diff_value_3 * 1.60000002384185791f };
            DiffPair_float_0 _S724 = NoiseSecantSaturateForward_0(_S723);
            DiffPair_float_0 _S725 = { _S724.primal_0, _S724.differential_0 };
            return _S725;
        }
    case 4U:
        {
            DiffPair_float_0 _S726 = { value_14 * 0.80000001192092896f, s_diff_value_3 * 0.80000001192092896f };
            DiffPair_float_0 _S727 = NoiseSecantSaturateForward_0(_S726);
            DiffPair_float_0 _S728 = { _S727.primal_0, _S727.differential_0 };
            return _S728;
        }
    case 7U:
        {
            float _S729 = 0.5f * sum_12;
            DiffPair_float_0 _S730 = { sum_12, s_diff_sum_10 };
            DiffPair_float_0 _S731 = NoiseSecantAbsForward_0(_S730);
            float _S732 = 1.0f + _S731.primal_0;
            DiffPair_float_0 _S733 = { 0.5f + _S729 / _S732, (s_diff_sum_10 * 0.5f * _S732 - _S729 * _S731.differential_0) / (_S732 * _S732) };
            DiffPair_float_0 _S734 = NoiseSecantSaturateForward_0(_S733);
            DiffPair_float_0 _S735 = { _S734.primal_0, _S734.differential_0 };
            return _S735;
        }
    case 8U:
        {
            DiffPair_float_0 _S736 = { sum_12, s_diff_sum_10 };
            DiffPair_float_0 _S737 = NoiseSecantAbsForward_0(_S736);
            float _S738 = 1.0f + _S737.primal_0;
            DiffPair_float_0 _S739 = { sum_12 / _S738, (s_diff_sum_10 * _S738 - sum_12 * _S737.differential_0) / (_S738 * _S738) };
            DiffPair_float_0 _S740 = NoiseSecantSaturateForward_0(_S739);
            DiffPair_float_0 _S741 = { _S740.primal_0, _S740.differential_0 };
            return _S741;
        }
    default:
        {
            DiffPair_float_0 _S742 = { value_14 * 0.80000001192092896f + 0.5f, s_diff_value_3 * 0.80000001192092896f };
            DiffPair_float_0 _S743 = NoiseSecantSaturateForward_0(_S742);
            DiffPair_float_0 _S744 = { _S743.primal_0, _S743.differential_0 };
            return _S744;
        }
    }
}

DiffPair_float_0 s_fwd_TextureNoise_Noise_0(DiffPair_vectorx3Cfloatx2C3x3E_0 dpp_8, uint basis_11, uint fractal_1, uint seed_17, TextureNoise_NoiseSettings_0 settings_1, float footprint_3, float derivativeFootprint_1)
{
    bool _S745 = (settings_1.Tileable_1) != 0U;
    bool domainWarp_0 = fractal_1 == 5U;
    int _S746;
    if(domainWarp_0)
    {
        _S746 = int(3);
    }
    else
    {
        _S746 = int(1);
    }
    float2 _S747 = float2((int2)int(0));
    float3 position_2 = dpp_8.primal_0 + float3(5.19999980926513672f, 1.29999995231628418f, 2.70000004768371582f);
    float3 position_3 = dpp_8.primal_0 + float3(1.70000004768371582f, 9.19999980926513672f, 4.09999990463256836f);
    uint sampleSeed_0 = seed_17 ^ 2654435769U;
    DiffPair_float_0 _S748 = { settings_1.Frequency_1, 0.0f };
    DiffPair_float_0 _S749 = { 0.00100000004749745f, 0.0f };
    DiffPair_float_0 _S750 = NoiseSecantMaxForward_0(_S748, _S749);
    float2 _S751 = (float2)0.0f;
    float result_1 = 0.0f;
    float s_diff_result_0 = 0.0f;
    int sampleIndex_0 = int(0);
    float2 warp_0 = _S747;
    float2 s_diff_warp_0 = _S751;
    for(;;)
    {
        if(sampleIndex_0 < _S746)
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
                    float scale_2 = settings_1.WarpStrength_1 / _S750.primal_0;
                    float _S752 = warp_0.x;
                    float _S753 = s_diff_warp_0.x;
                    float _S754 = warp_0.y;
                    float _S755 = s_diff_warp_0.y;
                    float3 _S756 = float3(_S752, _S754, (_S752 - _S754) * 0.5f);
                    float3 s_diff_position_1 = dpp_8.differential_0 + (float3(_S753, _S755, (_S753 - _S755) * 0.5f) * scale_2 + (0.0f - settings_1.WarpStrength_1 * _S750.differential_0) / (_S750.primal_0 * _S750.primal_0) * _S756);
                    position_4 = dpp_8.primal_0 + _S756 * scale_2;
                    s_diff_position_0 = s_diff_position_1;
                    sampleFractal_0 = seed_17;
                }
            }
            uint _S757 = sampleFractal_0;
            sampleFractal_0 = 0U;
            sampleSeed_1 = _S757;
        }
        else
        {
            sampleFractal_0 = fractal_1;
            position_4 = dpp_8.primal_0;
            s_diff_position_0 = dpp_8.differential_0;
            sampleSeed_1 = seed_17;
        }
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S758 = { position_4, s_diff_position_0 };
        DiffPair_float_0 _S759 = s_fwd_TextureNoise_FractalSum_0(_S758, basis_11, sampleFractal_0, sampleSeed_1, _S745, settings_1, footprint_3, derivativeFootprint_1);
        float2 warp_1;
        float2 s_diff_warp_1;
        if(sampleIndex_0 == int(0))
        {
            float _S760 = _S759.differential_0 * 2.0f;
            float _S761 = _S759.primal_0 * 2.0f - 1.0f;
            warp_1 = warp_0;
            warp_1[int(0)] = _S761;
            s_diff_warp_1 = s_diff_warp_0;
            s_diff_warp_1[int(0)] = _S760;
        }
        else
        {
            warp_1 = warp_0;
            s_diff_warp_1 = s_diff_warp_0;
        }
        if(sampleIndex_0 == int(1))
        {
            float _S762 = _S759.differential_0 * 2.0f;
            float _S763 = _S759.primal_0 * 2.0f - 1.0f;
            float2 _S764 = warp_1;
            _S764[int(1)] = _S763;
            float2 _S765 = s_diff_warp_1;
            _S765[int(1)] = _S762;
            warp_0 = _S764;
            s_diff_warp_0 = _S765;
        }
        else
        {
            warp_0 = warp_1;
            s_diff_warp_0 = s_diff_warp_1;
        }
        int sampleIndex_1 = sampleIndex_0 + int(1);
        result_1 = _S759.primal_0;
        s_diff_result_0 = _S759.differential_0;
        sampleIndex_0 = sampleIndex_1;
    }
    DiffPair_float_0 _S766 = { result_1, s_diff_result_0 };
    return _S766;
}

DiffPair_float_0 s_fwd_length_impl_0(DiffPair_vectorx3Cfloatx2C2x3E_0 dpx_19)
{
    float _S767 = dpx_19.primal_0[int(0)];
    float _S768 = dpx_19.differential_0[int(0)] * dpx_19.primal_0[int(0)];
    float _S769 = dpx_19.primal_0[int(1)];
    float _S770 = dpx_19.differential_0[int(1)] * dpx_19.primal_0[int(1)];
    DiffPair_float_0 _S771 = { _S767 * _S767 + _S769 * _S769, _S768 + _S768 + (_S770 + _S770) };
    DiffPair_float_0 _S772 = _d_sqrt_0(_S771);
    DiffPair_float_0 _S773 = { _S772.primal_0, _S772.differential_0 };
    return _S773;
}

DiffPair_float_0 s_fwd_ProceduralTexture_GeometricMask_0(ProceduralTexture_Parameters_0 params_1, DiffPair_vectorx3Cfloatx2C2x3E_0 dpuv_0)
{
    float2 _S774 = float2(NoiseSecantClamp_1(int2(params_1.RepeatX_0, params_1.RepeatY_0), (int2)int(1), (int2)int(128)));
    DiffPair_vectorx3Cfloatx2C2x3E_0 _S775 = { dpuv_0.primal_0 * _S774, dpuv_0.differential_0 * _S774 };
    DiffPair_vectorx3Cfloatx2C2x3E_0 _S776 = _d_frac_vector_0(_S775);
    float2 local_3 = _S776.primal_0 - 0.5f;
    DiffPair_float_0 _S777 = { params_1.PatternSize_0, 0.0f };
    DiffPair_float_0 _S778 = { 0.05000000074505806f, 0.0f };
    DiffPair_float_0 _S779 = { 0.94999998807907104f, 0.0f };
    DiffPair_float_0 _S780 = NoiseSecantClampForward_0(_S777, _S778, _S779);
    DiffPair_float_0 _S781 = { params_1.PatternSoftness_0, 0.0f };
    DiffPair_float_0 _S782 = { 0.00100000004749745f, 0.0f };
    DiffPair_float_0 _S783 = { 0.15000000596046448f, 0.0f };
    DiffPair_float_0 _S784 = NoiseSecantClampForward_0(_S781, _S782, _S783);
    float distance_0;
    float s_diff_distance_0;
    switch(params_1.Pattern_0)
    {
    case int(0):
        {
            DiffPair_float_0 _S785 = { local_3.x, _S776.differential_0.x };
            DiffPair_float_0 _S786 = NoiseSecantAbsForward_0(_S785);
            float _S787 = _S786.differential_0 - _S780.differential_0 * 0.5f;
            distance_0 = _S786.primal_0 - _S780.primal_0 * 0.5f;
            s_diff_distance_0 = _S787;
            break;
        }
    case int(1):
        {
            DiffPair_float_0 _S788 = { local_3.x, _S776.differential_0.x };
            DiffPair_float_0 _S789 = NoiseSecantAbsForward_0(_S788);
            DiffPair_float_0 _S790 = { local_3.y, _S776.differential_0.y };
            DiffPair_float_0 _S791 = NoiseSecantAbsForward_0(_S790);
            DiffPair_float_0 _S792 = { 0.5f - _S789.primal_0, 0.0f - _S789.differential_0 };
            DiffPair_float_0 _S793 = { 0.5f - _S791.primal_0, 0.0f - _S791.differential_0 };
            DiffPair_float_0 _S794 = NoiseSecantMinForward_0(_S792, _S793);
            float _S795 = _S794.differential_0 - _S780.differential_0 * 0.5f;
            distance_0 = _S794.primal_0 - _S780.primal_0 * 0.5f;
            s_diff_distance_0 = _S795;
            break;
        }
    case int(2):
        {
            DiffPair_vectorx3Cfloatx2C2x3E_0 _S796 = { local_3, _S776.differential_0 };
            DiffPair_float_0 _S797 = s_fwd_length_impl_0(_S796);
            float _S798 = _S797.differential_0 - _S780.differential_0 * 0.5f;
            distance_0 = _S797.primal_0 - _S780.primal_0 * 0.5f;
            s_diff_distance_0 = _S798;
            break;
        }
    case int(3):
        {
            DiffPair_float_0 _S799 = { local_3.x, _S776.differential_0.x };
            DiffPair_float_0 _S800 = NoiseSecantAbsForward_0(_S799);
            DiffPair_float_0 _S801 = { local_3.y, _S776.differential_0.y };
            DiffPair_float_0 _S802 = NoiseSecantAbsForward_0(_S801);
            float _S803 = _S800.primal_0 + _S802.primal_0 - _S780.primal_0 * 0.5f;
            DiffPair_float_0 _S804 = { 2.0f, 0.0f };
            DiffPair_float_0 _S805 = NoiseSecantSqrtForward_0(_S804);
            float _S806 = ((_S800.differential_0 + _S802.differential_0 - _S780.differential_0 * 0.5f) * _S805.primal_0 - _S803 * _S805.differential_0) / (_S805.primal_0 * _S805.primal_0);
            distance_0 = _S803 / _S805.primal_0;
            s_diff_distance_0 = _S806;
            break;
        }
    case int(4):
        {
            DiffPair_float_0 _S807 = { local_3.x, _S776.differential_0.x };
            DiffPair_float_0 _S808 = NoiseSecantAbsForward_0(_S807);
            DiffPair_float_0 _S809 = { local_3.y, _S776.differential_0.y };
            DiffPair_float_0 _S810 = NoiseSecantAbsForward_0(_S809);
            DiffPair_float_0 _S811 = { _S808.primal_0 * 0.86602538824081421f + _S810.primal_0 * 0.5f, _S808.differential_0 * 0.86602538824081421f + _S810.differential_0 * 0.5f };
            DiffPair_float_0 _S812 = { _S810.primal_0, _S810.differential_0 };
            DiffPair_float_0 _S813 = NoiseSecantMaxForward_0(_S811, _S812);
            float _S814 = _S813.differential_0 - _S780.differential_0 * 0.4330126941204071f;
            distance_0 = _S813.primal_0 - _S780.primal_0 * 0.4330126941204071f;
            s_diff_distance_0 = _S814;
            break;
        }
    case int(5):
        {
            float2 triangleLocal_0 = local_3 + float2(int2(int(-1), int(-1)));
            float _S815 = _S776.differential_0.x;
            DiffPair_float_0 _S816 = { triangleLocal_0.x, _S815 };
            DiffPair_float_0 _S817 = NoiseSecantAbsForward_0(_S816);
            float _S818 = triangleLocal_0.y;
            float _S819 = _S776.differential_0.y;
            float _S820 = _S819 * 0.5f;
            float _S821 = - _S819;
            DiffPair_float_0 _S822 = { _S817.primal_0 * 0.86602538824081421f + _S818 * 0.5f, _S817.differential_0 * 0.86602538824081421f + _S820 };
            DiffPair_float_0 _S823 = { - _S818, _S821 };
            DiffPair_float_0 _S824 = NoiseSecantMaxForward_0(_S822, _S823);
            float _S825 = _S780.primal_0 * 0.25f;
            float _S826 = _S780.differential_0 * 0.25f;
            DiffPair_float_0 _S827 = { 1.0f, 0.0f };
            DiffPair_float_0 _S828 = { _S824.primal_0 - _S825, _S824.differential_0 - _S826 };
            DiffPair_float_0 _S829 = NoiseSecantMinForward_0(_S827, _S828);
            float2 triangleLocal_1 = local_3 + float2(int2(int(0), int(-1)));
            DiffPair_float_0 _S830 = { triangleLocal_1.x, _S815 };
            DiffPair_float_0 _S831 = NoiseSecantAbsForward_0(_S830);
            float _S832 = triangleLocal_1.y;
            DiffPair_float_0 _S833 = { _S831.primal_0 * 0.86602538824081421f + _S832 * 0.5f, _S831.differential_0 * 0.86602538824081421f + _S820 };
            DiffPair_float_0 _S834 = { - _S832, _S821 };
            DiffPair_float_0 _S835 = NoiseSecantMaxForward_0(_S833, _S834);
            DiffPair_float_0 _S836 = { _S829.primal_0, _S829.differential_0 };
            DiffPair_float_0 _S837 = { _S835.primal_0 - _S825, _S835.differential_0 - _S826 };
            DiffPair_float_0 _S838 = NoiseSecantMinForward_0(_S836, _S837);
            float2 triangleLocal_2 = local_3 + float2(int2(int(1), int(-1)));
            DiffPair_float_0 _S839 = { triangleLocal_2.x, _S815 };
            DiffPair_float_0 _S840 = NoiseSecantAbsForward_0(_S839);
            float _S841 = triangleLocal_2.y;
            DiffPair_float_0 _S842 = { _S840.primal_0 * 0.86602538824081421f + _S841 * 0.5f, _S840.differential_0 * 0.86602538824081421f + _S820 };
            DiffPair_float_0 _S843 = { - _S841, _S821 };
            DiffPair_float_0 _S844 = NoiseSecantMaxForward_0(_S842, _S843);
            DiffPair_float_0 _S845 = { _S838.primal_0, _S838.differential_0 };
            DiffPair_float_0 _S846 = { _S844.primal_0 - _S825, _S844.differential_0 - _S826 };
            DiffPair_float_0 _S847 = NoiseSecantMinForward_0(_S845, _S846);
            float2 triangleLocal_3 = local_3 + float2(int2(int(-1), int(0)));
            DiffPair_float_0 _S848 = { triangleLocal_3.x, _S815 };
            DiffPair_float_0 _S849 = NoiseSecantAbsForward_0(_S848);
            float _S850 = triangleLocal_3.y;
            DiffPair_float_0 _S851 = { _S849.primal_0 * 0.86602538824081421f + _S850 * 0.5f, _S849.differential_0 * 0.86602538824081421f + _S820 };
            DiffPair_float_0 _S852 = { - _S850, _S821 };
            DiffPair_float_0 _S853 = NoiseSecantMaxForward_0(_S851, _S852);
            DiffPair_float_0 _S854 = { _S847.primal_0, _S847.differential_0 };
            DiffPair_float_0 _S855 = { _S853.primal_0 - _S825, _S853.differential_0 - _S826 };
            DiffPair_float_0 _S856 = NoiseSecantMinForward_0(_S854, _S855);
            DiffPair_float_0 _S857 = { local_3.x, _S815 };
            DiffPair_float_0 _S858 = NoiseSecantAbsForward_0(_S857);
            float _S859 = local_3.y;
            DiffPair_float_0 _S860 = { _S858.primal_0 * 0.86602538824081421f + _S859 * 0.5f, _S858.differential_0 * 0.86602538824081421f + _S820 };
            DiffPair_float_0 _S861 = { - _S859, _S821 };
            DiffPair_float_0 _S862 = NoiseSecantMaxForward_0(_S860, _S861);
            DiffPair_float_0 _S863 = { _S856.primal_0, _S856.differential_0 };
            DiffPair_float_0 _S864 = { _S862.primal_0 - _S825, _S862.differential_0 - _S826 };
            DiffPair_float_0 _S865 = NoiseSecantMinForward_0(_S863, _S864);
            float2 triangleLocal_4 = local_3 + float2(int2(int(1), int(0)));
            DiffPair_float_0 _S866 = { triangleLocal_4.x, _S815 };
            DiffPair_float_0 _S867 = NoiseSecantAbsForward_0(_S866);
            float _S868 = triangleLocal_4.y;
            DiffPair_float_0 _S869 = { _S867.primal_0 * 0.86602538824081421f + _S868 * 0.5f, _S867.differential_0 * 0.86602538824081421f + _S820 };
            DiffPair_float_0 _S870 = { - _S868, _S821 };
            DiffPair_float_0 _S871 = NoiseSecantMaxForward_0(_S869, _S870);
            DiffPair_float_0 _S872 = { _S865.primal_0, _S865.differential_0 };
            DiffPair_float_0 _S873 = { _S871.primal_0 - _S825, _S871.differential_0 - _S826 };
            DiffPair_float_0 _S874 = NoiseSecantMinForward_0(_S872, _S873);
            float2 triangleLocal_5 = local_3 + float2(int2(int(-1), int(1)));
            DiffPair_float_0 _S875 = { triangleLocal_5.x, _S815 };
            DiffPair_float_0 _S876 = NoiseSecantAbsForward_0(_S875);
            float _S877 = triangleLocal_5.y;
            DiffPair_float_0 _S878 = { _S876.primal_0 * 0.86602538824081421f + _S877 * 0.5f, _S876.differential_0 * 0.86602538824081421f + _S820 };
            DiffPair_float_0 _S879 = { - _S877, _S821 };
            DiffPair_float_0 _S880 = NoiseSecantMaxForward_0(_S878, _S879);
            DiffPair_float_0 _S881 = { _S874.primal_0, _S874.differential_0 };
            DiffPair_float_0 _S882 = { _S880.primal_0 - _S825, _S880.differential_0 - _S826 };
            DiffPair_float_0 _S883 = NoiseSecantMinForward_0(_S881, _S882);
            float2 triangleLocal_6 = local_3 + float2(int2(int(0), int(1)));
            DiffPair_float_0 _S884 = { triangleLocal_6.x, _S815 };
            DiffPair_float_0 _S885 = NoiseSecantAbsForward_0(_S884);
            float _S886 = triangleLocal_6.y;
            DiffPair_float_0 _S887 = { _S885.primal_0 * 0.86602538824081421f + _S886 * 0.5f, _S885.differential_0 * 0.86602538824081421f + _S820 };
            DiffPair_float_0 _S888 = { - _S886, _S821 };
            DiffPair_float_0 _S889 = NoiseSecantMaxForward_0(_S887, _S888);
            DiffPair_float_0 _S890 = { _S883.primal_0, _S883.differential_0 };
            DiffPair_float_0 _S891 = { _S889.primal_0 - _S825, _S889.differential_0 - _S826 };
            DiffPair_float_0 _S892 = NoiseSecantMinForward_0(_S890, _S891);
            float2 triangleLocal_7 = local_3 + float2(int2(int(1), int(1)));
            DiffPair_float_0 _S893 = { triangleLocal_7.x, _S815 };
            DiffPair_float_0 _S894 = NoiseSecantAbsForward_0(_S893);
            float _S895 = triangleLocal_7.y;
            DiffPair_float_0 _S896 = { _S894.primal_0 * 0.86602538824081421f + _S895 * 0.5f, _S894.differential_0 * 0.86602538824081421f + _S820 };
            DiffPair_float_0 _S897 = { - _S895, _S821 };
            DiffPair_float_0 _S898 = NoiseSecantMaxForward_0(_S896, _S897);
            DiffPair_float_0 _S899 = { _S892.primal_0, _S892.differential_0 };
            DiffPair_float_0 _S900 = { _S898.primal_0 - _S825, _S898.differential_0 - _S826 };
            DiffPair_float_0 _S901 = NoiseSecantMinForward_0(_S899, _S900);
            distance_0 = _S901.primal_0;
            s_diff_distance_0 = _S901.differential_0;
            break;
        }
    default:
        {
            DiffPair_float_0 _S902 = { 0.0f, 0.0f };
            return _S902;
        }
    }
    DiffPair_float_0 _S903 = { - _S784.primal_0 * 0.5f, - _S784.differential_0 * 0.5f };
    DiffPair_float_0 _S904 = { _S784.primal_0 * 0.5f, _S784.differential_0 * 0.5f };
    DiffPair_float_0 _S905 = { distance_0, s_diff_distance_0 };
    DiffPair_float_0 _S906 = NoiseSecantSmoothForward_0(_S903, _S904, _S905);
    DiffPair_float_0 _S907 = { 1.0f - _S906.primal_0, 0.0f - _S906.differential_0 };
    return _S907;
}

DiffPair_float_0 s_fwd_ProceduralTexture_Scalar_0(ProceduralTexture_Parameters_0 params_2, DiffPair_vectorx3Cfloatx2C2x3E_0 dpuv_1, float derivativeFootprint_2)
{
    float3 p_1 = float3(dpuv_1.primal_0, 0.0f);
    float3 s_diff_p_0 = float3(dpuv_1.differential_0, 0.0f);
    float2 _S908 = float2((int2)int(0));
    bool _S909;
    if((params_2.Kind_0) == 4U)
    {
        _S909 = true;
    }
    else
    {
        _S909 = (params_2.Kind_0) == 6U;
    }
    if(_S909)
    {
        _S909 = true;
    }
    else
    {
        _S909 = (params_2.Kind_0) == 11U;
    }
    int noiseCount_0;
    if(_S909)
    {
        noiseCount_0 = int(0);
    }
    else
    {
        noiseCount_0 = int(1);
    }
    bool _S910 = (params_2.Kind_0) == 3U;
    if(_S910)
    {
        _S909 = true;
    }
    else
    {
        _S909 = (params_2.Kind_0) == 7U;
    }
    if(_S909)
    {
        _S909 = true;
    }
    else
    {
        _S909 = (params_2.Kind_0) == 8U;
    }
    if(_S909)
    {
        noiseCount_0 = int(2);
    }
    float positionScale_0;
    TextureNoise_NoiseSettings_0 _S911 = TextureNoise_NoiseSettings_x24init_0(params_2.Frequency_0, params_2.Octaves_0, params_2.Lacunarity_0, params_2.Gain_0, params_2.WarpStrength_0, params_2.RidgeOffset_0, params_2.Tileable_0, params_2.Direction_0, params_2.Anisotropy_0, params_2.KernelFrequency_0, params_2.Phase_0);
    bool _S912 = (params_2.Kind_0) == 7U;
    float3 position_5 = p_1 * 4.0f;
    float3 _S913 = s_diff_p_0 * 4.0f;
    float time_0 = params_2.Time_0 * 0.15000000596046448f;
    bool _S914 = (params_2.Kind_0) == 8U;
    float3 _S915 = float3(time_0, time_0 * 0.60000002384185791f, time_0 * 0.30000001192092896f);
    float _S916 = - time_0;
    float3 _S917 = float3(_S916 * 0.69999998807907104f, time_0 * 0.40000000596046448f, _S916 * 0.20000000298023224f);
    uint seed_18 = (params_2.Seed_0) ^ 2135587861U;
    uint seed_19 = (params_2.Seed_0) ^ 5369127U;
    float2 _S918 = (float2)0.0f;
    int sampleIndex_2 = int(0);
    float2 noiseValues_0 = _S908;
    float2 s_diff_noiseValues_0 = _S918;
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
        if(_S910)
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
                s_diff_position_2 = _S913;
            }
            seed_20 = params_2.Seed_0;
        }
        else
        {
            if(_S912)
            {
                bool _S919 = sampleIndex_2 == int(0);
                if(_S919)
                {
                    basis_12 = 0U;
                }
                else
                {
                    basis_12 = 1U;
                }
                if(_S919)
                {
                    position_6 = _S915;
                }
                else
                {
                    position_6 = _S917;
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
                uint _S920 = basis_12;
                uint _S921 = fractal_2;
                basis_12 = params_2.BasisType_0;
                fractal_2 = _S920;
                position_6 = position_7;
                seed_20 = _S921;
            }
            else
            {
                if(_S914)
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
                    uint _S922 = fractal_2;
                    fractal_2 = 0U;
                    seed_20 = _S922;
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
        DiffPair_vectorx3Cfloatx2C3x3E_0 _S923 = { position_6, s_diff_position_2 };
        DiffPair_float_0 _S924 = s_fwd_TextureNoise_Noise_0(_S923, basis_12, fractal_2, seed_20, _S911, 0.0f, derivativeFootprint_2 * positionScale_0);
        noiseValues_0[sampleIndex_2] = _S924.primal_0;
        s_diff_noiseValues_0[sampleIndex_2] = _S924.differential_0;
        sampleIndex_2 = sampleIndex_2 + int(1);
    }
    float s_diff_value_4;
    switch(params_2.Kind_0)
    {
    case 11U:
        {
            DiffPair_vectorx3Cfloatx2C2x3E_0 _S925 = { dpuv_1.primal_0, dpuv_1.differential_0 };
            DiffPair_float_0 _S926 = s_fwd_ProceduralTexture_GeometricMask_0(params_2, _S925);
            positionScale_0 = _S926.primal_0;
            s_diff_value_4 = _S926.differential_0;
            break;
        }
    case 1U:
        {
            float _S927 = floor(params_2.RingCount_0 + 0.5f);
            DiffPair_float_0 _S928 = { (dpuv_1.primal_0.x * _S927 + noiseValues_0.x * params_2.Turbulence_0) * 2.0f * 3.14159274101257324f, (dpuv_1.differential_0.x * _S927 + s_diff_noiseValues_0.x * params_2.Turbulence_0) * 2.0f * 3.14159274101257324f };
            DiffPair_float_0 _S929 = NoiseSecantSinForward_0(_S928);
            DiffPair_float_0 _S930 = { 0.5f + 0.5f * _S929.primal_0, _S929.differential_0 * 0.5f };
            DiffPair_float_0 _S931 = { 0.60000002384185791f, 0.0f };
            DiffPair_float_0 _S932 = NoiseSecantPowForward_0(_S930, _S931);
            positionScale_0 = _S932.primal_0;
            s_diff_value_4 = _S932.differential_0;
            break;
        }
    case 2U:
        {
            DiffPair_vectorx3Cfloatx2C2x3E_0 _S933 = { dpuv_1.primal_0 - 0.5f, dpuv_1.differential_0 };
            DiffPair_float_0 _S934 = s_fwd_length_impl_0(_S933);
            DiffPair_float_0 _S935 = { _S934.primal_0 * params_2.RingCount_0 * 2.0f + noiseValues_0.x * params_2.Turbulence_0 * 0.5f, _S934.differential_0 * params_2.RingCount_0 * 2.0f + s_diff_noiseValues_0.x * params_2.Turbulence_0 * 0.5f };
            DiffPair_float_0 _S936 = _d_frac_0(_S935);
            DiffPair_float_0 _S937 = { 0.0f, 0.0f };
            DiffPair_float_0 _S938 = { 0.80000001192092896f, 0.0f };
            DiffPair_float_0 _S939 = { _S936.primal_0, _S936.differential_0 };
            DiffPair_float_0 _S940 = NoiseSecantSmoothForward_0(_S937, _S938, _S939);
            DiffPair_float_0 _S941 = { 0.85000002384185791f, 0.0f };
            DiffPair_float_0 _S942 = { 1.0f, 0.0f };
            DiffPair_float_0 _S943 = NoiseSecantSmoothForward_0(_S941, _S942, _S939);
            float _S944 = 1.0f - _S943.primal_0;
            float _S945 = _S940.differential_0 * _S944 + (0.0f - _S943.differential_0) * _S940.primal_0;
            positionScale_0 = _S940.primal_0 * _S944;
            s_diff_value_4 = _S945;
            break;
        }
    case 3U:
        {
            DiffPair_float_0 _S946 = { noiseValues_0.x * 0.60000002384185791f + noiseValues_0.y * 0.40000000596046448f, s_diff_noiseValues_0.x * 0.60000002384185791f + s_diff_noiseValues_0.y * 0.40000000596046448f };
            DiffPair_float_0 _S947 = NoiseSecantSaturateForward_0(_S946);
            if((_S947.primal_0) > 0.62000000476837158f)
            {
                positionScale_0 = 1.0f;
                s_diff_value_4 = 0.0f;
            }
            else
            {
                if((_S947.primal_0) < 0.30000001192092896f)
                {
                    positionScale_0 = 0.0f;
                    s_diff_value_4 = 0.0f;
                }
                else
                {
                    positionScale_0 = _S947.primal_0;
                    s_diff_value_4 = _S947.differential_0;
                }
            }
            break;
        }
    case 4U:
        {
            bool _S948 = (params_2.Tileable_0) != 0U;
            int period_17;
            if(_S948)
            {
                period_17 = NoiseSecantMax_0(int(1), int(floor(params_2.Frequency_0 + 0.5f)));
            }
            else
            {
                period_17 = int(0);
            }
            if(_S948)
            {
                positionScale_0 = float(period_17);
            }
            else
            {
                positionScale_0 = params_2.Frequency_0;
            }
            DiffPair_vectorx3Cfloatx2C3x3E_0 _S949 = { p_1 * positionScale_0, s_diff_p_0 * positionScale_0 };
            DiffPair_vectorx3Cfloatx2C2x3E_0 _S950 = s_fwd_TextureNoise_Worley_0(_S949, params_2.Seed_0, period_17);
            DiffPair_float_0 _S951 = { (_S950.primal_0.y - _S950.primal_0.x) * 3.0f, (_S950.differential_0.y - _S950.differential_0.x) * 3.0f };
            DiffPair_float_0 _S952 = NoiseSecantSaturateForward_0(_S951);
            positionScale_0 = _S952.primal_0;
            s_diff_value_4 = _S952.differential_0;
            break;
        }
    case 5U:
        {
            float2 _S953 = float2(int2(params_2.BricksX_0, params_2.BricksY_0));
            float2 brick_0 = dpuv_1.primal_0 * _S953;
            float2 _S954 = dpuv_1.differential_0 * _S953;
            float _S955 = brick_0.y;
            int row_0 = int(floor(_S955));
            float shifted_0 = brick_0.x + float(row_0 & int(1)) * 0.5f;
            DiffPair_float_0 _S956 = { shifted_0, _S954.x };
            DiffPair_float_0 _S957 = _d_frac_0(_S956);
            DiffPair_float_0 _S958 = { _S955, _S954.y };
            DiffPair_float_0 _S959 = _d_frac_0(_S958);
            DiffPair_float_0 _S960 = { _S957.primal_0, _S957.differential_0 };
            DiffPair_float_0 _S961 = { 1.0f - _S957.primal_0, 0.0f - _S957.differential_0 };
            DiffPair_float_0 _S962 = NoiseSecantMinForward_0(_S960, _S961);
            DiffPair_float_0 _S963 = { 0.0f, 0.0f };
            DiffPair_float_0 _S964 = { params_2.Mortar_0 * float(params_2.BricksX_0) * 0.5f, 0.0f };
            DiffPair_float_0 _S965 = { _S962.primal_0, _S962.differential_0 };
            DiffPair_float_0 _S966 = NoiseSecantSmoothForward_0(_S963, _S964, _S965);
            DiffPair_float_0 _S967 = { _S959.primal_0, _S959.differential_0 };
            DiffPair_float_0 _S968 = { 1.0f - _S959.primal_0, 0.0f - _S959.differential_0 };
            DiffPair_float_0 _S969 = NoiseSecantMinForward_0(_S967, _S968);
            DiffPair_float_0 _S970 = { params_2.Mortar_0 * float(params_2.BricksY_0) * 0.5f, 0.0f };
            DiffPair_float_0 _S971 = { _S969.primal_0, _S969.differential_0 };
            DiffPair_float_0 _S972 = NoiseSecantSmoothForward_0(_S963, _S970, _S971);
            DiffPair_float_0 _S973 = { _S966.primal_0, _S966.differential_0 };
            DiffPair_float_0 _S974 = { _S972.primal_0, _S972.differential_0 };
            DiffPair_float_0 _S975 = NoiseSecantMinForward_0(_S973, _S974);
            int _S976 = TextureNoise_Wrap_0(int(floor(shifted_0)), NoiseSecantMax_0(params_2.BricksX_0, int(1)));
            int _S977 = TextureNoise_Wrap_0(row_0, NoiseSecantMax_0(params_2.BricksY_0, int(1)));
            float _S978 = 0.60000002384185791f + 0.40000000596046448f * TextureNoise_Unit_0(TextureNoise_Hash3_0(int3(_S976, _S977, int(0)), params_2.Seed_0));
            float _S979 = _S975.primal_0 * _S978;
            float _S980 = 0.85000002384185791f + 0.15000000596046448f * noiseValues_0.x;
            float _S981 = _S975.differential_0 * _S978 * _S980 + s_diff_noiseValues_0.x * 0.15000000596046448f * _S979;
            positionScale_0 = _S979 * _S980;
            s_diff_value_4 = _S981;
            break;
        }
    case 6U:
        {
            float _S982 = float(params_2.BricksX_0);
            if(((int(floor(dpuv_1.primal_0.x * _S982)) + int(floor(dpuv_1.primal_0.y * _S982))) & int(1)) != int(0))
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
            DiffPair_float_0 _S983 = { noiseValues_0.x, s_diff_noiseValues_0.x };
            DiffPair_float_0 _S984 = { noiseValues_0.y, s_diff_noiseValues_0.y };
            DiffPair_float_0 _S985 = { params_2.Choppiness_0, 0.0f };
            DiffPair_float_0 _S986 = _d_lerp_1(_S983, _S984, _S985);
            if((params_2.Choppiness_0) < 0.0f)
            {
                _S909 = true;
            }
            else
            {
                _S909 = (params_2.Choppiness_0) > 1.0f;
            }
            DiffPair_float_0 _S987 = { _S986.primal_0, _S986.differential_0 };
            DiffPair_float_0 _S988 = NoiseSaturateRangeForward_0(_S987, _S909);
            positionScale_0 = _S988.primal_0;
            s_diff_value_4 = _S988.differential_0;
            break;
        }
    case 8U:
        {
            float _S989 = 1.0f - params_2.Coverage_0;
            float _S990 = params_2.CloudSoftness_0 * 0.5f;
            DiffPair_float_0 _S991 = { _S989 - _S990, 0.0f };
            DiffPair_float_0 _S992 = { _S989 + _S990, 0.0f };
            DiffPair_float_0 _S993 = { noiseValues_0.x * 0.64999997615814209f + (1.0f - noiseValues_0.y) * 0.34999999403953552f, s_diff_noiseValues_0.x * 0.64999997615814209f + (0.0f - s_diff_noiseValues_0.y) * 0.34999999403953552f };
            DiffPair_float_0 _S994 = NoiseSecantSmoothForward_0(_S991, _S992, _S993);
            positionScale_0 = _S994.primal_0;
            s_diff_value_4 = _S994.differential_0;
            break;
        }
    default:
        {
            float _S995 = s_diff_noiseValues_0.x;
            positionScale_0 = noiseValues_0.x;
            s_diff_value_4 = _S995;
            break;
        }
    }
    DiffPair_float_0 _S996 = { params_2.Contrast_0, 0.0f };
    DiffPair_float_0 _S997 = { params_2.Bias_0, 0.0f };
    DiffPair_float_0 _S998 = { (positionScale_0 - 0.5f) * params_2.Contrast_0 + 0.5f + params_2.Bias_0, s_diff_value_4 * params_2.Contrast_0 };
    DiffPair_float_0 _S999 = NoiseSaturateRangeForward_0(_S998, (0.5f * NoiseSecantAbsForward_0(_S996).primal_0 + NoiseSecantAbsForward_0(_S997).primal_0) > 0.5f);
    DiffPair_float_0 _S1000 = { _S999.primal_0, _S999.differential_0 };
    return _S1000;
}

float3 ProceduralTextureValueGradient_0(ProceduralTexture_Parameters_0 params_3, float2 uv_1, float2 footprint_4)
{
    bool _S1001;
    if((params_3.Kind_0) == 0U)
    {
        if((params_3.BasisType_0) == 0U)
        {
            _S1001 = true;
        }
        else
        {
            _S1001 = (params_3.BasisType_0) == 1U;
        }
    }
    else
    {
        _S1001 = false;
    }
    if(_S1001)
    {
        if((params_3.Fractal_0) == 6U)
        {
            _S1001 = true;
        }
        else
        {
            _S1001 = (params_3.Fractal_0) == 0U;
        }
    }
    else
    {
        _S1001 = false;
    }
    [branch]
    if(_S1001)
    {
        float3 _S1002 = LatticeTextureValueGradient_0(params_3, uv_1, footprint_4);
        return _S1002;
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
        bool _S1003 = axis_0 == int(0);
        float2 direction_0;
        if(_S1003)
        {
            direction_0 = float2(1.0f, 0.0f);
        }
        else
        {
            direction_0 = float2(0.0f, 1.0f);
        }
        float halfStep_0;
        if(_S1003)
        {
            halfStep_0 = footprint_4.x;
        }
        else
        {
            halfStep_0 = footprint_4.y;
        }
        NoiseSecantHalfStep_0 = halfStep_0;
        DiffPair_vectorx3Cfloatx2C2x3E_0 _S1004 = { uv_1, direction_0 };
        DiffPair_float_0 evaluated_0 = s_fwd_ProceduralTexture_Scalar_0(params_3, _S1004, halfStep_0);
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
