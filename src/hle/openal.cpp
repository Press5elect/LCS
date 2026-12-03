// PS5_GTALCS - the game's OpenAL calls, carried out by OpenAL Soft on a loopback device that the
// platform's audio output pulls from. The game's own libopenal.so (an Android AudioTrack port) is
// not loaded.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "hle/hle.h"

#include "core/audio.h"

#include <AL/al.h>
#include <AL/alc.h>
#include <AL/alext.h>

namespace lcs::hle {

namespace {
ALCdevice* g_dev = nullptr;
ALCcontext* g_ctx = nullptr;
LPALCLOOPBACKOPENDEVICESOFT p_loopback_open = nullptr;
LPALCRENDERSAMPLESSOFT p_render = nullptr;
constexpr u32 kDevice = 0xA1D00001, kContext = 0xA1D00002;
}  // namespace

HLE(alcOpenDevice) {
    if (!g_dev) {
        p_loopback_open = reinterpret_cast<LPALCLOOPBACKOPENDEVICESOFT>(alcGetProcAddress(nullptr, "alcLoopbackOpenDeviceSOFT"));
        p_render = reinterpret_cast<LPALCRENDERSAMPLESSOFT>(alcGetProcAddress(nullptr, "alcRenderSamplesSOFT"));
        if (!p_loopback_open || !p_render) {
            LOGE("audio: OpenAL Soft has no loopback device");
            return c.ret(0);
        }
        g_dev = p_loopback_open(nullptr);
    }
    LOGI("audio: alcOpenDevice(%s) -> loopback", S(c, 0) ? S(c, 0) : "default");
    c.ret(g_dev ? kDevice : 0);
}
HLE(alcCreateContext) {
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
HLE(alcMakeContextCurrent) { c.ret(alcMakeContextCurrent(A(c, 0) ? g_ctx : nullptr)); }
HLE(alcProcessContext) { if (g_ctx) alcProcessContext(g_ctx); }
HLE(alcSuspendContext) { if (g_ctx) alcSuspendContext(g_ctx); }

HLE(alGetError) { c.ret(u32(alGetError())); }
HLE(alDistanceModel) { alDistanceModel(ALenum(A(c, 0))); }
HLE(alGenBuffers) { alGenBuffers(ALsizei(A(c, 0)), P<ALuint>(c, 1)); }
HLE(alDeleteBuffers) { alDeleteBuffers(ALsizei(A(c, 0)), P<const ALuint>(c, 1)); }
HLE(alBufferData) { alBufferData(A(c, 0), ALenum(A(c, 1)), mem::g2h(A(c, 2)), ALsizei(A(c, 3)), ALsizei(A(c, 4))); }
HLE(alGenSources) { alGenSources(ALsizei(A(c, 0)), P<ALuint>(c, 1)); }
HLE(alGetSourcei) { alGetSourcei(A(c, 0), ALenum(A(c, 1)), P<ALint>(c, 2)); }
HLE(alSourcei) { alSourcei(A(c, 0), ALenum(A(c, 1)), ALint(A(c, 2))); }
HLE(alSourcef) { alSourcef(A(c, 0), ALenum(A(c, 1)), F(c, 2)); }
HLE(alSource3f) { alSource3f(A(c, 0), ALenum(A(c, 1)), F(c, 2), F(c, 3), F(c, 4)); }
HLE(alSourcePlay) { alSourcePlay(A(c, 0)); }
HLE(alSourcePause) { alSourcePause(A(c, 0)); }
HLE(alSourceStop) { alSourceStop(A(c, 0)); }
HLE(alSourceQueueBuffers) { alSourceQueueBuffers(A(c, 0), ALsizei(A(c, 1)), P<const ALuint>(c, 2)); }
HLE(alSourceUnqueueBuffers) { alSourceUnqueueBuffers(A(c, 0), ALsizei(A(c, 1)), P<ALuint>(c, 2)); }
HLE(alListenerf) { alListenerf(ALenum(A(c, 0)), F(c, 1)); }
HLE(alListener3f) { alListener3f(ALenum(A(c, 0)), F(c, 1), F(c, 2), F(c, 3)); }
HLE(alListenerfv) { alListenerfv(ALenum(A(c, 0)), P<const ALfloat>(c, 1)); }

}  // namespace lcs::hle
