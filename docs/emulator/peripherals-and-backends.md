# C11 Emulator Peripherals & Host Backends

This document describes the from-scratch ISO C11 implementation of the Symbolics XL1200 / Merlin-II motherboard peripherals, host I/O backends, firmware loaders, and disk/tape tooling in `emu/`.

- **Architectural Context**: See [`docs/emulator/README.md`](./README.md) for overall emulator layout, [`docs/emulator/core-and-acceleration.md`](./core-and-acceleration.md) for the CPU/MMU/x86-64-v3 ASM & W^X JIT core, and [`docs/emulator/gui-scripting-and-debug.md`](./gui-scripting-and-debug.md) for the SDL3 GUI, s7 scripting, and debug IPC.
- **Hardware Specifications**: See [Hardware Reference Volume 4](../hardware-reference/04-merlin-ii-core-and-vmebus.md) (Merlin-II core, PIT, interrupts, VMEbus), [Volume 5](../hardware-reference/05-xl1200-workstation-peripherals.md) (XL1200 peripherals), [Volume 7](../hardware-reference/07-vme-color-graphics.md) (VME color graphics), and [FrameThrower Architecture & Pipelines](../framethrower-architecture-and-pipelines.md).

---

## 1. Core vs. Shell Boundary

To keep `libivory_core.so` hot-reloadable and portable across Linux, macOS, and Windows (MinGW-w64), the peripheral stack enforces a strict split between **pure ISO C11 core devices** (compiled into `libivory_core.so`) and **OS-specific host backends & loaders** (compiled into the `ivory-xl1200` shell and wired via callback structs):

| Layer | Source Files | Responsibility |
| :--- | :--- | :--- |
| **Core Devices (`libivory_core.so` / `.dll`)** | [`merlin.c`](../../emu/src/merlin/merlin.c), [`merlin_io_board.c`](../../emu/src/merlin/merlin_io_board.c), [`esdi_dp8466.c`](../../emu/src/merlin/esdi_dp8466.c), [`vme_bus.c`](../../emu/src/vme/vme_bus.c), [`vme_univision.c`](../../emu/src/vme/vme_univision.c), [`vme_framethrower.c`](../../emu/src/ft/vme_framethrower.c) + `ft/*.c`, [`vme_ivpv.c`](../../emu/src/vme/vme_ivpv.c), [`vme_ivfb.c`](../../emu/src/vme/vme_ivfb.c), [`nvram_mk48t02.c`](../../emu/src/merlin/nvram_mk48t02.c), [`scsi_wd33c93.c`](../../emu/src/merlin/scsi_wd33c93.c), [`eth_82586.c`](../../emu/src/merlin/eth_82586.c), [`console_hw.c`](../../emu/src/merlin/console_hw.c) | Bus decode, 82C54 PIT, 1–3 I/O boards, DP8466 ESDI, VMEbus/VIC068 bridge + slave buffer + expansion cards (Univision, FrameThrower LLE/FPU/AVP, `IVPV`, `IVFB`), MK48T02 NVRAM/TOD, WD33C93A SCSI-2 + streaming 64-bit disk/CD/tape I/O, Intel 82586 DMA/descriptor engine, DUSCC (incl. sync HDLC/modem) + 8237A + VRAM + SLB protocol. Zero platform networking or GUI headers. |
| **Host Backends & Loader (`ivory-xl1200` shell)** | [`eth_slirp.c`](../../emu/src/net/eth_slirp.c), [`eth_tap_linux.c`](../../emu/src/net/eth_tap_linux.c), [`eth_tap_win.c`](../../emu/src/net/eth_tap_win.c), [`eth_chaos_udp.c`](../../emu/src/net/eth_chaos_udp.c), [`eth_mux.c`](../../emu/src/net/eth_mux.c), [`eth_pcap.c`](../../emu/src/net/eth_pcap.c), [`serial_host.c`](../../emu/src/shell/serial_host.c), [`pv_rpc_host.c`](../../emu/src/shell/pv_rpc_host.c), [`video_in.c`](../../emu/src/shell/video_in.c), [`sdl_audio.c`](../../emu/src/ui/sdl_audio.c), [`loader.c`](../../emu/src/shell/loader.c) | User-mode `libslirp` NAT, Linux/Windows TAP, Chaosnet UDP (`CHUDP`/`cbridge`), EtherType mux, dynamic `libpcap`/Npcap (across IO0/IO1/IO2), portable 7-channel serial transports (physical `dev:`, POSIX `pty:`, TCP/pipe/file/script, sync HDLC/modem), `IVPV` host RPC/`HOST:` DMA/sidecar engine, live FrameThrower AVP video I/O, SDL3 console beeper + `.wav` sidecar, and `"IFEP prom"` split/combined Boot PROM loading. |
| **Standalone Media Tool** | [`fep_convert.c`](../../emu/src/shell/fep_convert.c) ([`ivory_fep_tools.h`](../../emu/include/ivory_fep_tools.h)) | `ivory-fep-convert` CLI & shared library functions for MacIvory→XL1200 FEPFS conversion, blank/FEPFS disk creation, SIMH `.tap` creation, and image inspection. |

---

## 2. Merlin-II Motherboard Hub ([`emu/src/merlin/merlin.c`](../../emu/src/merlin/merlin.c))

`MerlinBoard` (declared in [`emu/include/ivory_emu.h`](../../emu/include/ivory_emu.h)) owns the C-Bus core registers, 82C54 PIT, MK48T02 NVRAM, I/O Board 0 64-KWord DMA SRAM, WD33C93A SCSI controller, DP8466 ESDI disk controller ([`esdi_dp8466.c`](../../emu/src/merlin/esdi_dp8466.c)), Intel 82586 Ethernet controller, optional expansion I/O Boards 1–2 ([`merlin_io_board.c`](../../emu/src/merlin/merlin_io_board.c), supporting up to 3 total I/O boards), and VIC068/VMEbus register storage (including the VME Slave Buffer), and dispatches console/serial/VRAM traffic to `Xl1200Console`.

### 2.1 Bus Dispatch & Lifecycle API

