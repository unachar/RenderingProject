#pragma once
#include "pch.h"
#include <dxcapi.h>
#include <string>
#include <vector>

// mesh node（[NodeLaunch("mesh")]）用のシェーダーコンパイラー。
// プロジェクト標準の DXC 1.9 は mesh node に未対応のため、Microsoft 公式のプレビュー版
// （packages/MeshNodesPreview/DXC/bin/x64/dxcompiler.dll、v1.8.2405-mesh-nodes-preview）を別モジュールとして読み込む。
// プロジェクト標準の dxcompiler.dll（他のシェーダー用）には影響しない。ワーカースレッドから呼んでよい（内部で排他する）。
namespace MeshNodeCompiler
{
    struct Define
    {
        std::wstring Name;
        std::wstring Value;
    };

    // library = true：lib_6_9 など。entry は無視し、[Shader] の付いた関数だけを書き出す（-default-linkage internal）
    // library = false：ps_6_0 など。entry を入口にする
    bool Compile(const wchar_t* path, const wchar_t* target, const wchar_t* entry, bool library,
                 const std::vector<Define>& defines, Microsoft::WRL::ComPtr<IDxcBlob>& object, std::string& error);

    // プレビュー版 DXC を読み込めるか（読み込みは最初の呼び出しで 1 回だけ試す。Reset で再試行）
    bool Available(std::string& error);
    void Reset();
    void Shutdown();
} // namespace MeshNodeCompiler
