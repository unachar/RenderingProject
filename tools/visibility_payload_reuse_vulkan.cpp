// Differential fixture; run tools/test_visibility_payload_reuse.py.
#include "harness.inc"
using U4=std::array<uint32_t,4>;
int main() {
    constexpr uint32_t pitch=128,maxH=80,stride=pitch*maxH+64,planes=6;
    Harness h; h.Init(); Buffer args,vis,depth,out,reads;
    h.Alloc(args,16);h.Alloc(vis,stride*16);h.Alloc(depth,stride*4);
    h.Alloc(out,planes*stride*16);h.Alloc(reads,stride*4);
    h.Bind(0,args);h.Bind(1,vis);h.Bind(2,depth);h.Bind(3,out);h.Bind(4,reads);
    const auto a=h.Compile("before.spv","main"), b=h.Compile("after.spv","main");
    uint64_t total=0,before=0,after=0,oldPose=0,newPose=0;
    // Both partial axes, one-pixel quads, repeated IDs, varied normals/materials,
    // pure backgrounds, packed/depth, failed triangles, shared and unshared triangles.
    for (unsigned dims=0;dims<4;dims++) for(unsigned mode=0;mode<6;mode++) for(unsigned rate:{0u,1u}) {
        const uint32_t w=std::array<uint32_t,4>{128,97,1,79}[dims];
        const uint32_t hgt=std::array<uint32_t,4>{80,63,75,1}[dims];
        const uint32_t n=w*hgt;
        *args.As<U4>()={w,hgt,stride,rate};
        uint32_t fallback=0,seed=947u;
        auto random=[&](){seed=seed*1664525u+1013904223u;return seed;};
        for(uint32_t i=0;i<n;++i) {
            uint32_t x=i%w,y=i/w,quad=(x/2)+(y/2)*((w+1)/2);
            uint32_t kind=mode<4?mode:(mode==4?(x+2*y)%6:(quad*5+3)%6);
            U4 v={random(),random(),random(),random()};
            if(kind==0) v[3]&=0x3fffffffu; // unwritten or background flags
            else if(kind==1) v[3]|=0x80000000u;
            else if(kind==2) v={8u,0,quad,0x40000000u}; // rejected reconstruction
            else v={quad&23u,quad&3u,quad+1,0x40000000u|(quad&1u)}; // valid
            fallback+=kind<3;
            vis.As<U4>()[i]=v;
            depth.As<float>()[i]=float(random()&65535u)/65535.f;
        }
        h.Fill(out,0xcd);h.Fill(reads,0);
        h.Dispatch({{a,(w+15)/16}});
        const std::vector<U4> prev(out.As<U4>(),out.As<U4>()+planes*stride);
        const std::vector<uint32_t> old(reads.As<uint32_t>(),reads.As<uint32_t>()+stride);
        h.Fill(out,0xcd);h.Fill(reads,0);
        h.Dispatch({{b,(w+15)/16}});
        Require(!std::memcmp(prev.data(),out.data,out.size),"G-buffer changed");
        for(uint32_t i=0;i<stride;++i) {
            const uint32_t raw=reads.As<uint32_t>()[i],count=raw & 65535u;
            oldPose+=old[i]>>16;newPose+=raw>>16;Require((raw>>16)<=(old[i]>>16),"extra pose check");
            const U4 v=vis.As<U4>()[i];const bool valid=i<n && (v[3]>>30)==1 && !(v[0]&8u);
            Require(count==(i<n?1u:0u),"payload not fetched exactly once per in-bounds pixel");
            Require((old[i]&65535u)==(i<n?(valid?1u:2u):0u),"unexpected reference visibility demand");
            for(unsigned p=0;p<planes;++p) {
                const U4 lane=out.As<U4>()[i+stride*p];
                if(i<n) Require(lane[0]!=0xcdcdcdcdu,"missing G-buffer output");
                else Require(lane==U4{0xcdcdcdcdu,0xcdcdcdcdu,0xcdcdcdcdu,0xcdcdcdcdu},"out-of-bounds write");
            }
        }
        total+=n;before+=n+fallback;after+=n;
    }
    Require(newPose<oldPose && newPose && oldPose,"missing pose demand savings");
    std::printf("pose lookups %llu -> %llu\n",(unsigned long long)oldPose,(unsigned long long)newPose);
    std::printf("PASS 48 fixtures; %llu pixels, six G-buffers bit-identical; t36 requests %llu -> %llu\n",
                (unsigned long long)total,(unsigned long long)before,(unsigned long long)after);
}