- **`merlin_init` / `merlin_reset`**: Resets all sub-devices, initializes `MERLIN_CACHE_CTRL_PMA` (`0x0A000004`) to `2` (enabled), `MERLIN_VME_TIMEOUT_PMA` (`0x0A000008`, `board->vme_timeout`, VME Timeout / Board ECO register) to `MERLIN_ECO_DEFAULT` (`0xFFF5FFF1` — Main=`0x1`, Mem0..2=`0xF` absent or `0x1` when populated via `--ram-mw`, IO0=`0x5`), builds the 32-byte I/O Board 0 ID ROM (with rotated-byte checksum), populates MK48T02 cookies & MAC, initializes the shared `VmeBus`, and clears pending interrupts.
- **`merlin_set_identity(MerlinBoard *, const MerlinIdentityConfig *)`**: Configures board serial number, Ethernet MAC address, monitor type (`0` = Philips, `1` = Sony), manufacturing date (days since `1982-01-01`), and Main/IO0 ECO nibbles, automatically regenerating the I/O Board 0 ID ROM checksum, MK48T02 MAC copy (`+0x20`), and `eth.ia_addr`.
- **`merlin_io_read` / `merlin_io_write`**: Routes all Merlin-II PMAs (`0x08000000` PIT, `0x09000000` MK48T02, `0x0A000000..0x0A00000F` C-Bus core, `0x40000000..0x4000FFFF` IO0 SRAM, `0x44014000..0x4402D001` IO0 MMIO, `0x48000000..0x4807FFFF` VRAM, `0x80000000..0x8003FFFF` VME Slave Buffer BERR, `0x88000000..0x880002FF` + shuffled `0x98/0xA8/0xB8_000080` Polled VME/VIC068; direct VME master `0xC0000000..0xFFFFFFFF` routes directly from `mem.c` to `vme_bus.c`). Returns `IVORY_ERR_BUS_FAULT` for unpopulated I/O Board 1 (`0x50000000..0x5FFFFFFF`) and unmapped MMIO addresses.

### 2.2 Performance, Non-Syncing Memory Paths & Timer-Horizon Optimizations

- **Event-Driven DMA (`dma_service_pending`) & Idle Serial Pacing**: `merlin_tick()` skips SCSI and console 8237A DMA scans on ticks where neither controller has armed transfers, gates `pit_sync_mirror()` on armed/state transitions, skips `duscc_update_irqs()` when no bytes were polled, and divides idle `serial_cb.poll_rx_byte` polling to `64 µs` while keeping active bursts and `--serial-b script` latency at `0 µs`.
- **Cached Interrupt State (`irq_active_cached`)**: Recomputed only when `int_pending` or `int_enable` changes; `merlin_high_prio_irq_asserted()` and `merlin_low_prio_irq_asserted()` mask `board->irq_active_cached` directly in the CPU loop.
- **Non-Syncing Memory Fast Paths (`io_sram`, Monochrome VRAM & VME VRAM)**: `cpu_pma_needs_mmio_sync()` (`emu/src/cpu/cpu.c`) classifies pure memory arrays — main/expansion RAM, Boot PROM/comm, I/O Board 0 SRAM (`0x40000000..0x4000FFFF`), on-board 1bpp monochrome VRAM (`0x48000000..0x4807FFFF`), and VME cards' `is_nosync_vram` linear VRAM/DP apertures — as non-side-effecting. `BLOCK-*`, `MEMORY-*`, and Lisp accesses targeting these ranges bypass `merlin_tick()` timer flushes and ASM/JIT slow-trampoline exits, while control/register MMIO (`0x08000000..0x0FFFFFFF`, `0x40010000..0x47FFFFFF`, and non-VRAM VME registers) remains strictly synchronized.
- **Idle Timer Prediction & Mode-0 Timer Horizon Optimization**: `merlin_us_until_next_timer_irq()` computes the exact microsecond horizon until the next enabled 82C54 Counter 2 (`10 MHz`), cascaded Counter 1→0 (`1 MHz`), or C-Bus interval timer IRQ, allowing the shell to sleep cleanly during Genera idle loops instead of busy-spinning. In active execution, `cpu_compute_horizon_us()` caps deterministic batches at `1,024 µs` (`256 µs` when VME/Ethernet polling is active) and honors 82C54 Mode-0/1/4/5 latch semantics: once a Mode-0/1/4/5 channel's `OUT` is already HIGH (as used by Genera's periodic and interval timers), `OUT` remains asserted until reprogrammed via MMIO (which flushes timers), so only still-counting channels bound the batch horizon; periodic Modes 2/3 retain a `1 µs` bound because they can toggle `OUT` `1 → 0` autonomously.
- **Run-Light Activity Latch**: Tracks `MERLIN_LEDS_PMA` (`0x0A000000`) specifically on `U1` bit `0x02` (process activity, ignoring the 2 Hz `U0` heartbeat bit `0x01`) for accurate GUI status-bar activity indication.

---

## 3. Mostek MK48T02 NVRAM & BCD TOD Clock ([`emu/src/merlin/nvram_mk48t02.c`](../../emu/src/merlin/nvram_mk48t02.c))

`Mk48t02Nvram` emulates the 2,048-byte battery-backed Timekeeper at `0x09000000..0x090007FF`:
- **NVRAM Persistence**: `nvram_mk48t02_load_file()` and `nvram_mk48t02_save_file()` load/persist the exact 2,048-byte image (`MK48T02_SIZE_BYTES`). `nvram_mk48t02_init()` seeds Merlin cookies `0x55, 0xAA, 1, 16` at `+1..+4` and the 6-byte Symbolics MAC (`08:00:05:00:00:01` default) at `+0x20..+0x25`.
- **BCD TOD Latching (`0x7F8..0x7FF`)**: Implements the full `READ<6>` freeze latch (`read_latch[8]`) and `WRITE<7>` commit latch (`write_latch[8]`), `STOP<7>` oscillator halt in Seconds, `START<7>` in Hours, and a C11-portable `civil_utc_to_epoch()` converter (avoiding non-standard `timegm()`) that maintains `time_offset_sec` relative to the host UTC clock so guest clock adjustments persist smoothly.

---

## 4. WD33C93A SCSI Controller & Streaming Media ([`emu/src/merlin/scsi_wd33c93.c`](../../emu/src/merlin/scsi_wd33c93.c))

`Wd33c93Scsi` implements a multi-target SCSI bus (targets `0..6`, initiator ID `7`) without ever loading whole disk images into RAM:

### 4.1 64-Bit Streaming I/O & Fast Ring DMA

- **64-Bit Positional I/O**: Uses [`emu/include/emu_io.h`](../../emu/include/emu_io.h) (`pread`/`pwrite` on POSIX; 64-bit `OVERLAPPED` `ReadFile`/`WriteFile` or `_fseeki64` on Windows) so multi-gigabyte FEPFS images (>4 GiB) work cleanly across Linux, macOS, and Windows.
- **4-KWord Segment-Contiguous 32-Bit DMA Fast Loops**: Transfers pack/unpack 4 bytes per `DTP-FIXNUM` word in bulk across contiguous segments of the 32-KiB I/O Board 0 SRAM ring (`0x40005000..0x40006FFF`), checking wrap, trigger (`0x4401B000`), and overrun (`0x4401A800`) boundaries at segment granularity.

