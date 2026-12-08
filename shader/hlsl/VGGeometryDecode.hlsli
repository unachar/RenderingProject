#ifndef VG_GEOMETRY_DECODE
#define VG_GEOMETRY_DECODE

// VGC1 のバイナリ配置は virtualgeometrycompression.cpp が定義する。生の Load は全て整列済み。
uint VGLoadU8(ByteAddressBuffer buffer, uint address)
{
    return (buffer.Load(address & ~3u) >> ((address & 3u) * 8u)) & 255u;
}

uint VGLoadU16(ByteAddressBuffer buffer, uint address)
{
    // DWORD 内に収まる場合は 1 回のロードで取り出し、境界をまたぐ場合のみ Load2 を使う。
    const uint aligned = address & ~3u;
    const uint shift = (address & 3u) * 8u;
    if (shift <= 16u)
    {
        return (buffer.Load(aligned) >> shift) & 65535u;
    }
    const uint2 words = buffer.Load2(aligned);
    return ((words.x >> 24u) | (words.y << 8u)) & 65535u;
}

uint3 VGLoadU8x3(ByteAddressBuffer buffer, uint address)
{
    const uint aligned = address & ~3u;
    const uint byteOffset = address & 3u;
    if (byteOffset <= 1u)
    {
        const uint word = buffer.Load(aligned) >> (byteOffset * 8u);
        return uint3(word & 255u, (word >> 8u) & 255u, (word >> 16u) & 255u);
    }
    const uint2 words = buffer.Load2(aligned);
    if (byteOffset == 2u)
    {
        return uint3((words.x >> 16u) & 255u, words.x >> 24u, words.y & 255u);
    }
    return uint3(words.x >> 24u, words.y & 255u, (words.y >> 8u) & 255u);
}

uint3 VGLoadU16x3(ByteAddressBuffer buffer, uint address)
{
    const uint aligned = address & ~3u;
    const uint byteOffset = address & 3u;
    if (byteOffset == 0u)
    {
        const uint2 words = buffer.Load2(aligned);
        return uint3(words.x & 65535u, words.x >> 16u, words.y & 65535u);
    }
    if (byteOffset == 2u)
    {
        const uint2 words = buffer.Load2(aligned);
        return uint3(words.x >> 16u, words.y & 65535u, words.y >> 16u);
    }
    return uint3(VGLoadU16(buffer, address), VGLoadU16(buffer, address + 2u), VGLoadU16(buffer, address + 4u));
}

float VGSign(float value)
{
    return value < 0 ? -1.0 : 1.0;
}

float3 VGNormalize(float3 value)
{
    float scale = max(abs(value.x), max(abs(value.y), abs(value.z)));
    if (scale <= 1e-30)
    {
        return float3(0, 1, 0);
    }
    return normalize(value / scale);
}

int VGSigned(uint value, uint bits)
{
    uint signBit = 1u << (bits - 1u);
    return int(value & (signBit - 1u)) - int(value & signBit);
}

float3 VGOctDecode(uint packed)
{
    float2 xy = max(-1.0, float2(VGSigned(packed & 65535u, 16), VGSigned(packed >> 16u, 16)) / 32767.0);
    float z = 1.0 - abs(xy.x) - abs(xy.y);
    if (z < 0)
    {
        xy = (1.0 - abs(xy.yx)) * float2(VGSign(xy.x), VGSign(xy.y));
    }
    return VGNormalize(float3(xy, z));
}

// クラスター内で不変な VGC1 ストリーム記述子と量子化パラメータを 1 回だけ読み込んで共有するための構造体。
struct VGClusterStreams
{
    uint3 PositionStream;
    uint3 NormalStream;
    uint3 Uv0Stream;
    uint3 ColorStream;
    float3 QuantizeOrigin;
    float3 QuantizeScale;
    uint TriangleWidth;
    uint TriangleOffset;
};

