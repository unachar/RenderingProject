// Optional CPU Vulkan graphics fixture. Run test_field_fullscreen_ps.py --vulkan.
#include <vulkan/vulkan.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <vector>

namespace
{
constexpr uint32_t W=24,H=20;
using F4=std::array<float,4>;
using U4=std::array<uint32_t,4>;
using Mat=std::array<F4,4>;
constexpr std::array<VkFormat,7> Formats{VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R16G16B16A16_SFLOAT,
    VK_FORMAT_R32_SFLOAT,VK_FORMAT_R16G16B16A16_SFLOAT,VK_FORMAT_R8G8B8A8_UNORM,
    VK_FORMAT_R16G16B16A16_SFLOAT,VK_FORMAT_D32_SFLOAT};
constexpr std::array<unsigned,7> Bpp{4,8,4,8,4,8,4};
constexpr float OpenDepth=.01f, OccluderDepth=.09f;
struct Constants { Mat view, projection, inverse; std::array<F4,6> data; U4 program; };
struct Sphere { F4 a,b; U4 meta; };
static_assert(sizeof(Constants)==304 && sizeof(Sphere)==48);

void Require(bool ok,const char* why) { if(!ok) throw std::runtime_error(why); }
#define V(call) Require((call)==VK_SUCCESS,#call)
template<class T> T Vk(VkStructureType type) { T t{}; t.sType=type; return t; }

Mat Transposed(const Mat& rows) {
    Mat t{};
    for(size_t r=0;r<4;++r) for(size_t c=0;c<4;++c) t[r][c]=rows[c][r];
    return t;
}

struct Buffer { VkBuffer buffer{}; VkDeviceMemory memory{}; void* data{}; };
struct Image { VkImage image{}; VkDeviceMemory memory{}; VkImageView view{}; };

class Graphics
{
    VkInstance instance{};
    VkPhysicalDevice physical{};
    VkDevice device{};
    VkQueue queue{};
    VkCommandPool pool{};
    VkCommandBuffer cmd{};
    VkDescriptorSetLayout layout{};
    VkPipelineLayout pipelineLayout{};
    VkDescriptorPool descriptors{};
    VkDescriptorSet set{};
    VkRenderPass pass{};
    VkFramebuffer framebuffer{};
    VkPipeline pipeline{};
    VkPhysicalDeviceMemoryProperties memory{};
    Buffer uniforms, nodes, readback;
    std::array<Image,7> images;
    std::array<VkDeviceSize,7> offsets{};
    VkDeviceSize bytes{};
public:
    ~Graphics() {
        if(device) vkDeviceWaitIdle(device);
        if(pipeline) vkDestroyPipeline(device,pipeline,nullptr);
        if(framebuffer) vkDestroyFramebuffer(device,framebuffer,nullptr);
        if(pass) vkDestroyRenderPass(device,pass,nullptr);
        for(const auto& i:images) {
            if(i.view) vkDestroyImageView(device,i.view,nullptr);
            if(i.image) vkDestroyImage(device,i.image,nullptr);
            if(i.memory) vkFreeMemory(device,i.memory,nullptr);
        }
        for(const Buffer* b:{&uniforms,&nodes,&readback}) {
            if(b->data) vkUnmapMemory(device,b->memory);
            if(b->buffer) vkDestroyBuffer(device,b->buffer,nullptr);
            if(b->memory) vkFreeMemory(device,b->memory,nullptr);
        }
        if(pool) vkDestroyCommandPool(device,pool,nullptr);
        if(descriptors) vkDestroyDescriptorPool(device,descriptors,nullptr);
        if(pipelineLayout) vkDestroyPipelineLayout(device,pipelineLayout,nullptr);
        if(layout) vkDestroyDescriptorSetLayout(device,layout,nullptr);
        if(device) vkDestroyDevice(device,nullptr);
        if(instance) vkDestroyInstance(instance,nullptr);
    }

