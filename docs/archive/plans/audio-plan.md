# XL1200 Console Audio & Beeper Implementation Plan (`sdl_audio.c`)

> **Status: `[DONE]` — Implemented and Verified (Tier 1)** — Core ABI v5 (`IVORY_CORE_ABI_VERSION == 5U`, zero ABI bump). See [`docs/ROADMAP.md`](../ROADMAP.md) for overall sequencing and [`docs/emulator/peripherals-and-backends.md`](../emulator/peripherals-and-backends.md) for the console hardware implementation.

**Target Emulator:** C11 XL1200 Emulator (`emu/`)  
**Reference Sources (local-only developer assets):** `genera-original/sys.sct/i-sys/{audio.lisp,console.lisp,io-register-definitions.lisp}`, `genera-original/sys.sct/sys/console.lisp:145-151`, [`docs/hardware-reference/05-xl1200-workstation-peripherals.md`](../hardware-reference/05-xl1200-workstation-peripherals.md), [`emu/src/merlin/console_hw.c`](../../emu/src/merlin/console_hw.c), [`emu/src/ui/sdl_audio.c`](../../emu/src/ui/sdl_audio.c)

---

## 1. Executive Summary & Authentic Hardware Audit

The Symbolics XL1200 workstation does **not** have a PCM sound card; its console audio is an authentic hardware tone beeper driven through two verified paths in Genera 8.3:

1. **Merlin-II `VIDEO_CTRL` Register (`PMA 0x4402C000`, `genera-original/sys.sct/i-sys/audio.lisp:43-53`, `console.lisp:120-121`)**:
   - Bit `<3>` (`%merlin-audio-enable` / `VIDEO_CTRL_AUDIO_ENABLE = 0x08`): `sys:%beep` writes `1`, sleeps `duration` microseconds (`cl:sleep`), then writes `0` inside `unwind-protect`.
   - Bit `<4>` (`%merlin-audio-frequency` / `VIDEO_CTRL_AUDIO_FREQ = 0x10`): Selects the hardware oscillator frequency (standard ~880–1000 Hz vs alternate pitch).
   - [`emu/src/merlin/console_hw.c`](../../emu/src/merlin/console_hw.c) latches `con->speaker_bit = ((next_ctrl & VIDEO_CTRL_AUDIO_ENABLE) != 0U)` and `VIDEO_CTRL<4>` (`AUDIO_FREQ`), emitting timestamped transitions to the host `sdl_audio.c` synthesizer via `Xl1200AudioCallback`.
2. **SLB Console Commands (`genera-original/sys.sct/i-sys/console.lisp:357-377`, `sys/console.lisp:145-151`)**:
   - `(setf console-real-volume)` transmits `%console-set-volume` (`0x92`) with an inverted 6-bit attenuation value (`0..63`, mapped via `cvt-to-funny-volume`: `(- 63 (round (* 62 volume)))`, where `0`/`1` = loudest and `63` = mute — verified on live FEP 3.30 boot sending `0x92 0x00`) over DUSCC Channel A TX to the Symbolics Console / SLB.
   - `(console-beep shared-imach-console)` invokes `local-console-beep` → `sys:%beep` → `VIDEO_CTRL<3>` (there is no separate SLB beep command).
   - *(Note: `console-audio-exists-p` returns `NIL` on `shared-imach-console`, confirming no DMA PCM playback exists on standard XL1200s.)*

This implementation wires authentic, click-free SDL3 audio playback to these hardware paths while keeping `libivory_core` 100% SDL-free, preserving all frozen ABI sizes (`IVORY_CORE_ABI_VERSION == 5U` with zero bump), and providing GUI mute/volume controls plus an optional virtual-clock `.wav` sidecar for `.y4m` video recordings.

---

## 2. Core vs. Shell Boundary & ABI Invariants

- **Zero Core ABI Bump**: `IVORY_CORE_ABI_VERSION == 5U` is preserved with zero bump; `sizeof(IvoryCpu) == 4096U`, `sizeof(IvoryMem) == 32768U`, `sizeof(MerlinBoard) == 278528U`, and all `ivory_asm_offsets.h` offsets (`BOARD_OFF_DMA_PENDING`, `BOARD_OFF_IRQ_CACHED`) remain unchanged.
- **Zero SDL Dependencies in `libivory_core`**: `console_hw.c` stores an optional host-registered `Xl1200AudioCallback` (`32 B` in `MerlinBoard::_reserved`, leaving `_reserved[1047]`, guarded by `board_cookie` across snapshots) together with `Xl1200Console` pad fields (`audio_flags`, `audio_event_seq`, `audio_guest_us`) and inline `merlin_set_audio_callback()`. `console_hw.c` emits timestamped transitions on `VIDEO_CTRL<3:4>` and SLB `0x92` changes and silences on `console_hw_reset` while preserving the callback binding, with zero hot-path overhead and zero `.data`/`.bss`.
- **`SDL_DECOUPLED` Preserved**: `sdl_audio.c` depends only on SDL3, `ivory_audio.h`, and `ivory_emu.h`, with zero `microui` / `ui_workbench` / `s7` / `emu_script` imports.

