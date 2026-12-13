"""Exercise publishDiagnostics via stdio. Pass an executable or build tools/UnaLanguage in Release."""

import io
import json
from pathlib import Path
import subprocess
import sys


SERVER = Path(__file__).parent / "UnaLanguage/bin/Release/UnaLanguageServer.exe"
URI = "file:///test.una"


def packet(method, params, **fields):
    body = json.dumps({"jsonrpc": "2.0", "method": method, "params": params, **fields},
                      ensure_ascii=False).encode("utf-8")
    return f"Content-Length: {len(body)}\r\n\r\n".encode() + body


def run(server, sources):
    packets = [packet("initialize", {"processId": None, "capabilities": {}}, id=1),
               packet("initialized", {}),
               packet("textDocument/didOpen", {"textDocument": {
                   "uri": URI, "languageId": "una", "version": 1, "text": sources[0]}})]
    for version, text in enumerate(sources[1:], 2):
        packets.append(packet("textDocument/didChange", {
            "textDocument": {"uri": URI, "version": version}, "contentChanges": [{"text": text}]}))
    packets += [packet("textDocument/didClose", {"textDocument": {"uri": URI}}),
                packet("shutdown", None, id=2), packet("exit", None)]
    return subprocess.run([server], input=b"".join(packets), stdout=subprocess.PIPE,
                          check=True, timeout=30).stdout


def notifications(response):
    stream = io.BytesIO(response)
    while header := stream.readline():
        length = int(header.split(b":")[1])
        if stream.readline() != b"\r\n":
            raise AssertionError("Missing JSON-RPC header separator")
        message = json.loads(stream.read(length))
        assert "error" not in message, message
        if message.get("method") == "textDocument/publishDiagnostics":
            assert message["params"]["uri"] == URI
            yield message["params"]["diagnostics"]


def main(server):
    sources = [
        "int value \r\n",  # EOF: underline the last token, not the trailing whitespace.
        "int value;",  # Must still publish [] to clear the previous diagnostic.
        "void OnStart() {\r\n  /*😀*/ UnknownName();\r\n}",
        "int value; ` int next;",  # Unrecognized byte before another token.
        "`",  # No non-EOF tokens.
        "int x; `\n" * 3000,
    ]
    eof, fixed, utf16, gap, empty, many, closed = notifications(run(server, sources))
    assert fixed == closed == []
    assert len(eof) == len(utf16) == len(gap) == len(empty) == 1

    def check(item, line, start, end):
        assert item["source"] == "UNA" and item["severity"] == 1 and item["message"], item
        assert item["range"] == {"start": {"line": line, "character": start},
                                 "end": {"line": line, "character": end}}, item

    check(eof[0], 0, 4, 9)
    check(utf16[0], 1, 9, 20)
    check(gap[0], 0, 11, 12)
    check(empty[0], 0, 0, 1)
    assert len(many) == 3000
    for i, item in enumerate(many):
        check(item, i, 7, 8)
    print("UNA LSP: diagnostic ranges, error clearing and 3,000 lexer errors passed")


if __name__ == "__main__":
    if not __debug__:
        sys.exit("Run without -O to enable diagnostic assertions")
    main(sys.argv[1] if len(sys.argv) > 1 else SERVER)
