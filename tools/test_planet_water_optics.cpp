// c++ -std=c++20 -O2 -DNDEBUG -Wall -Wextra -Werror -pedantic
//   tools/test_planet_water_optics.cpp -o /tmp/test_planet_water_optics
#include "../source/rendering/field/planetwateroptics.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace F=UnifiedField;
namespace W=F::PlanetWaterOptics;
namespace
{
    unsigned checks=0;
    double largestPowerError=0.0, largestDirectionError=0.0;
    void Check(bool result,int line,const char* condition)
    {
        ++checks;
        if(!result) {std::fprintf(stderr,"planet water optics failure at %d: %s\n",line,condition);std::exit(1);}
    }
#define CHECK(...) Check((__VA_ARGS__),__LINE__,#__VA_ARGS__)
    bool Near(double a,double b,double tolerance=5e-15) {return std::abs(a-b)<=tolerance;}
    bool Same(F::Vec3 a,F::Vec3 b) {return a.x==b.x && a.y==b.y && a.z==b.z;}
    double Norm(F::Vec3 v) {return std::hypot(v.x,v.y,v.z);}
    bool Same(W::InterfaceResult a,W::InterfaceResult b)
    {
        return a.event==b.event && a.reflectance==b.reflectance && a.transmittance==b.transmittance &&
            Same(a.reflected,b.reflected) && Same(a.refracted,b.refracted);
    }
    F::Vec3 Reverse(F::Vec3 v) {return {-v.x,-v.y,-v.z};}
    double Distance(F::Vec3 a,F::Vec3 b) {return Norm({a.x-b.x,a.y-b.y,a.z-b.z});}

    struct Oracle
    {
        bool tir=false;
        long double power=0;
        F::Vec3 reflected{}, transmitted{};
    };

    Oracle AngleReference(F::Vec3 incident,W::Side side,double air,double water)
    {
        const long double x=incident.x,y=incident.y,z=incident.z;
        const long double len=std::sqrt(x*x+y*y+z*z);
        const long double theta=std::atan2(std::hypot(x,z),std::abs(y));
        const long double etaIn=side==W::Side::Air?air:water;
        const long double etaOut=side==W::Side::Air?water:air;
        const long double sinOut=etaIn/etaOut*std::sin(theta);
        const F::Vec3 mirror{double(x/len),double(-y/len),double(z/len)};
        if(sinOut>1) return {true,1.0L,mirror,{}};
        const long double phi=std::asin(sinOut);
        const long double ct=std::cos(phi);
        // Angle-based oracle uses amplitude from trigonometric forms (not the
        // reference's unit-vector cross products or energy transfer formula).
        long double reflected=0;
        if(theta==0)
        {
            const auto r=(etaIn-etaOut)/(etaIn+etaOut);
            reflected=r*r;
        }
        else
        {
            const auto rs=std::sin(theta-phi)/std::sin(theta+phi);
            const auto rp=std::sin(theta-phi)*std::cos(theta+phi)/
                          (std::cos(theta-phi)*std::sin(theta+phi));
            reflected=0.5L*(rs*rs+rp*rp);
        }
        const double k=static_cast<double>(etaIn/(etaOut*len));
        const double sideSign=side==W::Side::Air?-1.0:1.0;
        return {false,reflected,mirror,{k*incident.x,sideSign*double(ct),k*incident.z}};
    }

