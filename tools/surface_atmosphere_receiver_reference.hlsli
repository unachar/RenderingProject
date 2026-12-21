// Original independent evaluator, used only by the differential test.
float3 ApplyAtmosphereToLightCommon(float3 worldPos, float3 lightDir, float3 lightColor, inout float volumeScatter)
{
    [branch] if (AtmosphereParams0.x < 0.5f)
    {
        return lightColor;
    }

#ifdef SHADER_POSTPROCESS
    float3 origin = ReconstructPostProcessCameraOriginCommon(worldPos, AtmosphereCamera.xyz);
#else
    float3 origin = SurfaceCameraOriginCommon(worldPos, AtmosphereCamera.xyz);
#endif
    float3 toCamera = origin - worldPos;
    float viewDistance = length(toCamera);
    float3 viewToCamera = SafeNormalizeCommon(toCamera, -lightDir);
    float3 toLight = SafeNormalizeCommon(lightDir, float3(0.0f, 1.0f, 0.0f));
    // 修正：位相関数の角度は「光の進行方向（-toLight）」と「カメラへ向かう散乱方向」の内積。
    // 以前は符号が逆で、Mie の前方散乱ピークが太陽の反対側（地面の下の「月」の位置）に出ていた。
    float cosTheta = clamp(dot(-toLight, viewToCamera), -1.0f, 1.0f);

    float opticalDepth =
        AtmosphereDensityCommon(worldPos) * (1.0f - exp(-viewDistance * max(AtmosphereParams1.w, 0.0001f)));
    float transmittance = exp(-max(AtmosphereParams1.y, 0.0f) * opticalDepth);

    float rayleighPhase = RayleighPhaseCommon(cosTheta);
    float miePhase = HenyeyGreensteinCommon(cosTheta, AtmosphereParams1.z);
    float3 rayleigh = AtmosphereColor0.rgb * max(AtmosphereParams0.y, 0.0f) * rayleighPhase;
    float3 mie = AtmosphereColor1.rgb * max(AtmosphereParams0.z, 0.0f) * miePhase;
    float3 inScatter = (rayleigh + mie) * opticalDepth * lightColor;

    float shaftStrength = max(AtmosphereColor0.a, 0.0f);
    volumeScatter += dot((rayleigh + mie) * opticalDepth, float3(0.299f, 0.587f, 0.114f)) * shaftStrength;
    return lightColor * transmittance + inScatter;
}
