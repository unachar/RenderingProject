// CPU Vulkan only; run via test_lens_upsample_tile.py. The sampled images use
// real 2D texel loads. FP32 readback catches differences hidden by FP16 storage.
#include "harness.inc"
#include <chrono>
#include <cstdlib>

using U = uint32_t;
using F4 = std::array<float,4>;
using U4 = std::array<U,4>;
using U2 = std::array<U,2>;
struct Params {
    F4 matrix[4], camera, exp, local;
    U4 extent, features;
    F4 motion, dof;
    U4 half;
};
static_assert(sizeof(Params) == 192);

struct Input {
    VkDevice dev{}; VkImage img{}; VkImageView view{}; VkDeviceMemory mem{};
    ~Input(){ if(view)vkDestroyImageView(dev,view,nullptr); if(img)vkDestroyImage(dev,img,nullptr);
              if(mem)vkFreeMemory(dev,mem,nullptr); }
    template<class F> void Init(Harness& h,U binding,U w,U ht,bool single,F sample) {
        dev=h.device;
        VkFormat fmt=single ? VK_FORMAT_R32_SFLOAT : VK_FORMAT_R32G32B32A32_SFLOAT;
        VkFormatProperties prop{};vkGetPhysicalDeviceFormatProperties(h.physical,fmt,&prop);
        Require((prop.linearTilingFeatures&VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)!=0,"linear sampled image required");
        auto ci=Struct<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
        ci.imageType=VK_IMAGE_TYPE_2D;ci.format=fmt;ci.extent={w,ht,1};ci.mipLevels=1;ci.arrayLayers=1;
        ci.samples=VK_SAMPLE_COUNT_1_BIT;ci.tiling=VK_IMAGE_TILING_LINEAR;ci.usage=VK_IMAGE_USAGE_SAMPLED_BIT;
        ci.initialLayout=VK_IMAGE_LAYOUT_PREINITIALIZED;CALL(vkCreateImage(dev,&ci,nullptr,&img));
        VkMemoryRequirements req{};vkGetImageMemoryRequirements(dev,img,&req);
        auto ai=Struct<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
        ai.allocationSize=req.size; const auto flags=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        while(ai.memoryTypeIndex<h.memory.memoryTypeCount &&
              (!(req.memoryTypeBits&(1u<<ai.memoryTypeIndex)) || (h.memory.memoryTypes[ai.memoryTypeIndex].propertyFlags&flags)!=flags))
            ++ai.memoryTypeIndex;
        Require(ai.memoryTypeIndex<h.memory.memoryTypeCount,"host-visible sampled image");
        CALL(vkAllocateMemory(dev,&ai,nullptr,&mem));CALL(vkBindImageMemory(dev,img,mem,0));
        VkImageSubresource sub{VK_IMAGE_ASPECT_COLOR_BIT,0,0};
        VkSubresourceLayout layout{};vkGetImageSubresourceLayout(dev,img,&sub,&layout);
        void* data=nullptr;CALL(vkMapMemory(dev,mem,0,VK_WHOLE_SIZE,0,&data));
        const size_t bpp=single?4:16;
        for(U y=0;y<ht;++y)for(U x=0;x<w;++x) {
            auto v=sample(x,y);std::memcpy(static_cast<char*>(data)+layout.offset+y*layout.rowPitch+x*bpp,v.data(),bpp);
        }
        vkUnmapMemory(dev,mem);
        auto vi=Struct<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
        vi.image=img;vi.viewType=VK_IMAGE_VIEW_TYPE_2D;vi.format=fmt;vi.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
        CALL(vkCreateImageView(dev,&vi,nullptr,&view));
        CALL(vkResetCommandBuffer(h.command,0));
        auto bi=Struct<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
        CALL(vkBeginCommandBuffer(h.command,&bi));
        auto bar=Struct<VkImageMemoryBarrier>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER);
        bar.oldLayout=VK_IMAGE_LAYOUT_PREINITIALIZED;bar.newLayout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        bar.srcAccessMask=VK_ACCESS_HOST_WRITE_BIT;bar.dstAccessMask=VK_ACCESS_SHADER_READ_BIT;
        bar.srcQueueFamilyIndex=bar.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;bar.image=img;bar.subresourceRange=vi.subresourceRange;
        vkCmdPipelineBarrier(h.command,VK_PIPELINE_STAGE_HOST_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,0,nullptr,0,nullptr,1,&bar);
        CALL(vkEndCommandBuffer(h.command));
        auto submit=Struct<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);submit.commandBufferCount=1;submit.pCommandBuffers=&h.command;
        CALL(vkQueueSubmit(h.queue,1,&submit,VK_NULL_HANDLE));CALL(vkQueueWaitIdle(h.queue));
        VkDescriptorImageInfo info{VK_NULL_HANDLE,view,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        auto update=Struct<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
        update.dstSet=h.descriptorSet; update.dstBinding=binding;update.descriptorCount=1;
        update.descriptorType=VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;update.pImageInfo=&info;
        vkUpdateDescriptorSets(dev,1,&update,0,nullptr);
    }
};

