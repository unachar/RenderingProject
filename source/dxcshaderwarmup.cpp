#include "pch.h"
#include "dxcshaderwarmup.h"

#include "cachefile.h"
#include "cachepaths.h"
#include "dxccompiler.h"
#include "rendering/graphicslog.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace DxcShaderWarmup
{
    namespace
    {
        constexpr char kManifestHeader[] = "dxc-startup-warmup-v1";
        constexpr char kArgumentSeparator = '\x1f';
        constexpr size_t kMaximumManifestBytes = 16u * 1024u * 1024u;
        constexpr size_t kMaximumManifestRequests = 1024;
        // 重いシェーダー 1 本で DXC が数百 MB 使うことがあるため、上限を設けてメモリを使い切らないようにする。
        constexpr unsigned kMaximumWorkers = 8;

        // DxcCompileWithArguments を実行中のスレッドの数（先行コンパイル以外の裏のコンパイルも含む）。
        std::atomic<int> g_CompilesInFlight{0};

        enum class RequestState
        {
            Queued,  // ワーカーの着手待ち
            Running, // ワーカーがコンパイル中
            Done,    // 結果あり（まだ受け取られていない）
            Claimed, // 受け取り済み、または取り消し済み
        };

        struct Request
        {
            std::vector<std::wstring> Arguments;
            RequestState State = RequestState::Queued;
            HRESULT Result = E_FAIL;
            ComPtr<ID3DBlob> Code;
            ComPtr<ID3DBlob> Errors;
        };

        struct WarmupState
        {
            std::mutex Mutex;
            std::condition_variable RequestCompleted;
            // Start でまとめて作り、以降は要素を増やさない（ワーカーと受け取り側が参照を持ち合うため）。
            std::unordered_map<uint64_t, Request> Requests;
            std::deque<uint64_t> Queue;
            bool Stopping = false;

            // ローディング画面は裏のパイプライン作成（反射 / GI）の完了まで待つので、起動全体の時間は
            // 最も重いシェーダー（RayReflectionsCS の lib_6_10、単体で 100 秒以上）で決まる。
            // そのため、マニフェストではバックグラウンドのスレッドの要求を先に並べ、早く着手させる。
            bool Recording = false;
            DWORD MainThreadId = 0;
            std::vector<std::vector<std::wstring>> MainThreadRequests;
            std::vector<std::vector<std::wstring>> BackgroundRequests;
            std::unordered_set<uint64_t> RecordedKeys;

            size_t ClaimedCount = 0;
            size_t CompiledCount = 0;
        };

        // デタッチしたワーカーがプロセス終了間際まで参照するため、破棄しない。
        WarmupState& State()
        {
            static WarmupState* state = new WarmupState();
            return *state;
        }

        bool ReadEnvironmentFlag(const char* name)
        {
            char value[8]{};
            return GetEnvironmentVariableA(name, value, sizeof(value)) > 0 && atoi(value) != 0;
        }

        unsigned WorkerCount()
        {
            char value[8]{};
            if (GetEnvironmentVariableA("DX12_SHADER_WARMUP_THREADS", value, sizeof(value)) > 0 && atoi(value) > 0)
            {
                return static_cast<unsigned>(atoi(value));
            }
            // メインスレッドとドライバーのパイプライン生成用に 2 スレッド残す。
            const unsigned hardwareThreads = std::thread::hardware_concurrency();
            unsigned available = 1;
            if (hardwareThreads > 2)
            {
                available = hardwareThreads - 2;
            }
            return (std::min)(available, kMaximumWorkers);
        }

        std::filesystem::path ManifestPath()
        {
            return CachePaths::Directory("Shaders") / "startup-warmup.manifest";
        }

        std::string ToUtf8(const std::wstring& text)
        {
            if (text.empty())
            {
                return {};
            }
            const int length = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0,
                                                   nullptr, nullptr);
            std::string output(static_cast<size_t>((std::max)(length, 0)), '\0');
            WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), output.data(), length,
                                nullptr, nullptr);
            return output;
        }

        std::wstring FromUtf8(const std::string& text)
        {
            if (text.empty())
            {
                return {};
            }
            const int length =
                MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
            std::wstring output(static_cast<size_t>((std::max)(length, 0)), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), output.data(), length);
            return output;
        }

        // 1 行 = 1 要求。引数は 0x1F で区切る（引数にもパスにも現れない制御文字）。
        std::vector<std::vector<std::wstring>> LoadManifest()
        {
            std::vector<char> bytes;
            if (!CacheFile::Load(ManifestPath(), bytes, kMaximumManifestBytes))
            {
                return {};
            }
            std::vector<std::vector<std::wstring>> requests;
            const std::string text(bytes.begin(), bytes.end());
            size_t lineStart = 0;
            bool headerChecked = false;
            while (lineStart < text.size() && requests.size() < kMaximumManifestRequests)
            {
                size_t lineEnd = text.find('\n', lineStart);
                if (lineEnd == std::string::npos)
                {
                    lineEnd = text.size();
                }
                const std::string line = text.substr(lineStart, lineEnd - lineStart);
                lineStart = lineEnd + 1;
                if (!headerChecked)
                {
                    if (line != kManifestHeader)
                    {
                        return {}; // 形式が違う（古い版）。読まずに次回の起動で作り直す。
                    }
                    headerChecked = true;
                    continue;
                }
                std::vector<std::wstring> arguments;
                size_t argumentStart = 0;
                while (argumentStart <= line.size())
                {
                    size_t argumentEnd = line.find(kArgumentSeparator, argumentStart);
                    if (argumentEnd == std::string::npos)
                    {
                        argumentEnd = line.size();
                    }
                    arguments.push_back(FromUtf8(line.substr(argumentStart, argumentEnd - argumentStart)));
                    argumentStart = argumentEnd + 1;
                }
                // 消えたシェーダー（生成ファイルや削除したファイル）は先行コンパイルしない。
                std::error_code error;
                if (!arguments.empty() && !arguments.front().empty() &&
                    std::filesystem::exists(arguments.front(), error))
                {
                    requests.push_back(std::move(arguments));
                }
            }
            return requests;
        }

        void SaveManifest(const std::vector<std::vector<std::wstring>>& requests)
        {
            std::string text = kManifestHeader;
            text += '\n';
            for (const auto& arguments : requests)
            {
                for (size_t i = 0; i < arguments.size(); ++i)
                {
                    if (i > 0)
                    {
                        text += kArgumentSeparator;
                    }
                    text += ToUtf8(arguments[i]);
                }
                text += '\n';
            }
            CacheFile::Store(ManifestPath(), {text.data(), text.size()});
        }

        // キューから着手待ちの要求を 1 つ取り出し、実行中にする。取り消し済みの要求は飛ばす。
        // 呼び出し側が state.Mutex を持っていること。無ければ nullptr。
        Request* TakeNextQueuedRequest(WarmupState& state)
        {
            while (!state.Stopping && !state.Queue.empty())
            {
                const uint64_t key = state.Queue.front();
                state.Queue.pop_front();

                const auto found = state.Requests.find(key);
                if (found == state.Requests.end())
                {
                    continue;
                }
                Request& request = found->second;
                if (request.State != RequestState::Queued)
                {
                    continue; // メインスレッドが先に自分でコンパイルした
                }
                request.State = RequestState::Running;
                return &request;
            }
            return nullptr;
        }

        void WorkerLoop()
        {
            // 起動処理（メインスレッド）とドライバーのパイプライン生成を優先する。
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
            auto& state = State();
            for (;;)
            {
                Request* request = nullptr;
                std::vector<std::wstring> arguments;
                {
                    std::lock_guard lock(state.Mutex);
                    request = TakeNextQueuedRequest(state);
                    if (!request)
                    {
                        return;
                    }
                    arguments = request->Arguments;
                }

                ComPtr<ID3DBlob> code;
                ComPtr<ID3DBlob> errors;
                const HRESULT result = DxcCompileWithArguments(arguments, &code, &errors);
                {
                    std::lock_guard lock(state.Mutex);
                    request->Result = result;
                    request->Code = std::move(code);
                    request->Errors = std::move(errors);
                    request->State = RequestState::Done;
                    ++state.CompiledCount;
                }
                state.RequestCompleted.notify_all();
            }
        }
    } // namespace

    uint64_t RequestKey(const std::vector<std::wstring>& arguments)
    {
        uint64_t hash = 14695981039346656037ull;
        for (const auto& argument : arguments)
        {
            // 終端の 0 も混ぜて、引数の区切りが違う組み合わせを区別する。
            hash = DxcShaderCache::Hash(argument.c_str(), (argument.size() + 1) * sizeof(wchar_t), hash);
        }
        return hash;
    }

    void Start()
    {
        auto& state = State();
        if (ReadEnvironmentFlag("DX12_DISABLE_SHADER_WARMUP"))
        {
            WriteGraphicsLog("Shader warmup: disabled\n");
            return;
        }
        const auto manifest = LoadManifest();
        unsigned workers = 0;
        {
            std::lock_guard lock(state.Mutex);
            state.Recording = true;
            state.MainThreadId = GetCurrentThreadId();
            for (const auto& arguments : manifest)
            {
                const uint64_t key = RequestKey(arguments);
                if (state.Requests.emplace(key, Request{arguments}).second)
                {
                    state.Queue.push_back(key);
                }
            }
            if (!state.Queue.empty())
            {
                workers = (std::min)(WorkerCount(), static_cast<unsigned>(state.Queue.size()));
            }
        }
        for (unsigned i = 0; i < workers; ++i)
        {
            std::thread(WorkerLoop).detach();
        }
        WriteGraphicsLog("Shader warmup: %zu startup requests, %u worker threads\n", manifest.size(), workers);
    }

    void RecordRequest(uint64_t key, const std::vector<std::wstring>& arguments)
    {
        auto& state = State();
        std::lock_guard lock(state.Mutex);
        if (!state.Recording || state.RecordedKeys.size() >= kMaximumManifestRequests)
        {
            return;
        }
        if (!state.RecordedKeys.insert(key).second)
        {
            return;
        }
        if (GetCurrentThreadId() == state.MainThreadId)
        {
            state.MainThreadRequests.push_back(arguments);
        }
        else
        {
            state.BackgroundRequests.push_back(arguments);
        }
    }

    bool TryTakeResult(uint64_t key, ID3DBlob** code, ID3DBlob** errorMessages, HRESULT& result)
    {
        auto& state = State();
        std::unique_lock lock(state.Mutex);
        const auto found = state.Requests.find(key);
        if (found == state.Requests.end())
        {
            return false;
        }
        Request& request = found->second;
        if (request.State == RequestState::Queued || request.State == RequestState::Claimed)
        {
            // 未着手なら呼び出し側が自分でコンパイルする（ワーカーの順番待ちより早い）。
            request.State = RequestState::Claimed;
            return false;
        }
        // 起床してロックを取り直す前に、別の待機スレッドや FinishStartup が結果を回収することがある。
        state.RequestCompleted.wait(lock, [&] { return request.State != RequestState::Running; });
        if (request.State != RequestState::Done)
        {
            return false; // 回収済みなら呼び出し側で通常のキャッシュを引く。
        }
        result = request.Result;
        if (code)
        {
            *code = request.Code.Detach();
        }
        if (errorMessages)
        {
            *errorMessages = request.Errors.Detach();
        }
        request.Code.Reset();
        request.Errors.Reset();
        request.State = RequestState::Claimed;
        ++state.ClaimedCount;
        return true;
    }

    void FinishStartup()
    {
        auto& state = State();
        std::vector<std::vector<std::wstring>> recorded;
        size_t pending = 0;
        size_t claimed = 0;
        size_t compiled = 0;
        {
            std::lock_guard lock(state.Mutex);
            if (!state.Recording)
            {
                return;
            }
            state.Recording = false;
            recorded.swap(state.BackgroundRequests);
            for (auto& arguments : state.MainThreadRequests)
            {
                recorded.push_back(std::move(arguments));
            }
            state.MainThreadRequests.clear();
            state.RecordedKeys.clear();
            for (auto& [key, request] : state.Requests)
            {
                if (request.State == RequestState::Done)
                {
                    // 起動中に使われなかった結果はディスクキャッシュに残っているので、メモリからは捨てる。
                    request.Code.Reset();
                    request.Errors.Reset();
                    request.State = RequestState::Claimed;
                }
                else if (request.State == RequestState::Queued || request.State == RequestState::Running)
                {
                    ++pending;
                }
            }
            claimed = state.ClaimedCount;
            compiled = state.CompiledCount;
        }
        // 自動検証は普段と違う起動手順をとるので、ユーザーの起動用のマニフェストを上書きしない。
        if (!ReadEnvironmentFlag("DX12_VALIDATION_MODE") && !recorded.empty())
        {
            SaveManifest(recorded);
        }
        WriteGraphicsLog("Shader warmup: startup finished (worker compiled %zu, used by startup %zu, pending %zu, "
                         "recorded %zu)\n",
                         compiled, claimed, pending, recorded.size());
    }

    size_t CookManifest(unsigned threadCount)
    {
        const auto manifest = LoadManifest();
        if (manifest.empty())
        {
            return 0;
        }
        const unsigned workers = (std::max)(1u, (std::min)(threadCount, static_cast<unsigned>(manifest.size())));
        // 重いシェーダーから着手できるよう、マニフェストの順（裏のスレッドの要求が先）のまま配る。
        std::atomic<size_t> nextIndex{0};
        // 優先度は下げない。ビルド中は C++ のコンパイルと CPU を分け合い、C++ が終わった後は全スレッドで仕上げる。
        auto cookLoop = [&manifest, &nextIndex] {
            for (;;)
            {
                const size_t index = nextIndex.fetch_add(1);
                if (index >= manifest.size())
                {
                    return;
                }
                ComPtr<ID3DBlob> code;
                ComPtr<ID3DBlob> errors;
                DxcCompileWithArguments(manifest[index], &code, &errors);
            }
        };
        std::vector<std::thread> threads;
        for (unsigned i = 0; i < workers; ++i)
        {
            threads.emplace_back(cookLoop);
        }
        for (auto& thread : threads)
        {
            thread.join();
        }
        return manifest.size();
    }

    void BeginCompile()
    {
        g_CompilesInFlight.fetch_add(1, std::memory_order_relaxed);
    }

    void EndCompile()
    {
        g_CompilesInFlight.fetch_sub(1, std::memory_order_relaxed);
    }

    bool HasPendingWork()
    {
        if (g_CompilesInFlight.load(std::memory_order_relaxed) > 0)
        {
            return true;
        }
        auto& state = State();
        std::lock_guard lock(state.Mutex);
        for (const auto& [key, request] : state.Requests)
        {
            const bool waiting = request.State == RequestState::Queued || request.State == RequestState::Running;
            if (waiting)
            {
                return true;
            }
        }
        return false;
    }

    void Shutdown()
    {
        auto& state = State();
        std::lock_guard lock(state.Mutex);
        state.Stopping = true;
        state.Recording = false;
        state.Queue.clear();
    }
} // namespace DxcShaderWarmup
