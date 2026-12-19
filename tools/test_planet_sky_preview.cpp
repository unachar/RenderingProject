/*
Actual software Vulkan image dispatch for the standalone planet sky preview.
No D3D12/runtime integration or GPU timing claim. Run from the repo root.
Optionally set PLANET_PREVIEW_IMAGES to an absolute writable directory for
separate linear RGB radiance/transmittance PFMs and tone-mapped PPM previews.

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
  "$root/tools/test_planet_sky_preview.cpp" -l:libvulkan.so.1 -o test
./test --stub > no_preview.hlsl
args=(-T cs_6_0 -O3 -WX -Ges -Gis -I "$root/shader/hlsl")
for entry in BuildPlanetSunLut PublishPlanetSunLut DispatchPlanetSkyPreview; do
    if [[ $entry != DispatchPlanetSkyPreview ]]; then file="$root/shader/hlsl/UnifiedPlanetSunLutCS.hlsl"
    elif [[ ${PLANET_PREVIEW_NO_SHADER:-0} == 1 ]]; then file=no_preview.hlsl
    else file="$root/shader/hlsl/UnifiedPlanetSkyPreviewCS.hlsl"
    fi
    "$compiler" "${args[@]}" -E "$entry" "$file" -Fc "$entry.ll" -Fo "$entry.dxil"
    "$compiler" "${args[@]}" -E "$entry" -spirv -fspv-target-env=vulkan1.2 -fvk-use-dx-layout \
        -fvk-t-shift 1 0 -fvk-u-shift 3 0 "$file" -Fo "$entry.spv"
done
./test
*/

#include "sky_oracle.inc"
#include "rendering/field/planetpreviewgeometry.h"
#include <bit>
#include <cstdlib>
#include <filesystem>

namespace PlanetSkyImage
{
    namespace Geom=UnifiedField::PlanetPreviewGeometry;
    using PlanetSkyFixture::D3;
    using PlanetSkyFixture::Add;
    using PlanetSkyFixture::Dot;
    using PlanetSkyFixture::Mul;
    using PlanetSkyFixture::Unit;
    using PlanetSkyFixture::AsD3;
    using PlanetSkyFixture::Status;

    struct Key
    {
        float radius, thickness;
        uint32_t profile, epoch, width, height, samples, reserved;
    };
    struct Constants
    {
        PlanetSkyFixture::Atmos::ShaderFrame frame;
        F4 betaRayleighMieScatter, betaOzoneMieExtinction, sunAndG;
        U4 budgets;
        Key lut;
        F4 forwardMax, rightTanX, upTanY, sunDirection;
        U4 size;     // width, height, direct/cached, zero
    };
    struct Pixel
    {
        F4 radiance, transmittance;
        U4 state, cache; // state = sky status, ground, view evaluations, full solar evaluations
    };
    static_assert(sizeof(Constants)==208 && sizeof(Pixel)==64);

