// Assembled by test_froxel_sun_grid_motion.py. Orthographic camera looks +Z,
// moving in Y. A slab centered on slice 24 has exactly the same Z coordinate
// in previous camera space, so bilinear XY is the trilinear lookup for it.
static const uint W=128,H=64,K=24;
static const uint4 FroxelExtent=uint4(W,H,32,0);
static const float4 CloudTrace=float4(2000,0,1,1);
static const float CloudSolarRadius=.00465;
static const float4 FogDepth=float4(.5,128,8,.9);
static bool oracle;
RWStructuredBuffer<float2> HistoryRead : register(u4);
RWStructuredBuffer<float2> HistoryWrite : register(u5);
static float4x4 PrevViewProjection;
static float4 PrevCameraPosition,FroxelHistoryGrid;
bool CloudSunGridMatches(float3 sun){return !oracle;}
float CloudShaftFeatureWidth(){return 14;}
float2 CloudHeightBounds(){return float2(L0.x,L1.y);}
float CloudMarchOpticalDepth(float3 p,float3 sun,float distance,float angle){
    float2 foot=p.xz+(L0.x-p.y)*CloudSunLight.xy;
    return (max(0,L0.y-max(p.y,L0.x))*DensityAtFoot(foot,0)
           +max(0,L1.y-max(p.y,L1.x))*DensityAtFoot(foot,1))*length(float3(CloudSunLight.xy,1));
}
@CLOUD_PATH@
float SliceToDistance(uint z){return FogDepth.x*exp2(float(z)*FogDepth.z/FroxelExtent.z);}
@CLOUD_VIS@
@HISTORY_UV@
float2 Fetch(int2 pixel){
    pixel=clamp(pixel,0,int2(W-1,H-1));return HistoryRead[pixel.x+W*pixel.y];
}
float2 ReadHistory(float2 uv){
    float2 p=uv*FroxelExtent.xy-.5;int2 b=int2(floor(p));float2 f=frac(p);
    return lerp(lerp(Fetch(b),Fetch(b+int2(1,0)),f.x),lerp(Fetch(b+int2(0,1)),Fetch(b+1),f.x),f.y);
}
float Blend(float raw,float prior){
    float4 current=raw,history=prior;
    @HISTORY_BLEND@
    return current.x;
}
[numthreads(64,1,1)] void Probe(uint3 gid : SV_DispatchThreadID){
    uint i=gid.x;uint3 id=uint3(i%W,i/W,K);float2 uv=(id.xy+.5)/float2(W,H);
    float width=620,height=78,dist=.5*(SliceToDistance(K)+SliceToDistance(K+1));
    float3 center=Eye.xyz+float3((uv.x-.5)*width,(.5-uv.y)*height,dist);
    PrevCameraPosition=float4(Eye.x,Eye.w,Eye.z,1);
    PrevViewProjection=float4x4(2/width,0,0,0, 0,2/height,0,0, 0,0,-.001,0,
                       -2*Eye.x/width,-2*Eye.w/height,1+Eye.z*.001,1);
    float ratio=exp2(FogDepth.z/FroxelExtent.z),c0=.5*FogDepth.x*ratio,c1=c0*(1+ratio);
    FroxelHistoryGrid=float4(c0,c1,1/(c1-c0),FroxelExtent.z/FogDepth.z);
    float3 tuv;bool usable=TryFroxelHistory(center,tuv);
    // Reference & both layouts use the same midpoint. This removes stochastic
    // noise, but preserves the production path, count, exponential weighting,
    // sample footprint and the camera-dependent sample positions.
    float3 ray=float3(0,0,1),sun=normalize(float3(CloudSunLight.x,1,CloudSunLight.y));
    oracle=false;float raw=FroxelCloudVisibility(id,center,ray,dist,sun,.5,.012);
    oracle=true;float exact=FroxelCloudVisibility(id,center,ray,dist,sun,.5,.012);
    // Infinite-thin opaque rectangle at y=86 moving transversely through the
    // light path. It is active through frame 29 and clears the scene on 30.
    float2 hit=center.xz+(86-center.y)*CloudSunLight.xy;
    bool blocked=Tag.z!=0 && Tag.x>=21 && Tag.x<30 && center.y<86
         && abs(hit.x-(490+4*min(Tag.x-21,5u)))<118 && abs(hit.y+72)<125;
    raw*=!blocked;exact*=!blocked;
    float old=raw,experiment=raw;
    if(usable && Tag.x){
        float2 h=ReadHistory(tuv.xy);
        old=Blend(raw,h.x);
        // Offline candidate only: symmetric lower RGB bound expedites reopening.
        experiment=Blend(raw,max(h.y,raw*.5));
    }
    float2 stored=f16tof32(f32tof16(float2(old,experiment)));
    if(Tag.w==0)HistoryWrite[i]=stored;
    Result[i]=float4(raw,stored,exact);
    Result[W*H+i]=float4(blocked,usable,usable?abs(tuv.z*FroxelExtent.z-(K+.5)):0,center.y);
}
