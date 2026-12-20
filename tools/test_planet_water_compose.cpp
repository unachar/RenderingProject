// c++ -std=c++20 -O2 -DNDEBUG -Wall -Wextra -Werror -pedantic
//   tools/test_planet_water_compose.cpp -o /tmp/test_planet_water_compose
#include "../source/rendering/field/planetwatercompose.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <type_traits>

namespace F=UnifiedField;
namespace O=F::PlanetWaterOptics;
namespace C=F::PlanetWaterCompose;
namespace
{
    unsigned checks=0;
    void Check(bool b,int line,const char* expression)
    {
        ++checks;
        if(!b) {std::fprintf(stderr,"planet water compose failure at %d: %s\n",line,expression);std::exit(1);}
    }
#define CHECK(...) Check((__VA_ARGS__),__LINE__,#__VA_ARGS__)
    bool Same(F::Vec3 a,F::Vec3 b) {return a.x==b.x && a.y==b.y && a.z==b.z;}
    bool Same(C::Result a,C::Result b)
    {
        return Same(a.surfaceRadiance,b.surfaceRadiance) && Same(a.sceneRadiance,b.sceneRadiance);
    }
    bool Near(double a,double b,double tolerance=3e-14) {return std::abs(a-b)<=tolerance;}
    bool Near(F::Vec3 a,F::Vec3 b,double tolerance=3e-14)
    {return Near(a.x,b.x,tolerance) && Near(a.y,b.y,tolerance) && Near(a.z,b.z,tolerance);}

    constexpr double N=1.333;
    constexpr double F0=(N-1)*(N-1)/((N+1)*(N+1));
    constexpr double FluxRadianceIn=(1-F0)/(N*N), FluxRadianceOut=(1-F0)*(N*N);

    C::Query Sample()
    {
        C::Query q;
        q.depth={.04,.07,.09};
        q.reflected=C::ReflectedRay{{0,1,0},{{2,4,10}}};
        q.transmitted=C::SubmergedRay{{0,-1,0},{{17,11,5}},{4,{.2,.1,.001}}};
        return q;
    }

    void BeerAndFog()
    {
        static_assert(!std::is_convertible_v<C::ReflectionIncidentRgb,C::UnfoggedReceiverRgb>);
        static_assert(!std::is_convertible_v<C::ExteriorIncidentRgb,C::UnfoggedReceiverRgb>);
        static_assert(!std::is_assignable_v<C::Transmission&,C::ReflectedRay>);
        auto q=Sample();
        C::Result out;
        CHECK(C::Compose(q,out)==C::Status::Composed);
        const F::Vec3 local{F0*2+FluxRadianceIn*17*std::exp(-.8),
                            F0*4+FluxRadianceIn*11*std::exp(-.4),
                            F0*10+FluxRadianceIn*5*std::exp(-.004)};
        CHECK(Near(out.surfaceRadiance,local) && Same(out.sceneRadiance,out.surfaceRadiance));
        q.camera={{.75,.60,.25},{.02,.22,.0}};
        CHECK(C::Compose(q,out)==C::Status::Composed);
        CHECK(Near(out.surfaceRadiance,local));
        CHECK(Near(out.sceneRadiance,{.75+.02*local.x,.60+.22*local.y,.25}));
        q.camera={{0,0,0},{0,0,0}};
        CHECK(C::Compose(q,out)==C::Status::Composed && Same(out.sceneRadiance,{}));
        q.camera={};
        q.depth.opaqueReverseZ=0; // clear depth; the certified water receives the visible ray
        auto& sample=std::get<C::SubmergedRay>(q.transmitted);
        sample.path.lengthMetres=0;
        CHECK(C::Compose(q,out)==C::Status::Composed);
        CHECK(Near(out.sceneRadiance,{F0*2+FluxRadianceIn*17,F0*4+FluxRadianceIn*11,F0*10+FluxRadianceIn*5}));

        // The existing volume integrator multiplies bright raw radiance before
        // rounding attenuation to zero: e^-750 alone underflows in binary64.
        q.reflected->incidentAtInterface.value={};
        sample.receiver.value={1e307,0,0};
        sample.path={750,{1,1,1}};
        CHECK(C::Compose(q,out)==C::Status::Composed);
        const double bright=FluxRadianceIn*((1e307*std::exp(-375.0))*std::exp(-375.0));
        CHECK(bright>0 && out.sceneRadiance.x>0 && std::abs(out.sceneRadiance.x/bright-1)<1e-12);
    }

