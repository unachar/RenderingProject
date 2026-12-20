/*
Actual software Vulkan graphics fixture. Normal opaque relief and a closer
object are drawn first; instanced tangent discs use the SAME reverse-Z D32
target. No host decision about a winning pixel occurs before readback.
Optional SPLAT_D32_PPM=<absolute filename> writes the middle camera frame.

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
sed -n '/^int main()$/q; p' "$root/tools/test_planet_aerial_d32.cpp" > splat_d32_raster.inc
"${CXX:-c++}" -std=c++20 -O2 -Wall -Wextra -Werror -pedantic -I "$headers" -I "$root/source" -I "$scratch" "$root/tools/test_planet_field_splat_d32.cpp" -l:libvulkan.so.1 -o test
spv=(-O3 -WX -Ges -Gis -I "$root/shader/hlsl" -spirv -fspv-target-env=vulkan1.2 -fvk-use-dx-layout)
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
  "$compiler" "${spv[@]}" -fvk-t-shift 1 0 -fvk-u-shift 4 0 "${defines[@]}" -T "$target" -E "$entry" "$file" -Fo "$entry.spv"
done
for stage in VS PS; do
  "$compiler" "${spv[@]}" -fvk-b-shift 1 0 -T "${stage,,}_6_0" -E main "$root/shader/hlsl/PlanetFieldSplat${stage}.hlsl" -Fo "Disc${stage}.spv"
done
./test
*/
#include "splat_d32_raster.inc"
#include "rendering/field/planetfieldsplatdraw.h"
#include "rendering/field/planetstonefield.h"

