// A static two-layer medium, sheared along the sun, has a closed-form direct column.
// Upload independent, half-float cumulative depths, including inactive padding like the engine.
// The production shader projects the receiver and filters this real Vulkan 3D texture.
#define UNIFIED_OPTICAL_IMAGE_ONLY_FIXTURE
#include "test_field_optical_froxel_vulkan_images.cpp"

namespace {
constexpr double SunX=.65, SunZ=-.25;
constexpr unsigned Frames=64, Lanes=12, Res=64, Slices=24;
struct alignas(16) Scene {
    F4 grid{}, light{}, fog{}, eye{}, span{};
    U4 outputSteps{Frames,Lanes,0,0};
};
struct DepthTexture {
    O::TextureLayout layout{};
    std::vector<HalfPixel> texels;
    const auto& Layout() const { return layout; }
    const auto& Texels() const { return texels; }
    std::size_t Bytes() const { return texels.size()*sizeof(HalfPixel); }
};

double Sigma(double dx,double dz,double rx,double rz) {
    const double u=std::clamp(1-dx*dx/(rx*rx)-dz*dz/(rz*rz),0.,1.);
    return u*u*(3-2*u);
}
// Ground intersections of parallel oblique sun rays; independent reference, no sampling of the grid.
double Optical(double bx,double bz,double y) {
    const double dx=bx-44, dz=bz-96;
    return 4*Sigma(bx+16,bz,106,72)*std::clamp((64-y)/34.,0.,1.)
         + 3*Sigma(.8*dx+.6*dz,-.6*dx+.8*dz,62,111)*std::clamp((145-y)/49.,0.,1.);
}
DepthTexture MakeDepth(double center) {
    DepthTexture t;
    t.layout.nodes={80,80,31};
    t.texels.resize(80u*80u*31u,HalfPixel{0x5800,0,0,0});
    auto inverse=[](int i) { const double v=(i+.5)/Res-.5; return 360*v/(1-2*std::abs(v)); };
    for(unsigned z=0;z<=Slices;++z)
        for(unsigned j=0;j<Res;++j)
            for(unsigned i=0;i<Res;++i) {
                const double y=145.-115.*z/Slices;
                Require(O::EncodePositiveHalf(Optical(center+inverse(i),inverse(j),y),t.texels[(z*80+j)*80+i][0]),"encode depth");
            }
    return t;
}
// Integrate the continuous local source dL=T(s)*sigma(s)*V(s) ds, independent of
// the shader's optical CDF, cloud-cache interpolation and choice of tap weights.
double Oracle(const Scene& sc,unsigned f,unsigned lane,unsigned n) {
    const double x0=sc.eye[0]+3.5*f, y0=sc.eye[1], z0=sc.eye[2]+(double(lane)-5.5)*7;
    const double stop=lane>=6 && f>=32 ? .23:1;
    const double dx=sc.span[0]*stop, dy=sc.span[1]*stop, dz=sc.span[2]*stop;
    const double ds=std::sqrt(dx*dx+dy*dy+dz*dz)/n;
    double flux=0,total=0,T=1;
    for(unsigned i=0;i<n;++i) {
        const double u=(i+.5)/n,y=y0+dy*u;
        const double tau=sc.fog[1]*std::exp(-std::max(0.,y)/sc.fog[3])*ds;
        const double extinction=-std::expm1(-tau), w=T*extinction;
        const double bx=x0+dx*u+(30-y)*SunX, bz=z0+dz*u+(30-y)*SunZ;
        total+=w;flux+=w*std::exp(-Optical(bx,bz,y)); T*=1-extinction;
    }
    return flux/total;
}
struct Stats {
    double sq=0, peak=0, temporal=0, cut=0;
    unsigned n=0,gridOnly=0,directOnly=0,mixed=0, partial=0;
    unsigned maxD=0,maxG=0;
    void Add(double err,unsigned d,unsigned g,unsigned p) {
        sq+=err*err;peak=std::max(peak,std::abs(err));++n;
        gridOnly+=g!=0&&d==0;directOnly+=d!=0&&g==0;mixed+=d!=0&&g!=0;
        partial+=p>0;maxD=std::max(maxD,d);maxG=std::max(maxG,g);
    }
    double Rms()const{return std::sqrt(sq/n);}
};
}
int main(int argc,char** argv) {
    try {
        Require(argc==4,"SPIR-V file + version + quality mode");const bool strict=std::string(argv[3])=="strict";
        const bool current=std::string(argv[2])=="current";
        ImageFixture fixture; fixture.Init(argv[1],"main");
        // Run identical physical paths under displaced cache centers, from fully resolved to off-grid.
        const double centers[]={0,470,710,1340};
        Stats all, ideal, profiles[3];double convergence=0,minRef=1,maxRef=0;
        struct Worst { double ref=0, measured=0, exact=0,grid=0;unsigned k=0,f=0,lane=0,d=0,g=0,p=0; } worst;
        for(double center:centers) {
            const auto image=MakeDepth(center);
            for(unsigned k=0;k<3;++k) {
                Scene sc; sc.grid={float(center),0,30,145};sc.light={float(SunX),float(SunZ),360,1};
                sc.eye={-120,k==0?8.f:k==1?18.f:155.f,-90,0};sc.span={48,k==0?0.f:k==1?147.f:-150.f,247,0};
                sc.fog={1,k==0?.001f:k==1?.04f:.05f,0,85};
                const auto samples=fixture.Draw(image,sc);
                // Identical projection, confidence, tap locations and receiver clipping. Replace only
                // the finite cache return with a continuous exact column at each receiving point.
                sc.eye[3]=1;
                const auto exact=fixture.Draw(image,sc);
                for(unsigned lane=0;lane<Lanes;++lane) {
                    double last=0;
                    for(unsigned f=0;f<Frames;++f) {
                        const auto q=samples[lane*Frames+f];
                        const double got=O::DecodePositiveHalf(q[0]);
                        const auto d=O::DecodePositiveHalf(q[1]),g=O::DecodePositiveHalf(q[2]),p=O::DecodePositiveHalf(q[3]);
                        Require(d>=0&&d<=8&&g>=0&&g<=10&&p>=0&&p<=g,"bounded direct/grid work");
                        const double ref=Oracle(sc,f,lane,512),err=got-ref;
                        if((f%13)==0 && (lane%3)==0)
                            convergence=std::max(convergence,std::abs(ref-Oracle(sc,f,lane,2048)));
                        Require(got>=0&&got<=1&&std::isfinite(ref),"bad visibility");
                        minRef=std::min(minRef,ref);maxRef=std::max(maxRef,ref);
                        const double exactV=O::DecodePositiveHalf(exact[lane*Frames+f][0]);
                        Require(exact[lane*Frames+f][1]==q[1]&&exact[lane*Frames+f][2]==q[2]&&exact[lane*Frames+f][3]==q[3],
                                "matched ideal-column tap counts");
                        ideal.Add(exactV-ref,unsigned(d),unsigned(g),unsigned(p));
                        if(std::abs(err)>all.peak)worst={ref,got,exactV,center,k,f,lane,unsigned(d),unsigned(g),unsigned(p)};
                        for(auto stats:{&all,&profiles[k]}) {
                            stats->Add(err,unsigned(d),unsigned(g),unsigned(p));
                            if(f) {
                                double& metric=(lane>=6&&f==32)?stats->cut:stats->temporal;
                                metric=std::max(metric,std::abs(err-last));
                            }
                        }
                        last=err;
                    }
                }
            }
        }
        for(unsigned i=0;i<3;++i) {
            const auto& s=profiles[i];
            std::printf("%s profile %u: %u visibility cases; RMS %.6f max %.6f motion-delta %.6f occlusion-cut delta %.6f\n",
                argv[2],i,s.n,s.Rms(),s.peak,s.temporal,s.cut);
        }
        std::printf("%s %u visibility samples: RMS %.6f, peak %.6f, motion delta %.6f, cut delta %.6f; "
                    "grid-only/direct-only/mixed/partial %u/%u/%u/%u; max direct/grid %u/%u; oracle drift %.8f\n",
            argv[2],all.n,all.Rms(),all.peak,all.temporal,all.cut,all.gridOnly,all.directOnly,all.mixed,all.partial,
            all.maxD,all.maxG,convergence);
        std::printf("%s same-tap exact-column: RMS %.6f, peak %.6f. Worst: grid-center %.0f, profile %u, frame %u, lane %u: "
                    "physical %.6f sampled %.6f exact-column %.6f; direct/grid/partial %u/%u/%u; .25 peak goal %s\n",
            argv[2],ideal.Rms(),ideal.peak,worst.grid,worst.k,worst.f,worst.lane,worst.ref,worst.measured,worst.exact,
            worst.d,worst.g,worst.p,all.peak<.25 ? "MET" : "NOT MET");
        Require(minRef<.15&&maxRef>.995&&convergence<.0001,"test coverage/oracle self-convergence");
        Require(all.gridOnly>100&&all.directOnly>100&&all.mixed>100&&all.partial>100&&all.maxD==8&&all.maxG==10,
                "did not traverse all three confidence regimes");
        if(current) {
            Require(all.Rms()<.05,"visibility RMS on two-layer shadow");
            if(strict)Require(all.peak<.25,"quality target: peak visibility error must be below .25");
            Require(all.temporal<.10&&all.cut<.25,"temporal/sharp foreground occlusion error");
        }
    } catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}
