/*
 * SPDX-License-Identifier: MIT
 *
 * sdl_audio.c — XL1200 Console Beeper Synthesizer (SDL3) & Virtual-Clock WAV Sidecar
 *
 * Synthesizes authentic Symbolics XL1200 console beeps driven by:
 *   - Merlin-II VIDEO_CTRL (0x4402C000) bit <3> (audio enable) & bit <4> (pitch: 880 / 1320 Hz)
 *   - SLB Ch.A 0x92 (%CONSOLE-SET-VOLUME, 6-bit volume 0..63)
 *
 * Decoupled from microui / ui_workbench / s7 / emu_script (depends only on
 * SDL3, ivory_emu.h, ivory_audio.h, and standard C11 libraries).
 */

#include "ivory_audio.h"

#include <SDL3/SDL.h>

#include <ctype.h>
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ========================================================================== *
 * Internal Constants & Types                                                 *
 * ========================================================================== */

#define AUDIO_PI               3.14159265358979323846
#define AUDIO_TWO_PI           6.28318530717958647692
#define AUDIO_SOFTCLIP_DRIVE   2.0f
#define AUDIO_SOFTCLIP_INVNORM 1.0373147207275482f /* 1.0 / tanh(2.0) */
#define AUDIO_RING_CAP         64U
#define AUDIO_RING_MASK        (AUDIO_RING_CAP - 1U)
#define AUDIO_CHUNK_SAMPLES    512U
#define AUDIO_WAV_HEADER_BYTES 44U
#define AUDIO_WAV_MAX_DELTA_US UINT64_C(600000000) /* 600 s sanity bound per single advance */

typedef struct AudioEvent {
    uint64_t guest_us;
    bool     enabled;
    bool     freq_hi;
    uint8_t  slb_vol;
} AudioEvent;

typedef struct AudioSynthState {
    double   phase;         /* Oscillator phase in [0.0, 1.0) */
    float    env_pos;       /* Linear ramp progress in [0.0, 1.0] (96 samples = 2 ms) */
    float    cur_gain;      /* Active target gain held across release fade */
    bool     hw_enabled;
    bool     hw_freq_hi;
    uint8_t  slb_vol;
    uint32_t test_beep_rem; /* Remaining host Test Beep samples */
} AudioSynthState;

struct Xl1200Audio {
    /* Configuration & SDL3 stream handle (main thread lifecycle) */
    bool             headless;
    bool             device_open;
    bool             sdl_subsys_owned;
    SDL_AudioStream *stream;
    char             driver_name[64];

    /* Optional 32-bit guest microsecond clock extension (main thread) */
    const uint32_t  *guest_clock_us_ptr;
    bool             clock_has_anchor;
    uint32_t         clock_last_u32;
    uint64_t         clock_accum_us;

    /* Lock-free atomic state shared with SDL3 audio callback thread */
    _Atomic bool     a_enabled;
    _Atomic bool     a_muted;
    _Atomic bool     a_silenced;
    _Atomic uint8_t  a_host_vol;
    _Atomic bool     a_hw_enabled;
    _Atomic bool     a_hw_freq_hi;
    _Atomic uint8_t  a_hw_slb_vol;
    _Atomic uint32_t a_test_beep_req;
    _Atomic uint64_t a_transition_count;

    /* Lock-free SPSC transition ring (main thread producer -> audio thread consumer) */
    AudioEvent       ring[AUDIO_RING_CAP];
    _Atomic uint32_t ring_head;
    _Atomic uint32_t ring_tail;

    /* Live playback synthesizer (owned by SDL audio stream lock / callback) */
    AudioSynthState  live_synth;

    /* Virtual-clock .wav sidecar writer (strictly main thread) */
    AudioSynthState  wav_synth;
    FILE            *wav_fp;
    bool             wav_active;
    uint64_t         wav_start_us;
    uint64_t         wav_last_us;
    uint64_t         wav_elapsed_us;
    uint64_t         wav_samples_written;
    char             wav_path[512];
};

/* ========================================================================== *
 * Pure-C Click-Free Beeper Synthesizer                                       *
 * ========================================================================== */

static uint8_t clamp_host_vol(uint8_t v) {
    return (v > 100U) ? 100U : v;
}

