"""C++20: python tools/test_startup_asset_gate.py (MSVC x64 or GCC; no OS window).

Exercise the startup loop with Dear ImGui docking, real asynchronous directory
scans, and the CPU thumbnail cache. Substitute the clock, Win32 pump and GPU.
"""
import os
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
editor = root / "source/editor"
assets = root / "source/assets"
imgui = root / "External/ImGUI"


def section(path, start, end):
    text = (editor / path).read_text(encoding="utf-8-sig")
    first = text.index(start)
    return text[first:text.index(end, first)]


def browser(start, end):
    return section("editorassets.cpp", start, end)


loop = section("../main.cpp", "        const auto preparationStart =", "\n    }\n    splash.Complete();")
source = r"""
#include <imgui_internal.h>
#include "assetbrowserlisting.h"
#include "thumbnailcache.h"
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <thread>

using namespace std;
string scenario;
int frame, idleFrame, browserDraws, changedAt;
bool m_AssetBrowserRescan;
struct ImGuiManager { static bool StartupAssetBrowserReady(); };
""" + browser("    AssetBrowserListing startupListing;", "    // アセットブラウザ内") + \
    browser("bool ImGuiManager::StartupAssetBrowserReady()", "\nnamespace") + r"""
void drawListing() {
    ++browserDraws;
    static filesystem::path listedDirectory;
    const filesystem::path m_CurrentAssetDirectory =
        scenario == "empty" ? "empty" : scenario == "missing" ? "missing" :
        (scenario == "change" && changedAt) ? "other" : "asset";
    unordered_map<string, AssetHandle> browserHandles;
""" + browser("    auto& listing = startupListing;", "    static vector<AssetBrowserItem>") + \
    browser("    const bool directoryChanged = listedDirectory", "    if (listingChanged || directoryChanged ||") + r"""
    listedDirectory = m_CurrentAssetDirectory;
    ImGui::Text("%zu items", listing.Items().size());
}

ThumbnailCache cache;
struct Entry { int LastUsedFrame; };
unordered_map<AssetHandle, Entry> entries;
struct AssetThumbnailManager { static bool HasPendingVisibleAssets(); };
""" + section("assetthumbnailmanager.cpp", "bool AssetThumbnailManager::HasPendingVisibleAssets()",
              "void AssetThumbnailManager::Refresh()") + r"""
constexpr auto browserName = "Content###EditorArea_assets";
constexpr auto consoleName = "Console###EditorArea_console";

void context() {
    ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    io.DisplaySize = {1280, 760};
    io.DeltaTime = (scenario == "slow" || scenario == "empty") ? 0.60f : 0.0001f;
    io.Fonts->AddFontDefault();
}

void dock(bool seed) {
    ImGui::SetNextWindowSize({900, 500});
    ImGui::Begin("EditorDockSpace", nullptr, ImGuiWindowFlags_NoDocking);
    const auto id = ImGui::GetID("MainEditorDockSpace");
    if (seed && ImGui::GetFrameCount() == 1) {
        ImGui::DockBuilderAddNode(id, ImGuiDockNodeFlags_DockSpace);
        ImGui::DockBuilderSetNodeSize(id, ImGui::GetContentRegionAvail());
        ImGui::DockBuilderDockWindow(browserName, id);
        ImGui::DockBuilderDockWindow(consoleName, id);
        ImGui::DockBuilderFinish(id);
    }
    ImGui::DockSpace(id);
    ImGui::End();
    if (ImGui::Begin(browserName) && !seed) drawListing();
    ImGui::End();
    if (ImGui::Begin(consoleName)) ImGui::TextUnformatted("Log");
    ImGui::End();
}

void restoreConsole() {
    for (int i = 0; i < 8; ++i) {
        ImGui::NewFrame();
        if (i == 4) ImGui::SetWindowFocus(consoleName);
        dock(true);
        ImGui::Render();
    }
    assert(ImGui::FindWindowByName(consoleName)->DockTabIsVisible);
    const string saved = ImGui::SaveIniSettingsToMemory();
    ImGui::DestroyContext();
    context();
    ImGui::LoadIniSettingsFromMemory(saved.c_str(), saved.size());
}

namespace Engine {
void Uninit() { assert(false); }
void Run() {
    ++frame;
    // Trigger on the final compose, regardless of worker scheduling on this machine.
    if (frame >= 4 && !changedAt && !startupListing.Loading()) changedAt = frame;
    cache.BeginFrame(frame);
    ImGui::NewFrame();
    if (scenario == "console") {
        dock(false);
    } else if ((scenario == "activate" && frame >= 4) || (scenario == "hide" && frame == 1) ||
               scenario == "slow" || scenario == "rescan" || scenario == "change" ||
               scenario == "empty" || scenario == "missing") {
        m_AssetBrowserRescan = scenario == "rescan" && frame == changedAt;
        if (ImGui::Begin(browserName)) drawListing();
        ImGui::End();
    }
    if ((scenario == "thumbnail" && frame >= 4) || (scenario == "recent" && frame == 3) ||
        scenario == "nearby") {
        entries[1].LastUsedFrame = frame;
        cache.Request(1, scenario == "nearby" ? ThumbnailPriority::Nearby : ThumbnailPriority::Visible);
    }
    if (scenario == "thumbnail" && frame == 6) {
        auto ticket = cache.TakeNext();
        if (!ticket || !cache.Complete(*ticket, true)) std::abort();
    }
    ImGui::Render();
    std::this_thread::yield();
}
}
namespace GraphicsDevice { void WaitForGpuIdle() { idleFrame = frame; } }
struct { int message; } msg;
struct { void SetProgress(int) {} } splash;
constexpr int PM_REMOVE = 1, WM_QUIT = 2, QS_ALLINPUT = 3, MWMO_INPUTAVAILABLE = 4;
bool PeekMessage(auto...) { return false; }
void DispatchMessage(auto...) {}
void TranslateMessage(auto...) {}
void MsgWaitForMultipleObjectsEx(auto...) {}
void WriteGraphicsLog(const char*, ...) {}
bool HasStartupBackgroundWork() {
    return scenario == "timeout" || (scenario == "shader" && frame == 4);
}
auto now() { return chrono::steady_clock::time_point(chrono::milliseconds(frame * 100)); }

int startup() {
""" + loop.replace("std::chrono::steady_clock::now()", "now()") + r"""
    return 0;
}

int main(int argc, char** argv) {
    assert(argc == 2);
    scenario = argv[1];
    context();
    if (scenario == "console") restoreConsole();
    if (startup() != 0) return 2;
    bool ok = idleFrame == frame && frame >= 4;
    if (scenario == "console") {
        ok &= frame == 4 && browserDraws == 1 && ImGui::FindWindowByName(consoleName)->DockTabIsVisible;
    } else if (scenario == "hide") {
        ok &= frame == 4 && browserDraws == 1;
    } else if (scenario == "activate" || scenario == "rescan") {
        ok &= changedAt && frame >= changedAt + 2 && startupListing.Items().size() == 1 && !startupListing.Loading();
    } else if (scenario == "slow") {
        ok &= startupListing.Items().size() == 1;
    } else if (scenario == "empty") {
        ok &= startupListing.Items().empty() && !startupListing.Error();
    } else if (scenario == "missing") {
        ok &= bool(startupListing.Error());
    } else if (scenario == "change") {
        ok &= changedAt && frame >= changedAt + 2 && startupListing.Items().size() == 1 &&
              startupListing.Items()[0].Name == "new.mat";
    } else if (scenario == "thumbnail") {
        ok &= frame == 7 && cache.Find(1)->State == ThumbnailState::Ready;
    } else if (scenario == "recent") {
        ok &= frame == 6;
    } else if (scenario == "shader") {
        ok &= frame == 8;
    } else if (scenario == "timeout") {
        ok = frame == 3001 && idleFrame == 0;
    } else {
        ok &= frame == 4;
    }
    printf("%s: %s frames=%d idle=%d submissions=%d\n", ok ? "PASS" : "FAIL",
           argv[1], frame, idleFrame, browserDraws);
    ImGui::DestroyContext();
    return !ok;
}
"""


