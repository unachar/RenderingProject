// Full production HistogramBuild, original vs four-lane-sample ownership, on actual textures.
#include "harness.inc"
#include "image.inc"
int main(int argc,char** argv){
try{
 Harness h;h.Init();
 bool bench=argc>1;const U w=argc>2?std::stoul(argv[2]):bench?1279:219,ht=w*9/16+1,gx=(w+31)/32,gy=(ht+31)/32;
 Buffer cb,hist,exp,stats;h.Alloc(cb,1312);h.Alloc(hist,64*4);h.Alloc(exp,(4+gx*gy+8)*4);h.Bind(0,cb);h.Bind(2,hist);h.Bind(3,exp);h.Alloc(stats,4);h.Bind(4,stats);
 Image post;post.Init(h,w,ht,false,false);
 VkDescriptorImageInfo di{VK_NULL_HANDLE,post.view,VK_IMAGE_LAYOUT_GENERAL};auto wr=Struct<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
 wr.dstSet=h.descriptorSet;wr.dstBinding=1;wr.descriptorType=VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;wr.descriptorCount=1;wr.pImageInfo=&di;
 vkUpdateDescriptorSets(h.device,1,&wr,0,nullptr);
 Begin(h);auto b=Struct<VkImageMemoryBarrier>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER);b.oldLayout=VK_IMAGE_LAYOUT_PREINITIALIZED;b.newLayout=VK_IMAGE_LAYOUT_GENERAL;
 b.srcAccessMask=VK_ACCESS_HOST_WRITE_BIT;b.dstAccessMask=VK_ACCESS_SHADER_READ_BIT;b.srcQueueFamilyIndex=b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
 b.image=post.image;b.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
 vkCmdPipelineBarrier(h.command,VK_PIPELINE_STAGE_HOST_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,0,nullptr,0,nullptr,1,&b);End(h);
 VkPipeline pipes[2][2]={{h.Compile("old.spv","HistogramBuild"),h.Compile("quad.spv","HistogramBuild")},
                             {h.Compile("oldCount.spv","HistogramBuild"),h.Compile("quadCount.spv","HistogramBuild")}};
 auto qi=Struct<VkQueryPoolCreateInfo>(VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO);qi.queryType=VK_QUERY_TYPE_TIMESTAMP;qi.queryCount=2;VkQueryPool qp{};CALL(vkCreateQueryPool(h.device,&qi,nullptr,&qp));
 VkPhysicalDeviceProperties props{};vkGetPhysicalDeviceProperties(h.physical,&props);
 auto draw=[&](U fast,U width,U height,bool instrument=false){
  *stats.As<U>() = 0;
  for(U i=0;i<64;++i)hist.As<U>()[i]=17+i*321;
  for(U i=0;i<exp.size/4;++i)exp.As<U>()[i]=0xbf000000+i*73+5;
  Begin(h);Sync(h,VK_PIPELINE_STAGE_HOST_BIT,VK_ACCESS_HOST_WRITE_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT);
  vkCmdResetQueryPool(h.command,qp,0,2);vkCmdWriteTimestamp(h.command,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,qp,0);vkCmdBindDescriptorSets(h.command,VK_PIPELINE_BIND_POINT_COMPUTE,h.pipelineLayout,0,1,&h.descriptorSet,0,nullptr);
  vkCmdBindPipeline(h.command,VK_PIPELINE_BIND_POINT_COMPUTE,pipes[instrument][fast]);vkCmdDispatch(h.command,(width+31)/32,(height+31)/32,1);
  vkCmdWriteTimestamp(h.command,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,qp,1);Sync(h,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_ACCESS_SHADER_WRITE_BIT,VK_PIPELINE_STAGE_HOST_BIT,VK_ACCESS_HOST_READ_BIT);End(h);
  uint64_t ts[2];CALL(vkGetQueryPoolResults(h.device,qp,0,2,sizeof(ts),ts,8,VK_QUERY_RESULT_64_BIT|VK_QUERY_RESULT_WAIT_BIT));return double(ts[1]-ts[0])*props.limits.timestampPeriod/1000;
 };
 uint64_t cases=0,words=0,originalAtomics=0,quadAtomics=0;
 std::vector<std::array<U,2>> extents={{w,ht}};
 if(!bench)for(U size:{1u,2u,3u,4u,7u,8u,9u,15u,16u,17u,31u,32u,33u,63u,64u,65u}){
     extents.push_back({size,size});
     extents.push_back({std::min(w,size+1), std::min(ht,size*2-1)});
     extents.push_back({w,size});
 }
 for(U scene=0;scene<(bench?6u:9u);++scene){
  post.Fill([&](U x,U y){U r=(x+y*w+100)*2654435761u;
    float lum=scene==0?0:scene==1?.18f:scene==2?(x%25<4?0:.2f):scene==3?std::exp2(float(r%128u)*.15f-11):scene==4?float((x+y)%17)*.025f:float((x/32)%64)*.125f;
    if(scene==6){
        float f=std::exp2(-12.f+float((x/2+y)%63u)*(18.f/62.f));
        lum=(x&2)?std::nextafter(f,0.f):std::nextafter(f,INFINITY);
    } else if(scene==7){
        static const float v[]={-1.f,-0.f,1.e-6f,std::nextafter(1.e-6f,INFINITY),INFINITY,-INFINITY,NAN,4.f};
        lum=v[(x/2+y)%8];
    } else if(scene==8)lum=((x/2+y/2)&1u)?1.e3f:.001f;
    return Pixel{lum,lum,lum,1};});
  for(U enabled=0;enabled<2;++enabled)for(auto dim:extents){
   U width=dim[0],height=dim[1];
   if(width>w || height>ht)continue;
   auto u=cb.As<U>();auto f=cb.As<float>();std::fill(f,f+1312/4,0.f);u[40]=width;u[41]=height;f[72]=-12;f[73]=18;f[320]=float((width+31)/32);f[321]=float((height+31)/32);f[322]=enabled?.71f:0;
   draw(0,width,height,!bench);U oldAtomics=*stats.As<U>();std::vector<U> refH(hist.As<U>(),hist.As<U>()+64),refE(exp.As<U>(),exp.As<U>()+exp.size/4);
   draw(1,width,height,!bench);U newAtomics=*stats.As<U>();
   if(!bench){
       Require(oldAtomics==((width+1)/2)*((height+1)/2) && newAtomics<=oldAtomics,"meter update coverage");
       if((scene==0 || scene==1) && width%4==0 && height%4==0)
           Require(newAtomics*4==oldAtomics,"flat 2x2 sample quads must use one atomic");
       originalAtomics+=oldAtomics;quadAtomics+=newAtomics;
       uint64_t total=0;for(U i=0;i<64;++i)total+=hist.As<U>()[i]-(17+i*321);
       Require(total==oldAtomics,"histogram sample total changed");
   }
   Require(std::equal(refH.begin(),refH.end(),hist.As<U>()) && std::equal(refE.begin(),refE.end(),exp.As<U>()),"histogram, guide, guard, or exposure changed");++cases;words+=64+exp.size/4;
   if(bench){std::vector<double> t[2];for(U rep=0;rep<9;++rep)for(U k=0;k<2;++k){U v=(rep+k)&1;t[v].push_back(draw(v,width,height));}
    for(auto& a:t)std::sort(a.begin(),a.end());
    std::printf("%ux%u scene=%u local=%u %.0f -> %.0f us (%.3f)\n",width,height,scene,enabled,t[0][4],t[1][4],t[1][4]/t[0][4]);std::fflush(stdout);}
  }
 }
 if(!bench){Require(originalAtomics>quadAtomics,"no atomics saved");
     std::printf("Actual shared-histogram atomic calls %llu -> %llu.\n",(unsigned long long)originalAtomics,(unsigned long long)quadAtomics);}
 vkDestroyQueryPool(h.device,qp,nullptr);std::printf("%llu dispatch pairs, %llu histogram/guide/guard words bit-identical.\n",(unsigned long long)cases,(unsigned long long)words);
}catch(const std::exception&e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}