static uint8_t clamp_slb_vol(uint8_t v) {
    return (v > XL1200_AUDIO_SLB_VOL_MAX) ? XL1200_AUDIO_SLB_VOL_MAX : v;
}

/*
 * Authentic SLB 6-bit inverted attenuation (genera-original/sys.sct/sys/console.lisp:145-151):
 *   cvt-from-funny-volume(v) = min(1, max(0, (63 - v) / 62))
 *   - 0 or 1 -> 1.0f (loudest; FEP 3.30 sends SLB 0x92 0x00 at boot)
 *   - 63     -> 0.0f (mute)
 */
static float slb_vol_to_gain(uint8_t slb_vol) {
    uint8_t v = clamp_slb_vol(slb_vol);
    float g = (float)(XL1200_AUDIO_SLB_VOL_MAX - v) / 62.0f;
    if (g > 1.0f) {
        return 1.0f;
    }
    if (g < 0.0f) {
        return 0.0f;
    }
    return g;
}

static void audio_synth_init(AudioSynthState *s, uint8_t slb_vol) {
    memset(s, 0, sizeof(*s));
    s->slb_vol = clamp_slb_vol(slb_vol);
}

static void audio_synth_render_block(AudioSynthState *s, int16_t *out, size_t count,
                                     uint8_t host_vol, bool muted, bool silenced,
                                     bool allow_test_beep) {
    const float ramp_step = 1.0f / (float)XL1200_AUDIO_RAMP_SAMPLES;
    const float host_scale = (float)clamp_host_vol(host_vol) / 100.0f;

    for (size_t i = 0U; i < count; i++) {
        bool test_active = allow_test_beep && (s->test_beep_rem > 0U) && !muted;
        bool guest_active = s->hw_enabled && !silenced && !muted;
        bool gate = guest_active || test_active;

        if (allow_test_beep && s->test_beep_rem > 0U) {
            s->test_beep_rem--;
        }

        if (gate) {
            float target_gain;
            if (guest_active) {
                float slb_scale = slb_vol_to_gain(s->slb_vol);
                target_gain = host_scale * slb_scale * XL1200_AUDIO_PEAK_SCALE;
            } else {
                target_gain = host_scale * XL1200_AUDIO_PEAK_SCALE;
            }
            if (target_gain > XL1200_AUDIO_PEAK_SCALE) {
                target_gain = XL1200_AUDIO_PEAK_SCALE;
            }
            s->cur_gain = target_gain;
            s->env_pos += ramp_step;
            if (s->env_pos > 1.0f) {
                s->env_pos = 1.0f;
            }
        } else {
            s->env_pos -= ramp_step;
            if (s->env_pos <= 0.0f) {
                s->env_pos = 0.0f;
                s->cur_gain = 0.0f;
                s->phase = 0.0;
                out[i] = 0;
                continue;
            }
        }

        /* 2 ms raised-cosine envelope (C1 continuous at both 0 and 1) */
        float env = 0.5f * (1.0f - cosf((float)AUDIO_PI * s->env_pos));
        float gain = env * s->cur_gain;
        if (gain > XL1200_AUDIO_PEAK_SCALE) {
            gain = XL1200_AUDIO_PEAK_SCALE;
        }

        /* Soft-clipped sine -> band-limited warm square-like console tone */
        double freq = (test_active && !guest_active)
                          ? (double)XL1200_AUDIO_FREQ_LO_HZ
                          : (s->hw_freq_hi ? (double)XL1200_AUDIO_FREQ_HI_HZ
                                           : (double)XL1200_AUDIO_FREQ_LO_HZ);
        float s_val = sinf((float)(AUDIO_TWO_PI * s->phase));
        float wave = tanhf(AUDIO_SOFTCLIP_DRIVE * s_val) * AUDIO_SOFTCLIP_INVNORM;

        s->phase += freq / (double)XL1200_AUDIO_SAMPLE_RATE;
        if (s->phase >= 1.0) {
            s->phase -= 1.0;
        }

        float scaled = wave * gain * 32767.0f;
        int32_t sample = (scaled >= 0.0f) ? (int32_t)(scaled + 0.5f) : (int32_t)(scaled - 0.5f);
        if (sample > 32767) {
            sample = 32767;
        } else if (sample < -32767) {
            sample = -32767;
        }
        out[i] = (int16_t)sample;
    }
}