    void Directions()
    {
        W::InterfaceQuery q;
        q.incident={0,-3,0};
        q.airwardNormal={0,2,0};
        W::InterfaceResult out;
        CHECK(W::EvaluateInterface(q,out)==W::Status::Ok);
        const double normalR=std::pow((1.333-1.0)/(1.333+1.0),2);
        CHECK(Near(out.reflectance,normalR) && Near(out.transmittance,1-normalR));
        CHECK(out.event==W::Event::Refraction && Same(out.refracted,{0,-1,0}) && Same(out.reflected,{0,1,0}));
        q.incident={0,4,0}; q.from=W::Side::Water;
        CHECK(W::EvaluateInterface(q,out)==W::Status::Ok);
        CHECK(Near(out.reflectance,normalR) && Same(out.refracted,{0,1,0}) && Same(out.reflected,{0,-1,0}));

        // At a fixed point normal, reverse a ray to test reciprocity.
        q.from=W::Side::Air; q.incident={1,-1,0.4};
        CHECK(W::EvaluateInterface(q,out)==W::Status::Ok);
        const auto fromAir=out;
        q.from=W::Side::Water; q.incident=Reverse(out.refracted);
        CHECK(W::EvaluateInterface(q,out)==W::Status::Ok);
        CHECK(Near(out.reflectance,fromAir.reflectance) && Near(out.transmittance,fromAir.transmittance));
        CHECK(Distance(out.refracted,{-1.0/std::sqrt(2.16),1.0/std::sqrt(2.16),-0.4/std::sqrt(2.16)})<3e-15);

        q.incident={0.99,0.1,0};
        CHECK(W::EvaluateInterface(q,out)==W::Status::Ok && out.event==W::Event::TotalInternalReflection);
        CHECK(out.reflectance==1 && out.transmittance==0 && Same(out.refracted,{}));
        CHECK(out.reflected.y<0 && Near(Norm(out.reflected),1));
        q.from=W::Side::Air; q.incident={1,0,0};
        CHECK(W::EvaluateInterface(q,out)==W::Status::Ok && out.event==W::Event::GrazingReflection);
        CHECK(out.reflectance==1 && out.transmittance==0 && Same(out.refracted,{}));

        q.incident={1,-1e-18,0};
        CHECK(W::EvaluateInterface(q,out)==W::Status::Ok && out.event==W::Event::Refraction);
        CHECK(out.reflectance==1 && out.transmittance>0 && out.transmittance<1e-16);
        const auto nearGrazing=out;
        q.incident={1,1e-18,0}; // wrong side by less than the normalized dot guard
        CHECK(W::EvaluateInterface(q,out)==W::Status::OrientationIndeterminate && Same(out,nearGrazing));
        q.incident={1,0,0};

        q.indices={1.1,1.1};
        CHECK(W::EvaluateInterface(q,out)==W::Status::Ok && out.event==W::Event::IndexMatched);
        CHECK(out.reflectance==0 && out.transmittance==1 && Same(out.refracted,{1,0,0}));
        q.airwardNormal={0,0,1}; q.incident={1,0,0};
        CHECK(W::EvaluateInterface(q,out)==W::Status::Ok && Same(out.refracted,{1,0,0}));

        q={};
        q.indices={1,1.25};
        q.from=W::Side::Water; q.incident={0.8,0.6,0};
        const auto unchanged=out;
        CHECK(W::EvaluateInterface(q,out)==W::Status::CriticalIndeterminate && Same(out,unchanged));
        q.incident={0.8-1e-9,0.6,0};
        CHECK(W::EvaluateInterface(q,out)==W::Status::Ok && out.event==W::Event::Refraction);
        CHECK(out.transmittance>0 && out.refracted.y>0 && Near(out.reflectance+out.transmittance,1,2e-14));
        q.incident={0.8+1e-9,0.6,0};
        CHECK(W::EvaluateInterface(q,out)==W::Status::Ok && out.event==W::Event::TotalInternalReflection);
    }

    void DenseOracle()
    {
        for(const auto side:{W::Side::Air,W::Side::Water})
            for(const auto water:{1.25,1.333,1.47,1.6})
                for(unsigned i=1;i<=2500;++i)
                {
                    const double theta=(1.5707963267948966*double(i)-0.31)/2501.0;
                    const double sin=std::sin(theta), cos=std::cos(theta);
                    const double sideSign=side==W::Side::Air?-1.0:1.0;
                    const F::Vec3 I{sin*.6,sideSign*cos,sin*.8};
                    W::InterfaceQuery query{I,{0,1,0},side,{1.0,water}};
                    W::InterfaceResult hit;
                    const auto truth=AngleReference(I,side,query.indices.air,query.indices.water);
                    CHECK(W::EvaluateInterface(query,hit)==W::Status::Ok);
                    CHECK((hit.event==W::Event::TotalInternalReflection)==truth.tir);
                    CHECK(hit.reflectance>=0 && hit.reflectance<=1 &&
                          hit.transmittance>=0 && hit.transmittance<=1 &&
                          Near(hit.reflectance+hit.transmittance,1));
                    CHECK(Distance(truth.reflected,hit.reflected)<2e-15 && Near(Norm(hit.reflected),1));
                    if(!truth.tir)
                    {
                        const double power=std::abs(hit.reflectance-static_cast<double>(truth.power));
                        const double direction=Distance(truth.transmitted,hit.refracted);
                        largestPowerError=(std::max)(largestPowerError,power);
                        largestDirectionError=(std::max)(largestDirectionError,direction);
                        CHECK(power<5e-12 && direction<5e-13 && Near(Norm(hit.refracted),1));
                        CHECK((side==W::Side::Air && hit.refracted.y<0) ||
                              (side==W::Side::Water && hit.refracted.y>0));
                    }
                    else CHECK(hit.transmittance==0 && Same(hit.refracted,{}));
                }
    }

