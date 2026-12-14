#include "pch.h"
#include "staticmeshbake.h"
#include "../cachepaths.h"
#include "directstorageloader.h"
#include "geometrymegaheap.h"
#include "modelimportutils.h"
#include <imgui.h>
#include <atomic>
#include <chrono>
#include <cstring>
#include <future>
#include <memory>
#include <mutex>

namespace StaticMeshBake
{
    namespace
    {
        constexpr uint32_t kMagic = 0x4B424D53; // "SMBK"
        constexpr uint32_t kHeaderBytes = 64;
        constexpr uint64_t kMaxFileBytes = 4ull * 1024 * 1024 * 1024;
        constexpr uint64_t kStreamAlignment = 16;

        struct Header
        {
            uint32_t Magic = kMagic;
            uint32_t Version = StaticMeshBake::Version;
            uint32_t Flags = 0; // bit0 = isConvert
            uint32_t VertexStride = sizeof(StaticModelVertex);
            uint64_t SourceBytes = 0;
            int64_t SourceTime = 0;
            uint64_t MetadataBytes = 0;
            uint64_t DataBytes = 0;
            uint64_t Identity = 0;
            uint64_t MetadataChecksum = 0;
        };
        static_assert(sizeof(Header) == kHeaderBytes);

        uint64_t Fnv(const void* data, size_t bytes, uint64_t hash = 14695981039346656037ull)
        {
            const auto* p = static_cast<const uint8_t*>(data);
            for (size_t i = 0; i < bytes; ++i)
            {
                hash = (hash ^ p[i]) * 1099511628211ull;
            }
            return hash;
        }

        // 形式に影響する定数（変われば古いベイクは使わない）
        uint64_t BuildIdentity()
        {
            const uint32_t values[] = {StaticMeshBake::Version, StaticMeshData::LodCount,
                                       static_cast<uint32_t>(kToonOutlineModeCount),
                                       static_cast<uint32_t>(sizeof(StaticModelVertex)), 1u /* LOD/TEO の生成規則の版 */};
            return Fnv(values, sizeof(values));
        }

        bool SourceStamp(const std::filesystem::path& source, uint64_t& bytes, int64_t& time)
        {
            std::error_code error;
            bytes = std::filesystem::file_size(source, error);
            if (error)
            {
                return false;
            }
            const auto stamp = std::filesystem::last_write_time(source, error);
            if (error)
            {
                return false;
            }
            time = static_cast<int64_t>(stamp.time_since_epoch().count());
            return true;
        }

        // ---------------------------------------------------------------- 書き出し
        class Writer
        {
          public:
            std::vector<uint8_t> Bytes;
            void Raw(const void* data, size_t bytes)
            {
                const auto* p = static_cast<const uint8_t*>(data);
                Bytes.insert(Bytes.end(), p, p + bytes);
            }
            template <class T> void Value(const T& value)
            {
                static_assert(std::is_trivially_copyable_v<T>);
                Raw(&value, sizeof(T));
            }
            void String(const std::string& value)
            {
                Value(static_cast<uint32_t>(value.size()));
                Raw(value.data(), value.size());
            }
        };

        class Reader
        {
          public:
            Reader(const uint8_t* data, size_t bytes) : m_Data(data), m_Bytes(bytes) {}
            bool Raw(void* output, size_t bytes)
            {
                if (bytes > m_Bytes - m_Offset)
                {
                    m_Failed = true;
                    return false;
                }
                std::memcpy(output, m_Data + m_Offset, bytes);
                m_Offset += bytes;
                return true;
            }
            template <class T> bool Value(T& value)
            {
                return Raw(&value, sizeof(T));
            }
            bool String(std::string& value)
            {
                uint32_t size = 0;
                if (!Value(size) || size > m_Bytes - m_Offset)
                {
                    m_Failed = true;
                    return false;
                }
                value.assign(reinterpret_cast<const char*>(m_Data + m_Offset), size);
                m_Offset += size;
                return true;
            }
            bool Failed() const
            {
                return m_Failed;
            }
            bool AtEnd() const
            {
                return m_Offset == m_Bytes;
            }

