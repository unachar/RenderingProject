"""MSVC x64: test upload retirement order, exception safety, work, and WARP fence behavior.

Runs the exact retirement loop and upload pool methods. A counting COM-ownership
model checks move/destruction order and injected pool failures. WARP separately
checks the frame timeline and real GPU copy data.
"""
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory


root = Path(__file__).resolve().parents[1] / "source"
source = (root / "assets/texturemanager.cpp").read_text(encoding="utf-8-sig")
update = source[source.index("void TextureManager::UpdateStreaming("):]


def cut(text, start, end):
    first = text.index(start)
    return text[first:text.index(end, first)]


retired_heap_erase_end = "g_RetiredTextureHeaps.end());"
retire = update[update.index(retired_heap_erase_end) + len(retired_heap_erase_end):
                update.index("    if (!commandList)")]
upload_globals = cut(source, "static mutex g_UploadMutex;", "struct RetiredTextureHeap")
retired_heaps = cut(source, "struct RetiredTextureHeap", "static uint64_t g_StreamingFrame")
acquire = cut(source, "ComPtr<ID3D12Resource> TextureManager::AcquireUploadBuffer(",
              "void TextureManager::ReleaseUploadBuffer(")
release = cut(source, "void TextureManager::ReleaseUploadBuffer(", "bool TextureManager::ExecuteCommandListAndSync(")
submitted = cut(source, "void TextureManager::OnFrameSubmitted(", "namespace\n{\n    mutex g_ReloadMutex")

