// Uses the original R14 host layout producer and GPU cache/receiver on Linux.
#include "harness.inc"
#include "host.inc"
namespace {
using U=uint32_t;
constexpr U n=129,layers=8,lanes=128*64,groups=(n+7)/8;
struct Params {XMFLOAT4 grid,light,sampling,wind,l0,l1,eye;XMUINT4 work,tag;};
struct Errors {
    double peak{},sum{};size_t count{};
    void add(double d){Require(std::isfinite(d),"nonfinite");peak=std::max(peak,std::abs(d));sum+=d*d;++count;}
    double rms()const{return count?std::sqrt(sum/count):0;}
};
void run(Harness& h,VkPipeline writer,VkPipeline probe,Buffer& params,Buffer& results,Buffer& ha,Buffer& hb,U mode)
{
    Constants m{};m.Quality.w=2;m.Trace={2000,0,1,1};m.Shape.w=.12f;
    m.Layer={20,38,.55f,1};m.AdditionalLayers[0].Layer={43,58,.45f,.7f};
    g_Settings.ShadowResolution=n;g_Settings.ShadowSlices=layers;g_Settings.ShaftSteps=64;
    g_SunVolumeLayout={};g_SunVolumeComplete=false;g_SunVolumeUpdatePhase=0;
    direction={.972f,.12f,-.195f};
    std::vector<XMFLOAT4> last(lanes);std::vector<bool> previouslyBlocked(lanes);
    size_t falseReleases{},trueReleases{},falseBright{},caseCount{},allTested{};
    Errors release[4], alignedWithPriorGeometry, reprojectedOnly,temporalStep[3],difference[2],leakage,anchorDiff;size_t extraRays{},anchorEvents{},alignedFrames{};float previousHeight{};
    for(U f=0;f<60;++f){
        float climb=mode==3?0:float(std::min(f,10u))-float(std::clamp(int(f)-12,0,8));
        eye={303.14f,57.5f+climb*1.4f+(mode==5?.01f*float(f):0.f),-61.73f};
        float drift=(mode==1||mode==2||mode==5)?.49f*float(std::min(f,22u)):0;
        XMFLOAT4 wind={drift,-.38f*drift,-.6f*drift,.73f*drift};
        m.Wind={wind.x,wind.y,0,0};m.AdditionalLayers[0].Wind={wind.z,wind.w,0,0};
        auto s=PrepareSunVolume(m);ID3D12GraphicsCommandList c{};DispatchSunVolume(&c,0,m,s);
        h.Bind(4,f%2?hb:ha);h.Bind(5,f%2?ha:hb);
        *params.As<Params>()={s.Grid,s.Light,s.Sampling,wind,m.Layer,m.AdditionalLayers[0].Layer,
              {eye.x,eye.y,eye.z,f?previousHeight:eye.y},{c.stride,c.phase,0,groups},{f,2,mode,0}};
        if(c.blocks)h.Dispatch({{writer,c.blocks}});
        h.Dispatch({{probe,lanes/64}});
        for(U i=0;i<lanes;++i){
            XMFLOAT4 q=results.As<XMFLOAT4>()[i],tag=results.As<XMFLOAT4>()[i+lanes];++allTested;
            XMFLOAT4 a=results.As<XMFLOAT4>()[2*lanes+i];
            anchorDiff.add(a.x-q.x);extraRays+=bool(a.z);anchorEvents+=bool(a.y);alignedFrames+=bool(a.w);
            Require(q.x>=0&&q.y>=0&&q.z>=0&&q.w>=0&&q.x<=1.001f&&q.y<=1.001f&&q.z<=1.001f&&q.w<=1,
                    "invalid light level");
            if(tag.w){
                ++caseCount;falseReleases+=tag.y&&!tag.z;trueReleases+=bool(tag.z);
                falseBright+=tag.y&&!tag.z&&q.y-q.x>.05;
                difference[0].add(q.y-q.x);difference[1].add(q.z-q.x);
                temporalStep[0].add(q.x-last[i].x);temporalStep[1].add(q.y-last[i].y);temporalStep[2].add(q.z-last[i].z);
            }
            if(tag.x){leakage.add(q.x);leakage.add(q.y);leakage.add(q.z);leakage.add(a.x);}
            if((mode==2||mode==5)&&f==30&&previouslyBlocked[i]&&q.w>.97){
                release[0].add(q.x-q.w);release[1].add(q.y-q.w);release[2].add(q.z-q.w);release[3].add(a.x-q.w);
                (tag.z?alignedWithPriorGeometry:reprojectedOnly).add(q.z-q.w);
            }
            previouslyBlocked[i]=tag.x!=0;last[i]=q;
        }
        previousHeight=eye.y;
    }
    std::printf("mode %u: %zu cells, %zu valid histories, true releases %zu; nearest-bit false signals %zu (lift >.05: %zu); "
                "RMS temporal step base/bit/same-ray %.7f/%.7f/%.7f; max diff vs base %.6f/%.6f; covered %.8f\n",
                mode,allTested,caseCount,trueReleases,falseReleases,falseBright,temporalStep[0].rms(),
                temporalStep[1].rms(),temporalStep[2].rms(),difference[0].peak,difference[1].peak,leakage.peak);
    Require(caseCount>450000 && leakage.peak<=1.01e-5,"incorrect histories or covered leakage");
    std::printf("  fixed-anchor partial: %zu events; %zu additional center rays / %zu participating samples; %zu aligned, max diff vs baseline %.7f\n",
                anchorEvents,extraRays,allTested,alignedFrames,anchorDiff.peak);
    if(mode!=2)Require(anchorEvents==0 && anchorDiff.peak==0,"unproven anchor event");
    if(mode<2||mode==5)Require(extraRays==0,"unexpected center ray");
    if(mode!=2&&mode!=5)Require(trueReleases==0 && difference[1].peak==0,"unchanged geometry must not react");
    if(mode<2)Require(falseReleases==0 && difference[0].peak==0,"cloud/cache/wind alone must not react");
    if(mode==3||mode==4)Require(falseBright>100 && temporalStep[1].rms()>temporalStep[0].rms()*1.3,
                        "jittered stationary edge was not a meaningful false-release case");
    if(mode==2||mode==5){
        std::printf("release frame: %zu bright cells; baseline/bit/same-ray/anchor max lag %.7f/%.7f/%.7f/%.7f\n",
                    release[0].count,release[0].peak,release[1].peak,release[2].peak,release[3].peak);
        std::printf("  same-ray max lag when prior geometry confirms/does not confirm release: %.7f (%zu) / %.7f (%zu)\n",
                    alignedWithPriorGeometry.peak,alignedWithPriorGeometry.count,reprojectedOnly.peak,reprojectedOnly.count);
        Require(trueReleases>100 && release[0].count>1500 && release[0].peak>.8 && alignedWithPriorGeometry.peak<.001,
                "real geometry release not recovered");
        if(mode==2)Require(release[1].peak<.001 && release[2].peak<.001 && release[3].peak<.001 && reprojectedOnly.count==0,
                "aligned blocker disappearance not exercised");
        if(mode==5)Require(falseReleases>0 && reprojectedOnly.count>0 && reprojectedOnly.peak>.5 &&
                release[3].peak==release[0].peak, "reprojected pixel vs world-ray ambiguity not exercised");
    }
}
}
int main(){try{
    Harness h;h.Init();Buffer params,cache,stamps,results,ha,hb;
    h.Alloc(params,sizeof(Params));h.Alloc(cache,2*n*n*(layers+1)*sizeof(U));h.Alloc(stamps,2*n*n*sizeof(U));
    h.Alloc(results,3*lanes*sizeof(XMFLOAT4));h.Alloc(ha,2*lanes*sizeof(XMFLOAT4));h.Alloc(hb,2*lanes*sizeof(XMFLOAT4));
    h.Bind(0,params);h.Bind(1,cache);h.Bind(2,stamps);h.Bind(3,results);
    auto writer=h.Compile("Write.spv","Write"),probe=h.Compile("Probe.spv","Probe");
    for(U mode=0;mode<6;++mode)run(h,writer,probe,params,results,ha,hb,mode);
}catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}}