    VkDeviceMemory Alloc(VkMemoryRequirements req,VkMemoryPropertyFlags needed) const {
        uint32_t type=0;
        while(type<memory.memoryTypeCount && (!(req.memoryTypeBits&(1u<<type)) ||
              (memory.memoryTypes[type].propertyFlags&needed)!=needed)) ++type;
        Require(type<memory.memoryTypeCount,"No suitable Vulkan memory type");
        auto info=Vk<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
        info.allocationSize=req.size;
        info.memoryTypeIndex=type;
        VkDeviceMemory result{};
        V(vkAllocateMemory(device,&info,nullptr,&result));
        return result;
    }

    void Map(Buffer& b,VkDeviceSize size,VkBufferUsageFlags usage) {
        auto info=Vk<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
        info.size=size; info.usage=usage;
        V(vkCreateBuffer(device,&info,nullptr,&b.buffer));
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(device,b.buffer,&req);
        b.memory=Alloc(req,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        V(vkBindBufferMemory(device,b.buffer,b.memory,0));
        V(vkMapMemory(device,b.memory,0,size,0,&b.data));
    }

    VkShaderModule Shader(const char* filename) const {
        std::ifstream stream(filename,std::ios::ate|std::ios::binary);
        const auto length=stream.tellg();
        Require(length>0 && length%4==0,filename);
        std::vector<uint32_t> words(static_cast<size_t>(length)/4u);
        stream.seekg(0);
        Require(bool(stream.read(reinterpret_cast<char*>(words.data()),length)),filename);
        auto ci=Vk<VkShaderModuleCreateInfo>(VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
        ci.pCode=words.data(); ci.codeSize=words.size()*4;
        VkShaderModule module{};
        V(vkCreateShaderModule(device,&ci,nullptr,&module));
        return module;
    }

    void Init() {
        auto app=Vk<VkApplicationInfo>(VK_STRUCTURE_TYPE_APPLICATION_INFO);
        app.pApplicationName="Unified Field CPU raster fixture";
        app.apiVersion=VK_API_VERSION_1_2;
        auto ci=Vk<VkInstanceCreateInfo>(VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO);
        ci.pApplicationInfo=&app;
        V(vkCreateInstance(&ci,nullptr,&instance));
        uint32_t count{};
        V(vkEnumeratePhysicalDevices(instance,&count,nullptr));
        std::vector<VkPhysicalDevice> devices(count);
        V(vkEnumeratePhysicalDevices(instance,&count,devices.data()));
        uint32_t index=0;
        for(const auto p:devices) {
            VkPhysicalDeviceProperties prop{};
            vkGetPhysicalDeviceProperties(p,&prop);
            if(prop.deviceType!=VK_PHYSICAL_DEVICE_TYPE_CPU || prop.apiVersion<VK_API_VERSION_1_2 ||
               prop.limits.maxColorAttachments<6) continue;
            uint32_t n=0;
            vkGetPhysicalDeviceQueueFamilyProperties(p,&n,nullptr);
            std::vector<VkQueueFamilyProperties> q(n);
            vkGetPhysicalDeviceQueueFamilyProperties(p,&n,q.data());
            for(uint32_t j=0;j<n;++j) if(q[j].queueFlags&VK_QUEUE_GRAPHICS_BIT) {
                physical=p; index=j;
                std::printf("Software raster device: %s\n",prop.deviceName);
                break;
            }
            if(physical) break;
        }
        Require(physical!=VK_NULL_HANDLE,"Fixture requires a software Vulkan 1.2 graphics device");
        const float priority=1.0f;
        auto q=Vk<VkDeviceQueueCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO);
        q.queueFamilyIndex=index; q.queueCount=1; q.pQueuePriorities=&priority;
        auto d=Vk<VkDeviceCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO);
        d.queueCreateInfoCount=1; d.pQueueCreateInfos=&q;
        V(vkCreateDevice(physical,&d,nullptr,&device));
        vkGetDeviceQueue(device,index,0,&queue);
        vkGetPhysicalDeviceMemoryProperties(physical,&memory);
        auto pc=Vk<VkCommandPoolCreateInfo>(VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
        pc.queueFamilyIndex=index; pc.flags=VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        V(vkCreateCommandPool(device,&pc,nullptr,&pool));
        auto ac=Vk<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
        ac.commandPool=pool; ac.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY; ac.commandBufferCount=1;
        V(vkAllocateCommandBuffers(device,&ac,&cmd));

        std::array<VkAttachmentDescription,7> desc{};
        std::array<VkAttachmentReference,6> colors{};
        std::array<VkImageView,7> attachments{};
        for(size_t i=0;i<images.size();++i) {
            const bool isDepth=i==6;
            const auto aspect=isDepth?VK_IMAGE_ASPECT_DEPTH_BIT:VK_IMAGE_ASPECT_COLOR_BIT;
            const auto usage=isDepth?VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT:VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
            auto ic=Vk<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
            ic.imageType=VK_IMAGE_TYPE_2D; ic.format=Formats[i]; ic.extent={W,H,1};
            ic.mipLevels=1; ic.arrayLayers=1; ic.samples=VK_SAMPLE_COUNT_1_BIT; ic.tiling=VK_IMAGE_TILING_OPTIMAL;
            ic.usage=usage|VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
            auto& img=images[i];
            V(vkCreateImage(device,&ic,nullptr,&img.image));
            VkMemoryRequirements req{};
            vkGetImageMemoryRequirements(device,img.image,&req);
            img.memory=Alloc(req,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            V(vkBindImageMemory(device,img.image,img.memory,0));
            auto iv=Vk<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
            iv.image=img.image; iv.viewType=VK_IMAGE_VIEW_TYPE_2D; iv.format=Formats[i];
            iv.subresourceRange={static_cast<VkImageAspectFlags>(aspect),0,1,0,1};
            V(vkCreateImageView(device,&iv,nullptr,&img.view));
            attachments[i]=img.view;
            desc[i]={0,Formats[i],VK_SAMPLE_COUNT_1_BIT,VK_ATTACHMENT_LOAD_OP_CLEAR,VK_ATTACHMENT_STORE_OP_STORE,
                     VK_ATTACHMENT_LOAD_OP_DONT_CARE,VK_ATTACHMENT_STORE_OP_DONT_CARE,
                     VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL};
            if(!isDepth) colors[i]={uint32_t(i),VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
            offsets[i]=bytes; bytes+=W*H*Bpp[i];
        }
        VkAttachmentReference depth{6,VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
        VkSubpassDescription sub{};
        sub.pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS;
        sub.colorAttachmentCount=colors.size(); sub.pColorAttachments=colors.data();
        sub.pDepthStencilAttachment=&depth;
        const VkSubpassDependency after{0,VK_SUBPASS_EXTERNAL,
             VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT|VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT|
             VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,
             VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
             VK_ACCESS_TRANSFER_READ_BIT,0};
        auto rc=Vk<VkRenderPassCreateInfo>(VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO);
        rc.attachmentCount=desc.size(); rc.pAttachments=desc.data(); rc.subpassCount=1; rc.pSubpasses=&sub;
        rc.dependencyCount=1; rc.pDependencies=&after;
        V(vkCreateRenderPass(device,&rc,nullptr,&pass));
        auto fc=Vk<VkFramebufferCreateInfo>(VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO);
        fc.renderPass=pass; fc.attachmentCount=attachments.size(); fc.pAttachments=attachments.data();
        fc.width=W; fc.height=H; fc.layers=1;
        V(vkCreateFramebuffer(device,&fc,nullptr,&framebuffer));

        const VkDescriptorSetLayoutBinding bindings[]={
            {0,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr},
            {1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr}};
        auto sl=Vk<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
        sl.bindingCount=2; sl.pBindings=bindings;
        V(vkCreateDescriptorSetLayout(device,&sl,nullptr,&layout));
        auto pl=Vk<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
        pl.setLayoutCount=1; pl.pSetLayouts=&layout;
        V(vkCreatePipelineLayout(device,&pl,nullptr,&pipelineLayout));

        VkPipelineShaderStageCreateInfo stages[]={
            Vk<VkPipelineShaderStageCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO),
            Vk<VkPipelineShaderStageCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO)};
        stages[0].pName=stages[1].pName="main";
        stages[0].stage=VK_SHADER_STAGE_VERTEX_BIT; stages[0].module=Shader("screen.spv");
        stages[1].stage=VK_SHADER_STAGE_FRAGMENT_BIT; stages[1].module=Shader("sphere.spv");
        auto vi=Vk<VkPipelineVertexInputStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO);
        auto ia=Vk<VkPipelineInputAssemblyStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO);
        ia.topology=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        const VkViewport vp{0,float(H),float(W),-float(H),0,1}; // D3D-style NDC Y
        const VkRect2D sc{{0,0},{W,H}};
        auto vs=Vk<VkPipelineViewportStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO);
        vs.viewportCount=1; vs.pViewports=&vp; vs.scissorCount=1; vs.pScissors=&sc;
        auto rs=Vk<VkPipelineRasterizationStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO);
        rs.lineWidth=1.0f; rs.polygonMode=VK_POLYGON_MODE_FILL;
        auto ms=Vk<VkPipelineMultisampleStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO);
        ms.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;
        auto ds=Vk<VkPipelineDepthStencilStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO);
        ds.depthTestEnable=VK_TRUE; ds.depthWriteEnable=VK_TRUE; ds.depthCompareOp=VK_COMPARE_OP_GREATER;
        std::array<VkPipelineColorBlendAttachmentState,6> ab{};
        for(auto& a:ab) a.colorWriteMask=15u;
        auto bs=Vk<VkPipelineColorBlendStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO);
        bs.attachmentCount=ab.size(); bs.pAttachments=ab.data();
        auto gp=Vk<VkGraphicsPipelineCreateInfo>(VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
        gp.stageCount=2; gp.pStages=stages; gp.pVertexInputState=&vi; gp.pInputAssemblyState=&ia;
        gp.pViewportState=&vs; gp.pRasterizationState=&rs; gp.pMultisampleState=&ms; gp.pDepthStencilState=&ds;
        gp.pColorBlendState=&bs; gp.layout=pipelineLayout; gp.renderPass=pass;
        const auto made=vkCreateGraphicsPipelines(device,VK_NULL_HANDLE,1,&gp,nullptr,&pipeline);
        vkDestroyShaderModule(device,stages[1].module,nullptr); vkDestroyShaderModule(device,stages[0].module,nullptr);
        V(made);

        Map(uniforms,sizeof(Constants),VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
        Map(nodes,sizeof(Sphere),VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        Map(readback,bytes,VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        const Sphere sphere{{0,0,5,2},{},{0,1,0,0}};
        std::memcpy(nodes.data,&sphere,sizeof(Sphere));
        const VkDescriptorPoolSize sizes[]={{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,1},{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1}};
        auto dp=Vk<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
        dp.maxSets=1; dp.poolSizeCount=2; dp.pPoolSizes=sizes;
        V(vkCreateDescriptorPool(device,&dp,nullptr,&descriptors));
        auto sa=Vk<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
        sa.descriptorPool=descriptors; sa.descriptorSetCount=1; sa.pSetLayouts=&layout;
        V(vkAllocateDescriptorSets(device,&sa,&set));
        const VkDescriptorBufferInfo infos[]={{uniforms.buffer,0,sizeof(Constants)},{nodes.buffer,0,sizeof(Sphere)}};
        for(uint32_t i=0;i<2;++i) {
            auto dsWrite=Vk<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
            dsWrite.dstSet=set; dsWrite.dstBinding=i; dsWrite.descriptorCount=1;
            dsWrite.descriptorType=bindings[i].descriptorType; dsWrite.pBufferInfo=&infos[i];
            vkUpdateDescriptorSets(device,1,&dsWrite,0,nullptr);
        }
    }

    void Draw(const Constants& settings,float tie=-1) {
        std::memcpy(uniforms.data,&settings,sizeof(settings));
        V(vkResetCommandBuffer(cmd,0));
        auto bc=Vk<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
        V(vkBeginCommandBuffer(cmd,&bc));
        std::array<VkClearValue,7> clear{};
        for(auto& c:clear) c.color={{.25f,.5f,.75f,1.0f}};
        clear[2].color.float32[0]=OpenDepth;
        clear[6].depthStencil={OpenDepth,0};
        auto rp=Vk<VkRenderPassBeginInfo>(VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO);
        rp.renderPass=pass; rp.framebuffer=framebuffer; rp.renderArea={{0,0},{W,H}};
        rp.clearValueCount=clear.size(); rp.pClearValues=clear.data();
        vkCmdBeginRenderPass(cmd,&rp,VK_SUBPASS_CONTENTS_INLINE);
        const auto sceneDepth=[&](VkRect2D rect,float depth) {
            VkClearAttachment old[2]{};
            old[0].aspectMask=VK_IMAGE_ASPECT_COLOR_BIT; old[0].colorAttachment=2;
            old[0].clearValue.color.float32[0]=depth;
            old[1].aspectMask=VK_IMAGE_ASPECT_DEPTH_BIT; old[1].clearValue.depthStencil={depth,0};
            const VkClearRect r{rect,0,1};
            vkCmdClearAttachments(cmd,2,old,1,&r);
        };
        sceneDepth({{0,0},{W/2,H}},OccluderDepth);
        if(tie>0) sceneDepth({{int32_t(W/2),int32_t(H/2)},{1,1}},tie);
        vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,pipeline);
        vkCmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,pipelineLayout,0,1,&set,0,nullptr);
        vkCmdDraw(cmd,3,1,0,0);
        vkCmdEndRenderPass(cmd);
        for(size_t i=0;i<images.size();++i) {
            VkBufferImageCopy copy{};
            copy.bufferOffset=offsets[i];
            copy.imageSubresource={i==6?VK_IMAGE_ASPECT_DEPTH_BIT:VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
            copy.imageExtent={W,H,1};
            vkCmdCopyImageToBuffer(cmd,images[i].image,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,readback.buffer,1,&copy);
        }
        auto barrier=Vk<VkMemoryBarrier>(VK_STRUCTURE_TYPE_MEMORY_BARRIER);
        barrier.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT; barrier.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&barrier,0,nullptr,0,nullptr);
        V(vkEndCommandBuffer(cmd));
        auto submit=Vk<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
        submit.commandBufferCount=1; submit.pCommandBuffers=&cmd;
        V(vkQueueSubmit(queue,1,&submit,VK_NULL_HANDLE));
        V(vkQueueWaitIdle(queue));
    }

    const unsigned char* Pixel(unsigned part,unsigned x,unsigned y) const {
        return static_cast<const unsigned char*>(readback.data)+offsets[part]+Bpp[part]*(x+W*y);
    }
    float Depth(unsigned part,unsigned x,unsigned y) const {
        float f{};
        std::memcpy(&f,Pixel(part,x,y),sizeof(f));
        return f;
    }
};

