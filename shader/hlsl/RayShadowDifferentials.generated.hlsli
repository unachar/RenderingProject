// Generated from shader/slang/RayShadowDifferentials.slang. Do not edit.
#ifndef RAY_SHADOW_DIFFERENTIALS_INCLUDED
#define RAY_SHADOW_DIFFERENTIALS_INCLUDED

namespace RayShadowDifferentials
{
struct DiffPair_vectorx3Cfloatx2C2x3E_0
{
    float2 primal_0;
    float2 differential_0;
};

void _d_dot_0(inout DiffPair_vectorx3Cfloatx2C2x3E_0 dpx_0, inout DiffPair_vectorx3Cfloatx2C2x3E_0 dpy_0, float dOut_0)
{
    float2 x_d_result_0;
    x_d_result_0[int(0)] = dpy_0.primal_0[int(0)] * dOut_0;
    float2 y_d_result_0;
    y_d_result_0[int(0)] = dpx_0.primal_0[int(0)] * dOut_0;
    x_d_result_0[int(1)] = dpy_0.primal_0[int(1)] * dOut_0;
    y_d_result_0[int(1)] = dpx_0.primal_0[int(1)] * dOut_0;
    dpx_0.primal_0 = dpx_0.primal_0;
    dpx_0.differential_0 = x_d_result_0;
    dpy_0.primal_0 = dpy_0.primal_0;
    dpy_0.differential_0 = y_d_result_0;
    return;
}

struct DiffPair_float_0
{
    float primal_0;
    float differential_0;
};

struct DiffPair_vectorx3Cfloatx2C4x3E_0
{
    float4 primal_0;
    float4 differential_0;
};

DiffPair_vectorx3Cfloatx2C4x3E_0 s_fwd_OffsetHomogeneousDepth_0(float4 world_0, float4 depthRow_0, DiffPair_float_0 dpdepthOffset_0)
{
    DiffPair_vectorx3Cfloatx2C4x3E_0 _S1 = { world_0 + dpdepthOffset_0.primal_0 * depthRow_0, dpdepthOffset_0.differential_0 * depthRow_0 };
    return _S1;
}

float3 RayDepthDirection_0(float4 farPoint_0, float4 depthRow_1)
{
    DiffPair_float_0 _S2 = { 0.0f, 1.0f };
    DiffPair_vectorx3Cfloatx2C4x3E_0 _S3 = s_fwd_OffsetHomogeneousDepth_0(farPoint_0, depthRow_1, _S2);
    return normalize(_S3.differential_0.xyz * _S3.primal_0.w - _S3.primal_0.xyz * _S3.differential_0.w);
}

struct DiffPair_vectorx3Cfloatx2C3x3E_0
{
    float3 primal_0;
    float3 differential_0;
};

void s_bwd_prop_dot_0(inout DiffPair_vectorx3Cfloatx2C2x3E_0 _S4, inout DiffPair_vectorx3Cfloatx2C2x3E_0 _S5, float _S6)
{
    _d_dot_0(_S4, _S5, _S6);
    return;
}

void s_bwd_prop_PlaneXY_0(float4 frustum_0, float2 normalXY_0, inout DiffPair_vectorx3Cfloatx2C3x3E_0 dpuvWithConstant_0, float _s_dOut_0)
{
    float2 _S7 = frustum_0.zw;
    float2 _S8 = frustum_0.xy;
    float2 _S9 = dpuvWithConstant_0.primal_0.xy * _S7 + dpuvWithConstant_0.primal_0.z * _S8;
    float2 _S10 = (float2)0.0f;
    DiffPair_vectorx3Cfloatx2C2x3E_0 _S11;
    _S11.primal_0 = normalXY_0;
    _S11.differential_0 = _S10;
    DiffPair_vectorx3Cfloatx2C2x3E_0 _S12;
    _S12.primal_0 = _S9;
    _S12.differential_0 = _S10;
    s_bwd_prop_dot_0(_S11, _S12, _s_dOut_0);
    float2 _S13 = _S8 * _S12.differential_0;
    float2 _S14 = _S7 * _S12.differential_0;
    float3 _S15 = float3(_S14[int(0)], _S14[int(1)], _S13[int(0)] + _S13[int(1)]);
    dpuvWithConstant_0.primal_0 = dpuvWithConstant_0.primal_0;
    dpuvWithConstant_0.differential_0 = _S15;
    return;
}

void s_bwd_PlaneXY_0(float4 _S16, float2 _S17, inout DiffPair_vectorx3Cfloatx2C3x3E_0 _S18, float _S19)
{
    s_bwd_prop_PlaneXY_0(_S16, _S17, _S18, _S19);
    return;
}

float3 SigmaPlaneCoefficients_0(float4 frustum_1, float2 normalXY_1)
{
    float3 _S20 = (float3)0.0f;
    DiffPair_vectorx3Cfloatx2C3x3E_0 uvWithConstant_0;
    uvWithConstant_0.primal_0 = float3(0.0f, 0.0f, 0.0f);
    uvWithConstant_0.differential_0 = _S20;
    s_bwd_PlaneXY_0(frustum_1, normalXY_1, uvWithConstant_0, 1.0f);
    return uvWithConstant_0.differential_0;
}

float3 RayDirection(float4 farPoint, float4 depthRow)
{
    return RayDepthDirection_0(farPoint, depthRow);
}

float3 PlaneCoefficients(float4 frustum, float2 normalXY)
{
    return SigmaPlaneCoefficients_0(frustum, normalXY);
}
}
#endif
