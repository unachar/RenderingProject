// Built by test_bloom_finite_mip.py; color targets are real typed RGBA16F images.
#include "harness.inc"
#include "image.inc"
int main(int argc,char**argv){
try{
    const bool bench=argc>1 && std::string(argv[1])=="--bench"; const U W=bench?641:137;
    Harness h;h.Init();Buffer cb;h.Alloc(cb,80);h.Bind(0,cb);
    auto si=Struct<VkSamplerCreateInfo>(VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO);si.minFilter=si.magFilter=VK_FILTER_LINEAR;si.mipmapMode=VK_SAMPLER_MIPMAP_MODE_NEAREST;
    si.addressModeU=si.addressModeV=si.addressModeW=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;VkSampler samp{};CALL(vkCreateSampler(h.device,&si,nullptr,&samp));
    VkPipeline pipes[2][2];for(U up:{0u,1u})for(U fast:{0u,1u}){std::string entry=up?"BloomUpsample":"BloomDownsample";pipes[up][fast]=h.Compile((std::string(fast?"new":"old")+entry+".spv").c_str(),entry.c_str());}
    auto qi=Struct<VkQueryPoolCreateInfo>(VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO);qi.queryType=VK_QUERY_TYPE_TIMESTAMP;qi.queryCount=2;VkQueryPool qp{};CALL(vkCreateQueryPool(h.device,&qi,nullptr,&qp));
    VkPhysicalDeviceProperties prop{};vkGetPhysicalDeviceProperties(h.physical,&prop);
    uint64_t cases=0,words=0;
    // path 0: private chained FP16 mips; path 1: arbitrary scene FP32 (first down).
    // path 2: standalone unflagged legacy down/up, including non-finite and negative FP32.
    for(U path : bench ? std::vector<U>{0,1} : std::vector<U>{0,1,2})for(U up:{0u,1u})if(path!=1 || !up)for(U odd:{0u,1u})for(U size:bench?std::vector<U>{W}:std::vector<U>{1,2,3,7,17,31,32,65,W}){
        U dw=size,dh=std::max(1u,size*9/16+odd),sw=up?std::max(1u,size/2):dw*2+odd,sh=up?std::max(1u,dh/2):dh*2+odd;
        Image src,coarse,out;src.Init(h,up?dw:sw,up?dh:sh,path!=0 && !bench,false);coarse.Init(h,sw,sh,path!=0 && !bench,false);out.Init(h,dw,dh,false,true);
        Image* imgs[]={&src,&coarse,nullptr,&out};
        Begin(h);for(U i=0;i<4;++i){
            if(i!=2){auto b=Struct<VkImageMemoryBarrier>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER);b.oldLayout=VK_IMAGE_LAYOUT_PREINITIALIZED;b.newLayout=VK_IMAGE_LAYOUT_GENERAL;
                b.srcAccessMask=VK_ACCESS_HOST_WRITE_BIT;b.dstAccessMask=VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT;b.srcQueueFamilyIndex=b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
                b.image=imgs[i]->image;b.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
                vkCmdPipelineBarrier(h.command,VK_PIPELINE_STAGE_HOST_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,0,nullptr,0,nullptr,1,&b);}
            VkDescriptorImageInfo di{i==2?samp:VK_NULL_HANDLE,i==2?VK_NULL_HANDLE:imgs[i]->view,VK_IMAGE_LAYOUT_GENERAL};
            auto wr=Struct<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);wr.dstBinding=i+1;wr.dstSet=h.descriptorSet;wr.descriptorType=Harness::Kind(i+1);wr.descriptorCount=1;wr.pImageInfo=&di;vkUpdateDescriptorSets(h.device,1,&wr,0,nullptr);
        }End(h);
        auto draw=[&](U fast){Begin(h);Sync(h,VK_PIPELINE_STAGE_HOST_BIT,VK_ACCESS_HOST_WRITE_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT);
            vkCmdResetQueryPool(h.command,qp,0,2);vkCmdWriteTimestamp(h.command,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,qp,0);vkCmdBindDescriptorSets(h.command,VK_PIPELINE_BIND_POINT_COMPUTE,h.pipelineLayout,0,1,&h.descriptorSet,0,nullptr);
            vkCmdBindPipeline(h.command,VK_PIPELINE_BIND_POINT_COMPUTE,pipes[up][fast]);vkCmdDispatch(h.command,(dw+7)/8,(dh+7)/8,1);vkCmdWriteTimestamp(h.command,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,qp,1);
            Sync(h,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_ACCESS_SHADER_WRITE_BIT,VK_PIPELINE_STAGE_HOST_BIT,VK_ACCESS_HOST_READ_BIT);End(h);uint64_t ts[2];CALL(vkGetQueryPoolResults(h.device,qp,0,2,sizeof(ts),ts,8,VK_QUERY_RESULT_64_BIT|VK_QUERY_RESULT_WAIT_BIT));
            return double(ts[1]-ts[0])*prop.limits.timestampPeriod/1000;
        };
        for(U mode:bench?std::vector<U>{2}:std::vector<U>{0,1,2,3,4,5,6}){
            for(auto* img:{&src,&coarse})for(U y=0;y<img->height;++y)for(U x=0;x<img->width;++x){
                const U seed = (x+y*img->width)*4+(img==&coarse?17:0);
                if(path && !bench) {
                    U v[4]; const U special[]={0x7f800000u,0xff800000u,0x7fc07823u,0xffc00000u,
                        0x7f7fffffu,0xff7fffffu,0x477fe000u,0xc77fe000u,0,0x80000000u,1,0x80800000u,0x3f000000u};
                    for(U k=0;k<4;++k){const U t=(seed+k)*2654435761u;
                        v[k]=mode==0?0:mode==1?0x477fe000u:mode==2?t:mode==3?special[t%13u]:
                            mode==4?(t%128u==0?special[t%13u]:(t%0x47800000u)):mode==5?0x7fc07598u:((t&0x80000000u)|0x47800100u);}
                    std::memcpy(img->At(x,y),v,16);
                } else {
                    uint16_t v[4];for(U k=0;k<4;++k){const U t=(seed+k)*2654435761u;
                        v[k]=mode==0?0:mode==1?0x7bff:mode==2?(t%0x7c00):mode==3?((x+y+k)%5?0:0x7bff):
                            mode==4?((x+y+k)%3?0x7bf0:0x7bff):mode==5?U((t%0x7c00)|(t&0x8000)):(t%1024u);}
                    std::memcpy(img->At(x,y),v,8);
                }
            }
            auto f=cb.As<float>();auto u=cb.As<U>();std::fill(f,f+20,0.f);u[0]=dw;u[1]=dh;u[2]=sw;u[3]=sh;f[4]=mode<=2?0.f:.75f; f[5]=mode<4?.75f:1.f; f[7]=mode==6?0.f:mode==3?.75f:.336f;
            u[14]=path==1;u[15]=path==0?(1u<<10u):0u;
            draw(0);auto ref=out.Read(dw,dh);draw(1);auto got=out.Read(dw,dh);
            if(ref!=got){size_t diff=0;for(size_t i=0;i<ref.size();++i)diff+=ref[i]!=got[i];std::fprintf(stderr,"path=%u up=%u %ux%u mode=%u mismatch=%zu/%zu\n",path,up,dw,dh,mode,diff,got.size());return 1;}
            for(U packed:got) for(U bits:{packed&0xffffu,packed>>16}) Require((bits & 0x7c00u)!=0x7c00u,"nonfinite stored RGBA16F");
            ++cases;words+=got.size()*2;
            if(bench){std::vector<double> tm[2];for(U rep=0;rep<11;++rep)for(U i=0;i<2;++i){U v=(rep+i)&1;tm[v].push_back(draw(v));}for(auto& a:tm)std::sort(a.begin(),a.end());
                std::printf("path=%u %ux%u (%ux%u) up=%u %.0f -> %.0f us (%.3f)\n",path,dw,dh,sw,sh,up,tm[0][5],tm[1][5],tm[1][5]/tm[0][5]);std::fflush(stdout);}
        }
    }vkDestroyQueryPool(h.device,qp,nullptr);vkDestroySampler(h.device,samp,nullptr);
    std::printf("%llu pairs, %llu matching FP16 channels.\n",(unsigned long long)cases,(unsigned long long)words);
}catch(const std::exception&e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}
