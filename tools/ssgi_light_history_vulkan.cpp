// Real transfer copy and compute passes on sampled/storage images. Shared-layout
// reference tracks the old CaptureHistory + deinterleave path, including padding.
#include "harness.inc"
#include <chrono>
#include <cstdlib>
using U=uint32_t;
struct Image {
    Harness& h; VkImage im{};VkImageView view{};VkDeviceMemory mem{};
    U w,ht,layers,bpp;
    Image(Harness& h_,U w_,U ht_,U layers_,VkFormat fmt):h(h_),w(w_),ht(ht_),layers(layers_),
            bpp(fmt==VK_FORMAT_R16G16B16A16_SFLOAT?8u:4u) {
        auto ci=Struct<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
        ci.imageType=VK_IMAGE_TYPE_2D;ci.format=fmt;ci.extent={w,ht,1};ci.mipLevels=1;ci.arrayLayers=layers;
        ci.samples=VK_SAMPLE_COUNT_1_BIT;ci.tiling=VK_IMAGE_TILING_OPTIMAL;
        ci.usage=VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_STORAGE_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        CALL(vkCreateImage(h.device,&ci,nullptr,&im));VkMemoryRequirements r{};vkGetImageMemoryRequirements(h.device,im,&r);
        auto ai=Struct<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);ai.allocationSize=r.size;
        while(ai.memoryTypeIndex<h.memory.memoryTypeCount&&!(r.memoryTypeBits&(1u<<ai.memoryTypeIndex)))++ai.memoryTypeIndex;
        CALL(vkAllocateMemory(h.device,&ai,nullptr,&mem));CALL(vkBindImageMemory(h.device,im,mem,0));
        auto vi=Struct<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);vi.viewType=layers>1?VK_IMAGE_VIEW_TYPE_2D_ARRAY:VK_IMAGE_VIEW_TYPE_2D;
        vi.image=im;vi.format=fmt;vi.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,layers};CALL(vkCreateImageView(h.device,&vi,nullptr,&view));
    }
    ~Image(){vkDestroyImageView(h.device,view,nullptr);vkDestroyImage(h.device,im,nullptr);vkFreeMemory(h.device,mem,nullptr);}
    U Bytes()const{return w*ht*layers*bpp;}
    VkBufferImageCopy Region()const{VkBufferImageCopy r{};r.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,layers};r.imageExtent={w,ht,1};return r;}
    void Prepare(VkCommandBuffer cmd)const{
        auto b=Struct<VkImageMemoryBarrier>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER);b.image=im;b.oldLayout=VK_IMAGE_LAYOUT_UNDEFINED;
        b.newLayout=VK_IMAGE_LAYOUT_GENERAL;b.srcQueueFamilyIndex=b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        b.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,layers};b.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT|VK_ACCESS_SHADER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,0,nullptr,0,nullptr,1,&b);
    }
    void Bind(VkDescriptorSet set,U slot)const {
        VkDescriptorImageInfo info{VK_NULL_HANDLE,view,VK_IMAGE_LAYOUT_GENERAL};auto write=Struct<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
        write.dstSet=set;write.dstBinding=slot;write.descriptorCount=1;write.descriptorType=h.Kind(slot);write.pImageInfo=&info;
        vkUpdateDescriptorSets(h.device,1,&write,0,nullptr);
    }
    void Clear(VkCommandBuffer cmd,float v)const{
        VkClearColorValue c{{v,v,v,v}};VkImageSubresourceRange r{VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,layers};
        vkCmdClearColorImage(cmd,im,VK_IMAGE_LAYOUT_GENERAL,&c,1,&r);
    }
};

