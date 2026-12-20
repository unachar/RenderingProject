#include "models/modelresourcemap.h"
#include <cassert>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <new>
#include <random>

namespace
{
    bool measure = false;
    size_t calls = 0, bytes = 0, cases = 0;
}
void* operator new(size_t n)
{
    if (measure) { ++calls; bytes += n; }
    if (auto p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, size_t) noexcept { std::free(p); }

namespace
{
using Map = ModelResourceMap;
constexpr size_t maxPayload = 16 * 1024 * 1024;
constexpr size_t maxEntries = 1024 * 1024;
constexpr size_t maxString = 65536;
const std::string identity = "animated|left-handed|v1";
uint64_t hash(const std::string& s, uint64_t h = 14695981039346656037ull)
{
    for (unsigned char c : s) h = (h ^ c) * 1099511628211ull;
    return h;
}
void put(std::ostream& s, uint64_t value, unsigned width)
{
    for (unsigned i = 0; i < width; ++i) s.put(static_cast<char>((value >> (i * 8)) & 255));
}
// Retained encoder from the original importer. The fixture compares the entire buffer, not just a hash.
bool legacy(const Map& m, std::string& payload)
{
    std::vector<std::pair<std::string, std::string>> keys;
    for (const auto& c : m.Categories())
        for (const auto& n : c.second) keys.emplace_back(c.first, n.first);
    if (keys.size() > maxEntries) return false;
    std::sort(keys.begin(), keys.end());
    std::ostringstream s(std::ios::binary);
    put(s, keys.size(), 4);
    for (const auto& key : keys)
    {
        const auto& values = m.Categories().at(key.first).at(key.second);
        if (key.first.size() > maxString || key.second.size() > maxString ||
            values.empty() || values.size() > maxEntries) return false;
        for (auto text : {&key.first, &key.second})
        {
            put(s, text->size(), 4);
            s.write(text->data(), static_cast<std::streamsize>(text->size()));
        }
        put(s, values.size(), 4);
        for (auto value : values) put(s, value, 4);
        if (s.tellp() > static_cast<std::streamoff>(maxPayload)) return false;
    }
    payload = s.str();
    return true;
}
void check(const Map& m, bool valid = true)
{
    std::string payload;
    assert(legacy(m, payload) == valid);
    const auto expected = valid ? hash(identity, hash(payload)) : 0;
    assert(m.Fingerprint(identity) == expected);
    std::ostringstream output(std::ios::binary);
    assert(m.Write(output, expected) == valid);
    if (valid)
    {
        std::ostringstream ref(std::ios::binary);
        ref.write("MDLMAP01", 8);
        put(ref, 1, 4); put(ref, expected, 8); put(ref, payload.size(), 4); put(ref, hash(payload), 8);
        ref.write(payload.data(), payload.size());
        assert(ref.str() == output.str());
        Map decoded;
        std::istringstream in(output.str(), std::ios::binary);
        assert(decoded.Read(in, expected));
        assert(decoded.Categories() == m.Categories());
    }
    else assert(output.str().empty());
    ++cases;
}

struct Result { uint64_t h; size_t calls, bytes; long us; };
template<class F> Result timed(F f)
{
    calls = bytes = 0;
    auto start = std::chrono::steady_clock::now();
    measure = true;
    const auto result = f();
    measure = false;
    return {result, calls, bytes, static_cast<long>(std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - start).count())};
}
}

int main(int argc, char**)
{
    Map empty;
    check(empty);
    std::mt19937 rng(0xf64b);
    const std::vector<std::string> words{"", "bone", "M", "material", std::string("part\0B", 6),
        "te\r\nxt", std::string("\xff\x80z", 3), "スケルトン", std::string(132, 'Z')};
    for (int t = 0; t < 192; ++t)
    {
        Map m;
        for (unsigned i = 0, count = rng() % 220; i < count; ++i)
        {
            auto& c = words[rng() % words.size()];
            auto& n = words[rng() % words.size()];
            uint32_t index = rng() % 3 ? static_cast<uint32_t>(rng()) : 0xffffffffu;
            if ((rng() & 7) == 0) m.Set(c, n, index);
            else { m.Add(c, n, index); m.Add(c, n, index); }
        }
        check(m);
    }
    for (bool category : {false, true})
        for (size_t n : {maxString, maxString + 1})
        {
            Map m;
            auto s = std::string(n, 'x');
            m.Add(category ? s : "c", category ? "n" : s, 3);
            check(m, n == maxString);
        }
    // Exactly the payload cap; adding one byte must reject before writing the public header.
    for (unsigned extra : {0u, 1u})
    {
        Map m;
        size_t left = maxPayload + extra - 4;
        for (unsigned i = 0; left; ++i)
        {
            const size_t n = std::min<size_t>(maxString, left - 17);
            std::string name(n, 'a');
            name.replace(0, 4, std::to_string(1000 + i));
            m.Add("c", name, i);
            left -= n + 17;
        }
        check(m, !extra);
    }
    Map large;
    for (uint32_t i = 0; i < 4096; ++i)
    {
        const auto category = std::vector<std::string>{"bone", "mesh", "material", "vmd"}[i % 4];
        const auto name = "avatar_part_attachment_" + std::to_string(i);
        large.Add(category, name, i);
        if (i % 9 == 0) large.Add(category, name, i + 4096);
    }
    check(large);
    std::vector<long> before, after;
    Result a{}, b{};
    for (unsigned run = 0; run < 13; ++run)
    {
        auto old = [&]{
            std::string payload;
            if (!legacy(large, payload)) std::abort();
            return hash(identity, hash(payload));
        };
        auto now = [&]{ return large.Fingerprint(identity); };
        if (run & 1) { b = timed(now); a = timed(old); }
        else { a = timed(old); b = timed(now); }
        assert(a.h == b.h);
        before.push_back(a.us); after.push_back(b.us);
    }
    std::sort(before.begin(), before.end());
    std::sort(after.begin(), after.end());
    std::cout << "Model map Encode/Fingerprint A/B " << cases << " snapshots; 4096 keys; new calls "
              << a.calls << " -> " << b.calls << "; requested bytes " << a.bytes << " -> " << b.bytes
              << "; Linux median us " << before[6] << " -> " << after[6] << std::endl;
    if (argc == 1)
    {
        assert(b.calls <= 4 && b.calls < a.calls / 100);
        assert(b.bytes < a.bytes / 2);
    }
}
