# How Unbarreled works

A one-page map of the code. CONTRIBUTING.md lists the files and how to build and test; this explains how the parts
fit together. Unbarreled is built on LAS Recomp, so some code and comments still talk about Link's Awakening.

## From the game files to a running game

1. **Game files.** The player picks a folder with their own game files (`exefs/` and `romfs/`). The start screen
   (`runtime/ui/launcher.mm`) checks the game version by the main program's build ID (1.0.0 and 1.1.0 are
   supported). Nothing from the game ships with the app.
2. **Recompiling.** `tools/gen.py` (with `lifter.py`, `passes.py`, `simd_c.py`) turns the AArch64 code of
   `exefs/main` and `exefs/sdk` into C, one C function per game function. Indirect calls go through a lookup table
   from guest address to function (`runtime/dispatch.c`). FP and SIMD instructions become C helpers
   (`runtime/simd.h`, `simd_fp.h`) that match the Switch CPU's results, fused multiply-add included.
3. **Code patches.** While generating, `tools/patches_dkcr.py` changes specific instructions. Every patch checks the
   original instruction word first, so a wrong address or version fails the build instead of patching the wrong
   thing. Its hooks call into the runtime (`runtime/hle/hooks.c`): the one at the start of the game's `dk3ds.Main.Update`
   applies the Cheats tab once a frame (`runtime/hle/cheats.c`).
4. **Building on the player's machine.** In a release, the start screen runs the frozen generator and a bundled
   compiler (zig) to build the game code library from the player's files (`runtime/gamebuild.c`). The pieces are
   cached, so an update only rebuilds what changed. The C is split into files at fixed game addresses
   (`tools/chunk_bounds.py`), so a change to one function only rebuilds its own file. In a source checkout,
   `make gen` and `make` do the same.
5. **Loading.** `runtime/loader.c` loads the game code library (`runtime/gamelib.c`) and binds its imports, host
   (HLE) replacements first. `runtime/romfs_build.c` lays out the game's RomFS from the player's `romfs/` folder
   and the mods in `mods/`, without copying the data.

## The host: standing in for the Switch

- **Kernel** (`runtime/kernel.c`): threads, mutexes, condition variables, events and memory, mapped onto host
  threads and memory. Guest threads are ordinary host threads.
- **Services** (`runtime/services/`): file system and saves (`fs.c`), controllers (`hid_set.c`), audio, time,
  accounts and applet messages, enough for this game.
- **HLE** (`runtime/hle/`): replacements for SDK functions (libc, heaps, input, movies, the display and its 60 Hz
  vsync in `vi.c`) and frame pacing (`framepace.c`).
- **Online play** (`runtime/hle/netplay.c`, with `det.c`): two copies of the game run in lockstep, sending only each
  player's controller. The game's main thread starts each frame when it reads player 1's controller
  (`det_main_frame`); from there the clock and the game's sound clock move one frame per frame
  (`kernel.c det_ticks`, `services/audio.c audio_det_frame`), and the friends' agreed input is set. The host's save
  and the settings that change the game go to the friend first. Each scene starts together, and a fingerprint of the
  game (the players and its random numbers) is compared every second.
- **Addresses**: everything that touches the game's memory or code by address reads it from the version tables in
  `runtime/game_addresses/` through `GA(NAME)`, so one source supports both game versions.

## Graphics

The game draws through NVN, the Switch's GPU API, with shaders compiled for the Switch GPU (Maxwell).

1. **Recording** (`runtime/nvn/cmdbuf.c`, `objects.c`): the game's NVN calls are recorded into command lists, with
   its textures, buffers and state.
2. **Render thread** (`runtime/nvn/rqueue.c`): the lists are translated and run on a thread of our own, so the game
   can start the next frame meanwhile.
3. **Backend**: Vulkan (`runtime/nvn/vulkan/`, with the Vulkan Memory Allocator) turns the recorded commands into
   render passes, pipelines and draws.
4. **Shaders** (`runtime/nvn/maxwell/translate.c`): the translator turns Maxwell shader code into GLSL for Vulkan.
   It's the most delicate part of the renderer: most GPU-specific bugs end up here.
5. **Shader preparation** (`runtime/nvn/shader_prep.c`, `shader_seen.c`): shader variants are translated and built
   into pipelines before the game needs them, so a first visit anywhere has no compile hitch or pop-in. The shipped
   list (`shader_variants.txt`) holds records only, never shader code: each variant's pipeline state and its
   shaders' hashes, from play sessions of both releases (1.0.0 and 1.1.0 share few shaders). The code is found by
   hash in the player's own game files: Unity's Shader objects (LZ4 blocks) and ComputeShader objects in
   `romfs/Data`. After the shipped list come the variants this player met that it lacks
   (`cache/shader_seen.txt`, their code kept in `cache/shader_code.bin`). A first start (or a new build, GPU or
   driver) prepares before the game's first frame, with "Preparing shaders" and a bar on the black window; later
   starts load from the caches in the background while the game boots, on the build workers' low-priority queue.
   Those caches are a few files read front to back, for hard drives: the index of the game files' shaders
   (`cache/shader_index.bin`, used while the game files are unchanged) and the SPIR-V (`cache/spirv.pack`).
   With Settings > Prepare all shaders, that first run also builds every other program of the game files (a fragment
   shader and the vertex shader stored after it: about 4,900 in 1.1.0) into a store on disk
   (`vulkan/progstore.c`, `cache/programs.pack`), from which the game reads one when it first draws with
   it. Each game version's programs are built once: the store notes which versions it has whole.
6. **Texture replacements** (`runtime/nvn/texpatch.c`): the game's button prompt sheets are recognised by size,
   format and hash and redrawn in the chosen style (Xbox, Xbox 360, PlayStation, PlayStation 4 and 3, Nintendo).
7. **Output** (`output_scale.c`, `pace.c`): resolution, AMD FSR 1, SMAA, and frame pacing.
8. **HDR** (Video tab, `runtime/nvn/vulkan/device.c`): the game lights its scene in float and clips it to white only
   when it copies it into its 8-bit window texture. With HDR on, that texture is made in float (`textures.c`), the
   window's images become float canvases, and the last step turns the canvas into scRGB (1.0 = 80 nits): white at
   the paper white, the highlights above it rolled off into the peak. Both are Auto by default: the desktop's white
   and the display's peak, as Windows reports them (through SDL). It falls back to SDR while the window's display
   isn't in HDR mode.

Per-GPU defaults in the Vulkan backend are listed in [vulkan-gpu-defaults.md](vulkan-gpu-defaults.md).

## Menus and settings

The overlay menu and the start screen use Dear ImGui (`runtime/ui/`, `third_party/imgui`). Settings live in
`runtime/settings.c` and are saved in `unbarreled.ini` in the Unbarreled folder. Menu text is English in the code,
with translation tables per language.

## Debugging

Most debug and test switches are environment variables: see [debug-hooks.md](debug-hooks.md). The log is
`unbarreled.log` in the Unbarreled folder. A crash names the guest address (`main+0x...`), which `tools/sym.py`
maps to the game's code.
