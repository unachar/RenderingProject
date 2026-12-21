// The test runner supplies the real BeginEffectRead/CopyEffectResult and the
// full Execute command stream from BeginEffectRead to the final scene copy.
#include <array>
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <string>
#include <vector>
using UINT=unsigned;
constexpr UINT kRead=3, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE=1,D3D12_RESOURCE_STATE_UNORDERED_ACCESS=4,
               D3D12_RESOURCE_STATE_COPY_SOURCE=8,D3D12_RESOURCE_STATE_COPY_DEST=16;
constexpr UINT DXGI_FORMAT_R16G16B16A16_FLOAT=10,DXGI_FORMAT_R8G8B8A8_UNORM=28;
#define _countof(x) (sizeof(x)/sizeof((x)[0]))
struct ID3D12Resource {
    UINT state{}; uint64_t value{};
    ID3D12Resource* Get(){return this;}
    ID3D12Resource* operator->(){return this;}
    uint64_t GetGPUVirtualAddress(){return 42;}
} s_PostA,s_PostB,s_HalfLens[2],s_Integrated,s_Froxels[2],s_Constants,s_Histogram,s_Exposure,realScene,depthTex,vel,cld,cldDepth,shad;
struct CD3DX12_RESOURCE_BARRIER {
    ID3D12Resource* r; UINT from,to;
    static CD3DX12_RESOURCE_BARRIER Transition(ID3D12Resource* res,UINT a,UINT b){ return {res,a,b}; }
};
using D3D12_RESOURCE_BARRIER=CD3DX12_RESOURCE_BARRIER;
struct Handle {Handle* Get(){return this;}} s_EngineHeap,s_FogInject,s_FogIntegrate,s_Composite,s_HistogramClear,
    s_HistogramBuild,s_ExposureAdapt,s_ResolveHalf,s_DofHalf,s_UpsampleLens,s_Resolve,s_DepthOfField,s_DofTiled;
