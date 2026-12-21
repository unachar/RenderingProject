#include <cstdlib>
#include "harness.inc"
#include "rendering/hizreductionbatch.h"

using U = uint32_t;
using Size = std::array<U, 2>;
static Size Next(Size n) { return {std::max(1u, n[0]/2), std::max(1u, n[1]/2)}; }

template<class Record>
void Submit(Harness& h, Record record)
{
    CALL(vkResetCommandBuffer(h.command, 0));
    auto begin = Struct<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
    CALL(vkBeginCommandBuffer(h.command, &begin));
    record(h.command);
    CALL(vkEndCommandBuffer(h.command));
    auto submit = Struct<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
    submit.commandBufferCount = 1; submit.pCommandBuffers = &h.command;
    CALL(vkQueueSubmit(h.queue, 1, &submit, VK_NULL_HANDLE));
    CALL(vkQueueWaitIdle(h.queue));
}

struct Image
{
    Harness& h;
    VkImage image{};
    VkDeviceMemory memory{};
    std::vector<VkImageView> views;

    Image(Harness& h_, Size size, U mips) : h(h_), views(mips)
    {
        auto im = Struct<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
        im.imageType = VK_IMAGE_TYPE_2D; im.format = VK_FORMAT_R32_SFLOAT;
        im.extent = {size[0], size[1], 1}; im.mipLevels = mips; im.arrayLayers = 1;
        im.samples = VK_SAMPLE_COUNT_1_BIT; im.tiling = VK_IMAGE_TILING_OPTIMAL;
        im.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                   VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        im.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        CALL(vkCreateImage(h.device, &im, nullptr, &image));
        VkMemoryRequirements req{}; vkGetImageMemoryRequirements(h.device, image, &req);
        auto alloc = Struct<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
        alloc.allocationSize = req.size;
        while (alloc.memoryTypeIndex < h.memory.memoryTypeCount && !(req.memoryTypeBits & (1u << alloc.memoryTypeIndex)))
            ++alloc.memoryTypeIndex;
        CALL(vkAllocateMemory(h.device, &alloc, nullptr, &memory));
        CALL(vkBindImageMemory(h.device, image, memory, 0));
        for (U m = 0; m < mips; ++m) {
            auto view = Struct<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
            view.image = image; view.viewType = VK_IMAGE_VIEW_TYPE_2D; view.format = im.format;
            view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, m, 1, 0, 1};
            CALL(vkCreateImageView(h.device, &view, nullptr, &views[m]));
        }
    }
    ~Image() {
        for (auto view : views) vkDestroyImageView(h.device, view, nullptr);
        vkDestroyImage(h.device, image, nullptr); vkFreeMemory(h.device, memory, nullptr);
    }
    void Prepare(VkCommandBuffer command) {
        auto b = Struct<VkImageMemoryBarrier>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER);
        b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED; b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = image; b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, U(views.size()), 0, 1};
        b.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0,
                             0, nullptr, 0, nullptr, 1, &b);
    }
    void Bind(U binding, U mip) {
        VkDescriptorImageInfo info{}; info.imageView = views.at(mip); info.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        auto write = Struct<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
        write.dstSet = h.descriptorSet; write.dstBinding = binding; write.descriptorCount = 1;
        write.descriptorType = h.Kind(binding); write.pImageInfo = &info;
        vkUpdateDescriptorSets(h.device, 1, &write, 0, nullptr);
    }
};
static void Barrier(VkCommandBuffer command, VkAccessFlags src, VkAccessFlags dst)
{
    auto b = Struct<VkMemoryBarrier>(VK_STRUCTURE_TYPE_MEMORY_BARRIER);
    b.srcAccessMask = src; b.dstAccessMask = dst;
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0,
                         1, &b, 0, nullptr, 0, nullptr);
}

static U OldBatch(const std::vector<Size>& dims, U mip)
{
    U b = 1;
    while (b < 4 && mip+b < dims.size() && dims[mip+b-1][0] == 2*dims[mip+b][0] &&
                                           dims[mip+b-1][1] == 2*dims[mip+b][1]) ++b;
    return b;
}

struct Stats { U dispatches{}, tailStages{}; uint64_t texels{}, groupCount{}, srvReads{}; };