### 4.2 Target Attachment & Multi-Chunk Phase `0x45` Continuation

- **Target APIs**:
  - `scsi_wd33c93_attach_disk(scsi, target_id, path, read_only)` — 1,280-byte sector FEPFS/LMFS hard disks.
  - `scsi_wd33c93_attach_cdrom(scsi, target_id, path)` — 2,048-byte sector read-only ISO-9660 images.
  - `scsi_wd33c93_attach_tape(scsi, target_id, path, read_only)` — Variable-record SIMH `.tap` sequential tape drives.
  - `scsi_wd33c93_detach_target(scsi, target_id)` — Live media detach/swap support.
- **Multi-Chunk DMA Continuation**: Transfers exceeding 32 KiB pause with **`CMD_PHASE = 0x46`** and **`SCSI_STATUS = 0x49`** (Data-In) or **`0x48`** (Data-Out); Genera drains/refills SRAM, writes **`CMD_PHASE = 0x45`**, and resumes via `Select-and-Transfer`. The active SCSI target ID is latched in `WD_REG_INT_ACTIVE_TARGET` (`0x1D`, isolated from guest register writes). On reconnect, `wd_try_continue_dma_phase()` runs **before** `DEST_ID` target lookup, handling Genera's `scsi-transfer-reconnect` zeroing of `DEST_ID<2:0>`.

---

## 5. Intel 82586 Ethernet & Host Networking Backends

### 5.1 Core Controller ([`emu/src/merlin/eth_82586.c`](../../emu/src/merlin/eth_82586.c))

`Eth82586` is a pure ISO C11 implementation (zero OS headers, zero mutable statics) driven by `0x44016000 <7:5>` and sharing `MerlinBoard.io0_sram`:
- **Full Descriptor Pipeline**: Parses `SCP` (default byte address `0x01FFF4`) → `ISCP` → `SCB` → `CBL` (`NOP`, `IA-SETUP`, `CONFIGURE`, `MC-SETUP`, `TRANSMIT` with chained `TBD`s, `TDR`, `DUMP` 170B, `DIAGNOSE`) and `RFA` (`RFD`/`RBD` chains).
- **Address Filtering & Loopback**: Implements unicast (`IA`), broadcast, 64-bit Ethernet CRC-32 multicast hash filtering, promiscuous mode, and internal/external loopback (`ETH_82586_CTRL_INHIBIT_LOOPBACK` + `CONFIGURE` byte 3).
- **Host Callback Bridge (`EthHostCallbacks`)**: All wire TX/RX goes exclusively through `on_tx_frame(ctx, frame, len)` and `poll_rx_frame(ctx, dst, cap)`.

### 5.2 User-Mode NAT Backend ([`emu/src/net/eth_slirp.c`](../../emu/src/net/eth_slirp.c))

- Wraps `libslirp` inside the shell (compiled when `HAVE_LIBSLIRP` is enabled), providing zero-privilege TCP/UDP/ICMP NAT networking for Genera (e.g., Chaos-over-IP, Telnet, FTP, DNS) without root or TAP configuration.
- Portable across POSIX (`poll`) and Windows/MinGW-w64 (`Winsock2` + `WSAPoll`, omitting `POLLPRI` which triggers `WSAEINVAL` on Windows).
- Uses an `EmuMutex`-guarded 64-slot RX ring (`2,048` bytes/frame) and up to 16 `libslirp` monotonic timers backed by `emu_mono_ns()`.

### 5.3 Linux/Windows TAP, `AF_PACKET`, Dynamic PCAP/Npcap & Chaosnet UDP (`CHUDP` + `eth_mux`)

- **Linux TAP & `AF_PACKET` ([`eth_tap_linux.c`](../../emu/src/net/eth_tap_linux.c))**: Opens `/dev/net/tun` (`IFF_TAP | IFF_NO_PI`, including pre-existing user-owned persistent TAPs) or raw `AF_PACKET` / `SOCK_RAW` (`ETH_P_ALL`) bound to a `veth` or host NIC, filtering out `PACKET_OUTGOING` echoes on RX.
- **Windows TAP ([`eth_tap_win.c`](../../emu/src/net/eth_tap_win.c))**: Native TAP-Windows6 adapter attachment on Windows hosts.
- **Dynamic `libpcap` / Npcap ([`eth_pcap.c`](../../emu/src/net/eth_pcap.c))**: Dynamically loads `libpcap.so` (Linux) or `wpcap.dll` (Windows Npcap) via `emu_dlopen` so there is no mandatory runtime DLL dependency.
- **Chaosnet UDP (`CHUDP`) & EtherType Mux ([`eth_chaos_udp.c`](../../emu/src/net/eth_chaos_udp.c), [`eth_mux.c`](../../emu/src/net/eth_mux.c))**: Connects EtherType `0x0804` Chaosnet frames to an external `cbridge` or [`tools/gns/`](../../tools/gns/) server over UDP (default port `42042`), and optionally multiplexes IPv4/ARP (`0x0800`/`0x0806` → `libslirp`) with Chaosnet (`0x0804` → `CHUDP`) in a single zero-privilege hybrid interface.
- **Secondary I/O Board Ethernet (`--eth1`, `--eth2`)**: Expansion I/O Boards 1 and 2 (`--io-boards 2|3`, or implied by `--eth1`/`--eth2`) each expose an independent Intel 82586 NIC wired to the same `EthHostCallbacks` backend set (`none`, `user`, `tap:<if>`, `veth:<if>`, `pcap:<if>`, `chaos:<host:port>`, `user+chaos:<host:port>`) with optional per-board MAC overrides (`--eth1-mac`, `--eth2-mac`; `s7` `:eth1`, `:eth1-mac`, `:eth2`, `:eth2-mac`), configurable live from `Machine Setup -> Net & Serial`.

---

## 6. Console, DUSCC/8237A Serial & Host Serial Backends

### 6.1 Console Hardware ([`emu/src/merlin/console_hw.c`](../../emu/src/merlin/console_hw.c))

