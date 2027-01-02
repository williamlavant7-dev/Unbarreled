// Loading screens: a level's data read into memory ahead of the game.
//
// A level is read as several hundred small pieces, out of its own files and a dozen files it shares with other levels.
// On a hard drive each piece is a seek: a first load of 1-B spent 3.1 s reading, and 0.7 s once Windows had the same
// pieces in memory. The game starts reading only after its first transition, some 2 s after the level was chosen, and
// the drive has nothing to do until then.
//
// So what each scene's load reads is noted (cache/level_loads/<version>_<scene>.txt: file, offset, size), and as the
// scene is next loaded a thread of ours reads those pieces as soon as the load starts, neighbours in one go. Only the
// system's file cache is filled: the game reads as before, through runtime/services/fs.c, and finds them there. A
// scene with no note yet has its own files (Data/level<n>, sharedassets<n>) read ahead, n from the list of scenes in
// Data/globalgamemanagers. LARECOMP_LOAD_AHEAD=0: off.
//
// The first level of a session is the slowest: what all levels share isn't in memory yet either, more than the drive
// reads in those 2 s. So as the title screen comes up, the pieces of the level played last are read
// (cache/level_loads/<version>_last.txt): the player most likely goes on there, and any other level shares most of it.
//
// The load is SceneLoader's LoadSceneWithTieWipeTransition, a coroutine: Unity calls its MoveNext through a pointer
// until it ends, so it's replaced (dispatch.c hle_override) by itself with this around it.
#include "../game_addresses.h"
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../cpu.h"
#include "../hle.h"
#include "../platform.h"
#include "../rt.h"

#define DIR_NAME "cache/level_loads"
#define PIECES 4096
#define GAP (256u << 10)           // pieces this close are one read: passing over the gap costs a drive less than a seek
#define MOST (768ull << 20)        // of one scene
#define TITLE_SCENE "Data/level2"  // (MainMenu_Generated: scene 2 in both versions)
#define SAVE_FROM (512u << 10)     // new bytes a load must read for its note to be written again

const char *fs_romfs_host_path(const char *rel);  // runtime/services/fs.c

typedef struct { char *file; uint64_t off, size; } Piece;
typedef struct { Piece p[PIECES]; int n; } List;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static List g_note;             // the scene being loaded: the pieces noted before, then what this load adds
static uint64_t g_added;        // bytes this load added
static char g_scene[128];       // "" while none is loading
static _Atomic bool g_noting;
static bool g_on;
static _Atomic unsigned g_load;  // counts the loads: a reader of an older one stops

static uint64_t list_bytes(const List *l) {
    uint64_t b = 0;
    for (int i = 0; i < l->n; i++) b += l->p[i].size;
    return b;
}

static void list_clear(List *l) {
    for (int i = 0; i < l->n; i++) free(l->p[i].file);
    l->n = 0;
}

// [off, off + size) of file joined to a piece near it, or added; the bytes that are new
static uint64_t list_add(List *l, const char *file, uint64_t off, uint64_t size) {
    uint64_t end = off + size;
    for (int i = 0; i < l->n; i++) {
        Piece *p = &l->p[i];
        uint64_t pe = p->off + p->size;
        if (off > pe + GAP || end + GAP < p->off || strcmp(p->file, file)) continue;
        uint64_t a = off < p->off ? off : p->off, b = end > pe ? end : pe, was = p->size;
        p->off = a, p->size = b - a;
        return p->size - was;
    }
    if (l->n == PIECES) return 0;
    char *name = strdup(file);
    if (!name) return 0;
    l->p[l->n++] = (Piece){name, off, size};
    return size;
}

static void note_path(char *out, size_t n, const char *scene) {
    const GameVersion *v = game_version();
    snprintf(out, n, DIR_NAME "/%s_%s.txt", v ? v->key : "game", scene);
}

static void note_load(List *l, const char *scene) {
    char path[256], line[512];
    note_path(path, sizeof path, scene);
    FILE *f = fopen(path, "r");
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        unsigned long long off, size;
        int at = 0;
        if (sscanf(line, "%llu %llu %n", &off, &size, &at) != 2 || !at) continue;
        line[strcspn(line, "\r\n")] = 0;
        if (line[at] && size && size <= MOST) list_add(l, line + at, off, size);
    }
    fclose(f);
}

