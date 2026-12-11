// UNA 言語サーバー（Language Server Protocol）
// 標準入出力で JSON-RPC を受け取り、Visual Studio などのエディターに
// エラー表示・補完・ホバー・引数ヒント・定義へ移動・アウトラインを提供する。
#include "pch.h"

#include "json.h"
#include "unalanguagefeatures.h"

#include <cstdlib>
#include <fcntl.h>
#include <io.h>
#include <iostream>
#include <map>

namespace
{
    // JSON-RPC のエラーコード
    constexpr int kMethodNotFound = -32601;
    constexpr int kInternalError = -32603;

    // LSP の TextDocumentSyncKind.Full（変更のたびにファイル全体が送られてくる）
    constexpr int kTextDocumentSyncFull = 1;

    std::map<std::string, UnaLanguage::TextDocument> g_Documents;
    bool g_ShutdownRequested = false;

    // ---------------------------------------------------------------------
    // 送受信（ヘッダー "Content-Length: N" + 空行 + 本文）
    // ---------------------------------------------------------------------
    bool ReadMessage(std::string& outBody)
    {
        size_t contentLength = 0;
        std::string line;
        while (true)
        {
            line.clear();
            int ch = 0;
            while ((ch = std::fgetc(stdin)) != EOF && ch != '\n')
            {
                line.push_back(static_cast<char>(ch));
            }
            if (ch == EOF)
            {
                return false;
            }
            if (!line.empty() && line.back() == '\r')
            {
                line.pop_back();
            }
            if (line.empty())
            {
                break; // ヘッダーの終わり
            }

            const std::string lengthHeader = "Content-Length:";
            if (line.compare(0, lengthHeader.size(), lengthHeader) == 0)
            {
                contentLength = static_cast<size_t>(std::strtoull(line.c_str() + lengthHeader.size(), nullptr, 10));
            }
        }

        outBody.assign(contentLength, '\0');
        return contentLength == 0 || std::fread(outBody.data(), 1, contentLength, stdin) == contentLength;
    }

    void WriteMessage(const Json::Value& message)
    {
        const std::string body = message.Serialize();
        std::fprintf(stdout, "Content-Length: %zu\r\n\r\n", body.size());
        std::fwrite(body.data(), 1, body.size(), stdout);
        std::fflush(stdout);
    }

    void SendResult(const Json::Value& id, Json::Value result)
    {
        Json::Value response = Json::Value::MakeObject();
        response.Set("jsonrpc", "2.0");
        response.Set("id", id);
        response.Set("result", std::move(result));
        WriteMessage(response);
    }

    void SendError(const Json::Value& id, int code, const std::string& message)
    {
        Json::Value error = Json::Value::MakeObject();
        error.Set("code", code);
        error.Set("message", message);

        Json::Value response = Json::Value::MakeObject();
        response.Set("jsonrpc", "2.0");
        response.Set("id", id);
        response.Set("error", std::move(error));
        WriteMessage(response);
    }

    void SendNotification(const std::string& method, Json::Value params)
    {
        Json::Value notification = Json::Value::MakeObject();
        notification.Set("jsonrpc", "2.0");
        notification.Set("method", method);
        notification.Set("params", std::move(params));
        WriteMessage(notification);
    }

    // ---------------------------------------------------------------------
    // ハンドラー
    // ---------------------------------------------------------------------
    Json::Value MakeTriggerCharacters(std::initializer_list<const char*> characters)
    {
        Json::Value array = Json::Value::MakeArray();
        for (const char* character : characters)
        {
            array.Push(character);
        }
        return array;
    }

    Json::Value HandleInitialize()
    {
        Json::Value textDocumentSync = Json::Value::MakeObject();
        textDocumentSync.Set("openClose", true);
        textDocumentSync.Set("change", kTextDocumentSyncFull);

        Json::Value completionProvider = Json::Value::MakeObject();
        completionProvider.Set("triggerCharacters", MakeTriggerCharacters({".", ":", "<", "@"}));
        completionProvider.Set("resolveProvider", false);

        Json::Value signatureHelpProvider = Json::Value::MakeObject();
        signatureHelpProvider.Set("triggerCharacters", MakeTriggerCharacters({"(", ","}));
        signatureHelpProvider.Set("retriggerCharacters", MakeTriggerCharacters({","}));

        Json::Value capabilities = Json::Value::MakeObject();
        capabilities.Set("textDocumentSync", std::move(textDocumentSync));
        capabilities.Set("completionProvider", std::move(completionProvider));
        capabilities.Set("signatureHelpProvider", std::move(signatureHelpProvider));
        capabilities.Set("hoverProvider", true);
        capabilities.Set("definitionProvider", true);
        capabilities.Set("documentSymbolProvider", true);

        Json::Value serverInfo = Json::Value::MakeObject();
        serverInfo.Set("name", "UNA Language Server");
        serverInfo.Set("version", "1.0.0");

        Json::Value result = Json::Value::MakeObject();
        result.Set("capabilities", std::move(capabilities));
        result.Set("serverInfo", std::move(serverInfo));
        return result;
    }

