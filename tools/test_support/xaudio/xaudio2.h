// CPU-only XAudio2 recorder for the WAV reopen regression. No device or codecs.
#pragma once
#include <array>
#include <cassert>
#include <cstdint>
#include <cstring>
using UINT32 = uint32_t;
#define FAILED(hr) ((hr) < 0)
#define SUCCEEDED(hr) ((hr) >= 0)
inline constexpr unsigned XAUDIO2_DEFAULT_PROCESSOR = 1, WAVE_FORMAT_PCM = 1, WAVE_FORMAT_IEEE_FLOAT = 3,
                          XAUDIO2_MAX_BUFFER_BYTES = 0x80000000u, XAUDIO2_END_OF_STREAM = 64;
struct WAVEFORMATEX {
    uint16_t wFormatTag, nChannels;
    uint32_t nSamplesPerSec, nAvgBytesPerSec;
    uint16_t nBlockAlign, wBitsPerSample, cbSize;
};
struct XAUDIO2_VOICE_STATE { unsigned BuffersQueued; uint64_t SamplesPlayed; };
struct XAUDIO2_BUFFER { UINT32 Flags, AudioBytes; const uint8_t* pAudioData; };
namespace recorder {
inline std::array<char, 32> log{};
inline size_t events;
inline void event(char e) { assert(events < log.size()); log[events++] = e; }
inline std::array<uint8_t, (1u << 20)> snapshot{};
inline XAUDIO2_BUFFER buffer{};
inline WAVEFORMATEX format{};
inline XAUDIO2_VOICE_STATE state{};
inline float gain;
inline bool failCreate, failSubmit;
}
struct IXAudio2SourceVoice {
    int Stop() { recorder::event('s'); return 0; }
    void DestroyVoice() {
        recorder::event('d');
        const auto& b = recorder::buffer;
        // The owning buffer must not be mutated/freed before destruction returns.
        if (b.AudioBytes) assert(!std::memcmp(b.pAudioData, recorder::snapshot.data(), b.AudioBytes));
        recorder::buffer = {}; recorder::state = {};
    }
    int Start() { recorder::event('p'); return 0; }
    void GetState(XAUDIO2_VOICE_STATE* s) { *s = recorder::state; }
    int SetVolume(float v) { recorder::event('v'); recorder::gain = v; return 0; }
    int SubmitSourceBuffer(const XAUDIO2_BUFFER* b) {
        recorder::event('q');
        if (recorder::failSubmit) return -1;
        assert(b->AudioBytes <= recorder::snapshot.size());
        recorder::buffer = *b;
        std::memcpy(recorder::snapshot.data(), b->pAudioData, b->AudioBytes);
        recorder::state = {1, 0};
        return 0;
    }
};
struct IXAudio2MasteringVoice { void DestroyVoice() {} };
struct IXAudio2 {
    int CreateMasteringVoice(IXAudio2MasteringVoice** out) { static IXAudio2MasteringVoice m; *out = &m; return 0; }
    int CreateSourceVoice(IXAudio2SourceVoice** out, const WAVEFORMATEX* f) {
        recorder::event('c');
        if (recorder::failCreate) return -1;
        static IXAudio2SourceVoice v; *out = &v; recorder::format = *f; return 0;
    }
    void Release() {}
};
inline int XAudio2Create(IXAudio2** out, unsigned, unsigned) { static IXAudio2 engine; *out = &engine; return 0; }
