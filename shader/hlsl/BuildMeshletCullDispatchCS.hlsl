#include "MeshletCullingCommon.hlsli"

// Statistics[0] is the total reserved by ClusterCullingCS after capacity checks.
// Keep byte 0..11 (DispatchMesh) untouched, even on work-graph/zero-work frames.
[numthreads(1, 1, 1)] void main()
{
    uint count = min(Statistics.Load(0), Capacity);
    Arguments.Store3(12, uint3((count + 63u) / 64u, 1u, 1u));
}
