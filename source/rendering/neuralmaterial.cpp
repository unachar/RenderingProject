#include "pch.h"
#include "neuralmaterial.h"
#include "graphicsdevice.h"
#include "materialgraphevaluator.h"
#include "materialgraphpreview.h"
#include "materialgraphshader.h"
#include "materialmanager.h"
#include "imgui.h"
#include "../../shader/hlsl/NeuralMaterialFeatures.hlsli"
#include <bit>
#include <cmath>
#include <future>
#include <utility>
#include "persistentpsocache.h"

namespace
{
    using Texel = std::array<float, 4>;
    constexpr unsigned resolution = 64;
    constexpr size_t sampleCount = resolution * resolution;
    constexpr size_t coefficientCount = NM_FEATURES * NM_PLANES;
    constexpr size_t stateBytes = (coefficientCount + NM_PLANES) * sizeof(Texel);
    constexpr float qualityLimit = 0.035f;

    struct Model
    {
        std::array<Texel, coefficientCount> Weights{};
        uint64_t Fingerprint = 0;
        float Error = 0;
        bool Enabled = false;
    };

    struct Studio
    {
        AssetHandle Material = 0;
        Model Candidate;
        std::future<std::vector<Texel>> ReferenceTask;
        std::vector<Texel> Reference;
        ComPtr<ID3D12RootSignature> Root;
        ComPtr<ID3D12PipelineState> Pipeline;
        ComPtr<ID3D12Resource> Samples;
        ComPtr<ID3D12Resource> State;
        ComPtr<ID3D12Resource> Readback;
        ComPtr<ID3D12QueryHeap> Timestamps;
        UINT64 Fence = 0;
        UINT64 Frequency = 0;
        UINT64 Allocation = 0;
        uint32_t Step = 0;
        int StepLimit = 480;
        int StepsPerFrame = 4;
        float LearningRate = 0.12f;
        float Loss = 0;
        float TrainingMs = 0;
        float BudgetMs = 0.5f;
        int LastBatch = 0;
        bool Running = false;
        bool Validated = false;
        bool Loaded = false;
        bool Visible = false;
        int PreviewMode = 0;
        std::array<float, 96> History{};
        int HistoryCount = 0;
        int HistoryOffset = 0;
        std::string Message;
    };

    Studio studio;

    uint64_t Hash(std::string_view bytes)
    {
        uint64_t value = 14695981039346656037ull;
        for (const unsigned char byte : bytes)
        {
            value ^= byte;
            value *= 1099511628211ull;
        }
        return value;
    }

    uint64_t Fingerprint(const MaterialGraph& graph)
    {
        return MaterialGraphPreview::ContentSignature(graph);
    }

    std::filesystem::path ModelPath(std::filesystem::path material)
    {
        material += ".nmaterial";
        return material;
    }

    template<typename T>
    void Store(std::string& destination, const T& value)
    {
        destination.append(reinterpret_cast<const char*>(&value), sizeof(value));
    }

    std::string Encode(const Model& model)
    {
        std::string bytes = "RNMAT001";
        Store(bytes, model.Fingerprint);
        Store(bytes, model.Error);
        const uint32_t enabled = model.Enabled ? 1 : 0;
        Store(bytes, enabled);
        Store(bytes, model.Weights);
        return bytes;
    }

    bool Read(const std::filesystem::path& material, Model& model)
    {
        if (material.empty())
            return false;
        std::ifstream file(ModelPath(material), std::ios::binary);
        std::array<char, 8> magic{};
        uint32_t enabled = 0;
        if (!file.read(magic.data(), magic.size()) || std::string_view(magic.data(), magic.size()) != "RNMAT001" ||
            !file.read(reinterpret_cast<char*>(&model.Fingerprint), sizeof(model.Fingerprint)) ||
            !file.read(reinterpret_cast<char*>(&model.Error), sizeof(model.Error)) ||
            !file.read(reinterpret_cast<char*>(&enabled), sizeof(enabled)) ||
            !file.read(reinterpret_cast<char*>(model.Weights.data()), sizeof(model.Weights)) ||
            file.peek() != std::char_traits<char>::eof() || enabled > 1 ||
            !std::isfinite(model.Error) || model.Error < 0 || model.Error > qualityLimit)
            return false;
        for (const auto& texel : model.Weights)
        {
            for (const float value : texel)
                if (!std::isfinite(value) || std::abs(value) > 65504.0f)
                    return false;
        }
        model.Enabled = enabled != 0;
        return true;
    }

