#include "science/meteorology/weatherlightning.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <type_traits>
#include <vector>

using namespace Science::WeatherLightning;
static void Check(bool b, const char* msg) { if (!b) { std::fprintf(stderr, "%s\n", msg); std::exit(1); } }
static_assert(std::is_trivially_copyable<StrikeGpu>::value && sizeof(StrikeGpu) == 624, "b3 ABI");
static_assert(offsetof(StrikeGpu, Start)==32 && offsetof(StrikeGpu, End)==320 && offsetof(StrikeGpu, Style)==608, "b3 offsets");
int main()
{
    Timeline regular, fine, other;
    auto p = regular.Pack(0,0,0);
    Check(p.Signal.w == 0, "initially idle");
    size_t seen=0, variant=0, dim=0, strong=0; bool active=false;
    std::vector<unsigned> ids;
    for (int tick=0;tick<30*85;++tick) {
        constexpr double cx=10000000000., cz=-10000000000.;
        regular.Advance(1./30,true,493u,cx,cz,-30,610);
        for (int i=0;i<4;++i) fine.Advance(1./120,true,493u,cx,cz,-30,610);
        other.Advance(1./30,true,327u,cx,cz,-30,610);
        auto a=regular.Pack(cx,75,cz), b=fine.Pack(cx,75,cz), c=other.Pack(cx,75,cz);
        Check((a.Signal.w!=0)==regular.Active(), "cheap gate disagrees");
        Check(a.Signal.w==b.Signal.w && std::abs(a.Signal.x-b.Signal.x)<.00002 && std::abs(a.Signal.y-b.Signal.y)<.00002, "frame partition");
        if (a.Signal.w!=c.Signal.w) ++variant;
        if (!regular.Active()) { active=false; continue; }
        Check(std::memcmp(a.Start,b.Start,sizeof(a.Start))==0 && std::memcmp(a.End,b.End,sizeof(a.End))==0, "seeded channel");
        ++seen; dim+=(a.Signal.x<1); strong+=(a.Signal.y>.7);
        auto shifted=regular.Pack(cx+150,88,cz-93);
        for (int i=0;i<18;++i) {
            for (auto segment : {a.Start[i],a.End[i]}) {
                const float dx=segment.x-a.Bounds.x,dy=segment.y-a.Bounds.y,dz=segment.z-a.Bounds.z;
                Check(std::sqrt(dx*dx+dy*dy+dz*dz)<=a.Bounds.w,"conservative bounds");
            }
            Check(a.End[i].w>a.Start[i].w && a.Start[i].w>=0 && a.End[i].w<=1, "leader order");
            Check(std::abs(a.Start[i].x-shifted.Start[i].x-150)<.001 && std::abs(a.Start[i].y-shifted.Start[i].y-13)<.001 && std::abs(a.Start[i].z-shifted.Start[i].z+93)<.001, "anchored while observing from another view");
        }
        Check(std::abs(a.Start[0].y-535)<.001 && std::abs(a.End[8].y+105)<.001,"cloud base and ground receiver");
        Check(a.End[11].y>-105 && a.End[14].y>-105 && a.End[17].y>-105,"forks die above ground");
        if(!active) { ids.push_back(unsigned(a.Style.z)); active=true; }
        else Check(ids.back()==unsigned(a.Style.z),"stable event");
    }
    Check(seen>100 && dim>5 && strong>0 && ids.size()>=6 && variant>10, "pulse sequence");
    Check(std::adjacent_find(ids.begin(),ids.end())==ids.end(),"successive events are distinct");
    Timeline oc; for (int i=0;i<650;++i) {
        oc.Advance(1./100,true,1,0,0,0,500);
        if(oc.Active()) break;
    }
    Check(oc.Active(),"test catches the first event"); auto before=oc.Pack(0,0,0);
    oc.Advance(0,true,1,10000,10000,900,10);
    Check(oc.Active(),"paused event remains active");
    auto after=oc.Pack(0,0,0);
    Check(std::memcmp(&before,&after,sizeof(before))==0,"teleport or cloud-base change cannot drag an active channel");
    oc.Advance(0,false,1,0,0,0,500); Check(!oc.Active(),"clear transition cancels immediately");
    oc.Advance(0,true,1,0,0,0,500); Check(!oc.Active(),"no replay on entering another storm");
    oc.Reset(); Check(!oc.Active(),"reset");
    for (int i=0;i<1800;++i) { oc.Advance(.02,false,55,0,0,0,400); Check(!oc.Active(),"clear cannot strike"); }
    for(int i=0;i<500;++i){oc.Advance(.02,true,3,0,0,100,40);Check(!oc.Active(),"inverted layer produces no phantom channel");}
    oc.Advance(std::numeric_limits<double>::quiet_NaN(),true,3,0,0,0,500);
    // Acquisition checks the advected regional band, not local roof shelter. Rejected
    // candidates are considered only at leader onset; no re-roll as the observer moves.
    Timeline rejected, picked;
    int nRejected=0, nPicked=0; double acceptedX=0, acceptedZ=0;
    for (int i=0;i<680;++i) {
        rejected.Advance(.01,true,123,0,0,0,600,[&](double,double){ ++nRejected; return false; });
        Check(!rejected.Active(), "no strike in a dry band");
        picked.Advance(.01,true,123,0,0,0,600,[&](double x,double z){
            ++nPicked; if (nPicked==3) { acceptedX=x; acceptedZ=z; return true; } return false; });
        if (picked.Active()) {
            auto b=picked.Pack(0,0,0);
            Check(std::abs(b.End[8].x-acceptedX)<.001 && std::abs(b.End[8].z-acceptedZ)<.001,
                  "channel actually reaches accepted wet patch");
        }
    }
    Check(nRejected==8 && nPicked==3, "bounded precipitation lookups per scheduled event");
    std::printf("%zu sampled active frames, %zu distinct anchored channels, %zu leader frames; partition, storm reset, terrain bounds passed.\n",seen,ids.size(),dim);
}