static Stats Test(Harness& h, VkPipeline copy, VkPipeline reduce, Size size, U seed, bool fuse, U mipLimit=16)
{
    std::vector<Size> dims{size};
    while (dims.back() != Size{1,1} && dims.size() < mipLimit) dims.push_back(Next(dims.back()));
    std::vector<VkBufferImageCopy> regions;
    std::vector<float> expected;
    U offset = 0;
    for (U m = 0; m < dims.size(); ++m) {
        const auto [w,ht] = dims[m];
        VkBufferImageCopy region{}; region.bufferOffset = expected.size()*4;
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, m, 0, 1}; region.imageExtent = {w,ht,1};
        regions.push_back(region);
        const U start = U(expected.size());
        for (U y=0; y<ht; ++y) for (U x=0; x<w; ++x) {
            if (!m) {
                U v = (x+1)*2654435761u ^ (y+3)*2246822519u ^ seed; v ^= v>>13; v*=3266489917u; v^=v>>16;
                // Patterns with minima on overlapping footprints and last rows/columns.
                float d = seed&1u ? float(v & 65535u)/65536.f : ((x+1==w || y+1==ht) ? .125f : .75f);
                expected.push_back(d);
            } else {
                auto [sw,sh] = dims[m-1];
                // Independent rational footprint: floor(i*N/M) to ceil((i+1)*N/M), exclusive.
                float d = 1;
                for (U sy=y*sh/ht; sy < ((y+1)*sh+ht-1)/ht; ++sy)
                    for (U sx=x*sw/w; sx < ((x+1)*sw+w-1)/w; ++sx)
                        d = std::min(d, expected[offset+sy*sw+sx]);
                expected.push_back(d);
            }
        }
        offset=start;
    }
    Image src(h,size,1), dst(h,size,U(dims.size()));
    Buffer stage,params;
    h.Alloc(stage,expected.size()*4); h.Alloc(params,32); h.Bind(0,params);
    std::memcpy(stage.data,expected.data(),size[0]*size[1]*4);
    Submit(h,[&](auto cmd){
        src.Prepare(cmd); dst.Prepare(cmd);
        vkCmdCopyBufferToImage(cmd,stage.handle,src.image,VK_IMAGE_LAYOUT_GENERAL,1,regions.data());
        VkClearColorValue clear{}; clear.float32[0]=-1.f;
        VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT,0,U(dims.size()),0,1};
        vkCmdClearColorImage(cmd,dst.image,VK_IMAGE_LAYOUT_GENERAL,&clear,1,&range);
        Barrier(cmd,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT);
    });
    Stats s{}; s.texels=expected.size();
    for (U m=0;m<dims.size();) {
        const auto [w,ht]=dims[m]; const auto [sw,sh]=dims[m?m-1:0];
        const auto batch=(m && fuse) ? HiZReduction::PlanBatch(w,ht,U(dims.size())-m)
                                     : HiZReduction::Batch{OldBatch(dims,m),0};
        const U t=m?8:16, gx=(w+t-1)/t,gy=(ht+t-1)/t;
        Require(!batch.IrregularMips || (m && gx==1 && gy==1),"irregular footprint crossed a group");
        if (!m) src.Bind(1,0); else dst.Bind(1,m-1);
        for (U i=0;i<4;++i) dst.Bind(2+i,std::min(m+i,U(dims.size())-1));
        U cb[8]={w,ht,sw,sh,0,U(!m || (2*w==sw && 2*ht==sh)),batch.Mips,batch.IrregularMips};
        std::memcpy(params.data,cb,sizeof(cb));
        Submit(h,[&](auto cmd){
            vkCmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,h.pipelineLayout,0,1,&h.descriptorSet,0,nullptr);
            vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,m?reduce:copy);
            vkCmdDispatch(cmd,gx,gy,1);
            Barrier(cmd,VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_TRANSFER_READ_BIT);
        });
        ++s.dispatches; s.groupCount+=uint64_t(gx)*gy; s.tailStages+=batch.IrregularMips!=0;
        const U numX=(sw==1?1u:2u+(sw&1u)),numY=(sh==1?1u:2u+(sh&1u));
        s.srvReads+=uint64_t(w)*ht*(m?numX*numY:1u);
        m+=batch.Mips;
    }
    Submit(h,[&](auto cmd){
        vkCmdCopyImageToBuffer(cmd,dst.image,VK_IMAGE_LAYOUT_GENERAL,stage.handle,U(regions.size()),regions.data());
        Barrier(cmd,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_HOST_READ_BIT);
    });
    Require(!std::memcmp(stage.data,expected.data(),expected.size()*4),"Hi-Z pyramid differs from CPU rational oracle");
    return s;
}
// Optional ABBA timestamp experiment for isolated copy-plus-reduce dispatches.
// Kept out of correctness gating: on this harness all times are software Vulkan.
static void BenchmarkCopy(Harness& h, VkPipeline before, VkPipeline after, Size n, U mips)
{
    Image input(h,n,1), dst(h,n,mips);
    Buffer params;
    h.Alloc(params,32); h.Bind(0,params);
    const U cb[]={n[0],n[1],n[0],n[1],0u,1u,mips,0u}; std::memcpy(params.data,cb,sizeof(cb));
    input.Bind(1,0);
    for(U i=0;i<4;++i) dst.Bind(2+i,std::min(i,mips-1));
    Submit(h,[&](auto cmd){
        input.Prepare(cmd); dst.Prepare(cmd);
        VkClearColorValue clear{}; clear.float32[0]=.432f;
        VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
        vkCmdClearColorImage(cmd,input.image,VK_IMAGE_LAYOUT_GENERAL,&clear,1,&range);
        Barrier(cmd,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT);
    });
    U count{}; vkGetPhysicalDeviceQueueFamilyProperties(h.physical,&count,nullptr);
    std::vector<VkQueueFamilyProperties> families(count);
    vkGetPhysicalDeviceQueueFamilyProperties(h.physical,&count,families.data());
    const auto family=std::find_if(families.begin(),families.end(),[](auto f){return f.queueFlags&VK_QUEUE_COMPUTE_BIT;});
    Require(family!=families.end() && family->timestampValidBits,"compute timestamps unavailable");
    const uint64_t mask=UINT64_MAX>>(64-family->timestampValidBits);
    VkPhysicalDeviceProperties props{}; vkGetPhysicalDeviceProperties(h.physical,&props);
    auto info=Struct<VkQueryPoolCreateInfo>(VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO);
    info.queryType=VK_QUERY_TYPE_TIMESTAMP; info.queryCount=2;
    VkQueryPool queries{}; CALL(vkCreateQueryPool(h.device,&info,nullptr,&queries));
    constexpr U repeats=4;
    std::array<std::vector<double>,2> times;
    for(U turn=0;turn<20;++turn){
        const U i=std::array<U,4>{0,1,1,0}[turn%4];
        Submit(h,[&](auto cmd){
            vkCmdResetQueryPool(cmd,queries,0,2);
            vkCmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,h.pipelineLayout,0,1,&h.descriptorSet,0,nullptr);
            vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,i?after:before);
            vkCmdWriteTimestamp(cmd,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,queries,0);
            for(U j=0;j<repeats;++j){
                vkCmdDispatch(cmd,(n[0]+15)/16,(n[1]+15)/16,1);
                Barrier(cmd,VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_SHADER_WRITE_BIT);
            }
            vkCmdWriteTimestamp(cmd,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,queries,1);
        });
        uint64_t ticks[2]{};
        CALL(vkGetQueryPoolResults(h.device,queries,0,2,sizeof(ticks),ticks,sizeof(ticks[0]),VK_QUERY_RESULT_64_BIT));
        if(turn>=4) times[i].push_back(double((ticks[1]-ticks[0])&mask)*double(props.limits.timestampPeriod)/(1000.0*repeats));
    }
    vkDestroyQueryPool(h.device,queries,nullptr);
    double median[2]={};
    for(int i=0;i<2;++i) {
        auto& v=times[i]; std::sort(v.begin(),v.end()); median[i]=(v[3]+v[4])*.5;
    }
    std::printf("Software copy %ux%u, %u mips: %.1f -> %.1f us, ratio %.3f (ABBA median)\n",
                n[0],n[1],mips,median[0],median[1],median[1]/median[0]);
}

