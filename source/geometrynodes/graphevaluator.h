#pragma once
// 評価器。必要なノードだけを（lazy）入力の内容ハッシュで再利用しながら（incremental）評価する。
#include "geometrysdf.h"
#include "nodelibrary.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <unordered_map>

namespace GeoNodes
{
    struct Value
    {
        SocketType Type = SocketType::Float;
        GeometryPtr Geometry;
        FieldPtr Field;
        std::string Text;
        uint64_t Hash = 0;
    };

    struct Message
    {
        enum class Level : uint8_t
        {
            Info, Warning, Error
        };
        Level What = Level::Info;
        std::string Text;
    };

    // エンジンのオブジェクト（Object Info / Collection Info）を読む口。評価スレッドから呼ばれる
    class SceneProvider
    {
      public:
        virtual ~SceneProvider() = default;
        // revision は内容が変わるたびに変わる値（キャッシュのキーに入る）
        virtual bool FindObject(const std::string& name, GeometrySet& geometry, Matrix& transform, uint64_t& revision) = 0;
        virtual std::vector<std::string> CollectionMembers(const std::string& collection) = 0;
    };

    struct EvalSettings
    {
        double Time = 0;
        int Frame = 0;
        float FrameRate = 60;
        size_t MaxTriangles = 8'000'000;
        size_t MaxPoints = 4'000'000;
        size_t MaxInstances = 2'000'000;
        size_t CacheBytes = 768ull * 1024 * 1024;
        std::map<std::string, SocketValue> Parameters; // ルートの Group Input の上書き
        std::shared_ptr<SceneProvider> Scene;
        GeometryPtr InputGeometry; // Geometry Input が返す形状
        uint64_t InputGeometryRevision = 0;
        std::string ViewerGraph;   // Viewer を探すグラフ（空 = ルート）
        int ViewerNode = 0;        // 0 = Viewer を評価しない
        uint64_t ViewerPath = 0;   // グループの中の Viewer。ルートは 0
    };

    struct NodeReport
    {
        double Milliseconds = 0; // 実際に計算した時間（キャッシュを使った回は 0）
        bool Cached = false;
        int Executions = 0;      // ゾーンの中では複数回
        size_t Bytes = 0;
        GeometrySet::Stats Stats;
        bool HasGeometry = false;
        std::vector<Message> Messages;
        std::map<std::string, Value> Outputs;
    };

    struct EvalResult
    {
        GeometrySet Geometry;
        std::map<std::string, Value> Outputs; // ルートの Group Output
        GeometrySet Viewer;                   // Viewer が見ている中間結果。"viewer" 属性に値が入る
        bool HasViewer = false;
        std::unordered_map<uint64_t, NodeReport> Reports; // キーは ReportKey
        std::vector<Message> Messages;
        double Milliseconds = 0;
        int Executed = 0, CacheHits = 0;
        bool Cancelled = false;
        bool HasError = false;

        static uint64_t ReportKey(uint64_t path, int node) { return Hasher{}.Add(path).Add(uint64_t(uint32_t(node))).Value; }
        const NodeReport* Report(uint64_t path, int node) const
        {
            const auto it = Reports.find(ReportKey(path, node));
            return it != Reports.end() ? &it->second : nullptr;
        }
        static uint64_t ChildPath(uint64_t path, int groupNode) { return Hasher{}.Add(path).Add(uint64_t(uint32_t(groupNode)) + 1).Value; }
    };

    class ExecContext
    {
      public:
        const Document& Doc;
        const NodeData& Node;
        const EvalSettings& Settings;
        uint64_t Key = 0; // このノードの内容ハッシュ

        ExecContext(const Document& d, const NodeData& n, const EvalSettings& s, const NodeSockets& sockets)
            : Doc(d), Node(n), Settings(s), Sockets(sockets) {}

