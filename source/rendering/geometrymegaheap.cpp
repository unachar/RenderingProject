#include "pch.h"
#include "geometrymegaheap.h"
#include "graphicsdevice.h"
#include "graphicslog.h"
#include <imgui.h>
#include <atomic>
#include <chrono>
#include <map>
#include <mutex>

namespace GeometryMegaHeap
{
    namespace
    {
        constexpr UINT64 kHeapBytes = 64ull * 1024 * 1024;
        constexpr UINT64 kAlignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT; // 64 KiB（バッファの配置単位）
        constexpr UINT64 kLargestPlaced = kHeapBytes / 2;
        // {4f1c2a7e-6b3d-4c55-9a3e-1d8b7c0e5a21}：配置リソースの破棄を知るための private data
        constexpr GUID kReleaseNotifierGuid = {0x4f1c2a7e, 0x6b3d, 0x4c55, {0x9a, 0x3e, 0x1d, 0x8b, 0x7c, 0x0e, 0x5a, 0x21}};

        struct Heap
        {
            ComPtr<ID3D12Heap> Value;
            std::map<UINT64, UINT64> Free; // 先頭 → 大きさ（隣接は結合）
        };

        struct PendingFree
        {
            UINT64 Fence = 0;
            uint32_t HeapIndex = 0;
            UINT64 Offset = 0;
            UINT64 Bytes = 0;
        };

        struct State
        {
            std::mutex Mutex;
            std::vector<Heap> Heaps;
            std::vector<PendingFree> Pending;
            Statistics Stats;
            bool Enabled = true;
            bool EnvironmentApplied = false;
            bool NotZeroedSupported = true;
        };

        // 破棄の通知（ResourceRelease）がシャットダウン後に来ても安全なよう、状態は解放しない
        State& Data()
        {
            static State* state = new State();
            return *state;
        }

        UINT64 AlignUp(UINT64 value)
        {
            return (value + kAlignment - 1) / kAlignment * kAlignment;
        }

        void InsertFree(Heap& heap, UINT64 offset, UINT64 bytes)
        {
            auto next = heap.Free.lower_bound(offset);
            if (next != heap.Free.begin())
            {
                auto previous = std::prev(next);
                if (previous->first + previous->second == offset)
                {
                    offset = previous->first;
                    bytes += previous->second;
                    heap.Free.erase(previous);
                }
            }
            if (next != heap.Free.end() && offset + bytes == next->first)
            {
                bytes += next->second;
                heap.Free.erase(next);
            }
            heap.Free[offset] = bytes;
        }

        // Mutex を持った状態で呼ぶ：GPU が使い終えた返却をヒープへ戻す
        void Reclaim(State& state)
        {
            if (state.Pending.empty())
            {
                return;
            }
            const UINT64 completed = GraphicsDevice::GetCompletedFence();
            auto keep = state.Pending.begin();
            for (auto& item : state.Pending)
            {
                if (item.Fence <= completed && item.HeapIndex < state.Heaps.size())
                {
                    InsertFree(state.Heaps[item.HeapIndex], item.Offset, item.Bytes);
                    state.Stats.PendingFreeBytes -= item.Bytes;
                }
                else
                {
                    *keep++ = item;
                }
            }
            state.Pending.erase(keep, state.Pending.end());
        }

        // 配置リソースの private data として持たせる。リソースが破棄されると Release され、領域を返す
        class ReleaseNotifier final : public IUnknown
        {
          public:
            ReleaseNotifier(uint32_t heapIndex, UINT64 offset, UINT64 bytes)
                : m_HeapIndex(heapIndex), m_Offset(offset), m_Bytes(bytes)
            {
            }

            HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** object) override
            {
                if (!object)
                {
                    return E_POINTER;
                }
                if (id == __uuidof(IUnknown))
                {
                    *object = static_cast<IUnknown*>(this);
                    AddRef();
                    return S_OK;
                }
                *object = nullptr;
                return E_NOINTERFACE;
            }

            ULONG STDMETHODCALLTYPE AddRef() override
            {
                return ++m_References;
            }

