#include "pch.h"
#include "dxccompiler.h"
#include "persistentpsocache.h"
#include "shaderpipelines.h"
#include "graphicsdevice.h"
#include "psomanager.h"
#include "shaderpaths.h"
#include "world.h"
#include "ecs.h"
#include "texturemanager.h"
#include "componentmanager.h"
#include "imguimanager.h"
#include "shaderdescription.h"
#include "raytracing.h"
#include "graphicslog.h"
#include "materialbindings.h"
#include "materialgraphshader.h"
#include <filesystem>
#include <mutex>

unordered_map<string, ComPtr<ID3DBlob>> g_ShaderBlobCache;
std::mutex g_ShaderBlobCacheMutex;

namespace
{
    // shader/hlsl 以下の .hlsl / .hlsli のうち最も新しい更新時刻（起動中 1 回だけ調べる）。
    // ビルド済み .cso はインクルード（.hlsli）の変更を追跡しないことがあり、GpuSceneCommon.hlsli の
    // マテリアル ストライドのような共有定義を変えると、古い .cso の CS / MS が C++ 側と食い違って
    // オブジェクトが描画されなくなる。.cso がこれより古ければ実行時に .hlsl からコンパイルする
    // （DXC の結果は前処理済みソースのハッシュで Data/Cache にキャッシュされる）。
    std::filesystem::file_time_type NewestShaderSourceTime()
    {
        static const std::filesystem::file_time_type newest = [] {
            std::filesystem::file_time_type result{};
            std::error_code error;
            for (std::filesystem::directory_iterator it("shader/hlsl", error), end; !error && it != end;
                 it.increment(error))
            {
                const auto extension = it->path().extension().string();
                if (extension != ".hlsl" && extension != ".hlsli")
                {
                    continue;
                }
                std::error_code timeError;
                const auto time = it->last_write_time(timeError);
                if (!timeError && time > result)
                {
                    result = time;
                }
            }
            return result;
        }();
        return newest;
    }

    bool IsCompiledShaderStale(const std::wstring& csoPath)
    {
        std::error_code error;
        const auto csoTime = std::filesystem::last_write_time(csoPath, error);
        if (error)
        {
            return false; // .cso が無い場合は従来どおりの経路（実行時コンパイル）に任せる
        }
        return NewestShaderSourceTime() > csoTime;
    }

    // VG compute passes share two HLSL files. Match their MSBuild entry points
    // when a compiled blob is missing or older than the shader sources.
    const char* ResolveRuntimeShaderEntry(const std::string& leaf, std::filesystem::path& source)
    {
        if (!leaf.starts_with("VirtualGeometry"))
        {
            return "main";
        }
        constexpr const char* traversal = "VirtualGeometryTraversalCS.hlsl";
        constexpr const char* binning = "VirtualGeometryBinningCS.hlsl";
        struct Variant
        {
            const char* Blob;
            const char* Source;
            const char* Entry;
        };
        static constexpr Variant variants[] = {
            {"VirtualGeometryResetCS.cso", traversal, "Reset"},
            {"VirtualGeometryTraversalCS.cso", traversal, "Traverse"},
            {"VirtualGeometryArgumentsCS.cso", traversal, "BuildArguments"},
            {"VirtualGeometryPartitionCS.cso", traversal, "Partition"},
            {"VirtualGeometryRetestCS.cso", traversal, "Retest"},
            {"VirtualGeometryTemporalArgumentsCS.cso", traversal, "BuildTemporalArguments"},
            {"VirtualGeometryBinsResetCS.cso", binning, "Reset"},
            {"VirtualGeometryBinsCountCS.cso", binning, "Count"},
            {"VirtualGeometryBinsPrefixCS.cso", binning, "Prefix"},
            {"VirtualGeometryBinsScatterCS.cso", binning, "Scatter"},
        };
        for (const auto& variant : variants)
        {
            if (leaf == variant.Blob)
            {
                source.replace_filename(variant.Source);
                return variant.Entry;
            }
        }
        return "main";
    }
} // namespace

