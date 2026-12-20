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
// Offline policy, not a renderer change. Quantizing *only* the current canonical
// layout makes an additional layout change between production snaps impossible.
// The unit for the width bands is fixed to the full cloud stack, not the eye
// height. The centre lattice step uses the quantized width in both axes.
SunConstants blockAnchor(SunConstants s){
    const float widthStep=6.f*(s.Grid.w-s.Grid.z)/8.f;
    s.Light.z=std::max(widthStep,std::round(s.Light.z/widthStep)*widthStep);
    const float block=4.f*s.Light.z/s.Sampling.x;
    s.Grid.x=std::round(s.Grid.x/block)*block;
    s.Grid.y=std::round(s.Grid.y/block)*block;
    return s;
}
bool sameStudyLayout(const SunConstants& a,const SunConstants& b){
    return a.Grid.x==b.Grid.x && a.Grid.y==b.Grid.y && a.Light.z==b.Light.z;
}
struct Band {
    Stats pop,anchorPop,dx,dz,width;
    void Add(double baseline,double candidate,const double* v){
        pop.Add(baseline);anchorPop.Add(candidate);dx.Add(v[0]);dz.Add(v[1]);width.Add(v[2]);
    }
};
struct Attribution {
    Band bins[4][2]{},all{};
    Stats actualPhysical,anchorPhysical,closure;
    size_t candidateChanges{},actualDirect{},candidateDirect{};
    double peakDistance{},peakPop{},peakEffects[3]{};
    bool peakDominantZ{};
    void Report(U set) const {
        static constexpr const char* labels[]={"<1/8","1/8..1/2","1/2..1",">=1"};
        std::printf("    static same-pose snaps, set %u; projected distance/mean width & dominant axis: "
                    "count, pop RMS/peak -> block-anchor RMS/peak; signed-factor RMS (X/Z/width)\n",set);
        for(U b=0;b<4;++b)for(U a=0;a<2;++a){
            const auto& v=bins[b][a];if(!v.pop.n)continue;
            std::printf("      %-9s %s %5zu: %.5f/%.5f -> %.5f/%.5f; %.5f/%.5f/%.5f\n",
                        labels[b],a?"Z":"X",v.pop.n,v.pop.Rms(),v.pop.peak,v.anchorPop.Rms(),
                        v.anchorPop.peak,v.dx.Rms(),v.dz.Rms(),v.width.Rms());
        }
        std::printf("    worst original signed jump %+.6f (X/Z/width %+.6f/%+.6f/%+.6f), "
                    "distance %.3f widths, %s-dominant receiver.\n",
                    peakPop,peakEffects[0],peakEffects[1],peakEffects[2],peakDistance,peakDominantZ?"Z":"X");
        std::printf("    all baseline snap probes %zu: %.7f/%.7f -> %.7f/%.7f; "
                    "X/Z/width RMS %.7f/%.7f/%.7f, max closure %.2g; block-anchor snaps %zu.\n"
                    "    all %zu receiver-frames: analytic RMS/peak %.7f/%.7f -> %.7f/%.7f; "
                    "receivers with direct weight %zu -> %zu (not trajectory ray counts).\n",
                    all.pop.n,all.pop.Rms(),all.pop.peak,all.anchorPop.Rms(),all.anchorPop.peak,
                    all.dx.Rms(),all.dz.Rms(),all.width.Rms(),closure.peak,candidateChanges,
                    actualPhysical.n,actualPhysical.Rms(),actualPhysical.peak,
                    anchorPhysical.Rms(),anchorPhysical.peak,actualDirect,candidateDirect);
    }
};
// Marginal effect of replacing each factor (X origin, Z origin, width), averaged
// over all six old->new orders. Includes footprint-dependent confidence as drawn.
// The three signed effects sum to the same-pose pop, not to the sum of their RMS.
template<class Draw>
void AttributeSnap(Attribution& report,const SunConstants& old,const SunConstants& now,
                   const std::vector<XMFLOAT4>& was,const std::vector<XMFLOAT4>& current,
                   const std::vector<XMFLOAT4>& oldAnchor,const std::vector<XMFLOAT4>& anchor,
                   const XMFLOAT4* feet,Draw draw){
    using Frame=std::vector<XMFLOAT4>;
    std::array<Frame,8> storage;
    std::array<const Frame*,8> v{};
    const U changed=U(now.Grid.x!=old.Grid.x)|(U(now.Grid.y!=old.Grid.y)<<1)|(U(now.Light.z!=old.Light.z)<<2);
    for(U mask=0;mask<8;++mask){
        U key=mask&changed;
        if(key==0)v[mask]=&was;
        else if(key==changed)v[mask]=&current;
        else if(mask!=key)v[mask]=v[key];
        else{
            auto hybrid=old;
            if(key&1)hybrid.Grid.x=now.Grid.x;
            if(key&2)hybrid.Grid.y=now.Grid.y;
            if(key&4)hybrid.Light.z=now.Light.z;
            storage[key]=draw(hybrid);v[key]=&storage[key];
        }
    }
    for(U i=0;i<Lanes;++i){
        double effect[3]{};
        for(U axis=0;axis<3;++axis){
            U bit=1u<<axis;
            for(U m=0;m<8;++m)if(!(m&bit)){
                Require((*v[m])[i].y==current[i].y && (*v[m|bit])[i].y==current[i].y,"hybrid oracle moved");
                // A subset of zero or two preceding factors has probability 1/3;
                // a particular singleton has probability 1/6.
                effect[axis]+=(double((*v[m|bit])[i].x)-(*v[m])[i].x) / ((m==0 || m==(7^bit))?3.:6.);
            }
        }
        const double pop=double(current[i].x)-was[i].x,other=double(anchor[i].x)-oldAnchor[i].x;
        report.closure.Add(pop-effect[0]-effect[1]-effect[2]);
        const double x=std::abs(feet[i].x-.5*(double(now.Grid.x)+old.Grid.x));
        const double z=std::abs(feet[i].y-.5*(double(now.Grid.y)+old.Grid.y));
        const double radius=2*std::max(x,z)/(double(now.Light.z)+old.Light.z);
        const U bin=radius<.125?0:radius<.5?1:radius<1?2:3;
        if(std::abs(pop)>report.all.pop.peak){
            report.peakPop=pop;report.peakDistance=radius;report.peakDominantZ=z>x;
            std::copy_n(effect,3,report.peakEffects);
        }
        report.bins[bin][z>x].Add(pop,other,effect);report.all.Add(pop,other,effect);
    }
}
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
    Attribution study{};
    const bool studyStatic=moveEye && !moveCloud;
    // Reuse the baseline old-layout scratch slot for counterfactual diagnostics;
    // no history, textures, additional row updates or probe taps proposed at runtime.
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
        if(studyStatic){
            auto redraw=[&](const SunConstants& s){return write(s,2,1,0,groups,groups);};
            const auto anchor=blockAnchor(current);
            const bool anchorChanged=f && !sameStudyLayout(blockAnchor(prev),anchor);
            Require(!anchorChanged || snap,"block anchor changed between canonical snaps");
            study.candidateChanges+=anchorChanged;
            auto anchored=redraw(anchor);
            for(U i=0;i<Lanes;++i){
                Require(anchored[i].y==fresh[i].y,"anchored oracle moved");
                study.actualPhysical.Add(fresh[i].x-fresh[i].y);
                study.anchorPhysical.Add(anchored[i].x-fresh[i].y);
                study.actualDirect+=fresh[i].z<1.f;
                study.candidateDirect+=anchored[i].z<1.f;
            }
            if(snap){
                auto before=anchorChanged?redraw(blockAnchor(prev)):anchored;
                // Probe always writes the same world receiver at each lane for this
                // frame. Copy the feet before replaying all distinct hybrid layouts.
                auto* out=results.As<XMFLOAT4>()+Lanes;
                const std::vector<XMFLOAT4> feet(out,out+Lanes);
                AttributeSnap(study,prev,current,old,fresh,before,anchored,feet.data(),redraw);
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
    if(studyStatic){
        size_t n=0;for(const auto& bs:study.bins)for(const auto& b:bs)n+=b.pop.n;
        Require(study.all.pop.n==recenter.n && n==recenter.n && study.closure.peak<1e-12,
                "per-distance axis attribution did not close");
        Require(study.candidateChanges>0 && study.candidateChanges<=snaps && study.actualPhysical.n==Frames*Lanes,
                "anchor never crossed a true boundary or added layout changes");
        if(set==2)Require(study.bins[3][0].pop.n && study.bins[3][1].pop.n && study.all.width.peak>0,
                          "holdout lost far receivers or width changes");
        else Require(study.all.width.peak==0,"fixed-width camera had a width effect");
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
    if(studyStatic)study.Report(set);
}
struct DispatchState {
    SunVolumeLayout layout{};decltype(g_SunVolumeMotions) motions{};
    bool complete{};U phase{};
    void Swap(){std::swap(layout,g_SunVolumeLayout);std::swap(motions,g_SunVolumeMotions);
                std::swap(complete,g_SunVolumeComplete);std::swap(phase,g_SunVolumeUpdatePhase);}
};
// Fixed world receivers, with static and moving density. The camera straddles the old
// rounding boundary on one or both axes; compare real cached draws with the
// original nearest-lattice policy. The two endpoint layouts may each be valid.
void jitter(Harness& h,VkPipeline writer,VkPipeline probe,U set,bool moving,Buffer& params,Buffer& results){
    const U n=set?129:128,g=(n+7)/8;
    const float texel=228.f/n;
    DispatchState legacyState;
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
// Fixed receivers; only camera altitude oscillates above the cloud stack.
// Compare against the exact unheld world-x/z/width layout at the same density.
void heightJitter(Harness& h,VkPipeline writer,VkPipeline probe,U set,bool moving,Buffer& params,Buffer& results){
    const U n=set?129:128,g=(n+7)/8;
    Constants m{};m.Quality.w=2;m.Trace={2000,0,1,1};m.Shape.w=.12f;
    m.Layer={20,38,.55f,1};m.AdditionalLayers[0].Layer={43,58,.45f,.7f};
    g_Settings.ShadowResolution=int(n);g_Settings.ShadowSlices=8;
    g_SunVolumeLayout={};g_SunVolumeComplete=false;g_SunVolumeUpdatePhase=0;
    direction=set?XMFLOAT3{.972f,.12f,-.195f}:XMFLOAT3{.55f,1,-.31f};
    const XMFLOAT4 receivers=set?XMFLOAT4{303.14f,58,-61.73f,0}:XMFLOAT4{.37f,4,-.61f,0};
    Stats oldPop,newPop,oldError,newError,jitterPop,jitterDifference;
    U oldGroups=0,newGroups=0,oldFull=0,newFull=0;
    std::vector<XMFLOAT4> lastOld,lastNew;
    SunConstants lastLegacy{};
    DispatchState legacyState;
    for(U f=0;f<32;++f){
        const bool step=f==16 || f==31;
        // Keep the frames adjacent to the two deliberate crossings at their
        // unperturbed endpoints to compare the SAME real (not suppressed) jump.
        float wobble=f!=15 && f!=31 && f%2 ? .004f:0.f;
        eye={receivers.x,60.f+(f>=16 && f<31?.12f:0.f)+wobble,receivers.z};
        float drift=moving?float(f)*(set?1.f/30.f:.32f):0.f;
        XMFLOAT4 wind{drift,-.38f*drift,-.6f*drift,.73f*drift};
        m.Wind={wind.x,wind.y,0,0};m.AdditionalLayers[0].Wind={wind.z,wind.w,0,0};
        SunConstants current=PrepareSunVolume(m),legacy=current;
        legacy.Light.z=6.f*std::abs(20.f-eye.y);
        const float texel=legacy.Light.z/n;
        legacy.Grid.x=std::round((eye.x+(20.f-58.f)*legacy.Light.x)/texel)*texel;
        legacy.Grid.y=std::round((eye.z+(20.f-58.f)*legacy.Light.y)/texel)*texel;
        const bool oldChanged=!f || !sameStudyLayout(lastLegacy,legacy);
        ID3D12GraphicsCommandList cmd{};DispatchSunVolume(&cmd,0,m,current);
        // Record both command paths at unchanged dispatch budget. Legacy
        // indexes/phases come from the real dispatcher, never hand-simulated.
        ID3D12GraphicsCommandList oldCmd{};
        legacyState.Swap();DispatchSunVolume(&oldCmd,0,m,legacy);legacyState.Swap();
        Require(!oldChanged || oldCmd.stride==1,"canonical grid was not refreshed");
        Require(std::abs(current.Light.z-legacy.Light.z)<=texel/32 &&
                std::abs(current.Grid.x-legacy.Grid.x)<=texel/32 &&
                std::abs(current.Grid.y-legacy.Grid.y)<=texel/32,"unbounded height-jitter layout");
        if(moving || !f || step)Require(sameStudyLayout(legacy,current),"genuine height/wind move delayed");
        if(moving)Require(cmd.blocks==oldCmd.blocks && cmd.phase==oldCmd.phase,"moving update cadence changed");
        auto draw=[&](const SunConstants& s,U slot,const ID3D12GraphicsCommandList& dispatch){
            *params.As<Params>()=Params{s.Grid,s.Light,s.Sampling,wind,m.Layer,m.AdditionalLayers[0].Layer,
                                         receivers,{dispatch.stride,dispatch.phase,slot,g},{f,set,0,0}};
            if(dispatch.blocks)h.Dispatch({{writer,dispatch.blocks}});
            h.Dispatch({{probe,Lanes/64}});
            return std::vector<XMFLOAT4>(results.As<XMFLOAT4>(),results.As<XMFLOAT4>()+Lanes);
        };
        auto was=draw(legacy,1,oldCmd),now=draw(current,0,cmd);
        oldGroups+=oldCmd.blocks;newGroups+=cmd.blocks;oldFull+=oldCmd.stride==1;newFull+=cmd.stride==1;
        for(U i=0;i<Lanes;++i){
            Require(was[i].y==now[i].y,"height jitter oracle moved");
            if(moving)Require(was[i].x==now[i].x,"moving density held across a resize");
            oldError.Add(was[i].x-was[i].y);newError.Add(now[i].x-now[i].y);
            if(!f)continue;
            oldPop.Add(was[i].x-lastOld[i].x);newPop.Add(now[i].x-lastNew[i].x);
            if(!step){
                jitterPop.Add(now[i].x-lastNew[i].x);
                jitterDifference.Add(was[i].x-lastOld[i].x);
            }
        }
        lastOld=std::move(was);lastNew=std::move(now);lastLegacy=legacy;
    }
    std::printf("height jitter N%u wind=%u: full %u -> %u, groups %u -> %u; micro-pop RMS/peak "
                "%.7f/%.7f -> %.7f/%.7f (%zu); all-step peak %.7f -> %.7f; analytic RMS/peak "
                "%.7f/%.7f -> %.7f/%.7f\n",n,moving,oldFull,newFull,oldGroups,newGroups,
                jitterDifference.Rms(),jitterDifference.peak,jitterPop.Rms(),jitterPop.peak,jitterPop.n,
                oldPop.peak,newPop.peak,oldError.Rms(),oldError.peak,newError.Rms(),newError.peak);
    if(!moving){
        Require(oldFull>=28 && newFull==3 && newGroups<oldGroups && jitterDifference.peak>0 && jitterPop.peak==0,
                "micro-height stability/cost regression");
        Require(newPop.peak<=oldPop.peak && newError.peak<=oldError.peak &&
                newError.Rms()<=oldError.Rms()+.0001,"height-jitter analytic/true-step regression");
    }
}
// Exercise the production history check with a layout that meets BOTH spatial
// bounds. Each invalidation must override it. Also check a slow continuous climb.
void heightRelease(){
    g_SimulationBound=false;
    for(U mode=0;mode<18;++mode){
        Constants m{};m.Quality.w=2;m.Trace={2000,0,1,1};m.Shape.w=.12f;
        m.Layer={20,38,.55f,1};m.AdditionalLayers[0].Layer={43,58,.45f,.7f};
        g_Settings.ShadowResolution=128;g_Settings.ShadowSlices=8;
        g_SunVolumeComplete=false;g_SunVolumeUpdatePhase=0;
        g_SimulationBound=mode==6 || mode==7;
        direction={0,1,0};eye={3.9f,60,-2.9f};
        auto frame=[&](U stride){
            auto s=PrepareSunVolume(m);ID3D12GraphicsCommandList c{};DispatchSunVolume(&c,0,m,s);
            Require(c.stride==stride,"unexpected height release work");return s;
        };
        auto cold=frame(1);eye.y+=.004f;
        Require(sameStudyLayout(cold,frame(0)),"micro height hold not exercised");
        switch(mode){
        case 0:m.Wind.y+=.01f;break;
        case 1:m.AdditionalLayers[0].Wind.z+=.01f;break;
        case 2:m.Evolution.x+=.01f;break;
        case 3:g_SunVolumeMotions[2].Wind[0].x+=.01f;break;
        case 4:++g_GeneratedSeed;break;
        case 5:++g_AppliedCustomNoise;break;
        case 6:++snapshot.Version;break;
        case 7:++g_SimulationHistoryRevision;break;
        case 8:m.Shape.x+=.01f;break;
        case 9:m.AdditionalLayers[0].Shape.x+=.01f;break;
        case 10:++g_Settings.ShadowSlices;break;
        case 11:++g_Settings.ShadowResolution;break;
        case 12:direction.x+=.02f;break;
        case 13:eye.y+=1;break;
        case 14:eye.z+=10;break;
        case 15:g_SunVolumeComplete=false;break;
        case 16:--m.Layer.x;break;
        case 17:++m.AdditionalLayers[0].Layer.y;break;
        }
        auto released=frame(1);
        Require(released.Light.z==6.f*std::abs(m.Layer.x-eye.y),"retained a width over a release");
        frame(0);
    }
    // Enough one-millimetre-per-frame height changes must escape the initial
    // width; never allow the window to drift up and out of contact with the eye.
    g_SimulationBound=false;g_Settings.ShadowResolution=129;g_Settings.ShadowSlices=8;
    g_SunVolumeComplete=false;g_SunVolumeUpdatePhase=0;direction={0,1,0};
    Constants m{};m.Quality.w=1;m.Layer={20,58,.55f,1};m.Trace={2000,0,1,1};m.Shape.w=.12f;
    U full=0,skipped=0;
    for(U f=0;f<100;++f){
        eye={0,60.f+float(f)*.001f,0};
        auto s=PrepareSunVolume(m);ID3D12GraphicsCommandList c{};DispatchSunVolume(&c,0,m,s);
        float exact=6*(eye.y-20);
        Require(std::abs(s.Light.z-exact)<=exact/(129*32),"slow ascent drifted from the requested footprint");
        Require(c.stride<=1 && !c.phase,"static height sequence partially updated");
        full+=c.stride==1;skipped+=c.stride==0;
    }
    Require(full>1 && skipped>full,"unbounded or ineffective slow-height restraint");
    std::printf("18 micro-height release paths; 100-frame slow ascent: %u full, %u retained.\n",full,skipped);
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
        release();heightRelease();
        Harness h;h.Init();Buffer params,cache,stamps,results;
        h.Alloc(params,sizeof(Params));h.Alloc(cache,Slots*129*129*9*sizeof(U));h.Alloc(stamps,Slots*129*129*sizeof(U));
        h.Alloc(results,2*Lanes*sizeof(XMFLOAT4));h.Bind(0,params);h.Bind(1,cache);h.Bind(2,stamps);h.Bind(3,results);
        auto writer=h.Compile("Write.spv","Write"),probe=h.Compile("Probe.spv","Probe");
        for(U set:{0u,1u,2u})for(bool eyeMotion:{false,true})for(bool windMotion:{false,true})
            run(h,writer,probe,set,eyeMotion,windMotion,params,cache,stamps,results);
        for(U set:{0u,1u}) for(bool moving:{false,true}) jitter(h,writer,probe,set,moving,params,results);
        for(U set:{0u,2u}) for(bool moving:{false,true}) heightJitter(h,writer,probe,set,moving,params,results);
    }catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}
