/*
Run a real buffer-backed cached and direct sky compute on a software Vulkan
device and compile both paths to DXIL separately. No native render/GPU claim.

set -eu
root=$PWD
compiler=${DXC:-$(command -v dxc)}
headers=${VULKAN_INCLUDE:-/usr/include}
scratch=$(mktemp -d)
trap 'rm -r -- "$scratch"' EXIT
cd "$scratch"
export XDG_CACHE_HOME="$scratch/cache"
sed -n '/^int main() {/q; p' "$root/tools/test_unified_field_software_vulkan.cpp" > sky_vulkan_fixture.inc
sed -n '/^int main(int argc/q; p' "$root/tools/test_planet_sky_scattering.cpp" > sky_oracle.inc
"${CXX:-c++}" -std=c++20 -O2 -Wall -Wextra -Werror -pedantic -I "$headers" -I "$root/source" -I "$scratch" \
  "$root/tools/test_planet_sky_cached.cpp" -l:libvulkan.so.1 -o test
./test --shader > test_sky.hlsl
args=(-T cs_6_0 -O3 -WX -Ges -Gis -I "$root/shader/hlsl")
for entry in BuildPlanetSunLut PublishPlanetSunLut SampleCachedSky; do
    defines=()
    if [[ $entry != SampleCachedSky ]]; then defines=(-D BUILD_SUN_LUT=1); fi
    if [[ ${PLANET_TEST_NO_CACHE:-0} == 1 ]]; then defines+=(-D PLANET_TEST_NO_CACHE=1); fi
    "$compiler" "${args[@]}" "${defines[@]}" -E "$entry" test_sky.hlsl -Fc "$entry.ll" -Fo "$entry.dxil"
    if grep -Eq 'dx.op.(textureLoad|sample)' "$entry.ll"; then exit 1; fi
    "$compiler" "${args[@]}" "${defines[@]}" -E "$entry" -spirv -fspv-target-env=vulkan1.2 -fvk-use-dx-layout \
        -fvk-t-shift 1 0 -fvk-u-shift 4 0 test_sky.hlsl -Fo "$entry.spv"
done
./test
*/

#include "sky_oracle.inc"