    void DepthAndSamples()
    {
        auto q=Sample();
        C::Result out{{2,3,4},{9,8,7}};
        const auto preserved=out;
        q.reflected.reset(); // Must not be read if foreground geometry is nearer.
        q.transmitted=std::monostate{};
        q.depth.opaqueReverseZ=.11;
        CHECK(C::Compose(q,out)==C::Status::Occluded && Same(out,preserved));
        q.depth.opaqueReverseZ=.09;
        CHECK(C::Compose(q,out)==C::Status::Occluded && Same(out,preserved));
        q.depth.opaqueReverseZ=.07;
        CHECK(C::Compose(q,out)==C::Status::AmbiguousDepth && Same(out,preserved));
        q.depth.opaqueReverseZ=.08;
        CHECK(C::Compose(q,out)==C::Status::AmbiguousDepth && Same(out,preserved));
        q.depth={.08,.08,.08};
        CHECK(C::Compose(q,out)==C::Status::Occluded && Same(out,preserved));
        for(const auto invalid:{C::Depths{.1,.11,.10},{0,0,.2},{0,.1,1.1},{-1,.1,.2},{0,.1,std::numeric_limits<double>::quiet_NaN()}})
        {
            q.depth=invalid;
            CHECK(C::Compose(q,out)==C::Status::InvalidInput && Same(out,preserved));
        }

        q=Sample();
        q.reflected.reset();
        CHECK(C::Compose(q,out)==C::Status::MissingSample && Same(out,preserved));
        q=Sample(); q.transmitted=std::monostate{};
        CHECK(C::Compose(q,out)==C::Status::MissingSample && Same(out,preserved));
        q=Sample(); q.boundary.incident={.6,-.8,0};
        q.reflected=C::ReflectedRay{{.6,.8,0},{{80,50,33}}};
        const double refractedX=.6/N;
        const F::Vec3 refraction{refractedX,-std::sqrt(1.0-refractedX*refractedX),0};
        auto& sample=std::get<C::SubmergedRay>(q.transmitted);
        sample.lookupDirection=q.boundary.incident; // current camera ray/opaque pixel is NOT the Snell lookup
        CHECK(C::Compose(q,out)==C::Status::MismatchedRay && Same(out,preserved));
        sample.lookupDirection=q.reflected->lookupDirection;
        CHECK(C::Compose(q,out)==C::Status::MismatchedRay && Same(out,preserved));
        sample.lookupDirection=refraction;
        CHECK(C::Compose(q,out)==C::Status::Composed);
        const auto success=out;
        q.reflected->lookupDirection=refraction;
        CHECK(C::Compose(q,out)==C::Status::MismatchedRay && Same(out,success));
        q.reflected=C::ReflectedRay{{.6,.8,0},{{80,50,33}}};
        q.transmitted=C::ExteriorRay{refraction,{{17,11,5}}};
        CHECK(C::Compose(q,out)==C::Status::UnsupportedPath && Same(out,success));
        q=Sample(); q.camera.transmittance.x=1.01;
        CHECK(C::Compose(q,out)==C::Status::InvalidInput && Same(out,success));
        q=Sample(); q.camera.scattered.y=(std::numeric_limits<double>::quiet_NaN)();
        CHECK(C::Compose(q,out)==C::Status::InvalidInput && Same(out,success));
        q=Sample(); std::get<C::SubmergedRay>(q.transmitted).path.absorptionPerMetre.y=-.01;
        CHECK(C::Compose(q,out)==C::Status::InvalidInput && Same(out,success));
    }

