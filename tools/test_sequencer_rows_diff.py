"""Compare production BuildRows and CollectRowTracks without requiring the Windows editor.

Usage: python3 tools/test_sequencer_rows_diff.py [baseline revision]
The fixture supplies backend observations and replaces ImGui's row-ID hash with a
deterministic hash. Row construction, track data, labels and classification are
taken from the repository; this does not exercise ImGui input/layout or DX12.
"""
from pathlib import Path
import os
import shlex
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
baseline = sys.argv[1] if len(sys.argv) > 1 else "c1b43e0c291d6e32f1c37706b0f22e5d5dea1f00"
path = "source/editor/sequencerwindow.cpp"
now = (root / path).read_text(encoding="utf-8-sig")
old = subprocess.check_output(["git", "show", f"{baseline}:{path}"], cwd=root).decode("utf-8-sig")
header = (root / "source/editor/sequencerwindow.h").read_text(encoding="utf-8-sig")
backend = (root / "source/editor/sequencerbackend.h").read_text(encoding="utf-8-sig")
curve = (root / "source/entities/timelinecurve.h").read_text(encoding="utf-8-sig")
timeline = (root / "source/entities/timelinecomponent.h").read_text(encoding="utf-8-sig")


def between(text, start, end):
    i = text.index(start)
    return text[i:text.index(end, i)]


def fn(text, start):
    i = text.index(start)
    braces = text.index("{", i)
    depth = 1
    for j in range(braces + 1, len(text)):
        depth += (text[j] == "{") - (text[j] == "}")
        if depth == 0:
            return text[i:j+1]
    raise ValueError(start)


