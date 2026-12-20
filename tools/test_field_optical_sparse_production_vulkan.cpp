/*
   Real software Vulkan RGBA16F comparison between production dense Preview
   and the independent SparseV1 production-candidate entry.
   FLAGS="-spirv -fspv-target-env=vulkan1.2 -fvk-use-dx-layout -fvk-t-shift 1 0 -fvk-s-shift 2 0 -fvk-u-shift 4 0 -T cs_6_0 -O3 -WX -Ges -D UNIFIED_OPTICAL_PREVIEW_VULKAN_IMAGE_TEST=1"
   "$DXC" $FLAGS -E Preview shader/hlsl/UnifiedFieldOpticalFroxelPreviewCS.hlsl -Fo /tmp/optical-dense-vulkan.spv
   "$DXC" $FLAGS -Gis -E SparseV1 shader/hlsl/UnifiedFieldOpticalFroxelPreviewSparseCS.hlsl -Fo /tmp/optical-sparse-v1-vulkan.spv
   c++ -std=c++17 -O2 -Wall -Wextra -Werror -pedantic -I "$VULKAN_INCLUDE" -I source tools/test_field_optical_sparse_production_vulkan.cpp -l:libvulkan.so.1 -o /tmp/optical-sparse-v1-vulkan
   /tmp/optical-sparse-v1-vulkan /tmp/optical-dense-vulkan.spv /tmp/optical-sparse-v1-vulkan.spv
*/
#define UNIFIED_OPTICAL_IMAGE_ONLY_FIXTURE
#include "test_field_optical_froxel_vulkan_images.cpp"
#undef UNIFIED_OPTICAL_IMAGE_ONLY_FIXTURE
#include "rendering/field/fieldopticalemptymask.h"

namespace
{
    namespace M=UnifiedField::FieldOpticalEmptyMask;
    constexpr std::uint32_t Tag=0x53505631u;
    constexpr HalfPixel Clear{0,0,0,0x3c00};
    static_assert(sizeof(Uniforms)==128 && sizeof(ExtraUniform)==80);
    std::uint64_t channels=0, lit=0, attenuated=0, empty=0, activeGatePixels=0;

    O::PackedTexture MakeField(unsigned kind,unsigned n=32)
    {
        O::PackedTexture field;
        if (kind==4)
        {
            Require(O::BakeNebula({}, {n,n,n}, 3, field)==O::Status::Ok,"Nebula bake");
            return field;
        }
        const double last=n-1.0;
        const auto status=O::Build({{0,0,0},{last,last,last},{n,n,n},3},[&](Vec3 p){
            O::Channels value;
            const bool a=std::abs(p.x-7)<.01 && std::abs(p.y-8)<.01 && std::abs(p.z-8)<.01;
            const bool b=std::abs(p.x-8)<.01 && std::abs(p.y-7)<.01 && std::abs(p.z-7)<.01;
            const bool c=std::abs(p.x-17)<.01 && std::abs(p.y-16)<.01 && std::abs(p.z-8)<.01;
            if (kind && kind!=2 && (a||b||c))
            {
                value.emission[0]=Sample::EmissionCoefficient(a?3.0:1.0);
                value.emission[1]=Sample::EmissionCoefficient(b?2.0:0.5);
                value.emission[2]=Sample::EmissionCoefficient(c?1.0e-12:0.1);
            }
            if (kind>=2 && (b||c))
                value.extinction=Sample::ExtinctionPerMetre(b?.45:.9);
            return value;
        },field);
        Require(status==O::Status::Ok,"production parity test field");
        return field;
    }

    ExtraUniform Payload(const M::Proof& mask)
    {
        ExtraUniform out{32u,32u,32u,Tag};
        std::copy(mask.words.begin(),mask.words.end(),out.begin()+4);
        return out;
    }

    Uniforms Camera(const O::PackedTexture& field,unsigned mode)
    {
        auto p=Parameters(field);
        const auto low=XYZ(p.lower),high=XYZ(p.upper),centre=(low+high)*.5;
        p.eyePerspective={float(centre.x),float(centre.y),float(low.z-37),0};
        p.rightHalfWidth={1,0,0,float((high.x-low.x)*.64)};
        p.upHalfHeight={0,1,0,float((high.y-low.y)*.65)};
        p.forwardDepth={0,0,1,float(high.z-low.z+100)};
        p.outputSteps={46,29,64,0};
        switch(mode)
        {
        case 1:
            p.eyePerspective[3]=0.015f;
            p.forwardDepth[0]=.11f;
            p.forwardDepth[1]=-.08f;
            break;
        case 2:
            p.eyePerspective={std::nextafter(8.f,0.f),7.5f,float(low.z-37),0};
            p.outputSteps={1,1,63,0};
            break;
        case 3:
            p.eyePerspective={std::nextafter(8.f,100.f),8.f,float(high.z+37),0};
            p.forwardDepth={0,0,-1,float(high.z-low.z+100)};
            p.outputSteps={1,1,61,0};
            break;
        case 4:
            // Off-axis ray and clipped end before rear emitters.
            p.forwardDepth={.08f,.04f,1,float((high.z-low.z)*.4+37)};
            p.outputSteps[2]=19;
            break;
        }
        return p;
    }

