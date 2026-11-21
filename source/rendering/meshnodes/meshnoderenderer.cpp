#include "pch.h"
#include "meshnoderenderer.h"
#include "dxccompiler.h"
#include "editordescriptors.h"
#include "graphicsdevice.h"
#include "graphicslog.h"
#include <array>
#include <chrono>
#include <d3d12sdklayers.h>
#include <imgui.h>

namespace
{
    constexpr UINT kTargetSize = 512;
    constexpr DXGI_FORMAT kTargetFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
    // 作成時の最適化クリア値と ClearRenderTargetView の色を一致させる（不一致だと警告 #820 が毎フレーム出る）。
    constexpr float kClearColor[4] = {0.02f, 0.02f, 0.03f, 1.0f};
    constexpr UINT kColumns = 8;
    constexpr UINT kRows = 8;
    constexpr wchar_t kShaderPath[] = L"shader/hlsl/MeshNodeDemo.hlsl";
    constexpr wchar_t kGraphName[] = L"MeshNodeGraph";
    constexpr wchar_t kProgramName[] = L"MeshNodeTileProgram";
    constexpr wchar_t kSeedNodeName[] = L"MeshNodeSeed";
    constexpr wchar_t kMeshExportName[] = L"MeshNodeTile";
    constexpr wchar_t kPixelExportName[] = L"TilePS";

    // MeshNodeDemo.hlsl の cbuffer MeshNodeParams / SeedRecord と一致させる。
    struct Params
    {
        float Time;
        float Aspect;
        UINT Columns;
        UINT Rows;
    };

    struct SeedRecord
    {
        UINT Count;
    };

    static_assert(sizeof(Params) == 16);

    MeshNodeRenderer::Status g_Status;
    bool g_Enabled = false;
    bool g_InitAttempted = false;

    ComPtr<ID3D12RootSignature> g_RootSignature;
    ComPtr<ID3D12StateObject> g_StateObject;
    ComPtr<ID3D12WorkGraphProperties1> g_GraphProperties;
    ComPtr<ID3D12Resource> g_BackingMemory;
    ComPtr<ID3D12Resource> g_Target;
    ComPtr<ID3D12DescriptorHeap> g_RtvHeap;
    std::shared_ptr<EditorDescriptorLease> g_SrvLease;
    D3D12_PROGRAM_IDENTIFIER g_ProgramIdentifier{};
    UINT g_SeedEntrypointIndex = UINT_MAX;
    bool g_TargetReadable = true; // true: PIXEL_SHADER_RESOURCE / false: RENDER_TARGET

    bool Fail(const std::string& message)
    {
        g_Status.Error = message;
        WriteGraphicsLog("Mesh nodes: %s\n", message.c_str());
        return false;
    }

    // mesh node（[NodeLaunch("mesh")]）はプロジェクト標準の DXC 1.9 では未対応のため、
    // Microsoft 公式の mesh nodes プレビュー版 DXC（v1.8.2405-mesh-nodes-preview）を別モジュールとして読み込む。
    // プロジェクト標準の dxcompiler.dll（他のシェーダー用）には影響しない。
    constexpr wchar_t kPreviewDxcPath[] = L"packages/MeshNodesPreview/DXC/bin/x64/dxcompiler.dll";

    struct PreviewCompiler
    {
        HMODULE Module = nullptr;
        ComPtr<IDxcUtils> Utils;
        ComPtr<IDxcCompiler3> Compiler;
        ComPtr<IDxcIncludeHandler> IncludeHandler;
    };

    PreviewCompiler g_PreviewCompiler;
    bool g_PreviewCompilerTried = false;

