/*
Standalone perspective reverse-Z aerial compositor (software Vulkan only).
CPU ray/triangle fixtures pack raw near/viewZ + un-fogged surface radiance.
This does not rasterize a D32 texture or run the engine. Optional absolute
PLANET_AERIAL_IMAGES directory receives media-free and composed PPM images.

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
"${CXX:-c++}" -std=c++20 -O2 -Wall -Wextra -Werror -pedantic -I "$headers" -I "$root/source" -I "$scratch" \
   "$root/tools/test_planet_aerial_surface.cpp" -l:libvulkan.so.1 -o test
printf '%s\n' '[numthreads(8,8,1)] void DispatchPlanetAerialSurface(uint3 id : SV_DispatchThreadID) {}' > no_depth.hlsl
args=(-T cs_6_0 -O3 -WX -Ges -Gis -I "$root/shader/hlsl")
for entry in BuildPlanetSunLut PublishPlanetSunLut DispatchPlanetAerialSurface; do
  if [[ $entry != DispatchPlanetAerialSurface ]]; then file="$root/shader/hlsl/UnifiedPlanetSunLutCS.hlsl"
  elif [[ ${PLANET_AERIAL_NO_DEPTH:-0} == 1 ]]; then file=no_depth.hlsl
  else file="$root/shader/hlsl/UnifiedPlanetAerialSurfacePreviewCS.hlsl"
  fi
  "$compiler" "${args[@]}" -E "$entry" "$file" -Fc "$entry.ll" -Fo "$entry.dxil"
  "$compiler" "${args[@]}" -E "$entry" -spirv -fspv-target-env=vulkan1.2 -fvk-use-dx-layout \
      -fvk-t-shift 1 0 -fvk-u-shift 4 0 "$file" -Fo "$entry.spv"
done
./test
*/

#include "sky_oracle.inc"
#include "rendering/field/planetpreviewgeometry.h"
#include <cstdlib>
#include <filesystem>
#include <limits>

namespace AerialFixture
{
    namespace Geom=UnifiedField::PlanetPreviewGeometry;
    using PlanetSkyFixture::Status;
    using PlanetSkyFixture::D3;
    using PlanetSkyFixture::Unit;
    using PlanetSkyFixture::Mul;
    using PlanetSkyFixture::Add;
    using PlanetSkyFixture::Dot;
    using PlanetSkyFixture::AsD3;

    struct Key { float radius, thickness; uint32_t profile,epoch,width,height,samples,reserved; };
    struct Constants
    {
        PlanetSkyFixture::Atmos::ShaderFrame frame;
        F4 betaR,betaAbs,sunG;
        U4 budget;
        Key key;
        F4 forwardMax,rightTanX,upTanY,sun;
        U4 size;
        F4 depth; // positive scene near plane, XY NDC jitter, reserved
    };
    struct Pixel
    {
        F4 l, t, color;
        float start,end;
        uint32_t status,receiver;
    };
    static_assert(sizeof(Constants)==224 && sizeof(Pixel)==64);
    constexpr uint32_t W=129,H=73;
    constexpr F4 EmptyT{1,1,1,1}, Background{.0002f,.00035f,.00072f,0};
    constexpr uint32_t None=0,Sky=1,Surface=2,Datum=3;
    constexpr uint32_t V(Status status) {return static_cast<uint32_t>(status);}

    D3 Cross(D3 a,D3 b)
    {
        return {a[1]*b[2]-a[2]*b[1],a[2]*b[0]-a[0]*b[2],a[0]*b[1]-a[1]*b[0]};
    }
    F4 Pack(D3 a,float w) {return {float(a[0]),float(a[1]),float(a[2]),w};}

