#pragma once
// Windows-only XAudio2 WAV playback foundation for the live music editor.
// PCM16 and IEEE 32-bit float WAV; no compressed codecs or streaming yet.
#include <xaudio2.h>
#include <algorithm>
#include <cmath>
#include <utility>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <filesystem>
#include <limits>
#include <string>
#include <vector>
#pragma comment(lib, "xaudio2.lib")

namespace LiveMusic
{
    class XAudioMusicPlayer
    {
      public:
        XAudioMusicPlayer() = default;

        ~XAudioMusicPlayer()
        {
            Shutdown();
        }

        XAudioMusicPlayer(const XAudioMusicPlayer&) = delete;
        XAudioMusicPlayer& operator=(const XAudioMusicPlayer&) = delete;

        bool Initialize()
        {
            if (m_Engine)
            {
                return true;
            }
            if (FAILED(XAudio2Create(&m_Engine, 0, XAUDIO2_DEFAULT_PROCESSOR)))
            {
                return false;
            }
            if (FAILED(m_Engine->CreateMasteringVoice(&m_Master)))
            {
                Shutdown();
                return false;
            }
            return true;
        }

        void Shutdown()
        {
            CloseAndTakePcm();
            if (m_Master)
            {
                m_Master->DestroyVoice();
                m_Master = nullptr;
            }
            if (m_Engine)
            {
                m_Engine->Release();
                m_Engine = nullptr;
            }
        }

        bool OpenWav(const std::string& path)
        {
            // Destroy the old voice before its source memory can be reused.
            auto pcm = CloseAndTakePcm();
            if (!Initialize())
            {
                return false;
            }
            std::ifstream input(std::filesystem::u8path(path), std::ios::binary);
            if (!input)
            {
                return false;
            }
            char riff[4]{}, wave[4]{};
            uint32_t fileBytes = 0;
            if (!Read(input, riff, 4) || std::memcmp(riff, "RIFF", 4) != 0 || !Read(input, &fileBytes, 4) ||
                !Read(input, wave, 4) || std::memcmp(wave, "WAVE", 4) != 0)
            {
                return false;
            }

            uint64_t riffRemaining = fileBytes >= 4 ? static_cast<uint64_t>(fileBytes - 4) : 0;
            bool gotFmt = false, gotData = false;
            WAVEFORMATEX format{};
            while (riffRemaining >= 8 && input)
            {
                char id[4]{};
                uint32_t length = 0;
                if (!Read(input, id, 4) || !Read(input, &length, 4))
                {
                    return false;
                }
                riffRemaining -= 8;
                const uint64_t padded = static_cast<uint64_t>(length) + (length & 1u);
                if (padded > riffRemaining || length > 512u * 1024u * 1024u)
                {
                    return false;
                }
                if (std::memcmp(id, "fmt ", 4) == 0)
                {
                    if (length < 16 || length > 4096)
                    {
                        return false;
                    }
                    if (!Read(input, &format, 16))
                    {
                        return false;
                    }
                    // PCM16 / float32 consume only the fixed prefix. Still require
                    // every declared extension byte (seeking past EOF can succeed).
                    if (length > 16)
                    {
                        input.ignore(length - 16);
                        if (input.gcount() != static_cast<std::streamsize>(length - 16))
                        {
                            return false;
                        }
                    }
                    format.cbSize = 0;
                    gotFmt = true;
                }
                else if (std::memcmp(id, "data", 4) == 0)
                {
                    if (!gotData && pcm.capacity() != length)
                    {
                        // Don't retain a previous long track for a small effect, or
                        // hold two full tracks while allocating a larger one.
                        std::vector<uint8_t>().swap(pcm);
                    }
                    pcm.resize(length);
                    if (!Read(input, pcm.data(), length))
                    {
                        return false;
                    }
                    gotData = true;
                }
                else
                {
                    input.seekg(length, std::ios::cur);
                    if (!input)
                    {
                        return false;
                    }
                }
                if (length & 1u)
                {
                    input.ignore(1);
                    if (!input)
                    {
                        return false;
                    }
                }
                riffRemaining -= padded;
            }
            if (!gotFmt || !gotData || pcm.empty())
            {
                return false;
            }
            if (!((format.wFormatTag == WAVE_FORMAT_PCM && format.wBitsPerSample == 16) ||
                  (format.wFormatTag == WAVE_FORMAT_IEEE_FLOAT && format.wBitsPerSample == 32)))
            {
                return false;
            }
            const uint32_t align = static_cast<uint32_t>(format.nChannels) * format.wBitsPerSample / 8;
            if (!format.nChannels || !format.nSamplesPerSec || format.nBlockAlign != align ||
                format.nAvgBytesPerSec != align * format.nSamplesPerSec || !align || pcm.size() % align ||
                pcm.size() > XAUDIO2_MAX_BUFFER_BYTES)
            {
                return false;
            }
            m_Format = format;
            m_Pcm = std::move(pcm);
            m_TotalFrames = m_Pcm.size() / m_Format.nBlockAlign;
            m_OffsetFrames = 0;
            return QueueFrom(0);
        }

