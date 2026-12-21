"""Differential test of native displacement classification with real geometry decoders.
DXC / Vulkan software compute replay the native lane entry (three real resident descriptors
and explicit displacement texture dimensions); native AS/MS entries are also compiled.
Use DXC_MESH_PREVIEW to compile the mesh-node library as well. VG_SUBDIV_BENCH=1 times
uninstrumented kernels (CPU Vulkan only, not D3D12 frame timings).
"""
from pathlib import Path
import itertools
import os
import subprocess as sp
import tempfile

tools=Path(__file__).resolve().parent
root=tools.parent
shaders=root/'shader/hlsl'

def func(txt, key):
 a=txt.index(key);return txt[a:txt.index('\n}',a)+2]+'\n'
head=r'''
#include "GpuSceneCommon.hlsli"
#include "VirtualGeometryCommon.hlsli"
static uint visits, checksum, groupNumber;
#include "decode.hlsli"
ByteAddressBuffer Heap : register(t0);
StructuredBuffer<GPUInstanceData> Instances : register(t1);
StructuredBuffer<VirtualGeometryGPUAsset> Assets : register(t2);
StructuredBuffer<uint4> Residency : register(t3);
ByteAddressBuffer Materials : register(t4);
StructuredBuffer<VirtualGeometryGPUCluster> Clusters : register(t5);
ByteAddressBuffer GeometryPages[3] : register(t6);
RWStructuredBuffer<uint4> Outputs : register(u0);
RWStructuredBuffer<uint4> Corners : register(u1);
#define Vertices Heap
#define Triangles Heap
cbuffer Frame : register(b0) {
    row_major float4x4 Projection;
    float3 CameraPos; uint AlwaysSubdivideDisplacement;
    float2 ViewportSize,textureSize;
    uint groupCount,variants,fixture,unused;
};
float2 DisplacementTextureSize(float4 displacement){return textureSize;}
static const uint DisplacementMaxLevel = 7;
static const float DisplacementTargetEdgePixels = 3.0f;
uint mix32(uint h, uint v){return (h^v)*16777619u;}
'''
trace='''
            const uint record=(groupNumber*124u+face)*5u;
            Corners[record+0]=uint4(indices,0x600d10adu);
            Corners[record+1]=asuint(float4(a.Position,a.UV.x));
            Corners[record+2]=asuint(float4(a.UV.y,b.Position));
            Corners[record+3]=asuint(float4(b.UV,c.Position.xy));
            Corners[record+4]=asuint(float4(c.Position.z,c.UV,1.f));
            checksum = mix32(mix32(mix32(checksum,indices.x),indices.y),indices.z);
'''
for n in 'abc':
 for f in ['Position.x','Position.y','Position.z','UV.x','UV.y']:trace+=f'checksum=mix32(checksum,asuint({n}.{f}));\n'
tail='''
groupshared uint levels[32];
[numthreads(32,1,1)]
void main(uint lane:SV_GroupIndex,uint3 group:SV_GroupID){
    uint idx=group.x%variants;
    groupNumber=group.x;
    VisibleVirtualCluster item;item.Flags=idx;item.ClusterIndex=idx;item.InstanceIndex=idx;item.MaterialIndex=idx;
    VirtualGeometryGPUCluster cluster=Clusters[idx];
    uint l=NativeLaneSubdivision(item,cluster,lane,32u);
    levels[lane]=l; GroupMemoryBarrierWithGroupSync();
    uint a=0;[unroll]for(uint i=0;i<32u;++i)a=max(a,levels[i]);
    Outputs[group.x*32u+lane]=uint4(l,DisplacementMeshGroupCount(cluster.TriangleCount,a),checksum,visits);
}
'''
def build(s,old):
 keys=['struct NativeVertex','uint3 TriangleIndicesCached(','uint VertexAddress(','NativeVertex ReadNativeVertexCached(','bool DisplacementActive(','uint DisplacementEdgeLevel(','uint3 NativeTriangleLevels(','uint DisplacementPatchCount(','uint DisplacementMeshGroupCount(']
 if old: keys+=['uint3 TriangleIndices(','uint3 VertexLoad3(','float3 NativePosition(','NativeVertex ReadNativeVertexPositionUV(']
 keys+=['uint NativeLaneSubdivision(']
 out=''
 for k in keys:out+=func(s,k)+(';' if k.startswith('struct ') else '')+'\n'
 return out