static void note_save(const List *l, const char *scene) {
    char path[256], tmp[264];
    note_path(path, sizeof path, scene);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    mkdir("cache", 0755);
    mkdir(DIR_NAME, 0755);
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    for (int i = 0; i < l->n; i++)
        fprintf(f, "%llu %llu %s\n", (unsigned long long)l->p[i].off, (unsigned long long)l->p[i].size, l->p[i].file);
    bool ok = !ferror(f);
    if (fclose(f) || !ok) { remove(tmp); return; }
    remove(path);  // (Windows: rename doesn't replace)
    rename(tmp, path);
}

// The scene's number, its place in the game's list of scenes; -1: not there
static int scene_number(const char *scene) {
    const char *path = fs_romfs_host_path("Data/globalgamemanagers");
    FILE *f = path ? fopen(path, "rb") : NULL;
    if (!f) return -1;
    char want[160];
    int wn = snprintf(want, sizeof want, "/%s.unity", scene), n = 0, found = -1;
    size_t cap = 8u << 20;
    char *b = malloc(cap);
    size_t got = b ? fread(b, 1, cap, f) : 0;
    fclose(f);
    for (size_t i = 0; i + 6 <= got && found < 0; i++) {
        if (b[i] != '.' || memcmp(b + i, ".unity", 6)) continue;
        if (i + 6 >= (size_t)wn && !memcmp(b + i + 6 - wn, want, (size_t)wn)) found = n;
        n++;
    }
    free(b);
    return found;
}

// The pieces in the order a drive likes: files as the game first gets to them, each from its start
static void list_sort(List *l) {
    List *o = calloc(1, sizeof *o);
    if (!o) return;
    for (int i = 0; i < l->n; i++) {
        if (!l->p[i].file) continue;
        int from = o->n;
        for (int j = i; j < l->n; j++) {  // (the pieces of this one's file, put in place)
            Piece p = l->p[j];
            if (!p.file || (j != i && strcmp(p.file, o->p[from].file))) continue;
            int k = o->n++;
            for (; k > from && o->p[k - 1].off > p.off; k--) o->p[k] = o->p[k - 1];
            o->p[k] = p, l->p[j].file = NULL;
        }
    }
    memcpy(l, o, sizeof *l);
    free(o);
}

typedef struct { unsigned load; char scene[128]; List list; } Job;

static void *reader(void *arg) {
    Job *j = arg;
    plat_thread_background();
    uint64_t t0 = plat_now_ns(), bytes = 0;
    bool noted = j->list.n > 0;
    if (!noted) {
        int n = scene_number(j->scene);
        static const char *const own[] = {"Data/level%d", "Data/sharedassets%d.assets", "Data/sharedassets%d.assets.resS"};
        for (int i = 0; n >= 0 && i < 3; i++) {
            char rel[64];
            snprintf(rel, sizeof rel, own[i], n);
            list_add(&j->list, rel, 0, MOST);  // (to its end)
        }
    }
    list_sort(&j->list);
    size_t step = 1u << 20;
    uint8_t *buf = malloc(step);
    for (int i = 0; buf && i < j->list.n; i++) {
        const Piece *p = &j->list.p[i];
        const char *path = fs_romfs_host_path(p->file);
        int fd = path ? open(path, O_RDONLY) : -1;
        if (fd < 0) continue;
        for (uint64_t o = 0; o < p->size;) {
            if (atomic_load(&g_load) != j->load) { close(fd); goto out; }
            uint64_t n = p->size - o < step ? p->size - o : step;
            ssize_t r = pread(fd, buf, (size_t)n, (off_t)(p->off + o));
            if (r <= 0) break;
            o += (uint64_t)r, bytes += (uint64_t)r;
        }
        close(fd);
    }
    LOG("[load] %s: %llu MB in %d pieces read ahead in %llu ms%s\n", j->scene, (unsigned long long)(bytes >> 20),
        j->list.n, (unsigned long long)((plat_now_ns() - t0) / 1000000), noted ? "" : " (its own files: first load)");
out:
    free(buf);
    list_clear(&j->list);
    free(j);
    return NULL;
}