VGClusterStreams VGLoadClusterStreams(ByteAddressBuffer buffer, uint base)
{
    VGClusterStreams streams;
    streams.PositionStream = buffer.Load3(base + 60u);
    streams.NormalStream = uint3(0xffffffffu, 0u, 0u);
    streams.Uv0Stream = uint3(0xffffffffu, 0u, 0u);
    streams.ColorStream = uint3(0xffffffffu, 0u, 0u);
    streams.QuantizeOrigin = asfloat(buffer.Load3(base + 32u));
    streams.QuantizeScale = asfloat(buffer.Load3(base + 44u));
    streams.TriangleWidth = buffer.Load(base + 20u);
    streams.TriangleOffset = buffer.Load(base + 24u);

    const uint count = buffer.Load(base + 28u);
    for (uint stream = 1u; stream < count; ++stream)
    {
        const uint4 descriptor = buffer.Load4(base + 56u + stream * 16u);
        if (descriptor.x == 1u)
        {
            streams.NormalStream = descriptor.yzw;
        }
        else if (descriptor.x == 8u)
        {
            streams.Uv0Stream = descriptor.yzw;
        }
        else if (descriptor.x == 3u)
        {
            streams.ColorStream = descriptor.yzw;
        }
    }
    return streams;
}

float3 VGDecodePositionCached(ByteAddressBuffer buffer, uint base, VGClusterStreams streams, uint vertex)
{
    const uint address = base + streams.PositionStream.y + vertex * streams.PositionStream.z;
    if (streams.PositionStream.x == 0u)
    {
        return asfloat(buffer.Load3(address));
    }
    const uint3 quantized = VGLoadU16x3(buffer, address);
    precise float3 delta = float3(quantized) * streams.QuantizeScale;
    precise float3 position = streams.QuantizeOrigin + delta;
    return position;
}

float3 VGDecodeNormalCached(ByteAddressBuffer buffer, uint base, VGClusterStreams streams, uint vertex)
{
    if (streams.NormalStream.x == 0xffffffffu)
    {
        return float3(0, 1, 0);
    }
    const uint address = base + streams.NormalStream.y + vertex * streams.NormalStream.z;
    if (streams.NormalStream.x == 2u)
    {
        return VGOctDecode(buffer.Load(address));
    }
    return VGNormalize(asfloat(buffer.Load3(address)));
}

float2 VGDecodeTexcoord0Cached(ByteAddressBuffer buffer, uint base, VGClusterStreams streams, uint vertex)
{
    if (streams.Uv0Stream.x == 0xffffffffu)
    {
        return 0;
    }
    const uint address = base + streams.Uv0Stream.y + vertex * streams.Uv0Stream.z;
    if (streams.Uv0Stream.x == 4u)
    {
        const uint packed = buffer.Load(address);
        return float2(f16tof32(packed & 65535u), f16tof32(packed >> 16u));
    }
    return asfloat(buffer.Load2(address));
}

float4 VGDecodeColorCached(ByteAddressBuffer buffer, uint base, VGClusterStreams streams, uint vertex)
{
    if (streams.ColorStream.x == 0xffffffffu)
    {
        return 1;
    }
    const uint address = base + streams.ColorStream.y + vertex * streams.ColorStream.z;
    if (streams.ColorStream.x == 5u)
    {
        const uint packed = buffer.Load(address);
        return float4(packed & 255u, (packed >> 8u) & 255u, (packed >> 16u) & 255u, packed >> 24u) * (1.0f / 255.0f);
    }
    return asfloat(buffer.Load4(address));
}

uint3 VGLoadTriangleCached(ByteAddressBuffer buffer, uint base, VGClusterStreams streams, uint triangleIndex)
{
    const uint address = base + streams.TriangleOffset + triangleIndex * 3u * streams.TriangleWidth;
    if (streams.TriangleWidth == 1u)
    {
        return VGLoadU8x3(buffer, address);
    }
    return VGLoadU16x3(buffer, address);
}

// コーデック、バイトオフセット、ストライドを返す。属性がない場合、コーデックは UINT_MAX。
uint3 VGStream(ByteAddressBuffer buffer, uint base, uint semantic)
{
    uint count = buffer.Load(base + 28u);
    for (uint stream = 0; stream < count; ++stream)
    {
        uint4 descriptor = buffer.Load4(base + 56u + stream * 16u);
        if (descriptor.x == semantic)
        {
            return descriptor.yzw;
        }
    }
    return uint3(0xffffffffu, 0, 0);
}

