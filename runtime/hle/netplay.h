// Online play (runtime/hle/netplay.c): two players, each with their own game files, play the game's two-player mode
// over the internet.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    NET_IDLE,        // nothing: Host / Join not chosen
    NET_LOOKUP,      // asking the STUN servers for this PC's internet address
    NET_CODE,        // the code is ready: waiting for the friend's
    NET_CONNECTING,  // both codes in: reaching the friend
    NET_SETUP,       // connected: versions checked, the host's save and settings on their way
    NET_PLAYING,     // in a session: both games restarted and run in step
    NET_ENDED,       // over (status says why); Leave goes back to IDLE
} NetPhase;

typedef struct {
    NetPhase phase;
    bool host;           // this PC is player 1
    char code[40];       // this PC's code (NET_CODE on)
    char status[256];    // one line for the menu: what is happening, or why it stopped
    int ping_ms;         // round trip (-1: not measured yet)
    int delay;           // input delay, frames
    bool waiting;        // the game is waiting for the friend right now
    bool out_of_sync;    // a fingerprint differed (det.c): the two games no longer match
    bool strict_router;  // the two STUN servers saw different ports: hole punching likely fails
} NetInfo;

// One controller as it travels: the game's buttons (bits 0-15: A B X Y LS RS L R ZL ZR + - and the D-pad) and sticks
typedef struct { uint16_t b; int16_t lx, ly, rx, ry; } NetPad;

void net_info(NetInfo *out);
void net_open(bool host);  // Host / Join chosen: a socket, then the code (NET_LOOKUP, NET_CODE)
bool net_connect(const char *friend_code, char *why, size_t cap);  // the friend's code entered
void net_leave(void);      // stop: in a session both games restart on their own (offline again)
bool net_session(void);    // a session runs in this boot: the frame clock, sound by frames, controllers from net_pad
bool net_pad(int id, NetPad *out);  // player id's controller for the game's next update (false: not in a session)
const char *net_save_dir(void);     // the save folder to use instead of the player's (the joiner's copy), or NULL
bool net_menu_locked(void);         // settings that change the game (cheats) can't change now

// det.c, every present in a session: the scene and its frame (in_scene false: a load between scenes)
typedef struct {
    uint64_t scene;  // det.c's count of scenes this boot
    uint32_t objs;   // the scene's object count (a check that both are in the same one)
    uint64_t st;     // the game's ticks since the scene started (0 in its first frames)
    bool in_scene;
} NetScene;
void net_frame(const NetScene *s);

// det.c's: the game's random number state (its generators and seeds), the fingerprint of the game for the
// out-of-sync check, and the gameplay parts of it apart
size_t det_rng_read(uint8_t *buf, size_t cap);
void det_rng_write(const uint8_t *buf, size_t len);
#define DET_KONGS 4  // (the game's player list: DK, Diddy, Dixie, the one not playing too, in the order they were made)
typedef struct { uint64_t objs, rng; uint32_t nkongs, pad; float kong[DET_KONGS][3]; } DetPrint;
void det_fingerprint(DetPrint *out);

#ifdef __cplusplus
}
#endif