    bool HasProceduralDisplacement(const MaterialGraph& graph)
    {
        const size_t displacementPin = static_cast<size_t>(MaterialOutputPin::Displacement);
        for (const auto& node : graph.Nodes)
        {
            if (node.Kind == MaterialNodeKind::Output && displacementPin < node.InputPins.size())
            {
                const MaterialGraphLink* link = graph.InputLink(node.InputPins[displacementPin]);
                const MaterialGraphNode* expression = nullptr;
                if (link != nullptr)
                {
                    expression = graph.FindPinNode(link->SourcePin);
                }
                return expression != nullptr && expression->Kind != MaterialNodeKind::DisplacementMapping;
            }
        }
        return false;
    }

    bool Eligible(const MaterialGraph& graph)
    {
        if (!graph.Settings.RuntimeEvaluation || HasProceduralDisplacement(graph) || graph.NeedsExpansion() ||
            graph.UsesCustomHlsl())
        {
            return false;
        }
        MaterialGraphEval::Topology topology;
        MaterialGraphEval::BuildTopology(graph, topology);
        for (size_t i = 0; i < graph.Nodes.size(); ++i)
        {
            const auto& node = graph.Nodes[i];
            if (node.Kind == MaterialNodeKind::Output)
                return !topology.Spatial[i] && !topology.TimeDependent[i] && !topology.ViewDependent[i];
        }
        return false;
    }

    bool BeginReference(const MaterialGraph& graph)
    {
        auto program = MaterialGraphVm::Compile(graph, &MaterialManager::ResolveGraphTexture);
        // Descriptor assignments and external texture revisions have their own lifetime.
        // Version 1 applies only to self-contained procedural graphs.
        if (!program.Success || program.UsesTime || program.UsesView || std::any_of(graph.Nodes.begin(), graph.Nodes.end(),
            [](const auto& node) { return node.Texture != 0; }))
        {
            studio.Message = "変換できるのは GPU VM 対応の自己完結した UV グラフです。";
            return false;
        }
        MaterialGraphGpu::BakeDesc request;
        request.Program = std::move(program.Texels);
        request.JobMode = MaterialGraphGpu::Mode::NeuralReference;
        request.Resolution = resolution;
        request.SlotMask = (1u << NM_PLANES) - 1u;
        const auto job = MaterialGraphGpu::Submit(std::move(request));
        if (!job)
        {
            studio.Message = "GPU 教師データを生成できません。";
            return false;
        }
        studio.Reference.clear();
        studio.ReferenceTask = std::async(std::launch::async, [job] {
            std::array<MaterialGraphGpu::Texels, 6> planes;
            std::vector<Texel> result;
            if (!MaterialGraphGpu::Wait(job, 30.0, planes))
                return result;
            result.reserve(NM_PLANES * sampleCount);
            for (size_t plane = 0; plane < NM_PLANES; ++plane)
            {
                if (planes[plane].size() != sampleCount)
                    return std::vector<Texel>{};
                for (const auto& pixel : planes[plane])
                {
                    for (float value : pixel)
                        if (!std::isfinite(value) || std::abs(value) > 65504.0f)
                            return std::vector<Texel>{};
                    result.push_back(pixel);
                }
            }
            return result;
        });
        return true;
    }

