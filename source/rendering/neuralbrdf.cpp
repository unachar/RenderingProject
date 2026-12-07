#include "pch.h"
#include "neuralbrdf.h"
#include "frameconstants.h"
#include "graphicsdevice.h"
#include "graphicslog.h"
#include "imguimanager.h"
#include "materialasset.h"
#include "rendercapture.h"
#include "../../shader/slang/NeuralModelLayout.h"
#include <bit>
#include <cmath>
#include <d3d12sdklayers.h>
#include <filesystem>
#include <json/json.h>
#include "persistentpsocache.h"

namespace
{
    constexpr unsigned calibration = 0;
    constexpr unsigned split = 2;
    constexpr unsigned timestampsPerFrame = 4;
    constexpr unsigned maxTrainingStep = 1000000;
    constexpr UINT64 modelBytes = NEURAL_STATE_WORDS * sizeof(uint32_t);
    constexpr UINT64 timestampBytes = timestampsPerFrame * sizeof(uint64_t);
    constexpr UINT64 timestampOffset = (modelBytes + 7) & ~UINT64{7};
    constexpr UINT64 readbackStride = timestampOffset + timestampBytes;
    constexpr size_t frameSlots = RendererState::g_kFRAME_COUNT;
    constexpr const char* modelSchema = "renderingproject.neural-brdf.ggx-logsumexp";

    using ModelState = std::array<uint32_t, NEURAL_STATE_WORDS>;

    struct Settings
    {
        uint32_t Width;
        uint32_t Height;
        uint32_t Display;
        uint32_t Reserved;
        float LearningRate;
        float Roughness;
        float Metallic;
        float LightIntensity;
        std::array<float, 4> BaseColor;
        float Yaw;
        float Pitch;
        float Zoom;
        float SpecularF0;
    };

    static_assert(sizeof(Settings) == 64);

    struct FrameSample
    {
        UINT64 Fence = 0;
        uint64_t ModelRevision = 0;
        bool Trained = false;
        bool Inferred = false;
    };

    struct Runtime
    {
        ComPtr<ID3D12RootSignature> Root;
        ComPtr<ID3D12PipelineState> Train;
        ComPtr<ID3D12PipelineState> Preview;
        ComPtr<ID3D12PipelineState> PreviewHalf;
        ComPtr<ID3D12PipelineState> PackLinAlgWeights;
        ComPtr<ID3D12PipelineState> PreviewLinAlg;
        ComPtr<ID3D12Resource> Weights;
        ComPtr<ID3D12Resource> Matrices;
        ComPtr<ID3D12Resource> Upload;
        ComPtr<ID3D12Resource> Readback;
        ComPtr<ID3D12QueryHeap> Timestamps;
        std::array<FrameSample, frameSlots> Samples{};
        ModelState PendingModel{};
        ModelState LatestModel{};
        uint64_t ModelRevision = 0;
        UINT64 LatestSampleFence = 0;
        UINT64 Frequency = 0;
        UINT64 AllocationBytes = 0;
        float TrainMs = 0;
        float InferenceMs = 0;
        float LearningRate = 0.006f;
        float TrainingBudgetMs = 0.5f;
        int StepsPerFrame = 16;
        int StepLimit = 1200;
        int Display = split;
        int ShaderModel = 0;
        uint32_t LinearAlgebraTier = 0;
        bool Native16Bit = false;
        bool UseHalf = false;
        bool MatricesDirty = true;
        bool Attempted = false;
        bool Ready = false;
        bool UploadPending = false;
        bool Training = false;
        bool ShowPreview = false;
        unsigned RecordedSteps = 0;
        std::array<float, 128> LossHistory{};
        int LossCount = 0;
        int LossOffset = 0;
        std::string Error;
        std::string Status;
    };

    Runtime runtime;

    float Decode(uint32_t value)
    {
        return std::bit_cast<float>(value);
    }

    bool Fail(const char* operation, HRESULT result)
    {
        char error[192];
        sprintf_s(error, "%s failed (0x%08X)", operation, static_cast<unsigned>(result));
        runtime.Error = error;
        WriteGraphicsLog("Neural BRDF: %s\n", error);
        return false;
    }