synthetic = (r"""
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <memory>
#include <mutex>
#include <new>
#include <random>
#include <type_traits>
#include <utility>
#include <vector>
using namespace std;
using UINT64=uint64_t;
thread_local bool rejectAllocation;
size_t moves, allocations, unwindAllocations;
thread_local bool unwinding;
void* operator new(size_t bytes) {
    if (unwinding) ++unwindAllocations;
    if (exchange(rejectAllocation, false)) {
        unwinding = true;
        throw bad_alloc{};
    }
    ++allocations;
    if (void* ptr=malloc(bytes?bytes:1)) return ptr;
    throw bad_alloc{};
}
void operator delete(void* ptr) noexcept {free(ptr);}
void operator delete(void* ptr,size_t) noexcept {free(ptr);}
void check(bool ok, const char* message) {if(!ok){fprintf(stderr,"FAIL: %s\n",message);exit(2);}}
struct Op { char kind; size_t id; bool operator==(const Op&) const=default; };
struct Meta { size_t id; uint64_t fence; uint64_t size; bool operator==(const Meta&) const=default; };
array<Op,4096> trace;
size_t traced, failId, failAtGrow, queried;
bool collectTrace;
void event(char kind,size_t id) noexcept {
    if(collectTrace) {if(traced==trace.size())abort(); trace[traced++]={kind,id};}
}
struct UploadResource {
    size_t id; uint64_t capacity;
    ~UploadResource() {event('d',id);}
    struct Desc {uint64_t Width;};
    Desc GetDesc() {
        ++queried;
        event('g',id);
        if (failId && id == failId) {
            unwinding = true;
            throw bad_alloc{};
        }
        if(failAtGrow && id==failAtGrow) rejectAllocation=true;
        return {capacity};
    }
};
template<class T> struct ComPtr {
    shared_ptr<T> p;
    ComPtr() = default;
    explicit ComPtr(shared_ptr<T> value) noexcept : p(move(value)) {}
    ComPtr(const ComPtr&) noexcept=default;
    ComPtr(ComPtr&&) noexcept=default;
    ComPtr& operator=(const ComPtr&) noexcept=default;
    ComPtr& operator=(ComPtr&& other) noexcept {++moves; p=move(other.p); return *this;}
    explicit operator bool() const noexcept {return bool(p);}
    T* operator->() const noexcept {return p.get();}
    void Reset() noexcept {p.reset();}
};
struct TextureManager {
    static void ReleaseUploadBuffer(ComPtr<UploadResource>,UINT64,bool);
    static void Reference(uint64_t);
    static void New(uint64_t);
};
""" + upload_globals + release + r"""
void TextureManager::Reference(uint64_t completed) {
    // Independent reference: retire entries immediately and retain the original order.
    for (auto it = g_StreamingUploads.begin(); it != g_StreamingUploads.end();) {
        if (it->Fence && it->Fence <= completed) {
            ReleaseUploadBuffer(it->Resource, it->Size, false);
            it = g_StreamingUploads.erase(it);
        } else {
            ++it;
        }
    }
}
void TextureManager::New(uint64_t completed) {
""" + retire + r"""
}
struct Result {
    vector<Meta> pending, accepted;
    vector<Op> trace;
    bool threw=false;
    bool operator==(const Result&) const=default;
};
struct Item {uint64_t fence, capacity; bool valid;};
void populate(const vector<Item>& items) {
    g_StreamingUploads.clear();
    g_UploadPool.clear();
    size_t id=0;
    for(const auto& item:items){
        ++id;
        ComPtr<UploadResource> owner;
        if(item.valid) {
            owner=ComPtr<UploadResource>(make_shared<UploadResource>());
            owner.p->id=id; owner.p->capacity=item.capacity;
        }
        g_StreamingUploads.push_back({move(owner), id*3, item.fence});
    }
}
Result snapshot(bool threw){
    Result r;
    r.threw=threw;
    r.trace.assign(trace.begin(),trace.begin()+traced);
    for(auto& x:g_StreamingUploads) r.pending.push_back({x.Resource?x.Resource->id:0u,x.Fence,x.Size});
    for(auto& x:g_UploadPool) r.accepted.push_back({x.Resource->id,0,x.Size});
    return r;
}
using Pass=void(*)(uint64_t);
pair<Result,Result> exercise(Pass pass,const vector<Item>& items,uint64_t completed,size_t getter,size_t growth){
    populate(items);
    if(growth) {
        vector<UploadPoolEntry>().swap(g_UploadPool);
        g_UploadPool.reserve(1);
    }
    traced=0;
    collectTrace=true;
    failId=getter; failAtGrow=growth;
    bool threw=false;
    unwindAllocations = 0;
    try {pass(completed);}
    catch(const bad_alloc&) {threw=true;}
    check(!rejectAllocation && unwindAllocations == 0,"no cleanup allocation and failure reached desired pool growth");
    unwinding = false;
    failId=failAtGrow=0;
    auto first=snapshot(threw);
    pass(completed);
    auto retry=snapshot(false);
    collectTrace=false;
    return {move(first),move(retry)};
}
void compare(const vector<Item>& items,uint64_t completed,size_t getter=0,size_t grow=0){
    auto old=exercise(TextureManager::Reference,items,completed,getter,grow);
    auto now=exercise(TextureManager::New,items,completed,getter,grow);
    check(old==now,"release, destructor order, ownership, retry, and survivor parity");
    check(now.first.threw==(getter||grow),"fault reached");
    if(!getter&&!grow) check(now.first==now.second,"no double return on a repeat");
}
void regression(){
    constexpr uint64_t MiB=1ull<<20;
    compare({{1,64*MiB,true},{2,256,true},{1,512,true},{0,64*MiB,true},{1,256,true},{8,256,true}},1,3);
    compare({{1,256,true},{3,128,true},{1,512,true},{0,256,true},{1,128,true},{6,256,false}},1,0,3);
    compare({{1,64*MiB,true},{1,64*MiB,true},{1,256,false},{88,64*MiB,true}},5,2);
    compare({{UINT64_MAX-1,256,true},{UINT64_MAX,128,true},{0,64*MiB,true},{1,256,true}},UINT64_MAX-1);
    compare({{0,256,true},{7,16,true},{1,256,true}},0);
    compare({},1);
    mt19937 rng(48217u);
    for(unsigned n=0;n<3000;++n) {
        vector<Item> items(rng()%64);
        uint64_t completed=rng()%12;
        size_t get=0;
        for(size_t i=0;i<items.size();++i) {
            auto& x=items[i];
            x={rng()%12,(rng()%2?64*MiB:256+64*(rng()%8)),rng()%4!=0};
            if(completed>=x.fence && x.fence && x.valid && rng()%8==0) get=i+1;
        }
        compare(items,completed,get);
    }
    printf("3,006 ownership, destruction-order, exact fence and exception scenarios matched\n");
}
void CheckMovement() {
    constexpr size_t complete = 256, pending = 512;
    vector<Item> items(complete + pending, {3, 256, true});
    for (size_t i = 0; i < complete; ++i)
    {
        items[i].fence = 1;
    }
    populate(items);
    g_UploadPool.reserve(complete);
    const auto before = allocations;
    moves = 0;
    TextureManager::New(0);
    check(moves == 0 && allocations == before && g_UploadPool.empty() &&
          g_StreamingUploads.size() == items.size(), "only pending uploads require no moves or allocations");
    TextureManager::New(1);
    check(g_StreamingUploads.size() == pending && g_UploadPool.size() == complete &&
          allocations == before, "retirement must not allocate additional storage");
    printf("%zu completed + %zu in flight: %zu ownership moves\n", complete, pending, moves);
    check(moves <= pending, "shift each survivor at most once");
}
int main(){
    regression();
    CheckMovement();
}
""").replace("ID3D12Resource", "UploadResource")

