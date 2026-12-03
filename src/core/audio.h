// PS5_GTALCS - what the platform provides for sound: a stereo 48 kHz output fed by a pull callback.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>

namespace lcs::audio {

constexpr int kRate = 48000;
constexpr int kChannels = 2;

// `fill` writes `frames` interleaved float stereo frames. The platform calls it from its own
// output thread at the hardware's pace.
using Fill = std::function<void(float* out, std::size_t frames)>;
bool start(Fill fill);
void stop();

}  // namespace lcs::audio
