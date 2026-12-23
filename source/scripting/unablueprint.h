#pragma once
// ============================================================================
// UNA Blueprint：Unreal Engine のブループリントと同じ考え方で、ノードをつないで UNA スクリプトを作る。
//  ・アセット（.unabp）＝ 変数 + イベントグラフ + 関数グラフ
//  ・コンパイル ＝ グラフを UNA ソースへ変換（GenerateSource）→ 既存の UNA コンパイラ / VM で実行
//  ・ノード定義は固定ノード（イベント・フロー制御・演算・オリジナル）と、
//    ApiCatalog（Math:: / Input:: / Transform.Position など）から自動で作るノードの 2 種類
// エディター（ImGui）には依存しない。ランタイムの ScriptSystem からも読み込む。
// ============================================================================
#include "unatypes.h"
#include "unaapi.h"
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace Una::Blueprint
{
    // ピンの型。Exec（実行ピン）と Wildcard（つないだ相手の型になる）以外は UNA の ValueType と 1 対 1
    enum class PinType : uint8_t
    {
        Exec = 0,
        Bool,
        Int,
        Float,
        Float2,
        Float3,
        Float4,
        String,
        Entity,
        Transform,
        Physics,
        Light,
        Material,
        Camera,
        Move,
        AnimationModel,
        Wildcard,
        // 配列。並びは Bool〜Entity と同じ
        BoolArray,
        IntArray,
        FloatArray,
        Float2Array,
        Float3Array,
        Float4Array,
        StringArray,
        EntityArray,
        WildcardArray, // ノードの型（Wildcard）を要素とする配列
    };

    bool IsArrayPinType(PinType type);
    PinType ArrayPinTypeOf(PinType elementType); // 配列にできない型なら Wildcard
    PinType ArrayElementPinType(PinType arrayType);

    PinType FromValueType(ValueType type);
    ValueType ToValueType(PinType type);
    const char* PinTypeCodeName(PinType type);    // UNA の型名（float3 など）
    const char* PinTypeDisplayName(PinType type); // 表示名（Vector など、UE に合わせた呼び名）
    bool TryParsePinType(const std::string& codeName, PinType& outType);
    bool IsComponentPinType(PinType type);
    // つなげる型の組み合わせ（同じ型 / int↔float / 何でも→string）
    bool CanConvert(PinType from, PinType to);
    // 変数・関数の引数に使える型の一覧（Exec / Wildcard を除く）
    const std::vector<PinType>& VariableTypes();
    const std::vector<PinType>& ArrayElementTypes(); // 配列の要素にできる型

    // ノードの見た目の種類（ヘッダーの色や形に対応）
    enum class NodeStyle : uint8_t
    {
        Event,          // 赤いヘッダー（BeginPlay / Tick など）
        Function,       // 青いヘッダー（実行ピンあり）
        PureFunction,   // 緑のヘッダー（実行ピンなし）
        FlowControl,    // 灰色のヘッダー（Branch / Sequence など）
        Latent,         // 時間を待つノード（Delay など）。右上に時計
        VariableGet,    // ヘッダーなしの小さなノード
        VariableSet,    // 「SET」
        Operator,       // ヘッダーなし、記号を大きく表示（+ - * / など）
        FunctionEntry,  // 関数の入口（紫）
        FunctionResult, // 関数の戻り値（紫）
        Original,       // このエンジン独自のノード（青緑）
        Reroute,        // 中継点
        Comment,        // コメント枠
    };

    // コード生成でノードの処理を切り替える種類
    enum class NodeOp : uint16_t
    {
        None = 0,
        // イベント
        EventBeginPlay,
        EventTick,
        EventEndPlay,
        // 物理イベント（UNA の OnFixedUpdate / OnCollision 系 / OnTrigger 系）
        EventPhysicsTick,
        EventHit,
        EventHitStay,
        EventHitEnd,
        EventBeginOverlap,
        EventOverlapStay,
        EventEndOverlap,
        CustomEvent,
        CallCustomEvent,
        InputKeyEvent,
        MouseButtonEvent,
        EveryNSeconds,
        // 関数
        FunctionEntry,
        FunctionResult,
        CallFunction,
        // 変数
        VariableGet,
        VariableSet,
        // フロー制御
        Branch,
        Sequence,
        ForLoop,
        ForLoopWithBreak,
        WhileLoop,
        DoOnce,
        DoN,
        FlipFlop,
        Gate,
        MultiGate,
        SwitchInt,
        SwitchString,
        Delay,
        RetriggerableDelay,
        Select,
        Reroute,
        Comment,
        // エンジン API（ApiCatalog から生成）
        CallStatic,
        GetField,
        SetField,
        CallMethod,
        // 自身・コンポーネント
        Self,
        SelfTransform,
        GetComponent,
        HasComponent,
        AddComponent,
        IsValid,
        // 演算（Wildcard）
        Add,
        Subtract,
        Multiply,
        Divide,
        Modulo,
        Negate,
        Equal,
        NotEqual,
        Less,
        LessEqual,
        Greater,
        GreaterEqual,
        And,
        Or,
        Not,
        Xor,
        ScaleVector,
        MakeVector,
        BreakVector,
        ToString,
        ToFloat,
        ToInt,
        ToBool,
        Append,
        Literal,
        PrintString,
        IncrementInt,
        DecrementInt,
        // UNA オリジナル
        OrbitAround,
        SineBob,
        MoveTowardsTarget,
        SmoothFollow,
        RotateContinuously,
        RaycastHit,
        IsGrounded,
        SimpleMove,
        SpawnEntityAt,
        LookAtEntity,
        Countdown,
        SampleMatter,
        // 配列
        ArrayMake,
        ArrayGet,
        ArraySet,
        ArrayLength,
        ArrayLastIndex,
        ArrayIsValidIndex,
        ArrayRandom,
        ArrayCall, // MethodName のメソッドを呼ぶ
        ForEachLoop,
        ForEachLoopWithBreak,
        Timeline,
        FormatText,
    };

    struct PinSpec
    {
        std::string Name;  // 保存とリンク復元に使う内部名
        std::string Label; // ノード上の表示名（空なら Name）
        PinType Type = PinType::Float;
        std::string Default; // 未接続時の値（文字列で保持。ベクトルは "x,y,z"）
        std::string Tooltip;
    };

    struct NodeDefinition
    {
        std::string Key;      // 保存に使う一意な名前
        std::string Title;    // ノードの見出し
        std::string Category; // 追加メニューの分類（"Flow Control" など）
        std::string Tooltip;
        std::string Keywords; // 検索用（日本語の別名など）
        NodeOp Op = NodeOp::None;
        NodeStyle Style = NodeStyle::Function;
        std::vector<PinSpec> Inputs;
        std::vector<PinSpec> Outputs;
        char Hotkey = 0;                  // UE と同じ「キー + クリック」で置く（B = Branch など）
        bool DynamicPins = false;         // Sequence / Switch の「ピンを追加」
        bool UsesWildcard = false;        // Wildcard ピンを持つ
        std::vector<PinType> WildcardTypes; // Wildcard に使える型（空なら全データ型）
        bool EventGraphOnly = false;      // 関数グラフに置けない（イベント・時間待ち）
        // ApiCatalog から作ったノードの元データ
        const StaticFunctionSignature* Static = nullptr;
        const MemberFieldSignature* Field = nullptr;
        const MemberMethodSignature* Method = nullptr;
        ValueType OwnerType = ValueType::Void;
        std::string MethodName; // ArrayCall が呼ぶ UNA のメソッド
        bool Impure = false; // 実行ピンを持つ
    };

    const std::vector<NodeDefinition>& Definitions();
    const NodeDefinition* FindDefinition(const std::string& key);

    // ---------------------------------------------------------------- アセット
    struct Pin
    {
        uint32_t Id = 0;
        std::string Name;
        std::string Label;
        PinType Type = PinType::Float;
        bool IsInput = true;
        std::string Default;
        std::string Tooltip;
    };

    struct Node
    {
        uint32_t Id = 0;
        std::string Key;
        float X = 0.0f;
        float Y = 0.0f;
        std::vector<Pin> Inputs;
        std::vector<Pin> Outputs;
        // ノードごとの設定（種類によって使うものが違う）
        std::string Name;                       // 変数名 / 関数名 / イベント名 / キー名
        PinType ValueType = PinType::Wildcard;  // Wildcard の解決先 / リテラルの型 / コンポーネントの型
        int Count = 0;                          // Sequence / Switch / MultiGate の出力の数
        std::vector<std::string> Cases;         // Switch on String の候補 / Timeline のキー（"時刻,値"）
        std::string Comment;                    // ノードのコメント吹き出し / コメント枠の見出し
        float Width = 0.0f;                     // コメント枠の大きさ
        float Height = 0.0f;
        uint32_t Color = 0xFFFFFFFFu;           // コメント枠の色（RGBA）
    };

    struct Link
    {
        uint32_t Id = 0;
        uint32_t From = 0; // 出力ピン
        uint32_t To = 0;   // 入力ピン
    };

    struct Parameter
    {
        std::string Name;
        PinType Type = PinType::Float;
    };

    enum class GraphKind : uint8_t
    {
        Event,
        Function,
    };

    struct Graph
    {
        std::string Name;
        GraphKind Kind = GraphKind::Event;
        std::vector<Node> Nodes;
        std::vector<Link> Links;
        // 関数グラフのシグネチャ
        std::vector<Parameter> Inputs;
        bool HasOutput = false;
        PinType OutputType = PinType::Float;
        bool Pure = false;
        std::string Description;

        Node* FindNode(uint32_t id);
        const Node* FindNode(uint32_t id) const;
        // ピンからノードを探す。outPin にピンを返す
        Node* FindPinOwner(uint32_t pinId, Pin** outPin = nullptr);
        const Node* FindPinOwner(uint32_t pinId, const Pin** outPin = nullptr) const;
        const Link* FindLinkTo(uint32_t inputPin) const;
        std::vector<const Link*> FindLinksFrom(uint32_t outputPin) const;
        bool IsPinLinked(uint32_t pinId) const;
        void RemoveLinksOfPin(uint32_t pinId);
        void RemoveNode(uint32_t nodeId);
    };

    struct Variable
    {
        std::string Name;
        PinType Type = PinType::Float;
        std::string Default;
        bool Editable = false; // インスタンス編集可能（UE の目のアイコン）＝ @editable
        bool HasRange = false;
        float Min = 0.0f;
        float Max = 1.0f;
        bool IsColor = false;
        std::string Tooltip;
        std::string Category;
    };

    struct Asset
    {
        std::string Description;
        std::vector<Variable> Variables;
        std::vector<Graph> Graphs; // [0] はイベントグラフ
        uint32_t NextId = 1;

        uint32_t AllocateId() { return NextId++; }
        Variable* FindVariable(const std::string& name);
        const Variable* FindVariable(const std::string& name) const;
        Graph* FindGraph(const std::string& name);
        const Graph* FindGraph(const std::string& name) const;
        bool IsNameUsed(const std::string& name) const;
        std::string MakeUniqueName(const std::string& base) const;
    };

    // Format Text の {名前} を、現れる順に重複なく返す
    std::vector<std::string> FormatPlaceholders(const std::string& format);

    struct TimelineKey
    {
        float Time = 0.0f;
        float Value = 0.0f;
    };
    // Node::Count に保存する
    enum class TimelineInterpolation : int
    {
        Linear = 0,
        Smooth,
        Step,
    };
    std::vector<TimelineKey> TimelineKeys(const Node& node); // 時刻順。空なら 0→1
    void SetTimelineKeys(Node& node, const std::vector<TimelineKey>& keys);
    float EvaluateTimeline(const std::vector<TimelineKey>& keys, TimelineInterpolation interpolation, float time);

    // 新しいアセット（BeginPlay / Tick を置いたイベントグラフ）
    Asset MakeDefaultAsset();
    // 関数グラフを追加（入口と戻り値ノードを置く）。戻り値：追加したグラフの番号
    int AddFunctionGraph(Asset& asset, const std::string& name);

    // ノードを置く。def のピンと設定からピンを作る。戻り値は graph.Nodes 内のノード
    Node& AddNode(Asset& asset, Graph& graph, const std::string& key, float x, float y, const std::string& name = {},
                  PinType valueType = PinType::Wildcard);
    // 定義・設定（変数の型、関数のシグネチャ、ピンの数など）からピンを作り直す。
    // 同じ名前のピンは ID と既定値を引き継ぎ、型が合わなくなったリンクは外す
    void ReconstructNode(Asset& asset, Graph& graph, Node& node);
    void ReconstructAll(Asset& asset);
    // ノードの見出し（変数名や関数名を含む）
    std::string NodeTitle(const Asset& asset, const Node& node);
    NodeStyle GetNodeStyle(const Node& node);
    bool IsPureNode(const Node& node); // 実行ピンを持たない
    // グラフに 1 つだけ置けるイベント（BeginPlay / Tick / EndPlay / 物理イベント）。UE と同じ
    bool IsSingletonEvent(NodeOp op);
    // 2 つのピンをつなげるか。つなげない理由を outReason に返す
    bool CanConnect(const Graph& graph, uint32_t outputPin, uint32_t inputPin, std::string& outReason);
    // つなぐ（Exec 出力 / データ入力は 1 本だけなので、古いリンクは外す）。Wildcard はこのとき型が決まる
    bool Connect(Asset& asset, Graph& graph, uint32_t outputPin, uint32_t inputPin, std::string& outReason);

    // 選んだノードを新しい関数へ移し、元の場所に呼び出しノードを置く（UE の Collapse to Function）。
    // graphName は asset 内の文字列でもよいように値で受け取る。失敗したときは何も変えず、空の文字列を返して理由を outReason に入れる。戻り値は関数名
    std::string CollapseToFunction(Asset& asset, std::string graphName, const std::vector<uint32_t>& nodeIds,
                                   const std::string& name, std::string& outReason);

    // ---------------------------------------------------------------- 保存
    std::string Serialize(const Asset& asset);
    bool Deserialize(const std::string& text, Asset& outAsset, std::string& outError);
    bool LoadFromFile(const std::filesystem::path& path, Asset& outAsset, std::string& outError);
    bool SaveToFile(const std::filesystem::path& path, const Asset& asset, std::string& outError);
    // コピー＆貼り付け用：選んだノードとその間のリンクだけを文字列にする
    std::string SerializeNodes(const Graph& graph, const std::vector<uint32_t>& nodeIds);
    // 貼り付け：ID を振り直して graph に追加し、追加したノードの ID を返す。offset は位置のずれ
    std::vector<uint32_t> PasteNodes(Asset& asset, Graph& graph, const std::string& text, float offsetX,
                                     float offsetY);
    bool IsClipboardText(const std::string& text);

    // ---------------------------------------------------------------- コンパイル
    struct GraphDiagnostic
    {
        std::string GraphName;
        uint32_t NodeId = 0; // 0 ならアセット全体
        bool IsWarning = false;
        std::string Message;
    };

    struct GeneratedSource
    {
        std::string Code;
        std::vector<GraphDiagnostic> Diagnostics;
        // 生成コードの行（1 始まり）→ ノード
        struct LineOrigin
        {
            std::string GraphName;
            uint32_t NodeId = 0;
        };
        std::vector<LineOrigin> LineOrigins; // index = 行番号 - 1
        bool HasErrors() const;
    };

    // グラフを UNA ソースへ変換する。エラーがあっても可能な範囲でコードを作る
    GeneratedSource GenerateSource(const Asset& asset);
    // 生成したコードを UNA コンパイラに通し、エラーを元のノードへ対応付けて Diagnostics に追加する
    bool CompileAndMap(GeneratedSource& source);

    // 実行中のノードの強調表示に使う、ノードごとの実行回数のグローバル変数名
    std::string ExecCounterName(uint32_t nodeId);
    // インパルスノード（実行ピンあり）の出力値を保持するグローバル変数名
    std::string OutputVariableName(uint32_t nodeId, const std::string& pinName);

    bool IsBlueprintPath(const std::filesystem::path& path);
}