using ID3D12DescriptorHeap=Handle;
UINT s_Width=133,s_Height=71,s_HalfWidth=67,s_HalfHeight=36,kDescriptorsPerFrame=18,kHalfSrvOffset=5,kHalfUavOffset=7,kConstantStride=2048;
struct {UINT x,y,z;} s_FroxelExtent{23,12,16};
bool s_FogHistoryValid,s_ExposureReset,s_AliasActive;
ID3D12Resource* t6{};
struct Commands {
    Handle* pso{}; bool fog,effectExposure,motion,dof,half;
    UINT composite=0,transitions=0,alias=~0u; std::vector<Handle*> dispatches;
    void SetDescriptorHeaps(UINT,Handle**) {}
    void SetComputeRoot32BitConstants(UINT,UINT,const void*,UINT){}
    void SetComputeRootConstantBufferView(UINT,uint64_t){}
    void SetComputeRootDescriptorTable(UINT,UINT){}
    void SetPipelineState(Handle* v){pso=v;}
    void ResourceBarrier(UINT n,const D3D12_RESOURCE_BARRIER* b){
        for(UINT j=0;j<n;++j){assert(b[j].r && b[j].r->state==b[j].from);b[j].r->state=b[j].to;++transitions;}
    }
    uint64_t read(ID3D12Resource& res){assert(res.state==kRead);return res.value;}
    void write(ID3D12Resource& res,uint64_t v){assert(res.state==D3D12_RESOURCE_STATE_UNORDERED_ACCESS);res.value=v;}
    void CopyResource(ID3D12Resource* dst,ID3D12Resource* src) {
        assert(dst!=src && dst->state==D3D12_RESOURCE_STATE_COPY_DEST && src->state==D3D12_RESOURCE_STATE_COPY_SOURCE);
        dst->value=src->value;
    }
    void Dispatch(UINT x,UINT y,UINT z){
        assert(x && y && z);
        dispatches.push_back(pso);
        if(pso==&s_Composite){write(s_PostA,read(realScene)+(fog?0x00200f00u:0));++composite;}
        if(pso==&s_HistogramBuild){assert(!s_AliasActive||alias==0);s_Histogram.value=read(*t6);}
        if(pso==&s_ExposureAdapt)s_Exposure.value=s_Histogram.value;
        if(pso==&s_Resolve||pso==&s_ResolveHalf){
            if(pso==&s_Resolve)assert(!s_AliasActive||alias==1);
            write(half?s_HalfLens[0]:s_PostB,read(*t6)+(effectExposure?s_Exposure.value:0)+(motion?100u:0u));
        }
        if(pso==&s_DofHalf)write(s_HalfLens[1],read(s_HalfLens[0])+200u);
        if(pso==&s_UpsampleLens) {
            assert(!s_AliasActive||alias==1);
            write(s_PostB,read(s_HalfLens[dof?1:0])+read(*t6)+300u);
        }
        if(pso==&s_DepthOfField || pso==&s_DofTiled){
            UINT tile=pso==&s_DofTiled?16u:8u;
            assert(x==(s_Width+tile-1)/tile && y==(s_Height+tile-1)/tile && z==1);
            write(s_PostA,read(s_PostB)+200u);
        }
    }
};
using ID3D12GraphicsCommandList=Commands;
struct {void Activate(UINT i,Commands* q){q->alias=i;}} s_Transient;
namespace RenderProfiler {struct ScopedEvent {ScopedEvent(const char*,Commands*){}};}
UINT Gpu(UINT v){return v;}
UINT HistogramGroups(UINT x){return (x+31)/32;}
void Barrier(Commands* q,ID3D12Resource* r,UINT a,UINT b){auto tr=CD3DX12_RESOURCE_BARRIER::Transition(r,a,b);q->ResourceBarrier(1,&tr);}
void UavBarrier(Commands*,ID3D12Resource* r){assert(r->state==D3D12_RESOURCE_STATE_UNORDERED_ACCESS);}
void WriteDescriptors(UINT,ID3D12Resource*,ID3D12Resource*,ID3D12Resource*,UINT,ID3D12Resource*,ID3D12Resource* source){t6=source;}
ID3D12Resource* ExecuteBloom(Commands* q,UINT,ID3D12Resource* src,ID3D12Resource*,bool dual,bool post){
    auto* dst=src==&s_PostA?&s_PostB:&s_PostA;
    assert(dst!=src && dst->state==kRead);
    dst->value=q->read(*src)+500u+unsigned(dual)+unsigned(post);
    return dst;
}
#include "helpers.inl"
struct Result {uint64_t value;UINT composite,transitions;std::vector<Handle*> calls;};
Result Run(UINT mask,UINT fmt,bool reference){
    bool fog=mask&1u,exposure=mask&2u,dof=mask&4u,halfLens=mask&8u,dualBloom=mask&16u,bloomPass=mask&32u;
    bool postProcessEnabled=mask&64u,bloomOnly=mask&128u;
    bool motionBlur=mask&8192u;
    halfLens = halfLens && (motionBlur || dof); // production EnsureHalfLens precondition
    s_AliasActive=mask&256u;
    auto* scene=&realScene; auto* depth=&depthTex;auto* velocity=mask&512u?&vel:nullptr;
    auto* cloud=(fog&&(mask&1024u))?&cld:nullptr;auto* cloudDepth=cloud?&cldDepth:nullptr;
    auto* shadowMap=(fog&&(mask&2048u))?&shad:nullptr;
    const UINT current=1,slot=2; uint64_t lightCB=0;
    struct {UINT Format;} sceneDesc{fmt};
    const float dofRadius=12.f;
    auto UseTiledDof=[mask](float){return (mask&2048u)!=0;};
    auto prepareBloom=[&](){return !bool(mask&4096u);};
    for(auto* t:{&s_PostA,&s_PostB,&s_Integrated,&s_Froxels[0],&s_Froxels[1],&s_HalfLens[0],&s_HalfLens[1]})*t={kRead,123};
    for(auto* t:{scene,depth,&vel,&cld,&cldDepth,&shad})*t={D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,mask+532u};
    for(auto* t:{&s_Histogram,&s_Exposure})*t={D3D12_RESOURCE_STATE_UNORDERED_ACCESS,17};
    Commands cmd{}; cmd.fog=fog;cmd.effectExposure=exposure;cmd.dof=dof;cmd.half=halfLens;cmd.motion=motionBlur;
    Commands* commands=&cmd;
#include "route.inl"
#include "record.inl"
    for(auto* t:{&s_PostA,&s_PostB,&s_Integrated,&s_Froxels[0],&s_Froxels[1],&s_HalfLens[0],&s_HalfLens[1]})assert(t->state==kRead);
    for(auto* t:{scene,depth,&vel,&cld,&cldDepth,&shad})assert(t->state==D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    return {scene->value,cmd.composite,cmd.transitions,std::move(cmd.dispatches)};
}
int main(){
    UINT tests=0,skipped=0,skipResolve=0;
    for(UINT format:{10u,28u,999u})for(UINT mask=0;mask<16384;++mask){
        auto ref=Run(mask,format,true),opt=Run(mask,format,false);
        assert(ref.value==opt.value && ref.composite==1);
        bool bypass=(mask&1u)==0&&format!=999u;
        auto exp=ref.calls;
        if(bypass){auto i=std::find(exp.begin(),exp.end(),&s_Composite);assert(i!=exp.end());exp.erase(i);++skipped;}
        bool keepFog=(mask&1u) && !(mask&(2u|4u|8192u)) && format!=999u;
        if(keepFog){auto i=std::find(exp.begin(),exp.end(),&s_Resolve);assert(i!=exp.end());exp.erase(i);++skipResolve;}
        assert(opt.composite==!bypass && ref.transitions-opt.transitions==((bypass||keepFog)?2u:0u) && opt.calls==exp);
        ++tests;
    }
    std::printf("%u post-chain graph pairs, %u direct scene + %u direct fog-output routes; payload, alias ordering and final states identical.\n",tests,skipped,skipResolve);
}
