// CPU-ICD test for the exact production shader pair versus its per-tile fallback.
#include "harness.inc"

using U = uint32_t;
using Pixel = std::array<float,4>;
struct Image {
    VkDevice dev{}; VkImage image{}; VkImageView view{}; VkDeviceMemory mem{};
    U width{}, height{}, components{}; VkSubresourceLayout row{}; char* mapped{};
    ~Image() {
        if (mapped) vkUnmapMemory(dev,mem);
        if (view) vkDestroyImageView(dev,view,nullptr);
        if (image) vkDestroyImage(dev,image,nullptr);
        if (mem) vkFreeMemory(dev,mem,nullptr);
    }
    void Init(Harness& h,U w,U ht,bool depth,bool storage) {
        dev=h.device; width=w; height=ht; components=depth?1:4;
        auto ci=Struct<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
        ci.imageType=VK_IMAGE_TYPE_2D; ci.format=depth?VK_FORMAT_R32_SFLOAT:VK_FORMAT_R32G32B32A32_SFLOAT;
        ci.extent={w,ht,1}; ci.mipLevels=1; ci.arrayLayers=1; ci.samples=VK_SAMPLE_COUNT_1_BIT;
        ci.tiling=VK_IMAGE_TILING_LINEAR; ci.usage=VK_IMAGE_USAGE_SAMPLED_BIT;
        if(storage)ci.usage|=VK_IMAGE_USAGE_STORAGE_BIT;
        ci.initialLayout=VK_IMAGE_LAYOUT_PREINITIALIZED;
        CALL(vkCreateImage(dev,&ci,nullptr,&image));
        VkMemoryRequirements req{}; vkGetImageMemoryRequirements(dev,image,&req);
        auto ai=Struct<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
        ai.allocationSize=req.size;
        const auto flags=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        for(; ai.memoryTypeIndex<h.memory.memoryTypeCount; ++ai.memoryTypeIndex)
            if((req.memoryTypeBits&(1u<<ai.memoryTypeIndex)) &&
               (h.memory.memoryTypes[ai.memoryTypeIndex].propertyFlags&flags)==flags) break;
        Require(ai.memoryTypeIndex<h.memory.memoryTypeCount,"host coherent image memory");
        CALL(vkAllocateMemory(dev,&ai,nullptr,&mem)); CALL(vkBindImageMemory(dev,image,mem,0));
        void* addr{}; CALL(vkMapMemory(dev,mem,0,VK_WHOLE_SIZE,0,&addr)); mapped=static_cast<char*>(addr);
        VkImageSubresource sub{VK_IMAGE_ASPECT_COLOR_BIT,0,0}; vkGetImageSubresourceLayout(dev,image,&sub,&row);
        auto vi=Struct<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
        vi.image=image; vi.viewType=VK_IMAGE_VIEW_TYPE_2D; vi.format=ci.format; vi.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
        CALL(vkCreateImageView(dev,&vi,nullptr,&view));
    }
    float* At(U x,U y) const { return reinterpret_cast<float*>(mapped+row.offset+y*row.rowPitch)+x*components; }
    template<class Fn> void Fill(Fn fn) const {
        for(U y=0;y<height;++y)for(U x=0;x<width;++x) {
            Pixel p=fn(x,y); std::memcpy(At(x,y),p.data(),components*4);
        }
    }
    std::vector<U> Read(U w,U ht) const {
        std::vector<U> out(size_t(w)*ht*components);
        for(U y=0;y<ht;++y)std::memcpy(out.data()+y*w*components,At(0,y),w*components*4);
        return out;
    }
};

void End(Harness& h) {
    CALL(vkEndCommandBuffer(h.command));
    auto sub=Struct<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
    sub.commandBufferCount=1; sub.pCommandBuffers=&h.command;
    CALL(vkQueueSubmit(h.queue,1,&sub,VK_NULL_HANDLE)); CALL(vkQueueWaitIdle(h.queue));
}
void Begin(Harness& h) {
    CALL(vkResetCommandBuffer(h.command,0));
    auto info=Struct<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
    CALL(vkBeginCommandBuffer(h.command,&info));
}
void Sync(Harness& h,VkPipelineStageFlags from,VkAccessFlags source,VkPipelineStageFlags to,VkAccessFlags target) {
    auto b=Struct<VkMemoryBarrier>(VK_STRUCTURE_TYPE_MEMORY_BARRIER);
    b.srcAccessMask=source; b.dstAccessMask=target;
    vkCmdPipelineBarrier(h.command,from,to,0,1,&b,0,nullptr,0,nullptr);
}

