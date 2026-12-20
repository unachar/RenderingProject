// Built by test_sun_grid_wind_weave.py. Candidate is diagnostic only.
#include "harness.inc"
#include "host.inc"
namespace {
using U=uint32_t;
constexpr U Lanes=2048, Frames=36, End=30, Slots=3, Slices=8, MaxN=137, Guard=8192;
constexpr U Poison=0xca7eca7eu;
struct Params {XMFLOAT4 grid,light,sampling,wind,l0,l1,eye; XMUINT4 work,tag;};
struct Metric {
    double sq{}, peak{}; size_t n{};
    void Add(double v){Require(std::isfinite(v),"nonfinite");sq+=v*v;peak=std::max(peak,std::abs(v));++n;}
    double Rms()const{return std::sqrt(sq/n);}
};
bool study(Harness& h, VkPipeline prod,VkPipeline weave,VkPipeline probe,Buffer& params,Buffer& cache,
           Buffer& stamps,Buffer& results,U field,bool reverse){
    const U n=field==0?128:field==1?129:137, g=(n+7)/8, cells=n*n, words=cells*(1+Slices);
    Constants m{};m.Quality.w=2;m.Trace={2000,0,1,1};m.Shape.w=.12f;
    m.Layer={20,38,.55f,1};m.AdditionalLayers[0].Layer={43,58,.45f,.7f};
    g_Settings.ShadowResolution=int(n);g_Settings.ShadowSlices=Slices;
    direction=field==0?XMFLOAT3{.55f,1,-.31f}:field==1?XMFLOAT3{-.45f,1,.64f}:XMFLOAT3{.972f,.12f,-.195f};
    eye=field==0?XMFLOAT3{.37f,4,-.61f}:field==1?XMFLOAT3{-6.87f,5,7.43f}:XMFLOAT3{303.14f,56.8f,-61.73f};
    g_SunVolumeLayout={};g_SunVolumeComplete=false;g_SunVolumeUpdatePhase=0;
    std::fill_n(stamps.As<U>(),Slots*cells+Guard,~0u);
    std::fill_n(cache.As<U>(),Slots*words+Guard,Poison);
    std::array<Metric,2> lag{},step{},physical{};
    std::array<std::array<float,Lanes>,2> last{};
    std::array<std::vector<U>,2> ageStamp{std::vector<U>(n),std::vector<U>(n)};
    auto service=ageStamp;
    U phaseMask{},maxAge{},groups{},cols{},skips{};
    for(U f=0;f<Frames;++f){
        const U k=std::min(f,End);
        // 0..30 tick monotone, or reverse at tick 13; freeze exact final motion.
        float drift=reverse?(k>13?26.f-float(k):float(k)):float(k);
        drift*=field?.033333333f:.32f;
        const XMFLOAT4 wind=reverse?XMFLOAT4{-.43f*drift,drift,.82f*drift,-.54f*drift}:
                                    XMFLOAT4{drift,-.38f*drift,-.60f*drift,.73f*drift};
        m.Wind={wind.x,wind.y,0,0};m.AdditionalLayers[0].Wind={wind.z,wind.w,0,0};
        SunConstants sun=PrepareSunVolume(m);
        ID3D12GraphicsCommandList cmd{};DispatchSunVolume(&cmd,0,m,sun);
        Require(f?cmd.stride!=1:cmd.stride==1,"unexpected layout change");
        if(cmd.stride==4) phaseMask|=1u<<cmd.phase;
        if(!cmd.blocks) ++skips;
        groups+=cmd.blocks;
        std::array<std::vector<XMFLOAT4>,Slots> read;
        for(U slot=0;slot<Slots;++slot){
            bool fresh=slot==2;
            *params.As<Params>()={sun.Grid,sun.Light,sun.Sampling,wind,m.Layer,m.AdditionalLayers[0].Layer,
                                  {eye.x,eye.y,eye.z,0},{fresh?1u:cmd.stride,fresh?0u:cmd.phase,slot,g},{f,field,0,0}};
            if(cmd.blocks || fresh) h.Dispatch({{slot==1?weave:prod,fresh?g*g:cmd.blocks}});
            h.Dispatch({{probe,Lanes/64}});
            auto* r=results.As<XMFLOAT4>();read[slot].assign(r,r+Lanes);
        }
        std::array<U,2> written{};
        std::array<std::array<U,4>,2> hist{};
        for(U row=0;row<n;++row){
            auto* reference=cache.As<U>()+2*words+n*row;
            for(U version=0;version<2;++version){
                const U owner=version && (row/32+1)*32<=n?row%4:(row/8)%4;
                bool touched=cmd.blocks && (cmd.stride==1 || owner==cmd.phase);
                U& stamp=ageStamp[version][row];
                if(touched){stamp=f;written[version]+=n;}
                auto* s=stamps.As<U>()+version*cells+n*row;
                Require(std::all_of(s,s+n,[&](U v){return v==stamp;}),"wrong row addresses");
                // Equal wind states may legitimately skip a scheduled write on
                // reversal. Verify every serviced row against THIS frame's full
                // redraw instead of inferring density freshness from a timestamp.
                bool serviced=cmd.stride==1 || owner==g_SunVolumeUpdatePhase;
                if(serviced) service[version][row]=f;
                if(serviced || f>=End+3){
                    auto* target=cache.As<U>()+version*words+n*row;
                    for(U z=0;z<=Slices;++z)
                        Require(std::memcmp(target+z*cells,reference+z*cells,n*sizeof(U))==0,"fresh bytes differ");
                }
                U age=k-std::min(service[version][row],End);
                Require(age<=3,"stale beyond four-phase cycle");maxAge=std::max(maxAge,age);++hist[version][age];
            }
        }
        auto* cacheGuard=cache.As<U>()+Slots*words;auto* stampGuard=stamps.As<U>()+Slots*cells;
        Require(std::all_of(cacheGuard,cacheGuard+Guard,[](U v){return v==Poison;}) &&
                std::all_of(stampGuard,stampGuard+Guard,[](U v){return v==~0u;}),"write beyond logical cache");
        Require(written[0]==written[1] && hist[0]==hist[1],"changed per-frame work/age budget");
        cols+=written[0];
        for(U i=0;i<Lanes;++i)for(U v=0;v<2;++v){
            const float out=read[v][i].x, full=read[2][i].x;
            Require(read[2][i].y==read[v][i].y && out>=0 && out<=1,"receiver changed");
            const float err=out-full;
            if(!f || f>=End+3) Require(err==0,"did not fully settle");
            lag[v].Add(err);physical[v].Add(out-read[2][i].y);if(f)step[v].Add(err-last[v][i]);last[v][i]=err;
        }
    }
    Require(phaseMask==15 && maxAge==3 && skips>=2,"unexercised phase/age/settling");
    // Preserve quantitative ceilings for the production path on independent
    // direction/reversal and ragged-grid fixtures too. Improvements are OK.
    struct Limits{double rms, peak;};
    const Limits baseline[3][2]={{{.011192,.214786},{.011748,.251548}},{{.001143,.024573},{.001168,.025082}},
                                  {{.000814,.058884},{.001027,.070870}}};
    const auto& limit=baseline[field][reverse];
    Require(lag[0].Rms()<=limit.rms+.00005 && lag[0].peak<=limit.peak+.0005,"production aged-grid lag regression");
    // Targets are margins, not a floating point tolerance for byte comparisons.
    // A test for an experimental schedule should inform a future decision, not
    // require that an already-rejected candidate continues to perform badly.
    bool pass=lag[1].Rms()<.99*lag[0].Rms() && lag[1].peak<lag[0].peak &&
              step[1].Rms()<=step[0].Rms() && step[1].peak<=step[0].peak &&
              physical[1].Rms()<=physical[0].Rms() && physical[1].peak<=physical[0].peak;
    std::printf("N%u %s: %zu receiver-frames; groups/columns %u/%u each; max row age %u; "
                "lag RMS %.7f -> %.7f; peak %.7f -> %.7f; delta-error RMS %.7f -> %.7f; peak %.7f -> %.7f; "
                "analytic RMS %.7f -> %.7f; peak %.7f -> %.7f; %s\n",n,reverse?"cross/reverse":"along",lag[0].n,
                groups,cols,maxAge,lag[0].Rms(),lag[1].Rms(),lag[0].peak,lag[1].peak,step[0].Rms(),step[1].Rms(),
                step[0].peak,step[1].peak,physical[0].Rms(),physical[1].Rms(),
                physical[0].peak,physical[1].peak,pass?"passes gates":"does not pass");
    return pass;
}
}
int main(){try{
    Harness h;h.Init();Buffer params,cache,stamps,results;
    h.Alloc(params,sizeof(Params));h.Alloc(cache,(Slots*MaxN*MaxN*(Slices+1)+Guard)*sizeof(U));
    h.Alloc(stamps,(Slots*MaxN*MaxN+Guard)*sizeof(U));h.Alloc(results,Lanes*sizeof(XMFLOAT4));
    h.Bind(0,params);h.Bind(1,cache);h.Bind(2,stamps);h.Bind(3,results);
    auto prod=h.Compile("prod.spv","Write"), weave=h.Compile("weave.spv","Write"), probe=h.Compile("probe.spv","Probe");
    U passes=0;
    for(U field:{0u,1u,2u})for(bool reverse:{false,true})
        passes+=study(h,prod,weave,probe,params,cache,stamps,results,field,reverse);
    std::printf("Row-weave candidate: %u/6 cases pass all quality gates at equal update budgets.\n",passes);
}catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}}
