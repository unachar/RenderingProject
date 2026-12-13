#pragma once

#include <windows.h>
#include <d3dcompiler.h>
#include <dxcapi.h>
#include <wrl.h>

#include <chrono>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>
#include "dxcshadercache.h"
#include "dxccompilerpolicy.h"
#include "dxcshaderwarmup.h"
#include "rendering/graphicslog.h"

#pragma comment(lib, "dxcompiler.lib")

using Microsoft::WRL::ComPtr;

// デバイス作成後、シェーダーをコンパイルする前に設定する。
// 引数にも含めることで、従来経路と Bindless のキャッシュを分離する。
struct BindlessShaderSettings
{
    bool Enabled = false;
    UINT TextureHeapBase = 0;
};

inline BindlessShaderSettings g_BindlessShaderSettings;

struct CompilerState
{
    ComPtr<IDxcUtils> Utils;
    ComPtr<IDxcCompiler3> Compiler;
    ComPtr<IDxcIncludeHandler> IncludeHandler;
    HRESULT Status = E_FAIL;

    CompilerState()
    {
        Status = DxcCreateInstance(CLSID_DxcUtils, IID_PPV_ARGS(&Utils));
        if (FAILED(Status))
        {
            return;
        }

        Status = DxcCreateInstance(CLSID_DxcCompiler, IID_PPV_ARGS(&Compiler));
        if (FAILED(Status))
        {
            return;
        }

        Status = Utils->CreateDefaultIncludeHandler(&IncludeHandler);
    }
};

inline CompilerState& GetCompilerState()
{
    thread_local CompilerState state;
    return state;
}

inline wstring ToWide(const char* text)
{
    if (!text)
    {
        return {};
    }

    const int length = MultiByteToWideChar(CP_UTF8, 0, text, -1, nullptr, 0);
    if (length <= 1)
    {
        return {};
    }

    wstring output(static_cast<size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text, -1, output.data(), length);
    output.pop_back();
    return output;
}

inline wstring PromoteLegacyProfile(const char* target)
{
    wstring profile = ToWide(target);
    const size_t legacyMarker = profile.find(L"_5_");
    if (legacyMarker != wstring::npos)
    {
        const size_t stageEnd = profile.find(L'_');
        if (stageEnd != wstring::npos)
        {
            profile = profile.substr(0, stageEnd + 1) + L"6_0";
        }
    }
    return profile;
}

inline HRESULT CreateLegacyBlob(const void* data, SIZE_T size, ID3DBlob** output)
{
    if (!output)
    {
        return E_POINTER;
    }
    *output = nullptr;

    ComPtr<ID3DBlob> blob;
    HRESULT result = D3DCreateBlob(size, &blob);
    if (FAILED(result))
    {
        return result;
    }

    if (size > 0 && data)
    {
        memcpy(blob->GetBufferPointer(), data, size);
    }
    *output = blob.Detach();
    return S_OK;
}

inline void SetDiagnosticBlob(const string& diagnostics, ID3DBlob** output)
{
    if (!output)
    {
        return;
    }
    *output = nullptr;

    if (diagnostics.empty())
    {
        return;
    }

    ComPtr<ID3DBlob> blob;
    if (FAILED(D3DCreateBlob(diagnostics.size() + 1, &blob)))
    {
        return;
    }

    memcpy(blob->GetBufferPointer(), diagnostics.c_str(), diagnostics.size() + 1);
    *output = blob.Detach();
}

inline void AddArgument(vector<wstring>& storage, const wchar_t* value)
{
    storage.emplace_back(value);
}

inline void AddArgument(vector<wstring>& storage, const wstring& value)
{
    storage.emplace_back(value);
}

inline bool DxcRuntimeCompilerIsAvailable()
{
    return SUCCEEDED(GetCompilerState().Status);
}

// 起動時間の記録（DX12_STARTUP_TIMING=1）用に、引数一式から "-E" と "-T" の値を取り出す。
inline wstring DxcArgumentValue(const vector<wstring>& argumentStorage, const wchar_t* option)
{
    for (size_t i = 0; i + 1 < argumentStorage.size(); ++i)
    {
        if (argumentStorage[i] == option)
        {
            return argumentStorage[i + 1];
        }
    }
    return {};
}

