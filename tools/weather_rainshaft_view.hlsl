// An analytic depth fixture, not an engine scene. Both panels receive identical
// rock/ground/sky color; only the right calls the production rain shader.
#include "WeatherRainShaft.hlsli"
RWStructuredBuffer<float4> Out : register(u1);
static const uint W=640,H=360;
void Hill(float3 origin,float3 dir,float3 centre,float3 radii,float3 tint,inout float dist,inout float3 colour)
{
    float3 d=dir/radii,p=(origin-centre)/radii;
    float a=dot(d,d), b=dot(p,d), c=dot(p,p)-1;
    float disc=b*b-a*c;
    if (disc<=0) return;
    float t=(-b-sqrt(disc))/a;
    if (t<=0 || t>dist) return;
    dist=t;
    float3 normal=normalize((p+t*d)/radii);
    float grade=.37+.63*saturate(dot(normal,normalize(float3(-.5,.7,-.25))));
    colour=tint*grade;
}
[numthreads(64,1,1)] void View(uint id : SV_DispatchThreadID)
{
    uint panel=id/(W*H); uint k=id%(W*H);
    float2 uv=(float2(k%W,k/W)+.5)/float2(W,H);
    float2 ndc=float2(2*uv.x-1,1-2*uv.y);
    float3 dir=normalize(float3(ndc.x*.88,.07+ndc.y*.493,1));
    const float3 cam=float3(0,320,0);
    float3 color=lerp(float3(.60,.67,.70),float3(.15,.28,.42),smoothstep(-.04,.56,dir.y));
    float dist=24000;
    if (dir.y<-.0001)
    {
        float bottom=-cam.y/dir.y;
        if(bottom<dist) { dist=bottom; color=lerp(float3(.055,.091,.088),float3(.36,.43,.46),saturate(bottom/25000));}
    }
    Hill(cam,dir,float3(-2700,-80,4800),float3(2550,740,1250),float3(.32,.39,.40),dist,color);
    Hill(cam,dir,float3(2150,-120,7200),float3(2550,1150,1750),float3(.38,.44,.45),dist,color);
    Hill(cam,dir,float3(0,-220,5900),float3(2300,650,1150),float3(.31,.38,.40),dist,color);
    Hill(cam,dir,float3(-950,-210,710),float3(895,710,530),float3(.054,.081,.079),dist,color);
    Hill(cam,dir,float3(650,-230,880),float3(555,465,680),float3(.067,.095,.085),dist,color);
    // Seed 1337, dry observer, local wind +X. Cold rain darkens the bright
    // horizon and veils the far hills; opaque nearby rocks remain in front.
    if (panel==1)
        color=WeatherRainShaft(color,0,dir,dist,float4(1,0,1./1350.,1),float4(.46,.71,-1.1,0),
                               uint2(1337,0),float2(-320,1090),float3(.095,.135,.19),216);
    Out[id]=float4(color,1);
}
