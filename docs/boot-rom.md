# Front End Processor (FEP) Boot ROM Analysis

## Recovered ROM Images

The repository includes recovered ROM images in `ivory-fep-roms/`:

- **FEP 3.20** (`ivory-fep-roms/fep320/`):
  - `115988-B.HEX` & `115988-b.bin` (64 KiB)
  - `115989-B.HEX` & `115989-b.bin` (64 KiB)
- **FEP 3.30** (`ivory-fep-roms/fep330/`):
  - `115988-E.HEX` & `115988-e.bin` (64 KiB, header string: `"IFEP prom"`)
  - `115989-E.HEX` & `115989-e.bin` (64 KiB)
  - `rom.dump` (128 KiB, concatenation of `115988-e.bin` and `115989-e.bin`)

## Memory Mapping

- Address Range: `0o777400000` to `0o777577777` (65,536 words / 0o200000 words).
- Boot entry point: `0o777400100` (offset +0o100 = 64 words from start of ROM).
- Hardware format: Each word in the 65,536-word range maps to the 128 KiB ROM payload.

## Difference from OpenGenera VLM

OpenGenera's VLM (`linux-vlm/`) is an Alpha/x86 software port designed to run Genera on top of a Unix host (OSF/1 / Linux).
- VLM initializes virtual memory directly from a world file (`.vlmf` or world image).
- VLM does **not** emulate the hardware bus, PROM mapping, or physical FEP bootstrapping.
- To achieve true hardware emulation for physical XL1200 machines, our emulator executes the physical boot PROM starting at `0o777400100`.
