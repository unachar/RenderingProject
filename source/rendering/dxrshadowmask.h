#pragma once

// Shared by the TLAS writer and inline ray queries. Bits 0..3 retain their original
// meaning, including the aggregate material mask for mixed/legacy consumers.
namespace DxrShadowMask
{
#ifdef __cplusplus
    using Mask = unsigned int;
#else
    typedef uint Mask;
#endif
    static const Mask Opaque = 0x01u;
    static const Mask Material = 0x08u;
    static const Mask AlphaTest = 0x10u;
    static const Mask Transmittance = 0x20u;

    inline Mask MaterialInstanceBits(Mask shadowMode)
    {
        return Material | (shadowMode == 2u ? AlphaTest : (shadowMode == 3u ? Transmittance : 0u));
    }
}
