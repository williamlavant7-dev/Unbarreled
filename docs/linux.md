# Unbarreled on Linux (x86-64)

Status: builds, sets itself up from the player's own game files and plays (title screen, world map, levels, online play
with a Windows player). Tested on Pop!_OS 24.04 with an RTX 3060 and a controller, and in WSL 2 (Ubuntu 24.04) with
software Vulkan. AMD and Intel graphics and the Steam Deck are not tested yet. aarch64 has not been built for Unbarreled.

## Playing

    chmod +x Unbarreled-<version>-linux-x86_64.AppImage
    ./Unbarreled-<version>-linux-x86_64.AppImage

1. The first start asks for the folder with your own game files: the one holding `exefs` and `romfs`.
2. It then builds the game code from them, once. This takes about an hour, longer on a slow CPU. You can close it, and
   it carries on where it stopped next time.

Needs:
- a distribution with glibc 2.35 or newer (Ubuntu 22.04, Debian 12, Fedora 36, Arch...)
- a graphics driver with Vulkan 1.3 (Mesa or NVIDIA's own)
- a CPU with SSE4.2; without AVX2 the game code is built for that CPU
- 20 GB free: the game files are copied into the data folder

If it won't start with a FUSE error, install your distribution's `fuse3` package, or run it with
`APPIMAGE_EXTRACT_AND_RUN=1`. In Steam (Add a Non-Steam Game), put `APPIMAGE_EXTRACT_AND_RUN=1 %command%` in the launch
options.

Everything Unbarreled writes is in `~/.local/share/unbarreled` (`$XDG_DATA_HOME/unbarreled`): game files, saves,
`unbarreled.ini` (settings), the shader cache, mods and recordings. The log is `unbarreled.log` there, with the last
five runs in `unbarreled-backup-*.log`; started from a terminal it prints there instead. `LARECOMP_DATA_ROOT=<dir>` uses
another folder.

Controllers go through SDL 3. Rumble, lights and motion on PlayStation and Switch controllers need access to
`/dev/hidraw*`, which most distributions give with Steam's udev rules (`steam-devices`). Started from Steam with Steam
Input on, the game sees Steam's virtual Xbox controller.

Different from Windows: video recording (F12) has no GPU encoder on Linux yet, so it saves PNG pictures only.

On Linux 6.7 or newer the renderer gets page write tracking (userfaultfd + PAGEMAP_SCAN, as Windows' write watch) for its
vertex cache and texture checks. Older kernels run without it; `LARECOMP_WRITE_TRACKING=0` turns it off.

## Building from source

Ubuntu / Debian packages. SDL3 must be 3.4 or newer; where the distribution has an older one, `tools/linux/build_deps.sh`
builds the pinned versions the AppImage uses (into `build/linux/<arch>/deps`).

    sudo apt install clang lld make pkg-config python3-venv libsdl3-dev libavformat-dev libavcodec-dev \
        libavutil-dev libswscale-dev libswresample-dev libvulkan-dev libshaderc-dev libvulkan-memory-allocator-dev \
        glslc vulkan-tools

Then from the repo root:

    python3 -m venv tools/venv && tools/venv/bin/pip install lz4 capstone unicorn
    make -j         # the program; run it to set up the game files, or put extracted/ (exefs, romfs) here
    make gen        # once: recompile the game from your own game files
    make -j         # -> build/unbarreled and the game code library build/dkcrgame.so

With `extracted/` in the starting folder `./build/unbarreled` uses that folder for everything (dev mode). Some
distributions name shaderc's library differently: `make SHADERC=-lshaderc_shared`.

## The AppImage

    make appimage    # -> build/dist/Unbarreled-<version>-linux-x86_64.AppImage (needs podman)

It is built in an Ubuntu 22.04 container (`tools/linux/Containerfile`), so it runs on glibc 2.35 and newer: SDL3, an
LGPL-only FFmpeg and shaderc from pinned sources (`tools/linux/build_deps.sh`), then the program against them
(`tools/linux/package.sh`). It holds no game files. glibc, libstdc++, the Vulkan loader and the graphics drivers are the
system's.

`tools/linux/smoketest.sh` (`make smoketest`) still tests Link's Awakening (LAS Recomp's game): it can't check
Unbarreled yet.

## Differences from Windows in the code

- `runtime/platform/linux.c`: the guest window (0x70_0000_0000..0x73_2000_0000) is one read/write mapping
  (`MAP_NORESERVE`); crashes are caught with `sigaction` on an alternate stack. 64K-page kernels aren't supported.
- The HLE / service / reset tables are ELF sections found through the linker's `__start_` / `__stop_` symbols.
- The renderer is the Windows Vulkan backend.
- Online play with Windows: the generated code is built with some flags of its own, so the version check compares
  `GAMELIB_NET_ID` (Makefile), not the whole build's ID.

## Reporting a problem

Please include the distribution and kernel (`cat /etc/os-release | head -3; uname -r`), the graphics card and driver
(`vulkaninfo --summary`), what happened, and the log.
