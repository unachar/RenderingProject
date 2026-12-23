// Build Blueprint graphs through the public API, compile them and look at what the VM does.
#include "harness.h"
#include "scripting/unablueprint.h"

using namespace UnaTest;
using namespace Una::Blueprint;

namespace
{
    struct Builder
    {
        Asset Data = MakeDefaultAsset();
        std::unique_ptr<Script> Running;

        Graph& Events() { return Data.Graphs[0]; }
        uint32_t Add(const std::string& key, const std::string& name = {}, PinType type = PinType::Wildcard)
        {
            Check(FindDefinition(key) != nullptr, "node exists: " + key);
            return AddNode(Data, Events(), key, 0, 0, name, type).Id;
        }
        uint32_t Event(const std::string& key)
        {
            for (const auto& node : Events().Nodes)
            {
                if (node.Key == key) return node.Id;
            }
            return Add(key);
        }
        void Variable(const std::string& name, PinType type, const std::string& value = {})
        {
            Una::Blueprint::Variable variable;
            variable.Name = name;
            variable.Type = type;
            variable.Default = value;
            Data.Variables.push_back(variable);
        }
        Pin* Find(uint32_t node, const std::string& name, bool input)
        {
            auto* owner = Events().FindNode(node);
            for (auto& pin : input ? owner->Inputs : owner->Outputs)
            {
                if (pin.Name == name) return &pin;
            }
            Check(false, owner->Key + " has no pin " + name);
            return nullptr;
        }
        std::string Link(uint32_t from, const std::string& output, uint32_t to, const std::string& input)
        {
            const uint32_t out = Find(from, output, false)->Id, in = Find(to, input, true)->Id;
            std::string reason;
            return Connect(Data, Events(), out, in, reason) ? "" : reason.empty() ? "refused" : reason;
        }
        void Must(uint32_t from, const std::string& output, uint32_t to, const std::string& input)
        {
            const auto reason = Link(from, output, to, input);
            Check(reason.empty(), "connect " + output + " -> " + input + ": " + reason);
        }
        void Set(uint32_t node, const std::string& pin, const std::string& value) { Find(node, pin, true)->Default = value; }

        std::string Compile()
        {
            // Everything must survive saving and loading.
            Asset loaded;
            std::string error;
            Check(Deserialize(Serialize(Data), loaded, error), "reload: " + error);
            Check(Serialize(loaded) == Serialize(Data), "saving is stable");
            auto source = GenerateSource(loaded);
            const bool ok = CompileAndMap(source);
            if (!ok)
            {
                for (const auto& d : source.Diagnostics)
                {
                    if (!d.IsWarning) return d.Message;
                }
                return "failed";
            }
            Running = std::make_unique<Script>(source.Code);
            Check(Running->Compiled, Running->FirstError() + "\n" + source.Code);
            Una::VirtualMachine::InvokeOnStart(Running->Runtime, Running->Self);
            return Running->Runtime.RuntimeErrorMessage;
        }
        void Tick(float dt) { Una::VirtualMachine::InvokeOnUpdate(Running->Runtime, Running->Self, dt); }
        std::string Value(const std::string& variable)
        {
            for (const auto& global : Running->Program->Globals)
            {
                if (global.Name == variable)
                {
                    return Una::VirtualMachine::FormatValueToString(Running->Runtime, Running->Runtime.Globals[global.Slot]);
                }
            }
            return "no variable " + variable;
        }
    };

    void Same(const std::string& actual, const std::string& expected, const std::string& what)
    {
        Check(actual == expected, what + ": expected " + expected + ", got " + actual);
    }
}

