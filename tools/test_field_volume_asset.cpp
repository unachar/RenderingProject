#include "../source/rendering/field/fieldvolumeasset.h"
#include "../source/rendering/field/fieldvolumepreview.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <locale>
#include <string>
#include <string_view>

namespace
{
    namespace A = UnifiedField::FieldVolumeAsset;
    namespace P = UnifiedField::FieldVolumePreview;
    using A::Status;

    unsigned checks = 0;
    void Check(bool ok, int line)
    {
        ++checks;
        if (!ok)
        {
            std::fprintf(stderr, "field_volume_asset: check at line %d failed\n", line);
            std::exit(1);
        }
    }
#define CHECK(ok) Check((ok), __LINE__)

    constexpr std::string_view Expected =
        "RP_FIELD_VOLUME 1\n"
        "model glowing_nebula_v1\n"
        "seed 23\n"
        "half_extent_metres 48 30 34\n"
        "emission_intensity 1\n";

    bool Same(const A::Recipe& a, const A::Recipe& b)
    {
        return a.seed == b.seed && a.halfExtentMetres.x == b.halfExtentMetres.x &&
               a.halfExtentMetres.y == b.halfExtentMetres.y && a.halfExtentMetres.z == b.halfExtentMetres.z &&
               a.emissionIntensity == b.emissionIntensity;
    }

    struct CommaDecimal : std::numpunct<char>
    {
        char do_decimal_point() const override { return ','; }
    };

    void CanonicalAndBounds()
    {
        A::Recipe model;
        std::string text;
        CHECK(A::ModelId == "glowing_nebula_v1");
        CHECK(A::Serialize(model, text) && text == Expected);
        CHECK(text.size() < A::MaxRecipeBytes);
        auto reconstructed = A::Recipe{0, {1, 2, 3}, 0.25};
        CHECK(A::Parse(text, reconstructed) == Status::Ok && Same(model, reconstructed));
        CHECK(A::Parse(text.substr(0, text.size() - 1), reconstructed) == Status::Ok && Same(model, reconstructed));

        std::string crlf;
        for (const char ch : text)
        {
            if (ch == '\n')
                crlf += '\r';
            crlf += ch;
        }
        CHECK(A::Parse(crlf, reconstructed) == Status::Ok && Same(model, reconstructed));
        CHECK(A::Serialize(reconstructed, crlf) && crlf == Expected);

        // Serializer must not inherit a comma decimal or UI float quantization.
        const auto previous = std::locale::global(std::locale(std::locale::classic(), new CommaDecimal));
        model = {(std::numeric_limits<std::uint32_t>::max)(), {48.12345678901235, 25.500000000000004, 8192}, 0.875};
        CHECK(A::Serialize(model, text));
        CHECK(text.find(',') == std::string::npos && text.find("0.875") != std::string::npos);
        CHECK(A::Parse(text, reconstructed) == Status::Ok && Same(model, reconstructed));
        std::locale::global(previous);

        model = {0, {0.5, 0.5, 0.5}, std::numeric_limits<double>::denorm_min()};
        CHECK(A::Serialize(model, text));
        CHECK(A::Parse(text, reconstructed) == Status::Ok && Same(model, reconstructed));
        model.emissionIntensity = 8;
        CHECK(A::Serialize(model, text));
        CHECK(A::Parse(text, reconstructed) == Status::Ok && Same(model, reconstructed));

        const auto prior = text;
        model.halfExtentMetres.z = std::nextafter(0.5, 0.);
        CHECK(!A::Serialize(model, text) && text == prior);
        model.halfExtentMetres.z = std::numeric_limits<double>::quiet_NaN();
        CHECK(!A::Serialize(model, text) && text == prior);
        model.halfExtentMetres.z = 16;
        model.emissionIntensity = std::nextafter(8.0, 9.0);
        CHECK(!A::Serialize(model, text) && text == prior);
    }

