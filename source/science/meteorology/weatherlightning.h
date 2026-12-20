#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

// Event-rate world-space channel generator. Distances are SI metres, times seconds.
// An independent seeded schedule drives the leader, return strokes and afterglow on
// one immutable path. No per-frame RNG stream, scene object, or ECS light is spawned.
namespace Science::WeatherLightning
{
    struct Float4 { float x{}, y{}, z{}, w{}; };
    constexpr int TrunkSegments = 9, SegmentCount = 18;
    struct alignas(16) StrikeGpu
    {
        Float4 Bounds, Signal, Start[SegmentCount], End[SegmentCount], Style;
    };
    static_assert(sizeof(StrikeGpu) == 624 && offsetof(StrikeGpu, Start) == 32 &&
                  offsetof(StrikeGpu, End) == 320 && offsetof(StrikeGpu, Style) == 608);

    class Timeline
    {
        struct Point { double x{}, y{}, z{}; };
        struct Segment { Point a, b; float t0{}, t1{}; };
        Segment m_Channel[SegmentCount]{};
        Point m_Centre{};
        Float4 m_Signal{};
        double m_Clock{}, m_Radius{}, m_Width{}, m_Halo{};
        std::uint32_t m_Seed{}, m_Session{}, m_EpochBuilt{};
        bool m_Storm{}, m_Built{}, m_HasChannel{};

        static std::uint32_t Mix(std::uint32_t v)
        {
            v ^= v >> 16; v *= 0x21f0aaadu; v ^= v >> 15; v *= 0x735a2d97u;
            return v ^ (v >> 15);
        }
        static double Rand(std::uint32_t key, std::uint32_t i)
        {
            return Mix(key + 0x9e3779b9u * (i + 1u)) * (1.0 / 4294967296.0);
        }
        static Point Lerp(Point a, Point b, double t)
        {
            return {a.x+(b.x-a.x)*t, a.y+(b.y-a.y)*t, a.z+(b.z-a.z)*t};
        }
        static double Distance(Point a, Point b)
        {
            double x=a.x-b.x, y=a.y-b.y, z=a.z-b.z;
            return std::sqrt(x*x+y*y+z*z);
        }
        static bool CoordinatesValid(double x,double y,double z)
        {
            // Keeps bounded metre offsets representable even when the application's
            // world origin is very large; also rejects NaN and infinity.
            return std::abs(x)<=1e14 && std::abs(y)<=1e14 && std::abs(z)<=1e14;
        }

        template<class AcceptLanding>
        void Generate(std::uint32_t key, double x, double z, double floor, double cloud, const AcceptLanding& accept)
        {
            m_HasChannel=false;
            if (!CoordinatesValid(x,floor,z) || !std::isfinite(cloud)) return;
            const double height=cloud-floor;
            if (height < 10.0 || height > 25000.0) return;
            constexpr double tau=6.2831853071795864769;
            const double reach=std::clamp(height,200.,2200.);
            Point hit{};
            for (unsigned k=0;k<8;++k)
            {
                const double az=Rand(key,80+2*k)*tau, r=reach*(.75+2.5*Rand(key,81+2*k));
                hit={x+r*std::cos(az),floor,z+r*std::sin(az)};
                if (accept(hit.x,hit.z)) { m_HasChannel=true; break; }
            }
            if (!m_HasChannel) return;

            const double bearing=Rand(key,1)*tau, ct=std::cos(bearing), st=std::sin(bearing);
            const double lean=height*(.10+.22*Rand(key,2));
            Point source{hit.x+lean*ct,cloud,hit.z+lean*st};
            Point trunk[TrunkSegments+1]; trunk[0]=source; trunk[TrunkSegments]=hit;
            double arc[TrunkSegments+1]{};
            for (int i=1;i<TrunkSegments;++i)
            {
                const double t=(i+.42*(Rand(key,3*i+12)-.5))/TrunkSegments;
                const double e=std::sin(t*3.141592653589793)*height;
                Point p=Lerp(source,hit,t);
                // Two scales: correlated broad drift + broken elbows. Descending
                // channel Y stays strictly monotonic (independent of its view).
                const double u=e*(.13*std::sin(t*tau+2*ct)+.14*(Rand(key,3*i+13)-.5));
                const double v=e*(.10*std::sin(t*tau*1.5+st)+.13*(Rand(key,3*i+14)-.5));
                p.x+=ct*u-st*v; p.z+=st*u+ct*v; trunk[i]=p;
            }
            for(int i=0;i<TrunkSegments;++i) arc[i+1]=arc[i]+Distance(trunk[i],trunk[i+1]);
            for(int i=0;i<TrunkSegments;++i) m_Channel[i]={trunk[i],trunk[i+1],
                        float(arc[i]/arc[TrunkSegments]),float(arc[i+1]/arc[TrunkSegments])};

            for(int f=0;f<3;++f)
            {
                const int node=2+f*2;
                Point root=trunk[node], previous=root;
                const double angle=bearing+1.8+f*2.1+.85*(Rand(key,50+4*f)-.5);
                const double dx=std::cos(angle), dz=std::sin(angle);
                const double span=height*(.13+.19*Rand(key,51+4*f));
                const double drop=(root.y-floor)*(.19+.38*Rand(key,52+4*f));
                const Point tip{root.x+dx*span,root.y-drop,root.z+dz*span};
                const float t0=m_Channel[node].t0;
                const float t1=t0+float((1.0-t0)*(.43+.33*Rand(key,53+4*f)));
                for(int k=0;k<3;++k)
                {
                    const double t=(k+1)/3.;
                    Point p=Lerp(root,tip,t);
                    if (k!=2)
                    {
                        const double zig=span*(.11+.19*Rand(key,64+3*f+k))*(k==0?1:-1);
                        p.x-=dz*zig; p.z+=dx*zig;
                    }
                    m_Channel[TrunkSegments+f*3+k]={previous,p,t0+(t1-t0)*(float(k)/3),
                                                                  t0+(t1-t0)*(float(k+1)/3)};
                    previous=p;
                }
            }
            m_Width=std::clamp(height*.0015,.24,1.65);
            m_Halo=m_Width*7.;
            m_Centre=Lerp(source,hit,.5);
            m_Radius=0;
            for (const auto& s:m_Channel)
                m_Radius=(std::max)({m_Radius,Distance(s.a,m_Centre),Distance(s.b,m_Centre)});
            m_Radius+=m_Halo*4.+.5; // conservative support of the emissive kernels
        }
      public:
        void Reset() { *this=Timeline{}; }
        bool Active() const { return m_Signal.w>0; }