`Xl1200Console` implements:
- **Monochrome VRAM (`0x48000000..0x4807FFFF`)**: 512 KWords (`1152×880` visible, 64-word stride, LSB-leftmost; classified as non-syncing memory in `cpu_pma_needs_mmio_sync()` so framebuffer blits stay off the timer-sync slow path), `VIDEO_VPOS` (`0x44024000`), `VIDEO_CTRL` (`0x4402C000`, BOW/WOB polarity, enable, forced black, audio enable `<3>` and pitch `<4>`), and Signetics SCN2674 AVDC (`0x4402D000..1`). Default GUI overscan crop trims to `1024×846` at `(61, 18)` (`1024×874` with the 28 px LED bezel), matching Genera's `tv:main-screen` and `tv:who-line-screen`.
- **Signetics SCN26562/68562 DUSCC** (`0x44017000/7100`) and **Intel 8237A 4-Channel DMAC** (`0x44017200/7300`), plus `MERLIN_SERIAL_CTRL_PMA` (`0x44014800`). Emulates both asynchronous framing (decoded baud rate, data bits, parity, stop bits, break, auto-echo, CTS-gated TX, TX/RX enable) and synchronous protocols (COP character-oriented modes, BOP/HDLC framing with secondary address filtering, loop mode, FCS-to-FIFO, abort, and the on-chip Counter/Timer). Expansion I/O Boards 1 and 2 (`merlin_io_board.c`) each carry their own DUSCC + 8237A pair.
- **SLB Keyboard/Mouse/Brightness Serializer & Console Ch. 2**: `slb_enqueue_wire_bytes()` encodes 16-bit SLB logical events into authentic 1-byte (`MOUSE-SWITCH`, `MOUSE-MOVE`, `SERIAL-WINDOW`) and 2-byte (`KEY-DOWN`, `KEY-UP`, `ALL-KEYS-UP`, `STATUS`, `SERIAL-IN`) wire frames onto DUSCC Channel A RX / DMAC Channel 0, and decodes host-bound `0x92` (`%CONSOLE-SET-VOLUME`, 6-bit attenuation), brightness, and Console SLB Serial Ch. 2 (`--serial-console`) traffic.
- **Serial Host Callback Interface**: Routes TX bytes, RX polling, live modem status (`ICTSR<3:0>`: DCD/CTS/DSR), line-parameter updates (`on_line_params`), async Break, and sync Abort through `Xl1200SerialCallbacks` / `Xl1200SerialExtCallbacks` across all 7 channels (IO0 Ch.A/Ch.B, Console SLB Ch. 2, IO1 Ch.A/Ch.B, IO2 Ch.A/Ch.B).

### 6.2 Portable 7-Channel Host Serial Backend ([`emu/include/ivory_serial_host.h`](../../emu/include/ivory_serial_host.h), [`emu/src/shell/serial_host.c`](../../emu/src/shell/serial_host.c))

`Xl1200SerialHost` bridges `console_hw.c` and `merlin_io_board.c` (called from `emu_thread`) to Main-Thread non-blocking host I/O via lock-free 16,384-byte SPSC rings (`XL1200_SERIAL_RING_SIZE = 16384U`, `Xl1200SerialRing` `tx_ring`/`rx_ring`) and `emu_ipc.h`. All 7 channels (`XL1200_SERIAL_NUM_CHANNELS = 7`: IO0 Ch.A/Ch.B, Console SLB Ch. 2, IO1 Ch.A/Ch.B, IO2 Ch.A/Ch.B) are configured independently via `--serial-a`, `--serial-b`, `--serial-console`, `--serial-io1-a`, `--serial-io1-b`, `--serial-io2-a`, `--serial-io2-b` (or `s7` `:serial-a` .. `:serial-io2-b`, or live in `Machine Setup -> Net & Serial`):

| Spec | Mode (`Xl1200SerialMode`) | Platform Support & Behavior |
| :--- | :--- | :--- |
| `none` | `SERIAL_MODE_NONE` | Channel disconnected (default; Ch.A remains driven by GUI/SLB console). |
| `terminal` | `SERIAL_MODE_TERMINAL` | Interactive built-in `Serial Console` workbench window. |
| `script` | `SERIAL_MODE_SCRIPT` | In-process ring-buffer mode accessed directly from `s7` scripts via `serial_host_script_read()` / `serial_host_script_write()` (`emu/serial-read`, `emu/serial-write`, `emu/wait-serial-text`). |
| `tcp-listen:<[a]:port>` | `SERIAL_MODE_TCP_LISTEN` | Dual-stack IPv4/IPv6 non-blocking single-client TCP listener (auto-reaccepts on disconnect); portable across POSIX and Win32 Winsock2. |
| `tcp:<[a]:port>` | `SERIAL_MODE_TCP_CONNECT` | Non-blocking outbound TCP client with automatic reconnect inside `serial_host_poll()`. |
| `pipe:<name_or_path>` | `SERIAL_MODE_PIPE` | Native Win32 Named Pipe (`\\.\pipe\...`) on Windows or POSIX `AF_UNIX` local server socket on Linux/macOS. |
| `file:<path>` | `SERIAL_MODE_FILE` | Append-only TX capture file for logging guest serial output. |
| `dev:<path>[,baud[,8N1]]` | `SERIAL_MODE_DEVICE` | Physical host serial port (`/dev/ttyUSB0`, `COM3`, etc.) via POSIX `termios`/`ioctl` or Win32 `DCB`/`SetCommState`/`GetCommModemStatus`, propagating guest baud/framing/break and live hardware modem lines. |
| `pty:[symlink]` | `SERIAL_MODE_PTY` | POSIX pseudo-terminal (`/dev/pts/N`) with optional stable symlink path (e.g. `pty:/tmp/xl1200-tty`) so external tools like `screen`, `minicom`, or `socat` can attach directly. |
| `hdlc-tcp-listen:<[a]:p>` / `hdlc-tcp:<[a]:p>` / `hdlc-udp:<l:r>` | `SERIAL_MODE_HDLC_*` | Frame-oriented synchronous HDLC/BOP/COP transports over TCP or UDP. |

Live modem status (`XL1200_SERIAL_MODEM_DCD`, `CTS`, `DSR` in atomic `modem_bits`) reflects active peer or physical serial port state, and `Serial Console` displays active `DEV`/`PTY` badges, slave PTY paths, and decoded line parameters (`baud`, framing, protocol). Public Main-Thread API: `serial_host_init()`, `serial_host_destroy()`, `serial_host_configure()`, `serial_host_poll()`, `serial_host_fill_callbacks()`, `serial_host_script_read()`, `serial_host_script_write()`, and `serial_host_get_status()` (covered by `emu/tests/test_serial_host.c` and `emu/tests/test_serial_sync_and_slb.c`).

---

## 7. Shared Merlin-II VMEbus & Expansion Cards

