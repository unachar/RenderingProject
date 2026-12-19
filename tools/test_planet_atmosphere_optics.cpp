/*
Optional CPU-Vulkan verification of a buffer-fed planet optical-depth helper.
No sky renderer, D3D12 hardware, or GPU-performance claim. From repo root
with Bash, Vulkan headers/loader + CPU ICD, DXC, and a C++20 compiler:

set -eu
root=$PWD
compiler=${DXC:-$(command -v dxc)}
headers=${VULKAN_INCLUDE:-/usr/include}
scratch=$(mktemp -d)
trap 'rm -r -- "$scratch"' EXIT
cd "$scratch"
export XDG_CACHE_HOME="$scratch/cache"
sed -n '/^int main() {/q; p' "$root/tools/test_unified_field_software_vulkan.cpp" > optics_vulkan_fixture.inc
"${CXX:-c++}" -std=c++20 -O2 -Wall -Wextra -Werror -pedantic -I "$headers" -I "$root/source" -I "$scratch" \
  "$root/tools/test_planet_atmosphere_optics.cpp" -l:libvulkan.so.1 -o test
./test --shader > optics.hlsl
args=(-T cs_6_0 -O3 -WX -Ges -Gis -E EvaluateOptics -I "$root/shader/hlsl")
"$compiler" "${args[@]}" optics.hlsl -Fc optics.ll -Fo optics.dxil
grep -q 'dx.op.bufferLoad' optics.ll
grep -q 'dx.op.bufferStore' optics.ll
if grep -Eq 'dx.op.(sample|textureLoad)' optics.ll; then exit 1; fi
"$compiler" "${args[@]}" -spirv -fspv-target-env=vulkan1.2 -fvk-use-dx-layout \
  -fvk-t-shift 1 0 -fvk-u-shift 4 0 optics.hlsl -Fo optics.spv
./test
*/

#include "optics_vulkan_fixture.inc"
#include "rendering/field/planetatmosphereframe.h"

namespace OpticsFixture
{
    namespace Atmos = UnifiedField::PlanetAtmosphereFrame;
    using D3 = std::array<double,3>;
    struct Query {
        Atmos::ShaderFrame frame;
        F4 betaRayleighMie, betaOzoneMieExtinction, rayLimit;
        U4 controls;
    };
    struct Response {
        F4 transmittance, columns, scatteringTau, absorptionTau;
        float begin, end;
        uint32_t status, ground;
    };
    static_assert(sizeof(Query)==96 && sizeof(Response)==80);
    using Atmos::Status;

