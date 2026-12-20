#include "WeatherLightning.hlsli"
cbuffer TestFrame : register(b0) { WeatherLightningGpu Strike; };
RWStructuredBuffer<float4> Results : register(u1);
[numthreads(64,1,1)]
void Probe(uint id : SV_DispatchThreadID)
{
    const uint i=id%18, scenario=(id/18)%12;
    WeatherLightningGpu s=Strike;
    float3 focus=lerp(s.Start[i].xyz,s.End[i].xyz,.5);
    float3 eye=float3(-470,124,-410);
    float3 dir=normalize(focus-eye);
    float reach=100000;
    float pixelCone=.0007;
    if(scenario==1) reach=.1;
    if(scenario==2) s.Signal.w=0;
    if(scenario==3) s.Signal.x=0;
    if(scenario==4) dir=-dir;
    if(scenario==5) dir=normalize(cross(dir,float3(0,1,0)));
    if(scenario==6) { eye-=float3(2,17,9); dir=normalize(focus-eye); }
    if(scenario==7) pixelCone=0;
    if(scenario==8) { s.Signal.y=0; s.Signal.z=0; }
    if(scenario==9) reach=length(focus-eye)+1;
    if(scenario==10) { dir=float3(0,1,0); eye=focus-dir*1500; }
    if(scenario==11) { dir=float3(0,-1,0); eye=focus-dir*1500; }
    Results[id]=float4(WeatherLightningRadiance(eye,dir,reach,pixelCone,s),1);
}

// Two views of the same production timeline sample in a bounded synthetic frustum:
// an unobstructed orthographic view and the identical image behind a finite wall.
[numthreads(64,1,1)]
void Frame(uint id : SV_DispatchThreadID)
{
    const uint width=160, height=128, paneSize=width*height;
    uint pane=id/paneSize, pixel=id%paneSize, x=pixel%width, y=pixel/width;
    const float2 xy=(float2(x+.5,y+.5)/float2(width,height)*2.-1.)*float2(1.25,-1.);
    const float3 forward=normalize(float3(.38,-.09,.97)), right=normalize(cross(float3(0,1,0),forward));
    const float3 up=cross(forward,right);
    float3 eye=Strike.Bounds.xyz + Strike.Bounds.w*(xy.x*right+xy.y*up-2.*forward);
    // Centre strip simulates a foreground pier that extends in front of the strike.
    bool wall=pane==1 && x>=width/2-11 && x<width/2+11;
    float3 hdr=WeatherLightningRadiance(eye,forward,wall?.25*Strike.Bounds.w:4.*Strike.Bounds.w,
                                        -Strike.Bounds.w/height,Strike);
    Results[id]=float4(hdr,wall?1.:0.);
}