    Constants Camera(double altitude,D3 forward,D3 up,uint32_t w,uint32_t h)
    {
        Constants c{};
        Require(Geom::BuildOpticalFrame({0,altitude/Geom::MetresPerSceneUnit,0},100000,1,c.frame)==Status::Ok,
                "Fixture cannot build shared planet camera");
        forward=Unit(forward);
        const D3 right=Unit(Cross(up,forward));
        const D3 cameraUp=Unit(Cross(forward,right));
        c.forwardMax=Pack(forward,2500);
        c.rightTanX=Pack(right,.22f*float(w)/float(h));
        c.upTanY=Pack(cameraUp,.22f);
        c.sun=Pack(Unit({-.23,-.009,.97}),0);
        c.betaR={5.8e-6f,13.5e-6f,33.1e-6f,21.0e-6f};
        c.betaAbs={.65e-6f,1.881e-6f,.085e-6f,23.31e-6f};
        c.sunG={1,1,1,.77f};
        c.budget={32,16,0,0};
        c.key={c.frame.groundRadiusMetres,c.frame.thicknessMetres,1,11,256,64,64,0};
        c.size={w,h,1,0};
        c.depth={.02f,.017f,-.013f,0};
        return c;
    }

    D3 Direction(const Constants& c,uint32_t x,uint32_t y)
    {
        const double nx=(2.0*(double(x)+.5)/c.size[0]-1.0-c.depth[1])*c.rightTanX[3];
        const double ny=(1.0-2.0*(double(y)+.5)/c.size[1]-c.depth[2])*c.upTanY[3];
        return Unit(Add(AsD3(c.forwardMax),Add(Mul(AsD3(c.rightTanX),nx),Mul(AsD3(c.upTanY),ny))));
    }
    float ReverseDepth(const Constants& c,D3 d,double distance)
    {
        return float(c.depth[0]/(distance*Dot(d,AsD3(c.forwardMax))));
    }
    PlanetSkyFixture::Query OpticalQuery(const Constants& c,D3 d,double distance)
    {
        return {c.frame,c.betaR,c.betaAbs,c.sunG,c.budget,Pack(d,float(distance)),c.sun};
    }

    class Vulkan
    {
        Harness& h;
        VkPipeline build,publish,preview;
    public:
        explicit Vulkan(Harness& a):h(a),build(h.Compile("BuildPlanetSunLut.spv","BuildPlanetSunLut")),
          publish(h.Compile("PublishPlanetSunLut.spv","PublishPlanetSunLut")),
          preview(h.Compile("DispatchPlanetAerialSurface.spv","DispatchPlanetAerialSurface")) {}
        void Build(Buffer& key,Buffer& table,Buffer& meta)
        {
            Harness::Fill(meta,0);
            h.Bind(0,key); h.Bind(4,table); h.Bind(5,meta);
            const auto& k=*key.As<Key>();
            h.Dispatch({{build,(k.width*k.height+63u)/64u},{publish,1}});
            Require(meta.As<uint32_t>()[9]==k.epoch,"Sun table publication failed");
        }
        void Render(Buffer& cb,Buffer& table,Buffer& meta,Buffer& scene,Buffer& output,
                    VkDeviceSize inputRange=VK_WHOLE_SIZE,VkDeviceSize outputRange=VK_WHOLE_SIZE)
        {
            Harness::Fill(output,0xcc);
            h.Bind(0,cb); h.Bind(1,table); h.Bind(2,meta); h.Bind(3,scene,inputRange); h.Bind(4,output,outputRange);
            const auto& c=*cb.As<Constants>();
            h.Dispatch({{preview,((c.size[0]+7)/8)*((c.size[1]+7)/8)+2}});
            Require(Tail(output,size_t(c.size[0])*c.size[1]*sizeof(Pixel)),"Aerial shader wrote output padding");
        }
    };

    struct Triangle { D3 a,b,c; };
    struct Hit { double nearest=std::numeric_limits<double>::infinity(); unsigned style=0; };
    using Triangles=std::vector<Triangle>;

