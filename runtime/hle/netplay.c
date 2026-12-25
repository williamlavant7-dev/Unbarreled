// Online play (Settings > Online, runtime/ui/menu.mm): two players, each with their own game files, play the game's
// two-player mode over the internet. Only the controllers travel: both games run the same game from the same inputs
// (lockstep), so both must come out the same - det.c's frame clock, sound rendered by frames and the random number
// hand-over make them.
//
// Connecting without opening a port: a player's code holds the address their router shows the internet (asked of
// public STUN servers) and the one on their own network. With both codes entered, both PCs send to each other at once
// and each router lets the other's packets in as replies to its own (UDP hole punching). Strict routers (some mobile
// networks, ISPs that share one address) don't let them in; there is no relay server here.
//
// A session: the host (player 1) sends the joiner (player 2) its save and the settings that change the game (cheats,
// frame rate), then both games restart in place (rt_request_reboot) and play in step:
// - Scenes (det.c: the title, the world map, a level - the game's object list from empty to empty) start with both
//   games waiting for each other. Loads between them run free: their length differs PC to PC.
// - In a scene, frame k's controllers are each player's own, read `delay` frames before and sent to the other;
//   neither game runs frame k without both. The host picks the delay at each scene's start from the ping (a friend
//   farther away: a longer one, so neither game waits on the other's controller mid-level).
// - In the scene's first frames (the game's tick 0) the host's random number state goes to the joiner (det.c).
// - Every second a fingerprint of the game is compared; a difference shows as out of sync.
// Test hooks: LARECOMP_NET_TEST=host|join with LARECOMP_NET_CODES=<folder> (each writes its code there and reads the
// other's: no menu), LARECOMP_NET_NO_STUN=1 (codes with the local address only), LARECOMP_NET_PORT=<port>,
// LARECOMP_NET_DELAY=<frames> (a fixed delay), LARECOMP_NET_LAG=<ms>[,<jitter ms>[,<loss %>]] (this PC's packets
// held back that long, a random part more, some dropped: a friend far away, on one PC).
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET sock_t;
#define SOCK_BAD INVALID_SOCKET
#define sock_close closesocket
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int sock_t;
#define SOCK_BAD (-1)
#define sock_close close
#endif
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "../i18n_mark.h"
#include "../gamelib.h"
#include "../game_addresses.h"
#include "../hle.h"
#include "../settings.h"
#include "netplay.h"
extern int rt_frame_hz(void);  // (vi.c)

#define NET_PROTO 1
#define NET_MAGIC 0x504e4255u  // "UBNP"
#define FRAG 1100              // reliable message piece (well under any path's MTU)
#define RING 1024              // controller frames kept (a power of two)

enum { P_PUNCH = 1, P_PUNCH_ACK, P_REL, P_ACK, P_INPUT, P_PING, P_PONG, P_BYE };
enum { M_HELLO = 1, M_WELCOME, M_REFUSE, M_READY, M_START, M_SCENE, M_RNG, M_RNGEND, M_END, M_HASH };

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cond = PTHREAD_COND_INITIALIZER;  // (game thread: something arrived)
static sock_t g_sock = SOCK_BAD;
static uint16_t g_port;
static pthread_t g_thread;
static bool g_thread_on;
static _Atomic bool g_quit;

static NetPhase g_phase;
static bool g_host;
static char g_code[40], g_status[256];
static struct sockaddr_in g_pub, g_lan, g_cand[2], g_peer;
static int g_ncand;
static bool g_have_peer, g_strict, g_out_of_sync;
static _Atomic bool g_waiting;
static uint32_t g_my_id, g_peer_id;
static uint64_t g_last_recv, g_last_punch, g_last_ping, g_connect_at, g_start_at;
static int g_rtt = -1, g_jit, g_delay = 3, g_fixed_delay;

// The session: set up before the restart, on from the next boot (net_session)
static _Atomic int g_session;   // 0 none, 1 restart pending, 2 running
static bool g_ended_restart;    // the session ended: this PC restarts offline once the game is at a frame
static NetPad g_agreed[2];
static uint8_t g_set_blob[256];
static size_t g_set_len;
static Settings g_own_settings;  // (the joiner's, put back after)
static bool g_own_saved;

static uint64_t now_ns(void) { return plat_now_ns(); }
static void set_status(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void set_status(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_status, sizeof g_status, fmt, ap);
    va_end(ap);
    LOG("[net] %s\n", g_status);
}
static void put16(uint8_t *p, uint16_t v) { memcpy(p, &v, 2); }
static void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static void put64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }
static uint16_t get16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }
static uint32_t get32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint64_t get64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }

