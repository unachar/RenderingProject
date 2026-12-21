"""Check the actual D3D command recorder for the post-chain's direct scene SRV.
Add --vulkan to test typed GPU round-trips through the disabled Composite shader.
The CPU ICD is a correctness device, not an RTX timing.
"""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT=Path(__file__).resolve().parents[1]
EFF=ROOT/'source/rendering/advancedeffects.h'
SH=ROOT/'shader/hlsl'
def section(src,a,b):
    first=src.index(a)
    return src[first:src.index(b,first)]
def main():
    prod=EFF.read_text()
    with tempfile.TemporaryDirectory(prefix='post-scene-') as tmp:
        wd=Path(tmp)
        def run(*args):
            subprocess.run([str(x) for x in args],cwd=wd,check=True,
                           env={**os.environ,'XDG_CACHE_HOME':str(wd/'cache')})
        route=section(prod,'        const bool knownPostFormat =','        ID3D12DescriptorHeap* heaps[]')
        (wd/'route.inl').write_text(route)
        # The former graph unconditionally wrote PostA before the histogram/lens reads.
        force=route.replace('const bool needComposite = fog ||','const bool needComposite = reference || fog ||')
        assert force!=route
        (wd/'route.inl').write_text(force)
        record=section(prod,'        BeginEffectRead(commands, scene, depth, velocity);','\n    }\n\n  private:')
        assert record.count('const bool fogOnlyResolve = fog &&')==1
        (wd/'record.inl').write_text(record.replace('const bool fogOnlyResolve = fog &&',
                                                    'const bool fogOnlyResolve = !reference && fog &&'))
        (wd/'helpers.inl').write_text(section(prod, '    static void BeginEffectRead(', '    static constexpr UINT kFrames ='))
        assert prod.count('srv2D(postInput, 6);')==1 and prod.count('uavTexture(s_PostA.Get(), 2, false);')==1
        run(os.environ.get('CXX','c++'),'-std=c++17','-O2','-Wall','-Wextra','-Werror','-pedantic','-I'+tmp,
            ROOT/'tools/post_input_route_recorder.cpp','-o','cpu')
        run(wd/'cpu')
        if '--vulkan' in sys.argv:
            shader=(SH/'AdvancedEffectsCS.hlsl').read_text()
            # Specialize only Composite's disabled fog branch (exact state on the bypass).
            at=shader.index('[numthreads(8, 8, 1)] void Composite(')
            end=shader.index('groupshared uint SharedHistogram',at)
            shader=shader[:at]+'\n#define Features uint4(0,0,0,0)\n'+shader[at:end]+'\n#undef Features\n'+shader[end:]
            binds=['cbuffer AdvancedConstants','Texture2D<float4> SceneColor :','Texture2D<float> SceneDepth :',
                   'Texture2D<float4> SceneVelocity :','Texture2D<float4> PostA :','Texture2D<float4> PostB :',
                   'RWTexture2D<float4> PostAOut','RWTexture2D<float4> PostBOut','RWStructuredBuffer<uint> Histogram',
                   'RWStructuredBuffer<float> ExposureState']
            for i,decl in enumerate(binds):
                assert shader.count(decl)==1,decl
                shader=shader.replace(decl,f'[[vk::binding({i})]] '+decl)
            for fmt in ['rgba8','rgba16f']:
                path=wd/'fixture.hlsl'
                sh=shader.replace('RWTexture2D<float4> PostAOut',f'[[vk::image_format("{fmt}")]] RWTexture2D<float4> PostAOut')
                sh=sh.replace('RWTexture2D<float4> PostBOut',f'[[vk::image_format("{fmt}")]] RWTexture2D<float4> PostBOut')
                path.write_text(sh)
                dxc=os.environ.get('DXC','dxc')
                for entry in ('Composite','Resolve','DepthOfField','HistogramBuild'):
                    args=[dxc,'-spirv','-T','cs_6_0','-E',entry,'-fspv-target-env=vulkan1.2','-fvk-use-dx-layout',
                          '-DFOG_NO_RAY_QUERY=1','-I',SH,'-HV','2021','-O3','-WX','-Ges']
                    args += ['-fvk-b-shift',50,0,'-fvk-t-shift',100,0,'-fvk-u-shift',200,0,'-fvk-s-shift',300,0]
                    run(*args,path,'-Fo',f'{fmt}{entry}.spv')
            h=(ROOT/'tools/test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0]
            for a,b in [('class Harness {','struct Harness {'),('LayoutBinding, 7>','LayoutBinding, 10>'),
                        ('binding == 0 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER',
                         'binding == 0 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : binding <= 5 ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE : '
                         'binding <= 7 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER'),
                        ('{{Kind(0), 1}, {Kind(1), 6}}','{{Kind(0),2}, {Kind(1),10}, {Kind(6),4}, {Kind(8),4}}'),
                        ('dp.poolSizeCount = 2;', 'dp.poolSizeCount = 4;'),('dp.maxSets = 1;', 'dp.maxSets = 2;')]:
                assert h.count(a)==1,a
                h=h.replace(a,b)
            (wd/'harness.inc').write_text(h)
            im=(ROOT/'tools/bloom_view_visibility_vulkan.cpp').read_text()
            im=im[im.index('using U ='):im.index('int main(')]
            im=im.replace('U width{}, height{}, components{}','U width{}, height{}, components{}, bytes{}')
            im=im.replace('bool depth,bool storage','VkFormat fmt,bool storage')
            im=im.replace('components=depth?1:4;','components=fmt==VK_FORMAT_R32_SFLOAT?1:4; bytes=fmt==VK_FORMAT_R16G16B16A16_SFLOAT?2:fmt==VK_FORMAT_R8G8B8A8_UNORM?1:4;')
            im=im.replace('ci.format=depth?VK_FORMAT_R32_SFLOAT:VK_FORMAT_R32G32B32A32_SFLOAT;','ci.format=fmt;')
            a=im.index('    float* At('); b=im.index('\n};',a)
            im=im[:a]+'''    char* At(U x,U y) const {return mapped+row.offset+y*row.rowPitch+x*components*bytes;}
    std::vector<char> Read() const { std::vector<char> out(width*height*components*bytes);
        for(U y=0;y<height;++y)std::memcpy(out.data()+y*width*components*bytes,At(0,y),width*components*bytes);
        return out;
    }
'''+im[b:]
            (wd/'image.inc').write_text(im)
            run(os.environ.get('CXX','c++'),'-std=c++17','-O2','-Wall','-Wextra','-Werror','-pedantic',
                '-I'+os.environ.get('VULKAN_INCLUDE','/usr/include'),'-I'+str(ROOT/'source'),'-I'+tmp,
                ROOT/'tools/post_input_route_vulkan.cpp','-l:libvulkan.so.1','-o','gpu')
            run(wd/'gpu')
if __name__=='__main__':
    main()
