// Actual production Pack dispatch with sampled textures and the three OptiX input planes.
#include "harness.inc"
#include "image.inc"

int main(int argc, char** argv)
{
    try {
        const bool bench = argc > 1 && std::string(argv[1]) == "--bench";
        Harness h; h.Init();
        Buffer cb; h.Alloc(cb, 96); h.Bind(0, cb);
        VkPipeline pipeline[3][2]{};
        for (U path = 0; path < 3; ++path) for (U count = 0; count < 2; ++count) {
            std::string name = std::string(path==0 ? "old" : path==1 ? "base" : "wave") + (count ? "Count.spv" : ".spv");
            pipeline[path][count] = h.Compile(name.c_str(), "Pack");
        }
        auto qi=Struct<VkQueryPoolCreateInfo>(VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO);
        qi.queryType=VK_QUERY_TYPE_TIMESTAMP; qi.queryCount=2;
        VkQueryPool qp{}; CALL(vkCreateQueryPool(h.device, &qi, nullptr, &qp));
        VkPhysicalDeviceProperties prop{}; vkGetPhysicalDeviceProperties(h.physical, &prop);
        uint64_t cases=0, words=0, taps[3]{};
        for (U w : bench ? std::vector<U>{641} : std::vector<U>{1,2,3,7,11,17,32,63,137,211}) {
            const U ht=std::max(1u,w*9/16+1), n=w*ht;
            Buffer dst, counters;
            const U resultWords=(3*n+16)*4;
            h.Alloc(dst,resultWords*4); h.Bind(4,dst);
            h.Alloc(counters,(n+16)*4); h.Bind(5,counters);
            Image images[3];
            Begin(h);
            for (U i=0; i<3; ++i) {
                images[i].Init(h,w,ht,i==1,false);
                auto b=Struct<VkImageMemoryBarrier>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER);
                b.oldLayout=VK_IMAGE_LAYOUT_PREINITIALIZED; b.newLayout=VK_IMAGE_LAYOUT_GENERAL;
                b.srcAccessMask=VK_ACCESS_HOST_WRITE_BIT; b.dstAccessMask=VK_ACCESS_SHADER_READ_BIT;
                b.srcQueueFamilyIndex=b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
                b.image=images[i].image; b.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
                vkCmdPipelineBarrier(h.command,VK_PIPELINE_STAGE_HOST_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                     0,0,nullptr,0,nullptr,1,&b);
                VkDescriptorImageInfo di{VK_NULL_HANDLE,images[i].view,VK_IMAGE_LAYOUT_GENERAL};
                auto wr=Struct<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
                wr.dstBinding=i+1; wr.dstSet=h.descriptorSet; wr.descriptorType=Harness::Kind(i+1);
                wr.descriptorCount=1; wr.pImageInfo=&di; vkUpdateDescriptorSets(h.device,1,&wr,0,nullptr);
            }
            End(h);
            images[0].Fill([](U x,U y){return Pixel{float(x%19)*.1f-.4f,x%23==0?INFINITY:float(y%13)*.5f,float((x+y)%7)-2,.55f};});
            images[2].Fill([](U x,U y){return (x+y)%5==1?Pixel{.5,.5,.5,1}:Pixel{float(x%7)/7,float(y%9)/9,float((x+y)%5)/5,1};});
            auto draw=[&](U path,U inst){
                Begin(h);
                Sync(h,VK_PIPELINE_STAGE_HOST_BIT,VK_ACCESS_HOST_WRITE_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                     VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT);
                vkCmdResetQueryPool(h.command,qp,0,2);
                vkCmdWriteTimestamp(h.command,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,qp,0);
                vkCmdBindDescriptorSets(h.command,VK_PIPELINE_BIND_POINT_COMPUTE,h.pipelineLayout,0,1,&h.descriptorSet,0,nullptr);
                vkCmdBindPipeline(h.command,VK_PIPELINE_BIND_POINT_COMPUTE,pipeline[path][inst]);
                vkCmdDispatch(h.command,(w+7)/8,(ht+7)/8,1);
                vkCmdWriteTimestamp(h.command,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,qp,1);
                Sync(h,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_ACCESS_SHADER_WRITE_BIT,VK_PIPELINE_STAGE_HOST_BIT,VK_ACCESS_HOST_READ_BIT);
                End(h);
                uint64_t ts[2]{};
                CALL(vkGetQueryPoolResults(h.device,qp,0,2,sizeof(ts),ts,8,VK_QUERY_RESULT_64_BIT|VK_QUERY_RESULT_WAIT_BIT));
                return double(ts[1]-ts[0])*prop.limits.timestampPeriod/1000;
            };
            for (U m=0; m<6; ++m) {
                auto depth=[&](U x,U y){return m==0?0.f:m==1?.53f:m==2?(y<ht/2?0.f:.02f):m==3?((x+y)%2?0.f:.21f):
                    m==4?((x*37+y*7)%23<2?.65f:0.f):((x+y)%5==0?NAN:(x+y)%3?-0.f:-.1f);};
                images[1].Fill([&](U x,U y){return Pixel{depth(x,y),0,0,0};});
                for (U cfg=0;cfg<(bench?1u:4u);++cfg) {
                    auto* f=cb.As<float>(); auto* u=cb.As<U>();
                    std::fill(f,f+24,0.f); f[0]=f[5]=f[10]=f[15]=1;
                    if (cfg&1u){ f[0]=.6f;f[2]=.8f;f[8]=-.8f;f[10]=.6f; }
                    u[16]=w; u[17]=ht; u[18]=(cfg>>1)&1u; u[19]=cfg&1u; f[20]=1;
                    std::vector<U> ref;
                    for (U path=0;path<3;++path) {
                        std::fill(dst.As<U>(),dst.As<U>()+resultWords,0xf0f0f0f0);
                        draw(path,0);
                        std::vector<U> out(dst.As<U>(),dst.As<U>()+resultWords);
                        for (U j=n*12;j<resultWords;++j) Require(out[j]==0xf0f0f0f0,"output guard");
                        if (!path) ref=out; else { Require(out==ref,"radiance, view-normal or albedo plane mismatch"); ++cases; words+=12*n; }
                        std::fill(counters.As<U>(),counters.As<U>()+n+16,0);
                        draw(path,1);
                        for (U y=0;y<ht;++y) for(U x=0;x<w;++x) {
                            U got=counters.As<U>()[y*w+x]; Require(got==0 || got==2,"unpaired reads");
                            if (path!=2 || depth(x,y)>0) Require(got==2,"missing geometry sample");
                            if (path==2 && m==0) Require(got==0,"empty wave sampled scene");
                            taps[path]+=got;
                        }
                        for (U j=n;j<n+16;++j) Require(counters.As<U>()[j]==0,"counter guard");
                    }
                    if (bench && m<5) {
                        std::vector<double> tm[2];
                        for (U rep=0;rep<13;++rep) for (U v=0;v<2;++v) {
                            U k=(rep+v)&1u; tm[k].push_back(draw(k?2:0,0));
                        }
                        for (auto& a:tm) std::sort(a.begin(),a.end());
                        std::printf("mode %u: %.0f -> %.0f us (%.3fx)\n",m,tm[0][6],tm[1][6],tm[1][6]/tm[0][6]);
                    }
                }
            }
        }
        Require(taps[2]<taps[0] && taps[1]==taps[0],"unchanged input demand");
        vkDestroyQueryPool(h.device,qp,nullptr);
        std::printf("%llu comparisons, %llu exact FP32 plane words; old/fallback/wave scene reads %llu/%llu/%llu.\n",
                    (unsigned long long)cases,(unsigned long long)words,(unsigned long long)taps[0],
                    (unsigned long long)taps[1],(unsigned long long)taps[2]);
    } catch (const std::exception& e) { std::fprintf(stderr,"%s\n",e.what()); return 1; }
}
