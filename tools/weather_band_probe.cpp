#include "science/meteorology/weatherfield.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>

namespace {
using namespace Science;
struct Query {
    WeatherBandSnapshot band;
    float dx, dz;
    float expectedRain, expectedSnow;
    std::uint32_t category, reserved;
};
static_assert(sizeof(WeatherBandSnapshot) == 40 && offsetof(WeatherBandSnapshot, FieldB) == 16 &&
              offsetof(WeatherBandSnapshot, Identity) == 32);
static_assert(sizeof(Query) == 64 && offsetof(Query, dx) == 40 && offsetof(Query, expectedRain) == 48);
unsigned next(unsigned& state) { state = state * 1664525u + 1013904223u; return state; }
float span(unsigned& state) { return static_cast<float>(next(state)>>8)*(1.0f/8388608.0f)-1.0f; }
}
int main(int argc, char** argv) {
    if (argc != 2) return 1;
    auto file = std::fopen(argv[1], "wb");
    if (!file) return 2;
    unsigned count=0, wetAway=0, snowAway=0, mixed=0, rng=431u;
    float peak[3]{};
    // Exercise dry, mixed and storm regimes, fixed/seeded forecasts, mid-transition, negative
    // cells, rotated wind, min/max width, CPU origins crossing a 32-bit PRNG stream wrap and the same
    // point viewed from another camera. The reference is the real double-precision point evaluator.
    for (int scene=0; scene<128; ++scene) {
        WeatherField f;
        WeatherFieldSettings s;
        s.Enabled=scene%19!=0;
        const float widths[]={25,275,1800,1000000};
        s.FrontWidthMeters=widths[scene%4];
        s.FrontSpeedMetersPerSecond=scene%5 ? 8.5f : 119;
        s.ForecastSeconds=3.0f;
        s.TransitionSeconds=scene%2 ? .9f : 0.0f;
        s.Seed=std::array<int,4>{-1,-2147483647,0,242311}[scene/4%4];
        s.WindDirectionDegrees=scene%3 ? span(rng)*720.0f : 0.0f;
        s.Preset=2;
        const double w=s.FrontWidthMeters;
        const double originScale=scene%8==0 ? 3.0*4294967296.0*w : (scene%3==1?1.e9:45700.5);
        const double ox=scene%8==0 ? std::min(originScale,9.e14)*(scene%16==0?1:-1) : originScale*span(rng);
        const double oz=scene%8==0 ? 0 : originScale*span(rng);
        const float temp=std::array<float,5>{-18,-.75f,.6f,1.9f,17}[scene%5];
        f.Update(s, .125, ox,oz,temp);
        s.Preset=std::array<int,6>{3,3,2,5,0,4}[scene%6];
        for(int j=0; j<17; ++j) f.Update(s,.27,ox,oz,temp);
        const auto base=f.Update(s,0,ox,oz,temp);
        for(int i=0; i<640; ++i) {
            Query q{};
            q.band=base.Band;
            q.category=(i%8==0 ? 0u : i%5==0 ? 2u : 1u);
            q.dx=q.category==0?0.0f:span(rng)*(q.category==2?96000.f:static_cast<float>(std::min(8000.0,w*11)));
            q.dz=q.category==0?0.0f:span(rng)*(q.category==2?96000.f:static_cast<float>(std::min(8000.0,w*11)));
            const auto b=f.Update(s,0,ox+double(q.dx),oz+double(q.dz),temp);
            q.expectedRain=b.Rain; q.expectedSnow=b.Snow;
            const float weight=WeatherField::RainBandWeightAt(base.Band,q.dx,q.dz);
            if (!std::isfinite(weight) || weight<0 || weight>1) return 6;
            peak[q.category]=std::max({peak[q.category],std::abs(weight*q.band.FieldA[3]-b.Rain),
                                       std::abs(weight*q.band.FieldB[3]-b.Snow)});
            if(q.band.FieldA[3]+q.band.FieldB[3]>1.00001f || !(q.band.FieldB[0]>=-.5f && q.band.FieldB[0]<=.5f) ||
               (s.Enabled && q.band.Identity[0]!=static_cast<std::uint32_t>(s.Seed))) return 3;
            wetAway += base.Rain==0 && b.Rain>.15f;
            snowAway += base.Snow==0 && b.Snow>.15f;
            mixed += b.Rain>.01f && b.Snow>.01f;
            if(std::fwrite(&q,sizeof q,1,file)!=1) return 4;
            ++count;
        }
        // Render one fixed target from two observer origins. Restrict these displacements
        // to exactly representable multiples of 1/8 m so the inputs define the SAME point.
        for (int pair=0; pair<64; ++pair) {
            const float x=std::round(span(rng)*64000.f)*.125f;
            const float z=std::round(span(rng)*64000.f)*.125f;
            const auto b=f.Update(s,0,ox+x,oz+z,temp);
            for (int camera=0; camera<2; ++camera) {
                const float shiftX=camera*375.25f, shiftZ=camera*(-750.125f);
                Query q{};
                q.band=f.Update(s,0,ox+shiftX,oz+shiftZ,temp).Band;
                q.dx=x-shiftX; q.dz=z-shiftZ; q.category=3;
                q.expectedRain=b.Rain; q.expectedSnow=b.Snow;
                if(std::fwrite(&q,sizeof q,1,file)!=1) return 4;
                ++count;
            }
        }
    }
    if (std::fclose(file)!=0 || wetAway<100 || snowAway<100 || mixed<100) return 5;
    std::printf("CPU snapshot abs maxima at camera/near/far %.7g / %.7g / %.7g\n", peak[0],peak[1],peak[2]);
    if (peak[0]>2.e-5f || peak[1]>3.e-5f || peak[2]>2.e-3f) return 7;
    std::printf("%u native WeatherField queries; dry observer/wet remote %u, dry observer/snowy remote %u, mixed %u\n",
                count,wetAway,snowAway,mixed);
}
