// Camera-aligned, oblique and wide footprints against real R32 depth. llvmpipe only.
#include <bit>
#include "harness.inc"
#include <chrono>
#include <cstdlib>
using U=uint32_t;using F4=std::array<float,4>;using U4=std::array<U,4>;
#include "image.inc"
struct C{float v[16],inv[16],cam[4],flags[4];U mode[4];};
int main(){try{constexpr U N=65536;Harness h;h.Init();Buffer cb,out;h.Alloc(cb,sizeof(C));h.Bind(0,cb);h.Alloc(out,N*16);h.Bind(4,out);
  VkPipeline ps[2][2];for(U i=0;i<2;++i)for(U v=0;v<2;++v){std::string name=v?"candidate":"legacy";name+=std::to_string(i)+".spv";ps[i][v]=h.Compile(name.c_str(),"Eval");}
  const bool bench=std::getenv("CONTACT_BENCH")!=nullptr;uint64_t lanes=0,shaded=0,saved=0;
  for(U w:{256u,1024u,1920u}){
    Input depth;depth.Init(h,1,w,w/2,true,[&](U x,U y){const U k=((x+3*y)*2654435761u)>>8;float z=(k%71u==0)?0.f:.6f+(int(k%91)-45)*.00015f;
       if(k%2003u==0)z=std::bit_cast<float>(0x7fc0199du);
       return F4{z,0,0,0};});
    for(U mode=0;mode<5;mode++)for(U dist:{0u,1u,2u}){auto& c=*cb.As<C>();c={};c.mode[0]=mode;
      c.flags[0]=1;c.flags[1]=.65f;c.flags[2]=12;c.cam[3]=1;
      float z=dist==0?2.f:dist==1?9.f:19.f;float near=z*.6f;
      // simple symmetric reversed-Z perspective, column-major cbuffer layout
      c.v[0]=c.v[5]=1.6f;c.v[11]=near;c.v[14]=1;
      c.inv[0]=c.inv[5]=1/1.6f;c.inv[11]=1;c.inv[14]=1/near;
      uint64_t l[2]{};std::vector<U4>ref(N);
      for(U v=0;v<2;v++){h.Dispatch({{ps[1][v],N/64}});auto p=out.As<U4>();
        if(!v){std::copy_n(p,N,ref.begin());}for(U i=0;i<N;i++){if(v){Require(ref[i][0]==p[i][0] && ref[i][2]==p[i][2] && ref[i][3]==p[i][3],"pixel or depth texel requests");if(p[i][0]!=0x3f800000u)++shaded;}
           l[v]+=p[i][1];}}
      lanes+=N;saved+=l[0]-l[1];
      if(bench && w>=1024 && (dist==0||dist==2)&&(mode==0||mode==2||mode==4)){
        std::vector<double> t[2],rr;for(U j=0;j<13;j++){double a[2];for(U h2=0;h2<2;h2++){U v=h2^(j&1);
          auto st=std::chrono::steady_clock::now();h.Dispatch({{ps[0][v],N/64}});a[v]=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-st).count();}
          if(j>=4){t[0].push_back(a[0]);t[1].push_back(a[1]);rr.push_back(a[1]/a[0]);}}
        std::sort(t[0].begin(),t[0].end());std::sort(t[1].begin(),t[1].end());std::sort(rr.begin(),rr.end());
        std::printf("w%u dir%u dist%u: %.1f -> %.1f us, paired %.3f\n",w,mode,dist,t[0][4],t[1][4],rr[4]);}

    }}
  Require(shaded>0&&saved>0,"no contrast");std::printf("PASS %llu pixels, %llu shadowed, %llu eliminated dimension queries\n",(unsigned long long)lanes,(unsigned long long)shaded,(unsigned long long)saved);
}catch(const std::exception&e){std::fprintf(stderr,"%s\n",e.what());return 1;}}
