#include "materialasset.h"
#include <json/json.h>
#include <charconv>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <string_view>
#ifdef _WIN32
#include <windows.h>
#endif

std::string FormatAssetHandle(AssetHandle handle)
{
    std::ostringstream output;
    output << "guid:" << std::hex << std::setw(16) << std::setfill('0') << handle;
    return output.str();
}

AssetHandle ParseAssetHandle(const std::string& text)
{
    return ParseAssetHandle(text.data(), text.data() + text.size());
}

AssetHandle ParseAssetHandle(const char* first, const char* last)
{
    if (last - first != 21 || std::string_view(first, 5) != "guid:")
    {
        return 0;
    }
    AssetHandle handle = 0;
    const auto result = std::from_chars(first + 5, last, handle, 16);
    if (result.ec != std::errc{} || result.ptr != last)
    {
        return 0;
    }
    return handle;
}

bool WriteAssetFile(const std::filesystem::path& path, const std::string& contents, std::string& error)
{
    error.clear();
    auto temporary = path;
    temporary += ".tmp";
    {
        std::ofstream stream(temporary, std::ios::binary | std::ios::trunc);
        stream.write(contents.data(), static_cast<std::streamsize>(contents.size()));
        stream.flush();
        if (!stream)
        {
            error = "Failed to write " + path.generic_string();
            return false;
        }
    }
#ifdef _WIN32
    if (!MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    {
        error = "Failed to replace " + path.generic_string() + " (" + std::to_string(GetLastError()) + ")";
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
        return false;
    }
#else
    std::error_code filesystemError;
    std::filesystem::rename(temporary, path, filesystemError);
    if (filesystemError)
    {
        error = "Failed to replace " + path.generic_string() + ": " + filesystemError.message();
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
        return false;
    }
#endif
    return true;
}

bool MaterialSerializer::Validate(const MaterialAssetData& material, std::string& error)
{
    error.clear();
    if (material.ShadingModel > MaterialAssetData::MaxShadingModel)
    {
        error = "Invalid shadingModel property";
        return false;
    }
    if (material.ToonShading > 4)
    {
        error = "Invalid toonShading property";
        return false;
    }
    auto range = [&](float value, float minimum, float maximum, const char* property) {
        if (!std::isfinite(value) || value < minimum || value > maximum)
        {
            error = std::string("Invalid ") + property;
            return false;
        }
        return true;
    };
    for (float channel : material.BaseColor)
    {
        if (!range(channel, 0, 1, "baseColor"))
        {
            return false;
        }
    }
    for (float channel : material.EmissiveColor)
    {
        if (!range(channel, 0, 65504, "emissiveColor"))
        {
            return false;
        }
    }
    if (!range(material.ToonShadowThreshold, 0, 1, "toonShadowThreshold") ||
        !range(material.ToonShadowSoftness, 0.001f, 1, "toonShadowSoftness") ||
        !range(material.ToonShadowStrength, 0, 1, "toonShadowStrength") ||
        !range(material.Metallic, 0, 1, "metallic") || !range(material.Roughness, 0, 1, "roughness") ||
        !range(material.DisplacementScale, -100, 100, "displacementScale") ||
        !range(material.DisplacementScroll[0], -10, 10, "displacementScrollU") ||
        !range(material.DisplacementScroll[1], -10, 10, "displacementScrollV") ||
        !range(material.ParallaxDepth, 0, 0.2f, "parallaxDepth") ||
        !range(material.ParallaxSteps, 8, 1024, "parallaxSteps") || !range(material.NormalScale, 0, 8, "normalScale") ||
        !range(material.AOStrength, 0, 1, "aoStrength") ||
        !range(material.EmissiveIntensity, 0, 65504, "emissiveIntensity") ||
        !range(material.AlphaCutoff, 0, 1, "alphaCutoff") || !range(material.ShadowCutoff, 0, 1, "shadowCutoff") ||
        !range(material.IOR, 1, 10, "ior") || !range(material.Transmission, 0, 1, "transmission") ||
        !range(material.TransmissionRoughness, 0, 1, "transmissionRoughness") ||
        !range(material.Thickness, 0, 65504, "thickness") || !range(material.ShadingStrength, 0, 1, "shadingStrength"))
    {
        return false;
    }
    for (float channel : material.AbsorptionCoefficient)
    {
        if (!range(channel, 0, 65504, "absorptionCoefficient"))
        {
            return false;
        }
    }
    if (material.Surface > MaterialSurface::Transparent || material.Cull > MaterialCull::Front ||
        material.ShadowMode > MaterialShadowMode::Auto)
    {
        error = "Unsupported render state";
        return false;
    }
    return true;
}

namespace
{
    constexpr const char* textureNames[] = {"baseColor", "normal", "metallicRoughness", "ao", "emissive", "height"};

    bool ReadFloat(const Json::Value& object, const char* name, float& value, std::string& error)
    {
        if (!object.isMember(name))
        {
            return true;
        }
        if (!object[name].isNumeric())
        {
            error = std::string("Invalid ") + name + " property";
            return false;
        }
        value = object[name].asFloat();
        return true;
    }

    template <size_t Count>
    bool ReadColor(const Json::Value& object, const char* name, std::array<float, Count>& color, std::string& error)
    {
        if (!object.isMember(name))
        {
            return true;
        }
        const auto& array = object[name];
        if (!array.isArray() || array.size() != Count)
        {
            error = std::string("Invalid ") + name + " array";
            return false;
        }
        for (Json::ArrayIndex i = 0; i < Count; ++i)
        {
            if (!array[i].isNumeric())
            {
                error = std::string("Invalid ") + name + " channel";
                return false;
            }
            color[i] = array[i].asFloat();
        }
        return true;
    }
}

bool MaterialSerializer::Load(const std::filesystem::path& path, MaterialAssetData& material, std::string& error)
{
    error.clear();
    std::ifstream stream(path, std::ios::binary);
    if (!stream)
    {
        error = "Failed to open " + path.generic_string();
        return false;
    }
    Json::Value root;
    Json::CharReaderBuilder reader;
    reader["rejectDupKeys"] = true;
    reader["failIfExtra"] = true;
    if (!Json::parseFromStream(reader, stream, &root, &error))
    {
        return false;
    }
    if (!root.isObject() || !root["version"].isInt() || root["version"].asInt() != 1)
    {
        error = "Unsupported material version (expected 1)";
        return false;
    }
    if (root.isMember("shader") && root["shader"] != "PBR")
    {
        error = "Only the PBR shader is supported";
        return false;
    }
    MaterialAssetData result;
    if (root.isMember("toonShading"))
    {
        if (!root["toonShading"].isUInt() || root["toonShading"].asUInt() > 4)
        {
            error = "Invalid toonShading property";
            return false;
        }
        result.ToonShading = root["toonShading"].asUInt();
    }
    const auto& parameters = root["parameters"];
    const auto& renderState = root["renderState"];
    const auto& textures = root["textures"];
    for (const char* object : {"parameters", "renderState", "textures"})
    {
        if (root.isMember(object) && !root[object].isObject())
        {
            error = std::string("Invalid ") + object + " object";
            return false;
        }
    }
    if (!ReadFloat(parameters, "toonShadowThreshold", result.ToonShadowThreshold, error) ||
        !ReadFloat(parameters, "toonShadowSoftness", result.ToonShadowSoftness, error) ||
        !ReadFloat(parameters, "toonShadowStrength", result.ToonShadowStrength, error) ||
        !ReadColor(parameters, "baseColor", result.BaseColor, error) ||
        !ReadColor(parameters, "emissiveColor", result.EmissiveColor, error) ||
        !ReadFloat(parameters, "metallic", result.Metallic, error) ||
        !ReadFloat(parameters, "roughness", result.Roughness, error) ||
        !ReadFloat(parameters, "displacementScale", result.DisplacementScale, error) ||
        !ReadFloat(parameters, "displacementScrollU", result.DisplacementScroll[0], error) ||
        !ReadFloat(parameters, "displacementScrollV", result.DisplacementScroll[1], error) ||
        !ReadFloat(parameters, "parallaxDepth", result.ParallaxDepth, error) ||
        !ReadFloat(parameters, "parallaxSteps", result.ParallaxSteps, error) ||
        !ReadFloat(parameters, "normalScale", result.NormalScale, error) ||
        !ReadFloat(parameters, "aoStrength", result.AOStrength, error) ||
        !ReadFloat(parameters, "emissiveIntensity", result.EmissiveIntensity, error) ||
        !ReadFloat(renderState, "alphaCutoff", result.AlphaCutoff, error) ||
        !ReadFloat(renderState, "shadowCutoff", result.ShadowCutoff, error) ||
        !ReadFloat(parameters, "ior", result.IOR, error) ||
        !ReadFloat(parameters, "transmission", result.Transmission, error) ||
        !ReadFloat(parameters, "transmissionRoughness", result.TransmissionRoughness, error) ||
        !ReadFloat(parameters, "thickness", result.Thickness, error) ||
        !ReadFloat(parameters, "shadingStrength", result.ShadingStrength, error) ||
        !ReadColor(parameters, "absorptionCoefficient", result.AbsorptionCoefficient, error))
    {
        return false;
    }
    if (parameters.isMember("shadingModel"))
    {
        if (!parameters["shadingModel"].isUInt() || parameters["shadingModel"].asUInt() > MaterialAssetData::MaxShadingModel)
        {
            error = "Invalid shadingModel property";
            return false;
        }
        result.ShadingModel = parameters["shadingModel"].asUInt();
    }
    if (root.isMember("surfaceType"))
    {
        const auto& surface = root["surfaceType"];
        if (surface == "Masked")
        {
            result.Surface = MaterialSurface::Masked;
        }
        else if (surface == "Transparent")
        {
            result.Surface = MaterialSurface::Transparent;
        }
        else if (surface != "Opaque")
        {
            error = "Unsupported surfaceType";
            return false;
        }
    }
    if (renderState.isMember("shadowMode"))
    {
        const auto& mode = renderState["shadowMode"];
        if (mode == "None")
        {
            result.ShadowMode = MaterialShadowMode::None;
        }
        else if (mode == "AlphaTest")
        {
            result.ShadowMode = MaterialShadowMode::AlphaTest;
        }
        else if (mode == "Opaque")
        {
            result.ShadowMode = MaterialShadowMode::Opaque;
        }
        else if (mode == "Transmittance")
        {
            result.ShadowMode = MaterialShadowMode::Transmittance;
        }
        else if (mode != "Auto")
        {
            error = "Invalid shadowMode";
            return false;
        }
    }
    else if (result.Surface == MaterialSurface::Masked)
    {
        result.ShadowMode = MaterialShadowMode::AlphaTest;
        result.ShadowCutoff = result.AlphaCutoff;
    }
    if (renderState.isMember("cullMode"))
    {
        const auto& cull = renderState["cullMode"];
        if (cull == "None")
        {
            result.Cull = MaterialCull::None;
        }
        else if (cull == "Front")
        {
            result.Cull = MaterialCull::Front;
        }
        else if (cull != "Back")
        {
            error = "Invalid cullMode";
            return false;
        }
    }
    if (renderState.isMember("depthWrite"))
    {
        if (!renderState["depthWrite"].isBool())
        {
            error = "Invalid depthWrite";
            return false;
        }
        result.DepthWrite = renderState["depthWrite"].asBool();
    }
    for (size_t slot = 0; slot < result.Textures.size(); ++slot)
    {
        const auto& reference = textures[textureNames[slot]];
        if (reference.isNull())
        {
            continue;
        }
        if (!reference.isString())
        {
            error = std::string("Invalid texture reference: ") + textureNames[slot];
            return false;
        }
        const auto text = reference.asString();
        result.Textures[slot] = ParseAssetHandle(text);
        if (result.Textures[slot] == 0 && text != FormatAssetHandle(0) && !text.empty())
        {
            error = std::string("Invalid texture GUID: ") + textureNames[slot];
            return false;
        }
    }
    const auto& displacement = textures["displacement"];
    if (!displacement.isNull())
    {
        if (!displacement.isString())
        {
            error = "Invalid displacement texture reference";
            return false;
        }
        const auto text = displacement.asString();
        result.DisplacementMap = ParseAssetHandle(text);
        if (!result.DisplacementMap && !text.empty() && text != FormatAssetHandle(0))
        {
            error = "Invalid displacement texture GUID";
            return false;
        }
    }
    if (!Validate(result, error))
    {
        return false;
    }
    material = result;
    return true;
}

bool MaterialSerializer::Save(const std::filesystem::path& path, const MaterialAssetData& material, std::string& error)
{
    if (!Validate(material, error))
    {
        return false;
    }
    Json::Value root(Json::objectValue);
    root["version"] = 1;
    root["shader"] = "PBR";
    root["toonShading"] = material.ToonShading;
    root["surfaceType"] = "Opaque";
    if (material.Surface == MaterialSurface::Masked)
    {
        root["surfaceType"] = "Masked";
    }
    else if (material.Surface == MaterialSurface::Transparent)
    {
        root["surfaceType"] = "Transparent";
    }
    const char* cullNames[] = {"Back", "None", "Front"};
    auto& state = root["renderState"];
    state["cullMode"] = cullNames[static_cast<size_t>(material.Cull)];
    state["depthWrite"] = material.DepthWrite;
    state["alphaCutoff"] = material.AlphaCutoff;
    const char* shadowNames[] = {"None", "Opaque", "AlphaTest", "Transmittance", "Auto"};
    state["shadowMode"] = shadowNames[static_cast<size_t>(material.ShadowMode)];
    state["shadowCutoff"] = material.ShadowCutoff;
    auto& parameters = root["parameters"];
    parameters["toonShadowThreshold"] = material.ToonShadowThreshold;
    parameters["toonShadowSoftness"] = material.ToonShadowSoftness;
    parameters["toonShadowStrength"] = material.ToonShadowStrength;
    for (float value : material.BaseColor)
    {
        parameters["baseColor"].append(value);
    }
    for (float value : material.EmissiveColor)
    {
        parameters["emissiveColor"].append(value);
    }
    parameters["metallic"] = material.Metallic;
    parameters["ior"] = material.IOR;
    parameters["transmission"] = material.Transmission;
    parameters["transmissionRoughness"] = material.TransmissionRoughness;
    parameters["thickness"] = material.Thickness;
    parameters["shadingModel"] = material.ShadingModel;
    parameters["shadingStrength"] = material.ShadingStrength;
    for (float value : material.AbsorptionCoefficient)
    {
        parameters["absorptionCoefficient"].append(value);
    }
    parameters["roughness"] = material.Roughness;
    parameters["parallaxDepth"] = material.ParallaxDepth;
    parameters["displacementScale"] = material.DisplacementScale;
    parameters["displacementScrollU"] = material.DisplacementScroll[0];
    parameters["displacementScrollV"] = material.DisplacementScroll[1];
    if (material.DisplacementMap)
    {
        root["textures"]["displacement"] = FormatAssetHandle(material.DisplacementMap);
    }
    parameters["parallaxSteps"] = material.ParallaxSteps;
    parameters["normalScale"] = material.NormalScale;
    parameters["aoStrength"] = material.AOStrength;
    parameters["emissiveIntensity"] = material.EmissiveIntensity;
    for (size_t slot = 0; slot < material.Textures.size(); ++slot)
    {
        root["textures"][textureNames[slot]] = FormatAssetHandle(material.Textures[slot]);
    }
    Json::StreamWriterBuilder writer;
    writer["indentation"] = "  ";
    return WriteAssetFile(path, Json::writeString(writer, root), error);
}
