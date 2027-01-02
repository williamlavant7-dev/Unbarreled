// Adding the update's game files (1.1.0) to a setup of the original release (1.0.0): the folder the player picks is
// checked and copied into versions/1.1.0 in the data folder (runtime/main.c: Game version), on a thread of its own.
// Offered on the first start before the game code is built (runtime/ui/launcher.mm) and in Settings > General.
#pragma once
#include <SDL3/SDL.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { ADD_UPDATE_IDLE, ADD_UPDATE_PICKING, ADD_UPDATE_COPYING, ADD_UPDATE_DONE, ADD_UPDATE_FAILED };
// Whether there is an update to add: the main game files are 1.0.0 and no game files of 1.1.0 were found
bool add_update_wanted(void);
// The folder window, then (a folder picked) the check and the copy. Done: the update becomes the version to play.
void add_update_pick(SDL_Window *win);
// The same for the game files themselves (a first start with none, either release): copied into the data folder
void add_game_pick(SDL_Window *win);
int add_update_state(void);
float add_update_progress(void);  // the copy, 0..1
const char *add_update_error(void);  // ADD_UPDATE_FAILED: why (English)
void add_update_cancel(void);
void add_update_reset(void);  // back to idle (after DONE or FAILED)
#ifdef __cplusplus
}
#endif