def run(wd,dxc):
 for name in ['old','new']:
  s=(shaders/'VirtualGeometryMS.hlsl').read_text(encoding='utf-8')
  if name=='old':
   s=s.replace(func(s,'uint NativeLaneSubdivision('),(tools/'vg_subdivision_streams_legacy.hlsli').read_text(encoding='utf-8'))
  body=build(s,name=='old')
  for count in [False,True]:
   dec=(shaders/'VGGeometryDecode.hlsli').read_text()
   if count:
    a='uint4 descriptor = buffer.Load4(base + 56u + stream * 16u);';assert dec.count('        '+a)==1;dec=dec.replace('        '+a,'        ++visits; '+a)
   (wd/'decode.hlsli').write_text(dec)
   test=head+body+tail
   if count:
    a='const uint3 levels = NativeTriangleLevels(a, b, c, instance, size);';assert test.count(a)==1;test=test.replace(a,trace+a)
   (wd/'cs.hlsl').write_text(test); n=name+('Count' if count else '')
   common=[dxc,'-WX','-Ges','-O3','-HV','2021','-I',str(shaders),'-T','cs_6_5','-E','main','cs.hlsl']
   sp.run(common+['-spirv','-fvk-use-dx-layout','-fspv-target-env=vulkan1.2','-fvk-t-shift','1','0','-fvk-u-shift','8','0','-Fo',n+'.spv'],cwd=wd,check=True)

 # These entries are the actual Amplify/main sources. The optional mesh-node
 # compiler is the separate 1.8.2405-mesh-nodes-preview build used by the engine.
 for model,stage,binned,vel in itertools.product(['6_5','6_6'],['as','ms'],[False,True],[False,True]):
  path=shaders/('VirtualGeometry'+('Binned' if binned else '')+('Velocity' if vel else '')+'MS.hlsl')
  args=[dxc,'-WX','-O3','-Ges','-HV','2021','-T',stage+'_'+model,'-E','Amplify' if stage=='as' else 'main',path,'-Fo',wd/'production.dxil']
  if stage=='as':args+=['-D','VIRTUAL_GEOMETRY_AMPLIFICATION=1']
  sp.run(args,check=True)
 if (preview:=os.getenv('DXC_MESH_PREVIEW')):
  for vel,slots in itertools.product([False,True],[False,True]):
   args=[preview,'-WX','-O3','-Zpc','-select-validator','internal','-Ges','-HV','2021','-default-linkage','internal','-T','lib_6_9',shaders/'VirtualGeometryMeshNodes.hlsl','-Fo',wd/'node.dxil']
   if vel:args+=['-D','VIRTUAL_GEOMETRY_VELOCITY=1']
   if slots:args+=['-D','VG_SLOT_COUNT=2','-D','VG_SLOT_MATERIALS=1,19']
   sp.run(args,check=True)
 harness=(tools/'test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0]
 for before,after in [('std::array<VkDescriptorSetLayoutBinding, 7>','std::array<VkDescriptorSetLayoutBinding, 10>'),('{Kind(1), 6}','{Kind(1), 11}'),
        ('{b, Kind(b), 1,','{b, Kind(b), b==7 ? 3u : 1u,'),
        ('VkDeviceSize range = VK_WHOLE_SIZE) {','VkDeviceSize range = VK_WHOLE_SIZE, uint32_t element=0) {'),
        ('update.dstBinding = binding;','update.dstBinding = binding; update.dstArrayElement=element;'),
        ('features.pNext = &scalar;', '''auto indexing=Struct<VkPhysicalDeviceDescriptorIndexingFeatures>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES);
        scalar.pNext=&indexing; features.pNext=&scalar;'''),
        ('d.pNext = &scalar;', '''Require(features.features.shaderStorageBufferArrayDynamicIndexing && indexing.shaderStorageBufferArrayNonUniformIndexing,"software Vulkan descriptor indexing not available");
        VkPhysicalDeviceFeatures enabled{};enabled.shaderStorageBufferArrayDynamicIndexing=VK_TRUE;d.pEnabledFeatures=&enabled;
        indexing=Struct<VkPhysicalDeviceDescriptorIndexingFeatures>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES);
        indexing.shaderStorageBufferArrayNonUniformIndexing=VK_TRUE;d.pNext=&scalar;''')]:
  assert harness.count(before)==1
  harness=harness.replace(before,after)
 (wd/'harness.inc').write_text(harness)
 sp.run([os.getenv('CXX','c++'),'-std=c++17','-O2','-Wall','-Wextra','-Werror','-pedantic','-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),'-I'+str(root/'source'),'-I'+str(wd),tools/'vg_subdivision_streams_vulkan.cpp','-l:libvulkan.so.1','-o',wd/'test'],cwd=wd,check=True)
 sp.run([wd/'test'],cwd=wd,check=True)

if __name__=='__main__':
 with tempfile.TemporaryDirectory(prefix='vg-subdivision-streams-') as tmp:
  run(Path(tmp),os.getenv('DXC','dxc'))
