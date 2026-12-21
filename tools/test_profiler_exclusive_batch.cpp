// c++ -O2 -std=c++17 -Isource tools/test_profiler_exclusive_batch.cpp -o /tmp/profiler-batch && /tmp/profiler-batch
#include "rendering/rendermeasurement.h"
#include <array>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <random>
using namespace RenderMeasurement;

static bool Same(double a,double b)
{
    return (std::isnan(a) && std::isnan(b)) || std::memcmp(&a,&b,sizeof(a))==0;
}

int main()
{
    std::mt19937 rng(0xab3211);
    std::vector<EventInterval> events;
    std::vector<ExclusiveIntervalScratch> scratch;
    scratch.reserve(512); // Model a profiler slot after it has seen one large frame.
    const auto* storage = scratch.data();
    size_t frames=0,compared=0;
    auto check=[&]{
        CollectExclusiveTicks(events,scratch);
        assert(scratch.size()==events.size() && scratch.data()==storage);
        for (size_t i=0;i<events.size();++i)
        {
            assert(Same(scratch[i].Ticks,ExclusiveTicks(events[i],events)));
            ++compared;
        }
        ++frames;
    };
    check();
    events={{0,NoParent,0,0,UINT64_MAX,true},{1,0,0,0,UINT64_MAX-1,true},
            {2,0,0,UINT64_MAX-1,UINT64_MAX,true},{3,0,0,UINT64_MAX,UINT64_MAX,true}};
    check(); assert(scratch[0].Ticks==0);
    events={{0,NoParent,3,100,200,true},{1,0,3,50,120,true},{2,0,3,156,180,true},
            {3,1,3,101,111,true},{4,0,3,116,170,true},{5,0,4,0,0,false}};
    check();assert(scratch[0].Ticks==20 && scratch[1].Ticks==60);
    events[4].Valid=false;check();assert(std::isnan(scratch[0].Ticks));
    for(unsigned trial=0;trial<16384;++trial)
    {
        events.clear();
        const unsigned mode=trial%8,n=rng()%97u;
        uint64_t origin=mode==5?UINT64_MAX-100000u:uint64_t(rng())<<26;
        uint64_t tick=origin;
        for(unsigned i=0;i<n;++i)
        {
            uint32_t parent=i?uint32_t(rng()%i):NoParent;
            if(mode==1 && i) parent=0;
            if(mode==2 && i) parent=i-1;
            if(mode==3) parent=rng()%(n+3u);   // cycles/missing parents
            const uint32_t q=mode==4?rng()%3u:0;
            uint32_t id=mode==6?uint32_t(rng()%99u):i; // arbitrary & duplicate IDs
            tick+=rng()%4u;
            const uint64_t begin=mode==7?tick:origin+rng()%1000u;
            uint64_t end=begin+(mode==7?2000-i:rng()%300u);
            const bool valid=mode==7||rng()%15u!=0;
            if(mode==4 && rng()%10u==0)end=begin-1;
            events.push_back({id,parent,q,begin,end,valid});
        }
        check();
    }
    // Real recorder shape: a dense root with 8 top-level passes, subdivided into
    // non-overlapping siblings. Return value is used so neither loop is optimized out.
    volatile double sink=0;
    for(unsigned n:{32u,128u,256u,512u})
    {
        events.clear();events.push_back({0,NoParent,0,0,4096,true});
        for(unsigned i=1;i<n;++i)
        {
            const unsigned branch=(i-1)/64u,first=1+64*branch;
            const uint64_t begin=uint64_t(i-1)*8;
            events.push_back({i,i==first?0u:first,0,begin,i==first?begin+512:begin+4,true});
        }
        check();
        double times[2][9]{};
        for(int it=0;it<11;++it)for(unsigned j=0;j<2;++j)
        {
            const unsigned version=(j+it)%2;
            auto start=std::chrono::steady_clock::now();
            double sum=0; constexpr unsigned reps=100;
            for(unsigned pass=0;pass<reps;++pass)
            {
                if(version){
                    CollectExclusiveTicks(events,scratch);
                    for(const auto& s:scratch)sum+=s.Ticks;
                }else for(const auto& e:events)sum+=ExclusiveTicks(e,events);
            }
            sink=sum;
            const double us=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-start).count()/reps;
            if(it>=2)times[version][it-2]=us;
        }
        for(auto& t:times)std::sort(std::begin(t),std::end(t));
        std::printf("%u events, CPU time to attribute resolved timestamps %.3f -> %.3f us/frame\n",n,times[0][4],times[1][4]);
    }
    assert(sink>0);
    std::printf("%zu traces/%zu event results match legacy inclusive-child union exactly; slot storage reused.\n",frames,compared);
}