bool ShaderPipelines::CreateModelPipeline()
{
    m_ModelRootSignature = m_RootSignature;

    m_ModelPipelineState = nullptr;

    return true;
}

bool ShaderPipelines::CreateSkinningPipeline()
{
    CD3DX12_DESCRIPTOR_RANGE ranges[4];
    ranges[0].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0);
    ranges[1].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 1);
    ranges[2].Init(D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0);
    ranges[3].Init(D3D12_DESCRIPTOR_RANGE_TYPE_CBV, 1, 0, 1);

    CD3DX12_ROOT_PARAMETER rootParams[4];
    rootParams[0].InitAsDescriptorTable(1, &ranges[0], D3D12_SHADER_VISIBILITY_ALL);
    rootParams[1].InitAsDescriptorTable(1, &ranges[1], D3D12_SHADER_VISIBILITY_ALL);
    rootParams[2].InitAsDescriptorTable(1, &ranges[2], D3D12_SHADER_VISIBILITY_ALL);
    rootParams[3].InitAsDescriptorTable(1, &ranges[3], D3D12_SHADER_VISIBILITY_ALL);

    CD3DX12_ROOT_SIGNATURE_DESC rsDesc;
    rsDesc.Init(_countof(rootParams), rootParams, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE);

    ComPtr<ID3DBlob> signature;
    ComPtr<ID3DBlob> error;
    HRESULT hr = D3D12SerializeRootSignature(&rsDesc, D3D_ROOT_SIGNATURE_VERSION_1, &signature, &error);
    if (FAILED(hr))
    {
        Debug::Log("ERROR: D3D12SerializeRootSignature(Skinning) failed\n");
        if (error)
        {
            Debug::Log("%s\n", (char*)error->GetBufferPointer());
        }
        return false;
    }
    hr = PersistentPsoCache::CreateRootSignature(m_Device, 0, signature->GetBufferPointer(), signature->GetBufferSize(),
                                       IID_PPV_ARGS(&m_SkinningRootSignature));
    if (FAILED(hr))
    {
        Debug::Log("ERROR: CreateRootSignature(Skinning) failed\n");
        return false;
    }
    return PsoManager::CreateSkinningPso();
}

