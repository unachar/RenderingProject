// Frozen reference: page/vertex descriptors decoded separately for every triangle corner.
uint3 TriangleIndices(VirtualGeometryGPUAsset asset, VirtualGeometryGPUCluster cluster, uint primitiveIndex)
{
    if ((asset.Flags & 2u) != 0)
    {
        uint slot = Residency[asset.VertexOffset + cluster.PageIndex].x;
        ByteAddressBuffer page = GeometryPages[NonUniformResourceIndex(slot)];
        if ((cluster.Flags & 0x10000u) != 0)
        {
            return VGLoadTriangle(page, cluster.VertexOffset, primitiveIndex);
        }
        return VGLoadU8x3(page, cluster.TriangleOffset + primitiveIndex * 3u);
    }
    return VGLoadU8x3(Triangles, asset.TriangleOffset + cluster.TriangleOffset + primitiveIndex * 3u);
}

uint3 VertexLoad3(VirtualGeometryGPUAsset asset, VirtualGeometryGPUCluster cluster, uint address)
{
    if ((asset.Flags & 2u) != 0)
    {
        uint slot = Residency[asset.VertexOffset + cluster.PageIndex].x;
        return GeometryPages[NonUniformResourceIndex(slot)].Load3(address);
    }
    return Vertices.Load3(address);
}

float3 NativePosition(VirtualGeometryGPUAsset asset, VirtualGeometryGPUCluster cluster, uint index)
{
    if ((asset.Flags & 2u) != 0 && (cluster.Flags & 0x10000u) != 0)
    {
        uint slot = Residency[asset.VertexOffset + cluster.PageIndex].x;
        ByteAddressBuffer page = GeometryPages[NonUniformResourceIndex(slot)];
        return VGDecodePosition(page, cluster.VertexOffset, index);
    }
    return asfloat(VertexLoad3(asset, cluster, VertexAddress(asset, cluster, index)));
}

NativeVertex ReadNativeVertexPositionUV(VirtualGeometryGPUAsset asset, VirtualGeometryGPUCluster cluster, uint index)
{
    NativeVertex result = (NativeVertex)0;
    result.Position = NativePosition(asset, cluster, index);
    if ((asset.Flags & 2u) != 0)
    {
        uint slot = Residency[asset.VertexOffset + cluster.PageIndex].x;
        ByteAddressBuffer page = GeometryPages[NonUniformResourceIndex(slot)];
        result.UV = (cluster.Flags & 0x10000u) != 0 ? VGDecodeTexcoord(page, cluster.VertexOffset, index, 0)
                                                    : asfloat(page.Load2(VertexAddress(asset, cluster, index) + 24));
    }
    else
    {
        result.UV = asfloat(Vertices.Load2(VertexAddress(asset, cluster, index) + 24));
    }
    return result;
}

uint NativeLaneSubdivision(VisibleVirtualCluster item, VirtualGeometryGPUCluster cluster, uint lane, uint laneCount)
{
    uint level = 0;
    const float4 displacement = LoadSceneDisplacement(Materials, item.MaterialIndex);
    if (AlwaysSubdivideDisplacement != 0 && DisplacementActive(displacement))
    {
        const GPUInstanceData instance = Instances[item.InstanceIndex];
        if (GpuInstanceEncodedMaxDisplacementLevel(instance) == 1u)
        {
            return 0u;
        }
        const VirtualGeometryGPUAsset asset = Assets[item.Flags];
        const float2 size = DisplacementTextureSize(displacement);
        for (uint face = lane; face < cluster.TriangleCount; face += laneCount)
        {
            const uint3 indices = TriangleIndices(asset, cluster, face);
            const NativeVertex a = ReadNativeVertexPositionUV(asset, cluster, indices.x);
            const NativeVertex b = ReadNativeVertexPositionUV(asset, cluster, indices.y);
            const NativeVertex c = ReadNativeVertexPositionUV(asset, cluster, indices.z);
            const uint3 levels = NativeTriangleLevels(a, b, c, instance, size);
            level = max(level, max(levels.x, max(levels.y, levels.z)));
        }
    }
    return level;
}
