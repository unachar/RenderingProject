#pragma once
#include <json/json.h>
#include <cstddef>
#include <cstdint>
#include <istream>
#include <limits>
#include <memory>
#include <new>

namespace SceneFile
{
    // 埋め込みメッシュを含むシーンは数 MiB になる。通常ファイルは全長を一度だけ確保する。
    // シーク不可や読み込み中の追記では、JsonCpp の逐次読み込みを使う。
    inline bool ParseJsonInput(std::istream& input, const Json::CharReader::Factory& factory, Json::Value& root,
                               Json::String& errors)
    {
        const auto fallback = [&] { return Json::parseFromStream(factory, input, &root, &errors); };
        auto* buffer = input.rdbuf();
        if (!input.good() || !buffer)
            return fallback();

        const auto start = buffer->pubseekoff(0, std::ios::cur, std::ios::in);
        const std::streampos invalid{std::streamoff(-1)};
        if (start == invalid)
            return fallback();
        const auto end = buffer->pubseekoff(0, std::ios::end, std::ios::in);
        if (end == invalid)
            return fallback();
        const auto rewind = [&] {
            if (buffer->pubseekpos(start, std::ios::in) != invalid)
                return true;
            errors = "Could not restore scene input position.";
            return false;
        };
        if (!rewind())
            return false;

        const auto length = end - start;
        if (length <= 0 || length > (std::numeric_limits<std::streamsize>::max)() ||
            static_cast<std::uintmax_t>(length) > (std::numeric_limits<std::size_t>::max)())
            return fallback();
        // 同じハンドルで測った長さでも、直後に短縮されることがある。確保失敗だけで破損扱いにしない。
        std::unique_ptr<char[]> bytes(new (std::nothrow) char[static_cast<std::size_t>(length)]);
        if (!bytes)
            return fallback();
        input.read(bytes.get(), static_cast<std::streamsize>(length));
        const auto count = input.gcount();
        if (input.bad())
        {
            errors = "Could not read scene input.";
            return false;
        }
        if (buffer->sgetc() != std::char_traits<char>::eof())
        {
            bytes.reset();
            input.clear();
            return rewind() && fallback();
        }
        const std::unique_ptr<Json::CharReader> reader(factory.newCharReader());
        return reader->parse(bytes.get(), bytes.get() + count, &root, &errors);
    }
}
