#include "harness.inc"
#include <chrono>
#include <cstdlib>
using U4=std::array<uint32_t,4>;
int main(){try{Harness h;h.Init();constexpr uint32_t N=32768;Buffer cb,in,out;h.Alloc(cb,16);h.Alloc(in,65536*16);h.Alloc(out,N*48);h.Bind(0,cb);h.Bind(1,in);h.Bind(4,out);
    uint32_t rng=87654321u;for(uint32_t i=0;i<4*65536;i++){rng=rng*1664525u+1013904223u;in.As<float>()[i]=float((rng>>9)&65535u)/65535.f;}
    uint64_t paths=0,idx=0,normals=0,uv[2]{},tex[2]{};bool bench=std::getenv("BACKFACE_BENCH")!=nullptr;
    for(const std::string precise:{"fast","ieee"}){const auto old=h.Compile(("old"+precise+".spv").c_str(),"Verify"),now=h.Compile(("now"+precise+".spv").c_str(),"Verify");
      for(uint32_t m=0;m<=7;m++)for(uint32_t steps:{1u,7u})for(uint32_t closest:{0u,1u}){
        *cb.As<U4>()={N,m,steps,closest};h.Dispatch({{old,N/64}});auto p=out.As<U4>();std::vector<U4> ref(p,p+3*N);
        h.Dispatch({{now,N/64}});for(uint32_t i=0;i<N;i++){
          Require(ref[3*i]==p[3*i]&&ref[3*i+2]==p[3*i+2],"different committed hit distance, status, or transmittance");
          auto a=ref[3*i+1],b=p[3*i+1];Require(a[0]==b[0]&&a[1]==b[1]&&b[2]<=a[2]&&b[3]<=a[3],"candidate input read trace");
          if(m==1||m==3||m==5)Require(a==b,"material or front-face path lost work");
          idx+=a[0];normals+=a[1];uv[0]+=a[2];uv[1]+=b[2];tex[0]+=a[3];tex[1]+=b[3];}
        paths+=N;
        if(bench&&precise=="fast"&&steps==1&&closest==0&&m>=3&&m<=6){
          std::array<std::vector<double>,2> time;std::vector<double> ratios;
          for(uint32_t j=0;j<25;j++){double dura[2];for(uint32_t k=0;k<2;k++){auto v=k^(j&1u);auto start=std::chrono::steady_clock::now();
            h.Dispatch({{v?now:old,N/64}});dura[v]=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-start).count();}
            if(j>=6){time[0].push_back(dura[0]);time[1].push_back(dura[1]);ratios.push_back(dura[1]/dura[0]);}}
          for(auto& t:time){std::sort(t.begin(),t.end());}std::sort(ratios.begin(),ratios.end());
          std::printf("software material%u %0.1f -> %0.1f us, paired %0.3f\n",m,time[0][9],time[1][9],ratios[9]);}
      }}
    Require(uv[0]>uv[1]&&tex[0]>tex[1],"no eliminated reads");
    std::printf("PASS %llu paths; %llu index + %llu normal reads preserved; UV %llu -> %llu, texture %llu -> %llu.\n",
      (unsigned long long)paths,(unsigned long long)idx,(unsigned long long)normals,(unsigned long long)uv[0],(unsigned long long)uv[1],(unsigned long long)tex[0],(unsigned long long)tex[1]);
}catch(const std::exception&e){std::fprintf(stderr,"%s\n",e.what());return 1;}}