warp = r"""
#define NOMINMAX
#include "graphicsqueuetimeline.h"
#include "d3dx12.h"
#include <dxgi1_6.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <type_traits>
#include <utility>
#include <vector>
using namespace std;
using Microsoft::WRL::ComPtr;
namespace Debug { void Log(const char*, ...) { abort(); } }
void check(bool ok, const char* message) {if(!ok){fprintf(stderr,"FAIL: %s\n",message);exit(2);}}
void hr(HRESULT value) {if(FAILED(value)){fprintf(stderr,"D3D12: 0x%08x\n",unsigned(value));exit(2);}}
struct TextureManager {
    static ComPtr<ID3D12Resource> AcquireUploadBuffer(ID3D12Device*, UINT64);
    static void ReleaseUploadBuffer(ComPtr<ID3D12Resource>,UINT64,bool);
    static void Retire(uint64_t);
    static void OnFrameSubmitted(uint64_t);
};
""" + upload_globals + retired_heaps + acquire + release + submitted + r"""
void TextureManager::Retire(uint64_t completed) {
""" + retire + r"""
}
int main(){
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter1> warp;
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    GraphicsQueueTimeline timeline;
    D3D12_COMMAND_QUEUE_DESC q{};
    hr(CreateDXGIFactory2(0,IID_PPV_ARGS(&factory)));
    hr(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)));
    hr(D3D12CreateDevice(warp.Get(),D3D_FEATURE_LEVEL_11_0,IID_PPV_ARGS(&device)));
    hr(device->CreateCommandQueue(&q,IID_PPV_ARGS(&queue)));
    hr(timeline.Initialize(device.Get()));
    ComPtr<ID3D12Resource> readback;
    const auto desc=CD3DX12_RESOURCE_DESC::Buffer(16);
    const auto heap=CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_READBACK);
    hr(device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&desc,D3D12_RESOURCE_STATE_COPY_DEST,
                                       nullptr,IID_PPV_ARGS(&readback)));
    array<ComPtr<ID3D12CommandAllocator>,3> allocators;
    array<ComPtr<ID3D12GraphicsCommandList>,3> lists;
    array<ID3D12Resource*,3> uploads{};
    const array<UINT,3> values{0x257123a,0xdead7810,0xbeef310a};
    for(UINT i=0;i<3;++i){
        hr(device->CreateCommandAllocator(q.Type,IID_PPV_ARGS(&allocators[i])));
        hr(device->CreateCommandList(0,q.Type,allocators[i].Get(),nullptr,IID_PPV_ARGS(&lists[i])));
    }
    auto record=[&](UINT i){
        auto upload=TextureManager::AcquireUploadBuffer(device.Get(),256*(i+1));
        check(bool(upload),"upload creation");
        uploads[i]=upload.Get();
        UINT* map=nullptr;
        const D3D12_RANGE noRead{0,0};
        hr(upload->Map(0,&noRead,reinterpret_cast<void**>(&map)));
        *map=values[i];
        upload->Unmap(0,nullptr);
        lists[i]->CopyBufferRegion(readback.Get(),i*4,upload.Get(),0,4);
        hr(lists[i]->Close());
        g_StreamingUploads.push_back({move(upload),4,0});
    };
    auto submit=[&](UINT i){
        ID3D12CommandList* commands[]{lists[i].Get()};
        queue->ExecuteCommandLists(1,commands);
        UINT64 fence=0;
        hr(timeline.SignalFrame(queue.Get(), fence));
        check(fence==i+1,"real frame fence");
        TextureManager::OnFrameSubmitted(fence);
    };
    record(0);
    submit(0);
    hr(timeline.WaitForFrame(device.Get(),1));
    ComPtr<ID3D12Fence> gate;
    hr(device->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&gate)));
    hr(queue->Wait(gate.Get(),1));
    record(1);
    submit(1);
    record(2);
    check(timeline.CompletedSubmission()==1, "gate isolates complete and in-flight submissions");
    check(g_StreamingUploads[0].Fence==1 && g_StreamingUploads[1].Fence==2 && g_StreamingUploads[2].Fence==0,
          "stamp only real queued work");
    TextureManager::Retire(timeline.CompletedSubmission());
    check(g_UploadPool.size()==1 && g_UploadPool[0].Resource.Get()==uploads[0] &&
          g_StreamingUploads.size()==2 && g_StreamingUploads[0].Resource.Get()==uploads[1] &&
          g_StreamingUploads[1].Resource.Get()==uploads[2], "only completed upload can return");
    auto rented=TextureManager::AcquireUploadBuffer(device.Get(),256);
    check(rented.Get()==uploads[0] && g_UploadPool.empty(),"rent completed upload once");
    TextureManager::Retire(timeline.CompletedSubmission());
    check(g_UploadPool.empty() && g_StreamingUploads.size()==2,"no duplicate return on repeat");
    hr(gate->Signal(1));
    hr(timeline.WaitForFrame(device.Get(),2));
    hr(timeline.Drain(device.Get(),queue.Get()));
    check(timeline.CompletedSubmission()==2,"drain is not submission");
    TextureManager::Retire(timeline.CompletedSubmission());
    check(g_UploadPool.size()==1 && g_UploadPool[0].Resource.Get()==uploads[1] &&
          g_StreamingUploads.size()==1 && g_StreamingUploads[0].Resource.Get()==uploads[2] &&
          g_StreamingUploads[0].Fence==0,"unsubmitted upload survives drain");
    submit(2);
    hr(timeline.WaitForFrame(device.Get(),3));
    TextureManager::Retire(timeline.CompletedSubmission());
    check(g_StreamingUploads.empty() && g_UploadPool.size()==2 &&
          g_UploadPool[0].Resource.Get()==uploads[1] && g_UploadPool[1].Resource.Get()==uploads[2],
          "all uploads retire once in queue order");
    UINT* read=nullptr;
    hr(readback->Map(0,nullptr,reinterpret_cast<void**>(&read)));
    check(equal(values.begin(),values.end(),read),"three real WARP copies retain original bytes");
    readback->Unmap(0,nullptr);
    puts("WARP exact submission gates, no duplicate rent, and three readbacks passed");
}
"""


def test_texture_streaming_retire():
    with TemporaryDirectory() as tmp:
        path = Path(tmp)
        for name, fixture, links in (("synthetic", synthetic, []),
                                     ("warp", warp, ["/link", "d3d12.lib", "dxgi.lib"])):
            (path / f"{name}.cpp").write_text(fixture, encoding="utf-8")
            subprocess.run(["cl", "/nologo", "/std:c++20", "/EHsc", "/O2", "/utf-8", "/MT",
                            f"/I{root}", f"/I{root / 'rendering'}", f"{name}.cpp", *links],
                           cwd=tmp, check=True, timeout=90)
            subprocess.run([path / f"{name}.exe"], cwd=tmp, check=True, timeout=20)


if __name__ == "__main__":
    test_texture_streaming_retire()