prefix = """
#include <algorithm>
#include <array>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <tuple>
#include <vector>
#include "sequencertrackindex.h"
using std::string;
using std::vector;
using EntityID = uint32_t;
using ImGuiID = uint32_t;
constexpr EntityID g_kINVALID_ENTITY = UINT32_MAX;
size_t probes = 0;
template<class It> It countFind(It begin, It end, int value) {
    for (; begin != end; ++begin) {
        ++probes;
        if (*begin == value) break;
    }
    return begin;
}
namespace DirectX { struct XMFLOAT4 { float x,y,z,w; }; }
"""
program = (
    prefix + timeline[timeline.index("enum class TimelineProperty"):]
    + between(backend, "enum class SequencerEntityKind", "class ISequencerBackend")
    + "namespace TimelineCurve {" + fn(curve, "inline int ValueDimension(")
    + fn(curve, "inline bool IsColorProperty(") + "}\n"
    + "\n".join(fn(now, name) for name in ["const char* ChannelName(", "const char* PropertyLabel(",
                                           "bool IsTransformProperty(", "bool HasChannelRows("])
    + """
uint32_t ImHashData(const void* bytes, size_t n) {
    uint32_t h = 0; for(size_t i = 0; i < n; ++i) h = h * 31 + static_cast<const uint8_t*>(bytes)[i];
    return h;
}
struct Backend {
    int frame = 0;
    SequencerEntityKind GetEntityKind(EntityID e) const { return static_cast<SequencerEntityKind>((e+frame)%4); }
    bool IsAlive(EntityID e) const { return (e+frame)%9 != 0; }
    const char* GetEntityName(EntityID e) const { return (e+frame)%2 ? "曙" : "夜景"; }
};
"""
    + fn(now, "ImGuiID HashRow(") + "\nclass SequencerWindow { public:\n"
    + between(header, "enum class RowKind", "    struct ClipRef") + """
    vector<Row> m_Rows; vector<EntityID> m_Objects;
    SequencerTrackIndex<g_kINVALID_ENTITY> m_TrackIndex;
    EntityID m_Director = 15; Backend m_Backend;
    void BuildRows(TimelineComponent& timeline);
    void LegacyRows(TimelineComponent& timeline);
    void CollectRowTracks(int rowIndex, vector<int>& tracks) const;
    void LegacyTracks(int rowIndex, vector<int>& tracks) const;
};
"""
    + fn(old, "void SequencerWindow::BuildRows(").replace("::BuildRows", "::LegacyRows")
    + fn(now, "void SequencerWindow::BuildRows(")
    + fn(old, "void SequencerWindow::CollectRowTracks(").replace("::CollectRowTracks", "::LegacyTracks").replace("std::find(", "countFind(")
    + fn(now, "void SequencerWindow::CollectRowTracks(").replace("std::find(", "countFind(")
    + """
int main() {
    TimelineComponent t;
    SequencerWindow old, now;
    std::mt19937 rng(39); size_t comparisons=0, frames=0;
    auto key=[](const SequencerWindow::Row& r) {
        return std::tie(r.Kind,r.Cat,r.Depth,r.HasChildren,r.Open,r.Visible,r.Match,r.Parent,
                        r.Track,r.Channel,r.Monitor,r.Layer,r.Entity,r.Id,r.Height,r.Top,r.ScreenY);
    };
    auto verify=[&]() {
        old.LegacyRows(t); now.BuildRows(t); ++frames;
        assert(old.m_Rows.size()==now.m_Rows.size());
        vector<int> roots(t.Tracks.size()), legacy, actual;
        for(size_t i=0; i<old.m_Rows.size(); ++i) {
            const auto& a=old.m_Rows[i]; const auto& b=now.m_Rows[i];
            assert(key(a)==key(b) && std::strcmp(a.Label,b.Label)==0); ++comparisons;
            if (b.Kind == SequencerWindow::RowKind::Property || b.Kind == SequencerWindow::RowKind::CameraCut) {
                assert(b.Track >= 0 && size_t(b.Track) < roots.size());
                ++roots[b.Track];
            }
            old.LegacyTracks(int(i), legacy); now.CollectRowTracks(int(i), actual);
            assert(legacy == actual);
        }
        for(size_t i=0;i<roots.size();++i)
            assert(roots[i] == int(t.Tracks[i].Target != g_kINVALID_ENTITY));
        for(int invalid : {-1, int(now.m_Rows.size())}) {
            actual = {81,84};
            now.CollectRowTracks(invalid, actual);
            assert(actual.empty());
        }
    };
    auto make=[&](uint32_t target,int prop) {
        TimelineTrackData track; track.Target=target; track.Property=static_cast<TimelineProperty>(prop);
        track.AnimationPaths={"body.vmd","root/顔.vmd","root\\\\layer.vmd"};
        track.Name="軌道"; return track;
    };
    verify();
    for(int p=0; p<=static_cast<int>(TimelineProperty::CameraCut); ++p)
        for(uint32_t id : {0u,1u,77u,UINT32_MAX-1,UINT32_MAX})
            t.Tracks.push_back(make(id,p));
    t.Monitors.resize(3); t.Monitors[0].Target=2; t.Monitors[1].Target=12;
    t.MusicPath="ステージ/夜.wav";
    for(int frame=0;frame<120;++frame) {
        int prop=rng()%25;
        switch(frame%7) {
            case 0: std::shuffle(t.Tracks.begin(),t.Tracks.end(),rng); break;
            case 1: t.Tracks[rng()%t.Tracks.size()].Target=rng()%100; break;
            case 2: t.Tracks[rng()%t.Tracks.size()].Property=static_cast<TimelineProperty>(prop); break;
            case 3: t.Tracks.push_back(make(rng()%8,prop)); break;
            case 4: t.Tracks.erase(t.Tracks.begin()+rng()%t.Tracks.size()); break;
            case 5: t.MusicPath=t.MusicPath.empty()?"夜.wav":""; break;
            default: t.Tracks[rng()%t.Tracks.size()].AnimationPaths.clear(); break;
        }
        old.m_Backend.frame=now.m_Backend.frame=frame; verify(); verify();
    }
    t.Tracks.clear();
    for(int i=0;i<2048;++i) t.Tracks.push_back(make(i%256,i%25));
    verify();
    auto bench=[&](auto func,SequencerWindow& w) {
        std::array<double,11> us{};
        for(auto& run : us) {
            auto start=std::chrono::steady_clock::now();
            (w.*func)(t);
            run=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-start).count();
        }
        std::sort(us.begin(),us.end());return us[us.size()/2];
    };
    double a=bench(&SequencerWindow::LegacyRows,old), b=bench(&SequencerWindow::BuildRows,now);
    for(auto& track:t.Tracks) track.Target=17; // One large summary containing duplicate properties, not duplicate indices.
    verify();
    vector<int> oldTracks,newTracks;
    probes=0; old.LegacyTracks(0,oldTracks); const size_t oldProbes=probes;
    probes=0; now.CollectRowTracks(0,newTracks); const size_t newProbes=probes;
    assert(oldTracks == newTracks && newTracks.size()==t.Tracks.size());
    std::printf("2048-track summary: prior-track equality probes %zu -> %zu\\n",oldProbes,newProbes);
    std::fflush(stdout);
    assert(newProbes == 0);
    std::printf("PASS %zu complete ordered rows and track lists across %zu frames; 2048/256 full BuildRows shared Linux CPU median: %.1f -> %.1f us (illustrative only).\\n",comparisons,frames,a,b);
}
"""
)
with tempfile.TemporaryDirectory() as td:
    p = Path(td)
    (p / "rows.cpp").write_text(program, encoding="utf-8")
    subprocess.run(["c++", "-std=c++17", "-O2", "-Wall", "-Wextra", "-Werror", *shlex.split(os.environ.get("CXXFLAGS", "")),
                    "-I", str(root / "source/editor"), str(p / "rows.cpp"), "-o", str(p / "rows")], check=True)
    subprocess.run([str(p / "rows")], check=True)
