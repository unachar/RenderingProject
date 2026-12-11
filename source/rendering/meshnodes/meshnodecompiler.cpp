#include "pch.h"
#include "dxccompiler.h"
#include "meshnodecompiler.h"
#include "graphicslog.h"
#include <mutex>

using Microsoft::WRL::ComPtr;

namespace
{
    constexpr wchar_t kPreviewDxcPath[] = L"packages/MeshNodesPreview/DXC/bin/x64/dxcompiler.dll";

    struct PreviewCompiler
    {
        HMODULE Module = nullptr;
        ComPtr<IDxcUtils> Utils;
        ComPtr<IDxcCompiler3> Compiler;
        ComPtr<IDxcIncludeHandler> IncludeHandler;
        bool Tried = false;
        std::string Error;
    };

    std::mutex g_Mutex;
    PreviewCompiler g_Compiler;

    // g_Mutex を持った状態で呼ぶ
    bool EnsureLoaded(std::string& error)
    {
        if (g_Compiler.Compiler)
        {
            return true;
        }
        if (g_Compiler.Tried)
        {
            error = g_Compiler.Error;
            return false;
        }
        g_Compiler.Tried = true;
        g_Compiler.Module = LoadLibraryExW(kPreviewDxcPath, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (!g_Compiler.Module)
        {
            g_Compiler.Error =
                "mesh nodes 用の DXC プレビューを読み込めません: packages/MeshNodesPreview/DXC/bin/x64/dxcompiler.dll";
            error = g_Compiler.Error;
            return false;
        }
        const auto createInstance =
            reinterpret_cast<DxcCreateInstanceProc>(GetProcAddress(g_Compiler.Module, "DxcCreateInstance"));
        if (!createInstance || FAILED(createInstance(CLSID_DxcUtils, IID_PPV_ARGS(&g_Compiler.Utils))) ||
            FAILED(createInstance(CLSID_DxcCompiler, IID_PPV_ARGS(&g_Compiler.Compiler))) ||
            FAILED(g_Compiler.Utils->CreateDefaultIncludeHandler(&g_Compiler.IncludeHandler)))
        {
            g_Compiler.IncludeHandler.Reset();
            g_Compiler.Compiler.Reset();
            g_Compiler.Utils.Reset();
            g_Compiler.Error = "DXC プレビューの初期化に失敗しました";
            error = g_Compiler.Error;
            return false;
        }
        return true;
    }

    std::string Narrow(const wchar_t* text)
    {
        std::string result;
        for (; text && *text; ++text)
        {
            result.push_back(*text < 128 ? static_cast<char>(*text) : '?');
        }
        return result;
    }
} // namespace

bool MeshNodeCompiler::Available(std::string& error)
{
    std::lock_guard lock(g_Mutex);
    return EnsureLoaded(error);
}

bool MeshNodeCompiler::Compile(const wchar_t* path, const wchar_t* target, const wchar_t* entry, bool library,
                               const std::vector<Define>& defines, ComPtr<IDxcBlob>& object, std::string& error)
{
    std::lock_guard lock(g_Mutex);
    object.Reset();
    if (!EnsureLoaded(error))
    {
        return false;
    }
    ComPtr<IDxcBlobEncoding> source;
    if (FAILED(g_Compiler.Utils->LoadFile(path, nullptr, &source)) || !source)
    {
        error = "シェーダーを読み込めません: " + Narrow(path);
        return false;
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
    std::vector<std::wstring> storage = {path, L"-T", target, L"-HV", L"2021", L"-Zpc", L"-O3",
                                         L"-select-validator", L"internal", L"-I", L"shader/hlsl"};
    if (library)
    {
        // [Shader] の付いた関数だけを書き出す（共通ヘッダーの関数をライブラリの公開関数にしない）
        storage.push_back(L"-default-linkage");
        storage.push_back(L"internal");
    }
    else if (entry)
    {
        storage.push_back(L"-E");
        storage.push_back(entry);
    }
    for (const Define& define : defines)
    {
        storage.push_back(L"-D");
        storage.push_back(define.Value.empty() ? define.Name : define.Name + L"=" + define.Value);
    }
    std::vector<LPCWSTR> arguments;
    arguments.reserve(storage.size());
    for (const std::wstring& argument : storage)
    {
        arguments.push_back(argument.c_str());
    }

    ComPtr<IDxcResult> result;
    const HRESULT compileCall =
        g_Compiler.Compiler->Compile(&buffer, arguments.data(), static_cast<UINT32>(arguments.size()),
                                     g_Compiler.IncludeHandler.Get(), IID_PPV_ARGS(&result));
    if (FAILED(compileCall) || !result)
    {
        error = "IDxcCompiler3::Compile の呼び出しに失敗しました";
        return false;
    }
    ComPtr<IDxcBlobUtf8> errors;
    if (SUCCEEDED(result->GetOutput(DXC_OUT_ERRORS, IID_PPV_ARGS(&errors), nullptr)) && errors &&
        errors->GetStringLength() > 0)
    {
        WriteGraphicsLog("Mesh nodes: DXC (%ls, %ls)\n%s\n", path, target, errors->GetStringPointer());
    }
    HRESULT status = E_FAIL;
    if (FAILED(result->GetStatus(&status)) || FAILED(status))
    {
        error = "シェーダーのコンパイルに失敗しました（詳細は init_log.txt の DXC 出力）: " + Narrow(path) + " / " +
                Narrow(target);
        return false;
    }
    if (FAILED(result->GetOutput(DXC_OUT_OBJECT, IID_PPV_ARGS(&object), nullptr)) || !object)
    {
        error = "DXIL が生成されませんでした: " + Narrow(path);
        return false;
    }
    return true;
}

void MeshNodeCompiler::Reset()
{
    std::lock_guard lock(g_Mutex);
    if (!g_Compiler.Compiler)
    {
        g_Compiler.Tried = false;
        g_Compiler.Error.clear();
    }
}

void MeshNodeCompiler::Shutdown()
{
    std::lock_guard lock(g_Mutex);
    g_Compiler.IncludeHandler.Reset();
    g_Compiler.Compiler.Reset();
    g_Compiler.Utils.Reset();
    if (g_Compiler.Module)
    {
        FreeLibrary(g_Compiler.Module);
        g_Compiler.Module = nullptr;
    }
    g_Compiler.Tried = false;
    g_Compiler.Error.clear();
}