float3 VGDecodePosition(ByteAddressBuffer buffer, uint base, uint vertex)
{
    // 位置は常に記述子 0 に置き、頻繁に通る経路のディレクトリー検索を省く。
    uint3 stream = buffer.Load3(base + 60u);
    uint address = base + stream.y + vertex * stream.z;
    if (stream.x == 0)
    {
        return asfloat(buffer.Load3(address));
    }
    uint3 quantized = VGLoadU16x3(buffer, address);
    precise float3 delta = float3(quantized) * asfloat(buffer.Load3(base + 44u));
    precise float3 position = asfloat(buffer.Load3(base + 32u)) + delta;
    return position;
}

float3 VGDecodeNormal(ByteAddressBuffer buffer, uint base, uint vertex)
{
    uint3 stream = VGStream(buffer, base, 1);
    if (stream.x == 0xffffffffu)
    {
        return float3(0, 1, 0);
    }
    uint address = base + stream.y + vertex * stream.z;
    if (stream.x == 2)
    {
        return VGOctDecode(buffer.Load(address));
    }
    return VGNormalize(asfloat(buffer.Load3(address)));
}

float4 VGDecodeTangent(ByteAddressBuffer buffer, uint base, uint vertex, float3 normal)
{
    uint3 stream = VGStream(buffer, base, 2);
    float4 tangent = float4(1, 0, 0, 1);
    uint address = base + stream.y + vertex * stream.z;
    if (stream.x == 0)
    {
        tangent = asfloat(buffer.Load4(address));
    }
    else if (stream.x == 3)
    {
        uint packed = buffer.Load(address);
        tangent.xyz = VGNormalize(float3(VGSigned(packed & 1023u, 10), VGSigned((packed >> 10u) & 1023u, 10),
                                         VGSigned((packed >> 20u) & 1023u, 10)) /
                                  511.0);
        tangent.w = (packed >> 30u) == 3u ? -1.0 : 1.0;
    }
    tangent.xyz -= normal * dot(normal, tangent.xyz);
    if (dot(abs(tangent.xyz), float3(1, 1, 1)) < 1e-6)
    {
        float3 helper = float3(0, 0, 1);
        if (abs(normal.z) > 0.9)
        {
            helper = float3(0, 1, 0);
        }
        tangent.xyz = cross(helper, normal);
    }
    tangent.xyz = VGNormalize(tangent.xyz);
    return tangent;
}

float2 VGDecodeTexcoord(ByteAddressBuffer buffer, uint base, uint vertex, uint channel)
{
    uint3 stream = VGStream(buffer, base, 8u + channel);
    if (stream.x == 0xffffffffu)
    {
        return 0;
    }
    uint address = base + stream.y + vertex * stream.z;
    if (stream.x == 4)
    {
        uint packed = buffer.Load(address);
        return float2(f16tof32(packed & 65535u), f16tof32(packed >> 16u));
    }
    return asfloat(buffer.Load2(address));
}

float4 VGDecodeColor(ByteAddressBuffer buffer, uint base, uint vertex)
{
    uint3 stream = VGStream(buffer, base, 3);
    if (stream.x == 0xffffffffu)
    {
        return 1;
    }
    uint address = base + stream.y + vertex * stream.z;
    if (stream.x == 5)
    {
        uint packed = buffer.Load(address);
        return float4(packed & 255u, (packed >> 8u) & 255u, (packed >> 16u) & 255u, packed >> 24u) * (1.0f / 255.0f);
    }
    return asfloat(buffer.Load4(address));
}

uint3 VGLoadTriangle(ByteAddressBuffer buffer, uint base, uint triangleIndex)
{
    uint width = buffer.Load(base + 20u);
    uint address = base + buffer.Load(base + 24u) + triangleIndex * 3u * width;
    if (width == 1u)
    {
        return VGLoadU8x3(buffer, address);
    }
    return VGLoadU16x3(buffer, address);
}

struct VGDecodedVertex
{
    float3 Position;
    float3 Normal;
    float4 Tangent;
    float2 UV0;
    float4 Color;
};

VGDecodedVertex VGDecodeVertex(ByteAddressBuffer buffer, uint base, uint vertex)
{
    VGDecodedVertex result;
    result.Position = VGDecodePosition(buffer, base, vertex);
    result.Normal = VGDecodeNormal(buffer, base, vertex);
    result.Tangent = VGDecodeTangent(buffer, base, vertex, result.Normal);
    result.UV0 = VGDecodeTexcoord(buffer, base, vertex, 0);
    result.Color = VGDecodeColor(buffer, base, vertex);
    return result;
}
#endif
