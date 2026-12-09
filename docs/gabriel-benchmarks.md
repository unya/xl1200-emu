# Gabriel Lisp Benchmarks: `ivory-xl1200` vs. MiSTer FPGA & Real Symbolics Systems

> **Scope**: Comparison of the two Genera 8.3 Gabriel benchmark logs extracted from the live `FEP0:` disk (`macivory/boot0.vhd` + live write overlay) — [MiSTer FPGA (`GABRIEL.TEXT`)](benchmarks/GABRIEL.TEXT) and [`ivory-xl1200` `v0.10` JIT (`GABRIEL-EMU.TEXT`)](benchmarks/GABRIEL-EMU.TEXT) — against published numbers for real Symbolics Lisp Machines (**Symbolics 3600 / 3600+IFU**, **XL1200 / XL1201 / MacIvory III**, and **Symbolics VLM**).

---

## 1. Benchmark Environments

| System | Hardware / Implementation | Software Environment | Notes & Provenance |
| :--- | :--- | :--- | :--- |
| **Symbolics 3600** | 36-bit TTL L-machine (`no-peep, no-ifu`) | System 271.19, microcode 319 | R. P. Gabriel (1985), [*Performance and Evaluation of Lisp Systems*](https://www.dreamsongs.com/Files/Timrep.pdf) (`Timrep.pdf`) |
| **Symbolics 3600 + IFU** | Symbolics 3600 with Instruction Pre-Fetch Unit | System 271.19, microcode 319 | Standard 1985 Symbolics reference column in `Timrep.pdf` |
| **Symbolics XL1200 / XL1201 / MacIvory III** | Physical 40-bit Ivory VLSI (`61.5 MHz` osc., `~30.75–40 MHz` chip clock) | Genera 8.3 | Rated **`~5×–6×`** a Symbolics 3600 (`3×` XL400 per Genera 8.1 guide); D. Fields measured `(fib 30)` at **`4.097 s`** (`~7.36 MIPS`) on [XL1201 & MacIvory III](https://symbolics.lisp.engineer/xl1201-mini-benchmark/) |
| **MiSTer FPGA XL1200** (`GABRIEL.TEXT`) | Soft-core Ivory on Cyclone V (`1024×798` B&W, FPA enabled) | Genera 8.3 (FEP 333, `macivory/boot0.vhd`) | Extracted from base `boot0.vhd` (MiSTer build 31+, `4096`-line DDR cache) |
| **`ivory-xl1200` `v0.10` JIT** (`GABRIEL-EMU.TEXT`) | C11 emulator, strict-W^X x86-64 JIT (`IVORY_ACCEL=jit`, `16 MW` RAM, FrameThrower 1B CCU) on **AMD Ryzen 9 7940HS** | Genera 8.3 (FEP 333, Ivory Rev 4A, FPA enabled, `Boot ROM 316`) | Extracted from live running emulator overlay (`1,886` blocks on `boot0.vhd`, `instr ≈ 3.01 × 10¹¹`) |

### Measurement Notes on Genera `gabriel::run-series`
- **Timer quantization (`1 / 977 s ≈ 1.0235 ms`)**: `GABRIEL-CPU` and `GABRIEL-REAL` report per-call times quantized to Genera's `internal-time-units-per-second = 977` (`1024 µs` clock ticks). Every value in both files is an integer multiple of `1.0235414e-3 s`, so sub-`0.51 ms` calls round to `0.000 s` (`FRPoly2`, `FRPoly5` on `ivory-xl1200`) and **`Tak` (`0.0010235 s`) sits at the 1-tick (`1.024 ms`) measurement floor**.
- **Adaptive call calibration (`based on N calls`)**: `run-series` scales iteration counts `N` inversely with single-call duration inside its calibration window (e.g., `Tak`: `101` calls on MiSTer vs. `3,711` calls on `ivory-xl1200`; `FRPoly5 r`: `986` vs. `13,639` calls; `FRPoly2 r`: `7,824` vs. `123,416` calls).
- **`Puzzle` workload difference**: As noted in the MiSTer benchmarks, Genera 8.3's `sys:examples;gabriel-benchmarks.lisp` executes more `Puzzle` work (`~49M` Ivory instructions) than the 1985 Symbolics 3600 test, making `Puzzle` appear slower relative to `3600 + IFU` (`2.40×` on MiSTer, `48.6×` on `ivory-xl1200`) than on hardware-vs-hardware ratios.

---

## 2. Full Benchmark Comparison Table (CPU Seconds)

All values below are **CPU seconds** per call (`GABRIEL-CPU` / `GABRIEL-EMU-CPU` and *Timrep.pdf* Section 3 CPU time columns):

| Benchmark | `3600` (no IFU) | `3600 + IFU` | MiSTer (`GABRIEL.TEXT`) | `ivory-xl1200` JIT (`GABRIEL-EMU.TEXT`) | Calls (MiSTer → Emu) | `MiSTer / Emu` | `3600+IFU / Emu` |
| :--- | ---: | ---: | ---: | ---: | :---: | ---: | ---: |
| **Boyer** | `11.99` | `9.40` | `1.7021` | `0.0696` | `4 → 78` | **`24.46×`** | **`135.1×`** |
| **Browse** | `30.80` | `21.43` | `2.4821` | `0.1177` | `3 → 48` | **`21.09×`** | **`182.1×`** |
| **Destruct** | `3.03` | `2.18` | `0.2456` | `0.0092` | `25 → 407` | **`26.67×`** | **`236.7×`** |
| **Traverse, Init** | `8.62` | `6.37` | `0.9191` | `0.0420` | `7 → 111` | **`21.90×`** | **`151.8×`** |
| **Traverse, Run** | `49.95` | `35.34` | `6.0215` | `0.1648` | `3 → 34` | **`36.54×`** | **`214.5×`** |
| **Tak** | `0.60` | `0.43` | `0.0604` | `0.0010`* | `101 → 3,711` | **`59.00×`** | **`420.1×`** |
| **STak** | `2.58` | `2.30` | `0.2395` | `0.0194` | `26 → 265` | **`12.32×`** | **`118.3×`** |
| **CTak** | `7.65` | `5.04` | `1.0379` | `0.0716` | `6 → 75` | **`14.49×`** | **`70.3×`** |
| **TakL** | `6.44` | `4.95` | `0.6786` | `0.0225` | `9 → 216` | **`30.14×`** | **`219.8×`** |
| **TakR** | `0.60` | `0.43` | `0.0798` | `0.0020` | `76 → 1,986` | **`39.00×`** | **`210.1×`** |
| **Deriv** | `5.12` | `3.79` | `0.4094` | `0.0154` | `15 → 282` | **`26.67×`** | **`246.9×`** |
| **DDeriv** | `5.24` | `3.89` | `0.4862` | `0.0215` | `13 → 237` | **`22.62×`** | **`181.0×`** |
| **Div2, Iterative** | `1.85` | `1.51` | `0.2794` | `0.0143` | `22 → 342` | **`19.50×`** | **`105.4×`** |
| **Div2, Recursive** | `2.89` | `2.50` | `0.4452` | `0.0276` | `14 → 202` | **`16.11×`** | **`90.5×`** |
| **FFT** | `4.75` | `3.87` | `0.4585` | `0.0338` | `14 → 154` | **`13.58×`** | **`114.6×`** |
| **Puzzle** | `13.89` | `11.04` | `4.5998` | `0.2272` | `3 → 26` | **`20.24×`** | **`48.6×`** |
| **Triang** | `151.70` | `116.99` | `17.3306` | `0.4596` | `3 → 13` | **`37.71×`** | **`254.6×`** |
| **FRPoly (Pow 2, r/r2/r3)** | `0.00 / 0.00 / 0.00` | `0.00 / 0.00 / 0.00` | `0.000 / 0.001 / 0.001` | `0.000 / 0.000 / 0.000` | `5.5k–7.8k → 62k–123k` | `—` | `—` |
| **FRPoly (Pow 5, r / r2 / r3)** | `0.05 / 0.19 / 0.05` | `0.04 / 0.14 / 0.04` | `0.0061 / 0.0256 / 0.0061` | `0.0000 / 0.0000 / 0.0000` | `229–986 → 3.1k–13.6k` | `—` | `—` |
| **FRPoly (Pow 10, r)** | `0.49` | `0.39` | `0.0655` | `0.0010`* | `93 → 1,596` | **`64.00×`** | **`381.0×`** |
| **FRPoly (Pow 10, r2)** | `2.89` | `2.10` | `0.3941` | `0.0174` | `16 → 257` | **`22.65×`** | **`120.7×`** |
| **FRPoly (Pow 10, r3)** | `0.54` | `0.43` | `0.0676` | `0.0010`* | `90 → 1,378` | **`66.00×`** | **`420.1×`** |
| **FRPoly (Pow 15, r)** | `3.45` | `2.65` | `0.4237` | `0.0143` | `15 → 283` | **`29.57×`** | **`184.9×`** |
| **FRPoly (Pow 15, r2)** | `22.35` | `15.63` | `2.7349` | `0.1372` | `3 → 42` | **`19.94×`** | **`114.0×`** |
| **FRPoly (Pow 15, r3)** | `3.84` | `3.04` | `0.4360` | `0.0174` | `14 → 234` | **`25.06×`** | **`174.7×`** |

*\* `Tak`, `FRPoly10 r`, and `FRPoly10 r3` sit at the single-tick (`1/977 s = 0.0010235 s`) timing floor of Genera's clock.*

### Summary Aggregates

| Metric | Symbolics `3600 + IFU` | MiSTer FPGA (`GABRIEL.TEXT`) | `ivory-xl1200` `v0.10` JIT (`GABRIEL-EMU.TEXT`) |
| :--- | :---: | :---: | :---: |
| **17 Core Gabriel Sum (CPU s)** | `231.46 s` *(no-IFU: `307.70 s`)* | `37.48 s` | **`1.32 s`** (`1.379 s` real) |
| **17 Core Geometric Mean vs `3600 + IFU`** | `1.00×` | `6.52×` | **`155.6×`** *(total CPU ratio: `175.4×`)* |
| **17 Core Geometric Mean vs MiSTer FPGA** | `0.15×` | `1.00×` | **`23.88×`** *(total CPU ratio: `28.4×`)* |
| **23-Row Geometric Mean (17 Core + FRPoly 10/15)** | `1.00×` | `6.40×` | **`166.9×`** *(`26.09×` vs MiSTer)* |

---

## 3. Contextualizing Against Real Symbolics Hardware & VLM

1. **Real Symbolics Ivory Workstations (XL1200 / XL1201 / MacIvory III)**:
   - Historical Symbolics figures and architectural ratios place mature Ivory workstations (`~30.75–40 MHz`) at roughly **`~5×–6×` a Symbolics 3600 + IFU** (`3×` an XL400).
   - Direct timing of Genera 8.3 on physical **XL1201** and **MacIvory III** hardware ([Douglas Fields, 2016](https://symbolics.lisp.engineer/xl1201-mini-benchmark/)) measured `(fib 30)` at **`4.097 s`** (`~7.36 MIPS` effective scalar call-heavy throughput across `30.15M` Ivory instructions).
   - Because the MiSTer FPGA build (`GABRIEL.TEXT`, **`6.52×`** geomean vs `3600 + IFU`) is already slightly faster than real Ivory silicon (`~1.05×–1.1×`), **`ivory-xl1200` `v0.10` JIT (`155.6×` vs `3600 + IFU`, `23.9×` vs MiSTer)** runs at roughly **`~25×–26×` the speed of a physical Symbolics XL1200** across the Gabriel suite — consistent with full-system Genera 8.3 PMU benchmarks measuring `113–122 MIPS` vs real hardware's `~7.4 MIPS`.
2. **Workload Profile Within `ivory-xl1200` JIT**:
   - **Highest speedups vs MiSTer (`30×–38×+`)**: Tight loop / array / list / recursion kernels that stay inside JIT-compiled basic blocks with stack-cache and `jit_l0[2048]` hits — **`Triang` (`37.71×`, `254.6×` 3600+IFU)**, **`Traverse` (`36.54×`, `214.5×` 3600+IFU)**, **`TakR` (`39.00×`)**, **`TakL` (`30.14×`)**, **`Destruct` / `Deriv` (`26.67×`)**.
   - **Lower multipliers (`12×–16×`)**: **`STak` (`12.32×`)**, **`CTak` (`14.49×`)**, **`Div2-R` (`16.11×`)**, and **`FFT` (`13.58×`)** exercise special-variable shallow-binding/unbinding, `CATCH`/`THROW` non-local exits, and FPA/GC paths where Genera spends more time in complex traps, runtime stubs, or `IvoryMem` helpers rather than straight-line JIT blocks — while still running `12×–16×` faster than MiSTer (~`13×–18×` real XL1200).
3. **Comparison with Symbolics Virtual Lisp Machine (VLM)**:
   - On [`symbolics.biz`](https://symbolics.biz/), Symbolics Technologies rates **VLM 2.0** relative to real **XL1200 = `1×`**: **`~144×`** (`172,250 XL`) on Apple M4 Pro and **`~160×`** (`191,500 XL`) on Apple M5 Max.
   - `ivory-xl1200` enforces full hardware fidelity (physical Merlin-II memory map, Zone 31/PHT 4-lane paging, FEPFS/WD33C93A SCSI, PIT timers, FrameThrower/monochrome video, and strict-W^X basic-block JIT) at **`~25×–26×` real XL1200**, roughly **`~1/6th`** the throughput of Symbolics's high-level VLM binary translator on Apple M4 Pro while booting unmodified physical `"IFEP prom"` (`v330`) / `I333-kernel.fep` firmware.

---

## 4. Raw Extracted Logs
- [MiSTer FPGA `boot0.vhd` Log (`docs/benchmarks/GABRIEL.TEXT`)](benchmarks/GABRIEL.TEXT) (`4,873 B`)
- [`ivory-xl1200` `v0.10` JIT Log (`docs/benchmarks/GABRIEL-EMU.TEXT`)](benchmarks/GABRIEL-EMU.TEXT) (`5,096 B`)
