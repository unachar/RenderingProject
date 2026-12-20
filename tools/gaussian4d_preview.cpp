// Fixed-camera CPU reference, not an engine screenshot. This uses the same 4D
// evaluator and depth-limited Beer-Lambert integrator as the field library.
// Build: c++ -std=c++20 -O2 -I source tools/gaussian4d_preview.cpp -o preview
// Run: ./preview EXISTING_OUTPUT_DIRECTORY   (33 PPM frames and CSV on stdout)
#include "../source/rendering/field/gaussian4doptics.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <vector>

namespace {
using V = UnifiedField::Vec3;
namespace G = UnifiedField::Gaussian4D;
namespace O = UnifiedField::Gaussian4DOptics;
constexpr int width = 384, height = 216, last = 32;
constexpr V eye{0, 2.05, -7.2};
constexpr V dust{.78, .46, .22}; // constant source radiance; overlapping tau values can be summed exactly
V add(V a,V b){return {a.x+b.x,a.y+b.y,a.z+b.z};}
V mul(V a,double s){return {a.x*s,a.y*s,a.z*s};}
V sub(V a,V b){return add(a,mul(b,-1));}
double dot(V a,V b){return a.x*b.x+a.y*b.y+a.z*b.z;}
V unit(V a){return mul(a,1/std::sqrt(dot(a,a)));}
V mix(V a,V b,double t){return add(mul(a,1-t),mul(b,t));}
struct Pixel { V ray, background; double depth; };
struct Rock { V c,s; };
Pixel scene(int x,int y){
    const V f=unit({0,-.11,1}), up={0,f.z,-f.y};
    const double px=(2.*(x+.5)-width)/height, py=1.-2.*(y+.5)/height;
    const V d=unit(add(f,add({.36*px,0,0},mul(up,.36*py))));
    const double horizon=std::clamp((d.y+.085)*2.3,0.,1.);
    Pixel p{d,mix({.14,.23,.28},{.025,.056,.125},horizon),30.};
    // Stationary distant ridges, ground and rocks act as opaque depth references.
    for(int k=2;k>=0;--k){
        const double dist=(10.+k*4.-eye.z)/d.z, sx=eye.x+d.x*dist;
        const double ridge=.75+.34*k+.23*std::sin(sx*.79+.4*k)
            +.17*std::cos(sx*1.41-2*k)+.07*std::cos(sx*2.9+.3*k);
        if(dist<p.depth && eye.y+d.y*dist<ridge){
            p.depth=dist; p.background=mix({.067,.10,.117},{.141,.208,.23},k*.42);
        }
    }
    if(d.y<0){const double t=-eye.y/d.y;
        if(t<p.depth){const V h=add(eye,mul(d,t));
            const double strata=.5+.5*std::sin(h.x*2.7+h.z*.9+.35*std::sin(1.21*h.z));
            p.depth=t;p.background=mix({.053,.048,.041},{.111,.095,.069},.18+.34*strata);
            p.background=mix(p.background,{.11,.14,.148},std::clamp((t-7.)/20.,0.,.65));
        }
    }
    constexpr std::array<Rock,3> rocks{{{{.30,.29,-1.52},{.49,.58,.38}},
        {{-2.47,.12,.88},{.38,.24,.32}},{{1.98,.09,.26},{.29,.16,.24}}}};
    for(const auto& r:rocks){
        V o=sub(eye,r.c); const V a={d.x/r.s.x,d.y/r.s.y,d.z/r.s.z};
        o={o.x/r.s.x,o.y/r.s.y,o.z/r.s.z};
        const double aa=dot(a,a), b=dot(o,a), disc=b*b-aa*(dot(o,o)-1.);
        if(disc<=0)continue;
        const double t=(-b-std::sqrt(disc))/aa;
        if(t<=0 || t>=p.depth)continue;
        const V h=sub(add(eye,mul(d,t)),r.c);
        const V n=unit({h.x/(r.s.x*r.s.x),h.y/(r.s.y*r.s.y),h.z/(r.s.z*r.s.z)});
        const double light=std::max(0.,dot(n,unit({-.65,.65,-.39})));
        p.depth=t;p.background=mix({.018,.027,.034},{.124,.128,.109},light);
    }
    return p;
}
std::vector<G::Primitive> plume(){
    // Deterministic source moments in metres/seconds. Time drives the conditional
    // centre and lobe opacity, not the camera, lighting, geometry or sample count.
    std::vector<G::Primitive> a;
    for(int i=0;i<13;++i){
        const double k=i, tm=1.6+.085*k, phi=2.4*k, s=.116+.024*(i%5);
        a.push_back({{-1.31+.215*k+.18*std::cos(phi),.58+.040*k+.24*std::sin(k*.72)+.17*std::sin(phi),.13+.35*std::cos(phi*.7)},
            {1.34+.045*k,.08+.018*k,.07*std::sin(phi)}, {s*(1.75+.19*(i%4)),s,s*1.29},
            dust,tm,.36+.048*(i%5),1.37+.25*(i%4)});
    }
    return a;
}
unsigned char srgb(double c){c=std::clamp(c,0.,1.);return static_cast<unsigned char>(std::lround(255.*(c<=.0031308?12.92*c:1.055*std::pow(c,1./2.4)-.055)));}
}
int main(int argc,char** argv){
    if(argc!=2 || !std::filesystem::is_directory(argv[1])){std::cerr<<"usage: preview EXISTING_OUTPUT_DIRECTORY\n";return 2;}
    std::vector<Pixel> pixels; pixels.reserve(width*height);
    for(int y=0;y<height;++y)for(int x=0;x<width;++x)pixels.push_back(scene(x,y));
    const auto primitives=plume();
    std::cout<<"frame,time_seconds,visible_opacity_sum,opacity_centroid_x_px\n";
    for(int i=0;i<=last;++i){
        const double t=i*5.0/last-.4;
        std::vector<G::Slice> slices;
        for(const auto& p:primitives){G::Slice s{};if(!G::Evaluate(p,t,s))return 3;if(s.extinction>0.)slices.push_back(s);}
        std::ostringstream name;name<<"frame-"<<std::setfill('0')<<std::setw(2)<<i<<".ppm";
        std::ofstream out(std::filesystem::path(argv[1])/name.str(),std::ios::binary);
        if(!out)return 4;
        out<<"P6\n"<<width<<" "<<height<<"\n255\n";
        double area=0.,moment=0.;
        for(std::size_t k=0;k<pixels.size();++k){const Pixel& p=pixels[k];double tau=0.;
            for(const auto& s:slices){O::Result r{};if(!O::Integrate(s,eye,p.ray,0.,p.depth,r))return 5;tau+=r.tau;}
            const double opacity=-std::expm1(-tau);
            const V col=mix(p.background,primitives.front().color,opacity);
            const unsigned char rgb[]{srgb(col.x),srgb(col.y),srgb(col.z)};
            out.write(reinterpret_cast<const char*>(rgb),3);
            area+=opacity;moment+=opacity*(static_cast<double>(k%width)+.5);
        }
        out.close();if(!out)return 6;
        std::cout<<i<<','<<t<<','<<area<<',';if(area>0)std::cout<<moment/area;std::cout<<'\n';
    }
}
