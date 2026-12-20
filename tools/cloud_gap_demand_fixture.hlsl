// Runtime-varying inputs for the production gap, density, phase and shaft-path functions.
// Only the underlying grid and direct cloud lookup are analytic stand-ins.
static uint boundsCalls, visibilityCalls, directCalls, gridCalls, layerReads, mode, gridMode;
static uint4 CloudQuality;
static float4 CloudSunSampling, SkySunDirection, CloudLighting, CloudTemporal, AtmosphereParams0, AtmosphereParams1;
static float4 AtmosphereColor0, AtmosphereColor1, HeightFogParams4, LightColors[1];
static const float4 CloudExtent = float4(32,16,16,8), CloudSunGrid = float4(0,0,70,140), CloudSunLight = 20;
static const float4 CloudTrace = float4(500,0,1,1), CloudShape = 1;
static const float CloudSolarRadius = 0.00465;
int CloudSunIndex() { return mode == 19 ? -1 : 0; }
float4 GetSunColor(int i) { ++layerReads; return i==0 ? LightColors[0] : float4(7, -9, 3, -4); }
float2 CloudHeightBounds() { ++boundsCalls; return float2(70,140); }
bool CloudSunGridMatches(float3 sun) { return gridMode != 0; }
float CloudSunDepthScale() { return 1; }
float CloudShaftFeatureWidth() { return 4; }
float3 CloudSunGridCoord(float3 p) { return float3(p.xz*0.035+0.5, 0.5); }
float CloudShaftGridConfidence(float2 uv, float width)
{
    return gridMode == 1 ? 1 : saturate(1.5 - 2*abs(uv.x-.5));
}
float CloudShaftColumnVisibility(float3 uv, float width, inout float weight)
{
    ++gridCalls;
    return saturate(uv.x*.75 + .125);
}
float CloudMarchOpticalDepth(float3 p, float3 sun, float distance, float cone)
{
    ++directCalls;
    return 2*saturate(0.5 + .015*p.x - .025*p.z);
}

/* PRODUCTION FUNCTIONS */

RWStructuredBuffer<uint4> Out : register(u0);
[numthreads(64,1,1)] void main(uint3 id : SV_DispatchThreadID)
{
    uint pixel = id.x % 512;
    mode = (id.x/512)%GAP_CASES;
    gridMode = id.x/(512*GAP_CASES);
    float2 uv = (float2(pixel%32, pixel/32) + .5) / float2(32,16);
    float3 eye = float3(25*uv.x-12, 2*uv.y, 0);
    float3 ray = normalize(float3((uv.x-.5)*1.5, uv.y-.125, 1));
    float receiver = 8 + 50*uv.y;
    float opacity = mode == 20 ? .00099 : lerp(.001, 1, uv.y);
    CloudQuality = uint4(32,8,mode == 23 ? 1 : 0,3);
    CloudSunSampling = float4(64,24,2*(12+(pixel%9)),0);
    CloudTemporal = float4(0, 0, 0, mode == 18 ? 0 : .9);
    CloudLighting.w = pixel%3 == 0 ? 0 : (pixel%3 == 1 ? .5 : 1);
    SkySunDirection = mode == 22 ? float4(0,-1,0,1) : float4(.15, .7, .4, 1);
    HeightFogParams4 = float4(0, mode == 21 ? 100 : 1, 0,0);
    AtmosphereParams0 = float4(1,.42,.075,.36);
    AtmosphereParams1 = float4(.018,.22,.76,.03);
    AtmosphereColor0 = float4(.46,.62,1,.55);
    AtmosphereColor1 = float4(1,.82,.56,.1);
    LightColors[0] = float4(.83,.96,1.2,1);
    if (mode==1) AtmosphereParams0.w = 0;
    if (mode==2) AtmosphereParams0.w = -4;
    if (mode==3) AtmosphereParams1.w = 0;
    if (mode==4) AtmosphereParams1.w = -4;
    if (mode==5) LightColors[0].w = 0;
    if (mode==6) LightColors[0].rgb = float3(-1,-2,-.01);
    if (mode==7) LightColors[0].w = -.5;
    if (mode==8) AtmosphereParams0.yz = float2(-1,0);
    if (mode==9) { AtmosphereColor0.rgb=0; AtmosphereColor1.rgb=0; }
    if (mode==10) { // One nonzero channel; never gate based on intensity alone.
        LightColors[0]=float4(-.125,1,0,-1);
    }
    if (mode==11) AtmosphereParams0.w = 1e-14;
    if (mode==12) AtmosphereParams1.y = 0; // zero extinction still integrates density.
    if (mode==13) { AtmosphereColor0.rgb=float3(-4,-6,-8); AtmosphereParams0.z=0; }
    if (mode==14) { AtmosphereColor0.rgb=float3(-4,0,-8); AtmosphereParams0.z=0; AtmosphereParams0.w=0; }
    if (mode==15) { AtmosphereColor0.rgb=-4; AtmosphereColor1.rgb=-1; LightColors[0].w=0; }
    if (mode==16) AtmosphereParams1.y = -8;
    if (mode==17) AtmosphereParams0.y=0;
    if (mode==24) { AtmosphereParams0.z=0; LightColors[0].rgb=float3(0,0,1e-9); }
    if (mode==25) { AtmosphereParams1.y=15; AtmosphereParams0.w=4; }
    if (mode==26) { AtmosphereParams1.x=100; AtmosphereParams1.y=0; }
    if (mode==27) { AtmosphereParams0.w=0; AtmosphereColor0.rgb=-4; AtmosphereColor1.rgb=-1; }
    // Finite controls outside the editor range can overflow the old integral. Do not turn
    // an invalid result into black just because the colour or final mass scale is zero.
    if (mode==28) { LightColors[0].w=0; AtmosphereParams0.w=2e38; AtmosphereParams1=float4(0,0,0,1e38); }
    if (mode==29) { AtmosphereParams0.w=3e38; AtmosphereParams1=float4(0,0,0,0); }
    if (mode==30) { LightColors[0].w=0; AtmosphereParams0.w=2e36; AtmosphereParams1=float4(0,0,0,20); }
    if (mode==31) { // Product of density and scale underflows, but multiplying by length first retains radiance.
        ray=float3(1,0,0); receiver=1e18; AtmosphereParams0.w=1e-27; AtmosphereParams1=float4(0,0,0,1e-23);
    }
    float3 gap = CloudGapScattering(eye,ray,receiver,opacity,uv);
    Out[2*id.x]=uint4(asuint(gap),layerReads);
    Out[2*id.x+1]=uint4(boundsCalls,visibilityCalls,directCalls,gridCalls);
}
