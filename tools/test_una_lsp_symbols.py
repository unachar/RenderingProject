"""Check real UNA Language Server navigation, hover, signatures and outlines over stdio."""

import io
import json
import subprocess
import sys

from test_una_lsp_diagnostics import SERVER, URI, packet


def position(source, marked):
    """Place the cursor at | in a unique fragment. LSP columns count UTF-16 units."""
    left, right = marked.split("|")
    prefix = source[:source.index(left + right) + len(left)]
    line = prefix.rsplit("\n", 1)[-1]
    return {"line": prefix.count("\n"), "character": len(line.encode("utf-16-le")) // 2}


def span(source, marked, name):
    start = position(source, marked)
    return {"start": start, "end": dict(start, character=start["character"] + len(name))}


def main(server):
    doc = {"uri": URI}
    packets = [packet("initialize", {"capabilities": {}}, id="init"), packet("initialized", {})]
    checks = []

    def request(method, marker=None):
        params = {"textDocument": doc}
        if marker is not None:
            params["position"] = position(source, marker)
        index = len(packets)
        packets.append(packet("textDocument/" + method, params, id=index))
        return index

    def definition(marker, declaration=None, name=""):
        target = {"uri": URI, "range": span(source, declaration, name)} if declaration else None
        checks.append((request("definition", marker), (), target))

    def open_source():
        packets.append(packet("textDocument/didOpen", {"textDocument": {
            **doc, "languageId": "una", "version": 1, "text": source}}))

    def close_source():
        packets.append(packet("textDocument/didClose", {"textDocument": doc}))
        checks.append((request("documentSymbol"), (), None))

    for version, verb in enumerate(("Advance", "Retreat"), 1):
        source = f"""class Player : public MonoBehaviour {{
public:
    void OnUpdate(float dt) {{ /*移動🚀*/ {verb}(dt, speed); }}
private:
    float speed = 5.0f;
    /*移動🚀*/ void {verb}(float dt, float amount) {{ float step = amount * dt; }}
    void OnStart() {{ Flash(1.0f); }}
protected:
    coroutine Flash(float seconds) {{ wait(seconds); }}
}};
""".replace("\n", "\r\n")
        if version == 1:
            open_source()
        else:
            packets.append(packet("textDocument/didChange", {
                "textDocument": {**doc, "version": version}, "contentChanges": [{"text": source}]}))

        symbols = request("documentSymbol")
        checks += [(symbols, ("names",), ["OnUpdate", "speed", verb, "OnStart", "Flash"]),
                   (symbols, (2, "selectionRange"), span(source, "void |" + verb, verb)),
                   (symbols, (2, "range", "end"), position(source, "amount * dt; }|"))]
        definition("|" + verb + "(dt", "void |" + verb, verb)
        definition("dt, |speed", "float |speed", "speed")
        definition("|Flash(1", "coroutine |Flash", "Flash")
        definition("* |dt", verb + "(float |dt", "dt")
        hover = request("hover", "|" + verb + "(dt")
        signature = f"void {verb}(float dt, float amount)"
        checks += [(hover, ("range",), span(source, "|" + verb + "(dt", verb)),
                   (hover, ("signature",), signature),
                   (request("hover", "dt, |speed"), ("signature",), "float speed")]
        help_id = request("signatureHelp", verb + "(dt, |speed")
        checks += [(help_id, ("activeParameter",), 1), (help_id, ("signatures", 0, "label"), signature),
                   (request("signatureHelp", "Flash(|1"), ("signatures", 0, "label"),
                    "coroutine Flash(float seconds)")]
    close_source()

    # Wrappers share the file scope. A same-name field/local and a function are distinct.
    source = """int editable;
int Debug;
@editable(0.0f, 5.0f)
float speed = 2.0f;
int Player;
int Controller;
class Player : public Controller {
public:
    void OnStart() { Use(speed); }
private:
    float Flash = 0.1f;
    void Use(float speed) {
        { float Flash = speed; Flash /*call*/ (Flash); }
        Flash(Flash);
    }
};
struct Controller {
    coroutine Flash(float duration) { wait(duration); }
    void OnUpdate(float dt) { Flash(speed); }
};
void Log(string message) {}
float3 Position;
void Check() { Debug::Log("Flash"); /* Flash */ Position = transform.Position; }
"""
    open_source()
    definition("class |Player")
    definition("public |Controller")
    definition("Use(|speed", "float |speed = 2", "speed")
    definition("Flash = |speed", "Use(float |speed", "speed")
    definition("|Flash /*call*/", "coroutine |Flash", "Flash")
    definition("/*call*/ (|Flash", "{ float |Flash", "Flash")
    definition("|Flash(Flash)", "coroutine |Flash", "Flash")
    definition("Flash(|Flash)", "float |Flash = 0", "Flash")
    definition("Flash(|speed)", "float |speed = 2", "speed")
    checks += [(request("hover", "|Flash /*call*/"), ("signature",), "coroutine Flash(float duration)"),
               (request("hover", "Flash(|Flash)"), ("signature",), "float Flash")]
    # Engine API and attribute references must not jump to a similarly named script declaration.
    for marker, signature in (("@|editable", "@editable"), ("|Debug::", "Namespace Debug"),
                              ("Debug::|Log", "void Debug::Log(any value)"),
                              ("transform.|Position", "float3 Transform.Position")):
        definition(marker)
        checks.append((request("hover", marker), ("signature",), signature))
    definition("|Position =", "float3 |Position", "Position")
    definition('"|Flash"')
    definition("/* |Flash")
    close_source()

    source = "void OnStart() { Flash(); } coroutine Flash() { wait(1); }"
    open_source()
    definition("|Flash();", "coroutine |Flash", "Flash")
    checks.append((request("documentSymbol"), ("names",), ["OnStart", "Flash"]))
    close_source()

    # A component type, namespace and user variable may all be named Physics.
    source = """int Physics;
int AddComponent;
Physics body;
void OnStart() {
    /*移動🚀*/ body = AddComponent<Physics>();
    float3 gravity = Physics::GetGravity();
    Physics = AddComponent;
}
void OnCollisionEnter(Entity other) {
    if (other.HasComponent<Physics>()) {
        auto rb = other. /*衝突*/ GetComponent < PhysicsComponent > ();
    }
}
""".replace("\n", "\r\n")
    open_source()
    for marker, name, signature in (
        ("|Physics body", "Physics", "Component Type Physics"),
        ("body = |AddComponent", "AddComponent", "Physics AddComponent<Physics>()"),
        ("AddComponent<|Physics", "Physics", "Component Type Physics"),
        ("other.|HasComponent", "HasComponent", "bool Entity::HasComponent<Physics>()"),
        ("/*衝突*/ |GetComponent", "GetComponent", "Physics Entity::GetComponent<PhysicsComponent>()"),
        ("< |PhysicsComponent", "PhysicsComponent", "Component Type Physics"),
        ("|Physics::", "Physics", "Namespace Physics"),
        ("Physics::|GetGravity", "GetGravity", "float3 Physics::GetGravity()"),
    ):
        definition(marker)
        hover = request("hover", marker)
        checks += [(hover, ("signature",), signature), (hover, ("range",), span(source, marker, name))]
    definition("|Physics = AddComponent", "int |Physics", "Physics")
    definition("= |AddComponent;", "int |AddComponent", "AddComponent")
    checks.append((request("hover", "|Physics = AddComponent"), ("signature",), "int Physics"))
    close_source()

    # Arrays, enums and foreach variables are declarations too.
    source = """enum State { Idle, Run }
State current = State::Idle;
float[] samples = [1, 2, 3];
State[] history;
float Sum(float[] values, float start = 0) {
    float total = start;
    foreach (float value in values) { total += value; }
    for (float other : values) { total += other; }
    return total;
}
void OnStart() { current = State::Run; Sum(samples); history.Add(current); }
"""
    open_source()
    symbols = request("documentSymbol")
    checks += [(symbols, ("names",), ["State", "current", "samples", "history", "Sum", "OnStart"]),
               (symbols, (0, "kind"), 10), (symbols, (3, "detail"), "State[] history")]
    definition("|State current", "enum |State", "State")
    definition("= |State::Run", "enum |State", "State")
    definition("|current = State::Run", "State |current", "current")
    definition("Sum(|samples", "float[] |samples", "samples")
    definition("|history.Add", "State[] |history", "history")
    definition("in |values", "float[] |values", "values")
    definition("total += |value;", "foreach (float |value", "value")
    definition("total += |other", "for (float |other", "other")
    checks.append((request("signatureHelp", "Sum(|samples"), ("signatures", 0, "label"),
                   "float Sum(float[] values, float start = 0)"))
    close_source()

    # Outlines and signatures need only global declarations. The same names still
    # resolve to the local or parameter at each cursor, including after a nested block.
    names = [f"Action{i}" for i in range(128)]
    functions = [
        f"void {name}(float value) {{ float local{i} = value; "
        f"{{ int value = {i}; int nested{i} = value; int speed = value; int seen{i} = speed; }} "
        f"float after{i} = value; }}"
        for i, name in enumerate(names)
    ]
    source = "\r\n".join(["class Player {", "float speed;", *functions,
                          "void OnStart() { Action127(speed); }", "};"])
    open_source()
    outline = request("documentSymbol")
    checks += [(outline, ("names",), ["speed", *names, "OnStart"]),
               (outline, (1, "range", "end"), position(source, "after0 = value; }|")),
               (outline, (128, "range", "end"), position(source, "after127 = value; }|")),
               (request("signatureHelp", "Action127(|speed)"), ("signatures", 0, "label"),
                "void Action127(float value)"),
               (request("hover", "nested127 = |value"), ("signature",), "int value"),
               (request("hover", "after127 = |value"), ("signature",), "float value")]
    definition("nested127 = |value", "int |value = 127;", "value")
    definition("after127 = |value", "Action127(float |value)", "value")
    # A global already has a fixed scope end, but must remain a lookup candidate
    # after all 128 same-name locals have left their scopes.
    definition("seen127 = |speed", "nested127 = value; int |speed = value;", "speed")
    definition("Action127(|speed)", "float |speed;", "speed")
    checks += [(request("hover", "seen127 = |speed"), ("signature",), "int speed"),
               (request("hover", "Action127(|speed)"), ("signature",), "float speed")]
    close_source()

    packets += [packet("shutdown", None, id="stop"), packet("exit", None)]
    stream = io.BytesIO(subprocess.check_output([server], input=b"".join(packets), timeout=30))
    results = {}
    notifications = 0
    while header := stream.readline():
        assert stream.readline() == b"\r\n"
        message = json.loads(stream.read(int(header.split(b":")[1])))
        assert "error" not in message, message
        if message.get("method") == "textDocument/publishDiagnostics":
            notifications += 1
            assert message["params"]["uri"] == URI, message
            # The fixture leaves `step` unused, which is only a warning.
            assert all(item["severity"] == 2 for item in message["params"]["diagnostics"]), message
        else:
            results[message["id"]] = message["result"]
    assert notifications == 13, notifications
    for index, path, expected in checks:
        actual = results[index]
        if path == ("names",):
            actual = [entry["name"] for entry in actual]
        elif path == ("signature",):
            actual = actual["contents"]["value"].splitlines()[1]
        else:
            for field in path:
                actual = actual[field]
        assert actual == expected, (index, path, actual, expected)
    print(f"UNA LSP symbols: {len(checks)} checks, {notifications} clean diagnostic notifications")


if __name__ == "__main__":
    if not __debug__:
        sys.exit("Run without -O to enable symbol assertions")
    main(sys.argv[1] if len(sys.argv) > 1 else SERVER)