    bool MakeBuffer(D3D12_HEAP_TYPE type, UINT64 bytes, D3D12_RESOURCE_STATES state,
                    ComPtr<ID3D12Resource>& result)
    {
        auto* device = GraphicsDevice::GetDevice();
        const CD3DX12_HEAP_PROPERTIES heap(type);
        const auto flags = state == D3D12_RESOURCE_STATE_UNORDERED_ACCESS ?
            D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE;
        const auto desc = CD3DX12_RESOURCE_DESC::Buffer(bytes, flags);
        if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr,
                                                    IID_PPV_ARGS(&result))))
            return false;
        if (type == D3D12_HEAP_TYPE_DEFAULT)
            studio.Allocation = device->GetResourceAllocationInfo(0, 1, &desc).SizeInBytes;
        return true;
    }

    bool Initialize()
    {
        if (studio.Pipeline)
            return true;
        auto* device = GraphicsDevice::GetDevice();
        CD3DX12_ROOT_PARAMETER params[3];
        params[0].InitAsConstants(4, 0);
        params[1].InitAsShaderResourceView(0);
        params[2].InitAsUnorderedAccessView(0);
        const CD3DX12_ROOT_SIGNATURE_DESC signature(_countof(params), params);
        ComPtr<ID3DBlob> root;
        ComPtr<ID3DBlob> diagnostics;
        ComPtr<ID3DBlob> shader;
        if (FAILED(D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &root, &diagnostics)) ||
            FAILED(PersistentPsoCache::CreateRootSignature(device, 0, root->GetBufferPointer(), root->GetBufferSize(),
                                               IID_PPV_ARGS(&studio.Root))) ||
            FAILED(D3DReadFileToBlob(L"shader/slang/build/NeuralMaterialTrain.cso", &shader)))
            return false;
        const D3D12_QUERY_HEAP_DESC queries{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 2, 0};
        if (FAILED(device->CreateQueryHeap(&queries, IID_PPV_ARGS(&studio.Timestamps))) ||
            FAILED(GraphicsDevice::GetCommandQueue()->GetTimestampFrequency(&studio.Frequency)) ||
            studio.Frequency == 0 ||
            !MakeBuffer(D3D12_HEAP_TYPE_DEFAULT, stateBytes, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, studio.State) ||
            !MakeBuffer(D3D12_HEAP_TYPE_READBACK, stateBytes + 16, D3D12_RESOURCE_STATE_COPY_DEST, studio.Readback))
            return false;
        D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline{};
        pipeline.pRootSignature = studio.Root.Get();
        pipeline.CS = {shader->GetBufferPointer(), shader->GetBufferSize()};
        return SUCCEEDED(PersistentPsoCache::Compute(device, pipeline, studio.Pipeline));
    }

    Texel Predict(unsigned plane, unsigned x, unsigned y)
    {
        constexpr float pi = 3.14159265358979f;
        const float u = (x + 0.5f) / resolution;
        const float v = (y + 0.5f) / resolution;
        Texel result{};
        for (unsigned i = 0; i < NM_FEATURES; ++i)
        {
            const float feature = std::cos((i % 4) * u * pi) * std::cos((i / 4) * v * pi);
            const auto& weight = studio.Candidate.Weights[plane * NM_FEATURES + i];
            for (unsigned channel = 0; channel < result.size(); ++channel)
                result[channel] += weight[channel] * feature;
        }
        return result;
    }

    void Validate()
    {
        for (const auto& coefficient : studio.Candidate.Weights)
        {
            for (const float value : coefficient)
            {
                if (!std::isfinite(value) || std::abs(value) > 65504.0f)
                {
                    studio.Validated = false;
                    studio.Message = "重みに範囲外の値が含まれています。";
                    return;
                }
            }
        }
        float worst = 0;
        for (unsigned plane = 0; plane < NM_PLANES; ++plane)
        {
            std::array<double, 4> squared{};
            for (unsigned y = 0; y < resolution; ++y)
            {
                for (unsigned x = (y & 1u) ^ 1u; x < resolution; x += 2)
                {
                    const auto prediction = Predict(plane, x, y);
                    const auto& expected = studio.Reference[plane * sampleCount + y * resolution + x];
                    for (unsigned channel = 0; channel < squared.size(); ++channel)
                    {
                        const double delta = static_cast<double>(prediction[channel]) - expected[channel];
                        squared[channel] += delta * delta;
                    }
                }
            }
            for (const auto error : squared)
                worst = max(worst, static_cast<float>(std::sqrt(error * 2.0 / sampleCount)));
        }
        studio.Candidate.Error = worst;
        studio.Validated = std::isfinite(worst) && worst <= qualityLimit;
        studio.Message = studio.Validated ? "検証済み。モデルを保存または適用できます。" :
                                            "検証誤差が許容値を超えました。元のグラフが使用されます。";
    }

    void Poll()
    {
        if (studio.ReferenceTask.valid() &&
            studio.ReferenceTask.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
        {
            studio.Reference = studio.ReferenceTask.get();
            studio.Samples.Reset();
            if (studio.Reference.empty())
            {
                studio.Message = "GPU 教師データを取得できませんでした。";
                studio.Running = false;
            }
        }
        if (!studio.Fence || GraphicsDevice::GetCompletedFence() < studio.Fence)
            return;
        studio.Fence = 0;
        void* data = nullptr;
        const D3D12_RANGE read{0, stateBytes + 16};
        if (FAILED(studio.Readback->Map(0, &read, &data)) || !data)
        {
            studio.Running = false;
            studio.Message = "GPU 学習結果を読み込めませんでした。";
            return;
        }
        const auto* bytes = static_cast<const char*>(data);
        memcpy(studio.Candidate.Weights.data(), bytes, sizeof(studio.Candidate.Weights));
        uint64_t ticks[2]{};
        memcpy(ticks, bytes + stateBytes, sizeof(ticks));
        studio.TrainingMs = static_cast<float>((ticks[1] - ticks[0]) * 1000.0 / studio.Frequency);
        studio.Loss = 0;
        for (size_t plane = 0; plane < NM_PLANES; ++plane)
        {
            float loss = 0;
            memcpy(&loss, bytes + (coefficientCount + plane) * sizeof(Texel), sizeof(loss));
            studio.Loss += loss / NM_PLANES;
        }
        const D3D12_RANGE written{0, 0};
        studio.Readback->Unmap(0, &written);
        if (!std::isfinite(studio.Loss))
        {
            studio.Running = false;
            studio.Validated = false;
            studio.Message = "学習中に非有限値を検出しました。";
            return;
        }
        studio.History[studio.HistoryOffset] = studio.Loss;
        studio.HistoryOffset = (studio.HistoryOffset + 1) % static_cast<int>(studio.History.size());
        studio.HistoryCount = min(studio.HistoryCount + 1, static_cast<int>(studio.History.size()));
        if (!studio.Running)
            Validate();
    }

    void DrawComparison()
    {
        if (studio.Reference.empty())
            return;
        const float size = min(168.0f, ImGui::GetContentRegionAvail().x);
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        const float cell = size / 24.0f;
        auto* list = ImGui::GetWindowDrawList();
        for (unsigned y = 0; y < 24; ++y)
        {
            for (unsigned x = 0; x < 24; ++x)
            {
                const bool split = studio.PreviewMode == 3;
                const unsigned column = split ? x % 12 : x;
                const unsigned px = column * resolution / (split ? 12 : 24);
                const unsigned py = y * resolution / 24;
                auto color = studio.Reference[py * resolution + px];
                if ((studio.Step || studio.Loaded) && studio.PreviewMode != 0 && (!split || x >= 12))
                {
                    const auto neural = Predict(0, px, py);
                    for (size_t channel = 0; channel < 3; ++channel)
                    {
                        if (studio.PreviewMode == 2)
                            color[channel] = 8.0f * std::abs(color[channel] - neural[channel]);
                        else
                            color[channel] = neural[channel];
                    }
                }
                ImVec4 display{};
                display.x = std::sqrt(std::clamp(color[0], 0.0f, 1.0f));
                display.y = std::sqrt(std::clamp(color[1], 0.0f, 1.0f));
                display.z = std::sqrt(std::clamp(color[2], 0.0f, 1.0f));
                display.w = 1.0f;
                list->AddRectFilled({origin.x + x * cell, origin.y + y * cell},
                                    {origin.x + (x + 1) * cell, origin.y + (y + 1) * cell},
                                    ImGui::ColorConvertFloat4ToU32(display));
            }
        }
        ImGui::Dummy({size, size});
    }

    void Publish(AssetHandle material, const MaterialGraph& graph, Model model, bool enabled)
    {
        const auto path = MaterialManager::Registry().Resolve(material);
        model.Enabled = enabled;
        if (path.empty() || !WriteAssetFile(ModelPath(path), Encode(model), studio.Message))
            return;
        MaterialManager::SetGraphProgram(material, &graph);
        if (!enabled)
        {
            studio.Message = "元のグラフを使用します。モデルは保持されます。";
        }
        else if (MaterialManager::GetNeuralMaterialsEnabled())
        {
            studio.Message = "ニューラルモデルをシーンに適用しました。";
        }
        else
        {
            studio.Message = "材質の適用状態を保存しました。描画には環境設定で Neural Material を有効にしてください。";
        }
    }
}

