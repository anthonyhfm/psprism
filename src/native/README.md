# Native compiler interfaces

The native driver loads and relocates the PSP executable into `allegrex::Program`. The program contains decoded guest instructions, import bindings, and the initialized guest image.

- `native::Backend` lowers the program to target assembly. It emits the symbols declared in `psprecomp/native_abi.hpp`, reports unsupported instructions and supplies the assembly labels for the guest PC map.
- `native::Toolchain` assembles code and builds the application. It selects the matching runtime archive, packages assets and handles platform-specific debug symbols and signing.
- `native::Target` pairs the emitter and toolchain. The platform build supplies the default target and resolves explicit `--backend` selections.

## Adding an x86-64 target

Implement an x86-64 emitter for the destination object format and C ABI. Preserve Allegrex behavior for memory accesses, delay slots and indirect jumps through the shared guest state. Use the existing Refract service entry points for imports. Register the emitter alongside a toolchain configured with an x86-64 runtime archive and matching dependencies.

The Apple toolchain takes an architecture and runtime archive, so a macOS x86-64 target can reuse its linker and bundle logic. Run the existing native regression fixtures against the new backend once it can link and execute a guest. Windows and Linux targets also require their own toolchains for native application output.