    constexpr const char* Stub=R"(
struct Pixel { float4 L,T; uint4 State,Cache; };
RWStructuredBuffer<Pixel> Out : register(u0);
[numthreads(8,8,1)]
void DispatchPlanetSkyPreview(uint3 id : SV_DispatchThreadID)
{
    // Only the correct production path may change the image's sentinel.
}
)";

    constexpr uint32_t Width=161, Height=97;
    constexpr F4 IdentityT{1,1,1,1};
    constexpr uint32_t Value(Status v) { return static_cast<uint32_t>(v); }
    constexpr uint32_t CacheNotReady=8, CacheMismatch=9;

    D3 Cross(D3 a,D3 b)
    {
        return {a[1]*b[2]-a[2]*b[1],a[2]*b[0]-a[0]*b[2],a[0]*b[1]-a[1]*b[0]};
    }
    F4 Packed(D3 x,float w) { return {float(x[0]),float(x[1]),float(x[2]),w}; }
    D3 Turn(D3 x) { return {x[1],-x[0],x[2]}; }

    Constants View(D3 radial,double h,D3 forward,D3 sun,float tanHalfY,uint32_t epoch)
    {
        Constants c{};
        constexpr auto center=Geom::CentreScene();
        const D3 scene=Add({center.x,center.y,center.z},
            Mul(radial,(Geom::EarthSurfaceWindow.radius+h)/Geom::MetresPerSceneUnit));
        Require(Geom::BuildOpticalFrame({scene[0],scene[1],scene[2]},100000.0,1.0,c.frame)==Status::Ok,
                "Scene-space camera could not build the shared optical frame");
        const D3 up=radial;
        forward=Unit(forward);
        const D3 right=Unit(Cross(up,forward));
        const D3 cameraUp=Unit(Cross(forward,right));
        c.forwardMax=Packed(forward,10000);
        c.rightTanX=Packed(right,tanHalfY*float(Width)/float(Height));
        c.upTanY=Packed(cameraUp,tanHalfY);
        c.sunDirection=Packed(Unit(sun),0);
        c.betaRayleighMieScatter={5.8e-6f,13.5e-6f,33.1e-6f,21.0e-6f};
        c.betaOzoneMieExtinction={.65e-6f,1.881e-6f,.085e-6f,23.31e-6f};
        c.sunAndG={1,1,1,.77f};
        c.budgets={32,16,0,0};
        c.lut={c.frame.groundRadiusMetres,c.frame.thicknessMetres,1,epoch,256,64,64,0};
        c.size={Width,Height,1,0};
        return c;
    }

    PlanetSkyFixture::Query Ray(const Constants& c,uint32_t x,uint32_t y)
    {
        const double nx=(2.0*(double(x)+.5)/c.size[0]-1.0)*c.rightTanX[3];
        const double ny=(1.0-2.0*(double(y)+.5)/c.size[1])*c.upTanY[3];
        const D3 d=Unit(Add(AsD3(c.forwardMax),Add(Mul(AsD3(c.rightTanX),nx),Mul(AsD3(c.upTanY),ny))));
        return {c.frame,c.betaRayleighMieScatter,c.betaOzoneMieExtinction,c.sunAndG,c.budgets,
                Packed(d,c.forwardMax[3]),c.sunDirection};
    }

    class Fixture
    {
        Harness& h;
        VkPipeline build,publish,preview;
    public:
        explicit Fixture(Harness& a):h(a),build(h.Compile("BuildPlanetSunLut.spv","BuildPlanetSunLut")),
            publish(h.Compile("PublishPlanetSunLut.spv","PublishPlanetSunLut")),
            preview(h.Compile("DispatchPlanetSkyPreview.spv","DispatchPlanetSkyPreview")) {}

        void Build(Buffer& key,Buffer& table,Buffer& metadata)
        {
            Harness::Fill(metadata,0);
            h.Bind(0,key); h.Bind(3,table); h.Bind(4,metadata);
            const auto& k=*key.As<Key>();
            h.Dispatch({{build,(k.width*k.height+63)/64},{publish,1}});
            Require(metadata.As<uint32_t>()[9]==k.epoch,"Solar LUT was not published");
        }
        void Render(Buffer& constants,Buffer& table,Buffer& metadata,Buffer& out,
                    VkDeviceSize shortOut=VK_WHOLE_SIZE,VkDeviceSize shortMeta=VK_WHOLE_SIZE)
        {
            Harness::Fill(out,0xcc);
            h.Bind(0,constants); h.Bind(1,table); h.Bind(2,metadata,shortMeta); h.Bind(3,out,shortOut);
            // Shared fixture dispatches arbitrary batches along X only. This
            // pass maps one flattened group to one 2-D 8×8 tile.
            const auto& c=*constants.As<Constants>();
            const uint32_t groups=((c.size[0]+7)/8)*((c.size[1]+7)/8);
            h.Dispatch({{preview,groups+2}});
        }
    };

    void Neutral(const Pixel& pixel,uint32_t status,bool ground=false)
    {
        Require(pixel.state[0]==status && pixel.state[1]==uint32_t(ground) &&
                pixel.radiance==F4{} && pixel.transmittance==IdentityT,
                "Invalid or non-medium pixel did not leave neutral optical output");
    }

    void Save(const std::filesystem::path& dir,const char* name,Buffer& frame)
    {
        if (dir.empty()) return;
        std::filesystem::create_directories(dir);
        // PFM is linear, not tone mapped and does not need a graphics library.
        static_assert(std::endian::native==std::endian::little);
        std::ofstream l(dir/(std::string(name)+"_radiance.pfm"),std::ios::binary);
        std::ofstream t(dir/(std::string(name)+"_transmittance.pfm"),std::ios::binary);
        std::ofstream image(dir/(std::string(name)+".ppm"),std::ios::binary);
        std::ofstream masks(dir/(std::string(name)+"_status.ppm"),std::ios::binary);
        Require(l.good()&&t.good()&&image.good()&&masks.good(),"Cannot write preview images");
        for (auto* f : {&l,&t}) *f<<"PF\n"<<Width<<" "<<Height<<"\n-1.0\n";
        for (auto* f : {&image,&masks}) *f<<"P6\n"<<Width<<" "<<Height<<"\n255\n";
        const Pixel* pixels=frame.As<Pixel>();
        for (uint32_t y=0;y<Height;++y)
            for (uint32_t x=0;x<Width;++x)
            {
                const auto& raw=pixels[(Height-1-y)*Width+x];
                l.write(reinterpret_cast<const char*>(raw.radiance.data()),3*sizeof(float));
                t.write(reinterpret_cast<const char*>(raw.transmittance.data()),3*sizeof(float));
                const auto& p=pixels[y*Width+x];
                // Diagnostic display: color management here is only output
                // encoding. Background is an explicit flat linear RGB color,
                // ground is a black silhouette, and no sun disc is painted on.
                const bool ok=p.state[0]==0 || p.state[0]==Value(Status::Miss) ||
                    p.state[0]==Value(Status::GroundBlocked);
                const std::array<float,3> background{.0002f,.00035f,.00072f};
                std::array<unsigned char,3> rgb{},mask{};
                for (unsigned i=0;i<3;++i)
                {
                    const float q=ok ? p.radiance[i]+(p.state[1]==0 ? p.transmittance[i]*background[i] : 0) : 0;
                    const float mapped=std::clamp(1.0f-std::exp(-4.3f*q),0.0f,1.0f);
                    const float srgb=mapped<=.0031308f ? mapped*12.92f : 1.055f*std::pow(mapped,1/2.4f)-.055f;
                    rgb[i]=static_cast<unsigned char>(std::lround(srgb*255.0f));
                }
                if (!ok) mask={255,0,255};
                else if (p.state[1]!=0) mask={0,0,40};
                else if (p.state[0]==Value(Status::Miss)) mask={24,24,24};
                else mask={0,170,110};
                image.write(reinterpret_cast<const char*>(rgb.data()),rgb.size());
                masks.write(reinterpret_cast<const char*>(mask.data()),mask.size());
            }
        Require(l.good()&&t.good()&&image.good()&&masks.good(),"Failed to write image pixels");
    }

    void Run(Harness& h,const std::filesystem::path& directory)
    {
        Fixture gpu(h);
        constexpr size_t n=Width*Height;
        auto ground=View({0,1,0},1200,{0,.045,1},{-.23,-.009,.97},.22f,71);
        auto orbit=View({0,1,0},530000,{0,-.39,1},{-.32,.18,1},.135f,71);
        auto rotated=View(Turn({0,1,0}),530000,Turn({0,-.39,1}),Turn({-.32,.18,1}),.135f,71);
        Buffer key,constants,table,metadata,buffer,direct;
        h.Alloc(key,sizeof(Key)); h.Alloc(constants,sizeof(Constants));
        h.Alloc(table,ground.lut.width*ground.lut.height*sizeof(F4)); h.Alloc(metadata,48);
        h.Alloc(buffer,(n+7)*sizeof(Pixel)); h.Alloc(direct,(n+7)*sizeof(Pixel));
        *key.As<Key>()=ground.lut;
        gpu.Build(key,table,metadata);
        uint64_t baseSolar=0,cachedSolar=0,cachedHits=0,ozone=0;
        unsigned total=0, skipped=0, oracleChecks=0, rotatingChecks=0;
        double maxCacheL=0,maxOracleL=0,maxOracleT=0,turnError=0;
        std::vector<Pixel> unturned;
        const std::array<const char*,3> names{"planet_sunset","planet_orbit","planet_orbit_rotated"};
        unsigned shot=0;
        for (const Constants& view : {ground,orbit,rotated})
        {
            *constants.As<Constants>()=view;
            const auto* a=direct.As<Pixel>();
            const auto* b=buffer.As<Pixel>();
            gpu.Render(constants,table,metadata,buffer);
            Require(b[0].state[0]!=0xccccccccu && b[n-1].state[0]!=0xccccccccu,"Preview did not write the image area");
            constants.As<Constants>()->size[2]=0;
            gpu.Render(constants,table,metadata,direct);
            Require(Tail(buffer,n*sizeof(Pixel)) && Tail(direct,n*sizeof(Pixel)),"Preview dispatch overran the output image");
            unsigned ok=0, blocked=0,misses=0,invalid=0,bright=0;
            const auto comparePoint=[&](uint32_t x,uint32_t y) {
                const auto& p=b[y*Width+x];
                if (p.state[0]!=0) return;
                const auto o=PlanetSkyFixture::Reference(Ray(view,x,y));
                Require(o.span.ground==bool(p.state[1]),"Camera ray disagrees with independently clipped ground");
                for (unsigned c=0;c<3;++c)
                {
                    const double L=std::abs(o.l[c]-p.radiance[c]),T=std::abs(o.t[c]-p.transmittance[c]);
                    Require(L<.003 && T<.021,"Preview CPU oracle disagreement");
                    maxOracleL=std::max(maxOracleL,L); maxOracleT=std::max(maxOracleT,T);
                }
                ++oracleChecks;
            };
            comparePoint(Width/2,Height/2);
            comparePoint(Width/4,Height/4);
            comparePoint(3*Width/4,3*Height/4);
            for (size_t i=0;i<n;++i)
            {
                ++total;
                Require(a[i].state[0]==b[i].state[0] && a[i].state[1]==b[i].state[1] &&
                        b[i].state[2]==a[i].state[2],"Shared preview A/B camera visibility changed");
                Require(a[i].transmittance==b[i].transmittance,"Using cached sunlight changed camera-ray transmittance");
                const uint32_t status=b[i].state[0];
                if (status!=0)
                {
                    Neutral(b[i],status,status==Value(Status::GroundBlocked));
                    if (status==Value(Status::Miss)) ++misses;
                    else if (status==Value(Status::GroundBlocked)) ++blocked;
                    else { Require(status==Value(Status::AmbiguousLimb),"Unexpected sky preview refusal"); ++invalid; }
                    ++skipped;
                    continue;
                }
                ++ok;
                blocked+=b[i].state[1]!=0;
                bright+=b[i].radiance[0]+b[i].radiance[1]+b[i].radiance[2]>.015f;
                Require(b[i].radiance[3]==0 && b[i].transmittance[3]==1 && b[i].state[2]<=32 &&
                        b[i].cache[2]<=4,"Preview output violated physical lanes or view/fallback caps");
                baseSolar+=a[i].state[3]; cachedSolar+=b[i].state[3];
                cachedHits+=b[i].cache[0]; ozone+=b[i].cache[1];
                for (unsigned c=0;c<3;++c)
                {
                    const double L=std::abs(double(a[i].radiance[c])-b[i].radiance[c]);
                    Require(std::isfinite(b[i].radiance[c]) && b[i].radiance[c]>=0 && L<.003 &&
                            b[i].transmittance[c]>=0 && b[i].transmittance[c]<=1,
                            "Preview A/B radiance parity or numeric range failed");
                    maxCacheL=std::max(maxCacheL,L);
                }
                if (shot==2 && unturned[i].state[0]==0 && unturned[i].state[1]==b[i].state[1])
                {
                    ++rotatingChecks;
                    for (unsigned c=0;c<3;++c)
                        turnError=std::max(turnError,std::abs(double(unturned[i].radiance[c])-b[i].radiance[c]));
                }
            }
            Require(bright>100 && blocked>100 && ok>n/5 && invalid<n/30,"Preview did not form a lit sky/ground horizon");
            if (shot!=0) Require(misses>100,"Orbital preview did not leave any vacuum around the limb");
            if (shot==1) unturned.assign(b,b+n);
            if (shot!=2) Save(directory,names[shot],buffer);
            std::printf("%s: %u valid, %u ground, %u vacuum, %u ambiguous; %u lit visible\n",
                        names[shot],ok,blocked,misses,invalid,bright);
            ++shot;
        }
        Require(rotatingChecks>n/3 && turnError<.00014 && oracleChecks>=5 &&
                cachedHits>10000 && cachedSolar+ozone<baseSolar/5,
                "Preview did not preserve rotated sky, compare enough CPU pixels or reduce solar evaluations");

        // Changing only the sun must materially reshape the sky while keeping
        // extinction invariant, and must not rebuild the raw column LUT.
        *constants.As<Constants>()=ground;
        gpu.Render(constants,table,metadata,buffer);
        constants.As<Constants>()->sunDirection=Packed(Unit({.42,.53,.77}),0);
        gpu.Render(constants,table,metadata,direct);
        unsigned changes=0;
        for(size_t i=0;i<n;++i)
        {
            const auto& a=buffer.As<Pixel>()[i];
            const auto& b=direct.As<Pixel>()[i];
            if (a.state[0]!=0 || b.state[0]!=0) continue;
            Require(a.transmittance==b.transmittance,"View transmittance changed with only the sun");
            changes+=(std::abs(a.radiance[0]-b.radiance[0])+std::abs(a.radiance[1]-b.radiance[1])+
                std::abs(a.radiance[2]-b.radiance[2]))>.002f;
        }
        Require(changes>n/3 && metadata.As<uint32_t>()[9]==ground.lut.epoch,"Sun update did not visibly reshape the sky");

        // Use a small real output for failure tests, over-dispatching as usual.
        auto bad=ground;
        bad.size={8,5,1,0};
        *constants.As<Constants>()=bad;
        gpu.Render(constants,table,metadata,buffer,39*sizeof(Pixel));
        Require(Tail(buffer,0),"An undersized output view was partially written");
        constants.As<Constants>()->size[0]=513;
        gpu.Render(constants,table,metadata,buffer);
        Require(Tail(buffer,0),"Oversize extent wrote the output");
        *constants.As<Constants>()=bad;
        constants.As<Constants>()->rightTanX=bad.upTanY;
        gpu.Render(constants,table,metadata,buffer);
        for(size_t i=0;i<40;++i) Neutral(buffer.As<Pixel>()[i],Value(Status::InvalidInput));
        *constants.As<Constants>()=bad;
        constants.As<Constants>()->size[2]=3;
        gpu.Render(constants,table,metadata,buffer);
        for(size_t i=0;i<40;++i) Neutral(buffer.As<Pixel>()[i],Value(Status::InvalidInput));
        *constants.As<Constants>()=bad;
        ++constants.As<Constants>()->lut.epoch;
        gpu.Render(constants,table,metadata,buffer);
        Neutral(buffer.As<Pixel>()[0],CacheMismatch);
        *constants.As<Constants>()=bad;
        gpu.Render(constants,table,metadata,buffer,VK_WHOLE_SIZE,44);
        Neutral(buffer.As<Pixel>()[0],CacheNotReady);
        Require(Tail(buffer,40*sizeof(Pixel)),"Invalid mask wrote outside its image extent");
        std::printf("%u image pixels (%u zero/guarded), %u double rays, %u rotated, %u sun-change pixels; "
                    "max |cache-A L| %.8g, |cache-double L| %.8g, |cache-double T| %.8g, rotate %.8g\n",
                    total,skipped,oracleChecks,rotatingChecks,changes,maxCacheL,maxOracleL,maxOracleT,turnError);
        std::printf("Solar work: %llu full density evaluations -> %llu exact + %llu O3-only, %llu table hits\n",
                    static_cast<unsigned long long>(baseSolar),static_cast<unsigned long long>(cachedSolar),
                    static_cast<unsigned long long>(ozone),static_cast<unsigned long long>(cachedHits));
    }
}

int main(int argc,char** argv)
{
    if (argc==2 && std::string(argv[1])=="--stub") {std::fputs(PlanetSkyImage::Stub,stdout);return 0;}
    try
    {
        Harness h; h.Init();
        const char* dir=std::getenv("PLANET_PREVIEW_IMAGES");
        const std::filesystem::path path=dir ? dir : "";
        Require(path.empty() || path.is_absolute(),"Use an absolute output image directory");
        PlanetSkyImage::Run(h,path);
    }
    catch (const std::exception& e) {std::fprintf(stderr,"%s\n",e.what());return 1;}
}
