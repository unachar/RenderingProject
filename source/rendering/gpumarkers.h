#pragma once
#include <windows.h>
#include <d3d12.h>
#include <cstring>
#include <iterator>

#if defined(_DEBUG) && (defined(_M_X64) || defined(_M_ARM64))
#define RENDERINGPROJECT_PIX_GPU_MARKERS 1
#include "../../External/PIXEvents/include/pix3.h"
#else
#define RENDERINGPROJECT_PIX_GPU_MARKERS 0
#endif

namespace GpuMarkers
{
#if RENDERINGPROJECT_PIX_GPU_MARKERS
    struct Record
    {
        UINT64 Words[PixEventsLegacy::PIXEventsGraphicsRecordSpaceQwords]{};
        UINT Bytes = 0;
    };

    inline Record Encode(const char* name)
    {
        Record record;
        if (!name || !name[0])
        {
            return record;
        }
        // Use the pinned GPU-only encoder. The public PIX API also emits CPU events
        // on Windows and would require an additional runtime DLL.
        const UINT64* end = PixEventsLegacy::EncodeSetMarkerForContext(record.Words, UINT64(0), name);
        record.Bytes = static_cast<UINT>((end - record.Words) * sizeof(UINT64));
        return record;
    }
#endif

    inline void Write(ID3D12GraphicsCommandList* commands, const char* name)
    {
        if (!commands || !name || !name[0])
        {
            return;
        }
#if RENDERINGPROJECT_PIX_GPU_MARKERS
        const Record record = Encode(name);
        commands->SetMarker(D3D12_EVENT_METADATA, record.Words, record.Bytes);
#else
        // metadata 0 = UTF-16 文字列。DRED は UTF-16 / PIX のマーカーだけをブレッドクラムのコンテキストとして記録する
        // （metadata 1 の ANSI では device_removed.log にパス名が出ない）。サイズは NUL を含むバイト数。
        wchar_t wide[256];
        const int length = MultiByteToWideChar(CP_UTF8, 0, name, -1, wide, static_cast<int>(std::size(wide)));
        if (length <= 0)
        {
            return;
        }
        wide[std::size(wide) - 1] = L'\0';
        commands->SetMarker(0, wide, static_cast<UINT>(length * sizeof(wchar_t)));
#endif
    }
}

#undef RENDERINGPROJECT_PIX_GPU_MARKERS

