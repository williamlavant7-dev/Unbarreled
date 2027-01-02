# Debug and test hooks

Unbarreled reads a set of `LARECOMP_*` environment variables. They are for development and testing, not for players:
scripted test runs, screenshots, logging, and A/B switches for renderer and timing code. Most are read once, at
startup or at first use, so set them before launching. Hooks that take a frame number act at that presented frame
(the count starts at 0 when the app starts and goes on across in-game reboots).

This page lists the hooks a contributor is likely to need. It is not complete: the full list is in the code
(`grep -rn 'getenv("LARECOMP_\|ENV("LARECOMP_' runtime/`), and the comment next to each read explains it.

Unless a row says otherwise, "1" means any value turns the hook on, and "0 / 1" means the value is read as a number
(0 off, anything else on). Paths are relative to the working directory. Test output goes to `build/`.

A typical test run, from a source checkout with your game files in `extracted/`:

```sh
LARECOMP_NO_AUDIO=1 LARECOMP_NO_MOVIE_AUDIO=1 LARECOMP_SAVE_DIR=build/testsave \
LARECOMP_SETTINGS=build/test.ini LARECOMP_INPUT="1500:A:6,1900:A:6" tools/shot.sh 3200
```

Put a copy of a save in `build/testsave/` first, so the run never touches real saves.
`tools/shot.sh <frame> [max seconds]` runs `./build/unbarreled extracted` with your `LARECOMP_*` variables, saves the
window at that frame to `build/window.png` and exits.

## Running and test runs

