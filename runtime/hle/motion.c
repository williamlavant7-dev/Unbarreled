// Motion controls: the controller's accelerometer and gyroscope (SDL's gamepad sensors) as the game's six-axis
// sensor (nn::hid SixAxisSensor). The game reads it to roll and ground pound by shaking the controller, as on Switch
// (issue #61). A DualSense / DualShock 4 / Switch Pro controller has one sensor, a Joy-Con pair one in each Joy-Con
// (SDL_SENSOR_ACCEL_L / _R: the game's two handles of JoyDual).
#include <SDL3/SDL.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "../hle.h"
#include "../settings.h"

// nn::hid::SixAxisSensorState (0x60 bytes)
typedef struct {
    int64_t delta_time;     // ns since the sample before
    int64_t sampling;       // counts up per sample
    float accel[3];         // G (gravity reads 1)
    float gyro[3];          // turns a second (1 = 360 degrees a second)
    float angle[3];         // turns, summed from gyro
    float dir[3][3];        // the controller's orientation: its x, y and z axes
    uint32_t attributes;    // bit 0 IsConnected, bit 1 IsInterpolated
    uint32_t reserved;
} SixAxisState;
_Static_assert(sizeof(SixAxisState) == 0x60, "SixAxisSensorState");

// Per sensor (0: the controller's own, 1: left Joy-Con, 2: right Joy-Con): the latest readings and recent samples,
// newest last. Written on the main thread (sensor events), read on the game's threads.
enum { RING = 32 };
typedef struct {
    float accel[3], gyro[3];
    uint64_t last_ns;
    SixAxisState s;          // the running state (angle, direction)
    SixAxisState ring[RING];
    int64_t count;
} Sensor;
static Sensor g_sensor[3];
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static _Atomic int g_sensors;  // bit per sensor the active controller has (0: no motion)

static void lock(void) { pthread_mutex_lock(&g_lock); }
static void unlock(void) { pthread_mutex_unlock(&g_lock); }

static void reset_sensor(Sensor *m) {
    memset(m, 0, sizeof *m);
    m->s.dir[0][0] = m->s.dir[1][1] = m->s.dir[2][2] = 1;
}

// The game's axes, from SDL's (x right, y up out of the controller's face, z toward the player; the accelerometer's
// reaction force in m/s², radians a second): x right, y away from the player, z up out of the face, the accelerometer
// reading gravity's pull, so a controller lying flat reads (0, 0, -1) G.
static void to_game(const float in[3], float out[3], float scale, bool accel) {
    if (accel) out[0] = -in[0] * scale, out[1] = in[2] * scale, out[2] = -in[1] * scale;
    else out[0] = in[0] * scale, out[1] = -in[2] * scale, out[2] = in[1] * scale;
}

// One sample: the orientation turned by gyro over dt, the state stored.
static void add_sample(Sensor *m, uint64_t ns) {
    SixAxisState *s = &m->s;
    double dt = m->last_ns && ns > m->last_ns ? (ns - m->last_ns) * 1e-9 : 0.005;
    if (dt > 0.1) dt = 0.1;
    m->last_ns = ns;
    memcpy(s->accel, m->accel, sizeof s->accel);
    memcpy(s->gyro, m->gyro, sizeof s->gyro);
    for (int i = 0; i < 3; i++) s->angle[i] += (float)(s->gyro[i] * dt);
    // turn the axes by the rotation over dt (gyro in turns a second: angle in radians = gyro * 2 pi * dt)
    double w[3] = {s->gyro[0] * 2 * M_PI * dt, s->gyro[1] * 2 * M_PI * dt, s->gyro[2] * 2 * M_PI * dt};
    double th = sqrt(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]);
    if (th > 1e-9) {
        double k[3] = {w[0] / th, w[1] / th, w[2] / th}, c = cos(th), sn = sin(th);
        for (int a = 0; a < 3; a++) {
            double v[3] = {s->dir[a][0], s->dir[a][1], s->dir[a][2]};
            double kv = k[0] * v[0] + k[1] * v[1] + k[2] * v[2];
            double x[3] = {k[1] * v[2] - k[2] * v[1], k[2] * v[0] - k[0] * v[2], k[0] * v[1] - k[1] * v[0]};
            for (int i = 0; i < 3; i++) s->dir[a][i] = (float)(v[i] * c + x[i] * sn + k[i] * kv * (1 - c));
        }
    }
    s->delta_time = (int64_t)(dt * 1e9);
    s->sampling = ++m->count;
    s->attributes = 1;
    m->ring[m->count % RING] = *s;
}

