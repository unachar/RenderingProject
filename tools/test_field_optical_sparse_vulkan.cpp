/*
  Real Vulkan hardware-shaped RGBA16F filtering, software CPU ICD only.
  DXC=/path/to/dxc VULKAN_INCLUDE=/path/to/usr/include
  "$DXC" -spirv -fspv-target-env=vulkan1.2 -fvk-use-dx-layout -fvk-t-shift 1 0 -fvk-s-shift 2 0 -fvk-u-shift 4 0 -T cs_6_0 -O3 -WX -Ges -E Preview -D UNIFIED_OPTICAL_SPARSE_VULKAN=1 -I shader/hlsl tools/test_field_optical_sparse_shader.hlsl -Fo /tmp/field-optical-sparse.spv
  c++ -std=c++17 -O2 -Wall -Wextra -Werror -pedantic -I "$VULKAN_INCLUDE" -I source tools/test_field_optical_sparse_vulkan.cpp -l:libvulkan.so.1 -o /tmp/field-optical-sparse-vulkan
  /tmp/field-optical-sparse-vulkan /tmp/field-optical-sparse.spv
*/
#define UNIFIED_OPTICAL_IMAGE_ONLY_FIXTURE
#include "test_field_optical_froxel_vulkan_images.cpp"
#undef UNIFIED_OPTICAL_IMAGE_ONLY_FIXTURE
#include "rendering/field/fieldopticalemptymask.h"

namespace
{
    namespace M=UnifiedField::FieldOpticalEmptyMask;
    struct alignas(16) SparseParams:Uniforms { std::array<std::uint32_t,M::Words> mask{}; };
    static_assert(sizeof(SparseParams)==192);
    const HalfPixel Clear{0,0,0,0x3c00};
    struct Stats
    {
        std::uint64_t full=0,active=0;
        unsigned pixels=0, comparisons=0, emissive=0, attenuated=0;
    };

    O::PackedTexture Fixture(unsigned kind, unsigned nodes=32, std::uint64_t version=0)
    {
        O::PackedTexture field;
        const auto n=double(nodes-1);
        if (kind==4)
        {
            Require(O::BakeNebula({}, {nodes,nodes,nodes}, 11, field)==O::Status::Ok,"authored Nebula");
            return field;
        }
        const auto status=O::Build({{0,0,0},{n,n,n},{nodes,nodes,nodes},version?version:kind+10},[=](Vec3 p) {
            O::Channels m;
            if (!kind)
                return m;
            // Adjacent hot nodes lie on opposite sides of x/y/z boundaries;
            // tint channels differently and include the smallest binary16.
            const bool first=std::abs(p.x-7)<.01 && std::abs(p.y-8)<.01 && std::abs(p.z-8)<.01;
            const bool second=std::abs(p.x-8)<.01 && std::abs(p.y-7)<.01 && std::abs(p.z-7)<.01;
            const bool extra=std::abs(p.x-17)<.01 && std::abs(p.y-16)<.01 && std::abs(p.z-8)<.01;
            if (kind!=2 && (first || second || extra))
            {
                m.emission[0]=Sample::EmissionCoefficient(first?3:1);
                m.emission[1]=Sample::EmissionCoefficient(extra?.5:2);
                m.emission[2]=Sample::EmissionCoefficient(second?1.e-12:.1);
            }
            if (kind!=1 && (second || extra))
                m.extinction=Sample::ExtinctionPerMetre(extra?.35:.85);
            return m;
        }, field);
        Require(status==O::Status::Ok,"sparse optical fixture");
        return field;
    }

    SparseParams Frame(const O::PackedTexture& bake,bool diagonal,bool exactBoundary)
    {
        SparseParams p;
        static_cast<Uniforms&>(p)=Parameters(bake);
        const auto center=(XYZ(p.lower)+XYZ(p.upper))*.5;
        const auto min=XYZ(p.lower),max=XYZ(p.upper);
        p.outputSteps={67,55,64,0};
        p.eyePerspective={float(center.x),float(center.y),float(min.z-30),diagonal?.025f:0.f};
        p.rightHalfWidth={1,0,0,float((max.x-min.x)*.67)};
        p.upHalfHeight={0,1,0,float((max.y-min.y)*.67)};
        p.forwardDepth={diagonal?.12f:0.f,diagonal?-.08f:0.f,1,float(max.z-min.z+120)};
        if (exactBoundary)
        {
            p.outputSteps={1,1,64,0};
            p.eyePerspective={std::nextafter(8.f,0.f),7.5f,float(min.z-30),0};
        }
        return p;
    }

