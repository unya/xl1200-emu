/*
 * SPDX-License-Identifier: MIT
 *
 * test_audio.c — Unit & Integration Tests for XL1200 Console Audio & Beeper
 *
 * Verifies:
 *   1. Oscillator frequency accuracy: 880 Hz (freq_hi=0) vs 1320 Hz (freq_hi=1)
 *      via rising zero-crossing counts over 0.1 s (4800 samples at 48 kHz).
 *   2. 2 ms (96-sample) raised-cosine attack and release envelope: smooth
 *      monotonic ramp from 0 without clicks/pops, decaying cleanly to exact 0.
 *   3. Volume scaling (host_volume 0..100 x SLB volume 0..63) and -12 dBFS
 *      peak amplitude cap (<= 8192 / 32767), plus mute/zero-volume silence.
 *   4. Pause / power-off / halt safety gating (`sdl_audio_set_silenced`) forces
 *      zero amplitude even when hardware speaker bit is latched on.
 *   5. `sdl_audio_test_beep` generates finite audible pulse then returns to 0.
 *   6. `SDL_AUDIODRIVER=dummy`, `--no-audio`, and `--headless` initialization
 *      succeed cleanly without crashing.
 *   7. Virtual-clock `.wav` sidecar writer: path derivation, valid 48 kHz
 *      16-bit mono RIFF/WAVE header, exact sample count matching virtual
 *      elapsed microseconds across simulated pause + resume, and authentic
 *      tone/silence PCM payload.
 *   8. `MerlinBoard` audio callback binding + 32-bit `microsecond_clock`
 *      monotonic 64-bit extension across wraparound.
 */

#include "emu_os.h"
#include "ivory_audio.h"
#include "ivory_emu.h"

#include <SDL3/SDL.h>
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t count_rising_zero_crossings(const int16_t *samples, size_t n) {
    uint32_t crossings = 0U;
    for (size_t i = 1U; i < n; i++) {
        if (samples[i - 1U] <= 0 && samples[i] > 0) {
            crossings++;
        }
    }
    return crossings;
}

static int32_t max_abs_sample(const int16_t *samples, size_t n) {
    int32_t peak = 0;
    for (size_t i = 0U; i < n; i++) {
        int32_t v = (samples[i] < 0) ? -(int32_t)samples[i] : (int32_t)samples[i];
        if (v > peak) {
            peak = v;
        }
    }
    return peak;
}

static double rms_window(const int16_t *samples, size_t n) {
    if (n == 0U) {
        return 0.0;
    }
    double sum_sq = 0.0;
    for (size_t i = 0U; i < n; i++) {
        double v = (double)samples[i];
        sum_sq += v * v;
    }
    return sqrt(sum_sq / (double)n);
}