| Variable | Values | What it does |
|---|---|---|
| `LARECOMP_NO_LAUNCHER` | 1 / 0 | Skip the start screen and boot straight into the game. Where the start screen would come up later, the app exits instead. |
| `LARECOMP_FORCE_LAUNCHER` | 1 | Show the start screen even when `LARECOMP_INPUT` is set (which normally skips it). |
| `LARECOMP_LAUNCHER_AUTOPLAY` | 1, `once` | Press PLAY on the start screen at once. `once`: only the first time, so a "Title screen" reboot stays on the start screen. |
| `LARECOMP_LAUNCHER_PLAY_AT` | seconds | Press PLAY on the start screen that many seconds in. |
| `LARECOMP_LAUNCHER_KEYS` | `frame:key,...` | Press keys on the start screen (and the first start's window) at those frames (`left right up down enter esc`, controller `pl pr pu pd pa pb`). |
| `LARECOMP_NO_MODS` | 1 | Leave out the RomFS mods in `mods/` (each `mods/<name>/romfs/` is laid over the game's files). |
| `LARECOMP_NO_UPDATE_CHECK` | 1 | Skip the update check on the start screen. |
| `LARECOMP_INPUT` | script (see below) | Scripted controller input for player 1. Also skips the start screen and blocks your own input. |
| `LARECOMP_INPUT2` | script (same format) | Scripted controller input for player 2 (controller id 1), connected from the start. For two-player tests. |
| `LARECOMP_SHAKE` | `frame:frames,...` | The controller shaken hard for that many frames, with or without a controller (motion controls tests: needs `motion_controls = 1` in the settings file). |
| `LARECOMP_NO_USER_INPUT` | 0 / 1 | Ignore keyboard, mouse and controllers. On by default when a scripted input hook is set; `0` lets your input through during a scripted run. |
| `LARECOMP_HOST_INPUT` | script (see below) | Scripted host input that goes through the bindings and menus like a player's: keys, controller buttons, typing, mouse, window resize, screenshots. |
| `LARECOMP_BIND_TEST` | `frame:pad\|key:<input>:<host>,...` | Start a rebind capture of `<input>` (a `bind_*` name such as `a`, `zl`) at that frame and press `<host>` 90 frames later (`esc` cancels, `wait` times out). `frame:reset:pad\|key` resets to defaults. |
| `LARECOMP_KBD_AUTO` | text | Answer the game's keyboard dialog (name entry) with this text at once. |
| `LARECOMP_PAD_TYPE` | `xbox`, `playstation` (or `ps`), other = Nintendo | Pretend the controller is of this family (button labels and confirm/back layout). |
| `LARECOMP_PAD_PICTURES` | `<p1>,<p2>` | Controller Selection's picture for each player (and player 1's on its Details page): 0 the game's own, 1 Xbox 360, 2 Xbox, 3 PlayStation, 4 keyboard and mouse (runtime/hle/input.c `input_pad_picture`). |
| `LARECOMP_REC_AT` | `start,stop` | Video recording (runtime/hle/record.c) started and stopped at those game frames, as F12 does. |
| `LARECOMP_REC_PAUSE_AT` | `pause,resume` | The recording paused and resumed at those game frames, as Shift+F12 does. |
| `LARECOMP_REC_SPLIT` | frames | The recording starts a new file every so many frames, as Split every does. |
| `LARECOMP_DET_AT` | `frame,frame,...` | Determinism tests (runtime/hle/det.c): a hash of every 64 KB of game memory and a screenshot at those frames, into `LARECOMP_DET_DIR`; logs the frames the game read its files. |
| `LARECOMP_DET_CLOCK` | `1` | From the first frame, the game's clock and date move one frame per game frame (counted where the game's main thread reads player 1's controller; not real time), the system's random entropy is fixed, and with `LARECOMP_NO_AUDIO` the game's sound is given back a frame's worth at each frame, after its other threads have finished their work. Online play does the same. |
| `LARECOMP_DET_SYNC` | `1` | Each frame waits until the game's other threads are blocked, so loads end on (nearly) the same frame every run. |
| `LARECOMP_DET_GAME` | `1` | Each frame, a line in `LARECOMP_DET_DIR/game.txt`: the scene, the game's tick since the scene started, a hash of every level object's position and state, DK's position and the random state. Two runs' files lined up by scene and tick show where the game itself drifts. |
| `LARECOMP_DET_OBJS` | `scene:from-to` | Every level object (id, kind, active, position) at those ticks of that scene, into `LARECOMP_DET_DIR/objs.txt`. |
| `LARECOMP_DET_RNG` | `save:file` / `load:file` | The game's random state while each scene loads: written by one run, put in place by another, as a netplay host would send its own. |
| `LARECOMP_DET_AUDIO_ALIGN` | samples | With `LARECOMP_DET_CLOCK` (or online): at each scene start, silent sound buffers up to a multiple of this many samples, so the game's sound clock starts each scene at the same point. |
| `LARECOMP_NET_TEST` | `host` / `join` | Online play test (runtime/hle/netplay.c): host or join at once. Each side writes its code to `LARECOMP_NET_CODES/<role>.code` and connects to the other's. Two windows on one PC can play this way. |
| `LARECOMP_NET_CODES` | folder | The folder the test codes go in (needed with `LARECOMP_NET_TEST`). |
| `LARECOMP_NET_NO_STUN` | `1` | Online: don't ask the internet for this PC's address; the code has the local network address only. |
| `LARECOMP_NET_PORT` | port | Online: the UDP port to use (any free port if not set). |
| `LARECOMP_NET_DELAY` | frames | Online: a fixed input delay (the host's sets both). Not set, the host picks one at each scene from the ping, 3 frames at least. |
| `LARECOMP_NET_LAG` | ms[,jitter ms[,loss %]] | Online: this game's packets are held back that long, plus a random part up to the jitter, and that share are dropped. Set it on both windows to test a friend far away on one PC. |
| `LARECOMP_INPUT_LEVEL` | as `LARECOMP_INPUT` | Scripted input timed by the game's ticks from the start of scene `LARECOMP_INPUT_SCENE` (default 3: the first level after the title and world map), so runs whose loads end on different frames get the same presses. |
| `LARECOMP_REC_DIR` | folder | Where video recordings go, instead of the `recordings` folder next to the exe. Test runs should set it. |
| `LARECOMP_REC_SLOW` | ms | Video recording: each frame takes that much longer to encode, as on a slow PC (the game should slow down, the video not drop frames). |
| `LARECOMP_SAVE_DIR` | folder | Use this folder for save slots (`save_0/savedata0.bin` ...) instead of the normal save folder. Test runs should always set it to a scratch copy. |
| `LARECOMP_SETTINGS` | file path | Use this settings file instead of `unbarreled.ini`, so test runs never change the player's settings. |
| `LARECOMP_DATA_ROOT` | folder | Use this folder as the data folder (game files copy, settings, saves, caches). |
| `LARECOMP_NO_AUDIO` | 1 / 0 | No audio output at all (game and menu sounds). `0` keeps sound. |
| `LARECOMP_NO_MOVIE_AUDIO` | 1 | Play movies without their audio track. |
| `LARECOMP_WINDOW` | `WxH` | Window size in points (default: the remembered size, else 1280x720). Also stops fullscreen. |
| `LARECOMP_WINDOW_POS` | `x,y` | Window position. |
| `LARECOMP_HIDDEN` | 1 | Never show the window: renders off screen without taking focus. The game also keeps running when unfocused. |
| `LARECOMP_SCALE` | number | Force the render height in units of 1080 lines (`0.5` = 540 lines, `1` = 1080, `2` = 2160). Overrides the resolution setting. |
| `LARECOMP_WINDOW_SHOT` | frame | Save the final window image (game and menus) at that frame. |
| `LARECOMP_SHOT_PATH` | file path | Where `LARECOMP_WINDOW_SHOT` (and the start screen shot) is saved. Default `build/window.png`. |
| `LARECOMP_EXIT_AFTER_SHOT` | 1 | Exit right after the `LARECOMP_WINDOW_SHOT` image is saved. |
| `LARECOMP_SHOT_AT` | `frame,frame,...` (ascending) | Save the game image at each frame to `build/frames/frame_N.png`. |
| `LARECOMP_SHOTS` | `frame,frame,...` | Save the window at each frame to `build/shots_<SHOT_ID>_<frame>.png` (a filmstrip of one run). |
| `LARECOMP_SCREENSHOT_EVERY` | frames | Save the game image every N frames to `build/frame_N.png`. |
| `LARECOMP_REBOOT_AT` | `frame:game\|title,...` | At that frame, reboot the game in place (`game`), or go back to the start screen (`title`). |

### LARECOMP_INPUT format

A comma-separated list of `frame:BUTTON:length` entries. The button is held from `frame` for `length` frames (default
10 when the length is left out). Entries may overlap to hold several buttons at once.

- Buttons: `A B X Y L R ZL ZR PLUS MINUS LSTICK RSTICK` and the D-pad `LEFT UP RIGHT DOWN`.
- Left stick: `STICK_UP`, `STICK_DOWN`, `STICK_LEFT`, `STICK_RIGHT`, or `STICK_<degrees>` for any angle (`STICK_0` is
  right, `STICK_90` up, `STICK_45` up-right).
- Right stick: `RSTICK_UP`, `RSTICK_DOWN`, `RSTICK_LEFT`, `RSTICK_RIGHT`.

For example, press A twice, then walk right for a second:

```
LARECOMP_INPUT="1500:A:6,1900:A:6,2300:STICK_RIGHT:60"
```

### LARECOMP_HOST_INPUT format

Comma-separated entries, each starting with a frame:

- `frame:key:<SDL key name>:frames`, `frame:pad:<button>:frames`: hold a key or controller button (names as in the
  `bind_*` lines of `unbarreled.ini`, e.g. `Z`, `Keypad 0`, `south`, `ltrigger`).
- `frame:lstick:<x>/<y>:frames`: hold the left stick at raw SDL units.
- `frame:sdlkey:<key>:frames`, `frame:sdlpad:<button>:frames`, `frame:sdlaxis:<axis>=<value>:frames`: send real SDL
  events, which reach menus and the on-screen keyboard first.
- `frame:type:<text>`: type text as key events (`{Escape}` presses that key). No `,` or `:` in the text.
- `frame:mouse:<dx>/<dy>`, `frame:mouse:click`: move or click the mouse.
- `frame:shot:<name>`: save the window to `build/<name>.png`.
- `frame:resize:<W>x<H>`: resize the window.
- `frame:move:<x>/<y>`: move the window to that position (another display, in points).

## Gameplay features and menus

| Variable | Values | What it does |
|---|---|---|
| `LARECOMP_PROMPTS` | `xbox`, `xbox360`, `playstation`, `ps4`, `ps3`, `nintendo`, other = auto | Force the button icon style. |
| `LARECOMP_MENU_ROW` | row | Draw the menu page's nth row (from 0) as selected (screenshots of the selection's look). |
| `LARECOMP_MENU_PRESS` | `label,label,...` | Press those menu rows (their English labels) in turn, each once it's drawn, a second apart. A new process the game starts doesn't press them again. |
| `LARECOMP_PROMPTS_UNTIL` | frame | `LARECOMP_PROMPTS` only until that frame, then the setting (tests a live change). |
| `LARECOMP_TEX_DUMP` | `1` or a size | Save each new texture up to 512x512 (or up to that size) once, as `build/texdump/<w>x<h>_<format>_<hash>.png`; the hash is the one `runtime/nvn/texpatch.c` matches on. |
| `LARECOMP_CHEATS` | `invincible`, `lives`, `coins`, `items`, `crashguard`, `diddy`, `rambi`, `super`, `extras`, `levels`, `mirror`, `orbs`, `speed<percent>`, comma-separated | Turn those cheats on for this run (not saved); `mirror` gives the Mirror Mode award and `orbs` the 8 Rare Orbs once a save is loaded. |
| `LARECOMP_CHEATS_LOG` | 1 | Log the player's item counts and their most whenever they change, as `item:count/most` by `NPlayerState.EItemType` (1 banana coins, 11 lives, 18-28 Cranky's items, 29-36 the Rare Orbs, 54 the Mirror Mode award). |
| `LARECOMP_TEXPATCH_ANY` | 1 | Redraw the game's button sheets even when their data hash isn't one we know (a new game release: the log prints each candidate's hash for `runtime/nvn/texpatch.c`). |
| `LARECOMP_MENU_AT` | frame | Open the overlay menu at that frame. |
| `LARECOMP_MENU_TAB` | page number | The page the overlay menu opens on: `9` Quit, `10` Reset. Other numbers open Settings on that tab. |
| `LARECOMP_MENU_BAR` | entry number | Open the menu bar alone, its cursor on that entry: `0` Settings, `1` Reset, `2` Quit, `3` the close button. |
| `LARECOMP_TOUCH_SHOW_INPUT` | 0 / 1 | iPhone, iPad and Android: show scripted input (`LARECOMP_INPUT`) on the touch controls, the buttons lit and the stick moved. |
| `LARECOMP_UPDATE_TAGS` | `tag,tag,...` | The update check sees these release tags instead of asking GitHub (no network). |
| `LARECOMP_FONT` | font file | Use this file for the system fonts the game asks for (.ttf, .otf, .ttc, .bfttf). |

## Logging and diagnostics

All of these write to the log (`unbarreled.log` in the Unbarreled folder, or the run's redirected output).

| Variable | Values | What it does |
|---|---|---|
| `LARECOMP_FPS_INTERVAL` | seconds | How often the fps line is logged (default 2). |
| `LARECOMP_LOG_HITCH_MS` | ms | Log every gap between presents longer than this. |
| `LARECOMP_SLOW_FRAME_MS` | ms | Log a `[slow]` line for frames slower than this, with what the renderer did (default 50, 0 off). |
| `LARECOMP_SLOW_FRAME_ALL` | 1 | Log `[slow]` lines during loads too, with no limit a minute (loading screen tests). |
| `LARECOMP_HANG_DUMP` | seconds | Write a `[hang]` dump when the game or renderer is stuck this long (default 30, 0 off). |
| `LARECOMP_HANG_REGS` | 1 | In the `[hang]` dump: each thread's registers as its wait left them. |
| `LARECOMP_HANG_FINDPTR` | hex value | In the `[hang]` dump: where an 8-byte word equal to it lies, within 16 MB of it (what points to an object, e.g. a semaphore's owner). |
| `LARECOMP_HANG_MEM` | `addr,len;...` (hex) | In the `[hang]` dump: those ranges of guest memory. |
| `LARECOMP_LOG_FILES` | 1 | Log each game file read. |
| `LARECOMP_LOG_INTERVAL` | 1 | Log each change of the game's present interval (its 60 / 30 fps mode). |
| `LARECOMP_LOG_DYNRES` | 1 | Log every dynamic resolution decision, not only the steps. |
| `LARECOMP_LOG_WEATHER` | 1 | Log the weather cycle's clock stopping and going on. |
| `LARECOMP_METAL_HUD` | 1 | Mac, iPhone and iPad. Set by the app itself when it starts with the Metal HUD setting on; not needed by hand. |
| `LARECOMP_FNPROF` | `from:to` (frames) | Sample which game functions run between those frames, to `build/fnprof.txt`. `0:<to>` starts at process start. |
| `LARECOMP_DEBUG_FRAME` | frame | Dump that frame's render passes to `build/pass_NNN.png` (relative to the data folder) and log its draws (F9 does the same for the next frame). |
| `LARECOMP_DEBUG_FRAMES` | count | With `LARECOMP_DEBUG_FRAME` (Vulkan): dump that many frames in a row. On Vulkan the debug frame also logs each pass's attachments and load ops, its colour and depth clears, and each draw's depth / stencil state. |
| `LARECOMP_DEBUG_DRAWS` | pass number | With `LARECOMP_DEBUG_FRAME` (Vulkan): save the render target after each draw of that pass (`build/draw_NNN.png`), and each pass's target as it starts (`pass_NNN_begin.png`). The debug frame's draw log also lists vertex attribute formats, index / vertex buffer addresses and (with `LARECOMP_DEBUG_DATA`) vertex constant buffers. |
| `LARECOMP_DBG_FS` | `<fs code addr hex>:<pc hex>:<reg>` | That fragment shader outputs the register's value after that instruction as grey (`+1000` / `+2000`: its low / high f16; pc `ffffffff`: white). Vulkan needs `LARECOMP_VK_NO_SPIRV_CACHE=1` too. |
| `LARECOMP_LOG_FSHASH` | 1 | In the debug frame: log each fragment shader's hash (for `LARECOMP_SKIP_FSHASH`). |
| `LARECOMP_SHADER_ALL` | 0 / 1 | Settings > Prepare all shaders, for a test run. A run closed early goes on from there at the next start. |
| `LARECOMP_STATUS_SHOT` | file path | Save the "Preparing shaders" window there, about 2 seconds in. |
| `LARECOMP_SKIP_FSHASH` | `hash,hash,...` (hex) | Drop draws that use these fragment shaders, to find which draw makes what. |
| `LARECOMP_DUMP_SHADERS` | 1 | Write each program's game shader code to `build/shaders/` (Metal). |
| `LARECOMP_SAVE_MSL` | 1 | Write translated shaders to `build/msl/` (Metal) or `build/glsl/` (Vulkan), with the source pc as comments. |
| `LARECOMP_HLE_SKIP` | text | Turn off the host replacement of game functions whose name contains this text. |

## Rendering (shared)

These work on both Metal and Vulkan unless noted.

| Variable | Values | What it does |
|---|---|---|
| `LARECOMP_RENDER_THREAD` | 0 | Translate and submit the game's command lists on the game's GPU thread instead of a separate render thread. |
| `LARECOMP_GPU_OVERLAP` | 0 / 1 | Let the CPU run a frame ahead of the GPU (Vulkan: on by default where supported; Metal: off, the game reuses its vertex memory at once). |
| `LARECOMP_OVERLAP_WATCH` | 0 | Turn off the page-write tracking that GPU overlap uses to catch the game rewriting memory the GPU still reads. |
| `LARECOMP_CHUNK_PASSES` | number | Submit a command buffer every N render passes (default 8; 0 = one per frame). |
| `LARECOMP_SYNC_SHADERS` | 1 | Compile shaders on first use and wait for them, instead of in the background (repeatable tests). |
| `LARECOMP_SHADER_PREP` | 0 / 1 | 1: run the shader preparation at boot, before the game's first frame. 0: don't run it. Unset: before the first frame on a first start (no `cache/shader_prep_<version>.tag` for this list, build, GPU and driver), else in the background while the game boots. |
| `LARECOMP_STATUS_SHOT` | file.png | Save the "Preparing shaders" screen of a first start (about 2 s in) to this file. |
| `LARECOMP_INTEGRATED` | 0 / 1 | Treat the GPU as dedicated (0) or integrated (1) when picking default video settings. |
| `LARECOMP_DYN_TEST` | number | Pin Dynamic resolution at this render height (units of 1080 lines). |
| `LARECOMP_GAME_DYNRES` | 1 | Turn the game's own dynamic resolution back on (it is off by default). |
| `LARECOMP_NO_SCALE` | 1 | Keep all render targets at the game's own size (no resolution scaling). |
| `LARECOMP_AO_SCALE` | 1 to 4 | Draw the game's ambient occlusion at this many times the Switch's size, whatever the setting and render scale. |
| `LARECOMP_AO_SCALED` | 1 | Scale the ambient occlusion with the frame, as before issue #356 (shows the old haze and dither). |
| `LARECOMP_SHADOW_SCALE` | 0.5 to 4 | Draw the game's shadow map at this many times the Switch's size, whatever the setting. |
| `LARECOMP_SHADOW_BIAS_RAW` | 1 | Keep the game's polygon offset slope in the shadow map as it is, instead of scaling it with the map's size (A/B tests). |
| `LARECOMP_AO_NO_GRID` | 1 | Leave the ambient occlusion shaders on the game's own pixel grid when the AO is larger than the Switch's. |
| `LARECOMP_NO_FRAME_CLEAR` | 1 (Vulkan: 0 / 1) | Don't clear scene render targets at their first use each frame. On Vulkan the default is no clears on integrated GPUs. |
| `LARECOMP_TEX_FULLHASH` | 1 | Hash every texture in full each time instead of the faster partial checks. |
| `LARECOMP_WIDE_TEST` | ratio | Pretend the window has this shape, relative to 16:9 (e.g. `1.3125` for 21:9). |

## Metal

| Variable | Values | What it does |
|---|---|---|
| `LARECOMP_METAL_ARCHIVE` | 0 / 1 | Use a Metal binary archive for pipelines (off by default; off removes the archive). |
| `LARECOMP_SHADER_SALT` | text | Tag shader sources so Metal's disk cache misses, to measure cold compiles. |
| `LARECOMP_DISPLAY_SYNC` | 0 / 1 | The layer's display sync off / on, whatever the VSync setting. |
| `LARECOMP_WINDOW_MAX_MB` | MB | (Mac) As if the largest Metal buffer were this small (12288 on an M3 with 24 GB; less on smaller Macs), for trying how the game memory window is shared with the GPU. |
| `LARECOMP_WINDOW_PARTS` | `1` / `0` | (Mac) The game memory window in 16 MB parts, wrapped as draws reach them (the default where one buffer can't span its 16 GB), or as one buffer: the game then gets only as many addresses as that spans, and with 4096 MB it crashes on the way to the world map. |
| `LARECOMP_PRESENT_DEADLINE` | 0 | Present without the one-frame deadline. |
| `LARECOMP_MTL_COUNTER` | `cpu` | Give the game's GPU timing counters the host clock only. |
| `LARECOMP_SYNC_SUBMIT` | 1 | Wait for the GPU after each command list submit (old behaviour). |
| `LARECOMP_ASYNC_SHOTS` | `from,every,count` | Save game frames without stalling, to `build/aframes/`. |

## Vulkan

The per-GPU default switches are explained, with the GPUs they were tested on, in
[vulkan-gpu-defaults.md](vulkan-gpu-defaults.md). The log names each choice near the start (`[vk] ...` lines).

| Variable | Values | What it does |
|---|---|---|
| `LARECOMP_GPU` | index | Use this GPU (the index from the `[vk] gpu N:` log lines) instead of the first discrete one. |
| `LARECOMP_VK_BUILD_WAIT_MS` | ms | Vulkan: how long a frame's draws may wait in all for programs and pipelines still building before they are skipped (default 10; 0: skip at once, the old behaviour). |
| `LARECOMP_VK_CS_WAIT_MS` | ms | Vulkan: how long a frame's compute dispatches may wait in all for their shaders still building before they are skipped (default 100; 0: skip at once). |
| `LARECOMP_VK_PIPELINE_CACHE` | 0 | Start with an empty Vulkan pipeline cache (the saved one is written over as usual). The Android emulator hangs loading a large one. |
| `LARECOMP_VK_VALIDATION` | 1 | Turn the Khronos validation layer on (it must be installed) and log its warnings and errors (first 500). |
| `LARECOMP_VK_VALIDATION_STOP` | 1 | As `LARECOMP_VK_VALIDATION`, and exit at the first validation error. |
| `LARECOMP_VK_PRESENT` | `mailbox`, `fifo`, `immediate` | Present mode (default mailbox, fifo with frame generation). |
| `LARECOMP_VK_STRUCTURE` | 0 / 1 | Structured shaders (no jump loop). Default on for Mali and Adreno. |
| `LARECOMP_VK_STATIC_STACKS` | 0 / 1 | Static branch stacks in shaders. Default follows `LARECOMP_VK_STRUCTURE`'s GPU default. |
| `LARECOMP_VK_PUSH_CB` | 0 / 1 | Hot constant buffer words as push constants. Default on for Mali and Adreno. |
| `LARECOMP_VK_INLINE_C1` | 0 / 1 | Inline constant buffer 1 into shaders. Default on for Mali and Adreno. |
| `LARECOMP_VK_SPLIT_BARRIER` | 0 / 1 | Split pass barriers. Default on for Mali. |
| `LARECOMP_VK_STACK_ARRAYS` | 0 / 1 | Shader branch stacks as arrays (1) or variables (0). Default variables on Intel, arrays elsewhere. |
| `LARECOMP_VK_PLACEHOLDER_COLOR` | 0 / 1 | Add a placeholder colour attachment to depth-only passes. Default on for Intel. |
| `LARECOMP_VK_HEAP_DMABUF` | 0 / 1 | Guest heap as driver memory (Linux). Default on for RADV and PanVK. |
| `LARECOMP_VK_NO_GMEM` | 1 | Don't bind the guest heap to shaders as storage buffers. |
| `LARECOMP_VK_GMEM_LAZY` | 0 / 1 | Import the game's memory window to the GPU in 16 MB chunks as the game binds them. Default on (DKCR maps its memory sparsely across the window), except with the Linux dma-buf heap. |
| `LARECOMP_VK_GMEM_REMEMBER` | 1 | Import the chunks shaders reached last run (`cache/gmem_chunks.txt`) at the start. Off by default: with DKCR it led to device losses. |
| `LARECOMP_VK_GMEM_PREFETCH` | 0 | Turn off importing ahead: by default a helper thread imports the chunks earlier runs imported (`cache/gmem_prefetch.txt`) as soon as the game maps them, up to a quarter of the RAM, so the render thread doesn't stop for them mid-frame. The GPU still sees each chunk only once the game binds it. |
| `LARECOMP_OVERLAP_SNAP` | 1 | Copy storage buffers the CPU rewrites into a ring past the game's memory. Off by default: DKCR maps memory anywhere in the window, over the ring. |
| `LARECOMP_VK_NO_HOST_IMPORT` | 1 | Act as if the driver can't import host memory (tests the copy path on any GPU). |
| `LARECOMP_VK_HOST_IMPORT` | 1 | Android: import the guest heap even on a phone with under 10 GB of RAM (by default those use the copy path, issue #693). |
| `LARECOMP_VK_CPU_BC` | 1 | Decode BC textures on the CPU even where the driver lists them (tests the path used on drivers without BC4, BC5 or BC7, issue #693). |
| `LARECOMP_VK_TEX_AHEAD` | 0 | Turn off preparing textures ahead: by default low-priority helper threads deswizzle each block-compressed texture (and decode ASTC where the GPU has none) once the game flushes its storage, during loading screens, and the render thread uploads a few a frame before their first use. Off, that work runs at the first use, as before (150-380 ms frames as levels start). |
| `LARECOMP_VK_PRETRANSFORM` | 0 | Android: hand the system landscape window images to turn, instead of drawing them in the panel's own orientation (pre-rotation, the default). |
| `LARECOMP_VK_RECORDER` | 0 / 1 | Record Vulkan commands on a separate thread. Default on, except on Mali. |
| `LARECOMP_VK_PIPELINE_BINARY` | 0 / 1 | Our own pipeline binaries cache. Default on for AMD drivers only. |
| `LARECOMP_VK_DYN_VERTEX` | 0 | Keep the vertex layout in each pipeline instead of dynamic vertex input. |
| `LARECOMP_VK_OPT_FS` | 0 / 1 | Run spirv-opt on fragment and compute shaders. Default on for Mali. |
| `LARECOMP_VK_NO_SPIRV_CACHE` | 1 | Don't use the SPIR-V disk cache. |
| `LARECOMP_VK_SHADER_STATS` | 0 / 1 | Log each pipeline's driver statistics (registers, spills). |
| `LARECOMP_VK_D24` | 0 | Use D32S8 instead of D24S8 depth. |
| `LARECOMP_VK_LEAN_USAGE` | 0 / 1 | Fewer image usage flags. Default on for integrated GPUs. |
| `LARECOMP_VK_SMAA_STENCIL` | 0 / 1 | Stencil-masked SMAA. Default on for integrated GPUs. |
| `LARECOMP_VK_RING_SYSMEM` | 1 | Put the upload ring in system memory (tests a GPU without resizable BAR). |
| `LARECOMP_VK_GPU_TIMER` | 0 | No GPU timer. Dynamic resolution then goes by frame times. |
| `LARECOMP_VK_COUNTER` | `cpu`, `frozen`, `legacy` | How the game's GPU timing counters are filled. |
| `LARECOMP_VK_PROF` | 1 | Log time per present stage. |
| `LARECOMP_GPUPROF_AT` | `frame,frame,...` | Log a GPU pass profile of those frames. |
| `LARECOMP_LOG_SKIPS` | 0 / 1 | Log skipped draws and dispatches and why. |
| `LARECOMP_VK_DEVLOST_TRACE` | 0 / 1 | Log the steps before a device lost. |
| `LARECOMP_WRITE_TRACKING` | 0 | Linux: turn off write tracking of guest memory. |

## Frame pacing and performance

| Variable | Values | What it does |
|---|---|---|
| `LARECOMP_SIM_SLOW_FRAME_MS` | ms | Sleep this long every frame after frame 2600, to simulate a slow machine. |
| `LARECOMP_SLOW_FRAME_UNTIL` | frame | With `LARECOMP_SIM_SLOW_FRAME_MS`: stop at that frame (recovery tests). |
| `LARECOMP_SPIKE_MS` | ms | Stall the presenting thread this long every N frames. |
| `LARECOMP_SPIKE_EVERY` | frames | How often `LARECOMP_SPIKE_MS` stalls (default 60). |
| `LARECOMP_SPIKE_FROM` | frame | First frame for spikes (default 2700). |
| `LARECOMP_TICK_SCALE` | number | Scale the game's clock (default 1). |
| `LARECOMP_INTERP` | `on`, `off` (or `0`), `measure` | Override the frame generation setting. The setting is hidden for now (`FRAME_GENERATION_SHOWN`, `runtime/settings.h`), so `on` is the only way to turn it on. `measure` logs and matches without extra images. |
| `LARECOMP_INTERP_HZ` | Hz | Use this display refresh rate for frame generation instead of the one reported. |
| `LARECOMP_PCORE` | 0 | Linux / Windows: no pinning to performance cores. |
| `LARECOMP_PCORE_GUEST` | 0 | Linux: let game threads run on all cores. |
| `LARECOMP_THREAD_QOS` | 0 | macOS: don't raise game threads' QoS class. |
| `LARECOMP_CODE_READ_AHEAD` | 0 | Windows: don't read the whole game code library into memory when it loads (its pages are then read from the disk as they first run). |

## Game-code build

The game code library is built from the player's own extracted game files (`make gen` and `make` in a source checkout,
the first start's "Recompiling the game" window otherwise).

| Variable | Values | What it does |
|---|---|---|
| `LARECOMP_LAUNCHER_SHOT` | `frame[:update]` | On the first start's window: save `build/launcher.png` (or `LARECOMP_SHOT_PATH`) at that frame and stop. `:update`: the question about adding the update, whatever the game files. |
| `LARECOMP_ADD_UPDATE_FROM` | folder | Add game update (first start and Settings > General) takes this folder without the folder window. |
| `LARECOMP_GAME_LIB` | file path | Load the game code library from this path first. |
| `LARECOMP_GEN` | file path | Code generator to use instead of the bundled `dkcrgen`. |
| `LARECOMP_CC` | file path | Compiler to use instead of the bundled zig. |
| `LARECOMP_GUEST_BASE` | hex address | Builds with `DYN_BASE=1` only: start the guest window here (4 GB aligned, ending below 2^39). Without it a desktop `DYN_BASE` build uses `0x7100000000`, so the game runs away from its own addresses. iOS (always `DYN_BASE`) ignores it: the window goes into a free gap found at start-up, 1 GB aligned (`plat_place_guest`). |

## Tool scripts

Read by scripts in `tools/`, not by the app.

| Variable | Values | What it does |
|---|---|---|

Narrow one-off probes (memory dumps and watches at fixed addresses, single-shader skips, per-feature tuning, menu
screenshot helpers and extra trace switches) are left out here. They are documented in the comment where each one is
read.
