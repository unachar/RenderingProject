// Called by test_deferred_neutral_atmosphere.py. Real textures and full FP32 oracle.
#include "harness.inc"
using U = uint32_t;
using U4 = std::array<U,4>;
using F4 = std::array<float,4>;
#include "input.inc"

struct Params { F4 lens, atmosphere; U4 config; };
int main() {
    Harness h; h.Init();
    constexpr U W=127, H=81, N=W*H;
    Buffer cb, result, counts;
    h.Alloc(cb,sizeof(Params));h.Bind(0,cb);
    h.Alloc(result,N*16);h.Bind(3,result);
    h.Alloc(counts,N*8);h.Bind(4,counts);
    auto old=h.Compile("before.spv","main"), now=h.Compile("after.spv","main");
    uint64_t cases=0, checked[2]{}, samples[2][2]{}, fallbacks=0;
    float worstIdentity=0;
    for(U size=0; size<5; ++size)for(U neutral=0;neutral<2;++neutral){
        U w=size==0?1:W,ht=size==0?1:H,n=w*ht;
        U aw=size==2?(w+1)/2:size==3?1:size==4?161:w;
        U ah=size==2?(ht+1)/2:size==3?17:size==4?111:ht;
        Input depth,media;
        depth.Init(h,1,w,ht,true,[](U x,U y){
            U k=(x+19*y)*2654435761u;
            float d=(x/9+y/7)%3==0?0.f:((x/5+y/3)%4==0?.00001f:.03f+float(k%431)*.0021f);
            return F4{d,0,0,0};
        });
        media.Init(h,2,aw,ah,false,[&](U x,U y){
            U k=(x+139*y+17)*2654435761u;
            if(neutral)return F4{0,0,0,1};
            return F4{float(k%23)*1.73f,float((k>>7)%107)*.007f,
                      float((k>>13)%27)*.19f,float((k>>19)%17)*.0625f};
        });
        for(U bg=0;bg<3;++bg)for(U blur=0;blur<3;++blur){
            *cb.As<Params>()={{0,0,float(neutral),0},{0,0,0,.5f*blur},{w,ht,bg,0}};
            std::vector<F4> before; std::vector<U> refCounts;
            for(U v=0;v<2;++v){
                h.Dispatch({{v?now:old,(n+63)/64}});
                auto f=result.As<F4>(); auto c=counts.As<U>();
                if(!v) {before.assign(f,f+n);refCounts.assign(c,c+2*n);}
                for(U i=0;i<n;++i){
                    samples[neutral][v]+=c[2*i]+c[2*i+1];
                    if(!v) { Require(c[2*i]==9 && (c[2*i+1]==9||c[2*i+1]==10),"wrong oracle tap count");
                             fallbacks+=c[2*i+1]==10; continue; }
                    if(!neutral){
                        Require(!std::memcmp(&before[i],&f[i],sizeof(F4)),"active media bits changed");
                        Require(c[2*i]==refCounts[2*i]&&c[2*i+1]==refCounts[2*i+1],"active reads changed");
                    }else{
                        Require(c[2*i]==0 && c[2*i+1]==0,"cleared media still sampled");
                        Require(f[i]==F4{0,0,0,1} && before[i][0]==0 && before[i][1]==0 &&
                                before[i][2]==0 && std::isfinite(before[i][3]),"identity invalid");
                        worstIdentity=std::max(worstIdentity,std::abs(before[i][3]-1.f));
                    }
                    ++checked[neutral];
                }
            }
            ++cases;
        }
    }
    Require(worstIdentity<=1.2e-7f && fallbacks!=0,"identity exceeds FP32 rounding or no fallback coverage");
    std::printf("%llu cases, active %llu px/read counts %llu -> %llu bit-identical; cleared %llu px/read counts %llu -> %llu; max FP32 clear alpha error %.9g; nearest fallback pixels %llu\n",
        (unsigned long long)cases,(unsigned long long)checked[0],(unsigned long long)samples[0][0],(unsigned long long)samples[0][1],
        (unsigned long long)checked[1],(unsigned long long)samples[1][0],(unsigned long long)samples[1][1],worstIdentity,(unsigned long long)fallbacks);
}