static void audio_sync_live_synth(Xl1200Audio *audio) {
    /* Drain queued SPSC hardware transitions */
    uint32_t tail = atomic_load_explicit(&audio->ring_tail, memory_order_relaxed);
    uint32_t head = atomic_load_explicit(&audio->ring_head, memory_order_acquire);
    while (tail != head) {
        const AudioEvent *ev = &audio->ring[tail & AUDIO_RING_MASK];
        audio->live_synth.hw_enabled = ev->enabled;
        audio->live_synth.hw_freq_hi = ev->freq_hi;
        audio->live_synth.slb_vol = clamp_slb_vol(ev->slb_vol);
        tail++;
    }
    atomic_store_explicit(&audio->ring_tail, tail, memory_order_release);

    /* Ensure consistency with latest atomic state even if ring overflowed */
    audio->live_synth.hw_enabled = atomic_load_explicit(&audio->a_hw_enabled, memory_order_acquire);
    audio->live_synth.hw_freq_hi = atomic_load_explicit(&audio->a_hw_freq_hi, memory_order_acquire);
    audio->live_synth.slb_vol =
        clamp_slb_vol(atomic_load_explicit(&audio->a_hw_slb_vol, memory_order_acquire));

    /* Consume pending Test Beep request */
    uint32_t req = atomic_exchange_explicit(&audio->a_test_beep_req, 0U, memory_order_acq_rel);
    if (req > audio->live_synth.test_beep_rem) {
        audio->live_synth.test_beep_rem = req;
    }
}

/* ========================================================================== *
 * SDL3 Audio Stream Callback & Device Management                             *
 * ========================================================================== */

static void SDLCALL sdl_audio_stream_cb(void *userdata, SDL_AudioStream *stream,
                                        int additional_amount, int total_amount) {
    (void)total_amount;
    Xl1200Audio *audio = (Xl1200Audio *)userdata;
    if (!audio || !stream || additional_amount <= 0) {
        return;
    }

    audio_sync_live_synth(audio);

    bool enabled = atomic_load_explicit(&audio->a_enabled, memory_order_acquire);
    bool muted = atomic_load_explicit(&audio->a_muted, memory_order_acquire) || !enabled;
    bool silenced = atomic_load_explicit(&audio->a_silenced, memory_order_acquire);
    uint8_t host_vol = atomic_load_explicit(&audio->a_host_vol, memory_order_acquire);

    size_t samples_needed = ((size_t)additional_amount + sizeof(int16_t) - 1U) / sizeof(int16_t);
    int16_t buf[AUDIO_CHUNK_SAMPLES];

    while (samples_needed > 0U) {
        size_t chunk = (samples_needed > AUDIO_CHUNK_SAMPLES) ? AUDIO_CHUNK_SAMPLES : samples_needed;
        audio_synth_render_block(&audio->live_synth, buf, chunk, host_vol, muted, silenced, true);
        if (!SDL_PutAudioStreamData(stream, buf, (int)(chunk * sizeof(int16_t)))) {
            break;
        }
        samples_needed -= chunk;
    }
}

static void sdl_audio_close_device(Xl1200Audio *audio) {
    if (!audio) {
        return;
    }
    if (audio->stream != NULL) {
        SDL_DestroyAudioStream(audio->stream);
        audio->stream = NULL;
    }
    audio->device_open = false;
    snprintf(audio->driver_name, sizeof(audio->driver_name), "none");
}