          private:
            const uint8_t* m_Data;
            size_t m_Bytes;
            size_t m_Offset = 0;
            bool m_Failed = false;
        };

        struct StreamRef
        {
            uint64_t Offset = 0;
            uint64_t Bytes = 0;
        };

        // メタデータ（スカラー・文字列・ストリームの位置）とデータ（ストリームの中身）を作る
        std::vector<uint8_t> Serialize(const Model& model, const Header& base)
        {
            struct Pending
            {
                const void* Data;
                uint64_t Offset;
                uint64_t Bytes;
            };
            Writer metadata;
            std::vector<Pending> streams;
            uint64_t dataBytes = 0;
            // ストリームは 16 バイト境界に並べ、メタデータには（データ先頭からの位置, 大きさ）を書く
            auto addStream = [&](const void* data, uint64_t bytes) {
                dataBytes = (dataBytes + kStreamAlignment - 1) / kStreamAlignment * kStreamAlignment;
                metadata.Value(StreamRef{bytes ? dataBytes : 0, bytes});
                if (bytes)
                {
                    streams.push_back({data, dataBytes, bytes});
                    dataBytes += bytes;
                }
            };
            metadata.Value(static_cast<uint32_t>(model.Meshes.size()));
            metadata.Value(model.AabbCenter);
            metadata.Value(model.AabbExtents);
            metadata.String(model.ResourceMap);
            for (const Mesh& mesh : model.Meshes)
            {
                metadata.Value(static_cast<int32_t>(mesh.MaterialIndex));
                metadata.String(mesh.MeshName);
                metadata.String(mesh.MaterialName);
                metadata.Value(mesh.MaterialPartId);
                metadata.Value(mesh.SemanticFlags);
                metadata.String(mesh.SemanticKey);
                metadata.Value(static_cast<uint8_t>(mesh.DefaultToonOutlineEnabled ? 1 : 0));
                metadata.Value(mesh.Texture.Type);
                metadata.String(mesh.Texture.Path);
                metadata.String(mesh.Texture.Name);
                metadata.String(std::string(mesh.Texture.Bytes.begin(), mesh.Texture.Bytes.end()));
                addStream(mesh.Vertices.data(), mesh.Vertices.size() * sizeof(StaticModelVertex));
                addStream(mesh.Indices.data(), mesh.Indices.size() * sizeof(uint32_t));
                for (const auto& lod : mesh.LodIndices)
                {
                    addStream(lod.data(), lod.size() * sizeof(uint32_t));
                }
                for (int mode = 0; mode < kToonOutlineModeCount; ++mode)
                {
                    addStream(mesh.TeoVertices[mode].data(), mesh.TeoVertices[mode].size() * sizeof(StaticModelVertex));
                    addStream(mesh.TeoIndices[mode].data(), mesh.TeoIndices[mode].size() * sizeof(uint32_t));
                }
            }
            Header header = base;
            header.MetadataBytes = metadata.Bytes.size();
            header.DataBytes = dataBytes;
            header.Identity = BuildIdentity();
            header.MetadataChecksum = Fnv(metadata.Bytes.data(), metadata.Bytes.size());

            std::vector<uint8_t> file(kHeaderBytes + metadata.Bytes.size() + dataBytes, 0);
            std::memcpy(file.data(), &header, sizeof(header));
            std::memcpy(file.data() + kHeaderBytes, metadata.Bytes.data(), metadata.Bytes.size());
            uint8_t* data = file.data() + kHeaderBytes + metadata.Bytes.size();
            for (const Pending& stream : streams)
            {
                std::memcpy(data + stream.Offset, stream.Data, static_cast<size_t>(stream.Bytes));
            }
            return file;
        }