namespace CachedFixture
{
    using PlanetSkyFixture::Query;
    using PlanetSkyFixture::Response;
    using PlanetSkyFixture::Status;
    struct Key
    {
        float radius, thickness;
        uint32_t profile, epoch, width, height, samples, reserved;
    };
    struct Input { Query query; Key key; };
    struct Output { Response direct, cached; U4 cacheStatistics; };
    static_assert(sizeof(Input)==160 && sizeof(Output)==144);
    enum : uint32_t { NotReady=8, Mismatch=9, FallbackLimit=12 };
    constexpr const char* Shader=R"(
#if BUILD_SUN_LUT
#include "UnifiedPlanetSunLutCS.hlsl"
#else
#include "UnifiedPlanetSkyScattering.hlsli"
#if PLANET_TEST_NO_CACHE
// Regression against a reference that has never used the published cache.
#include "UnifiedPlanetSunLut.hlsli"
struct UnifiedPlanetSkyCachedResult
{
    UnifiedPlanetSkyScatteringResult Sky;
    uint4 CacheStatistics;
};
#else
#include "UnifiedPlanetSkyScatteringCached.hlsli"
#endif
struct Input
{
    UnifiedPlanetAtmosphereFrame Frame;
    UnifiedPlanetSkyScatteringParameters Parameters;
    float4 ViewLimit,SunDirection;
    UnifiedPlanetSunLutKey Key;
};
struct Output { UnifiedPlanetSkyScatteringResult Direct; UnifiedPlanetSkyCachedResult Cached; };
StructuredBuffer<Input> Queries : register(t0);
StructuredBuffer<float4> SunTable : register(t1);
ByteAddressBuffer Metadata : register(t2);
RWStructuredBuffer<Output> Results : register(u2);
[numthreads(64,1,1)]
void SampleCachedSky(uint3 id : SV_DispatchThreadID)
{
    uint n,stride,nOut,strideOut;
    Queries.GetDimensions(n,stride);
    Results.GetDimensions(nOut,strideOut);
    if (any(id.yz!=0u) || id.x>=min(n,nOut) || stride!=160u || strideOut!=144u)
        return;
    const Input q=Queries[id.x];
    Output r;
    r.Direct=UnifiedPlanetSkySingleScatter(q.Frame,q.ViewLimit.xyz,q.SunDirection.xyz,q.ViewLimit.w,q.Parameters);
#if PLANET_TEST_NO_CACHE
    r.Cached.Sky=r.Direct;
    r.Cached.CacheStatistics=0;
#else
    r.Cached=UnifiedPlanetSkySingleScatterCached(q.Frame,q.ViewLimit.xyz,q.SunDirection.xyz,q.ViewLimit.w,q.Parameters,
                                              q.Key,SunTable,Metadata);
#endif
    Results[id.x]=r;
}
#endif
)";

    class VulkanFixture
    {
        Harness& h;
        VkPipeline build,publish,query;
    public:
        explicit VulkanFixture(Harness& harness):h(harness),
            build(h.Compile("BuildPlanetSunLut.spv","BuildPlanetSunLut")),
            publish(h.Compile("PublishPlanetSunLut.spv","PublishPlanetSunLut")),
            query(h.Compile("SampleCachedSky.spv","SampleCachedSky")) {}

        void BindQuery(Buffer& in,Buffer& lut,Buffer& meta,Buffer& out,VkDeviceSize gridRange=VK_WHOLE_SIZE,
                       VkDeviceSize metaRange=VK_WHOLE_SIZE)
        {
            Harness::Fill(out,0xcc);
            h.Bind(1,in); h.Bind(2,lut,gridRange); h.Bind(3,meta,metaRange); h.Bind(6,out);
        }

        void BuildAndQuery(Buffer& constants,Buffer& in,Buffer& lut,Buffer& meta,Buffer& out,
                           uint32_t groups,bool doPublish)
        {
            Harness::Fill(meta,0);
            Harness::Fill(lut,0xcc);
            BindQuery(in,lut,meta,out);
            h.Bind(0,constants); h.Bind(4,lut); h.Bind(5,meta);
            const auto n=static_cast<uint32_t>((in.size/sizeof(Input)+63)/64+1);
            h.Dispatch({{build,groups},{publish,doPublish ? 1u : 0u},{query,n}});
            Require(Tail(out,in.size/sizeof(Input)*sizeof(Output)),"Sky dispatch wrote the output tail");
        }

        void QueryOnly(Buffer& in,Buffer& lut,Buffer& meta,Buffer& out,
                       VkDeviceSize gridRange=VK_WHOLE_SIZE,VkDeviceSize metaRange=VK_WHOLE_SIZE)
        {
            BindQuery(in,lut,meta,out,gridRange,metaRange);
            h.Dispatch({{query,static_cast<uint32_t>((in.size/sizeof(Input)+63)/64+1)}});
            Require(Tail(out,in.size/sizeof(Input)*sizeof(Output)),"Query wrote the output tail");
        }
    };

    float HorizonMu(double radius,double altitude)
    {
        return -static_cast<float>(std::sqrt(altitude*(2.0*radius+altitude))/(radius+altitude));
    }
    void SameView(const Response& direct,const Response& cached)
    {
        Require(cached.status==direct.status && cached.ground==direct.ground && cached.start==direct.start &&
                cached.end==direct.end && cached.transmittance==direct.transmittance &&
                cached.statistics[0]==direct.statistics[0] && cached.statistics[2]==direct.statistics[2] &&
                cached.statistics[3]==direct.statistics[3],
                "Cached solar path changed view clipping, attenuation, or occultation");
    }
    void Neutral(const Response& r,uint32_t status,bool ground=false)
    {
        Require(r.status==status && r.ground==uint32_t(ground) && r.radiance==F4{} &&
                r.transmittance==F4{1,1,1,1} && r.start==0 && r.end==0,
                "Refused sky returned a consumable or partially integrated output (status "+
                std::to_string(r.status)+", expected "+std::to_string(status)+")");
    }

    void Run(Harness& h)
    {
        constexpr F4 up{0,1,0,1e7f}, down{0,-1,0,1e7f}, sunUp{0,1,0,0}, sunDown{0,-1,0,0};
        uint64_t directSolar=0,cachedSolar=0,ozone=0,cachedHits=0,totalDark=0;
        double deltaL=0,oracleL=0,oracleT=0,deltaT=0,deltaTwilight=0;
        unsigned valid=0,shadows=0,refusals=0,zero=0;
        VulkanFixture gpu(h);
        for (const Key key : {Key{6360000,100000,1,29,256,64,64,0},Key{350000,100000,1,73,256,64,64,0}})
        {
            std::vector<Input> cases;
            std::vector<const char*> tags;
            auto add=[&](const char* tag,float altitude,F4 v,F4 s) -> Input& {
                Query q=PlanetSkyFixture::Earth(altitude,v,s);
                q.frame.groundRadiusMetres=key.radius;
                cases.push_back({q,key}); tags.push_back(tag);
                return cases.back();
            };
            add("noon",0,up,sunUp);
            add("night",0,up,sunDown);
            add("twilight",0,up,{1,key.radius>1e6f ? -.0125f : -.045f,0,0});
            add("deep-twilight",0,up,{1,-.10f,0,0});
            add("high-negative-sun",50000,up,{1,-.03f,0,0});
            add("oblique",0,{1,.12f,0,1e7f},{.8f,.6f,0,0});
            add("orbit-nadir",400000,down,sunUp);
            const float limbMu=HorizonMu(double(key.radius)+5000,400000-5000);
            add("orbit-limb",400000,{std::sqrt(1-limbMu*limbMu),limbMu,0,1e7f},sunUp);
            add("short-interval",10000,{0,1,0,110},sunUp);
            add("medium-taper",12000,{0,.45f,1,1e7f},{1,.02f,0,0});
            add("thin-ozone-arc",94000,{0,1,0,60},{std::sqrt(1-.1290985f*.1290985f),-.1290985f,0,0});
            add("turned-up-axis",1500,{0,.55f,1,1e7f},{.3f,.7f,-.5f,0}).query.frame.up={0,0,1};
            add("zero-sun",0,up,sunUp).query.sunAndG={0,0,0,.77f};
            add("absorption-only",0,up,sunUp).query.betaRayleighMieScatter={};
            const size_t compareCount=cases.size();
            add("old-epoch",0,up,sunUp).key.epoch--;
            add("one-ulp-radius",0,up,sunUp).key.radius=std::nextafter(key.radius,1e9f);
            add("wrong-layout",0,up,sunUp).key.width--;
            add("unsupported-profile",0,up,sunUp).key.profile=2;
            add("legacy",0,up,sunUp).query.frame.enabled=0;
            add("vacuum",400000,up,sunUp);
            add("ground-immediate",0,down,sunUp);
            auto& tangent=add("solar-ground-tangent",1400,{0,1,0,.001f},sunUp);
            tangent.query.budgets[0]=2;
            tangent.query.sunDirection[1]=HorizonMu(key.radius,1400);
            tangent.query.sunDirection[0]=std::sqrt(1.0f-tangent.query.sunDirection[1]*tangent.query.sunDirection[1]);

            const float ozoneMu=HorizonMu(double(key.radius)+40000,94000-40000);
            add("solar-ozone-tangent",94000,{0,1,0,.001f},
                {std::sqrt(1.0f-ozoneMu*ozoneMu),ozoneMu,0,0}).query.budgets[0]=2;

            Buffer constants,in,lut,meta,out;
            const uint32_t gridSize=key.width*key.height;
            h.Alloc(constants,sizeof(Key)); h.Alloc(in,cases.size()*sizeof(Input)); h.Alloc(lut,gridSize*sizeof(F4));
            h.Alloc(meta,48); h.Alloc(out,(cases.size()+3)*sizeof(Output));
            *constants.As<Key>()=key;
            std::memcpy(in.data,cases.data(),cases.size()*sizeof(Input));
            const auto groups=(gridSize+63)/64;
            gpu.BuildAndQuery(constants,in,lut,meta,out,groups,true);
            Require(meta.As<uint32_t>()[9]==key.epoch,"Test table failed publication");
            const auto* output=out.As<Output>();
            for (size_t i=0;i<compareCount;++i)
            {
                const auto& r=output[i];
                SameView(r.direct,r.cached);
                Require(r.cached.status==0,"Valid cached sky failed at "+std::string(tags[i])+
                        ", status="+std::to_string(r.cached.status));
                const auto o=PlanetSkyFixture::Reference(cases[i].query);
                Require(r.cacheStatistics[2]==0 && r.cached.statistics[1]==0 &&
                        r.cacheStatistics[3]+r.cacheStatistics[0]+r.cached.statistics[3]==r.cached.statistics[2] &&
                        r.cacheStatistics[1]<=r.cacheStatistics[0]*4,
                        "Successful LUT sample failed to replace direct solar integration");
                if (i==0)
                    Require(r.cacheStatistics[0]==r.direct.statistics[0] && r.direct.statistics[1]>0,
                            "Cached noon path did not consume published texels");
                if (i==1)
                {
                    Require(r.cached.radiance==F4{} && r.cached.statistics[3]==r.cached.statistics[0] &&
                            r.cacheStatistics==U4{},"Occulted sun leaked or consumed table work");
                    totalDark+=r.cached.statistics[3];
                }
                if (i==2 || i==3 || i==4)
                {
                    Require(o.lit>0 && r.cached.radiance[2]>0,"Low visible sun was treated as blocked");
                    if (i==2 || i==3)
                        Require(o.blocked>0 && r.cached.statistics[3]>0 && r.cacheStatistics[0]>0,
                                "Twilight did not exercise simultaneous occulted and unoccluded samples");
                    ++shadows;
                }
                if (i==10 && key.radius>1e6f)
                    Require(r.cacheStatistics[1]>0,"Upper thin ozone case did not exercise the clipped integral");
                if (i==12 || i==13)
                {
                    Require(r.cached.radiance==F4{} && r.cacheStatistics==U4{} && r.cached.statistics[2]==0,
                            "A non-illuminating ray consumed the sun cache");
                    ++zero;
                }
                ++valid;
                directSolar+=r.direct.statistics[1];
                cachedSolar+=r.cached.statistics[1];
                ozone+=r.cacheStatistics[1];
                cachedHits+=r.cacheStatistics[0];
                for (unsigned c=0;c<3;++c)
                {
                    const double dL=std::abs(double(r.cached.radiance[c])-r.direct.radiance[c]);
                    const double oL=std::abs(double(r.cached.radiance[c])-o.l[c]);
                    const double oT=std::abs(double(r.cached.transmittance[c])-o.t[c]);
                    deltaL=std::max(deltaL,dL); oracleL=std::max(oracleL,oL); oracleT=std::max(oracleT,oT);
                    deltaT=std::max(deltaT,std::abs(double(r.cached.transmittance[c])-r.direct.transmittance[c]));
                    if (i>=2 && i<=4)
                        deltaTwilight=std::max(deltaTwilight,dL);
                    Require(dL<.0015+.03*o.l[c] && oL<.0023+.07*o.l[c] && oT<.012,
                            "Sky oracle error at "+std::string(tags[i])+" radius "+std::to_string(key.radius)+
                            " channel "+std::to_string(c)+": deltaL "+std::to_string(dL)+" oracleL "+
                            std::to_string(oL)+" oracleT "+std::to_string(oT));
                }
            }

            const std::array<uint32_t,8> expected{Mismatch,Mismatch,Mismatch,uint32_t(Status::InvalidInput),
                uint32_t(Status::Legacy),uint32_t(Status::Miss),uint32_t(Status::GroundBlocked),uint32_t(Status::AmbiguousLimb)};
            for (size_t i=0;i<expected.size();++i)
            {
                Neutral(output[compareCount+i].cached,expected[i],i==6);
                ++refusals;
            }

            const Output& ozoneTangent=output[compareCount+expected.size()];
            SameView(ozoneTangent.direct,ozoneTangent.cached);
            Require(ozoneTangent.cached.status==0 && ozoneTangent.cacheStatistics==U4{0,0,2,0} &&
                    ozoneTangent.direct.statistics==ozoneTangent.cached.statistics &&
                    ozoneTangent.direct.radiance==ozoneTangent.cached.radiance,
                    "Ozone support tangent did not take the exact fallback");

            // A bad published tap may use the exact same bounded A integral,
            // not vacuum. More than four fallbacks refuses the whole result.
            std::fill_n(lut.As<F4>(),gridSize,F4{3,7,11,0});
            in.As<Input>()[0].query.budgets[0]=4;
            in.As<Input>()[1]=cases[0];
            in.As<Input>()[1].query.budgets[0]=5;
            gpu.QueryOnly(in,lut,meta,out);
            SameView(output[0].direct,output[0].cached);
            Require(output[0].direct.radiance==output[0].cached.radiance &&
                    output[0].direct.statistics==output[0].cached.statistics &&
                    output[0].cacheStatistics==U4{0,0,4,0},
                    "Four corrupt-tap fallbacks were not the exact A integral");
            Neutral(output[1].cached,FallbackLimit);
            Require(output[1].cacheStatistics[2]==4,"Fallback-cap diagnostic did not count four executed fallbacks");
            ++refusals;

            // Damaged, short, or pending resources are rejected globally;
            // never reinterpret an unrelated/partial table as a vacuum.
            gpu.QueryOnly(in,lut,meta,out,(gridSize-1)*sizeof(F4));
            Neutral(output[0].cached,NotReady); ++refusals;
            in.As<Input>()[1]=cases[1]; // A dark ray needs no published column.
            gpu.QueryOnly(in,lut,meta,out,VK_WHOLE_SIZE,44);
            Neutral(output[0].cached,NotReady); ++refusals;
            SameView(output[1].direct,output[1].cached);
            Require(output[1].cached.radiance==F4{} && output[1].cacheStatistics==U4{},
                    "A fully occulted ray unnecessarily read unbound metadata");
            gpu.BuildAndQuery(constants,in,lut,meta,out,groups-1,true);
            Neutral(output[0].cached,NotReady); ++refusals;
            gpu.BuildAndQuery(constants,in,lut,meta,out,groups,false);
            Neutral(output[0].cached,NotReady); ++refusals;
        }
        Require(cachedSolar==0 && cachedHits>200 && directSolar>3000 && ozone>0 && totalDark>30 && deltaT==0,
                "Missing sunny, occluded, upper ozone or shared transmittance coverage");
        std::printf("Cached planetary sky: %u double/A comparisons (%u twilight/high sun, %u no-scatter), "
                    "%u refusals; max |L cached-A| %.8g (twilight %.8g), |L cached-double| %.8g, "
                    "|T cached-A| %.8g, |T cached-double| %.8g\n",
                    valid,shadows,zero,refusals,deltaL,deltaTwilight,oracleL,deltaT,oracleT);
        std::printf("Observed per-ray solar workload: %llu direct full density evaluations -> %llu exact, "
                    "%llu O3-only evaluations; %llu cached lit and %llu fully occulted night samples. "
                    "Four exact fallbacks matched direct A bit-for-bit on each radius.\n",
                    static_cast<unsigned long long>(directSolar),static_cast<unsigned long long>(cachedSolar),
                    static_cast<unsigned long long>(ozone),static_cast<unsigned long long>(cachedHits),
                    static_cast<unsigned long long>(totalDark));
    }
}

int main(int argc,char** argv)
{
    if (argc==2 && std::string(argv[1])=="--shader") {std::fputs(CachedFixture::Shader,stdout);return 0;}
    try {Harness h;h.Init();CachedFixture::Run(h);}
    catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}
