// g++ -O2 -std=c++17 tools/una_editor_line_index_test.cpp -o /tmp/una_line_index_test
#include "../source/editor/unacodespacelineindex.h"
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <random>
#include <string>
#include <vector>

using Index = std::vector<std::size_t>;
using Clock = std::chrono::steady_clock;
static std::size_t checks = 0;
static volatile std::size_t sink = 0;

// The pre-change editor implementation; LF alone starts a new line, including an empty final line.
static void Full(std::string_view s, Index& offsets)
{
    offsets.clear();
    offsets.push_back(0);
    for (std::size_t i = 0; i < s.size(); ++i)
        if (s[i] == '\n')
            offsets.push_back(i + 1);
}
static std::size_t Verified(const std::string& a, const std::string& b)
{
    std::size_t p = 0;
    while (std::min(a.size(), b.size()) - p >= 1024 && std::memcmp(a.data() + p, b.data() + p, 1024) == 0)
        p += 1024;
    return p;
}
static void Check(const std::string& s, std::size_t p, Index& result)
{
    Una::CodeSpace::UpdateLineOffsets(s, p, result);
    Index expected;
    Full(s, expected);
    if (result != expected)
    {
        std::cerr << "wrong line starts, case " << checks << ", prefix=" << p << ", bytes=" << s.size() << '\n';
        std::exit(1);
    }
    ++checks;
}
static void Edits()
{
    Index lines;
    std::string previous;
    auto edit = [&](std::string next)
    {
        Check(next, Verified(previous, next), lines);
        previous = std::move(next);
    };
    edit("");
    edit("\r\n\n\r");
    edit(std::string(1023, 'a') + "\n");
    edit(previous + "\n");
    edit(previous.substr(0, 1024));
    edit(previous + std::string("\x00\xff\x80\n", 4) + "り\n");
    edit(std::string(1024, '\n')); // same size, unrelated document
    edit(std::string(32768, '\n'));
    edit(previous.substr(0, 1024));
    Check(previous, 0, lines); // file reload / callback with no proof
    Index cold;
    Check(previous, 1024, cold); // no previous index
    Check("new\nfile", 1024, cold); // malformed out-of-range prefix falls back to a full rebuild
    std::mt19937 rng(12021);
    std::string base;
    for (int i = 0; i < 300; ++i) base += "    // 猫\r\nvar n = 20;\n";
    edit(base);
    for (int i = 0; i < 5000; ++i)
    {
        if (previous.size() < 2048 || i % 100 == 0) edit(base + base);
        const auto at = i % 4 == 0 ? previous.size() : rng() % (previous.size() + 1);
        std::string add;
        for (unsigned j = rng() % 32; j; --j)
            add.push_back(rng() % 5 ? static_cast<char>(rng()) : '\n');
        auto next = previous;
        next.replace(at, rng() % 32, add);
        if (i % 17 == 0) Check(next, 0, lines); // undo/IME without proof
        else Check(next, Verified(previous, next), lines);
        previous = std::move(next);
    }
}
static void Benchmark()
{
    constexpr std::size_t size = 256 * 1024;
    std::string a(size, 'x');
    for (std::size_t i = 79; i < size; i += 80) a[i] = '\n';
    std::string b = a;
    b[size - 2] = '\n';
    const std::size_t prefix = Verified(a, b);
    std::vector<double> oldUs, newUs;
    auto run = [&](bool incremental)
    {
        Index index;
        Full(a, index);
        const auto begin = Clock::now();
        for (int i = 0; i < 100; ++i)
        {
            const auto& src = i % 2 ? a : b;
            if (incremental) Una::CodeSpace::UpdateLineOffsets(src, prefix, index);
            else Full(src, index);
            sink = sink + index.size() + index.back();
        }
        return std::chrono::duration<double, std::micro>(Clock::now() - begin).count() / 100;
    };
    for (int i = 0; i < 9; ++i)
    {
        if (i % 2) { newUs.push_back(run(true)); oldUs.push_back(run(false)); }
        else { oldUs.push_back(run(false)); newUs.push_back(run(true)); }
    }
    std::sort(oldUs.begin(), oldUs.end());
    std::sort(newUs.begin(), newUs.end());
    std::cout << "Tail edit in 256 KiB: scanner bytes " << size << " -> " << size - prefix
              << "; median standalone line-index us/edit " << oldUs[4] << " -> " << newUs[4] << '\n';
}
int main()
{
    Edits();
    std::cout << checks << " differential line-index checks passed\n";
    Benchmark();
}
