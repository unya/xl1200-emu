/*
 * SPDX-License-Identifier: MIT
 *
 * ivory_audio.h — XL1200 Console Beeper Synthesizer & Virtual-Clock WAV Sidecar
 *
 * Host-shell interface for sdl_audio.c. Intentionally free of SDL3, microui,
 * ui_workbench, and s7 headers so main.c, sdl_console.c, debug_ctl.c,
 * ui_workbench.c, emu_script.c, and unit tests can include it cleanly.
 */

#ifndef IVORY_AUDIO_H
#define IVORY_AUDIO_H

#include "ivory_emu.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define XL1200_AUDIO_SAMPLE_RATE       48000U
#define XL1200_AUDIO_CHANNELS          1U
#define XL1200_AUDIO_FREQ_LO_HZ        880.0f
#define XL1200_AUDIO_FREQ_HI_HZ        1320.0f
#define XL1200_AUDIO_RAMP_MS           2U
#define XL1200_AUDIO_RAMP_SAMPLES      96U    /* 2 ms raised-cosine ramp at 48 kHz */
#define XL1200_AUDIO_DEFAULT_VOLUME    60U    /* Host volume 0..100 */
#define XL1200_AUDIO_SLB_VOL_MAX       63U    /* SLB 6-bit inverted attenuation (0/1=max, 63=mute) */
#define XL1200_AUDIO_PEAK_SCALE        0.25f  /* -12 dBFS peak cap (<= 8192 / 32767) */
#define XL1200_AUDIO_TEST_BEEP_MS      150U

typedef struct Xl1200Audio Xl1200Audio;

typedef struct Xl1200AudioConfig {
    bool    enabled;     /* false for --no-audio (still allows .wav sidecar) */
    bool    headless;    /* true skips opening host SDL3 audio device        */
    bool    muted;       /* initial mute state                               */
    uint8_t host_volume; /* 0..100 (default XL1200_AUDIO_DEFAULT_VOLUME=60)  */
} Xl1200AudioConfig;

typedef struct Xl1200AudioStatus {
    bool     enabled;          /* Host audio playback enabled (--no-audio = false) */
    bool     device_open;      /* True if SDL3 playback stream opened cleanly      */
    bool     muted;            /* User mute toggle                                 */
    bool     silenced;         /* Gated silent (paused / powered_off / halted)     */
    bool     hw_enabled;       /* Guest VIDEO_CTRL<3> audio enable bit             */
    bool     hw_freq_hi;       /* Guest VIDEO_CTRL<4> pitch select (1=1320, 0=880) */
    uint8_t  host_volume;      /* Host volume 0..100                               */
    uint8_t  slb_volume;       /* Guest SLB 6-bit volume 0..63                     */
    bool     wav_active;       /* Virtual-clock .wav sidecar writer active         */
    uint64_t wav_samples;      /* Total PCM samples written to current .wav        */
    uint64_t transition_count; /* Total hardware audio transitions received        */
    char     driver_name[64];  /* Active SDL audio driver name or "none"           */
    char     wav_path[512];    /* Active .wav sidecar path (empty if inactive)     */
} Xl1200AudioStatus;

/* Lifecycle */
Xl1200Audio *sdl_audio_create(const Xl1200AudioConfig *cfg);
void         sdl_audio_destroy(Xl1200Audio *audio);

/* Clock source binding (extends 32-bit cpu->microsecond_clock to monotonic 64-bit us)
 * and MerlinBoard audio callback helper. */
void         sdl_audio_set_clock_source(Xl1200Audio *audio, const uint32_t *guest_clock_us_ptr);
uint64_t     sdl_audio_get_guest_us(Xl1200Audio *audio);
void         sdl_audio_fill_callback(Xl1200Audio *audio, Xl1200AudioCallback *out_cb);

/* Hardware transition callback (registered via Xl1200AudioCallback) */
void         sdl_audio_on_hw_change(void *ctx, uint64_t guest_us,
                                    bool enabled, bool freq_hi, uint8_t slb_vol);

/* Runtime controls (safe to call from main / UI / IPC thread) */
void         sdl_audio_set_enabled(Xl1200Audio *audio, bool enabled);
bool         sdl_audio_is_enabled(const Xl1200Audio *audio);
void         sdl_audio_set_muted(Xl1200Audio *audio, bool muted);
bool         sdl_audio_is_muted(const Xl1200Audio *audio);
void         sdl_audio_set_volume(Xl1200Audio *audio, uint8_t volume_0_100);
uint8_t      sdl_audio_get_volume(const Xl1200Audio *audio);
void         sdl_audio_set_silenced(Xl1200Audio *audio, bool silenced);
bool         sdl_audio_is_silenced(const Xl1200Audio *audio);
void         sdl_audio_test_beep(Xl1200Audio *audio, uint32_t duration_ms);
void         sdl_audio_get_status(const Xl1200Audio *audio, Xl1200AudioStatus *out);

/* Pure-C deterministic PCM synthesis helper (for unit tests & offline render) */
void         sdl_audio_render_samples(Xl1200Audio *audio, int16_t *out, size_t num_samples);

/* Virtual-clock .wav sidecar writer (48 kHz 16-bit mono RIFF/WAVE) */
bool         sdl_audio_derive_wav_path(const char *y4m_path, char *out_wav_path, size_t out_cap);
IvoryStatus  sdl_audio_wav_start(Xl1200Audio *audio, const char *path, uint64_t start_guest_us);
void         sdl_audio_wav_advance(Xl1200Audio *audio, uint64_t cur_guest_us);
void         sdl_audio_wav_stop(Xl1200Audio *audio);
bool         sdl_audio_wav_is_active(const Xl1200Audio *audio);
uint64_t     sdl_audio_wav_samples_written(const Xl1200Audio *audio);

#ifdef __cplusplus
}
#endif

#endif /* IVORY_AUDIO_H */
