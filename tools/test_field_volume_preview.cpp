#include "../source/rendering/field/fieldvolumepreview.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace
{
    namespace P = UnifiedField::FieldVolumePreview;
    namespace V = UnifiedField::FieldVolumeRay;
    namespace N = UnifiedField::FieldVolumePresets;
    using P::Status;

    unsigned checks = 0;
    void Check(bool value, int line)
    {
        ++checks;
        if (!value)
        {
            std::fprintf(stderr, "field_volume_preview: check at line %d failed\n", line);
            std::exit(1);
        }
    }
#define CHECK(cond) Check((cond), __LINE__)

    bool Same(P::Pixel a, P::Pixel b)
    {
        return a.r == b.r && a.g == b.g && a.b == b.b && a.opacity == b.opacity;
    }

    unsigned Different(const P::Image& a, const P::Image& b)
    {
        CHECK(a.width == b.width && a.height == b.height && a.pixels.size() == b.pixels.size());
        unsigned changed = 0;
        for (std::size_t i = 0; i < a.pixels.size(); ++i)
            changed += !Same(a.pixels[i], b.pixels[i]);
        return changed;
    }

    void OpticalParity(const P::Request& r, const P::Image& frame)
    {
        // The exact centre pixel looks along +Z. Independently use the full
        // scalar ray adapter on the same interval, equal-size steps, and
        // black background; compositing must match all three shared samples.
        const N::GlowingNebula nebula;
        const V::Ray ray{{0, 0, -144}, {0, 0, 1}};
        const auto centre = frame.pixels[(r.height / 2) * r.width + r.width / 2];
        for (auto channel : {N::ColorChannel::Red, N::ColorChannel::Green, N::ColorChannel::Blue})
        {
            VolumeOptics::Result optics;
            const auto sample = [&](UnifiedField::Vec3 p) { return nebula.Evaluate(p).Optical(channel); };
            CHECK(V::Integrate(ray, {110, 178}, {68.0 / r.samplesPerRay, r.samplesPerRay, 0}, sample, 0, optics)
                  == V::Status::Ok);
            const float color = channel == N::ColorChannel::Red ? centre.r :
                channel == N::ColorChannel::Green ? centre.g : centre.b;
            CHECK(std::abs(color - optics.mediumRadiance) < 2e-7);
            CHECK(std::abs(centre.opacity - (1 - optics.transmittance)) < 1e-7);
        }
    }

    void Image()
    {
        P::Request r;
        r.width = 41;
        r.height = 31;
        r.samplesPerRay = 32;
        r.revision = 9;
        P::Image frame, second;
        CHECK(P::Build(r, frame) == Status::Ok);
        CHECK(frame.width == 41 && frame.height == 31 && frame.revision == 9 && frame.pixels.size() == 41*31);
        CHECK(frame.sampleEvaluations <= r.width*r.height*r.samplesPerRay);
        CHECK(frame.sampleEvaluations == frame.intersectedRays * r.samplesPerRay);
        CHECK(Same(frame.pixels.front(), {}));
        CHECK(Same(frame.pixels[r.width - 1], {}));
        CHECK(Same(frame.pixels.back(), {}));

        float maxGreen = 0, maxOpacity = 0;
        unsigned lit = 0;
        for (const auto pixel : frame.pixels)
        {
            CHECK(pixel.r >= 0 && pixel.r <= 3 && pixel.g >= 0 && pixel.g <= 3 &&
                  pixel.b >= 0 && pixel.b <= 3 && pixel.opacity >= 0 && pixel.opacity <= 1);
            maxGreen = (std::max)(maxGreen, pixel.g);
            maxOpacity = (std::max)(maxOpacity, pixel.opacity);
            lit += pixel.g > 0.03;
        }
        CHECK(maxGreen > 0.45f && maxOpacity > 0.83f);
        CHECK(lit > 250 && lit < 990);
        OpticalParity(r, frame);
        CHECK(P::Build(r, second) == Status::Ok && Different(frame, second) == 0);
        CHECK(frame.sampleEvaluations == second.sampleEvaluations);

        auto changed = r;
        changed.seed += 17;
        CHECK(P::Build(changed, second) == Status::Ok && Different(frame, second) > 250);
        changed = r;
        changed.projection = P::Projection::Perspective;
        changed.yawRadians = 0.6;
        changed.pitchRadians = 0.4;
        CHECK(P::Build(changed, second) == Status::Ok && Different(frame, second) > 250);
        CHECK(Same(second.pixels.front(), {}) && Same(second.pixels.back(), {}));
        changed = r;
        changed.halfExtentMetres = {62, 22, 46};
        changed.pitchRadians = 1.57079632679489661923; // +Y pole, no cross-product singularity.
        CHECK(P::Build(changed, second) == Status::Ok && Different(frame, second) > 250);
        CHECK(Same(second.pixels.front(), {}) && Same(second.pixels.back(), {}));
        changed = r;
        changed.emissionIntensity = 0;
        CHECK(P::Build(changed, second) == Status::Ok);
        for (std::size_t k = 0; k < frame.pixels.size(); ++k)
        {
            const auto dark = second.pixels[k];
            CHECK(dark.r == 0 && dark.g == 0 && dark.b == 0 && dark.opacity == frame.pixels[k].opacity);
        }
        std::printf("field_volume_preview: %u active px, max green %.4f, max opacity %.4f, %u field evaluations\n",
                    lit, maxGreen, maxOpacity, frame.sampleEvaluations);
    }

    void FailuresAndDisplay()
    {
        P::Request r;
        r.width = r.height = 17;
        r.samplesPerRay = 16;
        r.revision = 8;
        P::Image image;
        CHECK(P::Build(r, image) == Status::Ok);
        const auto prior = image;
        r.revision = 9;
        unsigned calls = 0;
        const auto cancel = [&](std::uint64_t rev) {
            CHECK(rev == 9);
            return ++calls > 17;
        };
        CHECK(P::Build(r, cancel, image) == Status::Cancelled && calls == 18);
        CHECK(Different(prior, image) == 0 && image.revision == 8);
        calls = 0;
        const unsigned finalCheck = 2u + r.height * ((r.width + 7u) / 8u);
        const auto late = [&](std::uint64_t rev) { return rev != 9 || ++calls >= finalCheck; };
        CHECK(P::Build(r, late, image) == Status::Cancelled && calls == finalCheck);
        CHECK(Different(prior, image) == 0 && image.revision == 8);
        const auto small = r;
        r.width = P::MaxDimension + 1;
        CHECK(P::Build(r, image) == Status::LimitExceeded);
        r.width = r.height = P::MaxDimension;
        r.samplesPerRay = P::MaxSamplesPerRay;
        CHECK(P::Build(r, image) == Status::LimitExceeded);
        r = small;
        r.halfExtentMetres = {0, 30, 34};
        CHECK(P::Build(r, image) == Status::InvalidRequest);
        r = small;
        r.pitchRadians = 3.141592653;
        CHECK(P::Build(r, image) == Status::InvalidRequest);
        CHECK(Different(prior, image) == 0 && image.revision == 8);

        P::DisplayImage display, brighter;
        CHECK(P::MakeDisplay(image, 0, display) == Status::Ok);
        CHECK(P::MakeDisplay(image, 2, brighter) == Status::Ok);
        const auto middle = display.pixels.size() / 2;
        CHECK(display.revision == image.revision && display.pixels.size() == image.pixels.size());
        CHECK(display.pixels.front().r == 0 && display.pixels.front().g == 0 && display.pixels.front().b == 0);
        CHECK(display.pixels.front().a == 255 && display.pixels[middle].a == 255);
        CHECK(brighter.pixels[middle].g > display.pixels[middle].g);
        const auto good = display.pixels[middle];
        CHECK(P::MakeDisplay(image, -10, display) == Status::InvalidRequest);
        auto invalid = image;
        invalid.pixels[0].r = std::numeric_limits<float>::quiet_NaN();
        CHECK(P::MakeDisplay(invalid, 0, display) == Status::InvalidSample);
        CHECK(display.pixels[middle].g == good.g);
        CHECK(Different(prior, image) == 0);
    }
}

int main()
{
    Image();
    FailuresAndDisplay();
    std::printf("field_volume_preview: %u checks passed\n", checks);
}