    constexpr const char* shader = R"(
#include "UnifiedPlanetAtmosphereOptics.hlsli"
struct Query
{
    UnifiedPlanetAtmosphereFrame Frame;
    float4 BetaRayleighMie, BetaOzoneMieExtinction, RayLimit;
    uint4 Controls;
};
StructuredBuffer<Query> Queries : register(t0);
RWStructuredBuffer<UnifiedPlanetAtmosphereOpticalResult> Results : register(u0);
cbuffer Limits : register(b0) { uint Count; };
[numthreads(64,1,1)] void EvaluateOptics(uint i : SV_DispatchThreadID)
{
    uint qs, qn, rs, rn;
    Queries.GetDimensions(qn,qs);
    Results.GetDimensions(rn,rs);
    if (i >= min(Count,min(qn,rn)) || qs!=96u || rs!=80u)
        return;
    const Query q=Queries[i];
    UnifiedPlanetAtmosphereOpticalCoefficients p={q.BetaRayleighMie,q.BetaOzoneMieExtinction};
    Results[i]=UnifiedPlanetAtmosphereIntegrateOptics(q.Frame,q.RayLimit.xyz,q.RayLimit.w,p,q.Controls.x);
}
)";

    Query Earth(float altitude, float x, float y, float z=0)
    {
        return {{{0,1,0},altitude,6360000,100000,1,1},
                 {5.8e-6f,13.5e-6f,33.1e-6f,21.0e-6f}, {.650e-6f,1.881e-6f,.085e-6f,23.31e-6f},
                 {x,y,z,10000000}, {32,0,0,0}};
    }
    struct Case { Query query; Status status; bool ground; };
    struct Oracle {
        D3 columns{}, scattering{}, absorption{}, t{};
        double begin=0, end=0;
        bool ground=false;
    };
    Oracle Reference(const Query& q)
    {
        const double r=q.frame.groundRadiusMetres;
        const double h=q.frame.altitudeMetres;
        const double r0=r+h, top=r+q.frame.thicknessMetres;
        const double scale=std::hypot(q.rayLimit[0],q.rayLimit[1],q.rayLimit[2]);
        const auto up=q.frame.up;
        const double upLength=std::hypot(up.x,up.y,up.z);
        const D3 direction{q.rayLimit[0]/scale,q.rayLimit[1]/scale,q.rayLimit[2]/scale};
        const double mu=(direction[0]*up.x+direction[1]*up.y+direction[2]*up.z)/upLength;
        const double p=r0*mu;
        const double impact2=r0*r0*(1.0-mu*mu);
        const double limb=std::sqrt(top*top-impact2);
        Oracle out;
        out.begin=std::max(0.0,-p-limb);
        out.end=std::min(double(q.rayLimit[3])*q.frame.metresPerWorldUnit,-p+limb);
        if (impact2 < r*r)
        {
            const double ground=-p-std::sqrt(r*r-impact2);
            if (ground>=0.0 && ground<=out.end) { out.end=ground; out.ground=true; }
        }
        constexpr unsigned steps=65536;
        const double width=(out.end-out.begin)/steps;
        Require(width>0.0 && std::isfinite(width),"Independent CPU reference has no atmosphere interval");
        for (unsigned i=0; i<steps; ++i)
        {
            const double t=out.begin+width*(double(i)+0.5);
            const double altitude=std::max(std::hypot(std::sqrt(impact2),p+t)-r,0.0);
            out.columns[0]+=std::exp(-altitude/8000.0)*width;
            out.columns[1]+=std::exp(-altitude/1200.0)*width;
            out.columns[2]+=std::max(0.0,1.0-std::abs(altitude-25000.0)/15000.0)*width;
        }
        for (unsigned c=0; c<3; ++c)
        {
            out.scattering[c]=q.betaRayleighMie[c]*out.columns[0]+q.betaRayleighMie[3]*out.columns[1];
            out.absorption[c]=q.betaOzoneMieExtinction[c]*out.columns[2]+
                              (double(q.betaOzoneMieExtinction[3])-q.betaRayleighMie[3])*out.columns[1];
            out.t[c]=std::exp(-out.scattering[c]-out.absorption[c]);
        }
        return out;
    }
    void Run(Harness& h)
    {
        std::vector<Case> cases;
        auto add=[&](Query q,Status status=Status::Ok,bool ground=false){cases.push_back({q,status,ground});};
        auto q=Earth(0,0,1); q.frame.enabled=0; q.rayLimit[0]=std::numeric_limits<float>::quiet_NaN();
        add(q,Status::Legacy);
        add(Earth(0,0,1));
        add(Earth(400000,0,-1),Status::Ok,true);
        add(Earth(400000,0,1),Status::Miss);
        add(Earth(400000,1,0),Status::Miss);
        add(Earth(0,0,-1),Status::GroundBlocked,true);
        add(Earth(-.25f,0,1),Status::BelowGround);
        add(Earth(0,1,0),Status::AmbiguousLimb);
        add(Earth(1000,0,-1),Status::Ok,true);
        const float orbitalMu=-float(std::sqrt(1-std::pow(6362000.0/6760000.0,2)));
        add(Earth(400000,1,orbitalMu/std::sqrt(1-orbitalMu*orbitalMu)));
        const float upperMu=-float(std::sqrt(1-std::pow(6458000.0/6760000.0,2)));
        add(Earth(400000,std::sqrt(1-upperMu*upperMu),upperMu));
        q=Earth(400000,0,-1); q.rayLimit[3]=250000;
        add(q,Status::Miss);                         // opaque stop before atmosphere entry
        q.rayLimit[3]=350000; add(q);                 // opaque stop in the shell, no ground hit
        q=Earth(0,0,1); q.rayLimit[3]=12345; add(q);
        q.frame.metresPerWorldUnit=1000; q.rayLimit[3]=12.345f; add(q);
        q=Earth(0,1,0); q.frame.up={1,0,0}; add(q);   // +X radial up
        q=Earth(200,0,0,1); q.frame.up={0,0,1}; add(q);
        q=Earth(500,1,.01f); add(q);                 // grazing dense atmosphere
        for (float altitude : {1000.0f,2500.0f,12500.0f,30000.0f,99000.0f})
            for (float sine : {-.2f,.02f,.35f,1.0f})
            {
                const float cosine=std::sqrt(1-sine*sine);
                const bool hits=sine<0.0f && (6360000.0+altitude)*cosine<6360000.0;
                add(Earth(altitude,cosine,sine),Status::Ok,hits);
            }
        q=Earth(0,0,1); q.frame.thicknessMetres=12000; q.frame.groundRadiusMetres=350000; add(q);
        q=Earth(20,0,1); q.betaRayleighMie={}; add(q); // pure absorption (Mie extinction + ozone)
        q=Earth(20,0,1); q.betaOzoneMieExtinction={0,0,0,q.betaRayleighMie[3]}; add(q); // pure scattering
        q=Earth(0,0,1); q.betaRayleighMie={}; q.betaOzoneMieExtinction={}; add(q); // vacuum optics
        q=Earth(0,0,1); q.rayLimit[3]=0; add(q,Status::Miss);
        q=Earth(0,0,1); q.frame.up={}; add(q,Status::InvalidInput);
        q=Earth(0,0,1); q.betaRayleighMie[0]=-1; add(q,Status::InvalidInput);
        q=Earth(0,0,1); q.betaRayleighMie[3]=q.betaOzoneMieExtinction[3]+.01f; add(q,Status::InvalidInput);
        q=Earth(0,0,1); q.betaOzoneMieExtinction[2]=std::numeric_limits<float>::infinity(); add(q,Status::InvalidInput);
        q=Earth(0,0,1); q.controls[0]=0; add(q,Status::InvalidInput);
        q=Earth(0,0,1); q.controls[0]=65; add(q,Status::InvalidInput);
        q=Earth(0,0,1); q.controls[0]=33; add(q); // odd budget uses a final midpoint
        q=Earth(0,0,1); q.controls[0]=64; add(q);
        q=Earth(1e9f,0,-1); q.rayLimit[3]=2e9f; add(q,Status::PrecisionLoss);
        q=Earth(0,0,1); q.frame.metresPerWorldUnit=1e6f; q.rayLimit[3]=std::numeric_limits<float>::max();
        add(q,Status::PrecisionLoss);

        Buffer limits,input,output;
        h.Alloc(limits,16); *limits.As<uint32_t>()=static_cast<uint32_t>(cases.size());
        h.Alloc(input,cases.size()*sizeof(Query));
        h.Alloc(output,(cases.size()+3)*sizeof(Response)); Harness::Fill(output,0xcc);
        for (size_t i=0; i<cases.size(); ++i) input.As<Query>()[i]=cases[i].query;
        h.Bind(0,limits); h.Bind(1,input); h.Bind(4,output);
        const auto pipeline=h.Compile("optics.spv","EvaluateOptics");
        h.Dispatch({{pipeline,static_cast<uint32_t>((cases.size()+63)/64+1)}});
        Require(Tail(output,cases.size()*sizeof(Response)),"Optics over-dispatch touched the output tail");
        double maxColumn=0,maxTau=0,maxT=0,maxBoundary=0;
        unsigned numeric=0, identity=0;
        for (size_t i=0; i<cases.size(); ++i)
        {
            const auto& c=cases[i];
            const Response got=output.As<Response>()[i];
            Require(got.status==uint32_t(c.status) && got.ground==uint32_t(c.ground),
                    "Optics status/ground mismatch at case "+std::to_string(i)+": got "+std::to_string(got.status)+"/"+
                    std::to_string(got.ground)+", expected "+std::to_string(uint32_t(c.status))+"/"+std::to_string(c.ground));
            if (c.status!=Status::Ok)
            {
                ++identity;
                for (unsigned k=0; k<3; ++k)
                    Require(got.transmittance[k]==1 && got.columns[k]==0 && got.scatteringTau[k]==0 && got.absorptionTau[k]==0,
                            "Nonconsumable optics status leaked physical attenuation");
                continue;
            }
            ++numeric;
            const auto cpu=Reference(c.query);
            Require(cpu.ground==c.ground,"CPU ground intersection mismatch");
            const double b=std::max(std::abs(double(got.begin)-cpu.begin),std::abs(double(got.end)-cpu.end));
            maxBoundary=std::max(maxBoundary,b);
            Require(b<=1.0,"Optics clip boundary differs from double reference by more than 1 m");
            for (unsigned k=0; k<3; ++k)
            {
                const double column=std::abs(got.columns[k]-cpu.columns[k])/std::max(1.0,cpu.columns[k]);
                const double scatter=std::abs(got.scatteringTau[k]-cpu.scattering[k])/std::max(1e-7,cpu.scattering[k]);
                const double absorb=std::abs(got.absorptionTau[k]-cpu.absorption[k])/std::max(1e-7,cpu.absorption[k]);
                const double trans=std::abs(got.transmittance[k]-cpu.t[k]);
                maxColumn=std::max(maxColumn,column);
                maxTau=std::max({maxTau,scatter,absorb});
                maxT=std::max(maxT,trans);
                Require(column<.04 && scatter<.04 && absorb<.04 && trans<.012,
                        "Optics numerical parity failed at case "+std::to_string(i)+
                        " channel "+std::to_string(k)+" columns/scattering/absorption/T: "+
                        std::to_string(column)+"/"+std::to_string(scatter)+"/"+std::to_string(absorb)+"/"+std::to_string(trans));
                Require(std::abs(std::exp(-double(got.scatteringTau[k])-got.absorptionTau[k])-got.transmittance[k])<=5e-7,
                        "Scattering plus absorption optical depth does not explain transmission");
            }
        }
        const Response vertical=output.As<Response>()[1];
        const Response fromOrbit=output.As<Response>()[2];
        for (unsigned k=0; k<3; ++k)
        {
            Require(std::abs(vertical.columns[k]-fromOrbit.columns[k])<1.f,"Orbital vacuum was integrated");
            Require(std::abs(vertical.columns[k]-output.As<Response>()[15].columns[k])<1.f,"Radial up changed the optical profile");
            Require(std::abs(output.As<Response>()[13].columns[k]-output.As<Response>()[14].columns[k])<1.f,"World units changed the metric result");
        }
        Require(std::abs(vertical.columns[0]-8000*(1-std::exp(-100000./8000)))<20 &&
                std::abs(vertical.columns[1]-1200*(1-std::exp(-100000./1200)))<10 &&
                std::abs(vertical.columns[2]-15000)<60, "Vertical columns differ from the analytical profile");
        std::printf("Runtime planetary optics: %zu rays; %u double oracles + %u identity/status guards; "
                    "max relative column/tau %.8g/%.8g, absolute T %.8g, boundary %.8g m\n",
                    cases.size(),numeric,identity,maxColumn,maxTau,maxT,maxBoundary);
        std::printf("Zenith columns in metres: Rayleigh %.7g, Mie %.7g, ozone %.7g\n",
                    vertical.columns[0],vertical.columns[1],vertical.columns[2]);
    }
}

int main(int argc,char** argv)
{
    if (argc==2 && std::string(argv[1])=="--shader")
    {
        std::fputs(OpticsFixture::shader,stdout);
        return 0;
    }
    try { Harness h; h.Init(); OpticsFixture::Run(h); }
    catch (const std::exception& e) { std::fprintf(stderr,"%s\n",e.what()); return 1; }
}
