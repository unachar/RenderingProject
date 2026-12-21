#include "pch.h"
#include <array>
#include <cstring>
#include <type_traits>
#include "lightinstancebuilder.h"
#include "lightgridbands.h"
#include "rendererstate.h"
#include "renderprofiler.h"
#include "persistentpsocache.h"

static ComPtr<ID3D12Device> g_Device;
static ComPtr<ID3D12RootSignature> g_RootSignature;
static ComPtr<ID3D12PipelineState> g_PipelineState, g_SparsePipelineState;
static ComPtr<ID3D12Resource> g_Input[RendererState::g_kFRAME_COUNT];
static ComPtr<ID3D12Resource> g_TileIndices[RendererState::g_kFRAME_COUNT];
static ComPtr<ID3D12Resource> g_VolumetricIndices[RendererState::g_kFRAME_COUNT];
static ComPtr<ID3D12Resource> g_Counters[RendererState::g_kFRAME_COUNT];
LightInstanceBuilder::Input* g_MappedInput[RendererState::g_kFRAME_COUNT]{};
static bool g_OutputInShaderRead[RendererState::g_kFRAME_COUNT]{};
static bool g_SparseUploadUsed[RendererState::g_kFRAME_COUNT]{};

namespace
{
    // Input is exactly the 8 DWORDs read by LightInstanceBuilderCS. Compare CPU-owned memory,
    // never the write-combined upload heap; no hash collision may hide a changed tile.
    using LightInput = LightInstanceBuilder::Input;
    static_assert(sizeof(LightInput) == 8 * sizeof(uint32_t) && std::is_trivially_copyable_v<LightInput>);

    enum class GridStatus { Empty, Recorded, Submitted };

    struct GridSnapshot
    {
        GridStatus Status = GridStatus::Empty;
        bool SubmittedInShaderRead = false;
        UINT Width = 0, Height = 0, Slots = 0, Count = 0;
        std::array<LightInput, RendererState::g_kMAX_SHADER_LIGHTS> Lights{};

        bool Matches(UINT width, UINT height, UINT slots, UINT count, const LightInput* lights) const
        {
            return Status == GridStatus::Submitted && Width == width && Height == height && Slots == slots &&
                   Count == count && (count == 0 || std::memcmp(Lights.data(), lights, count * sizeof(*lights)) == 0);
        }

        void Record(UINT width, UINT height, UINT slots, UINT count, const LightInput* lights)
        {
            Width = width;
            Height = height;
            Slots = slots;
            Count = count;
            if (count)
            {
                std::memcpy(Lights.data(), lights, count * sizeof(*lights));
            }
            Status = GridStatus::Recorded;
        }
    };
    GridSnapshot g_GridSnapshots[RendererState::g_kFRAME_COUNT];
}

bool CreateBuffer(UINT64 size, D3D12_HEAP_TYPE heapType, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state,
                  ComPtr<ID3D12Resource>& output)
{
    auto heap = CD3DX12_HEAP_PROPERTIES(heapType);
    auto desc = CD3DX12_RESOURCE_DESC::Buffer(size, flags);
    return SUCCEEDED(
        g_Device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12FixBufferState(&heap, &desc, state), nullptr, IID_PPV_ARGS(&output)));
}

