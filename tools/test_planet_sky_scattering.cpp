/*
Verification for planet single scattering (point sun), not an engine renderer.
Runs actual Vulkan compute only on a CPU ICD and builds DXIL separately.
Linux/DXC/Vulkan prerequisites match test_planet_atmosphere_optics.cpp.
Run from repo root, with VK_DRIVER_FILES configured when necessary:

set -eu
root=$PWD
compiler=${DXC:-$(command -v dxc)}
headers=${VULKAN_INCLUDE:-/usr/include}
scratch=$(mktemp -d)
trap 'rm -r -- "$scratch"' EXIT
cd "$scratch"
export XDG_CACHE_HOME="$scratch/cache"
sed -n '/^int main() {/q; p' "$root/tools/test_unified_field_software_vulkan.cpp" > sky_vulkan_fixture.inc
"${CXX:-c++}" -std=c++20 -O2 -Wall -Wextra -Werror -pedantic -I "$headers" -I "$root/source" -I "$scratch" \
  "$root/tools/test_planet_sky_scattering.cpp" -l:libvulkan.so.1 -o test
./test --shader > sky.hlsl
args=(-T cs_6_0 -O3 -WX -Ges -Gis -E SamplePlanetSky -I "$root/shader/hlsl")
"$compiler" "${args[@]}" sky.hlsl -Fc sky.ll -Fo sky.dxil
grep -q 'dx.op.bufferLoad' sky.ll
grep -q 'dx.op.bufferStore' sky.ll
if grep -Eq 'dx.op.(sample|textureLoad)' sky.ll; then exit 1; fi
"$compiler" "${args[@]}" -spirv -fspv-target-env=vulkan1.2 -fvk-use-dx-layout \
  -fvk-t-shift 1 0 -fvk-u-shift 4 0 sky.hlsl -Fo sky.spv
./test
*/

#include "sky_vulkan_fixture.inc"
#include "rendering/field/planetatmosphereframe.h"
#include <numbers>

namespace PlanetSkyFixture
{
    namespace Atmos = UnifiedField::PlanetAtmosphereFrame;
    using Atmos::Status;
    using D3 = std::array<double,3>;
    struct Query
    {
        Atmos::ShaderFrame frame;
        F4 betaRayleighMieScatter, betaOzoneMieExtinction, sunAndG;
        U4 budgets;
        F4 viewLimit, sunDirection;
    };
    struct Response
    {
        F4 radiance, transmittance;
        float start, end;
        uint32_t status, ground;
        U4 statistics;
    };
    static_assert(sizeof(Query)==128 && sizeof(Response)==64);

