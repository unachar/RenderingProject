// Called by test_surface_traced_ao_demand.py: sampled FP32 AO + RT visibility in real SPIR-V.
#include "harness.inc"
#include <chrono>
#include <cstdlib>
using U=uint32_t;using U4=std::array<U,4>;using F4=std::array<float,4>;
#include "image.inc"
struct Config {F4 flags,hdr,rt;U4 mode;};
int main(){try{
    constexpr U N=8192;Harness h;h.Init();Buffer cb,result;
    h.Alloc(cb,sizeof(Config));h.Bind(0,cb);h.Alloc(result,N*16);h.Bind(4,result);
    auto si=Struct<VkSamplerCreateInfo>(VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO);
    si.magFilter=si.minFilter=VK_FILTER_LINEAR;si.addressModeU=si.addressModeV=si.addressModeW=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    VkSampler samp{};CALL(vkCreateSampler(h.device,&si,nullptr,&samp));VkDescriptorImageInfo info{samp,VK_NULL_HANDLE,VK_IMAGE_LAYOUT_UNDEFINED};
    auto set=Struct<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);set.dstSet=h.descriptorSet;set.dstBinding=3;
    set.descriptorCount=1;set.descriptorType=VK_DESCRIPTOR_TYPE_SAMPLER;set.pImageInfo=&info;vkUpdateDescriptorSets(h.device,1,&set,0,nullptr);
    VkPipeline pipes[2][2];for(U count=0;count<2;++count)for(U v=0;v<2;++v)pipes[count][v]=h.Compile(((v?std::string("now"):std::string("old"))+std::to_string(count)+".spv").c_str(),"Eval");
    U cases=0;uint64_t expTests[2]{},samples=0,reads[2][2]{},skipped[2]{},unchanged[2]{};std::vector<U4> saved(N);
    for(U special=0;special<2;++special){Input ao,ray;
        auto tex=[&](U x,U y,U k){float f=float(int((x*17u+y*11u+k)%37u)-4)/29.f;
            if(special && (x*7u+y*13u+k)%23u==0u) f=std::numeric_limits<float>::quiet_NaN();
            if(special && (x*23u+y*3u+k)%29u==0u) f=std::numeric_limits<float>::infinity();
            return f;};
        ao.Init(h,1,127,65,true,[&](U x,U y){return F4{tex(x,y,3),0,0,1};});
        ray.Init(h,2,65,33,false,[&](U x,U y){return F4{.75f,tex(x,y,11),.5f,1};});
        if(!special && std::getenv("TRACED_SURFACE_AO_BENCH")){
            for(U scene=0;scene<4;++scene){
                Config c{};c.flags[3]=1;c.hdr={0,0,1,scene==0?1.f:2.f};c.rt={1,1,0,1};c.mode={0,scene==3?2u:1u,0,scene==1?0u:1u};*cb.As<Config>()=c;
                std::vector<double> dt[2],ratio;
                for(U j=0;j<45;++j)for(U k=0;k<2;++k){U v=(j+k)&1u;auto a=std::chrono::steady_clock::now();
                    h.Dispatch({{pipes[0][v],N/64}});auto b=std::chrono::steady_clock::now();if(j>=6)dt[v].push_back(std::chrono::duration<double,std::micro>(b-a).count());}
                for(U j=0;j<dt[0].size();++j)ratio.push_back(dt[1][j]/dt[0][j]);
                for(auto& t:dt)std::sort(t.begin(),t.end());
                std::sort(ratio.begin(),ratio.end());
                std::printf("software probe %u: %.3f -> %.3f us, paired ratio %.3f\n",scene,dt[0][19],dt[1][19],ratio[19]);
            }
        }
        for(U m=0;m<192;++m){U mode=m%3u;Config c{};c.flags[3]=(m&4)?1.f:0.f;c.hdr[2]=(m&2)?1.f:0.f;c.hdr[3]=(m&1)?2.f:1.f;
            c.rt={float((m&16)!=0),float((m&8)!=0),0,float((m&32)!=0)};
            c.mode={special,mode,(m/17)%3u,U((m%5u)!=0)};*cb.As<Config>()=c;
            for(U count=0;count<2;++count)for(U v=0;v<2;++v){h.Dispatch({{pipes[count][v],N/64}});auto p=result.As<U4>();
                if(!v&&!count)std::copy_n(p,N,saved.begin());
                for(U i=0;i<N;++i){bool opaque=mode==1 || (mode==2 && i%2u);bool surface=c.mode[2]==1 || (c.mode[2]==2 && i%3==0);
                    bool bypass=opaque&&c.flags[3]>0&&c.hdr[3]>1.5f&&c.mode[3]&&(surface||c.rt[3]>.5f);
                    U exp=p[i][3]>>16;bool traced=c.mode[3]&&(surface||(opaque&&c.rt[3]>.5f));
                    Require(exp==U(count && (!v || !traced)),"wrong specular-occlusion evaluations");
                    expTests[v]+=exp;
                    Require(!std::memcmp(p[i].data(),saved[i].data(),12),"ambient radiance changed");
                    for(U k=0;k<2;++k){U expected=opaque&&c.flags[3]>0&&(k==0?c.hdr[2]>.5f:c.rt[0]>.5f&&c.rt[1]>.5f);
                        U n=(p[i][3]>>(k*8))&255u;Require(n==U(count&&expected&&(!v||!bypass)),"sampled AO unexpectedly");
                        if(count){reads[k][v]+=n;if(v&&expected)(bypass?skipped:unchanged)[k]++;}}
                }
            }samples+=N;++cases;
        }
    }
    Require(skipped[0]&&skipped[1]&&unchanged[0]&&unchanged[1],"missing branch coverage");
    std::printf("PASS %u modes, %llu ambient pixels bits equal. SSAO %llu -> %llu, RT AO %llu -> %llu; retained %llu/%llu and elided %llu/%llu.\n",cases,
        (unsigned long long)samples,(unsigned long long)reads[0][0],(unsigned long long)reads[0][1],(unsigned long long)reads[1][0],(unsigned long long)reads[1][1],
        (unsigned long long)unchanged[0],(unsigned long long)unchanged[1],(unsigned long long)skipped[0],(unsigned long long)skipped[1]);
    std::printf("specular-occlusion evaluations %llu -> %llu.\n",(unsigned long long)expTests[0],(unsigned long long)expTests[1]);
    vkDestroySampler(h.device,samp,nullptr);
}catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}}