// ------------------------------------------------------------------ codes
// 14 bytes: version, the internet address and port, the local ones, a check byte - in Crockford's base32 (no I L O U:
// typed codes don't mix them up), grouped by fives.
static const char B32[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
static void make_code(void) {
    uint8_t b[14] = {1};
    memcpy(b + 1, &g_pub.sin_addr, 4), memcpy(b + 5, &g_pub.sin_port, 2);
    memcpy(b + 7, &g_lan.sin_addr, 4), memcpy(b + 11, &g_lan.sin_port, 2);
    uint8_t ck = 0x5a;
    for (int i = 0; i < 13; i++) ck = (uint8_t)(ck * 31 + b[i]);
    b[13] = ck;
    char *o = g_code;
    uint32_t acc = 0;
    int bits = 0, n = 0;
    for (int i = 0; i < 14; i++) {
        acc = acc << 8 | b[i], bits += 8;
        while (bits >= 5) {
            if (n && n % 5 == 0) *o++ = '-';
            *o++ = B32[(acc >> (bits - 5)) & 31], bits -= 5, n++;
        }
    }
    if (bits) *o++ = B32[(acc << (5 - bits)) & 31];
    *o = 0;
}
static bool parse_code(const char *s, struct sockaddr_in out[2]) {
    uint8_t b[16] = {0};
    uint32_t acc = 0;
    int bits = 0, n = 0;
    for (; *s; s++) {
        int c = *s >= 'a' && *s <= 'z' ? *s - 32 : *s;
        if (c == 'O') c = '0';
        if (c == 'I' || c == 'L') c = '1';
        const char *p = c ? strchr(B32, c) : NULL;
        if (!p) {
            if (c == '-' || c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
            return false;
        }
        acc = acc << 5 | (uint32_t)(p - B32), bits += 5;
        if (bits >= 8) {
            if (n < 16) b[n] = (uint8_t)(acc >> (bits - 8));
            n++, bits -= 8;
        }
    }
    if (n != 14 || b[0] != 1) return false;
    uint8_t ck = 0x5a;
    for (int i = 0; i < 13; i++) ck = (uint8_t)(ck * 31 + b[i]);
    if (ck != b[13]) return false;
    for (int k = 0; k < 2; k++) {
        memset(&out[k], 0, sizeof out[k]);
        out[k].sin_family = AF_INET;
        memcpy(&out[k].sin_addr, b + 1 + 6 * k, 4), memcpy(&out[k].sin_port, b + 5 + 6 * k, 2);
    }
    return true;
}

// ------------------------------------------------------------------ the socket
// LARECOMP_NET_LAG (test): packets wait here until their time (the net thread sends them: lag_flush)
typedef struct { uint64_t due; struct sockaddr_in to; uint16_t n; uint8_t p[1400]; } Held;
static Held *g_held;
static int g_lag_ms = -1, g_lag_jit, g_lag_loss, g_nheld;
static pthread_mutex_t g_held_lock = PTHREAD_MUTEX_INITIALIZER;
static void send_now(const struct sockaddr_in *to, const uint8_t *p, size_t n) {
    if (g_sock != SOCK_BAD) sendto(g_sock, (const char *)p, (int)n, 0, (const struct sockaddr *)to, sizeof *to);
}
static void send_to(const struct sockaddr_in *to, const uint8_t *p, size_t n) {
    if (g_lag_ms < 0) {
        const char *e = getenv("LARECOMP_NET_LAG");
        g_lag_ms = 0;
        if (e) sscanf(e, "%d,%d,%d", &g_lag_ms, &g_lag_jit, &g_lag_loss);
        if (g_lag_ms > 0 || g_lag_loss > 0) g_held = calloc(512, sizeof *g_held);
    }
    if (!g_held || n > sizeof g_held->p) { send_now(to, p, n); return; }
    static uint32_t r = 12345;
    r = r * 1103515245 + 12345;
    if ((int)((r >> 16) % 100) < g_lag_loss) return;
    pthread_mutex_lock(&g_held_lock);
    if (g_nheld < 512) {
        Held *h = &g_held[g_nheld++];
        h->due = now_ns() + (uint64_t)(g_lag_ms + (g_lag_jit > 0 ? (int)((r >> 8) % (unsigned)(g_lag_jit + 1)) : 0)) * 1000000;
        h->to = *to, h->n = (uint16_t)n;
        memcpy(h->p, p, n);
    }
    pthread_mutex_unlock(&g_held_lock);
}
static void lag_flush(void) {
    if (!g_held) return;
    uint64_t t = now_ns();
    pthread_mutex_lock(&g_held_lock);
    for (int i = 0; i < g_nheld;)
        if (g_held[i].due <= t) send_now(&g_held[i].to, g_held[i].p, g_held[i].n), g_held[i] = g_held[--g_nheld];
        else i++;
    pthread_mutex_unlock(&g_held_lock);
}
static size_t head(uint8_t *p, int type) { put32(p, NET_MAGIC), p[4] = (uint8_t)type; return 5; }
static void send_peer(const uint8_t *p, size_t n) { if (g_have_peer) send_to(&g_peer, p, n); }

static bool open_socket(void) {
#ifdef _WIN32
    static bool wsa;
    if (!wsa) {
        WSADATA d;
        if (WSAStartup(MAKEWORD(2, 2), &d)) return false;
        wsa = true;
    }
#endif
    g_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (g_sock == SOCK_BAD) return false;
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)(getenv("LARECOMP_NET_PORT") ? atoi(getenv("LARECOMP_NET_PORT")) : 0));
    if (bind(g_sock, (struct sockaddr *)&a, sizeof a)) { sock_close(g_sock), g_sock = SOCK_BAD; return false; }
    socklen_t len = sizeof a;
    getsockname(g_sock, (struct sockaddr *)&a, &len);
    g_port = ntohs(a.sin_port);
#ifdef _WIN32
    // (Windows reports an ICMP "port unreachable" from a peer not listening yet as an error on the next receive, and
    // stops there: off)
    BOOL off = FALSE;
    DWORD ret = 0;
    WSAIoctl(g_sock, _WSAIOW(IOC_VENDOR, 12), &off, sizeof off, NULL, 0, &ret, NULL, NULL);
#endif
    // the local address: the one a packet to the internet would leave from (nothing is sent)
    sock_t s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    struct sockaddr_in t = {0};
    t.sin_family = AF_INET, t.sin_port = htons(53);
    inet_pton(AF_INET, "8.8.8.8", &t.sin_addr);
    memset(&g_lan, 0, sizeof g_lan);
    g_lan.sin_family = AF_INET;
    inet_pton(AF_INET, "127.0.0.1", &g_lan.sin_addr);
    if (s != SOCK_BAD) {
        struct sockaddr_in me;
        socklen_t ml = sizeof me;
        if (!connect(s, (struct sockaddr *)&t, sizeof t) && !getsockname(s, (struct sockaddr *)&me, &ml)) g_lan.sin_addr = me.sin_addr;
        sock_close(s);
    }
    g_lan.sin_port = htons(g_port);
    return true;
}

// ------------------------------------------------------------------ STUN (RFC 5389 Binding: the address the
// server saw this socket's packet come from)
static uint8_t g_stun_tx[12];
static int g_stun_got;
static uint16_t g_stun_ports[2];
static void stun_send(const char *host, const char *port) {
    struct addrinfo hints = {0}, *r = NULL;
    hints.ai_family = AF_INET, hints.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo(host, port, &hints, &r) || !r) return;
    uint8_t p[20] = {0, 1, 0, 0, 0x21, 0x12, 0xa4, 0x42};
    memcpy(p + 8, g_stun_tx, 12);
    send_to((const struct sockaddr_in *)r->ai_addr, p, 20);
    freeaddrinfo(r);
}
static bool stun_reply(const uint8_t *p, int n) {  // (under g_lock)
    if (n < 20 || get16(p) != htons(0x0101) || memcmp(p + 4, "\x21\x12\xa4\x42", 4) || memcmp(p + 8, g_stun_tx, 12)) return false;
    for (int o = 20; o + 4 <= n;) {
        uint16_t type = ntohs(get16(p + o)), len = ntohs(get16(p + o + 2));
        if (o + 4 + len > n) break;
        const uint8_t *v = p + o + 4;
        if ((type == 0x0020 || type == 0x0001) && len >= 8 && v[1] == 1) {
            uint16_t port = ntohs(get16(v + 2));
            uint32_t addr;
            memcpy(&addr, v + 4, 4);
            if (type == 0x0020) port ^= 0x2112, addr ^= htonl(0x2112a442);
            if (g_stun_got < 2) g_stun_ports[g_stun_got] = port;
            if (!g_stun_got) {
                g_pub.sin_family = AF_INET, g_pub.sin_port = htons(port);
                memcpy(&g_pub.sin_addr, &addr, 4);
            }
            g_stun_got++;
            return true;
        }
        o += 4 + ((len + 3) & ~3);
    }
    return true;
}

// ------------------------------------------------------------------ reliable messages
// Pieces numbered by seq, each sent until acknowledged; a message is put back together and handed on in order.
typedef struct { uint32_t seq; uint64_t sent; int tries; size_t len; uint8_t data[FRAG + 32]; } OutFrag;
static OutFrag *g_out;
static int g_nout, g_capout;
static uint32_t g_next_seq = 1, g_next_msg = 1;
typedef struct { uint32_t msg; uint16_t nfrag, have; uint8_t got[64]; uint8_t *data; size_t len[64]; } InMsg;
static InMsg g_in[32];
static uint32_t g_want_msg = 1;
static uint32_t g_seen[512];  // (seqs already taken: a resent piece is acknowledged again, not used twice)