int main()
{
    try {
        Harness h; h.Init();
        auto copy=h.Compile("HiZCopyCS.spv","main"),reduce=h.Compile("HiZReduceCS.spv","main");
        auto reference=h.Compile("reference.spv","main");
        auto oldCopy=h.Compile("referenceCopy.spv","main");
        const char* const benchmark=std::getenv("HIZ_BENCH_COPY");
        if(benchmark && std::string(benchmark)=="1"){
            for(auto n:{Size{1920,1080},{1280,720},{960,540},{959,539},{600,300},{602,302}}) {
                std::vector<Size> dims{n}; for(U i=1;i<4;++i) dims.push_back(Next(dims.back()));
                BenchmarkCopy(h,oldCopy,copy,n,OldBatch(dims,0));
            }
        }
        uint64_t words=0; U cases=0, saved=0,used=0;
        auto compare=[&](Size n,U seed,U limit) {
            const auto a=Test(h,oldCopy,reference,n,seed,false,limit),b=Test(h,copy,reduce,n,seed,true,limit);
            Require(b.dispatches<=a.dispatches && b.groupCount<=a.groupCount && b.srvReads<=a.srvReads,"work grew");
            if(n[0]>=500) std::printf("%ux%u: %u -> %u dispatches, %llu -> %llu source depth reads\n",
                n[0],n[1],a.dispatches,b.dispatches,(unsigned long long)a.srvReads,(unsigned long long)b.srvReads);
            words+=b.texels; ++cases; saved+=a.dispatches-b.dispatches; used+=b.tailStages;
        };
        for(U w=1;w<=17;++w)for(U hgt=1;hgt<=17;++hgt) compare({w,hgt},w*31u+hgt,16);
        for (Size n:{Size{1,257},{257,1},{31,127},{131,67},{256,256},{600,300},{960,540},{1280,720},{1920,1080}})
            compare(n,73,16);
        for(U limit=1;limit<=8;++limit)compare({71,33},91,limit);
        for(U limit=1;limit<=4;++limit) {
            compare({64,32},limit,limit); // cap each copy-batch length on exact halves
            compare({46,32},limit+7,limit); // partially populated group and odd intermediate
        }
        Require(saved>0 && used>0,"tail path not exercised");
        std::printf("PASS: %u cases, %llu depth texels (every mip) bit-identical to oracle on both schedules; "
                    "%u dispatches avoided.\n",cases,(unsigned long long)words,saved);
    } catch(const std::exception& e) { std::fprintf(stderr,"%s\n",e.what()); return 1; }
}