    Stats Compare(ImageFixture& h,const M::Sealed& artifact,SparseParams p,const M::Proof& proof)
    {
        const auto& field=artifact->Texture();
        p.mask=proof.words;
        p.outputSteps[3]=0;
        const auto base=h.Draw(field,p);
        const auto independentCorner=Pixel(field,p,0,0);
        if (independentCorner==D4{0,0,0,1}) Require(base.front()==Clear,"independent vacuum corner");
        p.outputSteps[3]=proof.proved?1u:0u;
        const auto mask=h.Draw(field,p);
        Require(mask.size()==base.size(),"same image size");
        Stats stats;
        for (std::size_t i=0;i<base.size();++i)
        {
            Require(mask[i]==base[i],"sparse must be bit-identical to dense RGBA16F at pixel "+std::to_string(i));
            stats.comparisons+=4;
            ++stats.pixels;
            if (mask[i][0] || mask[i][1] || mask[i][2]) ++stats.emissive;
            if (mask[i][3]<Clear[3]) ++stats.attenuated;
        }
        p.outputSteps[3]=2;
        const auto denseCounts=h.Draw(field,p);
        p.outputSteps[3]=proof.proved?3u:2u;
        const auto maskCounts=h.Draw(field,p);
        for (std::size_t i=0;i<base.size();++i)
        {
            const auto dense=O::DecodePositiveHalf(denseCounts[i][0]);
            const auto sparse=O::DecodePositiveHalf(maskCounts[i][0]);
            const auto skipped=O::DecodePositiveHalf(maskCounts[i][1]);
            Require(dense==sparse+skipped && (!dense || dense==p.outputSteps[2]),"sample count conservation");
            stats.full+=static_cast<unsigned>(dense);
            stats.active+=static_cast<unsigned>(sparse);
        }
        return stats;
    }
}

int main(int argc,char** argv)
{
    try
    {
        Require(argc==2,"pass independent optical sparse SPIR-V");
        ImageFixture h;
        h.Init(argv[1]);
        unsigned comparisons=0;
        for (unsigned kind=0;kind<5;++kind)
        {
            const auto a=M::Seal(Fixture(kind));
            Require(bool(a),"sealed sparse proof");
            const auto proof=M::ForResident(a,a);
            Require(proof.proved && proof.Count(),"fixture should include proved empty bricks");
            for (unsigned view=0;view<3;++view)
            {
                if (view==2 && (kind==0 || kind==4)) continue;
                const auto result=Compare(h,a,Frame(a->Texture(),view==1,view==2),proof);
                Require(result.full>0 && result.active<result.full,"optical fetch elimination is actually exercised");
                if (!kind) Require(!result.active && !result.emissive && !result.attenuated,"certified all-vacuum");
                if (kind==1) Require(result.emissive && !result.attenuated,"pure emitter");
                if (kind==2) Require(!result.emissive && result.attenuated,"pure absorber");
                if (kind==3 || kind==4) Require(result.emissive && result.attenuated,"combined medium");
                comparisons+=result.comparisons;
                if (kind==4)
                    std::printf("Nebula view %u: %u/512 proved-empty bricks; texture samples %llu -> %llu\n",
                        view,proof.Count(),static_cast<unsigned long long>(result.full),
                        static_cast<unsigned long long>(result.active));
            }
        }
        const auto newer=M::Seal(Fixture(0,32,55)),resident=M::Seal(Fixture(2,32,55)); // same version, different medium
        Require(newer->Texture().Version()==resident->Texture().Version() &&
                M::ForResident(newer,newer).words!=M::ForResident(resident,resident).words,
                "version collision with truly different occupied regions");
        const auto mismatch=Compare(h,resident,Frame(resident->Texture(),false,false),M::ForResident(newer,resident));
        Require(mismatch.full==mismatch.active,"no mismatched metadata optimization");
        const auto other=M::Seal(Fixture(3,24));
        const auto wrongShape=Compare(h,other,Frame(other->Texture(),false,false),M::ForResident(newer,newer));
        Require(wrongShape.full==wrongShape.active,"shader falls back for unsupported shape even with mask supplied");
        comparisons+=mismatch.comparisons+wrongShape.comparisons;
        std::printf("Actual Vulkan RGBA16F sparse/dense: %u bit-exact channel comparisons and conservative fetch counters.\n",
                    comparisons);
    }
    catch (const std::exception& e)
    {
        std::fprintf(stderr,"native-shaped optical sparse fixture: %s\n",e.what());
        return 1;
    }
}
