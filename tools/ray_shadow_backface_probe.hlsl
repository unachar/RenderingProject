// Instrumented resource interfaces for running the production candidate evaluator without a TLAS.
#include "PhysicalGlass.hlsli"
cbuffer Params:register(b0){uint Count,Mode,Steps,Closest;}
StructuredBuffer<float4> Values:register(t0);
RWStructuredBuffer<uint4> Result:register(u0);
static uint4 reads;
static uint lane,geomNormal,zeroTexture;
struct Mesh{uint4 Layout,Flags;float4 BaseColor,Optical,Absorption,OpticalExtra;float4x4 NormalToWorld;};
static Mesh Meshes[1];
struct Indices{uint unused;uint Load(uint p){++reads.x;return (p>>2)%2048u;}uint3 Load3(uint p){++reads.x;return (p>>2)%1024u+uint3(0,1,2);}};
struct Verts{uint unused;uint3 Load3(uint a){
 ++reads.y; float3 n=Values[(a+lane*11u)&65535u].xyz*2.f-1.f;
 if(geomNormal==0)n=float3(0,0,1);if(geomNormal==1)n=0;if(geomNormal==2)n=float3(1.0e-7,0,0);
 if(geomNormal==9)n=float3(asfloat(0x7fc00123u),1,0);if(geomNormal==10)n=float3(0,0,asfloat(0x358637bdu+lane%3u-1u));
 if(geomNormal==3)n=float3(1,0,0);if(geomNormal==4)n=float3(0,-1,0);
 return asuint(n);}
 uint2 Load2(uint a){++reads.z;return asuint(Values[(a+lane*29u)&65535u].xy*4.f-1.f);}
};
struct Tex{uint unused;void GetDimensions(uint mip,out uint w,out uint h,out uint l){w=64;h=32;l=6;}
 float4 Load(int3 p){++reads.w;float4 v=Values[(p.x+64u*p.y)&65535u];if(zeroTexture!=0)v.a=0;return v;}
};
static Indices IndicesTable[1];static Verts VerticesTable[1];static Tex AlbedoTable[1];
#define RSM_MESHES Meshes
#define RSM_VERTICES VerticesTable
#define RSM_INDICES IndicesTable
#define RSM_TEXTURES AlbedoTable
#define RSM_INSTANCE_COUNT 1u
#define ByteAddressBuffer Indices
#define NonUniformResourceIndex(x) 0
#include "ClusterPrimitive.hlsli"
#define RAY_SHADOW_MODE_ALPHA_TEST 2u
#define RAY_SHADOW_MODE_TRANSMITTANCE 3u
#define RAY_SHADOW_EVALUATE_ALPHA_TEST 1u
#define RAY_SHADOW_EVALUATE_TRANSMITTANCE 2u
#include "candidate.inc"
[numthreads(64,1,1)]void Verify(uint i:SV_DispatchThreadID){
 if(i>=Count)return;float3 rgb=float3(.9375,.8125,1);
 uint hit=0x477fe000u,opaque=0;reads=0;lane=i;
 [loop]for(uint step=0;step<Steps;step++){
  uint v=(i*747796405u+(step+1u)*2891336453u);v^=v>>16u;
  uint mode=(Mode==0)?v&3u:(Mode==1?2u:3u);
  uint sides=(Mode==0)?(v>>2)&1u:(Mode==3?1u:(Mode==7?v%2u:0u));
  geomNormal=Mode==7u?((v>>9)%12u):(Mode>=4u?0u:(v>>6)%9u);zeroTexture=(v%17u)==0u;
  uint layout=(Mode==0)?((v>>1)%7u)*8u:32u;
  uint textured=Mode==0?((v>>7)&1u):1u;float4 values=Values[(v>>11)&65535u];
  Meshes[0].Layout=uint4(layout, (v&1u)?16u:32u,32,8);
  Meshes[0].Flags=uint4(0,textured,1073741823u,0);
  float3 tint=float3(.9, .65, .425);float alp=(v%7u==0)?(1.f/255.f):.875;
  if(Mode==7u){uint q=v%11u;alp=asfloat(asuint(1.f/255.f)+(v%3u)-1u);if(q==0u)alp=asfloat(0x80000000u);if(q==1u)alp=asfloat(0x7fc00123u);if(q==2u)alp=asfloat(0x7f800000u); if(q==3u)alp=-1.f;}
  Meshes[0].BaseColor=float4(tint,alp);Meshes[0].Optical=float4(.8,1.45,.1,.15);
  Meshes[0].Absorption=float4(.325,.1,.05,.4);Meshes[0].OpticalExtra=float4(0,0,.45,float(mode+sides*4u));
  float nscale=(Mode>=4)?1:((v%7u==0)?0:((v%3u==0)?-.5:2));
  if(Mode==7u && v%13u==0u)nscale=asfloat(0x7fc01234u);
  Meshes[0].NormalToWorld=float4x4(1.0,0,0,0, 0,nscale,0,0, 0,0,nscale,0, 0,0,0,1);
  uint modes=Mode==0?((v>>5)&3u):3u;
  uint geom=v%5u==0?0x800005u:v%11u;uint prim=v%13u;
  uint id=Mode==0&&v%11u==0?1u:0u;
  float3 dir=Mode==4u?float3(0,0,-1):(Mode==5u?float3(0,0,1):(Mode==6u?float3(0,0,((i>>3)&1u)?1:-1):normalize(values.xyz*2.f-1.f)));
  if(Mode==7u && v%7u==0u)dir=float3(asfloat(0x80000000u),asfloat((v&1u)?1u:0x80000001u),0);
  float2 bary=float2(.5,.25);
  bool block=RayShadowEvaluateCandidate(id,geom,prim,bary,dir,modes,rgb);
  if(block){opaque=1;float t=asfloat(0x3f800000u+((v>>6)&0x7fffffu));hit=asuint(min(asfloat(hit),t));if(!Closest)break;}
  else if(!Closest && max(rgb.r,max(rgb.g,rgb.b))<1.f/1024.f){rgb=0;break;}
 }
 Result[3*i]=uint4(asuint(opaque?0.f:rgb),hit);Result[3*i+1]=reads;Result[3*i+2]=uint4(asuint(rgb),opaque);
}
