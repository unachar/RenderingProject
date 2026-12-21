// Geometry-history attribution experiment, not a production ray query.
// Registers, the real cloud writer/lookup, TryFroxelHistory and Blend are from
// the R14 fixture. Fourth history lane stores a geometric bit, not cloud RGB.
bool CastAt(float3 world, uint f, uint mode)
{
    if (mode == 0 || mode == 1) return false;
    float2 p = world.xz + (86 - world.y) * CloudSunLight.xy;
    if (mode == 2 || mode == 5)
        return f >= 21 && f < 30 && world.y < 86
            && abs(p.x - (490 + 4 * min(f-21,5u))) < 118 && abs(p.y+72) < 125;
    // Stationary slatted awning. Each pixel's jittered shadow can change even
    // though neither caster nor light moves. Mode 4 also reprojects a moving camera.
    return world.y < 86 && abs(p.x-505) < 190 && frac((p.y+72)/14.0) < .5;
}
float4 AtHistory(int2 pixel)
{
    pixel=clamp(pixel,0,int2(W-1,H-1)); return HistoryRead[pixel.x+W*pixel.y];
}
@HASH@
[numthreads(64,1,1)] void Probe(uint3 gid:SV_DispatchThreadID)
{
    uint i=gid.x; uint3 id=uint3(i%W,i/W,K); float2 uv=(id.xy+.5)/float2(W,H);
    float z0=SliceToDistance(K),z1=SliceToDistance(K+1),dist=.5*(z0+z1);
    float3 center=Eye.xyz+float3((uv.x-.5)*620,(.5-uv.y)*78,dist);
    PrevCameraPosition=float4(Eye.x,Eye.w,Eye.z,1);
    PrevViewProjection=float4x4(2.0/620,0,0,0, 0,2.0/78,0,0, 0,0,-.001,0,
                                -2*Eye.x/620,-2*Eye.w/78,1+Eye.z*.001,1);
    float ratio=exp2(FogDepth.z/FroxelExtent.z),c0=.5*FogDepth.x*ratio,c1=c0*(1+ratio);
    FroxelHistoryGrid=float4(c0,c1,1/(c1-c0),FroxelExtent.z/FogDepth.z);
    float3 huv; bool usable=TryFroxelHistory(center,huv);
    float3 sun=normalize(float3(CloudSunLight.x,1,CloudSunLight.y));
    oracle=false; float direct=FroxelCloudVisibility(id,center,float3(0,0,1),dist,sun,.5,.012);
    uint mode=Tag.z,frame=Tag.x;
    float3 receiver=center;
    if (mode==3 || mode==4) receiver.z+=(frac(frame*.618034+Hash(id.x+id.y*977u+id.z*104729u))-.5)*(z1-z0);
    bool blocked=CastAt(receiver,frame,mode);
    float raw=blocked?0:direct;
    float3 outHist=raw; bool nearest=false,witness=false,probeable=usable && frame;
    if (probeable)
    {
        float2 p=huv.xy*float2(W,H)-.5;int2 b=int2(floor(p));float2 w=frac(p);
        float3 h=lerp(lerp(AtHistory(b).xyz,AtHistory(b+int2(1,0)).xyz,w.x),
                      lerp(AtHistory(b+int2(0,1)).xyz,AtHistory(b+1).xyz,w.x),w.y);
        nearest=!blocked && AtHistory(int2(floor(p+.5))).w>.5;
        // Deliberate oracle: previous geometry evaluated on TODAY'S ray,
        // unlike the one-bit approximation from yesterday's jittered ray.
        witness=!blocked && CastAt(receiver,frame-1,mode);
        outHist=float3(Blend(raw,h.x),Blend(raw,nearest?max(h.y,raw):h.y),
                       Blend(raw,witness?max(h.z,raw):h.z));
    }
    // Practical partial policy: only trust a mark observed at this exact fixed
    // froxel center. No old-TLAS query; the current center ray is needed only
    // when the jittered observation disagrees with the confirmed blocked bit.
    // On a moved camera we deliberately neither consume nor propagate it.
    bool aligned=probeable && Eye.w==Eye.y, oldMark=false, mark=false, extraRay=false, event=false;
    float anchored=raw;
    if (probeable)
    {
        float2 p=huv.xy*float2(W,H)-.5;int2 b=int2(floor(p));float2 w=frac(p);
        float4 a=HistoryRead[W*H+clamp(b.x,0,int(W)-1)+W*clamp(b.y,0,int(H)-1)];
        float4 u=HistoryRead[W*H+clamp(b.x+1,0,int(W)-1)+W*clamp(b.y,0,int(H)-1)];
        float4 v=HistoryRead[W*H+clamp(b.x,0,int(W)-1)+W*clamp(b.y+1,0,int(H)-1)];
        float4 d=HistoryRead[W*H+clamp(b.x+1,0,int(W)-1)+W*clamp(b.y+1,0,int(H)-1)];
        float base=lerp(lerp(a.x,u.x,w.x),lerp(v.x,d.x,w.x),w.y);
        if(aligned)
        {
            oldMark=HistoryRead[W*H+i].y>.5;
            extraRay=(blocked!=oldMark);
            mark=extraRay?CastAt(center,frame,mode):oldMark;
            event=oldMark && !mark && !blocked;
        }
        anchored=Blend(raw,event?max(base,direct):base);
    }
    anchored=f16tof32(f32tof16(anchored));
    if(Tag.w==0)HistoryWrite[W*H+i]=float4(anchored,mark,0,0);
    Result[2*W*H+i]=float4(anchored,event,extraRay,aligned);
    outHist=f16tof32(f32tof16(outHist));
    if(Tag.w==0)HistoryWrite[i]=float4(outHist,blocked);
    Result[i]=float4(outHist,raw);
    Result[W*H+i]=float4(blocked,nearest,witness,probeable);
}
