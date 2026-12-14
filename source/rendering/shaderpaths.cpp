#include "pch.h"
#include "shaderpaths.h"

bool RendererPathEndsWith(const string& value, const char* suffix)
{
    const size_t suffixLength = strlen(suffix);
    return value.size() >= suffixLength && value.compare(value.size() - suffixLength, suffixLength, suffix) == 0;
}

std::string_view ResolvePixelShaderPathView(std::string_view psPath, RenderMode renderMode)
{
    if (renderMode != RenderMode::DEFERRED)
    {
        return psPath;
    }

    if (psPath.ends_with("colorshaderPS.cso"))
    {
        return "shader/hlsl/build/colorshaderPS_MRT.cso";
    }
    if (psPath.ends_with("colorshader3dPS.cso"))
    {
        return "shader/hlsl/build/colorshader3dPS_MRT.cso";
    }
    if (psPath.ends_with("ImpostorPS.cso"))
    {
        return "shader/hlsl/build/ImpostorPS_MRT.cso";
    }
    if (psPath.ends_with("modelshaderPS.cso") || psPath.ends_with("modellightingPS.cso") ||
        psPath.ends_with("modellighingspeculerPS.cso"))
    {
        return "shader/hlsl/build/DeferredPS.cso";
    }

    return psPath;
}

string ResolvePixelShaderPathForRenderMode(const string& psPath, RenderMode renderMode)
{
    return string(ResolvePixelShaderPathView(psPath, renderMode));
}
