"""Run the real Traverse shader on software Vulkan and its readbacks through the
production C++ CollectFeedback + ResidencyManager. Re-run with LP_NUM_THREADS=4 for
concurrent object dispatch and VG_PAGE_BENCH=1 on a pinned CPU for software timing.
"""
from pathlib import Path
import os
import subprocess as sp
import tempfile
tools=Path(__file__).resolve().parent
root=tools.parent
sh=root/'shader/hlsl'
OLD_LOOP="""            bool resident = true;
            for (uint child = 0; child < node.ChildCount; ++child)
            {
                uint indexInAsset = Hierarchy[asset.HierarchyIndexOffset + node.FirstChild + child];
                VirtualGeometryGPUCluster cluster = Clusters[asset.ClusterOffset + indexInAsset];
                if (!PageResident(asset, cluster))
                {
                    resident = false;
                    RequestPage(asset, cluster);
                }
            }
"""
OLD_EMIT="""        uint page = asset.VertexOffset + cluster.PageIndex;
        uint unused;
        PageUsage.InterlockedOr((page / 32) * 4, 1u << (page & 31u), unused);
"""

def run(w):
 h=(tools/'test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0]
 regs='b0 t0 t1 t2 t3 t4 t5 t6 t7 t8 t10 u0 u1 u2 u4 u5 u6 u7 u8 u9 t11 u14 u16 t9 u3 u10 u11 u12 u13 u15'.split()
 # Bind the real persistent state/feedback resources. A 2x2 dummy HiZ is unused
 # in these page-residency fixtures; visibility is varied via frustum and LOD.
 for a,b in [('class Harness {','struct Harness {'),('VkDescriptorSetLayoutBinding, 7','VkDescriptorSetLayoutBinding, 24'),('VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;','VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : binding==23?VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;'),('{{Kind(0), 1}, {Kind(1), 6}}','{{Kind(0),1},{Kind(1),22},{Kind(23),1}}'),('dp.poolSizeCount = 2;','dp.poolSizeCount = 3;'),('VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;','VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;')]:
  assert h.count(a)==1;h=h.replace(a,b)
 (w/'harness.inc').write_text(h)
 z=(tools/'gpu_occlusion_group_stats.cpp').read_text();(w/'image.inc').write_text(z[z.index('struct Pyramid {'):z.index('using U4=')].replace('up.dstBinding=6;','up.dstBinding=23;'))
 binds=[x for i,r in enumerate(regs) for x in ['-fvk-bind-register',r,'0',str(i),'0']]
 shader=sh/'VirtualGeometryTraversalCS.hlsl';s=shader.read_text(encoding='utf-8')
 begin=s.index('            bool resident = true;',s.index('void ResidentCut('));end=s.index('            if (!resident)',begin)
 assert 'previousPage == cluster.PageIndex' in s[begin:end]
 emitOnly=s[:begin]+OLD_LOOP+s[end:]
 a=emitOnly.index('        // ',emitOnly.index('VirtualGeometryGPUCluster cluster = Clusters[record.ClusterIndex];',emitOnly.index('void ResidentCut(')))
 b=emitOnly.index('        localTriangles += cluster.TriangleCount;',a)
 assert 'PageResident' in emitOnly[a:b]
 versions={'old':emitOnly[:a]+OLD_EMIT+emitOnly[b:],'emit':emitOnly,'new':s}
 dxc=os.getenv('DXC','dxc')
 for model in ('cs_6_5','cs_6_6'):
  for ep in ('Reset','Traverse','BuildArguments','Partition','Retest','BuildTemporalArguments'):
   sp.run([dxc,'-I',sh,'-WX','-Ges','-O3','-HV','2021','-T',model,'-E',ep,shader,'-Fo',w/'production.dxil'],check=True)
 for n,z in versions.items():
  for counted in [False,True]:
   text=z.replace('[allow_uav_condition] while','while') # SPIR-V has no D3D loop attribute
   if counted:
    text='static uint probes,usage,requests; RWStructuredBuffer<uint4> Work:register(u16);\n'+text
    text=text.replace('bool resident = cluster.PageIndex','++probes; bool resident = cluster.PageIndex')
    text=text.replace('PageUsage.InterlockedOr','++usage; PageUsage.InterlockedOr').replace('PageRequestBits.InterlockedOr','++requests; PageRequestBits.InterlockedOr')
    call='ResidentCut(asset, instance, cullCache, selected, assetId, object, lane);'
    assert text.count(call)==1;text=text.replace(call,call+'\n        Work[object*64+lane]=uint4(probes,usage,requests,0u);')
   (w/'case.hlsl').write_text(text)
   sp.run([dxc,'-I',sh,'-WX','-Ges','-O3','-HV','2021','-T','cs_6_5','-E','Traverse','-spirv','-fspv-target-env=vulkan1.2','-fvk-use-dx-layout',*binds,w/'case.hlsl','-Fo',w/(n+('Count' if counted else '')+'.spv')],check=True)

 # Fence/map shim only: feed a real production feedback collector and residency manager.
 host=root/'source/virtualgeometry';raw=(host/'virtualgeometrystreaming.cpp').read_text(encoding='utf-8-sig')
 a=raw.index('        void CollectFeedback()');b=raw.index('\n    }\n',a)
 cpuf=(tools/'vg_feedback_usage_fixture.cpp.in').read_text().split('// The oracle uses')[0]
 marker='constexpr uint32_t RequestCapacity = 32;'
 assert cpuf.count(marker)==1 and cpuf.count('@COLLECT@')==1
 (w/'cpu.inc').write_text(cpuf.replace(marker,'static uint32_t RequestCapacity;').replace('@COLLECT@',raw[a:b]))
 sp.run([os.getenv('CXX','c++'),'-std=c++20','-O2','-Wall','-Wextra','-Werror','-pedantic',
         '-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),'-I'+str(root/'source'),'-I'+str(host),'-I'+str(w),
         tools/'vg_resident_page_runs_vulkan.cpp',host/'virtualgeometryresidency.cpp','-l:libvulkan.so.1','-o',w/'test'],check=True)
 sp.run([w/'test'],cwd=w,check=True)
if __name__=='__main__':
 with tempfile.TemporaryDirectory(prefix='vg-resident-runs-') as tmp:run(Path(tmp))
