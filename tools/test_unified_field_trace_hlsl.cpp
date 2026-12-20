/*
Optional portable validation of buffer-fed tracing with real software Vulkan.
Requires Bash, Linux Vulkan headers/loader, a Vulkan 1.2 CPU ICD (Lavapipe),
DXC with SPIR-V support and a C++20 compiler. No RTX, D3D12 runtime, or engine
integration. Run from repo root and configure VK_DRIVER_FILES as needed:

set -eu
root=$PWD
compiler=${DXC:-$(command -v dxc)}
headers=${VULKAN_INCLUDE:-/usr/include}
scratch=$(mktemp -d)
trap 'rm -r -- "$scratch"' EXIT
cd "$scratch"
export XDG_CACHE_HOME="$scratch/cache"
sed -n '/^int main() {/q; p' "$root/tools/test_unified_field_software_vulkan.cpp" > trace_vulkan_fixture.inc
"${CXX:-c++}" -std=c++20 -O2 -Wall -Wextra -Werror -pedantic -I "$headers" -I "$root/source" -I "$scratch" \
  "$root/tools/test_unified_field_trace_hlsl.cpp" -l:libvulkan.so.1 -o test
./test --shader > trace.hlsl
args=(-T cs_6_0 -O3 -WX -Ges -Gis -E EvaluateTraces -I "$root/shader/hlsl")
"$compiler" "${args[@]}" trace.hlsl -Fc trace.ll -Fo trace.dxil
grep -q 'dx.op.bufferLoad' trace.ll
grep -q 'dx.op.bufferStore' trace.ll
"$compiler" "${args[@]}" -spirv -fspv-target-env=vulkan1.2 -fvk-use-dx-layout \
  -fvk-t-shift 1 0 -fvk-u-shift 4 0 trace.hlsl -Fo trace.spv
./test
*/

// Reuse the CPU-device-only buffer/dispatch fixture without touching its tests.
#include "trace_vulkan_fixture.inc"
#include "rendering/field/fieldgraph.h"
#include "rendering/field/fieldtrace.h"

namespace TraceFixture
{
    namespace Graph = UnifiedField::FieldGraph;
    namespace Trace = UnifiedField::FieldTrace;
    enum Status : uint32_t { Hit, Miss, Invalid, Unresolved };
    enum Proof : uint32_t { None, Exact, Bracket };
    struct Query
    {
        F4 originStart, directionEnd, lowerTolerance, upperError;
        U4 programBudget;
    };
    struct Response
    {
        uint32_t status, proof, evaluations, material;
        float t, lo, hi, padding;
    };
    static_assert(sizeof(Query)==80 && sizeof(Response)==32);