Constants Camera(bool ortho,float jx,float jy,bool mismatch) {
    const float sx=ortho?.3f:1.3f, sy=ortho?.35f:1.6f;
    const Mat identity{F4{1,0,0,0},F4{0,1,0,0},F4{0,0,1,0},F4{0,0,0,1}};
    const float px=jx+(mismatch?.2f:0.0f);
    const Mat p{F4{sx,0,0,0},F4{0,sy,0,0},
                ortho?F4{0,0,-.125f,0}:F4{px,jy,0,1},
                ortho?F4{px,jy,1.03125f,1}:F4{0,0,.125f,0}};
    const Mat inv{F4{1.f/sx,0,0,0},F4{0,1.f/sy,0,0},
                  ortho?F4{0,0,-8,0}:F4{0,0,0,8},
                  ortho?F4{-jx/sx,-jy/sy,8.25f,1}:F4{-jx/sx,-jy/sy,1,0}};
    Constants c{Transposed(identity),Transposed(p),Transposed(inv),{}, {0,1,0,0}};
    c.data={F4{0,0,float(W),float(H)},F4{.82f,.1f,.2f,2e-6f},F4{.1f,.65f,.04f,.7f},
            F4{.2f,.1f,.6f,16.f},F4{.4f,.25f,.6f,0.f},F4{.003f,0,0,0}};
    return c;
}

