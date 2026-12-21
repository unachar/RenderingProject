"""Run the SSGI directional gather A/B on a CPU Vulkan 1.2 implementation.
DXC, VULKAN_INCLUDE and VK_DRIVER_FILES may be set externally. SSGI_BENCH=1
also measures alternating uninstrumented shaders (not native RTX timings).
"""
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
TOOLS = ROOT / 'tools'
SHADER = ROOT / 'shader/hlsl/SsgiDeinterleavedCS.hlsl'
BEGIN = '    // Conservative facing bound'
END = '    float3 indirect ='


def fixture(s, counted, direct):
    # Read real image arrays. The float4 output buffer lets us compare every FP32 bit
    # independent of optional half-precision UAV support on the software device.
    if direct:
        s = '#define RP_SSGI_DIRECT 1\n' + s
    s = s.replace('RWTexture2D<float4> OutIndirect', 'RWStructuredBuffer<float4> OutIndirect')
    s = s.replace('OutIndirect[pixel]', 'OutIndirect[pixel.y*FullExtent.x+pixel.x]')
    s = s.replace('RWTexture2DArray<float4> OutIndirect', 'RWStructuredBuffer<float4> OutIndirect')
    s = s.replace('OutIndirect[uint3(dePixel, slice)]',
                  'OutIndirect[(slice*DeinterleavedExtent.y+dePixel.y)*DeinterleavedExtent.x+dePixel.x]')
    if counted:
        start = s.index('float3 DecodeNormal')
        s = s[:start] + '''
RWStructuredBuffer<uint> CountOut : register(u1);
static uint reads;
float ReadDepth(int4 coord) { ++reads; return DeinterleavedDepth.Load(coord); }
''' + s[start:].replace('DeinterleavedDepth.Load(', 'ReadDepth(')
        s = s.replace('void SSGI_ENTRY(', 'void Evaluate(')
        s += '''
[numthreads(64,1,1)] void Count(uint3 id:SV_DispatchThreadID){
    reads=0; Evaluate(id); CountOut[id.y*((FullExtent.x+7)/8*64)+id.x]=reads;
}
'''
    return s


def once(s, a, b):
    assert s.count(a) == 1, a
    return s.replace(a,b)


def main():
    dxc = os.getenv('DXC','dxc')
    prod = SHADER.read_text()
    with tempfile.TemporaryDirectory(prefix='ssgi-facing-') as tmp:
        wd=Path(tmp)
        def run(*args):
            subprocess.run(list(map(str,args)),cwd=wd,check=True)
        options=['-O3','-WX','-Ges','-HV','2021']
        for direct in (False,True):
            for tiled in (False,True):
                for target in ('cs_6_0','cs_6_6'):
                    run(dxc,*options,'-T',target,'-E','main2D' if tiled else 'main',
                        *(['-DRP_TILED_DISPATCH=1'] if tiled else []),
                        *(['-DRP_SSGI_DIRECT=1'] if direct else []),SHADER,'-Fo','strict.dxil')
        # Only the new early exclusions are removed; all original sampling and
        # accumulation remain the oracle, including the five individual depth tests.
        old = (prod[:prod.index(BEGIN)] + prod[prod.index(END):]) if BEGIN in prod else prod
        old=once(old,'if (background || EffectParams.z == 0.0f)','if (background)')
        old=once(old,'float4(0, 0, 0, background ? 0.0f : 1.0f)','0.0f')
        for tag,body in [('old',old),('new',prod)]:
            for direct in (False,True):
                for counts in (False,True):
                    (wd/'test.hlsl').write_text(fixture(body,counts,direct))
                    args=[dxc,*options,'-T','cs_6_0','-E','Count' if counts else 'main',
                          '-spirv','-fvk-use-dx-layout','-fspv-target-env=vulkan1.2']
                    for i,r in enumerate(['b0','t0','t1','t2','t3','u0','u1','s0']):
                        args+=['-fvk-bind-register',r,'0',str(i),'0']
                    run(*args,'test.hlsl','-Fo',tag+('-d' if direct else '-a')+('-count' if counts else '')+'.spv')
        h=(TOOLS/'test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0]
        for a,b in [('class Harness {','struct Harness {'),('VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;',
                    '(binding<=3?VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);'),
                    ('{{Kind(0), 1}, {Kind(1), 6}}','{{Kind(0),1}, {Kind(1),3}, {Kind(4),3}}'),
                    ('dp.poolSizeCount = 2;', 'dp.poolSizeCount = 3;'),
                    ('>> passes) {','>> passes, unsigned groupsY) {'),
                    ('vkCmdDispatch(command, groups, 1, 1);','vkCmdDispatch(command, groups, groupsY, 1);')]:
            h=once(h,a,b)
        (wd/'harness.inc').write_text(h)
        image=(TOOLS/'lens_upsample_tile_vulkan.cpp').read_text()
        img=image[image.index('struct Input {'):image.index('int main()')]
        for a,b in [('ci.arrayLayers=1;', 'ci.arrayLayers=16;'),
                    ('vkGetImageSubresourceLayout(dev,img,&sub,&layout);',''),
                    ('for(U y=0;y<ht;++y)', 'for(U z=0;z<16;++z){sub.arrayLayer=z;vkGetImageSubresourceLayout(dev,img,&sub,&layout);for(U y=0;y<ht;++y)'),
                    ('auto v=sample(x,y);','auto v=sample(x*4+(z&3),y*4+(z>>2));'),
                    ('vkUnmapMemory(dev,mem);','}vkUnmapMemory(dev,mem);'),
                    ('vi.viewType=VK_IMAGE_VIEW_TYPE_2D;','vi.viewType=VK_IMAGE_VIEW_TYPE_2D_ARRAY;'),
                    ('vi.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};','vi.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,16};')]:
            img=once(img,a,b)
        (wd/'input.inc').write_text(img)
        run(os.getenv('CXX','c++'),'-std=c++17','-O2','-Wall','-Wextra','-Werror','-pedantic',
            '-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),'-I'+str(ROOT/'source'),'-I'+tmp,
            TOOLS/'ssgi_facing_bound_vulkan.cpp','-l:libvulkan.so.1','-o','run')
        run(wd/'run')

if __name__=='__main__':
    main()