    void DenseNormalOracle()
    {
        for(const bool above:{false,true})
            for(unsigned i=0;i<512;++i)
            {
                const double u=double(i)/511;
                const double index=1.15+.4*u;
                const F::Vec3 R{2*u,6,4*(1-u)};
                const F::Vec3 S{2,3*u,5*(1-u)};
                const F::Vec3 sigma{2*u,1-u,.001+.2*u};
                const double metres=20*u;
                C::Query q;
                q.depth={.01,.02,.03};
                q.boundary.indices={1,index};
                q.camera={{.65-.5*u,.05+.6*u,0.2},{1-u,0.5+0.5*u,0.2+0.7*u}};
                if(above)
                {
                    q.reflected=C::ReflectedRay{{0,1,0},{R}};
                    q.transmitted=C::SubmergedRay{{0,-1,0},{S},{metres,sigma}};
                }
                else
                {
                    q.boundary.from=O::Side::Water;
                    q.boundary.incident={0,1,0};
                    q.reflected=C::ReflectedRay{{0,-1,0},{R}};
                    q.transmitted=C::ExteriorRay{{0,1,0},{S}};
                }
                C::Result out;
                CHECK(C::Compose(q,out)==C::Status::Composed);
                const long double n=index;
                const long double R0=(n-1)*(n-1)/((n+1)*(n+1));
                const long double invariantRadiance=above?1.0L/(n*n):n*n;
                const auto expected=[&](double reflected,double receiver,double absorption) {
                    const auto opticalDepth=above?static_cast<long double>(metres)*absorption:0.0L;
                    return double(R0*reflected + invariantRadiance*(1-R0)*receiver*std::exp(-opticalDepth));
                };
                const F::Vec3 surface{expected(R.x,S.x,sigma.x),expected(R.y,S.y,sigma.y),expected(R.z,S.z,sigma.z)};
                CHECK(Near(out.surfaceRadiance,surface,1e-14));
                CHECK(Near(out.sceneRadiance,{q.camera.scattered.x+q.camera.transmittance.x*surface.x,
                                             q.camera.scattered.y+q.camera.transmittance.y*surface.y,
                                             q.camera.scattered.z+q.camera.transmittance.z*surface.z},1e-14));
            }
    }

    void TotalInternalReflectionAndExterior()
    {
        auto q=Sample();
        q.boundary.from=O::Side::Water;
        q.boundary.incident={.9,.1,0};
        q.reflected=C::ReflectedRay{{.9,-.1,0},{{11,5,1}}};
        q.transmitted=std::monostate{}; // TIR; nothing crossed
        q.camera={{.3,.5,.7},{.2,.4,.9}};
        C::Result out;
        CHECK(C::Compose(q,out)==C::Status::Composed);
        CHECK(Same(out.surfaceRadiance,{11,5,1}) && Near(out.sceneRadiance,{2.5,2.5,1.6}));
        const auto preserved=out;
        q.boundary.indices={1,1.25};
        q.boundary.incident={.8,.6,0};
        CHECK(C::Compose(q,out)==C::Status::InterfaceIndeterminate && Same(out,preserved));

        q.boundary.indices={1,N};
        q.boundary.incident={0,1,0};
        q.reflected=C::ReflectedRay{{0,-1,0},{{11,5,1}}};
        q.transmitted=C::ExteriorRay{{0,1,0},{{1,2,4}}};
        q.camera={};
        CHECK(C::Compose(q,out)==C::Status::Composed);
        CHECK(Near(out.sceneRadiance,{11*F0+FluxRadianceOut,5*F0+2*FluxRadianceOut,F0+4*FluxRadianceOut}));
        q.boundary.indices={1,1}; q.reflected.reset();
        CHECK(C::Compose(q,out)==C::Status::Composed);
        CHECK(Same(out.surfaceRadiance,{1,2,4}) && Same(out.sceneRadiance,{1,2,4}));
        q.boundary.indices={1,N};
        q.reflected=C::ReflectedRay{{0,-1,0},{{11,5,1}}};
        q.transmitted=C::SubmergedRay{{0,1,0},{{1,2,4}},{0,{0,0,0}}};
        CHECK(C::Compose(q,out)==C::Status::UnsupportedPath && Same(out.sceneRadiance,{1,2,4}));
        q.transmitted=C::ExteriorRay{{0,1,0},{{(std::numeric_limits<double>::max)(),2,4}}};
        CHECK(C::Compose(q,out)==C::Status::NonRepresentable && Same(out.sceneRadiance,{1,2,4}));
    }
}

int main()
{
    BeerAndFog();
    DepthAndSamples();
    TotalInternalReflectionAndExterior();
    DenseNormalOracle();
    std::printf("planet water compose: %u depth, path, interface and foreground-media checks passed\n",checks);
}
