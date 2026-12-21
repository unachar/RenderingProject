#include "harness.inc"
#include <chrono>
#include <cstdlib>
using U=uint32_t;using U4=std::array<U,4>;using U5=std::array<U,5>;
struct Output{std::vector<U4> bins;std::vector<U5> cmd; std::array<U,8> c;};
int main(int argc,char** argv){
 const std::string prefix=argc>1?argv[1]:"";
 try{
  Harness h;h.Init();Require(h.HasWaveOperations(),"subgroups");
  auto sub=Struct<VkPhysicalDeviceSubgroupProperties>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES);
  auto props=Struct<VkPhysicalDeviceProperties2>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2);
  props.pNext=&sub;vkGetPhysicalDeviceProperties2(h.physical,&props);printf("wave=%u\n",sub.subgroupSize);
  constexpr U N=4097,S=64,G=0xcacacacau;
  Buffer p,m,b,cmd,c;h.Alloc(p,16);h.Bind(0,p);h.Alloc(m,N*4);h.Bind(1,m);h.Alloc(b,(N+8)*16);h.Bind(2,b);
  h.Alloc(cmd,(N+S+8)*20);h.Bind(3,cmd);h.Alloc(c,32);h.Bind(4,c);U fixtures=0;uint64_t words=0;
  for(bool spec:{false,true}){
   VkPipeline vs[2];U pi=0;for(auto n:{"original","new"})vs[pi++]=h.Compile((prefix+n+(spec?"1.spv":"0.spv")).c_str(),"Prefix");
   for(U count:{1u,2u,3u,4u,7u,8u,9u,13u,15u,16u,17u,25u,31u,32u,33u,63u,64u,65u,129u,1024u,1025u,N})
   for(U pat=0;pat<9;++pat){
    U cap=pat==1?0:pat==2?1:pat==6?70000:pat==7?16777215u:pat==8?0xf8000129u:2048u;
    *p.As<U4>()={cap,count-1,count,0};std::vector<U4> before(N+8,{G,G,G,G});U ns=0;
    for(U i=0;i<count;++i){
     U k=i*2654435761u+count*173+pat*97;k^=k>>11;
     U raw=pat==0?0u:pat==3&&i!=count-1?0u:pat==4&&i%4?0u:
        pat==5?1u:pat==6?(i==1?65536u:321u):pat==7?(i==2?65535u:9876u):pat==8?0x8000000fu+k:1u+k%97;
     before[i]={k,raw,~k,k+99};m.As<U>()[i]=(i+1<count&&ns<S&&((i+pat)%3==0 || pat==0))?++ns:0;
    }
    Output expect{before,std::vector<U5>(N+S+8,{G,G,G,G,G}),{G,G,G,G,G,G,G,G}};U running=0,active=0;
    for(U i=0;i<count;++i){
     U raw=before[i][1],offset=std::min(running,cap),end=std::min(running+raw,cap),num=end-offset;running+=raw;
     expect.bins[i]={offset,num,0,i+1==count?~0u:i};
     U sp=spec?m.As<U>()[i]:0,x=std::min(65535u,num);
     if(sp||num){U w=sp?count+sp-1:active++;expect.cmd[w]={offset,num,x,num?(num+x-1)/x:0u,U(num!=0)};}
    }
    expect.c[0]=active;expect.c[1]=std::min(running,cap);
    auto reset=[&](){std::copy(before.begin(),before.end(),b.As<U4>());h.Fill(cmd,0xca);h.Fill(c,0xca);};
    for(U v=0;v<2;++v){reset();h.Dispatch({{vs[v],1}});
       if(std::memcmp(b.data,expect.bins.data(),b.size)||std::memcmp(cmd.data,expect.cmd.data(),cmd.size)||std::memcmp(c.data,expect.c.data(),c.size)){
           for(U i=0;i<count;++i){auto x=b.As<U4>()[i];if(x!=expect.bins[i]){printf("bin%u got (%u,%u), want (%u,%u)\n",i,x[0],x[1],expect.bins[i][0],expect.bins[i][1]);break;}}
           for(U i=0;i<count+ns;++i){auto x=cmd.As<U5>()[i];if(x!=expect.cmd[i]){printf("cmd%u got (%u,%u), want (%u,%u)\n",i,x[0],x[1],expect.cmd[i][0],expect.cmd[i][1]);break;}}
           std::fprintf(stderr,"spec%d bins%u pattern%u program%u\n",spec,count,pat,v);throw std::runtime_error("GPU/CPU mismatch");
       }}
    ++fixtures;words+=(N+8)*4+(N+S+8)*5+8;
    if(std::getenv("VG_PREFIX_BENCH")&&pat==5&&(count<=33||count==N||count==63||count==65||count==129||count==1025)){
     std::array<std::vector<double>,2> t;
     // Multiple dispatches per submission amortize CPU/queue synchronization.
     for(U k=0;k<45;++k)for(U j=0;j<2;++j){
      U v=(k+j)%2;reset();auto a=std::chrono::steady_clock::now();
      h.Dispatch({{vs[v],1},{vs[v],1},{vs[v],1},{vs[v],1},{vs[v],1},{vs[v],1},{vs[v],1},{vs[v],1}});
      auto e=std::chrono::steady_clock::now();if(k>=5)t[v].push_back(std::chrono::duration<double,std::micro>(e-a).count()/8);
     }
     for(auto& data:t){std::sort(data.begin(),data.end());}printf("spec%u bins%u old %.2f new %.2f ratio %.3f\n",spec,count,t[0][20],t[1][20],t[1][20]/t[0][20]);fflush(stdout);
    }
   }
  }printf("%u full fixtures, %llu ordered counter/bin/command/guard words match\n",fixtures,(unsigned long long)words);
 }catch(const std::exception&e){fprintf(stderr,"%s\n",e.what());return 1;}
}
