// Read real R32_FLOAT depth and RGBA16F transmission arrays, four peels per light.
#include "harness.inc"
#include "ShadowTransmissionLayout.hlsli"
using U=uint32_t;
#include "image.inc"
#include <chrono>
#include <cstdlib>
using U4=std::array<uint32_t,4>;
struct Constants {float f[4];uint32_t m[4];};
int main(){try{
    constexpr uint32_t N=8192;Harness h;h.Init();Buffer cb,out;
    h.Alloc(cb,sizeof(Constants));h.Bind(0,cb);h.Alloc(out,2*N*sizeof(U4));h.Bind(4,out);
    VkPipeline pipelines[2][3];for(unsigned count=0;count<2;count++)for(unsigned now=0;now<3;now++){
        std::string name=std::array<const char*,3>{"old","fallback","fixed"}[now];name+=std::to_string(count)+".spv";pipelines[count][now]=h.Compile(name.c_str(),"Eval");}
    uint64_t rows=0,saved=0,fallback=0,depthReads=0,colorReads=0;
    for(auto wh:{std::array<uint32_t,2>{16,16},{31,59},{RP_SHADOW_TRANSMISSION_EXTENT,RP_SHADOW_TRANSMISSION_EXTENT}}){
        const auto [w,ht]=wh;Image depth(h,w,ht,8,VK_FORMAT_R32_SFLOAT),color(h,w,ht,8,VK_FORMAT_R16G16B16A16_SFLOAT);
        Buffer z,c;h.Alloc(z,depth.Bytes());h.Alloc(c,color.Bytes());
        for(uint32_t l=0;l<8;l++)for(uint32_t j=0;j<w*ht;j++){
            uint32_t k=(j*2654435761u+(l/4u)*973u)>>12;uint32_t n=l*w*ht+j;
            z.As<float>()[n]=(k%4u==0u)?(.25f*float(l%4u)):float((k%997u)+1000u*(l%4u))/4000.f;
            for(unsigned chan=0;chan<4;chan++)c.As<uint16_t>()[n*4+chan]=uint16_t(0x3000u+((k*41u+l*7u+chan*787u)%0xc00u));
        }
        depth.Bind(h.descriptorSet,1);color.Bind(h.descriptorSet,2);
        Submit(h,[&](auto cmd){depth.Prepare(cmd);color.Prepare(cmd);Sync(cmd);
            auto r=depth.Region();vkCmdCopyBufferToImage(cmd,z.handle,depth.im,VK_IMAGE_LAYOUT_GENERAL,1,&r);
            r=color.Region();vkCmdCopyBufferToImage(cmd,c.handle,color.im,VK_IMAGE_LAYOUT_GENERAL,1,&r);Sync(cmd);});
        for(float flag:{0.f,.49999f,.5f,1.f})for(uint32_t program:{1u,2u})
        for(auto m:{U4{1,1,0,0},U4{9,1,0,0},U4{9,2,0,0}}){
            if(program==2&&(w!=RP_SHADOW_TRANSMISSION_EXTENT||ht!=w))continue;
            auto& params=*cb.As<Constants>();params={};params.f[1]=flag;params.m[0]=m[0];params.m[1]=m[1];
            h.Dispatch({{pipelines[1][0],N/64}});auto p=out.As<U4>();std::vector<U4> old(p,p+2*N);
            h.Dispatch({{pipelines[1][program],N/64}});
            for(uint32_t i=0;i<N;i++){
                Require(old[2*i]==p[2*i],"RGB or address transcript mismatch");auto l=old[2*i+1],n=p[2*i+1];
                Require(l[1]==n[1]&&l[2]==n[2],"peel read count mismatch");
                Require(n[0]==(program==2?0:l[0]),"unexpected extent query");
                saved+=l[0]-n[0];fallback+=n[0];depthReads+=n[1];colorReads+=n[2];
            }
            rows+=N;
            if(std::getenv("PEEL_BENCH")&&flag==1&&program==2){
                std::array<std::vector<double>,2> times;std::vector<double> ratios;
                for(uint32_t j=0;j<39;j++){double us[2];for(uint32_t k=0;k<2;k++){auto v=k^(j&1u);auto st=std::chrono::steady_clock::now();
                    h.Dispatch({{pipelines[0][v?program:0],N/64}});us[v]=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-st).count();}
                    if(j>9){times[0].push_back(us[0]);times[1].push_back(us[1]);ratios.push_back(us[1]/us[0]);}}
                for(auto& t:times){std::sort(t.begin(),t.end());}std::sort(ratios.begin(),ratios.end());
                std::printf("software %u taps x %u levels: %.1f -> %.1f us, paired %.3f\n",m[0],m[1],times[0][14],times[1][14],ratios[14]);}
        }
    }
    Require(saved&&fallback&&colorReads&&depthReads>colorReads,"missing coverage");
    std::printf("PASS %llu rays, %llu eliminated / %llu fallback extent queries, %llu depth and %llu color reads identical.\n",
       (unsigned long long)rows,(unsigned long long)saved,(unsigned long long)fallback,(unsigned long long)depthReads,(unsigned long long)colorReads);
}catch(const std::exception&e){std::fprintf(stderr,"%s\n",e.what());return 1;}}