            ULONG STDMETHODCALLTYPE Release() override
            {
                const ULONG remaining = --m_References;
                if (remaining == 0)
                {
                    auto& state = Data();
                    {
                        std::lock_guard lock(state.Mutex);
                        // 破棄の直前まで GPU が読んでいたかもしれないので、次に送るコマンドの完了まで再利用しない
                        state.Pending.push_back(
                            {GraphicsDevice::GetPendingSubmissionFence(), m_HeapIndex, m_Offset, m_Bytes});
                        state.Stats.UsedBytes -= m_Bytes;
                        state.Stats.PendingFreeBytes += m_Bytes;
                        ++state.Stats.Releases;
                    }
                    delete this;
                }
                return remaining;
            }

          private:
            std::atomic<ULONG> m_References{1};
            uint32_t m_HeapIndex;
            UINT64 m_Offset;
            UINT64 m_Bytes;
        };

        // Mutex を持った状態で呼ぶ
        bool Allocate(State& state, ID3D12Device* device, UINT64 bytes, uint32_t& heapIndex, UINT64& offset)
        {
            Reclaim(state);
            for (uint32_t index = 0; index < state.Heaps.size(); ++index)
            {
                auto& heap = state.Heaps[index];
                for (auto it = heap.Free.begin(); it != heap.Free.end(); ++it)
                {
                    if (it->second < bytes)
                    {
                        continue;
                    }
                    heapIndex = index;
                    offset = it->first;
                    const UINT64 remaining = it->second - bytes;
                    heap.Free.erase(it);
                    if (remaining)
                    {
                        heap.Free[offset + bytes] = remaining;
                    }
                    return true;
                }
            }
            D3D12_HEAP_DESC desc{};
            desc.SizeInBytes = kHeapBytes;
            desc.Properties.Type = D3D12_HEAP_TYPE_DEFAULT;
            desc.Alignment = kAlignment;
            desc.Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_BUFFERS;
            if (state.NotZeroedSupported)
            {
                desc.Flags |= D3D12_HEAP_FLAG_CREATE_NOT_ZEROED;
            }
            Heap heap;
            if (FAILED(device->CreateHeap(&desc, IID_PPV_ARGS(&heap.Value))))
            {
                if (!state.NotZeroedSupported)
                {
                    return false;
                }
                state.NotZeroedSupported = false;
                desc.Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_BUFFERS;
                if (FAILED(device->CreateHeap(&desc, IID_PPV_ARGS(&heap.Value))))
                {
                    return false;
                }
            }
            heap.Value->SetName(L"Geometry Mega Heap");
            heap.Free[bytes] = kHeapBytes - bytes;
            if (bytes == kHeapBytes)
            {
                heap.Free.clear();
            }
            state.Heaps.push_back(std::move(heap));
            state.Stats.Heaps = static_cast<uint32_t>(state.Heaps.size());
            state.Stats.ReservedBytes += kHeapBytes;
            heapIndex = static_cast<uint32_t>(state.Heaps.size() - 1);
            offset = 0;
            WriteGraphicsLog("GeometryMegaHeap: heap %u created (%llu MiB)\n", heapIndex, kHeapBytes >> 20);
            return true;
        }

