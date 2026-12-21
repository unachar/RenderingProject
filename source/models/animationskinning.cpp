#include "pch.h"
#include "animationmodel.h"
#include "animationmath.h"
#include "graphicsdevice.h"
#include "shaderpipelines.h"
#include "psomanager.h"
#include "frameconstants.h"
#include "skinningwork.h"
#include "temporalhistorycontext.h"

using namespace AnimationMath;

bool AnimationModelResource::CreateGpuSkinningBuffers(ID3D12Device* device)
{
    UINT numMeshes = (UINT)m_Meshes.size();

    // Bone indices are assigned during Load, before base and outline buffers are uploaded.
    // Keep the legacy span for models with offsets at the end of the palette.
    size_t skeletonExtent = 0;
    for (const auto& bone : m_BoneIndexMap)
    {
        const size_t index = (std::min<size_t>)(bone.second, m_kMAX_BONES - 1);
        skeletonExtent = (std::max)(skeletonExtent, index + 1);
    }
    const UINT boneCount =
        AnimationSkinning::UploadMatrixCount(skeletonExtent, !m_AdditionalSkinningOffsets.empty(), m_kMAX_BONES);

    // No descriptors or pose writers refer to a partially allocated palette.
    decltype(m_BoneBuffers) buffers{};
    decltype(m_pBoneBufferMapped) mapped{};
    {
        const size_t boneBufferSize = sizeof(XMFLOAT4X4) * boneCount;
        const auto heapProps = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_UPLOAD);
        const auto resDesc = CD3DX12_RESOURCE_DESC::Buffer(boneBufferSize);

        XMFLOAT4X4 identity;
        XMStoreFloat4x4(&identity, XMMatrixIdentity());
        const vector<XMFLOAT4X4> identityBones(boneCount, identity);

        for (UINT frame = 0; frame < RendererState::g_kFRAME_COUNT; ++frame)
        {
            HRESULT hr = device->CreateCommittedResource(&heapProps, D3D12_HEAP_FLAG_NONE, &resDesc,
                                                         D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                         IID_PPV_ARGS(&buffers[frame]));
            if (FAILED(hr))
            {
                return false;
            }
            CD3DX12_RANGE readRange(0, 0);
            hr = buffers[frame]->Map(0, &readRange, &mapped[frame]);
            if (FAILED(hr) || !mapped[frame])
            {
                Debug::Log("ERROR: Failed to map bone buffer\n");
                return false;
            }
            memcpy(mapped[frame], identityBones.data(), boneBufferSize);
        }
    }

    {
        D3D12_DESCRIPTOR_HEAP_DESC heapDesc{};
        heapDesc.NumDescriptors = numMeshes * m_kSKINNING_DESCRIPTORS_PER_MESH;
        heapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        heapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        HRESULT hr = device->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&m_SkinningDescHeap));
        if (FAILED(hr))
        {
            return false;
        }
    }

    UINT descSize = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    for (UINT m = 0; m < numMeshes; m++)
    {
        UINT vertexCount = m_Meshes[m].VertexCount;
        const UINT descriptorBase = m * m_kSKINNING_DESCRIPTORS_PER_MESH;

        {
            UINT bufSize = sizeof(GpuSkinVertex) * vertexCount;
            auto heapProps = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_UPLOAD);
            auto resDesc = CD3DX12_RESOURCE_DESC::Buffer(bufSize);
            HRESULT hr = device->CreateCommittedResource(&heapProps, D3D12_HEAP_FLAG_NONE, &resDesc,
                                                         D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                         IID_PPV_ARGS(&m_Meshes[m].InputVertexBuffer));
            if (FAILED(hr))
            {
                return false;
            }

            UINT8* pDest = nullptr;
            CD3DX12_RANGE readRange(0, 0);
            hr = m_Meshes[m].InputVertexBuffer->Map(0, &readRange, reinterpret_cast<void**>(&pDest));
            if (FAILED(hr) || !pDest)
            {
                Debug::Log("ERROR: Failed to map input vertex buffer\n");
                return false;
            }
            memcpy(pDest, m_GpuSkinVertices[m].data(), bufSize);
            m_Meshes[m].InputVertexBuffer->Unmap(0, nullptr);

            D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
            srvDesc.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
            srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            srvDesc.Buffer.NumElements = vertexCount;
            srvDesc.Buffer.StructureByteStride = sizeof(GpuSkinVertex);
            srvDesc.Format = DXGI_FORMAT_UNKNOWN;
            m_Meshes[m].SrvInputVertexIndex = descriptorBase + m_kINPUT_VERTEX_SRV_OFFSET;
            CD3DX12_CPU_DESCRIPTOR_HANDLE srvHandle(m_SkinningDescHeap->GetCPUDescriptorHandleForHeapStart(),
                                                    m_Meshes[m].SrvInputVertexIndex, descSize);
            device->CreateShaderResourceView(m_Meshes[m].InputVertexBuffer.Get(), &srvDesc, srvHandle);
        }

        for (UINT frame = 0; frame < RendererState::g_kFRAME_COUNT; ++frame)
        {
            D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
            srvDesc.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
            srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            srvDesc.Buffer.NumElements = boneCount;
            srvDesc.Buffer.StructureByteStride = sizeof(XMFLOAT4X4);
            srvDesc.Format = DXGI_FORMAT_UNKNOWN;
            CD3DX12_CPU_DESCRIPTOR_HANDLE srvHandle(m_SkinningDescHeap->GetCPUDescriptorHandleForHeapStart(),
                                                    descriptorBase + m_kBONE_SRV_OFFSET + frame, descSize);
            device->CreateShaderResourceView(buffers[frame].Get(), &srvDesc, srvHandle);
        }

        {
            UINT bufSize = sizeof(ModelVertex) * vertexCount;
            auto heapProps = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
            auto resDesc = CD3DX12_RESOURCE_DESC::Buffer(bufSize, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
            HRESULT hr =
                device->CreateCommittedResource(&heapProps, D3D12_HEAP_FLAG_NONE, &resDesc, D3D12_RESOURCE_STATE_COMMON,
                                                nullptr, IID_PPV_ARGS(&m_Meshes[m].VertexBuffer));
            if (FAILED(hr))
            {
                return false;
            }
            hr =
                device->CreateCommittedResource(&heapProps, D3D12_HEAP_FLAG_NONE, &resDesc, D3D12_RESOURCE_STATE_COMMON,
                                                nullptr, IID_PPV_ARGS(&m_Meshes[m].PreviousVertexBuffer));
            if (FAILED(hr))
            {
                return false;
            }

            D3D12_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
            uavDesc.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
            uavDesc.Buffer.NumElements = vertexCount;
            uavDesc.Buffer.StructureByteStride = sizeof(ModelVertex);
            uavDesc.Format = DXGI_FORMAT_UNKNOWN;
            m_Meshes[m].UavOutputVertexIndex = descriptorBase + m_kOUTPUT_VERTEX_UAV_OFFSET;
            CD3DX12_CPU_DESCRIPTOR_HANDLE uavHandle(m_SkinningDescHeap->GetCPUDescriptorHandleForHeapStart(),
                                                    m_Meshes[m].UavOutputVertexIndex, descSize);
            device->CreateUnorderedAccessView(m_Meshes[m].VertexBuffer.Get(), nullptr, &uavDesc, uavHandle);

            m_Meshes[m].VertexBufferView.BufferLocation = m_Meshes[m].VertexBuffer->GetGPUVirtualAddress();
            m_Meshes[m].VertexBufferView.SizeInBytes = bufSize;
            m_Meshes[m].VertexBufferView.StrideInBytes = sizeof(ModelVertex);
            m_Meshes[m].PreviousVertexBufferView.BufferLocation =
                m_Meshes[m].PreviousVertexBuffer->GetGPUVirtualAddress();
            m_Meshes[m].PreviousVertexBufferView.SizeInBytes = bufSize;
            m_Meshes[m].PreviousVertexBufferView.StrideInBytes = sizeof(ModelVertex);
        }

        for (int mode = 0; mode < kToonOutlineModeCount; ++mode)
        {
            const UINT teoVertexCount = m_Meshes[m].TeoVertexCounts[mode];
            if (teoVertexCount == 0 || m_TeoGpuSkinVerticesByMode[m][mode].empty())
            {
                continue;
            }

            {
                UINT bufSize = sizeof(GpuSkinVertex) * teoVertexCount;
                auto heapProps = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_UPLOAD);
                auto resDesc = CD3DX12_RESOURCE_DESC::Buffer(bufSize);
                HRESULT hr = device->CreateCommittedResource(&heapProps, D3D12_HEAP_FLAG_NONE, &resDesc,
                                                             D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                             IID_PPV_ARGS(&m_Meshes[m].TeoInputVertexBuffers[mode]));
                if (FAILED(hr))
                {
                    return false;
                }

                UINT8* pDest = nullptr;
                CD3DX12_RANGE readRange(0, 0);
                hr = m_Meshes[m].TeoInputVertexBuffers[mode]->Map(0, &readRange, reinterpret_cast<void**>(&pDest));
                if (FAILED(hr) || !pDest)
                {
                    Debug::Log("ERROR: Failed to map TEO input vertex buffer\n");
                    return false;
                }
                memcpy(pDest, m_TeoGpuSkinVerticesByMode[m][mode].data(), bufSize);
                m_Meshes[m].TeoInputVertexBuffers[mode]->Unmap(0, nullptr);

                D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
                srvDesc.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
                srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
                srvDesc.Buffer.NumElements = teoVertexCount;
                srvDesc.Buffer.StructureByteStride = sizeof(GpuSkinVertex);
                srvDesc.Format = DXGI_FORMAT_UNKNOWN;
                m_Meshes[m].SrvTeoInputVertexIndices[mode] = descriptorBase + m_kTEO_DESCRIPTOR_OFFSET + (mode * 2);
                CD3DX12_CPU_DESCRIPTOR_HANDLE srvHandle(m_SkinningDescHeap->GetCPUDescriptorHandleForHeapStart(),
                                                        m_Meshes[m].SrvTeoInputVertexIndices[mode], descSize);
                device->CreateShaderResourceView(m_Meshes[m].TeoInputVertexBuffers[mode].Get(), &srvDesc, srvHandle);
            }

            {
                UINT bufSize = sizeof(ModelVertex) * teoVertexCount;
                auto heapProps = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
                auto resDesc = CD3DX12_RESOURCE_DESC::Buffer(bufSize, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
                HRESULT hr = device->CreateCommittedResource(&heapProps, D3D12_HEAP_FLAG_NONE, &resDesc,
                                                             D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                             IID_PPV_ARGS(&m_Meshes[m].TeoVertexBuffers[mode]));
                if (FAILED(hr))
                {
                    return false;
                }

                D3D12_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
                uavDesc.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
                uavDesc.Buffer.NumElements = teoVertexCount;
                uavDesc.Buffer.StructureByteStride = sizeof(ModelVertex);
                uavDesc.Format = DXGI_FORMAT_UNKNOWN;
                m_Meshes[m].UavTeoOutputVertexIndices[mode] =
                    descriptorBase + m_kTEO_DESCRIPTOR_OFFSET + (mode * 2) + 1;
                CD3DX12_CPU_DESCRIPTOR_HANDLE uavHandle(m_SkinningDescHeap->GetCPUDescriptorHandleForHeapStart(),
                                                        m_Meshes[m].UavTeoOutputVertexIndices[mode], descSize);
                device->CreateUnorderedAccessView(m_Meshes[m].TeoVertexBuffers[mode].Get(), nullptr, &uavDesc,
                                                  uavHandle);

                m_Meshes[m].TeoVertexBufferViews[mode].BufferLocation =
                    m_Meshes[m].TeoVertexBuffers[mode]->GetGPUVirtualAddress();
                m_Meshes[m].TeoVertexBufferViews[mode].SizeInBytes = bufSize;
                m_Meshes[m].TeoVertexBufferViews[mode].StrideInBytes = sizeof(ModelVertex);

                if (mode == static_cast<int>(ToonOutlineMeshMode::Balanced))
                {
                    m_Meshes[m].TeoInputVertexBuffer = m_Meshes[m].TeoInputVertexBuffers[mode];
                    m_Meshes[m].TeoVertexBuffer = m_Meshes[m].TeoVertexBuffers[mode];
                    m_Meshes[m].TeoVertexBufferView = m_Meshes[m].TeoVertexBufferViews[mode];
                    m_Meshes[m].SrvTeoInputVertexIndex = m_Meshes[m].SrvTeoInputVertexIndices[mode];
                    m_Meshes[m].UavTeoOutputVertexIndex = m_Meshes[m].UavTeoOutputVertexIndices[mode];
                }
            }
        }
    }
    m_BoneBuffers = std::move(buffers);
    m_pBoneBufferMapped = mapped;
    m_SkinningMatrixCount = boneCount;
    return true;
}