static void rel_send(const uint8_t *msg, size_t len) {  // (under g_lock)
    uint16_t nfrag = (uint16_t)((len + FRAG - 1) / FRAG);
    if (!nfrag) nfrag = 1;
    if (nfrag > 64) { LOG("[net] message too long (%zu)\n", len); return; }
    uint32_t id = g_next_msg++;
    for (uint16_t f = 0; f < nfrag; f++) {
        if (g_nout == g_capout) g_capout = g_capout ? 2 * g_capout : 64, g_out = realloc(g_out, sizeof *g_out * (size_t)g_capout);
        OutFrag *o = &g_out[g_nout++];
        size_t part = len - f * FRAG < FRAG ? len - f * FRAG : FRAG;
        uint8_t *p = o->data;
        size_t h = head(p, P_REL);
        o->seq = g_next_seq++;
        put32(p + h, o->seq), put32(p + h + 4, id), put16(p + h + 8, f), put16(p + h + 10, nfrag), put16(p + h + 12, (uint16_t)part);
        memcpy(p + h + 14, msg + f * FRAG, part);
        o->len = h + 14 + part, o->sent = 0, o->tries = 0;
    }
}
static void rel_resend(void) {  // (under g_lock)
    uint64_t t = now_ns(), wait = (uint64_t)(g_rtt > 0 ? g_rtt * 3 / 2 + 40 : 150) * 1000000;
    for (int i = 0; i < g_nout && i < 64; i++)
        if (!g_out[i].sent || t - g_out[i].sent > wait) send_peer(g_out[i].data, g_out[i].len), g_out[i].sent = t, g_out[i].tries++;
}
static void rel_acked(uint32_t seq) {
    for (int i = 0; i < g_nout; i++)
        if (g_out[i].seq == seq) { memmove(&g_out[i], &g_out[i + 1], sizeof *g_out * (size_t)(g_nout - i - 1)); g_nout--; return; }
}
static void on_message(const uint8_t *m, size_t len);
static void rel_piece(const uint8_t *p, int n) {  // (under g_lock)
    if (n < 14) return;
    uint32_t seq = get32(p), id = get32(p + 4);
    uint16_t f = get16(p + 8), nfrag = get16(p + 10), part = get16(p + 12);
    uint8_t ack[16];
    size_t h = head(ack, P_ACK);
    put32(ack + h, seq);
    send_peer(ack, h + 4);
    if (14 + part > n || !nfrag || nfrag > 64 || f >= nfrag || g_seen[seq % 512] == seq || id < g_want_msg || id >= g_want_msg + 32) return;
    g_seen[seq % 512] = seq;
    InMsg *m = &g_in[id % 32];
    if (m->msg != id) {
        free(m->data);
        memset(m, 0, sizeof *m);
        m->msg = id, m->nfrag = nfrag, m->data = malloc((size_t)nfrag * FRAG);
    }
    if (m->got[f] || !m->data) return;
    m->got[f] = 1, m->have++, m->len[f] = part;
    memcpy(m->data + (size_t)f * FRAG, p + 14, part);
    for (;;) {  // whole messages, in order
        InMsg *w = &g_in[g_want_msg % 32];
        if (w->msg != g_want_msg || w->have != w->nfrag) break;
        size_t total = 0;
        for (int i = 0; i < w->nfrag; i++) total += w->len[i];
        uint8_t *d = w->data;
        w->data = NULL, w->msg = 0;
        g_want_msg++;
        on_message(d, total);
        free(d);
    }
}

// ------------------------------------------------------------------ the session's state (game thread + g_lock)
static uint64_t g_scene;                 // the scene this PC is in (or last was)
static uint64_t g_peer_scene;            // the last the friend arrived in
static int g_peer_delay;                 // (joiner) the delay the host picked for it
static uint64_t g_peer_played;           // its sound clock then (services/audio.c audio_det_played)
static uint32_t g_peer_end_scene = 0, g_peer_end_frames;  // the friend's scene that ended, after so many frames
static NetPad g_local[RING], g_remote[RING];
static uint32_t g_remote_tag[RING];      // (frame + 1 the slot holds, of g_scene)
static uint32_t g_frame;                 // this frame of the scene
static uint32_t g_peer_ack;              // the friend has this PC's frames up to (not including) this
#define RNG_FRAMES 16
static uint8_t g_rng[RNG_FRAMES][4096];  // the host's random state at the scene's first frames (joiner)
static uint32_t g_rng_len[RNG_FRAMES], g_rng_tag[RNG_FRAMES];
static uint32_t g_have;                  // the friend's frames this PC has, from the scene's start without a gap
static bool g_in_scene;
static uint32_t g_rng_end = UINT32_MAX;  // the host's first frame with the game's tick moving
typedef struct { uint64_t scene; uint32_t frame; DetPrint p; bool on; } Print;
static Print g_mine[16], g_theirs[16];

static void reset_scene_state(void) {
    memset(g_remote_tag, 0, sizeof g_remote_tag);
    memset(g_rng_tag, 0, sizeof g_rng_tag);
    g_rng_end = UINT32_MAX, g_frame = 0, g_peer_ack = 0, g_have = 0;
}

static void compare_prints(void) {  // (under g_lock)
    for (int i = 0; i < 16; i++) {
        Print *a = &g_mine[i];
        if (!a->on) continue;
        for (int k = 0; k < 16; k++) {
            Print *b = &g_theirs[k];
            if (!b->on || b->scene != a->scene || b->frame != a->frame) continue;
            // Out of sync: a player somewhere else (more than a hair: their positions, a game unit is a block). The game's
            // random numbers and its other objects can differ for a while without that and come together again - its
            // sound runs on threads of its own, a moment apart PC to PC, and picks random sounds and animations by it -
            // so those are only logged.
            // (Every Kong of the game's list, not its first two: the one not playing is in it, so with DK and Dixie the
            // second player was the third, and never looked at.)
            float d = 0;
            int at = 0;
            for (int q = 0; q < DET_KONGS && q < (int)a->p.nkongs && q < (int)b->p.nkongs; q++)
                for (int j = 0; j < 3; j++) {
                    float e = fabsf(a->p.kong[q][j] - b->p.kong[q][j]);
                    if (e > d) d = e, at = q;
                }
            if (d > 0.01f) {
                if (!g_out_of_sync) {
                    LOG("[net] out of sync at scene %llu frame %u: Kong %d of %u at %.3f %.3f / %.3f %.3f, random %s, objects %s\n",
                        (unsigned long long)a->scene, a->frame, at + 1, a->p.nkongs, a->p.kong[at][0], a->p.kong[at][1],
                        b->p.kong[at][0], b->p.kong[at][1], a->p.rng == b->p.rng ? "same" : "differs",
                        a->p.objs == b->p.objs ? "same" : "differ");
                    set_status(LN("Out of sync with your friend"));
                }
                g_out_of_sync = true;
            } else if (a->p.objs != b->p.objs || a->p.rng != b->p.rng) {
                static int told;
                if (told++ < 20)
                    LOG("[net] scene %llu frame %u: players the same, %s differ\n", (unsigned long long)a->scene, a->frame,
                        a->p.rng != b->p.rng && a->p.objs != b->p.objs ? "random numbers and objects" : a->p.rng != b->p.rng ? "random numbers" : "objects");
            }
            a->on = b->on = false;
        }
    }
}

// ------------------------------------------------------------------ messages
static void end_session(const char *why);
static void apply_settings_blob(const uint8_t *p, size_t n);
static size_t settings_blob(uint8_t *p);
static bool write_save(const uint8_t *p, size_t n);
static size_t read_save(uint8_t **out);
static void my_identity(char *app, char *lib, char *game) {
    extern const char *larecomp_version(void);
    snprintf(app, 32, "%s", larecomp_version());
    const GameLibTables *t = gamelib_tables();
    // (GAMELIB_ID differs between Linux and Windows builds of the same code: its place is taken by GAMELIB_NET_ID,
    // the Makefile's; what follows it - "v2" of an older CPU, the game's build ID - still has to match)
    size_t n = strlen(GAMELIB_ID);
    if (t && t->id && !strncmp(t->id, GAMELIB_ID, n)) snprintf(lib, 96, "%s%s", GAMELIB_NET_ID, t->id + n);
    else snprintf(lib, 96, "%s", t && t->id ? t->id : "?");
    snprintf(game, 48, "%s", game_version() ? game_version()->build_id : "?");
}

