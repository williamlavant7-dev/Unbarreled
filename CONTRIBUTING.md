# Contributing to Unbarreled

Thanks for wanting to help! Bug reports, testing on different hardware and code contributions are all welcome.

> [!NOTE]
> This project is developed mostly with AI (see the README). Contributions written by hand, with AI assistance or
> anything in between are equally welcome - what matters is that a change works, is tested, and follows the rules
> below.

If you work with a coding agent, point it at [AGENTS.md](AGENTS.md) too.

## The one hard rule: no Nintendo files

Nothing owned by Nintendo may ever be committed or attached to an issue or pull request:

- no copies of the game in any form
- no extracted game files (`extracted/`), no generated code (`generated/`), no fonts (`.bfttf` / Switch `.ttf`)
- no game assets of any kind: textures, models, music, text, level files - also not "just one file for testing"

Pull requests that include Nintendo files can't be merged. Screenshots and short clips of the game in bug reports are fine.

## Reporting bugs

Report bugs as a [GitHub issue](https://github.com/williamlavant7-dev/Unbarreled/issues). Please include:

- your hardware (CPU, GPU), Windows version and window size / aspect ratio
- which game version you play (1.0.0 or 1.1.0: Settings > General > Game version)
- what you did, what happened, and what you expected
- a screenshot or short clip if it's visual
- the log: `unbarreled.log` in the **Unbarreled** folder, always the latest run - or if the problem was in an earlier
  run, that run's `unbarreled-backup-*.log` (by date modified)

## Branches and versions

Base your branch on `main` and open your pull request against it. Name your branch `type/short-name`, with the
issue number when there is one:

- `fix/12-title-crash` for a bug fix
- `feature/new-option` for something new
- `docs/...`, `ci/...` or `chore/...` for documentation, CI and housekeeping

Releases are tagged with [semantic versions](https://semver.org): `v0.1.0` is Beta 1 and `v0.2.0` Beta 2.

Before you start, and again before opening the pull request, check `main`: the fix or feature you have in mind may
already be there. Rebase onto it if it has moved since you branched.

## Building

See the README's "Building and playing (Windows)" and [docs/BUILD-windows.md](docs/BUILD-windows.md). In short: put
your own game files (1.0.0 or 1.1.0) in `extracted/`, `make gen` once to recompile the game code from them, then
`make -j`. Only Windows is tested; the macOS, Linux, Android and iOS code came with LAS Recomp and is untested.

## More documentation

- [docs/architecture.md](docs/architecture.md): how the parts fit together, from the game files to the renderer
- [docs/debug-hooks.md](docs/debug-hooks.md): the `LARECOMP_*` environment variables for testing and debugging
- [docs/vulkan-gpu-defaults.md](docs/vulkan-gpu-defaults.md): Vulkan settings that differ per GPU, and their switches

## Project layout

- `tools/gen.py` - the recompiler: translates the game's executables into C (`generated/`, never committed).
  `tools/patches_dkcr.py` holds the code patches applied during generation; every patch site checks the original
  instruction word, so a wrong address fails loudly instead of silently. `tools/chunk_bounds.py` holds where the C is
  split into files.
- `runtime/game_addresses/` - the game's addresses, one table per game version: `versions.h` lists the versions by
  the main program's build ID, `patches_<version>.h` holds the addresses used by the patch generator (read by
  `tools/game_addresses.py`, part of the game-library identity) and `runtime_<version>.h` the runtime-only ones
  (adding one does not invalidate generated code). Every version has the same names. The generator and the runtime
  pick the table by build ID (unknown IDs are refused); runtime code reads an address as `GA(NAME)`.
- `runtime/` - the host side:
  - `kernel.c`, `loader.c`, `services/` - the Switch OS replacement
  - `hle/` - replacements and features (frame pacing, input, movies, the display, online play in `netplay.c`)
  - `nvn/` - the graphics layer: command recording (`cmdbuf.c`), the Vulkan backend (`vulkan/`), the shader
    translator (`maxwell/translate.c`), button prompt and texture replacements (`texpatch.c`)
  - `ui/` - the ImGui overlay menu and the start screen

## Testing your change

- Build cleanly (`make -j`).
- Test in game, and look at the result: a fix isn't verified until you've seen it work.
- Scripted test runs: `tools/shot.sh <frame> [seconds]` runs the game with `LARECOMP_*` environment hooks (scripted
  input, scratch saves via `tools/fresh_save.sh`) and saves a screenshot. Many debug hooks are documented where
  they're defined - grep for `getenv("LARECOMP_`. Give test runs a scratch save folder (`LARECOMP_SAVE_DIR`) and
  settings file (`LARECOMP_SETTINGS`) so your own saves and settings stay untouched.
- If you change the game code patches (`tools/patches_dkcr.py`), test both game versions.
- For an automated Vulkan validation run, set `LARECOMP_VK_VALIDATION_STOP=1`. This requires the Khronos validation
  layer and its debug callback, and exits with a failure status on the first validation error. Warnings continue.
  `LARECOMP_VK_VALIDATION=1` keeps the best-effort, log-only behavior.

For address-table changes, run `python tools/test_game_addresses.py`.

## Tests

New menu text is written in English. Run `python3 tools/menu_strings.py check` to see what each language is missing;
untranslated text shows in English.

`python tools/test_save.py` exercises the save handlers against temporary files, without game data.

`cc -O2 -Iruntime tools/test_exclusive.c -lpthread` builds a test of the exclusive monitor (runtime/cpu.h): threads
pop and push a lock-free free list the way Unity's allocator does, and no node may be popped twice.

`python tools/test_shader_index.py` checks the shader preparation's index of the game files' shaders (Unity's Shader
and ComputeShader objects) on synthetic files, without game data, and the index kept between starts.

`build/gen-venv/bin/python tools/test_jump_table.py` checks that the game code generator finds jump tables, on made-up
code (it needs the generator's packages: `make gen-helper`).

Build-cache regression tests use synthetic inputs and the production scheduler:
`python tools/test_build_cache.py` and `python tools/test_gamebuild_resume.py`. Also run
`python tools/test_windows_processes.py` to check independent helper process trees, descendant cleanup and crash exit
codes. `CC` / `CXX` select the native compiler (defaults: `clang` / `clang++`). For a release smoke test, cancel a
real game-code build after some objects finish, resume it, inspect the reused/compiled counts in the log, and launch
the resulting game library.

## Code style

- Match the surrounding code: its naming, structure and comment density. Comments explain *why* (what the game does,
  what an address is, which bug showed the problem), not what the next line does.
- Settings get short labels and the game's own defaults, not paragraphs.

## Pull requests

- Target `main`.
- Keep each pull request focused on one change; small is easier to review.
- Describe what changed, why, and how you tested it (GPU, game version, screenshots).
- Don't include personal paths or information in code, comments or commit messages.

## License

By contributing, you agree that your contributions are licensed under the project's [MIT License](LICENSE).
