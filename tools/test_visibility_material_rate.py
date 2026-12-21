"""Differential validation for the visibility shader's per-material 2x2 sharing decision."""
import os
from pathlib import Path
import subprocess
import tempfile

ROOT=Path(__file__).resolve().parents[1]
INC=ROOT/'shader/hlsl'
TOOLS=ROOT/'tools'
def extract(path,signature):
    text=path.read_text();start=text.index(signature)
    return text[start:text.index('\n}',start)+2]
def test_visibility_material_rate():
    src=INC/'GPUDrivenVisibilityResolveCS.hlsl'
    fn=extract(src,'bool CanShareVisibilityMaterial(')
    cpp=(ROOT/'source/rendering/materialbindings.cpp').read_text()
    types=(ROOT/'source/rendering/gpuscene/gpuscenetypes.h').read_text()
    assert 'Classify(result.Flags, result.NormalTextureIndex, constants)' in cpp
    assert 'offsetof(GPUMaterialData, QuadSharing) == 60' in types
    assert 'material * GPU_SCENE_MATERIAL_STRIDE + 60u' in fn
    asserted=src.read_text()
    assert 'share = CanShareVisibilityMaterial(material);' in asserted
    assert 'all(abs(instance.World[row] - instance.PreviousWorld[row]) < 1e-6)' in asserted
    # Use the real production fallback with minimal reads of the fields it consumes.
    # Complete address offsets are separately checked by PBRConstants static_asserts.
    pre='''
#define GPU_SCENE_MATERIAL_STRIDE 3200u
ByteAddressBuffer gSceneMaterials : register(t0);
cbuffer Params : register(b0){uint count,version,pad0,pad1;}
RWStructuredBuffer<uint> Output : register(u0);
struct NoiseHeader {uint Width;};
struct AssetMaterialParameters {float4 Surface;uint4 Textures;float4 Parallax;NoiseHeader Noise[3];};
AssetMaterialParameters LoadAssetMaterial(uint m) {
    uint a=m*GPU_SCENE_MATERIAL_STRIDE+64;
    AssetMaterialParameters p;
    p.Surface=asfloat(gSceneMaterials.Load4(a+147*16));p.Textures=gSceneMaterials.Load4(a+149*16);
    p.Parallax=asfloat(gSceneMaterials.Load4(a+150*16));
    [unroll]for(uint c=0;c<3;++c)p.Noise[c].Width=gSceneMaterials.Load(a+(151+13*c)*16);
    return p;
}
'''
    slot=extract(INC/'MaterialGraphVM.hlsli','uint MaterialGraphProgramSlot(')
    old=fn[fn.index('    uint4 metadata ='):]
    before='bool CanShareVisibilityMaterial(uint material)\n{\n'+old
    entry='''
[numthreads(64,1,1)] void main(uint i:SV_DispatchThreadID) {
  if(i<count) {
      uint material=version==0 ? i : version==1 ? (i/128u)%pad0 : (i*1103515245u+pad1)%pad0;
      Output[i]=CanShareVisibilityMaterial(material)?1u:0u;
  }
}
'''
    with tempfile.TemporaryDirectory(prefix='visibility-material-rate-') as tmp:
        p=Path(tmp)
        def run(*args):subprocess.run(list(map(str,args)),check=True,cwd=p)
        dxc=os.getenv('DXC','dxc')
        for tag,body in [('before',before),('after',fn)]:
            (p/'check.hlsl').write_text(pre+slot+'\n'+body+entry)
            run(dxc,'-T','cs_6_0','-E','main','-WX','-Ges','-O3','-HV','2021','-spirv','-fspv-target-env=vulkan1.2',
                '-fvk-use-dx-layout','-fvk-bind-register','b0','0','0','0','-fvk-bind-register','t0','0','1','0',
                '-fvk-bind-register','u0','0','3','0','check.hlsl','-Fo',tag+'.spv')
        h=(TOOLS/'test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0]
        (p/'harness.inc').write_text(h)
        run(os.getenv('CXX','c++'),'-std=c++20','-O2','-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),'-I'+str(ROOT/'source'),'-I'+tmp,
            TOOLS/'visibility_material_rate_vulkan.cpp','-l:libvulkan.so.1','-o','run')
        run(p/'run')


if __name__=='__main__':test_visibility_material_rate()