static void ArrayNodes()
{
    Builder b;
    b.Variable("Scores", PinType::IntArray, "3, 1, 2");
    b.Variable("Total", PinType::Int, "0");
    b.Variable("Names", PinType::StringArray, "a;b");
    b.Variable("Text", PinType::String);
    b.Variable("Missing", PinType::Int, "-5");

    const auto start = b.Event("Event.BeginPlay");
    const auto scores = b.Add("Variable.Get", "Scores");
    const auto add = b.Add("Array.Add");
    b.Must(start, "then", add, "exec");
    b.Must(scores, "Value", add, "Array");
    Check(b.Find(add, "Item", true)->Type == PinType::Int, "the element pin follows the array type");
    b.Set(add, "Item", "10");
    const auto sort = b.Add("Array.Sort");
    b.Must(add, "then", sort, "exec");
    b.Must(scores, "Value", sort, "Array");
    const auto set = b.Add("Array.Set");
    b.Must(sort, "then", set, "exec");
    b.Must(scores, "Value", set, "Array");
    b.Set(set, "Index", "6");
    b.Set(set, "Item", "7");
    b.Set(set, "SizeToFit", "true");

    const auto each = b.Add("Flow.ForEachLoop");
    b.Must(set, "then", each, "exec");
    b.Must(scores, "Value", each, "Array");
    const auto total = b.Add("Variable.Set", "Total");
    const auto getTotal = b.Add("Variable.Get", "Total");
    const auto plus = b.Add("Math.Add");
    b.Must(getTotal, "Value", plus, "A");
    b.Must(each, "ArrayElement", plus, "B");
    b.Must(each, "LoopBody", total, "exec");
    b.Must(plus, "ReturnValue", total, "Value");

    const auto join = b.Add("Array.Join");
    const auto text = b.Add("Variable.Set", "Text");
    b.Must(b.Add("Variable.Get", "Names"), "Value", join, "Array");
    b.Must(each, "Completed", text, "exec");
    b.Must(join, "ReturnValue", text, "Value");
    const auto get = b.Add("Array.Get");
    b.Must(scores, "Value", get, "Array");
    b.Set(get, "Index", "99");
    const auto missing = b.Add("Variable.Set", "Missing");
    b.Must(text, "then", missing, "exec");
    b.Must(get, "Item", missing, "Value");

    Same(b.Compile(), "", "array graph");
    Same(b.Value("Scores"), "[1, 2, 3, 10, 0, 0, 7]", "add, sort, set with size to fit");
    Same(b.Value("Total"), "23", "for each");
    Same(b.Value("Text"), "a, b", "join");
    Same(b.Value("Missing"), "0", "get outside the array");
}

static void ArrayTyping()
{
    Builder b;
    b.Variable("Points", PinType::Float3Array, "1,2,3; 4,5,6");
    b.Variable("Speed", PinType::Float, "1");
    b.Variable("Body", PinType::Physics);
    const auto points = b.Add("Variable.Get", "Points");
    const auto speed = b.Add("Variable.Get", "Speed");
    const auto add = b.Add("Array.Add");
    Check(!b.Link(speed, "Value", add, "Array").empty(), "a float is not an array");
    b.Must(points, "Value", add, "Array");
    Check(b.Find(add, "Item", true)->Type == PinType::Float3, "Vector array makes the item a Vector");
    Check(!b.Link(b.Add("Variable.Get", "Body"), "Value", add, "Item").empty(), "a component cannot be an element");
    const auto fromItem = b.Add("Array.Contains");
    b.Must(speed, "Value", fromItem, "Item");
    Check(b.Find(fromItem, "Array", true)->Type == PinType::FloatArray, "the item can decide the array type");
    Check(!b.Link(points, "Value", fromItem, "Array").empty(), "a decided type no longer changes");
    const auto sort = b.Add("Array.Sort");
    Check(!b.Link(points, "Value", sort, "Array").empty(), "vectors have no order");
    const auto make = b.Add("Array.Make");
    b.Must(speed, "Value", make, "Item1");
    Check(b.Find(make, "Array", false)->Type == PinType::FloatArray, "Make Array follows its items");

    // A write to an array that is not connected would be lost.
    Builder lost;
    const auto clear = lost.Add("Array.Clear");
    lost.Must(lost.Event("Event.BeginPlay"), "then", clear, "exec");
    Check(lost.Compile().find("配列をつないで") != std::string::npos, "an unconnected target is an error");
}

static void BreakLoop()
{
    Builder b;
    b.Variable("Found", PinType::Int, "-1");
    const auto make = b.Add("Array.Make");

    b.Events().FindNode(make)->ValueType = PinType::String;
    ReconstructNode(b.Data, b.Events(), *b.Events().FindNode(make));
    b.Set(make, "Item0", "x");
    b.Set(make, "Item1", "y");
    b.Set(make, "Item2", "z");
    const auto each = b.Add("Flow.ForEachLoopWithBreak");
    b.Must(b.Event("Event.BeginPlay"), "then", each, "exec");
    b.Must(make, "Array", each, "Array");
    const auto branch = b.Add("Flow.Branch");
    const auto equal = b.Add("Math.Equal");
    b.Must(each, "ArrayElement", equal, "A");
    b.Set(equal, "B", "y");
    b.Must(each, "LoopBody", branch, "exec");
    b.Must(equal, "ReturnValue", branch, "Condition");
    const auto found = b.Add("Variable.Set", "Found");
    b.Must(branch, "True", found, "exec");
    b.Must(each, "ArrayIndex", found, "Value");
    b.Must(found, "then", each, "Break");
    Same(b.Compile(), "", "break loop");
    Same(b.Value("Found"), "1", "break stops at the match");
}