```mermaid
flowchart LR
    GUEST["Genera 8.3<br/>(sys:%beep / tv:beep / setf volume)"] -->|"Write 0x4402C000 &lt;3:4&gt;<br/>or SLB TX cmd"| CHW["console_hw.c (Core)<br/>Latch enable, freq_hi, slb_vol<br/>Emit timestamped transition"]
    CHW -->|"SPSC Ring (atomic)"| AUD["sdl_audio.c (Host Shell)<br/>SDL_OpenAudioDeviceStream (48 kHz S16)<br/>Oscillator + 2 ms Cosine Envelope"]
    AUD --> SPK["Host Audio Device<br/>(PulseAudio / PipeWire / WASAPI)"]
    AUD -.->|"Optional when recording .y4m"| WAV["Synchronized .wav Sidecar<br/>(Virtual-Clock Sample Accounting)"]
```

---

## 3. Technical Design

### 3.1 Tone Synthesis & Click-Free Envelope (`emu/src/ui/sdl_audio.c`)
- **Output Format**: `SDL_AUDIO_S16`, `48000 Hz`, mono (`1` channel) opened lazily via `SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, audio_cb, ctx)` when not `--headless` and not `--no-audio`.
- **Oscillator**: Band-limited or soft-clipped square/triangle wave (classic Lisp Machine console chime character, without harsh aliasing):
  - `freq_hi == 0`: `880 Hz` (default XL1200 beep tone).
  - `freq_hi == 1`: `1320 Hz` (alternate `VIDEO_CTRL<4>` pitch).
- **2 ms Raised-Cosine Attack/Release Envelope**: Smoothly ramps gain `0.0 → target_gain` on enable and `target_gain → 0.0` on disable (`96` samples at 48 kHz), fed by lock-free atomics and a 64-slot SPSC transition ring, eliminating speaker pops on short `tv:beep` pulses.
- **Volume Scaling (Authentic Inverted SLB 6-Bit Attenuation)**:
  - In Genera 8.3 (`genera-original/sys.sct/sys/console.lisp:145-151`, `cvt-to-funny-volume`), SLB command `0x92` (`%console-set-volume`) transmits an inverted 6-bit attenuation computed as `(- 63 (round (* 62 volume)))`, where `0` and `1` are loudest (`1.0` gain) and `63` is mute (`0.0` gain) — confirmed on live FEP 3.30 boot, which sends `0x92 0x00`.
  - `slb_gain = clamp((63.0f - (float)slb_vol_6b) / 62.0f, 0.0f, 1.0f)`
  - `effective_gain = muted ? 0.0f : (host_volume_0_100 / 100.0f) * slb_gain * 0.25f` (capped at `-12 dBFS` peak so beeps are pleasant and never clip).
- **Pause / Power-Off / Underrun Safety**:
  - `sdl_audio_set_silenced()` gates playback whenever `con->cpu_paused || dbg->powered_off || cpu->halted`, ramping immediately to `0.0` so pausing mid-beep never latches a stuck continuous tone.
  - Pure-C `sdl_audio_render_samples()` powers both live playback and deterministic unit tests; `sdl_audio_test_beep()` drives the UI/IPC test tone.
  - If no audio device exists (e.g., headless CI, Wine without sound, or `SDL_AUDIODRIVER=dummy`), `sdl_audio_init()` logs a non-fatal notice and silently disables host playback while keeping `.wav` virtual-clock sidecar capture and IPC status active.

### 3.2 Controls, Configuration & CLI
- **CLI**:
  - `--no-audio` — disables SDL3 audio playback.
  - `--audio-volume <0..100>` — sets initial host speaker volume (default `60`).
- **Scheme Config (`(define-machine ...)`) & Primitives**:
  - `:audio #t | #f` (default `#t`), `:audio-volume 60` (round-tripped by Save Config).
  - Primitives: `emu/audio-muted?`, `emu/audio-mute!`, `emu/audio-volume`, `emu/audio-volume!`, `emu/audio-beep`.
- **Workbench UI (`emu/src/ui/ui_workbench.c`)**:
  - `View` menu: `Mute Console Audio` toggle (with `*` checkmark).
  - `Machine Setup` → `Firmware & Memory`: `Console Audio:` presets (`Mute` / `25%` / `60%` / `100%`) + `Test Beep` button.
  - `Video Recording`: `Record Audio Sidecar (.wav)` checkbox.