    PreviewCompiler* GetPreviewCompiler()
    {
        if (g_PreviewCompiler.Compiler)
        {
            return &g_PreviewCompiler;
        }
        if (g_PreviewCompilerTried)
        {
            return nullptr;
        }
        g_PreviewCompilerTried = true;
        g_PreviewCompiler.Module = LoadLibraryExW(kPreviewDxcPath, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (!g_PreviewCompiler.Module)
        {
            Fail("mesh nodes 用の DXC プレビューを読み込めません: packages/MeshNodesPreview/DXC/bin/x64/dxcompiler.dll");
            return nullptr;
        }
        const auto createInstance =
            reinterpret_cast<DxcCreateInstanceProc>(GetProcAddress(g_PreviewCompiler.Module, "DxcCreateInstance"));
        if (!createInstance || FAILED(createInstance(CLSID_DxcUtils, IID_PPV_ARGS(&g_PreviewCompiler.Utils))) ||
            FAILED(createInstance(CLSID_DxcCompiler, IID_PPV_ARGS(&g_PreviewCompiler.Compiler))) ||
            FAILED(g_PreviewCompiler.Utils->CreateDefaultIncludeHandler(&g_PreviewCompiler.IncludeHandler)))
        {
            g_PreviewCompiler.IncludeHandler.Reset();
            g_PreviewCompiler.Compiler.Reset();
            g_PreviewCompiler.Utils.Reset();
            Fail("DXC プレビューの初期化に失敗しました");
            return nullptr;
        }
        return &g_PreviewCompiler;
    }

    // ノードは lib_6_9、ピクセルシェーダーは別途 ps_6_0 でコンパイルする。
    // dxccompiler.h の互換関数は Bindless 有効時にターゲットを *_6_6 へ書き換えるため使わない。
    bool Compile(const wchar_t* target, const wchar_t* entry, bool library, ComPtr<IDxcBlob>& object,
                 const wchar_t* extraDefine)
    {
        PreviewCompiler* preview = GetPreviewCompiler();
        if (!preview)
        {
            return false;
        }
        PreviewCompiler& state = *preview;
        ComPtr<IDxcBlobEncoding> source;
        if (FAILED(state.Utils->LoadFile(kShaderPath, nullptr, &source)) || !source)
        {
            return Fail("シェーダーを読み込めません: shader/hlsl/MeshNodeDemo.hlsl");
        }
        DxcBuffer buffer{};
        buffer.Ptr = source->GetBufferPointer();
        buffer.Size = source->GetBufferSize();
        buffer.Encoding = DXC_CP_UTF8;
        BOOL encodingKnown = FALSE;
        UINT32 codePage = DXC_CP_UTF8;
        if (SUCCEEDED(source->GetEncoding(&encodingKnown, &codePage)) && encodingKnown)
        {
            buffer.Encoding = codePage;
        }

        // dxil.dll（プロジェクト標準の 1.9 世代）を読み込ませないため、内蔵バリデーターを明示する。
        // 署名なしの DXIL は開発者モード + 実験的シェーダーモデルでのみ実行できる。
        std::vector<std::wstring> storage = {kShaderPath, L"-T", target, L"-HV", L"2021", L"-Zpc", L"-O3",
                                             L"-select-validator", L"internal", L"-I", L"shader/hlsl"};
        if (library)
        {
            storage.push_back(L"-D");
            storage.push_back(L"MESHNODE_LIB=1");
            if (extraDefine)
            {
                storage.push_back(L"-D");
                storage.push_back(extraDefine);
            }
        }
        else
        {
            storage.push_back(L"-E");
            storage.push_back(entry);
        }
        std::vector<LPCWSTR> arguments;
        for (const std::wstring& argument : storage)
        {
            arguments.push_back(argument.c_str());
        }

        ComPtr<IDxcResult> result;
        const HRESULT compileCall =
            state.Compiler->Compile(&buffer, arguments.data(), static_cast<UINT32>(arguments.size()),
                                    state.IncludeHandler.Get(), IID_PPV_ARGS(&result));
        if (FAILED(compileCall) || !result)
        {
            return Fail("IDxcCompiler3::Compile の呼び出しに失敗しました");
        }
        ComPtr<IDxcBlobUtf8> errors;
        if (SUCCEEDED(result->GetOutput(DXC_OUT_ERRORS, IID_PPV_ARGS(&errors), nullptr)) && errors &&
            errors->GetStringLength() > 0)
        {
            WriteGraphicsLog("Mesh nodes: DXC (%ls)\n%s\n", target, errors->GetStringPointer());
        }
        HRESULT status = E_FAIL;
        if (FAILED(result->GetStatus(&status)) || FAILED(status))
        {
            return Fail(std::string("シェーダーのコンパイルに失敗しました（詳細は init_log.txt の DXC 出力）。ターゲット: ") +
                        (library ? "lib_6_9" : "ps_6_0"));
        }
        if (FAILED(result->GetOutput(DXC_OUT_OBJECT, IID_PPV_ARGS(&object), nullptr)) || !object)
        {
            return Fail("DXIL が生成されませんでした");
        }
        return true;
    }

    bool CreateRootSignature(ID3D12Device* device)
    {
        D3D12_ROOT_PARAMETER parameter{};
        parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        parameter.Constants.ShaderRegister = 0;
        parameter.Constants.RegisterSpace = 0;
        parameter.Constants.Num32BitValues = sizeof(Params) / sizeof(UINT);
        parameter.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        D3D12_ROOT_SIGNATURE_DESC description{};
        description.NumParameters = 1;
        description.pParameters = &parameter;
        description.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;
        ComPtr<ID3DBlob> bytes, errors;
        if (FAILED(D3D12SerializeRootSignature(&description, D3D_ROOT_SIGNATURE_VERSION_1, &bytes, &errors)) ||
            FAILED(device->CreateRootSignature(0, bytes->GetBufferPointer(), bytes->GetBufferSize(),
                                               IID_PPV_ARGS(&g_RootSignature))))
        {
            return Fail("ルートシグネチャの作成に失敗しました");
        }
        return true;
    }

    // デバッグレイヤーが有効なときの直近メッセージをログへ出す（DX12_DEBUG_LAYER=1 で起動）。
    void LogDebugMessages(ID3D12Device* device)
    {
        ComPtr<ID3D12InfoQueue> queue;
        if (FAILED(device->QueryInterface(IID_PPV_ARGS(&queue))))
        {
            WriteGraphicsLog("Mesh nodes: デバッグレイヤーのメッセージを取得できません（DX12_DEBUG_LAYER=1 で起動すると理由が出ます）\n");
            return;
        }
        const UINT64 count = queue->GetNumStoredMessages();
        for (UINT64 i = count > 24 ? count - 24 : 0; i < count; ++i)
        {
            SIZE_T length = 0;
            queue->GetMessage(i, nullptr, &length);
            std::vector<char> storage(length);
            auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
            if (length > 0 && SUCCEEDED(queue->GetMessage(i, message, &length)))
            {
                WriteGraphicsLog("Mesh nodes: D3D12 message: %s\n", message->pDescription);
            }
        }
    }

    // pixelShader が null のときは、ピクセルシェーダーはノードライブラリ（lib_6_9）内に含まれている。
    HRESULT TryCreateStateObject(ID3D12Device5* device5, IDxcBlob* nodeLibrary, IDxcBlob* pixelShader)
    {
        g_StateObject.Reset();
        ComPtr<ID3D12InfoQueue> infoQueue;
        if (SUCCEEDED(device5->QueryInterface(IID_PPV_ARGS(&infoQueue))))
        {
            infoQueue->ClearStoredMessages();
        }
        const D3D12_DXIL_LIBRARY_DESC nodeLibraryDesc{{nodeLibrary->GetBufferPointer(), nodeLibrary->GetBufferSize()},
                                                      0,
                                                      nullptr};
        const D3D12_DXIL_LIBRARY_DESC pixelLibraryDesc{
            {pixelShader ? pixelShader->GetBufferPointer() : nullptr, pixelShader ? pixelShader->GetBufferSize() : 0},
            0,
            nullptr};
        const D3D12_STATE_OBJECT_CONFIG config{D3D12_STATE_OBJECT_FLAG_WORK_GRAPHS_USE_GRAPHICS_STATE_FOR_GLOBAL_ROOT_SIGNATURE};
        const D3D12_GLOBAL_ROOT_SIGNATURE globalRoot{g_RootSignature.Get()};
        const D3D12_PRIMITIVE_TOPOLOGY_TYPE topology = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        D3D12_RT_FORMAT_ARRAY renderTargets{};
        renderTargets.NumRenderTargets = 1;
        renderTargets.RTFormats[0] = kTargetFormat;
        D3D12_RASTERIZER_DESC rasterizer = CD3DX12_RASTERIZER_DESC(D3D12_DEFAULT);
        rasterizer.CullMode = D3D12_CULL_MODE_NONE;

        // 配列の要素アドレスをジェネリックプログラムから参照するため、サイズを固定して先に確保する。
        // 任意のピクセルシェーダーライブラリは末尾に置き、ライブラリ内蔵のときは個数から外す。
        std::array<D3D12_STATE_SUBOBJECT, 9> subobjects{};
        subobjects[0] = {D3D12_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &config};
        subobjects[1] = {D3D12_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY, &nodeLibraryDesc};
        subobjects[2] = {D3D12_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE, &globalRoot};
        subobjects[3] = {D3D12_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY, &topology};
        subobjects[4] = {D3D12_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS, &renderTargets};
        subobjects[5] = {D3D12_STATE_SUBOBJECT_TYPE_RASTERIZER, &rasterizer};

        const std::array<LPCWSTR, 2> programExports = {kMeshExportName, kPixelExportName};
        const std::array<const D3D12_STATE_SUBOBJECT*, 3> programSubobjects = {&subobjects[3], &subobjects[4],
                                                                               &subobjects[5]};
        D3D12_GENERIC_PROGRAM_DESC program{};
        program.ProgramName = kProgramName;
        program.NumExports = static_cast<UINT>(programExports.size());
        program.pExports = const_cast<LPCWSTR*>(programExports.data());
        program.NumSubobjects = static_cast<UINT>(programSubobjects.size());
        program.ppSubobjects = programSubobjects.data();
        subobjects[6] = {D3D12_STATE_SUBOBJECT_TYPE_GENERIC_PROGRAM, &program};

        D3D12_WORK_GRAPH_DESC workGraph{};
        workGraph.ProgramName = kGraphName;
        workGraph.Flags = D3D12_WORK_GRAPH_FLAG_INCLUDE_ALL_AVAILABLE_NODES;
        subobjects[7] = {D3D12_STATE_SUBOBJECT_TYPE_WORK_GRAPH, &workGraph};

        UINT count = 8;
        if (pixelShader)
        {
            subobjects[8] = {D3D12_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY, &pixelLibraryDesc};
            count = 9;
        }
        D3D12_STATE_OBJECT_DESC stateObjectDesc{};
        stateObjectDesc.Type = D3D12_STATE_OBJECT_TYPE_EXECUTABLE;
        stateObjectDesc.NumSubobjects = count;
        stateObjectDesc.pSubobjects = subobjects.data();
        return device5->CreateStateObject(&stateObjectDesc, IID_PPV_ARGS(&g_StateObject));
    }

    bool CreateStateObject(ID3D12Device* device)
    {
        ComPtr<ID3D12Device5> device5;
        if (FAILED(device->QueryInterface(IID_PPV_ARGS(&device5))))
        {
            return Fail("ID3D12Device5 を取得できません");
        }
        // 試行 1: ノードは lib_6_9、ピクセルシェーダーは別に ps_6_0 でコンパイルして別ライブラリとして渡す。
        ComPtr<IDxcBlob> nodeLibrary, pixelShader;
        if (!Compile(L"lib_6_9", nullptr, true, nodeLibrary, nullptr) ||
            !Compile(L"ps_6_0", kPixelExportName, false, pixelShader, nullptr))
        {
            return false;
        }
        HRESULT created = TryCreateStateObject(device5.Get(), nodeLibrary.Get(), pixelShader.Get());
        if (SUCCEEDED(created))
        {
            WriteGraphicsLog("Mesh nodes: state object created (pixel shader: separate ps_6_0 library)\n");
            return true;
        }
        char code[16];
        sprintf_s(code, "0x%08X", static_cast<unsigned>(created));
        WriteGraphicsLog("Mesh nodes: CreateStateObject failed with a separate pixel shader library (hr=%s)\n", code);
        LogDebugMessages(device);

        // 試行 2: ピクセルシェーダーも lib_6_9 の中に含める（[shader("pixel")]）。
        ComPtr<IDxcBlob> combinedLibrary;
        if (Compile(L"lib_6_9", nullptr, true, combinedLibrary, L"MESHNODE_PS_IN_LIB=1"))
        {
            created = TryCreateStateObject(device5.Get(), combinedLibrary.Get(), nullptr);
            if (SUCCEEDED(created))
            {
                WriteGraphicsLog("Mesh nodes: state object created (pixel shader inside lib_6_9)\n");
                return true;
            }
            sprintf_s(code, "0x%08X", static_cast<unsigned>(created));
            WriteGraphicsLog("Mesh nodes: CreateStateObject failed with the pixel shader inside the library (hr=%s)\n",
                             code);
            LogDebugMessages(device);
        }
        return Fail(std::string("CreateStateObject が失敗しました（hr=") + code +
                    "）。詳細は init_log.txt の D3D12 message を確認してください（DX12_DEBUG_LAYER=1 で起動）");
    }

    bool PrepareWorkGraph()
    {
        ComPtr<ID3D12StateObjectProperties1> properties;
        if (FAILED(g_StateObject.As(&properties)) || FAILED(g_StateObject.As(&g_GraphProperties)))
        {
            return Fail("ID3D12StateObjectProperties1 / ID3D12WorkGraphProperties1 を取得できません");
        }
        g_ProgramIdentifier = properties->GetProgramIdentifier(kGraphName);
        const UINT graphIndex = g_GraphProperties->GetWorkGraphIndex(kGraphName);
        if (graphIndex == UINT_MAX)
        {
            return Fail("ワークグラフのインデックスを取得できません");
        }
        // mesh node を含むグラフでは、メモリ要件を問い合わせる前に入力レコード数の上限を指定する必要がある。
        g_GraphProperties->SetMaximumInputRecords(graphIndex, 1, 1);
        g_SeedEntrypointIndex = g_GraphProperties->GetEntrypointIndex(graphIndex, D3D12_NODE_ID{kSeedNodeName, 0});
        if (g_SeedEntrypointIndex == UINT_MAX)
        {
            return Fail("エントリーポイント MeshNodeSeed が見つかりません");
        }

        D3D12_WORK_GRAPH_MEMORY_REQUIREMENTS requirements{};
        g_GraphProperties->GetWorkGraphMemoryRequirements(graphIndex, &requirements);
        UINT64 size = max(requirements.MaxSizeInBytes, requirements.MinSizeInBytes);
        if (requirements.SizeGranularityInBytes > 1)
        {
            size = (size + requirements.SizeGranularityInBytes - 1) / requirements.SizeGranularityInBytes *
                   requirements.SizeGranularityInBytes;
        }
        g_Status.BackingMemoryBytes = size;
        if (size > 0)
        {
            ID3D12Device* device = GraphicsDevice::GetDevice();
            const CD3DX12_HEAP_PROPERTIES heap(D3D12_HEAP_TYPE_DEFAULT);
            const CD3DX12_RESOURCE_DESC description =
                CD3DX12_RESOURCE_DESC::Buffer(size, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
            if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description,
                                                       D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
                                                       IID_PPV_ARGS(&g_BackingMemory))))
            {
                return Fail("バッキングメモリの作成に失敗しました");
            }
            g_BackingMemory->SetName(L"Mesh Nodes Backing Memory");
        }
        return true;
    }

    bool CreateTarget(ID3D12Device* device)
    {
        const CD3DX12_HEAP_PROPERTIES heap(D3D12_HEAP_TYPE_DEFAULT);
        const CD3DX12_RESOURCE_DESC description =
            CD3DX12_RESOURCE_DESC::Tex2D(kTargetFormat, kTargetSize, kTargetSize, 1, 1, 1, 0,
                                         D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
        D3D12_CLEAR_VALUE clear{};
        clear.Format = kTargetFormat;
        memcpy(clear.Color, kClearColor, sizeof(clear.Color));
        if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description,
                                                   D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &clear,
                                                   IID_PPV_ARGS(&g_Target))))
        {
            return Fail("描画ターゲットの作成に失敗しました");
        }
        g_Target->SetName(L"Mesh Nodes Target");
        g_TargetReadable = true;

        D3D12_DESCRIPTOR_HEAP_DESC rtvHeap{};
        rtvHeap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        rtvHeap.NumDescriptors = 1;
        if (FAILED(device->CreateDescriptorHeap(&rtvHeap, IID_PPV_ARGS(&g_RtvHeap))))
        {
            return Fail("RTV ヒープの作成に失敗しました");
        }
        device->CreateRenderTargetView(g_Target.Get(), nullptr, g_RtvHeap->GetCPUDescriptorHandleForHeapStart());

        g_SrvLease = EditorDescriptors::Allocate();
        if (!g_SrvLease)
        {
            return Fail("プレビュー用の SRV を確保できません");
        }
        D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Format = kTargetFormat;
        srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv.Texture2D.MipLevels = 1;
        device->CreateShaderResourceView(g_Target.Get(), &srv, g_SrvLease->Cpu);
        return true;
    }

    bool EnsureInitialized()
    {
        if (g_Status.Ready)
        {
            return true;
        }
        if (g_InitAttempted)
        {
            return false;
        }
        g_InitAttempted = true;
        g_Status.Error.clear();
        g_Status.Supported = GraphicsDevice::GetFeatureCapabilities().MeshNodes;
        if (!g_Status.Supported)
        {
            return Fail("このデバイスは mesh nodes（Work Graphs Tier 1.1）に対応していません。"
                        "環境変数 DX12_MESH_NODES_PREVIEW=1 で起動し、開発者モードを有効にしてください");
        }
        ID3D12Device* device = GraphicsDevice::GetDevice();
        if (!device || !CreateRootSignature(device) || !CreateStateObject(device) || !PrepareWorkGraph() ||
            !CreateTarget(device))
        {
            if (g_Status.Error.empty())
            {
                Fail("初期化に失敗しました");
            }
            return false;
        }
        g_Status.TileCount = kColumns * kRows;
        g_Status.Ready = true;
        WriteGraphicsLog("Mesh nodes: ready (backing memory %llu bytes, entrypoint %u)\n", g_Status.BackingMemoryBytes,
                         g_SeedEntrypointIndex);
        return true;
    }
} // namespace

