// Production POM secondary march with a real sampled height texture and procedural brick field.
// Read counts include point height/noise evaluations only, not primary POM or frame time.
#include <chrono>
#include <cstdlib>
#include "harness.inc"
using U = uint32_t;
using U4 = std::array<U,4>;
using F4 = std::array<float,4>;
#include "image.inc"

int main() {
    try {
        constexpr U n=64*128;
        Harness h; h.Init(); Buffer config,output; Input height;
        h.Alloc(config,16);h.Bind(0,config);h.Alloc(output,16*n);h.Bind(3,output);
        height.Init(h,1,128,128,false,[](U x,U y){
            float f=float(((x/3)^((y*5)+(x/7)))%43)/42.f;
            return F4{f,0,0,1};
        });
        VkSampler sampler{};
        auto si=Struct<VkSamplerCreateInfo>(VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO);
        si.magFilter=si.minFilter=VK_FILTER_LINEAR;si.addressModeU=si.addressModeV=si.addressModeW=VK_SAMPLER_ADDRESS_MODE_REPEAT;
        CALL(vkCreateSampler(h.device,&si,nullptr,&sampler));
        VkDescriptorImageInfo sample{sampler,VK_NULL_HANDLE,VK_IMAGE_LAYOUT_UNDEFINED};
        auto set=Struct<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
        set.dstSet=h.descriptorSet;set.dstBinding=2;set.descriptorCount=1;set.descriptorType=VK_DESCRIPTOR_TYPE_SAMPLER;set.pImageInfo=&sample;
        vkUpdateDescriptorSets(h.device,1,&set,0,nullptr);
        const auto old=h.Compile("before.spv","main"), after=h.Compile("after.spv","main");
        U cases=0; uint64_t reads[2][2]{},mixedBefore=0,mixedAfter=0,occluded=0;
        std::vector<U4> reference(n);
        for(U lamps=0;lamps<3;++lamps)for(U materials=0;materials<4;++materials)for(U alpha=0;alpha<3;++alpha)for(U force=0;force<2;++force) {
            *config.As<U4>()={lamps,materials,alpha,force};
            h.Dispatch({{old,n/64}});std::copy_n(output.As<U4>(),n,reference.begin());
            h.Dispatch({{after,n/64}});
            for(U i=0;i<n;++i) {
                const U4& a=reference[i];const U4& b=output.As<U4>()[i];
                Require(a[0]==b[0] && a[1]==b[1],"coverage or shadow visibility changed");
                Require(a[2]>=b[2] && a[3]>=b[3],"height/noise evaluations increased");
                if(lamps==1 && materials==2 && alpha==0) Require(a[2]==b[2] && a[3]==b[3],"fully lit POM cost changed");
                if(!lamps || alpha==1 || (materials==1 && force==1)) Require((b[2]|b[3])==0,"undemanded march");
                for(U j=0;j<2;++j) {reads[0][j]+=a[j+2];reads[1][j]+=b[j+2];}
                if(lamps==2 && materials==0 && alpha==2 && !force) { mixedBefore+=a[2]+a[3];mixedAfter+=b[2]+b[3]; }
                if(b[0]!=0 && b[1]!=0x3f800000u) ++occluded;
            }
            ++cases;
        }
        Require(occluded>0 && mixedAfter && mixedAfter<mixedBefore,"occluded or mixed samples missing");
        std::printf("%u fixtures / %llu samples: identical coverage & visibility; %llu darkened active samples. Height texture %llu -> %llu, noise %llu -> %llu; mixed %llu -> %llu.\n",cases,
            (unsigned long long)n*cases,(unsigned long long)occluded,(unsigned long long)reads[0][0],(unsigned long long)reads[1][0],(unsigned long long)reads[0][1],(unsigned long long)reads[1][1],(unsigned long long)mixedBefore,(unsigned long long)mixedAfter);
        if (std::getenv("FORWARD_POM_BENCH")) {
            // Isolated dynamic-POM compute probe: CPU software Vulkan, not engine-frame or RTX timings.
            const std::array<U4,4> scenes={U4{2,0,2,0}, U4{1,2,0,1}, U4{1,1,0,1}, U4{0,2,0,0}};
            const char* labels[]={"mixed","lit","unlit","no-CB"};
            for(U scene=0;scene<scenes.size();++scene) {
                *config.As<U4>()=scenes[scene];
                std::array<std::vector<double>,2> times;
                for(U trial=0;trial<28;++trial) for(U j=0;j<2;++j) {
                    const U which=j^(trial&1u);
                    auto t0=std::chrono::steady_clock::now();
                    h.Dispatch({{which?after:old,n/64}});
                    auto t1=std::chrono::steady_clock::now();
                    if(trial>=5) times[which].push_back(std::chrono::duration<double,std::micro>(t1-t0).count());
                }
                for(auto& v:times) std::sort(v.begin(),v.end());
                std::printf("secondary march only %-5s: %.1f -> %.1f us (software fenced median)\n",labels[scene],times[0][11],times[1][11]);
            }
        }
        vkDestroySampler(h.device,sampler,nullptr);
    } catch(const std::exception&e) { std::fprintf(stderr,"%s\n",e.what());return 1; }
}