    constexpr const char* shader = R"(
#include "UnifiedPlanetSkyScattering.hlsli"
struct Query
{
    UnifiedPlanetAtmosphereFrame Frame;
    UnifiedPlanetSkyScatteringParameters Parameters;
    float4 ViewLimit, SunDirection;
};
StructuredBuffer<Query> Queries : register(t0);
RWStructuredBuffer<UnifiedPlanetSkyScatteringResult> Results : register(u0);
cbuffer Limits : register(b0) { uint Count; };
[numthreads(64,1,1)] void SamplePlanetSky(uint i : SV_DispatchThreadID)
{
    uint qs, qn, rs, rn;
    Queries.GetDimensions(qn,qs);
    Results.GetDimensions(rn,rs);
    if (i >= min(Count,min(qn,rn)) || qs!=128u || rs!=64u)
        return;
    const Query q=Queries[i];
    Results[i]=UnifiedPlanetSkySingleScatter(q.Frame,q.ViewLimit.xyz,q.SunDirection.xyz,q.ViewLimit.w,q.Parameters);
}
)";

    double Dot(D3 a,D3 b) { return a[0]*b[0]+a[1]*b[1]+a[2]*b[2]; }
    D3 Mul(D3 a,double s) { return {a[0]*s,a[1]*s,a[2]*s}; }
    D3 Add(D3 a,D3 b) { return {a[0]+b[0],a[1]+b[1],a[2]+b[2]}; }
    D3 Unit(D3 a) { return Mul(a,1.0/std::hypot(a[0],a[1],a[2])); }
    D3 AsD3(F4 a) { return {a[0],a[1],a[2]}; }
    D3 Density(D3 p,double r)
    {
        const double h=std::max(0.0,std::hypot(p[0],p[1],p[2])-r);
        return {std::exp(-h/8000),std::exp(-h/1200),std::max(0.0,1-std::abs(h-25000)/15000)};
    }
    struct Span { double start=0, end=0; bool ground=false; };
    Span Clip(D3 o,D3 d,double ground,double shell,double limit)
    {
        const double q=Dot(o,d), impact=Dot(o,o)-q*q;
        const double outer=shell*shell-impact;
        if (outer<0) return {};
        const double root=std::sqrt(outer);
        Span s{std::max(0.0,-q-root),std::min(limit,-q+root),false};
        if (q<0 && ground*ground>impact)
        {
            const double hit=-q-std::sqrt(ground*ground-impact);
            if (hit>=0 && hit<s.end) {s.end=hit; s.ground=true;}
        }
        return s;
    }
    struct Oracle { D3 l{}, t{1,1,1}; Span span{}; uint32_t blocked=0,lit=0; };
    Oracle Reference(const Query& q)
    {
        const D3 up=Unit({q.frame.up.x,q.frame.up.y,q.frame.up.z});
        const D3 view=Unit(AsD3(q.viewLimit)), sun=Unit(AsD3(q.sunDirection));
        const auto radius=double(q.frame.groundRadiusMetres), top=radius+q.frame.thicknessMetres;
        const D3 origin=Mul(up,radius+q.frame.altitudeMetres);
        const double cosTheta=std::clamp(Dot(view,sun),-1.0,1.0);
        const double g=q.sunAndG[3], g2=g*g;
        const double angularR=3.0*(1+cosTheta*cosTheta)/(16.0*std::numbers::pi);
        const double angularM=3.0*((1-g2)*(1+cosTheta*cosTheta))/
                              (8.0*std::numbers::pi*(2+g2)*std::pow(1+g2-2*g*cosTheta,1.5));
        Oracle out;
        out.span=Clip(origin,view,radius,top,q.viewLimit[3]*double(q.frame.metresPerWorldUnit));
        Require(out.span.end>out.span.start,"CPU reference did not intersect a medium interval");
        constexpr uint32_t viewSamples=1536, sunSamples=384;
        const double ds=(out.span.end-out.span.start)/viewSamples;
        for (uint32_t i=0; i<viewSamples; ++i)
        {
            const D3 p=Add(origin,Mul(view,out.span.start+ds*(i+.5)));
            const D3 rho=Density(p,radius);
            const Span sunSpan=Clip(p,sun,radius,top,2*top);
            D3 sunColumn{};
            if (sunSpan.ground)
                ++out.blocked;
            else if (sunSpan.end>0)
            {
                ++out.lit;
                // CPU integrates from the current sample, no reuse of GPU
                // interval partitioning or approximate solar LUT.
                const double sunStep=sunSpan.end/sunSamples;
                for (uint32_t j=0; j<sunSamples; ++j)
                    sunColumn=Add(sunColumn,Mul(Density(Add(p,Mul(sun,(j+.5)*sunStep)),radius),sunStep));
            }
            for (unsigned c=0; c<3; ++c)
            {
                const double extinction=q.betaRayleighMieScatter[c]*rho[0]+q.betaOzoneMieExtinction[3]*rho[1]+
                                        q.betaOzoneMieExtinction[c]*rho[2];
                const double sigmaR=q.betaRayleighMieScatter[c]*rho[0];
                const double sigmaM=q.betaRayleighMieScatter[3]*rho[1];
                const double depth=q.betaRayleighMieScatter[c]*sunColumn[0]+q.betaOzoneMieExtinction[3]*sunColumn[1]+
                                   q.betaOzoneMieExtinction[c]*sunColumn[2];
                const double source=sunSpan.ground ? 0 : q.sunAndG[c]*std::exp(-depth)*(sigmaR*angularR+sigmaM*angularM);
                const double weight=extinction>0 ? -std::expm1(-extinction*ds)/extinction : ds;
                out.l[c]+=out.t[c]*source*weight;
                out.t[c]*=std::exp(-extinction*ds);
            }
        }
        return out;
    }

    Query Earth(float altitude,F4 view,F4 sun)
    {
        return {{{0,1,0},altitude,6360000,100000,1,1},
                 {5.8e-6f,13.5e-6f,33.1e-6f,21.0e-6f},{.65e-6f,1.881e-6f,.085e-6f,23.31e-6f},
                 {1,1,1,.77f},{32,16,0,0},view,sun};
    }
    struct Case { const char* name; Query query; Status status; bool ground; };

    void Run(Harness& h)
    {
        constexpr F4 zenith{0,1,0,1e7f}, nadir{0,-1,0,1e7f}, sunUp{0,1,0,0}, sunDown{0,-1,0,0};
        std::vector<Case> cases;
        auto add=[&](const char* name,Query q,Status status=Status::Ok,bool ground=false) {
            cases.push_back({name,q,status,ground});
        };
        auto q=Earth(0,zenith,sunUp); q.frame.enabled=0; q.sunDirection={};
        add("legacy",q,Status::Legacy);
        add("zenith-noon",Earth(0,zenith,sunUp));
        add("oblique-forward",Earth(0,{1,.12f,0,1e7f},{.8f,.6f,0,0}));
        add("twilight-mixed",Earth(0,zenith,{1,-.0125f,0,0}));
        add("dark-ground-shadow",Earth(0,zenith,sunDown));
        add("orbit-to-ground",Earth(400000,nadir,sunUp),Status::Ok,true);
        add("orbit-away",Earth(400000,zenith,sunUp),Status::Miss);
        add("shadow-lit-high",Earth(50000,zenith,{1,-.03f,0,0}));
        add("ground-immediate",Earth(0,nadir,sunUp),Status::GroundBlocked,true);
        add("ground-grazing",Earth(0,{1,0,0,1e7f},sunUp),Status::AmbiguousLimb);
        add("below-ground",Earth(-1,zenith,sunUp),Status::BelowGround);
        add("daylight-to-ground",Earth(500,nadir,sunUp),Status::Ok,true);
        const float mu=-float(std::sqrt(1-std::pow(6362000.0/6760000.0,2)));
        add("orbit-limb",Earth(400000,{std::sqrt(1-mu*mu),mu,0,1e7f},sunUp));
        add("deep-twilight",Earth(0,zenith,{1,-.10f,0,0}));
        q=Earth(0,{1,0,0,1e7f},{1,0,0,0}); q.frame.up={1,0,0};
        add("radial-x",q);
        q=Earth(0,zenith,sunUp); q.sunAndG={0,0,0,.77f}; add("zero-toa",q);
        q=Earth(0,zenith,sunUp); q.betaRayleighMieScatter={}; add("absorption-only",q);
        q=Earth(0,zenith,sunUp); q.betaRayleighMieScatter={}; q.betaOzoneMieExtinction={}; add("transparent-medium",q);
        q=Earth(400000,nadir,sunUp); q.viewLimit[3]=350000; add("orbit-opaque-limit",q);
        q.viewLimit[3]=250000; add("opaque-before-entry",q,Status::Miss);
        add("bad-sun",Earth(0,zenith,{}),Status::InvalidInput);
        q=Earth(0,zenith,sunUp); q.sunAndG[3]=1; add("bad-phase-g",q,Status::InvalidInput);
        q=Earth(0,zenith,sunUp); q.sunAndG[2]=-1; add("bad-radiance",q,Status::InvalidInput);
        q=Earth(0,zenith,sunUp); q.budgets[0]=33; add("view-budget",q,Status::InvalidInput);
        q=Earth(0,zenith,sunUp); q.budgets[1]=17; add("solar-budget",q,Status::InvalidInput);
        q=Earth(0,zenith,sunUp); q.budgets[1]=0; add("zero-solar-budget",q,Status::InvalidInput);
        q=Earth(0,zenith,sunUp); q.budgets={24,4,0,0}; add("low-budget-preview",q);
        q=Earth(1e9f,nadir,sunUp); q.viewLimit[3]=2e9f; add("precision-loss",q,Status::PrecisionLoss);
        for (float altitude : {300.f,8000.f,42000.f})
            for (float sunY : {.15f,.65f})
                add("rotated-sun",Earth(altitude,{0,.55f,1,1e7f},{.32f,sunY,-.50f,0}));

        Buffer params,input,output;
        h.Alloc(params,16); *params.As<uint32_t>()=uint32_t(cases.size());
        h.Alloc(input,cases.size()*sizeof(Query));
        h.Alloc(output,(cases.size()+3)*sizeof(Response)); Harness::Fill(output,0xcc);
        for (size_t i=0; i<cases.size(); ++i) input.As<Query>()[i]=cases[i].query;
        h.Bind(0,params); h.Bind(1,input); h.Bind(4,output);
        const auto pipe=h.Compile("sky.spv","SamplePlanetSky");
        h.Dispatch({{pipe,uint32_t((cases.size()+63)/64+1)}});
        Require(Tail(output,cases.size()*sizeof(Response)),"Sky shader changed output tail");
        unsigned oracleCases=0, quietCases=0, shadowed=0, costMax=0;
        double ratioMax=0, radianceMax=0, transMax=0, boundaryMax=0;
        for (size_t i=0; i<cases.size(); ++i)
        {
            const Case& c=cases[i];
            const Response r=output.As<Response>()[i];
            Require(r.status==uint32_t(c.status) && r.ground==uint32_t(c.ground),
                    std::string("Unexpected sky status at ")+c.name+" got "+std::to_string(r.status)+"/"+std::to_string(r.ground));
            if (c.status!=Status::Ok)
            {
                ++quietCases;
                for (unsigned k=0; k<3; ++k)
                    Require(r.radiance[k]==0 && r.transmittance[k]==1,"Nonconsumable ray leaked L or attenuation");
                continue;
            }
            ++oracleCases;
            const auto oracle=Reference(c.query);
            Require(oracle.span.ground==c.ground,"Independent ground classification differs");
            if (std::string(c.name)=="twilight-mixed")
                Require(oracle.lit>0 && oracle.blocked>0 && r.statistics[3]>0 && r.statistics[3]<r.statistics[2],
                        "Twilight fixture missed either light or spherical shadow");
            if (std::string(c.name)=="shadow-lit-high")
                Require(oracle.lit>0 && r.radiance[2]>0 && r.statistics[3]==0,
                        "Negative solar elevation was incorrectly treated as occulted aloft");
            const double boundary=std::max(std::abs(r.start-oracle.span.start), std::abs(r.end-oracle.span.end));
            Require(boundary<=1.0,"View bounds differ by over one metre");
            boundaryMax=std::max(boundaryMax,boundary);
            Require(r.statistics[0]<=c.query.budgets[0] && r.statistics[1]<=2*c.query.budgets[1]*r.statistics[0] &&
                    r.statistics[2]<=r.statistics[0] && r.statistics[3]<=r.statistics[2],
                    "Volume integration violated evaluation budget");
            shadowed+=r.statistics[3];
            costMax=std::max(costMax,r.statistics[0]+r.statistics[1]);
            for (unsigned k=0; k<3; ++k)
            {
                const double L=std::abs(r.radiance[k]-oracle.l[k]);
                const double T=std::abs(r.transmittance[k]-oracle.t[k]);
                ratioMax=std::max(ratioMax,L/std::max(.005,oracle.l[k]));
                radianceMax=std::max(radianceMax,L);
                transMax=std::max(transMax,T);
                Require(r.radiance[k]>=0 && r.transmittance[k]>=0 && r.transmittance[k]<=1 &&
                        L<=.0015+.07*oracle.l[k] && T<=.012,
                        std::string("Single-scatter parity at ")+c.name+" c "+std::to_string(k)+
                        " L "+std::to_string(r.radiance[k])+" expected "+std::to_string(oracle.l[k])+
                        " T "+std::to_string(r.transmittance[k])+" expected "+std::to_string(oracle.t[k]));
                if (oracle.l[k]==0)
                    Require(r.radiance[k]==0,"No direct illumination must not create ambient radiance");
            }
        }
        const Response noon=output.As<Response>()[1], night=output.As<Response>()[4],
                       rotated=output.As<Response>()[14], noSun=output.As<Response>()[15];
        Require(noon.radiance[2]>0 && night.statistics[3]>0 && night.statistics[1]==0,
                "Night ray did not skip solar samples behind the ground");
        Require(noSun.statistics[1]==0 && noSun.statistics[2]==0,"Zero irradiance did not skip solar march");
        for (unsigned k=0; k<3; ++k)
        {
            Require(night.transmittance[k]==noon.transmittance[k] && noSun.transmittance[k]==noon.transmittance[k],
                    "View attenuation changed with blocked/zero sun");
            Require(std::abs(rotated.radiance[k]-noon.radiance[k])<1e-6 &&
                    std::abs(rotated.transmittance[k]-noon.transmittance[k])<1e-6,"Planet rotation changed local physics");
        }
        std::printf("Runtime planetary single scattering: %zu rays; %u double references + %u neutral/status; "
                    "max |L error| %.8g (relative floor .005: %.8g), |T error| %.8g; "
                    "boundary %.8g m; %u shadowed samples and max cost %u density evaluations\n",
                    cases.size(),oracleCases,quietCases,radianceMax,ratioMax,transMax,boundaryMax,shadowed,costMax);
    }
}

int main(int argc,char** argv)
{
    if (argc==2 && std::string(argv[1])=="--shader")
    {
        std::fputs(PlanetSkyFixture::shader,stdout);
        return 0;
    }
    try { Harness h; h.Init(); PlanetSkyFixture::Run(h); }
    catch (const std::exception& e) { std::fprintf(stderr,"%s\n",e.what()); return 1; }
}