    void PublishDiagnostics(const std::string& uri)
    {
        const auto found = g_Documents.find(uri);
        Json::Value params = Json::Value::MakeObject();
        params.Set("uri", uri);
        params.Set("diagnostics",
                   found != g_Documents.end() ? UnaLanguage::BuildDiagnostics(found->second) : Json::Value::MakeArray());
        SendNotification("textDocument/publishDiagnostics", std::move(params));
    }

    UnaLanguage::Position ReadPosition(const Json::Value& params)
    {
        UnaLanguage::Position position{};
        position.Line = params["position"]["line"].AsInt();
        position.Character = params["position"]["character"].AsInt();
        return position;
    }

    const UnaLanguage::TextDocument* FindDocument(const Json::Value& params)
    {
        const auto found = g_Documents.find(params["textDocument"]["uri"].AsString());
        return found != g_Documents.end() ? &found->second : nullptr;
    }

    // 通知（id なし）を処理する
    void HandleNotification(const std::string& method, const Json::Value& params)
    {
        if (method == "textDocument/didOpen")
        {
            const std::string& uri = params["textDocument"]["uri"].AsString();
            g_Documents[uri] = UnaLanguage::TextDocument(params["textDocument"]["text"].AsString());
            PublishDiagnostics(uri);
        }
        else if (method == "textDocument/didChange")
        {
            const std::string& uri = params["textDocument"]["uri"].AsString();
            const auto& changes = params["contentChanges"].Items();
            if (!changes.empty())
            {
                // 全文同期なので最後の変更がファイル全体になる
                g_Documents[uri] = UnaLanguage::TextDocument(changes.back()["text"].AsString());
                PublishDiagnostics(uri);
            }
        }
        else if (method == "textDocument/didClose")
        {
            const std::string& uri = params["textDocument"]["uri"].AsString();
            g_Documents.erase(uri);
            PublishDiagnostics(uri); // 閉じたファイルのエラー表示を消す
        }
        else if (method == "exit")
        {
            std::exit(g_ShutdownRequested ? 0 : 1);
        }
        // initialized / $/cancelRequest / workspace/didChangeConfiguration などは何もしない
    }

    // リクエスト（id あり）を処理して結果を返す。未対応なら false
    bool HandleRequest(const std::string& method, const Json::Value& params, Json::Value& outResult)
    {
        if (method == "initialize")
        {
            outResult = HandleInitialize();
            return true;
        }
        if (method == "shutdown")
        {
            g_ShutdownRequested = true;
            outResult = Json::Value();
            return true;
        }

        const bool isDocumentRequest = method == "textDocument/completion" || method == "textDocument/hover" ||
                                       method == "textDocument/signatureHelp" ||
                                       method == "textDocument/definition" ||
                                       method == "textDocument/documentSymbol";
        if (!isDocumentRequest)
        {
            return false;
        }

        const UnaLanguage::TextDocument* document = FindDocument(params);
        if (document == nullptr)
        {
            outResult = Json::Value(); // 開かれていないファイルには結果なし
            return true;
        }

        if (method == "textDocument/completion")
        {
            outResult = UnaLanguage::BuildCompletion(*document, ReadPosition(params),
                                                     params["context"]["triggerCharacter"].AsString());
        }
        else if (method == "textDocument/hover")
        {
            outResult = UnaLanguage::BuildHover(*document, ReadPosition(params));
        }
        else if (method == "textDocument/signatureHelp")
        {
            outResult = UnaLanguage::BuildSignatureHelp(*document, ReadPosition(params));
        }
        else if (method == "textDocument/definition")
        {
            outResult = UnaLanguage::BuildDefinition(*document, ReadPosition(params),
                                                     params["textDocument"]["uri"].AsString());
        }
        else
        {
            outResult = UnaLanguage::BuildDocumentSymbols(*document);
        }
        return true;
    }

    void Dispatch(const Json::Value& message)
    {
        const std::string& method = message["method"].AsString();
        const Json::Value& params = message["params"];
        if (!message.Has("id"))
        {
            HandleNotification(method, params);
            return;
        }
        if (method.empty())
        {
            return; // クライアントからの応答。サーバーからリクエストは送らないので無視する
        }

        const Json::Value& id = message["id"];
        try
        {
            Json::Value result;
            if (HandleRequest(method, params, result))
            {
                SendResult(id, std::move(result));
            }
            else
            {
                SendError(id, kMethodNotFound, "未対応のメソッドです: " + method);
            }
        }
        catch (const std::exception& exception)
        {
            SendError(id, kInternalError, exception.what());
        }
    }
} // namespace

int main()
{
    // 改行コードの変換で Content-Length がずれないよう、標準入出力をバイナリにする
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);

    std::string body;
    while (ReadMessage(body))
    {
        Json::Value message;
        if (!Json::Value::Parse(body, message))
        {
            continue; // 壊れたメッセージは読み飛ばす
        }
        Dispatch(message);
    }
    return 0;
}