### 7.1 VMEbus & Cypress VIC068 Bridge ([`emu/src/vme/vme_bus.c`](../../emu/src/vme/vme_bus.c))
`VmeBus` implements the shared Merlin-II VMEbus and Cypress VIC068A bridge inside `libivory_core` with zero writable static globals:
- **8-Slot Card Registry & Fast Bus Masks**: Up to `VME_MAX_DEVICES` (8) cards attach via `vme_bus_register()` with A16/A24/A32 address-space masks, base/size windows, and `VmeDeviceOps` callbacks (`read`, `write`, `tick`, `reset`, `destroy`, `pending_irq_mask`, `ack_irq`, `get_display_info`, `render_rgba`, and optional `is_nosync_vram`). `irq_slot_mask` and `tick_slot_mask` give `vme_bus_pending_merlin_irqs()` and `vme_bus_tick()` O(1) fast returns when no IRQ-capable or ticked cards are present.
- **Non-Syncing VRAM Query (`VmeDeviceOps::is_nosync_vram`)**: Cards with pure linear framebuffer or drawing-processor VRAM apertures implement `is_nosync_vram(ctx, vme_addr)`, queried through `vme_bus_is_nosync_vram()` and `vme_bus_direct_pma_is_nosync_vram()` from `cpu_pma_needs_mmio_sync()`. Direct VME writes/reads inside these VRAM windows avoid unnecessary timer flushes and ASM/JIT exits, while control, cursor, doorbell, and IRQ registers continue to force full MMIO synchronization.
- **Direct & Polled Windows + 4 Shuffle Modes**: Supports both the Direct VMEbus Master Window (`PMA 0xC0000000..0xFFFFFFFF`, selected by `direct_am.addr<1:0>`) and VIC068 polled transactions (`0x88000000..0x880002FF` + shuffled `0x98/0xA8/0xB8_000080`), implementing all four Merlin-II 32-bit hardware shuffle modes (`VME_SHUFFLE_NONE`, `VME_SHUFFLE_BYTES`, `VME_SHUFFLE_NIBBLES`, `VME_SHUFFLE_BITS` via `vme_bus_shuffle32()`). (`0x80000000..0x8003FFFF` is the Merlin-II VME Slave Buffer and raises BERR when absent.)
- **BERR, IRQ1–7 & IACK**: Unmapped VME addresses assert VIC068 `BESR` bus errors (`BERR`). Cards raise VME IRQ1–7 lines routed through VIC068 `ICR1..ICR7` masks and release-on-acknowledge (`IACK`) vector readback (vector `0x5F` is reserved/forbidden).
- **Hot-Reload & Snapshots**: `vme_bus_rebind_ops()` restores stateless card `VmeDeviceOps` pointers across `dlopen`/`LoadLibraryA` core reloads; `.snap` v2 archives serialize every attached card inside `VME0` chunks.

### 7.2 Univision UDC-3400 Color Graphics Board ([`emu/src/vme/vme_univision.c`](../../emu/src/vme/vme_univision.c))
- **Address & CLI/Config**: Default VME A32 base `0x90000000` (16 MiB window, IRQ4 vector `0x90`); enabled via `--color univision[:<hex>]` or `--vme-univision` (`--univision-size <WxH>`, default `1280×1024`; `s7` `:color :univision`, `:univision-size '(w h)`).
- **Hardware Model**: Board ID `0xC000`, 3× Brooktree Bt458 RAMDACs (`256`-entry RGB palettes + overlay palettes + blink/read masks), 2× 256 KiB 1bpp overlays (`+0x100000`, `+0x140000`), 512 KiB display-list SRAM (`+0x180000`), 8 MiB main framebuffer (`+0x800000`, 8bpp indexed or 24/32bpp truecolor), full Intel 82786 Graphics Processor (GP) & Display Processor (DP) command/display-list engine, and 60 Hz VBLANK interrupts.

