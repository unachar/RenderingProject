// Standalone lossless dielectric interface + homogeneous absorbing water.
// Input consists of separately resolved rays: never pass already fogged
// SceneColor. Depth ownership, incident side, ray provenance and metric
// submerged segment length are provided by the caller, not inferred here.
// Compile strict binary32 (-Gis). Zero or finite *normal* floats are accepted;
// subnormal input is refused rather than varying with denormal/FTZ policy.
struct PlanetWaterQuery {
    float4 Depth; // opaque reverse Z (zero may be clear), water far, water near, zero
    uint4 Meta; // from air=0/water=1, reflection present=1, transmitted absent=0/submerged=1/exterior=2, zero
    float4 IncidentAir; // propagation toward interface, air IOR
    float4 NormalWater; // normal points from water to air, water IOR
    float4 ReflectedDirection;
    float4 ReflectedRadiance; // on the incident side, at interface
    float4 TransmittedDirection;
    float4 TransmittedRadiance; // unfogged submerged receiver OR resolved exterior ray at interface
    float4 AbsorptionLength; // per metre (RGB), actual submerged path in metres
    float4 FrontScattering;
    float4 FrontTransmittance; // camera to water interface only
};
struct PlanetWaterPixel {float4 Surface; float4 Scene;};
StructuredBuffer<PlanetWaterQuery> PlanetWaterQueries : register(t0);
RWStructuredBuffer<PlanetWaterPixel> PlanetWaterPixels : register(u0);
RWStructuredBuffer<uint> PlanetWaterStatus : register(u1);

