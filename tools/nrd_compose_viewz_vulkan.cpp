// Real R32 linear-depth image, R8/R16 UNORM NRD-style inputs and production Compose kernels; software only.
#include "harness.inc"
#include <bit>
#include <cmath>
using U=uint32_t;
#include "image.inc"
struct Constants {
    float inverse[16],sun[4];U extent[4];float distances[4];struct {U x,y,z,w;} Features;
    float worldToView[16],jitter[4],stability[4];
};
static_assert(sizeof(Constants)==224);
static bool UseViewZ(const Constants& constants,float range){
    struct {float Range;} nrdFrame{range};
    #include "range.inc"
}
int main(){try{
    constexpr U W=113,H=67,N=W*H;
    Harness h;h.Init();Buffer cb,depth,read;h.Alloc(cb,sizeof(Constants));h.Alloc(depth,N*4);h.Alloc(read,N*4);
    Image z(h,W,H,1,VK_FORMAT_R32_SFLOAT),guide(h,W,H,1,VK_FORMAT_R32_SFLOAT),
        sh(h,W,H,1,VK_FORMAT_R8_UNORM),ao(h,W,H,1,VK_FORMAT_R16_UNORM),vis(h,W,H,1,VK_FORMAT_R16G16_SFLOAT);
    h.Bind(0,cb);sh.Bind(h.descriptorSet,2);ao.Bind(h.descriptorSet,3);
    Submit(h,[&](auto cmd){for(auto* im:{&z,&guide,&sh,&ao,&vis})im->Prepare(cmd);Sync(cmd);sh.Clear(cmd,.37f);ao.Clear(cmd,.82f);Sync(cmd);});
    auto dispatch=[&](VkPipeline p,Image& input,Image& output,bool clear){
        input.Bind(h.descriptorSet,1);output.Bind(h.descriptorSet,4);
        Submit(h,[&](auto cmd){if(clear)output.Clear(cmd,.125f);Sync(cmd);
            vkCmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,h.pipelineLayout,0,1,&h.descriptorSet,0,nullptr);
            vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,p);vkCmdDispatch(cmd,(W+7)/8,(H+7)/8,1);Sync(cmd);
            auto region=output.Region();vkCmdCopyImageToBuffer(cmd,output.im,VK_IMAGE_LAYOUT_GENERAL,read.handle,1,&region);Sync(cmd);});};
    uint64_t fast=0,fallback=0,edges=0;
    for(const std::string mode:{"prod","strict"}){
      auto gp=h.Compile((mode+"guide.spv").c_str(),"Guide");std::array<std::array<VkPipeline,2>,3> pipes{};
      U p=0;for(const std::string entry:{"ComposeShadow","ComposeAmbient","ComposeVisibility"}){
        for(U v=0;v<2;v++)pipes[p][v]=h.Compile((mode+(v?"new":"old")+entry+".spv").c_str(),entry.c_str());
        ++p;}
      for(U scene=0;scene<10;scene++){
        auto& c=*cb.As<Constants>();c={};c.extent[0]=W;c.extent[1]=H;
        // Identity/orthographic, perspective, translated oblique transforms, deep reverse-Z and singular clip.
        for(U k=0;k<4;k++){c.inverse[k*5]=1;c.worldToView[k*5]=1;}
        float shift=float(scene)*.0135f;
        if(scene){c.inverse[0]=1.3f+shift;c.inverse[5]=.7f+shift;c.inverse[10]=2.3f;
            c.inverse[2]=shift+.02f;c.inverse[6]=shift-.04f;c.inverse[8]=.001f;c.inverse[9]=-.2f;
            c.worldToView[8]=.23f;c.worldToView[9]=-.08f;c.worldToView[10]=.966f;c.worldToView[11]=float(scene%3)*1200.0f;}
        if(scene%3==1){c.inverse[14]=1.f;c.inverse[15]=.04f;c.inverse[11]=.01f;}
        if(scene%3==2){c.inverse[14]=8.f;c.inverse[15]=0;c.inverse[11]=1.f;}
        if(scene==6){c.inverse[10]=850000.f;c.inverse[11]=100000.f;}
        if(scene==7){c.inverse[14]=0;c.inverse[15]=0;}
        for(U i=0;i<N;i++){
            const U x=(i+317u*scene)*2654435761u;float d=float((x^(x>>16))%65537u)/65536.f;
            switch(i%41){case 0:d=0;break;case 1:d=-0.f;break;case 2:d=-.05f;break;case 3:d=1;break;
                case 4:d=std::bit_cast<float>(1u);break;case 5:d=std::numeric_limits<float>::quiet_NaN();break;default:break;}
            depth.As<float>()[i]=d;
        }
        Submit(h,[&](auto cmd){Sync(cmd);auto r=z.Region();vkCmdCopyBufferToImage(cmd,depth.handle,z.im,VK_IMAGE_LAYOUT_GENERAL,1,&r);Sync(cmd);});
        dispatch(gp,z,guide,false);
        std::vector<float> ranges={1.f,50000.f,999999.9375f,1000000.f,1000000.0625f,3e7f,0.f,-0.f,-1.f,
                                   std::numeric_limits<float>::infinity(),std::numeric_limits<float>::quiet_NaN()};
        for(U i:{27u,2289u,6711u}){
            float q=read.As<float>()[i];if(!std::isfinite(q)||q<=0||q>1e6f)continue;
            for(float t:{std::nextafter(q,0.f),q,std::nextafter(q,std::numeric_limits<float>::infinity())})ranges.push_back(t);
            ++edges;
        }
        for(float range:ranges){
          c.Features.z=1u|((scene&1u)*2u);const bool use=UseViewZ(c,range);c.Features.w=std::bit_cast<U>(range);
          for(auto ps:pipes){std::vector<U> before(N);
            dispatch(ps[0],z,vis,true);std::memcpy(before.data(),read.data,N*4);
            if(use)c.Features.z|=4u;
            dispatch(ps[1],use?guide:z,vis,true);c.Features.z&=~4u;
            for(U i=0;i<N;i++)if(before[i]!=read.As<U>()[i]){
                std::fprintf(stderr,"mismatch %s scene=%u range=%08x pixel=%u guide=%d depth=%g old=%08x new=%08x\n",
                    mode.c_str(),scene,std::bit_cast<U>(range),i,use,depth.As<float>()[i],before[i],read.As<U>()[i]);
                return 2;}
            (use?fast:fallback)+=N;}}
      }
    }
    Require(fast&&fallback&&edges>20,"insufficient coverage");
    std::printf("PASS %llu direct guide, %llu raw-depth fallback RG16F pixels; %llu boundary triplets (ULP-1, equal, ULP+1).\n",
        (unsigned long long)fast,(unsigned long long)fallback,(unsigned long long)edges);
}catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}}
