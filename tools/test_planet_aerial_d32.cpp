/*
Software Vulkan 1.2: fixed-function reverse-Z D32 raster -> sampled-image
compute pack -> unmodified stand-alone aerial compute. No host intermediate
reupload. Buffers/images are copied/read only to verify the GPU result.
Run from the repository root; optional PLANET_D32_IMAGES is an absolute dir.

set -eu
root=$PWD
compiler=${DXC:-$(command -v dxc)}
headers=${VULKAN_INCLUDE:-/usr/include}
scratch=$(mktemp -d)
trap 'rm -r -- "$scratch"' EXIT
cd "$scratch"
export XDG_CACHE_HOME="$scratch/cache"
sed -n '/^int main() {/q; p' "$root/tools/test_unified_field_software_vulkan.cpp" > sky_vulkan_fixture.inc
sed -n '/^int main(int argc/q; p' "$root/tools/test_planet_sky_scattering.cpp" > sky_oracle.inc
sed -n '/^int main()$/q; p' "$root/tools/test_planet_aerial_surface.cpp" > aerial_fixture.inc
"${CXX:-c++}" -std=c++20 -O2 -Wall -Wextra -Werror -pedantic -I "$headers" -I "$root/source" -I "$scratch" \
  "$root/tools/test_planet_aerial_d32.cpp" -l:libvulkan.so.1 -o test
args=(-O3 -WX -Ges -Gis -I "$root/shader/hlsl")
spv=(-spirv -fspv-target-env=vulkan1.2 -fvk-use-dx-layout -fvk-t-shift 1 0 -fvk-u-shift 4 0)
for entry in TerrainVS TerrainPS PackRasterDepth BuildPlanetSunLut PublishPlanetSunLut DispatchPlanetAerialSurface; do
  target=cs_6_0
  defines=()
  case "$entry" in
    TerrainVS) target=vs_6_0; file="$root/tools/planet_aerial_depth_fixture.hlsl";;
    TerrainPS) target=ps_6_0; file="$root/tools/planet_aerial_depth_fixture.hlsl";;
    PackRasterDepth) file="$root/tools/planet_aerial_depth_fixture.hlsl"; defines=(-D PLANET_D32_PACK=1);;
    DispatchPlanetAerialSurface) file="$root/shader/hlsl/UnifiedPlanetAerialSurfacePreviewCS.hlsl";;
    *) file="$root/shader/hlsl/UnifiedPlanetSunLutCS.hlsl";;
  esac
  if [[ "$entry" == PackRasterDepth && ${PLANET_D32_NO_PACK:-0} == 1 ]]; then
    printf '%s\n' '[numthreads(8,8,1)] void PackRasterDepth(uint3 id : SV_DispatchThreadID) {}' > no_pack.hlsl
    file=no_pack.hlsl
  fi
  "$compiler" "${args[@]}" "${defines[@]}" -T "$target" -E "$entry" "$file" -Fo "$entry.dxil"
  "$compiler" "${args[@]}" "${defines[@]}" "${spv[@]}" -T "$target" -E "$entry" "$file" -Fo "$entry.spv"
done
./test
*/

#include "aerial_fixture.inc"
#include "rendering/field/planetadaptiveearthwindow.h"
#include "rendering/field/planetclosedearth.h"
#include "rendering/field/planetrelativemesh.h"
#include <bit>

namespace D32Aerial
{
    namespace A=AerialFixture;
    namespace S=PlanetSkyFixture;
    namespace G=AerialFixture::Geom;
    using S::D3;
    using S::Add;
    using S::AsD3;
    using S::Dot;
    using S::Mul;
    using S::Unit;
    using A::Pack;

    constexpr uint32_t Width=97, Height=65, Pixels=Width*Height;
    constexpr size_t MaxDraw=3*UnifiedField::PlanetAdaptiveEarthWindow::MaxTriangles+24;
    constexpr VkFormat DepthFormat=VK_FORMAT_D32_SFLOAT, ColorFormat=VK_FORMAT_R32G32B32A32_SFLOAT;

    struct Vertex { F4 position,color; };
    struct RasterCamera { F4 forwardNear,right,up,jitter; };
    static_assert(sizeof(Vertex)==32 && sizeof(RasterCamera)==64);
    struct GpuBuffer
    {
        VkBuffer buffer{};
        VkDeviceMemory memory{};
        VkDeviceSize size{};
        void* data{};
        template<class T> T* As() const { return static_cast<T*>(data); }
    };
    struct GpuImage { VkImage image{}; VkDeviceMemory memory{}; VkImageView view{}; };
    struct Pipeline
    {
        VkDescriptorSetLayout slots{};
        VkPipelineLayout layout{};
        VkDescriptorSet set{};
        VkPipeline pipeline{};
    };

    class Raster
    {
    protected:
        VkInstance instance{};
        VkPhysicalDevice physical{};
        VkDevice device{};
        VkQueue queue{};
        VkCommandPool commands{};
        VkCommandBuffer cmd{};
        VkPhysicalDeviceMemoryProperties memory{};
        VkDescriptorPool pool{};
        VkRenderPass pass{};
        VkFramebuffer fb{};
        GpuImage depth,color;
        Pipeline graphic,pack,build,publish,aerial;
        GpuBuffer camera,vertices,dimensions,opaque,columns,metadata,key,settings,output,depthRead,colorRead;