    constexpr const char* Hlsl = R"(
#include "UnifiedFieldTrace.hlsli"
StructuredBuffer<UnifiedFieldNode> Nodes : register(t0);
StructuredBuffer<UnifiedFieldTraceQuery> Queries : register(t1);
RWStructuredBuffer<UnifiedFieldTraceResult> Results : register(u0);
cbuffer Limits : register(b0) { uint Count; };
[numthreads(64,1,1)] void EvaluateTraces(uint i : SV_DispatchThreadID)
{
    uint queries, qs, results, rs;
    Queries.GetDimensions(queries, qs);
    Results.GetDimensions(results, rs);
    if (i >= min(Count,min(queries,results)) || qs!=80u || rs!=32u)
        return;
    const UnifiedFieldTraceQuery q = Queries[i];
    UnifiedFieldTraceResult value;
    if (q.programBudget.w == 1)
        value = UnifiedFieldTraceBracket(Nodes,q);
    else
        value = UnifiedFieldTraceRay(Nodes,q);
    Results[i] = value;
}
)";

    Graph::Node Shape(Graph::NodeId id, Graph::Op op, float radius, uint32_t material)
    {
        Graph::Node n;
        n.id=id; n.op=op; n.a[3]=radius; n.material=material;
        return n;
    }
    Graph::Node Binary(Graph::NodeId id, Graph::Op op, Graph::NodeId a, Graph::NodeId b)
    {
        auto n=Shape(id,op,0,0);
        n.first=a; n.second=b;
        return n;
    }
    Query Default(float y=0.0f, float start=0.0f, float end=8.0f)
    {
        return {{-5,y,0,start}, {1,0,0,end}, {-20,-20,-20,0.002f},
                 {20,20,20,0.00002f}, {0,1,256,0}};
    }
    struct Test
    {
        Query q;
        uint32_t status, proof, program;
        bool compareCpu;
        float root = 0; // Expected ideal parameter enclosed by certified bracket.
    };

    void Run(Harness& h)
    {
        using enum Graph::Op;
        const std::array graph{
            Shape(0,Sphere,1,11), Shape(1,Sphere,1,12), Binary(2,Union,0,1),
            Shape(3,Sphere,2,13), Shape(4,Sphere,.5f,14), Binary(5,Difference,3,4),
            Shape(6,Gyroid,1,15)
        };
        const std::array<Graph::NodeId,4> outputs{0,2,5,6};
        std::array<Graph::Program,4> programs;
        std::vector<Graph::PackedNode> nodes;
        std::array<uint32_t,4> starts{};
        for (uint32_t i=0; i<outputs.size(); ++i)
        {
            Require(Graph::Compile(graph,outputs[i],programs[i]).Succeeded(), "Could not compile field trace fixture");
            starts[i] = static_cast<uint32_t>(nodes.size());
            for (auto n : programs[i].Nodes()) nodes.push_back(n);
        }

        std::vector<Test> tests;
        auto add = [&](Query q, uint32_t status, uint32_t proof, uint32_t program, bool cpu, float root=0.0f) {
            if (program < programs.size())
            {
                q.programBudget[0] = starts[program];
                q.programBudget[1] = static_cast<uint32_t>(programs[program].Nodes().size());
            }
            tests.push_back({q,status,proof,program,cpu,root});
        };
        for (uint32_t i=0; i<240; ++i)
        {
            // Samples run backward/forward, inside/outside, near and far, and
            // with non-unit and oblique directions. Avoid ambiguous near-misses.
            auto q=Default((int(i%41)-20)*0.085f);
            const float speed = i%3==0 ? .125f : i%3==1 ? .6f : 2.0f;
            q.originStart[0] = i%2==0 ? -5.0f : 5.0f;
            q.directionEnd = {(i%2==0 ? 1.0f : -1.0f)*speed,0,(i%4==0 ? .125f : 0.0f)*speed,8.0f/speed};
            const auto vector = [](F4 a) { return V3{a[0],a[1],a[2]}; };
            const auto d = vector(q.directionEnd);
            const auto o = vector(q.originStart);
            const double dd=d.x*d.x+d.z*d.z, od=o.x*d.x;
            const double discriminant=od*od-dd*(o.x*o.x+o.y*o.y-1.0);
            if (std::abs(discriminant)<dd*.12) continue; // separate explicit tangency case
            add(q,discriminant>0 ? Hit : Miss,discriminant>0 ? Exact : None,0,true);
        }
        add(Default(1.0f),Hit,Exact,0,true);            // tangent proximity, not crossing
        add(Default(1.03f),Miss,None,0,true);
        add(Default(0,0,4),Hit,Exact,0,true);           // root at far endpoint
        add(Default(0,4,4),Hit,Exact,0,true);           // exactly the far sample
        auto exactAxis=Default(0,4,4); exactAxis.upperError[3]=0.0f;
        add(exactAxis,Hit,Exact,0,true);                 // this axis point and sphere zero are exactly representable
        exactAxis.upperError[3]=std::numeric_limits<float>::denorm_min();
        add(exactAxis,Invalid,None,0,false);             // don't silently replace a nonzero error with zero via FTZ
        auto q=Default(); q.originStart[0]=.2f;
        add(q,Hit,Exact,0,true);                        // start inside a surface

        q=Default(); q.programBudget[2]=1;
        add(q,Unresolved,None,0,false);                  // evaluated exactly once
        q=Default(0,4.01f,4.01f); q.upperError[3]=.02f;
        add(q,Unresolved,None,0,false);                  // rounded proximity not proven
        add(Default(0,4,4),Unresolved,None,1,false);    // small conservative value never a hit
        add(Default(),Unresolved,None,1,false);         // conservative march cannot invent a sign change
        q=Default(0,3.25f,4.75f); q.programBudget[3]=1;
        add(q,Hit,Bracket,1,true,4);
        q=Default(0,4,5); q.programBudget[3]=1;
        add(q,Hit,Bracket,2,true,4.5f);                 // CSG cavity proof
        q=Default(0,3.99f,4.01f); q.programBudget[3]=1; q.upperError[3]=.025f;
        add(q,Unresolved,None,1,false);                 // both signs are uncertain
        q=Default(0,3.995f,4.005f); q.programBudget[3]=1; q.upperError[3]=.003f; q.lowerTolerance[3]=.0005f;
        add(q,Unresolved,None,1,false);                 // provable endpoint signs; ambiguous midpoint/quarters
        q=Default(0,0,8); q.programBudget[3]=1;
        add(q,Unresolved,None,0,false);                 // same sign is not a miss (may cross twice)
        q=Default(0,3.25f,4.75f); q.programBudget[3]=1; q.programBudget[2]=2;
        add(q,Unresolved,None,1,false);                 // two strict endpoints, refinement budget gone
        add(Default(),Invalid,None,3,false);            // Gyroid has no distance certificate
        q=Default(); q.programBudget[3]=1;
        add(q,Invalid,None,3,false);                    // strict trace helper only
        q=Default(); q.directionEnd[0]=0;
        add(q,Invalid,None,0,false);
        q=Default(); q.directionEnd[0]=std::numeric_limits<float>::denorm_min();
        add(q,Invalid,None,0,false);
        q=Default(); q.programBudget[2]=257;
        add(q,Invalid,None,0,false);
        q=Default(); q.upperError[3]=-1;
        add(q,Invalid,None,0,false);
        q=Default(); q.lowerTolerance[0]=-3;
        add(q,Invalid,None,0,false);                    // preclipped segment must not exit AABB
        q=Default(); q.lowerTolerance[2]=std::numeric_limits<float>::quiet_NaN();
        add(q,Invalid,None,0,false);
        q=Default(); q.lowerTolerance[2]=std::numeric_limits<float>::denorm_min();
        add(q,Invalid,None,0,false);                    // don't clamp an FTZ-erased bound
        q=Default(); q.programBudget[0]=0xffffu;
        add(q,Invalid,None,99,false);                   // dynamic evaluator bounds
        q=Default(0,100000000,100000012);
        q.originStart[0]=-100000000.0f; q.upperError[3]=0.2f;
        add(q,Unresolved,None,0,false);                 // rounded t cannot progress, no minimum step

        Buffer params, records, input, output;
        h.Alloc(params,16); *params.As<uint32_t>()=static_cast<uint32_t>(tests.size());
        h.Alloc(records,nodes.size()*sizeof(Graph::PackedNode)); std::memcpy(records.data,nodes.data(),records.size);
        h.Alloc(input,tests.size()*sizeof(Query));
        h.Alloc(output,(tests.size()+3)*sizeof(Response)); Harness::Fill(output,0xcc);
        for (size_t i=0; i<tests.size(); ++i) input.As<Query>()[i]=tests[i].q;
        h.Bind(0,params); h.Bind(1,records); h.Bind(2,input); h.Bind(4,output);
        const auto pipe=h.Compile("trace.spv","EvaluateTraces");
        h.Dispatch({{pipe,static_cast<uint32_t>((tests.size()+63)/64+1)}});
        Require(Tail(output,tests.size()*sizeof(Response)),"Over-dispatch changed the trace output tail");

        uint32_t hits=0, brackets=0, misses=0, unresolved=0, invalid=0, compared=0, maxEvals=0;
        double maxExactDistance=0, maxBracketWidth=0;
        const auto asV3=[](F4 v){ return V3{v[0],v[1],v[2]}; };
        for (size_t i=0; i<tests.size(); ++i)
        {
            const Test c=tests[i];
            const Query p=c.q;
            const Response got=output.As<Response>()[i];
            Require(got.status==c.status && got.proof==c.proof, "Unexpected trace status/proof at case "+std::to_string(i)+
                    ": got "+std::to_string(got.status)+"/"+std::to_string(got.proof)+
                    " expected "+std::to_string(c.status)+"/"+std::to_string(c.proof));
            Require(got.evaluations<=p.programBudget[2],"Trace exceeded evaluation budget");
            maxEvals=std::max(maxEvals,got.evaluations);
            if (p.programBudget[2]==1) Require(got.evaluations==1,"Single-eval trace did not use its budget");
            if (c.status==Hit) ++hits;
            if (c.status==Miss) ++misses;
            if (c.status==Invalid) ++invalid;
            if (c.status==Unresolved) ++unresolved;
            if (c.status!=Hit && !c.compareCpu) continue;

            const auto origin=asV3(p.originStart), dir=asV3(p.directionEnd);
            const double speed=std::hypot(dir.x,dir.y,dir.z);
            const auto eval=[&](V3 x){ return Graph::Evaluate(programs[c.program],x); };
            const auto at=[&](double t){ return eval(V3{origin.x+t*dir.x,origin.y+t*dir.y,origin.z+t*dir.z}); };
            if (c.status==Hit) {
                Require(got.t>=p.originStart[3] && got.t<=p.directionEnd[3],"Hit parameter left the supplied interval");
                Require(got.material==at(got.t).material, "Material differs from the ideal field on the sampled side");
                if (c.proof==Exact)
                {
                    const double ideal=std::abs(at(got.t).value);
                    Require(ideal<=p.lowerTolerance[3],"Exact proximity exceeds the actual tolerance");
                    maxExactDistance=std::max(maxExactDistance,ideal);
                }
                else
                {
                    ++brackets;
                    const double width=speed*(double(got.hi)-got.lo);
                    Require(got.lo>=p.originStart[3] && got.hi<=p.directionEnd[3] &&
                            got.lo<=c.root && c.root<=got.hi && width<=p.lowerTolerance[3] &&
                            (at(got.lo).value<-p.upperError[3] ? at(got.hi).value>p.upperError[3] :
                             at(got.lo).value>p.upperError[3] && at(got.hi).value<-p.upperError[3]),
                            "Bracket lost a robust analytic root");
                    maxBracketWidth=std::max(maxBracketWidth,width);
                }
            }
            if (c.compareCpu)
            {
                Trace::Options options;
                options.minDistance=speed*p.originStart[3];
                options.maxDistance=speed*p.directionEnd[3];
                options.hitTolerance=p.lowerTolerance[3];
                const Trace::Ray ray{origin,dir};
                const Trace::Bounds bounds{asV3(p.lowerTolerance),asV3(p.upperError)};
                const auto reference=c.proof==Bracket
                    ? Trace::RefineBracket(ray,bounds,options.minDistance,options.maxDistance,eval,options)
                    : Trace::Trace(ray,bounds,eval,options);
                Require(uint32_t(reference.status)==got.status,"CPU FieldTrace status mismatch");
                ++compared;
            }
        }
        std::printf("Runtime FieldTrace: %zu cases; CPU statuses %u, hits %u (%u verified brackets), "
                    "miss %u, unresolved %u, invalid %u; max exact |field| %.8g, bracket width %.8g, used <=%u evals\n",
                    tests.size(),compared,hits,brackets,misses,unresolved,invalid,maxExactDistance,maxBracketWidth,maxEvals);
    }
}

int main(int argc, char** argv)
{
    if (argc==2 && std::string(argv[1])=="--shader") {
        std::fputs(TraceFixture::Hlsl,stdout);
        return 0;
    }
    try
    {
        Harness h;
        h.Init();
        TraceFixture::Run(h);
    }
    catch (const std::exception& e)
    {
        std::fprintf(stderr,"%s\n",e.what());
        return 1;
    }
}
