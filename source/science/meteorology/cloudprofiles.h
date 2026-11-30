#pragma once

#include "atmospherestate.h"
#include "cloudsimulation.h"

#include <optional>
#include <string>
#include <vector>

namespace Science
{
    // 雲の種類ごとの大気条件と計算領域のひな形（雲プロファイル）。
    // 適用すると大気の鉛直構造・地表のフラックス・風・雲粒と、雲解像モデルの領域・解像度をまとめて置き換える。
    // ワールドの尺度（1 ワールド単位の長さ・地表の高さ）とシードは置き換えない。
    struct CloudProfile
    {
        std::string Name;
        std::string Description; // どんな雲がどう育つか、見どころと計算の重さ
        AtmosphereSettings Atmosphere;
        CloudModelSettings Model;
    };

    const std::vector<CloudProfile>& CloudProfiles();

    void ApplyCloudProfile(const CloudProfile& profile, AtmosphereSettings& atmosphere, CloudModelSettings& model);

    // 現在の設定がどのプロファイルと一致するか。一致しなければ -1（手で調整した状態）。
    int MatchingCloudProfile(const AtmosphereSettings& atmosphere, const CloudModelSettings& model);

    inline constexpr int JmaTokyoFirstYear = 1926;
    inline constexpr int JmaTokyoLastYear = 2025;

    struct JmaTokyoMonth
    {
        std::optional<float> TemperatureCelsius;
        std::optional<float> StationPressureHectopascals;
        std::optional<float> RelativeHumidityPercent;
        std::optional<float> WindSpeedMetersPerSecond;
        std::optional<float> CloudCoverPercent;
    };

    // year == nullopt は各項目の有効値を使った 100 年間の同月平均。
    JmaTokyoMonth TokyoMonthlyObservation(int month, std::optional<int> year);
    void ApplyTokyoMonthlyObservation(const JmaTokyoMonth& observation, AtmosphereSettings& atmosphere);
}
