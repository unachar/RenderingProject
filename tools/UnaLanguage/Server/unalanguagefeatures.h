#pragma once
// UNA 言語サーバーの各機能（エラー表示・補完・ホバー・引数ヒント・定義へ移動・アウトライン）。
// 解析はエンジン本体と同じ Una::Compiler / Una::ApiCatalog を使い、結果を LSP の JSON 形式で返す。
#include "json.h"

#include <string>
#include <vector>

namespace UnaLanguage
{
    // LSP の位置。Line / Character とも 0 始まりで、Character は UTF-16 の単位で数える。
    struct Position
    {
        int Line = 0;
        int Character = 0;
    };

    // 開いている 1 ファイルの内容。UTF-8 のバイト位置と LSP の位置を相互に変換する。
    class TextDocument
    {
      public:
        TextDocument() = default;
        explicit TextDocument(std::string text);

        const std::string& Text() const { return m_Text; }

        size_t ToByteOffset(Position position) const;
        Position ToPosition(size_t byteOffset) const;
        // コンパイラの位置（1 始まりの行・1 始まりのバイト列）をバイト位置に変換する
        size_t CompilerLocationToByteOffset(int line, int byteColumn) const;

      private:
        std::string m_Text;
        std::vector<size_t> m_LineStarts;
    };

    Json::Value BuildDiagnostics(const TextDocument& document);
    Json::Value BuildCompletion(const TextDocument& document, Position position, const std::string& triggerCharacter);
    Json::Value BuildHover(const TextDocument& document, Position position);
    Json::Value BuildSignatureHelp(const TextDocument& document, Position position);
    Json::Value BuildDefinition(const TextDocument& document, Position position, const std::string& uri);
    Json::Value BuildDocumentSymbols(const TextDocument& document);
} // namespace UnaLanguage
