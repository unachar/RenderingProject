#include "rendering/weatherflashsurface.h"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <limits>
using namespace WeatherFlashSurface;
int main()
{
    Science::WeatherLightning::StrikeGpu s{};
    Point p{};
    assert(!Build(s,0,0,0,1,p));
    s.Signal={1,1,0,1};
    s.Start[0]={-150,650,400,0}; s.End[8]={-180,50,410,1};
    s.Start[3]={-164,465,408,.3f}; s.End[3]={-148,405,422,.44f};
    assert(Build(s,200,-100,50,1,p));
    assert(p.x==44 && p.y==335 && p.z==465 && p.range>600 && p.power>1);
    auto a=p;
    // Move only the camera: the native light must remain at the same world position.
    for(auto &v:s.Start){ v.x-=250; v.y+=50; v.z-=500; }
    for(auto &v:s.End){ v.x-=250; v.y+=50; v.z-=500; }
    assert(Build(s,450,-150,550,1,p));
    assert(a.x==p.x && a.y==p.y && a.z==p.z && p.range==a.range);
    assert(Build(s,45,-15,55,10,p));
    assert(std::abs(p.x-a.x/10)<1e-5 && std::abs(p.y-a.y/10)<1e-5 &&
           std::abs(p.z-a.z/10)<1e-5 && std::abs(p.range*10-a.range)<1.e-3 && p.power==a.power);
    s.Signal.y=.15f; assert(Build(s,0,0,0,1,p) && p.power < a.power);
    s.Signal.y=s.Signal.z=0; assert(!Build(s,0,0,0,1,p));
    s.Signal.y=1; s.Signal.x=.3f; assert(!Build(s,0,0,0,1,p));
    s.Signal.x=1; assert(!Build(s,0,0,0,0,p)); assert(!Build(s,NAN,0,0,1,p));
    s.End[3].x=INFINITY; assert(!Build(s,0,0,0,1,p));
    std::puts("Weather flash position, frame envelope, SI conversion and invalid input checks passed");
}