        bool ValidateHeader(const Header& header, const std::filesystem::path& source, bool isConvert,
                            uint64_t fileBytes)
        {
            if (header.Magic != kMagic || header.Version != StaticMeshBake::Version ||
                header.VertexStride != sizeof(StaticModelVertex) || header.Identity != BuildIdentity() ||
                (header.Flags & 1u) != (isConvert ? 1u : 0u))
            {
                return false;
            }
            if (fileBytes && kHeaderBytes + header.MetadataBytes + header.DataBytes != fileBytes)
            {
                return false;
            }
            uint64_t bytes = 0;
            int64_t time = 0;
            return SourceStamp(source, bytes, time) && bytes == header.SourceBytes && time == header.SourceTime;
        }

        template <class T> bool CopyStream(const uint8_t* data, uint64_t dataBytes, const StreamRef& ref, std::vector<T>& out)
        {
            if (ref.Bytes % sizeof(T) != 0 || ref.Offset > dataBytes || ref.Bytes > dataBytes - ref.Offset)
            {
                return false;
            }
            out.resize(static_cast<size_t>(ref.Bytes / sizeof(T)));
            if (ref.Bytes)
            {
                std::memcpy(out.data(), data + ref.Offset, static_cast<size_t>(ref.Bytes));
            }
            return true;
        }

        bool Deserialize(const std::vector<uint8_t>& file, const std::filesystem::path& source, bool isConvert,
                         Model& model)
        {
            if (file.size() < kHeaderBytes)
            {
                return false;
            }
            Header header;
            std::memcpy(&header, file.data(), sizeof(header));
            if (!ValidateHeader(header, source, isConvert, file.size()))
            {
                return false;
            }
            const uint8_t* metadataBytes = file.data() + kHeaderBytes;
            if (Fnv(metadataBytes, static_cast<size_t>(header.MetadataBytes)) != header.MetadataChecksum)
            {
                return false;
            }
            const uint8_t* data = metadataBytes + header.MetadataBytes;
            Reader reader(metadataBytes, static_cast<size_t>(header.MetadataBytes));
            uint32_t meshCount = 0;
            reader.Value(meshCount);
            reader.Value(model.AabbCenter);
            reader.Value(model.AabbExtents);
            reader.String(model.ResourceMap);
            if (reader.Failed() || meshCount > 1u << 20)
            {
                return false;
            }
            model.Meshes.resize(meshCount);
            for (Mesh& mesh : model.Meshes)
            {
                int32_t materialIndex = -1;
                uint8_t outline = 1;
                std::string embedded;
                reader.Value(materialIndex);
                reader.String(mesh.MeshName);
                reader.String(mesh.MaterialName);
                reader.Value(mesh.MaterialPartId);
                reader.Value(mesh.SemanticFlags);
                reader.String(mesh.SemanticKey);
                reader.Value(outline);
                reader.Value(mesh.Texture.Type);
                reader.String(mesh.Texture.Path);
                reader.String(mesh.Texture.Name);
                reader.String(embedded);
                mesh.MaterialIndex = materialIndex;
                mesh.DefaultToonOutlineEnabled = outline != 0;
                mesh.Texture.Bytes.assign(embedded.begin(), embedded.end());
                StreamRef refs[2 + LodStreams + kToonOutlineModeCount * 2];
                for (auto& ref : refs)
                {
                    reader.Value(ref);
                }
                if (reader.Failed())
                {
                    return false;
                }
                size_t next = 0;
                bool ok = CopyStream(data, header.DataBytes, refs[next++], mesh.Vertices) &&
                          CopyStream(data, header.DataBytes, refs[next++], mesh.Indices);
                for (auto& lod : mesh.LodIndices)
                {
                    ok = ok && CopyStream(data, header.DataBytes, refs[next++], lod);
                }
                for (int mode = 0; mode < kToonOutlineModeCount; ++mode)
                {
                    ok = ok && CopyStream(data, header.DataBytes, refs[next++], mesh.TeoVertices[mode]);
                    ok = ok && CopyStream(data, header.DataBytes, refs[next++], mesh.TeoIndices[mode]);
                }
                if (!ok || mesh.Vertices.empty() || mesh.Indices.empty())
                {
                    return false;
                }
                // ベイク後にテクスチャが移動・削除されたら、探索からやり直す（元ファイルから読み込み直す）
                if (mesh.Texture.Type == TextureSource::File &&
                    !std::filesystem::exists(ModelPathFromUtf8(mesh.Texture.Path.c_str())))
                {
                    return false;
                }
            }
            return !reader.Failed() && reader.AtEnd();
        }