static void on_message(const uint8_t *m, size_t len) {  // (net thread, under g_lock)
    if (!len) return;
    switch (m[0]) {
    case M_HELLO: {  // (host) the joiner's versions
        if (!g_host || len < 1 + 2 + 2 + 32 + 96 + 48) return;
        char app[32], lib[96], game[48];
        my_identity(app, lib, game);
        uint16_t proto = get16(m + 1), hz = get16(m + 3);
        const char *their_app = (const char *)m + 5, *their_lib = their_app + 32, *their_game = their_lib + 96;
        const char *why = proto != NET_PROTO || strncmp(app, their_app, 32) ? LN("Your friend has another version of Unbarreled.")
                        : strncmp(game, their_game, 48) ? LN("Your friend has another version of the game (1.0.0 or 1.1.0).")
                        : strncmp(lib, their_lib, 96) ? LN("Your friend's game code was built differently (another processor type).")
                        : NULL;
        (void)hz;
        if (why) {
            uint8_t r[200] = {M_REFUSE};
            snprintf((char *)r + 1, sizeof r - 1, "%s", why);
            rel_send(r, 1 + strlen((char *)r + 1) + 1);
            set_status("%s", why);
            g_phase = NET_ENDED;
            return;
        }
        uint8_t *save = NULL;
        size_t slen = read_save(&save);
        uint8_t *w = malloc(1 + 1 + 256 + 4 + slen);
        size_t o = 0;
        w[o++] = M_WELCOME;
        w[o++] = (uint8_t)g_delay;
        size_t sl = settings_blob(w + o + 2);
        put16(w + o, (uint16_t)sl), o += 2 + sl;
        put32(w + o, (uint32_t)slen), o += 4;
        if (slen) memcpy(w + o, save, slen), o += slen;
        free(save);
        rel_send(w, o);
        free(w);
        set_status(LN("Connected: sending your save to your friend"));
        g_phase = NET_SETUP;
        break;
    }
    case M_REFUSE:
        set_status("%s", len > 1 ? (const char *)m + 1 : LN("Your friend's game refused."));
        g_phase = NET_ENDED;
        break;
    case M_WELCOME: {  // (joiner) the host's settings and save
        if (g_host || len < 8) return;
        size_t o = 1;
        g_delay = m[o++];
        uint16_t sl = get16(m + o);
        o += 2;
        if (o + sl + 4 > len) return;
        memcpy(g_set_blob, m + o, sl < sizeof g_set_blob ? sl : sizeof g_set_blob), g_set_len = sl;
        o += sl;
        uint32_t slen = get32(m + o);
        o += 4;
        if (o + slen > len || !write_save(m + o, slen)) { set_status(LN("Couldn't store your friend's save.")); g_phase = NET_ENDED; return; }
        uint8_t r[1] = {M_READY};
        rel_send(r, 1);
        set_status(LN("Connected: starting"));
        break;
    }
    case M_READY: {  // (host) the joiner has it all: both start
        if (!g_host) return;
        uint8_t r[1] = {M_START};
        rel_send(r, 1);
        g_start_at = now_ns();  // (the restart follows once the start is acknowledged: net thread)
        break;
    }
    case M_START:
        if (g_host) return;
        atomic_store(&g_session, 1);
        g_phase = NET_PLAYING;
        set_status(LN("Playing with your friend (you're player 2)"));
        rt_request_reboot(RT_REBOOT_GAME);
        break;
    case M_SCENE:
        if (len >= 22) {
            uint64_t s = get64(m + 1);
            if (s > g_peer_scene) g_peer_scene = s, g_peer_played = get64(m + 13), g_peer_delay = m[21];
        }
        break;
    case M_END:
        if (len >= 13) g_peer_end_scene = (uint32_t)get64(m + 1), g_peer_end_frames = get32(m + 9);
        break;
    case M_RNG:
        if (len >= 17 && !g_host) {
            uint64_t s = get64(m + 1);
            uint32_t f = get32(m + 9), n = get32(m + 13);
            if (s == g_scene && f < RNG_FRAMES && n <= sizeof g_rng[0] && 17 + n <= len) memcpy(g_rng[f], m + 17, n), g_rng_len[f] = n, g_rng_tag[f] = f + 1;
        }
        break;
    case M_RNGEND:
        if (len >= 13 && !g_host && get64(m + 1) == g_scene) g_rng_end = get32(m + 9);
        break;
    case M_HASH:
        if (len >= 13 + sizeof(DetPrint)) {
            static int k;
            Print *t = &g_theirs[k++ % 16];
            t->scene = get64(m + 1), t->frame = get32(m + 9);
            memcpy(&t->p, m + 13, sizeof t->p);
            t->on = true;
            compare_prints();
        }
        break;
    }
    pthread_cond_broadcast(&g_cond);
}

static void on_input(const uint8_t *p, int n) {  // (under g_lock) the friend's controller frames, and what they have
    if (n < 18) return;
    uint64_t s = get64(p);
    uint32_t ack = get32(p + 8), first = get32(p + 12);
    uint16_t count = get16(p + 16);
    if (s != g_scene) return;
    if (ack > g_peer_ack) g_peer_ack = ack;
    if (18 + (int)count * 10 > n) return;
    for (uint16_t i = 0; i < count; i++) {
        uint32_t f = first + i;
        const uint8_t *e = p + 18 + 10 * i;
        NetPad *d = &g_remote[f % RING];
        d->b = get16(e), d->lx = (int16_t)get16(e + 2), d->ly = (int16_t)get16(e + 4), d->rx = (int16_t)get16(e + 6), d->ry = (int16_t)get16(e + 8);
        g_remote_tag[f % RING] = f + 1;
    }
    while (g_remote_tag[g_have % RING] == g_have + 1) g_have++;
    pthread_cond_broadcast(&g_cond);
}

// The last controller packet this PC built (the net thread sends it again while the game waits: a lost one is replaced)
static uint8_t g_inpkt[64 + 10 * 64];
static size_t g_inlen;
static uint64_t g_inpkt_at;