bool LightInstanceBuilder::Initialize(ID3D12Device* device)
{
    Shutdown();
    if (!device)
    {
        return false;
    }
    g_Device = device;
    CD3DX12_ROOT_PARAMETER parameters[5];
    parameters[0].InitAsShaderResourceView(0);
    parameters[1].InitAsUnorderedAccessView(0);
    parameters[2].InitAsUnorderedAccessView(1);
    parameters[3].InitAsUnorderedAccessView(2);
    parameters[4].InitAsConstants(8, 0);
    CD3DX12_ROOT_SIGNATURE_DESC rootDesc(_countof(parameters), parameters, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE);
    ComPtr<ID3DBlob> serialized;
    ComPtr<ID3DBlob> errors;
    if (FAILED(D3D12SerializeRootSignature(&rootDesc, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &errors)) ||
        FAILED(PersistentPsoCache::CreateRootSignature(device, 0, serialized->GetBufferPointer(), serialized->GetBufferSize(),
                                           IID_PPV_ARGS(&g_RootSignature))))
    {
        return false;
    }
    ComPtr<ID3DBlob> shader;
    if (FAILED(D3DReadFileToBlob(L"shader/hlsl/build/LightInstanceBuilderCS.cso", &shader)))
    {
        return false;
    }
    D3D12_COMPUTE_PIPELINE_STATE_DESC pso{};
    pso.pRootSignature = g_RootSignature.Get();
    pso.CS = CD3DX12_SHADER_BYTECODE(shader.Get());
    if (FAILED(PersistentPsoCache::Compute(device, pso, g_PipelineState)))
    {
        return false;
    }

    // Optional acceleration: old shader caches and devices without this PSO retain the exact base path.
    ComPtr<ID3DBlob> sparseShader;
    if (SUCCEEDED(D3DReadFileToBlob(L"shader/hlsl/build/LightInstanceSparseBuilderCS.cso", &sparseShader)))
    {
        pso.CS = CD3DX12_SHADER_BYTECODE(sparseShader.Get());
        PersistentPsoCache::Compute(device, pso, g_SparsePipelineState);
    }

    static_assert(RendererState::g_kMAX_SHADER_LIGHTS == LightGridBands::MaxLights);
    static_assert(RendererState::g_kMAX_LIGHTS_PER_TILE == LightGridBands::MaxSlots);
    const UINT64 linearBytes = sizeof(Input) * RendererState::g_kMAX_SHADER_LIGHTS;
    const UINT64 inputSize = linearBytes + (g_SparsePipelineState ? linearBytes + sizeof(LightGridBands::Bands) : 0);
    const UINT64 tileSize = static_cast<UINT64>(RendererState::g_kMAX_LIGHT_TILE_COUNT) *
                            RendererState::g_kMAX_LIGHTS_PER_TILE * sizeof(uint32_t);
    const UINT64 volumetricSize = RendererState::g_kMAX_SHADER_LIGHTS * sizeof(uint32_t);
    for (UINT frame = 0; frame < RendererState::g_kFRAME_COUNT; ++frame)
    {
        if (!CreateBuffer(inputSize, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE,
                          D3D12_RESOURCE_STATE_GENERIC_READ, g_Input[frame]) ||
            !CreateBuffer(tileSize, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                          D3D12_RESOURCE_STATE_COMMON, g_TileIndices[frame]) ||
            !CreateBuffer(volumetricSize, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                          D3D12_RESOURCE_STATE_COMMON, g_VolumetricIndices[frame]) ||
            !CreateBuffer(sizeof(uint32_t), D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                          D3D12_RESOURCE_STATE_COMMON, g_Counters[frame]))
        {
            return false;
        }
        CD3DX12_RANGE noRead(0, 0);
        if (FAILED(g_Input[frame]->Map(0, &noRead, reinterpret_cast<void**>(&g_MappedInput[frame]))))
        {
            return false;
        }
    }
    return true;
}

void LightInstanceBuilder::Shutdown()
{
    for (UINT frame = 0; frame < RendererState::g_kFRAME_COUNT; ++frame)
    {
        if (g_Input[frame] && g_MappedInput[frame])
        {
            g_Input[frame]->Unmap(0, nullptr);
        }
        g_MappedInput[frame] = nullptr;
        g_Input[frame].Reset();
        g_TileIndices[frame].Reset();
        g_VolumetricIndices[frame].Reset();
        g_Counters[frame].Reset();
        g_OutputInShaderRead[frame] = false;
        g_SparseUploadUsed[frame] = false;
        g_GridSnapshots[frame].Status = GridStatus::Empty;
        g_GridSnapshots[frame].SubmittedInShaderRead = false;
    }
    g_SparsePipelineState.Reset();
    g_PipelineState.Reset();
    g_RootSignature.Reset();
    g_Device.Reset();
}

bool LightInstanceBuilder::IsAvailable()
{
    return g_Device && g_RootSignature && g_PipelineState;
}

void LightInstanceBuilder::BeginFrame(UINT frameIndex)
{
    // If a command list was abandoned before execution, its upload key is not a GPU result.
    frameIndex %= RendererState::g_kFRAME_COUNT;
    g_SparseUploadUsed[frameIndex] = false;
    auto& snapshot = g_GridSnapshots[frameIndex];
    if (snapshot.Status == GridStatus::Recorded)
    {
        g_OutputInShaderRead[frameIndex] = snapshot.SubmittedInShaderRead;
        snapshot.Status = GridStatus::Empty;
    }
}

void LightInstanceBuilder::OnFrameExecuted(UINT frameIndex)
{
    auto& snapshot = g_GridSnapshots[frameIndex % RendererState::g_kFRAME_COUNT];
    if (snapshot.Status == GridStatus::Recorded)
    {
        snapshot.SubmittedInShaderRead = true;
        snapshot.Status = GridStatus::Submitted;
    }
}

