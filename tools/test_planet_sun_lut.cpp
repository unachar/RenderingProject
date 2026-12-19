/*
Buffer-backed CPU-Vulkan dispatch test for a planet-local sun column LUT.
No D3D12 runtime, actual texture binding, renderer or GPU performance claim.
Linux with Vulkan headers, a CPU ICD (e.g. Lavapipe), C++17, and Microsoft DXC.
Run from repo root with VK_DRIVER_FILES set as needed:

set -eu
root=$PWD
compiler=${DXC:-$(command -v dxc)}
headers=${VULKAN_INCLUDE:-/usr/include}
scratch=$(mktemp -d)
trap 'rm -r -- "$scratch"' EXIT
cd "$scratch"
export XDG_CACHE_HOME="$scratch/cache"
sed -n '/^int main() {/q; p' "$root/tools/test_unified_field_software_vulkan.cpp" > lut_vulkan_fixture.inc
"${CXX:-c++}" -std=c++17 -Wall -Wextra -Werror -pedantic -O2 -I "$headers" -I "$root/source" -I "$scratch" \
  "$root/tools/test_planet_sun_lut.cpp" -l:libvulkan.so.1 -o test
./test --shader > test_lut.hlsl
args=(-T cs_6_0 -O3 -WX -Ges -Gis -I "$root/shader/hlsl")
for entry in BuildPlanetSunLut PublishPlanetSunLut QueryPlanetSunLut DirectPlanetSunColumns; do
    "$compiler" "${args[@]}" -E "$entry" test_lut.hlsl -Fc "$entry.ll" -Fo "$entry.dxil"
    if grep -Eq 'dx.op.(textureLoad|sample)' "$entry.ll"; then exit 1; fi
    "$compiler" "${args[@]}" -E "$entry" -spirv -fspv-target-env=vulkan1.2 -fvk-use-dx-layout \
        -fvk-t-shift 1 0 -fvk-u-shift 3 0 test_lut.hlsl -Fo "$entry.spv"
done
./test
*/

#include "lut_vulkan_fixture.inc"

namespace SunFixture
{
    struct Key
    {
        float radius, thickness;
        uint32_t profile, epoch;
        uint32_t width, height, samples, reserved;
    };
    struct Query
    {
        Key key;
        float altitude, mu;
        uint32_t pad0, pad1;
    };
    struct Result
    {
        F4 columns;
        float u, v;
        uint32_t status, ozoneEvaluations;
    };
    static_assert(sizeof(Key)==32 && sizeof(Query)==48 && sizeof(Result)==32);
    enum : uint32_t { Ok=0, Ambiguous=3, BelowGround=4, GroundBlocked=5, Invalid=6,
                      Pending=8, Mismatch=9, InvalidTap=10, NeedsDirectOzone=11 };