    bool CreateBuffer(ID3D12Device* device, D3D12_HEAP_TYPE type, UINT64 bytes, const wchar_t* name,
                      ComPtr<ID3D12Resource>& output)
    {
        const auto heap = CD3DX12_HEAP_PROPERTIES(type);
        const auto flags = type == D3D12_HEAP_TYPE_DEFAULT ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS
                                                          : D3D12_RESOURCE_FLAG_NONE;
        const auto desc = CD3DX12_RESOURCE_DESC::Buffer(bytes, flags);
        D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
        if (type == D3D12_HEAP_TYPE_UPLOAD)
            state = D3D12_RESOURCE_STATE_GENERIC_READ;
        if (type == D3D12_HEAP_TYPE_READBACK)
            state = D3D12_RESOURCE_STATE_COPY_DEST;
        const HRESULT result = device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                                                state, nullptr, IID_PPV_ARGS(&output));
        if (FAILED(result))
            return Fail("Create neural buffer", result);
        output->SetName(name);
        if (type == D3D12_HEAP_TYPE_DEFAULT)
            runtime.AllocationBytes += device->GetResourceAllocationInfo(0, 1, &desc).SizeInBytes;
        return true;
    }

    bool CreatePipeline(ID3D12Device* device, const wchar_t* path, const char* name,
                        ComPtr<ID3D12PipelineState>& output)
    {
        ComPtr<ID3DBlob> shader;
        const HRESULT loaded = D3DReadFileToBlob(path, &shader);
        if (FAILED(loaded))
            return Fail(name, loaded);
        D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
        desc.pRootSignature = runtime.Root.Get();
        desc.CS = {shader->GetBufferPointer(), shader->GetBufferSize()};
        const HRESULT result = PersistentPsoCache::Compute(device, desc, output);
        return SUCCEEDED(result) || Fail(name, result);
    }

    void QueryCapabilities(ID3D12Device* device)
    {
        // Some runtimes reject enum values newer than the highest shader model they know.
        for (int requested = D3D_SHADER_MODEL_6_10; requested >= D3D_SHADER_MODEL_6_0; --requested)
        {
            D3D12_FEATURE_DATA_SHADER_MODEL shaderModel{static_cast<D3D_SHADER_MODEL>(requested)};
            if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &shaderModel, sizeof(shaderModel))))
            {
                runtime.ShaderModel = shaderModel.HighestShaderModel;
                break;
            }
        }
        const auto& capabilities = GraphicsDevice::GetFeatureCapabilities();
        runtime.Native16Bit = capabilities.Native16BitShaderOps;
        runtime.LinearAlgebraTier = capabilities.LinearAlgebraTier;
    }

    bool Initialize()
    {
        if (runtime.Attempted)
            return runtime.Ready;
        auto* device = GraphicsDevice::GetDevice();
        if (!device)
            return false;
        runtime.Attempted = true;
        QueryCapabilities(device);
        if (runtime.ShaderModel < 0x60)
            return Fail("Shader Model 6.0 check", E_NOTIMPL);

        CD3DX12_DESCRIPTOR_RANGE range(D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 1);
        CD3DX12_ROOT_PARAMETER roots[5];
        roots[0].InitAsConstants(sizeof(Settings) / sizeof(uint32_t), 0);
        roots[1].InitAsUnorderedAccessView(0);
        roots[2].InitAsDescriptorTable(1, &range);
        roots[3].InitAsUnorderedAccessView(2);
        roots[4].InitAsShaderResourceView(0);
        const CD3DX12_ROOT_SIGNATURE_DESC rootDesc(_countof(roots), roots);
        ComPtr<ID3DBlob> serialized;
        ComPtr<ID3DBlob> errors;
        HRESULT result = D3D12SerializeRootSignature(&rootDesc, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &errors);
        if (FAILED(result))
            return Fail("Serialize neural root signature", result);
        result = PersistentPsoCache::CreateRootSignature(device, 0, serialized->GetBufferPointer(), serialized->GetBufferSize(),
                                             IID_PPV_ARGS(&runtime.Root));
        if (FAILED(result))
            return Fail("Create neural root signature", result);

        if (!CreatePipeline(device, L"shader/slang/build/NeuralBrdfTrain.cso", "Create training PSO", runtime.Train) ||
            !CreatePipeline(device, L"shader/slang/build/NeuralBrdfPreview.cso", "Create preview PSO", runtime.Preview) ||
            !CreateBuffer(device, D3D12_HEAP_TYPE_DEFAULT, modelBytes, L"Neural BRDF model", runtime.Weights) ||
            !CreateBuffer(device, D3D12_HEAP_TYPE_UPLOAD, modelBytes * frameSlots, L"Neural BRDF upload", runtime.Upload) ||
            !CreateBuffer(device, D3D12_HEAP_TYPE_READBACK, readbackStride * frameSlots, L"Neural BRDF telemetry",
                          runtime.Readback))
        {
            return false;
        }

        D3D12_QUERY_HEAP_DESC queries{};
        queries.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
        queries.Count = static_cast<UINT>(frameSlots * timestampsPerFrame);
        result = device->CreateQueryHeap(&queries, IID_PPV_ARGS(&runtime.Timestamps));
        if (FAILED(result))
            return Fail("Create neural timestamp heap", result);
        result = GraphicsDevice::GetCommandQueue()->GetTimestampFrequency(&runtime.Frequency);
        if (FAILED(result) || runtime.Frequency == 0)
            return Fail("Query neural timestamp frequency", FAILED(result) ? result : E_FAIL);

        if (runtime.Native16Bit && !CreatePipeline(device, L"shader/slang/build/NeuralBrdfPreviewHalf.cso",
                                                    "Create native FP16 preview PSO", runtime.PreviewHalf))
        {
            runtime.Status = runtime.Error;
            runtime.Error.clear();
        }

        // PSO creation also validates the FP16 matrix shape and layout against the driver.
        if (runtime.ShaderModel >= D3D_SHADER_MODEL_6_10 &&
            runtime.LinearAlgebraTier >= D3D12_LINEAR_ALGEBRA_TIER_1_0)
        {
            const bool linAlgReady =
                CreatePipeline(device, L"shader/slang/build/NeuralBrdfPackLinAlgWeights.cso",
                               "Create LinAlg weight packing PSO", runtime.PackLinAlgWeights) &&
                CreatePipeline(device, L"shader/slang/build/NeuralBrdfPreviewLinAlg.cso",
                               "Create LinAlg preview PSO", runtime.PreviewLinAlg) &&
                CreateBuffer(device, D3D12_HEAP_TYPE_DEFAULT, NEURAL_LINALG_BUFFER_BYTES,
                             L"Neural BRDF LinAlg matrices", runtime.Matrices);
            if (!linAlgReady)
            {
                runtime.PackLinAlgWeights.Reset();
                runtime.PreviewLinAlg.Reset();
                runtime.Status = runtime.Error;
                runtime.Error.clear();
            }
        }
        WriteGraphicsLog("Neural BRDF: LinAlg inference PSO ready=%d\n", runtime.PreviewLinAlg != nullptr);

        runtime.UploadPending = true;
        runtime.Ready = true;
        return true;
    }

    std::filesystem::path ModelPath()
    {
        return "Save/Neural/ggx.nmodel";
    }

    void QueueModel(const ModelState& state)
    {
        ++runtime.ModelRevision;
        runtime.PendingModel = state;
        runtime.LatestModel = state;
        runtime.RecordedSteps = state[NEURAL_STEP_INDEX];
        runtime.LossOffset = 0;
        runtime.LossCount = 0;
        runtime.TrainMs = 0;
        runtime.InferenceMs = 0;
        runtime.LatestSampleFence = 0;
        runtime.UploadPending = true;
        runtime.MatricesDirty = true;
        runtime.Error.clear();
    }

    void StartTraining()
    {
        ModelState initial{};
        uint32_t random = 0x985ace23u;
        for (unsigned index = 0; index < NEURAL_PARAMETER_COUNT - 1; ++index)
        {
            random = random * 1664525u + 1013904223u;
            const float value = static_cast<float>(random >> 8) * (1.0f / 16777216.0f) - 0.5f;
            initial[index] = std::bit_cast<uint32_t>(value);
        }
        QueueModel(initial);
        runtime.Status.clear();
        runtime.Training = true;
    }

    bool ValidState(const ModelState& state)
    {
        if (state[NEURAL_INVALID_INDEX] || state[NEURAL_STEP_INDEX] == 0 || state[NEURAL_STEP_INDEX] > maxTrainingStep)
            return false;
        for (unsigned index = 0; index < NEURAL_STEP_INDEX; ++index)
        {
            const float value = Decode(state[index]);
            const bool secondMoment = index >= 2 * NEURAL_PARAMETER_COUNT;
            if (!std::isfinite(value) || std::abs(value) > 16.0f || (secondMoment && value < 0.0f))
                return false;
        }
        const float train = Decode(state[NEURAL_TRAIN_LOSS_INDEX]);
        const float heldOut = Decode(state[NEURAL_VALIDATION_LOSS_INDEX]);
        return std::isfinite(train) && train >= 0.0f && std::isfinite(heldOut) && heldOut >= 0.0f;
    }

    void SaveModel()
    {
        const auto path = ModelPath();
        std::error_code directoryError;
        std::filesystem::create_directories(path.parent_path(), directoryError);
        if (directoryError)
        {
            runtime.Error = directoryError.message();
            return;
        }
        Json::Value asset;
        asset["version"] = 1;
        asset["schema"] = modelSchema;
        asset["precision"] = "fp32";
        asset["layers"].append(1);
        asset["layers"].append(NEURAL_HIDDEN_WIDTH);
        asset["layers"].append(1);
        asset["activation"] = "leaky_relu_0.05";
        asset["input"] = "abs(log2(termA/termB))/12";
        asset["output"] = "log2(1+exp2(-12*input))";
        asset["optimizer"] = "Adam";
        asset["trainingDataVersion"] = 1;
        asset["minimumShaderModel"] = "6.0";
        asset["learningRate"] = runtime.LearningRate;
        const unsigned step = runtime.LatestModel[NEURAL_STEP_INDEX];
        asset["step"] = step;
        for (const uint32_t bits : runtime.LatestModel)
            asset["state"].append(bits);
        Json::StreamWriterBuilder writer;
        if (WriteAssetFile(path, Json::writeString(writer, asset), runtime.Error))
        {
            runtime.Status = "Saved Save/Neural/ggx.nmodel";
            WriteGraphicsLog("Neural BRDF: saved model step=%u\n", step);
        }
    }

    void LoadModel()
    {
        const auto path = ModelPath();
        std::error_code fileError;
        if (std::filesystem::file_size(path, fileError) > 32768 || fileError)
        {
            runtime.Error = "Cannot read Save/Neural/ggx.nmodel";
            return;
        }
        std::ifstream stream(path, std::ios::binary);
        Json::CharReaderBuilder reader;
        reader["rejectDupKeys"] = true;
        reader["failIfExtra"] = true;
        Json::Value asset;
        std::string errors;
        if (!Json::parseFromStream(reader, stream, &asset, &errors) || !asset.isObject() ||
            asset["version"] != Json::Value(1) || asset["schema"] != Json::Value(modelSchema) ||
            asset["precision"] != Json::Value("fp32") || !asset["state"].isArray() ||
            asset["state"].size() != NEURAL_STATE_WORDS || !asset["learningRate"].isNumeric())
        {
            runtime.Error = "Unsupported GGX neural model format";
            return;
        }
        ModelState state{};
        for (Json::ArrayIndex index = 0; index < state.size(); ++index)
        {
            if (!asset["state"][index].isUInt())
            {
                runtime.Error = "Invalid GGX neural model weights";
                return;
            }
            state[index] = asset["state"][index].asUInt();
        }
        const float learningRate = asset["learningRate"].asFloat();
        if (!ValidState(state) || !std::isfinite(learningRate) || learningRate < 0.0001f || learningRate > 0.05f)
        {
            runtime.Error = "Invalid GGX neural model checkpoint";
            return;
        }
        QueueModel(state);
        runtime.LearningRate = learningRate;
        runtime.Training = false;
        runtime.Status = "Loaded Save/Neural/ggx.nmodel";
        WriteGraphicsLog("Neural BRDF: loaded model step=%u\n", state[NEURAL_STEP_INDEX]);
    }

    void CollectTelemetry()
    {
        const UINT64 completed = GraphicsDevice::GetCompletedFence();
        for (size_t index = 0; index < frameSlots; ++index)
        {
            auto& sample = runtime.Samples[index];
            if (sample.Fence == 0 || sample.Fence > completed)
                continue;
            if (sample.Fence > runtime.LatestSampleFence && sample.ModelRevision == runtime.ModelRevision)
            {
                const UINT64 offset = index * readbackStride;
                const D3D12_RANGE range{static_cast<SIZE_T>(offset), static_cast<SIZE_T>(offset + readbackStride)};
                void* memory = nullptr;
                const HRESULT result = runtime.Readback->Map(0, &range, &memory);
                if (FAILED(result))
                {
                    Fail("Read neural telemetry", result);
                    sample = {};
                    continue;
                }
                const auto* mapped = static_cast<const uint8_t*>(memory);
                memcpy(runtime.LatestModel.data(), mapped + offset, modelBytes);
                uint64_t ticks[timestampsPerFrame]{};
                memcpy(ticks, mapped + offset + timestampOffset, timestampBytes);
                constexpr D3D12_RANGE noWrites{0, 0};
                runtime.Readback->Unmap(0, &noWrites);

                const double millisecondsPerTick = 1000.0 / static_cast<double>(runtime.Frequency);
                if (sample.Trained)
                    runtime.TrainMs = static_cast<float>((ticks[1] - ticks[0]) * millisecondsPerTick);
                if (sample.Inferred)
                    runtime.InferenceMs = static_cast<float>((ticks[3] - ticks[2]) * millisecondsPerTick);
                runtime.LatestSampleFence = sample.Fence;

                if (runtime.LatestModel[NEURAL_INVALID_INDEX])
                {
                    runtime.Training = false;
                    runtime.Error = "Non-finite BRDF training data. Preview reverted to GGX.";
                }
                else if (sample.Trained)
                {
                    const float heldOut = Decode(runtime.LatestModel[NEURAL_VALIDATION_LOSS_INDEX]);
                    runtime.LossHistory[runtime.LossOffset] = heldOut;
                    runtime.LossOffset = (runtime.LossOffset + 1) % static_cast<int>(runtime.LossHistory.size());
                    runtime.LossCount = min(runtime.LossCount + 1, static_cast<int>(runtime.LossHistory.size()));
                    const unsigned step = runtime.LatestModel[NEURAL_STEP_INDEX];
                    if (runtime.LossCount == 1 || step >= static_cast<unsigned>(runtime.StepLimit))
                    {
                        WriteGraphicsLog("Neural BRDF: step=%u train_mse=%.8f held_out_mse=%.8f training_ms=%.3f "
                                         "preview_ms=%.3f dedicated_bytes=%llu\n", step,
                                         Decode(runtime.LatestModel[NEURAL_TRAIN_LOSS_INDEX]), heldOut,
                                         runtime.TrainMs, runtime.InferenceMs, runtime.AllocationBytes);
                    }
                }
            }
            sample = {};
        }
    }

    bool UploadModel(ID3D12GraphicsCommandList* commands, UINT64 frameIndex)
    {
        const UINT64 offset = frameIndex * modelBytes;
        const D3D12_RANGE noReads{0, 0};
        uint8_t* mapped = nullptr;
        const HRESULT result = runtime.Upload->Map(0, &noReads, reinterpret_cast<void**>(&mapped));
        if (FAILED(result))
            return Fail("Map neural model upload", result);
        memcpy(mapped + offset, runtime.PendingModel.data(), modelBytes);
        const D3D12_RANGE written{static_cast<SIZE_T>(offset), static_cast<SIZE_T>(offset + modelBytes)};
        runtime.Upload->Unmap(0, &written);
        const auto barrier = CD3DX12_RESOURCE_BARRIER::Transition(runtime.Weights.Get(), D3D12_RESOURCE_STATE_COMMON,
                                                                  D3D12_RESOURCE_STATE_COPY_DEST);
        commands->ResourceBarrier(1, &barrier);
        commands->CopyBufferRegion(runtime.Weights.Get(), 0, runtime.Upload.Get(), offset, modelBytes);
        runtime.UploadPending = false;
        return true;
    }
}