static void sdl_audio_open_device(Xl1200Audio *audio) {
    if (!audio || audio->headless || audio->stream != NULL) {
        return;
    }
    if (!atomic_load_explicit(&audio->a_enabled, memory_order_acquire)) {
        return;
    }

    if ((SDL_WasInit(SDL_INIT_AUDIO) & SDL_INIT_AUDIO) == 0U) {
        if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
            fprintf(stderr,
                    "[audio] notice: SDL audio subsystem unavailable (%s); continuing silently\n",
                    SDL_GetError());
            audio->device_open = false;
            snprintf(audio->driver_name, sizeof(audio->driver_name), "none");
            return;
        }
        audio->sdl_subsys_owned = true;
    }

    SDL_AudioSpec spec;
    spec.format = SDL_AUDIO_S16;
    spec.channels = (int)XL1200_AUDIO_CHANNELS;
    spec.freq = (int)XL1200_AUDIO_SAMPLE_RATE;

    SDL_AudioStream *stream = SDL_OpenAudioDeviceStream(
        SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, sdl_audio_stream_cb, audio);
    if (stream == NULL) {
        fprintf(stderr,
                "[audio] notice: audio playback device unavailable (%s); continuing silently\n",
                SDL_GetError());
        audio->device_open = false;
        snprintf(audio->driver_name, sizeof(audio->driver_name), "none");
        return;
    }

    audio->stream = stream;
    audio->device_open = true;
    const char *drv = SDL_GetCurrentAudioDriver();
    snprintf(audio->driver_name, sizeof(audio->driver_name), "%s", drv ? drv : "unknown");

    if (!SDL_ResumeAudioStreamDevice(stream)) {
        fprintf(stderr, "[audio] notice: failed to resume audio device (%s)\n", SDL_GetError());
    }
}

/* ========================================================================== *
 * Virtual-Clock RIFF/WAVE Sidecar Writer Helpers                             *
 * ========================================================================== */

static void write_le16(uint8_t *dst, uint16_t v) {
    dst[0] = (uint8_t)(v & 0xFFU);
    dst[1] = (uint8_t)((v >> 8) & 0xFFU);
}

