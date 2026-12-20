// Policy-level software GPU fixture; see test_tsr_resolved_history_depth.py.
#include "harness.inc"
using F4 = std::array<float,4>;
using U4 = std::array<unsigned,4>;
struct Query { F4 geom, motion, detail; U4 flags; };
static_assert(sizeof(Query)==64);

int main() {
    constexpr unsigned W=128,H=64,N=W*H;
    Harness h; h.Init();
    Buffer params,queries,z,color,meta;
    h.Alloc(params,16); h.Alloc(queries,N*sizeof(Query)); h.Alloc(z,N*4);
    h.Alloc(color,N*16); h.Alloc(meta,N*16);
    h.Bind(0,params);h.Bind(1,queries);h.Bind(2,z);h.Bind(3,color);h.Bind(4,meta);
    auto before=h.Compile("before.spv","Run"),after=h.Compile("after.spv","Run");
    auto depth=[](unsigned x,unsigned y) {
        // A moving one-pixel fence, sloping far plane, opaque wall, and sky.
        if (x%11==0) return .65f;
        if (y<16) return 0.f;
        if (y<32) return 1e-8f;
        if (x>83 && y>37) return .24f;
        return .0005f+.000005f*x;
    };
    unsigned long long totalOld=0,totalNew=0,totalOldLinear=0,totalNewLinear=0;
    for(unsigned test=0;test<12;++test) {
        const unsigned scale=1+(test%3);
        *params.As<F4>()=F4{float(W)/scale,float(H)/scale,float(W),float(H)};
        for(unsigned y=0;y<H;++y) for(unsigned x=0;x<W;++x) {
            const unsigned i=x+W*y;
            z.As<float>()[i]=depth(x,y);
            // 0: stable; 1+: jittered reprojection across fences and boundaries;
            // some independently moving surfaces may never use matching corners.
            const int shift=(test%4==0)?0:1+(test%2);
            const unsigned prevX=std::clamp<int>(int(x)+shift,0,W-1);
            float dep=depth(x,y);
            // Newly exposed foreground/background and sub-tolerance positive
            // reverse Z versus sky: matching class is mandatory even near 0.
            if (test==7 && x>90 && y<31) dep=(y<16)?1e-8f:0.f;
            if (test==6 && x>=48 && x<56 && y>40) dep=.4f;
            const bool moving=(test>=4 && x>=35 && x<83);
            const bool motionMismatch=test<9 && moving && (x%11<3);
            const bool retain=!motionMismatch && !(test==11);
            const bool observed=x%11==0;
            const float confidence=(i%5==0)?1.02f:((y%2==0)?1.7f:-1.7f);
            queries.As<Query>()[i]=Query{
                {dep,dep,(x%11<3 || x%11>=9)?.65f:dep,(test==5)?.0001f:0.f},
                {(prevX+.375f)/W,(y+.625f)/H,0,0},
                {confidence,.7f, .3f, i%7==0?std::numeric_limits<float>::quiet_NaN():.1f},
                {test<9?1u:0u,motionMismatch?1u:0u,retain?1u:0u,observed?1u:0u}};
        }
        h.Dispatch({{before,N/64}});
        std::vector<F4> c(color.As<F4>(),color.As<F4>()+N);
        std::vector<U4> m(meta.As<U4>(),meta.As<U4>()+N);
        h.Dispatch({{after,N/64}});
        unsigned olds=0,news=0,oldLinear=0,newLinear=0;
        std::array<unsigned,3> outcomes{};
        for(unsigned i=0;i<N;++i) {
            const auto& q=queries.As<Query>()[i]; const auto& a=meta.As<U4>()[i];const auto& b=m[i];
            Require(!std::memcmp(&color.As<F4>()[i],&c[i],16) && !std::memcmp(a.data(),b.data(),12),
                    "color, depth, retained confidence or acceptance changed");
            Require((a[3]%16==0 || a[3]%16==4) && a[3]%16<=b[3]%16 && a[3]/16<=b[3]/16,
                    "serialized or unnecessary depth read");
            if(q.flags[1]) Require(a[3]%16==0 && b[3]%16==0,"different motion reused footprint");
            ++outcomes[a[2]]; olds+=b[3]%16;news+=a[3]%16;oldLinear+=b[3]/16;newLinear+=a[3]/16;
        }
        std::printf("scene %2u: reject/accept/retain %u/%u/%u, corners %u -> %u, linear %u -> %u\n",
            test,outcomes[0],outcomes[1],outcomes[2],olds,news,oldLinear,newLinear);
        if(test==0) Require(olds==0 && news==0,"stationary center matches");
        totalOld+=olds;totalNew+=news;totalOldLinear+=oldLinear;totalNewLinear+=newLinear;
    }
    Require(totalNew<totalOld,"known decisions still issue all four history-depth reads");
    Require(totalNewLinear<totalOldLinear,"retained history still issues unused linear depth read");
    std::printf("PASS %u decisions, corners %llu -> %llu, linear %llu -> %llu\n",
                12*N,totalOld,totalNew,totalOldLinear,totalNewLinear);
}
