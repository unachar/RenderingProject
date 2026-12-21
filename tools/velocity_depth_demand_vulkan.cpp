#include "harness.inc"
#include <bit>
#include <random>
using U=uint32_t;
using UINT=uint32_t;
using F4=std::array<float,4>;
#include "input.inc"
#include "host.inc"

int main(){
  try {
    Harness h;h.Init();
    auto desc=Struct<VkSamplerCreateInfo>(VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO);
    desc.minFilter=desc.magFilter=VK_FILTER_NEAREST;
    desc.mipmapMode=VK_SAMPLER_MIPMAP_MODE_NEAREST;
    desc.addressModeU=desc.addressModeV=desc.addressModeW=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    VkSampler sampler{}; CALL(vkCreateSampler(h.device,&desc,nullptr,&sampler));
    VkDescriptorImageInfo sinfo{};sinfo.sampler=sampler;
    auto write=Struct<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
    write.dstSet=h.descriptorSet;write.dstBinding=2;write.descriptorCount=1;write.descriptorType=VK_DESCRIPTOR_TYPE_SAMPLER;
    write.pImageInfo=&sinfo;vkUpdateDescriptorSets(h.device,1,&write,0,nullptr);
    constexpr U w=127,height=67,n=w*height;
    Input depth;depth.Init(h,1,w,height,true,[](U x,U y){
        U k=(1u+x+y*719u)*2654435761u;
        float d=(x%7==0)?0.f:(y%5==0?1.f:float(k%65536)/65535.f);
        if(y%11==0 && x%3==0)d=std::numeric_limits<float>::min(); // far geometry
        return F4{d,0,0,0};
    });
    Buffer cb,r,c;h.Alloc(cb,80);h.Bind(0,cb);h.Alloc(r,n*16);h.Bind(3,r);h.Alloc(c,n*4);h.Bind(4,c);
    auto old=h.Compile("before.spv","Test"), now=h.Compile("after.spv","Test");
    uint64_t reads[2]{},words=0,skip=0; std::mt19937 random(45673);
    for(U i=0;i<192;++i){
        float p[20]{};p[0]=p[5]=p[10]=p[15]=1.f;
        const U family=i%12;
        // column-major mantissas, including rotation, projection jitter, orthographic
        // and perspective reprojections. Translation adds dependencies in XY and/or W.
        auto rnd=[&]{return float(int(random()%2001u)-1000)*.001f;};
        if(family!=0){
            p[0]=1.f+.2f*rnd();p[1]=.35f*rnd();p[4]=-.35f*rnd();p[5]=1.f+.2f*rnd();
            p[3]=.02f*rnd();p[7]=.02f*rnd();
            if(family!=1){p[12]=rnd();p[13]=rnd();}
        }
        switch(family){
        case 2:p[2]=-0.f;p[6]=-0.f;p[14]=-0.f;break;
        case 3:p[15]=0.f;break;
        case 4:p[15]=1e-5f;p[12]=p[13]=0.f;break;
        case 5:p[2]=rnd()+2.f;break; case 6:p[6]=-.21f;break;case 7:p[14]=-1.37f;break;
        case 8:p[6]=1e-20f;break;
        case 9:p[14]=std::bit_cast<float>(uint32_t(1));break;
        case 10:p[2]=.25f;p[6]=-.84f;p[14]=.11f;break;
        case 11:p[8]=std::numeric_limits<float>::infinity();break; // irrelevant clip Z: safe fallback
        default:break;
        }
        const bool independent=IsVelocityDepthIndependent(p);Require(independent==(family<=4),"invalid classifier");
        p[18]=independent?1.f:0.f;skip+=independent;std::memcpy(cb.data,p,sizeof(p));
        std::vector<uint32_t> reference;
        for(U v=0;v<2;++v){
            h.Dispatch({{v?now:old,(n+63)/64}});
            auto* rgba=r.As<uint32_t>();auto* counts=c.As<U>();
            if(!v)reference.assign(rgba,rgba+4*n);
            else Require(std::equal(reference.begin(),reference.end(),rgba),"velocity RGBA words changed");
            for(U k=0;k<n;++k){Require(counts[k]==U(!v||!independent),"sample request mismatch");reads[v]+=counts[k];}
        }
        words+=4ull*n;
    }
    // Weakly nonzero, signed zero, Inf and NaN must be classified by their actual bits
    // even when machine floating-point comparisons flush denormals or ignore NaNs.
    for(U word:{0u,0x80000000u,1u,0x80000001u,0x7f800000u,0xff800000u,0x7fc00002u}){
        for(U col=0;col<16;++col){
            float p[20]{};p[col]=std::bit_cast<float>(word);
            const bool valid=(word&0x7fffffffu)<0x7f800000u;
            const bool zero=(word&0x7fffffffu)==0;
            Require(IsVelocityDepthIndependent(p)==(valid&&(zero||(col!=2&&col!=6&&col!=14))),"exception classification");
        }
    }
    vkDestroySampler(h.device,sampler,nullptr);
    std::printf("192 reprojections (%llu depth-independent), %llu FP32 velocity words identical, %llu -> %llu depth samples; 112 special-value classifier checks.\n",
      (unsigned long long)skip,(unsigned long long)words,(unsigned long long)reads[0],(unsigned long long)reads[1]);
  }catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}