static void write_le32(uint8_t *dst, uint32_t v) {
    dst[0] = (uint8_t)(v & 0xFFU);
    dst[1] = (uint8_t)((v >> 8) & 0xFFU);
    dst[2] = (uint8_t)((v >> 16) & 0xFFU);
    dst[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static bool wav_write_header(FILE *fp, uint32_t data_bytes) {
    uint8_t hdr[AUDIO_WAV_HEADER_BYTES];
    uint32_t riff_size = 36U + data_bytes;
    uint16_t channels = (uint16_t)XL1200_AUDIO_CHANNELS;
    uint32_t sample_rate = XL1200_AUDIO_SAMPLE_RATE;
    uint16_t bits_per_sample = 16U;
    uint16_t block_align = (uint16_t)(channels * (bits_per_sample / 8U));
    uint32_t byte_rate = sample_rate * (uint32_t)block_align;

    memcpy(hdr + 0, "RIFF", 4U);
    write_le32(hdr + 4, riff_size);
    memcpy(hdr + 8, "WAVE", 4U);
    memcpy(hdr + 12, "fmt ", 4U);
    write_le32(hdr + 16, 16U);            /* PCM fmt chunk size */
    write_le16(hdr + 20, 1U);             /* AudioFormat = 1 (PCM) */
    write_le16(hdr + 22, channels);       /* NumChannels = 1 */
    write_le32(hdr + 24, sample_rate);    /* SampleRate = 48000 */
    write_le32(hdr + 28, byte_rate);      /* ByteRate = 96000 */
    write_le16(hdr + 32, block_align);    /* BlockAlign = 2 */
    write_le16(hdr + 34, bits_per_sample);/* BitsPerSample = 16 */
    memcpy(hdr + 36, "data", 4U);
    write_le32(hdr + 40, data_bytes);

    return fwrite(hdr, 1U, sizeof(hdr), fp) == sizeof(hdr);
}

static uint64_t us_to_sample_count(uint64_t elapsed_us) {
    uint64_t secs = elapsed_us / UINT64_C(1000000);
    uint64_t rem_us = elapsed_us % UINT64_C(1000000);
    return secs * (uint64_t)XL1200_AUDIO_SAMPLE_RATE +
           (rem_us * (uint64_t)XL1200_AUDIO_SAMPLE_RATE) / UINT64_C(1000000);
}

static void wav_render_to_target(Xl1200Audio *audio, uint64_t target_samples) {
    if (!audio || !audio->wav_active || !audio->wav_fp) {
        return;
    }

    uint8_t host_vol = atomic_load_explicit(&audio->a_host_vol, memory_order_acquire);
    bool muted = atomic_load_explicit(&audio->a_muted, memory_order_acquire);

    int16_t pcm[AUDIO_CHUNK_SAMPLES];
    uint8_t raw[AUDIO_CHUNK_SAMPLES * 2U];

    while (audio->wav_samples_written < target_samples) {
        uint64_t rem = target_samples - audio->wav_samples_written;
        size_t chunk = (rem > AUDIO_CHUNK_SAMPLES) ? AUDIO_CHUNK_SAMPLES : (size_t)rem;
        audio_synth_render_block(&audio->wav_synth, pcm, chunk, host_vol, muted, false, false);
        for (size_t i = 0U; i < chunk; i++) {
            write_le16(&raw[i * 2U], (uint16_t)pcm[i]);
        }
        if (fwrite(raw, 2U, chunk, audio->wav_fp) != chunk) {
            sdl_audio_wav_stop(audio);
            return;
        }
        audio->wav_samples_written += (uint64_t)chunk;
    }
}

/* ========================================================================== *
 * Public API                                                                 *
 * ========================================================================== */

Xl1200Audio *sdl_audio_create(const Xl1200AudioConfig *cfg) {
    Xl1200Audio *audio = (Xl1200Audio *)calloc(1U, sizeof(Xl1200Audio));
    if (!audio) {
        return NULL;
    }

    bool enabled = cfg ? cfg->enabled : true;
    bool headless = cfg ? cfg->headless : false;
    bool muted = cfg ? cfg->muted : false;
    uint8_t host_vol = cfg ? clamp_host_vol(cfg->host_volume) : XL1200_AUDIO_DEFAULT_VOLUME;

    audio->headless = headless;
    audio->device_open = false;
    audio->sdl_subsys_owned = false;
    audio->stream = NULL;
    snprintf(audio->driver_name, sizeof(audio->driver_name), "none");

    atomic_init(&audio->a_enabled, enabled);
    atomic_init(&audio->a_muted, muted);
    atomic_init(&audio->a_silenced, false);
    atomic_init(&audio->a_host_vol, host_vol);
    atomic_init(&audio->a_hw_enabled, false);
    atomic_init(&audio->a_hw_freq_hi, false);
    atomic_init(&audio->a_hw_slb_vol, XL1200_SLB_VOLUME_DEFAULT);
    atomic_init(&audio->a_test_beep_req, 0U);
    atomic_init(&audio->a_transition_count, 0U);
    atomic_init(&audio->ring_head, 0U);
    atomic_init(&audio->ring_tail, 0U);

    audio_synth_init(&audio->live_synth, XL1200_SLB_VOLUME_DEFAULT);
    audio_synth_init(&audio->wav_synth, XL1200_SLB_VOLUME_DEFAULT);

    if (enabled && !headless) {
        sdl_audio_open_device(audio);
    }

    return audio;
}

void sdl_audio_destroy(Xl1200Audio *audio) {
    if (!audio) {
        return;
    }
    sdl_audio_close_device(audio);
    sdl_audio_wav_stop(audio);
    if (audio->sdl_subsys_owned) {
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        audio->sdl_subsys_owned = false;
    }
    free(audio);
}

void sdl_audio_set_clock_source(Xl1200Audio *audio, const uint32_t *guest_clock_us_ptr) {
    if (!audio) {
        return;
    }
    audio->guest_clock_us_ptr = guest_clock_us_ptr;
    audio->clock_has_anchor = false;
    audio->clock_last_u32 = 0U;
    audio->clock_accum_us = 0U;
}

uint64_t sdl_audio_get_guest_us(Xl1200Audio *audio) {
    if (!audio) {
        return 0U;
    }
    if (audio->guest_clock_us_ptr == NULL) {
        return audio->clock_accum_us;
    }
    uint32_t cur = *audio->guest_clock_us_ptr;
    if (!audio->clock_has_anchor) {
        audio->clock_has_anchor = true;
        audio->clock_last_u32 = cur;
        audio->clock_accum_us = (uint64_t)cur;
        return audio->clock_accum_us;
    }
    uint32_t delta = (uint32_t)(cur - audio->clock_last_u32);
    audio->clock_last_u32 = cur;
    audio->clock_accum_us += (uint64_t)delta;
    return audio->clock_accum_us;
}

static uint64_t audio_cb_get_guest_us(void *ctx) {
    return sdl_audio_get_guest_us((Xl1200Audio *)ctx);
}

void sdl_audio_fill_callback(Xl1200Audio *audio, Xl1200AudioCallback *out_cb) {
    if (!out_cb) {
        return;
    }
    memset(out_cb, 0, sizeof(*out_cb));
    if (!audio) {
        return;
    }
    out_cb->ctx = audio;
    out_cb->on_audio_change = sdl_audio_on_hw_change;
    out_cb->get_guest_us = audio_cb_get_guest_us;
}

void sdl_audio_on_hw_change(void *ctx, uint64_t guest_us,
                            bool enabled, bool freq_hi, uint8_t slb_vol) {
    Xl1200Audio *audio = (Xl1200Audio *)ctx;
    if (!audio) {
        return;
    }

    uint8_t clamped_slb = clamp_slb_vol(slb_vol);

    /*
     * Advance virtual-clock .wav sidecar up to guest_us with the PREVIOUS
     * oscillator state before latching the new hardware state, so short beeps
     * inside a single execution slice keep exact timestamps in the .wav file.
     */
    if (audio->wav_active) {
        sdl_audio_wav_advance(audio, guest_us);
        audio->wav_synth.hw_enabled = enabled;
        audio->wav_synth.hw_freq_hi = freq_hi;
        audio->wav_synth.slb_vol = clamped_slb;
    }

    /* Update live atomics & push SPSC transition event */
    atomic_store_explicit(&audio->a_hw_enabled, enabled, memory_order_release);
    atomic_store_explicit(&audio->a_hw_freq_hi, freq_hi, memory_order_release);
    atomic_store_explicit(&audio->a_hw_slb_vol, clamped_slb, memory_order_release);
    atomic_fetch_add_explicit(&audio->a_transition_count, 1U, memory_order_relaxed);

    uint32_t head = atomic_load_explicit(&audio->ring_head, memory_order_relaxed);
    uint32_t tail = atomic_load_explicit(&audio->ring_tail, memory_order_acquire);
    if ((head - tail) < AUDIO_RING_CAP) {
        AudioEvent *slot = &audio->ring[head & AUDIO_RING_MASK];
        slot->guest_us = guest_us;
        slot->enabled = enabled;
        slot->freq_hi = freq_hi;
        slot->slb_vol = clamped_slb;
        atomic_store_explicit(&audio->ring_head, head + 1U, memory_order_release);
    }
}

void sdl_audio_set_enabled(Xl1200Audio *audio, bool enabled) {
    if (!audio) {
        return;
    }
    atomic_store_explicit(&audio->a_enabled, enabled, memory_order_release);
    if (enabled) {
        if (!audio->headless && audio->stream == NULL) {
            sdl_audio_open_device(audio);
        }
    } else {
        sdl_audio_close_device(audio);
    }
}

bool sdl_audio_is_enabled(const Xl1200Audio *audio) {
    if (!audio) {
        return false;
    }
    return atomic_load_explicit(&audio->a_enabled, memory_order_acquire);
}

void sdl_audio_set_muted(Xl1200Audio *audio, bool muted) {
    if (!audio) {
        return;
    }
    atomic_store_explicit(&audio->a_muted, muted, memory_order_release);
}

bool sdl_audio_is_muted(const Xl1200Audio *audio) {
    if (!audio) {
        return true;
    }
    return atomic_load_explicit(&audio->a_muted, memory_order_acquire);
}

void sdl_audio_set_volume(Xl1200Audio *audio, uint8_t volume_0_100) {
    if (!audio) {
        return;
    }
    atomic_store_explicit(&audio->a_host_vol, clamp_host_vol(volume_0_100), memory_order_release);
}

uint8_t sdl_audio_get_volume(const Xl1200Audio *audio) {
    if (!audio) {
        return 0U;
    }
    return atomic_load_explicit(&audio->a_host_vol, memory_order_acquire);
}

void sdl_audio_set_silenced(Xl1200Audio *audio, bool silenced) {
    if (!audio) {
        return;
    }
    atomic_store_explicit(&audio->a_silenced, silenced, memory_order_release);
}

bool sdl_audio_is_silenced(const Xl1200Audio *audio) {
    if (!audio) {
        return true;
    }
    return atomic_load_explicit(&audio->a_silenced, memory_order_acquire);
}

void sdl_audio_test_beep(Xl1200Audio *audio, uint32_t duration_ms) {
    if (!audio) {
        return;
    }
    uint32_t ms = (duration_ms == 0U) ? XL1200_AUDIO_TEST_BEEP_MS : duration_ms;
    if (ms > 5000U) {
        ms = 5000U;
    }
    uint32_t samples = (uint32_t)(((uint64_t)ms * (uint64_t)XL1200_AUDIO_SAMPLE_RATE) / 1000ULL);
    if (samples == 0U) {
        samples = XL1200_AUDIO_RAMP_SAMPLES;
    }
    atomic_store_explicit(&audio->a_test_beep_req, samples, memory_order_release);
}

void sdl_audio_get_status(const Xl1200Audio *audio, Xl1200AudioStatus *out) {
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (!audio) {
        snprintf(out->driver_name, sizeof(out->driver_name), "none");
        return;
    }

    out->enabled = atomic_load_explicit(&audio->a_enabled, memory_order_acquire);
    out->device_open = audio->device_open;
    out->muted = atomic_load_explicit(&audio->a_muted, memory_order_acquire);
    out->silenced = atomic_load_explicit(&audio->a_silenced, memory_order_acquire);
    out->hw_enabled = atomic_load_explicit(&audio->a_hw_enabled, memory_order_acquire);
    out->hw_freq_hi = atomic_load_explicit(&audio->a_hw_freq_hi, memory_order_acquire);
    out->host_volume = atomic_load_explicit(&audio->a_host_vol, memory_order_acquire);
    out->slb_volume = atomic_load_explicit(&audio->a_hw_slb_vol, memory_order_acquire);
    out->wav_active = audio->wav_active;
    out->wav_samples = audio->wav_samples_written;
    out->transition_count = atomic_load_explicit(&audio->a_transition_count, memory_order_relaxed);
    snprintf(out->driver_name, sizeof(out->driver_name), "%.63s", audio->driver_name);
    if (audio->wav_active) {
        snprintf(out->wav_path, sizeof(out->wav_path), "%.511s", audio->wav_path);
    }
}

void sdl_audio_render_samples(Xl1200Audio *audio, int16_t *out, size_t num_samples) {
    if (!audio || !out || num_samples == 0U) {
        return;
    }

    bool locked = false;
    if (audio->stream != NULL) {
        locked = SDL_LockAudioStream(audio->stream);
    }

    audio_sync_live_synth(audio);

    bool muted = atomic_load_explicit(&audio->a_muted, memory_order_acquire);
    bool silenced = atomic_load_explicit(&audio->a_silenced, memory_order_acquire);
    uint8_t host_vol = atomic_load_explicit(&audio->a_host_vol, memory_order_acquire);

    audio_synth_render_block(&audio->live_synth, out, num_samples, host_vol, muted, silenced, true);

    if (locked) {
        SDL_UnlockAudioStream(audio->stream);
    }
}

bool sdl_audio_derive_wav_path(const char *y4m_path, char *out_wav_path, size_t out_cap) {
    if (!y4m_path || y4m_path[0] == '\0' || !out_wav_path || out_cap < 6U) {
        return false;
    }

    size_t len = strlen(y4m_path);
    const char *last_slash = strrchr(y4m_path, '/');
    const char *last_bslash = strrchr(y4m_path, '\\');
    const char *sep = last_slash;
    if (last_bslash != NULL && (sep == NULL || last_bslash > sep)) {
        sep = last_bslash;
    }

    const char *dot = strrchr(y4m_path, '.');
    size_t base_len = len;
    if (dot != NULL && (sep == NULL || dot > sep) && (len - (size_t)(dot - y4m_path)) == 4U) {
        if (tolower((unsigned char)dot[1]) == 'y' &&
            dot[2] == '4' &&
            tolower((unsigned char)dot[3]) == 'm') {
            base_len = (size_t)(dot - y4m_path);
        }
    }

    if (base_len + 5U > out_cap) {
        return false;
    }
    int n = snprintf(out_wav_path, out_cap, "%.*s.wav", (int)base_len, y4m_path);
    return (n > 0 && (size_t)n < out_cap);
}

IvoryStatus sdl_audio_wav_start(Xl1200Audio *audio, const char *path, uint64_t start_guest_us) {
    if (!audio || !path || path[0] == '\0') {
        return IVORY_ERR_INVALID_ARG;
    }
    if (audio->wav_active) {
        sdl_audio_wav_stop(audio);
    }

    FILE *fp = fopen(path, "wb");
    if (!fp) {
        return IVORY_ERR_IO;
    }

    if (!wav_write_header(fp, 0U)) {
        fclose(fp);
        return IVORY_ERR_IO;
    }

    uint8_t cur_slb = atomic_load_explicit(&audio->a_hw_slb_vol, memory_order_acquire);
    audio_synth_init(&audio->wav_synth, cur_slb);
    audio->wav_synth.hw_enabled = atomic_load_explicit(&audio->a_hw_enabled, memory_order_acquire);
    audio->wav_synth.hw_freq_hi = atomic_load_explicit(&audio->a_hw_freq_hi, memory_order_acquire);

    audio->wav_fp = fp;
    audio->wav_active = true;
    audio->wav_start_us = start_guest_us;
    audio->wav_last_us = start_guest_us;
    audio->wav_elapsed_us = 0U;
    audio->wav_samples_written = 0U;
    snprintf(audio->wav_path, sizeof(audio->wav_path), "%.511s", path);
    return IVORY_OK;
}

void sdl_audio_wav_advance(Xl1200Audio *audio, uint64_t cur_guest_us) {
    if (!audio || !audio->wav_active || !audio->wav_fp) {
        return;
    }
    if (cur_guest_us == audio->wav_last_us) {
        return;
    }

    uint64_t delta_us = 0U;
    if (cur_guest_us > audio->wav_last_us) {
        delta_us = cur_guest_us - audio->wav_last_us;
    } else if (audio->wav_last_us <= UINT64_C(0xFFFFFFFF) &&
               cur_guest_us <= UINT64_C(0xFFFFFFFF)) {
        /* Handle 32-bit microsecond_clock wraparound gracefully if caller passes u32 */
        uint32_t d32 = (uint32_t)((uint32_t)cur_guest_us - (uint32_t)audio->wav_last_us);
        if (d32 <= UINT32_C(10000000)) {
            delta_us = (uint64_t)d32;
        }
    }

    audio->wav_last_us = cur_guest_us;
    if (delta_us == 0U) {
        return;
    }
    if (delta_us > AUDIO_WAV_MAX_DELTA_US) {
        delta_us = AUDIO_WAV_MAX_DELTA_US;
    }

    audio->wav_elapsed_us += delta_us;
    uint64_t target_samples = us_to_sample_count(audio->wav_elapsed_us);
    wav_render_to_target(audio, target_samples);
}

void sdl_audio_wav_stop(Xl1200Audio *audio) {
    if (!audio) {
        return;
    }
    if (audio->wav_fp != NULL) {
        uint64_t data_bytes64 = audio->wav_samples_written * 2ULL;
        uint32_t data_bytes = (data_bytes64 > (uint64_t)(UINT32_MAX - 36U))
                                  ? (UINT32_MAX - 36U)
                                  : (uint32_t)data_bytes64;
        if (fseek(audio->wav_fp, 0L, SEEK_SET) == 0) {
            (void)wav_write_header(audio->wav_fp, data_bytes);
        }
        fflush(audio->wav_fp);
        fclose(audio->wav_fp);
        audio->wav_fp = NULL;
    }
    audio->wav_active = false;
    audio->wav_path[0] = '\0';
}

bool sdl_audio_wav_is_active(const Xl1200Audio *audio) {
    return audio != NULL && audio->wav_active;
}

uint64_t sdl_audio_wav_samples_written(const Xl1200Audio *audio) {
    return audio ? audio->wav_samples_written : 0U;
}