        HRESULT CreateCommitted(ID3D12Device* device, UINT64 bytes, ComPtr<ID3D12Resource>& output)
        {
            const CD3DX12_HEAP_PROPERTIES heap(D3D12_HEAP_TYPE_DEFAULT);
            const CD3DX12_RESOURCE_DESC desc = CD3DX12_RESOURCE_DESC::Buffer(bytes);
            return device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COMMON,
                                                   nullptr, IID_PPV_ARGS(&output));
        }
    } // namespace

    bool& Enabled()
    {
        auto& state = Data();
        if (!state.EnvironmentApplied)
        {
            state.EnvironmentApplied = true;
            char value[8]{};
            if (GetEnvironmentVariableA("DX12_GEOMETRY_MEGAHEAP", value, sizeof(value)) > 0)
            {
                state.Enabled = atoi(value) != 0;
            }
        }
        return state.Enabled;
    }

    HRESULT CreateBuffer(ID3D12Device* device, UINT64 bytes, ComPtr<ID3D12Resource>& output, const wchar_t* name)
    {
        output.Reset();
        if (!device || bytes == 0)
        {
            return E_INVALIDARG;
        }
        const auto begin = std::chrono::steady_clock::now();
        auto& state = Data();
        const UINT64 aligned = AlignUp(bytes);
        HRESULT result = E_FAIL;
        bool placed = false;
        if (Enabled() && aligned <= kLargestPlaced)
        {
            uint32_t heapIndex = 0;
            UINT64 offset = 0;
            ComPtr<ID3D12Heap> heap;
            {
                std::lock_guard lock(state.Mutex);
                if (Allocate(state, device, aligned, heapIndex, offset))
                {
                    heap = state.Heaps[heapIndex].Value;
                    state.Stats.UsedBytes += aligned;
                    ++state.Stats.Allocations;
                }
            }
            if (heap)
            {
                const CD3DX12_RESOURCE_DESC desc = CD3DX12_RESOURCE_DESC::Buffer(bytes);
                result = device->CreatePlacedResource(heap.Get(), offset, &desc, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                      IID_PPV_ARGS(&output));
                if (SUCCEEDED(result))
                {
                    // リソースの破棄で領域を返す（private data は D3D が参照を持ち、破棄時に Release する）
                    auto* notifier = new ReleaseNotifier(heapIndex, offset, aligned);
                    if (SUCCEEDED(output->SetPrivateDataInterface(kReleaseNotifierGuid, notifier)))
                    {
                        notifier->Release(); // 自分の参照を外す（D3D の参照だけが残り、リソースの破棄で返却される）
                    }
                    else
                    {
                        // 通知を付けられない：領域は返さない（使用中の領域を再利用しないよう、通知ごと保持したままにする）
                        WriteGraphicsLog("GeometryMegaHeap: SetPrivateDataInterface failed; range kept until shutdown\n");
                    }
                    placed = true;
                }
                else
                {
                    std::lock_guard lock(state.Mutex);
                    InsertFree(state.Heaps[heapIndex], offset, aligned);
                    state.Stats.UsedBytes -= aligned;
                    --state.Stats.Allocations;
                }
            }
        }
        if (!placed)
        {
            result = CreateCommitted(device, bytes, output);
            std::lock_guard lock(state.Mutex);
            ++state.Stats.CommittedFallbacks;
        }
        if (SUCCEEDED(result) && output && name)
        {
            output->SetName(name);
        }
        {
            std::lock_guard lock(state.Mutex);
            state.Stats.AllocationMilliseconds +=
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
        }
        return result;
    }

    Statistics GetStatistics()
    {
        auto& state = Data();
        std::lock_guard lock(state.Mutex);
        return state.Stats;
    }

    void DrawDebug()
    {
        bool& enabled = Enabled();
        ImGui::Checkbox("Geometry mega heap (placed buffers)", &enabled);
        const Statistics stats = GetStatistics();
        ImGui::Text("Heaps %u / reserved %.1f MiB / used %.1f MiB / pending free %.1f MiB", stats.Heaps,
                    double(stats.ReservedBytes) / (1024 * 1024), double(stats.UsedBytes) / (1024 * 1024),
                    double(stats.PendingFreeBytes) / (1024 * 1024));
        ImGui::Text("Allocations %llu / releases %llu / committed fallbacks %llu / create time %.1f ms",
                    stats.Allocations, stats.Releases, stats.CommittedFallbacks, stats.AllocationMilliseconds);
    }

    void Shutdown()
    {
        auto& state = Data();
        std::lock_guard lock(state.Mutex);
        // 配置リソースがヒープの参照を持つので、ここではこちらの参照を外すだけ（残ったリソースの破棄でヒープも解放される）
        state.Heaps.clear();
        state.Pending.clear();
        state.Stats = {};
    }
} // namespace GeometryMegaHeap
