#pragma once

#include "fieldvolumepresets.h"

#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace UnifiedField::FieldVolumeAsset
{
    inline constexpr std::size_t MaxRecipeBytes = 512;
    // This ID refers to the original GlowingNebula evaluator, including its
    // seed-to-density mapping. A future algorithm needs a new ID; keep the
    // original evaluator for this ID or report it as unsupported.
    inline constexpr std::string_view ModelId = "glowing_nebula_v1";

    // Standalone procedural authoring data in a local metre frame. Half extent
    // is the physical ellipsoid radius along each axis, not a viewport crop
    // or a post-render zoom. Centre/placement belong to a future scene owner.
    // View orientation, exposure, quality, and generated images are not assets.
    struct Recipe
    {
        std::uint32_t seed = 23u;
        Vec3 halfExtentMetres{48.0, 30.0, 34.0};
        double emissionIntensity = 1.0;
    };

    enum class Status { Ok, FileLimit, UnsupportedVersion, UnsupportedModel, Malformed, InvalidParameters };

    inline FieldVolumePresets::NebulaSettings ModelSettings(const Recipe& recipe) noexcept
    {
        return {{}, recipe.halfExtentMetres, recipe.seed, recipe.emissionIntensity};
    }

    inline bool Validate(const Recipe& recipe) noexcept
    {
        return FieldVolumePresets::GlowingNebula(ModelSettings(recipe)).IsValid();
    }

    namespace Detail
    {
        inline constexpr std::string_view Magic = "RP_FIELD_VOLUME ";
        inline constexpr std::string_view Version = "1";
        inline constexpr std::array<std::string_view, 4> Keys{
            "model ", "seed ", "half_extent_metres ", "emission_intensity "};

        inline std::string_view Value(std::string_view& text, std::string_view key) noexcept
        {
            const auto end = text.find('\n');
            auto line = text.substr(0, end);
            text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
            if (end != std::string_view::npos && !line.empty() && line.back() == '\r')
                line.remove_suffix(1);
            if (line.compare(0, key.size(), key) != 0)
                return {};
            line.remove_prefix(key.size());
            return line;
        }

        template<class T>
        inline bool Number(std::string_view token, T& out) noexcept
        {
            if (token.empty())
                return false;
            const char* end = token.data() + token.size();
            const auto parsed = std::from_chars(token.data(), end, out);
            return parsed.ec == std::errc{} && parsed.ptr == end;
        }

        inline bool Extent(std::string_view token, Vec3& out) noexcept
        {
            const auto readAndAdvance = [&](double& value) {
                const auto delimiter = token.find(' ');
                if (delimiter == std::string_view::npos || !Number(token.substr(0, delimiter), value))
                    return false;
                token.remove_prefix(delimiter + 1);
                return true;
            };
            return readAndAdvance(out.x) && readAndAdvance(out.y) && Number(token, out.z);
        }

        template<class T>
        inline bool Write(std::string& text, T value)
        {
            std::array<char, 64> buffer;
            const auto result = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value);
            if (result.ec != std::errc{})
                return false;
            text.append(buffer.data(), result.ptr);
            return true;
        }
    }

    // Bounded ASCII with fixed record order; accepts LF or CRLF. No comments,
    // paths, duplicate keys, or implicit numeric conversion of the model ID.
    // Malformed numbers (including overflow and underflow) and unsupported
    // schema/models leave the caller's active asset untouched.
    inline Status Parse(std::string_view text, Recipe& out) noexcept
    {
        if (text.size() > MaxRecipeBytes)
            return Status::FileLimit;
        const auto version = Detail::Value(text, Detail::Magic);
        unsigned parsedVersion;
        if (!Detail::Number(version, parsedVersion) || (version.size() > 1 && version.front() == '0'))
            return Status::Malformed;
        if (version != Detail::Version)
            return Status::UnsupportedVersion;

        const auto model = Detail::Value(text, Detail::Keys[0]);
        if (model.empty())
            return Status::Malformed;
        for (const char c : model)
            if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'))
                return Status::Malformed;
        if (model != ModelId)
            return Status::UnsupportedModel;

        Recipe value;
        if (!Detail::Number(Detail::Value(text, Detail::Keys[1]), value.seed) ||
            !Detail::Extent(Detail::Value(text, Detail::Keys[2]), value.halfExtentMetres) ||
            !Detail::Number(Detail::Value(text, Detail::Keys[3]), value.emissionIntensity) || !text.empty())
            return Status::Malformed;
        if (!Validate(value))
            return Status::InvalidParameters;
        out = value;
        return Status::Ok;
    }

    inline bool Serialize(const Recipe& recipe, std::string& out)
    {
        if (!Validate(recipe))
            return false;
        std::string text(Detail::Magic);
        text.append(Detail::Version);
        text.push_back('\n');
        text.append(Detail::Keys[0]);
        text.append(ModelId);
        text.push_back('\n');
        text.append(Detail::Keys[1]);
        if (!Detail::Write(text, recipe.seed))
            return false;
        text.push_back('\n');
        text.append(Detail::Keys[2]);
        if (!Detail::Write(text, recipe.halfExtentMetres.x))
            return false;
        text.push_back(' ');
        if (!Detail::Write(text, recipe.halfExtentMetres.y))
            return false;
        text.push_back(' ');
        if (!Detail::Write(text, recipe.halfExtentMetres.z))
            return false;
        text.push_back('\n');
        text.append(Detail::Keys[3]);
        if (!Detail::Write(text, recipe.emissionIntensity == 0.0 ? 0.0 : recipe.emissionIntensity))
            return false;
        text.push_back('\n');
        if (text.size() > MaxRecipeBytes)
            return false;
        out = std::move(text);
        return true;
    }
}
