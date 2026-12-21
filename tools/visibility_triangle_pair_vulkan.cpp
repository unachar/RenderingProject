#include "harness.inc"
#include <chrono>
#include <cstdlib>
using U=uint32_t;using U4=std::array<U,4>;using F2=std::array<float,2>;using F3=std::array<float,3>;using F4=std::array<float,4>;
struct V{F3 pos,n;F2 uv;F4 c;};
struct Q{U4 id;F2 p;std::array<U,2> extent;};
struct Frame{float view[16],proj[16];F4 camera;};
struct Instance{float world[16],rest[52];};
static_assert(sizeof(Instance)==272&&sizeof(V)==48&&sizeof(Q)==32&&sizeof(Frame)==144);
int main(){
  try{
    Harness h;h.Init();constexpr U N=8192,S=256,T=1024,M=256,guard=8,R=15;
    Buffer cb,vertices,indices,geoms,instances,queries,out;
    h.Alloc(cb,sizeof(Frame));h.Bind(0,cb);h.Alloc(instances,S*sizeof(Instance));h.Bind(1,instances);
    h.Alloc(vertices,3*T*sizeof(V));h.Bind(2,vertices);h.Alloc(indices,3*T*4);h.Bind(3,indices);
    h.Alloc(geoms,M*16);h.Bind(4,geoms);h.Alloc(queries,N*sizeof(Q));h.Bind(5,queries);
    h.Alloc(out,(R*N+guard)*16);h.Bind(6,out);
    std::array<VkPipeline,6> pipe{};U pi=0;
    for(auto s:{"oldEvaluate","newEvaluate","oldCountEvaluate","newCountEvaluate","oldTiming","newTiming"})
        pipe[pi++]=h.Compile((std::string(s)+".spv").c_str(),std::string(s).find("Timing")!=std::string::npos?"Timing":"Evaluate");
    uint64_t words=0,reads[2]{},ok=0,bad=0;std::vector<U4> saved(R*N+guard);std::vector<U4> timing(N);
    U seed=13;auto rnd=[&](){seed=1664525*seed+1013904223;return float(seed>>8)/16777216.f;};
    for(U f=0;f<15;++f){
        U mode=f/5,atype=f%5;
        Frame c{};for(U m:{0u,5u,10u,15u})c.view[m]=c.proj[m]=1;
        if(atype>0){c.proj[11]=1;c.proj[15]=0;c.proj[14]=.125f;c.proj[10]=.003f;}
        if(atype==2)c.view[12]=.125f;
        if(atype==3){c.view[2]=.75f;c.view[8]=-.75f;}
        if(atype==4)c.proj[0]=.125f;
        c.camera={.125f,.75f,-3,0};*cb.As<Frame>()=c;
        for(U i=0;i<S;++i){
            Instance x{};x.world[0]=.5f+.25f*(i%4);x.world[5]=1.25f;x.world[10]=1;x.world[15]=1;
            x.world[12]=float(int(i%9)-4)*.125f;x.world[13]=float(i%5)*.25f;
            if(mode>0){x.world[1]=.255f;x.world[6]=-.67f;}
            if(mode==2&&i%7==0){x.world[10]=0;x.world[14]=0;}
            instances.As<Instance>()[i]=x;
        }
        for(U i=0;i<T;++i){
            auto base=F3{rnd()-1.f,rnd()-1.f,.5f+rnd()*4};
            for(U j=0;j<3;++j){
                V x{};x.pos={base[0]+(j==1?.75f:0),base[1]+(j==2?.5f:0),base[2]+j*rnd()*.3f};
                x.uv={rnd()*(j+1),rnd()};x.n={rnd()-.5f,rnd()-.5f,.25f+rnd()};x.c={rnd(),rnd(),rnd(),rnd()};
                if(mode==2&&i%11==0)x.pos=base;
                if(mode==2&&i%19==0)x.pos[2]=0;
                if(mode==2&&i%23==0)x.uv[1]=std::numeric_limits<float>::quiet_NaN();
                vertices.As<V>()[3*i+j]=x;indices.As<U>()[3*i+j]=3*i+j;
            }
        }
        for(U i=0;i<M;++i)geoms.As<U4>()[i]={12*i,12u,0u,(mode==2 && i%17==0)?0u:1u};
        for(U i=0;i<N;++i){
            U x=mode==0?(i/256)%S:(i*131u)%S,m=mode==0?(i/64)%M:(i*97u)%M,t=i%4;
            if(mode==2&&i%13==0)t=4;
            std::array<U,2> size=f%3==0?std::array<U,2>{1920,1080}:f%3==1?std::array<U,2>{127,65}:std::array<U,2>{1,2};
            F2 p{rnd()*size[0],rnd()*size[1]};if((i%7)==0)p={0,0};if((i%9)==0)p={float(size[0])-1,float(size[1])-1};
            queries.As<Q>()[i]={{x,m,t,0},p,size};
        }
        if(mode==2 && atype==1){
            // A perspective extrapolation whose reciprocal-w sum is exactly
            // zero at just one neighbor. Preserve independent x/y acceptance.
            Instance ident{};for(U k:{0u,5u,10u,15u})ident.world[k]=1;
            instances.As<Instance>()[0]=ident;geoms.As<U4>()[0]={0,12,0,1};
            const F3 points[6]={{-.5f,-.5f,1},{-.5f,-1,2},{-.5f,.5f,1},
                                {-.5f,-.5f,1},{.5f,-.5f,1},{-1,-.5f,2}};
            for(U k=0;k<6;++k)vertices.As<V>()[k]={points[k],{0,0,1},{.25f,.5f},{.5f,.5f,.5f,1}};
            for(U k=0;k<2;++k)queries.As<Q>()[k]={{0,0,k,0},{127,127},{256,256}};
        }
        for(U v=0;v<6;++v){
            h.Fill(out,0xce);h.Dispatch({{pipe[v],N/64}});auto p=out.As<U4>();
            if(v==0)std::copy_n(p,R*N+guard,saved.begin());
            if(v<4){
                for(U i=0;i<N;++i){
                    if(v<2)Require(p[R*i][3]==0,"plain shader emitted work counts");
                    else {reads[v-2]+=p[R*i][3];Require(p[R*i][3]==(v==2?2u:1u),"triangle preparation count");p[R*i][3]=0;}
                    if(!v){ok+=p[R*i][0];bad+=p[R*i][0]==0;}
                    if(mode==2 && atype==1 && i<2)
                        Require(p[R*i][1]==i && p[R*i][2]==1u-i,"independent invalid extrapolation fixture");
                }
                for(U i=0;i<R*N+guard;++i)if(p[i]!=saved[i]){
                    std::fprintf(stderr,"attribute mismatch f=%u variant=%u query=%u block=%u\n",f,v,i/R,i%R);
                    for(U j=0;j<4;++j)std::fprintf(stderr," %08x / %08x\n",p[i][j],saved[i][j]);
                    return 1;
                }
            }else if(v==4)std::copy_n(p,N,timing.begin());
            else Require(!std::memcmp(timing.data(),p,N*16),"timing shader differs");
        }
        words+=4*R*N;
        if(atype==1&&std::getenv("TRI_PAIR_BENCH")){
            std::vector<double> t[2],ratio;
            for(U i=0;i<45;++i)for(U k=0;k<2;++k){
                U v=(i+k)%2;auto a=std::chrono::steady_clock::now();h.Dispatch({{pipe[4+v],N/64}});auto b=std::chrono::steady_clock::now();
                if(i>=5)t[v].push_back(std::chrono::duration<double,std::micro>(b-a).count());
            }
            for(U i=0;i<t[0].size();++i)ratio.push_back(t[1][i]/t[0][i]);
            std::sort(ratio.begin(),ratio.end());for(auto& tt:t)std::sort(tt.begin(),tt.end());
            std::printf("coherence fixture %u: %.1f -> %.1f us, paired %.3f\n",mode,t[0][20],t[1][20],ratio[20]);
        }
    }
    Require(ok&&bad&&reads[0]==2*reads[1],"missing cases");
    std::printf("15 full-attribute cases: %llu words, %llu valid / %llu invalid; triangle setup %llu -> %llu\n",
        (unsigned long long)words,(unsigned long long)ok,(unsigned long long)bad,(unsigned long long)reads[0],(unsigned long long)reads[1]);
  }catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}
