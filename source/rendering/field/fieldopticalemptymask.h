#pragma once

#include "fieldopticaltexture.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <new>
#include <utility>

namespace UnifiedField::FieldOpticalEmptyMask
{
    namespace Optical = FieldOpticalTexture;

    inline constexpr unsigned Nodes = 32, BrickCells = 4, BricksPerAxis = 8;
    inline constexpr unsigned Bricks = BricksPerAxis*BricksPerAxis*BricksPerAxis;
    inline constexpr unsigned Words = Bricks/32;
    inline constexpr std::size_t Texels = Nodes*Nodes*Nodes;
    static_assert((Nodes-1+BrickCells-1)/BrickCells==BricksPerAxis && Words==16);

    enum class Status { Proved, UnsupportedShape, InvalidData };

    struct Proof
    {
        // A set bit, not a cleared bit, authorizes skipping a sample.
        // An uninitialized or unavailable certificate always uses dense sampling.
        std::array<std::uint32_t,Words> words{};
        bool proved=false;

        [[nodiscard]] bool CertifiesNode(Vec3 node) const noexcept
        {
            if (!proved || !(node.x>=0 && node.x<=Nodes-1 && node.y>=0 && node.y<=Nodes-1 &&
                             node.z>=0 && node.z<=Nodes-1))
                return false;
            const auto x=static_cast<unsigned>(node.x)/BrickCells;
            const auto y=static_cast<unsigned>(node.y)/BrickCells;
            const auto z=static_cast<unsigned>(node.z)/BrickCells;
            const auto bit=(z*BricksPerAxis+y)*BricksPerAxis+x;
            return (words[bit/32] & (std::uint32_t{1}<<(bit%32)))!=0;
        }

        [[nodiscard]] unsigned Count() const noexcept
        {
            unsigned count=0;
            if (proved)
                for (auto w:words)
                    while (w)
                    {
                        w &= w-1;
                        ++count;
                    }
            return count;
        }
    };

    // This low-level proof is for these exact immutable binary16 texels, not
    // an analytic evaluator, a density field, another revision, or other
    // participating media. On any invalid input clear the proof (fail open).
    // Support for each brick contains its closed range of trilinear nodes
    // plus one texel on both sides: a conservative margin for filter-coordinate
    // quantization near a shared border in 32-node LOD0 linear clamp.
    [[nodiscard]] inline Status Build(const std::array<unsigned,3>& shape, const Optical::Texel* data,
                                      std::size_t count, Proof& out) noexcept
    {
        out={};
        if (shape!=std::array<unsigned,3>{Nodes,Nodes,Nodes})
            return Status::UnsupportedShape;
        if (!data || count!=Texels)
            return Status::InvalidData;
        std::array<bool,Texels> occupied{};
        for (std::size_t i=0;i<count;++i)
        {
            for (const auto word:data[i].rgba)
            {
                if (word==0 || word==0x8000u)
                    continue; // both signed zeros are exact vacuum
                if (word>0x7bffu)
                    return Status::InvalidData; // nonzero negative, NaN or Inf; never skip
                occupied[i]=true;
            }
        }
        const auto low=[](unsigned brick){return brick?brick*BrickCells-1:0;};
        const auto high=[](unsigned brick){return (std::min)(Nodes-1,(brick+1)*BrickCells+1);};
        for (unsigned bz=0;bz<BricksPerAxis;++bz)
            for (unsigned by=0;by<BricksPerAxis;++by)
                for (unsigned bx=0;bx<BricksPerAxis;++bx)
                {
                    bool zero=true;
                    for (unsigned z=low(bz);zero && z<=high(bz);++z)
                        for (unsigned y=low(by);zero && y<=high(by);++y)
                            for (unsigned x=low(bx);x<=high(bx);++x)
                                if (occupied[(z*Nodes+y)*Nodes+x])
                                {
                                    zero=false;
                                    break;
                                }
                    if (zero)
                    {
                        const auto bit=(bz*BricksPerAxis+by)*BricksPerAxis+bx;
                        out.words[bit/32] |= std::uint32_t{1}<<(bit%32);
                    }
                }
        out.proved=true;
        return Status::Proved;
    }

    class Artifact;
    using Sealed = std::shared_ptr<const Artifact>;

    // Publication unit: texels cannot be modified via this type. The caller
    // retains the exact artifact through upload/record/fence. Comparing a
    // version integer is not enough to bind a proof to resident GPU data.
    class Artifact final
    {
    public:
        [[nodiscard]] const Optical::PackedTexture& Texture() const noexcept { return m_Texture; }
        Artifact(const Artifact&)=delete;
        Artifact& operator=(const Artifact&)=delete;

    private:
        friend Sealed Seal(Optical::PackedTexture&&) noexcept;
        friend Proof ForResident(const Sealed&,const Sealed&) noexcept;
        explicit Artifact(Optical::PackedTexture&& texture) noexcept : m_Texture(std::move(texture))
        {
            if (m_Texture.Version())
                (void)Build(m_Texture.Layout().nodes,m_Texture.Texels().data(),m_Texture.Texels().size(),m_Proof);
        }
        Optical::PackedTexture m_Texture;
        Proof m_Proof;
    };

    [[nodiscard]] inline Sealed Seal(Optical::PackedTexture&& texture) noexcept
    {
        if (texture.Texels().empty())
            return {};
        try { return Sealed(new Artifact(std::move(texture))); }
        catch (const std::bad_alloc&) { return {}; }
    }

    [[nodiscard]] inline Proof ForResident(const Sealed& requested,const Sealed& resident) noexcept
    {
        return requested && requested==resident ? requested->m_Proof : Proof{};
    }
}