// From input.c: the active controller changed (NULL: none). Its sensors are turned on, the others' left off.
void motion_use_pad(SDL_Gamepad *pad) {
    static SDL_Gamepad *on;
    static const SDL_SensorType types[] = {SDL_SENSOR_ACCEL, SDL_SENSOR_GYRO, SDL_SENSOR_ACCEL_L, SDL_SENSOR_GYRO_L,
                                           SDL_SENSOR_ACCEL_R, SDL_SENSOR_GYRO_R};
    if (on && on != pad)
        for (int i = 0; i < 6; i++)
            if (SDL_GamepadHasSensor(on, types[i])) SDL_SetGamepadSensorEnabled(on, types[i], false);
    on = pad;
    int have = 0;
    for (int i = 0; pad && i < 6; i++)
        if (SDL_GamepadHasSensor(pad, types[i]) && SDL_SetGamepadSensorEnabled(pad, types[i], true)) have |= 1 << (i / 2);
    lock();
    for (int i = 0; i < 3; i++) reset_sensor(&g_sensor[i]);
    unlock();
    if (have != g_sensors || pad)
        LOG("[motion] %s: %s\n", pad ? SDL_GetGamepadName(pad) : "no controller",
            have & 1 ? "motion sensor" : have & 6 ? "a motion sensor in each Joy-Con" : "no motion sensor");
    g_sensors = have;
}

// Motion controls on, with a controller that has a motion sensor (or a test's shake): the game is shown a pair of
// Joy-Con (input.c p1_style)
bool motion_joycon_pair(void) { return g_settings.motion && (g_sensors || ENV("LARECOMP_SHAKE")); }

// From input.c: an SDL_EVENT_GAMEPAD_SENSOR_UPDATE of the active controller
void motion_sensor_event(int type, const float v[3], uint64_t ns) {
    int i = type == SDL_SENSOR_ACCEL || type == SDL_SENSOR_GYRO ? 0 : type == SDL_SENSOR_ACCEL_L || type == SDL_SENSOR_GYRO_L ? 1 : 2;
    bool accel = type == SDL_SENSOR_ACCEL || type == SDL_SENSOR_ACCEL_L || type == SDL_SENSOR_ACCEL_R;
    lock();
    Sensor *m = &g_sensor[i];
    if (accel) {
        to_game(v, m->accel, 1.0f / SDL_STANDARD_GRAVITY, true);
        add_sample(m, ns);  // (a sample per accelerometer reading, with the latest gyro)
    } else {
        to_game(v, m->gyro, (float)(1 / (2 * M_PI)), false);
    }
    unlock();
}

// (test) LARECOMP_SHAKE=<frame>:<frames>[,...]: the controller shaken hard (side to side, 8 times a second) for that
// many presented frames, with or without a controller.
static bool test_shake(SixAxisState *out) {
    const char *spec = ENV("LARECOMP_SHAKE");
    if (!spec) return false;
    extern uint64_t renderer_present_count(void);
    uint64_t f = renderer_present_count();
    for (const char *p = spec; p && *p; p = strchr(p, ','), p = p ? p + 1 : NULL) {
        long at, n;
        if (sscanf(p, "%ld:%ld", &at, &n) != 2) break;
        if ((long)f < at || (long)f >= at + n) continue;
        static int64_t count;
        double t = SDL_GetTicksNS() * 1e-9, w = sin(2 * M_PI * 8 * t);
        memset(out, 0, sizeof *out);
        out->delta_time = 5000000;
        out->sampling = ++count;
        out->accel[0] = (float)(3.5 * w);
        out->accel[1] = (float)(1.5 * w);
        out->accel[2] = (float)(-1 + 2.5 * w);
        out->gyro[2] = (float)(2 * w);
        out->dir[0][0] = out->dir[1][1] = out->dir[2][2] = 1;
        out->attributes = 1;
        return true;
    }
    return false;
}

