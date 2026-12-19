#include "rendering/field/planetfocusfollow.h"
#include <cassert>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>

namespace N = UnifiedField::PlanetNestedEarth;
namespace F = UnifiedField::PlanetFocusFollow;
int main()
{
    std::uint32_t checks = 0;
    for (auto n : {8u,16u,32u}) for (auto levels : {1u,4u,8u,12u})
    {
        N::Request q; q.coarseCells=n; q.levels=levels;
        const auto scale = double(n << levels);
        if (scale < 32) continue; // no room for a round-trip fixture
        N::Focus next{12,12};
        const auto untouched = [&] { return next.u==12 && next.v==12; };
        for (int i=0;i<100;++i) // old nearest-key policy oscillates every frame here
        {
            assert(F::Poll(q,(2+(i%2?.01:-.01))/scale,0,next)==F::Outcome::Keep);
            assert(untouched()); ++checks;
        }
        assert(F::Poll(q,3.5/scale,0,next)==F::Outcome::Request && next.u==4 && next.v==0); ++checks;
        q.focus = next; next={12,12};
        for (int i=0;i<100;++i)
        {
            assert(F::Poll(q,(2+(i%2?.01:-.01))/scale,0,next)==F::Outcome::Keep);
            assert(untouched()); ++checks;
        }
        assert(F::Poll(q,0.9/scale,0,next)==F::Outcome::Request && next.u==0 && next.v==0); ++checks;
        assert(F::Poll(q,0,-3.1/scale,next)==F::Outcome::Request && next.v==-4); ++checks;
        assert(F::Poll(q,1,1,next)==F::Outcome::Unavailable && next.v==-4); ++checks;
        assert(F::Poll(q,std::numeric_limits<double>::quiet_NaN(),0,next)==F::Outcome::Unavailable &&
               next.v==-4); ++checks;
        q.focus={1,3};
        assert(F::Poll(q,0,0,next)==F::Outcome::Unavailable && next.v==-4); ++checks;
    }
    N::Request disabled; disabled.levels=0; N::Focus next{};
    assert(F::Poll(disabled,.1,.1,next)==F::Outcome::Keep); ++checks;
    std::cout << "PASS: " << checks << " hysteresis, invalid, and signed ROI follow policy checks\n";
}
