"""Optional camera-matched weather A/B: actual HLSL on software Vulkan + analytic depth.
Usage: python tools/render_weather_rainshaft_fixture.py output.png (requires Pillow and numpy).
Diagnostic only: no DX12, engine scene, cloud deck or hardware timing.
"""
import os
import subprocess
import sys
import tempfile
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont
import numpy as np
ROOT=Path(__file__).resolve().parents[1]
W,H=640,360

def main(path):
    with tempfile.TemporaryDirectory(prefix='weather-shaft-view-') as temp:
        wd=Path(temp)
        def run(*cmd):
            subprocess.run(list(map(str,cmd)),check=True,cwd=wd)
        run(os.environ.get('DXC','dxc'),'-T','cs_6_0','-E','View','-O3','-WX','-Ges',
            '-spirv','-fspv-target-env=vulkan1.2','-I',ROOT/'shader/hlsl','-fvk-bind-register',
            'u1','0','4','0',ROOT/'tools/weather_rainshaft_view.hlsl','-Fo','view.spv')
        harness=(ROOT/'tools/test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0]
        (wd/'view.cpp').write_text(harness+'''
int main(){
    Harness h; h.Init(); Buffer out; h.Alloc(out,N*16);
    h.Bind(4,out); auto p=h.Compile("view.spv","View"); h.Dispatch({{p,N/64}});
    std::ofstream f("view.bin",std::ios::binary);
    Require(bool(f.write(static_cast<char*>(out.data),N*16)),"diagnostic pixels");
}
'''.replace('N*',str(2*W*H)+'*').replace('N/64',str(2*W*H//64)))
        run(os.getenv('CXX','c++'),'-std=c++17','-O2','-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),
            '-I'+str(ROOT/'source'),'view.cpp','-l:libvulkan.so.1','-o','view')
        run(wd/'view')
        pixels=np.fromfile(wd/'view.bin',dtype=np.float32).reshape(2,H,W,4)[:,:,:,:3]
    assert np.isfinite(pixels).all() and np.max(np.abs(pixels[1]-pixels[0]))>.1
    canvas=Image.new('RGB',(2*W+8,H+70),(23,30,39)); draw=ImageDraw.Draw(canvas)
    try:
        bold=ImageFont.truetype('DejaVuSans-Bold.ttf',18)
        tiny=ImageFont.truetype('DejaVuSans.ttf',14)
    except OSError: bold=tiny=ImageFont.load_default()
    for i,label in enumerate(['01   NO RAIN SHAFTS','02   WORLD-SPACE RAIN SHAFTS']):
        srgb=np.where(pixels[i]<=.0031308,12.92*pixels[i],1.055*np.clip(pixels[i],0,1)**(1/2.4)-.055)
        im=Image.fromarray(np.uint8(np.clip(srgb*255+.5,0,255)))
        x=i*(W+8); canvas.paste(im,(x,37)); draw.text((x+12,7),label,font=bold,fill=(232,238,245))
    draw.text((12,H+45),'Software Vulkan  |  production rain shader over analytic terrain  |  same dry observer and terrain depth in both panels',
              fill=(191,202,212),font=tiny)
    canvas.save(path)
    print(f'{path}: {2*W*H} HDR pixels; {np.sum(np.max(np.abs(pixels[1]-pixels[0]),axis=2)>1e-4)} changed')

if __name__=='__main__': main(sys.argv[1])