    // Instrumented terrain surrogate: finite, vertical triangulated ridges
    // anchored in the same scene units. Does not imply real terrain shadows,
    // normals, slopes, rasterization, LOD or native depth sampling.
    Triangles Ridge(double range,std::initializer_list<std::array<double,2>> peaks)
    {
        const std::vector<std::array<double,2>> p(peaks);
        Triangles triangles;
        for (size_t i=1;i<p.size();++i)
        {
            const D3 lo{p[i-1][0],0,range}, hi{p[i][0],0,range};
            const D3 peakLo{p[i-1][0],p[i-1][1],range}, peakHi{p[i][0],p[i][1],range};
            triangles.push_back({lo,hi,peakLo});
            triangles.push_back({peakLo,hi,peakHi});
        }
        return triangles;
    }

    double Distance(D3 eye,D3 ray,Triangle tri)
    {
        // Independent double ray/triangle intersection (no packed depth /
        // shader reconstruction involved). Two-sided fixture triangles.
        const D3 a=Add(tri.a,Mul(eye,-1)), b=Add(tri.b,Mul(eye,-1)), c=Add(tri.c,Mul(eye,-1));
        const D3 e1=Add(b,Mul(a,-1)),e2=Add(c,Mul(a,-1));
        const D3 p=Cross(ray,e2), s=Mul(a,-1),q=Cross(s,e1);
        const double det=Dot(e1,p);
        if (std::abs(det)<1e-13) return std::numeric_limits<double>::infinity();
        const double u=Dot(s,p)/det, v=Dot(ray,q)/det, t=Dot(e2,q)/det;
        return u>=0 && v>=0 && u+v<=1 && t>0 ? t : std::numeric_limits<double>::infinity();
    }
    Hit Trace(D3 eye,D3 ray,const Triangles& triangles,unsigned style)
    {
        Hit out;
        for (const auto& triangle : triangles)
        {
            const double t=Distance(eye,ray,triangle);
            if (t<out.nearest) out={t,style};
        }
        return out;
    }
    void Neutral(const Pixel& p,uint32_t status,uint32_t receiver)
    {
        Require(p.status==status && p.receiver==receiver && p.l==F4{} && p.t==EmptyT && p.start==0 && p.end==0,
                "Non-integrating ray did not supply its expected status and optical identity");
    }

    void Save(const std::filesystem::path& dir,Buffer& out,Buffer& raw)
    {
        if (dir.empty()) return;
        std::filesystem::create_directories(dir);
        std::ofstream file(dir/"planet_mountain_aerial_compare.ppm",std::ios::binary);
        Require(file.good(),"Could not save comparison preview");
        file<<"P6\n"<<2*W+1<<" "<<H<<"\n255\n";
        for(uint32_t y=0;y<H;++y)
            for(uint32_t x=0;x<2*W+1;++x)
            {
                F4 color{};
                if(x<W)
                {
                    const auto j=y*W+x;
                    // Same integrated sky both sides, to isolate atmospheric
                    // perspective on surfaces. Left does not apply L/T to terrain.
                    color=out.As<Pixel>()[j].receiver==Surface ? raw.As<F4>()[j] : out.As<Pixel>()[j].color;
                }
                else if(x>W) color=out.As<Pixel>()[y*W+x-W-1].color;
                else color={.45f,.45f,.45f,1};
                std::array<unsigned char,3> bytes{};
                for(unsigned i=0;i<3;++i)
                {
                    const float mapped=1.0f-std::exp(-4.1f*std::max(0.0f,color[i]));
                    const float srgb=mapped<=.0031308f ? mapped*12.92f : 1.055f*std::pow(mapped,1/2.4f)-.055f;
                    bytes[i]=static_cast<unsigned char>(std::lround(std::clamp(srgb,0.0f,1.0f)*255.0f));
                }
                file.write(reinterpret_cast<const char*>(bytes.data()),bytes.size());
            }
        Require(file.good(),"Comparison preview write failed");
    }

