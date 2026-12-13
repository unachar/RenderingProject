#pragma once

#include "pch.h"
#include "renderersettings.h"

class SpatialUpscaler
{
  public:
    static bool Initialize(ID3D12Device* device, ID3D12DescriptorHeap* descriptorHeap, UINT descriptorIncrement);
    static bool Resize(UINT outputWidth, UINT outputHeight, DXGI_FORMAT format);
    static void Shutdown();

    static bool IsAvailable(UpscaleMode mode);
    static bool IsScaleSupported(UpscaleMode mode, UINT inputWidth, UINT inputHeight, UINT outputWidth,
                                 UINT outputHeight);
    static bool Execute(ID3D12GraphicsCommandList* commandList, D3D12_GPU_DESCRIPTOR_HANDLE inputSrv,
                        ID3D12Resource* output, D3D12_GPU_DESCRIPTOR_HANDLE outputUav, UINT inputWidth,
                        UINT inputHeight, UINT outputWidth, UINT outputHeight, UpscaleMode mode,
                        ID3D12Resource* input = nullptr, // 入力テクスチャ（実サイズを NIS / FSR に渡すため）
                        D3D12_GPU_DESCRIPTOR_HANDLE outputSrv =
                            D3D12_GPU_DESCRIPTOR_HANDLE{}); // 出力の SRV（NIS の 3 段以上で中間に使う）

    // 時間方向アップスケーラー（DLSS）の後段シャープン用。
    //   DLSS の出力先として表示解像度のスクラッチ（FSR EASU と共用・シーンと同じフォーマット）を貸し出し、
    //   RCAS（FSR1 のコントラスト適応シャープン）でスクラッチ → output へ書く。
    //   スクラッチは NON_PIXEL_SHADER_RESOURCE で待機している。
    static ID3D12Resource* GetSharpenScratch(UINT outputWidth, UINT outputHeight, DXGI_FORMAT format);
    static D3D12_GPU_DESCRIPTOR_HANDLE GetSharpenScratchUav();
    static bool ExecuteRcas(ID3D12GraphicsCommandList* commandList, D3D12_GPU_DESCRIPTOR_HANDLE outputUav,
                            UINT outputWidth, UINT outputHeight, float sharpnessStops);

    // TSR は自前の同一ヒープから履歴の SRV と表示先の UAV を渡す。履歴の RGB だけを読み、上書きしない。
    struct RcasBindings
    {
        ID3D12DescriptorHeap* Heap = nullptr;
        D3D12_GPU_DESCRIPTOR_HANDLE InputSrv{};
        D3D12_GPU_DESCRIPTOR_HANDLE OutputUav{};
    };
    static bool IsRcasReady();
    static bool ExecuteRcas(ID3D12GraphicsCommandList* commandList, const RcasBindings& bindings,
                            UINT outputWidth, UINT outputHeight, float sharpnessStops);

    // NIS の段数（1 段は最大 2 倍まで）
    static UINT NisPassCount(UINT inputWidth, UINT inputHeight, UINT outputWidth, UINT outputHeight);

  private:
    static bool CreateRootSignature();
    static bool CreatePipeline(const wchar_t* path, ComPtr<ID3D12PipelineState>& output);
    static bool CreateNisCoefficientBuffers();
    static D3D12_CPU_DESCRIPTOR_HANDLE CpuHandle(UINT index);
    static D3D12_GPU_DESCRIPTOR_HANDLE GpuHandle(UINT index);
};

