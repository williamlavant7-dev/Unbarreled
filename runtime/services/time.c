// time:u / time:a / time:s
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "../hle.h"
#include "../ipc.h"

static const uint8_t clock_uuid[16] = {0x4c, 0x41, 0x52, 0x65, 0x63, 0x6f, 0x6d, 0x70, 1, 2, 3, 4, 5, 6, 7, 8};

static int64_t steady_seconds(void) { return (int64_t)(rt_ticks() / 19200000ull); }
// (determinism tests, LARECOMP_DET_CLOCK - runtime/hle/det.c: the date moves with the game's clock from a fixed start.
// The game seeds its random numbers from DateTime.Now: dk3ds.Globals.RandomMakeRandomSeed.)
static int64_t unix_now(void) {
    static int det = -1;
    if (det < 0) det = getenv("LARECOMP_DET_CLOCK") != NULL;
    if (det) {  // (2026-01-01, then a second each 60 frames drawn - not the boot's own length, which varies)
        extern uint64_t renderer_present_count(void);
        return 1767225600 + (int64_t)(renderer_present_count() / 60);
    }
    return (int64_t)time(NULL);
}

static void write_system_context(uint8_t *p) {  // SystemClockContext (0x20)
    int64_t steady = steady_seconds();
    *(int64_t *)p = unix_now() - steady;
    *(int64_t *)(p + 8) = steady;
    memcpy(p + 0x10, clock_uuid, 16);
}

static void time_shmem_map(KSharedMem *s) {
    uint8_t *m = (uint8_t *)(uintptr_t)s->guest_addr;
    LOG("[time] shared memory mapped at %llx\n", (unsigned long long)s->guest_addr);
    // 0x00: LockFreeAtomicType<SteadyClockContext{u64 internal_offset, uuid}>
    *(uint32_t *)m = 0;
    *(uint64_t *)(m + 0x08) = 0;
    memcpy(m + 0x10, clock_uuid, 16);
    // 0x38 local system clock, 0x80 network system clock
    *(uint32_t *)(m + 0x38) = 0;
    write_system_context(m + 0x40);
    *(uint32_t *)(m + 0x80) = 0;
    write_system_context(m + 0x88);
    // 0xC8 automatic correction enabled
    *(uint32_t *)(m + 0xC8) = 0;
    m[0xCC] = 0;
}

static void system_clock(Service *s, IpcReq *req, IpcResp *resp) {
    (void)s;
    switch (req->cmd) {
    case 0: OUT(int64_t, 0) = unix_now(); resp_size(resp, 8); break;  // GetCurrentTime
    case 2: write_system_context(resp->data); resp_size(resp, 0x20); break;  // GetSystemClockContext
    default: LOG("[time] ISystemClock cmd %u (ok)\n", req->cmd);
    }
}

static void steady_clock(Service *s, IpcReq *req, IpcResp *resp) {
    (void)s;
    switch (req->cmd) {
    case 0:  // GetCurrentTimePoint
        OUT(int64_t, 0) = steady_seconds();
        memcpy(resp->data + 8, clock_uuid, 16);
        resp_size(resp, 0x18);
        break;
    default: OUT(int64_t, 0) = 0; resp_size(resp, 8); LOG("[time] ISteadyClock cmd %u (ok)\n", req->cmd);
    }
}

static void to_calendar(int64_t t, IpcResp *resp, int utc) {
    time_t tt = (time_t)t;
    struct tm tm;
    if (utc) gmtime_r(&tt, &tm); else localtime_r(&tt, &tm);
    uint8_t *o = resp->data;
    *(uint16_t *)o = (uint16_t)(tm.tm_year + 1900);
    o[2] = (uint8_t)(tm.tm_mon + 1); o[3] = (uint8_t)tm.tm_mday;
    o[4] = (uint8_t)tm.tm_hour; o[5] = (uint8_t)tm.tm_min; o[6] = (uint8_t)tm.tm_sec;
    *(uint32_t *)(o + 8) = (uint32_t)tm.tm_wday;
    *(uint32_t *)(o + 12) = (uint32_t)tm.tm_yday;
#ifdef _WIN32  // no tm_zone / tm_gmtoff: offset = local broken-down time read back as UTC, minus now
    struct tm g;
    gmtime_r(&tt, &g);
    long gmtoff = (long)difftime(_mkgmtime(&tm), _mkgmtime(&g));
    memcpy(o + 16, utc ? "UTC" : "LCL", 4);
#else
    long gmtoff = tm.tm_gmtoff;
    memcpy(o + 16, utc ? "UTC" : tm.tm_zone, 4);
#endif
    *(uint32_t *)(o + 24) = (uint32_t)tm.tm_isdst;
    *(int32_t *)(o + 28) = utc ? 0 : (int32_t)gmtoff;
    resp_size(resp, 0x20);
}

static int64_t wall_as_utc(struct tm *tm) {  // a broken-down time read as UTC
#ifdef _WIN32
    return (int64_t)_mkgmtime(tm);
#else
    return (int64_t)timegm(tm);
#endif
}

