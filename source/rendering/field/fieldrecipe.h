#pragma once

#include "fieldpresets.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <limits>
#include <numbers>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace FieldRecipes
{
    using FieldPresets::Preset;

    inline constexpr std::size_t MaxRecipeBytes = 1024;
    inline constexpr int MinCells = 16, MaxCells = 48;
    inline constexpr double MinScale = 0.25, MaxScale = 4.0;
    inline constexpr double MinYawDegrees = -180.0, MaxYawDegrees = 180.0;
    inline constexpr double MinIsoOffset = -0.2, MaxIsoOffset = 0.2;

    // Only authoring parameters. Baked vertices, scene position and streaming planet state are not recipe data.
    struct Recipe
    {
        Preset Shape = Preset::RoundedArch;
        int Resolution = 24;
        double Scale = 1.0;
        double YawDegrees = 0.0;
        double IsoOffset = 0.0; // Sample-space threshold, before scaling; positive expands the solid.

        bool operator==(const Recipe&) const = default;
    };

    enum class ParseStatus { Ok, TooLarge, Malformed, UnsupportedVersion, InvalidParameters };

    inline constexpr std::string_view Slug(Preset preset)
    {
        switch (preset)
        {
        case Preset::RoundedArch: return "rounded_arch";
        case Preset::CarvedRock: return "carved_rock";
        case Preset::OrganicRing: return "organic_ring";
        case Preset::ProceduralCave: return "procedural_cave";
        case Preset::FloatingIsland: return "floating_island";
        case Preset::WeatheredRock: return "weathered_rock";
        default: return {};
        }
    }

    inline bool Validate(const Recipe& recipe)
    {
        // Bounds comparisons also reject NaN and both infinities.
        return !Slug(recipe.Shape).empty() && recipe.Resolution >= MinCells && recipe.Resolution <= MaxCells &&
               recipe.Scale >= MinScale && recipe.Scale <= MaxScale &&
               recipe.YawDegrees >= MinYawDegrees && recipe.YawDegrees <= MaxYawDegrees &&
               recipe.IsoOffset >= MinIsoOffset && recipe.IsoOffset <= MaxIsoOffset;
    }

    namespace Detail
    {
        inline constexpr std::string_view Magic = "RP_FIELD_RECIPE ";
        inline constexpr std::array<std::string_view, 5> Keys{"preset ", "cells ", "scale ", "yaw_deg ", "iso_offset "};

        inline std::string_view Line(std::string_view& remaining)
        {
            const auto eol = remaining.find('\n');
            auto line = remaining.substr(0, eol);
            remaining.remove_prefix(eol == std::string_view::npos ? remaining.size() : eol + 1);
            if (!line.empty() && line.back() == '\r')
                line.remove_suffix(1);
            return line;
        }

        inline std::string_view ReadValue(std::string_view& remaining, std::string_view key)
        {
            auto line = Line(remaining);
            if (!line.starts_with(key))
                return {};
            line.remove_prefix(key.size());
            return line;
        }

        template <class Number> bool ReadNumber(std::string_view text, Number& out)
        {
            if (text.empty())
                return false;
            const auto end = text.data() + text.size();
            const auto result = std::from_chars(text.data(), end, out);
            return result.ec == std::errc{} && result.ptr == end;
        }

        template <class Number> bool WriteNumber(std::string& text, std::string_view key, Number value)
        {
            std::array<char, 64> buffer;
            const auto result = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value);
            if (result.ec != std::errc{})
                return false;
            text.append(key);
            text.append(buffer.data(), result.ptr);
            text.push_back('\n');
            return true;
        }
    }

    // The output is atomic with respect to parser failure: no active editor state is changed.
    inline ParseStatus Parse(std::string_view text, Recipe& out)
    {
        if (text.size() > MaxRecipeBytes)
            return ParseStatus::TooLarge;
        const auto version = Detail::ReadValue(text, Detail::Magic);
        if (version.empty())
            return ParseStatus::Malformed;
        if (version != "1")
            return ParseStatus::UnsupportedVersion;

        const auto slug = Detail::ReadValue(text, Detail::Keys[0]);
        if (slug.empty())
            return ParseStatus::Malformed;
        auto preset = Preset::Count;
        for (int i = 0; i < static_cast<int>(Preset::Count); ++i)
        {
            const auto candidate = static_cast<Preset>(i);
            if (slug == Slug(candidate))
            {
                preset = candidate;
                break;
            }
        }
        Recipe recipe{preset};
        if (!Detail::ReadNumber(Detail::ReadValue(text, Detail::Keys[1]), recipe.Resolution) ||
            !Detail::ReadNumber(Detail::ReadValue(text, Detail::Keys[2]), recipe.Scale) ||
            !Detail::ReadNumber(Detail::ReadValue(text, Detail::Keys[3]), recipe.YawDegrees) ||
            !Detail::ReadNumber(Detail::ReadValue(text, Detail::Keys[4]), recipe.IsoOffset) || !text.empty())
            return ParseStatus::Malformed;
        if (!Validate(recipe))
            return ParseStatus::InvalidParameters;
        out = recipe;
        return ParseStatus::Ok;
    }

    inline bool Serialize(const Recipe& recipe, std::string& out)
    {
        if (!Validate(recipe))
            return false;
        std::string text(Detail::Magic);
        text.append("1\n");
        text.append(Detail::Keys[0]);
        text.append(Slug(recipe.Shape));
        text.push_back('\n');
        if (!Detail::WriteNumber(text, Detail::Keys[1], recipe.Resolution) ||
            !Detail::WriteNumber(text, Detail::Keys[2], recipe.Scale) ||
            !Detail::WriteNumber(text, Detail::Keys[3], recipe.YawDegrees) ||
            !Detail::WriteNumber(text, Detail::Keys[4], recipe.IsoOffset))
            return false;
        out = std::move(text);
        return true;
    }

    class Evaluator
    {
      public:
        explicit Evaluator(const Recipe& recipe)
            : m_Recipe(recipe), m_Valid(Validate(recipe))
        {
            if (m_Valid && recipe.YawDegrees != 0.0)
            {
                const auto radians = (std::numbers::pi / 180.0) * recipe.YawDegrees;
                m_Cos = std::cos(radians);
                m_Sin = std::sin(radians);
            }
        }

        UnifiedField::Sample LocalSample(UnifiedField::Vec3 p) const
        {
            if (!m_Valid)
                return {};
            const auto sample = FieldPresets::Evaluate(m_Recipe.Shape, p);
            if (m_Recipe.IsoOffset == 0.0 || !sample.IsValid())
                return sample;
            // Shifting the composed field's isovalue is not a proven signed distance.
            return UnifiedField::Sample::Implicit(sample.value - m_Recipe.IsoOffset, sample.material);
        }

        UnifiedField::Sample WorldSample(UnifiedField::Vec3 p) const
        {
            if (!m_Valid)
                return {};
            const double x = p.x / m_Recipe.Scale;
            const double z = p.z / m_Recipe.Scale;
            auto sample = LocalSample({x * m_Cos - z * m_Sin, p.y / m_Recipe.Scale, x * m_Sin + z * m_Cos});
            sample.value *= m_Recipe.Scale;
            return sample;
        }

        FieldSurface::Grid LocalGrid() const
        {
            if (!m_Valid)
                return {};
            const unsigned cells = static_cast<unsigned>(m_Recipe.Resolution);
            const double pad = (std::max)(0.0, m_Recipe.IsoOffset);
            return {{FieldPresets::MinX - pad, FieldPresets::MinY - pad, FieldPresets::MinZ - pad},
                    {FieldPresets::MaxX + pad, FieldPresets::MaxY + pad, FieldPresets::MaxZ + pad}, cells, cells, cells};
        }

        FieldSurface::Grid WorldBounds() const
        {
            auto bounds = LocalGrid();
            if (!m_Valid)
                return bounds;
            const double c = std::abs(m_Cos), s = std::abs(m_Sin), scale = m_Recipe.Scale;
            const double x = (bounds.max.x * c + bounds.max.z * s) * scale;
            const double z = (bounds.max.x * s + bounds.max.z * c) * scale;
            bounds.min = {-x, bounds.min.y * scale, -z};
            bounds.max = {x, bounds.max.y * scale, z};
            return bounds;
        }

        FieldSurface::Vec3 Rotate(FieldSurface::Vec3 p) const
        {
            return {p.x * m_Cos + p.z * m_Sin, p.y, -p.x * m_Sin + p.z * m_Cos};
        }

      private:
        Recipe m_Recipe;
        bool m_Valid = false;
        double m_Cos = 1.0;
        double m_Sin = 0.0;
    };

    inline FieldSurface::Status Build(const Recipe& recipe, FieldSurface::Mesh& mesh)
    {
        if (!Validate(recipe))
        {
            mesh = {};
            return FieldSurface::Status::InvalidGrid;
        }
        const Evaluator eval(recipe);
        const auto status = FieldSurface::Extract(eval.LocalGrid(), [&eval](FieldSurface::Vec3 p) {
            const auto sample = eval.LocalSample({p.x, p.y, p.z});
            return sample.IsValid() ? sample.value : std::numeric_limits<double>::quiet_NaN();
        }, mesh);
        if (status == FieldSurface::Status::Ok && (recipe.Scale != 1.0 || recipe.YawDegrees != 0.0))
        {
            // Preserve local lattice resolution and rotate the final surface rather than oversampling the rotated box.
            for (auto& vertex : mesh.vertices)
            {
                const auto p = eval.Rotate(vertex.position);
                vertex.position = {p.x * recipe.Scale, p.y * recipe.Scale, p.z * recipe.Scale};
                vertex.normal = eval.Rotate(vertex.normal);
            }
        }
        return status;
    }
}
