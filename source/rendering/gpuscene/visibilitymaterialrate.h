#pragma once
#include <bit>
#include <cstdint>

namespace VisibilityMaterialRate
{
// 0 は従来レコード・特殊値用。GPU が元の式で判定する。
constexpr uint32_t Unknown = 0, PerPixel = 1, ShareCandidate = 2;

// 非正規化数は GPU の浮動小数点モードでゼロになる場合があるため、負側の境界も GPU に委ねる。
inline bool HasStableComparisons(float value)
{
    const uint32_t magnitude = std::bit_cast<uint32_t>(value) & 0x7fffffffu;
    return magnitude == 0u || (magnitude >= 0x00800000u && magnitude < 0x7f800000u);
}

template<class Packed>
inline uint32_t Classify(uint32_t flags, uint32_t normalIndex, const Packed& p)
{
    const float enabled = p.AssetSurface.z;
    if (!HasStableComparisons(enabled) || !HasStableComparisons(p.AssetParallax.x) || !HasStableComparisons(p.AssetParallax.z))
        return Unknown;
    const auto& textures = p.AssetTextures;
    const uint32_t program = enabled > 0.5f ? ((textures.w >> 16u) & 1023u) : 0u;
    const bool noNoise = (p.AssetNoise[0].Width | p.AssetNoise[1].Width | p.AssetNoise[2].Width) == 0u;
    const bool noPixelDetail = enabled < 0.5f || ((textures.x >= 512u && textures.y >= 512u && textures.z >= 512u) &&
                                                  (p.AssetParallax.x <= 0.0f || p.AssetParallax.z < 0.0f));
    return noNoise && program == 0u && (flags & 1u) == 0u && normalIndex == UINT32_MAX && noPixelDetail
               ? ShareCandidate : PerPixel;
}
}