bool ShaderPipelines::LoadShaderBlob(const ShaderDescription& resource, bool allowRaytracing)
{
    const char* csoPath = resource.csoPath;
    ID3DBlob** ppBlob = resource.ppBlob;

    if (!csoPath || !ppBlob)
    {
        return false;
    }
    *ppBlob = nullptr;
    // マテリアルごとの専用ピクセルシェーダー（MaterialGraphSpecialization がコンパイル済みのものを返す）
    if (strncmp(csoPath, "mgspec:", 7) == 0)
    {
        return MaterialGraphSpecialization::LoadVirtualShader(csoPath, ppBlob);
    }
    string key = csoPath;
    replace(key.begin(), key.end(), '\\', '/');
    const string leaf = filesystem::path(key).filename().string();
    const bool raytracing = allowRaytracing && Raytracing::IsAvailable();
    const bool modernShaders = raytracing || g_BindlessShaderSettings.Enabled;
    const bool scenePixelShader = leaf.find("PS") != string::npos && modernShaders;
    const bool sceneVertexShader = leaf.find("VS") != string::npos && modernShaders;
    const bool sceneGeometryShader = leaf.find("GS") != string::npos && modernShaders;
    const bool compileModern = scenePixelShader || sceneVertexShader || sceneGeometryShader;
    const string cacheKey = key + (compileModern ? ":DXIL" : "") + (raytracing ? ":DXR" : "") +
                            (g_BindlessShaderSettings.Enabled ? ":Bindless" : "");

    {
        std::lock_guard lock(g_ShaderBlobCacheMutex);
        auto cached = g_ShaderBlobCache.find(cacheKey);
        if (cached != g_ShaderBlobCache.end())
        {
            *ppBlob = cached->second.Get();
            (*ppBlob)->AddRef();
            return true;
        }
    }

    int len = MultiByteToWideChar(CP_UTF8, 0, csoPath, -1, NULL, 0);
    wstring wPath(len, 0);
    MultiByteToWideChar(CP_UTF8, 0, csoPath, -1, &wPath[0], len);

    HRESULT hr = E_FAIL;
    if (compileModern)
    {
        string source = key;
        const auto buildFolder = source.find("/build/");
        if (buildFolder != string::npos)
        {
            source.erase(buildFolder, 6);
        }
        source = filesystem::path(source).replace_extension(".hlsl").string();
        // MeshletOpaquePS is built from the shared GPU-driven material shader.
        if (leaf == "MeshletOpaquePS.cso")
        {
            source = "shader/hlsl/GPUDrivenOpaquePS.hlsl";
        }
        if (filesystem::exists(source))
        {
            const auto sourcePath = filesystem::path(source).wstring();
            const D3D_SHADER_MACRO defines[] = {{"SHADER_RAYTRACING", "1"}, {}};
            ComPtr<ID3DBlob> errors;
            hr = D3DCompileFromFile(sourcePath.c_str(), raytracing ? defines : nullptr,
                                    D3D_COMPILE_STANDARD_FILE_INCLUDE, "main",
                                    scenePixelShader    ? "ps_6_5"
                                    : sceneVertexShader ? "vs_6_5"
                                                        : "gs_6_5",
                                    D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, ppBlob, &errors);
            if (FAILED(hr))
            {
                WriteGraphicsLog("Scene shader compile failed: %s %s\n", source.c_str(),
                                 errors ? static_cast<const char*>(errors->GetBufferPointer()) : "");
                return false;
            }
        }
    }
    // .cso がシェーダー ソースより古いときは、先に .hlsl から実行時コンパイルする（失敗したら .cso を使う）。
    const bool staleCso = FAILED(hr) && IsCompiledShaderStale(wPath);
    if (FAILED(hr) && !staleCso)
    {
        hr = D3DReadFileToBlob(wPath.c_str(), ppBlob);
    }
    if (FAILED(hr))
    {
        // .cso が無い（vcxproj に未登録の新規シェーダーなど）、または古い場合は、同名の .hlsl を実行時にコンパイルする。
        string source = key;
        const auto buildFolder = source.find("/build/");
        if (buildFolder != string::npos)
        {
            source.erase(buildFolder, 6);
        }
        filesystem::path sourcePath(source);
        sourcePath.replace_extension(".hlsl");
        const char* entry = ResolveRuntimeShaderEntry(leaf, sourcePath);
        const size_t psAt = leaf.rfind("PS");
        const size_t vsAt = leaf.rfind("VS");
        const size_t csAt = leaf.rfind("CS");
        const char* target = nullptr;
        size_t best = 0;
        auto consider = [&](size_t at, const char* stage) {
            if (at != string::npos && (!target || at > best))
            {
                best = at;
                target = stage;
            }
        };
        consider(psAt, "ps_6_5");
        consider(vsAt, "vs_6_5");
        consider(csAt, "cs_6_5");
        consider(leaf.rfind("MS"), "ms_6_5"); // メッシュシェーダー（MeshletMS / VirtualGeometryMS）
        consider(leaf.rfind("AS"), "as_6_5");
        if (target && filesystem::exists(sourcePath))
        {
            ComPtr<ID3DBlob> errors;
            hr = D3DCompileFromFile(sourcePath.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE, entry, target,
                                    D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, ppBlob, &errors);
            if (FAILED(hr))
            {
                WriteGraphicsLog("Runtime shader compile failed: %s [%s] %s\n", sourcePath.string().c_str(), entry,
                                 errors ? static_cast<const char*>(errors->GetBufferPointer()) : "");
            }
            else if (staleCso)
            {
                WriteGraphicsLog("Shader: %s is older than shader sources; compiled %s at runtime\n", csoPath,
                                 sourcePath.string().c_str());
            }
        }
    }
    if (FAILED(hr) && staleCso)
    {
        hr = D3DReadFileToBlob(wPath.c_str(), ppBlob);
    }
    if (FAILED(hr))
    {
        char buf[256];
        sprintf_s(buf, "ERROR: Failed to load shader: %s (HRESULT: 0x%08X)\n", csoPath, hr);
        Debug::Log("%s", buf);
        return false;
    }

    {
        std::lock_guard lock(g_ShaderBlobCacheMutex);
        g_ShaderBlobCache.emplace(cacheKey, *ppBlob);
    }
    return true;
}