        bool Play()
        {
            if (!m_Voice)
            {
                return false;
            }
            XAUDIO2_VOICE_STATE state{};
            m_Voice->GetState(&state);
            if (!state.BuffersQueued)
            {
                return false;
            }
            if (FAILED(m_Voice->Start()))
            {
                return false;
            }
            m_Playing = true;
            return true;
        }

        void Pause()
        {
            if (m_Voice)
            {
                m_Voice->Stop();
            }
            m_Playing = false;
        }

        void Stop()
        {
            Pause();
            Seek(0.0);
        }

        bool Seek(double seconds)
        {
            if (!m_Voice || !std::isfinite(seconds))
            {
                return false;
            }
            const bool resume = m_Playing;
            Pause();
            const double clamped = std::clamp(seconds, 0.0, DurationSeconds());
            const auto frame = static_cast<uint64_t>(clamped * m_Format.nSamplesPerSec);
            if (!QueueFrom(std::min(frame, m_TotalFrames)))
            {
                return false;
            }
            if (resume)
            {
                return Play();
            }
            return true;
        }

        double TimeSeconds() const
        {
            if (!m_Voice || !m_Format.nSamplesPerSec)
            {
                return 0.0;
            }
            XAUDIO2_VOICE_STATE state{};
            m_Voice->GetState(&state);
            // END_OF_STREAM resets SamplesPlayed. An empty queue therefore means EOF,
            // including while paused after completion and before the director loops.
            if (!state.BuffersQueued)
            {
                return DurationSeconds();
            }
            return static_cast<double>(std::min(m_TotalFrames, m_OffsetFrames + state.SamplesPlayed)) /
                   m_Format.nSamplesPerSec;
        }

        double DurationSeconds() const
        {
            return m_Format.nSamplesPerSec ? static_cast<double>(m_TotalFrames) / m_Format.nSamplesPerSec : 0.0;
        }

        bool IsPlaying() const
        {
            if (!m_Playing || !m_Voice)
            {
                return false;
            }
            XAUDIO2_VOICE_STATE state{};
            m_Voice->GetState(&state);
            return state.BuffersQueued != 0;
        }

        bool Loaded() const
        {
            return m_Voice != nullptr;
        }

        // 0 = 無音、1 = 原音。シークでボイスを作り直しても維持する。
        void SetVolume(float volume)
        {
            volume = std::isfinite(volume) ? std::clamp(volume, 0.0f, 4.0f) : 1.0f;
            if (volume == m_Volume)
            {
                return;
            }
            m_Volume = volume;
            if (m_Voice)
            {
                m_Voice->SetVolume(m_Volume);
            }
        }

        float Volume() const
        {
            return m_Volume;
        }

      private:
        static bool Read(std::ifstream& f, void* bytes, size_t size)
        {
            return size <= static_cast<size_t>((std::numeric_limits<std::streamsize>::max)()) &&
                   static_cast<bool>(f.read(static_cast<char*>(bytes), static_cast<std::streamsize>(size)));
        }

        bool QueueFrom(uint64_t frame)
        {
            if (!m_Engine)
            {
                return false;
            }
            // A fresh voice gives each seek a defined sample-zero origin. Flushing an
            // existing voice is asynchronous and cannot establish that origin safely.
            if (m_Voice)
            {
                m_Voice->Stop();
                m_Voice->DestroyVoice();
                m_Voice = nullptr;
            }
            if (FAILED(m_Engine->CreateSourceVoice(&m_Voice, &m_Format)))
            {
                return false;
            }
            m_Voice->SetVolume(m_Volume);
            m_OffsetFrames = std::min(frame, m_TotalFrames);
            if (m_OffsetFrames == m_TotalFrames)
            {
                return true;
            }
            const auto startByte = m_OffsetFrames * m_Format.nBlockAlign;
            XAUDIO2_BUFFER buffer{};
            buffer.AudioBytes = static_cast<UINT32>(m_Pcm.size() - startByte);
            buffer.pAudioData = m_Pcm.data() + startByte;
            buffer.Flags = XAUDIO2_END_OF_STREAM;
            return SUCCEEDED(m_Voice->SubmitSourceBuffer(&buffer));
        }

        std::vector<uint8_t> CloseAndTakePcm()
        {
            m_Playing = false;
            if (m_Voice)
            {
                m_Voice->Stop();
                m_Voice->DestroyVoice();
                m_Voice = nullptr;
            }
            m_Format = {};
            m_TotalFrames = m_OffsetFrames = 0;
            return std::move(m_Pcm);
        }

        IXAudio2* m_Engine = nullptr;
        IXAudio2MasteringVoice* m_Master = nullptr;
        IXAudio2SourceVoice* m_Voice = nullptr;
        WAVEFORMATEX m_Format{};
        std::vector<uint8_t> m_Pcm;
        uint64_t m_TotalFrames = 0, m_OffsetFrames = 0;
        float m_Volume = 1.0f;
        bool m_Playing = false;
    };
} // namespace LiveMusic

