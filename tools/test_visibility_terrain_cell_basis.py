"""Software Vulkan differential for the visibility GBuffer's terrain cell transforms."""
from pathlib import Path
import os
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
TOOLS, INC = ROOT/'tools', ROOT/'shader/hlsl'


def test_visibility_terrain_cell_basis():
    dxc = os.getenv('DXC','dxc')
    shader = (INC/'DeferredPS.hlsl').read_text()
    terrain = (INC/'DisplacementHeight.hlsli').read_text()
    cells = shader[shader.index('struct ChunkSurfaceCells'):shader.index('#if !defined(SHADER_VISIBILITY_RESOLVE)\nint2 ChunkCellMin(')]
    visible = shader[shader.index('const float weight = chunkCells.Weights[c];'):]
    setup = visible[visible.index('// セルの UV'):visible.index('                const SurfaceMaterialSample cellSample')]
    assert cells.count('DisplacementCellBasis(') == 0 and setup.count('DisplacementCellBasis(') == 1, 'eager cell bases'
    assert '[branch] if (weight > 0.0f)' in visible[:visible.index(setup)]
    assert 'assetMaterial, cellUv, UseTexture' in visible
    # Use the production transforms, masks, and explicit derivatives for the comparisons.
    funcs = terrain[terrain.index('static const float kDisplacementHexScale'):terrain.index('\n}',terrain.index('uint DisplacementHexHash'))+2]
    funcs += '\n'+terrain[terrain.index('struct DisplacementHexState'):terrain.index('float2 DisplacementCellSampleUv')]
    prefix = '''
struct GPUInstanceData { uint Flags; float2 offset; };
#define GPU_INSTANCE_CHUNK_PLANE 1u
float2 GpuInstanceChunkUvOffset(GPUInstanceData i) {return i.offset;}
cbuffer Params : register(b0) { uint test, n, reserved0, reserved1; };
RWStructuredBuffer<float4> output : register(u0);
RWStructuredBuffer<uint4> cost : register(u1);
static uint evaluations;
'''
    main = '''
[numthreads(64,1,1)] void main(uint id : SV_DispatchThreadID) {
    if(id>=n) return;
    uint2 xy=uint2(id%257,id/257);
    uint h=id*2654435761u+test*997u;
    GPUInstanceData inst;
    inst.Flags=test==0 || (test==1 && (h&1)) ? 0 : 1;
    inst.offset=float2(int(test%5)-2,int(test%7)-3)*float(test%4==3?4096:1);
    float coordScale=test%3==0?.000067:(test%3==1?.017:14.71);
    float2 uv=(float2(xy)-float2(116.5,67.25))*coordScale;
    if(test==2 || test==3)uv=float2(int(h%2307)-1153,int((h>>8)%331)-165)*.25f;
    float2 tileUvDx=float2(.001+float(h&3)*.03,-.08);
    float2 tileUvDy=float2(-.00029,.06+float(h>>24)*.0003);
    float2 VisibilityUvDx=tileUvDx,VisibilityUvDy=tileUvDy;
    evaluations=0;
    ChunkSurfaceCells chunkCells=EvaluateChunkSurfaceCells(inst,uv);
    float2 origins[3],us[3],vs[3];
    float4 data[6]; [unroll] for(uint j=0;j<6;++j)data[j]=0;
    uint mask=0,dominant=0;
    if(chunkCells.Enabled) {
        SETUP_EAGER
        [loop] for(uint c=0;c<3;++c){
            const float weight=chunkCells.Weights[c];
            [branch] if(weight>0.0f) {
                SETUP_ACTIVE
                // Exact arguments delivered to each material sample, its blend and selected payload.
                data[2*c]=float4(cellUv,VisibilityUvDx);
                data[2*c+1]=float4(VisibilityUvDy,weight,c==chunkCells.Dominant?1:0);
                mask|=1u<<c;dominant=chunkCells.Dominant;
            }
        }
    }
    [unroll] for(uint k=0;k<6;++k)output[id*6+k]=data[k];
    cost[id]=uint4(evaluations,countbits(mask),inst.Flags,dominant);
}
'''
    before = main.replace('SETUP_EAGER','[unroll] for(uint k=0;k<3;++k) DisplacementCellBasis(chunkCells.WorldUv,chunkCells.Cell[k],origins[k],us[k],vs[k]);').replace('SETUP_ACTIVE','float2 cellUv=origins[c]; VisibilityUvDx=us[c]*tileUvDx.x+vs[c]*tileUvDx.y; VisibilityUvDy=us[c]*tileUvDy.x+vs[c]*tileUvDy.y;')
    after = main.replace('SETUP_EAGER','').replace('SETUP_ACTIVE',setup)
    # Count only actual cell-basis work, not the common world -> triangle transform.
    marker = '    const float2 cellCenter ='
    assert funcs.count(marker)==1
    funcs=funcs.replace(marker,'    ++evaluations;\n'+marker)
    with tempfile.TemporaryDirectory(prefix='visibility-cell-basis-') as tmp:
        p=Path(tmp)
        def run(*args): subprocess.run(list(map(str,args)),cwd=p,check=True)
        for aa in [0,1]:
            for bindless in [0,1]:
                run(dxc,'-T','cs_6_6','-E','main','-WX','-Ges','-O3','-HV','2021',f'-DGEOMETRIC_SPECULAR_AA={aa}',
                    f'-DRP_BINDLESS={bindless}','-DRP_TEXTURE_HEAP_BASE=0',INC/'GPUDrivenVisibilityResolveCS.hlsl','-Fo','production.dxil')
        for name,entry in [('old',before),('new',after)]:
            for bench in ([False,True] if 'TERRAIN_BASIS_BENCH' in os.environ else [False]):
                body=prefix+funcs+cells+entry
                if bench:
                    body=body.replace('++evaluations;', '').replace('cost[id]=uint4(evaluations,countbits(mask),inst.Flags,dominant);', '')
                (p/'probe.hlsl').write_text(body)
                run(dxc,'-T','cs_6_0','-E','main','-O3','-WX','-Ges','-HV','2021','-spirv',
                    '-fspv-target-env=vulkan1.2','-fvk-use-dx-layout','-fvk-bind-register','b0','0','0','0',
                    '-fvk-bind-register','u0','0','3','0','-fvk-bind-register','u1','0','4','0',
                    'probe.hlsl','-Fo',name+('-bench' if bench else '')+'.spv')
        h=(TOOLS/'test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0]
        (p/'harness.inc').write_text(h)
        run(os.getenv('CXX','c++'),'-std=c++17','-O2','-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),
            '-I'+str(ROOT/'source'),'-I'+tmp,TOOLS/'visibility_terrain_cell_basis_vulkan.cpp',
            '-l:libvulkan.so.1','-o','run')
        run(p/'run')


if __name__ == '__main__':
    test_visibility_terrain_cell_basis()
