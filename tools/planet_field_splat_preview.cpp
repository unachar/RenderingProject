// Portable reference view of the actual planet field and extracted surfels.
// Build: c++ -std=c++20 -O2 -Wall -Wextra -Werror -pedantic tools/planet_field_splat_preview.cpp -o preview
// Run: ./preview planet.ppm [surfels.ply]
// Two orthographic views of the SAME extraction/camera. Left: reduced support
// to expose the samples. Right: truncated, tangent-plane Gaussian footprints.
// No mesh/hull filling, atmosphere, trained data, hardware or engine screenshot.
#include "../source/rendering/field/planetfieldsplat.h"
#include "../source/rendering/field/planetpreviewgeometry.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <vector>

namespace F = UnifiedField;
namespace S = UnifiedField::PlanetFieldSplat;
namespace G = UnifiedField::PlanetPreviewGeometry;
using V = F::Vec3;
using Color = std::array<double, 3>;
using Rgb = std::array<unsigned char, 3>;

namespace {
constexpr int side = 456;
constexpr double displayRadius = 199;
constexpr double earth = G::EarthSurfaceWindow.radius;
constexpr unsigned cells = 16, bricks = 4;
constexpr double cellSize = 2.04 * earth / (bricks * cells);

double dot(V a, V b) { return a.x*b.x + a.y*b.y + a.z*b.z; }
V unit(V a) { const double l=std::hypot(a.x,a.y,a.z); return {a.x/l,a.y/l,a.z/l}; }
V cross(V a, V b) { return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x}; }

Color lerp(Color a, Color b, double t) {
    t = std::clamp(t,0.,1.);
    for(int i=0;i<3;++i) a[i]+=(b[i]-a[i])*t;
    return a;
}