    constexpr const char* Shader=R"(
#include "UnifiedPlanetSunLutCS.hlsl"
[numthreads(64,1,1)]
void DirectPlanetSunColumns(uint3 id : SV_DispatchThreadID)
{
    uint n, stride, m, outStride;
    PlanetSunQueries.GetDimensions(n,stride);
    PlanetSunResults.GetDimensions(m,outStride);
    if (id.x>=min(n,m) || stride!=48u || outStride!=32u)
        return;
    const UnifiedPlanetSunLutQuery q=PlanetSunQueries[id.x];
    UnifiedPlanetSunLutResult result=(UnifiedPlanetSunLutResult)0;
    UnifiedPlanetAtmosphereOpticalRay ray;
    result.Status=UnifiedPlanetSunLutVisibleRay(q.Key,q.Altitude,q.Mu,ray);
    if (result.Status==UnifiedAtmosphereOk && ray.LengthMetres>0)
    {
        UnifiedPlanetAtmosphereFrame frame=UnifiedPlanetSunLutFrame(q.Key,q.Altitude);
        float3 columns;
        if (!UnifiedPlanetAtmosphereRayColumns(frame,ray,q.Key.SamplesPerLeg,columns))
            result.Status=UnifiedAtmospherePrecisionLoss;
        else
            result.Columns=float4(columns,1.0f);
    }
    PlanetSunResults[id.x]=result;
}
)";

    class VulkanFixture
    {
        Harness& h;
        VkPipeline build, publish, query, direct;
    public:
        explicit VulkanFixture(Harness& harness)
            : h(harness),
              build(h.Compile("BuildPlanetSunLut.spv","BuildPlanetSunLut")),
              publish(h.Compile("PublishPlanetSunLut.spv","PublishPlanetSunLut")),
              query(h.Compile("QueryPlanetSunLut.spv","QueryPlanetSunLut")),
              direct(h.Compile("DirectPlanetSunColumns.spv","DirectPlanetSunColumns")) {}
        void Build(Buffer& key,Buffer& lut,Buffer& meta,uint32_t groups,bool doPublish,
                   VkDeviceSize range=VK_WHOLE_SIZE,VkDeviceSize metaRange=VK_WHOLE_SIZE)
        {
            Harness::Fill(meta,0);
            Harness::Fill(lut,0xcc);
            h.Bind(0,key); h.Bind(3,lut,range); h.Bind(4,meta,metaRange);
            h.Dispatch({{build,groups},{publish,doPublish ? 2u : 0u}});
        }
        void Publish(Buffer& key,Buffer& lut,Buffer& meta)
        {
            h.Bind(0,key); h.Bind(3,lut); h.Bind(4,meta);
            h.Dispatch({{publish,1}});
        }
        void QueryTable(Buffer& input,Buffer& lut,Buffer& meta,Buffer& result,bool exact=false,VkDeviceSize range=VK_WHOLE_SIZE)
        {
            Harness::Fill(result,0xcc);
            h.Bind(1,input); h.Bind(2,lut,range); h.Bind(4,meta); h.Bind(5,result);
            const auto groups=uint32_t((input.size/sizeof(Query)+63)/64);
            h.Dispatch({{exact ? direct : query,groups+1u}});
            Require(Tail(result, input.size/sizeof(Query)*sizeof(Result)),"Lookup wrote outside the query range");
        }
    };

    using Columns=std::array<double,3>;
    Columns Oracle(Query q)
    {
        const double r=q.key.radius, top=r+q.key.thickness, radial=r+q.altitude, mu=q.mu;
        const double projected=radial*mu;
        const double impact=std::max(0.0,radial*radial-projected*projected);
        const double distance=-projected+std::sqrt(std::max(0.0,top*top-impact));
        constexpr unsigned samples=32768;
        const double ds=distance/samples;
        const double horizontal=std::sqrt(impact);
        Columns columns{};
        for (unsigned i=0; i<samples; ++i)
        {
            const double h=std::max(0.0,std::hypot(horizontal,projected+(i+.5)*ds)-r);
            columns[0]+=std::exp(-h/8000)*ds;
            columns[1]+=std::exp(-h/1200)*ds;
            columns[2]+=std::max(0.0,1.0-std::abs(h-25000)/15000)*ds;
        }
        return columns;
    }

    void Run(Harness& h)
    {
        VulkanFixture gpu(h);
        uint32_t queried=0, exact=0, expectedRefusals=0, corrected=0, maxOzoneEvals=0;
        double maxColumnError=0,maxDirectError=0,thinOzoneReference=0;
        Columns maxAbsT{};
        float maxRawColumn=0,thinOzoneCorrected=0;
        for (const Key key : {Key{6360000,100000,1,901,256,64,64,0}, Key{350000,12000,1,507,173,47,48,0}})
        {
            Buffer constants,lut,meta;
            const uint32_t n=key.width*key.height,groups=(n+63)/64;
            h.Alloc(constants,sizeof(Key)); *constants.As<Key>()=key;
            h.Alloc(lut,(n+3)*sizeof(F4)); h.Alloc(meta,48);
            gpu.Build(constants,lut,meta,groups+1,true);
            Require(meta.As<uint32_t>()[8]==n && meta.As<uint32_t>()[9]==key.epoch &&
                    meta.As<uint32_t>()[10]==0,"LUT did not publish the complete keyed build");
            Require(Tail(lut,n*sizeof(F4)),"LUT build touched backing padding");
            unsigned invalidTexels=0;
            for (uint32_t i=0; i<n; ++i)
            {
                const F4 cell=lut.As<F4>()[i];
                if (cell[3]!=1.0f) ++invalidTexels;
                else for (unsigned c=0; c<3; ++c) {
                    Require(std::isfinite(cell[c]) && cell[c]>=0.0f && cell[c]<=2*(key.radius+key.thickness),
                            "Invalid raw metre column in published LUT");
                    maxRawColumn=std::max(maxRawColumn,cell[c]);
                }
            }
            Require(invalidTexels<key.width,"Too many LUT texels have invalid geometry");

            std::vector<Query> cases;
            std::vector<uint32_t> expected;
            auto add=[&](float a,float mu,uint32_t status=Ok) {
                cases.push_back({key,a,mu,0,0}); expected.push_back(status);
            };
            add(0,1); add(key.thickness,1); add(key.thickness,0);
            for (float rel : {0.0f,.005f,.03f,.10f,.20f,.35f,.55f,.72f,.94f,.995f,1.0f})
            {
                const float a=key.thickness*rel;
                const float radial=key.radius+a;
                const float horizon=-std::sqrt(a*(2*key.radius+a))/radial;
                for (float distance : {.005f,.015f,.025f,.035f,.08f,.2f,.5f,1.f})
                    add(a,horizon+distance*(1-horizon));
                add(a,std::max(-1.0f,horizon-.02f),GroundBlocked);
            }
            if (key.thickness > 40000)
            {
                const float a = .94f*key.thickness;
                const double ratio = (key.radius+40000.0)/(key.radius+a);
                const float cutoffMu = -float(std::sqrt(1.0-ratio*ratio));
                add(a,cutoffMu,NeedsDirectOzone);     // uncertain at the layer boundary
                add(a,cutoffMu+.0005f);               // no path enters ozone support
            }
            add(0,0,Ambiguous);
            add(-1,1,BelowGround);
            add(key.thickness+1,.5f,Invalid); add(0,1.001f,Invalid);
            add(std::numeric_limits<float>::quiet_NaN(),.5f,Invalid);

            Query staleRadius{key,3,.5f,0,0}; staleRadius.key.radius=std::nextafter(staleRadius.key.radius,std::numeric_limits<float>::infinity());
            Query staleThickness{key,3,.5f,0,0}; staleThickness.key.thickness+=.5f;
            Query staleSamples{key,3,.5f,0,0}; --staleSamples.key.samples;
            Query staleDimensions{key,3,.5f,0,0}; --staleDimensions.key.width;
            Query staleEpoch{key,3,.5f,0,0}; ++staleEpoch.key.epoch;
            const size_t staleBegin=cases.size();
            for (auto old : {staleRadius,staleThickness,staleSamples,staleDimensions,staleEpoch}) {
                cases.push_back(old); expected.push_back(Mismatch);
            }
            auto badProfile=staleRadius; badProfile.key.profile=2; cases.push_back(badProfile); expected.push_back(Invalid);
            Buffer queries,approx,direct;
            h.Alloc(queries,cases.size()*sizeof(Query)); h.Alloc(approx,(cases.size()+3)*sizeof(Result));
            h.Alloc(direct,(cases.size()+3)*sizeof(Result));
            std::memcpy(queries.data,cases.data(),queries.size);
            gpu.QueryTable(queries,lut,meta,approx);
            gpu.QueryTable(queries,lut,meta,direct,true);
            for (size_t i=0; i<cases.size(); ++i)
            {
                ++queried;
                const Result& out=approx.As<Result>()[i];
                const Result& numeric=direct.As<Result>()[i];
                Require(out.status==expected[i], "LUT query status "+std::to_string(out.status)+" expected "+
                        std::to_string(expected[i])+" case "+std::to_string(i)+" ("+
                        std::to_string(cases[i].altitude)+","+std::to_string(cases[i].mu)+")");
                if (out.status!=Ok) {
                    ++expectedRefusals;
                    Require(out.columns==F4{},"A rejected query supplied sampleable columns");
                    continue;
                }
                Require(i<staleBegin && numeric.status==Ok,"Direct reference did not cover the lookup");
                ++exact;
                maxOzoneEvals=std::max(maxOzoneEvals,out.ozoneEvaluations);
                corrected+=out.ozoneEvaluations>0;
                Require(out.ozoneEvaluations<=4,"Ozone correction exceeded its evaluation budget");
                const Columns oracle=Oracle(cases[i]);
                if (key.radius>1e6f && std::abs(cases[i].altitude-94000)<1 &&
                    std::abs(cases[i].mu+.1290985f)<1e-6f) {
                    thinOzoneCorrected=out.columns[2]; thinOzoneReference=oracle[2];
                }
                for (unsigned k=0; k<3; ++k)
                {
                    const double a=std::abs(out.columns[k]-oracle[k])/std::max(200.0,oracle[k]);
                    const double b=std::abs(out.columns[k]-numeric.columns[k])/std::max(200.0,double(numeric.columns[k]));
                    maxColumnError=std::max(maxColumnError,a);
                    maxDirectError=std::max(maxDirectError,b);
                    Require(a<.12 && b<.12,"Column oracle mismatch at case "+std::to_string(i)+" channel "+
                            std::to_string(k)+" normalized errors "+std::to_string(a)+"/"+std::to_string(b));
                }
                const Columns rayleigh{5.8e-6,13.5e-6,33.1e-6};
                const Columns ozone{.650e-6,1.881e-6,.085e-6};
                for (unsigned color=0;color<3;++color)
                {
                    const double t0=rayleigh[color]*oracle[0]+23.31e-6*oracle[1]+ozone[color]*oracle[2];
                    const double t1=rayleigh[color]*out.columns[0]+23.31e-6*out.columns[1]+ozone[color]*out.columns[2];
                    const double trans=std::abs(std::exp(-t0)-std::exp(-t1));
                    Require(trans<.018,"RGB transmittance oracle mismatch");
                    maxAbsT[color]=std::max(maxAbsT[color],trans);
                }
            }
            Require(approx.As<Result>()[0].columns[0]>1000,"Zenith LUT column was not evaluated");

            // Real short descriptors, unfinished or absent Publish, and one
            // invalid bilinear source texel. Never substitute a stale sky LUT.
            Query good{key,0,1,0,0};
            std::memcpy(queries.data,&good,sizeof(good));
            gpu.QueryTable(queries,lut,meta,approx,false,(n-1)*sizeof(F4));
            Require(approx.As<Result>()[0].status==Pending,"Short read descriptor exposed columns");
            const F4 saved=lut.As<F4>()[0];
            lut.As<F4>()[0]={1,2,3,0};
            gpu.QueryTable(queries,lut,meta,approx);
            Require(approx.As<Result>()[0].status==InvalidTap && approx.As<Result>()[0].columns==F4{},
                    "Invalid table texel leaked a column");
            lut.As<F4>()[0]=saved;
            gpu.Build(constants,lut,meta,groups-1,true);
            gpu.QueryTable(queries,lut,meta,approx);
            Require(meta.As<uint32_t>()[9]==0 && approx.As<Result>()[0].status==Pending,"Under-dispatch published cache");
            gpu.Build(constants,lut,meta,groups,false);
            gpu.QueryTable(queries,lut,meta,approx);
            Require(meta.As<uint32_t>()[9]==0 && approx.As<Result>()[0].status==Pending,"Unpublished cache was read");
            ++constants.As<Key>()->epoch;
            gpu.Publish(constants,lut,meta);
            Require(meta.As<uint32_t>()[9]==0,"Publication accepted a modified epoch after a complete build");
            *constants.As<Key>()=key;
            gpu.Publish(constants,lut,meta);
            Require(meta.As<uint32_t>()[9]==key.epoch,"Matching key could not publish the completed build");
            gpu.Build(constants,lut,meta,groups+1,true,(n-1)*sizeof(F4));
            Require(meta.As<uint32_t>()[9]==0 && Tail(lut,0),"Short write descriptor wrote any data");
            gpu.Build(constants,lut,meta,groups+1,true,VK_WHOLE_SIZE,44);
            Require(meta.As<uint32_t>()[9]==0 && Tail(lut,0),"Short metadata descriptor wrote grid data");
            for (const Key invalid : {Key{key.radius,key.thickness,key.profile,key.epoch,257,key.height,key.samples,0},
                                      Key{key.radius,key.thickness,key.profile,key.epoch,2,65,key.samples,0},
                                      Key{key.radius,key.thickness,key.profile,key.epoch,key.width,key.height,65,0}})
            {
                *constants.As<Key>()=invalid;
                gpu.Build(constants,lut,meta,groups+1,true);
                Require(meta.As<uint32_t>()[9]==0 && Tail(lut,0),"Invalid size or sample count escaped the build cap");
            }
        }
        Require(maxRawColumn>65504.f,"Fixture did not exceed FP16 raw column range");
        std::printf("Runtime Sun LUT: %u queries, %u double/direct comparisons, %u refusals across two radii; "
                    "max raw %.9g m, column errors %.8g/%.8g (floor 200 m), RGB T %.8g / %.8g / %.8g\n",
                    queried,exact,expectedRefusals,maxRawColumn,maxColumnError,maxDirectError,
                    maxAbsT[0],maxAbsT[1],maxAbsT[2]);
        Require(corrected>0,"Fixture did not exercise clipped solar ozone support");
        Require(thinOzoneReference>0 && std::abs(thinOzoneCorrected-thinOzoneReference)<2.0,
                "Thin ozone edge correction missed the independently integrated interval");
        std::printf("Clipped ozone: %u queries, max %u O3 evaluations; thin edge %.8g m vs double %.8g m\n",
                    corrected,maxOzoneEvals,thinOzoneCorrected,thinOzoneReference);
    }
}

int main(int argc,char** argv)
{
    if (argc==2 && std::string(argv[1])=="--shader") {std::fputs(SunFixture::Shader,stdout);return 0;}
    try {Harness h;h.Init();SunFixture::Run(h);}
    catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}