namespace SplatFixture {
namespace R=D32Aerial;
namespace G=UnifiedField::PlanetPreviewGeometry;
namespace S=UnifiedField::PlanetFieldSplat;
namespace D=UnifiedField::PlanetFieldSplatDraw;
using V=UnifiedField::Vec3;
constexpr unsigned W=R::Width,H=R::Height,Count=W*H;
constexpr float TanX=.8f,TanY=.55f,Near=.25f;
constexpr F4 Soil{.13f,.24f,.07f,1}, Wall{.15f,.17f,.5f,1};
constexpr unsigned Gold=0x5080ff,Red=0x3020ff,Hidden=0xf100ff;
constexpr F4 Rgb(unsigned mat) {return {float(mat&255)/255,float(mat>>8&255)/255,float(mat>>16&255)/255,1};}
struct Frame {std::vector<F4> color;std::vector<float> depth;};
class Gpu : public R::Raster {
    R::Pipeline disc{};
    R::GpuBuffer matrix{},data{};
    void BindSlot(uint32_t i,VkDescriptorType type,const R::GpuBuffer& b) {
        const VkDescriptorBufferInfo info{b.buffer,0,b.size};
        auto wr=Struct<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
        wr.dstSet=disc.set; wr.dstBinding=i; wr.descriptorCount=1; wr.descriptorType=type; wr.pBufferInfo=&info;
        vkUpdateDescriptorSets(device,1,&wr,0,nullptr);
    }
public:
    void Setup(){
        R::Raster::Init(1,1,1);
        constexpr auto ub=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,sb=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        Layout(disc,{Slot(0,sb,VK_SHADER_STAGE_VERTEX_BIT),Slot(1,ub,VK_SHADER_STAGE_VERTEX_BIT)});
        Create(matrix,64);Create(data,4096*sizeof(D::GpuSplat));BindSlot(0,sb,data);BindSlot(1,ub,matrix);
        const float m[16]{1/TanX,0,0,0,0,1/TanY,0,0,0,0,0,1,0,0,Near,0};
        std::memcpy(matrix.data,m,64);
        std::array<VkPipelineShaderStageCreateInfo,2> sh{};
        for(unsigned i=0;i<2;++i){
            sh[i]=Struct<VkPipelineShaderStageCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
            sh[i].stage=i?VK_SHADER_STAGE_FRAGMENT_BIT:VK_SHADER_STAGE_VERTEX_BIT;
            sh[i].module=Shader(i?"DiscPS.spv":"DiscVS.spv");sh[i].pName="main";
        }
        auto vi=Struct<VkPipelineVertexInputStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO);
        auto ia=Struct<VkPipelineInputAssemblyStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO);
        ia.topology=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
        const VkViewport viewport{0,float(H),float(W),-float(H),0,1};
        const VkRect2D scissor{{0,0},{W,H}};
        auto vp=Struct<VkPipelineViewportStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO);
        vp.viewportCount=1;vp.pViewports=&viewport;vp.scissorCount=1;vp.pScissors=&scissor;
        auto rs=Struct<VkPipelineRasterizationStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO);
        rs.polygonMode=VK_POLYGON_MODE_FILL;rs.cullMode=VK_CULL_MODE_NONE;rs.lineWidth=1;
        auto ms=Struct<VkPipelineMultisampleStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO);
        ms.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;
        auto ds=Struct<VkPipelineDepthStencilStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO);
        ds.depthTestEnable=VK_TRUE;ds.depthWriteEnable=VK_TRUE;ds.depthCompareOp=VK_COMPARE_OP_GREATER;
        VkPipelineColorBlendAttachmentState attachment{};attachment.colorWriteMask=15;
        auto blend=Struct<VkPipelineColorBlendStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO);
        blend.attachmentCount=1;blend.pAttachments=&attachment;
        auto p=Struct<VkGraphicsPipelineCreateInfo>(VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
        p.stageCount=2;p.pStages=sh.data();p.pVertexInputState=&vi;p.pInputAssemblyState=&ia;p.pViewportState=&vp;
        p.pRasterizationState=&rs;p.pMultisampleState=&ms;p.pDepthStencilState=&ds;p.pColorBlendState=&blend;
        p.layout=disc.layout;p.renderPass=pass;
        auto status=vkCreateGraphicsPipelines(device,VK_NULL_HANDLE,1,&p,nullptr,&disc.pipeline);
        for(auto& s:sh) vkDestroyShaderModule(device,s.module,nullptr);
        Vk(status,"Create tangent disc pipeline");
    }
    ~Gpu() override {if(device){vkDeviceWaitIdle(device);Release(disc);Release(data);Release(matrix);}}
    Frame Draw(const std::vector<R::Vertex>& mesh,const std::vector<D::GpuSplat>& records){
        Require(!mesh.empty()&&mesh.size()%3==0&&mesh.size()*sizeof(R::Vertex)<=vertices.size,"invalid mesh upload");
        Require(records.size()*sizeof(D::GpuSplat)<=data.size,"too many test surfels");
        if(!records.empty())std::memcpy(data.data,records.data(),records.size()*sizeof(D::GpuSplat));
        std::memcpy(vertices.data,mesh.data(),mesh.size()*sizeof(R::Vertex));
        *camera.As<R::RasterCamera>()={{0,0,1,Near},{1,0,0,TanX},{0,1,0,TanY},{0,0,0,0}};
        Begin();
        std::array<VkClearValue,2> clear{};
        clear[0].color={{0,0,0,1}};clear[1].depthStencil={0,0};
        auto rp=Struct<VkRenderPassBeginInfo>(VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO);
        rp.renderPass=pass;rp.framebuffer=fb;rp.renderArea={{0,0},{W,H}};rp.clearValueCount=2;rp.pClearValues=clear.data();
        vkCmdBeginRenderPass(cmd,&rp,VK_SUBPASS_CONTENTS_INLINE);
        Use(graphic,VK_PIPELINE_BIND_POINT_GRAPHICS);vkCmdDraw(cmd,uint32_t(mesh.size()),1,0,0);
        if(!records.empty()){Use(disc,VK_PIPELINE_BIND_POINT_GRAPHICS);vkCmdDraw(cmd,4,uint32_t(records.size()),0,0);}
        vkCmdEndRenderPass(cmd);
        CopyReadback(depth,depthRead,VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,VK_IMAGE_ASPECT_DEPTH_BIT);
        CopyReadback(color,colorRead,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,VK_IMAGE_ASPECT_COLOR_BIT);
        Barrier(VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_HOST_READ_BIT);
        End();return {{Color(),Color()+Count},{Depth(),Depth()+Count}};
    }
};
auto Elev(V p,std::uint32_t seed){return UnifiedField::PlanetField::Elevation{PlanetRelief::EarthLike(p,seed),1};}
double Ground(V p){return G::EarthSurfaceWindow.SampleAt(p,Elev).value;}
double Z(double x,double y,double base){
    double a=base-100.,b=base+100.;
    Require(Ground({x,y,a})>0 && Ground({x,y,b})<0,"Failed to bracket local relief");
    for(unsigned i=0;i<38;++i){double m=(a+b)/2;if(Ground({x,y,m})>0)a=m;else b=m;}
    return (a+b)/2;
}
auto Mesh(V eye,double base){
    std::vector<R::Vertex> m;
    auto point=[&](double x,double y,double z,F4 color){
        return R::Vertex{{float(x-eye.x),float(y-eye.y),float(z-eye.z),0},color};
    };
    const auto tri=[&](auto a,auto b,auto c,auto d){m.insert(m.end(),{a,b,c,c,b,d});};
    for(int y=-8;y<8;y+=2)for(int x=-9;x<9;x+=2){
        auto p=[&](int xx,int yy){return point(xx,yy,Z(xx,yy,base),Soil);};
        tri(p(x,y),p(x+2,y),p(x,y+2),p(x+2,y+2));
    }
    tri(point(-.42,-.75,base-4.,Wall),point(.33,-.75,base-4.,Wall),
        point(-.42,.65,base-4.,Wall),point(.33,.65,base-4.,Wall));
    return m;
}
double Dot(V a,V b){return a.x*b.x+a.y*b.y+a.z*b.z;}
bool ColorEq(const F4& a,const F4& b){for(int k=0;k<4;++k)if(std::abs(a[k]-b[k])>1e-6)return false;return true;}
void Run(){
    const double base=-G::EarthSurfaceWindow.radius-Elev({0,0,-1},G::EarthSurfaceWindow.seed).height;
    // Compose the production fixed, seeded stone catalogue with Earth relief.
    // Draw its extracted material samples over the existing relief mesh.
    namespace Stone=UnifiedField::PlanetStoneField;
    Stone::Options opts;
    opts.anchorDirection={-1.35/G::EarthSurfaceWindow.radius,0,-1};
    opts.seed=41;opts.count=6;opts.spanMetres=2.35;opts.minRadiusMetres=.50;opts.maxRadiusMetres=.85;
    opts.material=Gold;
    Stone::Catalogue catalogue;
    Require(Stone::Build(G::EarthSurfaceWindow,opts,Elev,catalogue)==Stone::Status::Ok,"Stone catalogue failed");
    auto field=[&](V p){
        const auto original=G::EarthSurfaceWindow.SampleAt(p,Elev);
        return Stone::SampleAt(catalogue,p,original);
    };
    std::vector<S::Splat> samples;
    Require(S::Build({{-3.5,-2.0,base-2.0},.25,16,4096},field,samples)==S::Status::Ok,"Stone extraction failed");
    std::vector<S::Splat> visible;
    for(const auto& s:samples)if(s.material==Gold)visible.push_back(s);
    const auto rocks=visible.size();Require(rocks>30,"Expected visible stone sample sites");
    // Frame-fixed geometry (not UI overlays): one tilted foreground disc, one
    // buried disc with the same projection crossing different depth material.
    visible.push_back({{1.65,.05,base-2},{.6,0,-.8},.8,Red});
    visible.push_back({{2.3,.05,base+2},{0,0,-1},1.5,Hidden});
    Gpu gpu;gpu.Setup();
    unsigned long totals[5]{};double worst=0;unsigned ambiguous=0;
    for(const double shift: {-.17,0.,.19}){
        const V eye{shift,0,base-6.};
        const auto mesh=Mesh(eye,base);
        std::vector<D::GpuSplat> upload;
        Require(D::Pack(visible,eye,upload)==D::Status::Ok,"Camera-relative surfel pack failed");
        const Frame before=gpu.Draw(mesh,{}),after=gpu.Draw(mesh,upload);
        auto rev=upload;std::reverse(rev.begin(),rev.end());
        const Frame reversed=gpu.Draw(mesh,rev);
        unsigned wall=0,soil=0,rockCount=0,red=0,lost=0,wallWithRock=0;
        for(unsigned y=0;y<H;++y)for(unsigned x=0;x<W;++x){
            const auto i=y*W+x;
            const V ray{(2.*(x+.5)/W-1)*TanX,(1-2.*(y+.5)/H)*TanY,1};
            Require(before.depth[i]>0 && !ColorEq(after.color[i],Rgb(Hidden)),"Hole in mesh or buried material visible");
            Require(std::abs(after.depth[i]-reversed.depth[i])<3e-7 &&
                    ColorEq(after.color[i],reversed.color[i]),"Non-tie draw-order dependence");
            // Independent direct ray / tangent plane oracle in double for ALL
            // uploaded discs. Exclude only the ~subpixel epsilon at silhouettes
            // where fixed raster rules may disagree, never occluder invariants.
            double best=before.depth[i]; F4 expected=before.color[i];bool edge=false,rockRay=false;
            for(const auto& s:upload){
                V n{s.nx,s.ny,s.nz},c{s.x,s.y,s.z};double d=Dot(n,ray);
                if(std::abs(d)<1.e-10)continue;
                double z=Dot(n,c)/d;if(z<=Near)continue;
                const double dx=z*ray.x-c.x,dy=z*ray.y-c.y,dz=z-c.z;
                const double q=(dx*dx+dy*dy+dz*dz)/(s.radius*s.radius);
                if(s.material==Gold&&q<.98)rockRay=true;
                if(std::abs(q-1)<.012)edge=true;
                if(q<=1&&Near/z>best){best=Near/z;expected=Rgb(s.material);}
            }
            if(ColorEq(before.color[i],Wall)){
                ++wall;wallWithRock+=rockRay;
                Require(before.color[i]==after.color[i]&&before.depth[i]==after.depth[i],"Leak through opaque wall");
            }else if(ColorEq(after.color[i],Soil)){
                ++soil;
                Require(before.color[i]==after.color[i]&&before.depth[i]==after.depth[i],"Mesh fallback changed");
            }else if(ColorEq(after.color[i],Rgb(Red)))++red;
            else if(ColorEq(after.color[i],Rgb(Gold)))++rockCount;
            else ++lost;
            if(edge){++ambiguous;continue;}
            const double err=std::abs(after.depth[i]-best);worst=std::max(worst,err);
            Require(err<2.e-5&&ColorEq(expected,after.color[i]),"Disc support/depth oracle mismatch at "+
                    std::to_string(x)+","+std::to_string(y)+" err "+std::to_string(err));
        }
        std::printf("shift %.2f, excluded %u, fallback %u, stone %u, tilted %u, unknown %u, behind-wall %u\n",shift,wall,soil,rockCount,red,lost,wallWithRock);
        Require(!lost && wall>100&&wallWithRock>10&&soil>500&&rockCount>20&&red>20,"Missing nonvacuous controls");
        totals[0]+=wall;totals[1]+=soil;totals[2]+=rockCount;totals[3]+=red;totals[4]+=wallWithRock;
        if(shift==0 && std::getenv("SPLAT_D32_PPM")){
            std::ofstream f(std::getenv("SPLAT_D32_PPM"),std::ios::binary);f<<"P6\n"<<W*2<<" "<<H<<"\n255\n";
            for(unsigned y=0;y<H;++y)for(const Frame* v:{&before,&after})for(unsigned x=0;x<W;++x)
                for(int k=0;k<3;++k)f.put(char(std::lround(255*std::clamp(v->color[y*W+x][k],0.f,1.f))));
            f.close();Require(!f.fail(),"Failed to save D32 preview");
        }
    }
    std::printf("3 translated physical-relief views, %zu extracted rock discs, wall %lu (%lu with rock behind), "
                "mesh fallback %lu, rock %lu, tilted control %lu, boundary-ambiguous %u, max raw D32 diff %.9g\n",
                rocks,totals[0],totals[4],totals[1],totals[2],totals[3],ambiguous,worst);
}
}
int main(){try{SplatFixture::Run();return 0;}catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}}
