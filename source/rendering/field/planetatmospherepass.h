#pragma once

#include "planetcamera.h"
#include "planetglobesettings.h"
#include "planetpreviewgeometry.h"
#include "dxccompiler.h"
#include "../graphicslog.h"
#include "daynightcycle.h"
#include "world.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace UnifiedField::PlanetAtmospherePass
{
    namespace Geo = PlanetPreviewGeometry;
    namespace Globe = PlanetGlobe;
    using Microsoft::WRL::ComPtr;

    // Earth-scale physical atmosphere renderer (Transmittance LUT, Multi-Scatter LUT,
    // orbital limb, space starfield, spherical aerial perspective, and orbital cloud deck).
    class Pass
    {
        static constexpr UINT kTransmittanceWidth = 256u;
        static constexpr UINT kTransmittanceHeight = 64u;
        static constexpr UINT kMultiScatterSize = 32u;
        static constexpr UINT kConstantSlots = 4u;
        static constexpr UINT kAlignedConstantSize = 256u;
        static constexpr UINT kDescriptorCount = 8u; // 2 UAV + 6 SRV per ring slot
        static constexpr UINT kTotalDescriptors = kConstantSlots * kDescriptorCount;

        static constexpr UINT kFlagAtmosphere = 1u;
        static constexpr UINT kFlagOrbitalClouds = 2u;

        struct alignas(16) Constants
        {
            XMFLOAT4X4 invRotProjection;
            XMFLOAT3 cameraUp;
            float cameraAltitudeKm;
            XMFLOAT3 sunDirection;
            float metresPerUnit;
            XMFLOAT3 sunColor;
            float hazeDensity;
            XMFLOAT2 viewportSize;
            float atmosphereIntensity;
            float cloudCoverage;
            float timeSeconds;
            UINT flags;
            float padding0;
            float padding1;
        };
        static_assert(sizeof(Constants) <= kAlignedConstantSize);

        ComPtr<ID3D12RootSignature> root;
        ComPtr<ID3D12PipelineState> transmittancePso;
        ComPtr<ID3D12PipelineState> multiScatterPso;
        ComPtr<ID3D12PipelineState> compositePso;

        ComPtr<ID3D12Resource> transmittanceTex;
        ComPtr<ID3D12Resource> multiScatterTex;
        ComPtr<ID3D12Resource> sceneCopyTex;
        ComPtr<ID3D12Resource> constantUpload;
        ComPtr<ID3D12DescriptorHeap> descriptorHeap;

        UINT8* constantMapped = nullptr;
        UINT descriptorIncrement = 0u;
        UINT ringIndex = 0u;
        UINT sceneCopyWidth = 0u;
        UINT sceneCopyHeight = 0u;
        DXGI_FORMAT sceneCopyFormat = DXGI_FORMAT_UNKNOWN;
        DXGI_FORMAT compositeFormat = DXGI_FORMAT_UNKNOWN;

        bool lutsBuilt = false;
        float builtHazeDensity = -1.0f;
        float elapsedSeconds = 0.0f;

        static bool Compile(const char* entry, const char* target, ComPtr<ID3DBlob>& code)
        {
            ComPtr<ID3DBlob> error;
            const HRESULT hr = D3DCompileFromFile(L"shader/hlsl/PlanetAtmosphere.hlsl", nullptr,
                                                  D3D_COMPILE_STANDARD_FILE_INCLUDE, entry, target,
                                                  D3DCOMPILE_OPTIMIZATION_LEVEL3, 0u, &code, &error);
            if (FAILED(hr))
            {
                const char* message = "compile failed";
                if (error != nullptr)
                {
                    message = static_cast<const char*>(error->GetBufferPointer());
                }
                WriteGraphicsLog("PlanetAtmosphere %s: %s\n", entry, message);
            }
            return SUCCEEDED(hr) && code != nullptr;
        }

        bool EnsureCompositePso(ID3D12Device* device, DXGI_FORMAT targetFormat)
        {
            if (compositePso != nullptr && compositeFormat == targetFormat)
            {
                return true;
            }

            ComPtr<ID3DBlob> vsCode;
            ComPtr<ID3DBlob> psCode;
            if (!Compile("AtmosphereCompositeVS", "vs_6_0", vsCode) ||
                !Compile("AtmosphereCompositePS", "ps_6_0", psCode))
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
            desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
            desc.DepthStencilState = CD3DX12_DEPTH_STENCIL_DESC(D3D12_DEFAULT);
            desc.DepthStencilState.DepthEnable = FALSE;
            desc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
            desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
            desc.NumRenderTargets = 1u;
            desc.RTVFormats[0] = targetFormat;
            desc.SampleDesc.Count = 1u;

            if (FAILED(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&compositePso))))
            {
                return false;
            }
            compositeFormat = targetFormat;
            return true;
        }

        bool EnsureSceneCopy(ID3D12Device* device, ID3D12Resource* sceneTarget)
        {
            const D3D12_RESOURCE_DESC srcDesc = sceneTarget->GetDesc();
            const UINT width = static_cast<UINT>(srcDesc.Width);
            const UINT height = srcDesc.Height;
            if (sceneCopyTex != nullptr && sceneCopyWidth == width && sceneCopyHeight == height &&
                sceneCopyFormat == srcDesc.Format)
            {
                return true;
            }

            sceneCopyTex.Reset();
            const CD3DX12_HEAP_PROPERTIES heapProps(D3D12_HEAP_TYPE_DEFAULT);
            const auto copyDesc = CD3DX12_RESOURCE_DESC::Tex2D(srcDesc.Format, width, height, 1u, 1u);
            if (FAILED(device->CreateCommittedResource(&heapProps, D3D12_HEAP_FLAG_NONE, &copyDesc,
                                                       D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr,
                                                       IID_PPV_ARGS(&sceneCopyTex))))
            {
                return false;
            }

            sceneCopyWidth = width;
            sceneCopyHeight = height;
            sceneCopyFormat = srcDesc.Format;
            return true;
        }

        D3D12_CPU_DESCRIPTOR_HANDLE CpuHandle(UINT index) const noexcept
        {
            return CD3DX12_CPU_DESCRIPTOR_HANDLE(descriptorHeap->GetCPUDescriptorHandleForHeapStart(),
                                                 static_cast<INT>(index), descriptorIncrement);
        }

        D3D12_GPU_DESCRIPTOR_HANDLE GpuHandle(UINT index) const noexcept
        {
            return CD3DX12_GPU_DESCRIPTOR_HANDLE(descriptorHeap->GetGPUDescriptorHandleForHeapStart(),
                                                 static_cast<INT>(index), descriptorIncrement);
        }

        static bool CreateLutTexture(ID3D12Device* device, UINT width, UINT height, ComPtr<ID3D12Resource>& outTex)
        {
            const CD3DX12_HEAP_PROPERTIES heapProps(D3D12_HEAP_TYPE_DEFAULT);
            const auto desc = CD3DX12_RESOURCE_DESC::Tex2D(DXGI_FORMAT_R16G16B16A16_FLOAT, width, height, 1u, 1u,
                                                           1u, 0u, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
            return SUCCEEDED(device->CreateCommittedResource(&heapProps, D3D12_HEAP_FLAG_NONE, &desc,
                                                             D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                             IID_PPV_ARGS(&outTex)));
        }

        void UpdateDescriptors(ID3D12Device* device, UINT baseSlot, ID3D12Resource* depthTex,
                               ID3D12Resource* normalTex, ID3D12Resource* materialTex)
        {
            // Slots +0..+1: UAVs (Transmittance, MultiScatter)
            D3D12_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
            uavDesc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
            uavDesc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
            device->CreateUnorderedAccessView(transmittanceTex.Get(), nullptr, &uavDesc, CpuHandle(baseSlot + 0u));
            device->CreateUnorderedAccessView(multiScatterTex.Get(), nullptr, &uavDesc, CpuHandle(baseSlot + 1u));

            // Slots +2..+7: SRVs (t0..t5)
            auto writeSrv = [&](UINT offset, ID3D12Resource* resource, DXGI_FORMAT format)
            {
                D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
                srvDesc.Format = format;
                srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
                srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
                srvDesc.Texture2D.MipLevels = 1u;
                device->CreateShaderResourceView(resource, &srvDesc, CpuHandle(baseSlot + offset));
            };

            writeSrv(2u, transmittanceTex.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT);
            writeSrv(3u, multiScatterTex.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT);
            writeSrv(4u, sceneCopyTex.Get(), sceneCopyFormat);
            writeSrv(5u, depthTex, depthTex->GetDesc().Format);
            writeSrv(6u, normalTex, normalTex->GetDesc().Format);
            writeSrv(7u, materialTex, materialTex->GetDesc().Format);
        }

    public:
        ~Pass()
        {
            if (constantUpload != nullptr && constantMapped != nullptr)
            {
                constantUpload->Unmap(0u, nullptr);
                constantMapped = nullptr;
            }
        }

        bool Initialize(ID3D12Device* device)
        {
            CD3DX12_DESCRIPTOR_RANGE uavRange{};
            uavRange.Init(D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 2u, 0u);
            CD3DX12_DESCRIPTOR_RANGE srvRange{};
            srvRange.Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 6u, 0u);

            CD3DX12_ROOT_PARAMETER params[3]{};
            params[0].InitAsConstantBufferView(0u);
            params[1].InitAsDescriptorTable(1u, &uavRange);
            params[2].InitAsDescriptorTable(1u, &srvRange);

            const CD3DX12_STATIC_SAMPLER_DESC linearClamp(
                0u, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP);
            const CD3DX12_ROOT_SIGNATURE_DESC rootDesc(_countof(params), params, 1u, &linearClamp);

            ComPtr<ID3DBlob> blob;
            ComPtr<ID3DBlob> error;
            if (FAILED(D3D12SerializeRootSignature(&rootDesc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &error)) ||
                FAILED(device->CreateRootSignature(0u, blob->GetBufferPointer(), blob->GetBufferSize(),
                                                   IID_PPV_ARGS(&root))))
            {
                return false;
            }

            auto createCompute = [&](const char* entry, ComPtr<ID3D12PipelineState>& outPso) -> bool
            {
                ComPtr<ID3DBlob> csCode;
                if (!Compile(entry, "cs_6_0", csCode))
                {
                    return false;
                }
                D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
                desc.pRootSignature = root.Get();
                desc.CS = {csCode->GetBufferPointer(), csCode->GetBufferSize()};
                return SUCCEEDED(device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&outPso)));
            };

            if (!createCompute("BuildTransmittance", transmittancePso) ||
                !createCompute("BuildMultiScatter", multiScatterPso))
            {
                return false;
            }

            if (!CreateLutTexture(device, kTransmittanceWidth, kTransmittanceHeight, transmittanceTex) ||
                !CreateLutTexture(device, kMultiScatterSize, kMultiScatterSize, multiScatterTex))
            {
                return false;
            }

            D3D12_DESCRIPTOR_HEAP_DESC heapDesc{};
            heapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
            heapDesc.NumDescriptors = kTotalDescriptors;
            heapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
            if (FAILED(device->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&descriptorHeap))))
            {
                return false;
            }
            descriptorIncrement = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

            const CD3DX12_HEAP_PROPERTIES uploadHeap(D3D12_HEAP_TYPE_UPLOAD);
            const auto cbDesc = CD3DX12_RESOURCE_DESC::Buffer(UINT64(kConstantSlots) * kAlignedConstantSize);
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

            lutsBuilt = false;
            builtHazeDensity = -1.0f;
            return true;
        }

        // Composites physical Earth-scale sky, orbital limb, aerial perspective, and orbital clouds
        // onto sceneTarget (expected in D3D12_RESOURCE_STATE_RENDER_TARGET on entry and exit).
        bool Execute(ID3D12Device* device, ID3D12GraphicsCommandList* list,
                     ID3D12Resource* sceneTarget, D3D12_CPU_DESCRIPTOR_HANDLE sceneRtv,
                     ID3D12Resource* depthTex, ID3D12Resource* normalTex, ID3D12Resource* materialTex,
                     FXMMATRIX view, CXMMATRIX projection, XMFLOAT3 cameraPos,
                     const D3D12_VIEWPORT& viewport, const D3D12_RECT& scissor)
        {
            if (!device || !list || !sceneTarget || !depthTex || !normalTex || !materialTex)
            {
                return false;
            }

            Globe::Settings settings = Globe::GetSettings();
            Globe::Sanitize(settings);
            if (!settings.EnableAtmosphere)
            {
                return false;
            }

            const D3D12_RESOURCE_DESC sceneDesc = sceneTarget->GetDesc();
            if (!EnsureCompositePso(device, sceneDesc.Format) || !EnsureSceneCopy(device, sceneTarget))
            {
                return false;
            }

            constexpr auto earth = Geo::EarthSurfaceWindow;
            constexpr auto centreScene = Geo::CentreScene();
            double eyeX = double(cameraPos.x);
            double eyeY = double(cameraPos.y);
            double eyeZ = double(cameraPos.z);
            const auto& planetCam = PlanetCamera::Get();
            if (Globe::IsPlanetCameraModeEnabled() && planetCam.Initialized)
            {
                eyeX = planetCam.Eye.x;
                eyeY = planetCam.Eye.y;
                eyeZ = planetCam.Eye.z;
            }
            const double dx = eyeX - centreScene.x;
            const double dy = eyeY - centreScene.y;
            const double dz = eyeZ - centreScene.z;
            const double radialScene = std::hypot(dx, dy, dz);
            if (!(radialScene > 1e-6 && std::isfinite(radialScene)))
            {
                return false;
            }

            const double radialKm = radialScene * (Geo::MetresPerSceneUnit * 0.001);
            const double altitudeKm = (std::max)(0.0, radialKm - earth.radius * 0.001);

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

            elapsedSeconds = std::fmod(elapsedSeconds + World::GetRawDeltaTime(), 36000.0f);

            // Camera-relative inverse rotation-projection avoids FP32 Earth-radius cancellation.
            XMMATRIX viewRotation = view;
            viewRotation.r[3] = XMVectorSet(0.0f, 0.0f, 0.0f, 1.0f);

            Constants constants{};
            XMStoreFloat4x4(&constants.invRotProjection, XMMatrixInverse(nullptr, viewRotation * projection));
            constants.cameraUp = {static_cast<float>(dx / radialScene), static_cast<float>(dy / radialScene),
                                  static_cast<float>(dz / radialScene)};
            constants.cameraAltitudeKm = static_cast<float>(altitudeKm);
            constants.sunDirection = sunDir;
            constants.metresPerUnit = static_cast<float>(Geo::MetresPerSceneUnit);
            constants.sunColor = {1.0f, 0.96f, 0.90f};
            constants.hazeDensity = settings.HazeDensity;
            constants.viewportSize = {viewport.Width, viewport.Height};
            constants.atmosphereIntensity = settings.AtmosphereIntensity;
            constants.cloudCoverage = settings.OrbitalCloudCoverage;
            constants.timeSeconds = elapsedSeconds;

            UINT activeFlags = kFlagAtmosphere;
            if (settings.EnableOrbitalClouds)
            {
                activeFlags |= kFlagOrbitalClouds;
            }
            constants.flags = activeFlags;

            const UINT slot = ringIndex % kConstantSlots;
            ringIndex = (ringIndex + 1u) % kConstantSlots;
            const UINT64 cbOffset = UINT64(slot) * kAlignedConstantSize;
            std::memcpy(constantMapped + cbOffset, &constants, sizeof(constants));
            const D3D12_GPU_VIRTUAL_ADDRESS cbGpu = constantUpload->GetGPUVirtualAddress() + cbOffset;

            const UINT baseSlot = slot * kDescriptorCount;
            UpdateDescriptors(device, baseSlot, depthTex, normalTex, materialTex);

            ID3D12DescriptorHeap* heaps[] = {descriptorHeap.Get()};
            list->SetDescriptorHeaps(1u, heaps);

            // Rebuild transmittance and multiple-scattering tables on init or haze density change.
            const bool rebuildLuts = !lutsBuilt || std::abs(settings.HazeDensity - builtHazeDensity) > 1e-3f;
            if (rebuildLuts)
            {
                D3D12_RESOURCE_STATES initialLutState = D3D12_RESOURCE_STATE_COMMON;
                if (lutsBuilt)
                {
                    initialLutState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
                }
                D3D12_RESOURCE_BARRIER toUav[2] = {
                    CD3DX12_RESOURCE_BARRIER::Transition(transmittanceTex.Get(), initialLutState,
                                                         D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
                    CD3DX12_RESOURCE_BARRIER::Transition(multiScatterTex.Get(), initialLutState,
                                                         D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
                };
                list->ResourceBarrier(2u, toUav);

                list->SetComputeRootSignature(root.Get());
                list->SetComputeRootConstantBufferView(0u, cbGpu);
                list->SetComputeRootDescriptorTable(1u, GpuHandle(baseSlot + 0u));
                list->SetComputeRootDescriptorTable(2u, GpuHandle(baseSlot + 2u));

                list->SetPipelineState(transmittancePso.Get());
                list->Dispatch((kTransmittanceWidth + 7u) / 8u, (kTransmittanceHeight + 7u) / 8u, 1u);

                // Transition transmittance LUT to non-pixel SRV for BuildMultiScatter to sample.
                D3D12_RESOURCE_BARRIER transToSrv = CD3DX12_RESOURCE_BARRIER::Transition(
                    transmittanceTex.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                list->ResourceBarrier(1u, &transToSrv);

                list->SetPipelineState(multiScatterPso.Get());
                list->Dispatch((kMultiScatterSize + 7u) / 8u, (kMultiScatterSize + 7u) / 8u, 1u);

                D3D12_RESOURCE_BARRIER finishLuts[2] = {
                    CD3DX12_RESOURCE_BARRIER::Transition(transmittanceTex.Get(),
                        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE),
                    CD3DX12_RESOURCE_BARRIER::Transition(multiScatterTex.Get(),
                        D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE)
                };
                list->ResourceBarrier(2u, finishLuts);

                lutsBuilt = true;
                builtHazeDensity = settings.HazeDensity;
            }

            // Copy current HDR scene color so composite PS can apply exact RGB transmittance + in-scattering.
            D3D12_RESOURCE_BARRIER preCopy[2] = {
                CD3DX12_RESOURCE_BARRIER::Transition(sceneTarget, D3D12_RESOURCE_STATE_RENDER_TARGET,
                                                     D3D12_RESOURCE_STATE_COPY_SOURCE),
                CD3DX12_RESOURCE_BARRIER::Transition(sceneCopyTex.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                                     D3D12_RESOURCE_STATE_COPY_DEST)
            };
            list->ResourceBarrier(2u, preCopy);
            list->CopyResource(sceneCopyTex.Get(), sceneTarget);

            D3D12_RESOURCE_BARRIER postCopy[2] = {
                CD3DX12_RESOURCE_BARRIER::Transition(sceneTarget, D3D12_RESOURCE_STATE_COPY_SOURCE,
                                                     D3D12_RESOURCE_STATE_RENDER_TARGET),
                CD3DX12_RESOURCE_BARRIER::Transition(sceneCopyTex.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                                                     D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE)
            };
            list->ResourceBarrier(2u, postCopy);

            list->SetGraphicsRootSignature(root.Get());
            list->SetGraphicsRootConstantBufferView(0u, cbGpu);
            list->SetGraphicsRootDescriptorTable(2u, GpuHandle(baseSlot + 2u));
            list->SetPipelineState(compositePso.Get());
            list->RSSetViewports(1u, &viewport);
            list->RSSetScissorRects(1u, &scissor);
            list->OMSetRenderTargets(1u, &sceneRtv, FALSE, nullptr);
            list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            list->DrawInstanced(3u, 1u, 0u, 0u);
            return true;
        }
    };
}