static uint16_t read_le16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t read_le32(const uint8_t *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

/* ========================================================================== *
 * 1. Oscillator Frequencies (880 Hz vs 1320 Hz)                              *
 * ========================================================================== */

static void test_oscillator_frequencies(void) {
    Xl1200AudioConfig cfg = {
        .enabled = false,
        .headless = true,
        .muted = false,
        .host_volume = 100U
    };
    Xl1200Audio *audio = sdl_audio_create(&cfg);
    assert(audio != NULL);

    /* Enable 880 Hz tone (freq_hi = false) at max SLB volume (0 = 0 dB attenuation) */
    sdl_audio_on_hw_change(audio, 1000U, true, false, 0U);

    /* Settle past 2 ms attack ramp */
    int16_t warmup[256];
    sdl_audio_render_samples(audio, warmup, 256U);

    /* Render 0.1 s = 4800 samples at 48 kHz -> ~88 cycles of 880 Hz */
    int16_t buf_lo[4800];
    sdl_audio_render_samples(audio, buf_lo, 4800U);
    uint32_t zc_lo = count_rising_zero_crossings(buf_lo, 4800U);
    assert(zc_lo >= 86U && zc_lo <= 90U);

    /* Switch to 1320 Hz (freq_hi = true) -> ~132 cycles in 0.1 s */
    sdl_audio_on_hw_change(audio, 101000U, true, true, 0U);
    sdl_audio_render_samples(audio, warmup, 128U);

    int16_t buf_hi[4800];
    sdl_audio_render_samples(audio, buf_hi, 4800U);
    uint32_t zc_hi = count_rising_zero_crossings(buf_hi, 4800U);
    assert(zc_hi >= 130U && zc_hi <= 134U);

    /* Verify exact 3:2 pitch ratio */
    double ratio = (double)zc_hi / (double)zc_lo;
    assert(ratio > 1.45 && ratio < 1.55);

    sdl_audio_destroy(audio);
    printf("PASS: test_oscillator_frequencies (880Hz=%u zc, 1320Hz=%u zc)\n", zc_lo, zc_hi);
}

/* ========================================================================== *
 * 2. 2 ms Raised-Cosine Attack & Release Envelope (Click-Free)               *
 * ========================================================================== */

static void test_envelope_attack_release(void) {
    Xl1200AudioConfig cfg = {
        .enabled = false,
        .headless = true,
        .muted = false,
        .host_volume = 100U
    };
    Xl1200Audio *audio = sdl_audio_create(&cfg);
    assert(audio != NULL);

    /* Initially silent -> all zeros */
    int16_t idle_buf[128];
    sdl_audio_render_samples(audio, idle_buf, 128U);
    assert(max_abs_sample(idle_buf, 128U) == 0);

    /* Turn on 880 Hz tone: capture 320 samples (96-sample ramp + steady state) */
    sdl_audio_on_hw_change(audio, 1000U, true, false, 0U);
    int16_t atk[320];
    sdl_audio_render_samples(audio, atk, 320U);

    /* No abrupt pop on the first sample (starts near zero, well below peak) */
    int32_t steady_peak = max_abs_sample(&atk[120], 200U);
    assert(steady_peak > 2000 && steady_peak <= 8192);
    assert(abs((int)atk[0]) < steady_peak / 4);

    /* Monotonic RMS rise across early -> mid -> steady windows */
    double rms_early  = rms_window(&atk[0], 32U);
    double rms_mid    = rms_window(&atk[32], 48U);
    double rms_steady = rms_window(&atk[120], 160U);
    assert(rms_early < rms_mid);
    assert(rms_mid < rms_steady);

    /* Turn off tone: capture 320 samples (96-sample release + trailing silence) */
    sdl_audio_on_hw_change(audio, 10000U, false, false, 0U);
    int16_t rel[320];
    sdl_audio_render_samples(audio, rel, 320U);

    double rel_early = rms_window(&rel[0], 48U);
    double rel_late  = rms_window(&rel[48], 48U);
    assert(rel_early > rel_late);
    /* After 2 ms ramp (96 samples, plus small margin), output MUST be exact zero */
    assert(max_abs_sample(&rel[112], 208U) == 0);

    sdl_audio_destroy(audio);
    printf("PASS: test_envelope_attack_release (rms %.1f -> %.1f -> %.1f, peak=%d)\n",
           rms_early, rms_mid, rms_steady, steady_peak);
}

/* ========================================================================== *
 * 3. Volume Scaling, -12 dBFS Peak Cap, Mute & Pause/Halt Silencing          *
 * ========================================================================== */

static void test_volume_cap_mute_and_silencing(void) {
    Xl1200AudioConfig cfg = {
        .enabled = false,
        .headless = true,
        .muted = false,
        .host_volume = 100U
    };
    Xl1200Audio *audio = sdl_audio_create(&cfg);
    assert(audio != NULL);

    int16_t buf[512];

    /* Max host (100) + max SLB (0 and 1 both = 1.0 full scale per cvt-to-funny-volume):
     * must obey -12 dBFS cap (<= 8192) */
    sdl_audio_on_hw_change(audio, 1000U, true, false, 0U);
    sdl_audio_render_samples(audio, buf, 256U); /* settle */
    sdl_audio_render_samples(audio, buf, 512U);
    int32_t peak_full = max_abs_sample(buf, 512U);
    assert(peak_full > 2000 && peak_full <= 8192);

    sdl_audio_on_hw_change(audio, 1500U, true, false, 1U);
    sdl_audio_render_samples(audio, buf, 256U);
    sdl_audio_render_samples(audio, buf, 512U);
    int32_t peak_slb1 = max_abs_sample(buf, 512U);
    assert(peak_slb1 == peak_full);

    /* 50% host volume -> roughly half peak */
    sdl_audio_set_volume(audio, 50U);
    assert(sdl_audio_get_volume(audio) == 50U);
    sdl_audio_render_samples(audio, buf, 256U); /* settle */
    sdl_audio_render_samples(audio, buf, 512U);
    int32_t peak_half_host = max_abs_sample(buf, 512U);
    assert(peak_half_host > (peak_full * 40) / 100 && peak_half_host < (peak_full * 60) / 100);

    /* Volume > 100 clamps to 100 */
    sdl_audio_set_volume(audio, 250U);
    assert(sdl_audio_get_volume(audio) == 100U);

    /* Half SLB volume (funny-volume 32 -> (63-32)/62 = 0.5) -> roughly half peak */
    sdl_audio_on_hw_change(audio, 2000U, true, false, 32U);
    sdl_audio_render_samples(audio, buf, 256U);
    sdl_audio_render_samples(audio, buf, 512U);
    int32_t peak_half_slb = max_abs_sample(buf, 512U);
    assert(peak_half_slb > (peak_full * 40) / 100 && peak_half_slb < (peak_full * 60) / 100);

    /* Restore SLB=0 (max), mute -> decays to exact zero */
    sdl_audio_on_hw_change(audio, 3000U, true, false, 0U);
    sdl_audio_set_muted(audio, true);
    assert(sdl_audio_is_muted(audio));
    sdl_audio_render_samples(audio, buf, 256U);
    sdl_audio_render_samples(audio, buf, 256U);
    assert(max_abs_sample(buf, 256U) == 0);

    /* Unmute -> audible again */
    sdl_audio_set_muted(audio, false);
    assert(!sdl_audio_is_muted(audio));
    sdl_audio_render_samples(audio, buf, 256U);
    sdl_audio_render_samples(audio, buf, 256U);
    assert(max_abs_sample(buf, 256U) > 2000);

    /* Pause / power-off / halt silencing gate -> forces exact zero even while hw_enabled=true */
    sdl_audio_set_silenced(audio, true);
    assert(sdl_audio_is_silenced(audio));
    sdl_audio_render_samples(audio, buf, 256U);
    sdl_audio_render_samples(audio, buf, 256U);
    assert(max_abs_sample(buf, 256U) == 0);

    /* Unsilencing restores tone cleanly */
    sdl_audio_set_silenced(audio, false);
    assert(!sdl_audio_is_silenced(audio));
    sdl_audio_render_samples(audio, buf, 256U);
    sdl_audio_render_samples(audio, buf, 256U);
    assert(max_abs_sample(buf, 256U) > 2000);

    /* SLB max attenuation (63 = mute in cvt-to-funny-volume) forces zero amplitude */
    sdl_audio_on_hw_change(audio, 4000U, true, false, 63U);
    sdl_audio_render_samples(audio, buf, 256U);
    sdl_audio_render_samples(audio, buf, 256U);
    assert(max_abs_sample(buf, 256U) == 0);

    /* Zero host volume forces zero amplitude */
    sdl_audio_on_hw_change(audio, 5000U, true, false, 0U);
    sdl_audio_set_volume(audio, 0U);
    sdl_audio_render_samples(audio, buf, 256U);
    sdl_audio_render_samples(audio, buf, 256U);
    assert(max_abs_sample(buf, 256U) == 0);

    sdl_audio_destroy(audio);
    printf("PASS: test_volume_cap_mute_and_silencing (full=%d, half_host=%d, half_slb=%d)\n",
           peak_full, peak_half_host, peak_half_slb);
}

/* ========================================================================== *
 * 4. Test Beep Helper                                                        *
 * ========================================================================== */

static void test_beep_helper(void) {
    Xl1200AudioConfig cfg = {
        .enabled = false,
        .headless = true,
        .muted = false,
        .host_volume = 60U
    };
    Xl1200Audio *audio = sdl_audio_create(&cfg);
    assert(audio != NULL);

    /* Trigger a 20 ms test beep (= 960 samples at 48 kHz) while hardware beep is off */
    sdl_audio_test_beep(audio, 20U);

    int16_t buf[2048];
    sdl_audio_render_samples(audio, buf, 2048U);

    /* Audible during the 20 ms pulse (samples 128..800), silent after pulse + 2 ms release */
    int32_t mid_peak = max_abs_sample(&buf[128], 600U);
    int32_t tail_peak = max_abs_sample(&buf[1300], 748U);
    assert(mid_peak > 500 && mid_peak <= 8192);
    assert(tail_peak == 0);

    sdl_audio_destroy(audio);
    printf("PASS: test_beep_helper (mid_peak=%d, tail_peak=%d)\n", mid_peak, tail_peak);
}

/* ========================================================================== *
 * 5. SDL_AUDIODRIVER=dummy Lifecycle & Status Query                          *
 * ========================================================================== */

static void test_sdl_dummy_driver_lifecycle(void) {
    (void)SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");

    Xl1200AudioConfig cfg = {
        .enabled = true,
        .headless = false,
        .muted = false,
        .host_volume = XL1200_AUDIO_DEFAULT_VOLUME
    };
    Xl1200Audio *audio = sdl_audio_create(&cfg);
    assert(audio != NULL);

    Xl1200AudioStatus st;
    sdl_audio_get_status(audio, &st);
    assert(st.enabled);
    assert(!st.muted);
    assert(st.host_volume == XL1200_AUDIO_DEFAULT_VOLUME);
    assert(st.slb_volume == XL1200_SLB_VOLUME_DEFAULT);
    assert(!st.hw_enabled);
    assert(!st.hw_freq_hi);
    assert(!st.wav_active);
    assert(st.driver_name[0] != '\0');

    /* Runtime toggle enabled off -> on under dummy driver must not crash */
    sdl_audio_set_enabled(audio, false);
    assert(!sdl_audio_is_enabled(audio));
    sdl_audio_set_enabled(audio, true);
    assert(sdl_audio_is_enabled(audio));

    sdl_audio_test_beep(audio, 30U);
    sdl_audio_set_silenced(audio, true);
    sdl_audio_set_silenced(audio, false);
    sdl_audio_destroy(audio);

    /* NULL safety checks */
    sdl_audio_destroy(NULL);
    sdl_audio_set_muted(NULL, true);
    assert(sdl_audio_is_muted(NULL));
    sdl_audio_set_volume(NULL, 50U);
    assert(sdl_audio_get_volume(NULL) == 0U);
    assert(!sdl_audio_wav_is_active(NULL));
    assert(sdl_audio_wav_samples_written(NULL) == 0U);

    printf("PASS: test_sdl_dummy_driver_lifecycle (driver=%s, open=%d)\n",
           st.driver_name, st.device_open ? 1 : 0);
}

/* ========================================================================== *
 * 6. Virtual-Clock .wav Sidecar Writer (Header, Pause/Resume Sample Exact)   *
 * ========================================================================== */

static void test_wav_virtual_clock_sidecar(void) {
    /* Path derivation tests */
    char derived[512];
    assert(sdl_audio_derive_wav_path("/tmp/demo.y4m", derived, sizeof(derived)));
    assert(strcmp(derived, "/tmp/demo.wav") == 0);
    assert(sdl_audio_derive_wav_path("/tmp/capture_raw", derived, sizeof(derived)));
    assert(strcmp(derived, "/tmp/capture_raw.wav") == 0);
    assert(!sdl_audio_derive_wav_path(NULL, derived, sizeof(derived)));
    assert(!sdl_audio_derive_wav_path("", derived, sizeof(derived)));

    char tmp_dir[256];
    assert(emu_temp_dir(tmp_dir, sizeof(tmp_dir)));
    char wav_path[512];
    snprintf(wav_path, sizeof(wav_path), "%s/ivory_test_audio_%u.wav", tmp_dir, (unsigned)emu_pid());
    (void)emu_unlink_file(wav_path);

    Xl1200AudioConfig cfg = {
        .enabled = false,
        .headless = true,
        .muted = false,
        .host_volume = 100U
    };
    Xl1200Audio *audio = sdl_audio_create(&cfg);
    assert(audio != NULL);

    /* Start .wav at virtual guest_us = 1,000,000 us */
    const uint64_t t0 = UINT64_C(1000000);
    assert(sdl_audio_wav_start(audio, wav_path, t0) == IVORY_OK);
    assert(sdl_audio_wav_is_active(audio));
    assert(sdl_audio_wav_samples_written(audio) == 0U);

    /* Phase A: 0..100 ms (100,000 us) silence -> 4800 samples */
    sdl_audio_wav_advance(audio, t0 + UINT64_C(100000));
    assert(sdl_audio_wav_samples_written(audio) == 4800U);

    /* Phase B: 100..250 ms (150,000 us) 880 Hz tone (SLB 0 = max) -> +7200 = 12000 samples */
    sdl_audio_on_hw_change(audio, t0 + UINT64_C(100000), true, false, 0U);
    sdl_audio_wav_advance(audio, t0 + UINT64_C(250000));
    assert(sdl_audio_wav_samples_written(audio) == 12000U);

    /* Simulated host pause: silence live speakers while guest virtual clock freezes */
    sdl_audio_set_silenced(audio, true);
    sdl_audio_wav_advance(audio, t0 + UINT64_C(250000));
    assert(sdl_audio_wav_samples_written(audio) == 12000U);

    /* Simulated resume: un-silence and continue virtual clock 250..400 ms (1320 Hz tone) -> +7200 = 19200 */
    sdl_audio_set_silenced(audio, false);
    sdl_audio_on_hw_change(audio, t0 + UINT64_C(250000), true, true, 0U);
    sdl_audio_wav_advance(audio, t0 + UINT64_C(400000));
    assert(sdl_audio_wav_samples_written(audio) == 19200U);

    /* Phase C: 400..500 ms (100,000 us) tone off -> +4800 = 24000 samples total (exact 0.5 s) */
    sdl_audio_on_hw_change(audio, t0 + UINT64_C(400000), false, true, 0U);
    sdl_audio_wav_advance(audio, t0 + UINT64_C(500000));
    assert(sdl_audio_wav_samples_written(audio) == 24000U);

    Xl1200AudioStatus st;
    sdl_audio_get_status(audio, &st);
    assert(st.wav_active);
    assert(st.wav_samples == 24000U);
    assert(strcmp(st.wav_path, wav_path) == 0);

    sdl_audio_wav_stop(audio);
    assert(!sdl_audio_wav_is_active(audio));

    /* Inspect RIFF/WAVE header and payload on disk */
    FILE *fp = fopen(wav_path, "rb");
    assert(fp != NULL);
    assert(fseek(fp, 0, SEEK_END) == 0);
    long fsize = ftell(fp);
    assert(fsize == (long)(44U + 24000U * 2U));
    assert(fseek(fp, 0, SEEK_SET) == 0);

    uint8_t hdr[44];
    assert(fread(hdr, 1U, 44U, fp) == 44U);
    assert(memcmp(hdr + 0, "RIFF", 4U) == 0);
    assert(read_le32(hdr + 4) == 36U + 24000U * 2U);
    assert(memcmp(hdr + 8, "WAVE", 4U) == 0);
    assert(memcmp(hdr + 12, "fmt ", 4U) == 0);
    assert(read_le32(hdr + 16) == 16U);      /* PCM fmt chunk size */
    assert(read_le16(hdr + 20) == 1U);       /* AudioFormat = PCM */
    assert(read_le16(hdr + 22) == 1U);       /* NumChannels = 1 (mono) */
    assert(read_le32(hdr + 24) == 48000U);   /* SampleRate = 48000 */
    assert(read_le32(hdr + 28) == 96000U);   /* ByteRate = 48000 * 1 * 2 */
    assert(read_le16(hdr + 32) == 2U);       /* BlockAlign = 2 */
    assert(read_le16(hdr + 34) == 16U);      /* BitsPerSample = 16 */
    assert(memcmp(hdr + 36, "data", 4U) == 0);
    assert(read_le32(hdr + 40) == 24000U * 2U);

    int16_t *pcm = (int16_t *)malloc(24000U * sizeof(int16_t));
    assert(pcm != NULL);
    assert(fread(pcm, sizeof(int16_t), 24000U, fp) == 24000U);
    fclose(fp);
    (void)emu_unlink_file(wav_path);

    /* Phase A (0..4799): exact silence */
    assert(max_abs_sample(&pcm[0], 4800U) == 0);
    /* Phase B (5000..11800): audible 880 Hz tone within -12 dBFS cap */
    int32_t tone_lo_peak = max_abs_sample(&pcm[5000], 6800U);
    assert(tone_lo_peak > 2000 && tone_lo_peak <= 8192);
    /* Phase B2 (12200..19000): audible 1320 Hz tone */
    int32_t tone_hi_peak = max_abs_sample(&pcm[12200], 6800U);
    assert(tone_hi_peak > 2000 && tone_hi_peak <= 8192);
    /* Phase C tail (19500..23999): exact silence after 2 ms release */
    assert(max_abs_sample(&pcm[19500], 4500U) == 0);

    free(pcm);
    sdl_audio_destroy(audio);
    printf("PASS: test_wav_virtual_clock_sidecar (24000 samples, fsize=%ld, peaks=%d/%d)\n",
           fsize, tone_lo_peak, tone_hi_peak);
}

/* ========================================================================== *
 * 7. MerlinBoard Callback Integration & 32-bit Guest Clock Wraparound        *
 * ========================================================================== */

static void test_merlin_audio_callback_integration(void) {
    MerlinBoard *board = (MerlinBoard *)calloc(1U, sizeof(MerlinBoard));
    assert(board != NULL);
    console_hw_init(&board->console, true);

    Xl1200AudioConfig cfg = {
        .enabled = false,
        .headless = true,
        .muted = false,
        .host_volume = 80U
    };
    Xl1200Audio *audio = sdl_audio_create(&cfg);
    assert(audio != NULL);

    uint32_t fake_clock_us = UINT32_C(0xFFFFFF00);
    sdl_audio_set_clock_source(audio, &fake_clock_us);
    uint64_t g0 = sdl_audio_get_guest_us(audio);
    assert(g0 == UINT64_C(0xFFFFFF00));

    /* Wrap past 2^32 us -> monotonic 64-bit extension */
    fake_clock_us = UINT32_C(0x00000100);
    uint64_t g1 = sdl_audio_get_guest_us(audio);
    assert(g1 == UINT64_C(0x100000100));

    Xl1200AudioCallback cb;
    sdl_audio_fill_callback(audio, &cb);
    merlin_set_audio_callback(board, &cb);

    /* Write VIDEO_CTRL with audio enable (<3>) + high freq (<4>) */
    console_hw_write(&board->console, MERLIN_VIDEO_CTRL_PMA, 0x1AU);

    Xl1200AudioStatus st;
    sdl_audio_get_status(audio, &st);
    assert(st.hw_enabled);
    assert(st.hw_freq_hi);
    assert(st.transition_count >= 1U);

    /* Cold reset must silence audio and notify callback */
    console_hw_reset(&board->console);
    sdl_audio_get_status(audio, &st);
    assert(!st.hw_enabled);
    assert(!st.hw_freq_hi);
    assert(st.slb_volume == XL1200_SLB_VOLUME_DEFAULT);

    merlin_set_audio_callback(board, NULL);
    sdl_audio_destroy(audio);
    free(board);
    printf("PASS: test_merlin_audio_callback_integration\n");
}

int main(void) {
    test_oscillator_frequencies();
    test_envelope_attack_release();
    test_volume_cap_mute_and_silencing();
    test_beep_helper();
    test_sdl_dummy_driver_lifecycle();
    test_wav_virtual_clock_sidecar();
    test_merlin_audio_callback_integration();
    printf("ALL AUDIO TESTS PASSED\n");
    return 0;
}
