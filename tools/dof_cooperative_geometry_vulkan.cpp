#include "harness.inc"
#include "image.inc"
int main(int argc,char**argv){
try {
    const bool bench=argc>1 && std::string(argv[1])=="--bench";
    Harness h;h.Init();Buffer cb,hcb;h.Alloc(cb,1328);h.Alloc(hcb,16);h.Bind(0,cb);h.Bind(5,hcb);
    VkPipeline pipes[2][2]{};
    for(U which:{0u,1u})for(U count:{0u,1u}){
        std::string e=which?"DepthOfFieldTiled":"DepthOfField",name=e+(count?"Count":"");
        pipes[which][count]=h.Compile((name+".spv").c_str(),(count?"Count":e.c_str()));
    }
    auto qi=Struct<VkQueryPoolCreateInfo>(VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO);qi.queryType=VK_QUERY_TYPE_TIMESTAMP;qi.queryCount=2;
    VkQueryPool qp{};CALL(vkCreateQueryPool(h.device,&qi,nullptr,&qp));VkPhysicalDeviceProperties prop{};vkGetPhysicalDeviceProperties(h.physical,&prop);
    uint64_t cases=0,words=0,work[2]{};
    for(U w:bench?std::vector<U>{641}:std::vector<U>{1,6,17,31,32,65,136}){
        U ht=std::max(1u,w*9/16+1),hw=(w+1)/2,hh=(ht+1)/2;
        const U sw=(w+15u)&~15u,sh=(ht+15u)&~15u;
        Buffer cnt;h.Alloc(cnt,VkDeviceSize(sw)*sh*4);h.Bind(6,cnt);
        Image im[4];Begin(h);
        for(U i=0;i<4;++i){
            im[i].Init(h,i==2?hw:i==3?sw:w,i==2?hh:i==3?sh:ht,i==0,i==3);
            auto b=Struct<VkImageMemoryBarrier>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER);b.oldLayout=VK_IMAGE_LAYOUT_PREINITIALIZED;b.newLayout=VK_IMAGE_LAYOUT_GENERAL;
            b.srcAccessMask=VK_ACCESS_HOST_WRITE_BIT;b.dstAccessMask=VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT;b.srcQueueFamilyIndex=b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
            b.image=im[i].image;b.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};vkCmdPipelineBarrier(h.command,VK_PIPELINE_STAGE_HOST_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,0,nullptr,0,nullptr,1,&b);
            VkDescriptorImageInfo di{VK_NULL_HANDLE,im[i].view,VK_IMAGE_LAYOUT_GENERAL};auto wr=Struct<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
            wr.dstBinding=i+1;wr.dstSet=h.descriptorSet;wr.descriptorType=Harness::Kind(i+1);wr.descriptorCount=1;wr.pImageInfo=&di;vkUpdateDescriptorSets(h.device,1,&wr,0,nullptr);
        }End(h);
        for(auto* a:{&im[1],&im[2]})a->Fill([](U x,U y){U v=(x*713u+y*1523u)*2654435761u;return Pixel{float(v%13)*.5f-.33f,float((v>>6)%923)*.71f,float((v>>14)%31),float(v%47)*.07f};});
        for(U mode=0;mode<(bench?4u:6u);++mode)for(U proj=0;proj<(bench?2u:6u);++proj)for(float radius:(bench?std::vector<float>{4,12}:std::vector<float>{.625f,4,std::nextafter(4.f,5.f),8.3f,12.f})){
            const U dw=w,dh=ht;
            im[0].Fill([&](U x,U y){return Pixel{mode==0?.12f:mode==1?((y<ht/2)?0.f:.25f):mode==2?((x+y)%5==0?0.f:float((x*31+y*53)%99)*.01f):mode==3?0.f:(x%7?-.1f:.72f),0,0,0};});
            auto* v=cb.As<float>();auto* u=cb.As<U>();std::fill(v,v+332,0.f);
            // HLSL column-major inverse matrices: row2/col3 selects orthographic branch.
            v[0]=1.17f;v[1]=.22f;v[4]=-.19f;v[5]=.88f;v[10]=-13.f;v[11]=.7f;
            v[12]=.03f;v[13]=-.05f;v[14]=proj==0?.72f:proj==1?0.f:proj==2?std::nextafter(1e-6f,0.f):proj==3?1e-6f:proj==4?-1e-6f:2.3f;v[15]=1;
            v[32]=.17f;v[33]=.25f;v[34]=-.77f;u[40]=w;u[41]=ht;
            v[84]=mode==4?.15f:5.f;v[85]=mode==3?.25f:2.f;v[86]=radius;v[87]=.75f;
            auto* q=hcb.As<U>();q[0]=hw;q[1]=hh;q[2]=1;q[3]=0;
            auto draw=[&](U which,U count=0){
                Begin(h);Sync(h,VK_PIPELINE_STAGE_HOST_BIT,VK_ACCESS_HOST_WRITE_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT);
                vkCmdResetQueryPool(h.command,qp,0,2);vkCmdWriteTimestamp(h.command,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,qp,0);vkCmdBindDescriptorSets(h.command,VK_PIPELINE_BIND_POINT_COMPUTE,h.pipelineLayout,0,1,&h.descriptorSet,0,nullptr);
                vkCmdBindPipeline(h.command,VK_PIPELINE_BIND_POINT_COMPUTE,pipes[which][count]);const U group=which?16u:8u;vkCmdDispatch(h.command,(dw+group-1)/group,(dh+group-1)/group,1);
                vkCmdWriteTimestamp(h.command,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,qp,1);Sync(h,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_ACCESS_SHADER_WRITE_BIT,VK_PIPELINE_STAGE_HOST_BIT,VK_ACCESS_HOST_READ_BIT);End(h);
                uint64_t ts[2];CALL(vkGetQueryPoolResults(h.device,qp,0,2,sizeof(ts),ts,8,VK_QUERY_RESULT_64_BIT|VK_QUERY_RESULT_WAIT_BIT));
                return double(ts[1]-ts[0])*prop.limits.timestampPeriod/1000;
            };
            std::vector<U> ref;
            for(U which:{0u,1u}){
                im[3].Fill([](U,U){return Pixel{-99,-99,-99,-99};});
                draw(which);auto out=im[3].Read(sw,sh);
                if(!which)ref=out;
                else if(ref!=out){
                    size_t j=0;while(ref[j]==out[j])++j;
                    std::fprintf(stderr,"DIFF %ux%u mode%u proj%u radius %f at %zu %08x %08x\n",w,ht,mode,proj,radius,j,ref[j],out[j]);
                    return 1;
                }
                for(U y=0;y<sh;++y)for(U x=0;x<sw;++x)if(x>=w||y>=ht)
                    for(U c=0;c<4;++c)Require(im[3].At(x,y)[c]==-99.f,"partial group overwrote padding");
                if(!bench){
                    std::fill(cnt.As<U>(),cnt.As<U>()+sw*sh,~0u);draw(which,1);
                    for(U y=0;y<sh;++y)for(U x=0;x<sw;++x){
                        const U lane=(y%16)*16+x%16, side=radius<=4.f?24u:40u;
                        const bool activeBaseline=x<((w+7u)&~7u) && y<((ht+7u)&~7u);
                        U expected=which?1u+(side*side-1u-lane)/256u:activeBaseline?((x<w&&y<ht)?33u:0u):~0u;
                        Require(cnt.As<U>()[y*sw+x]==expected,"incorrect geometry evaluation count");
                        if(expected!=~0u)work[which]+=expected;
                    }
                }
            }
            ++cases;words+=uint64_t(dw)*dh*4;
            if(bench){
                std::vector<double> tm[2];for(U j=0;j<7;++j)for(U k=0;k<2;++k){U idx=(k+j)&1;tm[idx].push_back(draw(idx));}
                for(auto& a:tm)std::sort(a.begin(),a.end());
                std::printf("mode=%u ortho=%u radius=%.0f %.0f -> %.0f us %.3fx\n",mode,proj,radius,tm[0][3],tm[1][3],tm[1][3]/tm[0][3]);std::fflush(stdout);
            }
        }
    }
    std::printf("%llu draw pairs, %llu exact RGBA words.\n",(unsigned long long)cases,(unsigned long long)words);if(!bench)std::printf("Geometry evaluations %llu -> %llu (incl tiny forced tiles).\n",(unsigned long long)work[0],(unsigned long long)work[1]);
    vkDestroyQueryPool(h.device,qp,nullptr);
} catch(const std::exception&e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}