// Keep numeric values in sync with PlanetWaterCompose::Status. Rejection never
// overwrites radiance. In particular a foreground tie retains its opaque color.
static const uint WOk=0, WOccluded=1, WAmbiguous=2, WInvalid=3, WUncertain=4;
static const uint WMissing=5, WBadRay=6, WPath=7, WRange=8;
bool WaterInput(float x) {
    uint a=asuint(x)&0x7fffffffu;
    return a==0 || (a>=0x00800000u && a<0x7f800000u);
}
bool WaterVec(float3 v) {return WaterInput(v.x)&&WaterInput(v.y)&&WaterInput(v.z);}
bool WaterRGB(float3 v) {return WaterVec(v)&&all(v>=0);}
bool WaterFiniteRGB(float3 v) {return all((asuint(v)&0x7fffffffu)<0x7f800000u)&&all(v>=0);}
bool WaterUnit(float3 v,out float3 u) {
    u=0;
    if(!WaterVec(v)) return false;
    const float m=max(abs(v.x),max(abs(v.y),abs(v.z)));
    if(m==0) return false;
    float3 w=v/m;
    u=w/sqrt(dot(w,w));
    return true;
}
bool WaterSameRay(float3 v,float3 expected) {
    float3 u;
    if(!WaterUnit(v,u)) return false;
    // Rounding of transmitted directions is largest near critical incidence;
    // this is a small absolute direction-vector error, not a screen UV radius.
    float3 diff=u-expected;
    return dot(diff,diff)<=1e-10f;
}
float WaterAttenuate(float radiance,float sigma,float metres) {
    if(radiance==0 || sigma==0 || metres==0) return radiance;
    float tau=sigma*metres;
    // Even FLT_MAX * exp(-256) rounds to zero in binary32. Four smaller
    // products preserve bright transmitted radiance when exp(-tau) alone
    // would have underflowed; no artificial minimum transmission.
    if(tau>=256.0f) return 0;
    float k=exp(-.25f*tau);
    precise float a=radiance*k; precise float b=a*k;
    precise float c=b*k; return c*k;
}
float2 WaterPolarized(float a,float b) {
    float sum=a+b;
    float amp=(a-b)/sum;
    return float2(amp*amp,4.0f*(a/sum)*(b/sum));
}
uint PlanetWaterCompose(PlanetWaterQuery q,out PlanetWaterPixel pixel) {
    pixel=(PlanetWaterPixel)0;
    if(!WaterVec(q.Depth.xyz)||asuint(q.Depth.w)!=0u||q.Depth.x<0||
       q.Depth.x>1||q.Depth.y<=0||q.Depth.y>q.Depth.z||q.Depth.z>1) return WInvalid;
    if(q.Depth.x>=q.Depth.z) return WOccluded;
    if(q.Depth.x>=q.Depth.y) return WAmbiguous;
    if(q.Meta.x>1 || q.Meta.y>1 || q.Meta.z>2 || q.Meta.w!=0 ||
       !WaterRGB(q.FrontScattering.xyz)||!WaterRGB(q.FrontTransmittance.xyz)||
       any(q.FrontTransmittance.xyz>1)) return WInvalid;
    float3 i,n;
    if(!WaterUnit(q.IncidentAir.xyz,i)||!WaterUnit(q.NormalWater.xyz,n)||
       !WaterInput(q.IncidentAir.w)||!WaterInput(q.NormalWater.w)||
       q.IncidentAir.w<1||q.IncidentAir.w>4||q.NormalWater.w<1||q.NormalWater.w>4) return WInvalid;
    bool above=q.Meta.x==0u;
    float ni=above?q.IncidentAir.w:q.NormalWater.w;
    float nt=above?q.NormalWater.w:q.IncidentAir.w;
    if(!above) n=-n;
    static const float guard=8.0f*1.1920928955078125e-7f;
    float ci=-dot(i,n);
    if(ci<0) return ci < -guard ? WInvalid : WUncertain;
    ci=min(ci,1.0f);
    float3 rd;
    if(!WaterUnit(i+2.0f*ci*n,rd)) return WInvalid;
    float3 td=i;
    float r=0,t=1;
    float eta=ni/nt;
    if(ni!=nt) {
        float3 binormal=cross(i,n);
        float sinT=eta*min(length(binormal),1.0f);
        if(ni>nt && sinT>=1.0f-guard) {
            if(sinT<=1.0f+guard) return WUncertain;
            r=1; t=0;
        } else if(ci==0) { r=1; t=0; }
        else {
            float ct=sqrt((1.0f-sinT)*(1.0f+sinT));
            if(!WaterUnit(eta*cross(n,binormal)-ct*n,td)) return WInvalid;
            float2 st=.5f*(WaterPolarized(ni*ci,nt*ct)+WaterPolarized(nt*ci,ni*ct));
            r=st.x; t=min(1.0f,st.y);
        }
    }
    float3 reflected=0, transmitted=0;
    if(r>0) {
        if(q.Meta.y==0) return WMissing;
        if(!WaterSameRay(q.ReflectedDirection.xyz,rd)) return WBadRay;
        if(!WaterRGB(q.ReflectedRadiance.xyz)) return WInvalid;
        reflected=q.ReflectedRadiance.xyz;
    }
    if(t>0) {
        if(q.Meta.z==0) return WMissing;
        if(q.Meta.z!=(above?1u:2u)) return WPath;
        if(!WaterSameRay(q.TransmittedDirection.xyz,td)) return WBadRay;
        if(!WaterRGB(q.TransmittedRadiance.xyz)) return WInvalid;
        transmitted=q.TransmittedRadiance.xyz;
        if(above) {
            if(!WaterRGB(q.AbsorptionLength.xyz)||!WaterInput(q.AbsorptionLength.w)||q.AbsorptionLength.w<0) return WInvalid;
            transmitted=float3(WaterAttenuate(transmitted.x,q.AbsorptionLength.x,q.AbsorptionLength.w),
                               WaterAttenuate(transmitted.y,q.AbsorptionLength.y,q.AbsorptionLength.w),
                               WaterAttenuate(transmitted.z,q.AbsorptionLength.z,q.AbsorptionLength.w));
        }
    }
    // L/n² invariant for source -> camera transmission. Do not apply to reflected light.
    float3 surface=r*reflected+(t*(eta*eta))*transmitted;
    float3 scene=q.FrontScattering.xyz+q.FrontTransmittance.xyz*surface;
    if(!WaterFiniteRGB(surface)||!WaterFiniteRGB(scene)) return WRange;
    pixel.Surface=float4(surface,1); pixel.Scene=float4(scene,1);
    return WOk;
}
[numthreads(64,1,1)]
void DispatchPlanetWaterComposite(uint3 id : SV_DispatchThreadID) {
    uint ni,si,no,so,ns,ss;
    PlanetWaterQueries.GetDimensions(ni,si); PlanetWaterPixels.GetDimensions(no,so); PlanetWaterStatus.GetDimensions(ns,ss);
    if(id.y!=0 || id.z!=0 || id.x>=min(ni,min(no,ns))) return;
    PlanetWaterPixel pixel;
    uint result=PlanetWaterCompose(PlanetWaterQueries[id.x],pixel);
    if(result==WOk) PlanetWaterPixels[id.x]=pixel;
    PlanetWaterStatus[id.x]=result;
}
