// Standalone x64: cl /std:c++20 /utf-8 /EHsc /W4 /O2 tools/virtual_geometry_residency_test.cpp
//                   source/virtualgeometry/virtualgeometryresidency.cpp
#include "../source/virtualgeometry/virtualgeometryresidency.h"
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <new>

// Count heap traffic only in this single-threaded test executable, not in the engine.
static size_t allocations = 0;

void* operator new(size_t bytes)
{
    if (void* memory = std::malloc(bytes ? bytes : 1))
    {
        ++allocations;
        return memory;
    }
    throw std::bad_alloc();
}

void operator delete(void* memory) noexcept
{
    std::free(memory);
}

void operator delete(void* memory, size_t) noexcept
{
    std::free(memory);
}

namespace
{
    using namespace VirtualGeometryStreaming;
    constexpr uint64_t PageBytes = 65536;

    void Check(bool ok, const char* message)
    {
        if (!ok)
        {
            std::fprintf(stderr, "FAIL: %s\n", message);
            std::exit(1);
        }
    }

    void CheckSlotReuse()
    {
        ResidencyManager manager;
        constexpr std::array<uint8_t, 8> pinned{1};
        Check(manager.AddPages(pinned, 4 * PageBytes), "add pages");
        for (PageId i = 0; i < pinned.size(); ++i)
        {
            manager.Request(i, 1);
        }
        const auto a = manager.BeginLoad(1);
        const auto b = manager.BeginLoad(2);
        const auto c = manager.BeginLoad(3);
        Check(a && b && c && a->Slot == 0 && b->Slot == 1 && c->Slot == 2, "initial allocation");
        Check(!manager.BeginLoad(4), "reserved root capacity consumed");
        const auto root = manager.BeginLoad(0);
        Check(root && root->Slot == 3 && !manager.BeginLoad(0), "pinned root or duplicate request");
        manager.CompleteCopy(*root, 7);
        manager.CompleteCopy(*a, 7);
        manager.CompleteCopy(*b, 7);
        manager.Cancel(*c, 10);
        manager.Publish(6);
        Check(!manager.Snapshot()[0].Flags, "root published too early");
        manager.Publish(7);
        manager.MarkSnapshotUsed(12);
        Check(!manager.Retire(0, 0) && manager.Retire(1, 0) && manager.Retire(2, 13), "retire policy");
        manager.Collect(11, 9);
        Check(!manager.BeginLoad(4) && manager.ReservedBytes() == 4 * PageBytes, "reuse before fences");
        manager.Collect(11, 10);
        const auto d = manager.BeginLoad(4);
        Check(d && d->Slot == 2 && d->Generation == 2, "cancelled slot was not recovered");
        manager.Collect(12, 10);
        const auto e = manager.BeginLoad(5);
        Check(e && e->Slot == 0 && !manager.BeginLoad(6), "explicit retire fence was ignored");
        manager.Cancel(*d);
        manager.Collect(13, 10);
        const auto f = manager.BeginLoad(6);
        const auto g = manager.BeginLoad(7);
        Check(f && g && f->Slot == 1 && g->Slot == 2 && g->Generation == 3, "lowest free slot ordering");
        // Two non-adjacent holes: the slot between them must remain occupied.
        manager.Cancel(*g);
        manager.Cancel(*e);
        manager.Collect(13, 10);
        manager.Request(5, 2);
        manager.Request(7, 2);
        const auto h = manager.BeginLoad(5);
        const auto i = manager.BeginLoad(7);
        Check(h && i && h->Slot == 0 && i->Slot == 2 && i->Generation == 4, "fragmented slot reuse");
        manager.Cancel(*g);
        manager.CompleteCopy(*g, 15);
        manager.Publish(15);
        Check(manager.Matches(*i) && manager.Matches(*f) && !manager.Snapshot()[7].Flags && manager.Snapshot()[0].Flags,
              "stale load changed new slot or pinned root");
    }

    void CheckGrowth()
    {
        constexpr uint32_t Count = 4096;
        ResidencyManager manager;
        Check(manager.AddPages(std::vector<uint8_t>(Count), Count * PageBytes), "add bulk pages");
        const auto start = std::chrono::steady_clock::now();
        const size_t before = allocations;
        for (PageId i = 0; i < Count; ++i)
        {
            manager.Request(i, 1);
            const auto ticket = manager.BeginLoad(i);
            Check(ticket && ticket->Slot == i && ticket->Generation == 1, "bulk load order");
        }
        const size_t growth = allocations - before;
        const auto elapsed = std::chrono::steady_clock::now() - start;
        std::printf("%u Request + BeginLoad pairs: %zu allocations, %.3f ms\n", Count, growth,
                    std::chrono::duration<double, std::milli>(elapsed).count());
        Check(growth < 64, "slot storage grows per request instead of amortizing allocations");
    }
}

int main()
{
    CheckSlotReuse();
    CheckGrowth();
    std::puts("PASS: virtual geometry residency, pinned root, fences, reuse, growth");
}
