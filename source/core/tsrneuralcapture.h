#pragma once
#include <cstdint>
#include <filesystem>

// Custom TSR のニューラル補助（TsrNeuralAssist.hlsli）を実シーンで評価し、ファインチューニング用のデータを書き出す。
// DX12_GI_TEST=6 で有効。手順と出力形式は tools/tsr_neural_finetune.py を参照。
class TsrNeuralCapture final
{
  public:
    static bool Enabled();
    static void BeforeFrame(uint64_t frame);
    static void AfterFrame(uint64_t frame);
    static bool Finish();

  private:
    // ImGuiManager::LoadScene は friend のみ呼べる（RenderingValidation と同じ方式）。
    static bool OpenScene(const std::filesystem::path& path);
};
