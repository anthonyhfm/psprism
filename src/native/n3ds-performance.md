# Daxter on New Nintendo 3DS

**Westside Hotel averaged 29.77 complete frames/s with the [touchscreen frontend](#touchscreen-frontend) and HLE audio** in Azahar with PICA200 vertex processing and a 300% emulated CPU clock. The earlier run without audio reached 29.97 frames/s at 300% and 13.83 frames/s at the default 100% CPU clock. All FPS measurements used the 100% speed limiter.

## Gameplay results

US Daxter (UCUS98618), **Westside Hotel, 4%**, save slot 3. Azahar 2127.1.1 on macOS, New 3DS enabled, Vulkan at 1×. All rows use the same executable and frame-indexed movement. The measurement covers 720 gameplay frames after loading, including the turn toward the flower beds. Menu, video and loading frames are excluded.

| Vertex path | CPU clock | Time for 720 frames | Complete frames/s | Slowest 30-frame interval | Final turn, frames 961–1140 | Azahar App FPS during final view |
|---|---:|---:|---:|---:|---:|---:|
| CPU reference | 300% | 45.239 s | 15.92 | 10.90 | 10.95 | 22–24 |
| PICA200 | 300% | 24.024 s | **29.97** | 29.96 | 29.97 | **30** |
| PICA200 | 100% | 52.075 s | 13.83 | 10.82 | 11.05 | 11 |

All three runs recorded 720 PSP framebuffer updates and 720 complete GE frame submissions. The CPU path needed 1,221 PICA passes because some frames filled the command buffer. The last 180 frames alone took 359 passes. These measurements predate the menu fix below, so Azahar's App counter included intermediate outputs. The PICA200 path issued one pass per frame. Its longest frame interval at 300% was 41.11 ms.

Repeat checks at 300% CPU clock used additional gameplay intervals.

- The test fixture below reproduced 720 complete frames in 24.024 s.
- A manual load without scripted input recorded 4,530 frames, submissions and passes in 151.165 s (29.97 FPS, slowest 30-frame interval 29.38 FPS). This included movement, turning and standing still. The subsequent build with checkpoint names in the load dialog also showed 30 App FPS with frame counters off.
- A longer Hotel run with extra CPU counters, movement and extended idle time recorded 11,280 complete frames in 376.385 s (29.97 FPS, slowest 30-frame interval 29.48 FPS).
- **Haven City Streets** outside Osmo's shop reached 29.97 FPS over 720 gameplay frames, including movement.

### Start menu flicker

The command buffer filled before Daxter drew the menu labels. [Citro3D transfers active screen targets at frame end](https://github.com/devkitPro/citro3d/blob/master/source/renderqueue.c#L187-L228), so the screen alternated between the background alone and the complete menu. PSPRISM now detaches the top screen for intermediate passes, preserves color and depth in VRAM and presents only the final pass. The `passes` counter still includes internal flushes.

For the regression check, the Hotel replay held input at frame 350 for 180 extra updates. A diagnostic build compared the top framebuffer pointer before each submission and after the next blocking frame begin. Across updates 300–529, intermediate swaps fell from 230 to zero and all 230 final swaps remained. Forcing four passes on updates 350–529 also produced one swap per update. The menu labels matched the complete reference image pixel for pixel at updates 380, 430 and 490.

With the fix and the standard Hotel replay at 300% CPU clock, all 720 gameplay frames rendered in 24.024 s (29.97 FPS). The slowest 30-frame interval averaged 29.92 FPS.

### Why use a separate CPU clock?

PSPRISM requests the faster New 3DS mode with `osSetSpeedupEnable(true)`. The [libctru clock definitions](https://github.com/devkitPro/libctru/blob/master/libctru/include/3ds/os.h#L14-L21) list a 3× mode. Azahar 2127.1.1 logged an unimplemented [ConfigureNew3DSCPU handler](https://github.com/azahar-emu/azahar/blob/2127.1.1/src/core/hle/service/ptm/ptm_sysm.cpp#L61) during startup. The launcher explicitly selects [Azahar's CPU clock percentage](https://github.com/azahar-emu/azahar/blob/2127.1.1/src/core/core_timing.cpp#L39-L42) in a private profile. This changes the emulated CPU budget while retaining real-time playback. Actual New 3DS hardware remains untested. NDSP initialization returned `d880a7fa` in the original runs above, so those results exclude audio output.

### ATRAC streaming

The fifth argument of `sceAtracDecodeData` points to the remaining packet count. Daxter passes it in `$t0` and uses that count to refill its buffer. Reading a stack slot left the count stale. In Haven City Streets the decoder ran out of data after 435 packets and returned [`0x80630023`](https://github.com/pspdev/pspsdk/blob/master/src/atrac3/pspatrac3.h#L42).

With the corrected pointer, the 163,840-byte buffer received 14 refills over the 1,297,364-byte track. The decoder continued through the loop with [Azahar HLE audio](README.md#new-nintendo-3ds) enabled. Lower-screen captures at updates 1,320 and 1,800 showed the error only on the original build.

With the audio and GE lifetime fixes, two runs of the same Hotel route at 300% clock completed all 720 frames in 24.175 s and 24.125 s. The final turn averaged 29.23 and 29.60 guest FPS respectively. A separate diagnostic run confirmed nonzero samples in the NDSP output buffers. Azahar's output was muted in the test profile.

### Touchscreen frontend

The same Hotel replay ran three times per build with HLE audio, New 3DS mode,
300% CPU clock and the 100% speed limit. These measurements cover frames
421–1140, with the save dialog already closed. During gameplay the lower
screen keeps the cached artwork without redrawing it each frame.

| Lower screen | Guest FPS per run | Total time | Guest FPS overall | Completed renders |
|---|---|---:|---:|---:|
| Previous text console | 29.763, 29.633, 29.784 | 72.662 s | 29.73 | 2,158 |
| Artwork and touch dialogs | 29.653, 29.825, 29.824 | 72.564 s | 29.77 | 2,160 |

Both builds produced 2,160 guest updates. The difference in averages was
smaller than the variation between runs. In a separate manual test the normal
build loaded slot 3 through Azahar's touchscreen. The following 780 gameplay
updates included a jump and 780 renders in 26.025 s.

On a copy of the memory stick, a separate input test created slot 4, cancelled
an overwrite, overwrote it, loaded it and deleted it. A byte comparison of the
three original save directories matched before and after the test.

### GE list lifetime

The scheduler retained each completed list and its 512-byte CALL stack. Daxter submits about one list per frame. The scheduler now frees the list on completion, preserves the stack across stalls and validates completed IDs against the sequence of issued IDs for `sceGeListSync`.

The comparison used Haven City Streets in slot 1, a jump every 240 updates, HLE audio and a 300% CPU clock. The speed limiter was disabled for this memory test. Both runs sampled the application heap with `mallinfo()` every 450 updates.

| Scheduler | Heap in use at 5,400 | At 19,800 | At 31,500 |
|---|---:|---:|---:|
| Kept completed lists | 52.64 MB | 60.87 MB | Allocation failed at 20,112 |
| Released completed lists | 49.49 MB | 49.52 MB | 49.49 MB |

With the fix, the heap arena stayed at 53.08 MB from update 5,400 through 31,500. Gameplay and audio calls continued past the original failure.

## Reproduce the route

Build with the [ARM11 toolchain and PSMF decoder](README.md#new-nintendo-3ds). Install your own disc and save on the virtual SD card under `3ds/daxter`. The Hotel save is `ms0/PSP/SAVEDATA/UCUS98618DATA02`. For manual play, build normally, open **Load Game** and choose **Westside Hotel**. For repeatable input, set the test-only header for one compilation.

```sh
PSPRISM_3DS_INPUT_SCRIPT="$PWD/tests/fixtures/daxter_hotel.hpp" \
  build/bin/psprism compile /path/to/Daxter.iso --backend n3ds -o build/replay/daxter
python3 tools/run_azahar.py build/replay/daxter/daxter.3dsx --cpu 300
```

The launcher opens `Azahar.app` on macOS. It keeps settings under `~/Library/Application Support/PSPRISM/Azahar`, copies controls, layout and audio settings on first use and shares the normal virtual SD card. Use `--sdmc /path/to/sdmc` for a test copy. Quit that instance before changing the clock with `--cpu 100`.

The fixture selects the third slot only in a load dialog with a matching Hotel description. Check for `[psprism:replay] WESTSIDE HOTEL slot=3 frame=366` in `3ds/daxter/psprism.log`. It moves forward at frames 570–619, diagonally at 630–644, left at 740–764, back at 777–812 and right at 940–973. Manual control resumes after frame 1140. The regular build has no scripted input.

To repeat the streaming and memory check, substitute `tests/fixtures/daxter_haven.hpp` for the Hotel header and put **Haven City Streets** in slot 1. Enable `azahar-hle-audio` for Azahar's HLE mixer when DSP firmware is absent. Check the log for `HAVEN CITY STREETS slot=1` and the `[psprism:heap]` samples through frame 31,500. The fixture then returns control to the player. The normal speed limiter works for this check.

Use empty files in `3ds/daxter` to select diagnostics. Restart after changing them and copy the log before the next launch.

| File | Effect |
|---|---|
| `profile-frames` | Log guest frames, complete GE submissions, PICA passes, elapsed time and longest interval every 30 frames. |
| `cpu-vertices` | Force the CPU reference path in the same binary. Remove it for PICA200. |
| `profile-vertices` | Time vertex processing and sample ARM11 stages every 30 frames. |
| `profile-ge` | Log GE interpretation and Citro3D phase timing every eight frames. |
| `trace-ge` | With GE profiling enabled, create this file during gameplay to record two frames in `ge-checkpoint.pgtr`. Remove it afterwards. |
| `trace-imports` | Report guest thread imports and semaphore waits for diagnosing stalls. |

For FPS measurements enable only `profile-frames` and, for the CPU row, `cpu-vertices`. Check the route and App counter in Azahar. Compare complete log windows with the following commands.

```sh
python3 tools/measure_n3ds.py --after 420 --end 1140 cpu300.log pica300.log pica100.log
python3 tools/measure_n3ds.py --after 960 --end 1140 cpu300.log pica300.log pica100.log
```

## Where ARM11 time went

The initial Hotel CPU profile at 100% clock measured 107.42 ms/frame in the vertex loop. Lighting alone took an estimated 46.92 ms, decoding 21.62 ms, position transformation 20.41 ms, skinning 13.05 ms and UV generation 4.55 ms. This profile preceded the ARM11 and renderer changes.

For the comparison below both paths use the optimized ARM11 backend at **300% clock**. These are separate profiling runs. Values are emulated elapsed milliseconds per frame, measured with `svcGetSystemTick`. The phase estimates sample about one vertex in 32 and subtract timer overhead. The independently timed loop includes instrumentation, so the columns need not sum to the loop time.

| View and path | Decode | Skinning | Lighting | UV | Position | CPU vertex loop | Pack for PICA |
|---|---:|---:|---:|---:|---:|---:|---:|
| Start, CPU | 7.54 | 3.14 | 13.17 | 1.59 | 7.44 | 31.89 | 0 |
| Start, PICA200 | 0.17 | 0.03 | 0.07 | 0.06 | 0.06 | 0.32 | 3.35 |
| Final view, CPU | 13.94 | 5.05 | 25.10 | 2.86 | 13.75 | 58.76 | 0 |
| Final view, PICA200 | 0.17 | 0.03 | 0.12 | 0.06 | 0.06 | 0.32 | 5.75 |

The 30-frame samples ending at 451 and 1021 sent 484,620 of 501,600 vertices (96.6%) and 891,494 of 908,474 (98.1%) through the packed path. Refract snapshots source bytes and uniforms, groups compatible consecutive triangle strips and stages their winding-preserving bridges on the display worker. PICA200 unpacks attributes, applies bone matrices, evaluates lighting, generates UVs including projected and shade mappings, and transforms positions. Unsupported layouts, through-mode draws, morphing, clears, rectangles and fans retain CPU processing.

### Image comparison

A diagnostic build submitted both paths from the same GE commands and vertex bytes at frames 430, 450, 510, 585, 610, 645, 665, 700, 960, 980 and 1020. Each comparison used the 400 × 226 active image, excluding seven black rows at each edge. Across these pairs 99.32–99.85% of pixels matched exactly. Mean absolute error per channel ranged from 0.0018 to 0.0068 on a 0–255 scale. Separate runs can drift in animation timing even with identical input. Capture timing was excluded from the FPS results.

## GE lists and command buffers

Three eight-frame intervals ending at 431, 439 and 447 measured the start view. The final view uses 999, 1007 and 1015. Fetch and decode is included in GE processing. The display worker runs concurrently, so its staging and command construction times overlap guest execution.

| View and path | GE words/frame | Fetch and decode | Other than PRIM | PRIM | PICA commands/render | Staging/render |
|---|---:|---:|---:|---:|---:|---:|
| Start, CPU | 42,078 | 1.20 ms | 6.62 ms | 44.31 ms | 17.17 ms | 3.73 ms |
| Start, PICA200 | 41,778 | 1.19 ms | 8.06 ms | 8.18 ms | 4.68 ms | 1.52 ms |
| Final view, CPU | 72,945 | 2.25 ms | 11.19 ms | 80.70 ms | 31.45 ms | 6.82 ms |
| Final view, PICA200 | 73,041 | 2.14 ms | 13.69 ms | 13.33 ms | 7.08 ms | 2.60 ms |

The earlier CPU baseline at 100% clock measured 41,707 GE words/frame, 12.60 ms fetch and decode, 29.86 ms outside PRIM, 249.72 ms in PRIM, 51.50 ms command construction and 11.25 ms staging per render. These numbers include the original slower command path. All gameplay runs include the bounded semaphore recheck that fixed an intro stall.

Run `python3 tools/ge_call_reuse.py ge-checkpoint.pgtr` on the two-frame Hotel trace. It contained 83,419 executed words, 3,676 returning CALLs and 545 distinct targets. Frequently used targets included `0x08e64e48` (406 calls, 8 words), `0x041d8000` (368 calls, 12 words with a nested CALL) and `0x04160000` (114 calls, 162 words, 22.1% of all words).

At 104 targets the same PC contained different command bytes. Another 158 targets changed only in a descendant. Comparing the complete execution against the most recent version per address yielded 2,702 potential hits (73.5%) before validation costs. A future decoded-list cache would need to compare exact bytes, resolve child addresses against live BASE and OFFSETADDR, verify each child, preserve stalls, callbacks and command budgets, and reread mutable draw inputs. These runs used no command-list cache. The interpreter reads live runs of matrix and padding commands, bounded by the current stall and budget.