    void WaterPath()
    {
        W::WaterPath q{3.0,{0.4,0.12,0.0}};
        F::Vec3 T{};
        CHECK(W::EvaluateWaterPath(q,T)==W::Status::Ok);
        CHECK(Near(T.x,std::exp(-1.2)) && Near(T.y,std::exp(-0.36)) && T.z==1);
        q.lengthMetres=5;
        F::Vec3 T5;
        CHECK(W::EvaluateWaterPath(q,T5)==W::Status::Ok);
        q.lengthMetres=8;
        F::Vec3 T8;
        CHECK(W::EvaluateWaterPath(q,T8)==W::Status::Ok);
        CHECK(Near(T8.x,T.x*T5.x) && Near(T8.y,T.y*T5.y) && T8.z==1);
        q.lengthMetres=0;
        CHECK(W::EvaluateWaterPath(q,T)==W::Status::Ok && Same(T,{1,1,1}));
        q={1e300,{1e300,0,1e-300}};
        CHECK(W::EvaluateWaterPath(q,T)==W::Status::Ok && T.x==0 && T.y==1 && Near(T.z,std::exp(-1)));
        q={1e300,{0,0,0}};
        CHECK(W::EvaluateWaterPath(q,T)==W::Status::Ok && Same(T,{1,1,1}));
        q={1.0,{740,1e-18,0}};
        CHECK(W::EvaluateWaterPath(q,T)==W::Status::Ok && T.x==std::exp(-740.0) && T.x>0.0 && T.y==1 && T.z==1);
        const auto unchanged=T;
        q.absorptionPerMetre.z=-0.1;
        CHECK(W::EvaluateWaterPath(q,T)==W::Status::InvalidInput && Same(T,unchanged));
        q.absorptionPerMetre.z=(std::numeric_limits<double>::infinity)();
        q.lengthMetres=0;
        CHECK(W::EvaluateWaterPath(q,T)==W::Status::InvalidInput && Same(T,unchanged));
        q.absorptionPerMetre.z=0;
        q.lengthMetres=(std::numeric_limits<double>::quiet_NaN)();
        CHECK(W::EvaluateWaterPath(q,T)==W::Status::InvalidInput && Same(T,unchanged));
        q.lengthMetres=-1.0;
        CHECK(W::EvaluateWaterPath(q,T)==W::Status::InvalidInput && Same(T,unchanged));
    }

    void InvalidAndMetric()
    {
        W::InterfaceQuery q{};
        W::InterfaceResult out;
        CHECK(W::EvaluateInterface(q,out)==W::Status::Ok);
        const auto unchanged=out;
        const auto nan=(std::numeric_limits<double>::quiet_NaN)();
        const auto inf=(std::numeric_limits<double>::infinity)();
        for(auto bad:{W::InterfaceQuery{{},{0,1,0}},
                      W::InterfaceQuery{{0,-1,0},{}},
                      W::InterfaceQuery{{0,1,0},{0,1,0}},
                      W::InterfaceQuery{{nan,-1,0},{0,1,0}},
                      W::InterfaceQuery{{0,-1,0},{0,inf,0}},
                      W::InterfaceQuery{{0,-1,0},{0,1,0},static_cast<W::Side>(7)},
                      W::InterfaceQuery{{0,-1,0},{0,1,0},W::Side::Air,{1,0}},
                      W::InterfaceQuery{{0,-1,0},{0,1,0},W::Side::Air,{nan,1.333}},
                      W::InterfaceQuery{{0,-1,0},{0,1,0},W::Side::Air,{1,inf}}})
            CHECK(W::EvaluateInterface(bad,out)==W::Status::InvalidInput && Same(out,unchanged));
        q.incident={1e308,-1e308,1e308};
        q.airwardNormal={0,1e-308,0};
        W::InterfaceResult scaled;
        CHECK(W::EvaluateInterface(q,scaled)==W::Status::Ok);
        q.incident={1,-1,1}; q.airwardNormal={0,1,0};
        CHECK(W::EvaluateInterface(q,out)==W::Status::Ok && Same(out,scaled));
        q.incident={1,1,-1}; q.airwardNormal={-1,-1,1}; // oblique world axes, normal incidence
        CHECK(W::EvaluateInterface(q,out)==W::Status::Ok && Near(out.reflectance,unchanged.reflectance));
        CHECK(Distance(out.refracted,{1/std::sqrt(3.0),1/std::sqrt(3.0),-1/std::sqrt(3.0)})<1e-15);
    }
}

int main()
{
    Directions();
    DenseOracle();
    WaterPath();
    InvalidAndMetric();
    std::printf("planet water optics: %u checks over 20000 rays; max power/direction error %.9g / %.9g\n",
                checks,largestPowerError,largestDirectionError);
}
