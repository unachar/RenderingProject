// Actual R32F/RGBA16F geometry, old geometry compute, layered capture and both game output formats.
#include "typed_images.inc"
struct Metrics {uint64_t cases{},bytes{},lit{};};
static void RunCase(Harness& h,const std::array<VkDescriptorSet,3>& sets,const std::array<VkPipeline,5>& ps,
                    U w,U height,VkFormat format,bool bench,Metrics& stats){
 const U dw=(w+3)/4,dh=(height+3)/4;
 Image z(h,w,height,1,VK_FORMAT_R32_SFLOAT),n(h,w,height,1,VK_FORMAT_R16G16B16A16_SFLOAT),
       layerZ(h,dw,dh,16,VK_FORMAT_R32_SFLOAT),layerN(h,dw,dh,16,VK_FORMAT_R16G16B16A16_SFLOAT),
       light(h,dw,dh,16,format),old(h,w,height,1,format),now(h,w,height,1,format);
 const U normOffset=(z.Bytes()+7u)&~7u,lightOffset=normOffset+n.Bytes();
 Buffer cb,up,read;h.Alloc(cb,sizeof(Params));h.Alloc(up,lightOffset+light.Bytes());h.Alloc(read,old.Bytes()*2u);
 for(U i=0;i<3;++i){h.descriptorSet=sets[i];h.Bind(0,cb);(i==1?layerZ:z).Bind(sets[i],1);(i==1?layerN:n).Bind(sets[i],2);
   light.Bind(sets[i],3);(i==0?layerZ:(i==1?old:now)).Bind(sets[i],4);layerN.Bind(sets[i],5);light.Bind(sets[i],6);}
 auto dispatch=[&](VkCommandBuffer cmd,U set,U index){vkCmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,h.pipelineLayout,0,1,&sets[set],0,nullptr);
   vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,ps[index]);vkCmdDispatch(cmd,set?(w+7)/8:(dw+7)/8,set?(height+7)/8:(dh+7)/8,set?1:16);};
 Submit(h,[&](auto cmd){for(auto im:{&z,&n,&layerZ,&layerN,&light,&old,&now})im->Prepare(cmd);Sync(cmd);});
 for(U scene=0;scene<6;++scene){
   auto* zs=up.As<float>();auto ns=reinterpret_cast<uint16_t*>(up.As<uint8_t>()+normOffset);
   auto ls=up.As<uint8_t>()+lightOffset; // Field samples copied as raw half bits: retain signed zero and subnorms.
   for(U y=0;y<height;++y)for(U x=0;x<w;++x){U i=x+w*y,k=(i+179*scene+17)*2654435761u;
     zs[i]=scene==3?0.f:scene==0?.5f:(scene==2&&(x+y)%5==0?0.f:.63f+float((k>>7)%59)*.00089f);
     ns[4*i]=scene==5?uint16_t((k&1)?0x8001:0x0001):scene==0?0x3800:uint16_t(0x2ff0+((k>>5)%2600));
     ns[4*i+1]=scene==5?uint16_t((k&2)?0x7e07:0x7c00):scene==0?0x3800:uint16_t(0x3000+((k>>12)%2049));
     ns[4*i+2]=scene==4?0:scene==5?uint16_t((k&4)?0x3c00:0x3555):0x3b33;ns[4*i+3]=0x3c00;}
   if(format==VK_FORMAT_R8G8B8A8_UNORM){for(U i=0;i<light.Bytes();++i)ls[i]=uint8_t((i*197u+19u)%255);}
   else{auto x=reinterpret_cast<uint16_t*>(ls);for(U i=0;i<light.Bytes()/2;++i)x[i]=uint16_t(0x2c00+((i*173u)%0x1500u));}
   auto& c=*cb.As<Params>();c={};c.extent[0]=w;c.extent[1]=height;c.extent[2]=dw;c.extent[3]=dh;c.effects[2]=1.25f;c.effects[3]=1;
   Submit(h,[&](auto cmd){for(auto im:{&z,&n,&light}){auto r=im->Region();r.bufferOffset=im==&z?0:im==&n?normOffset:lightOffset;
      vkCmdCopyBufferToImage(cmd,up.handle,im->im,VK_IMAGE_LAYOUT_GENERAL,1,&r);}Sync(cmd);});
   for(U b=0;b<2;++b){
     c.flags[0]=b;
     Submit(h,[&](auto cmd){old.Clear(cmd,.23f);now.Clear(cmd,.27f);Sync(cmd);
       dispatch(cmd,0,0);Sync(cmd);dispatch(cmd,1,1+b);dispatch(cmd,2,3+b);Sync(cmd);
       U offset=0;for(auto im:{&old,&now}){auto r=im->Region();r.bufferOffset=offset;offset+=im->Bytes();
         vkCmdCopyImageToBuffer(cmd,im->im,VK_IMAGE_LAYOUT_GENERAL,read.handle,1,&r);}Sync(cmd);});
     auto* data=read.As<uint8_t>();Require(!std::memcmp(data,data+old.Bytes(),old.Bytes()),"typed output mismatch");
     for(U i=0;i<w*height;++i){if(format==VK_FORMAT_R8G8B8A8_UNORM){Require(data[4*i+3]==255,"byte alpha");stats.lit+=data[4*i]!=0;}
       else{auto vals=read.As<uint16_t>();Require(vals[4*i+3]==0x3c00,"half alpha");stats.lit+=vals[4*i]!=0;}}
     ++stats.cases;stats.bytes+=old.Bytes();
     if(bench&&scene<5){double ms[2];std::vector<double> ratio;
       for(U j=0;j<15;++j){for(U k=0;k<2;++k){U v=(j+k)%2;auto start=std::chrono::steady_clock::now();Submit(h,[&](auto cmd){
         if(!v){dispatch(cmd,0,0);Sync(cmd);}dispatch(cmd,v?2:1,v?3+b:1+b);Sync(cmd);});
         ms[v]=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-start).count();}
         if(j>=4)ratio.push_back(ms[1]/ms[0]);}std::sort(ratio.begin(),ratio.end());
       std::printf("typed %uB scene%u bin%u, direct/(geometry+trace) paired %.3f\n",old.bpp,scene,b,ratio[5]);std::fflush(stdout);}
   }
 }
}
int main(){try{Harness h;h.Init();std::array<VkDescriptorSet,3> sets{h.descriptorSet};for(U i=1;i<3;++i){
 auto da=Struct<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);da.descriptorPool=h.descriptorPool;da.descriptorSetCount=1;
 da.pSetLayouts=&h.layout;CALL(vkAllocateDescriptorSets(h.device,&da,&sets[i]));}
 Metrics m;for(U f=0;f<2;++f){auto format=f?VK_FORMAT_R16G16B16A16_SFLOAT:VK_FORMAT_R8G8B8A8_UNORM;
  std::string suf=f?"-rgba16f.spv":"-rgba8.spv";std::array<VkPipeline,5> ps;
  U i=0;for(auto s:{"geom","lid","lbin","sid","sbin"})ps[i++]=h.Compile((s+suf).c_str(),"main");
  for(auto dims:{std::array<U,2>{1,1},{3,17},{33,1},{8,8},{9,13},{63,32},{127,81}})RunCase(h,sets,ps,dims[0],dims[1],format,false,m);
  if(std::getenv("SSGI_SOURCE_BENCH"))RunCase(h,sets,ps,319,181,format,true,m);
 }
 Require(m.lit>0,"no contributing pixels");std::printf("%llu typed GPU cases, %llu RGBA8/16F bytes identical (%llu nonblack).\n",
   (unsigned long long)m.cases,(unsigned long long)m.bytes,(unsigned long long)m.lit);
}catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}}