// Seconds east of UTC at posix time t in the host zone. The Windows CRT has no local time before 1970, so earlier
// times (1970-01-01 and the day before it, in zones east of UTC) take the offset at the epoch.
static int64_t local_offset(int64_t t) {
    time_t tt = (time_t)(t < 0 ? 0 : t);
    struct tm tm;
    if (!localtime_r(&tt, &tm)) return 0;
    return wall_as_utc(&tm) - (int64_t)tt;
}

// CalendarTime in the host zone -> PosixTime array (C buffer) + s32 count: the inverse of to_calendar(t, resp, 0).
// As on the Switch, a wall-clock time skipped by a DST change has no answer and one repeated by it has two (earlier
// first). After it mounts the save, the game asks for 1 January of each year from 2037 down to 1971 and of this year,
// then reads each year week by week through ToCalendarTimeWithMyRule (about 3500 calls, ~1 ms).
static void to_posix(IpcReq *req, IpcResp *resp) {
    const uint8_t *in = req->data;
    struct tm tm = {0};
    tm.tm_year = *(uint16_t *)in - 1900; tm.tm_mon = in[2] - 1; tm.tm_mday = in[3];
    tm.tm_hour = in[4]; tm.tm_min = in[5]; tm.tm_sec = in[6];
    int64_t wall = wall_as_utc(&tm);
    // the zone's offsets a day either side; each that shows this wall-clock time is an answer
    int64_t before = local_offset(wall - 86400), after = local_offset(wall + 86400);
    int64_t found[2];
    int n = 0;
    if (local_offset(wall - before) == before) found[n++] = wall - before;
    if (after != before && local_offset(wall - after) == after) found[n++] = wall - after;
    if (n == 2 && found[1] < found[0]) { int64_t t = found[0]; found[0] = found[1]; found[1] = t; }
    IpcBuf *out = out_buf(req, 0);
    int room = out ? (int)(out->size / 8) : 0;
    if (n > room) n = room;
    for (int i = 0; i < n; i++) ((int64_t *)(uintptr_t)out->addr)[i] = found[i];
    OUT(int32_t, 0) = n;
    resp_size(resp, 4);
}

static void timezone_service(Service *s, IpcReq *req, IpcResp *resp) {
    (void)s;
    switch (req->cmd) {
    case 0: memcpy(resp->data, "UTC", 4); resp_size(resp, 0x24); break;  // GetDeviceLocationName
    case 100: to_calendar(IN(int64_t, 0), resp, 1); break;  // ToCalendarTime(rule buffer)
    case 101: to_calendar(IN(int64_t, 0), resp, 0); break;  // ToCalendarTimeWithMyRule
    // ToPosixTime's TimeZoneRule buffer isn't read (LoadTimeZoneRule fills none): the host zone answers both
    case 201: case 202: to_posix(req, resp); break;  // ToPosixTime(rule buffer), ToPosixTimeWithMyRule
    default: LOG("[time] ITimeZoneService cmd %u (ok)\n", req->cmd); resp_size(resp, 0x10);
    }
}

static uint32_t g_shmem_handle;
RT_ON_RESET(time_reset) { g_shmem_handle = 0; }

static void static_service(Service *s, IpcReq *req, IpcResp *resp) {
    (void)s;
    switch (req->cmd) {
    case 0: case 1: case 4: case 5:
        ipc_return_object(resp, service_new("ISystemClock", system_clock, NULL));
        break;
    case 2: ipc_return_object(resp, service_new("ISteadyClock", steady_clock, NULL)); break;
    case 3: ipc_return_object(resp, service_new("ITimeZoneService", timezone_service, NULL)); break;
    case 20: {  // GetSharedMemoryNativeHandle
        if (!g_shmem_handle) kernel_create_shared_memory(0x1000, time_shmem_map, &g_shmem_handle);
        resp->copy_handles[resp->ncopy++] = g_shmem_handle;
        break;
    }
    case 100: case 101: OUT(uint8_t, 0) = 0; resp_size(resp, 1); break;
    default: LOG("[time] IStaticService cmd %u (ok)\n", req->cmd); resp_size(resp, 0x10);
    }
}

SERVICE("time:u", time_u) { static_service(s, req, resp); }
SERVICE("time:a", time_a) { static_service(s, req, resp); }
SERVICE("time:s", time_s) { static_service(s, req, resp); }

// nn::time::StandardUserSystemClock::GetCurrentTime(PosixTime*): answered directly from the host clock. The SDK's
// shared-memory path aborts (svcBreak via nn::diag::Abort, result 0xcc74) if the local clock's source id ever
// differs from the steady clock's; that happened once in the room sweep on an autosave (entering Eagle's Tower) and
// could not be reproduced, so the date stamp no longer depends on it.
HLE_FUNC("_ZN2nn4time23StandardUserSystemClock14GetCurrentTimeEPNS0_9PosixTimeE", time_std_user_now) {
    static int n;
    if (n++ < 3) LOG("[time] StandardUserSystemClock::GetCurrentTime (host clock)\n");
    if (c->x[0]) *(int64_t *)(uintptr_t)c->x[0] = unix_now();
    c->x[0] = 0;  // ResultSuccess
}