bool MeshNodeRenderer::IsEnabled()
{
    return g_Enabled;
}

void MeshNodeRenderer::SetEnabled(bool enabled)
{
    g_Enabled = enabled;
    if (enabled && !g_Status.Ready)
    {
        // 失敗後に切り替え直したときは再試行する。
        g_InitAttempted = false;
        if (!g_PreviewCompiler.Compiler)
        {
            g_PreviewCompilerTried = false;
        }
    }
}

const MeshNodeRenderer::Status& MeshNodeRenderer::GetStatus()
{
    return g_Status;
}

void MeshNodeRenderer::Execute(ID3D12GraphicsCommandList* commandList)
{
    // ウィンドウを開かずに検証できるよう、環境変数で起動時から有効にできる（最初の 1 回だけ。以後は UI で切り替え可能）。
    static bool environmentApplied = false;
    if (!environmentApplied)
    {
        environmentApplied = true;
        char value[8]{};
        if (GetEnvironmentVariableA("DX12_MESH_NODES_DEMO", value, sizeof(value)) > 0 && atoi(value) != 0)
        {
            SetEnabled(true);
        }
    }
    if (!g_Enabled || !commandList || !EnsureInitialized())
    {
        return;
    }
    ComPtr<ID3D12GraphicsCommandList10> list;
    if (FAILED(commandList->QueryInterface(IID_PPV_ARGS(&list))))
    {
        Fail("ID3D12GraphicsCommandList10 を取得できません（SetProgram / DispatchGraph が使えません）");
        g_Status.Ready = false;
        return;
    }

    const auto toRenderTarget = CD3DX12_RESOURCE_BARRIER::Transition(
        g_Target.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    const auto toShaderResource = CD3DX12_RESOURCE_BARRIER::Transition(
        g_Target.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    list->ResourceBarrier(1, &toRenderTarget);
    g_TargetReadable = false;

    const D3D12_CPU_DESCRIPTOR_HANDLE rtv = g_RtvHeap->GetCPUDescriptorHandleForHeapStart();
    list->ClearRenderTargetView(rtv, kClearColor, 0, nullptr);

    D3D12_SET_PROGRAM_DESC program{};
    program.Type = D3D12_PROGRAM_TYPE_WORK_GRAPH;
    program.WorkGraph.ProgramIdentifier = g_ProgramIdentifier;
    program.WorkGraph.Flags = D3D12_SET_WORK_GRAPH_FLAG_INITIALIZE;
    if (g_BackingMemory)
    {
        program.WorkGraph.BackingMemory.StartAddress = g_BackingMemory->GetGPUVirtualAddress();
        program.WorkGraph.BackingMemory.SizeInBytes = g_Status.BackingMemoryBytes;
    }
    list->SetProgram(&program);

    static const auto start = std::chrono::steady_clock::now();
    const Params params{std::chrono::duration<float>(std::chrono::steady_clock::now() - start).count(), 1.0f, kColumns,
                        kRows};
    list->SetGraphicsRootSignature(g_RootSignature.Get());
    list->SetGraphicsRoot32BitConstants(0, sizeof(Params) / sizeof(UINT), &params, 0);
    const D3D12_VIEWPORT viewport{0.0f, 0.0f, static_cast<float>(kTargetSize), static_cast<float>(kTargetSize), 0.0f,
                                  1.0f};
    const D3D12_RECT scissor{0, 0, static_cast<LONG>(kTargetSize), static_cast<LONG>(kTargetSize)};
    list->RSSetViewports(1, &viewport);
    list->RSSetScissorRects(1, &scissor);
    list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);

    const SeedRecord seed{kColumns * kRows};
    D3D12_DISPATCH_GRAPH_DESC dispatch{};
    dispatch.Mode = D3D12_DISPATCH_MODE_NODE_CPU_INPUT;
    dispatch.NodeCPUInput.EntrypointIndex = g_SeedEntrypointIndex;
    dispatch.NodeCPUInput.NumRecords = 1;
    dispatch.NodeCPUInput.pRecords = &seed;
    dispatch.NodeCPUInput.RecordStrideInBytes = sizeof(SeedRecord);
    list->DispatchGraph(&dispatch);

    list->ResourceBarrier(1, &toShaderResource);
    g_TargetReadable = true;
    ++g_Status.DispatchedFrames;
}

void MeshNodeRenderer::DrawDebug()
{
    const auto& capabilities = GraphicsDevice::GetFeatureCapabilities();
    ImGui::Text("Work Graphs: %s", capabilities.WorkGraphs ? "supported" : "unavailable");
    ImGui::Text("Mesh nodes: %s", capabilities.MeshNodes ? "supported" : "unavailable");

    bool enabled = g_Enabled;
    ImGui::BeginDisabled(!capabilities.MeshNodes);
    if (ImGui::Checkbox("Enable mesh node preview", &enabled))
    {
        SetEnabled(enabled);
    }
    ImGui::EndDisabled();
    if (!capabilities.MeshNodes)
    {
        ImGui::TextWrapped("Start with DX12_MESH_NODES_PREVIEW=1 and enable Developer Mode to query mesh nodes.");
    }

    ImGui::Separator();
    ImGui::Text("State: %s", g_Status.Ready ? "ready" : (g_Status.Error.empty() ? "not initialized" : "failed"));
    if (g_Status.Ready)
    {
        ImGui::Text("Tiles: %u  Backing memory: %llu bytes  Frames: %llu", g_Status.TileCount,
                    g_Status.BackingMemoryBytes, g_Status.DispatchedFrames);
    }
    if (!g_Status.Error.empty())
    {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.45f, 0.35f, 1.0f));
        ImGui::TextWrapped("%s", g_Status.Error.c_str());
        ImGui::PopStyleColor();
    }
    if (g_Status.Ready && g_SrvLease && g_TargetReadable && g_Status.DispatchedFrames > 0)
    {
        const float side = min(ImGui::GetContentRegionAvail().x, static_cast<float>(kTargetSize));
        ImGui::Image(static_cast<ImTextureID>(g_SrvLease->Gpu.ptr), ImVec2(side, side));
    }
}

void MeshNodeRenderer::Shutdown()
{
    g_Enabled = false;
    g_InitAttempted = false;
    g_Status = {};
    g_SrvLease.reset();
    g_RtvHeap.Reset();
    g_Target.Reset();
    g_BackingMemory.Reset();
    g_GraphProperties.Reset();
    g_StateObject.Reset();
    g_RootSignature.Reset();
    g_SeedEntrypointIndex = UINT_MAX;
    g_TargetReadable = true;
    g_PreviewCompiler.IncludeHandler.Reset();
    g_PreviewCompiler.Compiler.Reset();
    g_PreviewCompiler.Utils.Reset();
    if (g_PreviewCompiler.Module)
    {
        FreeLibrary(g_PreviewCompiler.Module);
        g_PreviewCompiler.Module = nullptr;
    }
    g_PreviewCompilerTried = false;
}
