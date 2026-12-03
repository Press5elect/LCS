// PS5_GTALCS - sound on the console: the game's OpenAL mix (float stereo, 48 kHz), pulled by the
// platform layer's output thread 256 frames at a time and played as 16-bit stereo.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "core/audio.h"

#include "core/log.h"
#include "platform.h"

#include <vector>

namespace lcs::audio {

namespace {
Fill g_fill;
std::vector<float> g_mix;

void fill_s16(int16_t* out, int frames, void*) {
    g_mix.resize(size_t(frames) * kChannels);
    g_fill(g_mix.data(), size_t(frames));
    for (size_t i = 0; i < g_mix.size(); ++i) {
        float v = g_mix[i];
        v = v < -1.f ? -1.f : v > 1.f ? 1.f : v;
        out[i] = int16_t(v * 32767.f);
    }
}
}  // namespace

bool start(Fill fill) {
    g_fill = std::move(fill);
    if (!audio_start(fill_s16, nullptr)) {
        LOGW("audio: the console's output did not open; the game runs silent");
        return false;
    }
    LOGI("audio: output started (%d Hz, stereo, 16-bit)", kRate);
    return true;
}

void stop() { audio_stop(); }

}  // namespace lcs::audio
