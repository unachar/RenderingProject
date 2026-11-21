#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "directstorageloader.h"
#include <wrl/client.h>
#include <algorithm>
#include <chrono>
#include <fstream>
#include <mutex>
#if __has_include("../../packages/Microsoft.Direct3D.DirectStorage.1.3.0/native/include/dstorage.h")
#include "../../packages/Microsoft.Direct3D.DirectStorage.1.3.0/native/include/dstorage.h"
#define RENDER_HAS_DIRECTSTORAGE 1
#else
#define RENDER_HAS_DIRECTSTORAGE 0
#endif

namespace DirectStorageLoader
{
    namespace
    {
        using Microsoft::WRL::ComPtr;

        std::mutex g_StatsMutex;
        Statistics g_Stats;

        void AddReadStats(uint64_t bytes, bool fallback, double milliseconds)
        {
            std::lock_guard lock(g_StatsMutex);
            ++g_Stats.FileReads;
            g_Stats.FileBytes += bytes;
            g_Stats.FileFallbacks += fallback ? 1 : 0;
            g_Stats.ReadMilliseconds += milliseconds;
        }

        bool ReadWithStream(const std::filesystem::path& path, uint64_t offset, uint64_t bytes, void* destination)
        {
            std::ifstream file(path, std::ios::binary);
            if (!file)
            {
                return false;
            }
            file.seekg(static_cast<std::streamoff>(offset));
            file.read(static_cast<char*>(destination), static_cast<std::streamsize>(bytes));
            return static_cast<uint64_t>(file.gcount()) == bytes;
        }

#if RENDER_HAS_DIRECTSTORAGE
        // 1 回の要求の上限（GPU 転送はステージングバッファ 32 MiB に収める。ファイル → メモリも同じ大きさで分ける）
        constexpr uint64_t kRequestBytes = 16ull * 1024 * 1024;

        struct Library
        {
            HMODULE Module = nullptr;
            ComPtr<IDStorageFactory> Factory;

            Library()
            {
                Module = LoadLibraryExW(L"dstorage.dll", nullptr,
                                        LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
                const auto getFactory =
                    Module ? reinterpret_cast<decltype(&DStorageGetFactory)>(GetProcAddress(Module, "DStorageGetFactory"))
                           : nullptr;
                if (!getFactory || FAILED(getFactory(IID_PPV_ARGS(&Factory))))
                {
                    Factory.Reset();
                }
            }
        };

        Library& Shared()
        {
            static Library library;
            return library;
        }

        struct Queue
        {
            ComPtr<IDStorageQueue2> Value;
            ComPtr<IDStorageStatusArray> Status;
            HANDLE Completed = nullptr;

            bool Create(DSTORAGE_REQUEST_SOURCE_TYPE source, ID3D12Device* device, const char* name)
            {
                auto& library = Shared();
                if (!library.Factory)
                {
                    return false;
                }
                Completed = CreateEventW(nullptr, FALSE, FALSE, nullptr);
                DSTORAGE_QUEUE_DESC desc{};
                desc.SourceType = source;
                desc.Capacity = DSTORAGE_MAX_QUEUE_CAPACITY;
                desc.Priority = DSTORAGE_PRIORITY_NORMAL;
                desc.Name = name;
                desc.Device = device;
                if (!Completed || FAILED(library.Factory->CreateQueue(&desc, IID_PPV_ARGS(&Value))) ||
                    FAILED(library.Factory->CreateStatusArray(1, name, IID_PPV_ARGS(&Status))))
                {
                    Release();
                    return false;
                }
                return true;
            }

            bool SubmitAndWait()
            {
                Value->EnqueueStatus(Status.Get(), 0);
                Value->EnqueueSetEvent(Completed);
                Value->Submit();
                WaitForSingleObject(Completed, INFINITE);
                return SUCCEEDED(Status->GetHResult(0));
            }

            void Release()
            {
                Status.Reset();
                Value.Reset();
                if (Completed)
                {
                    CloseHandle(Completed);
                    Completed = nullptr;
                }
            }

            ~Queue()
            {
                Release();
            }
        };

        bool ReadDirectStorage(const std::filesystem::path& path, uint64_t offset, uint64_t bytes, void* destination)
        {
            thread_local Queue queue;
            thread_local bool tried = false;
            if (!queue.Value)
            {
                if (tried)
                {
                    return false;
                }
                tried = true;
                if (!queue.Create(DSTORAGE_REQUEST_SOURCE_FILE, nullptr, "Render asset file reads"))
                {
                    return false;
                }
            }
            ComPtr<IDStorageFile> file;
            if (FAILED(Shared().Factory->OpenFile(path.c_str(), IID_PPV_ARGS(&file))))
            {
                return false;
            }
            auto* output = static_cast<uint8_t*>(destination);
            for (uint64_t done = 0; done < bytes;)
            {
                const uint32_t size = static_cast<uint32_t>(std::min(kRequestBytes, bytes - done));
                DSTORAGE_REQUEST request{};
                request.Options.SourceType = DSTORAGE_REQUEST_SOURCE_FILE;
                request.Options.DestinationType = DSTORAGE_REQUEST_DESTINATION_MEMORY;
                request.Source.File = {file.Get(), offset + done, size};
                request.Destination.Memory = {output + done, size};
                request.UncompressedSize = size;
                queue.Value->EnqueueRequest(&request);
                done += size;
            }
            const bool ok = queue.SubmitAndWait();
            file->Close();
            return ok;
        }