bool& NeuralBrdf::LinAlgEnabled()
{
    static bool enabled = true;
    return enabled;
}

bool NeuralBrdf::DrawControls()
{
    const bool open = ImGui::TreeNode("Neural BRDF / GGX");
    runtime.ShowPreview = false;
    if (!open)
        return false;
    if (!Initialize())
    {
        ImGui::TextWrapped("%s", runtime.Error.c_str());
        ImGui::TreePop();
        return false;
    }

    CollectTelemetry();
    runtime.ShowPreview = true;
    const char* modes[] = {"Reference GGX", "Neural", "Reference / Neural", "Error heatmap"};
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.72f);
    ImGui::Combo("Preview", &runtime.Display, modes, _countof(modes));
    if (runtime.PreviewLinAlg && ImGui::Checkbox("LinAlg FP16 inference", &LinAlgEnabled()))
        runtime.InferenceMs = 0.0f;
    if (!(runtime.PreviewLinAlg && LinAlgEnabled()) && runtime.PreviewHalf &&
        ImGui::Checkbox("FP16 inference", &runtime.UseHalf))
        runtime.InferenceMs = 0.0f;
    if (ImGui::Button("Start new"))
        StartTraining();
    ImGui::SameLine();
    const bool canResume = runtime.RecordedSteps > 0 && runtime.RecordedSteps < static_cast<unsigned>(runtime.StepLimit)
                           && !runtime.LatestModel[NEURAL_INVALID_INDEX];
    ImGui::BeginDisabled(!runtime.Training && !canResume);
    if (ImGui::Button(runtime.Training ? "Pause" : "Resume"))
        runtime.Training = !runtime.Training;
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!runtime.Training);
    if (ImGui::Button("Stop"))
        runtime.Training = false;
    ImGui::EndDisabled();

    ImGui::BeginDisabled(!ValidState(runtime.LatestModel));
    if (ImGui::Button("Save checkpoint"))
        SaveModel();
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Load checkpoint"))
        LoadModel();

    ImGui::Text("Step %u | Held-out MSE %.6f", runtime.LatestModel[NEURAL_STEP_INDEX],
                Decode(runtime.LatestModel[NEURAL_VALIDATION_LOSS_INDEX]));
    if (!ValidState(runtime.LatestModel))
        ImGui::TextWrapped("Reference GGX is used until a trained model is available.");
    ImGui::Text("Train %.3f ms | Preview %.3f ms", runtime.TrainMs, runtime.InferenceMs);
    if (runtime.LossCount > 1)
    {
        const int offset = runtime.LossCount == static_cast<int>(runtime.LossHistory.size()) ? runtime.LossOffset : 0;
        ImGui::PlotLines("##HeldOutLoss", runtime.LossHistory.data(), runtime.LossCount, offset, "Held-out MSE",
                         0, FLT_MAX, ImVec2(0, 42));
    }
    if (ImGui::TreeNode("Training settings"))
    {
        ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x * 0.49f);
        ImGui::SliderFloat("Learning rate", &runtime.LearningRate, 0.0001f, 0.05f, "%.4f", ImGuiSliderFlags_Logarithmic);
        ImGui::SliderInt("Step limit", &runtime.StepLimit, 100, 10000);
        ImGui::SliderInt("Steps per frame", &runtime.StepsPerFrame, 1, 32);
        ImGui::SliderFloat("GPU budget (ms)", &runtime.TrainingBudgetMs, 0.1f, 2.0f, "%.2f");
        ImGui::PopItemWidth();
        ImGui::TreePop();
    }
    if (ImGui::TreeNode("GPU details"))
    {
        ImGui::Text("GPU model allocation %llu KiB", runtime.AllocationBytes / 1024);
        ImGui::Text("SM %d.%d | native FP16 %s", runtime.ShaderModel >> 4, runtime.ShaderModel & 15,
                    runtime.Native16Bit ? "yes" : "no");
        ImGui::Text("LinAlg tier 0x%02x | inference %s", runtime.LinearAlgebraTier,
                    runtime.PreviewLinAlg ? "available" : "unavailable");

        ComPtr<ID3D12InfoQueue> info;
        if (SUCCEEDED(GraphicsDevice::GetDevice()->QueryInterface(IID_PPV_ARGS(&info))) &&
            ImGui::Button("Report DirectX 12 errors"))
        {
            const auto errors = RenderCapture::ReportGraphicsErrors();
            runtime.Status = "DirectX 12 errors: " + std::to_string(errors) + " (Data/Logs/init_log.txt)";
        }
        ImGui::TreePop();
    }
    if (!runtime.Error.empty())
        ImGui::TextWrapped("%s", runtime.Error.c_str());
    else if (!runtime.Status.empty())
        ImGui::TextWrapped("%s", runtime.Status.c_str());
    ImGui::TreePop();
    return true;
}

