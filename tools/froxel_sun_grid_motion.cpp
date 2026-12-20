// CPU Vulkan replay. Old layout is rebuilt with today's wind for matched-pose
// attribution, never consumed as next frame's live history.
#include "harness.inc"
#include "host.inc"
namespace {
using U=uint32_t;
constexpr U n=129,layers=8,lanes=128*64,groups=(n+7)/8,frames=86;
struct Params {XMFLOAT4 grid,light,sampling,wind,l0,l1,eye;XMUINT4 work,tag;};
struct Metric {size_t num{};double sq{},peak{};void add(double d){
    Require(std::isfinite(d),"non-finite");++num;sq+=d*d;peak=std::max(peak,std::abs(d));
}double rms()const{return num?std::sqrt(sq/num):0;}};
struct Metrics {Metric raw,history,candidate;void add(XMFLOAT4 a,XMFLOAT4 b){
    raw.add(a.x-b.x);history.add(a.y-b.y);candidate.add(a.z-b.z);
}void report(const char* label)const{
    std::printf("%s %zu: raw %.6f/%.6f, history %.6f/%.6f, candidate %.6f/%.6f RMS/peak\n",
                label,raw.num,raw.rms(),raw.peak,history.rms(),history.peak,candidate.rms(),candidate.peak);
}};
void run(Harness& h,VkPipeline writer,VkPipeline probe,Buffer& params,Buffer& results,Buffer& ha,Buffer& hb,
         bool moving,bool roof,bool verifyBaseline){
    Constants m{};m.Quality.w=2;m.Trace={2000,0,1,1};m.Shape.w=.12f;
    m.Layer={20,38,.55f,1};m.AdditionalLayers[0].Layer={43,58,.45f,.7f};
    g_Settings.ShadowResolution=n;g_Settings.ShadowSlices=layers;g_Settings.ShaftSteps=64;
    g_SunVolumeLayout={};g_SunVolumeComplete=false;g_SunVolumeUpdatePhase=0;
    direction={.972f,.12f,-.195f};SunConstants prev{};U snaps{},stripes{};
    float previousHeight{},minWidth=1e20f,maxWidth{};Metrics pops{},physical{},reopen[5]{};Metric covered{};
    size_t worsePops{};double worstLocalIncrease{};
    std::vector<bool> wasBlocked(lanes);
    for(U f=0;f<frames;++f){
        // Rise, hold, descend, hold. Camera always moves enough to leave the
        // R13 micro-height hysteresis. Only the camera moves in the static case.
        float climb=float(std::min(f,10u))-float(std::clamp(int(f)-12,0,8));
        eye={303.14f,57.5f+climb*1.4f,-61.73f};
        float drift=moving?.49f*float(std::min(f,22u)):0;
        XMFLOAT4 wind={drift,-.38f*drift,-.6f*drift,.73f*drift};
        m.Wind={wind.x,wind.y,0,0};m.AdditionalLayers[0].Wind={wind.z,wind.w,0,0};
        auto s=PrepareSunVolume(m);ID3D12GraphicsCommandList c{};DispatchSunVolume(&c,0,m,s);
        minWidth=std::min(minWidth,s.Light.z);maxWidth=std::max(maxWidth,s.Light.z);
        bool change=f && s.Light.z!=prev.Light.z;snaps+=change;stripes+=c.stride==4;
        if(change)Require(c.stride==1,"width change did not refresh");
        h.Bind(4,f%2?hb:ha);h.Bind(5,f%2?ha:hb);
        auto draw=[&](const SunConstants& gc,U slot,U stride,U phase,U blocks){
            *params.As<Params>()={gc.Grid,gc.Light,gc.Sampling,wind,m.Layer,m.AdditionalLayers[0].Layer,
                    {eye.x,eye.y,eye.z,f?previousHeight:eye.y},{stride,phase,slot,groups},{f,2,roof,slot}};
            if(blocks)h.Dispatch({{writer,blocks}});
            h.Dispatch({{probe,lanes/64}});
            return std::vector<XMFLOAT4>(results.As<XMFLOAT4>(),results.As<XMFLOAT4>()+lanes);
        };
        auto now=draw(s,0,c.stride,c.phase,c.blocks);
        for(U i=0;i<lanes;++i){
            const XMFLOAT4 q=now[i],extra=results.As<XMFLOAT4>()[lanes+i];
            Require(q.x>=0 && q.x<=1 && q.y>=0 && q.y<=1.001 && q.z>=0 && q.z<=1.001
                    && q.w>=0 && q.w<=1 && extra.z<.001,"invalid emission/reprojection");
            if(f>=2 && f<30)physical.add(q,{q.w,q.w,q.w,0});
            if(extra.x!=0)covered.add(q.y);
            if(f==29)wasBlocked[i]=extra.x!=0;
            if(wasBlocked[i] && q.w>.97f && q.x>.97f && (f==30||f==33||f==38||f==55||f==85))
                reopen[(f==30)?0:(f==33)?1:(f==38)?2:(f==55)?3:4].add(q,{q.x,q.x,q.x,0});
        }
        if(change){
            auto old=draw(prev,1,1,0,groups*groups);
            for(U i=0;i<lanes;++i){
                Require(now[i].w==old[i].w,"changed current oracle");pops.add(now[i],old[i]);
                double increase=std::abs(now[i].z-old[i].z)-std::abs(now[i].y-old[i].y);
                worsePops+=increase>.001;worstLocalIncrease=std::max(worstLocalIncrease,increase);
            }
        }
        prev=s;previousHeight=eye.y;
    }
    std::printf("low sun, cloud wind %d, moving blocker %d, %u width changes (%.1f..%.1f world units), %u quarter-updates\n",
                moving,roof,snaps,minWidth,maxWidth,stripes);
    std::printf("candidate local pop increase >.001: %zu; worst additional jump %.6f\n",worsePops,worstLocalIncrease);
    pops.report("same-pose width+coupled origin change");physical.report("error vs controlled-current oracle");
    Require(snaps>=16 && pops.raw.peak>.04 && pops.history.rms()<pops.raw.rms(),"width/temporal cases not exercised");
    if(moving)Require(stripes>0,"no rotating row updates");
    // Longer-lived brightness or a floor on RGB without per-source evidence is
    // not a complete fix: real moving clouds can amplify the worst layout pop;
    // the symmetric floor trades some static-cloud edge quality for recovery.
    if(verifyBaseline && !moving)Require(pops.candidate.rms()>pops.history.rms() && worstLocalIncrease>.005,
                       "candidate tradeoff not observed on static cloud");
    if(verifyBaseline && moving && !roof)Require(pops.history.peak>pops.raw.peak && physical.history.rms()>physical.raw.rms(),
                              "peak/temporal-vs-spatial tradeoff not reproduced");
    if(roof){
        std::printf("covered history leakage %.7g (%zu receiver-frames)\n",covered.peak,covered.num);
        Require(covered.peak<=1.01e-5 && covered.num>100,"dark rejection");
        const unsigned framesSinceRelease[]={0,3,8,25,55};
        for(size_t j=0;j<5;++j){
            std::printf("release +%u frames: ",framesSinceRelease[j]);reopen[j].report("bright previously blocked vs current");
            Require(reopen[j].history.num>100,"missing disocclusion");
        }
        Require(reopen[4].history.peak<.008,"disocclusion did not settle after 55 frames");
        if(verifyBaseline)Require(reopen[0].history.peak>.8 && reopen[0].candidate.peak<.46,
                                  "baseline release lag not reproduced");
    }
}
}
int main(int argc,char** argv){try{
    const bool verifyBaseline=argc==2 && std::string(argv[1])=="--verify-r14-baseline";
    Harness h;h.Init();Buffer params,cache,stamps,results,ha,hb;
    h.Alloc(params,sizeof(Params));h.Alloc(cache,2*n*n*(layers+1)*sizeof(U));h.Alloc(stamps,2*n*n*sizeof(U));
    h.Alloc(results,2*lanes*sizeof(XMFLOAT4));h.Alloc(ha,lanes*2*sizeof(float));h.Alloc(hb,lanes*2*sizeof(float));
    h.Bind(0,params);h.Bind(1,cache);h.Bind(2,stamps);h.Bind(3,results);
    auto writer=h.Compile("Write.spv","Write"),probe=h.Compile("Probe.spv","Probe");
    for(auto test:{std::pair{false,false},std::pair{true,false},std::pair{true,true}})
        run(h,writer,probe,params,results,ha,hb,test.first,test.second,verifyBaseline);
}catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}}