static void on_packet(const struct sockaddr_in *from, const uint8_t *p, int n) {  // (under g_lock)
    if (stun_reply(p, n)) return;
    if (n < 5 || get32(p) != NET_MAGIC) return;
    int type = p[4];
    p += 5, n -= 5;
    if (type == P_PUNCH || type == P_PUNCH_ACK) {
        if (n < 7 || get16(p + 1) != NET_PROTO) return;
        bool peer_host = p[0];
        if (g_phase != NET_CONNECTING && !(g_have_peer && from->sin_addr.s_addr == g_peer.sin_addr.s_addr && from->sin_port == g_peer.sin_port)) return;
        if (peer_host == g_host) {
            set_status(g_host ? LN("You both chose Host: one of you chooses Join.") : LN("You both chose Join: one of you chooses Host."));
            g_phase = NET_ENDED;
            return;
        }
        if (!g_have_peer) {
            g_peer = *from, g_have_peer = true, g_peer_id = get32(p + 3), g_last_recv = now_ns();
            char a[32];
            inet_ntop(AF_INET, &from->sin_addr, a, sizeof a);
            LOG("[net] reached the friend at %s:%u\n", a, ntohs(from->sin_port));
            if (!g_host) {  // the joiner introduces itself
                uint8_t h[1 + 2 + 2 + 32 + 96 + 48] = {M_HELLO};
                put16(h + 1, NET_PROTO), put16(h + 3, (uint16_t)rt_frame_hz());
                my_identity((char *)h + 5, (char *)h + 37, (char *)h + 133);
                rel_send(h, sizeof h);
            }
            g_phase = NET_SETUP;
            set_status(LN("Connected: checking versions"));
        }
        if (type == P_PUNCH) {
            uint8_t r[16];
            size_t h = head(r, P_PUNCH_ACK);
            r[h] = g_host, put16(r + h + 1, NET_PROTO), put32(r + h + 3, g_my_id);
            send_peer(r, h + 7);
        }
        return;
    }
    if (!g_have_peer || from->sin_addr.s_addr != g_peer.sin_addr.s_addr || from->sin_port != g_peer.sin_port) return;
    g_last_recv = now_ns();
    switch (type) {
    case P_REL: rel_piece(p, n); break;
    case P_ACK: if (n >= 4) rel_acked(get32(p)); break;
    case P_INPUT: on_input(p, n); break;
    case P_PING: {
        uint8_t r[24];
        size_t h = head(r, P_PONG);
        if (n >= 8) memcpy(r + h, p, 8), send_peer(r, h + 8);
        break;
    }
    case P_PONG:
        if (n >= 8) {
            int ms = (int)((now_ns() - get64(p)) / 1000000);
            if (g_rtt >= 0) g_jit = (g_jit * 3 + abs(ms - g_rtt)) / 4;  // (how much it varies, as TCP keeps it)
            g_rtt = g_rtt < 0 ? ms : (g_rtt * 7 + ms) / 8;
        }
        break;
    case P_BYE:
        end_session(LN("Your friend left."));
        break;
    }
}

// ------------------------------------------------------------------ the network thread
static void *net_thread(void *arg) {
    (void)arg;
    uint8_t buf[2048];
    bool stun_on = !getenv("LARECOMP_NET_NO_STUN");
    uint64_t stun_start = now_ns(), stun_last = 0;
    if (!stun_on) g_pub = g_lan;
    while (!atomic_load(&g_quit)) {
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(g_sock, &rd);
        struct timeval tv = {0, 5000};
        int r = select((int)g_sock + 1, &rd, NULL, NULL, &tv);
        lag_flush();
        uint64_t t = now_ns();
        pthread_mutex_lock(&g_lock);
        if (r > 0) {
            for (int k = 0; k < 64; k++) {
                struct sockaddr_in from;
                socklen_t fl = sizeof from;
#ifdef _WIN32
                u_long avail = 0;
                if (k && (ioctlsocket(g_sock, FIONREAD, &avail) || !avail)) break;
#else
                if (k) break;
#endif
                int n = (int)recvfrom(g_sock, (char *)buf, sizeof buf, 0, (struct sockaddr *)&from, &fl);
                if (n <= 0) break;
                on_packet(&from, buf, n);
            }
        }
        // (the time again, after the packets: they stamp g_last_recv and the rest, and an earlier t would make
        // t - g_last_recv wrap, a lost connection at the first packet)
        t = now_ns();
        if (g_phase == NET_LOOKUP) {  // STUN: two servers (two different ports seen: a strict router), 3 s at most
            if (t - stun_last > 400000000ull && t - stun_start < 3000000000ull) {
                stun_last = t;
                pthread_mutex_unlock(&g_lock);
                stun_send("stun.l.google.com", "19302");
                stun_send("stun.cloudflare.com", "3478");
                pthread_mutex_lock(&g_lock);
            }
            if (g_stun_got >= 2 || t - stun_start > 3000000000ull) {
                if (!g_stun_got) g_pub = g_lan;
                g_strict = g_stun_got >= 2 && g_stun_ports[0] != g_stun_ports[1];
                make_code();
                g_phase = NET_CODE;
                set_status(g_stun_got ? LN("Send your code to your friend, and enter theirs.") : LN("No internet address found: this code works on your own network only."));
            }
        }
        if (g_phase == NET_CONNECTING && t - g_last_punch > 200000000ull) {  // both PCs send at once (hole punching)
            g_last_punch = t;
            uint8_t p[16];
            size_t h = head(p, P_PUNCH);
            p[h] = g_host, put16(p + h + 1, NET_PROTO), put32(p + h + 3, g_my_id);
            if (g_have_peer) send_peer(p, h + 7);
            else for (int i = 0; i < g_ncand; i++) send_to(&g_cand[i], p, h + 7);
            if (!g_have_peer && t - g_connect_at > 60000000000ull) {
                set_status(LN("Couldn't reach your friend. Check both codes; a strict router or firewall can block it."));
                g_phase = NET_ENDED;
            }
        }
        if (g_have_peer && g_phase != NET_ENDED) {
            rel_resend();
            if (t - g_last_ping > 500000000ull) {
                g_last_ping = t;
                uint8_t p[24];
                size_t h = head(p, P_PING);
                put64(p + h, t);
                send_peer(p, h + 8);
            }
            if (g_inlen && t - g_inpkt_at > 30000000ull) send_peer(g_inpkt, g_inlen), g_inpkt_at = t;
            if (t - g_last_recv > 15000000000ull) end_session(LN("Lost the connection to your friend."));
        }
        // (host) the start was acknowledged (or a second went by): restart
        if (g_host && g_start_at && g_phase == NET_SETUP && (!g_nout || t - g_start_at > 1000000000ull) && t - g_start_at > 100000000ull) {
            g_start_at = 0;
            atomic_store(&g_session, 1);
            g_phase = NET_PLAYING;
            set_status(LN("Playing with your friend (you're player 1)"));
            rt_request_reboot(RT_REBOOT_GAME);
        }
        pthread_mutex_unlock(&g_lock);
    }
    return NULL;
}

// ------------------------------------------------------------------ the menu's calls
static void test_codes(void);
void net_open(bool host) {
    pthread_mutex_lock(&g_lock);
    if (g_phase != NET_IDLE && g_phase != NET_ENDED) { pthread_mutex_unlock(&g_lock); return; }
    pthread_mutex_unlock(&g_lock);
    net_leave();
    pthread_mutex_lock(&g_lock);
    g_host = host, g_have_peer = false, g_ncand = 0, g_out_of_sync = false, g_rtt = -1, g_stun_got = 0, g_strict = false;
    g_nout = 0, g_next_seq = 1, g_next_msg = 1, g_want_msg = 1, g_connect_at = 0, g_start_at = 0;
    for (int i = 0; i < 32; i++) free(g_in[i].data), g_in[i].data = NULL, g_in[i].msg = 0;
    memset(g_seen, 0, sizeof g_seen);
    srand((unsigned)now_ns());
    g_my_id = (uint32_t)rand() << 16 ^ (uint32_t)rand() ^ (uint32_t)now_ns();
    for (int i = 0; i < 12; i++) g_stun_tx[i] = (uint8_t)(rand() ^ (now_ns() >> (i * 3)));
    g_fixed_delay = getenv("LARECOMP_NET_DELAY") ? atoi(getenv("LARECOMP_NET_DELAY")) : 0;
    g_delay = g_fixed_delay > 0 ? g_fixed_delay : 3;
    g_jit = 0;
    // 1.1.0 only for now: on 1.0.0 the two games fell out of step in the first level (its opening scene ended a frame
    // apart on the two PCs: the game's sound threads, which it waits on there, sleep in real time).
    if (game_version() && strcmp(game_version()->key, "dkcr")) {
        set_status(LN("Online play needs game version 1.1.0 (General > Game version)"));
        g_phase = NET_ENDED;
        pthread_mutex_unlock(&g_lock);
        return;
    }
    if (!open_socket()) {
        set_status(LN("Couldn't open a network socket."));
        g_phase = NET_ENDED;
        pthread_mutex_unlock(&g_lock);
        return;
    }
    g_phase = NET_LOOKUP;
    set_status(LN("Getting your code..."));
    atomic_store(&g_quit, false);
    g_thread_on = !pthread_create(&g_thread, NULL, net_thread, NULL);
    pthread_mutex_unlock(&g_lock);
}

