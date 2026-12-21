#pragma once

#include "pch.h"
#include "dlssupscaler.h"
#include "graphicsdevice.h"
#include "renderersettings.h"
#include <algorithm>
#include <cmath>

// 時間方向アップスケール（DLSS / TSR）用のテクスチャ Mip LOD バイアス。
//
// 内部解像度で描くと、GPU は内部解像度に合ったミップ（＝表示解像度より粗いミップ）を選ぶ。
// アップスケーラーはジッターしたサンプルを時間方向に積み重ねて表示解像度へ復元するので、
// テクスチャも表示解像度相当のミップを読ませないと、復元後もテクスチャだけがぼやける。
//
//   bias = log2(内部解像度 / 表示解像度) + Offset    （例：Performance 2.0x → -1.0）
//
// 値は LightParams（b1）末尾の TextureSamplingParams.x でシェーダーへ渡し、
// マテリアルのテクスチャ読み込み（common.hlsl の SampleMaterialBiasCommon / SampleMaterialGradCommon）で適用する。
// ルートシグネチャ・静的サンプラー・PSO は変更しないので、品質を切り替えても再作成は発生しない。
// 空間アップスケーラー（Bilateral / FSR1 / NIS）は時間方向の積み重ねが無く、
// 負のバイアスはそのままちらつきになるので 0 にする。
class TextureMipBias
{
  public:
    struct Settings
    {
        bool Enabled = true;
        bool ApplyToTsr = true;
        // 計算値に足す微調整。マイナスでさらにシャープ（モアレ・ちらつきが出やすい）、プラスで穏やか。
        float Offset = 0.0f;
        // 浅い角度の安定化（common.hlsl の SampleMaterialFootprintCommon）。
        // 画素の UV 足跡の異方性比（長軸 / 短軸。平面なら約 1 / cos(視線と法線の角度)）が
        // GrazingStart から GrazingEnd にかけて、長軸方向だけバイアスを 0 へ戻す。短軸方向のシャープさは保つ。
        // 例：2 → 約 60°、6 → 約 80°。
        bool GrazingStabilization = true;
        float GrazingStart = 2.0f;
        float GrazingEnd = 6.0f;
    };

    static Settings& GetSettings()
    {
        static Settings settings;
        return settings;
    }

    static bool IsTemporalUpscaling()
    {
        const UpscaleMode mode = RendererSettings::GetUpscaleMode();
        if (mode == UpscaleMode::Dlss)
        {
            // DLL が無い等で Bilateral に戻っている間は掛けない（空間アップスケールでは負のバイアスがちらつきになる）。
            return DlssUpscaler::IsRequested() && DlssUpscaler::IsAvailable();
        }
        return mode == UpscaleMode::Tsr && GetSettings().ApplyToTsr;
    }

    // 理論値（Offset 前）。内部解像度 = 表示解像度なら 0。
    static float ComputeAutomaticBias()
    {
        const float render = static_cast<float>((std::max)(1u, GraphicsDevice::GetSceneWidth()));
        const float display = static_cast<float>((std::max)(1u, GraphicsDevice::GetOutputWidth()));
        return (std::min)(0.0f, std::log2(render / display));
    }

    // シェーダーへ渡す最終値。異常値（ゼロ除算・極端な設定）でも [-3, 1] に収める。
    static float GetCurrentBias()
    {
        const Settings& settings = GetSettings();
        if (!settings.Enabled || !IsTemporalUpscaling())
        {
            return 0.0f;
        }
        const float bias = ComputeAutomaticBias() + settings.Offset;
        return std::isfinite(bias) ? std::clamp(bias, -3.0f, 1.0f) : 0.0f;
    }

    // 浅い角度の安定化の範囲（異方性比の開始・終了）。無効なときは (0, 0) で、シェーダーは従来の読み込みになる。
    static XMFLOAT2 GetGrazingRange()
    {
        const Settings& settings = GetSettings();
        if (!settings.GrazingStabilization || !std::isfinite(settings.GrazingStart) ||
            !std::isfinite(settings.GrazingEnd))
        {
            return {0.0f, 0.0f};
        }
        const float start = (std::max)(1.0f, settings.GrazingStart);
        const float end = (std::max)(start + 0.25f, settings.GrazingEnd);
        return {start, end};
    }

    // TextureSamplingParams（x = バイアス, y = 2^バイアス, zw = 浅い角度の安定化の異方性比の範囲）
    static XMFLOAT4 GetShaderParams()
    {
        const float bias = GetCurrentBias();
        const XMFLOAT2 grazing = GetGrazingRange();
        return {bias, std::exp2(bias), grazing.x, grazing.y};
    }
};