uint64_t NeuralMaterial::AppendModel(const std::filesystem::path& material, const MaterialGraph& graph,
                                     std::vector<Texel>& texels)
{
    Model model;
    if (texels.size() + coefficientCount > MaterialGraphVm::kMaxTexels || !Read(material, model) ||
        !model.Enabled || model.Fingerprint != Fingerprint(graph) || !Eligible(graph))
        return 0;
    texels[0][3] = static_cast<float>(static_cast<uint32_t>(texels[0][3]) | NM_PROGRAM_FLAG);
    texels.insert(texels.end(), model.Weights.begin(), model.Weights.end());
    return Hash(Encode(model));
}

void NeuralMaterial::Draw(AssetHandle material, const MaterialGraph& graph)
{
    Poll();
    if (!ImGui::TreeNode("Neural Material Studio"))
        return;
    studio.Visible = true;
    if (!MaterialManager::GetNeuralMaterialsEnabled())
    {
        ImGui::TextDisabled("環境設定でシーンの Neural Material がオフです。");
    }
    const bool busy = studio.Fence || studio.ReferenceTask.valid();
    if (studio.Material != material && !busy)
    {
        studio.Material = material;
        studio.Step = 0;
        studio.Running = false;
        studio.Validated = false;
        studio.Loaded = false;
        studio.Reference.clear();
        studio.Samples.Reset();
        studio.Message.clear();
    }
    if (studio.Material != material)
    {
        ImGui::TextUnformatted("前の GPU ジョブの完了待ち");
        ImGui::TreePop();
        return;
    }

    const uint64_t fingerprint = Fingerprint(graph);
    const auto path = MaterialManager::Registry().Resolve(material);
    Model saved;
    const bool hasSaved = Read(path, saved) && saved.Fingerprint == fingerprint;
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.5f);
    ImGui::SliderInt("反復回数", &studio.StepLimit, 32, 2000);
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.5f);
    ImGui::SliderFloat("学習率", &studio.LearningRate, 0.02f, 0.25f, "%.3f");
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.5f);
    ImGui::SliderFloat("GPU 予算 ms", &studio.BudgetMs, 0.1f, 2.0f);
    ImGui::BeginDisabled(busy);
    if (ImGui::Button("Convert to Neural Material"))
    {
        if (MaterialManager::GetRuntime(material).Editing.Surface == MaterialSurface::Masked)
            studio.Message = "マスク材質は元のグラフのまま使用します。";
        else if (!Eligible(graph))
            studio.Message = "静的な UV グラフのみ変換できます。描画時評価を有効にしてください。";
        else if (BeginReference(graph))
        {
            studio.Candidate = {};
            studio.Candidate.Fingerprint = fingerprint;
            studio.Step = 0;
            studio.Validated = false;
            studio.Loaded = false;
            studio.Running = true;
            studio.HistoryCount = studio.HistoryOffset = 0;
            studio.Message = "GPU 教師データを生成中";
        }
    }
    ImGui::EndDisabled();

    const bool current = studio.Candidate.Fingerprint == fingerprint;
    if (studio.Running && !current)
        studio.Running = false;
    ImGui::BeginDisabled(!current || studio.Loaded || studio.Reference.empty() || studio.Step >= static_cast<unsigned>(studio.StepLimit));
    if (ImGui::Button(studio.Running ? "Pause" : "Resume"))
    {
        studio.Running = !studio.Running;
        if (!studio.Running && !studio.Fence && studio.Step)
            Validate();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!studio.Running);
    if (ImGui::Button("Stop"))
    {
        studio.Running = false;
        if (!studio.Fence && studio.Step)
            Validate();
    }
    ImGui::EndDisabled();

    const bool canPublish = current && studio.Validated && !busy && !studio.Running &&
                            MaterialManager::GetRuntime(material).Editing.Surface != MaterialSurface::Masked;
    ImGui::BeginDisabled(!canPublish);
    if (ImGui::Button("Save model"))
        Publish(material, graph, studio.Candidate, hasSaved && saved.Enabled);
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!hasSaved || busy || studio.Running);
    if (ImGui::Button("Load model") && BeginReference(graph))
    {
        studio.Candidate = saved;
        studio.Validated = true;
        studio.Loaded = true;
        studio.Step = 0;
        studio.HistoryCount = studio.HistoryOffset = 0;
        studio.Message = "保存済みモデルを読み込みました。";
    }
    ImGui::EndDisabled();
    ImGui::BeginDisabled((!canPublish && !hasSaved) || busy || studio.Running);
    if (ImGui::Button(hasSaved && saved.Enabled ? "Revert to Original Material" : "Apply neural model"))
        Publish(material, graph, canPublish && !(hasSaved && saved.Enabled) ? studio.Candidate : saved,
                !(hasSaved && saved.Enabled));
    ImGui::EndDisabled();

    ImGui::Text("Step %u | MSE %.5f", studio.Step, studio.Loss);
    ImGui::Text("GPU %.3f ms | %.0f KiB", studio.TrainingMs, studio.Allocation / 1024.0);
    if (current && (studio.Validated || studio.Candidate.Error > 0))
        ImGui::Text("検証 RMSE %.5f", studio.Candidate.Error);
    if (studio.HistoryCount > 1)
    {
        const int offset = studio.HistoryCount == studio.History.size() ? studio.HistoryOffset : 0;
        ImGui::PlotLines("##NeuralLoss", studio.History.data(), studio.HistoryCount, offset, "MSE", 0, FLT_MAX, {0, 32});
    }
    if (current && !studio.Reference.empty())
    {
        const char* previews[] = {"参照色", "ニューラル色", "色の誤差", "参照 / ニューラル"};
        ImGui::Combo("Base Color", &studio.PreviewMode, previews, _countof(previews));
        DrawComparison();
    }
    ImGui::TextWrapped("%s", studio.Message.c_str());
    ImGui::TreePop();
}

