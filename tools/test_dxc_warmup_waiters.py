"""Race DXC warmup consumers and startup cleanup against the real worker (C++20; no GPU)."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

SOURCE = (Path(__file__).resolve().parents[1] / "source/dxcshaderwarmup.cpp").read_text(encoding="utf-8")


def section(start, end):
    first = SOURCE.index(start)
    return SOURCE[first:SOURCE.index(end, first)]


FIXTURE = r"""
#include <cassert>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <future>
#include <latch>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

using HRESULT = int;
using DWORD = unsigned;
constexpr int E_FAIL = -1, THREAD_PRIORITY_BELOW_NORMAL = -1;
int GetCurrentThread() { return 0; }
void SetThreadPriority(int, int) {}
void WriteGraphicsLog(const char*, ...) {}
bool ReadEnvironmentFlag(const char*) { return true; }
void SaveManifest(const auto&) { assert(false); }
struct ID3DBlob {} object, diagnostic;
template<class T> struct ComPtr {
    T* value = nullptr;
    T* Detach() { return std::exchange(value, nullptr); }
    void Reset() { value = nullptr; }
};

bool fail, finishFirst;
std::latch compiling{1}, waiting{2}, cleaned{1};
HRESULT DxcCompileWithArguments(const auto&, ComPtr<ID3DBlob>* code, ComPtr<ID3DBlob>* errors) {
    compiling.count_down();
    waiting.wait();  // Publish only after both consumers saw Running.
    if (!fail) code->value = &object;
    errors->value = &diagnostic;
    return fail ? E_FAIL : 0;
}

void FinishStartup();
struct ObservedCompletion {
    std::condition_variable event;
    void wait(std::unique_lock<std::mutex>& lock, auto ready) {
        if (!ready()) {
            waiting.count_down();
            if (finishFirst) {
                // Schedule cleanup between publication and the consumer reacquiring the lock.
                lock.unlock();
                cleaned.wait();
                lock.lock();
            }
        }
        event.wait(lock, ready);
    }
    void notify_all() {
        if (finishFirst) {
            FinishStartup();
            cleaned.count_down();
        }
        event.notify_all();
    }
};
""" + section("enum class RequestState", "bool ReadEnvironmentFlag(").replace(
    "std::condition_variable RequestCompleted;", "ObservedCompletion RequestCompleted;") + \
    section("Request* TakeNextQueuedRequest(", "} // namespace") + \
    section("bool TryTakeResult(", "size_t CookManifest(") + r"""
bool consume() {
    ID3DBlob *code = nullptr, *errors = nullptr;
    HRESULT result = 42;
    bool taken = TryTakeResult(1, &code, &errors, result);
    if (taken) {
        assert(result == (fail ? E_FAIL : 0));
        assert(code == (fail ? nullptr : &object) && errors == &diagnostic);
    } else {
        assert(result == 42 && !code && !errors);  // Caller will use the normal compiler/cache path.
    }
    return taken;
}

int main(int argc, char** argv) {
    assert(argc == 2);
    fail = std::string(argv[1]) == "failure";
    finishFirst = std::string(argv[1]) == "cleanup";
    auto& state = State();
    state.Recording = true;
    state.Requests.try_emplace(0);
    state.Requests.try_emplace(1);
    state.Queue = {0, 1};
    HRESULT result = 42;
    assert(!TryTakeResult(0, nullptr, nullptr, result));  // Cancel queued work.
    std::thread worker(WorkerLoop);
    compiling.wait();
    auto a = std::async(std::launch::async, consume);
    auto b = std::async(std::launch::async, consume);
    worker.join();
    const int taken = int(a.get()) + int(b.get());
    assert(taken == (finishFirst ? 0 : 1));
    assert(state.CompiledCount == 1 && state.ClaimedCount == unsigned(taken));
    assert(state.Requests.at(1).State == RequestState::Claimed && !consume());
    FinishStartup();
    assert(!state.Recording);
}
"""


def test_warmup_waiters():
    compiler = os.environ.get("CXX") or ("cl" if shutil.which("cl") else "c++")
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        (work / "test.cpp").write_text(FIXTURE, encoding="utf-8")
        if Path(compiler).stem.lower() == "cl":
            flags = ["/nologo", "/std:c++20", "/EHsc", "/utf-8", "/O2"]
        else:
            flags = ["-std=c++20", "-O2", "-pthread", "-o", "test.exe"]
        subprocess.run([compiler, *flags, "test.cpp"], cwd=work, check=True, timeout=60)
        for case in ("success", "failure", "cleanup"):
            subprocess.run([str(work / "test.exe"), case], cwd=work, check=True, timeout=5)
    print("Warmup waiters: single-owner success/failure, cleanup and queued fallback passed")


if __name__ == "__main__":
    test_warmup_waiters()