    void Match(const std::vector<HalfPixel>& expected,const std::vector<HalfPixel>& actual,const char* label)
    {
        Require(expected.size()==actual.size(),"matching image size");
        for (std::size_t i=0;i<actual.size();++i)
        {
            Require(expected[i]==actual[i],std::string(label)+" mismatch at pixel "+std::to_string(i));
            channels+=4;
        }
    }

    void Compare(ImageFixture& dense,ImageFixture& sparse,const M::Sealed& artifact,unsigned mode)
    {
        auto p=Camera(artifact->Texture(),mode);
        const auto base=dense.Draw(artifact->Texture(),p);
        const auto mask=Payload(M::ForResident(artifact,artifact));
        // Off even when all proof bits requested would be vacuum. This
        // intentionally poisons the mask to prove the OFF gating is real.
        auto poison=mask;
        std::fill(poison.begin()+4,poison.end(),0xffffffffu);
        Match(base,sparse.Draw(artifact->Texture(),p,&poison),"SparseV1 OFF");
        p.outputSteps[3]=Tag;
        Match(base,sparse.Draw(artifact->Texture(),p,&mask),"SparseV1 ON");
        if (mode==0)
        {
            // Deliberately violate external certificate provenance in this
            // shader-only negative control. If ON always fell back to dense
            // then every legitimate parity test could pass without skipping.
            const auto suppressed=sparse.Draw(artifact->Texture(),p,&poison);
            for (std::size_t i=0;i<suppressed.size();++i)
            {
                Require(suppressed[i]==Clear,"test-only ON mask must exercise the skip branch");
                if (base[i]!=Clear) ++activeGatePixels;
            }
        }
        // Independent b1 header validity; bogus masks cannot trigger a skip.
        poison[0]=31u;
        Match(base,sparse.Draw(artifact->Texture(),p,&poison),"invalid b1 shape");
        poison[0]=32u;
        poison[3]=0u;
        Match(base,sparse.Draw(artifact->Texture(),p,&poison),"invalid b1 version");
        for (const auto& pixel:base) {
            if (pixel==Clear) ++empty;
            if (pixel[0] || pixel[1] || pixel[2]) ++lit;
            if (pixel[3]<Clear[3]) ++attenuated;
        }
    }
}

int main(int argc,char** argv)
{
    try
    {
        Require(argc==3,"pass production dense Preview and separate SparseV1 SPIR-V");
        ImageFixture dense,sparse;
        dense.Init(argv[1]);
        sparse.Init(argv[2],"SparseV1",true);
        for (unsigned kind=0;kind<5;++kind)
        {
            const auto artifact=M::Seal(MakeField(kind));
            Require(artifact && M::ForResident(artifact,artifact).Count()>0,"certified authored texture");
            for (unsigned mode=0;mode<5;++mode) Compare(dense,sparse,artifact,mode);
        }
        const auto not32=M::Seal(MakeField(3,24));
        auto p=Camera(not32->Texture(),1);
        const auto bed=dense.Draw(not32->Texture(),p);
        auto always=Payload({});
        std::fill(always.begin()+4,always.end(),0xffffffffu);
        p.outputSteps[3]=Tag;
        Match(bed,sparse.Draw(not32->Texture(),p,&always),"non-32 source");
        p.shapeEnabled[0]=31;
        Match(dense.Draw(not32->Texture(),p),sparse.Draw(not32->Texture(),p,&always),"mismatched texture shape");
        p.shapeEnabled[0]=24;
        p.shapeEnabled[3]=0;
        Match(dense.Draw(not32->Texture(),p),sparse.Draw(not32->Texture(),p,&always),"disabled preview");
        Require(lit>100 && attenuated>100 && empty>100 && activeGatePixels>100,
                "comparison must exercise nontrivial results and a working ON gate");
        std::printf("Production dense vs SparseV1: %llu bit-exact RGBA16F channels; %llu lit, %llu attenuated, %llu vacuum baseline pixels (%llu ON-gate negative-control changes)\n",
            static_cast<unsigned long long>(channels),static_cast<unsigned long long>(lit),
            static_cast<unsigned long long>(attenuated),static_cast<unsigned long long>(empty),
                    static_cast<unsigned long long>(activeGatePixels));
    }
    catch (const std::exception& e)
    {
        std::fprintf(stderr,"production optical parity: %s\n",e.what());
        return 1;
    }
}