- **Debug IPC (`emu/src/shell/debug_ctl.c`)**:
  - `audio [on|off|mute|unmute|volume <0..100>|test [ms]|status]`
  - `record start <path> [fps] [audio|no-audio]` (reporting `wav=<path|->` in `record status/stop`)

### 3.3 Optional Video Recording Audio Sidecar (`.wav`)
- When `.y4m` recording is active (`Xl1200VideoRec`), optionally write a companion `<base>.wav` (`48 kHz` 16-bit PCM) driven by the **guest virtual microsecond clock** (`cur_clock_us`) so audio stays frame-exact with the `.y4m` virtual FPS even if the host pauses or runs faster/slower than real time!
- Show the combined `ffmpeg -i out.y4m -i out.wav -c:v libx264 -c:a aac out.mp4` hint in the `Video Recording` workbench window when audio sidecar is enabled.

---

## 4. Phased Implementation & Verification Gates

| Phase | Deliverables | Verification & Gate Criteria |
| :--- | :--- | :--- |
| **Phase 1: Core Event Hook & SDL3 Beep Synth `[DONE]`** | Added `Xl1200AudioCallback` in `console_hw.c` (preserving `IVORY_CORE_ABI_VERSION == 5U`); implemented `emu/src/ui/sdl_audio.c` (`SDL_OpenAudioDeviceStream`, 880/1320 Hz oscillator, 2 ms cosine ramp, 64-slot SPSC ring, pause/halt silence); wired `--no-audio` & `--audio-volume` in `main.c`. | `emu/tests/test_audio.c` & `emu/tests/test_console.c`: verified 880/1320 Hz pitch, 2 ms envelope, inverted SLB attenuation (`0`/`1` = full scale, `63` = mute), `-12 dBFS` cap, pause/halt silence, and `SDL_AUDIODRIVER=dummy` on Linux & Wine. |
| **Phase 2: SLB Volume, Config & Workbench UI `[DONE]`** | Decoded SLB `0x92` (`%console-set-volume`) in `console_hw.c`; added `:audio` / `:audio-volume` + `emu/audio-*` primitives in `emu_script.c`; added `View -> Mute Console Audio`, `Machine Setup` volume presets + `Test Beep`, and `debug_ctl` `audio` IPC command. | `test_s7_config`, `test_debug_ctl`, `test_ui_workbench`, and live `fep330` ROM boot verified (`0x92 0x00` SLB volume transition). |
| **Phase 3: `.y4m` Synchronized `.wav` Sidecar `[DONE]`** | Virtual-clock RIFF/WAVE 48 kHz S16 mono writer (`sdl_audio_wav_{start,advance,stop}`, `sdl_audio_derive_wav_path`) synced to `video_rec_start`/`maybe_capture`/`stop` + checkbox in `Video Recording` window + `record start ... audio` IPC option. | `test_audio.c`, `test_console.c`, and `test_debug_ctl.c`: verified valid RIFF/WAVE header and exact sample count across pause/resume matching `frames_written / fps * 48000`. |

---

## 5. File Impact Summary

| File | Action | Purpose |
| :--- | :---: | :--- |
| `emu/include/ivory_emu.h`, `emu/src/merlin/console_hw.c` | Done | Timestamped `VIDEO_CTRL<3:4>` + SLB `0x92` audio callback hook (`IVORY_CORE_ABI_VERSION == 5U`, zero `MerlinBoard` growth) |
| `emu/include/ivory_audio.h`, `emu/src/ui/sdl_audio.c` | Done | SDL3 audio stream synthesizer, 2 ms cosine envelope, inverted SLB attenuation, silence gating, virtual-clock `.wav` sidecar writer |
| `emu/src/shell/main.c`, `emu/src/ui/sdl_console.c`, `emu/src/shell/emu_script.c`, `emu/src/shell/debug_ctl.c` | Done | `--no-audio` / `--audio-volume`, `:audio` config & Scheme primitives, `audio` & `record ... audio` IPC, `.y4m`+`.wav` capture wiring |
| `emu/include/ivory_ui.h`, `emu/src/ui/ui_workbench.c` | Done | `View -> Mute Console Audio`, `Machine Setup` volume presets + `Test Beep`, `Video Recording` `.wav` sidecar checkbox |
| `emu/tests/test_audio.c`, `test_console.c`, `test_s7_config.c`, `test_debug_ctl.c`, `test_ui_workbench.c`, `emu/Makefile` | Done | Audio synth, SLB attenuation, `.wav` sidecar, config/IPC/UI tests & Linux/MinGW build wiring (`SHELL_SRCS`) |
