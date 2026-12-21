#include "harness.inc"
#include <chrono>
#include <cstdlib>
using U=uint32_t;using F4=std::array<float,4>;using U2=std::array<U,2>;
struct Params {F4 planes[6];U slots,meshes,mats,enable;};
struct Instance {
    float trs[32];U mesh,mat,flags,entity;F4 center,extents,lc,le,dists;
    U group,asset,pad[2];F4 emiss,science;
};
struct Mesh{U addr[4],vcount,icount,start,base;F4 center,extents;};
static_assert(sizeof(Instance)==272 && sizeof(Mesh)==64 && sizeof(Params)==112);
int main(){
  try{
    Harness h;h.Init();constexpr U N=32768,A=4096,GUARD=16,STRIDE=3200/4;
    Buffer cb,instances,meshes,mats,res,work;
    h.Alloc(cb,sizeof(Params));h.Bind(0,cb);h.Alloc(instances,N*sizeof(Instance));h.Bind(1,instances);
    h.Alloc(meshes,A*sizeof(Mesh));h.Bind(2,meshes);h.Alloc(mats,A*STRIDE*4);h.Bind(3,mats);
    h.Alloc(res,(N+GUARD)*4);h.Bind(4,res);h.Alloc(work,N*sizeof(U2));h.Bind(5,work);
    std::array<VkPipeline,4> pipes{};U j=0;
    for(auto s:{"old","new","oldCount","newCount"})pipes[j++]=h.Compile((std::string(s)+".spv").c_str(),"main");
    uint64_t words=0,totalReads[2]{},totalPlanes[2]{},totalVisible=0,expectedVisible=0;
    constexpr U F=48;std::vector<U> expected(N+GUARD);
    for(U f=0;f<F;++f){
        U base=f%6, mode=f/6;
        Params p{};p.enable=mode==5?0:1;
        p.slots=mode==4?std::array<U,6>{0,1,63,64,65,N-1}[base]:N;p.mats=p.meshes=A;
        p.planes[0]={1,0,0,1};p.planes[1]={-1,0,0,1};
        p.planes[2]={0,1,0,1};p.planes[3]={0,-1,0,1};
        p.planes[4]={0,0,1,1};p.planes[5]={0,0,-1,1};
        if(mode>=6){
            // Oblique plane pairs; the last two are deliberately not opposite.
            p.planes[0]={.625f,.375f,-.25f,.75f};p.planes[1]={-.5f,-.25f,.25f,1.125f};
            p.planes[2]={.25f,.75f,.125f,1};p.planes[3]={-.25f,-.75f,-.125f,1};
            p.planes[4]={.125f,.375f,.5f,.875f};p.planes[5]={-.25f,-.375f,-.5f,1.25f};
        }
        *cb.As<Params>()=p;
        for(U i=0;i<A;++i){
            meshes.As<Mesh>()[i].vcount=mode==2 && i%8==0?0u:3u;
            mats.As<U>()[i*STRIDE+12]=mode==2 && i%16==0?196u:i%196u;
        }
        for(U i=0;i<N;++i){
            U k=i*2654435761u+f*11807;k^=k>>12;k*=2246822519u;k^=k>>13;
            Instance x{};x.flags=3;x.mesh=k%A;x.mat=(k>>12)%A;x.extents={.125f,.0625f,.25f,0};
            const bool out=base==0?false:base==1?true:base==2?(k%2==0):base==3?(i/64%2==0):base==4?(k%8==0):(k%8!=0);
            x.center={0,.25f,-.125f,0};
            if(out){U plane=(k>>4)%6;x.center[plane/2]=plane%2?4.f:-4.f;}
            if(mode==1 || mode==3){x.mesh=i%8;x.mat=i%8;}
            if(mode>=2){
                if(i%17==0)x.flags=0;
                if(i%19==0)x.flags&=~2u;
                if(i%23==0)x.mat=A;
                if(i%29==0)x.mesh=A;
                if(i%31==0)x.center={1.125f,0,0,0}; // touching right plane
                if(i%41==0)x.center={0,0,std::numeric_limits<float>::quiet_NaN(),0};
            }
            instances.As<Instance>()[i]=x;
        }
        for(U v=0;v<4;++v){
            h.Fill(res,0xcd);h.Fill(work,0);
            h.Dispatch({{pipes[v],N/64}});
            if(!v)std::copy_n(res.As<U>(),N+GUARD,expected.begin());
            else Require(!std::memcmp(expected.data(),res.data,res.size),"visible bits or guard changed");
            if(v>=2)for(U i=0;i<N;++i){auto d=work.As<U2>()[i];Require(d[0]<=2&&d[1]<=6,"work instrumentation");totalReads[v-2]+=d[0];totalPlanes[v-2]+=d[1];}
        }
        for(U i=0;i<p.slots;++i){
            auto& x=instances.As<Instance>()[i];bool ok=(x.flags&1) && x.mesh<A && x.mat<A;
            if(ok)ok=meshes.As<Mesh>()[x.mesh].vcount!=0 && mats.As<U>()[x.mat*STRIDE+12]<=195;
            // For finite fixtures compare decisions against independent interval clipping.
            bool finite=true;for(U a=0;a<3;++a)finite&=std::isfinite(x.center[a]);
            if(finite && p.enable && (x.flags&2))for(const auto& plane:p.planes){
                // Brute-force eight corners for each plane; exact binary fractions
                // avoid treating unrelated CPU/GPU roundoff as a missing object.
                bool hit=false;for(U corner=0;corner<8;++corner){
                    float d=plane[3];for(U a=0;a<3;++a)d+=plane[a]*(x.center[a]+((corner>>a)&1?x.extents[a]:-x.extents[a]));
                    hit|=d>=0;
                }
                ok&=hit;
            }
            if(finite)Require(expected[i]==U(ok),"reference disagrees with box/asset oracle");
            totalVisible+=expected[i];expectedVisible+=ok;
        }
        for(U i=p.slots;i<N+GUARD;++i)Require(expected[i]==0xcdcdcdcdu,"tail write");
        words+=N+GUARD;
        if(mode<=2 && std::getenv("SCENE_CULL_BENCH")){
            std::vector<double> t[2],ratio;
            for(U n=0;n<45;++n)for(U c=0;c<2;++c){
                U v=(n+c)%2;auto a=std::chrono::steady_clock::now();h.Dispatch({{pipes[v],N/64}});
                auto b=std::chrono::steady_clock::now();if(n>=5)t[v].push_back(std::chrono::duration<double,std::micro>(b-a).count());
            }
            for(U i=0;i<t[0].size();++i)ratio.push_back(t[1][i]/t[0][i]);
            std::sort(ratio.begin(),ratio.end());for(auto& z:t)std::sort(z.begin(),z.end());
            std::printf("mode %u, offscreen pattern %u: %.1f -> %.1f us; paired %.3f\n",mode,base,t[0][20],t[1][20],ratio[20]);
        }
    }
    Require(totalReads[1]<totalReads[0]&&totalVisible&&expectedVisible,"useless fixture");
    std::printf("%u full cases, %llu visibility/guard words; reads %llu -> %llu; plane checks %llu -> %llu\n",F,
        (unsigned long long)words,(unsigned long long)totalReads[0],(unsigned long long)totalReads[1],(unsigned long long)totalPlanes[0],(unsigned long long)totalPlanes[1]);
  }catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}
