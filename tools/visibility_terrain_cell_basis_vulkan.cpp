#include "harness.inc"
#include <chrono>
#include <cstdlib>
using U=uint32_t;
using U4=std::array<U,4>;
int main(){
    constexpr U n=257*127;
    Harness h; h.Init();
    Buffer cb,out,cost;
    h.Alloc(cb,16);h.Bind(0,cb);
    h.Alloc(out,n*6*16);h.Bind(3,out);
    h.Alloc(cost,n*16);h.Bind(4,cost);
    VkPipeline old=h.Compile("old.spv","main"), now=h.Compile("new.spv","main");
    uint64_t eval[2]{}, bins[4]{};
    for(U test=0;test<32;++test) {
        *cb.As<U4>()={test,n,0,0};
        h.Dispatch({{old,(n+63)/64}});
        auto o=out.As<U4>(), c=cost.As<U4>();
        std::vector<U4> expected(o,o+n*6),counts(c,c+n);
        h.Dispatch({{now,(n+63)/64}});
        Require(std::memcmp(o,expected.data(),expected.size()*sizeof(U4))==0,
                "changed active material sample coordinate, UV derivative, dominance or weight");
        for(U i=0;i<n;++i) {
            const U4& prior=counts[i];const U4& next=c[i];
            Require(prior[1]==next[1] && prior[2]==next[2] && prior[3]==next[3],"cell classification changed");
            Require(prior[0]==(prior[2]?3u:0u) && next[0]==next[1],"unexpected transform count");
            ++bins[next[1]]; eval[0]+=prior[0];eval[1]+=next[0];
        }
    }
    Require(bins[0]&&bins[1]&&bins[2]&&bins[3]&&eval[1]<eval[0],"cell occupancy coverage/saving failed");
    std::printf("%u samples, %u UV/gradient/weight/dominance FP32 words bit-identical; active cells 0/1/2/3: %llu/%llu/%llu/%llu; hash+sincos basis evaluations %llu -> %llu\n",
                n*32,n*32*24,(unsigned long long)bins[0],(unsigned long long)bins[1],(unsigned long long)bins[2],(unsigned long long)bins[3],
                (unsigned long long)eval[0],(unsigned long long)eval[1]);
    if(std::getenv("TERRAIN_BASIS_BENCH")){
        auto a=h.Compile("old-bench.spv","main"),b=h.Compile("new-bench.spv","main");
        for(U test:{0u,2u,8u,31u}){
            *cb.As<U4>()={test,n,0,0}; const U groups=(n+63)/64;
            std::vector<double> ms[2];
            for(U i=0;i<22;++i)for(U j=0;j<2;++j) {
                U v=(i+j)%2;auto p=v?b:a;
                auto start=std::chrono::steady_clock::now();
                h.Dispatch({{p,groups},{p,groups},{p,groups},{p,groups}});
                if(i>=3)ms[v].push_back(std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count()/4);
            }
            for(auto& batch:ms)std::sort(batch.begin(),batch.end());
            std::printf("software basis fixture case %u, %u px, uninstrumented median (19 paired samples, 4 dispatches each) %.4f -> %.4f ms\n",test,n,ms[0][9],ms[1][9]);
        }
    }

}
