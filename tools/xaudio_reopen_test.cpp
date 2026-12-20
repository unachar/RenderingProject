// Compile with -Itools/test_support/xaudio -Isource/audio and run in a temp directory.
#include "xaudiomusicplayer.h"
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <random>
#include <string_view>

namespace {
constexpr size_t pcmBytes = 262144, fmtBytes = 257; // distinct sizes, odd extended fmt payload
bool measured = false;
size_t pcmAllocs, fmtAllocs, peak, live;
void* owned[4]{};
}
void* operator new(size_t n) {
    void* p = std::malloc(n ? n : 1);
    if (!p) throw std::bad_alloc();
    if (measured && n == fmtBytes) ++fmtAllocs;
    if (measured && n == pcmBytes) {
        ++pcmAllocs;
        auto it = std::find(std::begin(owned), std::end(owned), nullptr);
        assert(it != std::end(owned)); *it = p; peak = std::max(peak, ++live);
    }
    return p;
}
void operator delete(void* p) noexcept {
    if (p && live) {
        auto it = std::find(std::begin(owned), std::end(owned), p);
        if (it != std::end(owned)) { *it = nullptr; --live; }
    }
    std::free(p);
}
void operator delete(void* p, size_t) noexcept { ::operator delete(p); }

namespace {
using Bytes = std::vector<uint8_t>;
using Player = LiveMusic::XAudioMusicPlayer;
void put(Bytes& b, uint32_t v, size_t count) {
    for (size_t i=0; i<count; ++i) { b.push_back(static_cast<uint8_t>(v)); v >>= 8; }
}
Bytes fmt(unsigned channels, unsigned bits, size_t n = fmtBytes) {
    Bytes f;
    put(f, bits == 32 ? 3 : 1, 2); put(f, channels, 2);
    const auto align = channels * (bits / 8);
    put(f, 16384, 4); put(f, align * 16384, 4); put(f, align, 2); put(f, bits, 2);
    f.resize(n, 219); return f;
}
Bytes data(size_t n, unsigned seed) {
    Bytes out(n);
    for (auto& b : out) { seed = seed * 1664525u + 1013904223u; b = static_cast<uint8_t>(seed >> 24); }
    return out;
}
void chunk(Bytes& out, const char* id, const Bytes& body) {
    out.insert(out.end(), id, id+4); put(out, static_cast<uint32_t>(body.size()), 4);
    out.insert(out.end(), body.begin(), body.end()); if (body.size()%2) out.push_back(0x5a);
}
void save(const Bytes& chunks, size_t truncate = 0) {
    Bytes file{'R','I','F','F'};
    put(file, static_cast<uint32_t>(chunks.size()+4), 4);
    file.insert(file.end(), {'W','A','V','E'}); file.insert(file.end(), chunks.begin(), chunks.end());
    std::ofstream("sound.wav", std::ios::binary).write(reinterpret_cast<const char*>(file.data()), file.size()-truncate);
}
void events(std::string_view expected) {
    assert(std::string_view(recorder::log.data(), recorder::events) == expected);
    recorder::events = 0;
}
void queued(const Bytes& expected, size_t skip=0) {
    auto b = recorder::buffer;
    assert(b.AudioBytes == expected.size()-skip && b.Flags == XAUDIO2_END_OF_STREAM);
    assert(!std::memcmp(b.pAudioData, expected.data()+skip, b.AudioBytes));
}
bool open(Player& p) {
    measured = true;
    const bool ok = p.OpenWav("sound.wav");
    measured = false; return ok;
}
// Golden transcript for direct legacy/current differential runs. Include all
// submitted PCM bytes, not a hash. Fixed seed and temporary files only.
void transcript() {
    std::mt19937 rng(34571);
    Player p;
    std::ofstream log("reopen.trace", std::ios::binary);
    auto write = [&](const auto& x) {
        log.write(reinterpret_cast<const char*>(&x), sizeof(x));
    };
    auto response = [&](bool result) {
        write(result); write(p.Loaded()); write(p.IsPlaying()); write(p.DurationSeconds()); write(p.TimeSeconds());
        write(recorder::events); log.write(recorder::log.data(), recorder::events); recorder::events = 0;
        const auto& b = recorder::buffer;
        write(b.AudioBytes);
        if (b.AudioBytes) {
            write(b.Flags); write(recorder::format.nChannels); write(recorder::format.wBitsPerSample);
            log.write(reinterpret_cast<const char*>(b.pAudioData), b.AudioBytes);
        }
    };
    for (unsigned i = 0; i < 2048; ++i) {
        Bytes c;
        const auto sample = data((rng()%256+1)*4, rng());
        auto f = fmt(rng()%2+1, rng()%2 ? 16 : 32, 16+rng()%120);
        if (rng()%7==0) f[rng()%16] ^= 0xff;
        if (rng()%2) chunk(c, "data", sample);
        if (rng()%8) chunk(c, "fmt ", f);
        if (rng()%5==0) chunk(c, "JUNK", data(rng()%20,rng()));
        if (rng()%2) chunk(c, "data", data(rng()%512,rng()));
        if (rng()%7==0) chunk(c, "fmt ", fmt(1,16));
        size_t cut = rng()%4==0 ? rng()%(c.size()+12) : 0;
        save(c, cut); response(open(p));
        if (p.Loaded()) {
            response(p.Play()); recorder::state.SamplesPlayed=rng()%200;
            response(p.Seek((rng()%200)/16384.0));
        }
    }
}
}
int main(int argc, char**) {
    if (argc>1) { transcript(); return 0; }
    Player player;
    player.SetVolume(.375f);
    const Bytes f16 = fmt(2,16), f32 = fmt(1,32);
    size_t steadyPcm = 0, steadyFmt = 0, firstPeak = 0;
    for (unsigned i=0; i<65; ++i) {
        const bool f = i%2;
        const Bytes sample = data(pcmBytes, i+123); // same filename AND size, different contents
        Bytes c;
        if (f) { chunk(c, "data", sample); chunk(c, "JUNK", {8,9,10}); chunk(c, "fmt ", f32); }
        else { chunk(c, "fmt ", f16); chunk(c, "data", sample); }
        save(c);
        const auto pa=pcmAllocs, fa=fmtAllocs;
        assert(open(player)); events(i ? "sdcvq" : "cvq"); queued(sample);
        if (i) { steadyPcm += pcmAllocs-pa; steadyFmt += fmtAllocs-fa; }
        assert(recorder::format.cbSize==0 && recorder::format.wFormatTag==(f?3:1));
        assert(recorder::format.nChannels==(f?1:2) && recorder::format.wBitsPerSample==(f?32:16));
        assert(recorder::gain == .375f && player.DurationSeconds()==4.0);
        assert(player.Play() && player.IsPlaying()); events("p");
        recorder::state.SamplesPlayed=16384; assert(player.TimeSeconds()==1.);
        assert(player.Seek(2.0)); events("ssdcvqp"); queued(sample, pcmBytes/2);
    }
    firstPeak=peak;
    // Truncation within a reused PCM span cannot publish stale or partial samples.
    Bytes incomplete;
    chunk(incomplete, "fmt ", f16);
    chunk(incomplete, "data", data(pcmBytes,42));
    save(incomplete, 11); assert(!open(player)); events("sd"); assert(!player.Loaded());
    // A different-size successful open retires the old allocation, including on a later shrink.
    save(incomplete); assert(open(player)); events("cvq"); queued(data(pcmBytes,42));
    Bytes longer; chunk(longer, "fmt ", fmt(2,16,4096));
    chunk(longer, "data", data(pcmBytes*2,100));
    save(longer); assert(open(player)); events("sdcvq"); queued(data(pcmBytes*2,100)); assert(!live);
    const auto small=data(32,2);
    Bytes c; chunk(c, "fmt ", f32); chunk(c, "data", data(64,123)); chunk(c, "data", small);
    save(c); assert(open(player)); events("sdcvq"); queued(small);
    assert(!live && player.DurationSeconds()==8./16384.);
    assert(player.Seek(100.0)); events("ssdcv"); assert(!player.Play() && player.TimeSeconds()==player.DurationSeconds());
    // Final format/data chunks win. Existing parser tolerates a missing final pad byte.
    size_t truncations = 0;
    c.clear(); chunk(c, "data", small); chunk(c, "fmt ", f32); chunk(c, "fmt ", f16);
    save(c); assert(open(player)); events("sdcvq"); queued(small);
    for (size_t n=1; n<=f16.size()+8; ++n) {
        save(c, n);
        if (n==1) { assert(open(player)); events("sdcvq"); queued(small); continue; }
        assert(!open(player)); events(n==2 ? "sd" : "");
        assert(!player.Loaded() && player.DurationSeconds()==0.0 && player.TimeSeconds()==0.0);
        ++truncations;
    }
    for (auto format : {fmt(0,16), fmt(1,8), fmt(1,32,15), fmt(1,32,4097)}) {
        c.clear(); chunk(c, "fmt ", format); chunk(c, "data", small); save(c);
        assert(!open(player) && !player.Loaded()); events("");
    }
    for (const auto& bytes : {Bytes{}, Bytes(3)}) {
        c.clear(); chunk(c, "fmt ", f32); chunk(c, "data", bytes); save(c); assert(!open(player)); events("");
    }
    c.clear(); chunk(c, "fmt ", f32); chunk(c, "data", small); save(c);
    recorder::failCreate=true; assert(!open(player) && !player.Loaded()); events("c");
    recorder::failCreate=false; recorder::failSubmit=true; assert(!open(player) && player.Loaded()); events("cvq");
    recorder::failSubmit=false; assert(open(player)); events("sdcvq"); queued(small);
    player.Shutdown(); events("sd"); assert(!player.Loaded() && player.DurationSeconds()==0.0);
    assert(open(player)); events("cvq"); queued(small);
    std::printf("64 unchanged-size reloads: PCM allocations=%zu (bytes=%zu), fmt allocations=%zu; "
                "peak simultaneous %zu-byte PCM buffers=%zu. %zu truncations, queue bytes, seeks, failures and ordering checked.\n",
                steadyPcm, steadyPcm*pcmBytes, steadyFmt, pcmBytes, firstPeak, truncations);
    std::fflush(stdout);
    assert(steadyPcm==0 && steadyFmt==0 && firstPeak==1);
}
