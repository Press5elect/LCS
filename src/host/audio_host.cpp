// PS5_GTALCS - the PC test build's audio output: a thread that pulls at real-time pace and, when
// LCS_WAV is set, records what it pulled to a WAV file so the mix can be checked by ear.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "core/audio.h"

#include "core/log.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

namespace lcs::audio {

namespace {
std::atomic<bool> g_run{false};
std::thread g_thread;

// Writes the WAV header for `samples` 16-bit samples, then returns to the end of the file.
void write_header(std::FILE* wav, size_t samples) {
    auto le32 = [&](unsigned v) { std::fwrite(&v, 4, 1, wav); };
    auto le16 = [&](unsigned short v) { std::fwrite(&v, 2, 1, wav); };
    std::fseek(wav, 0, SEEK_SET);
    std::fwrite("RIFF", 1, 4, wav); le32(unsigned(36 + samples * 2)); std::fwrite("WAVEfmt ", 1, 8, wav);
    le32(16); le16(1); le16(kChannels); le32(kRate); le32(kRate * kChannels * 2); le16(kChannels * 2); le16(16);
    std::fwrite("data", 1, 4, wav); le32(unsigned(samples * 2));
    std::fseek(wav, 0, SEEK_END);
    std::fflush(wav);
}
}  // namespace

bool start(Fill fill) {
    if (g_run) return true;
    g_run = true;
    g_thread = std::thread([fill] {
        constexpr size_t kFrames = 1024;  // 21.3 ms at 48 kHz
        std::vector<float> buf(kFrames * kChannels);
        std::FILE* wav = nullptr;
        if (const char* path = std::getenv("LCS_WAV")) {
            wav = std::fopen(path, "wb");
            if (wav) std::fseek(wav, 44, SEEK_SET);
        }
        size_t samples = 0;
        auto next = std::chrono::steady_clock::now();
        while (g_run) {
            fill(buf.data(), kFrames);
            if (wav) {
                std::vector<short> pcm(buf.size());
                for (size_t i = 0; i < buf.size(); ++i) {
                    float v = buf[i] < -1.f ? -1.f : buf[i] > 1.f ? 1.f : buf[i];
                    pcm[i] = short(v * 32767.f);
                }
                std::fwrite(pcm.data(), 2, pcm.size(), wav);
                samples += pcm.size();
                // The title may end without stopping audio: keep the header current (about once a second).
                if (samples % (kFrames * kChannels * 47) == 0) write_header(wav, samples);
            }
            next += std::chrono::microseconds(kFrames * 1000000 / kRate);
            std::this_thread::sleep_until(next);
        }
        if (wav) {
            write_header(wav, samples);
            std::fclose(wav);
        }
    });
    LOGI("audio: output started (%d Hz, stereo)", kRate);
    return true;
}

void stop() {
    g_run = false;
    if (g_thread.joinable()) g_thread.join();
}

}  // namespace lcs::audio
