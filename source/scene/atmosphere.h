#pragma once

#include "main.h"

struct AtmosphereParameters
{
    bool Enabled = true;
    bool PhysicalSky = true;
    float RayleighStrength = 0.42f;
    float MieStrength = 0.075f;
    float Density = 0.36f;
    float HeightFalloff = 0.18f;
    float Extinction = 0.22f;
    float MieG = 0.76f;
    float DistanceScale = 0.030f;
    float LightShaftStrength = 0.55f;
    float LightShaftBlur = 0.25f;
    float AmbientStrength = 0.035f;
    XMFLOAT3 RayleighColor = {0.46f, 0.62f, 1.0f};
    XMFLOAT3 MieColor = {1.0f, 0.82f, 0.56f};

    // 高さフォグ：地表付近の霧・もや。大気 LUT の空の光、影付きの太陽光（光芒）、月光で照らす。
    bool HeightFogEnabled = false;
    float HeightFogVisibility = 8000.0f;   // 基準高度での視程 [m]。消散係数は Koschmieder の式 3.912 / 視程
    float HeightFogBaseHeight = 0.0f;      // 霧の底面（これより下は密度一定、上はスケールハイトで減衰）[m]
    float HeightFogScaleHeight = 280.0f;   // 基準高度から上で密度が 1/e になる高さ [m]
    float HeightFogAnisotropy = 0.78f;     // 位相関数の g（前方散乱の太陽グローと反太陽側の明瞭さを両立）
    XMFLOAT3 HeightFogAlbedo = {0.88f, 0.93f, 0.99f}; // 単一散乱アルベド（大気と調和する淡い青みの霧色）
    float HeightFogSkyLight = 0.85f;       // 空からの光の倍率（谷の陰影を白濁させず深みを保つ）
    float HeightFogShaftDistance = 800.0f; // 影（光芒）をレイマーチする距離 [m]
    float HeightFogMaxDistance = 30000.0f; // 空のピクセルで積分する距離 [m]
    // 不均一な霧：密度を 3D ノイズでむらにし、風で流す（光芒を追う近距離とフロクセルフォグで適用）。
    float HeightFogNoiseAmount = 0.30f;    // 0 = 均一、1 = 濃淡が最大
    float HeightFogNoiseScale = 220.0f;    // むらの大きさ [m]
    float HeightFogWindSpeed = 2.0f;       // [m/s]（気象モードでは Science の一般風を使う）
    float HeightFogWindDirection = 0.0f;   // 風が吹いていく向き [度]。+X から +Z へ測る
    // 多重散乱の近似（Wrenninge et al. 2013）。0 = 単一散乱のみ。濃い霧の影の中が明るくなり、光が滲む。
    float HeightFogMultipleScattering = 0.65f;
    // 気象モード：Science の地表の気温・湿度・風と時刻から視程を決める（夜明け前の放射霧、日中のもや）。
    bool HeightFogWeatherDriven = false;
    float HeightFogDiurnalRange = 10.0f;   // 気温の日較差 [K]
};

class Atmosphere
{
  public:
    static const AtmosphereParameters& GetParameters();
    static AtmosphereParameters& GetMutableParameters();
    static void Reset();
};
