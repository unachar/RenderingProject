// Production GPUOcclusionCS before/after dispatch; real R32 mip chain and instance buffers.
#include "harness.inc"
#include <chrono>
#include <cstdlib>
using U=uint32_t;
using U2=std::array<U,2>;
struct Pyramid {
    Harness& h; VkImage img{};VkImageView view{};VkDeviceMemory mem{};
    unsigned w,hgt,levels;
    Pyramid(Harness& owner,U width,U height,U kind):h(owner),w(width),hgt(height),levels(1) {
        for(U n=std::max(w,hgt);n>1;n>>=1)++levels;
        std::vector<float> values; std::vector<VkBufferImageCopy> copies;
        for(U m=0;m<levels;++m){
            const U W=std::max(1u,w>>m),H=std::max(1u,hgt>>m);
            VkBufferImageCopy c{}; c.bufferOffset=values.size()*4; c.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,m,0,1};
            c.imageExtent={W,H,1};copies.push_back(c);
            for(U y=0;y<H;++y)for(U x=0;x<W;++x){
                U k=(x*1779033703u+y*526799173u+m*1140071489u); k^=k>>17;
                float v=kind==0?.02f:kind==1?.88f:kind==2?float(k%33)/32.f:((x/8+y/4)%3==0?.05f:.9f);
                if(kind==4){
                    switch(k%13){
                        case 0:v=std::numeric_limits<float>::infinity();break;
                        case 1:v=-std::numeric_limits<float>::infinity();break;
                        case 2:v=std::numeric_limits<float>::quiet_NaN();break;
                        case 3:v=std::nextafter(.5f,1.f);break;
                        case 4:v=2.f;break; case 5:v=-0.f;break; default:v=.625f;
                    }
                }
                values.push_back(v);
            }
        }
        auto ci=Struct<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
        ci.imageType=VK_IMAGE_TYPE_2D;ci.format=VK_FORMAT_R32_SFLOAT;ci.extent={w,hgt,1};ci.mipLevels=levels;ci.arrayLayers=1;
        ci.samples=VK_SAMPLE_COUNT_1_BIT;ci.tiling=VK_IMAGE_TILING_OPTIMAL;
        ci.usage=VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT;ci.initialLayout=VK_IMAGE_LAYOUT_UNDEFINED;
        CALL(vkCreateImage(h.device,&ci,nullptr,&img));
        VkMemoryRequirements req{};vkGetImageMemoryRequirements(h.device,img,&req);
        auto ai=Struct<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);ai.allocationSize=req.size;
        while(ai.memoryTypeIndex<h.memory.memoryTypeCount && !(req.memoryTypeBits&(1u<<ai.memoryTypeIndex)))++ai.memoryTypeIndex;
        Require(ai.memoryTypeIndex<h.memory.memoryTypeCount,"image allocation");CALL(vkAllocateMemory(h.device,&ai,nullptr,&mem));
        CALL(vkBindImageMemory(h.device,img,mem,0));
        auto vi=Struct<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
        vi.image=img;vi.viewType=VK_IMAGE_VIEW_TYPE_2D;vi.format=ci.format;vi.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,levels,0,1};
        CALL(vkCreateImageView(h.device,&vi,nullptr,&view));
        Buffer stage;h.Alloc(stage,4*values.size());std::memcpy(stage.data,values.data(),stage.size);
        CALL(vkResetCommandBuffer(h.command,0));auto bi=Struct<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
        CALL(vkBeginCommandBuffer(h.command,&bi));
        auto b=Struct<VkImageMemoryBarrier>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER);b.image=img;b.subresourceRange=vi.subresourceRange;
        b.srcQueueFamilyIndex=b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        b.oldLayout=VK_IMAGE_LAYOUT_UNDEFINED;b.newLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;b.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(h.command,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,1,&b);
        vkCmdCopyBufferToImage(h.command,stage.handle,img,b.newLayout,U(copies.size()),copies.data());
        b.oldLayout=b.newLayout;b.newLayout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;b.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;b.dstAccessMask=VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(h.command,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,0,nullptr,0,nullptr,1,&b);
        CALL(vkEndCommandBuffer(h.command));auto sub=Struct<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
        sub.commandBufferCount=1;sub.pCommandBuffers=&h.command;CALL(vkQueueSubmit(h.queue,1,&sub,VK_NULL_HANDLE));CALL(vkQueueWaitIdle(h.queue));
        VkDescriptorImageInfo info{VK_NULL_HANDLE,view,b.newLayout};auto up=Struct<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
        up.dstSet=h.descriptorSet;up.dstBinding=6;up.descriptorCount=1;up.descriptorType=VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;up.pImageInfo=&info;
        vkUpdateDescriptorSets(h.device,1,&up,0,nullptr);
    }
    ~Pyramid(){vkDestroyImageView(h.device,view,nullptr);vkDestroyImage(h.device,img,nullptr);vkFreeMemory(h.device,mem,nullptr);}
};
using U4=std::array<U,4>;using F4=std::array<float,4>;
struct Params {
    float view[16]{},proj[16]{},prev[16]{};
    U slots{},meshes{},groups{},levels{},occ{},lod{},reset{},force{};
    float bias{},lbias{},size[2]{};
    U mips{},debug{},native{},pad{};
};
struct Instance {
    float world[16]{}, oldWorld[16]{};
    U mesh{},material{},flags{},entity{};
    F4 center{},extents{},lc{},le{},dist{};
    U group{},asset{},pad[2]{};
    F4 emiss{},science{};
};
static_assert(sizeof(Instance)==272 && sizeof(Params)==256);
int main(){
  try{
    Harness h;h.Init();constexpr U N=16384, G=16;
    Buffer cb,ins,frust,geo,result,hist,stats,events;
    h.Alloc(cb,sizeof(Params));h.Bind(0,cb);h.Alloc(ins,N*sizeof(Instance));h.Bind(1,ins);
    h.Alloc(frust,N*4);h.Bind(2,frust);h.Alloc(geo,G*16);h.Bind(3,geo);h.Bind(4,geo);h.Bind(5,geo);
    h.Alloc(result,(N+16)*16);h.Bind(7,result);h.Alloc(hist,(N+16)*16);h.Bind(8,hist);
    h.Alloc(stats,20*4);h.Bind(9,stats);h.Alloc(events,N*4);h.Bind(10,events);
    std::array<VkPipeline,4> p{};U j=0;for(auto name:{"old","new","old-count","new-count"})p[j++]=h.Compile((std::string(name)+".spv").c_str(),"main");
    uint64_t words=0,original=0,reduced=0;std::array<uint64_t,5> reasons{};
    std::vector<U4> before(N+16),refRes(N+16),refHist(N+16);std::array<U,20> refStats{};
    for(U i=0;i<G;++i)geo.As<U4>()[i]={0,3,0,U(i!=15)};
    for(U kind=0;kind<5;++kind){
        Pyramid pyramid(h,257,127,kind);
        for(U f=0;f<18;++f){
            Params c{};for(U m:{0u,5u,10u,15u})c.view[m]=c.proj[m]=c.prev[m]=1;
            c.slots=f<5?N:std::array<U,8>{0,1,63,64,65,1023,N-9,N}[f%8];
            c.meshes=G;c.occ=f!=0 && f!=4;c.reset=f%7==0;c.native=f>=5 && f%2;
            c.bias=f%3==0?0.f:.01f;c.size[0]=257;c.size[1]=127;c.mips=f==15?1:pyramid.levels;
            *cb.As<Params>()=c;
            for(U i=0;i<N;++i){
                Instance x{};U k=i*2654435761u+f*193u;k^=k>>15;
                for(U m:{0u,5u,10u,15u})x.world[m]=x.oldWorld[m]=1;
                x.center={float(int(k%195)-97)/100.f,float(int((k>>9)%195)-97)/100.f,
                          f==2?.1f:f==3?.8f:.01f+float((k>>12)%980)/1000.f,0};
                x.extents={.006f,.009f,.002f,0};x.mesh=i%10;x.entity=i+7;x.flags=5;x.group=i%11;
                if(f>=5){
                    if((k&3u)==0)x.flags=0;
                    if(i%13==0)x.flags|=8;
                    if(i%11==0)x.flags|=16;
                    if(i%17==0){x.flags|=32;x.dist[3]=1;x.world[12]=3;x.oldWorld[12]=3;}
                    if(i%19==0)x.oldWorld[3]=4;
                    if(i%7==0)x.mesh=15;
                    if(i%29==0)x.mesh=16;
                    if(i%23==0)x.center[2]=0;
                }
                ins.As<Instance>()[i]=x;
                frust.As<U>()[i]=f==4?0u:U(f<5 || i%6!=0);
                before[i]={i+135,(i%3)?x.entity:~x.entity,x.mesh,x.group};
            }
            for(U i=N;i<N+16;++i)before[i]={11,22,33,44};
            for(U v=0;v<4;++v){
                h.Fill(result,0xce);std::memcpy(hist.data,before.data(),hist.size);
                h.Fill(events,0);
                for(U i=0;i<20;++i)stats.As<U>()[i]=0xffd00000u+i;
                h.Dispatch({{p[v],N/64}});
                if(!v){std::copy_n(result.As<U4>(),N+16,refRes.begin());std::copy_n(hist.As<U4>(),N+16,refHist.begin());std::copy_n(stats.As<U>(),20,refStats.begin());}
                else Require(!std::memcmp(result.data,refRes.data(),result.size)&&!std::memcmp(hist.data,refHist.data(),hist.size)&&
                             !std::memcmp(stats.data,refStats.data(),stats.size),"result/history/counters changed");
                for(U i=0;i<N;++i){
                    auto n=events.As<U>()[i];if(v<2)Require(!n,"instrumentation in plain shader");
                    else if(v==2)original+=n;else {Require(n==U(i<c.slots && refRes[i][3]!=0u),"packed atomic count mismatch");reduced+=n;}
                }
            }
            U last=0;for(U i=0;i<c.slots;++i){auto reason=refRes[i][3];Require(reason<5,"reason out of range");++reasons[reason];last+=reason>0;}
            Require(refStats[0]-0xffd00000u==last,"total counter mismatch");
            for(U i=c.slots;i<N+16;++i)Require(refRes[i][0]==0xcecececeu && refHist[i]==before[i],"out of slots write");
            words+=8*(N+16)+20;
            if(std::getenv("OCCLUSION_BENCH") && f<5 && kind==2){
                std::vector<double> t[2],ratio;
                for(U i=0;i<45;++i)for(U q=0;q<2;++q){
                    U v=(i+q)%2;auto a=std::chrono::steady_clock::now();h.Dispatch({{p[v],N/64}});auto b=std::chrono::steady_clock::now();
                    if(i>=5)t[v].push_back(std::chrono::duration<double,std::micro>(b-a).count());
                }
                for(U i=0;i<t[0].size();++i)ratio.push_back(t[1][i]/t[0][i]);
                std::sort(ratio.begin(),ratio.end());for(auto& times:t)std::sort(times.begin(),times.end());
                std::printf("fixture %u: %.1f -> %.1f us; paired %.3f (plain software submit+wait)\n",f,t[0][20],t[1][20],ratio[20]);
            }
        }
    }
    Require(original>reduced && *std::min_element(reasons.begin(),reasons.end())>0,"fixtures missed a visibility reason or savings");
    std::printf("90 full dispatch cases; %llu output/history/stat words matched; %llu -> %llu shared atomics\n",(unsigned long long)words,(unsigned long long)original,(unsigned long long)reduced);
  }catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}
