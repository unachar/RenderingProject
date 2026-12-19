// c++ -std=c++17 -Isource -Wall -Wextra -Werror -pedantic tools/test_field_optical_sparse.cpp -o /tmp/test_field_optical_sparse
#include "rendering/field/fieldopticalemptymask.h"
#include <cstdlib>
#include <iostream>
#include <vector>

namespace M=UnifiedField::FieldOpticalEmptyMask;
namespace O=UnifiedField::FieldOpticalTexture;
using V=UnifiedField::Vec3;
unsigned checks=0;
#define CHECK(...) do {++checks;if(!(__VA_ARGS__)){std::cerr<<__LINE__<<": "<<#__VA_ARGS__<<'\n';std::exit(1);}} while(false)
std::size_t Index(unsigned x,unsigned y,unsigned z){return (z*32u+y)*32u+x;}

O::PackedTexture Payload(std::uint64_t revision,unsigned x,bool emission)
{
    O::PackedTexture out;
    const auto code=O::Build({{0,0,0},{31,31,31},{32,32,32},revision},[=](V p) {
        O::Channels v;
        if (p.x==x && p.y==8 && p.z==8)
        {
            if (emission) v.emission[2]=UnifiedField::Sample::EmissionCoefficient(1.0e-12);
            else v.extinction=UnifiedField::Sample::ExtinctionPerMetre(0.25);
        }
        return v;
    },out);
    CHECK(code==O::Status::Ok);
    return out;
}

int main()
{
    std::vector<O::Texel> raw(32u*32u*32u);
    M::Proof m;
    CHECK(M::Build({32,32,32},raw.data(),raw.size(),m)==M::Status::Proved && m.proved && m.Count()==512);
    CHECK(m.CertifiesNode({0,0,0}) && m.CertifiesNode({31,31,31}));
    CHECK(!m.CertifiesNode({31.1,20,0}) && !m.CertifiesNode({-0.1,20,0}) && !m.CertifiesNode({std::nan(""),20,0}));
    for (auto& node:raw) node.rgba={0x8000,0,0x8000,0x8000};
    CHECK(M::Build({32,32,32},raw.data(),raw.size(),m)==M::Status::Proved && m.Count()==512);
    for (unsigned c=0;c<4;++c)
    {
        raw[Index(8,8,8)].rgba[c]=1;
        CHECK(M::Build({32,32,32},raw.data(),raw.size(),m)==M::Status::Proved && m.Count()==504);
        for (const double n:{7.999999,8.0,8.000001,11.999999})
            CHECK(!m.CertifiesNode({n,8,8}));
        CHECK(m.CertifiesNode({.5,8,8}));
        raw[Index(8,8,8)].rgba[c]=0;
    }
    raw[Index(31,31,31)].rgba[0]=0x7bff;
    CHECK(M::Build({32,32,32},raw.data(),raw.size(),m)==M::Status::Proved && m.Count()==511);
    CHECK(!m.CertifiesNode({31,31,31}));
    raw[Index(12,15,10)].rgba[2]=0x7e00;
    CHECK(M::Build({32,32,32},raw.data(),raw.size(),m)==M::Status::InvalidData && !m.proved && !m.Count());
    raw[Index(12,15,10)].rgba[2]=0x8001;
    CHECK(M::Build({32,32,32},raw.data(),raw.size(),m)==M::Status::InvalidData && !m.proved);
    CHECK(M::Build({31,32,32},raw.data(),raw.size(),m)==M::Status::UnsupportedShape && !m.proved);
    CHECK(M::Build({32,32,32},raw.data(),raw.size()-1,m)==M::Status::InvalidData && !m.proved);

    // Independent trilinear-stencil property: every component of all
    // eight potential filter taps is exact zero on every certified probe.
    raw.assign(raw.size(),{});
    for (unsigned i=1;i<31;++i)
        raw[Index(i,(3*i)%27+2,(7*i)%27+2)].rgba[i%4]=1;
    CHECK(M::Build({32,32,32},raw.data(),raw.size(),m)==M::Status::Proved && m.Count()>0);
    unsigned verified=0;
    for (unsigned z=0;z<32;++z)
        for (unsigned y=0;y<32;++y)
            for (unsigned x=0;x<32;++x)
                for (double bias:{-1.e-7,0.,1.e-7})
                {
                    const V node{x+bias,y+bias,z+bias};
                    if (!m.CertifiesNode(node)) continue;
                    const unsigned lo[3]{static_cast<unsigned>(node.x),static_cast<unsigned>(node.y),static_cast<unsigned>(node.z)};
                    for (unsigned c=0;c<8;++c)
                    {
                        const auto& a=raw[Index((std::min)(lo[0]+(c&1u),31u),
                                                (std::min)(lo[1]+((c>>1u)&1u),31u),
                                                (std::min)(lo[2]+((c>>2u)&1u),31u))];
                        CHECK(a.rgba==std::array<std::uint16_t,4>{});
                    }
                    ++verified;
                }
    CHECK(verified>1000);

    auto original=M::Seal(Payload(13,8,true));
    auto changed=M::Seal(Payload(13,20,false));
    CHECK(original && changed && original->Texture().Version()==changed->Texture().Version());
    const auto emission=M::ForResident(original,original);
    const auto absorber=M::ForResident(changed,changed);
    CHECK(emission.proved && absorber.proved && emission.words!=absorber.words);
    CHECK(!M::ForResident(changed,original).proved && !M::ForResident(original,{}).Count());
    CHECK(!emission.CertifiesNode({8,8,8}) && emission.CertifiesNode({20,8,8}));
    CHECK(absorber.CertifiesNode({8,8,8}) && !absorber.CertifiesNode({20,8,8}));
    CHECK(original->Texture().Texels()[Index(8,8,8)].rgba[2]==1); // authored tiny emission was not lost to zero
    std::cout<<"Optical texture exact-vacuum proof: PASS ("<<checks<<" checks)\n";
}
