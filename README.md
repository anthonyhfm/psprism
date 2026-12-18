![psprism](header.png)

**Instruction-by-instruction PSP recompilation for new platforms.** psprism translates Allegrex machine code ahead of time. Direct native translation maps each supported PSP instruction to a single host instruction where the semantics match or a native sequence where they differ. Recompiled games run without a JIT, a CPU interpreter, or PPSSPP.

psprism accepts PSP ISO, ELF, and PRX inputs. **Daxter** is the first game tested with the native backend.

## Platform support

The table tracks native output targets. More operating systems and CPU architectures are planned.

| OS | Architecture | Status |
|---|---|---|
| macOS | ARM64 / x86-64 | 🟡 Preview (ARM64) / — (x86-64) |
| Windows | ARM64 / x86-64 | — |
| Linux | ARM64 / x86-64 | — |

**Legend** · 🟡 Preview with limited game validation · — Native backend unavailable

## Quickstart on Apple Silicon

Use an Apple Silicon Mac with Xcode command line tools. Install Homebrew FFmpeg before building to enable cutscene playback.

```sh
make -j6 psprism
build/bin/psprism compile /path/to/Daxter.iso -o Daxter.app
open Daxter.app
```

Use your own game dump. The compiler builds and locally signs the app. Use `build/bin/psprism --help` for assembly output, guest PC maps, and build reports.

## Refract

Refract is the runtime library for recompiled games. It provides PSP system services for graphics, audio, input, disc I/O, and savedata. psprism binds game imports to Refract at compile time.

## License

psprism and Refract are GPL-3.0-or-later. Third-party components retain their own licenses. Game dumps, assets, and translated game code remain subject to their own rights. Keep compiled game bundles private. [License](LICENSE) · [Game-content policy](LICENSING.md) · [Third-party notices](THIRD_PARTY_NOTICES.md)