    void InvalidData()
    {
        const A::Recipe sentinel{82613, {42.2, 80.5, 0.5}, 3.25};
        auto out = sentinel;
        auto reject = [&](std::string_view text, Status expected)
        {
            CHECK(A::Parse(text, out) == expected);
            CHECK(Same(out, sentinel));
        };
        const auto with = [](std::string_view needle, std::string_view replacement)
        {
            std::string edited(Expected);
            const auto found = edited.find(needle);
            CHECK(found != std::string::npos);
            edited.replace(found, needle.size(), replacement);
            return edited;
        };

        reject(std::string(A::MaxRecipeBytes + 1, ' '), Status::FileLimit);
        reject({}, Status::Malformed);
        reject(with("RP_FIELD_VOLUME 1", "RP_FIELD_RECIPE 1"), Status::Malformed);
        reject(with("RP_FIELD_VOLUME 1", "RP_FIELD_VOLUME 2"), Status::UnsupportedVersion);
        reject(with("glowing_nebula_v1", "glowing_nebula_v2"), Status::UnsupportedModel);
        reject(with("glowing_nebula_v1", "glowing_nebula"), Status::UnsupportedModel);
        reject(with("seed 23", "seed 4294967296"), Status::Malformed);
        reject(with("seed 23", "seed -1"), Status::Malformed);
        reject(with("seed 23", "seed +23"), Status::Malformed);
        reject(with("seed 23", "seed  23"), Status::Malformed);
        reject(with("seed 23", "seed\t23"), Status::Malformed);
        reject(with("48 30 34", "48  30 34"), Status::Malformed);
        reject(with("48 30 34", "48\t30 34"), Status::Malformed);
        reject(with("48 30 34", "48 30 34 "), Status::Malformed);
        reject(with("48 30 34", "48 30"), Status::Malformed);
        reject(with("48 30 34", "48 30 34 1"), Status::Malformed);
        reject(with("48 30 34", "48 30 0.499999999"), Status::InvalidParameters);
        reject(with("48 30 34", "48 30 8192.001"), Status::InvalidParameters);
        reject(with("48 30 34", "48 30 nan"), Status::InvalidParameters);
        reject(with("48 30 34", "48 30 inf"), Status::InvalidParameters);
        reject(with("emission_intensity 1", "emission_intensity -1"), Status::InvalidParameters);
        reject(with("emission_intensity 1", "emission_intensity 1e999"), Status::Malformed);
        reject(with("emission_intensity 1", "emission_intensity 1e-999"), Status::Malformed);
        reject(with("emission_intensity 1", "emission_intensity 1,25"), Status::Malformed);
        reject(with("emission_intensity 1", std::string_view("emission_intensity 1\0tag", 24)), Status::Malformed);
        reject(std::string(Expected) + "display_exposure_ev 2\n", Status::Malformed);
        reject(std::string(Expected) + "yaw_rad 0.4\n", Status::Malformed);
        reject(std::string(Expected) + "seed 123\n", Status::Malformed);
        reject(std::string(Expected) + "\n", Status::Malformed);
    }

    void MatchImages(const P::Image& a, const P::Image& b)
    {
        CHECK(a.width == b.width && a.height == b.height && a.revision == b.revision &&
              a.sampleEvaluations == b.sampleEvaluations && a.pixels.size() == b.pixels.size());
        for (std::size_t i = 0; i < a.pixels.size(); ++i)
        {
            const auto x = a.pixels[i], y = b.pixels[i];
            CHECK(x.r == y.r && x.g == y.g && x.b == y.b && x.opacity == y.opacity);
        }
    }

    P::Request Physical(P::Request view, const A::Recipe& recipe)
    {
        const auto settings = A::ModelSettings(recipe);
        CHECK(settings.centre.x == 0 && settings.centre.y == 0 && settings.centre.z == 0);
        view.seed = settings.seed;
        view.halfExtentMetres = settings.halfExtentMetres;
        view.emissionIntensity = settings.emissionIntensity;
        return view;
    }

    void VersionFingerprint()
    {
        // Guard baked V1 reference numbers measured from the originally
        // shipped sampler, not just current code compared against itself.
        A::Recipe versioned;
        CHECK(A::Parse(Expected, versioned) == Status::Ok);
        P::Request sample;
        sample.width = 41;
        sample.height = 31;
        sample.samplesPerRay = 32;
        P::Image image;
        CHECK(P::Build(Physical(sample, versioned), image) == P::Status::Ok);
        float maxGreen = 0, maxOpacity = 0;
        unsigned active = 0;
        for (const auto& p : image.pixels)
        {
            maxGreen = (std::max)(maxGreen, p.g);
            maxOpacity = (std::max)(maxOpacity, p.opacity);
            active += p.g > 0.03f;
        }
        // Allow small math-library differences, not an unversioned look change.
        CHECK(std::abs(maxGreen - 1.1298f) < 1.5e-4f);
        CHECK(std::abs(maxOpacity - 0.9592f) < 1.5e-4f);
        CHECK(active == 297);
    }

    void ImageReplay()
    {
        P::Request view;
        view.width = 31;
        view.height = 23;
        view.samplesPerRay = 16;
        view.revision = 91;
        view.yawRadians = 0.3;
        view.pitchRadians = -0.25;
        view.projection = P::Projection::Perspective;

        P::Image original, restored, customized;
        A::Recipe loaded;
        CHECK(A::Parse(Expected, loaded) == Status::Ok);
        // The previously shipped preview defaults do not depend on the file.
        CHECK(P::Build(view, original) == P::Status::Ok);
        CHECK(P::Build(Physical(view, loaded), restored) == P::Status::Ok);
        MatchImages(original, restored);
        const A::Recipe author{348939, {32.250000001, 12.125, 29.625}, 2.333333333333333};
        CHECK(P::Build(Physical(view, author), customized) == P::Status::Ok);
        std::string text;
        CHECK(A::Serialize(author, text));
        CHECK(A::Parse(text, loaded) == Status::Ok);
        CHECK(P::Build(Physical(view, loaded), restored) == P::Status::Ok);
        MatchImages(customized, restored);
        CHECK(restored.revision == view.revision && restored.sampleEvaluations > 0);
        CHECK(restored.pixels[restored.pixels.size() / 2].g != original.pixels[original.pixels.size() / 2].g);
        std::printf("field_volume_asset: %zu pixels reproduced for default and authored recipes\n", original.pixels.size());
    }
}

int main()
{
    CanonicalAndBounds();
    InvalidData();
    VersionFingerprint();
    ImageReplay();
    std::printf("field_volume_asset: %u checks passed\n", checks);
}