        // ---------------------------------------------------------------- 状態
        struct PrefetchEntry
        {
            std::promise<std::shared_ptr<std::vector<uint8_t>>> Promise;
            std::shared_future<std::shared_ptr<std::vector<uint8_t>>> Future;
        };

        struct State
        {
            std::mutex Mutex;
            Statistics Stats;
            std::vector<std::future<void>> Writes;
            std::unordered_map<std::string, std::shared_ptr<PrefetchEntry>> Prefetched;
            std::vector<std::future<void>> PrefetchWorkers;
            CpuImporter Importer;
            std::future<void> Background;
            std::atomic<bool> Cancel{false};
        };

        State& Data()
        {
            static State state;
            return state;
        }

        void PruneFinished(std::vector<std::future<void>>& futures)
        {
            futures.erase(std::remove_if(futures.begin(), futures.end(),
                                         [](std::future<void>& future) {
                                             return !future.valid() || future.wait_for(std::chrono::seconds(0)) ==
                                                                           std::future_status::ready;
                                         }),
                          futures.end());
        }

        bool WriteBakeFile(const std::filesystem::path& path, const std::vector<uint8_t>& bytes)
        {
            std::error_code error;
            std::filesystem::create_directories(path.parent_path(), error);
            auto temporary = path;
            temporary += L"." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetCurrentThreadId()) +
                         L".tmp";
            {
                std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
                output.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
                if (!output)
                {
                    std::filesystem::remove(temporary, error);
                    return false;
                }
            }
            if (!MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING))
            {
                std::filesystem::remove(temporary, error);
                return false;
            }
            return true;
        }

        bool Store(const std::filesystem::path& source, bool isConvert, const Model& model, std::string& error)
        {
            Header header;
            header.Flags = isConvert ? 1u : 0u;
            if (!SourceStamp(source, header.SourceBytes, header.SourceTime))
            {
                error = "元ファイルの情報を取得できません";
                return false;
            }
            const auto bytes = Serialize(model, header);
            if (!WriteBakeFile(BakePath(source, isConvert), bytes))
            {
                error = "ベイクを書き込めません: " + ModelPathToUtf8(BakePath(source, isConvert));
                return false;
            }
            auto& state = Data();
            std::lock_guard lock(state.Mutex);
            ++state.Stats.Stores;
            state.Stats.BytesWritten += bytes.size();
            return true;
        }
    } // namespace

    std::filesystem::path BakePath(const std::filesystem::path& source, bool isConvert)
    {
        return CachePaths::SourceEntry("Models/Static", source, isConvert ? ".lh.smbake" : ".raw.smbake");
    }

    bool IsSupportedSource(const std::filesystem::path& path)
    {
        const std::string extension = ModelPathLowerExtension(path);
        return extension == ".fbx" || extension == ".vrm" || extension == ".pmx" || extension == ".gltf" ||
               extension == ".glb";
    }

    bool IsValid(const std::filesystem::path& source, bool isConvert)
    {
        const auto path = BakePath(source, isConvert);
        std::error_code error;
        const uint64_t fileBytes = std::filesystem::file_size(path, error);
        if (error || fileBytes < kHeaderBytes)
        {
            return false;
        }
        Header header;
        return DirectStorageLoader::ReadFile(path, 0, sizeof(header), &header) &&
               ValidateHeader(header, source, isConvert, fileBytes);
    }

    bool Load(const char* fileName, bool isConvert, Model& model)
    {
        const auto begin = std::chrono::steady_clock::now();
        auto& state = Data();
        const auto source = ModelPathFromUtf8(fileName);
        const auto path = BakePath(source, isConvert);
        std::shared_ptr<std::vector<uint8_t>> bytes;
        bool prefetched = false;
        {
            std::shared_ptr<PrefetchEntry> entry;
            {
                std::lock_guard lock(state.Mutex);
                const auto found = state.Prefetched.find(ModelPathToUtf8(path));
                if (found != state.Prefetched.end())
                {
                    entry = found->second;
                    state.Prefetched.erase(found);
                }
            }
            if (entry)
            {
                bytes = entry->Future.get(); // 先読みが終わっていなければここで待つ
                prefetched = bytes != nullptr;
            }
        }
        if (!bytes)
        {
            bytes = std::make_shared<std::vector<uint8_t>>();
            std::error_code error;
            if (!std::filesystem::exists(path, error) ||
                !DirectStorageLoader::ReadWholeFile(path, *bytes, kMaxFileBytes))
            {
                std::lock_guard lock(state.Mutex);
                ++state.Stats.Misses;
                return false;
            }
        }
        model = {};
        const bool ok = Deserialize(*bytes, source, isConvert, model);
        std::lock_guard lock(state.Mutex);
        if (ok)
        {
            ++state.Stats.Hits;
            state.Stats.PrefetchHits += prefetched ? 1 : 0;
            state.Stats.BytesRead += bytes->size();
        }
        else
        {
            ++state.Stats.Misses;
            ++state.Stats.Rejected;
            model = {};
        }
        state.Stats.LoadMilliseconds +=
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
        return ok;
    }

    void StoreAsync(const char* fileName, bool isConvert, const Model& model)
    {
        auto& state = Data();
        // シリアライズ（メモリのコピー）はここで行い、書き込みだけ裏で行う。モデルはこの後 GPU 側へ移すため
        Header header;
        header.Flags = isConvert ? 1u : 0u;
        const auto source = ModelPathFromUtf8(fileName);
        if (!SourceStamp(source, header.SourceBytes, header.SourceTime))
        {
            return;
        }
        auto bytes = std::make_shared<std::vector<uint8_t>>(Serialize(model, header));
        const auto path = BakePath(source, isConvert);
        std::lock_guard lock(state.Mutex);
        PruneFinished(state.Writes);
        state.Writes.push_back(std::async(std::launch::async, [bytes, path]() {
            const bool ok = WriteBakeFile(path, *bytes);
            auto& shared = Data();
            std::lock_guard writeLock(shared.Mutex);
            if (ok)
            {
                ++shared.Stats.Stores;
                shared.Stats.BytesWritten += bytes->size();
            }
            else
            {
                ++shared.Stats.StoreFailures;
                shared.Stats.LastError = "ベイクを書き込めません: " + ModelPathToUtf8(path);
            }
        }));
    }

    void Prefetch(const std::vector<std::pair<std::string, bool>>& models)
    {
        auto& state = Data();
        // 所有者は Prefetched と、そこから取り出した Load。キューが全件を所有すると、
        // 遅い読み込みを待つ間、復元済みのモデルのファイル本体まで残ってしまう。
        using Job = std::pair<std::filesystem::path, std::weak_ptr<PrefetchEntry>>;
        auto queue = std::make_shared<std::vector<Job>>();
        {
            std::lock_guard lock(state.Mutex);
            PruneFinished(state.PrefetchWorkers);
            for (const auto& [file, isConvert] : models)
            {
                const auto source = ModelPathFromUtf8(file.c_str());
                const auto path = BakePath(source, isConvert);
                const std::string key = ModelPathToUtf8(path);
                std::error_code error;
                if (state.Prefetched.count(key) || !std::filesystem::exists(path, error))
                {
                    continue;
                }
                auto entry = std::make_shared<PrefetchEntry>();
                entry->Future = entry->Promise.get_future().share();
                state.Prefetched[key] = entry;
                queue->push_back({path, entry});
                ++state.Stats.PrefetchRequests;
            }
        }
        if (queue->empty())
        {
            return;
        }
        // 数本のワーカーで並列に読む（各ワーカーは自分の DirectStorage キューを持つ）
        auto next = std::make_shared<std::atomic<size_t>>(0);
        const size_t workers = std::min<size_t>(4, queue->size());
        std::lock_guard lock(state.Mutex);
        for (size_t worker = 0; worker < workers; ++worker)
        {
            state.PrefetchWorkers.push_back(std::async(std::launch::async, [queue, next]() {
                for (size_t index = (*next)++; index < queue->size(); index = (*next)++)
                {
                    const auto& [path, pending] = (*queue)[index];
                    const auto entry = pending.lock();
                    if (!entry)
                    {
                        continue; // DropPrefetched 済みで、待っている Load もない
                    }
                    std::shared_ptr<std::vector<uint8_t>> bytes;
                    try
                    {
                        if (!Data().Cancel)
                        {
                            bytes = std::make_shared<std::vector<uint8_t>>();
                            if (!DirectStorageLoader::ReadWholeFile(path, *bytes, kMaxFileBytes))
                            {
                                bytes.reset();
                            }
                        }
                    }
                    catch (...)
                    {
                        // Load も Promise を所有するため、ワーカーが例外で抜けると待ち続ける。
                        // 途中のデータは捨て、通常の先読み失敗と同じく同期読み込みに戻す。
                        bytes.reset();
                    }
                    entry->Promise.set_value(std::move(bytes));
                }
            }));
        }
    }

    void DropPrefetched()
    {
        auto& state = Data();
        std::lock_guard lock(state.Mutex);
        state.Prefetched.clear(); // 使わなかった先読み（読み込み済みのモデルなど）のメモリを返す
    }

    void SetCpuImporter(CpuImporter importer)
    {
        auto& state = Data();
        std::lock_guard lock(state.Mutex);
        state.Importer = std::move(importer);
    }

    void BakeFolderAsync(const std::filesystem::path& folder, bool isConvert)
    {
        auto& state = Data();
        std::lock_guard lock(state.Mutex);
        if (state.Background.valid() &&
            state.Background.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        {
            return; // 実行中
        }
        if (!state.Importer)
        {
            state.Stats.LastError = "CPU 読み込み関数が登録されていません";
            return;
        }
        state.Stats.BackgroundQueued = state.Stats.BackgroundDone = state.Stats.BackgroundFailed = 0;
        state.Stats.BackgroundRunning = true;
        state.Cancel = false;
        state.Background = std::async(std::launch::async, [folder, isConvert, importer = state.Importer]() {
            auto& shared = Data();
            std::vector<std::filesystem::path> sources;
            std::error_code error;
            for (auto it = std::filesystem::recursive_directory_iterator(folder, error);
                 !error && it != std::filesystem::recursive_directory_iterator(); it.increment(error))
            {
                if (it->is_regular_file(error) && IsSupportedSource(it->path()) && !IsValid(it->path(), isConvert))
                {
                    sources.push_back(it->path());
                }
            }
            {
                std::lock_guard queued(shared.Mutex);
                shared.Stats.BackgroundQueued = static_cast<uint32_t>(sources.size());
            }
            for (const auto& source : sources)
            {
                if (shared.Cancel)
                {
                    break;
                }
                Model model;
                std::string message;
                const std::string file = ModelPathToUtf8(source);
                const auto begin = std::chrono::steady_clock::now();
                bool ok = importer(file.c_str(), isConvert, model, message);
                AddImportTime(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count());
                ok = ok && Store(source, isConvert, model, message);
                std::lock_guard done(shared.Mutex);
                if (ok)
                {
                    ++shared.Stats.BackgroundDone;
                }
                else
                {
                    ++shared.Stats.BackgroundFailed;
                    shared.Stats.LastError = file + ": " + message;
                }
            }
            std::lock_guard finished(shared.Mutex);
            shared.Stats.BackgroundRunning = false;
        });
    }

    Statistics GetStatistics()
    {
        auto& state = Data();
        std::lock_guard lock(state.Mutex);
        return state.Stats;
    }

    void AddImportTime(double milliseconds)
    {
        auto& state = Data();
        std::lock_guard lock(state.Mutex);
        state.Stats.ImportMilliseconds += milliseconds;
    }

    void DrawDebug()
    {
        const Statistics stats = GetStatistics();
        ImGui::SeparatorText("Static model bake (.smbake)");
        ImGui::Text("Hits %llu / misses %llu / rejected %llu / stores %llu (failed %llu)", stats.Hits, stats.Misses,
                    stats.Rejected, stats.Stores, stats.StoreFailures);
        ImGui::Text("Bake load %.1f ms / source import %.1f ms (cumulative)", stats.LoadMilliseconds,
                    stats.ImportMilliseconds);
        ImGui::Text("Read %.1f MiB / written %.1f MiB / prefetch %llu (used %llu)",
                    double(stats.BytesRead) / (1024 * 1024), double(stats.BytesWritten) / (1024 * 1024),
                    stats.PrefetchRequests, stats.PrefetchHits);
        ImGui::BeginDisabled(stats.BackgroundRunning);
        if (ImGui::Button("Bake all models in asset/"))
        {
            BakeFolderAsync("asset", true);
        }
        ImGui::EndDisabled();
        if (stats.BackgroundRunning || stats.BackgroundQueued)
        {
            ImGui::SameLine();
            ImGui::Text("%s %u / %u (failed %u)", stats.BackgroundRunning ? "baking" : "done", stats.BackgroundDone,
                        stats.BackgroundQueued, stats.BackgroundFailed);
        }
        if (!stats.LastError.empty())
        {
            ImGui::TextWrapped("Last error: %s", stats.LastError.c_str());
        }

        ImGui::SeparatorText("DirectStorage");
        const auto storage = DirectStorageLoader::GetStatistics();
        ImGui::Text("Available: %s", storage.Available ? "yes" : "no (stream fallback)");
        ImGui::Text("File reads %llu (%.1f MiB, fallbacks %llu) %.1f ms", storage.FileReads,
                    double(storage.FileBytes) / (1024 * 1024), storage.FileFallbacks, storage.ReadMilliseconds);
        ImGui::Text("GPU uploads %llu (%llu requests, %.1f MiB, failures %llu) %.1f ms", storage.Uploads,
                    storage.UploadRequests, double(storage.UploadBytes) / (1024 * 1024), storage.UploadFailures,
                    storage.UploadMilliseconds);

        ImGui::SeparatorText("Geometry mega heap");
        GeometryMegaHeap::DrawDebug();
    }

    void Shutdown()
    {
        auto& state = Data();
        state.Cancel = true;
        std::vector<std::future<void>> writes, workers;
        std::future<void> background;
        {
            std::lock_guard lock(state.Mutex);
            writes.swap(state.Writes);
            workers.swap(state.PrefetchWorkers);
            background = std::move(state.Background);
            state.Prefetched.clear();
        }
        for (auto& future : writes)
        {
            future.wait();
        }
        for (auto& future : workers)
        {
            future.wait();
        }
        if (background.valid())
        {
            background.wait();
        }
    }
} // namespace StaticMeshBake
