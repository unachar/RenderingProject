// Actual full-screen vertex + TAA pixel shader draw (not a compute port).
#include "harness.inc"
#include "image.inc"
VkShaderModule load(Harness& h,const char* path) {
    std::ifstream f(path,std::ios::binary|std::ios::ate);Require(bool(f),"missing module");auto size=f.tellg();f.seekg(0);
    std::vector<U> words(size_t(size)/4);f.read(reinterpret_cast<char*>(words.data()),size);
    auto ci=Struct<VkShaderModuleCreateInfo>(VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);ci.codeSize=size;ci.pCode=words.data();
    VkShaderModule sm{};CALL(vkCreateShaderModule(h.device,&ci,nullptr,&sm));return sm;
}
VkPipeline pipeline(Harness& h,VkRenderPass pass,const char* path){
    VkShaderModule modules[]{load(h,"vs.spv"),load(h,path)};
    VkPipelineShaderStageCreateInfo stages[2];for(U i=0;i<2;++i){stages[i]=Struct<VkPipelineShaderStageCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
        stages[i].stage=i?VK_SHADER_STAGE_FRAGMENT_BIT:VK_SHADER_STAGE_VERTEX_BIT;stages[i].module=modules[i];stages[i].pName="main";}
    auto vi=Struct<VkPipelineVertexInputStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO);
    auto ia=Struct<VkPipelineInputAssemblyStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO);ia.topology=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    auto vp=Struct<VkPipelineViewportStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO);vp.viewportCount=vp.scissorCount=1;
    auto rs=Struct<VkPipelineRasterizationStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO);rs.lineWidth=1;rs.polygonMode=VK_POLYGON_MODE_FILL;
    auto ms=Struct<VkPipelineMultisampleStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO);ms.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState rgba{};rgba.colorWriteMask=15;
    auto bs=Struct<VkPipelineColorBlendStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO);bs.attachmentCount=1;bs.pAttachments=&rgba;
    VkDynamicState dyn[]{VK_DYNAMIC_STATE_VIEWPORT,VK_DYNAMIC_STATE_SCISSOR};
    auto dv=Struct<VkPipelineDynamicStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO);dv.dynamicStateCount=2;dv.pDynamicStates=dyn;
    auto gp=Struct<VkGraphicsPipelineCreateInfo>(VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);gp.stageCount=2;gp.pStages=stages;gp.pVertexInputState=&vi;gp.pInputAssemblyState=&ia;
    gp.pViewportState=&vp;gp.pRasterizationState=&rs;gp.pMultisampleState=&ms;gp.pColorBlendState=&bs;gp.pDynamicState=&dv;gp.layout=h.pipelineLayout;gp.renderPass=pass;
    VkPipeline out{};CALL(vkCreateGraphicsPipelines(h.device,VK_NULL_HANDLE,1,&gp,nullptr,&out));h.pipelines.push_back(out);
    for(auto m:modules)vkDestroyShaderModule(h.device,m,nullptr);
    return out;
}
int main(int argc,char**argv){
 try{
    bool bench=argc>1;const U w=argc>2?std::stoul(argv[2]):bench?641:127,ht=w*9/16+1;
    Harness h;h.Init();Buffer cb;h.Alloc(cb,96);h.Bind(0,cb);
    auto si=Struct<VkSamplerCreateInfo>(VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO);si.minFilter=si.magFilter=VK_FILTER_LINEAR;si.mipmapMode=VK_SAMPLER_MIPMAP_MODE_NEAREST;
    si.addressModeU=si.addressModeV=si.addressModeW=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;VkSampler samp{};CALL(vkCreateSampler(h.device,&si,nullptr,&samp));
    VkAttachmentDescription ad{};ad.format=VK_FORMAT_R32G32B32A32_SFLOAT;ad.samples=VK_SAMPLE_COUNT_1_BIT;ad.loadOp=VK_ATTACHMENT_LOAD_OP_DONT_CARE;ad.storeOp=VK_ATTACHMENT_STORE_OP_STORE;ad.initialLayout=ad.finalLayout=VK_IMAGE_LAYOUT_GENERAL;
    VkAttachmentReference ar{0,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};VkSubpassDescription sub{};sub.pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS;sub.colorAttachmentCount=1;sub.pColorAttachments=&ar;
    auto rp=Struct<VkRenderPassCreateInfo>(VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO);rp.attachmentCount=1;rp.pAttachments=&ad;rp.subpassCount=1;rp.pSubpasses=&sub;
    VkRenderPass pass{};CALL(vkCreateRenderPass(h.device,&rp,nullptr,&pass));
    auto old=pipeline(h,pass,"old.spv"),ne=pipeline(h,pass,"new.spv");
    auto qi=Struct<VkQueryPoolCreateInfo>(VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO);qi.queryType=VK_QUERY_TYPE_TIMESTAMP;qi.queryCount=2;VkQueryPool qp{};CALL(vkCreateQueryPool(h.device,&qi,nullptr,&qp));
    VkPhysicalDeviceProperties prop{};vkGetPhysicalDeviceProperties(h.physical,&prop);uint64_t words=0,cases=0;
    std::vector<std::array<U,2>> sizes={{w,ht}};if(!bench)sizes.insert(sizes.end(),{{1,1},{3,7},{32,33},{129,65}});
    for(auto sz:sizes)for(U scaled:{0u,1u}){
      U nx=sz[0],ny=sz[1],iw=scaled?(nx*2+2)/3:nx,ih=scaled?(ny*2+2)/3:ny;
      Image current,history,depth,vel,fullVel,mask,out;current.Init(h,nx,ny,false,false);history.Init(h,nx,ny,false,false);
      depth.Init(h,nx,ny,true,false);vel.Init(h,iw,ih,false,false);mask.Init(h,iw,ih,false,false);out.Init(h,nx,ny,false,true);
      fullVel.Init(h,nx,ny,false,false);
      Image* imgs[]={&current,&history,&depth,&vel,&mask,&out,&fullVel};
      Begin(h);for(auto x:imgs){auto b=Struct<VkImageMemoryBarrier>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER);b.oldLayout=VK_IMAGE_LAYOUT_PREINITIALIZED;b.newLayout=VK_IMAGE_LAYOUT_GENERAL;
        b.srcAccessMask=VK_ACCESS_HOST_WRITE_BIT;b.dstAccessMask=VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;b.srcQueueFamilyIndex=b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;b.image=x->image;b.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
        vkCmdPipelineBarrier(h.command,VK_PIPELINE_STAGE_HOST_BIT,VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT,0,0,nullptr,0,nullptr,1,&b);}End(h);
      for(U i=1;i<=6;++i){VkDescriptorImageInfo di{i==6?samp:VK_NULL_HANDLE,i==6?VK_NULL_HANDLE:imgs[i-1]->view,VK_IMAGE_LAYOUT_GENERAL};
        auto wr=Struct<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);wr.dstBinding=i;wr.dstSet=h.descriptorSet;wr.descriptorCount=1;wr.descriptorType=Harness::Kind(i);wr.pImageInfo=&di;vkUpdateDescriptorSets(h.device,1,&wr,0,nullptr);}
      auto fi=Struct<VkFramebufferCreateInfo>(VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO);fi.renderPass=pass;fi.attachmentCount=1;fi.pAttachments=&out.view;fi.width=nx;fi.height=ny;fi.layers=1;VkFramebuffer fb{};CALL(vkCreateFramebuffer(h.device,&fi,nullptr,&fb));
      auto draw=[&](bool fast){Begin(h);Sync(h,VK_PIPELINE_STAGE_HOST_BIT,VK_ACCESS_HOST_WRITE_BIT,VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT,VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
        vkCmdResetQueryPool(h.command,qp,0,2);vkCmdWriteTimestamp(h.command,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,qp,0);
        auto begin=Struct<VkRenderPassBeginInfo>(VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO);begin.renderPass=pass;begin.framebuffer=fb;begin.renderArea={{0,0},{nx,ny}};
        vkCmdBeginRenderPass(h.command,&begin,VK_SUBPASS_CONTENTS_INLINE);VkViewport vp{0,float(ny),float(nx),-float(ny),0,1};VkRect2D sc{{0,0},{nx,ny}};
        vkCmdSetViewport(h.command,0,1,&vp);vkCmdSetScissor(h.command,0,1,&sc);vkCmdBindPipeline(h.command,VK_PIPELINE_BIND_POINT_GRAPHICS,fast?ne:old);
        vkCmdBindDescriptorSets(h.command,VK_PIPELINE_BIND_POINT_GRAPHICS,h.pipelineLayout,0,1,&h.descriptorSet,0,nullptr);vkCmdDraw(h.command,3,1,0,0);vkCmdEndRenderPass(h.command);
        vkCmdWriteTimestamp(h.command,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,qp,1);
        Sync(h,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,VK_PIPELINE_STAGE_HOST_BIT,VK_ACCESS_HOST_READ_BIT);End(h);
        uint64_t ts[2];CALL(vkGetQueryPoolResults(h.device,qp,0,2,sizeof(ts),ts,8,VK_QUERY_RESULT_64_BIT|VK_QUERY_RESULT_WAIT_BIT));return double(ts[1]-ts[0])*prop.limits.timestampPeriod/1000;
      };
      depth.Fill([](U x,U y){return Pixel{(x%9==2||y%7==0)?.875f:float((x+y)%29)/40.f};});
      current.Fill([](U x,U y){const U n=(x+y*91u+17)*2654435761u;return Pixel{float(int(n%90)-3)*.75f,float(n%31)*.002f,float((n>>17)%91)*.17f,float(n%6)};});
      history.Fill([](U x,U y){const U n=(x+y*131u+11)*2654435761u;return Pixel{float(n%15),float(n%121)*.017f,float(n%41)*.9f,1};});
      mask.Fill([](U x,U y){return Pixel{0,0,0,(x/11u+y/8u)%4u?.75f:0.f};});
      for(U mode=0;mode<3;++mode)for(U valid=bench?1:0;valid<=1;++valid){
        auto set=[&](bool fast){auto f=cb.As<float>();std::fill(f,f+24,0.f);f[16]=.9f;f[17]=1.f/nx;f[18]=1.f/ny;f[19]=float(valid);f[20]=mode==2?1.f:(fast&&mode==0?-1.f:0.f);};
        // A real full-size zero image models a typed-null D3D SRV without Vulkan out-of-range access.
        auto& activeVelocity=mode==2?vel:fullVel;
        VkDescriptorImageInfo vi{VK_NULL_HANDLE,activeVelocity.view,VK_IMAGE_LAYOUT_GENERAL};
        auto wr=Struct<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);wr.dstBinding=4;wr.dstSet=h.descriptorSet;wr.descriptorCount=1;
        wr.descriptorType=VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;wr.pImageInfo=&vi;vkUpdateDescriptorSets(h.device,1,&wr,0,nullptr);
        activeVelocity.Fill([&](U x,U y){return mode==0?Pixel{}:Pixel{0,0,float(int((x+y*71)%19)-9)/iw,float(int((y+x*31)%23)-11)/ih};});
        set(false);draw(false);auto ref=out.Read(nx,ny);out.Fill([](U,U){return Pixel{-9999,-9999,-9999,-9999};});set(true);draw(true);auto got=out.Read(nx,ny);
        if(got!=ref){size_t diff=0;for(size_t i=0;i<got.size();++i)diff+=got[i]!=ref[i];std::fprintf(stderr,"%ux%u mode=%u scaled=%u valid=%u diff=%zu/%zu\n",nx,ny,mode,scaled,valid,diff,got.size());return 1;}
        for(U i=3;i<got.size();i+=4)Require(got[i]==0x3f800000u,"triangle did not shade every pixel");
        if(!bench && mode==0){
          // Prove that this path does not rely on sampling the zero texture by poisoning it and redrawing.
          activeVelocity.Fill([](U x,U y){return Pixel{1,1,(x+y)%2?.75f:-.5f,.3f};});
          draw(true);Require(ref==out.Read(nx,ny),"no-aux path followed a poison motion vector");
        }
        words+=got.size();++cases;
        if(bench){std::vector<double> tm[2];for(U rep=0;rep<11;++rep)for(U k=0;k<2;++k){U v=(rep+k)&1;set(v);tm[v].push_back(draw(v));}for(auto& t:tm)std::sort(t.begin(),t.end());
          std::printf("%ux%u scaled=%u mode=%u %.0f -> %.0f us (%.3f)\n",nx,ny,scaled,mode,tm[0][5],tm[1][5],tm[1][5]/tm[0][5]);std::fflush(stdout);}
      }
      vkDestroyFramebuffer(h.device,fb,nullptr);
    }
    vkDestroyQueryPool(h.device,qp,nullptr);vkDestroyRenderPass(h.device,pass,nullptr);vkDestroySampler(h.device,samp,nullptr);
    std::printf("%llu raster PS draw pairs; %llu FP32 RGBA words matched.\n",(unsigned long long)cases,(unsigned long long)words);
 }catch(const std::exception& e){std::fprintf(stderr,"Error: %s\n",e.what());return 1;}
}
