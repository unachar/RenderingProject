"""Scene material slot and identity restore: actual Archive plus JsonCpp vs the owning-string path."""
from test_scene_archive_reads import root, run_archive_test, section, source

asset = (root / "source/assets/materialasset.cpp").read_text(encoding="utf-8-sig")
test = source.partition("int main()")[0] + r"""
#include <algorithm>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <new>
#include <sstream>
#include <utility>
""" + section(asset, "std::string FormatAssetHandle", "bool WriteAssetFile") + r"""

namespace {
size_t allocations, bytes;
bool measured;
}
void* operator new(size_t n) {
    if (measured) { ++allocations; bytes += n; }
    if (auto* p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, size_t) noexcept { std::free(p); }

struct Fields {
    std::vector<AssetHandle> slots{91, 92};
    AssetHandle id = 93;
    bool operator==(const Fields&) const = default;
};

// Capture failure results too; an exception after slot restoration must not rewind those slots.
template<class F> std::string checked(F&& fn) {
    try { fn(); return {}; }
    catch (const Json::Exception& e) { return e.what(); }
}
void restore(Json::Value& record, Fields& dst) {
    Archive read(Mode::Read, record);
    read("slots", dst.slots);
    read("sceneIdentity", dst.id);
}
AssetHandle referenceParse(const std::string& text) {
    if (text.size() != 21 || text.substr(0, 5) != "guid:") return 0;
    AssetHandle h = 0;
    const auto r = std::from_chars(text.data()+5,text.data()+text.size(),h,16);
    return r.ec == std::errc{} && r.ptr == text.data()+text.size() ? h : 0;
}
void reference(const Json::Value& record, Fields& dst) {
    if (!record.isObject()) return;
    const auto& slots = record["slots"];
    if (slots.isArray()) {
        dst.slots.clear();
        for (const auto& item : slots)
            if (item.isString()) dst.slots.push_back(referenceParse(item.asString()));
    }
    const auto& id = record["sceneIdentity"];
    if (id.isString()) dst.id = referenceParse(id.asString());
    else if (id.isNumeric()) dst.id = id.asUInt64();
}
unsigned cases;
void compare(Json::Value& row) {
    const auto original = row;
    Fields a, b;
    const auto errA = checked([&]{reference(row,a);});
    const auto errB = checked([&]{restore(row,b);});
    assert(a == b && errA == errB && row == original);
    ++cases;
}
int main() {
    // Ordinary, missing, sparse, explicit nulls, invalid numeric conversion and binary strings.
    std::vector<Json::Value> values = {Json::Value(), Json::Value(Json::objectValue), Json::Value(Json::arrayValue),
        false, true, -1, 0, 3.5, -1e38, 2e38, Json::Value(Json::UInt64(UINT64_MAX)), "", "guid:",
        "guid:0000000000000000", "guid:00000000000000aB", "guid:FFFFFFFFFFFFFFFF",
        "GUID:0123456789abCDeF", "guid:+0123456789abcde", "guid:000000000000000g",
        "guid:00000000000000001", "guid:123", std::string(1000, 'f'),
        Json::Value(Json::StaticString("guid:8000000000000001"))};
    const std::string canonical = "guid:fedcba9876543210";
    for (size_t i = 0; i != canonical.size(); ++i) {
        for (unsigned c : {0u, 1u, 47u, 58u, 70u, 127u, 255u}) {
            auto bytes = canonical;
            bytes[i] = static_cast<char>(c);
            values.emplace_back(bytes);
        }
    }
    Json::Value mixed(Json::arrayValue);
    mixed[3] = "guid:0123456789abcdef";
    for (const auto& v : values) mixed.append(v);
    values.push_back(mixed);
    Json::Value empty;
    compare(empty);
    for (const auto& id : values) {
        Json::Value row;
        row["sceneIdentity"] = id;
        compare(row);
        row["slots"] = mixed;
        compare(row);
        row = Json::objectValue;
        row["slots"] = id;
        compare(row);
    }

    // Renderable material components with distinct identities and eight submesh slots per entity.
    // Inputs and destination capacity are prepared before the measured block.
    constexpr size_t count = 2048, width = 8;
    std::vector<Json::Value> rows(count);
    std::vector<Fields> old(count), now(count);
    for (size_t n = 0; n < count; ++n) {
        rows[n]["sceneIdentity"] = FormatAssetHandle((n + 1) * 1987241234ull);
        for (size_t k = 0; k < width; ++k)
            rows[n]["slots"].append(FormatAssetHandle(n * width + k));
        old[n].slots.reserve(width);
        now[n].slots.reserve(width);
    }
    auto measure = [&](auto read, auto& fields) {
        allocations = bytes = 0;
        measured = true;
        for (size_t n = 0; n != count; ++n) read(rows[n], fields[n]);
        measured = false;
        return std::pair{allocations,bytes};
    };
    auto [oldCalls,oldBytes] = measure(reference,old);
    auto [newCalls,newBytes] = measure(restore,now);
    assert(old == now);
    std::cout << cases << " edge cases; " << count*(width+1) << " material GUIDs; new calls "
              << oldCalls << " -> " << newCalls << "; requested bytes " << oldBytes << " -> "
              << newBytes << std::endl;
    // The old path may be allocation-free on standard libraries with 21-byte small strings.
    assert(newCalls == 0);
}
"""

if __name__ == "__main__":
    run_archive_test(test)
