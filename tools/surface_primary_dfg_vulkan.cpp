// Fragment test for the real direct surface preparation/IBL multipliers, not a renderer benchmark.
#include "harness.inc"
using U=uint32_t;using U4=std::array<U,4>;using F4=std::array<float,4>;
#include "image.inc"
int main(){try{
    constexpr U N=8192;Harness h;h.Init();Buffer cb,result;Input lut;
    h.Alloc(cb,16);h.Bind(0,cb);h.Alloc(result,N*16);h.Bind(3,result);
    lut.Init(h,1,64,64,false,[](U x,U y){return F4{.4f+.6f*float((9*x+3*y)%67u)/66.f,.2f*float((3*x+7*y)%53u)/52.f,0,1};});
    auto si=Struct<VkSamplerCreateInfo>(VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO);si.magFilter=si.minFilter=VK_FILTER_LINEAR;
    si.addressModeU=si.addressModeV=si.addressModeW=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    VkSampler sampler{};CALL(vkCreateSampler(h.device,&si,nullptr,&sampler));VkDescriptorImageInfo desc{sampler,VK_NULL_HANDLE,VK_IMAGE_LAYOUT_UNDEFINED};
    auto w=Struct<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);w.dstSet=h.descriptorSet;w.dstBinding=2;w.descriptorCount=1;w.descriptorType=VK_DESCRIPTOR_TYPE_SAMPLER;w.pImageInfo=&desc;vkUpdateDescriptorSets(h.device,1,&w,0,nullptr);
    U cases=0;uint64_t reads[2][2]{};std::vector<U4> ref(N);
    for(U lutMode=0;lutMode<2;++lutMode){VkPipeline p[2][2];
        for(U count=0;count<2;++count)for(U reuse=0;reuse<2;++reuse)
            p[count][reuse]=h.Compile((std::to_string(lutMode)+std::to_string(count)+std::to_string(reuse)+".spv").c_str(),"Check");
        for(U fixture=0;fixture<256;++fixture){U energy=fixture&1u;*cb.As<U4>()={energy,fixture%9u,(fixture/2u)%32u,0u};
            for(U count=0;count<2;++count)for(U reuse=0;reuse<2;++reuse){h.Dispatch({{p[count][reuse],N/64}});auto vals=result.As<U4>();
                if(!count&&!reuse)std::copy_n(vals,N,ref.begin());
                for(U i=0;i<N;++i){if(std::memcmp(ref[i].data(),vals[i].data(),12)){std::fprintf(stderr,"environment changed at L%u f%u c%u r%u i%u: %08x %08x %08x / %08x %08x %08x\n",lutMode,fixture,count,reuse,i,ref[i][0],ref[i][1],ref[i][2],vals[i][0],vals[i][1],vals[i][2]);return 1;}
                    Require(vals[i][3]==(count&&energy?(reuse?1u:2u):0u),"unexpected DFG request");if(count)reads[lutMode][reuse]+=vals[i][3];}
            }++cases;
        }
    }
    std::printf("%u modes / %llu RGB pixels bit-identical; analytic DFG %llu -> %llu, sampled LUT %llu -> %llu.\n",cases,(unsigned long long)cases*N,(unsigned long long)reads[0][0],(unsigned long long)reads[0][1],(unsigned long long)reads[1][0],(unsigned long long)reads[1][1]);vkDestroySampler(h.device,sampler,nullptr);
}catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}}