static void Timelines()
{
    Builder b;
    b.Variable("Alpha", PinType::Float, "0");
    b.Variable("Ends", PinType::Int, "0");
    const auto timeline = b.Add("Flow.Timeline");
    SetTimelineKeys(*b.Events().FindNode(timeline), {{0, 0}, {1, 10}, {2, 4}});
    b.Must(b.Event("Event.BeginPlay"), "then", timeline, "PlayFromStart");
    const auto alpha = b.Add("Variable.Set", "Alpha");
    b.Must(timeline, "Update", alpha, "exec");
    b.Must(timeline, "Value", alpha, "Value");
    const auto ends = b.Add("Utility.IncrementInt");
    b.Must(b.Add("Variable.Get", "Ends"), "Value", ends, "Value");
    b.Must(timeline, "Finished", ends, "exec");
    Same(b.Compile(), "", "timeline");
    b.Tick(0.5f);
    Same(b.Value("Alpha"), "5", "halfway to the first key");
    b.Tick(1.0f);
    Same(b.Value("Alpha"), "7", "between the second and third key");
    b.Tick(1.0f);
    b.Tick(1.0f);
    Same(b.Value("Alpha") + " " + b.Value("Ends"), "4 1", "stops on the last key and finishes once");

    // The generated code and the editor preview agree for every interpolation.
    for (int mode = 0; mode < 3; ++mode)
    {
        Builder c;
        const auto node = c.Add("Flow.Timeline");
        const std::vector<TimelineKey> keys = {{0.25f, -1}, {0.5f, 3}, {0.5f, 2}, {1.5f, 0.5f}};
        SetTimelineKeys(*c.Events().FindNode(node), keys);
        c.Events().FindNode(node)->Count = mode;
        c.Set(node, "Loop", "true");
        c.Must(c.Event("Event.BeginPlay"), "then", node, "Play");
        Same(c.Compile(), "", "looping timeline");
        float time = 0;
        bool same = true;
        for (int i = 0; i < 40; ++i)
        {
            c.Tick(0.11f);
            time = std::fmod(time + 0.11f, 1.5f);
            const float expected = EvaluateTimeline(keys, static_cast<TimelineInterpolation>(mode), time);
            same &= std::fabs(std::stof(c.Value(OutputVariableName(node, "Value"))) - expected) < 0.01f;
        }
        Check(same, "timeline preview matches the script, mode " + std::to_string(mode));
    }
}

static void FormatText()
{
    Builder b;
    b.Variable("Text", PinType::String);
    b.Variable("Hp", PinType::Int, "7");
    const auto format = b.Add("String.Format", "HP {hp}/{max} \"{hp}\" { } {bad name}");
    const auto* node = b.Events().FindNode(format);
    Check(node->Inputs.size() == 2 && node->Inputs[0].Name == "hp" && node->Inputs[1].Name == "max", "placeholders become pins");
    b.Must(b.Add("Variable.Get", "Hp"), "Value", format, "hp");
    b.Set(format, "max", "10");
    const auto set = b.Add("Variable.Set", "Text");
    b.Must(b.Event("Event.BeginPlay"), "then", set, "exec");
    b.Must(format, "ReturnValue", set, "Value");
    Same(b.Compile(), "", "format");
    Same(b.Value("Text"), "HP 7/10 \"7\" { } {bad name}", "format text");
}

