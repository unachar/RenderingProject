// CPU Vulkan fixture entry. Run via test_ssgi_facing_bound.py.
#include "harness.inc"
#include <chrono>
#include <cstdlib>
using U=uint32_t;using F4=std::array<float,4>;using U4=std::array<U,4>;using U2=std::array<U,2>;
#include "input.inc"
struct Params { F4 m[4];U4 size;F4 effect;U4 flags; };
static_assert(sizeof(Params)==112);
int main(){
 try{
    Harness h;h.Init();const bool bench=std::getenv("SSGI_BENCH")!=nullptr;
    const U W=bench?481:127,H=bench?257:81,N=16*((W+3)/4)*((H+3)/4),G=((W+7)/8)*((H+7)/8)*64;
    Buffer params,order,out,reads;h.Alloc(params,sizeof(Params));h.Bind(0,params);
    h.Alloc(order,G*4);h.Bind(4,order);
    h.Alloc(out,(N+8)*16);h.Bind(5,out);h.Alloc(reads,(G+8)*4);h.Bind(6,reads);
    VkPipeline pipe[2][2][2];
    for(U d=0;d<2;++d)for(U v=0;v<2;++v)for(U c=0;c<2;++c){std::string f=v?"new":"old";f+=d?"-d":"-a";f+=c?"-count.spv":".spv";pipe[d][v][c]=h.Compile(f.c_str(),c?"Count":"main");}
    uint64_t total[2]{},cases=0,words=0,lit=0;
    for(U mode=0;mode<10;++mode){
        Input img[3];
        for(U tex=0;tex<3;++tex)img[tex].Init(h,tex+1,(W+3)/4,(H+3)/4,tex==0,[=](U x,U y){
            U k=(x+229*y+19u)*2654435761u;
            if(tex==0){float d=mode==0?0:mode==1?.52f:mode==6?
                (.25f+float(int(k%3)-1)*std::nextafter(.06f,(k&8u)?0.f:1.f)):
                ((x/16+y/23)%15==0?0.f:float((x/16+y/8)%9)*.08f+.15f+float(k%23)*.00025f);
                return F4{d,0,0,0};}
            if(tex==2)return F4{.0625f*(k%149),.075f*((k>>7)%37),.25f*((k>>14)%37),1};
            switch(mode){
                case 0:case 1:return F4{.5f,.5f,1,1};
                case 2:return F4{1,.5f,.5f,1};
                case 3:return F4{.5f,.5f,0,1};
                case 4:return F4{int(x/32)%3==1?.5f:.23f,.92f,(y/64)%3==0?.3f:.7f,1};
                case 5:return F4{float(k%199)/198,float((k>>8)%233)/232,float((k>>16)%241)/240,1};
                case 6:return F4{.5f+((k&1)?.025f:-.025f),.5f,.5f+((k&4)?.499f:-.499f),1};
                case 7:return F4{.5f,.5f,.5f,1}; // zero-length source normal
                case 8:{ // straddle the rejection threshold and the true tangent cone
                    const float z=-.99850f-float(k%700)*.000001f;
                    const float theta=float((k>>11)%997)*.00630209f;
                    const float r=std::sqrt(1-z*z);
                    if(x%7==0)return F4{.5f,.5f,1,1}; // contributors across the seam
                    return F4{.5f+.5f*r*std::cos(theta),.5f+.5f*r*std::sin(theta),.5f+.5f*z,1};}
                default:return F4{.45f,.71f,.93f,1};
            }
        });
        for(auto dims:{U2{1,1},U2{3,11},U2{7,7},U2{8,8},U2{9,13},U2{63,32},U2{W,H}})for(U perm=0;perm<2;++perm)for(U direct=0;direct<2;++direct){
            U w=dims[0],ht=dims[1],gx=(w+7)/8,gy=(ht+7)/8,threads=gx*gy*64,n=direct?w*ht:16*((w+3)/4)*((ht+3)/4);
            auto& p=*params.As<Params>();p={};p.size={w,ht,(w+3)/4,(ht+3)/4};p.effect[2]=(mode==9)?0.f:1.125f;
            for(U i=0;i<threads;++i){U lane=i%64,tile=i/64;if(perm)lane=(53*lane+17)%64;
                U x=tile%gx*8+lane%8,y=tile/gx*8+lane/8;
                order.As<U>()[i]=(x<w&&y<ht)?y*w+x:0xffffffffu;}
            std::vector<U4> expected;uint64_t count[2]{};
            for(U v=0;v<2;++v)for(U c=0;c<2;++c){
                auto* o=out.As<U4>();auto* b=reads.As<U>();const U4 guard{~0u,~0u,~0u,~0u};
                std::fill(o,o+n+8,guard);std::fill(b,b+threads+8,0xccccccccu);
                h.Dispatch({{pipe[direct][v][c],gx}},gy);
                if(!v&&!c){expected.assign(o,o+n);for(U y=0;y<ht;++y)for(U x=0;x<w;++x){
                    const U key=direct?y*w+x:((((y&3)*4+(x&3))*p.size[3]+y/4)*p.size[2]+x/4);
                    Require(o[key][3]==0x3f800000u||(!direct&&o[key][3]==0),"pixel not written");
                    lit+=out.As<F4>()[key][0]>.01f;}}
                else Require(std::equal(expected.begin(),expected.end(),o),"SSGI RGBA bit mismatch");
                for(U i=n;i<n+8;++i)Require(o[i]==guard,"output guard");
                if(c){for(U i=0;i<threads;++i){Require(b[i]<=41,"unwritten or invalid fetch count");count[v]+=b[i];}
                    for(U i=threads;i<threads+8;++i)Require(b[i]==0xccccccccu,"counter guard");}
            }
            if(mode==9)Require(count[1]==w*ht,"zero intensity still gathers");
            Require(count[1]<=count[0],"more texture fetches");for(U v=0;v<2;++v)total[v]+=count[v];
            ++cases;words+=4*n;
            if(bench&&w==W&&!perm&&direct){
                std::vector<double> times[2],ratios; double pair[2];
                for(U i=0;i<11;++i){for(U j=0;j<2;++j){U v=(i+j)%2;
                    auto t=std::chrono::steady_clock::now();h.Dispatch({{pipe[direct][v][0],gx}},gy);
                    pair[v]=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-t).count();
                    if(i>=4)times[v].push_back(pair[v]);}if(i>=4)ratios.push_back(pair[1]/pair[0]);}
                for(auto& t:times){std::sort(t.begin(),t.end());}std::sort(ratios.begin(),ratios.end());
                std::printf("mode %u: depth %llu -> %llu; median %.0f -> %.0f us; paired %.3f\n",mode,
                    (unsigned long long)count[0],(unsigned long long)count[1],times[0][3],times[1][3],ratios[3]);std::fflush(stdout);
            }
        }
    }
    std::printf("%llu cases, %llu RGBA words exactly equal (%llu nonblack). Depth calls %llu -> %llu.\n",
        (unsigned long long)cases,(unsigned long long)words,(unsigned long long)lit,
        (unsigned long long)total[0],(unsigned long long)total[1]);
    Require(total[1]<total[0]&&lit>50,"candidate failed to remove gather work");
 }catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}