### 7.3 Symbolics FrameThrower Color Board ([`emu/src/ft/vme_framethrower.c`](../../emu/src/ft/vme_framethrower.c), [`ft_asq_lle.c`](../../emu/src/ft/ft_asq_lle.c), [`ft_asq_jit_emit.c`](../../emu/src/ft/ft_asq_jit_emit.c), [`ft_asq_jit_arena.c`](../../emu/src/ft/ft_asq_jit_arena.c), [`ft_dp_simd.c`](../../emu/src/ft/ft_dp_simd.c), [`ft_fpu_34082.c`](../../emu/src/ft/ft_fpu_34082.c), [`ft_fpu_jit_x64.inc`](../../emu/src/ft/ft_fpu_jit_x64.inc), [`ft_avp.c`](../../emu/src/ft/ft_avp.c), [`video_in.c`](../../emu/src/shell/video_in.c), [`ft_snapshot.c`](../../emu/src/ft/ft_snapshot.c), [`emu/include/ivory_framethrower.h`](../../emu/include/ivory_framethrower.h))
- **Address & Board Topologies (`--framethrower-boards <auto|1|4>`)**: Configurable **4-board (`:FOUR-BOARD`, 4 × 8 MiB = 32 MiB planar per-board VRAM in slots `0..3`, `MAIN-CONTROL.BABY-BACKPLANE = 1`, per-board 10-bit RAMDACs/scratchpads/microcode banks/8× DPs, global broadcast `+0x00700000`)** or **1-board (`:SINGLE-BOARD`, slot `0`, 8 MiB VRAM, 8bpp unfolded / 32bpp folded)** Photon Rev 2 (`512 MiB` window = 8× 64 MiB mode segments, IRQ4 vector `0x91`).
  - Secondary dual-head mode (`--color framethrower[:<base>][:1b|:4b]`, default base `0x20000000`) defaults to **4-board (`:FOUR-BOARD`)**.
  - Primary CCU console mode (`--color framethrower --color-primary`, base **`0x00000000`**, moving the top menu bar and passive LED bezel onto the FrameThrower window and hiding the B&W window by default) defaults to **1-board (`:SINGLE-BOARD`)** because Genera 8.3's `framethrower-ccu-console` hardcodes 8bpp on Color load while `FT:SPAN-FOR-WIDTH`/`FT:INITIALIZE-FRAMEBUFFER` rejects 8bpp on multi-board systems. Override explicitly via `:1b`/`:4b`, `--framethrower-boards <auto|1|4>`, `.scm` `:framethrower-boards`, or the Machine Setup UI toggle.
  - **S-Graphics / S-Geometry dual-head requirement**: S-Geometry (and the wider S-Graphics suite in Genera 8.1.1's `animation-mac-6-2*.ilod`) assumes a **1-bit monochrome (`ART-1B`) primary console** for its editor frame (`3D::TEMP-SHEET` and `3D::OVERLAY-SHEET` are hardcoded `ART-1B` arrays blitted directly to `TV:SCREEN-ARRAY`) and a **separate color screen** for `Output → Shade / Render`. Running S-Geometry on an 8-bit `--color-primary` CCU console (`MANAGED-PHOTON-FB-SCREEN`) causes raw `ART-1B`→`ART-8B` `BITBLT` 1:8 horizontal squashing + 128-pixel tiling in the View Window, `TV:SHEET-GET-LOCK` traps on `Camera → Overlays`, and blank white 8-bit `Geometry Color Window` output. Run S-Graphics in secondary dual-head mode (monochrome console primary + `--color framethrower --framethrower-boards 4 --framethrower-fpu`).
- **Execution Model (`--framethrower-fpu`, `--framethrower-strict`)**:
  - **Always-LLE (`ft_asq_lle.c`, `ft_asq_jit_emit.c`, `ft_asq_jit_arena.c`, `ft_dp_simd.c`)**: Legacy HLE (`ft_hle.c`), chunky VRAM layout, and switchover logs have been retired; `--framethrower-mode hle` / `:hle` log a deprecation warning and map to `FT_MODE_AUTO` (56-bit ASQ LLE). Independent per-board Weitek `XL-8136` PSU (branch delay slots, `ovneut`/`revneut`, 32-deep stack) + `XL-8137` 32-bit IPU (`mul`/`div` `.am`/`.al` steps) + `PHOTON ASQ` ASIC (dual `CA<31>`-indexed 3-word read FIFOs, Diff Engine, Address Gen, DP Addr Gen, Pixel Pipe, `uNO-PREEMPT`) + 8× `L1A3686` Drawing Processors over 32-byte-aligned always-planar VRAM (transposed `[slot][8]` DP FIFOs, pre-cached DP contexts, isolated `-fno-lto` AVX2 leaf TU `ft_dp_simd.c` + portable C11 fallback) + P3 interboard FIFOs & incremental wired-OR handshakes + per-scanline `EXT1` sync engine. Includes `PHOTON-MAIN` / `bsrstk` / idle-FPU `FT_RUN_IDLE_PARK` O(1) fast-forward, opportunistic 4-board lockstep execution with instant divergence split (`COMPONENT<4:3>` / P3), and a baseline-compiled **strict-W^X x86-64 superblock/trace JIT** (`ft_asq_jit_emit.c` + `ft_asq_jit_arena.c`, SysV & Win64 ABI, portable no-op fallback, `0` live RWX VMAs) with runtime-gated inline 256-bit EVEX (`AVX-512VL`/`DQ`/`BW`/`VBMI2`) DP CAS-write (`vpternlogd 0xCA`, `vpmovm2d`, `vpbroadcastd {k}{z}`), 2 KiB 256-entry `vpternlogd` universal ALU stub table, `vpshldvd` funnel shift, and P3 pixel-path stubs. Runs every active workload faster than real 12 MHz Photon Rev 2 hardware on Ryzen 9 7940HS (`1B Active Draw` **`131.4 Mcyc/s`** / `10.9×` RT, `4B Active Draw` **`32.1 Mcyc/s`/board** / `2.67×` RT, `4B Draw+IB-Move` **`18.2 Mcyc/s`/board** / `1.51×` RT, `4B` 1280×1024 scanout `0.33 ms/fr` / `2,998 fps`). Passes **`86/86`** strict zero-error Rev-2 `PHOTON-DIAGNOSTICS:*`, 3-way bit-exact differential tests (`AVX-512VL` vs `IVORY_ACCEL=avx2` vs `portable`), and **`7/7`** live Genera 8.3 Color LLE checks.
  - **Opt-In TI `TMS34082` FPU (`--framethrower-fpu`, `ft_fpu_34082.c`, `ft_fpu_jit_x64.inc`)**: Off by default so Genera's `CHECK-FOR-FPU` probe reports absent; when enabled, executes 32-bit `TMS34082` programs in host-independent mode out of shared 32 KW Scratchpad (`0x0000..0x0FFF`) with `FPU-CONTROL.FPU-RESET<20>` and `FPCN` (`cop #xF80000`, `uCBUS<20:19>=3`) handshaking. Features a 4096-entry decoded uop cache, flat register file, normal/zero IEEE fast path, and a strict-W^X x86-64 JIT (`ft_fpu_jit_x64.inc`, baseline SSE2 + runtime-gated 22-register volatile EVEX `AVX-512VL`/`DQ` `xmm0..5`+`xmm16..31` cache and `vfpclassss`/`sd` guards, keeping separate `vmul`+`vadd` rounding without FMA for exact IEEE fidelity — **`7.06 µs/call`** on 8×8 `Fpu-Routine` / `11.4×` vs initial LLE, **`5.14 µs/call`** on 20×20 tiles). Passes `CHECK-FOR-FPU`, **`9/9`** `PHOTON-FPU:*` diagnostics, and ASQ `Fpu-Routine [86]`.
  - **Fused AVX2 Scanout & Zero-Copy SDL3 Present (`ft_dp_simd.c`, `vme_framethrower.c`, `sdl_console.c`, `main.c`)**: Fused AVX2 planar→chunky transpose + linear RGB packing (`ft_dp_scan_row_{8b,4b,1b_folded}_fast`, with 4×-unrolled L1 scalar LUT shading and bit-exact scalar fallback) renders directly into the SDL3 color-head buffer via `sdl_console_acquire_color_head_buf()`, eliminating per-frame 9.2 MB host copies (`3.8×` faster on `1B 1280×1024` 32bpp folded planar scanout).
  - **AVP Video/Framegrabber Boards & Photon DVC (`--framethrower-avp`, `--framethrower-video-in`, `ft_avp.c`, `video_in.c`)**: Optional VME slot boards for `NTSC/PAL-AVP` (slot 4, PN `0x00029B83`, 16 KW sync RAM, 4×256 LUTs), `601-AVP` (slot 5, PN `0x00029B9F`, 64 KW `601-LUT` + 32 KW `RGB-LUT` with 8-page banked `<31:24>`), and `UNIVERSAL-AVP` (slot 6, PN `0x00029BA5`, 32 KW 4-bank sync RAM, 256W LUT), wired to Photon's strip-mode DVC framegrabber (`EXT2` + Next→Current `fg_curr_addr`/`fg_curr_count` reload). Accepts built-in animated SMPTE color bars (`bars`), `gradient`, binary PPM `P6`, or looping YUV4MPEG2 (`.y4m` 4:2:0/4:4:4) video input via CLI, `s7` Scheme (`:framethrower-avp`, `:framethrower-video-in`), or `Machine Setup`. Verified live on Genera 8.1.1 (`animation-mac-6-2.ilod.1`) with 100% passing `Run AVP Diagnostics` (`VME-ACCESS`).
  - **Snapshots, COW Rewind & Live Debug (`ft_snapshot.c`, `debug_ctl.c`, `bug_report.c`)**: Tagged **`VFT0` v3** sparse raw-planar snapshots (`FT_CTX_VERSION = 2`, `FT_CKPT_CTRL_VERSION = 2`, `IVORY_CORE_ABI_VERSION = 8U`), opaque `IvoryCheckpoint` (`Ctrl+F5`) COW rewind bridge, side-effect-free `VmeDeviceOps.peek`, `debug_ctl ft {status|regs|disasm|step|bp|hazards|mode}` commands, and 4-board ASQ/hazard sections in `Bug Dump`.
- **Non-Syncing VRAM Aperture (`ft_is_nosync_vram`)**: Segments `1..7` and Segment `0` display/DP offsets below `FT_WORD_GLOBAL_BASE` (`0x00700000`) return `true` from `VmeDeviceOps::is_nosync_vram` so framebuffer/DP traffic avoids timer syncs; global broadcast and local device space (`>= 0x00700000`) stays synchronized for `*MAIN-QUEUE*` doorbells and VBLANK/IRQ registers.

### 7.4 Paravirtual Board `IVPV` & Host RPC Engine ([`emu/src/vme/vme_ivpv.c`](../../emu/src/vme/vme_ivpv.c), [`emu/src/shell/pv_rpc_host.c`](../../emu/src/shell/pv_rpc_host.c), [`emu/include/ivory_pv_host.h`](../../emu/include/ivory_pv_host.h))
- **Core Card (`vme_ivpv.c`, VME A32 `0xFE000000`, IRQ4 vector `0x60`)**: Enabled via `--vme-ivpv` (or automatically when `--pv-host-dir` is set). Placed in upper VME A32 Quadrant 3 (above XL1200 `0xFAC00000` and Solstice `0xFD000000` VME slave buffers, below System 63 FrameThrower probe `0xFE100000` and A24/A16 `0xFF000000`) so FrameThrower CCU at `0x00000000` coexists simultaneously with zero overlap. All wired Lisp-visible registers obey the 29-bit positive fixnum rule (`0..0x1FFFFFFF`):
  - **Idle Yield**: Deterministic guest idle-yield MMIO register (`PV_REG_IDLE_YIELD` / monotonic yield counter) that parks `emu_thread` cleanly until the next IRQ/timer/input event.
  - **Uncaptured Multi-Head Mouse**: `PV_REG_MOUSE_XY` (`in_window`, `screen_id`, `x`, `y`) and `PV_REG_MOUSE_BTN` (3 buttons, biased scroll wheel, 12-bit sequence) with VME IRQ4 delivery so host cursors move directly across monochrome and color heads without relative capture.
  - **Bidirectional RPC, `HOST:` DMA, Clipboard & Host Time**: Atomic 56-bit UTC wall-clock + timezone latch (`PV_REG_HOST_TIME_*`), MMIO clipboard fast path (`PV_REG_CLIP_*`), and a bidirectional 4-ring shared-memory RPC channel (`PV_REG_RPC_*`, wired VMA or raw PMA addressing).
- **Host Shell Engine (`pv_rpc_host.c`)**:
  - **`PV_RPC_MOD_HOST_SERVICES` (`0x50560001`)**: Serves guest-to-host info, UTC time, SDL3 clipboard get/set, and a path-jailed zero-copy **`HOST:` DMA filesystem** (`--pv-host-dir <dir>`, up to 64 open handles, 4 DMA translation modes: raw 4B/word, 16-bit LE, Lisp text with Unix translation table, and 1-char/word `DTP-CHARACTER`).
  - **`PV_RPC_MOD_GUEST_CONTROL` (`0x50560002`)**: Allows the host shell to invoke Lisp procedures inside Genera.

### 7.5 Decoupled Linear Color Card `IVFB` ([`emu/src/vme/vme_ivfb.c`](../../emu/src/vme/vme_ivfb.c))
- **Address & CLI/Config**: Optional decoupled VME A32 linear color card at `0xF8000000` (`0x02010000` window = 32 MiB VRAM `0xF8000000..0xF9FFFFFF` + 64 KiB control/cursor SRAM at `0xFA000000..0xFA00FFFF`, cleanly below System 62 FrameThrower probe `0xFA100000` and XL1200 VME slave buffer `0xFAC00000`); enabled via `--vme-ivfb[:1..4]` / `--ivfb-heads <1..4>` (`s7` `:vme-ivfb`, `:ivfb-heads`).
- **Capabilities**: 1–4 independent heads (`screen_id` `1..4`, lazy 8 MiB VRAM per head, `64×64` to `2048×2048`, default `1152×900`), per-head 8-bpp `256`-entry RGB CLUT and 32-bpp truecolor (`0x00RRGGBB`), per-head `32×32` ARGB32 alpha-blended hardware cursor sprite SRAM (`+0x1000` per head), and sparse 4 KiB page-encoded `IVFB` snapshot persistence.
- **Fast Framebuffer Paths (`ivfb_is_nosync_vram` & `bswap32`)**: `ivfb_is_nosync_vram()` returns `true` across the 32 MiB linear VRAM aperture (`off < VME_IVFB_VRAM_TOTAL_SIZE = 0x02000000`, `0xF8000000..0xF9FFFFFF`) while keeping the 64 KiB control/cursor SRAM (`0xFA000000..0xFA00FFFF`) fully synced; big-endian 32-bit pixel loads/stores (`ivfb_load_be32` / `ivfb_store_be32`) use `__builtin_bswap32` on little-endian GCC/Clang hosts instead of byte-by-byte assembly.

---

## 8. Console Beeper Synthesizer & WAV Sidecar ([`emu/src/ui/sdl_audio.c`](../../emu/src/ui/sdl_audio.c), [`emu/include/ivory_audio.h`](../../emu/include/ivory_audio.h))

- **Hardware-Driven Synthesis**: Synthesizes authentic XL1200 console beeps from `VIDEO_CTRL<3>` (enable), `VIDEO_CTRL<4>` (`880 Hz` low / `1320 Hz` high pitch), and SLB `0x92` 6-bit inverted attenuation (`0/1` = max, `63` = mute) at `48 kHz` mono with 2 ms (`96`-sample) raised-cosine ramps and a `-12 dBFS` soft-clipped peak cap.
- **Lock-Free Playback & Controls**: Guest hardware transitions push onto a 64-entry lock-free SPSC event ring consumed by the SDL3 playback stream. Controlled via `--no-audio`, `--audio-volume <0..100>` (default `60`), `View -> Mute Console Audio`, `Machine Setup` audio presets + `Test Beep`, `debug_ctl` `audio ...`, and `s7` `emu/audio-*` primitives; automatically silenced while powered off, paused, or halted.
- **Virtual-Clock `.wav` Sidecar**: When `.y4m` recording runs with audio enabled (`record start <path> [fps] audio`), `sdl_audio_wav_*` renders a deterministic 48 kHz 16-bit mono RIFF/WAVE sidecar (`<stem>.wav`) synchronized to the guest microsecond clock rather than wall-clock jitter.

---

## 9. Firmware Boot PROM Loader ([`emu/src/shell/loader.c`](../../emu/src/shell/loader.c))

`loader.c` loads authentic `"IFEP prom"` (`v330` / FEP Boot PROM) binary images into `IfepImage` and installs them into `IvoryMem` without injecting synthetic guest code:

- **Split or Combined Boot PROM (`ifep_load_rom_files`, `ifep_load_file`, `ifep_load_buffer`)**:
  - Accepts either a combined 128-KiB `rom.dump` (`ifep_load_file`) or the two raw 64-KiB EPROM chip dumps (`115988` low ‖ `115989` high via `ifep_load_rom_files`).
  - `ifep_guess_rom_hi_path()` automatically pairs a lone `--rom 115988-*.bin` path with its sibling `115989-*.bin` file.
  - Parses the 30-byte header (`"IFEP prom"` 9-byte ASCII magic + LE `u32@9` version such as `330` = `0x0000014A`, whose LSB `0x4A` renders as `'J'` in `"IFEP promJ"`, + 17-byte tail), unpacks each 5-byte-word LE section into its declared Zone 31 `vma_base` (e.g., `0xF8001000..0xF80071F2`), reads the `(entry_vma, 0xFFFFFFFF)` footer, and installs sections via `ifep_install()` (setting cold-boot entry `0xF8007162` for FEP 3.30).
  - `ifep_lookup_vma()` supports ROM inspection/disassembly; `ifep_free()` releases loaded section buffers.

---

## 10. Disk & Tape Media Tooling ([`emu/src/shell/fep_convert.c`](../../emu/src/shell/fep_convert.c), [`emu/include/ivory_fep_tools.h`](../../emu/include/ivory_fep_tools.h))

Compiled both as the standalone CLI **`ivory-fep-convert`** and linked into the emulator shell (`ivory_fep_tools.h`) for GUI/s7/debug-IPC media creation without spawning subprocesses:

| CLI Mode / C API | Function |
| :--- | :--- |
| `ivory-fep-convert <in_macivory_or_mister_vhd> <out_xl1200.raw> [--volume <idx\|name>]`<br>(`fep_tools_convert_macivory` / `fep_tools_convert_macivory_ex`) | Converts **MiSTer FPGA 1,536-byte padded `.vhd`** images (stripping the 256-byte tail per page to packed 1,280-byte `.raw`), raw MacIvory (`LBAL`, with or without `0x400` prefix), **Apple Partition Map (APM)** disks, or **Classic HFS** volumes (automatically discovering hidden `fInvisible=0x4000` `'IVRY'` files across both Catalog and Extents Overflow B-trees, as well as raw APM FEP partitions). When multiple FEP volumes are found and no `--volume` filter is given (including from the GUI `Convert Mac/VHD...` dialog), converts and saves **all** discovered volumes as `<base>_<vol><ext>` (e.g., `xl1200_fep0.raw`, `xl1200_fep1.raw`, `xl1200_fep2.raw`). *(Note: `scsi_wd33c93.c` also mounts MiSTer 1,536-byte `.vhd` images directly without conversion, including read-only, read-write, and sparse `.ovl` overlay + commit.)* |
| `ivory-fep-convert --to-mister-vhd <in_xl1200.raw> <out_mister.vhd>`<br>(`fep_tools_to_mister_vhd`) | Exports a packed 1,280-byte XL1200 `.raw` disk image to a MiSTer FPGA 1,536-byte padded `.vhd` image (1,280-byte FEP page + 256-byte `0x44` tail per 3×512B SD sector slot). |
| `ivory-fep-convert --convert-all <in_apm_or_hfs.img> <out_prefix>`<br>(`fep_tools_convert_macivory_all`) | Streams and converts every discovered hidden/visible MacIvory FEPFS volume inside an APM or Classic HFS disk image to `<out_prefix>_<vol>.raw` (e.g., `_fep0.raw`, `_fep1.raw`, `_fep2.raw`). |
| `ivory-fep-convert --create-blank <out.raw> --size-mb <N>`<br>(`fep_tools_create_blank`) | Creates a sparse, 1,280-byte-aligned blank SCSI disk image (`1..16384` MiB) ready for FEP `Initialize Disk`. |
| `ivory-fep-convert --create-fepfs <out.raw> --size-mb <N>`<br>(`fep_tools_create_fepfs`) | Formats a ready-to-mount Little-Endian XL1200 FEPFS volume with 64 redundant `LABL` pages, `FEPF`/`FEPD` root directory headers, allocation bitmap, and Genera Universal Time (`1900-01-01` epoch) timestamps. |
| `ivory-fep-convert --create-tape <out.tap>`<br>(`fep_tools_create_tape`) | Creates an empty SIMH `.tap` image terminated with an EOM (`0xFFFFFFFF`) marker. |
| `ivory-fep-convert --info <path>`<br>(`fep_tools_probe` / `fep_tools_list_macivory_volumes`) | Auto-detects `FEP_IMG_XL1200_FEPFS`, `FEP_IMG_MISTER_VHD` (1,536B padded stride), `FEP_IMG_MACIVORY_FEPFS`, `FEP_IMG_MACIVORY_APM`, `FEP_IMG_MACIVORY_HFS`, `FEP_IMG_SIMH_TAP`, or `FEP_IMG_BLANK_1280B`, printing APM/HFS hidden MacIvory volume inventories or FEPFS geometry and directory entries. |
| `ivory-fep-convert --inject` / `--extract`<br>(`fep_tools_inject_file` / `fep_tools_extract_file`) | Offline FEPFS file injection (allocating `FEPB` extents, writing `FEPF` headers, updating `FEPD` directory blocks) and extraction (e.g., for custom `.flod` overlays). |