double RootDepth(bool ortho,double jx,double jy,unsigned x,unsigned y) {
    const double px=(2.0*(x+.5)/W-1-jx)/(ortho?.3f:1.3f);
    const double py=(1-2.0*(y+.5)/H-jy)/(ortho?.35f:1.6f);
    const double r2=px*px+py*py;
    if(ortho) return r2>=4 ? 0.0 : 1.03125-.125*(5-std::sqrt(4-r2));
    const double a=1+r2, d=25-a*21;
    return d<=0 ? 0.0 : .125/((5-std::sqrt(d))/a);
}
}

int main() {
    try {
        Graphics g;
        g.Init();
        float tie=-1;
        double largestSlack=0;
        unsigned totalWrites=0,totalPreserved=0;
        for(unsigned run=0;run<5;++run) {
            const bool ortho=run==2, mismatch=run==3;
            const float jx=run>=2?.018f:0, jy=run>=2?-.011f:0;
            auto camera=Camera(ortho,jx,jy,mismatch);
            const bool exceedsOriginCap=run==4;
            camera.data[5][1]=exceedsOriginCap?.1f:96.f;
            camera.data[5][2]=1.01f;
            g.Draw(camera,run==1?tie:-1);
            unsigned writes=0,preserved=0;
            for(unsigned y=0;y<H;++y) for(unsigned x=0;x<W;++x) {
                const bool tiePixel=run==1 && x==W/2 && y==H/2;
                const float old=tiePixel?tie:x<W/2?OccluderDepth:OpenDepth;
                const float depth=g.Depth(6,x,y);
                Require(depth==g.Depth(2,x,y),"Raster D32 and GBuffer R32 diverged");
                if(depth==old) {
                    for(unsigned k: {0u,1u,3u,4u,5u})
                        Require(std::memcmp(g.Pixel(k,x,y),g.Pixel(k,0,0),Bpp[k])==0,
                                "Raster untouched pixel lost an existing MRT");
                    ++preserved;
                } else {
                    const double exact=RootDepth(ortho,jx,jy,x,y);
                    Require(!mismatch && !exceedsOriginCap && !tiePixel && exact>0 && depth>old && depth<=exact+1e-7,
                            "Raster accepted a miss, depth tie, wrong camera or nearer conventional geometry");
                    Require(exact-depth < .002,"Conservative depth moved too far behind the analytic sphere");
                    largestSlack=(std::max)(largestSlack,exact-depth);
                    ++writes;
                }
            }
            if(run==0) {
                tie=g.Depth(6,W/2,H/2);
                Require(tie>OpenDepth && g.Depth(6,W/2-1,H/2)==OccluderDepth,"Expected visible sphere and nearer occluder");
            }
            if(run==1) Require(g.Depth(6,W/2,H/2)==tie,"Equal hardware depth did not preserve scene");
            if(mismatch || exceedsOriginCap) Require(writes==0,"Input outside the certified projection domain wrote pixels");
            else Require(writes>4,"Expected visible sphere raster support");
            totalWrites+=writes; totalPreserved+=preserved;
        }
        std::printf("Software Vulkan raster: %u Sphere pixels, %u preserved, all R32/D32 bits equal; max conservative depth slack %.9g\n",
                    totalWrites,totalPreserved,largestSlack);
    } catch(const std::exception& e) {
        std::fprintf(stderr,"%s\n",e.what());
        return 1;
    }
}