def main():
    with tempfile.TemporaryDirectory(prefix="startup-gate-") as temp:
        work = Path(temp)
        (work / "test.cpp").write_text(source, encoding="utf-8")
        (work / "asset").mkdir()
        (work / "asset/material.mat").touch()
        (work / "other").mkdir()
        (work / "other/new.mat").touch()
        (work / "empty").mkdir()
        sources = [imgui / f"imgui{part}.cpp" for part in ("", "_draw", "_tables", "_widgets")]
        if os.name == "nt":
            command = ["cl", "/nologo", "/std:c++20", "/EHsc", "/utf-8", f"/I{imgui}", f"/I{editor}",
                       f"/I{assets}", "/Fe:test.exe"]
        else:
            command = ["c++", "-std=c++20", "-pthread", f"-I{imgui}", f"-I{editor}", f"-I{assets}", "-o", "test.exe"]
        subprocess.run([*command, "test.cpp", assets / "thumbnailcache.cpp", *sources], cwd=work, check=True)
        failures = []
        for name in ("console", "hide", "activate", "rescan", "slow", "change", "empty", "missing",
                     "thumbnail", "recent", "nearby", "shader", "timeout"):
            if subprocess.run([work / "test.exe", name], cwd=work, timeout=15).returncode:
                failures.append(name)
        if failures:
            raise SystemExit("Startup regressions: " + ", ".join(failures))


if __name__ == "__main__":
    main()
