#pragma once
#include <windows.h>
#include <wrl.h>

#include <d3d12.h>
#include <dxgi1_6.h>
#include <d3dcompiler.h>
#include <DirectXMath.h>
#include "d3dx12.h"
#include "d3d12bufferstate.h"

#pragma comment(lib, "d3dcompiler.lib")

#include <vector>
#include <string>
#include <memory>
#include <unordered_map>
#include <queue>
#include <bitset>
#include <algorithm>
#include <functional>
#include <cstdarg>
#include <cstdio>
#include <array>

using Microsoft::WRL::ComPtr;
using namespace DirectX;
using namespace std;

class Debug
{
  public:
    static void Log(const char* logtext, ...)
    {
        char text[1024];
        va_list textList;
        va_start(textList, logtext);
        vsnprintf(text, sizeof(text), logtext, textList);
        va_end(textList);

        wchar_t wideText[1024];
        const int wideLength = MultiByteToWideChar(CP_UTF8, 0, text, -1, wideText, static_cast<int>(size(wideText)));
        if (wideLength > 0)
        {
            OutputDebugStringW(wideText);
            return;
        }

        OutputDebugStringA(text);
    }
};

// dxccompiler.h（シェーダーのコンパイル）はここに入れない。使うのは一部のファイルだけなのに、PCH に入れると
// それ（と依存先のキャッシュ・ログのヘッダー）を変えるたびに全ファイルが再コンパイルになるため。
// 使うファイルは dxccompiler.h を直接インクルードする（D3DCompileFromFile の置き換えもそこで定義する）。
// その代わり、それが持ち込んでいた変更されない標準ヘッダーはここで読んでおく。
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <filesystem>

// Parse the shared ECS and renderer declarations once for the project sources.
// Individual source files keep their includes so their dependencies stay explicit.
#if defined(RENDERINGPROJECT_BUILD_SHARED_PCH) && RENDERINGPROJECT_BUILD_SHARED_PCH
// Avoid reparsing frequently used standard headers in each translation unit.
#include <future>
#include <map>
#include <mutex>
#include <random>
#include <span>
#include <thread>
#include "world.h"
#include "graphicsdevice.h"
#endif
#include <fstream>

#include "renderprofiler.h"

#ifndef RENDERINGPROJECT_DISABLE_RENDER_CALL_INSTRUMENTATION
#define DrawInstanced(VertexCountPerInstance, InstanceCount, StartVertexLocation, StartInstanceLocation)               \
    DrawInstanced(VertexCountPerInstance, InstanceCount, StartVertexLocation, StartInstanceLocation),                  \
        RenderProfiler::RecordDraw(static_cast<UINT>(InstanceCount), false)

#define DrawIndexedInstanced(IndexCountPerInstance, InstanceCount, StartIndexLocation, BaseVertexLocation,             \
                             StartInstanceLocation)                                                                    \
    DrawIndexedInstanced(IndexCountPerInstance, InstanceCount, StartIndexLocation, BaseVertexLocation,                 \
                         StartInstanceLocation),                                                                       \
        RenderProfiler::RecordDraw(static_cast<UINT>(InstanceCount), true)

#define Dispatch(ThreadGroupCountX, ThreadGroupCountY, ThreadGroupCountZ)                                              \
    Dispatch(ThreadGroupCountX, ThreadGroupCountY, ThreadGroupCountZ),                                                 \
        RenderProfiler::RecordDispatch(static_cast<UINT>(ThreadGroupCountX), static_cast<UINT>(ThreadGroupCountY),     \
                                       static_cast<UINT>(ThreadGroupCountZ))

#define ExecuteIndirect(pCommandSignature, MaxCommandCount, pArgumentBuffer, ArgumentBufferOffset, pCountBuffer,       \
                        CountBufferOffset)                                                                             \
    ExecuteIndirect(pCommandSignature, MaxCommandCount, pArgumentBuffer, ArgumentBufferOffset, pCountBuffer,           \
                    CountBufferOffset),                                                                                \
        RenderProfiler::RecordExecuteIndirect(static_cast<UINT>(MaxCommandCount)),                                     \
        RenderProfiler::RecordCullCandidates(static_cast<UINT>(MaxCommandCount))

#define SetPipelineState(pPipelineState) SetPipelineState(pPipelineState), RenderProfiler::RecordPipelineStateBind()

#define SetGraphicsRootDescriptorTable(RootParameterIndex, BaseDescriptor)                                             \
    SetGraphicsRootDescriptorTable(RootParameterIndex, BaseDescriptor),                                                \
        RenderProfiler::RecordGraphicsDescriptorTableBind()

#define SetComputeRootDescriptorTable(RootParameterIndex, BaseDescriptor)                                              \
    SetComputeRootDescriptorTable(RootParameterIndex, BaseDescriptor),                                                 \
        RenderProfiler::RecordComputeDescriptorTableBind()

#define ResourceBarrier(NumBarriers, pBarriers)                                                                        \
    ResourceBarrier(NumBarriers, pBarriers), RenderProfiler::RecordResourceBarriers(static_cast<UINT>(NumBarriers))
#endif

