# psprism

`psprism` is the editable host runtime shipped with every PSPRecomp project.
It translates PSP user-mode imports into host operating-system services. The
macOS uses Metal/AppKit/AudioToolbox, while Windows uses Direct3D 11, Win32,
XInput and XAudio2 behind the same public interface. Future host backends select
their own source set in `refract/CMakeLists.txt` without changing PSP services.

The copy in a generated game belongs to that game. Add compatibility quirks
there when a title needs behavior that should not yet become a global default.

Refract is licensed under GNU GPL version 3 or later as part of psprism.
Bundled PSPSDK headers, stb_image and the standalone ATRAC decoder retain the separate
licenses documented in the repository's `THIRD_PARTY_NOTICES.md`.

Currently implemented building blocks include logging, process exit, clocks,
delays, controller-neutral input, UMD status and synchronous/async-style file
I/O against the exported `disc/` and `.refract/ms0/` trees. Unknown imports are
reported once and return PSP's `SCE_KERNEL_ERROR_LIBRARY_NOT_YET_LINKED` value.

On macOS and Windows, savedata, message dialogs and the on-screen keyboard use
asynchronous Qt 6 widget trees rendered into the game window. This keeps
fullscreen gameplay uninterrupted while retaining a desktop-quality dialog UI.
Savedata is presented as a horizontal carousel with visible neighboring slots,
PSP metadata and `PIC1.PNG`/`ICON0.PNG` artwork. Windows keeps Win32 message
boxes as the fallback when `REFRACT_DESKTOP_DIALOGS=OFF`. Secure savedata modes
preserve payloads without reproducing the PSP encryption layer.

On New Nintendo 3DS, Refract uses the [lower touchscreen](../src/native/README.md#touchscreen)
for the save carousel, messages and keyboard. The game supplies its artwork
through the disc index. Refract decodes slot images on demand and keeps up to
four scaled previews in memory during a slide. When the dialog closes, the
frontend restores the game artwork and logo in a single framebuffer copy.

Qt is an optional system-dialog renderer for desktop targets only. It does not
own the game window, graphics backend, filesystem, controller implementation or
portable runtime API. Non-desktop targets such as PSP or future Wii/homebrew
ports select their own host dialog backend and build with
`REFRACT_DESKTOP_DIALOGS=OFF`.

The macOS and Windows game windows accept standard game controllers. Their
keyboard fallback is arrows for the D-pad, WASD for the analog stick, I/J/K/L for
Triangle/Square/Cross/Circle, Q/E for L/R, Return for Start and Right Shift for
Select.
