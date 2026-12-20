#include "fieldvolumepreviewwindow.h"
#include <cassert>
#include <cstdio>
#include <thread>

namespace W=FieldVolumePreviewWindow;
std::string payload;
bool failOpen=false;
int saves=0, opens=0;
const W::Files files{
    [](const W::Assets::Recipe& r,std::string& status){
        ++saves;
        assert(W::Assets::Serialize(r,payload));
        status="saved";
    },
    [](W::Assets::Recipe& r,std::string& status){
        ++opens;
        status=failOpen ? "expected fail" : "opened";
        if(failOpen) return W::Assets::Parse("incorrect",r)==W::Assets::Status::Ok;
        return W::Assets::Parse(payload,r)==W::Assets::Status::Ok;
    }
};
void Frame(ImVec2 p={-100,-100},bool down=false)
{
    auto& io=ImGui::GetIO();
    io.AddMousePosEvent(p.x,p.y);io.AddMouseButtonEvent(0,down);
    ImGui::NewFrame();
    ImGui::SetNextWindowPos({0,0},ImGuiCond_Always);ImGui::SetNextWindowSize({950,720},ImGuiCond_Always);
    ImGui::Begin("Volume Studio fixture");
    W::Draw(files);
    ImGui::End();ImGui::Render();
}
void Click(const char* label)
{
    const auto p=Observed.at(label);Frame(p);Frame(p,true);Frame(p,false);
}
void Drain()
{
    const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(4);
    auto& s=W::Detail::View().session;
    while(s.Busy() && std::chrono::steady_clock::now()<end)
    {
        Frame();std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    assert(!s.Busy() && s.HasImage());
}
W::Gpu::Outcome gpuOutcome=W::Gpu::Outcome::Pending;
W::Preview::Request queued{};
std::uint64_t reportedRevision=0;
unsigned gpuQueues=0;
const W::PreviewBackend gpuBackend{
    [](const W::Preview::Request& r) noexcept {queued=r;++gpuQueues;return true;},
    [](std::uint64_t revision,W::Preview::Image& image) noexcept {
        if (gpuOutcome!=W::Gpu::Outcome::Ready) return gpuOutcome;
        image.width=queued.width; image.height=queued.height;
        image.revision=reportedRevision?reportedRevision:revision;
        image.pixels.resize(static_cast<std::size_t>(image.width)*image.height);
        return gpuOutcome;
    }
};
void CheckGpuRouting()
{
    W::Session s;
    W::Preview::Request request;
    request.width=20;request.height=14;request.samplesPerRay=10;
    assert(s.Queue(request));
    s.Tick(gpuBackend);
    assert(s.Busy() && queued.revision==1 && !s.HasImage());
    gpuOutcome=W::Gpu::Outcome::Ready;
    s.Tick(gpuBackend);
    assert(!s.Busy() && s.HasImage() && s.DisplayIsGpu() && s.Linear().revision==1);

    gpuOutcome=W::Gpu::Outcome::Pending;
    assert(s.Queue(request));s.Tick(gpuBackend);
    assert(s.Busy() && s.Linear().revision==1 && queued.revision==2);
    assert(s.Queue(request));s.Tick(gpuBackend);
    assert(s.Busy() && s.Linear().revision==1 && queued.revision==3);
    reportedRevision=2;gpuOutcome=W::Gpu::Outcome::Ready;
    s.Tick(gpuBackend); // a mismatched completion must not replace the display
    assert(s.Busy() && s.Linear().revision==1 && gpuQueues==3);
    const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(4);
    while (s.Busy() && std::chrono::steady_clock::now()<until)
    {
        s.Tick(gpuBackend);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    assert(!s.Busy() && s.Linear().revision==3 && !s.DisplayIsGpu() && gpuQueues==3);
}

int main()
{
    ImGui::CreateContext();
    auto& io=ImGui::GetIO();
    io.IniFilename=nullptr;io.DisplaySize={1000,768};io.DeltaTime=1.f/60;
    unsigned char* pixels=nullptr;int w,h;io.Fonts->GetTexDataAsRGBA32(&pixels,&w,&h);assert(pixels);
    auto& v=W::Detail::View();
    v.recipe={121,{11.18521121,21.58521121,31.28521121},2.6123456789};
    Frame();Frame();Drain();
    const auto beforeSave=v.session.Revision();
    Click("レシピを保存");
    assert(saves==1 && !payload.empty() && v.fileStatus=="saved" && v.session.Revision()==beforeSave);
    v.recipe={45,{10,15,20},1};
    v.quality=0;v.projection=1;v.yawDegrees=38;v.pitchDegrees=-16;v.exposure=3;
    assert(v.session.SetExposure(3));
    v.opacity=true;v.session.SetOpacityView(true);
    Click("レシピを開く");
    assert(opens==1 && v.fileStatus=="opened" && v.recipe.seed==121 && v.recipe.emissionIntensity==2.6123456789);
    assert(v.recipe.halfExtentMetres.x==11.18521121 && v.recipe.halfExtentMetres.y==21.58521121 &&
           v.recipe.halfExtentMetres.z==31.28521121);
    assert(v.quality==0 && v.projection==1 && v.yawDegrees==38 && v.pitchDegrees==-16 &&
           v.opacity && v.session.OpacityView() && v.session.Exposure()==3);
    assert(v.session.Revision()==beforeSave+1 && v.session.Linear().revision==beforeSave);
    Drain();
    assert(v.session.Linear().revision==beforeSave+1 && v.session.Display().revision==beforeSave+1);
    failOpen=true;Click("レシピを開く");
    assert(opens==2 && v.recipe.seed==121 && v.session.Revision()==beforeSave+1);
    CheckGpuRouting();
    ImGui::DestroyContext();W::Shutdown();
    std::puts("Field Studio volume: real ImGui Save/Open gestures, full double precision, retained view, stale guard, GPU revision/CPU fallback and malformed file passed (file API doubles).");
}
