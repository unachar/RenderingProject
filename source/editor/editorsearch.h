#pragma once
// エディター共通のあいまい検索（コマンド検索・横断検索・ノードの追加）
#include <algorithm>
#include <sstream>
#include <string>

namespace EditorSearch
{
    inline std::string Lower(const std::string& s) // ASCII だけを小文字にする。UTF-8 の日本語はそのまま
    {
        std::string r = s;
        for (char& c : r)
            c = static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c);
        return r;
    }

    // 文字が順番どおりに含まれていれば一致。連続・単語の頭・先頭ほど高得点。含まれなければ -1。どちらも小文字で渡す
    inline int Fuzzy(const std::string& query, const std::string& text)
    {
        if (query.empty())
            return 0;
        const size_t whole = text.find(query);
        if (whole != std::string::npos)
            return 1000 - static_cast<int>((std::min)(whole, size_t{200})) + (whole == 0 ? 400 : (text[whole - 1] == ' ' ? 200 : 0)) -
                   static_cast<int>((std::min)(text.size(), size_t{100}));
        int score = 0;
        size_t at = 0, previous = std::string::npos;
        for (char c : query)
        {
            // 日本語は 1 文字が 3 バイトなので、飛び飛びの一致は別の文字を拾ってしまう。続きの一致だけを認める
            if (static_cast<unsigned char>(c) >= 0x80)
                return -1;
            if (c == ' ')
                continue;
            at = text.find(c, at);
            if (at == std::string::npos)
                return -1;
            score += previous != std::string::npos && at == previous + 1 ? 12 : (at == 0 || text[at - 1] == ' ' ? 9 : 1);
            previous = at++;
        }
        return score;
    }

    // 空白区切りの語がすべて label か keywords にあるときだけ点を付ける（どちらも小文字）。含まれなければ -1
    inline int Match(const std::string& query, const std::string& label, const std::string& keywords)
    {
        int total = 0;
        std::istringstream words(query);
        for (std::string word; words >> word;)
        {
            const int inLabel = Fuzzy(word, label);
            const size_t inKeywords = keywords.find(word);
            const int best = (std::max)(inLabel, inKeywords != std::string::npos ? 500 - static_cast<int>((std::min)(inKeywords, size_t{100})) : -1);
            // 短い語の飛び飛びの一致は、ほとんどが偶然なので採らない
            if (best < 0 || (best < 100 && (word.size() < 3 || best < static_cast<int>(word.size()) * 5)))
                return -1;
            total += best;
        }
        return total;
    }
}