        VkDeviceMemory Allocate(VkMemoryRequirements req,VkMemoryPropertyFlags flags)
        {
            uint32_t i=0;
            for (;i<memory.memoryTypeCount;++i)
                if ((req.memoryTypeBits&(1u<<i)) && (memory.memoryTypes[i].propertyFlags&flags)==flags) break;
            Require(i<memory.memoryTypeCount,"No Vulkan memory type");
            auto a=Struct<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
            a.allocationSize=req.size; a.memoryTypeIndex=i;
            VkDeviceMemory result{};
            CALL(vkAllocateMemory(device,&a,nullptr,&result));
            return result;
        }
        void Create(GpuBuffer& b,VkDeviceSize bytes)
        {
            b.size=bytes;
            auto c=Struct<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
            c.size=bytes; c.usage=VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT|VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|
                                 VK_BUFFER_USAGE_TRANSFER_DST_BIT;
            CALL(vkCreateBuffer(device,&c,nullptr,&b.buffer));
            VkMemoryRequirements req{};
            vkGetBufferMemoryRequirements(device,b.buffer,&req);
            b.memory=Allocate(req,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
            CALL(vkBindBufferMemory(device,b.buffer,b.memory,0));
            CALL(vkMapMemory(device,b.memory,0,bytes,0,&b.data));
        }
        void Create(GpuImage& img,VkFormat format,VkImageAspectFlags aspect,VkImageUsageFlags attach)
        {
            auto c=Struct<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
            c.imageType=VK_IMAGE_TYPE_2D; c.format=format; c.extent={Width,Height,1};
            c.mipLevels=1; c.arrayLayers=1; c.samples=VK_SAMPLE_COUNT_1_BIT; c.tiling=VK_IMAGE_TILING_OPTIMAL;
            c.usage=attach|VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
            VkImageFormatProperties props{};
            CALL(vkGetPhysicalDeviceImageFormatProperties(physical,format,c.imageType,c.tiling,c.usage,0,&props));
            Require(props.maxExtent.width>=Width&&props.maxExtent.height>=Height,"Unsupported attachment extent");
            CALL(vkCreateImage(device,&c,nullptr,&img.image));
            VkMemoryRequirements req{};
            vkGetImageMemoryRequirements(device,img.image,&req);
            img.memory=Allocate(req,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            CALL(vkBindImageMemory(device,img.image,img.memory,0));
            auto v=Struct<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
            v.image=img.image; v.viewType=VK_IMAGE_VIEW_TYPE_2D; v.format=format;
            v.subresourceRange={aspect,0,1,0,1};
            CALL(vkCreateImageView(device,&v,nullptr,&img.view));
        }
        static VkDescriptorSetLayoutBinding Slot(uint32_t b,VkDescriptorType type,VkShaderStageFlags stages)
        {
            return {b,type,1,stages,nullptr};
        }
        void Layout(Pipeline& p,std::initializer_list<VkDescriptorSetLayoutBinding> bindings)
        {
            auto dl=Struct<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
            dl.bindingCount=uint32_t(bindings.size()); dl.pBindings=bindings.begin();
            CALL(vkCreateDescriptorSetLayout(device,&dl,nullptr,&p.slots));
            auto pl=Struct<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
            pl.setLayoutCount=1; pl.pSetLayouts=&p.slots;
            CALL(vkCreatePipelineLayout(device,&pl,nullptr,&p.layout));
            auto s=Struct<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
            s.descriptorPool=pool; s.descriptorSetCount=1; s.pSetLayouts=&p.slots;
            CALL(vkAllocateDescriptorSets(device,&s,&p.set));
        }
        void Bind(Pipeline& p,uint32_t i,const GpuBuffer& b,VkDeviceSize range=VK_WHOLE_SIZE)
        {
            const VkDescriptorBufferInfo info{b.buffer,0,range};
            auto wr=Struct<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
            wr.dstSet=p.set; wr.dstBinding=i; wr.descriptorCount=1;
            wr.descriptorType=i==0?VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            wr.pBufferInfo=&info;
            vkUpdateDescriptorSets(device,1,&wr,0,nullptr);
        }
        void Bind(Pipeline& p,uint32_t i,const GpuImage& img,VkImageLayout layout)
        {
            const VkDescriptorImageInfo info{VK_NULL_HANDLE,img.view,layout};
            auto wr=Struct<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
            wr.dstSet=p.set; wr.dstBinding=i; wr.descriptorCount=1;
            wr.descriptorType=VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE; wr.pImageInfo=&info;
            vkUpdateDescriptorSets(device,1,&wr,0,nullptr);
        }
        VkShaderModule Shader(const std::string& path)
        {
            std::ifstream f(path,std::ios::binary|std::ios::ate);
            const std::streamoff n=f.tellg();
            Require(f.good()&&n>0&&n%4==0,path);
            std::vector<uint32_t> code(static_cast<size_t>(n)/4);
            f.seekg(0);
            Require(bool(f.read(reinterpret_cast<char*>(code.data()),n)),path);
            auto v=Struct<VkShaderModuleCreateInfo>(VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
            v.codeSize=static_cast<size_t>(n); v.pCode=code.data();
            VkShaderModule m{};
            CALL(vkCreateShaderModule(device,&v,nullptr,&m));
            return m;
        }
        void Compute(Pipeline& p,const char* entry)
        {
            const auto m=Shader(std::string(entry)+".spv");
            auto d=Struct<VkComputePipelineCreateInfo>(VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO);
            d.layout=p.layout;
            d.stage=Struct<VkPipelineShaderStageCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
            d.stage.module=m; d.stage.stage=VK_SHADER_STAGE_COMPUTE_BIT; d.stage.pName=entry;
            const auto status=vkCreateComputePipelines(device,VK_NULL_HANDLE,1,&d,nullptr,&p.pipeline);
            vkDestroyShaderModule(device,m,nullptr);
            Vk(status,entry);
        }
        void Graphics()
        {
            const std::array<VkAttachmentDescription,2> ds{{
                {0,ColorFormat,VK_SAMPLE_COUNT_1_BIT,VK_ATTACHMENT_LOAD_OP_CLEAR,VK_ATTACHMENT_STORE_OP_STORE,
                 VK_ATTACHMENT_LOAD_OP_DONT_CARE,VK_ATTACHMENT_STORE_OP_DONT_CARE,
                 VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                {0,DepthFormat,VK_SAMPLE_COUNT_1_BIT,VK_ATTACHMENT_LOAD_OP_CLEAR,VK_ATTACHMENT_STORE_OP_STORE,
                 VK_ATTACHMENT_LOAD_OP_DONT_CARE,VK_ATTACHMENT_STORE_OP_DONT_CARE,
                 VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL}
            }};
            const VkAttachmentReference cr{0,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
            const VkAttachmentReference dr{1,VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
            VkSubpassDescription sub{};
            sub.pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS; sub.colorAttachmentCount=1;
            sub.pColorAttachments=&cr; sub.pDepthStencilAttachment=&dr;
            const VkSubpassDependency edges{0,VK_SUBPASS_EXTERNAL,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT|VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT|
                VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT,0};
            auto rp=Struct<VkRenderPassCreateInfo>(VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO);
            rp.attachmentCount=uint32_t(ds.size()); rp.pAttachments=ds.data();
            rp.subpassCount=1; rp.pSubpasses=&sub; rp.dependencyCount=1; rp.pDependencies=&edges;
            CALL(vkCreateRenderPass(device,&rp,nullptr,&pass));
            const std::array<VkImageView,2> views{color.view,depth.view};
            auto f=Struct<VkFramebufferCreateInfo>(VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO);
            f.renderPass=pass; f.attachmentCount=uint32_t(views.size()); f.pAttachments=views.data();
            f.width=Width; f.height=Height; f.layers=1;
            CALL(vkCreateFramebuffer(device,&f,nullptr,&fb));
            std::array<VkPipelineShaderStageCreateInfo,2> stages{
                Struct<VkPipelineShaderStageCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO),
                Struct<VkPipelineShaderStageCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO)};
            stages[0].stage=VK_SHADER_STAGE_VERTEX_BIT; stages[0].module=Shader("TerrainVS.spv"); stages[0].pName="TerrainVS";
            stages[1].stage=VK_SHADER_STAGE_FRAGMENT_BIT; stages[1].module=Shader("TerrainPS.spv"); stages[1].pName="TerrainPS";
            auto vi=Struct<VkPipelineVertexInputStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO);
            auto ia=Struct<VkPipelineInputAssemblyStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO);
            ia.topology=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            const VkViewport viewport{0,float(Height),float(Width),-float(Height),0,1};
            const VkRect2D scissor{{0,0},{Width,Height}};
            auto vp=Struct<VkPipelineViewportStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO);
            vp.viewportCount=1; vp.pViewports=&viewport; vp.scissorCount=1; vp.pScissors=&scissor;
            auto rs=Struct<VkPipelineRasterizationStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO);
            rs.polygonMode=VK_POLYGON_MODE_FILL; rs.cullMode=VK_CULL_MODE_NONE; rs.lineWidth=1.0f;
            auto ms=Struct<VkPipelineMultisampleStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO);
            ms.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;
            auto depthState=Struct<VkPipelineDepthStencilStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO);
            depthState.depthTestEnable=VK_TRUE; depthState.depthWriteEnable=VK_TRUE; depthState.depthCompareOp=VK_COMPARE_OP_GREATER;
            const VkPipelineColorBlendAttachmentState cb{VK_FALSE,VK_BLEND_FACTOR_ONE,VK_BLEND_FACTOR_ZERO,
                VK_BLEND_OP_ADD,VK_BLEND_FACTOR_ONE,VK_BLEND_FACTOR_ZERO,VK_BLEND_OP_ADD,15u};
            auto blend=Struct<VkPipelineColorBlendStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO);
            blend.attachmentCount=1; blend.pAttachments=&cb;
            auto g=Struct<VkGraphicsPipelineCreateInfo>(VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
            g.stageCount=uint32_t(stages.size()); g.pStages=stages.data();
            g.pVertexInputState=&vi; g.pInputAssemblyState=&ia; g.pViewportState=&vp; g.pRasterizationState=&rs;
            g.pMultisampleState=&ms; g.pDepthStencilState=&depthState; g.pColorBlendState=&blend;
            g.layout=graphic.layout; g.renderPass=pass;
            const auto status=vkCreateGraphicsPipelines(device,VK_NULL_HANDLE,1,&g,nullptr,&graphic.pipeline);
            for(const auto& s:stages) vkDestroyShaderModule(device,s.module,nullptr);
            Vk(status,"Create D32 graphics pipeline");
        }
        void Begin()
        {
            CALL(vkResetCommandBuffer(cmd,0));
            auto b=Struct<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
            b.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            CALL(vkBeginCommandBuffer(cmd,&b));
        }
        void End()
        {
            CALL(vkEndCommandBuffer(cmd));
            auto s=Struct<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
            s.commandBufferCount=1; s.pCommandBuffers=&cmd;
            CALL(vkQueueSubmit(queue,1,&s,VK_NULL_HANDLE));
            CALL(vkQueueWaitIdle(queue));
        }
        void Use(const Pipeline& p,VkPipelineBindPoint point)
        {
            vkCmdBindPipeline(cmd,point,p.pipeline);
            vkCmdBindDescriptorSets(cmd,point,p.layout,0,1,&p.set,0,nullptr);
        }
        void Barrier(VkPipelineStageFlags src,VkPipelineStageFlags dst,VkAccessFlags before,VkAccessFlags after)
        {
            auto b=Struct<VkMemoryBarrier>(VK_STRUCTURE_TYPE_MEMORY_BARRIER);
            b.srcAccessMask=before; b.dstAccessMask=after;
            vkCmdPipelineBarrier(cmd,src,dst,0,1,&b,0,nullptr,0,nullptr);
        }
        void ComputeFlight(const Pipeline& p,uint32_t x,uint32_t y=1)
        {
            Use(p,VK_PIPELINE_BIND_POINT_COMPUTE);
            vkCmdDispatch(cmd,x,y,1);
        }
        void CopyReadback(const GpuImage& img,const GpuBuffer& b,VkImageLayout old,VkImageAspectFlags aspect)
        {
            auto t=Struct<VkImageMemoryBarrier>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER);
            t.srcAccessMask=VK_ACCESS_SHADER_READ_BIT|
                (aspect==VK_IMAGE_ASPECT_DEPTH_BIT?VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT:VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
            t.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
            t.oldLayout=old; t.newLayout=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            t.srcQueueFamilyIndex=t.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
            t.image=img.image; t.subresourceRange={aspect,0,1,0,1};
            const auto attachment=aspect==VK_IMAGE_ASPECT_DEPTH_BIT?
                VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT|VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT:
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            vkCmdPipelineBarrier(cmd,attachment|VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,
                0,0,nullptr,0,nullptr,1,&t);
            VkBufferImageCopy c{};
            c.imageSubresource={aspect,0,0,1}; c.imageExtent={Width,Height,1};
            vkCmdCopyImageToBuffer(cmd,img.image,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,b.buffer,1,&c);
        }
        // Recorded synchronously in Render after the sampled-depth pack barrier.
        // A specialized fixture may replace the aerial consumer but must use this
        // command buffer; it must not end/submit it or read intermediate results.
        virtual void ConsumePacked(const A::Constants&)
        {
            ComputeFlight(aerial,((Width+7)/8)*((Height+7)/8)+1);
        }
        void Release(const Pipeline& p)
        {
            if(p.pipeline) vkDestroyPipeline(device,p.pipeline,nullptr);
            if(p.layout) vkDestroyPipelineLayout(device,p.layout,nullptr);
            if(p.slots) vkDestroyDescriptorSetLayout(device,p.slots,nullptr);
        }
        void Release(const GpuBuffer& b)
        {
            if(b.data) vkUnmapMemory(device,b.memory);
            if(b.buffer) vkDestroyBuffer(device,b.buffer,nullptr);
            if(b.memory) vkFreeMemory(device,b.memory,nullptr);
        }
    public:
        virtual ~Raster()
        {
            if(device) vkDeviceWaitIdle(device);
            if(fb) vkDestroyFramebuffer(device,fb,nullptr);
            if(pass) vkDestroyRenderPass(device,pass,nullptr);
            if(pool) vkDestroyDescriptorPool(device,pool,nullptr);
            if(commands) vkDestroyCommandPool(device,commands,nullptr);
            for(const Pipeline* p:{&graphic,&pack,&build,&publish,&aerial})
                Release(*p);
            for(const auto* img:{&depth,&color})
            {
                if(img->view) vkDestroyImageView(device,img->view,nullptr);
                if(img->image) vkDestroyImage(device,img->image,nullptr);
                if(img->memory) vkFreeMemory(device,img->memory,nullptr);
            }
            for(const auto* b:{&camera,&vertices,&dimensions,&opaque,&columns,&metadata,&key,&settings,&output,&depthRead,&colorRead})
                Release(*b);
            if(device) vkDestroyDevice(device,nullptr);
            if(instance) vkDestroyInstance(instance,nullptr);
        }
        void Init(uint32_t extraSets=0,uint32_t extraUniform=0,uint32_t extraStorage=0)
        {
            auto app=Struct<VkApplicationInfo>(VK_STRUCTURE_TYPE_APPLICATION_INFO);
            app.pApplicationName="Software Vulkan D32 planetary aerial fixture"; app.apiVersion=VK_API_VERSION_1_2;
            auto c=Struct<VkInstanceCreateInfo>(VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO); c.pApplicationInfo=&app;
            CALL(vkCreateInstance(&c,nullptr,&instance));
            uint32_t count{}, family{};
            CALL(vkEnumeratePhysicalDevices(instance,&count,nullptr));
            std::vector<VkPhysicalDevice> devices(count);
            CALL(vkEnumeratePhysicalDevices(instance,&count,devices.data()));
            constexpr auto both=VK_QUEUE_GRAPHICS_BIT|VK_QUEUE_COMPUTE_BIT;
            for(const auto d:devices)
            {
                VkPhysicalDeviceProperties prop{};
                vkGetPhysicalDeviceProperties(d,&prop);
                if(prop.deviceType!=VK_PHYSICAL_DEVICE_TYPE_CPU || prop.apiVersion<VK_API_VERSION_1_2) continue;
                VkFormatProperties depthProps{},colorProps{};
                vkGetPhysicalDeviceFormatProperties(d,DepthFormat,&depthProps);
                vkGetPhysicalDeviceFormatProperties(d,ColorFormat,&colorProps);
                constexpr auto common=VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT|VK_FORMAT_FEATURE_TRANSFER_SRC_BIT;
                constexpr auto needsDepth=common|VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT;
                constexpr auto needsColor=common|VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;
                if((depthProps.optimalTilingFeatures&needsDepth)!=needsDepth ||
                   (colorProps.optimalTilingFeatures&needsColor)!=needsColor) continue;
                uint32_t n=0;
                vkGetPhysicalDeviceQueueFamilyProperties(d,&n,nullptr);
                std::vector<VkQueueFamilyProperties> props(n);
                vkGetPhysicalDeviceQueueFamilyProperties(d,&n,props.data());
                for(uint32_t j=0;j<n;++j)
                    if((props[j].queueFlags&both)==both)
                    {
                        physical=d; family=j;
                        std::printf("D32 raster/compute device: %s\n",prop.deviceName);
                        break;
                    }
                if(physical) break;
            }
            Require(physical!=VK_NULL_HANDLE,"Need a CPU Vulkan ICD with sampleable D32 and a graphics+compute queue");
            const float priority=1;
            auto q=Struct<VkDeviceQueueCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO);
            q.queueFamilyIndex=family; q.queueCount=1; q.pQueuePriorities=&priority;
            auto d=Struct<VkDeviceCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO);
            d.queueCreateInfoCount=1; d.pQueueCreateInfos=&q;
            CALL(vkCreateDevice(physical,&d,nullptr,&device));
            vkGetDeviceQueue(device,family,0,&queue);
            vkGetPhysicalDeviceMemoryProperties(physical,&memory);
            auto cp=Struct<VkCommandPoolCreateInfo>(VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
            cp.queueFamilyIndex=family; cp.flags=VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
            CALL(vkCreateCommandPool(device,&cp,nullptr,&commands));
            auto ac=Struct<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
            ac.commandPool=commands; ac.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY; ac.commandBufferCount=1;
            CALL(vkAllocateCommandBuffers(device,&ac,&cmd));
            const std::array<VkDescriptorPoolSize,3> sizes{{
                {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,5+extraUniform},{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,12+extraStorage},
                {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,2}
            }};
            auto pp=Struct<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
            pp.maxSets=5+extraSets; pp.poolSizeCount=uint32_t(sizes.size()); pp.pPoolSizes=sizes.data();
            CALL(vkCreateDescriptorPool(device,&pp,nullptr,&pool));
            Create(depth,DepthFormat,VK_IMAGE_ASPECT_DEPTH_BIT,VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
            Create(color,ColorFormat,VK_IMAGE_ASPECT_COLOR_BIT,VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
            Create(camera,sizeof(RasterCamera)); Create(vertices,MaxDraw*sizeof(Vertex)); Create(dimensions,sizeof(U4));
            Create(opaque,Pixels*sizeof(F4)); Create(columns,256u*64u*sizeof(F4)); Create(metadata,48);
            Create(key,sizeof(A::Key)); Create(settings,sizeof(A::Constants)); Create(output,Pixels*sizeof(A::Pixel));
            Create(depthRead,Pixels*sizeof(float)); Create(colorRead,Pixels*sizeof(F4));
            constexpr auto cs=VK_SHADER_STAGE_COMPUTE_BIT;
            constexpr auto vs=VK_SHADER_STAGE_VERTEX_BIT;
            constexpr auto uniform=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            constexpr auto storage=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            constexpr auto sampled=VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
            Layout(graphic,{Slot(0,uniform,vs),Slot(1,storage,vs)});
            Bind(graphic,0,camera); Bind(graphic,1,vertices); Graphics();
            Layout(pack,{Slot(0,uniform,cs),Slot(1,sampled,cs),Slot(2,sampled,cs),Slot(4,storage,cs)});
            Bind(pack,0,dimensions); Bind(pack,1,depth,VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
            Bind(pack,2,color,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL); Bind(pack,4,opaque);
            Compute(pack,"PackRasterDepth");
            for(auto* p:{&build,&publish})
            {
                Layout(*p,{Slot(0,uniform,cs),Slot(4,storage,cs),Slot(5,storage,cs)});
                Bind(*p,0,key); Bind(*p,4,columns); Bind(*p,5,metadata);
            }
            Compute(build,"BuildPlanetSunLut"); Compute(publish,"PublishPlanetSunLut");
            Layout(aerial,{Slot(0,uniform,cs),Slot(1,storage,cs),Slot(2,storage,cs),Slot(3,storage,cs),Slot(4,storage,cs)});
            Bind(aerial,0,settings); Bind(aerial,1,columns); Bind(aerial,2,metadata);
            Bind(aerial,3,opaque); Bind(aerial,4,output);
            Compute(aerial,"DispatchPlanetAerialSurface");
        }
        void Build(A::Key k)
        {
            Require(k.width*k.height*sizeof(F4)<=columns.size,"Oversize fixture table");
            std::memset(metadata.data,0,metadata.size); *key.As<A::Key>()=k;
            Begin();
            ComputeFlight(build,(k.width*k.height+63)/64);
            Barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                    VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT);
            ComputeFlight(publish,1);
            Barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_HOST_BIT,
                    VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_HOST_READ_BIT);
            End();
            Require(metadata.As<uint32_t>()[9]==k.epoch,"GPU LUT did not publish");
        }
        void Render(const A::Constants& c,const std::vector<Vertex>& mesh,U4 extent={Width,Height,0,0})
        {
            Require(!mesh.empty()&&mesh.size()<=MaxDraw&&mesh.size()%3==0,"Invalid draw count");
            *settings.As<A::Constants>()=c;
            *camera.As<RasterCamera>()=RasterCamera{c.forwardMax,c.rightTanX,c.upTanY,{c.depth[1],c.depth[2],0,0}};
            camera.As<RasterCamera>()->forwardNear[3]=c.depth[0];
            *dimensions.As<U4>()=extent;
            std::memcpy(vertices.data,mesh.data(),mesh.size()*sizeof(Vertex));
            std::memset(opaque.data,0xcc,opaque.size);
            std::memset(output.data,0xcc,output.size);
            Begin();
            std::array<VkClearValue,2> clear{};
            clear[0].color={{.0002f,.00035f,.00072f,1.0f}};
            clear[1].depthStencil={0,0};
            auto rp=Struct<VkRenderPassBeginInfo>(VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO);
            rp.renderPass=pass; rp.framebuffer=fb; rp.renderArea={{0,0},{Width,Height}};
            rp.clearValueCount=uint32_t(clear.size()); rp.pClearValues=clear.data();
            vkCmdBeginRenderPass(cmd,&rp,VK_SUBPASS_CONTENTS_INLINE);
            Use(graphic,VK_PIPELINE_BIND_POINT_GRAPHICS);
            vkCmdDraw(cmd,static_cast<uint32_t>(mesh.size()),1,0,0);
            vkCmdEndRenderPass(cmd);
            ComputeFlight(pack,(Width+7)/8+1,(Height+7)/8+1);
            Barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                    VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT);
            if(extent==U4{Width,Height,0,0}) ConsumePacked(c);
            CopyReadback(depth,depthRead,VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,VK_IMAGE_ASPECT_DEPTH_BIT);
            CopyReadback(color,colorRead,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,VK_IMAGE_ASPECT_COLOR_BIT);
            Barrier(VK_PIPELINE_STAGE_TRANSFER_BIT|VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_HOST_BIT,
                    VK_ACCESS_TRANSFER_WRITE_BIT|VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_HOST_READ_BIT);
            End();
        }
        const float* Depth() const {return depthRead.As<float>();}
        const F4* Color() const {return colorRead.As<F4>();}
        const F4* Packed() const {return opaque.As<F4>();}
        const A::Pixel* Image() const {return output.As<A::Pixel>();}
    };

    void CheckGpuPack(const Raster& gpu)
    {
        uint32_t clear=0,opaque=0;
        for(size_t i=0;i<Pixels;++i)
        {
            const F4 expected{gpu.Color()[i][0],gpu.Color()[i][1],gpu.Color()[i][2],gpu.Depth()[i]};
            Require(std::memcmp(&expected,gpu.Packed()+i,sizeof(F4))==0,
                    "Sampled D32/HDR did not produce an exact packed value at pixel "+std::to_string(i));
            const float d=gpu.Depth()[i];
            Require(std::isfinite(d)&&d>=0&&d<=1,"Raster fixture wrote invalid D32");
            if(d==0) ++clear; else ++opaque;
        }
        Require(clear>100&&opaque>100,"Need both reverse-Z clear and real opaque pixels");
    }

    std::vector<Vertex> Rect(const A::Constants& c,float z,F4 color,F4 bounds)
    {
        const D3 forward=AsD3(c.forwardMax), right=AsD3(c.rightTanX),up=AsD3(c.upTanY);
        auto point=[&](float x,float y)
        {
            return Vertex{Pack(Add(Mul(forward,z),Add(Mul(right,x*z*c.rightTanX[3]),Mul(up,y*z*c.upTanY[3]))),0),color};
        };
        const auto a=point(bounds[0],bounds[1]),b=point(bounds[2],bounds[1]),
                   d=point(bounds[0],bounds[3]),e=point(bounds[2],bounds[3]);
        return {a,b,d,d,b,e};
    }

    void Save(const Raster& gpu,const std::filesystem::path& dir,const char* name)
    {
        if(dir.empty()) return;
        std::filesystem::create_directories(dir);
        std::ofstream f(dir/name,std::ios::binary);
        Require(f.good(),"Cannot create D32 preview image");
        f<<"P6\n"<<2*Width+1<<" "<<Height<<"\n255\n";
        for(uint32_t y=0;y<Height;++y)
            for(uint32_t x=0;x<2*Width+1;++x)
            {
                F4 rgb{};
                if(x==Width) rgb={.2f,.2f,.2f,1};
                else
                {
                    const size_t i=y*Width+(x<Width?x:x-Width-1);
                    const auto& o=gpu.Image()[i];
                    rgb=x<Width&&o.receiver==A::Surface ? gpu.Color()[i] : o.color;
                }
                std::array<unsigned char,3> bytes{};
                for(unsigned k=0;k<3;++k)
                {
                    const float v=(std::max)(0.0f,rgb[k]);
                    const float tone=1.0f-std::exp(-4.3f*v);
                    const float gamma=tone<=.0031308f?tone*12.92f:1.055f*std::pow(tone,1/2.4f)-.055f;
                    bytes[k]=static_cast<unsigned char>(std::lround(std::clamp(gamma,0.0f,1.0f)*255.0f));
                }
                f.write(reinterpret_cast<const char*>(bytes.data()),bytes.size());
            }
        Require(f.good(),"D32 preview write failed");
    }

    void Cards(Raster& gpu)
    {
        const A::Constants c=A::Camera(2400,{0,.06,1},{0,1,0},Width,Height);
        gpu.Build(c.key);
        const auto near=Rect(c,5,{.19f,.09f,.03f,1},{-.64f,-.12f,.36f,.48f});
        const auto far=Rect(c,17,{.03f,.17f,.24f,1},{-.70f,-.18f,.72f,.59f});
        std::vector<Vertex> mesh=far;
        mesh.insert(mesh.end(),near.begin(),near.end());
        gpu.Render(c,mesh);
        CheckGpuPack(gpu);
        const std::vector<float> z(gpu.Depth(),gpu.Depth()+Pixels);
        const std::vector<A::Pixel> output(gpu.Image(),gpu.Image()+Pixels);
        mesh=near; mesh.insert(mesh.end(),far.begin(),far.end());
        gpu.Render(c,mesh);
        CheckGpuPack(gpu);
        Require(std::memcmp(z.data(),gpu.Depth(),Pixels*sizeof(float))==0 &&
                std::memcmp(output.data(),gpu.Image(),Pixels*sizeof(A::Pixel))==0,
                "Defined reverse-Z overlap depended on draw order");
        unsigned n=0,f=0,clear=0,checks=0;
        double maxEndpoint=0.0,maxL=0.0,maxT=0.0;
        for(uint32_t y=0;y<Height;++y)
            for(uint32_t x=0;x<Width;++x)
            {
                const size_t i=y*Width+x;
                const auto& p=output[i];
                const auto depth=gpu.Depth()[i];
                if(depth==0)
                {
                    ++clear;
                    Require(p.receiver==A::Sky||p.receiver==A::Datum,"Clear real D32 created an opaque receiver");
                    continue;
                }
                Require(p.status==0 && p.receiver==A::Surface,"Rasterized surface was not the aerial endpoint");
                const bool isNear=gpu.Color()[i][0]>.1f;
                if(isNear) ++n; else ++f;
                const D3 direction=A::Direction(c,x,y);
                const double zView=isNear?5.0:17.0;
                Require(std::abs(depth-double(c.depth[0])/zView)<2e-8,"D32 did not hold the true perspective depth");
                const double distance=zView/Dot(direction,AsD3(c.forwardMax));
                maxEndpoint=std::max(maxEndpoint,std::abs(p.end-distance*G::MetresPerSceneUnit));
                for(unsigned k=0;k<3;++k)
                    Require(std::abs(p.color[k]-(p.l[k]+p.t[k]*gpu.Color()[i][k]))<1e-7,
                            "Aerial compute used fogged color or composed more than once");
                if(checks<10 && (x*17u+y*31u)%43u==0u)
                {
                    const auto ref=S::Reference(A::OpticalQuery(c,direction,distance));
                    for(unsigned k=0;k<3;++k)
                    {
                        maxL=std::max(maxL,std::abs(ref.l[k]-p.l[k]));
                        maxT=std::max(maxT,std::abs(ref.t[k]-p.t[k]));
                    }
                    ++checks;
                }
            }
        Require(n>500&&f>150&&clear>1000&&checks==10&&maxEndpoint<.35&&maxL<.003&&maxT<.008,
                "Insufficient two-layer coverage or disagreement with the independent CPU reference");
        gpu.Render(c,mesh,{Width-1,Height,0,0});
        const auto* sentinel=reinterpret_cast<const unsigned char*>(gpu.Packed());
        Require(std::all_of(sentinel,sentinel+Pixels*sizeof(F4),[](unsigned char b){return b==0xcc;}),
                "Mismatched pack dimensions wrote a partial opaque mask");
        std::printf("D32 cards: %u near, %u far, %u clear, %u double CPU rays; endpoint %.8g m, L %.8g/T %.8g\n",
                    n,f,clear,checks,maxEndpoint,maxL,maxT);
    }

    void Vacuum(Raster& gpu)
    {
        auto c=A::Camera(530000,{0,-1,0},{0,0,1},Width,Height);
        c.rightTanX[3]=.25f;
        const auto draw=Rect(c,32,{.41f,.22f,.13f,1},{-.25f,-.25f,.25f,.25f});
        gpu.Render(c,draw);
        CheckGpuPack(gpu);
        unsigned inspected=0;
        for(size_t i=0;i<Pixels;++i)
            if(gpu.Depth()[i]>0)
            {
                const auto& p=gpu.Image()[i];
                Require(p.receiver==A::Surface && p.status==A::V(A::Status::Miss) && p.l==F4{} && p.t==A::EmptyT &&
                        p.color==gpu.Color()[i], "D32 foreground before the atmosphere was incorrectly fogged");
                ++inspected;
            }
        Require(inspected>100,"Vacuum raster did not reach enough pixels");
        std::printf("D32 foreground in vacuum: %u raw HDR pixels passed through unchanged\n",inspected);
    }

    void Earth(Raster& gpu,const std::filesystem::path& directory,
               UnifiedField::PlanetAdaptiveEarthWindow::Orientation orientation)
    {
        namespace E=UnifiedField::PlanetAdaptiveEarthWindow;
        const bool ocean=orientation==E::Orientation::PositiveY;
        FieldSurface::Mesh m;
        Require(E::Build(m,orientation)==FieldSurface::Status::Ok,"Fixed 2:1 Earth build failed");
        Require(m.indices.size()>2000&&m.indices.size()<=MaxDraw,"Unexpected count in actual mixed-LOD mesh");
        const D3 eye{0,3.2,-4};
        A::Constants c=A::Camera(0,{0,-3.2,4},{0,1,0},Width,Height);
        Require(G::BuildOpticalFrame({eye[0],eye[1],eye[2]},100000,1,c.frame)==A::Status::Ok,
                "Could not build orbital-up frame for actual Earth draw");
        c.rightTanX[3]=.70f; c.upTanY[3]=.47f;
        c.sun=Pack(Unit({-.38,.31,.9}),0);
        std::vector<Vertex> draw;
        A::Triangles tris;
        draw.reserve(m.indices.size()); tris.reserve(m.indices.size()/3);
        double minAltitude=std::numeric_limits<double>::infinity(), maxAltitude=-minAltitude;
        for(size_t i=0;i<m.indices.size();i+=3)
        {
            std::array<D3,3> tri{};
            for(unsigned j=0;j<3;++j)
            {
                const auto& v=m.vertices.at(m.indices[i+j]);
                const D3 pos{v.position.x,v.position.y,v.position.z};
                constexpr auto center=G::CentreScene();
                const D3 radial=Add(pos,{-center.x,-center.y,-center.z});
                const double altitude=std::hypot(radial[0],radial[1],radial[2])*G::MetresPerSceneUnit-
                                      G::EarthSurfaceWindow.radius;
                minAltitude=std::min(minAltitude,altitude); maxAltitude=std::max(maxAltitude,altitude);
                const D3 p=Add(pos,Mul(eye,-1));
                const auto f=Pack(p,0);
                tri[j]=Add(eye,AsD3(f)); // independently intersect exactly the uploaded geometry
                const float slope=static_cast<float>((std::max)(0.0,v.normal.y));
                const float blend=.45f+.55f*slope;
                const float h=static_cast<float>(std::max(0.0,v.position.y));
                const F4 color{(.14f+.02f*h)*blend,(.12f+.01f*h)*blend,(.09f+.016f*h)*blend,1};
                draw.push_back({f,color});
            }
            tris.push_back({tri[0],tri[1],tri[2]});
        }
        Require(ocean?maxAltitude<0:minAltitude>0,"Real Earth orientation unexpectedly changed shoreline");
        gpu.Render(c,draw);
        CheckGpuPack(gpu);
        double maxDifference=0.0;
        unsigned xLeft=0,xRight=0,sampled=0,holes=0;
        for(uint32_t y=2;y<Height-2;y+=2)
            for(uint32_t x=Width/2-13;x<=Width/2+13;++x)
            {
                const D3 dir=A::Direction(c,x,y);
                const auto hit=A::Trace(eye,dir,tris,1);
                if(!hit.style) continue;
                const size_t i=y*Width+x;
                if(gpu.Depth()[i]==0) {++holes; continue;}
                const double raster=double(c.depth[0])/gpu.Depth()[i]/Dot(dir,AsD3(c.forwardMax));
                const double d=std::abs(raster-hit.nearest)*G::MetresPerSceneUnit;
                // Pixel-edge ownership in independent CPU intersections is
                // not well conditioned; reject more than a small number.
                if(d>.5) {++holes; continue;}
                maxDifference=std::max(maxDifference,d);
                const auto& p=gpu.Image()[i];
                const auto position=Add(eye,Mul(dir,hit.nearest));
                if (ocean)
                {
                    Require(p.receiver==A::Datum && p.status==0 && p.end<hit.nearest*G::MetresPerSceneUnit &&
                            p.color[0]==p.l[0],
                            "Real below-datum terrain leaked through the spherical ground mask");
                }
                else
                {
                    Require(p.receiver==A::Surface && p.status==0 &&
                            std::abs(p.end-hit.nearest*G::MetresPerSceneUnit)<.55,
                            "Aerial endpoint did not use the sampled above-datum mixed-LOD terrain");
                }
                if(position[0]<-.05 && position[0]>-1.90 && position[2]<.90) ++xLeft;
                if(position[0]>.05 && position[0]<1.90 && position[2]<.90) ++xRight;
                ++sampled;
            }
        Require(xLeft>10&&xRight>10&&sampled>100&&holes<8,
                "Actual 2:1 terrain failed projected seam/coverage verification: "+std::to_string(xLeft)+"/"+
                std::to_string(xRight)+" samples="+std::to_string(sampled)+" discrepancies="+std::to_string(holes));
        if(!ocean) Save(gpu,directory,"planet_d32_terrain_compare.ppm");
        std::printf("Actual Earth 2:1 %s draw: %zu triangles %.1f..%.1f m; %u verified ray/triangle depth samples "
                    "(%u/%u on coarse/fine sides near seam), %u edge/coverage differences; max D32 delta %.8g m\n",
                    ocean?"seabed":"land",draw.size()/3,minAltitude,maxAltitude,sampled,xLeft,xRight,holes,maxDifference);
    }

    // Real closed cohort, not another proxy drawn over a separate patch.
    // Orbit checks the silhouette. A closer oblique view points straight
    // at the boundary between +X and the refined -Z face.
    void ClosedGlobe(Raster& gpu,double altitude,bool orbit)
    {
        namespace Globe=UnifiedField::PlanetClosedEarth;
        Globe::Result result;
        Require(Globe::Build(result)==Globe::Status::Ok,"Closed Earth generation failed");
        const auto& m=result.mesh;
        const auto centre=result.sceneCentre;
        const D3 center{centre.x,centre.y,centre.z};
        const D3 out=Unit({1,.073,-1});
        const auto radius=G::EarthSurfaceWindow.radius;
        const auto scale=G::MetresPerSceneUnit;
        const D3 eyeLocal=Mul(out,(radius+altitude)/scale), eye=Add(center,eyeLocal);
        auto c=A::Camera(altitude,Mul(out,-1),{0,1,0},Width,Height);
        Require(G::BuildOpticalFrame({eye[0],eye[1],eye[2]},100000,1,c.frame)==A::Status::Ok,
                "Could not build geocentric globe camera frame");
        c.upTanY[3]=orbit?.90f:.49f;
        c.rightTanX[3]=c.upTanY[3]*float(Width)/float(Height);
        c.depth[0]=orbit?1.0f:.08f;
        c.forwardMax[3]=5000;
        namespace F=UnifiedField::PlanetFrame;
        namespace Relative=UnifiedField::PlanetRelativeMesh;
        F::Frame frame;
        F::Position eyePosition, centrePosition;
        Require(G::EncodeScenePosition({eye[0],eye[1],eye[2]},eyePosition) &&
                G::EncodeScenePosition(centre,centrePosition) &&
                frame.Init(G::SceneLattice,eyePosition.key,eyePosition)==F::Status::Ok,
                "Could not encode the large-world globe camera");
        std::vector<Relative::Vertex> packed;
        Require(Relative::PackPreviewVertices(frame,centrePosition,m.vertices,8.,Relative::History::Reset,packed)
                    ==Relative::Status::Ok,
                "Closed globe camera-relative batch missed its 8 m float step budget");
        std::vector<Vertex> draw;
        A::Triangles tris;
        draw.reserve(m.indices.size()); tris.reserve(m.indices.size()/3);
        for(size_t i=0;i<m.indices.size();i+=3)
        {
            std::array<D3,3> tri{};
            for(unsigned j=0;j<3;++j)
            {
                const auto& p=packed.at(m.indices.at(i+j)).current;
                const auto f=Pack({p.x/scale,p.y/scale,p.z/scale},0);
                tri[j]=AsD3(f);
                draw.push_back({f,{.16f,.085f,.042f,1.0f}});
            }
            tris.push_back({tri[0],tri[1],tri[2]});
        }
        gpu.Render(c,draw);
        if(orbit) CheckGpuPack(gpu);
        unsigned opaque=0, sky=0, missed=0, extra=0, coarseSide=0, refinedSide=0;
        double maxDelta=0.0, maxRelative=0.0;
        for(uint32_t y=1;y<Height;y+=2)
            for(uint32_t x=1;x<Width;x+=2)
            {
                const double actual=gpu.Depth()[y*Width+x];
                const auto ray=A::Direction(c,x,y);
                const auto hit=A::Trace({},ray,tris,1);
                if(!hit.style)
                {
                    ++sky;
                    if(actual>0) ++extra;
                    continue;
                }
                ++opaque;
                if(actual<=0) {++missed; continue;}
                const double raster=c.depth[0]/actual/Dot(ray,AsD3(c.forwardMax));
                maxDelta=(std::max)(maxDelta,std::abs(raster-hit.nearest)*scale);
                maxRelative=(std::max)(maxRelative,std::abs(raster/hit.nearest-1.0));
                const auto local=Add(eyeLocal,Mul(ray,hit.nearest));
                (local[0]>-local[2]?coarseSide:refinedSide)++;
            }
        // Raster subpixel quantization can shift the interpolation along
        // a grazing, planet-distance facet. Keep coverage exact and cap
        // both the metre and the relative error against uploaded triangles.
        Require(opaque>200 && coarseSide>60 && refinedSide>60 && (!orbit || sky>400) &&
                maxDelta<(orbit?60.0:12.0) && maxRelative<2e-5 && missed==0 && extra==0,
                "Closed globe raster coverage/depth diverged: "+std::to_string(opaque)+"/"+std::to_string(sky)+
                " missed="+std::to_string(missed)+" extra="+std::to_string(extra)+" max m="+std::to_string(maxDelta));
        std::printf("Actual D32 closed globe at %.0f km: %u opaque/%u sky sampled pixels, %u/%u on both sides, "
                    "0 holes/extra pixels, max uploaded-geometry depth delta %.8g m\n",
                    altitude/1000,opaque,sky,coarseSide,refinedSide,maxDelta);
    }
}

int main()
{
    try
    {
        D32Aerial::Raster gpu; gpu.Init();
        D32Aerial::Cards(gpu);
        D32Aerial::Vacuum(gpu);
        const char* dir=std::getenv("PLANET_D32_IMAGES");
        const std::filesystem::path path=dir ? dir : "";
        Require(path.empty() || path.is_absolute(),"Use an absolute image directory");
        using Orientation=UnifiedField::PlanetAdaptiveEarthWindow::Orientation;
        D32Aerial::Earth(gpu,path,Orientation::PositiveY);
        D32Aerial::Earth(gpu,path,Orientation::NegativeZ);
        D32Aerial::ClosedGlobe(gpu,4500000,true);
        D32Aerial::ClosedGlobe(gpu,400000,false);
    }
    catch(const std::exception& e) {std::fprintf(stderr,"%s\n",e.what());return 1;}
}
