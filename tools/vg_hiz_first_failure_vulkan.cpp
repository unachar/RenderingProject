#include "harness.inc"
#include <chrono>
#include <cstdlib>
using U=uint32_t;using U2=std::array<U,2>;using U4=std::array<U,4>;using F4=std::array<float,4>;
#include "image.inc"
struct Params {F4 vp[4],prev[4],camera;U4 sizes,flags;float bias,w,h;U mips;F4 limits;U4 page,history;float hysteresis;U flagsEnd,phase,ortho;};
struct Instance{F4 world[4],prev[4];U4 id;F4 other[8];};
struct Cluster{U4 regions,more;F4 bounds,cone;U4 misc;F4 apex;};
static_assert(sizeof(Params)==256 && sizeof(Instance)==272 && sizeof(Cluster)==96);
int main(int argc,char** argv){
 const std::string variant=argc>1?argv[1]:"";
 try{
  Harness h;h.Init();Require(h.HasWaveOperations(),"subgroups");Buffer b[12];constexpr U N=8192,T=32,G=0xcacacacau;
  const U4 guard={G,G,G,G};const U4 zero={0,0,0,0};const std::array<size_t,12> sizes{sizeof(Params),T*sizeof(Instance),N*sizeof(Cluster),3200*T,(N+8)*16,64,(N+8)*16,(N+8)*16,(N+8)*16,(N+8)*16,768,N*8};
  for(U i=0;i<12;++i){h.Alloc(b[i],sizes[i]);h.Bind(i,b[i]);h.Fill(b[i],0);}
  std::vector<std::string> names={"old","new"};std::vector<std::array<VkPipeline,4>> vs(names.size());
  for(U i=0;i<names.size();++i){U ix=0;for(auto ep:{"Partition","Retest"})for(auto suffix:{"","Count"})vs[i][ix++]=h.Compile((variant+names[i]+ep+suffix+".spv").c_str(),ep);}
  auto* in=b[1].As<Instance>();auto* cl=b[2].As<Cluster>();U fixtures=0;uint64_t words=0,hidden=0;
  std::vector<uint64_t> reads(names.size()),dims(names.size());
  struct Snapshot{std::vector<U4> first,second,deferred,combined;std::vector<U> stats;};
  for(U kind=0;kind<5;++kind){
   for(U sz=0;sz<3;++sz){
    U w=std::array<U,3>{257,65,511}[sz],ht=std::array<U,3>{129,513,8}[sz];Pyramid pyramid(h,w,ht,kind);
    for(U f=0;f<13;++f){
     Params p{};for(U j=0;j<4;++j)p.vp[j][j]=p.prev[j][j]=1.f;
     if(f==2||f==7){p.prev[3][3]=p.vp[3][3]=0.f;p.prev[2][3]=p.vp[2][3]=1.f;p.prev[2][2]=p.vp[2][2]=0;p.prev[3][2]=p.vp[3][2]=.125f;}
     if(f==8){p.vp[3][0]=.07f;p.vp[2][1]=.05f;}
     p.sizes={N,N,1,T};p.flags={1,1,U(f!=5),1};p.bias=f==3?.125f:f==11?-1.f:.0005f;
     p.w=float(w);p.h=float(ht);p.mips=f==4?1:pyramid.levels;
     U n=f==6?N-3:f==9?1:f==10?63:f==11?0:N;
     for(U i=0;i<T;++i){
      auto& x=in[i];x={};for(U j=0;j<4;++j)x.world[j][j]=x.prev[j][j]=1.f;
      x.id={0,i,0,i};if(f==1||f>=6){
       if(i%4==0)x.world[3][0]=.007f;
       if(i%4==1)x.world[2][0]=x.prev[2][0]=.03f;
       if(i%4==2)x.id[2]=64u;
       if(i%7==1) {float disp=.004f;std::memcpy(&b[3].As<U>()[800*i+797],&disp,4);}
       else b[3].As<U>()[800*i+797]=0;
      }else b[3].As<U>()[800*i+797]=0;
     }
     for(U i=0;i<n;++i){
      U r=i*2654435761u+f*1543;r^=r>>16;r*=2246822519u;r^=r>>13;
      float x=(int(r%161)-80)/100.f,y=(int((r>>12)%161)-80)/100.f,z=.17f+float((r>>8)%59)/100.f,rad=float((r>>22)%64)/4096.f;
      if(f==0||f==3){x=0;y=0;z=f==0?.5f:.625f;rad=0;}
      if(f>=6){if(i%23==0)x=.99995f;if(i%29==0)z=-.001f;if(i%31==0)rad=.5f;if(i%53==0)y=std::numeric_limits<float>::quiet_NaN();}
      cl[i]={{},{},{x,y,z,rad},{},{},{}};
     }
     for(U pass=0;pass<2;++pass){
      p.phase=1+pass;*b[0].As<Params>()=p;Snapshot ref{};
      auto prep=[&](){
       for(U j:{4u,6u,7u,8u,9u})std::fill_n(b[j].As<U4>(),N+8,guard);
       auto* source=b[pass?7:4].As<U4>();for(U i=0;i<n;++i)source[i]={i%T,i,i+100,i^37};
       // Retest appends after the first phase's existing combined prefix.
       U base=pass?3u:0u;std::fill_n(b[9].As<U4>(),base,zero);
       h.Fill(b[5],0);b[5].As<U>()[1]=n;h.Fill(b[10],0);b[10].As<U>()[0]=pass?n:0;b[10].As<U>()[129]=base;
       h.Fill(b[11],0);
      };
      for(U v=0;v<vs.size();++v)for(U counted=0;counted<2;++counted){
       prep();h.Dispatch({{vs[v][2*pass+counted],N/64}});
       auto* sc=b[10].As<U>();U first=sc[1],second=sc[65],defer=sc[0],combined=sc[129];
       if(pass){Require(defer==n&&first==0&&second<=n&&combined==second+3,"retest counts");}
       else Require(first+defer==n&&second==0&&combined==first,"partition counts");
       if(f==5)Require(pass?second==n:defer==0,"disabled occlusion");
       if(f==0&&sz!=2&&(kind<=1)){
        bool want=kind==1;
        Require(pass?second==(want?0:n):defer==(want?n:0),"fixed inside/outside oracle");
       }
       auto arr=[&](U j,U used,U start=0u){
        auto* ptr=b[j].As<U4>(); Require(std::all_of(ptr+used,ptr+N+8,[&](U4 a){return a==guard;}),"tail");
        std::vector<U4> out(ptr,ptr+used);std::sort(out.begin()+start,out.end());return out;};
       Snapshot z{arr(6,first),arr(8,second),arr(7,defer),arr(9,combined,pass?3u:0u),{sc,sc+192}};
       if(pass)Require(std::equal(z.second.begin(),z.second.end(),z.combined.begin()+3),"combined retest records");
       else {Require(z.first==z.combined,"combined unchanged");auto all=z.first;all.insert(all.end(),z.deferred.begin(),z.deferred.end());
        std::sort(all.begin(),all.end(),[](auto a,auto b){return a[1]<b[1];});for(U i=0;i<n;++i)Require(all[i]==U4{i%T,i,i+100,i^37},"input partition");}
       if(v==0&&!counted)ref=z;
       else if (!(z.first==ref.first&&z.second==ref.second&&z.deferred==ref.deferred&&z.combined==ref.combined&&z.stats==ref.stats)){
         fprintf(stderr,"version%s counted%u kind%u size%u f%u pass%u; first%zu/%zu second%zu/%zu def%zu/%zu\n",names[v].c_str(),counted,kind,sz,f,pass,z.first.size(),ref.first.size(),z.second.size(),ref.second.size(),z.deferred.size(),ref.deferred.size());
         std::vector<U4> diff;std::set_symmetric_difference(z.first.begin(),z.first.end(),ref.first.begin(),ref.first.end(),std::back_inserter(diff));
         if(!diff.empty())fprintf(stderr,"first diff instance/cluster %u %u\n",diff[0][0],diff[0][1]);
         throw std::runtime_error("output/reference");
       }
       if(counted)for(U i=0;i<N;++i){auto q=b[11].As<U2>()[i];reads[v]+=q[0];dims[v]+=q[1];}
      }
      ++fixtures;words+=4*(ref.first.size()+ref.second.size()+ref.deferred.size()+ref.combined.size())+192;
      hidden+=pass?(n-ref.second.size()):ref.deferred.size();
      if(std::getenv("VG_HIZ_BENCH")&&sz==0&&pass==0&&(f==0||f==1)){
       std::vector<std::vector<double>> t(vs.size());
       for(U k=0;k<35;++k)for(U j=0;j<vs.size();++j){
        U v=(k+j)%vs.size();h.Fill(b[10],0);auto a=std::chrono::steady_clock::now();
        h.Dispatch({{vs[v][0],N/64}});auto z=std::chrono::steady_clock::now();
        if(k>=5)t[v].push_back(std::chrono::duration<double,std::micro>(z-a).count());}
       for(auto& t1:t)std::sort(t1.begin(),t1.end());
       printf("kind%u mixed%u: %.1f",kind,f,t[0][15]);for(U v=1;v<vs.size();++v)printf(" %s %.1f/%.3f",names[v].c_str(),t[v][15],t[v][15]/t[0][15]);puts("");fflush(stdout);
      }
     }
    }
   }
  }
  printf("%u full-entry fixtures; %llu record/counter words + guard; %llu blocked decisions\n",fixtures,(unsigned long long)words,(unsigned long long)hidden);
  Require(reads[1]<reads[0]&&dims[0]==dims[1],"sample demand/mip query regression");
  for(U v=0;v<vs.size();++v)printf("%s reads=%llu dims=%llu\n",names[v].c_str(),(unsigned long long)reads[v],(unsigned long long)dims[v]);
 }catch(const std::exception& e){fprintf(stderr,"%s\n",e.what());return 1;}
}