        template<class AcceptLanding>
        void Advance(double dt, bool stormEligible, std::uint32_t seed, double cameraX, double cameraZ,
                     double groundY, double cloudBaseY, const AcceptLanding& accept)
        {
            if (!stormEligible) { m_Storm=false; m_Signal={}; return; }
            if (!m_Storm || seed!=m_Seed)
            {
                if (seed!=m_Seed) m_Session=0;
                m_Seed=seed; ++m_Session;
                m_Clock=0; m_Built=false; m_HasChannel=false; m_Storm=true;
            }
            // Match weather simulation policy: a debugger pause cannot replay hours
            // of flashes. An indexed 13s window prevents any scheduling catch-up loop.
            m_Clock+=std::clamp(std::isfinite(dt)?dt:0.,0.,1.);
            constexpr double window=13., leader=.148, duration=1.22;
            const double windowId=std::floor(m_Clock/window);
            const auto epoch=static_cast<std::uint32_t>(std::fmod(windowId,4294967296.));
            const auto key=Mix(m_Seed^Mix(epoch)^Mix(m_Session+0xd25a3u));
            const double age=(m_Clock-windowId*window)-(1.7+4.0*Rand(key,0));
            if(age < -leader || age>=duration) { m_Signal={}; return; }
            if(!m_Built || m_EpochBuilt!=epoch)
            {
                m_EpochBuilt=epoch; m_Built=true;
                Generate(key,cameraX,cameraZ,groundY,cloudBaseY,accept);
            }
            if(!m_HasChannel) { m_Signal={}; return; }
            const double progress=std::clamp((age+leader)/leader,0.,1.);
            double pulse=.085*progress, halo=.006*progress;
            if(age>=0.)
            {
                const double secondary=.15+.095*Rand(key,4);
                auto decay=[](double a,double scale){return a<0?0.:std::exp(-a/scale);};
                const double tail=std::clamp((duration-age)/.22,0.,1.);
                pulse=std::clamp(decay(age,.060)+(.33+.35*Rand(key,5))*decay(age-secondary,.072),0.,1.)*tail;
                halo=std::clamp((1.-decay(age,.037))*decay(age,.31)+.21*decay(age-secondary,.18),0.,1.)*tail;
            }
            m_Signal={float(progress),float(pulse),float(halo),1};
        }
        void Advance(double dt, bool stormEligible, std::uint32_t seed, double x,double z,double ground,double cloud)
        {
            Advance(dt,stormEligible,seed,x,z,ground,cloud,[](double,double){return true;});
        }
        StrikeGpu Pack(double viewX,double viewY,double viewZ) const
        {
            StrikeGpu gpu{};
            if (!Active() || !CoordinatesValid(viewX,viewY,viewZ)) return gpu;
            const auto relative=[=](Point p,float w) {
                return Float4{float(p.x-viewX),float(p.y-viewY),float(p.z-viewZ),w};
            };
            gpu.Bounds=relative(m_Centre,float(m_Radius)); gpu.Signal=m_Signal;
            for (int i=0;i<SegmentCount;++i) {
                gpu.Start[i]=relative(m_Channel[i].a,m_Channel[i].t0);
                gpu.End[i]=relative(m_Channel[i].b,m_Channel[i].t1);
            }
            gpu.Style={float(m_Width),float(m_Halo),float(m_EpochBuilt&0xffffffu),0};
            return gpu;
        }
    };
}