bool LightInstanceBuilder::Build(ID3D12GraphicsCommandList* commandList, UINT frameIndex, const vector<Input>& inputs,
                                 UINT tileCountX, UINT tileCountY, UINT slotsPerTile)
{
    if (!commandList || !IsAvailable() || tileCountX == 0 || tileCountY == 0 ||
        static_cast<UINT64>(tileCountX) * tileCountY > RendererState::g_kMAX_LIGHT_TILE_COUNT)
    {
        return false;
    }
    frameIndex %= RendererState::g_kFRAME_COUNT;
    const UINT lightCount = min(static_cast<UINT>(inputs.size()), RendererState::g_kMAX_SHADER_LIGHTS);
    // Tile and fog indices depend on this packet alone, not on lighting colour or animation.
    // Each swap-chain slot owns its outputs and is fenced by RenderFrame before reuse.
    auto& snapshot = g_GridSnapshots[frameIndex];
    if (snapshot.Matches(tileCountX, tileCountY, slotsPerTile, lightCount, inputs.data()))
    {
        return true;
    }
    // Reserve a private range until this fenced slot is reused. If another grid has
    // to be recorded in this frame (also after an OptiX split), use the linear range;
    // it cannot overwrite the masks/lights referenced by the earlier sparse dispatch.
    const bool sparse = g_SparsePipelineState && !g_SparseUploadUsed[frameIndex] &&
                        LightGridBands::Useful(inputs.data(), lightCount, tileCountX, tileCountY, slotsPerTile,
                                               RendererState::g_kMAX_LIGHTS_PER_TILE);
    const UINT64 uploadOffset = sparse ? sizeof(Input) * LightGridBands::MaxLights : 0;
    auto* packet = reinterpret_cast<std::uint8_t*>(g_MappedInput[frameIndex]) + uploadOffset;
    if (lightCount > 0)
    {
        std::memcpy(packet, inputs.data(), lightCount * sizeof(Input));
    }
    if (sparse)
    {
        LightGridBands::Bands bands;
        LightGridBands::Build(inputs.data(), lightCount, tileCountX, tileCountY, RendererState::g_kMAX_LIGHTS_PER_TILE,
                              bands);
        std::memcpy(packet + sizeof(Input) * LightGridBands::MaxLights, bands.data(), sizeof(bands));
        g_SparseUploadUsed[frameIndex] = true;
    }
    if (g_OutputInShaderRead[frameIndex])
    {
        D3D12_RESOURCE_BARRIER barriers[2] = {
            CD3DX12_RESOURCE_BARRIER::Transition(g_TileIndices[frameIndex].Get(),
                                                 D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                                 D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
            CD3DX12_RESOURCE_BARRIER::Transition(g_VolumetricIndices[frameIndex].Get(),
                                                 D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                                 D3D12_RESOURCE_STATE_UNORDERED_ACCESS)};
        commandList->ResourceBarrier(2, barriers);
    }
    commandList->SetComputeRootSignature(g_RootSignature.Get());
    commandList->SetPipelineState(sparse ? g_SparsePipelineState.Get() : g_PipelineState.Get());
    commandList->SetComputeRootShaderResourceView(0, g_Input[frameIndex]->GetGPUVirtualAddress() + uploadOffset);
    commandList->SetComputeRootUnorderedAccessView(1, g_TileIndices[frameIndex]->GetGPUVirtualAddress());
    commandList->SetComputeRootUnorderedAccessView(2, g_VolumetricIndices[frameIndex]->GetGPUVirtualAddress());
    commandList->SetComputeRootUnorderedAccessView(3, g_Counters[frameIndex]->GetGPUVirtualAddress());
    const UINT clearConstants[8] = {lightCount,
                                    tileCountX,
                                    tileCountY,
                                    slotsPerTile,
                                    0u,
                                    RendererState::g_kMAX_SHADER_LIGHTS,
                                    RendererState::g_kMAX_LIGHTS_PER_TILE,
                                    0u};
    // タイル単位の構築パス（LightInstanceBuilderCS の BuildMode 1）は全タイル・全スロットと
    // ボリューメトリック一覧を毎回すべて書き込むので、以前の消去パス（BuildMode 0）と UAV バリアは不要。
    UINT buildConstants[8];
    memcpy(buildConstants, clearConstants, sizeof(buildConstants));
    buildConstants[4] = 1u;
    commandList->SetComputeRoot32BitConstants(4, 8, buildConstants, 0);
    commandList->Dispatch((tileCountX * tileCountY + 63u) / 64u, 1, 1);
    D3D12_RESOURCE_BARRIER toRead[2] = {
        CD3DX12_RESOURCE_BARRIER::Transition(g_TileIndices[frameIndex].Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                             D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE),
        CD3DX12_RESOURCE_BARRIER::Transition(g_VolumetricIndices[frameIndex].Get(),
                                             D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                             D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE)};
    commandList->ResourceBarrier(2, toRead);
    g_OutputInShaderRead[frameIndex] = true;
    snapshot.Record(tileCountX, tileCountY, slotsPerTile, lightCount, inputs.data());
    return true;
}

D3D12_GPU_VIRTUAL_ADDRESS LightInstanceBuilder::GetTileIndexAddress(UINT frameIndex)
{
    frameIndex %= RendererState::g_kFRAME_COUNT;
    if (g_TileIndices[frameIndex])
    {
        return g_TileIndices[frameIndex]->GetGPUVirtualAddress();
    }
    return 0;
}

D3D12_GPU_VIRTUAL_ADDRESS LightInstanceBuilder::GetVolumetricIndexAddress(UINT frameIndex)
{
    frameIndex %= RendererState::g_kFRAME_COUNT;
    if (g_VolumetricIndices[frameIndex])
    {
        return g_VolumetricIndices[frameIndex]->GetGPUVirtualAddress();
    }
    return 0;
}


