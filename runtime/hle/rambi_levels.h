// Always Rambi in every level (Cheats > Player): a copy of 1-3's Rambi laid into the other levels' scene files as the
// game reads them (runtime/hle/rambi_levels.c), woken under DK by runtime/hle/cheats.c.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define RAMBI_LAID_ID 0x0800fff1u  // the laid Rambi's editor id (no level of either release uses it)

// At start, with the cheat on (runtime/services/fs.c base_open): finds the levels to lay him into, under romfs_dir
// (the folder holding Data/), from the player's own files. false: none (the log says why).
bool rambi_levels_open(const char *romfs_dir);
void rambi_levels_close(void);
bool rambi_levels_on(void);  // asked for as the game started (laid into the levels, or the log says why not)
// The size the game sees for the file at host path `path` (`size` for any other file than a laid level)
uint64_t rambi_levels_size(const char *path, uint64_t size);
// Bytes [off, off + n) of a laid level as the game sees it. false: not a laid level (or it can't be read).
bool rambi_levels_read(const char *path, uint8_t *dst, uint64_t off, uint64_t n, bool *ok);
