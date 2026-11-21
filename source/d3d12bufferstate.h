#pragma once
#include <d3d12.h>

// バッファは作成時の InitialState が無視され、常に COMMON で作られる（D3D12 WARNING #1328）。
// DEFAULT ヒープのバッファは COMMON を渡す（実際の挙動は同じ。暗黙の状態昇格で COPY_DEST / SRV などへ移る）。
// UPLOAD（GENERIC_READ 必須）/ READBACK（COPY_DEST 必須）/ CUSTOM と、テクスチャは指定どおり。
inline D3D12_RESOURCE_STATES D3D12FixBufferState(const D3D12_HEAP_PROPERTIES* heap, const D3D12_RESOURCE_DESC* desc,
                                                 D3D12_RESOURCE_STATES state)
{
    // 例外：レイトレーシングの加速構造（BLAS / TLAS）は作成時に RAYTRACING_ACCELERATION_STRUCTURE を
    // 指定しなければならず、その後も状態を遷移できない（COMMON で作ると Build / Copy が INVALID_SUBRESOURCE_STATE）。
    if (state == D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE)
    {
        return state;
    }
    if (heap && desc && heap->Type == D3D12_HEAP_TYPE_DEFAULT && desc->Dimension == D3D12_RESOURCE_DIMENSION_BUFFER)
    {
        return D3D12_RESOURCE_STATE_COMMON;
    }
    return state;
}