// argumentStorage[0] はソースファイル名。DXC ディスクキャッシュ（DxcShaderCache）を引き、
// 無ければコンパイルして保存する。スレッドごとのコンパイラを使うので、どのスレッドからでも呼べる。
inline HRESULT DxcCompileWithArguments(const vector<wstring>& argumentStorage, ID3DBlob** code,
                                       ID3DBlob** errorMessages)
{
    // 起動時のローディング画面が「裏でコンパイル中か」を判定できるよう、実行中の数を数える。
    struct CompileInFlightScope
    {
        CompileInFlightScope()
        {
            DxcShaderWarmup::BeginCompile();
        }
        ~CompileInFlightScope()
        {
            DxcShaderWarmup::EndCompile();
        }
    } inFlight;
    if (code)
    {
        *code = nullptr;
    }
    if (errorMessages)
    {
        *errorMessages = nullptr;
    }
    if (argumentStorage.empty() || !code)
    {
        SetDiagnosticBlob("DXC: invalid compile arguments.\n", errorMessages);
        return E_INVALIDARG;
    }

    CompilerState& state = GetCompilerState();
    if (FAILED(state.Status) || !state.Utils || !state.Compiler || !state.IncludeHandler)
    {
        SetDiagnosticBlob("DXC: failed to initialize IDxcUtils/IDxcCompiler3.\n", errorMessages);
        return FAILED(state.Status) ? state.Status : E_FAIL;
    }

    const auto startTime = chrono::steady_clock::now();
    auto logTiming = [&](const char* outcome) {
        if (IsStartupTimingEnabled())
        {
            const double milliseconds =
                chrono::duration<double, milli>(chrono::steady_clock::now() - startTime).count();
            WriteGraphicsLog("DXC %s %.1f ms %ls %ls %ls\n", outcome, milliseconds, argumentStorage.front().c_str(),
                             DxcArgumentValue(argumentStorage, L"-E").c_str(),
                             DxcArgumentValue(argumentStorage, L"-T").c_str());
        }
    };

    ComPtr<IDxcBlobEncoding> source;
    HRESULT result = state.Utils->LoadFile(argumentStorage.front().c_str(), nullptr, &source);
    if (FAILED(result) || !source)
    {
        SetDiagnosticBlob("DXC: failed to load the HLSL source file.\n", errorMessages);
        return FAILED(result) ? result : E_FAIL;
    }

    DxcBuffer sourceBuffer{};
    sourceBuffer.Ptr = source->GetBufferPointer();
    sourceBuffer.Size = source->GetBufferSize();
    sourceBuffer.Encoding = DXC_CP_UTF8;

    BOOL encodingKnown = FALSE;
    UINT32 codePage = DXC_CP_UTF8;
    if (SUCCEEDED(source->GetEncoding(&encodingKnown, &codePage)) && encodingKnown)
    {
        sourceBuffer.Encoding = codePage;
    }

    vector<LPCWSTR> arguments;
    arguments.reserve(argumentStorage.size());
    for (const wstring& argument : argumentStorage)
    {
        arguments.push_back(argument.c_str());
    }

    const auto cachePath =
        DxcShaderCache::CachePath(state.Compiler.Get(), state.IncludeHandler.Get(), sourceBuffer, arguments);
    vector<char> cachedObject;
    string cachedDiagnostics;
    if (DxcShaderCache::Load(cachePath, cachedObject, cachedDiagnostics))
    {
        SetDiagnosticBlob(cachedDiagnostics, errorMessages);
        logTiming("cache-hit");
        return CreateLegacyBlob(cachedObject.data(), cachedObject.size(), code);
    }

    ComPtr<IDxcResult> compileResult;
    result = state.Compiler->Compile(&sourceBuffer, arguments.data(), static_cast<UINT32>(arguments.size()),
                                     state.IncludeHandler.Get(), IID_PPV_ARGS(&compileResult));
    if (FAILED(result) || !compileResult)
    {
        SetDiagnosticBlob("DXC: IDxcCompiler3::Compile failed.\n", errorMessages);
        return FAILED(result) ? result : E_FAIL;
    }

    string diagnostics;
    ComPtr<IDxcBlobUtf8> diagnosticsBlob;
    if (SUCCEEDED(compileResult->GetOutput(DXC_OUT_ERRORS, IID_PPV_ARGS(&diagnosticsBlob), nullptr)) &&
        diagnosticsBlob && diagnosticsBlob->GetStringLength() > 0)
    {
        diagnostics.assign(diagnosticsBlob->GetStringPointer(), diagnosticsBlob->GetStringLength());
    }
    SetDiagnosticBlob(diagnostics, errorMessages);

    HRESULT compileStatus = E_FAIL;
    result = compileResult->GetStatus(&compileStatus);
    if (FAILED(result))
    {
        return result;
    }
    if (FAILED(compileStatus))
    {
        logTiming("failed");
        return compileStatus;
    }

    ComPtr<IDxcBlob> object;
    result = compileResult->GetOutput(DXC_OUT_OBJECT, IID_PPV_ARGS(&object), nullptr);
    if (FAILED(result) || !object)
    {
        if (diagnostics.empty())
        {
            SetDiagnosticBlob("DXC: compilation succeeded but no DXIL object was produced.\n", errorMessages);
        }
        return FAILED(result) ? result : E_FAIL;
    }

    DxcShaderCache::Store(cachePath, object->GetBufferPointer(), object->GetBufferSize(), diagnostics);
    logTiming("compiled");
    return CreateLegacyBlob(object->GetBufferPointer(), object->GetBufferSize(), code);
}

