#include "harness.inc"
#include "image.inc"
// Production Resolve kernel, uninstrumented on real sampled/storage textures.
// Patterns cover coherent slow/fast motion, silhouettes, mixed velocities and stationary pixels.
int main(int argc,char** argv){
 try {
  const bool bench=argc>1;
  const U w=argc>2?std::stoul(argv[2]):bench?480:123,ht=w*9/16+1;
  Harness h;h.Init();
  Buffer cb,exp;h.Alloc(cb,1312);h.Alloc(exp,(4+((w+31)/32)*((ht+31)/32))*4);
  h.Bind(0,cb);h.Bind(5,exp);
  Image scene,depth,vel,dest;scene.Init(h,w,ht,false,false);depth.Init(h,w,ht,true,false);
  vel.Init(h,w,ht,false,false);dest.Init(h,w,ht,false,true);
  Image* tex[]={&scene,&depth,&vel,&dest};
  Begin(h);
  for(U i=0;i<4;++i){
   auto b=Struct<VkImageMemoryBarrier>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER);
   b.oldLayout=VK_IMAGE_LAYOUT_PREINITIALIZED;b.newLayout=VK_IMAGE_LAYOUT_GENERAL;b.srcAccessMask=VK_ACCESS_HOST_WRITE_BIT;
   b.dstAccessMask=VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT;b.srcQueueFamilyIndex=b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
   b.image=tex[i]->image;b.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
   vkCmdPipelineBarrier(h.command,VK_PIPELINE_STAGE_HOST_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,0,nullptr,0,nullptr,1,&b);
   VkDescriptorImageInfo di{VK_NULL_HANDLE,tex[i]->view,VK_IMAGE_LAYOUT_GENERAL};auto wr=Struct<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
   wr.dstSet=h.descriptorSet;wr.dstBinding=i+1;wr.descriptorType=Harness::Kind(i+1);wr.descriptorCount=1;wr.pImageInfo=&di;
   vkUpdateDescriptorSets(h.device,1,&wr,0,nullptr);
  }
  End(h);
  scene.Fill([](U x,U y){U r=(x+1)*(y+7)*2654435761u;return Pixel{float(int(r%5001)-150)*.037f,float((r>>6)%951)*.097f,float((r>>10)%1001)*.012f,float((r>>16)%101)/100.f};});
  auto old=h.Compile("old.spv","Resolve"),ne=h.Compile("new.spv","Resolve");
  auto qi=Struct<VkQueryPoolCreateInfo>(VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO);
  qi.queryType=VK_QUERY_TYPE_TIMESTAMP;qi.queryCount=2;VkQueryPool qp{};CALL(vkCreateQueryPool(h.device,&qi,nullptr,&qp));
  VkPhysicalDeviceProperties props{};vkGetPhysicalDeviceProperties(h.physical,&props);
  auto draw=[&](U variant){
   Begin(h);Sync(h,VK_PIPELINE_STAGE_HOST_BIT,VK_ACCESS_HOST_WRITE_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT);
   vkCmdResetQueryPool(h.command,qp,0,2);vkCmdWriteTimestamp(h.command,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,qp,0);
   vkCmdBindDescriptorSets(h.command,VK_PIPELINE_BIND_POINT_COMPUTE,h.pipelineLayout,0,1,&h.descriptorSet,0,nullptr);
   vkCmdBindPipeline(h.command,VK_PIPELINE_BIND_POINT_COMPUTE,variant?ne:old);vkCmdDispatch(h.command,(w+7)/8,(ht+7)/8,1);
   vkCmdWriteTimestamp(h.command,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,qp,1);
   Sync(h,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_ACCESS_SHADER_WRITE_BIT,VK_PIPELINE_STAGE_HOST_BIT,VK_ACCESS_HOST_READ_BIT);
   End(h);uint64_t ts[2];CALL(vkGetQueryPoolResults(h.device,qp,0,2,sizeof(ts),ts,8,VK_QUERY_RESULT_64_BIT|VK_QUERY_RESULT_WAIT_BIT));
   return (ts[1]-ts[0])*double(props.limits.timestampPeriod)*.001;
  };
  uint64_t cases=0,words=0;
  for(U mode=0;mode<9;++mode)for(U taps:bench?std::vector<U>{8,24}:std::vector<U>{2,4,7,8,9,16,23,24,32})for(U frame:bench?std::vector<U>{7}:std::vector<U>{0,7,31211}){
   if(bench && argc>3 && std::stoul(argv[3])!=mode)continue;
   depth.Fill([&](U x,U y){U i=x+y*w;return Pixel{mode==0?.5f:mode%3==1?(x%23>7?.075f:.85f):mode%3==2?float((i*2654435761u)%29)*.03125f:.25f+float(i%7)*.00001f};});
   vel.Fill([&](U x,U y){U i=x+y*w,r=i*2654435761u; float dx=1.87f,dy=-1.12f;
    if(mode==1)dx=1.375f,dy=0;
    if(mode==2)dx=(r%2?1:-1)*(.25f+float((r>>2)%71)/40),dy=(r%4<2?1:-1)*(.25f+float((r>>9)%11)/8);
    if(mode==3)dx=2.f,dy=.000005f;
    if(mode==4)dx=13.f,dy=-5.5f;
    if(mode==5)dx=float(int(r%5001u)-2500)*.01f,dy=float(int((r>>6)%3301)-1650)*.01f;
    if(mode==6)dx=0,dy=0;
    if(mode==7)dx=1.2f,dy=1.55f;
    if(mode==8)dx=((x+y)%4?1.5f:9.f),dy=((x+y)%4?-.91f:27.f);
    return Pixel{0,0,dx/w,dy/ht};
   });
   U* u=cb.As<U>();float* f=cb.As<float>();std::fill(f,f+1312/4,0.f);
   u[40]=w;u[41]=ht;u[42]=frame;f[80]=1;f[81]=20;f[82]=float(taps);u[90]=1;
   u[89]=frame%2; f[320]=float((w+31)/32);f[321]=float((ht+31)/32);f[322]=frame%2?.85f:0;
   for(U i=0;i<exp.size/4;++i)exp.As<float>()[i]=i==0?.78f:i==3?1.4f:float(i%7);
   draw(0);auto ref=dest.Read(w,ht);dest.Fill([](U,U){return Pixel{-999,-999,-999,-999};});
   draw(1);auto cur=dest.Read(w,ht);if(cur!=ref){size_t errs=0;for(size_t i=0;i<cur.size();++i)errs+=cur[i]!=ref[i];std::fprintf(stderr,"mode=%u taps=%u frame=%u errors=%zu/%zu\n",mode,taps,frame,errs,cur.size());return 1;}
   ++cases;words+=ref.size();
   if(bench){std::vector<double> t[2];for(U rep=0;rep<15;++rep)for(U k=0;k<2;++k){U v=(rep+k)&1;t[v].push_back(draw(v));}
    for(auto& a:t)std::sort(a.begin(),a.end());
    std::printf("%u x %u mode=%u n=%2u | %.1f -> %.1f us (%.3f)\n",w,ht,mode,taps,t[0][7],t[1][7],t[1][7]/t[0][7]);std::fflush(stdout);}
  }vkDestroyQueryPool(h.device,qp,nullptr);std::printf("%llu pairs, %llu exact FP32 color channels.\n",(unsigned long long)cases,(unsigned long long)words);
 }catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}
