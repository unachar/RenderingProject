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
    direction=set==2?XMFLOAT3{.972f,.12f,-.195f}:set?XMFLOAT3{-.45f,1,.64f}:XMFLOAT3{.55f,1,-.31f};
    U full=0, stripe=0, skipped=0, snaps=0, phaseMask=0;
    uint64_t columns=0, groupTotal=0, staleColumns=0;U maxStaleAge=0;
    Stats lag,recenter,physical,column,confidence,closure;
    U mixedSnaps=0, widthChanges=0;
    SunConstants prev{};
    for(U f=0;f<Frames;++f){
        float k=float(std::min(f,Stop));
        float walk=moveEye?k:0, drift=moveCloud?k:0;
        eye=set==2?XMFLOAT3{303.14f+walk*.51f,56.8f+.9f*walk,-61.73f+.2f*walk}:set?XMFLOAT3{-6.87f-.51f*walk,5,7.43f+.57f*walk}:XMFLOAT3{.37f+.73f*walk,4,-.61f+.18f*walk};
        // Displacements in synthetic world units, not production meters/second. Keep
        // primary sharper/faster and use an independently rotated slower holdout.
        float step=set?1.f/30.f:.32f;
        XMFLOAT4 wind{drift*step,drift*step*-.38f,drift*step*-.60f,drift*step*.73f};
        medium.Wind={wind.x,wind.y,0,0};medium.AdditionalLayers[0].Wind={wind.z,wind.w,0,0};
        SunConstants current=PrepareSunVolume(medium);
        Require(current.Sampling.x==n && current.Grid.z==20 && current.Grid.w==58 && current.Light.z==(set==2?6.f*std::max(38.f,std::abs(20.f-eye.y)):228.f),"prepared grid");
        bool resized=f && current.Light.z!=prev.Light.z;
        widthChanges+=resized;
        bool snap=f && (current.Grid.x!=prev.Grid.x || current.Grid.y!=prev.Grid.y || resized);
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
            if(snap){
                auto& x=fresh[i];auto& y=old[i];
                Require(y.y==exact,"changed wind or camera in snap isolation");
                double diff=double(b)-y.x;
                // Symmetric product difference for V=exact+w*(column-exact).
                // No traversal-order choice; reverse the layouts and both terms negate.
                double c=.5*(double(x.z)+y.z)*(double(x.w)-y.w);
                double w=(double(x.z)-y.z)*(.5*(double(x.w)+y.w)-exact);
                recenter.Add(diff);column.Add(c);confidence.Add(w);closure.Add(diff-c-w);
                mixedSnaps+=x.z!=y.z;
            }
        }
        prev=current;
    }
    Require((moveEye?snaps>0:snaps==0) && full==1+snaps,"snap cadence");
    // Absolute transmission-error ceilings: original fixtures from 7ce086f;
    // independent low-sun/altitude/wide-footprint holdout from 206030b.
    // The analytic reference is independent of cache age/layout. Tolerate small
    // compiler/ICD math variation; an improvement does not have to reproduce a pop.
    struct Limit {double lagRms,lagPeak,snapRms,snapPeak,physicalRms,physicalPeak;};
    const Limit limit[3][4]={
        {{0,0,0,0,.010983,.144699},{.009629,.214786,0,0,.011004,.180009},
         {0,0,.009145,.169965,.012405,.227748},{.004096,.102392,.009561,.196602,.012294,.217879}},
        {{0,0,0,0,.011846,.144826},{.000982,.024573,0,0,.011554,.144936},
         {0,0,.008300,.268504,.013194,.274218},{.000439,.013283,.008701,.351125,.013741,.362102}},
        {{0,0,0,0,.021529,.480041},{.000759,.077057,0,0,.021865,.480041},
         {0,0,.029578,.685368,.035988,.875443},{0,0,.029537,.699843,.036356,.872118}}};
    const Limit& l=limit[set][2*U(moveEye)+U(moveCloud)];
    constexpr double eps=.0005;
    Require(lag.Rms()<=l.lagRms+eps && lag.peak<=l.lagPeak+eps,"same-layout lag regression");
    Require(recenter.Rms()<=l.snapRms+eps && recenter.peak<=l.snapPeak+eps,"same-pose snap regression");
    Require(physical.Rms()<=l.physicalRms+eps && physical.peak<=l.physicalPeak+eps,"full-reference regression");
    Require((moveCloud || lag.peak==0) && maxStaleAge<=3,"wind/age attribution");
    Require(!moveEye || recenter.n>0,"no same-pose snap controls");
    Require(closure.peak<3e-7 && recenter.n==column.n && column.n==confidence.n,"snap attribution did not close");
    if(set==2 && moveEye) Require(widthChanges && mixedSnaps>recenter.n/4,
                                  "low-sun height holdout did not cross the confidence transition");
    if(!moveEye && moveCloud) Require(phaseMask==15 && stripe==Stop+3 && skipped==Frames-1-stripe,"settling cadence");
    std::printf("%s eye=%u wind=%u: %u frames, full/stripe/skip %u/%u/%u, groups %llu, columns %llu; "
                "stale column-frames %llu (max age %u); lag vs full RMS/peak %.7f/%.7f (%zu); "
                "same-pose snap RMS/peak %.7f/%.7f (%zu); full vs continuous RMS/peak %.7f/%.7f\n",
                set==2?"low sun/altitude N129":set?"holdout N129":"primary N128",moveEye,moveCloud,Frames,full,stripe,skipped,
                (unsigned long long)groupTotal,(unsigned long long)columns,(unsigned long long)staleColumns,maxStaleAge,
                lag.Rms(),lag.peak,lag.n,recenter.Rms(),recenter.peak,recenter.n,physical.Rms(),physical.peak);
    if(snaps) std::printf("    same-pose split: column RMS/peak %.7f/%.7f, confidence RMS/peak %.7f/%.7f; "
                          "%u changed-confidence probes, %u width changes, closure %.2g\n",
                          column.Rms(),column.peak,confidence.Rms(),confidence.peak,mixedSnaps,widthChanges,closure.peak);
}
// Fixed world receivers, with static and moving density. The camera straddles the old
// rounding boundary on one or both axes; compare real cached draws with the
// original nearest-lattice policy. The two endpoint layouts may each be valid.
void jitter(Harness& h,VkPipeline writer,VkPipeline probe,U set,bool moving,Buffer& params,Buffer& results){
    const U n=set?129:128,g=(n+7)/8;
    const float texel=228.f/n;
    struct State {
        SunVolumeLayout layout{};decltype(g_SunVolumeMotions) motions{};
        bool complete{};U phase{};
        void Swap(){std::swap(layout,g_SunVolumeLayout);std::swap(motions,g_SunVolumeMotions);
                    std::swap(complete,g_SunVolumeComplete);
                    std::swap(phase,g_SunVolumeUpdatePhase);}
    } legacyState;
    Constants m{};m.Quality.w=2;m.Trace={2000,0,1,1};m.Shape.w=.12f;
    m.Layer={20,38,.55f,1};m.AdditionalLayers[0].Layer={43,58,.45f,.7f};
    g_Settings.ShadowResolution=int(n);g_Settings.ShadowSlices=8;
    g_SunVolumeComplete=false;g_SunVolumeLayout={};g_SunVolumeUpdatePhase=0;
    direction=set?XMFLOAT3{-.45f,1,.64f}:XMFLOAT3{.55f,1,-.31f};
    Stats oldPop,newPop,oldPhysical,newPhysical;
    U oldGroups=0,newGroups=0,oldFull=0,newFull=0;
    std::vector<XMFLOAT4> oldLast,actualLast;
    for(U f=0;f<32;++f){
        // Alternate ±1/128 texel about the half boundary (1/64 peak-to-peak);
        // repeat from the other side after a real reversal beyond the deadband.
        float fraction=(f%2 ? 1.f:-1.f)/128.f;
        if(f>=17) fraction=-fraction;
        if(f==16) fraction=.125f;
        if(f==31) fraction=-.125f;
        float ix=(set?-4.f:5.f)+.5f+fraction;
        float iz=set?3.5f-fraction:-2.f;
        eye={ix*texel-direction.x*16,4,iz*texel-direction.z*16};
        float drift=moving?f*(set?1.f/30.f:.32f):0.f;
        XMFLOAT4 wind{drift,-.38f*drift,-.6f*drift,.73f*drift};
        m.Wind={wind.x,wind.y,0,0};m.AdditionalLayers[0].Wind={wind.z,wind.w,0,0};
        SunConstants current=PrepareSunVolume(m),legacy=current;
        legacy.Grid.x=std::round((eye.x+direction.x*16)/texel)*texel;
        legacy.Grid.y=std::round((eye.z+direction.z*16)/texel)*texel;
        ID3D12GraphicsCommandList cmd{};DispatchSunVolume(&cmd,0,m,current);
        ID3D12GraphicsCommandList legCmd{};
        legacyState.Swap();DispatchSunVolume(&legCmd,0,m,legacy);legacyState.Swap();
        // Both deliberate movements and all moving-density frames are canonical.
        // Holding never increases the projected offset past 17/32 texel.
        if(moving || f==0 || f==16 || f==31) Require(current.Grid.x==legacy.Grid.x && current.Grid.y==legacy.Grid.y,
                                               "moving density or deliberate crossing delayed");
        Require(std::abs(eye.x+direction.x*16-current.Grid.x)<=texel*.53126f &&
                std::abs(eye.z+direction.z*16-current.Grid.y)<=texel*.53126f,"unbounded centre drift");
        auto draw=[&](const SunConstants& sun,U slot,const ID3D12GraphicsCommandList& dispatch){
            *params.As<Params>()=Params{sun.Grid,sun.Light,sun.Sampling,wind,m.Layer,m.AdditionalLayers[0].Layer,
                                         {0,4,0,0},{dispatch.stride,dispatch.phase,slot,g},{f,set,0,0}};
            if(dispatch.blocks) h.Dispatch({{writer,dispatch.blocks}});
            h.Dispatch({{probe,Lanes/64}});
            return std::vector<XMFLOAT4>(results.As<XMFLOAT4>(),results.As<XMFLOAT4>()+Lanes);
        };
        auto legacyDraw=draw(legacy,1,legCmd),actual=draw(current,0,cmd);
        oldGroups+=legCmd.blocks;newGroups+=cmd.blocks;
        oldFull+=legCmd.stride==1;newFull+=cmd.stride==1;
        for(U i=0;i<Lanes;++i){
            Require(legacyDraw[i].y==actual[i].y,"jitter oracle moved");
            if(moving) Require(actual[i].x==legacyDraw[i].x,"hysteresis introduced stale moving density");
            oldPhysical.Add(legacyDraw[i].x-actual[i].y);newPhysical.Add(actual[i].x-actual[i].y);
            if(f){
                if(!moving) Require(oldLast[i].y==actual[i].y,"receivers moved");
                oldPop.Add(legacyDraw[i].x-oldLast[i].x);newPop.Add(actual[i].x-actualLast[i].x);
            }
        }
        oldLast=std::move(legacyDraw);actualLast=std::move(actual);
    }
    std::printf("boundary jitter N%u wind=%u: old/new full dispatches %u/%u; groups %u/%u; %.7f -> %.7f temporal RMS "
                "(peak %.7f -> %.7f); analytic oracle RMS %.7f -> %.7f, peak %.7f -> %.7f (%zu)\n",n,moving,
                oldFull,newFull,oldGroups,newGroups,oldPop.Rms(),newPop.Rms(),oldPop.peak,newPop.peak,
                oldPhysical.Rms(),newPhysical.Rms(),oldPhysical.peak,newPhysical.peak,newPop.n);
    if(moving){
        Require(oldGroups==newGroups && oldFull==newFull,"moving jitter work changed");
        return;
    }
    Require(newGroups==3*g*g && oldGroups>=28*g*g && newPop.Rms()<.32*oldPop.Rms() && newPop.peak==oldPop.peak,
            "sub-texel hysteresis or true crossing regression");
    // Both canonical layouts are visited in roughly equal proportion. Eliminate
    // repeated flips, not the physical detail or the largest true transition.
    Require(std::abs(newPhysical.Rms()-oldPhysical.Rms())<.0002 && newPhysical.peak==oldPhysical.peak,
            "jitter static reference changed");
}
// Cache history must never lock a previous lattice across a true move, density
// restart or invalidation. Test Prepare and Dispatch together, not a mirrored policy.
void release(){
    Constants m{};m.Quality.w=2;m.Trace={2000,0,1,1};m.Shape.w=.12f;
    m.Layer={20,38,.55f,1};m.AdditionalLayers[0].Layer={43,58,.45f,.7f};
    direction={0,1,0};g_Settings.ShadowResolution=128;g_Settings.ShadowSlices=8;
    constexpr float texel=228.f/128;
    for(U mode=0;mode<13;++mode){
        g_SunVolumeComplete=false;g_SunVolumeUpdatePhase=0;
        g_Settings.ShadowSlices=8;g_Settings.ShadowResolution=128;
        direction={0,1,0};m.Wind={};m.Evolution={};m.AdditionalLayers[0].Wind={};
        m.Layer.x=20;m.AdditionalLayers[0].Layer.y=58;
        g_SimulationBound=(mode==3);
        eye={.49f*texel,4,0};
        auto frame=[&](U stride){
            auto s=PrepareSunVolume(m);ID3D12GraphicsCommandList cmd{}; DispatchSunVolume(&cmd,0,m,s);
            Require(cmd.stride==stride,"unexpected release work");return s;
        };
        Require(frame(1).Grid.x==0,"cold centre");
        eye.x=.51f*texel;
        Require(frame(0).Grid.x==0,"stationary near-boundary restraint");
        switch(mode){
            case 0:m.Wind.x+=.01f;break;
            case 1:m.AdditionalLayers[0].Wind.y+=.01f;break;
            case 2:m.Evolution.w+=.01f;break;
            case 3:++snapshot.Version;break;
            case 4:g_Settings.ShadowSlices=9;break;
            case 5:g_Settings.ShadowResolution=129;break;
            case 6:direction.z=.05f;break;
            case 7:m.Layer.x-=1;eye.x=.51f*(6.f*39/128);break;
            case 8:m.AdditionalLayers[0].Layer.y+=1;eye.x=.51f*(6.f*39/128);break;
            case 9:eye.y=70;eye.x=.51f*(6.f*50/128);break; // wider grid
            case 10:eye.x=5000.f;break;
            case 11:g_SunVolumeComplete=false;break;
            case 12:g_SunVolumeMotions[1].Evolution.x+=.01f;break; // only ONE stale stripe
        }
        const auto released=frame(1);
        float scale=released.Light.z/released.Sampling.x;
        Require(released.Grid.x!=0 && released.Grid.x==std::round(eye.x/scale)*scale,
                "did not release to nearest canonical grid");
        frame(0);
    }
    g_SimulationBound=false;
    std::puts("13 host release paths: canonical full refresh once, then no redundant dispatch.");
}
}
int main(){
    try{
        release();
        Harness h;h.Init();Buffer params,cache,stamps,results;
        h.Alloc(params,sizeof(Params));h.Alloc(cache,Slots*129*129*9*sizeof(U));h.Alloc(stamps,Slots*129*129*sizeof(U));
        h.Alloc(results,Lanes*sizeof(XMFLOAT4));h.Bind(0,params);h.Bind(1,cache);h.Bind(2,stamps);h.Bind(3,results);
        auto writer=h.Compile("Write.spv","Write"),probe=h.Compile("Probe.spv","Probe");
        for(U set:{0u,1u,2u})for(bool eyeMotion:{false,true})for(bool windMotion:{false,true})
            run(h,writer,probe,set,eyeMotion,windMotion,params,cache,stamps,results);
        for(U set:{0u,1u}) for(bool moving:{false,true}) jitter(h,writer,probe,set,moving,params,results);
    }catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}
