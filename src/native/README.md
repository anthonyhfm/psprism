# Native compiler interfaces

The native driver loads and relocates the PSP executable into `allegrex::Program`. The program contains decoded guest instructions, import bindings, and the initialized guest image.

- `native::Backend` lowers the program to target assembly. It emits the symbols declared in `psprecomp/native_abi.hpp`, reports unsupported instructions and supplies the assembly labels for the guest PC map.
- `native::Toolchain` assembles code and builds the application. It selects the matching runtime archive, packages assets and handles platform-specific debug symbols and signing.
- `native::Target` pairs the emitter and toolchain. The platform build supplies the default target and resolves explicit `--backend` selections.

## Adding an x86-64 target

Implement an x86-64 emitter for the destination object format and C ABI. Preserve Allegrex behavior for memory accesses, delay slots and indirect jumps through the shared guest state. Use the existing Refract service entry points for imports. Register the emitter alongside a toolchain configured with an x86-64 runtime archive and matching dependencies.

The Apple toolchain takes an architecture and runtime archive, so a macOS x86-64 target can reuse its linker and bundle logic. Run the existing native regression fixtures against the new backend once it can link and execute a guest. Windows and Linux targets also require their own toolchains for native application output.


## New Nintendo 3DS

`--backend n3ds` emits ARMv6K ELF assembly and builds a `.3dsx` with devkitARM, libctru, Citro3D, Picasso, and the 3DS packaging tools. Integer operations, branches, common RAM and scratchpad accesses, and selected scalar and vector floating-point instructions compile directly to ARM11 and VFPv2 instructions. This includes guarded VFPU matrix products and comparisons. Other cases use instruction-specific C++ functions compiled with devkitARM. Runtime dispatch uses the guest PC to select generated code and preserves delay slots. Refract handles PSP imports. RomFS contains the initialized guest image. Refract reads disc sectors from the local ISO under `sdmc:/3ds/<game>/`.

Directly linked branches preserve guest `$sp`, `$ra`, and `$a0` in ARM registers. Native integer runs keep temporary values in three additional registers based on their next use. Dispatch entries reload the expected values, and exits write back live guest state before Refract, scheduler yields, or checked memory fallbacks. Daxter PC samples ranked `$a0` highest among argument and result registers in the baseline native GPR accesses.

The GE producer snapshots compatible packed vertices and draw state. The display worker builds Citro3D commands on core 2 when available. PICA200 handles skinning, lighting, UV generation and projection for compatible draws. The CPU path remains available per draw. See [the New Nintendo 3DS performance notes](n3ds-performance.md) for the Daxter route, CPU timings and GE trace workflow.

For the optional video decoder, configure a copy of FFmpeg 7.1.3 with the following options from its source directory.

```sh
./configure --prefix="$PWD/../ffmpeg-arm11" --enable-cross-compile \
  --target-os=none --arch=arm --cpu=arm1176jzf-s \
  --cross-prefix="$DEVKITARM/bin/arm-none-eabi-" \
  --extra-cflags='-march=armv6k -mfloat-abi=hard -mtp=soft -Wno-incompatible-pointer-types' \
  --extra-ldflags='-march=armv6k -mfloat-abi=hard -mtp=soft -specs=nosys.specs' \
  --disable-autodetect --disable-network --disable-programs --disable-doc \
  --disable-debug --disable-avformat --disable-avdevice --disable-avfilter \
  --disable-swresample --disable-everything --enable-decoder=h264 \
  --enable-pthreads --disable-asm
make -j6
make install
export PSPRISM_3DS_FFMPEG="$(cd ../ffmpeg-arm11 && pwd)"
```

NDSP normally uses the console DSP firmware. With **Azahar's HLE audio** selected, create an empty `azahar-hle-audio` file next to the ISO to enable audio when the firmware is absent. Remove the file before switching to LLE. PSPRISM checks the [Azahar emulator ID](https://github.com/azahar-emu/azahar/blob/2127.1.1/src/core/hle/kernel/svc.cpp#L1711-L1715) and uses the [software mixer](https://github.com/azahar-emu/azahar/blob/2127.1.1/src/audio_core/hle/hle.cpp#L498-L509) only if [libctru cannot find a DSP component](https://github.com/devkitPro/libctru/blob/master/libctru/source/ndsp/ndsp.c#L497-L506). If audio is unavailable the runtime still paces blocking audio calls.

Runtime logs go to `sdmc:/3ds/<game>/psprism.log`. Create an empty `verbose` file next to the ISO to enable Refract service logging.

### Touchscreen

During gameplay the lower screen shows the game's `PSP_GAME/PIC1.PNG` and the psprism logo. Refract falls back to `ICON0.PNG` or the logo alone if the artwork is missing. It draws this view once and restores it when a PSP utility closes.

Open **Save**, **Load** or **Delete** from the game's own menu. Refract shows the slots requested by the game. Saves live under `sdmc:/3ds/<game>/ms0/PSP/SAVEDATA/`.

| Action | Touch | 3DS controls |
| --- | --- | --- |
| Browse saves | Swipe horizontally or tap a neighboring card | D-pad left/right or up/down |
| Choose a slot | Tap the center card or the action button | B for PSP Cross or A for PSP Circle, as shown |
| Go back | Tap Back | The other face button |
| Read a long message | Tap either side of the text or swipe | D-pad up/down |
| Type text | Tap keys, then OK | D-pad and confirm, X for Shift, Y to erase, START to finish |
| Switch input fields | Tap the input line | L or R |

Empty slots are available only for saving. Overwriting and deleting require a second confirmation with **Back** selected by default. The keyboard supports Latin letters, digits and symbols. Use START + SELECT to exit the game.
