// Built by test_sun_grid_temporal.py. Vulkan probes use the real current host layout/dispatch.
#include "harness.inc"
#include "host.inc"

namespace {
using U=uint32_t;
constexpr U Lanes=64*32, Frames=24, Stop=15, Slots=3;
struct Params {
    XMFLOAT4 grid,light,sampling,wind,l0,l1,eye;
    XMUINT4 work, tag;
};
struct Stats {
    double sq{},peak{}; size_t n{};
    void Add(double v) {Require(std::isfinite(v),"non-finite probe");sq+=v*v;peak=std::max(peak,std::abs(v));++n;}
    double Rms() const {return n?std::sqrt(sq/n):0;}
};
void run(Harness& h, VkPipeline writer,VkPipeline probe,U set,bool moveEye,bool moveCloud,
         Buffer& params,Buffer& cache,Buffer& stamps,Buffer& results) {
    U n=set?129:128, slices=8, cells=n*n, groups=(n+7)/8;
    const size_t words=size_t(cells)*(1+slices);
    constexpr U NoStamp=~0u;
    std::fill_n(stamps.As<U>(),Slots*cells,NoStamp);
    std::fill_n(cache.As<U>(),Slots*words,0xbaadf00d);
    std::vector<U> written(n,NoStamp);
    Constants medium{};
    medium.Quality.w=2;medium.Trace={2000,0,1,1};medium.Shape.w=.12f;
    medium.Layer={20,38,.55f,1};medium.AdditionalLayers[0].Layer={43,58,.45f,.7f};
    g_Settings.ShadowResolution=int(n);g_Settings.ShadowSlices=int(slices);
    g_SunVolumeLayout={};g_SunVolumeComplete=false;g_SunVolumeUpdatePhase=0;
    direction=set?XMFLOAT3{-.45f,1,.64f}:XMFLOAT3{.55f,1,-.31f};
    U full=0, stripe=0, skipped=0, snaps=0, phaseMask=0;
    uint64_t columns=0, groupTotal=0, staleColumns=0;U maxStaleAge=0;
    Stats lag,recenter,physical;
    SunConstants prev{};
    for(U f=0;f<Frames;++f){
        float k=float(std::min(f,Stop));
        float walk=moveEye?k:0, drift=moveCloud?k:0;
        eye=set?XMFLOAT3{-6.87f-.51f*walk,5,7.43f+.57f*walk}:XMFLOAT3{.37f+.73f*walk,4,-.61f+.18f*walk};
        // Displacements in synthetic world units, not production meters/second. Keep
        // primary sharper/faster and use an independently rotated slower holdout.
        float step=set?1.f/30.f:.32f;
        XMFLOAT4 wind{drift*step,drift*step*-.38f,drift*step*-.60f,drift*step*.73f};
        medium.Wind={wind.x,wind.y,0,0};medium.AdditionalLayers[0].Wind={wind.z,wind.w,0,0};
        SunConstants current=PrepareSunVolume(medium);
        Require(current.Sampling.x==n && current.Grid.z==20 && current.Grid.w==58 && current.Light.z==228,"prepared grid");
        bool snap=f && (current.Grid.x!=prev.Grid.x || current.Grid.y!=prev.Grid.y);
        ID3D12GraphicsCommandList cmd{};
        DispatchSunVolume(&cmd,0,medium,current);
        Require(cmd.transitions==(cmd.blocks?2u:0u), "unexpected transitions");
        if(f==0 || snap) Require(cmd.stride==1 && cmd.phase==0 && cmd.blocks==groups*groups,"layout not fully refreshed");
        else if(!moveCloud || f>Stop+3) Require(!cmd.blocks,"stationary redispatch");
        else if(f<=Stop) Require(cmd.stride==4 && cmd.phase<4,"moving same-layout cache not staggered");

        auto write=[&](const SunConstants& s,U slot,U stride,U phase,U gx,U gy) {
            *params.As<Params>()=Params{s.Grid,s.Light,s.Sampling,wind,medium.Layer,medium.AdditionalLayers[0].Layer,
                                         {eye.x,eye.y,eye.z,0},{stride,phase,slot,gx},{f,set,0,0}};
            if(gx && gy) h.Dispatch({{writer,gx*gy}});
            h.Dispatch({{probe,Lanes/64}});
            return std::vector<XMFLOAT4>(results.As<XMFLOAT4>(),results.As<XMFLOAT4>()+Lanes);
        };
        // Slot 0 persists across the sequence. The others are FULL redraws of the
        // current world field. Old-layout redraw uses TODAY'S pose and density too.
        auto actual=write(current,0,cmd.stride,cmd.phase,cmd.gx,cmd.gy);
        auto fresh=write(current,1,1,0,groups,groups);
        std::vector<XMFLOAT4> old;
        if(snap){old=write(prev,2,1,0,groups,groups);++snaps;}
        U frameCols=0;
        for(U y=0;y<n;++y){
            bool touched=cmd.blocks && (y/8)%cmd.stride==cmd.phase;
            if(touched){written[y]=f;frameCols+=n;}
            for(U x=0;x<n;++x){
                U i=x+n*y;
                Require(stamps.As<U>()[i]==written[y] && stamps.As<U>()[cells+i]==f,"writer row/tail coverage");
                if(snap) Require(stamps.As<U>()[2*cells+i]==f,"old layout did not fully redraw");
            }
            bool freshDensity=!moveCloud || std::min(f,Stop)==std::min(written[y],Stop);
            if(!freshDensity){staleColumns+=n;maxStaleAge=std::max(maxStaleAge,std::min(f,Stop)-std::min(written[y],Stop));}
            if(freshDensity) for(U z=0;z<=slices;++z){
                auto* row=cache.As<U>()+n*(y+n*z);
                Require(!std::memcmp(row,row+words,n*sizeof(U)),"current density row disagrees with full cache");
            }
        }
        if(cmd.stride==1){++full;Require(frameCols==cells,"full columns");}
        else if(cmd.stride){++stripe;phaseMask|=1u<<cmd.phase;Require(frameCols>0 && frameCols<cells,"invalid stripe");}
        else {++skipped;Require(frameCols==0,"unexpected write");}
        columns+=frameCols;groupTotal+=cmd.blocks;
        for(U i=0;i<Lanes;++i){
            const float a=actual[i].x,b=fresh[i].x,exact=fresh[i].y;
            Require(a>=0 && a<=1 && b>=0 && b<=1 && fresh[i].z>=0 && fresh[i].z<=1,"invalid visibility");
            Require(exact==actual[i].y,"mismatched world-space oracle");
            if(!moveCloud || !f || snap || f>=Stop+3) Require(a==b,"stale result after complete refresh");
            lag.Add(a-b);physical.Add(b-exact);
            if(snap){Require(old[i].y==exact,"changed wind or camera in snap isolation");recenter.Add(b-old[i].x);}
        }
        prev=current;
    }
    Require((moveEye?snaps>0:snaps==0) && full==1+snaps,"snap cadence");
    // Absolute transmission-error ceilings from 7ce086f on the fixed fixtures.
    // The analytic reference is independent of cache age/layout. Tolerate small
    // compiler/ICD math variation; an improvement does not have to reproduce a pop.
    struct Limit {double lagRms,lagPeak,snapRms,snapPeak,physicalRms,physicalPeak;};
    const Limit limit[2][4]={
        {{0,0,0,0,.010983,.144699},{.009629,.214786,0,0,.011004,.180009},
         {0,0,.009145,.169965,.012405,.227748},{.004096,.102392,.009561,.196602,.012294,.217879}},
        {{0,0,0,0,.011846,.144826},{.000982,.024573,0,0,.011554,.144936},
         {0,0,.008300,.268504,.013194,.274218},{.000439,.013283,.008701,.351125,.013741,.362102}}};
    const Limit& l=limit[set][2*U(moveEye)+U(moveCloud)];
    constexpr double eps=.0005;
    Require(lag.Rms()<=l.lagRms+eps && lag.peak<=l.lagPeak+eps,"same-layout lag regression");
    Require(recenter.Rms()<=l.snapRms+eps && recenter.peak<=l.snapPeak+eps,"same-pose snap regression");
    Require(physical.Rms()<=l.physicalRms+eps && physical.peak<=l.physicalPeak+eps,"full-reference regression");
    Require((moveCloud || lag.peak==0) && maxStaleAge<=3,"wind/age attribution");
    Require(!moveEye || recenter.n>0,"no same-pose snap controls");
    if(!moveEye && moveCloud) Require(phaseMask==15 && stripe==Stop+3 && skipped==Frames-1-stripe,"settling cadence");
    std::printf("%s eye=%u wind=%u: %u frames, full/stripe/skip %u/%u/%u, groups %llu, columns %llu; "
                "stale column-frames %llu (max age %u); lag vs full RMS/peak %.7f/%.7f (%zu); "
                "same-pose snap RMS/peak %.7f/%.7f (%zu); full vs continuous RMS/peak %.7f/%.7f\n",
                set?"holdout N129":"primary N128",moveEye,moveCloud,Frames,full,stripe,skipped,
                (unsigned long long)groupTotal,(unsigned long long)columns,(unsigned long long)staleColumns,maxStaleAge,
                lag.Rms(),lag.peak,lag.n,recenter.Rms(),recenter.peak,recenter.n,physical.Rms(),physical.peak);
}
}
int main(){
    try{
        Harness h;h.Init();Buffer params,cache,stamps,results;
        h.Alloc(params,sizeof(Params));h.Alloc(cache,Slots*129*129*9*sizeof(U));h.Alloc(stamps,Slots*129*129*sizeof(U));
        h.Alloc(results,Lanes*sizeof(XMFLOAT4));h.Bind(0,params);h.Bind(1,cache);h.Bind(2,stamps);h.Bind(3,results);
        auto writer=h.Compile("Write.spv","Write"),probe=h.Compile("Probe.spv","Probe");
        for(U set:{0u,1u})for(bool eyeMotion:{false,true})for(bool windMotion:{false,true})
            run(h,writer,probe,set,eyeMotion,windMotion,params,cache,stamps,results);
    }catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}
