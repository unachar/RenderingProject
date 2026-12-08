#include "pch.h"
#include "gpusceneculling.h"
#include "shaderpipelines.h"
#include "componentmanager.h"
#include "camera.h"
#include "renderprofiler.h"
#include "visibility/gpuvisibility.h"
#include "persistentpsocache.h"

void GpuSceneCulling::Prepare(ID3D12Device* device, uint32_t slots, uint32_t frame)
{
    Visibility.BeginFrame(frame);
    Visibility.Ensure(device, slots, sizeof(uint32_t), frame, L"GPU Scene Visibility", true);
    if (m_Pipeline)
    {
        return;
    }
    CD3DX12_ROOT_PARAMETER parameters[5];
    parameters[0].InitAsShaderResourceView(0);
    parameters[1].InitAsShaderResourceView(1);
    parameters[2].InitAsShaderResourceView(2);
    parameters[3].InitAsUnorderedAccessView(0);
    parameters[4].InitAsConstants(28, 0);
    CD3DX12_ROOT_SIGNATURE_DESC description;
    description.Init(_countof(parameters), parameters);
    ComPtr<ID3DBlob> serialized, errors;
    if (FAILED(D3D12SerializeRootSignature(&description, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &errors)))
    {
        throw runtime_error("GPU scene culling root signature failed");
    }
    if (FAILED(PersistentPsoCache::CreateRootSignature(device, 0, serialized->GetBufferPointer(), serialized->GetBufferSize(),
                                           IID_PPV_ARGS(&m_Root))))
    {
        throw runtime_error("GPU scene culling root creation failed");
    }
    ComPtr<ID3DBlob> shader;
    ShaderDescription shaderDescription{};
    shaderDescription.csoPath = "shader/hlsl/build/GpuSceneCullCS.cso";
    shaderDescription.ppBlob = shader.GetAddressOf();
    if (!ShaderPipelines::LoadShaderBlob(shaderDescription))
    {
        throw runtime_error("GPU scene culling shader is missing");
    }
    D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline{};
    pipeline.pRootSignature = m_Root.Get();
    pipeline.CS = {shader->GetBufferPointer(), shader->GetBufferSize()};
    if (FAILED(PersistentPsoCache::Compute(device, pipeline, m_Pipeline)))
    {
        throw runtime_error("GPU scene culling pipeline failed");
    }
}

void GpuSceneCulling::ExecuteCulling(ID3D12GraphicsCommandList* commands, ID3D12Resource* instances,
                                     ID3D12Resource* meshes, ID3D12Resource* materials, uint32_t slots,
                                     uint32_t meshCount, uint32_t materialCount)
{
    if (!slots)
    {
        return;
    }

    struct Constants
    {
        XMFLOAT4 FrustumPlanes[6];
        uint32_t Slots;
        uint32_t Meshes;
        uint32_t Materials;
        uint32_t EnableFrustum;
    } constants{};

    static_assert(sizeof(constants) == 112);

    XMFLOAT4X4 viewProjection{};
    XMStoreFloat4x4(&viewProjection, XMMatrixIdentity());
    const EntityID camera = Camera::GetCameraEntity();
    if (camera != g_kINVALID_ENTITY && ComponentManager::HasComponent<CameraComponent>(camera))
    {
        const auto& data = ComponentManager::GetComponentUnchecked<CameraComponent>(camera);
        XMStoreFloat4x4(&viewProjection,
                        XMLoadFloat4x4(&data.ViewMatrix) * XMLoadFloat4x4(&data.ProjectionMatrix));
        if (GPUVisibility::GetSettings().FreezeCamera)
        {
            viewProjection = GPUVisibility::CullingViewProjection();
        }
        constants.EnableFrustum = GPUVisibility::GetSettings().Frustum ? 1u : 0u;
    }

    // Precompute the 6 guarded clip-space half-space planes once on the CPU so
    // GpuSceneCullCS can perform direct plane-AABB tests with early-out.
    constexpr float kFrustumGuard = 1.02f;
    const XMFLOAT4X4& m = viewProjection;
    constants.FrustumPlanes[0] = {m._14 * kFrustumGuard + m._11, m._24 * kFrustumGuard + m._21,
                                  m._34 * kFrustumGuard + m._31, m._44 * kFrustumGuard + m._41};
    constants.FrustumPlanes[1] = {m._14 * kFrustumGuard - m._11, m._24 * kFrustumGuard - m._21,
                                  m._34 * kFrustumGuard - m._31, m._44 * kFrustumGuard - m._41};
    constants.FrustumPlanes[2] = {m._14 * kFrustumGuard + m._12, m._24 * kFrustumGuard + m._22,
                                  m._34 * kFrustumGuard + m._32, m._44 * kFrustumGuard + m._42};
    constants.FrustumPlanes[3] = {m._14 * kFrustumGuard - m._12, m._24 * kFrustumGuard - m._22,
                                  m._34 * kFrustumGuard - m._32, m._44 * kFrustumGuard - m._42};
    constants.FrustumPlanes[4] = {m._13, m._23, m._33, m._43};
    constants.FrustumPlanes[5] = {m._14 - m._13, m._24 - m._23, m._34 - m._33, m._44 - m._43};

    constants.Slots = slots;
    constants.Meshes = meshCount;
    constants.Materials = materialCount;
    RenderProfiler::ScopedEvent profile("GPU Scene Culling", commands);
    commands->SetComputeRootSignature(m_Root.Get());
    commands->SetPipelineState(m_Pipeline.Get());
    commands->SetComputeRootShaderResourceView(0, instances->GetGPUVirtualAddress());
    commands->SetComputeRootShaderResourceView(1, meshes->GetGPUVirtualAddress());
    commands->SetComputeRootShaderResourceView(2, materials->GetGPUVirtualAddress());
    commands->SetComputeRootUnorderedAccessView(3, Visibility.Resource()->GetGPUVirtualAddress());
    commands->SetComputeRoot32BitConstants(4, 28, &constants, 0);
    commands->Dispatch((slots + 63) / 64, 1, 1);
}