void NeuralMaterial::Execute(ID3D12GraphicsCommandList* commands)
{
    Poll();
    const bool visible = std::exchange(studio.Visible, false);
    if (!visible || !studio.Running || studio.Fence || studio.Reference.empty())
        return;
    if (!Initialize())
    {
        studio.Running = false;
        studio.Message = "Slang 学習パイプラインを初期化できませんでした。";
        return;
    }
    if (!studio.Samples)
    {
        const size_t bytes = studio.Reference.size() * sizeof(Texel);
        void* destination = nullptr;
        const D3D12_RANGE empty{0, 0};
        if (!MakeBuffer(D3D12_HEAP_TYPE_UPLOAD, bytes, D3D12_RESOURCE_STATE_GENERIC_READ, studio.Samples) ||
            FAILED(studio.Samples->Map(0, &empty, &destination)))
        {
            studio.Running = false;
            studio.Samples.Reset();
            studio.Message = "教師データを GPU に転送できませんでした。";
            return;
        }
        memcpy(destination, studio.Reference.data(), bytes);
        studio.Samples->Unmap(0, nullptr);
        studio.Message.clear();
    }

    const auto limit = static_cast<unsigned>(studio.StepLimit);
    if (studio.Step >= limit)
    {
        studio.Running = false;
        Validate();
        return;
    }
    int count = studio.StepsPerFrame;
    if (studio.TrainingMs > 0 && studio.LastBatch > 0)
        count = std::clamp(static_cast<int>(studio.BudgetMs * studio.LastBatch / studio.TrainingMs), 1, count);
    count = min(count, static_cast<int>(limit - studio.Step));
    studio.LastBatch = count;
    commands->SetComputeRootSignature(studio.Root.Get());
    commands->SetPipelineState(studio.Pipeline.Get());
    commands->SetComputeRootShaderResourceView(1, studio.Samples->GetGPUVirtualAddress());
    commands->SetComputeRootUnorderedAccessView(2, studio.State->GetGPUVirtualAddress());
    commands->EndQuery(studio.Timestamps.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0);
    const auto uav = CD3DX12_RESOURCE_BARRIER::UAV(studio.State.Get());
    for (int i = 0; i < count; ++i)
    {
        const uint32_t settings[] = {studio.Step++, resolution, std::bit_cast<uint32_t>(studio.LearningRate), 0};
        commands->SetComputeRoot32BitConstants(0, 4, settings, 0);
        commands->Dispatch(NM_PLANES, 1, 1);
        commands->ResourceBarrier(1, &uav);
    }
    commands->EndQuery(studio.Timestamps.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 1);
    const auto copyBarrier = CD3DX12_RESOURCE_BARRIER::Transition(studio.State.Get(),
        D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    commands->ResourceBarrier(1, &copyBarrier);
    commands->CopyBufferRegion(studio.Readback.Get(), 0, studio.State.Get(), 0, stateBytes);
    const auto restoreBarrier = CD3DX12_RESOURCE_BARRIER::Transition(studio.State.Get(),
        D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    commands->ResourceBarrier(1, &restoreBarrier);
    commands->ResolveQueryData(studio.Timestamps.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, 2,
                               studio.Readback.Get(), stateBytes);
    studio.Fence = GraphicsDevice::GetPendingSubmissionFence();
    studio.Running = studio.Step < limit;
}

void NeuralMaterial::Shutdown()
{
    studio = {};
}