int main(int argc,char**) {
    try {
        const bool bench=argc>1;
        Harness h; h.Init();
        const U w=bench?640u:125u, ht=bench?361u:67u;
        Buffer cb[4]; for(U i=0;i<4;++i)h.Alloc(cb[i],i==0?80:i==3?784:64);
        Image scene,low,depth,cloud,scratch,destination;
        scene.Init(h,w,ht,false,false); low.Init(h,w/2,ht/2,false,false);
        depth.Init(h,w+1,ht+3,true,false); cloud.Init(h,w/3,ht/3,false,false);
        scratch.Init(h,1,1,false,true); destination.Init(h,w,ht,false,true);
        auto si=Struct<VkSamplerCreateInfo>(VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO);
        si.minFilter=si.magFilter=VK_FILTER_LINEAR; si.mipmapMode=VK_SAMPLER_MIPMAP_MODE_NEAREST;
        si.addressModeU=si.addressModeV=si.addressModeW=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        VkSampler sampler{}; CALL(vkCreateSampler(h.device,&si,nullptr,&sampler));
        const auto full=h.descriptorSet;
        VkDescriptorSet pre{};
        auto da=Struct<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
        da.descriptorPool=h.descriptorPool; da.descriptorSetCount=1; da.pSetLayouts=&h.layout;
        CALL(vkAllocateDescriptorSets(h.device,&da,&pre));
        for(const auto set:{full,pre}) {
            h.descriptorSet=set;
            for(U i=0;i<4;++i)h.Bind(i,cb[i]);
            const Image* inputs[]={&scene,&low,&low,&depth,&cloud,set==full?&scratch:&low,nullptr,set==full?&destination:&scratch};
            for(U slot=4;slot<12;++slot) {
                const bool isSampler=slot==10;
                const VkDescriptorImageInfo info{isSampler?sampler:VK_NULL_HANDLE,
                       isSampler?VK_NULL_HANDLE:inputs[slot-4]->view,VK_IMAGE_LAYOUT_GENERAL};
                auto wr=Struct<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
                wr.dstSet=set; wr.dstBinding=slot; wr.descriptorCount=1; wr.descriptorType=Harness::Kind(slot); wr.pImageInfo=&info;
                vkUpdateDescriptorSets(h.device,1,&wr,0,nullptr);
            }
        }
        Begin(h);
        for(const auto* tex:{&scene,&low,&depth,&cloud,&scratch,&destination}) {
            auto b=Struct<VkImageMemoryBarrier>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER);
            b.oldLayout=VK_IMAGE_LAYOUT_PREINITIALIZED; b.newLayout=VK_IMAGE_LAYOUT_GENERAL;
            b.srcAccessMask=VK_ACCESS_HOST_WRITE_BIT; b.dstAccessMask=VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT;
            b.srcQueueFamilyIndex=b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
            b.image=tex->image; b.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
            vkCmdPipelineBarrier(h.command,VK_PIPELINE_STAGE_HOST_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,0,nullptr,0,nullptr,1,&b);
        }
        End(h);
        scene.Fill([](U x,U y){ return Pixel{float(x%17)*.11f,float(y%11)*.35f,float((x*y)%13)*.17f,1}; });
        low.Fill([](U x,U y){ return Pixel{float((x+y)%7)*.17f,float(y%13)*.12f,float(x%8)*.22f,1}; });
        cloud.Fill([](U x,U y){return Pixel{1,.4f,.1f,((x+3*y)%19)/18.f};});
        const auto legacy=h.Compile("BloomCombine.spv","BloomCombine");
        const auto reduce=h.Compile("BloomVisibility.spv","BloomVisibility");
        const auto cached=h.Compile("BloomCombineCached.spv","BloomCombineCached");
        auto qi=Struct<VkQueryPoolCreateInfo>(VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO);
        qi.queryType=VK_QUERY_TYPE_TIMESTAMP; qi.queryCount=2; VkQueryPool qp{};
        if(bench) CALL(vkCreateQueryPool(h.device,&qi,nullptr,&qp));
        VkPhysicalDeviceProperties props{}; vkGetPhysicalDeviceProperties(h.physical,&props);
        auto draw=[&](bool fast,U xdim,U ydim,bool timestamp=false) {
            auto issue=[&](VkPipeline p,VkDescriptorSet set,U x,U y) {
                vkCmdBindDescriptorSets(h.command,VK_PIPELINE_BIND_POINT_COMPUTE,h.pipelineLayout,0,1,&set,0,nullptr);
                vkCmdBindPipeline(h.command,VK_PIPELINE_BIND_POINT_COMPUTE,p); vkCmdDispatch(h.command,x,y,1);
            };
            Begin(h); if(timestamp)vkCmdResetQueryPool(h.command,qp,0,2);
            Sync(h,VK_PIPELINE_STAGE_HOST_BIT,VK_ACCESS_HOST_WRITE_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                 VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT);
            if(timestamp) vkCmdWriteTimestamp(h.command,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,qp,0);
            if(fast) {
                // The scratch has finished being read by the preceding combine.
                Sync(h,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_ACCESS_SHADER_READ_BIT,
                     VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_ACCESS_SHADER_WRITE_BIT);
                issue(reduce,pre,1,1);
                Sync(h,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_ACCESS_SHADER_WRITE_BIT,
                     VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_ACCESS_SHADER_READ_BIT);
            }
            issue(fast?cached:legacy,full,(xdim+7)/8,(ydim+7)/8);
            if(timestamp) vkCmdWriteTimestamp(h.command,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,qp,1);
            Sync(h,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_ACCESS_SHADER_WRITE_BIT,VK_PIPELINE_STAGE_HOST_BIT,VK_ACCESS_HOST_READ_BIT);
            End(h);
            uint64_t ticks[2]{};
            if(timestamp) CALL(vkGetQueryPoolResults(h.device,qp,0,2,sizeof(ticks),ticks,sizeof(uint64_t),
                                         VK_QUERY_RESULT_64_BIT|VK_QUERY_RESULT_WAIT_BIT));
            return (ticks[1]-ticks[0])*double(props.limits.timestampPeriod)*1e-3;
        };
        auto set=[&](U flags,U nx,U ny,U mode) {
            auto* u=cb[0].As<U>(); auto* f=cb[0].As<float>();
            u[0]=nx;u[1]=ny;u[2]=w/2;u[3]=ht/2;
            f[4]=.1f;f[5]=.7f;f[6]=.32f;f[7]=1;f[8]=.25f;f[9]=.5f;f[10]=.1f;f[11]=.15f;
            f[12]=72.3f;f[13]=.1f;u[14]=0;u[15]=flags;f[16]=.3f;f[17]=1.4f;
            for (U i=1;i<=2;i++) {
                auto* v=cb[i].As<float>();
                const Pixel pos={mode==3?(i==1?-.035f:1.04f):.3f*i,.28f*i,.75f,float(nx)/ny};
                std::memcpy(v,pos.data(),16);
                const std::array<float,12> params={1.2f,.8f,.5f,.75f,.5f,.2f,.4f,.1f,.1f,6,.13f,.11f};
                std::memcpy(v+4,params.data(),48);
            }
        };
        uint64_t words=0,cases=0;
        for(U mode=0;mode<4;++mode) {
            depth.Fill([mode](U x,U y){bool blocked=mode==1 || (mode>=2 && (x/3+y/5)%2==1);
                return Pixel{blocked?.35f:0.f,0,0,0};});
            for(U flags:{0u,16u,64u,80u,144u,192u,208u,255u}) {
                for(auto dim:{std::array<U,2>{1,1},{9,17},{125,67}}) {
                    set(flags,dim[0],dim[1],mode);
                    draw(false,dim[0],dim[1]); auto reference=destination.Read(dim[0],dim[1]);
                    scratch.Fill([](U,U){return Pixel{-99,-99,-99,-99};});
                    destination.Fill([](U,U){return Pixel{-99,-99,-99,-99};});
                    draw(true,dim[0],dim[1]); auto current=destination.Read(dim[0],dim[1]);
                    Require(reference==current,"old/new FP32 HDR difference");
                    for(U i=0;i<2;++i) {
                        float vis=scratch.At(0,0)[i];
                        Require(std::isfinite(vis) && vis>=0 && vis<=.75f,"stale/invalid visibility");
                        if(!(flags&(i==0?16u:64u)) || mode==1) Require(vis==0,"inactive/occluded leakage");
                        if((flags&(i==0?16u:64u)) && !(flags&128) && mode==0)Require(vis==.75f,"open occlusion mismatch");
                    }
                    words+=reference.size(); ++cases;
                }
            }
        }
        std::printf("Bloom visibility: %llu cases, %llu FP32 HDR words identical.\n",
                    (unsigned long long)cases,(unsigned long long)words);
        if(bench) {
            for(U mode:{0u,1u,2u}) {
                depth.Fill([mode](U x,U y){return Pixel{(mode==1 || (mode==2 && (x/3+y/5)%2))?.35f:0.f,0,0,0};});
                for(auto dim:{std::array<U,2>{128,128},{320,181},{w,ht}}) {
                    U flags=(mode==0?144u:208u);
                    set(flags,dim[0],dim[1],mode); draw(false,dim[0],dim[1]); draw(true,dim[0],dim[1]);
                    std::vector<double> timings[2];
                    for(U rep=0;rep<7;++rep)for(U k=0;k<2;++k) {
                        U fast=(rep+k)&1u; timings[fast].push_back(draw(fast,dim[0],dim[1],true));
                    }
                    for(auto& vec:timings)std::sort(vec.begin(),vec.end());
                    std::printf("%ux%u flags=%u depth=%u median incl. reducers and barriers (us) %.1f -> %.1f\n",
                         dim[0],dim[1],flags,mode,timings[0][3],timings[1][3]);
                }
            }
            vkDestroyQueryPool(h.device,qp,nullptr);
        }
        vkDestroySampler(h.device,sampler,nullptr);
    } catch(const std::exception& e) { std::fprintf(stderr,"Error: %s\n",e.what());return 1; }
}
