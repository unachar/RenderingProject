"""Check camera-velocity depth demand on the actual shader and CPU root-constant predicate.
Real sampled R32 image + point sampler, raw float-bit comparisons (Vulkan CPU ICD).
VELOCITY_REFERENCE optionally selects the original VelocityPS.hlsl for A/B.
"""
import os
from pathlib import Path
import re
import subprocess
import tempfile

ROOT=Path(__file__).resolve().parents[1]
TOOLS=ROOT/'tools'
HLSL=ROOT/'shader/hlsl'
SAMPLE='DepthTexture.SampleLevel(PointSampler, input.TexCoord, 0)'
ENTRY="""
RWStructuredBuffer<float4> Results : register(u0);
RWStructuredBuffer<uint> Counts : register(u1);
[numthreads(64,1,1)] void Test(uint id : SV_DispatchThreadID) {
    uint w,h; DepthTexture.GetDimensions(w,h); if (id>=w*h) return;
    PSInputPostProcess v=(PSInputPostProcess)0;
    v.TexCoord = (float2(id%w,id/w)+.5f)/float2(w,h);
    reads=0;
    Results[id]=Shade(v);
    Counts[id]=reads;
}
"""
def main():
    src=(HLSL/'VelocityPS.hlsl').read_text()
    oldpath=os.getenv('VELOCITY_REFERENCE')
    before=Path(oldpath).read_text() if oldpath else re.sub(
        r'float depth = 0\.0f;\s*\[branch\]\s*if \(DepthIndependent == 0\.0f\)\s*\{\s*depth = '
        +re.escape(SAMPLE)+r';\s*\}', 'float depth = '+SAMPLE+';',src)
    host=(ROOT/'source/rendering/scenepasses.cpp').read_text(encoding='utf-8-sig')
    fn=host.split('    bool IsVelocityDepthIndependent(',1)[1].split('\n    }',1)[0]
    assert re.search(r'const XMMATRIX transposedReproject = XMMatrixTranspose\(reproject\);.*?'
                     r'memcpy\(constants, &transposedReproject, sizeof\(XMFLOAT4X4\)\);.*?'
                     r'constants\[18\] = IsVelocityDepthIndependent\(constants\) \? 1\.0f : 0\.0f;\s*'
                     r'm_CommandList->SetGraphicsRoot32BitConstants\(4, 20, constants, 0\);',host,re.S)
    with tempfile.TemporaryDirectory(prefix='velocity-demand-') as t:
        wd=Path(t)
        def run(*args): subprocess.run(list(map(str,args)),cwd=wd,check=True)
        dxc=os.getenv('DXC','dxc'); opts=[dxc,'-O3','-WX','-Ges','-HV','2018']
        (wd/'host.inc').write_text('bool IsVelocityDepthIndependent('+fn+'\n}')
        for v,s in [('before',before),('after',src)]:
            (wd/'pixel.hlsl').write_text(s)
            run(*opts,'-T','ps_6_0','-E','main','-I',HLSL,'pixel.hlsl','-Fo',v+'.dxil','-Fc',v+'.ll')
            ll=(wd/(v+'.ll')).read_text().split('define void @main() {')[1].split('\n}')[0]
            assert ll.count('call %dx.types.ResRet.f32 @dx.op.sampleLevel.')==1
            if v=='after':
                blocks=re.split(r'^; <label>:',ll,flags=re.M)
                assert 'br i1' in blocks[0] and not 'sampleLevel' in blocks[0]
                assert re.search(r'call .*@dx\.op\.sampleLevel.*?\n.*?br label',blocks[1],re.S)
            s=s.replace('#include "common.hlsl"','struct PSInputPostProcess {float4 Position;float2 TexCoord;};')
            s=s.replace('float4 EncodeVelocity(','''static uint reads;
float ReadDepth(float2 uv) { ++reads; return DepthTexture.SampleLevel(PointSampler,uv,0); }
float4 EncodeVelocity(''')
            s=s.replace(SAMPLE,'ReadDepth(input.TexCoord)').replace('float4 main(','float4 Shade(').replace(') : SV_Target',')')
            (wd/'probe.hlsl').write_text(s+ENTRY)
            bindings=[]
            for r,b in [('b4',0),('t2',1),('s0',2),('u0',3),('u1',4)]:
                bindings+=['-fvk-bind-register',r,'0',str(b),'0']
            run(*opts,'-T','cs_6_0','-E','Test','-spirv','-fspv-target-env=vulkan1.2',
                '-fvk-use-dx-layout',*bindings,'probe.hlsl','-Fo',v+'.spv')
        h=(TOOLS/'test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0]
        for a,b in [('class Harness {','struct Harness {'),('LayoutBinding, 7>','LayoutBinding, 5>'),
                    ('VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;','(binding==1?VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:binding==2?VK_DESCRIPTOR_TYPE_SAMPLER:VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);'),
                    ('{{Kind(0), 1}, {Kind(1), 6}}','{{Kind(0),1}, {Kind(1),1}, {Kind(2),1}, {Kind(3),2}}'),
                    ('dp.poolSizeCount = 2;', 'dp.poolSizeCount = 4;')]:
            assert h.count(a)==1; h=h.replace(a,b)
        (wd/'harness.inc').write_text(h)
        image=(TOOLS/'lens_upsample_tile_vulkan.cpp').read_text()
        (wd/'input.inc').write_text(image[image.index('struct Input {'):image.index('int main()')])
        run(os.getenv('CXX','c++'),'-std=c++20','-O2','-Wall','-Wextra','-Werror','-I'+t,
            '-I'+str(ROOT/'source'),'-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),
            TOOLS/'velocity_depth_demand_vulkan.cpp','-l:libvulkan.so.1','-o','run')
        run(wd/'run')
if __name__=='__main__':
    main()