bool net_connect(const char *friend_code, char *why, size_t cap) {
    struct sockaddr_in c[2];
    if (!parse_code(friend_code, c)) { snprintf(why, cap, LN("That code isn't right: check it.")); return false; }
    pthread_mutex_lock(&g_lock);
    if (g_phase != NET_CODE) { pthread_mutex_unlock(&g_lock); snprintf(why, cap, LN("Not ready yet.")); return false; }
    g_cand[0] = c[0], g_ncand = 1;
    // the same internet address as this PC's: the same network - its local address is the way (routers don't all
    // pass a packet back in to their own network)
    if (c[1].sin_addr.s_addr != c[0].sin_addr.s_addr || c[1].sin_port != c[0].sin_port) g_cand[g_ncand++] = c[1];
    if (c[0].sin_addr.s_addr == g_pub.sin_addr.s_addr && g_ncand == 2) g_cand[0] = c[1], g_ncand = 1;
    g_phase = NET_CONNECTING, g_connect_at = now_ns(), g_last_punch = 0;
    set_status(LN("Reaching your friend..."));
    pthread_mutex_unlock(&g_lock);
    return true;
}

void net_leave(void) {
    pthread_mutex_lock(&g_lock);
    bool was = atomic_load(&g_session) != 0;
    if (g_have_peer) {
        uint8_t p[8];
        size_t h = head(p, P_BYE);
        for (int i = 0; i < 3; i++) send_peer(p, h);
    }
    atomic_store(&g_quit, true);
    pthread_mutex_unlock(&g_lock);
    if (g_thread_on) pthread_join(g_thread, NULL), g_thread_on = false;
    pthread_mutex_lock(&g_lock);
    if (g_sock != SOCK_BAD) sock_close(g_sock), g_sock = SOCK_BAD;
    g_have_peer = false, g_phase = NET_IDLE, g_status[0] = 0, g_code[0] = 0, g_inlen = 0;
    pthread_cond_broadcast(&g_cond);
    pthread_mutex_unlock(&g_lock);
    if (was) {  // offline again: the player's own save and settings, from a fresh boot
        atomic_store(&g_session, 0);
        if (g_own_saved) g_settings = g_own_settings, g_own_saved = false, settings_save();
        rt_request_reboot(RT_REBOOT_GAME);
    }
}

static void end_session(const char *why) {  // (under g_lock; any thread)
    if (g_phase == NET_ENDED) return;
    set_status("%s", why);
    g_phase = NET_ENDED;
    if (atomic_load(&g_session)) g_ended_restart = true;  // (the game thread restarts offline: net_frame)
    pthread_cond_broadcast(&g_cond);
}

void net_info(NetInfo *o) {
    pthread_mutex_lock(&g_lock);
    o->phase = g_phase, o->host = g_host, o->ping_ms = g_rtt, o->delay = g_delay, o->out_of_sync = g_out_of_sync;
    o->waiting = atomic_load(&g_waiting), o->strict_router = g_strict;
    snprintf(o->code, sizeof o->code, "%s", g_code);
    snprintf(o->status, sizeof o->status, "%s", g_status);
    pthread_mutex_unlock(&g_lock);
}

bool net_session(void) { return atomic_load(&g_session) == 2; }
bool net_menu_locked(void) { return atomic_load(&g_session) != 0; }
const char *net_save_dir(void) { return atomic_load(&g_session) && !g_host ? "netplay_save" : NULL; }
bool net_pad(int id, NetPad *out) {
    if (!net_session() || id < 0 || id > 1) return false;
    pthread_mutex_lock(&g_lock);
    *out = g_agreed[id];
    pthread_mutex_unlock(&g_lock);
    return true;
}

// A restart: a pending session starts with this boot (the joiner takes the host's settings until it ends)
RT_ON_RESET(net_reboot) {
    if (atomic_load(&g_session) == 1) {
        if (!g_host && g_set_len) {
            if (!g_own_saved) g_own_settings = g_settings, g_own_saved = true;
            apply_settings_blob(g_set_blob, g_set_len);
        }
        atomic_store(&g_session, 2);
        LOG("[net] session: this boot plays in step with the friend (delay %d frames)\n", g_delay);
    }
    pthread_mutex_lock(&g_lock);
    g_scene = 0, g_peer_scene = 0, g_peer_end_scene = 0, g_in_scene = false;
    memset(g_agreed, 0, sizeof g_agreed);
    memset(g_mine, 0, sizeof g_mine), memset(g_theirs, 0, sizeof g_theirs);
    reset_scene_state();
    pthread_mutex_unlock(&g_lock);
}

// ------------------------------------------------------------------ settings and the save
// The settings that change what the game does, the host's for both: the frame rate (the game's step), the cheats
// and the sound buffers' size (the game's own: services/fs.c).
static size_t settings_blob(uint8_t *p) {
    size_t o = 0;
    put16(p + o, (uint16_t)g_settings.frame_rate), o += 2;
    bool b[] = {g_settings.cheat_invincible, g_settings.cheat_lives, g_settings.cheat_coins, g_settings.cheat_items,
                g_settings.cheat_crash_guard, g_settings.cheat_diddy, g_settings.cheat_extras, g_settings.cheat_levels,
                g_settings.audio_low_latency, g_settings.reverb};
    for (size_t i = 0; i < sizeof b / sizeof b[0]; i++) p[o++] = b[i];
    put16(p + o, (uint16_t)g_settings.cheat_speed), o += 2;
    p[o++] = g_settings.cheat_rambi;
    p[o++] = g_settings.cheat_super;
    return o;
}
// (settings.c settings_save) What the settings file keeps during a session: the joiner's own values of those
void net_settings_for_save(Settings *s) {
    if (!g_own_saved) return;
    const Settings *o = &g_own_settings;
    s->frame_rate = o->frame_rate, s->cheat_invincible = o->cheat_invincible, s->cheat_lives = o->cheat_lives;
    s->cheat_coins = o->cheat_coins, s->cheat_items = o->cheat_items, s->cheat_crash_guard = o->cheat_crash_guard;
    s->cheat_diddy = o->cheat_diddy, s->cheat_extras = o->cheat_extras, s->cheat_levels = o->cheat_levels;
    s->audio_low_latency = o->audio_low_latency, s->reverb = o->reverb, s->cheat_speed = o->cheat_speed;
    s->cheat_rambi = o->cheat_rambi, s->cheat_super = o->cheat_super;
}
static void apply_settings_blob(const uint8_t *p, size_t n) {
    if (n < 15) return;
    g_settings.frame_rate = get16(p);
    bool *b[] = {&g_settings.cheat_invincible, &g_settings.cheat_lives, &g_settings.cheat_coins, &g_settings.cheat_items,
                 &g_settings.cheat_crash_guard, &g_settings.cheat_diddy, &g_settings.cheat_extras, &g_settings.cheat_levels,
                 &g_settings.audio_low_latency, &g_settings.reverb};
    for (size_t i = 0; i < 10; i++) *b[i] = p[2 + i] != 0;
    g_settings.cheat_speed = get16(p + 12);
    g_settings.cheat_rambi = p[14] != 0;
    if (n > 15) g_settings.cheat_super = p[15] != 0;
}