static void load_starts(const char *scene) {
    unsigned load = atomic_fetch_add(&g_load, 1) + 1;
    Job *j = calloc(1, sizeof *j);
    pthread_mutex_lock(&g_lock);
    list_clear(&g_note);
    g_added = 0;
    snprintf(g_scene, sizeof g_scene, "%s", scene);
    note_load(&g_note, scene);
    if (j) {
        j->load = load;
        snprintf(j->scene, sizeof j->scene, "%s", scene);
        for (int i = 0; i < g_note.n; i++) list_add(&j->list, g_note.p[i].file, g_note.p[i].off, g_note.p[i].size);
    }
    pthread_mutex_unlock(&g_lock);
    atomic_store(&g_noting, true);
    pthread_t t;
    if (!j) return;
    if (pthread_create(&t, NULL, reader, j)) { list_clear(&j->list); free(j); return; }
    pthread_detach(t);
}

static void load_ends(void) {
    atomic_store(&g_noting, false);
    pthread_mutex_lock(&g_lock);
    if (g_scene[0] && g_added >= SAVE_FROM) note_save(&g_note, g_scene);
    if (!strncmp(g_scene, "World_", 6)) {  // (a level)
        char path[256];
        note_path(path, sizeof path, "last");
        FILE *f = fopen(path, "w");
        if (f) fprintf(f, "%s\n", g_scene), fclose(f);
    }
    g_scene[0] = 0;
    pthread_mutex_unlock(&g_lock);
}

static void *title_reader(void *arg) {
    Job *j = arg;
    char path[256];
    note_path(path, sizeof path, "last");
    FILE *f = fopen(path, "r");
    if (f) {
        if (fgets(j->scene, sizeof j->scene, f)) j->scene[strcspn(j->scene, "\r\n")] = 0;
        fclose(f);
    }
    if (j->scene[0]) note_load(&j->list, j->scene);
    if (!j->list.n) { free(j); return NULL; }
    plat_sleep_until_ns(plat_now_ns() + 1000000000ull);  // (the title's own data first)
    return reader(j);
}

static void title_loads(void) {
    Job *j = calloc(1, sizeof *j);
    pthread_t t;
    if (!j) return;
    j->load = atomic_load(&g_load);  // (a level's load stops it)
    if (pthread_create(&t, NULL, title_reader, j)) { free(j); return; }
    pthread_detach(t);
}

// Every read the game makes of its data (fs.c, the raw image's Read): file's path in the image, the part of it read
void load_ahead_note(const char *file, uint64_t off, uint64_t size) {
    static _Atomic bool title;
    if (!atomic_load_explicit(&title, memory_order_relaxed) && g_on && !strcmp(file, TITLE_SCENE) && !atomic_exchange(&title, true))
        title_loads();
    if (!atomic_load_explicit(&g_noting, memory_order_relaxed)) return;
    pthread_mutex_lock(&g_lock);
    if (g_scene[0] && list_bytes(&g_note) + size <= MOST) g_added += list_add(&g_note, file, off, size);
    pthread_mutex_unlock(&g_lock);
}

static uint64_t rd64(uint64_t a) { return *(volatile uint64_t *)(uintptr_t)a; }

// The scene's name, as a file's name can have it: false when it isn't one
static bool scene_name(uint64_t self, char *out, size_t cap) {
    uint64_t ref = rd64(self + 0x30);          // sceneData.SceneReference
    uint64_t str = ref ? rd64(ref + 0x18) : 0;  // m_SceneName
    if (!str) return false;
    int n = *(volatile int *)(uintptr_t)(str + 0x10);
    if (n <= 0 || (size_t)n >= cap) return false;
    for (int i = 0; i < n; i++) {
        uint16_t ch = ((volatile uint16_t *)(uintptr_t)(str + 0x14))[i];
        if (!(ch == '_' || ch == '-' || (ch >= '0' && ch <= '9') || ((ch | 32) >= 'a' && (ch | 32) <= 'z'))) return false;
        out[i] = (char)ch;
    }
    out[n] = 0;
    return true;
}

static void load_move_next(Cpu *c) {
    uint64_t self = c->x[0];
    volatile int *state = (volatile int *)(uintptr_t)(self + 0x10);  // <>1__state: 0 as it starts, -1 once it's over
    char scene[128];
    if (*state == 0 && scene_name(self, scene, sizeof scene)) load_starts(scene);
    dispatch_lookup(GA(LOAD_SCENE_MOVE_NEXT))(c);
    if (*state == -1) load_ends();
}

void load_ahead_init(void) {
    const char *e = getenv("LARECOMP_LOAD_AHEAD");
    g_on = !e || atoi(e);
    if (!g_on) return;
    hle_override(GA(LOAD_SCENE_MOVE_NEXT), load_move_next, "SceneLoader.LoadSceneWithTieWipeTransition.MoveNext");
}