        GeometrySet Geometry(const char* id = "geometry") const;
        std::vector<GeometrySet> Geometries(const char* id) const;
        GeometryPtr SharedGeometry(const char* id) const;
        FieldPtr Field(const char* id) const;
        float Float(const char* id) const { return EvaluateConstant(Field(id)).x; }
        int Int(const char* id) const { return ToInt(Float(id)); }
        bool Bool(const char* id) const { return Float(id) > 0; }
        Float3 Vec(const char* id) const
        {
            const Float4 v = EvaluateConstant(Field(id));
            return {v.x, v.y, v.z};
        }
        Float4 Color(const char* id) const { return EvaluateConstant(Field(id)); }
        std::string Text(const char* id) const;
        int Enum(const char* id) const { return static_cast<int>(Property(id).Number); }
        bool Flag(const char* id) const { return Property(id).Number != 0; }
        const GeoNodes::Property& Property(const char* id) const;

        void Set(const char* id, GeometrySet geometry);
        void Set(const char* id, const FieldPtr& field);
        void Set(const char* id, const std::string& text);
        void Warn(std::string text) { Messages.push_back({Message::Level::Warning, std::move(text)}); }
        void Error(std::string text) { Messages.push_back({Message::Level::Error, std::move(text)}); }
        void Info(std::string text) { Messages.push_back({Message::Level::Info, std::move(text)}); }
        bool Cancelled() const { return Cancel && Cancel->load(std::memory_order_relaxed); }

        const NodeSockets& Sockets;
        std::map<std::string, std::vector<Value>> In;
        std::map<std::string, Value> Out;
        std::vector<Message> Messages;
        const std::atomic<bool>* Cancel = nullptr;
        double Time = 0;
        int Frame = 0;
    };

    class Evaluator
    {
      public:
        // 同じ Evaluator を使い続けると、前回から変わっていないノードを再計算しない。1 つのスレッドから使うこと
        EvalResult Run(const Document& document, const EvalSettings& settings, const std::atomic<bool>* cancel = nullptr);
        void ClearCache();
        void ResetSimulation() { m_Simulations.clear(); }
        size_t CacheBytes() const { return m_CacheBytes; }
        size_t CacheEntries() const { return m_Cache.size(); }

      private:
        friend class EvaluationRun;
        struct CacheEntry
        {
            std::map<std::string, Value> Outputs;
            std::vector<Message> Messages;
            size_t Bytes = 0;
            uint64_t LastUse = 0;
        };
        struct Simulation
        {
            uint64_t Signature = 0;
            std::map<int, std::vector<Value>> Frames;
        };
        void Trim(size_t budget);
        std::unordered_map<uint64_t, CacheEntry> m_Cache;
        std::unordered_map<uint64_t, Simulation> m_Simulations;
        size_t m_CacheBytes = 0;
        uint64_t m_Tick = 0;
    };

    // 最新の依頼だけを評価するワーカー。UI スレッドを待たせない
    class AsyncEvaluator
    {
      public:
        AsyncEvaluator();
        ~AsyncEvaluator();
        // 実行中の評価は取り消して、この内容で評価し直す。戻り値は依頼番号
        uint64_t Submit(std::shared_ptr<const Document> document, EvalSettings settings, bool cancelRunning = true);
        // 新しい結果があれば返す（1 回だけ）
        std::shared_ptr<const EvalResult> Poll();
        bool Busy() const { return m_Busy.load(); }
        double BusySeconds() const;
        void ResetSimulation() { m_ResetSimulation = true; }
        uint64_t CompletedRequest() const { return m_Completed.load(); }

      private:
        void Loop();
        std::thread m_Thread;
        mutable std::mutex m_Lock;
        std::condition_variable m_Wake;
        std::shared_ptr<const Document> m_Pending;
        EvalSettings m_PendingSettings;
        std::shared_ptr<const EvalResult> m_Result;
        std::chrono::steady_clock::time_point m_Started;
        std::atomic<bool> m_Cancel{false}, m_Busy{false}, m_ResetSimulation{false};
        std::atomic<uint64_t> m_Request{0}, m_Completed{0};
        bool m_Stop = false;
    };

    // Field として流れるかを調べる（ソケットの表示と接続の検査に使う）
    class FieldAnalysis
    {
      public:
        FieldAnalysis(const Document& document, const Graph& graph);
        bool IsField(int node, const std::string& output) const { return m_Fields.count(Key(node, output)) != 0; }

      private:
        static uint64_t Key(int node, const std::string& socket) { return Hasher{}.Add(uint64_t(uint32_t(node))).Add(socket).Value; }
        std::unordered_map<uint64_t, bool> m_Fields;
    };
}
