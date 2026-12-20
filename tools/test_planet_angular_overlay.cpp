// Exact planar overlay for the canonical angular chart (not rendered-camera verification).
#include "../source/rendering/field/planetangularoverlay.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>
namespace O=UnifiedField::PlanetAngularOverlay;
static unsigned long long checks=0;
static void check(bool ok,int line){++checks;if(!ok){std::fprintf(stderr,"angular overlay: line %d\n",line);std::exit(1);}}
#define CHECK(x) check((x),__LINE__)
using T=O::Triangle;using P=O::Point;
static T tri(P a,P b,P c){return {{a,b,c}};}
static auto square(int x,int y,int s,bool back)
{
    const P a{x,y},b{x+s,y},c{x+s,y+s},d{x,y+s};
    return back?std::array{tri(a,b,d),tri(b,c,d)}:std::array{tri(a,b,c),tri(a,c,d)};
}
static std::vector<T> grid(int n,int size,bool back)
{
    std::vector<T> out;
    for(int j=0;j<n;++j)for(int i=0;i<n;++i)for(auto t:square(i*size/n,j*size/n,size/n,back!=(bool)((i+j)%2)))out.push_back(t);
    return out;
}
// Independent oracle: unscaled angular triangle containing a strict interior sample,
// using long double and not any product point-in-triangle or hull functions.
static long double det(long double x,long double y,long double u,long double v){return x*v-y*u;}
static bool contains(const T& t,long double x,long double y)
{
    for(int j=0;j<3;++j){P a=t.xy[j],b=t.xy[(j+1)%3];if(det(b.x-a.x,b.y-a.y,x-a.x,y-a.y)<-1e-15L)return false;}
    return true;
}
static void verify(const std::vector<T>& a,const std::vector<T>& b,O::Rect rect,const O::Overlay& r)
{
    std::int64_t total=0;
    for(auto& p:r.pieces)
    {
        CHECK(p.oldTriangle<a.size()&&p.newTriangle<b.size());
        const T t{p.xy60};
        const auto x=t.xy[0],y=t.xy[1],z=t.xy[2];
        const auto area=std::int64_t(y.x-x.x)*(z.y-x.y)-std::int64_t(y.y-x.y)*(z.x-x.x);
        CHECK(area>0);total+=area;
        for(auto k:t.xy)
        {
            CHECK(contains(a[p.oldTriangle],k.x/60.L,k.y/60.L));
            CHECK(contains(b[p.newTriangle],k.x/60.L,k.y/60.L));
            for(const T* input:{&a[p.oldTriangle],&b[p.newTriangle]})
            {
                O::Weights w;CHECK(O::Barycentric(*input,k,w));CHECK(w.den>0&&w.num[0]+w.num[1]+w.num[2]==w.den);
                long double xx=0,yy=0;
                for(int i=0;i<3;++i){xx+=static_cast<long double>(w.num[i])*input->xy[i].x;yy+=static_cast<long double>(w.num[i])*input->xy[i].y;}
                CHECK(std::abs(xx/w.den-k.x/60.L)<1e-10L&&std::abs(yy/w.den-k.y/60.L)<1e-10L);
            }
        }
    }
    CHECK(total==2LL*(rect.hi.x-rect.lo.x)*(rect.hi.y-rect.lo.y)*60*60);
}
namespace E=UnifiedField::PlanetNestedEarth;
static void realGlobe()
{
    E::Request q;q.coarseCells=16;q.levels=4;q.focusFace=E::Face::NegativeZ;
    E::Result a,b;CHECK(E::Build(a,q)==E::Status::Ok);
    q.levels=5;CHECK(E::SnapFocus(q,.34,-.24,q.focus));CHECK(E::Build(b,q)==E::Status::Ok);
    std::size_t pieces=0,split=0,sourceTriangles=0;
    for(unsigned f=0;f<6;++f)
    {
        O::FaceOverlay face;CHECK(O::BuildFace(a,b,static_cast<E::Face>(f),face)==O::Status::Ok);
        const int n=face.extent;CHECK(n==512);
        verify(face.displayed,face.candidate,{{-n,-n},{n,n}},face.correspondence);
        pieces+=face.correspondence.pieces.size();
        sourceTriangles+=face.displayed.size();
        for(const auto& p:face.correspondence.pieces)
        {
            for(const auto& q60:p.xy60)
            {
                // Discrete rational anchor lies strictly inside a source edge/face
                // (as opposed to the common vertices of an unchanged triangle).
                O::Weights w;CHECK(O::Barycentric(face.displayed[p.oldTriangle],q60,w));
                split+=w.num[0]!=w.den&&w.num[1]!=w.den&&w.num[2]!=w.den;
            }
        }
    }
    CHECK(pieces>sourceTriangles&&split>200);
    std::printf("actual N16 shifted L4->L5 refinement: %zu source triangles, %zu common pieces over 6 faces, %zu noncorner samples\n",
        sourceTriangles,pieces,split);
    O::FaceOverlay keep;keep.extent=123;
    a.mesh.indices[0]=std::numeric_limits<unsigned>::max();CHECK(O::BuildFace(a,b,E::Face::PositiveX,keep)!=O::Status::Ok&&keep.extent==123);
}
int main()
{
    const O::Rect tile{{0,0},{12,12}};
    const auto a=grid(1,12,false),b=grid(1,12,true);
    O::Overlay r;
    CHECK(O::Build(a,b,tile,r)==O::Status::Ok);CHECK(r.pieces.size()==4);verify(a,b,tile,r);
    for(const auto& p:r.pieces){bool center=false;for(auto q:p.xy60)center|=(q==P{360,360});CHECK(center);}
    auto many=grid(6,12,true);CHECK(O::Build(a,many,tile,r)==O::Status::Ok);verify(a,many,tile,r);
    // Opposite transition fans: slopes 2 and -1/2 produce a fifth-lattice crossing.
    std::vector<T> fansA={tri({0,0},{6,0},{12,12}),tri({6,0},{12,0},{12,12}),tri({0,0},{12,12},{0,12})};
    std::vector<T> fansB={tri({12,0},{12,6},{0,12}),tri({12,6},{12,12},{0,12}),tri({12,0},{0,12},{0,0})};
    CHECK(O::Build(fansA,fansB,tile,r)==O::Status::Ok);verify(fansA,fansB,tile,r);
    bool fifth=false;for(auto& p:r.pieces)for(auto q:p.xy60)fifth|=q.x%60==36||q.x%60==24||q.x%60==12||q.x%60==48;
    CHECK(fifth);
    const auto keep=r.pieces;
    auto bad=many;bad[0]=bad[1];CHECK(O::Build(a,bad,tile,r)!=O::Status::Ok);CHECK(r.pieces==keep);
    bad=many;bad.pop_back();CHECK(O::Build(bad,b,tile,r)!=O::Status::Ok&&r.pieces==keep);
    bad=many;std::swap(bad[0].xy[1],bad[0].xy[2]);CHECK(O::Build(a,bad,tile,r)!=O::Status::Ok&&r.pieces==keep);
    O::Limits cap;cap.maxPieces=2;CHECK(O::Build(a,b,tile,r,cap)==O::Status::LimitExceeded&&r.pieces==keep);
    cap={};cap.maxPairChecks=2;CHECK(O::Build(a,b,tile,r,cap)==O::Status::LimitExceeded&&r.pieces==keep);
    CHECK(O::Build(a,b,{{-2147483647,0},{12,12}},r)!=O::Status::Ok&&r.pieces==keep);
    O::Weights w{{7,7,7},21};CHECK(!O::Barycentric(a[0],{0,2147483647},w)&&w.den==21);
    auto steep=a;steep.front().xy[1]={5,1};CHECK(O::Build(steep,b,tile,r)==O::Status::UnsupportedSlope&&r.pieces==keep);
    // Maximum chart scale. Products of scaled differences must not overflow int32.
    constexpr int M=O::MaxExtent;
    auto wide=square(-M,-M,2*M,false),crossed=square(-M,-M,2*M,true);
    CHECK(O::Build(wide,crossed,{{-M,-M},{M,M}},r)==O::Status::Ok&&r.pieces.size()==4);
    for(const auto& p:r.pieces)for(const auto k:p.xy60){O::Weights q;CHECK(O::Barycentric(wide[p.oldTriangle],k,q));}
    realGlobe();
    std::printf("PASS: %llu exact angular-overlap checks\n",checks);
}
