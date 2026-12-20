#pragma once

#include "fieldpreviewdrawd3d12.h"
#include "planetcamera.h"
#include "planetglobesettings.h"
#include "planetpreviewgeometry.h"
#include "dxccompiler.h"
#include "../graphicslog.h"
#include "../graphicsdevice.h"
#include "daynightcycle.h"
#include "world.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace UnifiedField::PlanetChunkStream
{
    namespace Draw = FieldPreviewDrawD3D12;
    namespace Geo = PlanetPreviewGeometry;
    namespace Globe = PlanetGlobe;
    using Microsoft::WRL::ComPtr;

    // GPU-driven Earth-scale planet chunk streamer and instanced prop emitter.
    // All compute and graphics passes run on the graphics queue so cached tiles
    // and compacted indirect instance buffers stay synchronized without stalls.
    class Stream
    {
        static constexpr UINT kLevelCount = 22u;
        static constexpr UINT kLayerSlots = 6u * 144u;
        static constexpr UINT kSlots = kLevelCount * kLayerSlots;
        static constexpr UINT kSamplesPerSlot = 9u * 9u;
        static constexpr UINT kSampleStrideBytes = 32u;
        static constexpr UINT kPoolHeaderPerSlotBytes = 48u;
        static constexpr UINT kMaxRockInstances = 65536u;
        static constexpr UINT kMaxTreeInstances = 49152u;
        static constexpr UINT kMaxCragInstances = 16384u;
        static constexpr UINT kInstanceStrideBytes = 64u;
        static constexpr UINT kArgsBufferBytes = 128u;
        static constexpr UINT kConstantBufferSlots = 4u;
        static constexpr UINT kAlignedConstantSize = 512u;

        static constexpr UINT kFeatureWater = 1u;
        static constexpr UINT kFeatureRocks = 2u;
        static constexpr UINT kFeatureTrees = 4u;
        static constexpr UINT kFeatureFreezeLod = 8u;

        struct alignas(16) FrameConstants
        {
            XMFLOAT4X4 viewProjection;
            XMFLOAT4 frustumPlanes[6];
            XMFLOAT3 focus;
            float altitudeMetric;
            XMFLOAT3 eyeFromFocus;
            float radius;
            XMFLOAT3 cameraUp;
            float horizonMaxAngle;
            XMFLOAT3 sunDirection;
            float metresPerUnit;
            XMFLOAT3 sunColor;
            float timeSeconds;
            UINT slots;
            UINT resetCache;
            UINT seed;
            UINT featureFlags;
            float riverStrength;
            float cliffStrength;
            float rockDensity;
            float forestDensity;
            float seaLevelOffset;
            float lodScale;
            float padding0;
            float padding1;
        };
        static_assert(sizeof(FrameConstants) <= kAlignedConstantSize);

        ComPtr<ID3D12RootSignature> root;
        ComPtr<ID3D12PipelineState> resetPso;
        ComPtr<ID3D12PipelineState> selectPso;
        ComPtr<ID3D12PipelineState> generatePso;
        ComPtr<ID3D12PipelineState> emitInstancesPso;
        ComPtr<ID3D12PipelineState> terrainPso;
        ComPtr<ID3D12PipelineState> waterPso;
        ComPtr<ID3D12PipelineState> rockPso;
        ComPtr<ID3D12PipelineState> cragPso;
        ComPtr<ID3D12PipelineState> treePso;
        ComPtr<ID3D12CommandSignature> dispatchSignature;
        ComPtr<ID3D12CommandSignature> drawSignature;

        ComPtr<ID3D12Resource> poolBuffer;
        ComPtr<ID3D12Resource> argumentsBuffer;
        ComPtr<ID3D12Resource> rockBuffer;
        ComPtr<ID3D12Resource> treeBuffer;
        ComPtr<ID3D12Resource> cragBuffer;
        ComPtr<ID3D12Resource> constantUpload;
        ComPtr<ID3D12Resource> readbackBuffer;
        UINT8* constantMapped = nullptr;

        UINT64 pendingFence = 0u;
        UINT constantRingIndex = 0u;
        char statistics[224]{};
        bool firstFrame = true;
        float lastRiverStrength = -1.0f;
        float lastCliffStrength = -1.0f;
        float lastSeaLevelOffset = 0.0f;
        float elapsedTimeSeconds = 0.0f;

        static XMFLOAT4 NormalizePlane(float a, float b, float c, float d) noexcept
        {
            const float length = std::sqrt(a * a + b * b + c * c);
            if (length <= 1e-8f)
            {
                return {0.0f, 0.0f, 1.0f, 1e6f};
            }
            const float inv = 1.0f / length;
            return {a * inv, b * inv, c * inv, d * inv};
        }

        // Extracts the 5 active frustum planes (Left, Right, Bottom, Top, Near)
        // for infinite Reverse-Z clip space (v * rowMajorViewProjection).
        static void ExtractFrustumPlanes(const XMFLOAT4X4& m, XMFLOAT4 (&planes)[6]) noexcept
        {
            planes[0] = NormalizePlane(m._14 + m._11, m._24 + m._21, m._34 + m._31, m._44 + m._41);
            planes[1] = NormalizePlane(m._14 - m._11, m._24 - m._21, m._34 - m._31, m._44 - m._41);
            planes[2] = NormalizePlane(m._14 + m._12, m._24 + m._22, m._34 + m._32, m._44 + m._42);
            planes[3] = NormalizePlane(m._14 - m._12, m._24 - m._22, m._34 - m._32, m._44 - m._42);
            planes[4] = NormalizePlane(m._14 - m._13, m._24 - m._23, m._34 - m._33, m._44 - m._43);
            planes[5] = {0.0f, 0.0f, 0.0f, 1.0f};
        }

        void SampleCounts(ID3D12GraphicsCommandList* list)
        {
            if (!readbackBuffer || pendingFence > GraphicsDevice::GetCompletedFence())
            {
                return;
            }

            if (pendingFence != 0u)
            {
                void* mapped = nullptr;
                D3D12_RANGE readRange{0u, kArgsBufferBytes};
                if (SUCCEEDED(readbackBuffer->Map(0u, &readRange, &mapped)))
                {
                    const auto* counts = static_cast<const UINT*>(mapped);
                    const UINT generated = counts[0];
                    const UINT drawnTerrain = counts[5];
                    const UINT drawnWater = counts[9];
                    const UINT culled = counts[15];
                    const UINT drawnRocks = (std::min)(counts[17], kMaxRockInstances);
                    const UINT drawnTrees = (std::min)(counts[21], kMaxTreeInstances);
                    const UINT drawnCrags = (std::min)(counts[25], kMaxCragInstances);
                    sprintf_s(statistics,
                              "GPU 地形:%u 水:%u 生成:%u カリング:%u | 岩:%u 崖:%u 木:%u",
                              drawnTerrain, drawnWater, generated, culled, drawnRocks, drawnCrags, drawnTrees);
                    D3D12_RANGE writeRange{0u, 0u};
                    readbackBuffer->Unmap(0u, &writeRange);
                }
            }

            pendingFence = GraphicsDevice::GetPendingSubmissionFence();
            if (pendingFence == 0u)
            {
                return;
            }

            D3D12_RESOURCE_BARRIER copyBarrier = CD3DX12_RESOURCE_BARRIER::Transition(
                argumentsBuffer.Get(), D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
            list->ResourceBarrier(1u, &copyBarrier);
            list->CopyBufferRegion(readbackBuffer.Get(), 0u, argumentsBuffer.Get(), 0u, kArgsBufferBytes);
            std::swap(copyBarrier.Transition.StateBefore, copyBarrier.Transition.StateAfter);
            list->ResourceBarrier(1u, &copyBarrier);
        }

        static bool CompileShader(const char* entry, const char* target, ComPtr<ID3DBlob>& code)
        {
            ComPtr<ID3DBlob> error;
            const HRESULT hr = D3DCompileFromFile(L"shader/hlsl/PlanetChunkStream.hlsl", nullptr,
                                                  D3D_COMPILE_STANDARD_FILE_INCLUDE, entry, target,
                                                  D3DCOMPILE_OPTIMIZATION_LEVEL3, 0u, &code, &error);
            if (FAILED(hr))
            {
                const char* message = "compile failed";
                if (error != nullptr)
                {
                    message = static_cast<const char*>(error->GetBufferPointer());
                }
                WriteGraphicsLog("Planet GPU %s: %s\n", entry, message);
            }
            return SUCCEEDED(hr) && code != nullptr;
        }

        bool CreateComputePso(ID3D12Device* device, const char* entry, ComPtr<ID3D12PipelineState>& outPso)
        {
            ComPtr<ID3DBlob> code;
            if (!CompileShader(entry, "cs_6_0", code))
            {
                return false;
            }

            D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
            desc.pRootSignature = root.Get();
            desc.CS = {code->GetBufferPointer(), code->GetBufferSize()};
            return SUCCEEDED(device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&outPso)));
        }

        bool CreateGraphicsPso(ID3D12Device* device, const char* vsEntry, const char* psEntry,
                               D3D12_CULL_MODE cullMode, ComPtr<ID3D12PipelineState>& outPso)
        {
            ComPtr<ID3DBlob> vsCode;
            ComPtr<ID3DBlob> psCode;
            if (!CompileShader(vsEntry, "vs_6_0", vsCode) || !CompileShader(psEntry, "ps_6_0", psCode))
            {
                return false;
            }

            D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
            desc.pRootSignature = root.Get();
            desc.VS = {vsCode->GetBufferPointer(), vsCode->GetBufferSize()};
            desc.PS = {psCode->GetBufferPointer(), psCode->GetBufferSize()};
            desc.BlendState = CD3DX12_BLEND_DESC(D3D12_DEFAULT);
            desc.SampleMask = UINT_MAX;
            desc.RasterizerState = CD3DX12_RASTERIZER_DESC(D3D12_DEFAULT);
            desc.RasterizerState.CullMode = cullMode;
            desc.DepthStencilState = CD3DX12_DEPTH_STENCIL_DESC(D3D12_DEFAULT);
            desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_GREATER_EQUAL;
            desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
            desc.NumRenderTargets = Draw::TargetCount;
            std::copy(Draw::TargetFormats.begin(), Draw::TargetFormats.end(), desc.RTVFormats);
            desc.DSVFormat = Draw::DepthFormat;
            desc.SampleDesc.Count = 1u;
            return SUCCEEDED(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&outPso)));
        }

        static bool CreateUavBuffer(ID3D12Device* device, UINT64 byteSize, ComPtr<ID3D12Resource>& outResource)
        {
            const CD3DX12_HEAP_PROPERTIES heapProps(D3D12_HEAP_TYPE_DEFAULT);
            const auto resourceDesc = CD3DX12_RESOURCE_DESC::Buffer(byteSize, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
            return SUCCEEDED(device->CreateCommittedResource(&heapProps, D3D12_HEAP_FLAG_NONE, &resourceDesc,
                                                             D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
                                                             IID_PPV_ARGS(&outResource)));
        }

    public:
        ~Stream()
        {
            if (constantUpload != nullptr && constantMapped != nullptr)
            {
                constantUpload->Unmap(0u, nullptr);
                constantMapped = nullptr;
            }
        }

        const char* Statistics() const noexcept
        {
            return statistics;
        }

        void InvalidateCache() noexcept
        {
            firstFrame = true;
        }

        bool Initialize(ID3D12Device* device)
        {
            CD3DX12_ROOT_PARAMETER params[10]{};
            params[0].InitAsConstantBufferView(0u);
            params[1].InitAsUnorderedAccessView(0u);
            params[2].InitAsUnorderedAccessView(1u);
            params[3].InitAsUnorderedAccessView(2u);
            params[4].InitAsUnorderedAccessView(3u);
            params[5].InitAsUnorderedAccessView(4u);
            params[6].InitAsShaderResourceView(0u);
            params[7].InitAsShaderResourceView(1u);
            params[8].InitAsShaderResourceView(2u);
            params[9].InitAsShaderResourceView(3u);

            const CD3DX12_ROOT_SIGNATURE_DESC rootDesc(_countof(params), params);
            ComPtr<ID3DBlob> serializedRoot;
            ComPtr<ID3DBlob> rootError;
            if (FAILED(D3D12SerializeRootSignature(&rootDesc, D3D_ROOT_SIGNATURE_VERSION_1,
                                                   &serializedRoot, &rootError)))
            {
                return false;
            }
            if (FAILED(device->CreateRootSignature(0u, serializedRoot->GetBufferPointer(),
                                                   serializedRoot->GetBufferSize(), IID_PPV_ARGS(&root))))
            {
                return false;
            }

            if (!CreateComputePso(device, "Reset", resetPso) ||
                !CreateComputePso(device, "SelectChunks", selectPso) ||
                !CreateComputePso(device, "Generate", generatePso) ||
                !CreateComputePso(device, "EmitInstances", emitInstancesPso))
            {
                return false;
            }

            if (!CreateGraphicsPso(device, "TerrainVS", "TerrainPS", D3D12_CULL_MODE_BACK, terrainPso) ||
                !CreateGraphicsPso(device, "WaterVS", "WaterPS", D3D12_CULL_MODE_NONE, waterPso) ||
                !CreateGraphicsPso(device, "RockVS", "PropPS", D3D12_CULL_MODE_NONE, rockPso) ||
                !CreateGraphicsPso(device, "CragVS", "PropPS", D3D12_CULL_MODE_NONE, cragPso) ||
                !CreateGraphicsPso(device, "TreeVS", "PropPS", D3D12_CULL_MODE_NONE, treePso))
            {
                return false;
            }

            auto createSignature = [&](D3D12_INDIRECT_ARGUMENT_TYPE type, UINT stride,
                                       ComPtr<ID3D12CommandSignature>& outSig) -> bool
            {
                D3D12_INDIRECT_ARGUMENT_DESC argDesc{};
                argDesc.Type = type;
                const D3D12_COMMAND_SIGNATURE_DESC sigDesc{stride, 1u, &argDesc, 0u};
                return SUCCEEDED(device->CreateCommandSignature(&sigDesc, nullptr, IID_PPV_ARGS(&outSig)));
            };

            if (!createSignature(D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH, sizeof(D3D12_DISPATCH_ARGUMENTS),
                                 dispatchSignature) ||
                !createSignature(D3D12_INDIRECT_ARGUMENT_TYPE_DRAW, sizeof(D3D12_DRAW_ARGUMENTS), drawSignature))
            {
                return false;
            }

            const UINT64 poolBytes =
                UINT64(kSlots) * UINT64(kPoolHeaderPerSlotBytes + kSamplesPerSlot * kSampleStrideBytes);
            if (!CreateUavBuffer(device, poolBytes, poolBuffer) ||
                !CreateUavBuffer(device, kArgsBufferBytes, argumentsBuffer) ||
                !CreateUavBuffer(device, UINT64(kMaxRockInstances) * kInstanceStrideBytes, rockBuffer) ||
                !CreateUavBuffer(device, UINT64(kMaxTreeInstances) * kInstanceStrideBytes, treeBuffer) ||
                !CreateUavBuffer(device, UINT64(kMaxCragInstances) * kInstanceStrideBytes, cragBuffer))
            {
                return false;
            }

            const CD3DX12_HEAP_PROPERTIES uploadHeap(D3D12_HEAP_TYPE_UPLOAD);
            const auto cbDesc = CD3DX12_RESOURCE_DESC::Buffer(UINT64(kConstantBufferSlots) * kAlignedConstantSize);
            if (FAILED(device->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &cbDesc,
                                                       D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                       IID_PPV_ARGS(&constantUpload))))
            {
                return false;
            }

            D3D12_RANGE zeroRange{0u, 0u};
            if (FAILED(constantUpload->Map(0u, &zeroRange, reinterpret_cast<void**>(&constantMapped))))
            {
                return false;
            }

            const CD3DX12_HEAP_PROPERTIES readbackHeap(D3D12_HEAP_TYPE_READBACK);
            const auto readbackDesc = CD3DX12_RESOURCE_DESC::Buffer(kArgsBufferBytes);
            (void)device->CreateCommittedResource(&readbackHeap, D3D12_HEAP_FLAG_NONE, &readbackDesc,
                                                  D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                  IID_PPV_ARGS(&readbackBuffer));
            return true;
        }

        bool Record(const Draw::BorrowedFrame& frame, FXMMATRIX view, CXMMATRIX projection, XMFLOAT3 eyeFallback)
        {
            const float nearClip = XMVectorGetZ(projection.r[3]);
            constexpr auto earth = Geo::EarthSurfaceWindow;

            double eyeX = double(eyeFallback.x);
            double eyeY = double(eyeFallback.y);
            double eyeZ = double(eyeFallback.z);
            const auto& planetCam = PlanetCamera::Get();
            if (Globe::IsPlanetCameraModeEnabled() && planetCam.Initialized)
            {
                eyeX = planetCam.Eye.x;
                eyeY = planetCam.Eye.y;
                eyeZ = planetCam.Eye.z;
            }

            const double dx = eyeX;
            const double dy = eyeY - Geo::CentreScene().y;
            const double dz = eyeZ;
            const double scale = (std::max)({std::abs(dx), std::abs(dy), std::abs(dz)});
            const double focal = double(frame.viewport.Height) * std::abs(double(XMVectorGetY(projection.r[1]))) * 0.5;

            if (!(scale > 0.0 && std::isfinite(scale) && focal > 0.0 && nearClip > 0.0f))
            {
                return false;
            }

            Globe::Settings settings = Globe::GetSettings();
            Globe::Sanitize(settings);

            const bool terrainParamsChanged =
                (std::abs(settings.RiverStrength - lastRiverStrength) > 1e-4f) ||
                (std::abs(settings.CliffStrataStrength - lastCliffStrength) > 1e-4f) ||
                (std::abs(settings.SeaLevelOffsetMetres - lastSeaLevelOffset) > 1e-2f);
            if (terrainParamsChanged)
            {
                firstFrame = true;
                lastRiverStrength = settings.RiverStrength;
                lastCliffStrength = settings.CliffStrataStrength;
                lastSeaLevelOffset = settings.SeaLevelOffsetMetres;
            }

            const double radialScene = std::hypot(dx, dy, dz);
            const double radialMetres = radialScene * Geo::MetresPerSceneUnit;
            const auto detailed = PlanetRelief::EvaluateDetailed(
                {dx, dy, dz}, earth.seed, double(settings.RiverStrength),
                double(settings.CliffStrataStrength), double(settings.SeaLevelOffsetMetres));
            double surfaceMetres = detailed.TerrainHeightMetres;
            if (detailed.HasWater)
            {
                surfaceMetres = (std::max)(detailed.TerrainHeightMetres, detailed.WaterHeightMetres);
            }
            const double clearanceScene = (radialMetres - earth.radius - surfaceMetres) / Geo::MetresPerSceneUnit;

            // Compute spherical horizon visibility angle (solid Earth tangent + 9 km mountain peak allowance).
            constexpr double solidHorizonRadius = earth.radius - 1000.0;
            constexpr double peakRadius = earth.radius + 9000.0;
            double horizonAngle = 3.14159265358979323846;
            if (radialMetres > solidHorizonRadius)
            {
                const double cameraToTangent = std::acos(std::clamp(solidHorizonRadius / radialMetres, -1.0, 1.0));
                const double tangentToPeak = std::acos(std::clamp(solidHorizonRadius / peakRadius, -1.0, 1.0));
                horizonAngle = (std::min)(3.14159265358979323846, cameraToTangent + tangentToPeak + 0.03);
            }

            FrameConstants constants{};
            XMMATRIX rotation = view;
            rotation.r[3] = XMVectorSet(0.0f, 0.0f, 0.0f, 1.0f);
            const XMMATRIX viewProj = rotation * projection;
            XMStoreFloat4x4(&constants.viewProjection, viewProj);
            ExtractFrustumPlanes(constants.viewProjection, constants.frustumPlanes);

            constants.focus = {static_cast<float>(dx / scale), static_cast<float>(dy / scale),
                               static_cast<float>(dz / scale)};
            constants.radius = static_cast<float>(-Geo::CentreScene().y);
            constants.metresPerUnit = static_cast<float>(Geo::MetresPerSceneUnit);

            const double focusNorm = std::hypot(double(constants.focus.x), double(constants.focus.y),
                                                double(constants.focus.z));
            const double rScale = -Geo::CentreScene().y / focusNorm;
            constants.eyeFromFocus = {static_cast<float>(dx - rScale * double(constants.focus.x)),
                                      static_cast<float>(dy - rScale * double(constants.focus.y)),
                                      static_cast<float>(dz - rScale * double(constants.focus.z))};

            constants.cameraUp = {static_cast<float>(dx / radialScene), static_cast<float>(dy / radialScene),
                                  static_cast<float>(dz / radialScene)};
            constants.horizonMaxAngle = static_cast<float>(horizonAngle);

            // Screen-space LOD split metric (8 cells per chunk, configurable pixel error target).
            const double splitPixels = double(settings.LodDetailPixels) * 16.0;
            constants.altitudeMetric = static_cast<float>(
                splitPixels * (std::max)(clearanceScene, double(nearClip)) / (focal * double(constants.radius)));

            XMFLOAT3 sunDir{};
            if (settings.UseManualSun)
            {
                Globe::ResolveManualSunDirection(settings, sunDir.x, sunDir.y, sunDir.z);
            }
            else
            {
                const XMFLOAT4 daySun = DayNightCycle::GetSunDirection();
                const float sunLen = std::sqrt(daySun.x * daySun.x + daySun.y * daySun.y + daySun.z * daySun.z);
                if (sunLen > 1e-5f)
                {
                    sunDir = {daySun.x / sunLen, daySun.y / sunLen, daySun.z / sunLen};
                }
                else
                {
                    sunDir = {0.52f, 0.69f, -0.49f};
                }
            }
            constants.sunDirection = sunDir;
            constants.sunColor = {1.0f, 0.96f, 0.90f};

            elapsedTimeSeconds = std::fmod(elapsedTimeSeconds + World::GetRawDeltaTime(), 36000.0f);
            constants.timeSeconds = elapsedTimeSeconds;
            constants.slots = kSlots;
            constants.resetCache = 0u;
            if (firstFrame)
            {
                constants.resetCache = 1u;
            }
            constants.seed = earth.seed;

            UINT flags = 0u;
            if (settings.EnableWater)
            {
                flags |= kFeatureWater;
            }
            if (settings.EnableRocks)
            {
                flags |= kFeatureRocks;
            }
            if (settings.EnableTrees)
            {
                flags |= kFeatureTrees;
            }
            if (settings.FreezeLod && !firstFrame)
            {
                flags |= kFeatureFreezeLod;
            }
            constants.featureFlags = flags;

            constants.riverStrength = settings.RiverStrength;
            constants.cliffStrength = settings.CliffStrataStrength;
            constants.rockDensity = settings.RockDensity;
            constants.forestDensity = settings.ForestDensity;
            constants.seaLevelOffset = settings.SeaLevelOffsetMetres;
            constants.lodScale = settings.LodDetailPixels;

            const UINT ringSlot = constantRingIndex % kConstantBufferSlots;
            constantRingIndex = (constantRingIndex + 1u) % kConstantBufferSlots;
            const UINT64 cbOffset = UINT64(ringSlot) * kAlignedConstantSize;
            std::memcpy(constantMapped + cbOffset, &constants, sizeof(constants));
            const D3D12_GPU_VIRTUAL_ADDRESS cbAddress = constantUpload->GetGPUVirtualAddress() + cbOffset;

            auto* list = frame.list;
            const D3D12_GPU_VIRTUAL_ADDRESS poolGpu = poolBuffer->GetGPUVirtualAddress();
            const D3D12_GPU_VIRTUAL_ADDRESS argsGpu = argumentsBuffer->GetGPUVirtualAddress();
            const D3D12_GPU_VIRTUAL_ADDRESS rockGpu = rockBuffer->GetGPUVirtualAddress();
            const D3D12_GPU_VIRTUAL_ADDRESS treeGpu = treeBuffer->GetGPUVirtualAddress();
            const D3D12_GPU_VIRTUAL_ADDRESS cragGpu = cragBuffer->GetGPUVirtualAddress();

            // 1. Reset indirect arguments
            list->SetComputeRootSignature(root.Get());
            list->SetComputeRootConstantBufferView(0u, cbAddress);
            list->SetComputeRootUnorderedAccessView(1u, poolGpu);
            list->SetComputeRootUnorderedAccessView(2u, argsGpu);
            list->SetComputeRootUnorderedAccessView(3u, rockGpu);
            list->SetComputeRootUnorderedAccessView(4u, treeGpu);
            list->SetComputeRootUnorderedAccessView(5u, cragGpu);

            list->SetPipelineState(resetPso.Get());
            list->Dispatch(1u, 1u, 1u);

            D3D12_RESOURCE_BARRIER uavArgs = CD3DX12_RESOURCE_BARRIER::UAV(argumentsBuffer.Get());
            list->ResourceBarrier(1u, &uavArgs);

            // 2. Select active visible chunks (LOD + horizon + frustum culling)
            list->SetPipelineState(selectPso.Get());
            list->Dispatch(1u, 1u, kSlots / 144u);

            constexpr auto stateUav = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
            constexpr auto stateIndirect = D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT;
            constexpr auto stateSrv = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

            D3D12_RESOURCE_BARRIER preGenBarriers[2] = {
                CD3DX12_RESOURCE_BARRIER::UAV(poolBuffer.Get()),
                CD3DX12_RESOURCE_BARRIER::Transition(argumentsBuffer.Get(), stateUav, stateIndirect)
            };
            list->ResourceBarrier(2u, preGenBarriers);

            // 3. Generate newly streamed terrain + hydrology + biome tiles
            list->SetPipelineState(generatePso.Get());
            list->ExecuteIndirect(dispatchSignature.Get(), 1u, argumentsBuffer.Get(), 0u, nullptr, 0u);

            // 4. Emit GPU-compacted rock, cliff crag, and tree instances from visible near chunks
            D3D12_RESOURCE_BARRIER preEmitBarriers[2] = {
                CD3DX12_RESOURCE_BARRIER::UAV(poolBuffer.Get()),
                CD3DX12_RESOURCE_BARRIER::Transition(argumentsBuffer.Get(), stateIndirect, stateUav)
            };
            list->ResourceBarrier(2u, preEmitBarriers);

            // Scatter dispatch args are copied into a dedicated 16-byte indirect buffer
            // because EmitInstances writes rock/tree/crag counts into argumentsBuffer UAV.
            list->SetPipelineState(emitInstancesPso.Get());
            return RecordDrawStages(frame, list, cbAddress, poolGpu, rockGpu, treeGpu, cragGpu, settings);
        }

    private:
        ComPtr<ID3D12Resource> scatterDispatchBuffer;

        bool EnsureScatterDispatchBuffer(ID3D12Device* device)
        {
            if (scatterDispatchBuffer != nullptr)
            {
                return true;
            }
            const CD3DX12_HEAP_PROPERTIES heapProps(D3D12_HEAP_TYPE_DEFAULT);
            const auto desc = CD3DX12_RESOURCE_DESC::Buffer(16u);
            return SUCCEEDED(device->CreateCommittedResource(&heapProps, D3D12_HEAP_FLAG_NONE, &desc,
                                                             D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT, nullptr,
                                                             IID_PPV_ARGS(&scatterDispatchBuffer)));
        }

        bool RecordDrawStages(const Draw::BorrowedFrame& frame, ID3D12GraphicsCommandList* list,
                              D3D12_GPU_VIRTUAL_ADDRESS cbAddress, D3D12_GPU_VIRTUAL_ADDRESS poolGpu,
                              D3D12_GPU_VIRTUAL_ADDRESS rockGpu, D3D12_GPU_VIRTUAL_ADDRESS treeGpu,
                              D3D12_GPU_VIRTUAL_ADDRESS cragGpu, const Globe::Settings& settings)
        {
            constexpr auto stateUav = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
            constexpr auto stateIndirect = D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT;
            constexpr auto stateSrv = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

            if (EnsureScatterDispatchBuffer(frame.device))
            {
                D3D12_RESOURCE_BARRIER copyToScatter[2] = {
                    CD3DX12_RESOURCE_BARRIER::Transition(argumentsBuffer.Get(), stateUav, D3D12_RESOURCE_STATE_COPY_SOURCE),
                    CD3DX12_RESOURCE_BARRIER::Transition(scatterDispatchBuffer.Get(), stateIndirect, D3D12_RESOURCE_STATE_COPY_DEST)
                };
                list->ResourceBarrier(2u, copyToScatter);
                list->CopyBufferRegion(scatterDispatchBuffer.Get(), 0u, argumentsBuffer.Get(), 48u, 12u);

                D3D12_RESOURCE_BARRIER afterCopy[2] = {
                    CD3DX12_RESOURCE_BARRIER::Transition(argumentsBuffer.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, stateUav),
                    CD3DX12_RESOURCE_BARRIER::Transition(scatterDispatchBuffer.Get(), D3D12_RESOURCE_STATE_COPY_DEST, stateIndirect)
                };
                list->ResourceBarrier(2u, afterCopy);

                list->ExecuteIndirect(dispatchSignature.Get(), 1u, scatterDispatchBuffer.Get(), 0u, nullptr, 0u);
            }

            // Transition GBuffer render targets, depth, indirect args, and SRVs for graphics passes.
            D3D12_RESOURCE_BARRIER drawBarriers[Draw::TargetCount + 6]{};
            D3D12_CPU_DESCRIPTOR_HANDLE rtvHandles[Draw::TargetCount]{};
            for (UINT i = 0u; i < Draw::TargetCount; ++i)
            {
                drawBarriers[i] = Draw::Detail::Barrier(frame.targets[i].resource, D3D12_RESOURCE_STATE_RENDER_TARGET);
                rtvHandles[i] = frame.targets[i].handle;
            }
            drawBarriers[Draw::TargetCount + 0] = Draw::Detail::Barrier(frame.depth.resource, D3D12_RESOURCE_STATE_DEPTH_WRITE);
            drawBarriers[Draw::TargetCount + 1] = CD3DX12_RESOURCE_BARRIER::Transition(poolBuffer.Get(), stateUav, stateSrv);
            drawBarriers[Draw::TargetCount + 2] = CD3DX12_RESOURCE_BARRIER::Transition(rockBuffer.Get(), stateUav, stateSrv);
            drawBarriers[Draw::TargetCount + 3] = CD3DX12_RESOURCE_BARRIER::Transition(treeBuffer.Get(), stateUav, stateSrv);
            drawBarriers[Draw::TargetCount + 4] = CD3DX12_RESOURCE_BARRIER::Transition(cragBuffer.Get(), stateUav, stateSrv);
            drawBarriers[Draw::TargetCount + 5] = CD3DX12_RESOURCE_BARRIER::Transition(argumentsBuffer.Get(), stateUav, stateIndirect);
            list->ResourceBarrier(_countof(drawBarriers), drawBarriers);

            list->SetGraphicsRootSignature(root.Get());
            list->SetGraphicsRootConstantBufferView(0u, cbAddress);
            list->SetGraphicsRootShaderResourceView(6u, poolGpu);
            list->SetGraphicsRootShaderResourceView(7u, rockGpu);
            list->SetGraphicsRootShaderResourceView(8u, treeGpu);
            list->SetGraphicsRootShaderResourceView(9u, cragGpu);
            list->RSSetViewports(1u, &frame.viewport);
            list->RSSetScissorRects(1u, &frame.scissor);
            list->OMSetRenderTargets(Draw::TargetCount, rtvHandles, FALSE, &frame.depth.handle);
            list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

            // 5A. Terrain
            list->SetPipelineState(terrainPso.Get());
            list->ExecuteIndirect(drawSignature.Get(), 1u, argumentsBuffer.Get(), 16u, nullptr, 0u);

            // 5B. Ocean & Rivers
            if (settings.EnableWater)
            {
                list->SetPipelineState(waterPso.Get());
                list->ExecuteIndirect(drawSignature.Get(), 1u, argumentsBuffer.Get(), 32u, nullptr, 0u);
            }

            // 5C. Natural Clumped Rocks, Boulders & Pebbles + Cliff Crags
            if (settings.EnableRocks)
            {
                list->SetPipelineState(rockPso.Get());
                list->ExecuteIndirect(drawSignature.Get(), 1u, argumentsBuffer.Get(), 64u, nullptr, 0u);

                list->SetPipelineState(cragPso.Get());
                list->ExecuteIndirect(drawSignature.Get(), 1u, argumentsBuffer.Get(), 96u, nullptr, 0u);
            }

            // 5D. Grounded Procedural Trees
            if (settings.EnableTrees)
            {
                list->SetPipelineState(treePso.Get());
                list->ExecuteIndirect(drawSignature.Get(), 1u, argumentsBuffer.Get(), 80u, nullptr, 0u);
            }

            SampleCounts(list);

            list->OMSetRenderTargets(0u, nullptr, FALSE, nullptr);
            for (auto& barrier : drawBarriers)
            {
                std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
            }
            list->ResourceBarrier(_countof(drawBarriers), drawBarriers);

            firstFrame = false;
            return true;
        }
    };
}
