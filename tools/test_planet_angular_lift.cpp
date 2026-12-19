// CPU geometric oracle: compare lifted points to a separate ray/plane intersection.
#include "../source/rendering/field/planetangularlift.h"
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace A = UnifiedField::PlanetAngularLift;
namespace O = UnifiedField::PlanetAngularOverlay;
namespace E = UnifiedField::PlanetNestedEarth;
using P = FieldSurface::Vec3;
using F = E::Face;
static unsigned long long checks = 0;
static void check(bool value, int line) {
    ++checks;
    if (!value) { std::fprintf(stderr, "angular lift: failure at line %d\n", line); std::exit(1); }
}
#define CHECK(x) check((x), __LINE__)
static bool close(double a, double b, double tol=5e-12) {
    return std::abs(a-b) <= tol * (1.0 + std::abs(b));
}
static bool near(P a, P b, double tol=5e-12) {
    return close(a.x,b.x,tol) && close(a.y,b.y,tol) && close(a.z,b.z,tol);
}
static P ray(F face, double u, double v, double d=1) {
    switch(face) {
    case F::PositiveX: return {d,d*u,d*v};
    case F::NegativeX: return {-d,-d*u,d*v};
    case F::PositiveY: return {d*v,d,d*u};
    case F::NegativeY: return {d*v,-d,-d*u};
    case F::PositiveZ: return {d*u,d*v,d};
    case F::NegativeZ: return {-d*u,d*v,-d};
    }
    return {};
}
static P mul(P a,double w){return {a.x*w,a.y*w,a.z*w};}
static P add(P a,P b){return {a.x+b.x,a.y+b.y,a.z+b.z};}
static P intersect(std::array<P,3> p, P r) {
    namespace M=FieldSurface::detail;
    P n=M::cross(M::sub(p[1],p[0]),M::sub(p[2],p[0]));
    return mul(r,M::dot(p[0],n)/M::dot(r,n));
}
static bool same(const A::Sample& a,const A::Sample& b) {
    return a.position.x==b.position.x && a.position.y==b.position.y &&
           a.position.z==b.position.z && a.barycentric==b.barycentric && a.faceDepth==b.faceDepth;
}
static void analytic() {
    for(unsigned k=0;k<6;++k) {
        F f=static_cast<F>(k);
        std::array<P,3> p{ray(f,0,0,1),ray(f,1,0,2),ray(f,0,1,4)};
        A::Sample x;
        CHECK(A::LiftTriangle(p,f,{{1,1,1},3},x));
        CHECK(close(x.barycentric[0],4./7) && close(x.barycentric[1],2./7) && close(x.barycentric[2],1./7));
        CHECK(close(x.faceDepth,12./7));
        CHECK(near(x.position,ray(f,1./3,1./3,12./7)));
        CHECK(near(x.position,intersect(p,ray(f,1./3,1./3))));
        // Three vertices on a unit sphere. The lift is on the flat face, not a spherical reprojection.
        for(auto& v:p) v=FieldSurface::detail::unit(v);
        CHECK(A::LiftTriangle(p,f,{{0,1,1},2},x));
        CHECK(near(x.position,intersect(p,ray(f,.5,.5))));
        CHECK(FieldSurface::detail::dot(x.position,x.position)<.99);
        for(unsigned i=0;i<3;++i) {
            O::Weights w{{},1}; w.num[i]=1; CHECK(A::LiftTriangle(p,f,w,x));
            CHECK(x.position.x==p[i].x && x.position.y==p[i].y && x.position.z==p[i].z);
        }
    }
}
// Counterexample to treating a centre chart as a rendered-camera visibility proof.
// Two z-chart triangles produce the identical angular anchor but occupy different
// depths on its ray; a translated camera can parallax, near-clip or occlude either.
static void viewIsNotCertified() {
    const F f=F::PositiveZ;
    const O::Weights w{{1,1,1},3};
    auto sheet=[&](double d) {
        return std::array{ray(f,0,0,d),ray(f,1,0,d),ray(f,0,1,d)};
    };
    A::Sample a,b; CHECK(A::LiftTriangle(sheet(3),f,w,a));CHECK(A::LiftTriangle(sheet(6),f,w,b));
    CHECK(close(a.position.x/a.position.z,b.position.x/b.position.z));
    CHECK(close(a.position.y/a.position.z,b.position.y/b.position.z));
    const P eye{1,0,2.5};
    const P pa=FieldSurface::detail::sub(a.position,eye),pb=FieldSurface::detail::sub(b.position,eye);
    CHECK(std::abs(pa.x/pa.z-pb.x/pb.z)>.25);
    CHECK(pa.z<1 && pb.z>1); // Same chart direction, opposite sides of a unit near plane.
    CHECK(a.faceDepth<4 && b.faceDepth>4); // A separate opaque surface at z=4 hides only the far sample.
}
static void rejectBad() {
    const F f=F::PositiveZ;
    auto p=std::array{ray(f,0,0),ray(f,1,0),ray(f,0,1)};
    const O::Weights w{{1,1,1},3};
    const A::Sample keep{{1,2,3},{.2,.3,.5},7};
    A::Sample out=keep;
    auto rejects=[&](auto tri,F face,O::Weights weights) {
        CHECK(!A::LiftTriangle(tri,face,weights,out) && same(out,keep));
    };
    using I=O::I; const I max=(std::numeric_limits<I>::max)();
    rejects(p,f,{{max,max,max},max}); rejects(p,f,{{1,-1,3},3}); rejects(p,f,{{0,0,0},0});
    rejects(p,f,{{1,1,1},4}); rejects(p,static_cast<F>(7),w);
    auto bad=p; bad[1].x=std::numeric_limits<double>::quiet_NaN(); rejects(bad,f,w);
    bad=p; bad[1].z=0; rejects(bad,f,w);
    bad=p; bad[1].z=-1; rejects(bad,f,w);
    bad=p; bad[1].x=std::numeric_limits<double>::infinity(); rejects(bad,f,w);
    bad=p; bad[2]=bad[1]; rejects(bad,f,w);
    bad=p; bad[1]=ray(f,1.25,0); rejects(bad,f,w);
    // An unrepresentable reciprocal-depth span must fail, not silently discard a vertex.
    bad={ray(f,0,0,(std::numeric_limits<double>::min)()),ray(f,1,0,(std::numeric_limits<double>::max)()),ray(f,0,1)};
    rejects(bad,f,w);

    E::Request q; q.coarseCells=8;q.levels=1;
    E::Result real; CHECK(E::Build(real,q)==E::Status::Ok);
    const auto valid=real.faces[4];
    CHECK(!A::Lift(real,f,valid.indexCount/3,w,out) && same(out,keep));
    CHECK(!A::Lift(real,static_cast<F>(6),0,w,out) && same(out,keep));
    real.faces[4].firstIndex=1; CHECK(!A::Lift(real,f,0,w,out) && same(out,keep)); real.faces[4]=valid;
    real.faces[4].indexCount=valid.indexCount+1; CHECK(!A::Lift(real,f,0,w,out) && same(out,keep)); real.faces[4]=valid;
    auto id=real.mesh.indices[valid.firstIndex];
    real.mesh.indices[valid.firstIndex]=static_cast<unsigned>(real.mesh.vertices.size());
    CHECK(!A::Lift(real,f,0,w,out) && same(out,keep)); real.mesh.indices[valid.firstIndex]=id;
    const auto key=real.vertexKeys[id];
    real.vertexKeys[id][0]+=1;
    CHECK(!A::Lift(real,f,0,w,out) && same(out,keep));real.vertexKeys[id]=key;
    real.vertexKeys.pop_back(); CHECK(!A::Lift(real,f,0,w,out) && same(out,keep));
}
static void terrain() {
    namespace M=FieldSurface::detail;
    E::Request q; q.coarseCells=8;q.levels=2;q.focusFace=F::NegativeZ;
    E::Result old,newer; CHECK(E::Build(old,q)==E::Status::Ok);
    q.levels=3; CHECK(E::SnapFocus(q,.125,-.125,q.focus)); CHECK(E::Build(newer,q)==E::Status::Ok);
    unsigned long long pairs=0, nonCorner=0, moves=0;
    double maxWorldDelta=0;
    for(unsigned k=0;k<6;++k) {
        const F f=static_cast<F>(k);
        O::FaceOverlay face; CHECK(O::BuildFace(old,newer,f,face)==O::Status::Ok);
        for(const auto& piece:face.correspondence.pieces) for(auto xy:piece.xy60) {
            const P r=ray(f,double(xy.x)/(O::Scale*face.extent),double(xy.y)/(O::Scale*face.extent));
            P samples[2]{};
            for(unsigned side=0;side<2;++side) {
                const auto& mesh=side?newer:old;
                const unsigned t=side?piece.newTriangle:piece.oldTriangle;
                const auto& chart=side?face.candidate:face.displayed;
                O::Weights w; CHECK(O::Barycentric(chart[t],xy,w));
                A::Sample s; CHECK(A::Lift(mesh,f,t,w,s));
                nonCorner+=w.num[0]!=w.den && w.num[1]!=w.den && w.num[2]!=w.den;
                std::array<P,3> verts;
                for(unsigned i=0;i<3;++i)verts[i]=mesh.mesh.vertices[mesh.mesh.indices[mesh.faces[k].firstIndex+3*t+i]].position;
                CHECK(near(s.position,intersect(verts,r),3e-11));
                CHECK(near(mul(r,s.faceDepth),s.position,5e-12));
                P mixed{}; for(unsigned i=0;i<3;++i)mixed=add(mixed,mul(verts[i],s.barycentric[i]));
                CHECK(near(s.position,mixed)); CHECK(close(s.barycentric[0]+s.barycentric[1]+s.barycentric[2],1.));
                samples[side]=s.position;
            }
            const P diff=M::sub(samples[0],samples[1]);
            const double delta=std::sqrt(M::dot(diff,diff));
            maxWorldDelta=(std::max)(maxWorldDelta,delta);
            ++pairs; moves+=delta>1e-7;
        }
    }
    CHECK(pairs>1500 && moves>10 && nonCorner>100 && maxWorldDelta>0);
    std::printf("Real mesh: %llu paired anchors (%llu changed, %llu non-corner endpoint lifts), max distance %.8g scene units\n",
        pairs,moves,nonCorner,maxWorldDelta);
}
int main() {
    analytic();viewIsNotCertified();rejectBad();terrain();
    std::printf("PASS: %llu angular radial-lift checks\n",checks);
}
