// PS5_GTALCS - the iOS build's OpenAL calls (arm64 Apple ABI: floats in s0-s7), carried out by
// OpenAL Soft on a loopback device that the platform's audio output pulls from, as in the Android
// build (src/hle/openal.cpp).
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "core/audio.h"
#include "ios/hle64.h"

#include <AL/al.h>
#include <AL/alc.h>
#include <AL/alext.h>

namespace lcs::ios::hle {

namespace {
ALCdevice* g_dev = nullptr;
ALCcontext* g_ctx = nullptr;
LPALCRENDERSAMPLESSOFT p_render = nullptr;
constexpr u64 kDevice = 0xA1D00001, kContext = 0xA1D00002;
template <class T> T* P(Cpu64& c, int i) { return static_cast<T*>(mem::g2h(to_g(c.x(i)))); }
u32 U(Cpu64& c, int i) { return u32(c.x(i)); }
}  // namespace

HLE(_alcOpenDevice) {
    if (!g_dev) {
        auto open = reinterpret_cast<LPALCLOOPBACKOPENDEVICESOFT>(alcGetProcAddress(nullptr, "alcLoopbackOpenDeviceSOFT"));
        p_render = reinterpret_cast<LPALCRENDERSAMPLESSOFT>(alcGetProcAddress(nullptr, "alcRenderSamplesSOFT"));
        if (!open || !p_render) {
            LOGE("audio: OpenAL Soft has no loopback device");
            return c.ret(0);
        }
        g_dev = open(nullptr);
    }
    LOGI("audio: alcOpenDevice -> loopback");
    c.ret(g_dev ? kDevice : 0);
}
HLE(_alcCreateContext) {
    if (!g_dev) return c.ret(0);
    if (!g_ctx) {
        const ALCint attrs[] = {ALC_FORMAT_CHANNELS_SOFT, ALC_STEREO_SOFT, ALC_FORMAT_TYPE_SOFT, ALC_FLOAT_SOFT,
                                ALC_FREQUENCY, audio::kRate, 0};
        g_ctx = alcCreateContext(g_dev, attrs);
        if (!g_ctx) {
            LOGE("audio: alcCreateContext failed");
            return c.ret(0);
        }
        audio::start([](float* out, size_t frames) { p_render(g_dev, out, ALCsizei(frames)); });
    }
    c.ret(kContext);
}
HLE(_alcMakeContextCurrent) { c.ret(alcMakeContextCurrent(c.x(0) ? g_ctx : nullptr)); }
HLE(_alcGetCurrentContext) { c.ret(alcGetCurrentContext() ? kContext : 0); }
HLE(_alcProcessContext) { if (g_ctx) alcProcessContext(g_ctx); }
HLE(_alcSuspendContext) { if (g_ctx) alcSuspendContext(g_ctx); }

HLE(_alGetError) { c.ret(u32(alGetError())); }
HLE(_alDistanceModel) { alDistanceModel(ALenum(U(c, 0))); }
HLE(_alGenBuffers) { alGenBuffers(ALsizei(U(c, 0)), P<ALuint>(c, 1)); }
HLE(_alDeleteBuffers) { alDeleteBuffers(ALsizei(U(c, 0)), P<const ALuint>(c, 1)); }
HLE(_alBufferData) { alBufferData(U(c, 0), ALenum(U(c, 1)), mem::g2h(to_g(c.x(2))), ALsizei(U(c, 3)), ALsizei(U(c, 4))); }
HLE(_alGenSources) { alGenSources(ALsizei(U(c, 0)), P<ALuint>(c, 1)); }
HLE(_alGetSourcei) { alGetSourcei(U(c, 0), ALenum(U(c, 1)), P<ALint>(c, 2)); }
HLE(_alSourcei) { alSourcei(U(c, 0), ALenum(U(c, 1)), ALint(U(c, 2))); }
HLE(_alSourcef) { alSourcef(U(c, 0), ALenum(U(c, 1)), c.s(0)); }
HLE(_alSource3f) { alSource3f(U(c, 0), ALenum(U(c, 1)), c.s(0), c.s(1), c.s(2)); }
HLE(_alSourcePlay) { alSourcePlay(U(c, 0)); }
HLE(_alSourcePause) { alSourcePause(U(c, 0)); }
HLE(_alSourceStop) { alSourceStop(U(c, 0)); }
HLE(_alSourceQueueBuffers) { alSourceQueueBuffers(U(c, 0), ALsizei(U(c, 1)), P<const ALuint>(c, 2)); }
HLE(_alSourceUnqueueBuffers) { alSourceUnqueueBuffers(U(c, 0), ALsizei(U(c, 1)), P<ALuint>(c, 2)); }
HLE(_alListenerf) { alListenerf(ALenum(U(c, 0)), c.s(0)); }
HLE(_alListener3f) { alListener3f(ALenum(U(c, 0)), c.s(0), c.s(1), c.s(2)); }
HLE(_alListenerfv) { alListenerfv(ALenum(U(c, 0)), P<const ALfloat>(c, 1)); }

}  // namespace lcs::ios::hle