// The save folder's files (path, size, bytes each), the host's; the joiner's copy goes to netplay_save, apart from
// its own saves
static void read_tree(const char *base, const char *rel, uint8_t **buf, size_t *len, size_t *cap) {
    char dir[1100];
    snprintf(dir, sizeof dir, "%s%s%s", base, *rel ? "/" : "", rel);
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char r[600], full[1700];
        snprintf(r, sizeof r, "%s%s%s", rel, *rel ? "/" : "", e->d_name);
        snprintf(full, sizeof full, "%s/%s", base, r);
        struct stat st;
        if (stat(full, &st)) continue;
        if (S_ISDIR(st.st_mode)) { read_tree(base, r, buf, len, cap); continue; }
        if (st.st_size > 4 << 20 || *len + 300 + (size_t)st.st_size > 16 << 20) continue;
        FILE *f = fopen(full, "rb");
        if (!f) continue;
        size_t need = *len + 2 + strlen(r) + 4 + (size_t)st.st_size;
        if (need > *cap) *cap = need * 2, *buf = realloc(*buf, *cap);
        uint8_t *p = *buf + *len;
        put16(p, (uint16_t)strlen(r)), memcpy(p + 2, r, strlen(r));
        p += 2 + strlen(r);
        size_t got = fread(p + 4, 1, (size_t)st.st_size, f);
        put32(p, (uint32_t)got);
        fclose(f);
        *len += 2 + strlen(r) + 4 + got;
    }
    closedir(d);
}
static size_t read_save(uint8_t **out) {
    extern const char *g_save_dir;
    const char *dir = getenv("LARECOMP_SAVE_DIR") ? getenv("LARECOMP_SAVE_DIR") : g_save_dir;
    size_t len = 0, cap = 0;
    *out = NULL;
    read_tree(dir, "", out, &len, &cap);
    LOG("[net] the save to send: %zu bytes\n", len);
    return len;
}
static void rm_tree(const char *dir) {
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char p[1100];
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        struct stat st;
        if (!stat(p, &st) && S_ISDIR(st.st_mode)) rm_tree(p), rmdir(p);
        else remove(p);
    }
    closedir(d);
}
static bool write_save(const uint8_t *p, size_t n) {
    rm_tree("netplay_save");
    mkdir("netplay_save", 0755);
    for (size_t o = 0; o + 2 <= n;) {
        uint16_t pl = get16(p + o);
        if (o + 2 + pl + 4 > n || pl >= 500) return false;
        char rel[512];
        memcpy(rel, p + o + 2, pl), rel[pl] = 0;
        uint32_t sz = get32(p + o + 2 + pl);
        const uint8_t *data = p + o + 2 + pl + 4;
        if (o + 2 + pl + 4 + sz > n || strstr(rel, "..") || rel[0] == '/' || rel[0] == '\\' || strchr(rel, ':')) return false;
        char path[600];
        snprintf(path, sizeof path, "netplay_save/%s", rel);
        for (char *q = path + 13; *q; q++)
            if (*q == '/') { *q = 0; mkdir(path, 0755); *q = '/'; }
        FILE *f = fopen(path, "wb");
        if (!f || fwrite(data, 1, sz, f) != sz) { if (f) fclose(f); return false; }
        fclose(f);
        o += 2 + pl + 4 + sz;
    }
    LOG("[net] the friend's save stored (%zu bytes)\n", n);
    return true;
}

// ------------------------------------------------------------------ in step, each frame (det.c, game thread)
extern void input_net_sample(NetPad *out);  // input.c: this PC's own controller (keyboard, pad, touch, test scripts)

static void send_inputs(void) {  // (under g_lock) this PC's frames the friend hasn't got yet
    uint32_t last = g_frame + (uint32_t)g_delay;  // (the newest: this frame's reading, for frame + delay)
    uint32_t first = g_peer_ack;
    if (last + 1 > first + 64) first = last + 1 - 64;
    uint8_t *p = g_inpkt;
    size_t h = head(p, P_INPUT);
    put64(p + h, g_scene), put32(p + h + 8, 0), put32(p + h + 12, first);
    put32(p + h + 8, g_have);  // (what this PC has of the friend's)
    uint16_t count = (uint16_t)(last + 1 - first);
    put16(p + h + 16, count);
    for (uint16_t i = 0; i < count; i++) {
        const NetPad *d = &g_local[(first + i) % RING];
        uint8_t *e = p + h + 18 + 10 * i;
        put16(e, d->b), put16(e + 2, (uint16_t)d->lx), put16(e + 4, (uint16_t)d->ly), put16(e + 6, (uint16_t)d->rx), put16(e + 8, (uint16_t)d->ry);
    }
    g_inlen = h + 18 + 10 * (size_t)count, g_inpkt_at = now_ns();
    send_peer(g_inpkt, g_inlen);
}

// Waits (game thread) until ready() holds, the session ends or the game reboots; "Waiting for your friend" after a
// moment. false: give up on it.
// (The window keeps showing the last frame meanwhile, with the menu and a "waiting" notice: backend_represent, as the
// game's keyboard dialog does.) A wait can be long: the friend's PC still loading the scene.
static bool wait_for(bool (*ready)(void), const char *what) {
    if (ready()) return true;
    extern void backend_represent(void);
    extern volatile int g_rt_unwind;
    uint64_t start = now_ns(), shown = 0;
    bool told = false;
    while (!ready()) {
        if (g_phase != NET_PLAYING || rt_reboot_requested() || g_rt_unwind) return false;
        uint64_t t = now_ns();
        if (t - start > 300000000ull && !atomic_load(&g_waiting)) atomic_store(&g_waiting, true);
        if (t - start > 5000000000ull && !told) told = true, LOG("[net] still waiting for the friend (%s)\n", what);
        if (t - start > 120000000000ull) { end_session(LN("Your friend's game stopped answering.")); return false; }
        if (t - start > 100000000ull && t - shown > 16000000ull) {
            shown = t;
            pthread_mutex_unlock(&g_lock);
            backend_represent();
            pthread_mutex_lock(&g_lock);
            continue;
        }
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += 2000000;
        if (ts.tv_nsec >= 1000000000) ts.tv_sec++, ts.tv_nsec -= 1000000000;
        pthread_cond_timedwait(&g_cond, &g_lock, &ts);
    }
    atomic_store(&g_waiting, false);
    return true;
}
static bool peer_arrived(void) { return g_peer_scene >= g_scene; }
// (host) A scene's input delay: frames enough for a controller reading to reach the friend (half the ping, a little more
// for how much it varies, a frame for the two games' frames not starting together) before the frame that uses it, so
// neither game waits on the other's. 3 at least (as near friends were tested), 250 ms at most: farther, a wait now and
// then beats controls that answer that late.
static int pick_delay(void) {
    if (g_fixed_delay > 0) return g_fixed_delay;
    double frame_ms = 1000.0 / (rt_frame_hz() > 0 ? rt_frame_hz() : 60);
    int d = g_rtt < 0 ? 3 : 1 + (int)ceil((g_rtt / 2.0 + 2 * g_jit + 4) / frame_ms), most = (int)(250 / frame_ms);
    return d < 3 ? 3 : d > most ? most : d;
}
extern void audio_det_align_to(uint64_t played);
extern uint64_t audio_det_played(void);
static bool remote_frame(void) {
    return g_remote_tag[g_frame % RING] == g_frame + 1 || (g_peer_end_scene == g_scene && g_frame >= g_peer_end_frames);
}
static bool rng_frame(void) { return (g_frame < RNG_FRAMES && g_rng_tag[g_frame] == g_frame + 1) || g_rng_end <= g_frame; }