int main() {
  try {
    Harness h;h.Init();
    const char* bench=std::getenv("LENS_BENCHMARK");
    const bool timing=bench && std::string(bench)=="1";
    const U W=timing?1920:127,H=timing?1080:65,N=W*H,G=((W+7)/8*8)*((H+7)/8*8),guard=16;
    Buffer params,exposure,output,counts; Input inputs[5];
    h.Alloc(params,sizeof(Params));h.Bind(0,params);
    h.Alloc(exposure,4*(4+((W+31)/32)*((H+31)/32)));h.Bind(6,exposure);
    for(U k=0;k<exposure.size/4;++k)exposure.As<float>()[k]=k==0?.83f:float(int(k%11)-6)*.75f;
    h.Alloc(output,(N+guard)*16);h.Bind(7,output);h.Alloc(counts,(G+guard)*8);h.Bind(8,counts);
    for(U i=0;i<5;++i) {
        inputs[i].Init(h,i+1,i>=3?(W+1)/2:W,i>=3?(H+1)/2:H,i==0,[=](U x,U y){
            U k=(1+x+W*y+103*(i+1))*2654435761u;
            if(i==0) {
                float d=x%23==0?.999f:(y%19==0?0.f:(x%13<6?.07f:.003f)+1e-5f*(x%13));
                return F4{d,0,0,0};
            }
            if(i==1) return F4{0,0,(x%9<3?0.f:float(int(k%29)-14)*.001f),y%6<3?0.f:.007f};
            return F4{float(int(k%59)-10)*.25f,k%53==0?1000.f:float((k>>5)%33)*.1f,
                      float((k>>11)%89)*.125f,float((k>>17)%27)/26.f};
        });
    }
    const VkPipeline pipe[2][2]={{h.Compile("old.spv","UpsampleLens"),h.Compile("old-counts.spv","Count")},
                                 {h.Compile("tile.spv","UpsampleLens"),h.Compile("tile-counts.spv","Count")}};
    uint64_t cases=0,words=0,total[2]{};
    for(const U2 dim : {U2{1,1},U2{1,17},U2{2,1},U2{7,7},U2{8,8},U2{9,9},U2{16,17},U2{22,23},
                       U2{57,32},U2{127,65},U2{64,63}}) {
      U w=dim[0],ht=dim[1],n=w*ht,gx=(w+7)/8,gy=(ht+7)/8,nThreads=gx*gy*64;
      for(U dof=0;dof<2;++dof)for(U motion=0;motion<2;++motion)for(U exp=0;exp<3;++exp)for(U proj=0;proj<2;++proj) {
        Params p{};
        p.matrix[0]={1.1f,0,0,.05f};p.matrix[1]={0,.85f,0,-.03f};
        p.matrix[2]={0,0,-8,.5f};p.matrix[3]={0,0,proj?.85f:0.f,1.f};
        p.camera={.01f,-.12f,0,0};p.exp={-12,18,0,0};p.local={float((w+31)/32),float((ht+31)/32),exp==2?.85f:0.f,0};
        p.extent={w,ht,0,0};p.features={0,U(exp!=0),motion,0};p.motion={.8f,12,8,0};p.dof={1,.2f,8,.75f};p.half={(w+1)/2,(ht+1)/2,dof,0};
        *params.As<Params>()=p;std::vector<U4> expected;
        uint64_t staged=0;
        for(U y=0;y<gy;++y)for(U x=0;x<gx;++x) {
            int left=std::max(0,int(4*x)-1),right=std::min(int(p.half[0])-1,int(4*x)+4);
            int top=std::max(0,int(4*y)-1),bottom=std::min(int(p.half[1])-1,int(4*y)+4);
            staged+=uint64_t(right-left+1)*(bottom-top+1);
        }
        for(U v=0;v<2;++v)for(U c=0;c<2;++c){
            auto* rgba=output.As<U4>();auto* ct=counts.As<U2>();
            std::memset(rgba,0xcd,(n+guard)*16);std::memset(ct,0xcd,(nThreads+guard)*8);
            h.Dispatch({{pipe[v][c],gx}},gy);
            if(!v&&!c) {
                const auto* pixels=output.As<F4>();
                for(U k=0;k<n;++k)Require(std::isfinite(pixels[k][0]) && pixels[k][3]>=-1.e-5f
                                        && pixels[k][3]<=1.00001f,"unwritten/invalid reference pixel");
                expected.assign(rgba,rgba+n);
            }
            else Require(std::equal(expected.begin(),expected.end(),rgba),"RGBA changed");
            for(U k=n;k<n+guard;++k) Require(rgba[k]==U4{0xcdcdcdcdu,0xcdcdcdcdu,0xcdcdcdcdu,0xcdcdcdcdu},"output overrun");
            if(c) {
                uint64_t read=0;
                for(U k=0;k<nThreads;++k){Require(ct[k][0]==ct[k][1],"guide/color demand differs");read+=ct[k][0];}
                for(U k=nThreads;k<nThreads+guard;++k) Require(ct[k]==U2{0xcdcdcdcdu,0xcdcdcdcdu},"counter overrun");
                Require(read==(v?staged:4ull*n),"tap load count");total[v]+=read;
            }
        }
        ++cases;words+=4ull*n;
      }
    }
    std::printf("%llu cases, %llu RGBA words matched; guide and half-color texel loads each %llu -> %llu.\n",
        (unsigned long long)cases,(unsigned long long)words,(unsigned long long)total[0],(unsigned long long)total[1]);
    if(!timing) return 0;
    for(const U2 dim : {U2{513,259},U2{W,H}}) {
    const U w=dim[0],ht=dim[1]; auto* p=params.As<Params>();p->extent={w,ht,0,0};p->half={(w+1)/2,(ht+1)/2,1,0};p->local={float((w+31)/32),float((ht+31)/32),.85f,0};
    const U gx=(w+7)/8,gy=(ht+7)/8;
    for(U dof:{0u,1u}) {
        p->half[2]=dof;std::vector<double> times[2];
        for(U iter=0;iter<54;++iter)for(U j=0;j<2;++j){
            const U v=(iter+j)%2;
            auto start=std::chrono::steady_clock::now();h.Dispatch({{pipe[v][0],gx}},gy);
            auto stop=std::chrono::steady_clock::now();
            if(iter>=4)times[v].push_back(std::chrono::duration<double,std::micro>(stop-start).count());
        }
        std::vector<double> ratio; unsigned wins=0;
        for(size_t i=0;i<times[0].size();++i){ratio.push_back(times[1][i]/times[0][i]);wins+=ratio.back()<1.;}
        std::sort(ratio.begin(),ratio.end());
        for(auto& t:times)std::sort(t.begin(),t.end());
        std::printf("%ux%u dof=%u, llvmpipe timed submit+wait median: %.1f -> %.1f us, paired ratio %.3f, %u/50 faster (not native GPU).\n",
                    w,ht,dof,times[0][25],times[1][25],ratio[25],wins);
    }
    }
  } catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}