bool ShaderPipelines::CreateVertexShader(const ShaderDescription& resource)
{
    ShaderDescription shaderResource = resource;
    shaderResource.csoPath = resource.vsPath;
    return LoadShaderBlob(shaderResource);
}

bool ShaderPipelines::CreatePixelShader(const ShaderDescription& resource)
{
    ShaderDescription shaderResource = resource;
    shaderResource.csoPath = resource.psPath;
    return LoadShaderBlob(shaderResource);
}

static void ShaderLogToFile(const char* msg)
{
    FILE* fp = nullptr;
    fopen_s(&fp, "Data/Logs/init_log.txt", "a");
    if (fp)
    {
        fprintf(fp, "%s", msg);
        fclose(fp);
    }
}

bool ShaderPipelines::CreatePostProcessPipeline()
{
    ShaderLogToFile("PP: setup ranges\n");
    CD3DX12_DESCRIPTOR_RANGE ranges[19];
    ranges[0].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 5, 0);
    ranges[1].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 6);
    ranges[2].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 7);
    ranges[3].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 8);
    ranges[4].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 9);
    ranges[5].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 10);
    ranges[6].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 12);
    ranges[7].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 13);
    ranges[8].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 14);
    ranges[9].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 15);
    ranges[10].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 16);
    ranges[11].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 17);

    ranges[12].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 31);
    ranges[13].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 32);
    ranges[14].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 33);
    ranges[15].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 35);
    ranges[16].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 36);
    ranges[17].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 40); // 大気のスカイビュー LUT（散乱、透過率）
    ranges[18].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 42); // LTC 行列、LTC 振幅 / DFG
    // 26 の続き：遠景の大気のかすみ（3D LUT、t40 space1）。AtmosphereLut のエンジンヒープで 3 番目に並ぶ。
    CD3DX12_DESCRIPTOR_RANGE atmosphereLutRanges[2] = {ranges[17], {}};
    atmosphereLutRanges[1].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 40, 1);
    // 38：MegaLights M7 のライトのテクスチャ（エンジンのテクスチャ SRV 512 個、t0 space5）
    CD3DX12_DESCRIPTOR_RANGE megaLightTextures;
    megaLightTextures.Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 512, 0, 5);
    // 39：マテリアル対応の DXR 影レイが読む表（ガラス表と同じ：t0 space12 メッシュ情報 / t1〜 space12 頂点 /
    //     space13 インデックス / space14 ベーステクスチャ）。DeferredLightingPS（RP_RAY_SHADOW_MATERIALS）が使う
    CD3DX12_DESCRIPTOR_RANGE shadowMaterialRanges[4];
    shadowMaterialRanges[0].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 12);
    shadowMaterialRanges[1].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, g_kGLASS_MAX_MESHES, 1, 12);
    shadowMaterialRanges[2].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, g_kGLASS_MAX_MESHES, 0, 13);
    shadowMaterialRanges[3].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, g_kGLASS_MAX_MESHES, 0, 14);
    CD3DX12_ROOT_PARAMETER params[41];
    params[0].InitAsDescriptorTable(1, &ranges[0], D3D12_SHADER_VISIBILITY_PIXEL);
    params[1].InitAsConstantBufferView(0, 0, D3D12_SHADER_VISIBILITY_PIXEL);
    params[2].InitAsConstantBufferView(1, 0, D3D12_SHADER_VISIBILITY_PIXEL);
    params[3].InitAsDescriptorTable(1, &ranges[1], D3D12_SHADER_VISIBILITY_PIXEL);
    params[4].InitAsDescriptorTable(1, &ranges[2], D3D12_SHADER_VISIBILITY_PIXEL);
    params[5].InitAsConstantBufferView(3, 0, D3D12_SHADER_VISIBILITY_PIXEL);
    params[6].InitAsConstantBufferView(2, 0, D3D12_SHADER_VISIBILITY_PIXEL);
    params[7].InitAsDescriptorTable(1, &ranges[3], D3D12_SHADER_VISIBILITY_PIXEL);
    params[8].InitAsDescriptorTable(1, &ranges[4], D3D12_SHADER_VISIBILITY_PIXEL);
    params[9].InitAsDescriptorTable(1, &ranges[5], D3D12_SHADER_VISIBILITY_PIXEL);
    params[10].InitAsShaderResourceView(11, 0, D3D12_SHADER_VISIBILITY_PIXEL);
    params[11].InitAsDescriptorTable(1, &ranges[6], D3D12_SHADER_VISIBILITY_PIXEL);
    params[12].InitAsDescriptorTable(1, &ranges[7], D3D12_SHADER_VISIBILITY_PIXEL);
    params[13].InitAsDescriptorTable(1, &ranges[8], D3D12_SHADER_VISIBILITY_PIXEL);
    params[14].InitAsShaderResourceView(24, 0, D3D12_SHADER_VISIBILITY_PIXEL);
    params[15].InitAsDescriptorTable(1, &ranges[9], D3D12_SHADER_VISIBILITY_PIXEL);
    params[16].InitAsDescriptorTable(1, &ranges[10], D3D12_SHADER_VISIBILITY_PIXEL);
    params[17].InitAsShaderResourceView(25, 0, D3D12_SHADER_VISIBILITY_PIXEL);
    params[18].InitAsConstantBufferView(5, 0, D3D12_SHADER_VISIBILITY_PIXEL);
    params[19].InitAsDescriptorTable(1, &ranges[11], D3D12_SHADER_VISIBILITY_PIXEL);

    params[20].InitAsDescriptorTable(1, &ranges[12], D3D12_SHADER_VISIBILITY_PIXEL);
    params[21].InitAsDescriptorTable(1, &ranges[13], D3D12_SHADER_VISIBILITY_PIXEL);
    params[22].InitAsConstantBufferView(9, 0, D3D12_SHADER_VISIBILITY_PIXEL);
    params[23].InitAsDescriptorTable(1, &ranges[14], D3D12_SHADER_VISIBILITY_PIXEL);
    params[24].InitAsDescriptorTable(1, &ranges[15], D3D12_SHADER_VISIBILITY_PIXEL);
    params[25].InitAsDescriptorTable(1, &ranges[16], D3D12_SHADER_VISIBILITY_PIXEL);
    params[26].InitAsDescriptorTable(_countof(atmosphereLutRanges), atmosphereLutRanges, D3D12_SHADER_VISIBILITY_PIXEL);
    params[27].InitAsDescriptorTable(1, &ranges[18], D3D12_SHADER_VISIBILITY_PIXEL);
    // 多数のライトの遅延描画（MegaLights、DeferredLightingPS）
    //   M1: ライトバッファ / セル / セル内ライト / グリッド定数
    params[28].InitAsShaderResourceView(44, 0, D3D12_SHADER_VISIBILITY_PIXEL);
    params[29].InitAsShaderResourceView(45, 0, D3D12_SHADER_VISIBILITY_PIXEL);
    params[30].InitAsShaderResourceView(46, 0, D3D12_SHADER_VISIBILITY_PIXEL);
    params[31].InitAsConstantBufferView(10, 0, D3D12_SHADER_VISIBILITY_PIXEL);
    //   M2: サンプル / 累積（検証・ピクセルシェーダーから書く）/ リファレンス（検証）
    params[32].InitAsShaderResourceView(47, 0, D3D12_SHADER_VISIBILITY_PIXEL);
    params[33].InitAsUnorderedAccessView(1, 0, D3D12_SHADER_VISIBILITY_PIXEL);
    params[34].InitAsShaderResourceView(48, 0, D3D12_SHADER_VISIBILITY_PIXEL);
    //   M3: ML6 の生の結果（MegaLightsShadePS が書く）/ デノイズ済み
    params[35].InitAsUnorderedAccessView(2, 0, D3D12_SHADER_VISIBILITY_PIXEL);
    params[36].InitAsShaderResourceView(49, 0, D3D12_SHADER_VISIBILITY_PIXEL);
    //   M4: 可視ライトハッシュ（デバッグ表示用）
    params[37].InitAsShaderResourceView(50, 0, D3D12_SHADER_VISIBILITY_PIXEL);
    params[38].InitAsDescriptorTable(1, &megaLightTextures, D3D12_SHADER_VISIBILITY_PIXEL);
    params[39].InitAsDescriptorTable(_countof(shadowMaterialRanges), shadowMaterialRanges,
                                     D3D12_SHADER_VISIBILITY_PIXEL);
    CD3DX12_DESCRIPTOR_RANGE cloudSun(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 37);
    params[40].InitAsDescriptorTable(1, &cloudSun, D3D12_SHADER_VISIBILITY_PIXEL);
    CD3DX12_STATIC_SAMPLER_DESC samplers[4]{};
    // 画面空間のポスト処理は隣接画素を読むため、WRAP だと端で反対側の画素が混ざる。CLAMP にする。
    samplers[0] = CD3DX12_STATIC_SAMPLER_DESC(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                                              D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP);

    samplers[1] = CD3DX12_STATIC_SAMPLER_DESC(1, D3D12_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT,
                                              D3D12_TEXTURE_ADDRESS_MODE_BORDER, D3D12_TEXTURE_ADDRESS_MODE_BORDER,
                                              D3D12_TEXTURE_ADDRESS_MODE_BORDER, 0.0f, 1,
                                              D3D12_COMPARISON_FUNC_LESS_EQUAL, D3D12_STATIC_BORDER_COLOR_OPAQUE_WHITE);
    samplers[2] = CD3DX12_STATIC_SAMPLER_DESC(3, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_WRAP,
                                              D3D12_TEXTURE_ADDRESS_MODE_WRAP, D3D12_TEXTURE_ADDRESS_MODE_WRAP);
    samplers[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    samplers[3] = CD3DX12_STATIC_SAMPLER_DESC(4, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                                              D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP);
    samplers[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    CD3DX12_ROOT_SIGNATURE_DESC rsDesc(_countof(params), params, _countof(samplers), samplers,
                                       D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT);

    ComPtr<ID3DBlob> rsBlob, errBlob;
    ShaderLogToFile("PP: serialize root sig\n");
    HRESULT hr = D3D12SerializeRootSignature(&rsDesc, D3D_ROOT_SIGNATURE_VERSION_1, &rsBlob, &errBlob);
    if (FAILED(hr))
    {
        ShaderLogToFile("PP: FAIL SerializeRootSig\n");
        if (errBlob)
        {
            ShaderLogToFile((const char*)errBlob->GetBufferPointer());
        }
        return false;
    }
    ShaderLogToFile("PP: create root sig\n");
    hr = PersistentPsoCache::CreateRootSignature(m_Device, 0, rsBlob->GetBufferPointer(), rsBlob->GetBufferSize(),
                                       IID_PPV_ARGS(&m_PostProcessRootSignature));
    if (FAILED(hr))
    {
        ShaderLogToFile("PP: FAIL CreateRootSig\n");
        return false;
    }

    auto cbHeapProps = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_UPLOAD);
    auto cbDesc = CD3DX12_RESOURCE_DESC::Buffer(g_kPP_CB_ALIGNED_SIZE * g_kPP_CB_SLOTS_PER_FRAME * g_kFRAME_COUNT);
    ShaderLogToFile("PP: create PP CB\n");
    hr = m_Device->CreateCommittedResource(&cbHeapProps, D3D12_HEAP_FLAG_NONE, &cbDesc,
                                           D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                           IID_PPV_ARGS(&m_PostProcessConstantBuffer));
    if (FAILED(hr))
    {
        ShaderLogToFile("PP: FAIL PP CB\n");
        return false;
    }
    m_PostProcessConstantBuffer->Map(0, nullptr, reinterpret_cast<void**>(&m_pPostProcessCbvDataBegin));

    auto lightCbDesc = CD3DX12_RESOURCE_DESC::Buffer(g_kLIGHT_CB_ALIGNED_SIZE * g_kFRAME_COUNT);
    ShaderLogToFile("PP: create Light CB\n");
    hr = m_Device->CreateCommittedResource(&cbHeapProps, D3D12_HEAP_FLAG_NONE, &lightCbDesc,
                                           D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                           IID_PPV_ARGS(&m_LightConstantBuffer));
    if (FAILED(hr))
    {
        ShaderLogToFile("PP: FAIL Light CB\n");
        return false;
    }
    m_LightConstantBuffer->Map(0, nullptr, &m_pLightCbvDataBegin);

    ShaderLogToFile("PP: create PBR CB\n");
    // エンティティごとのスロットは MaterialBindings::SetMaterial で必要に応じて広げる
    if (!MaterialBindings::CreatePBRConstantBuffer())
    {
        ShaderLogToFile("PP: FAIL PBR CB\n");
        return false;
    }

    ShaderLogToFile("PP: create upscale root sig\n");
    {
        CD3DX12_DESCRIPTOR_RANGE upscaleRange[2];
        upscaleRange[0].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0);
        upscaleRange[1].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 1);

        CD3DX12_ROOT_PARAMETER upscaleParams[3];
        upscaleParams[0].InitAsDescriptorTable(1, &upscaleRange[0], D3D12_SHADER_VISIBILITY_PIXEL);
        upscaleParams[1].InitAsDescriptorTable(1, &upscaleRange[1], D3D12_SHADER_VISIBILITY_PIXEL);
        upscaleParams[2].InitAsConstantBufferView(0, 0, D3D12_SHADER_VISIBILITY_PIXEL);

        CD3DX12_STATIC_SAMPLER_DESC upscaleSampler(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                                                   D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP);
        CD3DX12_ROOT_SIGNATURE_DESC upscaleRsDesc(_countof(upscaleParams), upscaleParams, 1, &upscaleSampler,
                                                  D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT);

        ComPtr<ID3DBlob> rsBlob, errBlob;
        HRESULT hr = D3D12SerializeRootSignature(&upscaleRsDesc, D3D_ROOT_SIGNATURE_VERSION_1, &rsBlob, &errBlob);
        if (FAILED(hr))
        {
            ShaderLogToFile("PP: FAIL SerializeUpscaleRootSig\n");
            if (errBlob)
            {
                ShaderLogToFile((const char*)errBlob->GetBufferPointer());
            }
            return false;
        }
        hr = PersistentPsoCache::CreateRootSignature(m_Device, 0, rsBlob->GetBufferPointer(), rsBlob->GetBufferSize(),
                                           IID_PPV_ARGS(&m_UpscaleRootSignature));
        if (FAILED(hr))
        {
            ShaderLogToFile("PP: FAIL CreateUpscaleRootSig\n");
            return false;
        }
    }

    ShaderLogToFile("PP: create AA root sig\n");
    {
        CD3DX12_DESCRIPTOR_RANGE aaRange[5];
        aaRange[0].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0);
        aaRange[1].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 1);
        aaRange[2].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 2);
        aaRange[3].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 3);
        aaRange[4].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 4);

        CD3DX12_ROOT_PARAMETER aaParams[7];
        aaParams[0].InitAsConstantBufferView(0, 0, D3D12_SHADER_VISIBILITY_PIXEL);
        aaParams[1].InitAsDescriptorTable(1, &aaRange[0], D3D12_SHADER_VISIBILITY_PIXEL);
        aaParams[2].InitAsDescriptorTable(1, &aaRange[1], D3D12_SHADER_VISIBILITY_PIXEL);
        aaParams[3].InitAsDescriptorTable(1, &aaRange[2], D3D12_SHADER_VISIBILITY_PIXEL);
        aaParams[4].InitAsConstants(21, 4, 0, D3D12_SHADER_VISIBILITY_PIXEL);
        aaParams[5].InitAsDescriptorTable(1, &aaRange[3], D3D12_SHADER_VISIBILITY_PIXEL);
        aaParams[6].InitAsDescriptorTable(1, &aaRange[4], D3D12_SHADER_VISIBILITY_PIXEL);

        CD3DX12_STATIC_SAMPLER_DESC aaSampler(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                                              D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP);
        CD3DX12_ROOT_SIGNATURE_DESC aaRsDesc(_countof(aaParams), aaParams, 1, &aaSampler,
                                             D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT);

        ComPtr<ID3DBlob> rsBlob, errBlob;
        HRESULT hr = D3D12SerializeRootSignature(&aaRsDesc, D3D_ROOT_SIGNATURE_VERSION_1, &rsBlob, &errBlob);
        if (FAILED(hr))
        {
            ShaderLogToFile("PP: FAIL SerializeAaRootSig\n");
            if (errBlob)
            {
                ShaderLogToFile((const char*)errBlob->GetBufferPointer());
            }
            return false;
        }
        hr = PersistentPsoCache::CreateRootSignature(m_Device, 0, rsBlob->GetBufferPointer(), rsBlob->GetBufferSize(),
                                           IID_PPV_ARGS(&m_AaRootSignature));
        if (FAILED(hr))
        {
            ShaderLogToFile("PP: FAIL CreateAaRootSig\n");
            return false;
        }
    }

    ShaderLogToFile("PP: create PSOs\n");
    if (!PsoManager::CreatePostProcessPipelines())
    {
        ShaderLogToFile("PP: FAIL CreatePostProcessPipelines\n");
        return false;
    }
    if (!PsoManager::CreateAtmospherePso())
    {
        ShaderLogToFile("PP: FAIL CreateAtmospherePso\n");
        return false;
    }
    if (!PsoManager::CreateUpscalePso())
    {
        ShaderLogToFile("PP: FAIL CreateUpscalePso\n");
        return false;
    }
    if (!PsoManager::CreateUpscaleDepthPso())
    {
        ShaderLogToFile("PP: FAIL CreateUpscaleDepthPso\n");
        return false;
    }
    if (!PsoManager::CreateAaPsos())
    {
        ShaderLogToFile("PP: FAIL CreateAaPsos\n");
        return false;
    }
    if (!PsoManager::CreateVelocityPso())
    {
        ShaderLogToFile("PP: FAIL CreateVelocityPso\n");
        return false;
    }
    if (!PsoManager::CreateVelocityGeometryPso())
    {
        ShaderLogToFile("PP: FAIL CreateVelocityGeometryPso\n");
        return false;
    }
    ShaderLogToFile("PP: done\n");
    return true;
}
