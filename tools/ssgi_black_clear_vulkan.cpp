// Shader trace, layered resolve and constant clear on real typed GPU images.
#include "ssgi_images.inc"

struct Counters{uint64_t cases{},black{},bytes{},lit{},traceGroups{};};
struct Kernels{VkPipeline direct,array,resolve;};
void Run(Harness& h,const std::array<VkDescriptorSet,3>& sets,Kernels p,VkFormat format,U w,U ht,Counters& total){
    U dw=(w+3)/4,dh=(ht+3)/4,gx=(w+7)/8,gy=(ht+7)/8,lanes=gx*gy*64;
    Image depth(h,dw,dh,16,VK_FORMAT_R32_SFLOAT),normal(h,dw,dh,16,VK_FORMAT_R16G16B16A16_SFLOAT);
    Image light(h,dw,dh,16,format),layer(h,dw,dh,16,format);
    Image direct(h,w,ht,1,format),resolved(h,w,ht,1,format),black(h,w,ht,1,format);
    Buffer cb,order,upload,read;h.Alloc(cb,sizeof(Params));h.Alloc(order,lanes*4);h.Alloc(upload,normal.Bytes());h.Alloc(read,direct.Bytes()*3);
    for(U i=0;i<3;++i){h.descriptorSet=sets[i];h.Bind(0,cb);h.Bind(4,order);
        (i==2?layer:depth).Bind(sets[i],1);normal.Bind(sets[i],2);light.Bind(sets[i],3);(i==0?direct:i==1?layer:resolved).Bind(sets[i],5);}
    Submit(h,[&](auto cmd){for(const auto img:{&depth,&normal,&light,&layer,&direct,&resolved,&black})img->Prepare(cmd);Sync(cmd);});
    for(U mode=0;mode<5;++mode)for(U hist=0;hist<2;++hist)for(float power:{0.f,-0.f,.45f,3.f}){
        Params& c=*cb.As<Params>();c={};c.extent[0]=w;c.extent[1]=ht;c.extent[2]=dw;c.extent[3]=dh;c.effects[2]=power;c.effects[3]=float(hist);
        for(U i=0;i<lanes;++i){U slot=i%64,tile=i/64,local=mode&1?((slot*29+7)%64):slot;
            U x=(tile%gx)*8+local%8,y=(tile/gx)*8+local/8;order.As<U>()[i]=(x<w&&y<ht)?y*w+x:~0u;}
        for(U i=0;i<depth.Bytes()/4;++i){
            U v=(i+mode*71+15)*2654435761u;float d=.44f+.055f*float(v%61u)/61.f;
            if(mode==1&&i%3==1)d=0;
            if(mode==2)d=0;
            if(mode==4&&i%7==3)d=std::numeric_limits<float>::quiet_NaN();
            upload.As<float>()[i]=d;
        }
        Submit(h,[&](auto cmd){auto r=depth.Region();vkCmdCopyBufferToImage(cmd,upload.handle,depth.im,VK_IMAGE_LAYOUT_GENERAL,1,&r);Sync(cmd);});
        Submit(h,[&](auto cmd){
            VkImageSubresourceRange ar{VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,16},full{VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
            VkClearColorValue n{{.65f,.5f,.85f,1.f}};
            if(mode==3){n.float32[0]=n.float32[1]=n.float32[2]=.5f;} // zero-length normals
            vkCmdClearColorImage(cmd,normal.im,VK_IMAGE_LAYOUT_GENERAL,&n,1,&ar);
            // This is exactly the first-frame population of the deinterleaved light array.
            light.Clear(cmd,hist?.75f:0.f);
            for(auto image:{&layer,&direct,&resolved,&black})image->Clear(cmd,.27f);
            Sync(cmd);
            auto draw=[&](U i,VkPipeline pipe,U x,U y){vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,pipe);
              vkCmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,h.pipelineLayout,0,1,&sets[i],0,nullptr);vkCmdDispatch(cmd,x,y,1);};
            draw(0,p.direct,gx,gy);draw(1,p.array,gx,gy);Sync(cmd);draw(2,p.resolve,gx,gy);
            VkClearColorValue opaque{{0.f,0.f,0.f,1.f}};vkCmdClearColorImage(cmd,black.im,VK_IMAGE_LAYOUT_GENERAL,&opaque,1,&full);
            Sync(cmd);U off=0;for(auto image:{&direct,&resolved,&black}){auto r=image->Region();r.bufferOffset=off;
                vkCmdCopyImageToBuffer(cmd,image->im,VK_IMAGE_LAYOUT_GENERAL,read.handle,1,&r);off+=image->Bytes();}Sync(cmd);
        });
        U bytes=direct.Bytes();auto* ptr=read.As<uint8_t>();bool eligible=!hist||power==0.f;
        Require(!std::memcmp(ptr,ptr+bytes,bytes),"direct/layered trace mismatch");
        if(eligible){
            Require(!std::memcmp(ptr,ptr+2*bytes,bytes),"clear differs from reference RGBA");
            total.bytes+=uint64_t(bytes)*2;total.traceGroups+=uint64_t(gx)*gy*2;++total.black;
        }else if(std::memcmp(ptr,ptr+2*bytes,bytes))++total.lit;
        ++total.cases;
    }
}
int main(){try{Harness h;h.Init();std::array<VkDescriptorSet,3>sets{h.descriptorSet};
    for(U i=1;i<3;++i){auto da=Struct<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
      da.descriptorPool=h.descriptorPool;da.descriptorSetCount=1;da.pSetLayouts=&h.layout;CALL(vkAllocateDescriptorSets(h.device,&da,&sets[i]));}
    Counters ct;for(U fmt=0;fmt<2;++fmt){std::string ext=fmt?"-rgba16f.spv":"-rgba8.spv";
      auto get=[&](const char* s){return h.Compile((s+ext).c_str(),"main");};Kernels p{get("direct"),get("array"),get("resolve")};
      for(auto wh:{std::array<U,2>{1,1},{1,35},{23,1},{6,7},{8,8},{9,13},{11,16},{32,33},{83,121},{157,99}})
        Run(h,sets,p,fmt?VK_FORMAT_R16G16B16A16_SFLOAT:VK_FORMAT_R8G8B8A8_UNORM,wh[0],wh[1],ct);}
    Require(ct.lit>30,"positive control never produced GI");
    std::printf("%llu joint direct/layered cases, %llu eligible clears, %llu typed output bytes exact, %llu nonblack control frames. "
                "%llu legacy trace groups represented across both routes.\n",(unsigned long long)ct.cases,(unsigned long long)ct.black,
               (unsigned long long)ct.bytes,(unsigned long long)ct.lit,(unsigned long long)ct.traceGroups);
}catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}}
