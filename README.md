![psprism](header.png)

**Instruction-by-instruction PSP recompilation for new platforms.** psprism translates Allegrex machine code ahead of time. Direct native translation maps each supported PSP instruction to a single host instruction where the semantics match or a native sequence where they differ. The macOS ARM64 and New Nintendo 3DS backends run recompiled games without a JIT, a CPU interpreter, or PPSSPP.

psprism accepts PSP ISO, ELF, and PRX inputs. **Daxter** is the first game tested with the native backend.

## Platform support

The table tracks native output targets. More operating systems and CPU architectures are planned.

| OS | Architecture | Status |
|---|---|---|
| macOS | ARM64 / x86-64 | 🟡 Preview (ARM64) / — (x86-64) |
| Windows | ARM64 / x86-64 | — |
| Linux | ARM64 / x86-64 | — |
| New Nintendo 3DS | ARM11 (ARMv6K) | 🟠 Experimental |

**Legend** · 🟡 Preview with limited game validation · 🟠 Experimental backend · — Native backend unavailable

## Quickstart on Apple Silicon

Use an Apple Silicon Mac with Xcode command line tools. Install Homebrew FFmpeg before building to enable cutscene playback.

```sh
make -j6 psprism
build/bin/psprism compile /path/to/Daxter.iso -o Daxter.app
open Daxter.app
```

Use your own game dump. The compiler builds and locally signs the app. Use `build/bin/psprism --help` for assembly output, guest PC maps, and build reports.

## New Nintendo 3DS

Build from macOS ARM64 with the devkitPro `3ds-dev` packages and set `DEVKITPRO` and `DEVKITARM`.

```sh
make -j6 psprism
build/bin/psprism compile /path/to/Daxter.iso --backend n3ds -o build/daxter
```

Copy the resulting `daxter` directory to `3ds/` on the SD card or Azahar's virtual SD card. Use the [touchscreen](src/native/README.md#touchscreen) for save slots, messages and text input. START + SELECT exits the game. For Azahar on macOS, launch the app with a separate New 3DS profile that shares your SD card.

```sh
python3 tools/run_azahar.py build/daxter/daxter.3dsx
```

Daxter averaged **29.77 FPS** in [Westside Hotel gameplay](src/native/n3ds-performance.md) with HLE audio, PICA200 vertex processing, 300% emulated CPU clock and 100% game speed. An earlier run at Azahar's default 100% CPU clock without audio averaged 13.83 FPS. Physical hardware is unverified.

For PSMF video, point `PSPRISM_3DS_FFMPEG` at a static ARMv6K FFmpeg install with H.264 decoding. See [the ARM11 build notes](src/native/README.md#new-nintendo-3ds).

## Refract

Refract is the runtime library for recompiled games. It provides PSP system services for graphics, audio, input, disc I/O, and savedata. psprism binds game imports to Refract at compile time.

## License

psprism and Refract are GPL-3.0-or-later. Third-party components retain their own licenses. Game dumps, assets, and translated game code remain subject to their own rights. Keep compiled game bundles private. [License](LICENSE) · [Game-content policy](LICENSING.md) · [Third-party notices](THIRD_PARTY_NOTICES.md)