bool NeuralBrdf::Render(ID3D12Resource* target, unsigned uavIndex, const MaterialAssetData& material,
                        float yaw, float pitch, float distance, float intensity)
{
    if (!runtime.ShowPreview || !runtime.Ready || !target)
        return false;
    CollectTelemetry();
    const auto frameIndex = GraphicsDevice::GetFrameIndex();
    auto& sample = runtime.Samples[frameIndex];
    if (sample.Fence != 0)
        return false;

    auto* commands = GraphicsDevice::GetCommandList();
    auto* weights = runtime.Weights.Get();
    const auto initialState = runtime.UploadPending ? D3D12_RESOURCE_STATE_COPY_DEST : D3D12_RESOURCE_STATE_COMMON;
    if (runtime.UploadPending && !UploadModel(commands, frameIndex))
        return false;
    auto barrier = CD3DX12_RESOURCE_BARRIER::Transition(weights, initialState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    commands->ResourceBarrier(1, &barrier);
    const auto desc = target->GetDesc();
    const Settings settings{static_cast<uint32_t>(desc.Width), desc.Height, static_cast<uint32_t>(runtime.Display), 0,
                            runtime.LearningRate, material.Roughness, material.Metallic, intensity,
                            material.BaseColor, yaw, pitch, distance / 3.0f, 0.04f};
    commands->SetComputeRootSignature(runtime.Root.Get());
    commands->SetComputeRoot32BitConstants(0, sizeof(settings) / sizeof(uint32_t), &settings, 0);
    commands->SetComputeRootUnorderedAccessView(1, weights->GetGPUVirtualAddress());
    const UINT query = frameIndex * timestampsPerFrame;
    unsigned steps = 0;
    if (runtime.Training)
    {
        const unsigned limit = static_cast<unsigned>(runtime.StepLimit);
        if (runtime.RecordedSteps < limit)
        {
            steps = min(static_cast<unsigned>(runtime.StepsPerFrame), limit - runtime.RecordedSteps);
            if (runtime.TrainMs > runtime.TrainingBudgetMs)
            {
                steps = max(1u, static_cast<unsigned>(steps * runtime.TrainingBudgetMs / runtime.TrainMs));
            }
        }
        runtime.RecordedSteps += steps;
        runtime.Training = runtime.RecordedSteps < limit;
    }
    if (steps > 0)
    {
        RenderProfiler::ScopedEvent profile("Neural BRDF training", commands);
        commands->SetPipelineState(runtime.Train.Get());
        commands->EndQuery(runtime.Timestamps.Get(), D3D12_QUERY_TYPE_TIMESTAMP, query);
        const auto uav = CD3DX12_RESOURCE_BARRIER::UAV(weights);
        for (unsigned step = 0; step < steps; ++step)
        {
            commands->Dispatch(1, 1, 1);
            commands->ResourceBarrier(1, &uav);
        }
        commands->EndQuery(runtime.Timestamps.Get(), D3D12_QUERY_TYPE_TIMESTAMP, query + 1);
        runtime.MatricesDirty = true;
    }

    {
        RenderProfiler::ScopedEvent profile("Neural BRDF preview", commands);
        barrier = CD3DX12_RESOURCE_BARRIER::Transition(target, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                                       D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        commands->ResourceBarrier(1, &barrier);
        auto* heap = FrameConstants::GetCbvHeap();
        commands->SetDescriptorHeaps(1, &heap);
        commands->SetComputeRootDescriptorTable(2, CD3DX12_GPU_DESCRIPTOR_HANDLE(
            heap->GetGPUDescriptorHandleForHeapStart(), uavIndex, FrameConstants::GetCbvIncrementSize()));
        auto* pipeline = runtime.UseHalf ? runtime.PreviewHalf.Get() : runtime.Preview.Get();
        const bool useLinAlg = runtime.PreviewLinAlg && LinAlgEnabled();
        commands->EndQuery(runtime.Timestamps.Get(), D3D12_QUERY_TYPE_TIMESTAMP, query + 2);
        if (useLinAlg)
        {
            auto* matrices = runtime.Matrices.Get();
            auto matrixState = D3D12_RESOURCE_STATE_COMMON;
            if (runtime.MatricesDirty)
            {
                matrixState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                barrier = CD3DX12_RESOURCE_BARRIER::Transition(matrices, D3D12_RESOURCE_STATE_COMMON, matrixState);
                commands->ResourceBarrier(1, &barrier);
                commands->SetComputeRootUnorderedAccessView(3, matrices->GetGPUVirtualAddress());
                commands->SetPipelineState(runtime.PackLinAlgWeights.Get());
                commands->Dispatch(1, 1, 1);
                runtime.MatricesDirty = false;
            }
            barrier = CD3DX12_RESOURCE_BARRIER::Transition(matrices, matrixState,
                                                            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            commands->ResourceBarrier(1, &barrier);
            commands->SetComputeRootShaderResourceView(4, matrices->GetGPUVirtualAddress());
            pipeline = runtime.PreviewLinAlg.Get();
        }
        commands->SetPipelineState(pipeline);
        commands->Dispatch((settings.Width + 7) / 8, (settings.Height + 7) / 8, 1);
        commands->EndQuery(runtime.Timestamps.Get(), D3D12_QUERY_TYPE_TIMESTAMP, query + 3);
        if (useLinAlg)
        {
            barrier = CD3DX12_RESOURCE_BARRIER::Transition(runtime.Matrices.Get(),
                                                           D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                                           D3D12_RESOURCE_STATE_COMMON);
            commands->ResourceBarrier(1, &barrier);
        }
        barrier = CD3DX12_RESOURCE_BARRIER::Transition(target, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                                       D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        commands->ResourceBarrier(1, &barrier);
    }

    barrier = CD3DX12_RESOURCE_BARRIER::Transition(weights, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                                   D3D12_RESOURCE_STATE_COPY_SOURCE);
    commands->ResourceBarrier(1, &barrier);
    const UINT64 offset = frameIndex * readbackStride;
    commands->CopyBufferRegion(runtime.Readback.Get(), offset, weights, 0, modelBytes);
    barrier = CD3DX12_RESOURCE_BARRIER::Transition(weights, D3D12_RESOURCE_STATE_COPY_SOURCE,
                                                   D3D12_RESOURCE_STATE_COMMON);
    commands->ResourceBarrier(1, &barrier);
    if (steps > 0)
        commands->ResolveQueryData(runtime.Timestamps.Get(), D3D12_QUERY_TYPE_TIMESTAMP, query, 2,
                                   runtime.Readback.Get(), offset + timestampOffset);
    commands->ResolveQueryData(runtime.Timestamps.Get(), D3D12_QUERY_TYPE_TIMESTAMP, query + 2, 2,
                               runtime.Readback.Get(), offset + timestampOffset + 2 * sizeof(uint64_t));
    sample = {GraphicsDevice::GetPendingSubmissionFence(), runtime.ModelRevision, steps > 0,
              runtime.Display != calibration && runtime.RecordedSteps > 0};
    return true;
}

void NeuralBrdf::Shutdown()
{
    runtime = {};
}
