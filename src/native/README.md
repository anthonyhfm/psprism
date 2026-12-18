# Native compiler interfaces

The native driver loads and relocates the PSP executable into `allegrex::Program`. The program contains decoded guest instructions, import bindings, and the initialized guest image.

- `native::Backend` lowers the program to target assembly. It emits the symbols declared in `psprecomp/native_abi.hpp`, reports unsupported instructions and supplies the assembly labels for the guest PC map.
- `native::Toolchain` assembles code and builds the application. It selects the matching runtime archive, packages assets and handles platform-specific debug symbols and signing.
- `native::Target` pairs the emitter and toolchain. The platform build supplies the default target and resolves explicit `--backend` selections.

## Adding an x86-64 target

Implement an x86-64 emitter for the destination object format and C ABI. Preserve Allegrex behavior for memory accesses, delay slots and indirect jumps through the shared guest state. Use the existing Refract service entry points for imports. Register the emitter alongside a toolchain configured with an x86-64 runtime archive and matching dependencies.

The Apple toolchain takes an architecture and runtime archive, so a macOS x86-64 target can reuse its linker and bundle logic. Run the existing native regression fixtures against the new backend once it can link and execute a guest. Windows and Linux targets also require their own toolchains for native application output.


## New Nintendo 3DS

`--backend n3ds` emits ARMv6K ELF assembly and builds a `.3dsx` with devkitARM, libctru, Citro3D, Picasso, and the 3DS packaging tools. Straight-line integer fragments are emitted as ARM assembly. The other instructions are lowered to C++ with opcodes and operands fixed at build time, then compiled to ARM11 machine code. Runtime dispatch uses the guest PC to select generated code and preserves delay slots. VFPU helpers are specialized at build time for each instruction word. Refract handles PSP imports. The initialized guest image is stored in RomFS. Refract reads disc sectors from the local ISO bundled alongside the app under `sdmc:/3ds/<game>/`.

Directly linked branches preserve guest `$sp`, `$ra`, and `$a0` in ARM registers. Native integer runs keep temporary values in three additional registers based on their next use. Dispatch entries reload the expected values, and exits write back live guest state before Refract, scheduler yields, or checked memory fallbacks. Daxter PC samples ranked `$a0` highest among argument and result registers in the baseline native GPR accesses.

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

NDSP audio uses the console DSP firmware. The runtime keeps blocking audio calls paced when the DSP is unavailable. Runtime logs go to `sdmc:/3ds/<game>/psprism.log`. Create an empty `verbose` file next to the ISO to enable Refract service logging.