void AnimationModelResource::DispatchGpuSkinning(ID3D12GraphicsCommandList* pCommandList, uint32_t outlineModes)
{
    const bool skinBase = m_SkinningVersion != m_DispatchedSkinningVersion;
    const uint64_t frame = TemporalHistory::Context::GetFrameSerial();
    // Preserve motion across all passes in the update frame, then consume it on
    // the first unchanged frame. A cached pose must not keep its last velocity.
    const bool settleHistory = !skinBase && !m_SkinningHistorySettled && frame != m_LastBaseSkinningFrame;
    const uint32_t skinModes =
        PlanOutlineSkinningModes(m_SkinningVersion, m_DispatchedOutlineSkinningVersions, outlineModes);
    if (!pCommandList || m_SkinningMatrixCount == 0 || !m_SkinningDescHeap ||
        !ShaderPipelines::GetSkinningRootSignature() ||
        !PsoManager::GetSkinningPso() || (!skinBase && skinModes == 0 && !settleHistory))
    {
        return;
    }
    // 姿勢が変わらなくても、後続フレームでマテリアルの輪郭線が有効になる場合がある。
    // 輪郭線だけを生成する前に、キャッシュした姿勢を現在のフレームスロットへアップロードする。
    const UINT boneFrame = GraphicsDevice::GetFrameIndex() % RendererState::g_kFRAME_COUNT;
    if (!skinBase && skinModes != 0 && m_pBoneBufferMapped[boneFrame] &&
        m_BoneMatricesScratch.size() == m_SkinningMatrixCount)
    {
        memcpy(m_pBoneBufferMapped[boneFrame], m_BoneMatricesScratch.data(),
               m_BoneMatricesScratch.size() * sizeof(XMFLOAT4X4));
    }

    pCommandList->SetComputeRootSignature(ShaderPipelines::GetSkinningRootSignature());
    pCommandList->SetPipelineState(PsoManager::GetSkinningPso());

    ID3D12DescriptorHeap* heaps[] = {m_SkinningDescHeap.Get()};
    pCommandList->SetDescriptorHeaps(_countof(heaps), heaps);

    UINT descSize = m_pDevice->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    constexpr UINT kSkinningThreadGroupSize = 128;

    for (UINT m = 0; m < m_Meshes.size(); m++)
    {
        if (m_Meshes[m].VertexCount == 0)
        {
            continue;
        }

        if ((skinBase || settleHistory) && m_Meshes[m].PreviousVertexValid)
        {
            D3D12_RESOURCE_BARRIER copyBarriers[2] = {
                CD3DX12_RESOURCE_BARRIER::Transition(m_Meshes[m].VertexBuffer.Get(),
                                                     D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                                     D3D12_RESOURCE_STATE_COPY_SOURCE),
                CD3DX12_RESOURCE_BARRIER::Transition(m_Meshes[m].PreviousVertexBuffer.Get(),
                                                     D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER,
                                                     D3D12_RESOURCE_STATE_COPY_DEST)};
            pCommandList->ResourceBarrier(_countof(copyBarriers), copyBarriers);
            pCommandList->CopyResource(m_Meshes[m].PreviousVertexBuffer.Get(), m_Meshes[m].VertexBuffer.Get());
            copyBarriers[0] =
                CD3DX12_RESOURCE_BARRIER::Transition(m_Meshes[m].VertexBuffer.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE,
                                                     D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            copyBarriers[1] = CD3DX12_RESOURCE_BARRIER::Transition(m_Meshes[m].PreviousVertexBuffer.Get(),
                                                                   D3D12_RESOURCE_STATE_COPY_DEST,
                                                                   D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);
            pCommandList->ResourceBarrier(_countof(copyBarriers), copyBarriers);
        }
        const UINT descriptorBase = m * m_kSKINNING_DESCRIPTORS_PER_MESH;

        CD3DX12_GPU_DESCRIPTOR_HANDLE srvInputHandle(m_SkinningDescHeap->GetGPUDescriptorHandleForHeapStart(),
                                                     m_Meshes[m].SrvInputVertexIndex, descSize);
        pCommandList->SetComputeRootDescriptorTable(0, srvInputHandle);

        const UINT boneFrameIndex = GraphicsDevice::GetFrameIndex() % RendererState::g_kFRAME_COUNT;
        CD3DX12_GPU_DESCRIPTOR_HANDLE srvBoneHandle(m_SkinningDescHeap->GetGPUDescriptorHandleForHeapStart(),
                                                    descriptorBase + m_kBONE_SRV_OFFSET + boneFrameIndex, descSize);
        pCommandList->SetComputeRootDescriptorTable(1, srvBoneHandle);

        CD3DX12_GPU_DESCRIPTOR_HANDLE uavOutputHandle(m_SkinningDescHeap->GetGPUDescriptorHandleForHeapStart(),
                                                      m_Meshes[m].UavOutputVertexIndex, descSize);
        pCommandList->SetComputeRootDescriptorTable(2, uavOutputHandle);

        if (skinBase)
        {
            UINT threadGroups = (m_Meshes[m].VertexCount + kSkinningThreadGroupSize - 1) / kSkinningThreadGroupSize;
            pCommandList->Dispatch(threadGroups, 1, 1);
            if (m_Meshes[m].BaseVertexWriteVersion != UINT64_MAX)
            {
                ++m_Meshes[m].BaseVertexWriteVersion;
            }
            D3D12_RESOURCE_BARRIER skinningUavBarrier = CD3DX12_RESOURCE_BARRIER::UAV(m_Meshes[m].VertexBuffer.Get());
            pCommandList->ResourceBarrier(1, &skinningUavBarrier);

            if (!m_Meshes[m].PreviousVertexValid)
            {
                D3D12_RESOURCE_BARRIER previousToCopy =
                    CD3DX12_RESOURCE_BARRIER::Transition(m_Meshes[m].PreviousVertexBuffer.Get(),
                                                         D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
                pCommandList->ResourceBarrier(1, &previousToCopy);
                D3D12_RESOURCE_BARRIER toCopy = CD3DX12_RESOURCE_BARRIER::Transition(
                    m_Meshes[m].VertexBuffer.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                    D3D12_RESOURCE_STATE_COPY_SOURCE);
                pCommandList->ResourceBarrier(1, &toCopy);
                pCommandList->CopyResource(m_Meshes[m].PreviousVertexBuffer.Get(), m_Meshes[m].VertexBuffer.Get());
                D3D12_RESOURCE_BARRIER ready[2] = {
                    CD3DX12_RESOURCE_BARRIER::Transition(m_Meshes[m].VertexBuffer.Get(),
                                                         D3D12_RESOURCE_STATE_COPY_SOURCE,
                                                         D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
                    CD3DX12_RESOURCE_BARRIER::Transition(m_Meshes[m].PreviousVertexBuffer.Get(),
                                                         D3D12_RESOURCE_STATE_COPY_DEST,
                                                         D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER)};
                pCommandList->ResourceBarrier(_countof(ready), ready);
                m_Meshes[m].PreviousVertexValid = true;
            }
        }

        for (int mode = 0; (skinModes != 0) && mode < kToonOutlineModeCount; ++mode)
        {
            if ((skinModes & (1u << mode)) == 0 || m_Meshes[m].TeoVertexCounts[mode] == 0 ||
                !m_Meshes[m].TeoInputVertexBuffers[mode] || !m_Meshes[m].TeoVertexBuffers[mode])
            {
                continue;
            }

            CD3DX12_GPU_DESCRIPTOR_HANDLE teoSrvInputHandle(m_SkinningDescHeap->GetGPUDescriptorHandleForHeapStart(),
                                                            m_Meshes[m].SrvTeoInputVertexIndices[mode], descSize);
            pCommandList->SetComputeRootDescriptorTable(0, teoSrvInputHandle);

            CD3DX12_GPU_DESCRIPTOR_HANDLE teoUavOutputHandle(m_SkinningDescHeap->GetGPUDescriptorHandleForHeapStart(),
                                                             m_Meshes[m].UavTeoOutputVertexIndices[mode], descSize);
            pCommandList->SetComputeRootDescriptorTable(2, teoUavOutputHandle);

            UINT teoThreadGroups =
                (m_Meshes[m].TeoVertexCounts[mode] + kSkinningThreadGroupSize - 1) / kSkinningThreadGroupSize;
            pCommandList->Dispatch(teoThreadGroups, 1, 1);
            D3D12_RESOURCE_BARRIER teoUavBarrier =
                CD3DX12_RESOURCE_BARRIER::UAV(m_Meshes[m].TeoVertexBuffers[mode].Get());
            pCommandList->ResourceBarrier(1, &teoUavBarrier);
        }
    }

    if (ID3D12DescriptorHeap* cbvHeap = FrameConstants::GetCbvHeap())
    {
        ID3D12DescriptorHeap* rendererHeaps[] = {cbvHeap};
        pCommandList->SetDescriptorHeaps(_countof(rendererHeaps), rendererHeaps);
    }

    if (skinBase)
    {
        m_DispatchedSkinningVersion = m_SkinningVersion;
        m_LastBaseSkinningFrame = frame;
        m_SkinningHistorySettled = false;
    }
    else if (settleHistory)
    {
        m_SkinningHistorySettled = true;
    }
    for (int mode = 0; mode < kToonOutlineModeCount; ++mode)
    {
        if ((skinModes & (1u << mode)) != 0)
        {
            m_DispatchedOutlineSkinningVersions[mode] = m_SkinningVersion;
        }
    }
}