    void Run(Harness& h,const std::filesystem::path& directory)
    {
        constexpr size_t N=W*H;
        auto camera=Camera(1600,{0,.025,1},{0,1,0},W,H);
        Buffer constants,key,table,meta,scene,output,direct;
        h.Alloc(constants,sizeof(Constants)); h.Alloc(key,sizeof(Key));
        h.Alloc(table,camera.key.width*camera.key.height*sizeof(F4)); h.Alloc(meta,48);
        h.Alloc(scene,N*sizeof(F4)); h.Alloc(output,(N+5)*sizeof(Pixel)); h.Alloc(direct,(N+5)*sizeof(Pixel));
        auto* input=scene.As<F4>(); auto* p=output.As<Pixel>(); const auto* a=direct.As<Pixel>();
        *key.As<Key>()=camera.key;
        *constants.As<Constants>()=camera;
        Vulkan gpu(h); gpu.Build(key,table,meta);
        const Triangles close=Ridge(7,{{-4,.08},{-2.3,.42},{-1.65,.86},{-1.03,.58},{-.8,.68},
            {-.48,.43},{-.24,.45},{.4,.16},{.9,.30},{1.8,.02}});
        const Triangles far=Ridge(26,{{-12,.05},{-8,1.4},{-5,2.7},{-3,2.35},{-1.9,2.97},{.7,2.15},
            {2.2,2.5},{3.7,1.56},{5.7,2.3},{7.8,1.08},{10,.4},{13,.08}});
        const D3 eye{0,1600/Geom::MetresPerSceneUnit,0};
        std::vector<Hit> chosen(N);
        std::vector<double> farT(N);
        unsigned overlap=0;
        size_t overlapPixel=N;
        for(uint32_t y=0;y<H;++y)
            for(uint32_t x=0;x<W;++x)
            {
                const size_t i=y*W+x;
                const D3 d=Direction(camera,x,y);
                const Hit near=Trace(eye,d,close,1), distant=Trace(eye,d,far,2);
                farT[i]=distant.nearest;
                chosen[i]=near.nearest<distant.nearest?near:distant;
                if (near.style && distant.style)
                {
                    Require(ReverseDepth(camera,d,near.nearest)>ReverseDepth(camera,d,distant.nearest),
                            "Reverse-Z fixture did not select nearest geometry");
                    ++overlap;
                    if(overlapPixel==N) overlapPixel=i;
                }
                if(!chosen[i].style) input[i]=Background;
                else
                {
                    // Lighting-independent color keeps pure aerial effects
                    // measurable; both layers have the same raw material.
                    input[i]={.105f,.070f,.044f,ReverseDepth(camera,d,chosen[i].nearest)};
                }
            }
        Require(overlap>100,"No independent foreground/midground triangle overlap");
        gpu.Render(constants,table,meta,scene,output);
        Require(p[0].receiver!=0xccccccccu && p[N-1].receiver!=0xccccccccu,"Aerial preview did not write the image");
        constants.As<Constants>()->size[2]=0;
        gpu.Render(constants,table,meta,scene,direct);
        unsigned front=0,back=0,sky=0,datum=0,oracles=0;
        double fT=0,bT=0,maxDepth=0,maxL=0,maxO=0,maxOT=0,minWrongDifference=1e9;
        for(uint32_t y=0;y<H;++y)
            for(uint32_t x=0;x<W;++x)
            {
                const size_t i=y*W+x;
                const Pixel& out=p[i];
                Require(out.receiver==a[i].receiver && out.status==a[i].status && out.start==a[i].start &&
                        out.end==a[i].end && out.t==a[i].t,"Cached and direct passes disagreed on occlusion or T");
                for(unsigned c=0;c<3;++c)
                {
                    maxL=std::max(maxL,std::abs(double(out.l[c])-a[i].l[c]));
                    const float receiver=out.receiver==Datum ? 0.0f : input[i][c];
                    Require(std::abs(out.color[c]-(out.l[c]+out.t[c]*receiver))<2e-7f,
                            "Aerial media applied twice or used the wrong receiver");
                }
                if(out.receiver==Sky) {++sky; continue;}
                if(out.receiver==Datum) {++datum; continue;}
                Require(out.receiver==Surface && chosen[i].style!=0 && out.status==0,
                        "A mountain pixel was missed or an invalid mask was emitted");
                const bool near=chosen[i].style==1;
                if(near) {++front;fT+=out.t[2];} else {++back;bT+=out.t[2];}
                const double expected=chosen[i].nearest*Geom::MetresPerSceneUnit;
                const double err=std::abs(out.end-expected);
                Require(err<.25,"Off-axis or jittered depth did not decode to a ray distance in metres");
                maxDepth=std::max(maxDepth,err);
                if(oracles<12 && (17u*x+31u*y)%127u==0u)
                {
                    const auto ref=PlanetSkyFixture::Reference(OpticalQuery(camera,Direction(camera,x,y),chosen[i].nearest));
                    Require(!ref.span.ground,"Triangle fixture sampled beyond the hard reference sphere");
                    for(unsigned c=0;c<3;++c)
                    {
                        const double l=std::abs(out.l[c]-ref.l[c]), t=std::abs(out.t[c]-ref.t[c]);
                        Require(l<.0025 && t<.008,"Aerial RGB did not match independent optically clipped CPU ray");
                        maxO=std::max(maxO,l); maxOT=std::max(maxOT,t);
                    }
                    minWrongDifference=std::min(minWrongDifference,std::abs((camera.depth[0]/double(input[i][3]))*
                        Geom::MetresPerSceneUnit-expected));
                    ++oracles;
                }
            }
        Require(front>100 && back>100 && sky>100 && datum>100 && fT/front>bT/back && maxL<.002 &&
                oracles==12 && minWrongDifference>.2,"Missing foreground, background, ground, or known off-axis profile");
        Save(directory,output,scene);
        std::printf("Occlusion image %zu px: %u near, %u far, %u sky, %u datum; %u triangle overlaps, "
                    "mean near/far blue T %.7f/%.7f, max endpoint error %.8g m\n",
                    N,front,back,sky,datum,overlap,fT/front,bT/back,maxDepth);

        // Change only the resolved depth/color on an overlapped ray. The
        // geometrically farther triangle becomes the receiver and gains haze.
        *constants.As<Constants>()=camera;
        const uint32_t px=uint32_t(overlapPixel%W),py=uint32_t(overlapPixel/W);
        const D3 d=Direction(camera,px,py);
        const Pixel old=p[overlapPixel];
        input[overlapPixel][3]=ReverseDepth(camera,d,farT[overlapPixel]);
        gpu.Render(constants,table,meta,scene,output);
        const Pixel farther=p[overlapPixel];
        Require(farther.receiver==Surface && farther.end>old.end && farther.t[2]<old.t[2] &&
                std::abs(farther.end-farT[overlapPixel]*Geom::MetresPerSceneUnit)<.25,
                "Changing reverse-Z to the farther layer did not change occlusion/attenuation");
        input[overlapPixel][1]+=.25f;
        gpu.Render(constants,table,meta,scene,output);
        Require(p[overlapPixel].l==farther.l && p[overlapPixel].t==farther.t &&
                std::abs(p[overlapPixel].color[1]-farther.color[1]-.25f*farther.t[1])<1e-7f &&
                meta.As<uint32_t>()[9]==camera.key.epoch,"Surface color update changed media instead of its receiver");

        auto outer=Camera(530000,{0,-1,0},{0,0,1},11,1);
        outer.depth[1]=0; outer.depth[2]=0; outer.rightTanX[3]=.16f;
        *constants.As<Constants>()=outer;
        for(size_t i=0;i<11;++i)
        {
            const D3 rd=Direction(outer,uint32_t(i),0);
            input[i]={.9f,.2f,.15f,ReverseDepth(outer,rd,200)};
        }
        input[0][3]=-0.0f; // either signed zero is clear, never opaque
        input[1][3]=ReverseDepth(outer,Direction(outer,1,0),31);
        input[2][3]=-0.1f;
        input[3][3]=std::numeric_limits<float>::infinity();
        input[4][3]=std::numeric_limits<float>::quiet_NaN();
        input[5][3]=1.01f;
        input[6][3]=std::numeric_limits<float>::denorm_min();
        input[7][3]=1e-10f;
        const float maskedRed=input[8][0];
        input[9][0]=std::numeric_limits<float>::quiet_NaN(); // invalid raw receiver, always refused
        input[10][3]=ReverseDepth(outer,Direction(outer,10,0),120);
        gpu.Render(constants,table,meta,scene,output);
        Require(p[0].receiver==Datum && p[0].status==0,"Clear ray through planet did not hit the datum");
        Neutral(p[1],V(Status::Miss),Surface);
        Require(p[1].color==F4{.9f,.2f,.15f,1},"Vacuum foreground lost its original un-fogged color");
        for (size_t i=2;i<=7;++i)
        {
            Neutral(p[i],V(Status::InvalidInput),None);
            Require(p[i].color==F4{},"Malformed depth leaked a scene receiver");
        }
        Require(p[8].receiver==Datum && p[8].status==0 && p[8].end<200*Geom::MetresPerSceneUnit &&
                p[8].color[0]==p[8].l[0] && p[8].color[0]<maskedRed,
                "Behind-datum surface contributed to a planet-blocked pixel");
        Neutral(p[9],V(Status::InvalidInput),None);
        Require(p[10].receiver==Surface && p[10].status==0 && p[10].t[2]<1 && p[10].t[2]>0 &&
                p[10].end<530000.0f,"Foreground within atmosphere did not win against the datum");
        gpu.Render(constants,table,meta,scene,output,10*sizeof(F4));
        Require(Tail(output,0),"Short scene input wrote a partial output");
        gpu.Render(constants,table,meta,scene,output,VK_WHOLE_SIZE,10*sizeof(Pixel));
        Require(Tail(output,0),"Short output wrote a partial image");
        constants.As<Constants>()->depth[0]=0;
        gpu.Render(constants,table,meta,scene,output);
        for(size_t i=0;i<11;++i) Neutral(p[i],V(Status::InvalidInput),None);
        constants.As<Constants>()->depth[0]=std::numeric_limits<float>::denorm_min();
        gpu.Render(constants,table,meta,scene,output);
        for(size_t i=0;i<11;++i) Neutral(p[i],V(Status::InvalidInput),None);

        // Binary-exact axial tie: altitude 524288 m, ground hit 128 scene
        // units, near 2^-6, reverse depth 2^-13. A host surface at the tie
        // must not leak through the deliberately opaque spherical datum.
        auto tied=Camera(524288,{0,-1,0},{0,0,1},1,1);
        tied.depth={0x1p-6f,0,0,0};
        *constants.As<Constants>()=tied;
        input[0]={.9f,.2f,.15f,0x1p-13f};
        gpu.Render(constants,table,meta,scene,output);
        Require(p[0].receiver==Datum && p[0].status==0 && p[0].color[0]==p[0].l[0] &&
                std::abs(p[0].end-524288.0f)<.1f,"A surface exactly at the datum leaked radiance");
        input[0][3]=ReverseDepth(tied,{0,-1,0},128.0-1.0/128.0);
        gpu.Render(constants,table,meta,scene,output);
        Require(p[0].receiver==Surface && p[0].status==0 && p[0].color[0]>p[0].l[0] &&
                std::abs(p[0].end-524256.0f)<.1f,"Definite foreground 32m before the datum was lost");
        std::printf("Validated opaque, datum (incl. exact tie), clear, vacuum, invalid masks and color-only update; "
                    "max cached/direct L %.8g, CPU L %.8g/T %.8g across %u clipped rays\n",
                    maxL,maxO,maxOT,oracles);
    }
}

int main()
{
    try
    {
        Harness h; h.Init();
        const char* dir=std::getenv("PLANET_AERIAL_IMAGES");
        const std::filesystem::path path=dir ? dir : "";
        Require(path.empty() || path.is_absolute(),"Use an absolute artifact directory");
        AerialFixture::Run(h,path);
    }
    catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}