        std::mutex g_UploadMutex;
        Queue g_UploadQueue;
        ID3D12Device* g_UploadDevice = nullptr;
        bool g_UploadTried = false;
#endif
    } // namespace

    bool Available()
    {
#if RENDER_HAS_DIRECTSTORAGE
        return Shared().Factory != nullptr;
#else
        return false;
#endif
    }

    bool ReadFile(const std::filesystem::path& path, uint64_t offset, uint64_t bytes, void* destination)
    {
        if (bytes == 0)
        {
            return true;
        }
        if (!destination)
        {
            return false;
        }
        const auto begin = std::chrono::steady_clock::now();
        bool ok = false;
        bool fallback = true;
#if RENDER_HAS_DIRECTSTORAGE
        ok = ReadDirectStorage(path, offset, bytes, destination);
        fallback = !ok;
#endif
        if (!ok)
        {
            ok = ReadWithStream(path, offset, bytes, destination);
        }
        AddReadStats(ok ? bytes : 0, fallback,
                     std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count());
        return ok;
    }

    bool ReadWholeFile(const std::filesystem::path& path, std::vector<uint8_t>& bytes, uint64_t maximumBytes)
    {
        bytes.clear();
        std::error_code error;
        const uint64_t size = std::filesystem::file_size(path, error);
        if (error || size == 0 || size > maximumBytes)
        {
            return false;
        }
        bytes.resize(static_cast<size_t>(size));
        if (!ReadFile(path, 0, size, bytes.data()))
        {
            bytes.clear();
            return false;
        }
        return true;
    }

    bool UploadBuffers(ID3D12Device* device, const std::vector<BufferUpload>& uploads)
    {
#if RENDER_HAS_DIRECTSTORAGE
        if (!device || uploads.empty())
        {
            return uploads.empty();
        }
        const auto begin = std::chrono::steady_clock::now();
        std::lock_guard lock(g_UploadMutex);
        if (g_UploadDevice != device)
        {
            g_UploadQueue.Release();
            g_UploadDevice = device;
            g_UploadTried = false;
        }
        if (!g_UploadQueue.Value)
        {
            if (g_UploadTried)
            {
                return false;
            }
            g_UploadTried = true;
            if (!g_UploadQueue.Create(DSTORAGE_REQUEST_SOURCE_MEMORY, device, "Render geometry uploads"))
            {
                return false;
            }
        }
        uint64_t requests = 0, totalBytes = 0;
        for (const auto& upload : uploads)
        {
            if (!upload.Destination || !upload.Source)
            {
                continue;
            }
            const auto* source = static_cast<const uint8_t*>(upload.Source);
            for (uint64_t done = 0; done < upload.Bytes;)
            {
                const uint32_t size = static_cast<uint32_t>(std::min(kRequestBytes, upload.Bytes - done));
                DSTORAGE_REQUEST request{};
                request.Options.SourceType = DSTORAGE_REQUEST_SOURCE_MEMORY;
                request.Options.DestinationType = DSTORAGE_REQUEST_DESTINATION_BUFFER;
                request.Source.Memory = {source + done, size};
                request.Destination.Buffer = {upload.Destination, upload.DestinationOffset + done, size};
                request.UncompressedSize = size;
                g_UploadQueue.Value->EnqueueRequest(&request);
                done += size;
                ++requests;
            }
            totalBytes += upload.Bytes;
        }
        const bool ok = g_UploadQueue.SubmitAndWait();
        std::lock_guard statsLock(g_StatsMutex);
        ++g_Stats.Uploads;
        g_Stats.UploadRequests += requests;
        g_Stats.UploadBytes += ok ? totalBytes : 0;
        g_Stats.UploadFailures += ok ? 0 : 1;
        g_Stats.UploadMilliseconds +=
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
        return ok;
#else
        (void)device;
        return uploads.empty();
#endif
    }

    Statistics GetStatistics()
    {
        std::lock_guard lock(g_StatsMutex);
        Statistics stats = g_Stats;
        stats.Available = Available();
        return stats;
    }

    void Shutdown()
    {
#if RENDER_HAS_DIRECTSTORAGE
        std::lock_guard lock(g_UploadMutex);
        g_UploadQueue.Release();
        g_UploadDevice = nullptr;
        g_UploadTried = false;
#endif
    }
} // namespace DirectStorageLoader
