#include "pch.h"
#include "fieldmeshgpupipeline.h"
#include "persistentpsocache.h"
#include "shaderdescription.h"
#include "shaderpipelines.h"

#include <filesystem>
#include <new>
#include <utility>

namespace UnifiedField::FieldMeshGpuPipeline
{
    struct Cache::State
    {
        ComPtr<ID3D12Device> device;
        std::array<ComPtr<ID3D12RootSignature>, static_cast<std::size_t>(Family::Count)> roots;
        std::array<ComPtr<ID3D12PipelineState>, static_cast<std::size_t>(Pass::Count)> pipelines;
        InitResult result{};
    };

    namespace
    {
        Status CheckArtifact(const ShaderDescription& spec)
        {
            namespace FS = std::filesystem;
            const FS::path binary(spec.cso);
            std::error_code error;
            if (!FS::is_regular_file(binary, error) || error || FS::file_size(binary, error) == 0 || error)
                return Status::MissingShader;
            const auto built = FS::last_write_time(binary, error);
            if (error)
                return Status::MissingShader;

            // ShaderPipelines' same-basename runtime fallback assumes main for
            // this family. The project deliberately ships entry-qualified CSOs.
            // If a coincident source appears, refuse to let the generic loader
            // route an unverified fallback into these root signatures.
            auto fallback = binary.parent_path().parent_path() / binary.filename();
            fallback.replace_extension(".hlsl");
            if (FS::exists(fallback, error) || error)
                return Status::UnverifiedFallback;

            const auto compatible = [&](const char* path)
            {
                const bool present = FS::exists(path, error);
                if (error)
                    return false;
                // A compiled-only distribution need not ship shader sources.
                if (!present)
                    return true;
                const auto edited = FS::last_write_time(path, error);
                return !error && edited <= built;
            };
            if (!compatible(spec.source) ||
                (spec.family != Family::Classify && !compatible(Detail::ClassifySource)) ||
                (spec.family == Family::Compact && !compatible(Detail::EmitSource)))
                return Status::StaleShader;
            return Status::Ready;
        }

        bool CreateRoot(ID3D12Device* device, const FamilyDescription& family,
                        ComPtr<ID3D12RootSignature>& out)
        {
            std::array<D3D12_DESCRIPTOR_RANGE, MaxViewCount> ranges{};
            std::array<D3D12_ROOT_PARAMETER, MaxViewCount + 1> params{};
            auto& constants = params[ConstantsRootSlot];
            constants.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
            constants.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            constants.Constants = {ConstantsRegister, 0, ConstantsDwords};

            for (std::size_t i = 0; i < family.viewCount; ++i)
            {
                const auto& binding = family.views[i];
                auto& range = ranges[i];
                range.RangeType = binding.kind == ViewKind::StructuredSrv ?
                    D3D12_DESCRIPTOR_RANGE_TYPE_SRV : D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
                range.NumDescriptors = 1;
                range.BaseShaderRegister = binding.shaderRegister;
                range.RegisterSpace = 0;
                range.OffsetInDescriptorsFromTableStart = 0;
                auto& slot = params[binding.rootSlot];
                slot.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
                slot.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                slot.DescriptorTable = {1, &range};
            }

            D3D12_ROOT_SIGNATURE_DESC desc{};
            desc.NumParameters = family.viewCount + 1;
            desc.pParameters = params.data();
            ComPtr<ID3DBlob> serialized, diagnostics;
            return SUCCEEDED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1,
                                                         serialized.GetAddressOf(), diagnostics.GetAddressOf())) &&
                   serialized &&
                   SUCCEEDED(PersistentPsoCache::CreateRootSignature(device, 0, serialized->GetBufferPointer(),
                             serialized->GetBufferSize(), IID_PPV_ARGS(out.ReleaseAndGetAddressOf()))) && out;
        }
    }

    Cache::Cache() noexcept = default;
    Cache::~Cache() = default;

    InitResult Cache::Initialize(ID3D12Device* device) noexcept
    {
        if (!device)
            return {Status::UnsupportedDevice, Pass::Count};
        if (m_State)
            return m_State->device.Get() == device ? m_State->result : InitResult{Status::DeviceMismatch, Pass::Count};

        try
        {
            auto next = std::make_unique<State>();
            next->device = device;
            const auto finish = [&](Status status, Pass failedPass = Pass::Count)
            {
                // Never retain/expose a subset of a failing pipeline.
                if (status != Status::Ready)
                {
                    next->roots = {};
                    next->pipelines = {};
                }
                next->result = {status, failedPass};
                m_State = std::move(next);
                return m_State->result;
            };

            D3D12_FEATURE_DATA_SHADER_MODEL feature{D3D_SHADER_MODEL_6_0};
            if (FAILED(device->GetDeviceRemovedReason()) ||
                FAILED(device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &feature, sizeof(feature))) ||
                feature.HighestShaderModel < D3D_SHADER_MODEL_6_0)
                return finish(Status::UnsupportedDevice);

            std::array<ComPtr<ID3DBlob>, static_cast<std::size_t>(Pass::Count)> blobs;
            for (std::size_t i = 0; i < Detail::Shaders.size(); ++i)
            {
                const auto status = CheckArtifact(Detail::Shaders[i]);
                if (status != Status::Ready)
                    return finish(status, static_cast<Pass>(i));
            }
            for (std::size_t i = 0; i < blobs.size(); ++i)
            {
                ::ShaderDescription input{};
                input.csoPath = Detail::Shaders[i].cso;
                input.ppBlob = blobs[i].GetAddressOf();
                if (!ShaderPipelines::LoadShaderBlob(input, false) || !blobs[i] || !blobs[i]->GetBufferSize())
                    return finish(Status::ShaderLoadFailed, static_cast<Pass>(i));
            }
            for (std::size_t i = 0; i < next->roots.size(); ++i)
                if (!CreateRoot(device, Detail::Families[i], next->roots[i]))
                    return finish(Status::RootSignatureFailed);
            for (std::size_t i = 0; i < blobs.size(); ++i)
            {
                D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
                desc.pRootSignature = next->roots[static_cast<std::size_t>(Detail::Shaders[i].family)].Get();
                desc.CS = {blobs[i]->GetBufferPointer(), blobs[i]->GetBufferSize()};
                if (FAILED(PersistentPsoCache::Compute(device, desc, next->pipelines[i])) || !next->pipelines[i])
                    return finish(Status::PipelineFailed, static_cast<Pass>(i));
            }
            return finish(Status::Ready);
        }
        catch (const std::bad_alloc&)
        {
            return {Status::AllocationFailed, Pass::Count};
        }
        catch (...)
        {
            return {Status::ShaderLoadFailed, Pass::Count};
        }
    }

    NativePass Cache::Get(ID3D12Device* device, Pass pass) const noexcept
    {
        const auto* spec = Describe(pass);
        if (!m_State || !spec || m_State->result.status != Status::Ready || m_State->device.Get() != device)
            return {};
        return {m_State->roots[static_cast<std::size_t>(spec->family)].Get(),
                m_State->pipelines[static_cast<std::size_t>(pass)].Get()};
    }

    void Cache::Reset() noexcept
    {
        m_State.reset();
    }
}
