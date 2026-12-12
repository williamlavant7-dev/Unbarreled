# Notes for agents

- **What this is.** Unbarreled statically recompiles the Switch release of *Donkey Kong Country Returns HD* into a
  native Windows app. It is built on LAS Recomp (see the README's credits).
  - `tools/gen.py` turns the game's executables into C, which is built on the player's machine from their own
    game files.
  - A host stands in for the Switch OS and services (`runtime/kernel.c`, `loader.c`, `services/`).
  - The game's NVN graphics are drawn with Vulkan (`runtime/nvn/`). The Metal, Linux, Android and iOS code came with
    LAS Recomp and is untested.
  - Features live in `runtime/hle/`, `runtime/nvn/texpatch.c` and `runtime/ui/`.
  - [README.md](README.md) is the player-facing page. [CONTRIBUTING.md](CONTRIBUTING.md) has the layout, building,
    tests and pull request rules.

- **Required reading.** Before you change anything, read all of [CONTRIBUTING.md](CONTRIBUTING.md) and
  [docs/architecture.md](docs/architecture.md). Then read the doc for the area you are working in from the table
  below. Don't skim them or work from guesses about how the project is set up. Much of the code and some docs still
  describe Link's Awakening (LAS Recomp's game): check what applies to this game. If what you find in the code
  disagrees with a doc, say so in your pull request.

- **Where to start:**

  | Task | Read first |
  |---|---|
  | How the parts fit together | [docs/architecture.md](docs/architecture.md) |
  | Building | README "Building and playing (Windows)", [docs/BUILD-windows.md](docs/BUILD-windows.md) |
  | A crash or hang | the log (`unbarreled.log` in the Unbarreled folder): the crash line names the guest address (`main+0x...`). Map it with `tools/sym.py` and read the code there before changing anything. Debug switches: [docs/debug-hooks.md](docs/debug-hooks.md) |
  | Rendering | `runtime/nvn/cmdbuf.c` (recording), `vulkan/exec.c` (Vulkan), `maxwell/translate.c` (shaders); per-GPU Vulkan defaults: [docs/vulkan-gpu-defaults.md](docs/vulkan-gpu-defaults.md) |
  | Game behaviour or a new feature | `runtime/hle/`, `runtime/nvn/texpatch.c` and the patches in `tools/patches_dkcr.py` |
  | Saves | `runtime/services/fs.c` |
  | Game addresses | CONTRIBUTING "Project layout" (`runtime/game_addresses/`, `GA(NAME)`) |
  | Menu text | `python3 tools/menu_strings.py check` |

- **No Nintendo files, ever.**
  - Never commit, attach or paste game files, extracted data, generated code (`generated/`), fonts or assets.
  - Game files stay outside the repository.
  - Refer to them only as the player's own game files. Don't write about how they are obtained, in code, comments,
    docs, commits or pull requests.

- **Branch.** Base your work on `main` and open the pull request against it. Name the branch `type/short-name`:
  `fix/<issue>-<name>`, `feature/<name>`, `docs/<name>`, `ci/<name>` or `chore/<name>`. Check `main` first: the
  change you have in mind may already be there. Releases are tagged `v<major>.<minor>.<patch>` (`v0.1.0` is Beta 1,
  `v0.2.0` Beta 2).

- **Fix the cause, not the symptom.**
  - Before changing code, find why it happens: the faulting instruction, the value that went wrong and who wrote
    it, and the NVN / Vulkan rule the host gets wrong. Fix that place.
  - A stub, a skipped call, a clamp, a retry or a longer timeout is a workaround. Use one only when the cause is
    known and can't be fixed where it lies (usually the game's own code). Say so in a comment.
  - Patch the game's own code minimally rather than replacing whole systems.

- **Addresses and patches.**
  - Every game address goes through the version tables and `GA(NAME)`. The game ships as 1.0.0 and 1.1.0, and
    unknown build IDs are refused.
  - Every patch in `tools/patches_dkcr.py` asserts the original instruction word, so a wrong address fails loudly.
    Keep it that way.
  - A patch change needs the game code rebuilt for both versions, and testing on both.

- **Graphics.**
  - Workarounds for one GPU or driver go in the per-GPU defaults in `runtime/nvn/vulkan/exec.c`
    (`vk_exec_init`), keyed by vendor ID. Each one has a `LARECOMP_VK_*` switch to turn it off, a comment saying
    which driver it was tested on, and a row in [docs/vulkan-gpu-defaults.md](docs/vulkan-gpu-defaults.md).
  - Minimums: Windows 10 or 11 with Vulkan 1.3; x86 CPUs with SSE4.2 (the game code is built for x86-64-v3, AVX2 and
    FMA, or for x86-64-v2 on a CPU without them: `gamelib_cpu_v2`).

- **Testing.**
  - A fix is verified only when you've seen it work in game. A clean build or a quiet log is not enough.
  - `tools/shot.sh <frame> [seconds]` runs the game with scripted input (`LARECOMP_INPUT`) and saves a
    screenshot. Many more debug hooks are documented where they are defined (grep
    `getenv("LARECOMP_`).
  - For test runs, use a scratch save folder (`LARECOMP_SAVE_DIR`, `tools/fresh_save.sh`) and settings file
    (`LARECOMP_SETTINGS`) so the user's saves and settings stay untouched. Mute them with `LARECOMP_NO_AUDIO=1` and
    `LARECOMP_NO_MOVIE_AUDIO=1` unless the test is about sound.
  - Never close or restart a copy of the game the user is playing. Run one test window at a time (`shot.sh` takes
    a lock).
  - The unit tests are listed in CONTRIBUTING "Tests".

- **Menus and text.**
  - Settings get short labels and vanilla defaults: no presets, no paragraphs.
  - New text is written in English only. Don't edit the translation tables (`runtime/ui/lang/`): they are filled for
    every language before each release, and untranslated text shows in English until then.
  - Player-facing text (menus, README, release notes, issue replies) is plain and short.

- **Code.**
  - Match the surrounding code: naming, structure, comment density.
  - Comments explain why (what the game does, which bug showed it), not what the next line does.
  - Code copied from other projects must be MIT or CC0, and credited. GPL or unlicensed code can be read for
    ideas but not copied.

- **Pull requests.**
  - One change per pull request.
  - Say what changed, why, and how it was tested (GPU, game version, screenshots).
  - No personal paths, names or other personal information in code, comments, commits or pull requests.