inline HRESULT WINAPI DxcCompileFromFileCompat(LPCWSTR fileName, const D3D_SHADER_MACRO* defines,
                                               ID3DInclude* includeHandler, LPCSTR entryPoint, LPCSTR target,
                                               UINT flags1, UINT, ID3DBlob** code, ID3DBlob** errorMessages)
{

    if (code)
    {
        *code = nullptr;
    }
    if (errorMessages)
    {
        *errorMessages = nullptr;
    }
    if (!fileName || !entryPoint || !target || !code)
    {
        SetDiagnosticBlob("DXC: invalid compile arguments.\n", errorMessages);
        return E_INVALIDARG;
    }

    if (includeHandler && includeHandler != D3D_COMPILE_STANDARD_FILE_INCLUDE)
    {
        SetDiagnosticBlob("DXC: custom ID3DInclude handlers are not supported by the compatibility adapter.\n",
                          errorMessages);
        return E_NOTIMPL;
    }

    const wstring wideEntryPoint = ToWide(entryPoint);
    wstring wideTarget = PromoteLegacyProfile(target);
    // lib_6_x（DXR ライブラリ）：[shader] の付いた関数だけを書き出す。SER など 6.9 以上の機能を使うため、
    // バインドレス時の _6_6 への読み替えも行わない（lib_6_9 以上は ResourceDescriptorHeap を使える）。
    const bool library = wideTarget.rfind(L"lib_", 0) == 0;
    if (g_BindlessShaderSettings.Enabled && !library)
    {
        // Bindless needs at least SM 6.6. Only promote 6.0..6.5; never downgrade 6.10+.
        const size_t model = wideTarget.find(L"_6_");
        if (model != wstring::npos && wideTarget.size() == model + 4 &&
            wideTarget.back() >= L'0' && wideTarget.back() < L'6')
        {
            wideTarget.back() = L'6';
        }
    }

    vector<wstring> argumentStorage;
    argumentStorage.reserve(32);
    AddArgument(argumentStorage, fileName);
    if (library)
    {
        AddArgument(argumentStorage, L"-default-linkage");
        AddArgument(argumentStorage, L"internal");
    }
    else
    {
        AddArgument(argumentStorage, L"-E");
        AddArgument(argumentStorage, wideEntryPoint);
    }
    AddArgument(argumentStorage, L"-T");
    AddArgument(argumentStorage, wideTarget);
    AddArgument(argumentStorage, L"-HV");
    AddArgument(argumentStorage, L"2021");
    if (g_BindlessShaderSettings.Enabled)
    {
        AddArgument(argumentStorage, L"-D");
        AddArgument(argumentStorage, L"RP_BINDLESS=1");
        AddArgument(argumentStorage, L"-D");
        AddArgument(argumentStorage,
                    L"RP_TEXTURE_HEAP_BASE=" + std::to_wstring(g_BindlessShaderSettings.TextureHeapBase));
    }

    const filesystem::path sourcePath(fileName);
    // RTXDI headers use SDK-root-relative includes (Rtxdi/...).
    AddArgument(argumentStorage, L"-I");
    AddArgument(argumentStorage, L"External/RTXDI/Include");
    if (!sourcePath.parent_path().empty())
    {
        AddArgument(argumentStorage, L"-I");
        AddArgument(argumentStorage, sourcePath.parent_path().wstring());
    }

    AddArgument(argumentStorage, (flags1 & D3DCOMPILE_PACK_MATRIX_ROW_MAJOR) != 0 ? L"-Zpr" : L"-Zpc");

    if ((flags1 & D3DCOMPILE_DEBUG) != 0)
    {
        AddArgument(argumentStorage, L"-Zi");
        AddArgument(argumentStorage, L"-Qembed_debug");
    }

    DxcCompilerPolicy::AppendReflectionArguments(argumentStorage, flags1,
                                                DxcCompilerPolicy::KeepReflectionRequested());

    if ((flags1 & D3DCOMPILE_SKIP_OPTIMIZATION) != 0)
    {
        AddArgument(argumentStorage, L"-Od");
    }
    else
    {
        const UINT optimizationLevel = flags1 & D3DCOMPILE_OPTIMIZATION_LEVEL3;
        if (optimizationLevel == D3DCOMPILE_OPTIMIZATION_LEVEL0)
        {
            AddArgument(argumentStorage, L"-O0");
        }
        else if (optimizationLevel == D3DCOMPILE_OPTIMIZATION_LEVEL2)
        {
            AddArgument(argumentStorage, L"-O2");
        }
        else if (optimizationLevel == D3DCOMPILE_OPTIMIZATION_LEVEL3)
        {
            AddArgument(argumentStorage, L"-O3");
        }
        else
        {
            AddArgument(argumentStorage, L"-O1");
        }
    }

    if ((flags1 & D3DCOMPILE_WARNINGS_ARE_ERRORS) != 0)
    {
        AddArgument(argumentStorage, L"-WX");
    }
    if ((flags1 & D3DCOMPILE_ENABLE_STRICTNESS) != 0)
    {
        AddArgument(argumentStorage, L"-Ges");
    }
    if ((flags1 & D3DCOMPILE_IEEE_STRICTNESS) != 0)
    {
        AddArgument(argumentStorage, L"-Gis");
    }
    if ((flags1 & D3DCOMPILE_ALL_RESOURCES_BOUND) != 0)
    {
        AddArgument(argumentStorage, L"-all_resources_bound");
    }
    if ((flags1 & D3DCOMPILE_ENABLE_UNBOUNDED_DESCRIPTOR_TABLES) != 0)
    {
        AddArgument(argumentStorage, L"-enable_unbounded_descriptor_tables");
    }

    if (defines)
    {
        for (const D3D_SHADER_MACRO* define = defines; define->Name; ++define)
        {
            wstring definition = ToWide(define->Name);
            if (define->Definition && define->Definition[0] != '\0')
            {
                definition += L"=";
                definition += ToWide(define->Definition);
            }
            AddArgument(argumentStorage, L"-D");
            AddArgument(argumentStorage, definition);
        }
    }

    // 起動時の先行コンパイル（DxcShaderWarmup）が同じ要求を受け持っていれば、その結果を使う。
    const uint64_t warmupKey = DxcShaderWarmup::RequestKey(argumentStorage);
    DxcShaderWarmup::RecordRequest(warmupKey, argumentStorage);
    HRESULT warmupResult = E_FAIL;
    if (DxcShaderWarmup::TryTakeResult(warmupKey, code, errorMessages, warmupResult))
    {
        return warmupResult;
    }
    return DxcCompileWithArguments(argumentStorage, code, errorMessages);
}

// 既存のコードの D3DCompileFromFile を DXC 経由（キャッシュ・先行コンパイル付き）に置き換える。
#if defined(RENDERINGPROJECT_USE_DXC) && RENDERINGPROJECT_USE_DXC
#define D3DCompileFromFile DxcCompileFromFileCompat
#endif