template<class F> static void Submit(Harness& h,F f){
    CALL(vkResetCommandBuffer(h.command,0));auto bi=Struct<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
    CALL(vkBeginCommandBuffer(h.command,&bi));f(h.command);CALL(vkEndCommandBuffer(h.command));
    auto si=Struct<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);si.commandBufferCount=1;si.pCommandBuffers=&h.command;
    CALL(vkQueueSubmit(h.queue,1,&si,VK_NULL_HANDLE));CALL(vkQueueWaitIdle(h.queue));
}
static void Sync(VkCommandBuffer cmd){
    auto b=Struct<VkMemoryBarrier>(VK_STRUCTURE_TYPE_MEMORY_BARRIER);
    b.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT|VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_HOST_WRITE_BIT;
    b.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT|VK_ACCESS_TRANSFER_WRITE_BIT|VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT|VK_PIPELINE_STAGE_HOST_BIT,
           VK_PIPELINE_STAGE_ALL_COMMANDS_BIT|VK_PIPELINE_STAGE_HOST_BIT,0,1,&b,0,nullptr,0,nullptr);
}
struct Params {float m[16];U extent[4];float effects[4];U flags[4];};
struct Audit{uint64_t bytes{},cases{},copyBytes{};};
struct Kernels{VkPipeline old,full,geom,cap;};
static void Run(Harness& h,const std::array<VkDescriptorSet,3>& sets,Kernels p,U w,U ht,VkFormat fmt,bool bench,Audit& a){
    const U dw=(w+3)/4,dh=(ht+3)/4,gx=(dw+7)/8,gy=(dh+7)/8;auto normal=VK_FORMAT_R16G16B16A16_SFLOAT;
    Image z(h,w,ht,1,VK_FORMAT_R32_SFLOAT),n(h,w,ht,1,normal),scene(h,w,ht,1,fmt),history(h,w,ht,1,fmt);
    Image oz(h,dw,dh,16,VK_FORMAT_R32_SFLOAT),nz(h,dw,dh,16,VK_FORMAT_R32_SFLOAT);
    Image on(h,dw,dh,16,normal),nn(h,dw,dh,16,normal),ol(h,dw,dh,16,fmt),nl(h,dw,dh,16,fmt);
    const U combined=oz.Bytes()+on.Bytes()+ol.Bytes();
    Buffer upload,read,cb;h.Alloc(cb,sizeof(Params));h.Alloc(upload,n.Bytes());h.Alloc(read,2ull*combined);
    auto size=sets.size();for(U i=0;i<size;++i){h.descriptorSet=sets[i];h.Bind(0,cb);z.Bind(sets[i],1);n.Bind(sets[i],2);history.Bind(sets[i],3);
        (i?nz:oz).Bind(sets[i],4);(i?nn:on).Bind(sets[i],5);(i?nl:ol).Bind(sets[i],6);}
    scene.Bind(sets[2],1);
    const auto dispatch=[&](VkCommandBuffer cmd,U set,VkPipeline pipe){
        vkCmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,h.pipelineLayout,0,1,&sets[set],0,nullptr);
        vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,pipe);vkCmdDispatch(cmd,gx,gy,16);};
    const auto copy=[&](VkCommandBuffer cmd){VkImageCopy r{};r.srcSubresource=r.dstSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};r.extent={w,ht,1};
          vkCmdCopyImage(cmd,scene.im,VK_IMAGE_LAYOUT_GENERAL,history.im,VK_IMAGE_LAYOUT_GENERAL,1,&r);};
    Submit(h,[&](auto cmd){for(const auto image:{&z,&n,&scene,&history,&oz,&nz,&on,&nn,&ol,&nl})image->Prepare(cmd);
        Sync(cmd);for(const auto image:{&z,&n,&scene,&history,&oz,&nz,&on,&nn,&ol,&nl})image->Clear(cmd,.62f);
        Sync(cmd);});
    bool valid=false;
    for(U frame=0;frame<12;++frame){
        Params& constants=*cb.As<Params>();constants={};constants.extent[0]=w;constants.extent[1]=ht;constants.extent[2]=dw;constants.extent[3]=dh;
        constants.effects[3]=valid?1.f:0.f;
        for(U i=0;i<n.Bytes()/2;++i){
            U seed=((i+frame*4321+781u)*2654435761u);U v=(seed^(seed>>17));
            upload.As<uint16_t>()[i]=uint16_t(v%0x7c00u)|uint16_t((v>>16)&0x8000u); // all finite FP16, including signed zeros/subnormals
        }
        Submit(h,[&](auto cmd){
            auto r=scene.Region();vkCmdCopyBufferToImage(cmd,upload.handle,scene.im,VK_IMAGE_LAYOUT_GENERAL,1,&r);
            r=n.Region();vkCmdCopyBufferToImage(cmd,upload.handle,n.im,VK_IMAGE_LAYOUT_GENERAL,1,&r);
            z.Clear(cmd,float(frame)/12.f);Sync(cmd);
            // Previous-frame lighting must remain visible while geometry changes
            // (including first-frame reset and off/on invalidation).
            dispatch(cmd,0,p.old);dispatch(cmd,1,valid?p.geom:p.full);Sync(cmd);
            U off=0;for(const auto image:{&oz,&on,&ol,&nz,&nn,&nl}){auto reg=image->Region();reg.bufferOffset=off;
                vkCmdCopyImageToBuffer(cmd,image->im,VK_IMAGE_LAYOUT_GENERAL,read.handle,1,&reg);off+=image->Bytes();}
            Sync(cmd);
            if(frame%4u!=1){copy(cmd);dispatch(cmd,2,p.cap);Sync(cmd);}
            // Real engine overwrites Scene after capture (bloom, temporal reconstruction, etc.).
            scene.Clear(cmd,-.173f);Sync(cmd);
        });
        auto* bytes=read.As<uint8_t>();Require(!std::memcmp(bytes,bytes+combined,combined),"geometry/light array mismatch");
        if(!valid)for(U i=combined-ol.Bytes();i<combined;++i)Require(bytes[i]==0,"stale history after invalidation");
        if(valid){bool nonBlack=false;for(U i=combined-ol.Bytes();i<combined;++i)nonBlack|=bytes[i]!=0;Require(nonBlack,"valid history all black");}
        ++a.cases;a.bytes+=combined;valid=frame%4u!=1;if(valid)a.copyBytes+=2ull*scene.Bytes();
    }
    if(bench){
        cb.As<Params>()->effects[3]=1;
        std::array<std::vector<double>,2> times;
        for(U i=0;i<40;++i){U v=std::array<U,4>{0,1,1,0}[i%4];auto t=std::chrono::steady_clock::now();
          Submit(h,[&](auto cmd){for(U j=0;j<3;++j){if(v){dispatch(cmd,2,p.cap);Sync(cmd);dispatch(cmd,1,p.geom);}
                 else {copy(cmd);Sync(cmd);dispatch(cmd,0,p.old);}Sync(cmd);}});
          double us=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-t).count()/3;
          if(i>=8)times[v].push_back(us);}
        for(auto& x:times)std::sort(x.begin(),x.end());
        double old=times[0][times[0].size()/2],now=times[1][times[1].size()/2];
        std::printf("%ux%u %uB/px software copy+deinterleave vs capture+geometry: %.1f -> %.1f us (%.3fx)\n",w,ht,scene.bpp,old,now,now/old);
    }
}
int main(){try{Harness h;h.Init();std::array<VkDescriptorSet,3> sets{h.descriptorSet};for(U i=1;i<3;++i){
    auto da=Struct<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);da.descriptorPool=h.descriptorPool;da.descriptorSetCount=1;
    da.pSetLayouts=&h.layout;CALL(vkAllocateDescriptorSets(h.device,&da,&sets[i]));}
    Audit a;for(U fmt=0;fmt<2;++fmt){std::string suffix=fmt?"-rgba16f.spv":"-rgba8.spv";auto get=[&](const char* t){return h.Compile((t+suffix).c_str(),"main");};
        Kernels p{get("reference"),get("full"),get("geometry"),get("capture")};
        for(auto wh:{std::array<U,2>{1,1},{1,33},{17,1},{7,16},{8,7},{9,15},{31,32},{32,31},{33,33},{90,57},{127,65},{319,181}})
            Run(h,sets,p,wh[0],wh[1],fmt?VK_FORMAT_R16G16B16A16_SFLOAT:VK_FORMAT_R8G8B8A8_UNORM,false,a);
        if(std::getenv("SSGI_HISTORY_BENCH"))Run(h,sets,p,1920,1080,fmt?VK_FORMAT_R16G16B16A16_SFLOAT:VK_FORMAT_R8G8B8A8_UNORM,true,a);
    }
    std::printf("%llu frame cases, %llu geometry/history bytes identical including padding and dirty history; %llu logical full-resolution copy bytes eliminated.\n",
        (unsigned long long)a.cases,(unsigned long long)a.bytes,(unsigned long long)a.copyBytes);
}catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}}
