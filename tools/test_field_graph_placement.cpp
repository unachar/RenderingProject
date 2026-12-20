#include "editor/fieldgraphplacement.h"

#include <cassert>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <thread>

namespace P = FieldGraphPlacement;
namespace fs = std::filesystem;
using namespace std::chrono_literals;

struct Fixture
{
    fs::path base = fs::temp_directory_path() /
        ("rp-field-place-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::path root = base / "asset";
    fs::path source = root / "Sphere.FIELDGRAPH";
    Fixture() { assert(fs::create_directories(root)); }
    ~Fixture() { std::error_code e; fs::remove_all(base,e); }
    static void Write(const fs::path& path, std::string_view text)
    {
        std::ofstream f(path,std::ios::binary);
        assert(f.write(text.data(),static_cast<std::streamsize>(text.size())));
    }
};

constexpr auto good = "RP_FIELD_GRAPH 1\nnodes 1\noutput 1\nbake 16 2\nnode 1 0 0 0 0 0 0 0 1 0 0 0 0\n";
constexpr auto noOutput = "RP_FIELD_GRAPH 1\nnodes 0\noutput 0\nbake 16 2\n";
constexpr auto openBoundary = "RP_FIELD_GRAPH 1\nnodes 1\noutput 1\nbake 16 2\nnode 1 0 0 0 0 0 0 0 3 0 0 0 0\n";
constexpr P::Context scene{7,0,1,true};

static void VerifyAsset(Fixture& f)
{
    using S=P::Status;
    P::Request request{scene,1,f.root,f.source,{1,2,-3}};
    constexpr auto Prepare = [](const auto& req){ return P::Prepare(req); };
    Fixture::Write(f.source,good);
    const auto value=Prepare(request);
    assert(value.status==S::Ready && value.name=="Sphere" && !value.mesh.indices.empty());
    for (const auto idx:value.mesh.indices) assert(idx<value.mesh.vertices.size());
    assert(value.mesh.indices.size() * 48u <= UnifiedField::FieldGraphAuthoring::TriangleListByteBudget);
    const auto same=Prepare(request);
    assert(same.status==S::Ready && value.mesh.indices==same.mesh.indices &&
           value.mesh.vertices.size()==same.mesh.vertices.size());

    auto bad=request;
    bad.source=bad.source.filename();
    assert(Prepare(bad).status==S::InvalidRequest);
    bad=request; bad.source=bad.source.parent_path()/".field-recipe-11-2.tmp";
    Fixture::Write(bad.source,good);
    assert(Prepare(bad).status==S::InvalidRequest);
    bad=request; bad.source=bad.source.parent_path()/"folder.fieldgraph";
    fs::create_directory(bad.source);
    assert(Prepare(bad).status==S::NotRegular);
    const auto outside=f.base/"outside.fieldgraph";
    Fixture::Write(outside,good);
    bad=request; bad.source=outside;
    assert(Prepare(bad).status==S::OutsideRoot);
    bad.source=f.root/".."/outside.filename();
    assert(Prepare(bad).status==S::OutsideRoot);
    bad.source=f.root/"missing.fieldgraph";
    assert(Prepare(bad).status==S::ReadFailed);
    bad.source=f.root/"alternate:data.fieldgraph";
    assert(Prepare(bad).status==S::InvalidRequest);

    const auto linked=f.root/"linked.fieldgraph";
    std::error_code error;
    fs::create_symlink(outside,linked,error);
    if (!error)
    {
        bad.source=linked;
        assert(Prepare(bad).status==S::Symlink);
        const auto internal=f.root/"internal.fieldgraph";
        fs::create_symlink(f.source,internal);
        bad.source=internal;
        assert(Prepare(bad).status==S::Symlink);
        const auto linkedDir=f.root/"other";
        fs::create_directory_symlink(f.base,linkedDir);
        bad.source=linkedDir/outside.filename();
        assert(Prepare(bad).status==S::Symlink);
        const auto replaced=f.root/"replaced.fieldgraph";
        Fixture::Write(replaced,good);
        bad.source=replaced;
        const auto changedDuringRead=[&](const fs::path& opened,std::span<char> bytes,std::size_t& count){
            assert(opened==fs::canonical(replaced));
            std::copy_n(good,std::char_traits<char>::length(good),bytes.begin());
            count=std::char_traits<char>::length(good);
            fs::remove(replaced);
            fs::create_symlink(outside,replaced);
            return std::error_code{};
        };
        assert(P::Prepare(bad,changedDuringRead).status==S::Symlink);
        bad.source=linkedDir/outside.filename();
    }
    else
        std::fprintf(stderr,"Symlink fixture unsupported by this environment: %s\n",error.message().c_str());

    unsigned attempted=0;
    const auto deny=[&](const fs::path&,std::span<char>,std::size_t& count){
        ++attempted; count=123;
        return std::make_error_code(std::errc::permission_denied);
    };
    const auto denied=P::Prepare(request,deny);
    assert(denied.status==S::ReadFailed && denied.error==std::errc::permission_denied && attempted==1);
    const auto reject=P::Prepare(bad,deny);
    assert(reject.status!=S::Ready && attempted==1);

    Fixture::Write(f.source,std::string(UnifiedField::FieldGraphAsset::MaxGraphBytes+4096,'X'));
    assert(Prepare(request).status==S::FileLimit);
    const auto reportOverread=[](const fs::path&,std::span<char> bytes,std::size_t& count){
        assert(bytes.size()==UnifiedField::FieldGraphAsset::MaxGraphBytes+1);
        count=bytes.size()+1;
        return std::error_code{};
    };
    assert(P::Prepare(request,reportOverread).status==S::FileLimit);
    Fixture::Write(f.source,"");
    assert(Prepare(request).asset.status==UnifiedField::FieldGraphAsset::Status::Malformed);
    Fixture::Write(f.source,"RP_FIELD_GRAPH 999\n");
    const auto unsupported=Prepare(request);
    assert(unsupported.status==S::ParseFailed &&
           unsupported.asset.status==UnifiedField::FieldGraphAsset::Status::UnsupportedVersion);
    Fixture::Write(f.source,noOutput);
    assert(Prepare(request).status==S::CompileFailed);
    Fixture::Write(f.source,openBoundary);
    const auto unbounded=Prepare(request);
    assert(unbounded.status==S::BakeFailed && unbounded.bake==UnifiedField::FieldGraphAuthoring::BakeStatus::OpenBoundary);
    Fixture::Write(f.source,good);
}

int main()
{
    using S=P::Status;
    Fixture f;
    VerifyAsset(f);
    P::Controller p;
    P::Request request{scene,21,f.root,f.source,{1,2,-3}};
    p.SetContext(scene);
    unsigned publishes=0;
    auto success=[&](const auto& mesh,const char* name,const float* pos) {
        assert(mesh.indices.size()>=3 && std::string_view(name)=="Sphere" &&
               pos[0]==1.f && pos[1]==2.f && pos[2]==-3.f);
        ++publishes;
        return true;
    };
    const auto wait=[&](auto&& publish){
        S result=S::Pending;
        for(int t=0;t<5000 && result==S::Pending;++t)
        {
            result=p.Poll(publish);
            if(result==S::Pending) std::this_thread::sleep_for(1ms);
        }
        return result;
    };
    auto invalid=request;
    invalid.position[1]=std::numeric_limits<float>::infinity();
    assert(p.Queue(invalid)==S::InvalidRequest);
    assert(p.Queue(request)==S::Accepted && p.Queue(request)==S::Duplicate);
    assert(wait(success)==S::Published && publishes==1);
    assert(p.Poll(success)==S::Idle && p.Queue(request)==S::Duplicate);

    ++request.deliveryId;
    std::promise<void> release;
    auto gate=release.get_future().share();
    assert(p.Queue(request,[gate](const P::Request& r) {
        assert(gate.wait_for(5s)==std::future_status::ready);
        return P::Prepare(r);
    })==S::Accepted);
    constexpr P::Context otherOwner{7,0,2,true};
    p.SetContext(otherOwner);
    p.SetContext(scene); // Switching away and back must not resurrect a result.
    ++request.deliveryId;
    assert(p.Queue(request)==S::Busy && p.Poll(success)==S::Pending && publishes==1);
    release.set_value();
    assert(wait(success)==S::Stale && publishes==1);
    constexpr P::Context playing{7,1,1,false};
    p.SetContext(playing);
    assert(p.Queue(request)==S::Stale);
    request.context=playing;
    assert(p.Queue(request)==S::InvalidRequest);

    constexpr P::Context afterPlay{7,1,1,true};
    request.context=afterPlay;
    p.SetContext(afterPlay);
    assert(p.Queue(request)==S::Accepted);
    const auto failedUpload=[&](const auto&,const char*,const float*) { return false; };
    assert(wait(failedUpload)==S::PublishFailed && publishes==1 && p.Poll(success)==S::Idle &&
           p.Queue(request)==S::Duplicate);

    ++request.deliveryId;
    Fixture::Write(f.source,openBoundary);
    assert(p.Queue(request)==S::Accepted && wait(success)==S::BakeFailed && publishes==1);

    ++request.deliveryId;
    Fixture::Write(f.source,good);
    assert(p.Queue(request)==S::Accepted);
    p.Cancel();
    assert(wait(success)==S::Stale && publishes==1);

    ++request.deliveryId;
    assert(p.Queue(request,[](const P::Request&) -> P::Result { throw 42; })==S::Accepted &&
           wait(success)==S::WorkerFailed && publishes==1);
    ++request.deliveryId;
    assert(p.Queue(request)==S::Accepted);
    const auto throwingUpload=[](const auto&,const char*,const float*) -> bool { throw 42; };
    assert(wait(throwingUpload)==S::PublishFailed && p.Poll(throwingUpload)==S::Idle && publishes==1);
    std::puts("Field graph placement: real CPU mesh, bounded/canonical input, failed/stale/private async work, one publication.");
}
