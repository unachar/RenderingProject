"""A/B a test-only 6x6 shared-memory tile against the production half-lens upsampler.
Set DXC, VULKAN_INCLUDE and a CPU Vulkan ICD. LENS_BENCHMARK=1 also runs timed paired
513x259 and 1920x1080 dispatches. It is NOT enabled in production: software timings
were mixed at full HD, despite exact parity and fewer texture fetches; no native GPU/FPS data.
"""
import os
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SHADERS = ROOT/'shader/hlsl'
FILE = SHADERS/'AdvancedEffectsCS.hlsl'


def section(s, a, b):
    return s[s.index(a):s.index(b, s.index(a))]


def fixture(src, body, count):
    # Keep the camera, exposure, depth, motion and blend math; preserve real Texture2D
    # loads. Bind only the active inputs and read the output back at full FP32 precision.
    head = '''
#include "CameraProjection.hlsli"
cbuffer Params : register(b0) {
    float4x4 InvViewProjection; float4 CameraPosition, ExposureParams, LocalExposureParams;
    uint4 Extent, Features; float4 MotionBlurParams, DofParams;
    uint HalfWidth, HalfHeight, HalfHasDof, Pad;
};
Texture2D<float> SceneDepth : register(t0); Texture2D<float4> SceneVelocity : register(t1);
Texture2D<float4> PostA : register(t2); Texture2D<float4> HalfResolveInput : register(t3);
Texture2D<float4> HalfDofInput : register(t4); RWStructuredBuffer<float> ExposureState : register(u0);
RWStructuredBuffer<float4> Pixels : register(u1); RWStructuredBuffer<uint2> Counts : register(u2);
'''
    head += section(src,'float3 WorldFromDepth(', 'float SliceToDistance(')
    head += section((SHADERS/'LocalExposure.hlsli').read_text(), 'float EvaluateLocalExposure(', '#endif')
    head += section(src,'float CurrentExposure(', '// ----------------')
    head += section(src,'float CircleOfConfusion(', 'Texture2D<float4> HalfResolveInput')
    body = body.replace('PostBOut[id.xy]', 'Pixels[id.y*Extent.x+id.x]')
    if count:
        head += '''
static uint sources, depths;
float ReadGuide(uint2 p){++depths;return SceneDepth[p];}
float4 ReadResolve(int3 p){++sources;return HalfResolveInput.Load(p);}
float4 ReadDof(int3 p){++sources;return HalfDofInput.Load(p);}
'''
        body = body.replace('SceneDepth[full]', 'ReadGuide(full)').replace(
            'HalfResolveInput.Load(', 'ReadResolve(').replace('HalfDofInput.Load(', 'ReadDof(')
        args = 'id, group, lane' if 'SV_GroupThreadID' in body else 'id'
        body += '''
[numthreads(8,8,1)] void Count(uint3 id:SV_DispatchThreadID, uint3 group:SV_GroupID, uint3 lane:SV_GroupThreadID){
    depths=0;sources=0;
    UpsampleLens('''+args+''');
    Counts[id.y*((Extent.x+7)/8*8)+id.x]=uint2(depths,sources);
}
'''
    return head+body


def main():
    src = FILE.read_text()
    start = src.index('[numthreads(8, 8, 1)] void UpsampleLens')
    old = src[start:]
    new = (ROOT/'tools/lens_upsample_tile_candidate.hlsli').read_text()
    dxc = os.getenv('DXC','dxc')
    with tempfile.TemporaryDirectory(prefix='lens-tile-') as temp:
        wd = Path(temp)
        def run(args):
            subprocess.run(list(map(str,args)),cwd=wd,check=True)
        candidate_file=wd/'candidate.hlsl'
        candidate_file.write_text(src[:start]+new)
        for model,defs in [('cs_6_0',['-DFOG_NO_RAY_QUERY=1']),('cs_6_5',[])]:
            for shader in [FILE,candidate_file]:
                run([dxc,'-T',model,'-E','UpsampleLens','-WX','-Ges','-O3','-I',SHADERS,
                     *defs,shader,'-Fo','prod.dxil','-Fc','prod.ll'])
                asm=(wd/'prod.ll').read_text()
                if shader==FILE:
                    assert 'call void @dx.op.barrier(' not in asm
                else:
                    pre,post=asm.split('call void @dx.op.barrier(')
                    # Before the barrier: 1 guide + either of 2 colors; after it only
                    # the full-res center depth, motion (when enabled) and PostA color.
                    assert [len(re.findall(r'= call .*?@dx.op.textureLoad',b)) for b in [pre,post]] == [3,3]
        for name,body in [('old',old),('tile',new)]:
            for count in (False,True):
                entry = 'Count' if count else 'UpsampleLens'
                (wd/'f.hlsl').write_text(fixture(src,body,count))
                args=[dxc,'-T','cs_6_0','-E',entry,'-spirv','-fspv-target-env=vulkan1.2',
                      '-fvk-use-dx-layout','-WX','-Ges','-O3','-I',SHADERS]
                for i,reg in enumerate(['b0','t0','t1','t2','t3','t4','u0','u1','u2']):
                    args+=['-fvk-bind-register',reg,'0',str(i),'0']
                run(args+['f.hlsl','-Fo',name+('-counts' if count else '')+'.spv'])
        h=(ROOT/'tools/test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0]
        for before,after in [('class Harness {','struct Harness {'),
                            ('LayoutBinding, 7>', 'LayoutBinding, 9>'),
                            ('VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;', '(binding<=5?VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);'),
                            ('{{Kind(0), 1}, {Kind(1), 6}}','{{Kind(0),1}, {Kind(1),5}, {Kind(6),3}}'),
                            ('dp.poolSizeCount = 2;', 'dp.poolSizeCount = 3;'),
                            ('>> passes) {','>> passes, unsigned groupsY) {'),
                            ('vkCmdDispatch(command, groups, 1, 1);','vkCmdDispatch(command, groups, groupsY, 1);')]:
            assert h.count(before)==1
            h=h.replace(before,after)
        (wd/'harness.inc').write_text(h)
        run([os.getenv('CXX','c++'),'-std=c++17','-O2','-Wall','-Wextra','-Werror','-pedantic',
             '-I'+os.getenv('VULKAN_INCLUDE','/usr/include'), '-I'+str(ROOT/'source'),'-I'+str(wd),
             ROOT/'tools/lens_upsample_tile_vulkan.cpp','-l:libvulkan.so.1','-o','run'])
        run([wd/'run'])


if __name__=='__main__':
    main()