// Preview palette, not an ocean or climate pass. Signed elevation is mapped at
// the actual direction, not estimated from the radius of a coarse surfel.
Color terrainColor(double h) {
    if(h<0) return lerp({.025,.087,.185},{.095,.46,.52},1.+h/950.);
    if(h<110) return lerp({.62,.61,.36},{.24,.48,.30},h/110.);
    if(h<800) return lerp({.24,.48,.30},{.16,.31,.22},(h-110.)/690.);
    if(h<2200) return lerp({.16,.31,.22},{.60,.51,.37},(h-800.)/1400.);
    return lerp({.60,.51,.37},{.90,.94,.95},(h-2200.)/1450.);
}
Rgb pack(Color c) {
    Rgb a{};
    for(int i=0;i<3;++i) a[i]=static_cast<unsigned char>(std::round(std::clamp(c[i],0.,1.)*255.));
    return a;
}
F::PlanetField::Elevation elevation(V p, std::uint32_t seed) {
    const double h=PlanetRelief::EarthLike(p,seed);
    return {h,static_cast<std::uint32_t>(h<0?1:h<110?2:h<800?3:h<2200?4:5)};
}
struct Dot { S::Splat p; Color tint; };
bool generate(std::vector<Dot>& all) {
    const double width=cellSize*cells, lower=-.5*width*bricks;
    const auto sample=[](V p){return G::EarthSurfaceWindow.SampleAt(p,elevation);};
    std::vector<S::Splat> result;
    for(unsigned z=0;z<bricks;++z) for(unsigned y=0;y<bricks;++y) for(unsigned x=0;x<bricks;++x) {
        S::Options q{};
        q.origin={lower+x*width,lower+y*width,lower+z*width};
        q.cellSize=cellSize; q.cells=cells; q.maxSplats=cells*cells*cells;
        if(S::Build(q,sample,result)!=S::Status::Ok) return false;
        for(const auto& p:result) {
            const auto e=elevation(unit(p.center),G::EarthSurfaceWindow.seed);
            all.push_back({p,terrainColor(e.height)});
        }
    }
    return !all.empty();
}
bool ply(const char* path, const std::vector<Dot>& all) {
    std::ofstream f(path);
    f<<"ply\nformat ascii 1.0\ncomment planet-local metres\nelement vertex "<<all.size()
     <<"\nproperty double x\nproperty double y\nproperty double z\nproperty float nx\nproperty float ny\nproperty float nz\n"
       "property float radius\nproperty uint material\nproperty uchar red\nproperty uchar green\nproperty uchar blue\nend_header\n";
    f<<std::setprecision(17);
    for(const auto& d:all) {
        const auto& p=d.p; const auto c=pack(d.tint);
        f<<p.center.x<<' '<<p.center.y<<' '<<p.center.z<<' '<<p.normal.x<<' '<<p.normal.y<<' '<<p.normal.z
         <<' '<<p.radius<<' '<<p.material<<' '<<int(c[0])<<' '<<int(c[1])<<' '<<int(c[2])<<'\n';
    }
    f.close(); return !f.fail();
}
struct Pixel { double front=-std::numeric_limits<double>::infinity(), sum=0; V frontNormal{}; Color color{}; };
struct View { std::vector<Rgb> pixels; unsigned hit=0, inner=0, innerMissing=0; };
View render(const std::vector<Dot>& all,double footprint) {
    const V eye=unit({.31,.17,-1}),right=unit(cross({0,1,0},eye)),up=cross(eye,right);
    const V sun=unit({.82,.73,-.18}); const double px=displayRadius/earth;
    std::vector<Pixel> buf(side*side);
    // First pass selects the nearest tangent surface. Second averages only
    // neighbours within the local depth tolerance; disjoint layers are not
    // guaranteed to separate when closer than that tolerance.
    for(int pass=0;pass<2;++pass) for(const auto& s:all) {
        const V n=s.p.normal;
        const double facing=dot(n,eye); if(facing<1.e-5) continue;
        const double cx=side*.5+px*dot(right,s.p.center),cy=side*.5-px*dot(up,s.p.center);
        const double cz=dot(eye,s.p.center);
        const double rad=s.p.radius*footprint,r=rad*px;
        const int x0=std::max(0,int(std::floor(cx-r))),x1=std::min(side-1,int(std::ceil(cx+r)));
        const int y0=std::max(0,int(std::floor(cy-r))),y1=std::min(side-1,int(std::ceil(cy+r)));
        const double nx=dot(n,right),ny=dot(n,up);
        const double light=.35+.70*std::max(0.,dot(n,sun));
        for(int y=y0;y<=y1;++y) for(int x=x0;x<=x1;++x) {
            const double dx=(x+.5-cx)/px,dy=(cy-y-.5)/px;
            const double dz=-(nx*dx+ny*dy)/facing;
            const double q=(dx*dx+dy*dy+dz*dz)/(rad*rad);
            if(q>1.) continue;
            auto& p=buf[y*side+x]; const double z=cz+dz;
            if(pass==0) {
                if(z>p.front) {p.front=z;p.frontNormal=n;}
                continue;
            }
            const double dzFront=p.front-z;
            // Do not blend opposite-facing sheets or a crease sharper than 60 degrees.
            if(dzFront>.15*cellSize || dot(n,p.frontNormal)<.5) continue;
            const double w=std::exp(-3*q-8.*dzFront/cellSize);
            p.sum+=w; for(int i=0;i<3;++i) p.color[i]+=w*light*s.tint[i];
        }
    }
    View v; v.pixels.resize(buf.size());
    for(int y=0;y<side;++y) for(int x=0;x<side;++x) {
        const auto& p=buf[y*side+x]; const bool hit=p.sum>0;
        const double r=std::hypot(x+.5-side*.5,y+.5-side*.5)/displayRadius;
        if(r<.94) {++v.inner;v.innerMissing+=!hit;}
        Color c={.035,.055,.09};
        if(hit) {++v.hit;for(int i=0;i<3;++i)c[i]=p.color[i]/p.sum;}
        v.pixels[y*side+x]=pack(c);
    }
    return v;
}
}
int main(int argc,char** argv) {
    if(argc<2||argc>3) {std::cerr<<"Usage: planet_field_splat_preview planet.ppm [surfels.ply]\n";return 2;}
    std::vector<Dot> all;
    if(!generate(all)) {std::cerr<<"planet field generation failed\n";return 1;}
    if(argc==3&&!ply(argv[2],all)) {std::cerr<<"PLY write failed\n";return 1;}
    const auto dots=render(all,.30),surface=render(all,1.0);
    if(!dots.hit||surface.hit<=dots.hit) {std::cerr<<"insufficient view coverage\n";return 1;}
    std::ofstream f(argv[1],std::ios::binary);
    f<<"P6\n"<<side*2<<" "<<side<<"\n255\n";
    for(int y=0;y<side;++y) for(const auto* view:{&dots,&surface})
        f.write(reinterpret_cast<const char*>(&view->pixels[y*side]),side*3);
    f.close(); if(f.fail()) {std::cerr<<"PPM write failed\n";return 1;}
    std::cout<<"surfels="<<all.size()<<" reduced-support pixels="<<dots.hit<<" surface pixels="<<surface.hit
             <<" interior pixels with no splat="<<surface.innerMissing<<"/"<<surface.inner
             <<" (r < 94% of sea-level radius); CPU reference only\n";
}