// SixAxisSensorHandle: style index (3 FullKey, 4 Handheld, 5 JoyDual, 6 JoyLeft, 7 JoyRight), player, device (0 left,
// 1 right, 2 none), padding
static int handle_sensor(uint32_t h) {
    int style = h & 0xFF, dev = (h >> 16) & 0xFF;
    if (style == 5 || style == 4) return dev == 1 ? 2 : 1;  // (a Joy-Con pair: its own sensor if it has one, else the left's)
    return 0;
}
static int pick(int want) {  // the sensor that answers for that one
    int have = g_sensors;
    if (have & (1 << want)) return want;
    if (have & 1) return 0;
    if (have & 2) return 1;
    return have & 4 ? 2 : -1;
}

// GetSixAxisSensorHandles(out, count, npad id, style set): JoyDual and Handheld have a sensor in each Joy-Con
HLE_FUNC("_ZN2nn3hid23GetSixAxisSensorHandlesEPNS0_19SixAxisSensorHandleEiRKjNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE", hid_sixaxis_handles) {
    uint32_t *out = (uint32_t *)(uintptr_t)c->x[0];
    int count = (int)c->x[1];
    uint32_t id = *(uint32_t *)(uintptr_t)c->x[2], styles = (uint32_t)c->x[3];
    int style = styles & 1 ? 3 : styles & 2 ? 4 : styles & 4 ? 5 : styles & 8 ? 6 : styles & 16 ? 7 : 3;
    int n = style == 5 || style == 4 ? 2 : 1;
    if (n > count) n = count;
    for (int i = 0; i < n; i++)
        out[i] = (uint32_t)style | (id & 0xFF) << 8 | (uint32_t)(n == 2 ? i : style == 6 ? 0 : style == 7 ? 1 : 2) << 16;
    static int nlog;
    if (nlog++ < 8) LOG("[motion] sensor handles: player %#x styles %#x -> %d\n", id, styles, n);
    c->x[0] = (uint64_t)n;
}
HLE_FUNC("_ZN2nn3hid18StartSixAxisSensorERKNS0_19SixAxisSensorHandleE", hid_sixaxis_start) {
    static int nlog;
    if (nlog++ < 8) LOG("[motion] sensor %#x started\n", *(uint32_t *)(uintptr_t)c->x[0]);
    c->x[0] = 0;
}
HLE_FUNC("_ZN2nn3hid17StopSixAxisSensorERKNS0_19SixAxisSensorHandleE", hid_sixaxis_stop) { c->x[0] = 0; }

// The newest count samples of that handle's sensor, newest first; the number written
static int states(SixAxisState *out, int count, uint32_t h) {
    if (count <= 0) return 0;
    if (test_shake(out)) return 1;
    lock();
    int s = pick(handle_sensor(h)), n = 0;
    if (s >= 0) {
        Sensor *m = &g_sensor[s];
        for (; n < count && n < RING && n < m->count; n++) out[n] = m->ring[(m->count - n) % RING];
    }
    unlock();
    if (!n) {  // no sensor, or none read yet: at rest, flat (a controller without one reads as such on Switch too)
        memset(out, 0, sizeof *out);
        out->accel[2] = -1;
        out->dir[0][0] = out->dir[1][1] = out->dir[2][2] = 1;
        out->attributes = 1;
        n = 1;
    }
    return n;
}
HLE_FUNC("_ZN2nn3hid21GetSixAxisSensorStateEPNS0_18SixAxisSensorStateERKNS0_19SixAxisSensorHandleE", hid_sixaxis_state) {
    states((SixAxisState *)(uintptr_t)c->x[0], 1, *(uint32_t *)(uintptr_t)c->x[1]);
}
HLE_FUNC("_ZN2nn3hid22GetSixAxisSensorStatesEPNS0_18SixAxisSensorStateEiRKNS0_19SixAxisSensorHandleE", hid_sixaxis_states) {
    c->x[0] = (uint64_t)states((SixAxisState *)(uintptr_t)c->x[0], (int)c->x[1], *(uint32_t *)(uintptr_t)c->x[2]);
}

RT_ON_RESET(motion_reset) {  // (reboot: the game asks for its handles again)
    lock();
    for (int i = 0; i < 3; i++) reset_sensor(&g_sensor[i]);
    unlock();
}