static void Collapse()
{
    // BeginPlay -> [Total = Total + Base * 2] -> Done = Total
    const auto build = [](Builder& b, std::vector<uint32_t>& inside) {
        b.Variable("Total", PinType::Float, "1");
        b.Variable("Base", PinType::Float, "5");
        b.Variable("Done", PinType::Float, "0");
        const auto base = b.Add("Variable.Get", "Base");
        const auto total = b.Add("Variable.Get", "Total");
        const auto multiply = b.Add("Math.Multiply");
        const auto add = b.Add("Math.Add");
        const auto set = b.Add("Variable.Set", "Total");
        const auto done = b.Add("Variable.Set", "Done");
        b.Must(base, "Value", multiply, "A");
        b.Set(multiply, "B", "2.0");
        b.Must(total, "Value", add, "A");
        b.Must(multiply, "ReturnValue", add, "B");
        b.Must(b.Event("Event.BeginPlay"), "then", set, "exec");
        b.Must(add, "ReturnValue", set, "Value");
        b.Must(set, "then", done, "exec");
        b.Must(set, "Output", done, "Value");
        inside = {total, multiply, add, set};
    };
    Builder b;
    std::vector<uint32_t> inside;
    build(b, inside);
    Same(b.Compile(), "", "before collapse");
    const std::string before = b.Value("Total") + " " + b.Value("Done");
    std::string reason;
    const auto name = CollapseToFunction(b.Data, b.Events().Name, inside, "NewFunction", reason);
    Check(!name.empty(), "collapse: " + reason);
    Same(b.Compile(), "", "after collapse");
    Same(b.Value("Total") + " " + b.Value("Done"), before, "collapsing keeps the behaviour");
    const Graph* function = b.Data.FindGraph(name);
    Check(function && function->Inputs.size() == 1 && function->Inputs[0].Name == "Base" && function->HasOutput && !function->Pure,
          "Base becomes a parameter and the new total the result");

    // Only pure nodes make a pure function.
    Builder p;
    build(p, inside);
    const auto pure = CollapseToFunction(p.Data, p.Events().Name, {inside[1], inside[2]}, "Sum", reason);
    Check(!pure.empty() && p.Data.FindGraph(pure)->Pure && p.Data.FindGraph(pure)->Inputs.size() == 2, "pure function: " + reason);
    Same(p.Compile(), "", "pure collapse");
    Same(p.Value("Total") + " " + p.Value("Done"), before, "the pure function returns the same value");

    // Refusals leave the asset untouched.
    Builder r;
    build(r, inside);
    const auto delay = r.Add("Flow.Delay");
    const std::string saved = Serialize(r.Data);
    Check(CollapseToFunction(r.Data, r.Events().Name, {delay}, "F", reason).empty() && !reason.empty(), "latent nodes stay in the event graph");
    Check(CollapseToFunction(r.Data, r.Events().Name, {r.Event("Event.BeginPlay")}, "F", reason).empty(), "events stay");
    Check(CollapseToFunction(r.Data, r.Events().Name, {}, "F", reason).empty(), "nothing selected");
    Check(Serialize(r.Data) == saved, "a refused collapse changes nothing");
}

// Every node type must generate code that compiles once its required inputs are connected.
static void EveryNodeCompiles()
{
    int tested = 0;
    for (const auto& definition : Definitions())
    {
        if (definition.Op == NodeOp::VariableGet || definition.Op == NodeOp::VariableSet ||
            definition.Op == NodeOp::CallFunction || definition.Op == NodeOp::CallCustomEvent ||
            definition.Op == NodeOp::FunctionEntry || definition.Op == NodeOp::FunctionResult ||
            definition.Op == NodeOp::IncrementInt || definition.Op == NodeOp::DecrementInt)
        {
            continue; // Need a named target.
        }
        std::vector<PinType> types = {PinType::Wildcard};
        if (definition.UsesWildcard && definition.Op != NodeOp::Reroute && !definition.WildcardTypes.empty())
        {
            types = definition.WildcardTypes;
        }
        for (const PinType type : types)
        {
            Builder b;
            b.Variable("List", IsArrayPinType(ArrayPinTypeOf(type)) ? ArrayPinTypeOf(type) : PinType::FloatArray);
            uint32_t node = 0;
            for (const auto& existing : b.Events().Nodes)
            {
                if (existing.Key == definition.Key) node = existing.Id;
            }
            node = node ? node : b.Add(definition.Key, {}, type);
            // Arrays first: a String pin on an output would otherwise decide the element type.
            if (definition.UsesWildcard)
            {
                for (const auto& pin : std::vector<Pin>(b.Events().FindNode(node)->Inputs))
                {
                    if (IsArrayPinType(pin.Type)) b.Must(b.Add("Variable.Get", "List"), "Value", node, pin.Name);
                }
            }
            if (IsPureNode(*b.Events().FindNode(node)))
            {
                // Read the first output from Print String.
                const auto print = b.Add("Utility.PrintString");
                b.Must(b.Event("Event.BeginPlay"), "then", print, "exec");
                const auto& outputs = b.Events().FindNode(node)->Outputs;
                if (outputs.empty()) continue;
                b.Must(node, std::string(outputs[0].Name), print, "InString");
            }
            else if (!b.Events().FindNode(node)->Inputs.empty() &&
                     b.Events().FindNode(node)->Inputs[0].Type == PinType::Exec)
            {
                b.Must(b.Event("Event.BeginPlay"), "then", node, std::string(b.Events().FindNode(node)->Inputs[0].Name));
            }
            auto source = GenerateSource(b.Data);
            const bool ok = CompileAndMap(source);
            std::string message;
            for (const auto& d : source.Diagnostics) message += d.Message + " ";
            Check(ok, definition.Key + " (" + PinTypeDisplayName(type) + "): " + message);
            ++tested;
        }
    }
    std::printf("%d node variants compiled\n", tested);
}

int main()
{
    ArrayNodes();
    ArrayTyping();
    BreakLoop();
    Timelines();
    FormatText();
    Collapse();
    EveryNodeCompiles();
    std::printf("%d checks, %d failed\n", g_Checks, g_Failures);
    return g_Failures != 0;
}