void net_frame(const NetScene *s) {
    if (atomic_load(&g_session) != 2) return;
    pthread_mutex_lock(&g_lock);
    if (g_ended_restart) {  // (the friend left or the connection went: offline again, from a fresh boot)
        g_ended_restart = false;
        pthread_mutex_unlock(&g_lock);
        atomic_store(&g_session, 0);
        if (g_own_saved) g_settings = g_own_settings, g_own_saved = false, settings_save();
        rt_request_reboot(RT_REBOOT_GAME);
        return;
    }
    if (!s->in_scene) {  // a load: nobody's controller counts; the friend learns where this scene ended
        if (g_in_scene) {
            uint8_t m[13] = {M_END};
            put64(m + 1, g_scene), put32(m + 9, g_frame);
            rel_send(m, sizeof m);
            g_in_scene = false, g_inlen = 0;
        }
        memset(g_agreed, 0, sizeof g_agreed);
        pthread_mutex_unlock(&g_lock);
        return;
    }
    if (!g_in_scene || s->scene != g_scene) {  // a new scene: both games wait for each other here
        g_in_scene = true;
        g_scene = s->scene;
        reset_scene_state();
        memset(g_local, 0, sizeof g_local);  // (frames 0 .. delay - 1: nobody's controller yet)
        if (g_host) g_delay = pick_delay();
        uint8_t m[22] = {M_SCENE};
        uint64_t played = audio_det_played();
        put64(m + 1, g_scene), put32(m + 9, s->objs), put64(m + 13, played), m[21] = (uint8_t)g_delay;
        rel_send(m, sizeof m);
        LOG("[net] scene %llu (%u objects): waiting for the friend\n", (unsigned long long)g_scene, s->objs);
        if (!wait_for(peer_arrived, "scene start")) { pthread_mutex_unlock(&g_lock); return; }
        if (!g_host && g_peer_delay > 0) g_delay = g_peer_delay;  // (the host's pick: both must use the same)
        static int told = -1;
        if (told != g_delay) told = g_delay, LOG("[net] input delay %d frames (ping %d ms, varying %d)\n", g_delay, g_rtt, g_jit);
        // (both start the scene's sound at the later of the two clocks: services/audio.c audio_det_align_to)
        audio_det_align_to(g_peer_played > played ? g_peer_played : played);
    }
    // the host's random state in the scene's first frames (the game's tick 0), put in place on the joiner's
    if (s->st == 0 && g_frame < RNG_FRAMES) {
        if (g_host) {
            uint8_t m[17 + 4096];
            size_t n = det_rng_read(m + 17, 4096);
            m[0] = M_RNG, put64(m + 1, g_scene), put32(m + 9, g_frame), put32(m + 13, (uint32_t)n);
            rel_send(m, 17 + n);
        } else if (wait_for(rng_frame, "random state") && g_rng_tag[g_frame] == g_frame + 1)
            det_rng_write(g_rng[g_frame], g_rng_len[g_frame]);
        else if (g_rng_end <= g_frame) LOG("[net] scene %llu: the friend's game already moved at frame %u\n", (unsigned long long)g_scene, g_frame);
    } else if (g_host && g_frame <= RNG_FRAMES && s->st) {
        static uint64_t sent_for;
        if (sent_for != g_scene) {
            sent_for = g_scene;
            uint8_t m[13] = {M_RNGEND};
            put64(m + 1, g_scene), put32(m + 9, g_frame);
            rel_send(m, sizeof m);
        }
    }
    // this PC's controller now, for frame + delay; the friend's for this frame
    NetPad mine;
    pthread_mutex_unlock(&g_lock);
    input_net_sample(&mine);
    pthread_mutex_lock(&g_lock);
    g_local[(g_frame + (uint32_t)g_delay) % RING] = mine;
    send_inputs();
    if (!wait_for(remote_frame, "controller")) { pthread_mutex_unlock(&g_lock); return; }
    NetPad theirs = {0};
    if (g_remote_tag[g_frame % RING] == g_frame + 1) theirs = g_remote[g_frame % RING];
    else {
        static uint64_t told;
        if (told != g_scene) told = g_scene, LOG("[net] scene %llu: the friend's ended after %u frames, this one goes on\n", (unsigned long long)g_scene, g_peer_end_frames);
    }
    NetPad own = g_local[g_frame % RING];
    g_agreed[0] = g_host ? own : theirs;
    g_agreed[1] = g_host ? theirs : own;
    // the fingerprint, every second
    if (g_frame % 60 == 30) {
        DetPrint dp;  // (taken before it's listed: the net thread compares the friend's with the listed ones)
        pthread_mutex_unlock(&g_lock);
        det_fingerprint(&dp);
        pthread_mutex_lock(&g_lock);
        static int k;
        Print *p = &g_mine[k++ % 16];
        p->scene = g_scene, p->frame = g_frame, p->p = dp, p->on = true;
        uint8_t m[13 + sizeof(DetPrint)] = {M_HASH};
        put64(m + 1, g_scene), put32(m + 9, g_frame);
        memcpy(m + 13, &dp, sizeof dp);
        rel_send(m, sizeof m);
        compare_prints();
    }
    g_frame++;
    pthread_mutex_unlock(&g_lock);
}

// ------------------------------------------------------------------ test: codes through a folder
static void *test_thread(void *arg) {
    (void)arg;
    const char *dir = getenv("LARECOMP_NET_CODES");
    bool host = !strcmp(getenv("LARECOMP_NET_TEST"), "host");
    char mine[600], theirs[600];
    snprintf(mine, sizeof mine, "%s/%s.code", dir, host ? "host" : "join");
    snprintf(theirs, sizeof theirs, "%s/%s.code", dir, host ? "join" : "host");
    net_open(host);
    for (int i = 0; i < 6000; i++) {
        NetInfo in;
        net_info(&in);
        if (in.phase == NET_CODE) {
            FILE *f = fopen(mine, "w");
            if (f) fputs(in.code, f), fclose(f);
            LOG("[net] test: my code %s\n", in.code);
            break;
        }
        struct timespec ts = {0, 10000000};
        nanosleep(&ts, NULL);
    }
    for (int i = 0; i < 12000; i++) {
        char code[64] = {0};
        FILE *f = fopen(theirs, "r");
        if (f) {
            if (fgets(code, sizeof code, f)) {
                fclose(f);
                char why[200];
                LOG("[net] test: friend's code %s\n", code);
                if (!net_connect(code, why, sizeof why)) LOG("[net] test: %s\n", why);
                return NULL;
            }
            fclose(f);
        }
        struct timespec ts = {0, 50000000};
        nanosleep(&ts, NULL);
    }
    return NULL;
}
__attribute__((constructor)) static void net_test_start(void) {}
void net_test_frame(void) {  // (det.c: once the game draws)
    static bool started;
    if (started || !getenv("LARECOMP_NET_TEST") || !getenv("LARECOMP_NET_CODES")) return;
    started = true;
    pthread_t t;
    if (!pthread_create(&t, NULL, test_thread, NULL)) pthread_detach(t);
}
