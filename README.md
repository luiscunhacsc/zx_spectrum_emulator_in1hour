# ZX Spectrum 48K / 128K Emulator (C99 + SDL2)

## Contents
- `src/z80.h` / `src/z80.c`: Complete Zilog Z80 CPU emulator (all standard & undocumented opcodes, flags, IM 0/1/2, WZ/MEMPTR).
- `src/ay8912.h`: General Instrument AY-3-8912 3-channel PSG + noise + hardware envelope synthesizer.
- `src/spectrum.c`: Unified ZX Spectrum 48K & 128K machine implementation with ULA video, 128KB bank-switching (`0x7FFD`), keyboard matrix, `.SNA` snapshot loader, and `.TAP` ROM-trap fast-loader (`0x0556`).
- `Makefile`: Build script for Linux/macOS/MinGW.
- `roms/README.txt`: Instructions for placing the copyrighted Sinclair/Amstrad ROM binaries.

## Building
Requires a C99 compiler (`gcc` or `clang`) and `SDL2` development libraries:
```bash
make
```

## ROM Files Required
Place the official 48K and 128K ROM images in the `roms/` directory:
- `roms/48.rom` (16,384 bytes) — Sinclair 48K BASIC ROM
- `roms/128.rom` (32,768 bytes) — ROM 0 (16KB) + ROM 1 (16KB)
- Alternatively: `roms/128-0.rom` and `roms/128-1.rom` (16,384 bytes each)

*(Note: The original ZX Spectrum ROMs remain copyrighted by Sky/Amstrad and are not bundled directly; they are freely redistributable for emulator use from World of Spectrum or Linux distribution packages such as `spectrum-roms`.)*

## Usage
```bash
# Boot in ZX Spectrum 128K mode (default)
./zxspectrum

# Explicitly select ZX Spectrum 128K mode
./zxspectrum -128k

# Boot in ZX Spectrum 48K mode
./zxspectrum -48k

# Load a .TAP tape file or .SNA snapshot (48K or 128K)
./zxspectrum game.tap
./zxspectrum -48k game.sna
```

## Controls
- **F5**: Rewind `.TAP` tape to start
- **F11**: Hardware Reset
- **F12**: Quit the emulator
- **Arrow Keys / Backspace**: Mapped to `CAPS SHIFT` + `5/6/7/8/0`
- **Left/Right Ctrl**: `SYMBOL SHIFT`
- **Left/Right Shift**: `CAPS SHIFT`

The emulator runs fullscreen inside a CRT-style television frame with scanlines.
