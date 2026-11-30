/* ISS_CAMERA_SCAN=1 (diagnostics, CUSA00223 1.07, 2026-11-29): find the camera's transform in
 * memory, for a benchmark camera on rails. Runs with a scripted route (scripts/benchmark, the
 * route starts with 2 s still, then the camera turns in place): at 0.5 s of the route every 4x4
 * transform in the game's writable memory is listed (three orthonormal rows with w = 0, then a
 * position with w = 1, 16-byte aligned); at 1.5 s (still), 4 s and 7 s (turning) they are read
 * again. Transforms still while the camera is still, that turn while it turns, keeping a
 * vertical axis, are printed as "CAMERA_SCAN candidate". Memory is read with ReadProcessMemory.
 * runtime_route_ms (runtime_pad.c) is the route's game time, ~0u while no route plays. */
#ifndef ISS_CAMERA_SCAN_H
#define ISS_CAMERA_SCAN_H
#ifdef _WIN32
#include <math.h>
#include <tlhelp32.h>
extern volatile uint32_t runtime_route_ms;
static unsigned char *cs_image;
static uint64_t cs_image_size;
typedef struct { float m[16]; } CsMat;

static int cs_read(uint64_t address, void *out, size_t size) {
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), (LPCVOID)(uintptr_t)address, out, size, &got) && got == size;
}
static int cs_finite(float x) { return x == x && x < 1e30f && x > -1e30f; }
static float cs_dot3(const float *a, const float *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
/* Column layout (position in m[3], m[7], m[11], last row 0 0 0 1) -> the row layout. */
static void cs_transpose(const float *in, float *out) {
    for (int r = 0; r < 4; ++r) for (int c = 0; c < 4; ++c) out[4 * c + r] = in[4 * r + c];
}
static int cs_is_rows(const float *m);
static int cs_is_transform(const float *m) {
    if (cs_is_rows(m)) return 1;
    float t[16];
    cs_transpose(m, t);
    return cs_is_rows(t) ? 2 : 0;
}
static int cs_is_rows(const float *m) {
    for (int i = 0; i < 16; ++i) if (!cs_finite(m[i])) return 0;
    if (fabsf(m[3]) > 1e-4f || fabsf(m[7]) > 1e-4f || fabsf(m[11]) > 1e-4f || fabsf(m[15] - 1.0f) > 1e-4f) return 0;
    for (int r = 0; r < 3; ++r) if (fabsf(cs_dot3(m + 4 * r, m + 4 * r) - 1.0f) > 0.02f) return 0;
    if (fabsf(cs_dot3(m, m + 4)) > 0.02f || fabsf(cs_dot3(m, m + 8)) > 0.02f || fabsf(cs_dot3(m + 4, m + 8)) > 0.02f) return 0;
    /* a real orientation, not the identity (static objects keep many identities) */
    if (fabsf(m[0] - 1.0f) < 1e-5f && fabsf(m[5] - 1.0f) < 1e-5f && fabsf(m[10] - 1.0f) < 1e-5f) return 0;
    for (int i = 12; i < 15; ++i) if (fabsf(m[i]) > 200000.0f) return 0;
    return 1;
}
static float cs_rot_diff(const CsMat *a, const CsMat *b) {
    float d = 0;
    for (int i = 0; i < 12; ++i) d += (a->m[i] - b->m[i]) * (a->m[i] - b->m[i]);
    return sqrtf(d);
}
static float cs_pos_diff(const CsMat *a, const CsMat *b) {
    float d = 0;
    for (int i = 12; i < 15; ++i) d += (a->m[i] - b->m[i]) * (a->m[i] - b->m[i]);
    return sqrtf(d);
}
/* The row that is the vertical axis in both (|y| > 0.85 and unchanged), or -1. */
static int cs_vertical_row(const CsMat *a, const CsMat *b) {
    for (int r = 0; r < 3; ++r)
        if (fabsf(a->m[4 * r + 1]) > 0.85f && fabsf(a->m[4 * r + 1] - b->m[4 * r + 1]) < 0.02f) return r;
    return -1;
}
static void cs_wait(uint32_t ms) {
    for (;;) {
        const uint32_t now = runtime_route_ms;
        if (now != ~0u && now >= ms) return;
        Sleep(20);
    }
}
static uint64_t *cs_addr;
static size_t cs_count, cs_cap;
static void cs_scan_range(uint64_t start, uint64_t end) {
    static unsigned char buf[1 << 20];
    for (uint64_t a = start; a < end; a += sizeof(buf)) {
        const size_t len = (size_t)((end - a) < sizeof(buf) ? (end - a) : sizeof(buf));
        if (!cs_read(a, buf, len)) continue;
        for (size_t o = 0; o + 64 <= len; o += 16) {
            const float *m = (const float *)(buf + o);
            if (!cs_is_transform(m)) continue;
            if (cs_count == cs_cap) {
                const size_t cap = cs_cap ? cs_cap * 2 : 65536;
                uint64_t *grown = realloc(cs_addr, cap * sizeof(*cs_addr));
                if (!grown) return;
                cs_addr = grown; cs_cap = cap;
            }
            cs_addr[cs_count++] = a + o;
        }
    }
}
static void cs_scan_all(void) {
    MEMORY_BASIC_INFORMATION mbi;
    uint64_t scanned = 0;
    for (uint64_t a = 0x10000; a < (1ull << 47); a = (uint64_t)(uintptr_t)mbi.BaseAddress + mbi.RegionSize) {
        if (!VirtualQuery((LPCVOID)(uintptr_t)a, &mbi, sizeof(mbi))) break;
        const uint64_t base = (uint64_t)(uintptr_t)mbi.BaseAddress, size = mbi.RegionSize;
        const int rw = mbi.Protect == PAGE_READWRITE || mbi.Protect == PAGE_WRITECOPY;
        const int guest = (base >= (64ull << 30) && base < (1ull << 40)) ||
                          (base >= (uint64_t)(uintptr_t)cs_image && base < (uint64_t)(uintptr_t)cs_image + cs_image_size);
        if (mbi.State == MEM_COMMIT && rw && !(mbi.Protect & PAGE_GUARD) && guest) {
            cs_scan_range(base, base + size);
            scanned += size;
        }
    }
    printf("CAMERA_SCAN: %zu transforms in %llu MB of guest memory\n", cs_count, (unsigned long long)(scanned >> 20));
    fflush(stdout);
}
static void cs_print(const char *what, uint64_t a, const CsMat *b, const CsMat *c, const CsMat *d) {
    const uint64_t img = (uint64_t)(uintptr_t)cs_image;
    char where[48] = "";
    if (a >= img && a < img + cs_image_size) snprintf(where, sizeof(where), " (image+%#llx)", (unsigned long long)(a - img));
    printf("CAMERA_SCAN %s %#llx%s: moved %.2f then %.2f; pos %.2f %.2f %.2f -> %.2f %.2f %.2f -> %.2f %.2f %.2f; rows",
           what, (unsigned long long)a, where, cs_pos_diff(b, c), cs_pos_diff(c, d), b->m[12], b->m[13], b->m[14], c->m[12], c->m[13], c->m[14],
           d->m[12], d->m[13], d->m[14]);
    for (int r = 0; r < 3; ++r) printf(" [%.3f %.3f %.3f]", d->m[4 * r], d->m[4 * r + 1], d->m[4 * r + 2]);
    printf("\n");
}
/* --- orbit test: a camera turning around the player looks at the same point from the same
 * distance. Row `axis` is the view direction; the rays of the first and last snapshot meet at the
 * centre, the middle one passes through it, and the three positions are equally far from it. */
static float cs_v3len(const float *v) { return sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); }
static int cs_orbit(const CsMat *m1, const CsMat *m2, const CsMat *m3, int axis, float centre[3], float *radius, float *miss) {
    const float *p1 = m1->m + 12, *p2 = m2->m + 12, *p3 = m3->m + 12;
    const float *d1 = m1->m + 4 * axis, *d2 = m2->m + 4 * axis, *d3 = m3->m + 4 * axis;
    const float w[3] = {p1[0] - p3[0], p1[1] - p3[1], p1[2] - p3[2]};
    const float a = cs_dot3(d1, d1), b = cs_dot3(d1, d3), c = cs_dot3(d3, d3), d = cs_dot3(d1, w), e = cs_dot3(d3, w);
    const float den = a * c - b * b;
    if (fabsf(den) < 1e-6f) return 0;
    const float t = (b * e - c * d) / den, u = (a * e - b * d) / den;
    float q1[3], q3[3], gapv[3], r[3];
    for (int i = 0; i < 3; ++i) { q1[i] = p1[i] + t * d1[i]; q3[i] = p3[i] + u * d3[i]; centre[i] = (q1[i] + q3[i]) / 2; gapv[i] = q1[i] - q3[i]; }
    float dist[3], v[3];
    for (int i = 0; i < 3; ++i) v[i] = centre[i] - p1[i];
    dist[0] = cs_v3len(v);
    for (int i = 0; i < 3; ++i) v[i] = centre[i] - p2[i];
    dist[1] = cs_v3len(v);
    const float along = cs_dot3(v, d2);
    for (int i = 0; i < 3; ++i) r[i] = v[i] - along * d2[i];
    for (int i = 0; i < 3; ++i) v[i] = centre[i] - p3[i];
    dist[2] = cs_v3len(v);
    const float dmax = fmaxf(dist[0], fmaxf(dist[1], dist[2])), dmin = fminf(dist[0], fminf(dist[1], dist[2]));
    const float moved = sqrtf((p1[0] - p3[0]) * (p1[0] - p3[0]) + (p1[1] - p3[1]) * (p1[1] - p3[1]) + (p1[2] - p3[2]) * (p1[2] - p3[2]));
    *radius = dmax;
    *miss = cs_v3len(r);
    return t > 0 && u > 0 && moved > 50.0f && dmax > 100.0f && dmax < 3000.0f && cs_v3len(gapv) < 0.05f * dmax &&
           *miss < 0.05f * dmax && dmax - dmin < 0.05f * dmax;
}
/* --- hardware write watchpoints (DR0..DR3) on every thread for a while: the code writing the
 * camera. The handler runs first (AddVectoredExceptionHandler(1, ...)), counts the RIP after
 * the write and continues; the debug registers are cleared afterwards. */
#define CS_WATCH 4
static volatile uint64_t cs_watch_addr[CS_WATCH];
static struct { uint64_t rip; unsigned hits; int slot; } cs_rips[64];
static volatile LONG cs_rip_lock;
/* readers mode: R/W watchpoints (reads too); each hit is counted by (rip, caller), the caller being
 * the first and second return addresses into the game found on the stack */
static int cs_watch_reads;
#define CS_READERS 1024
static struct { uint64_t rip, c1, c2; unsigned hits; } cs_readers[CS_READERS];
static volatile LONG cs_readers_full;
static LONG CALLBACK cs_veh(PEXCEPTION_POINTERS info) {
    if (info->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP) return EXCEPTION_CONTINUE_SEARCH;
    const DWORD64 dr6 = info->ContextRecord->Dr6;
    if (!(dr6 & 0xf)) return EXCEPTION_CONTINUE_SEARCH;
    int slot = 0;
    while (slot < CS_WATCH && !(dr6 & (1u << slot))) ++slot;
    uint64_t rip = info->ContextRecord->Rip;
    const uint64_t img = (uint64_t)(uintptr_t)cs_image;
    if (cs_watch_reads) {
        uint64_t sp[96], c[2] = {0, 0};
        int found = 0;
        if (cs_read(info->ContextRecord->Rsp, sp, sizeof(sp)))
            for (int k = 0; k < 96 && found < 2; ++k)
                if (sp[k] >= img && sp[k] < img + cs_image_size) c[found++] = sp[k] - img;
        rip -= img;
        while (InterlockedExchange(&cs_rip_lock, 1)) {}
        int i = 0;
        for (; i < CS_READERS && cs_readers[i].hits; ++i)
            if (cs_readers[i].rip == rip && cs_readers[i].c1 == c[0] && cs_readers[i].c2 == c[1]) break;
        if (i < CS_READERS) {
            cs_readers[i].rip = rip; cs_readers[i].c1 = c[0]; cs_readers[i].c2 = c[1]; ++cs_readers[i].hits;
        } else cs_readers_full = 1;
        InterlockedExchange(&cs_rip_lock, 0);
        info->ContextRecord->Dr6 = 0;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (rip < img || rip >= img + cs_image_size) {
        /* a host routine (memcpy) wrote it: the first return address into the game on the stack */
        uint64_t sp[64];
        if (cs_read(info->ContextRecord->Rsp, sp, sizeof(sp)))
            for (int k = 0; k < 64; ++k)
                if (sp[k] >= img && sp[k] < img + cs_image_size) { rip = sp[k]; break; }
    }
    while (InterlockedExchange(&cs_rip_lock, 1)) {}
    for (int i = 0; i < 64; ++i) {
        if (cs_rips[i].hits && (cs_rips[i].rip != rip || cs_rips[i].slot != slot)) continue;
        cs_rips[i].rip = rip; cs_rips[i].slot = slot; ++cs_rips[i].hits;
        break;
    }
    InterlockedExchange(&cs_rip_lock, 0);
    info->ContextRecord->Dr6 = 0;
    return EXCEPTION_CONTINUE_EXECUTION;
}
static void cs_set_watch(int on) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    THREADENTRY32 te = {.dwSize = sizeof(te)};
    const DWORD me = GetCurrentThreadId(), pid = GetCurrentProcessId();
    unsigned threads = 0;
    for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
        if (te.th32OwnerProcessID != pid || te.th32ThreadID == me) continue;
        HANDLE t = OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT | THREAD_SUSPEND_RESUME, FALSE, te.th32ThreadID);
        if (!t) continue;
        if (SuspendThread(t) != (DWORD)-1) {
            CONTEXT ctx = {.ContextFlags = CONTEXT_DEBUG_REGISTERS};
            if (GetThreadContext(t, &ctx)) {
                DWORD64 dr7 = 0;
                for (int i = 0; i < CS_WATCH; ++i) {
                    (&ctx.Dr0)[i] = on ? cs_watch_addr[i] : 0;
                    /* local enable, R/W = 01 (write), LEN = 11 (4 bytes) */
                    if (on && cs_watch_addr[i])
                        dr7 |= (1ull << (2 * i)) | ((cs_watch_reads ? 3ull : 1ull) << (16 + 4 * i)) | (3ull << (18 + 4 * i));
                }
                ctx.Dr7 = dr7;
                ctx.Dr6 = 0;
                if (SetThreadContext(t, &ctx)) ++threads;
            }
            ResumeThread(t);
        }
        CloseHandle(t);
    }
    CloseHandle(snap);
    printf("CAMERA_SCAN: watchpoints %s on %u threads\n", on ? "set" : "cleared", threads);
    fflush(stdout);
}
static void cs_watch_run(void);
static void cs_orbit_and_watch(CsMat **snap) {
    unsigned n = 0;
    for (size_t i = 0; i < cs_count; ++i) {
        CsMat r[3];
        const int layout = cs_is_transform(snap[1][i].m);
        if (layout != 1) continue; /* the camera found by the analysis is in the row layout */
        for (int s = 0; s < 3; ++s) r[s] = snap[s + 1][i];
        if (!cs_is_rows(r[0].m) || !cs_is_rows(r[1].m) || !cs_is_rows(r[2].m)) continue;
        for (int axis = 0; axis < 3; ++axis) {
            float centre[3], radius, miss;
            if (!cs_orbit(&r[0], &r[1], &r[2], axis, centre, &radius, &miss)) continue;
            printf("CAMERA_SCAN orbit %#llx axis %d: radius %.1f centre %.1f %.1f %.1f, pos %.1f %.1f %.1f\n",
                   (unsigned long long)cs_addr[i], axis, radius, centre[0], centre[1], centre[2],
                   r[2].m[12], r[2].m[13], r[2].m[14]);
            if (n < CS_WATCH) cs_watch_addr[n] = cs_addr[i] + 48; /* the position's x */
            ++n;
        }
    }
    printf("CAMERA_SCAN: %u orbiting transforms\n", n);
    if (n) cs_watch_run();
}
/* Player mode (ISS_CAMERA_SCAN=player, a route standing 2 s then running straight ahead): the
 * transforms still at first that then travel in a straight line, upright (Z up). */
static void cs_player_and_watch(CsMat **snap) {
    unsigned n = 0;
    for (size_t i = 0; i < cs_count; ++i) {
        if (cs_is_transform(snap[1][i].m) != 1) continue;
        const CsMat *a = &snap[0][i], *b = &snap[1][i], *c = &snap[2][i], *d = &snap[3][i];
        if (!cs_is_rows(b->m) || !cs_is_rows(c->m) || !cs_is_rows(d->m)) continue;
        if (cs_pos_diff(a, b) > 1.0f || cs_rot_diff(a, b) > 0.05f) continue;
        const float m1 = cs_pos_diff(b, c), m2 = cs_pos_diff(c, d);
        if (m1 < 100.0f || m2 < 100.0f) continue;
        float u[3], v[3];
        for (int k = 0; k < 3; ++k) { u[k] = (c->m[12 + k] - b->m[12 + k]) / m1; v[k] = (d->m[12 + k] - c->m[12 + k]) / m2; }
        if (cs_dot3(u, v) < 0.9f) continue;
        if (fabsf(d->m[10]) < 0.97f) continue; /* upright: the third row is Z */
        printf("CAMERA_SCAN player %#llx: moved %.1f then %.1f, pos %.1f %.1f %.1f -> %.1f %.1f %.1f; forward %.3f %.3f %.3f\n",
               (unsigned long long)cs_addr[i], m1, m2, b->m[12], b->m[13], b->m[14], d->m[12], d->m[13], d->m[14],
               d->m[0], d->m[1], d->m[2]);
        if (n < CS_WATCH) cs_watch_addr[n] = cs_addr[i] + 48;
        ++n;
    }
    printf("CAMERA_SCAN: %u travelling upright transforms\n", n);
    if (n) cs_watch_run();
}
/* Position mode (ISS_CAMERA_SCAN=position, the same standing-then-running route): any 3 floats
 * (16-byte aligned) within 10 m of the camera (the renderer's view, image+0x7f36890, position at
 * +0x30) that stay put while it stays put and then travel as far as it does. */
static uint64_t *cs_pos_addr;
static size_t cs_pos_count;
static void cs_cam_pos(float out[3]) {
    float m[16];
    if (!cs_read((uint64_t)(uintptr_t)cs_image + 0x7f36890, m, sizeof(m))) { out[0] = out[1] = out[2] = 0; return; }
    out[0] = m[12]; out[1] = m[13]; out[2] = m[14];
}
static void cs_position_scan(void) {
    float cam[3];
    cs_cam_pos(cam);
    printf("CAMERA_SCAN position: camera at %.1f %.1f %.1f\n", cam[0], cam[1], cam[2]);
    MEMORY_BASIC_INFORMATION mbi;
    static unsigned char buf[1 << 20];
    size_t cap = 0;
    for (uint64_t a = 0x10000; a < (1ull << 47); a = (uint64_t)(uintptr_t)mbi.BaseAddress + mbi.RegionSize) {
        if (!VirtualQuery((LPCVOID)(uintptr_t)a, &mbi, sizeof(mbi))) break;
        const uint64_t base = (uint64_t)(uintptr_t)mbi.BaseAddress, size = mbi.RegionSize;
        const int rw = mbi.Protect == PAGE_READWRITE || mbi.Protect == PAGE_WRITECOPY;
        const int guest = (base >= (64ull << 30) && base < (1ull << 40)) ||
                          (base >= (uint64_t)(uintptr_t)cs_image && base < (uint64_t)(uintptr_t)cs_image + cs_image_size);
        if (mbi.State != MEM_COMMIT || !rw || (mbi.Protect & PAGE_GUARD) || !guest) continue;
        for (uint64_t r = base; r < base + size; r += sizeof(buf)) {
            const size_t len = (size_t)((base + size - r) < sizeof(buf) ? (base + size - r) : sizeof(buf));
            if (!cs_read(r, buf, len)) continue;
            for (size_t o = 0; o + 12 <= len; o += 16) {
                const float *v = (const float *)(buf + o);
                if (!cs_finite(v[0]) || !cs_finite(v[1]) || !cs_finite(v[2])) continue;
                if (fabsf(v[0] - cam[0]) > 1000.0f || fabsf(v[1] - cam[1]) > 1000.0f || fabsf(v[2] - cam[2]) > 1000.0f) continue;
                if (cs_pos_count == cap) {
                    cap = cap ? cap * 2 : 65536;
                    uint64_t *grown = realloc(cs_pos_addr, cap * sizeof(*grown));
                    if (!grown) return;
                    cs_pos_addr = grown;
                }
                cs_pos_addr[cs_pos_count++] = r + o;
            }
        }
    }
    printf("CAMERA_SCAN position: %zu vectors near the camera\n", cs_pos_count);
    fflush(stdout);
}
static void cs_position_and_watch(void) {
    float (*v)[4][3] = calloc(cs_pos_count ? cs_pos_count : 1, sizeof(*v));
    float cam[4][3];
    const uint32_t when[4] = {0, 1500, 5000, 8000};
    for (int s = 0; s < 4; ++s) {
        if (when[s]) cs_wait(when[s]);
        cs_cam_pos(cam[s]);
        for (size_t i = 0; i < cs_pos_count; ++i) cs_read(cs_pos_addr[i], v[i][s], 12);
        printf("CAMERA_SCAN position: snapshot %d at route %u ms, camera %.1f %.1f %.1f\n", s, runtime_route_ms,
               cam[s][0], cam[s][1], cam[s][2]);
    }
    float dc[3];
    for (int k = 0; k < 3; ++k) dc[k] = cam[3][k] - cam[1][k];
    const float travel = cs_v3len(dc);
    printf("CAMERA_SCAN position: the camera travelled %.1f\n", travel);
    unsigned n = 0, shown = 0;
    for (size_t i = 0; i < cs_pos_count && travel > 500.0f; ++i) {
        float still[3], d[3], mid[3];
        for (int k = 0; k < 3; ++k) {
            still[k] = v[i][1][k] - v[i][0][k];
            d[k] = v[i][3][k] - v[i][1][k] - dc[k];
            mid[k] = v[i][2][k] - v[i][1][k];
        }
        if (!(cs_v3len(still) <= 1.0f && cs_v3len(d) <= 0.2f * travel && cs_v3len(mid) >= 0.2f * travel)) continue;
        if (shown++ < 60)
            printf("CAMERA_SCAN position %#llx: %.1f %.1f %.1f -> %.1f %.1f %.1f (off the camera's travel by %.1f)\n",
                   (unsigned long long)cs_pos_addr[i], v[i][1][0], v[i][1][1], v[i][1][2], v[i][3][0], v[i][3][1],
                   v[i][3][2], cs_v3len(d));
        /* watch the ones below the camera (the body, not the camera's own copies) */
        /* watch the body (well below the camera, close to its travel), in the heap first: the
         * image's copies are the camera's and the renderer's */
        const int heap = cs_pos_addr[i] >= (64ull << 30);
        if (n < CS_WATCH && heap && v[i][1][2] < cam[1][2] - 150.0f && cs_v3len(d) < 100.0f)
            cs_watch_addr[n++] = cs_pos_addr[i];
    }
    printf("CAMERA_SCAN position: %u following the camera\n", shown);
    fflush(stdout);
    if (cs_watch_addr[0]) cs_watch_run();
}
/* Focus mode (ISS_CAMERA_SCAN=focus, a static rails camera and a warp of Delsin hundreds of metres
 * away at ISS_CAMERA_SCAN_WARP_MS): the copies of Delsin's position that follow him, outside his
 * own character object: candidates for the point the game streams textures and props around
 * (2026-11-30: a camera flight far from Delsin showed low-resolution textures and missing props). */
static void cs_hero_pos(float out[3]) {
    uint64_t h = 0;
    out[0] = out[1] = out[2] = 0;
    if (!cs_read((uint64_t)(uintptr_t)cs_image + 0x1d0cfd8, &h, 8) || h < 0x10000) return;
    cs_read(h + 0x120, out, 12);
}
/* the frames a copy of his position may be kept in: centimetres or metres, Z up or Y up
 * (x, z, -y) / (x, z, y), or Y/X swapped; ISS_CAMERA_SCAN_RADIUS (cm, default 400) per axis */
#define CS_FRAMES 8
static void cs_frame(int f, const float p[3], float o[3]) {
    const float k = f & 1 ? 0.01f : 1.0f;
    switch (f >> 1) {
    case 0: o[0] = p[0]; o[1] = p[1]; o[2] = p[2]; break;
    case 1: o[0] = p[0]; o[1] = p[2]; o[2] = -p[1]; break;
    case 2: o[0] = p[0]; o[1] = p[2]; o[2] = p[1]; break;
    default: o[0] = p[1]; o[1] = p[0]; o[2] = p[2]; break;
    }
    o[0] *= k; o[1] *= k; o[2] *= k;
}
static unsigned char *cs_pos_frame;
static float cs_radius(void) {
    const char *r = getenv("ISS_CAMERA_SCAN_RADIUS");
    return r && *r ? (float)atof(r) : 400.0f;
}
static void cs_focus_scan(void) {
    float hp[3], fp[CS_FRAMES][3];
    cs_hero_pos(hp);
    for (int f = 0; f < CS_FRAMES; ++f) cs_frame(f, hp, fp[f]);
    const float radius = cs_radius();
    uint64_t hero = 0;
    cs_read((uint64_t)(uintptr_t)cs_image + 0x1d0cfd8, &hero, 8);
    printf("CAMERA_SCAN focus: Delsin at %.1f %.1f %.1f (object %#llx), radius %.0f cm, %d frames\n", hp[0], hp[1], hp[2],
           (unsigned long long)hero, radius, CS_FRAMES);
    MEMORY_BASIC_INFORMATION mbi;
    static unsigned char buf[1 << 20];
    size_t cap = 0;
    for (uint64_t a = 0x10000; a < (1ull << 47); a = (uint64_t)(uintptr_t)mbi.BaseAddress + mbi.RegionSize) {
        if (!VirtualQuery((LPCVOID)(uintptr_t)a, &mbi, sizeof(mbi))) break;
        const uint64_t base = (uint64_t)(uintptr_t)mbi.BaseAddress, size = mbi.RegionSize;
        const int rw = mbi.Protect == PAGE_READWRITE || mbi.Protect == PAGE_WRITECOPY;
        const int guest = (base >= (64ull << 30) && base < (1ull << 40)) ||
                          (base >= (uint64_t)(uintptr_t)cs_image && base < (uint64_t)(uintptr_t)cs_image + cs_image_size);
        if (mbi.State != MEM_COMMIT || !rw || (mbi.Protect & PAGE_GUARD) || !guest) continue;
        for (uint64_t r = base; r < base + size; r += sizeof(buf)) {
            const size_t len = (size_t)((base + size - r) < sizeof(buf) ? (base + size - r) : sizeof(buf));
            if (!cs_read(r, buf, len)) continue;
            for (size_t o = 0; o + 12 <= len; o += 4) {
                const float *v = (const float *)(buf + o);
                int hit = -1;
                for (int f = 0; f < CS_FRAMES && hit < 0; ++f) {
                    const float t = f & 1 ? radius * 0.01f : radius;
                    if (fabsf(v[0] - fp[f][0]) <= t && fabsf(v[1] - fp[f][1]) <= t && fabsf(v[2] - fp[f][2]) <= t) hit = f;
                }
                if (hit < 0 || !cs_finite(v[0]) || !cs_finite(v[1]) || !cs_finite(v[2])) continue;
                const uint64_t at = r + o;
                if (at >= hero && at < hero + 0x2000) continue;   /* his own object */
                if (cs_pos_count == cap) {
                    cap = cap ? cap * 2 : 65536;
                    uint64_t *grown = realloc(cs_pos_addr, cap * sizeof(*grown));
                    unsigned char *gf = realloc(cs_pos_frame, cap);
                    if (!grown || !gf) return;
                    cs_pos_addr = grown; cs_pos_frame = gf;
                }
                cs_pos_frame[cs_pos_count] = (unsigned char)hit;
                cs_pos_addr[cs_pos_count++] = at;
            }
        }
    }
    printf("CAMERA_SCAN focus: %zu vectors near Delsin\n", cs_pos_count);
    fflush(stdout);
}
static void cs_focus_and_watch(void) {
    const char *w = getenv("ISS_CAMERA_SCAN_WARP_MS");
    const uint32_t after = (w && *w ? (uint32_t)atoi(w) : 60000u);
    float (*v)[3][3] = calloc(cs_pos_count ? cs_pos_count : 1, sizeof(*v));
    float hp[3][3];
    const uint32_t when[3] = {0, 10000, after};
    for (int s = 0; s < 3; ++s) {
        if (when[s]) cs_wait(when[s]);
        cs_hero_pos(hp[s]);
        for (size_t i = 0; i < cs_pos_count; ++i) cs_read(cs_pos_addr[i], v[i][s], 12);
        printf("CAMERA_SCAN focus: snapshot %d at route %u ms, Delsin %.1f %.1f %.1f\n", s, runtime_route_ms, hp[s][0],
               hp[s][1], hp[s][2]);
    }
    float dh[3];
    for (int k = 0; k < 3; ++k) dh[k] = hp[2][k] - hp[1][k];
    const float travel = cs_v3len(dh), radius = cs_radius();
    printf("CAMERA_SCAN focus: Delsin travelled %.1f m\n", travel / 100.0f);
    unsigned shown = 0, n = 0, clustered = 0;
    uint64_t last = 0;
    const uint64_t img = (uint64_t)(uintptr_t)cs_image;
    static const char *frame_name[CS_FRAMES] = {"cm", "m", "cm x,z,-y", "m x,z,-y", "cm x,z,y", "m x,z,y", "cm y,x,z", "m y,x,z"};
    /* image (globals) first, then the heap; neighbours of a printed heap hit (bones, arrays) are counted only */
    for (int pass = 0; pass < 2; ++pass)
        for (size_t i = 0; i < cs_pos_count && travel > 10000.0f; ++i) {
            const uint64_t at = cs_pos_addr[i];
            const int in_image = at >= img && at < img + cs_image_size, f = cs_pos_frame[i];
            if (in_image != (pass == 0)) continue;
            float p1[3], p2[3], still[3], off[3], moved[3];
            cs_frame(f, hp[1], p1); cs_frame(f, hp[2], p2);
            const float unit = f & 1 ? 0.01f : 1.0f;
            for (int k = 0; k < 3; ++k) {
                still[k] = (v[i][1][k] - v[i][0][k]) / unit; off[k] = (v[i][2][k] - p2[k]) / unit;
                moved[k] = (v[i][2][k] - v[i][1][k]) / unit;
            }
            if (!cs_finite(v[i][2][0]) || !cs_finite(v[i][2][1]) || !cs_finite(v[i][2][2])) continue;
            if (!(cs_v3len(still) <= 50.0f && cs_v3len(off) <= 1.5f * radius && cs_v3len(moved) >= 0.5f * travel)) continue;
            ++shown;
            if (!in_image && last && at - last < 0x400) { ++clustered; last = at; continue; }
            last = in_image ? 0 : at;
            if (shown - clustered <= 120) {
                char where[40] = "";
                if (in_image) snprintf(where, sizeof(where), " (image+%#llx)", (unsigned long long)(at - img));
                printf("CAMERA_SCAN focus %#llx%s [%s]: %.2f %.2f %.2f -> %.2f %.2f %.2f (off Delsin by %.1f cm)\n",
                       (unsigned long long)at, where, frame_name[f], v[i][1][0], v[i][1][1], v[i][1][2], v[i][2][0],
                       v[i][2][1], v[i][2][2], cs_v3len(off));
            }
            /* ISS_CAMERA_SCAN_PICK=far: watch heap copies kept 3..10 m off him and metre copies */
            const int pick_far = getenv("ISS_CAMERA_SCAN_PICK") && !strcmp(getenv("ISS_CAMERA_SCAN_PICK"), "far");
            const int pick = pick_far ? !in_image && ((cs_v3len(off) >= 300.0f && cs_v3len(off) <= 1000.0f) || (f & 1))
                                 : in_image || cs_v3len(off) <= 20.0f;
            int dup = 0;
            for (unsigned k = 0; k < n; ++k) {
                float w[3];
                cs_read(cs_watch_addr[k], w, 12);
                dup |= fabsf(w[0] - v[i][2][0]) < 0.01f && fabsf(w[1] - v[i][2][1]) < 0.01f;
            }
            if (n < CS_WATCH && pick && !dup) cs_watch_addr[n++] = at;
        }
    printf("CAMERA_SCAN focus: %u vectors followed Delsin (%u next to a printed one)\n", shown, clustered);
    fflush(stdout);
    if (cs_watch_addr[0] && getenv("ISS_CAMERA_SCAN_NOWATCH") == NULL) cs_watch_run();
}
static void cs_watch_run(void) {
    PVOID handler = AddVectoredExceptionHandler(1, cs_veh);
    for (int i = 0; i < CS_WATCH; ++i)
        if (cs_watch_addr[i]) printf("CAMERA_SCAN: watching slot %d at %#llx\n", i, (unsigned long long)cs_watch_addr[i]);
    fflush(stdout);
    cs_set_watch(1);
    Sleep(1000);
    cs_set_watch(1); /* again: threads started since */
    Sleep(1500);
    cs_set_watch(0);
    Sleep(100);
    RemoveVectoredExceptionHandler(handler);
    const uint64_t img = (uint64_t)(uintptr_t)cs_image;
    for (int i = 0; i < 64 && cs_rips[i].hits; ++i) {
        const uint64_t rip = cs_rips[i].rip;
        printf("CAMERA_SCAN writer: slot %d (%#llx) rip %#llx%s%llx, %u writes\n", cs_rips[i].slot,
               (unsigned long long)cs_watch_addr[cs_rips[i].slot], (unsigned long long)rip,
               rip >= img && rip < img + cs_image_size ? " = image+" : " host ",
               (unsigned long long)(rip >= img && rip < img + cs_image_size ? rip - img : 0), cs_rips[i].hits);
    }
    fflush(stdout);
}
static DWORD WINAPI cs_thread(LPVOID unused) {
    (void)unused;
    cs_wait(500);
    if (!strcmp(getenv("ISS_CAMERA_SCAN"), "watch")) {
        /* ISS_CAMERA_SCAN_ADDRS=off,off,... (image offsets, up to 4), watched for writes from
         * ISS_CAMERA_SCAN_WATCH_MS of the route (e.g. while Delsin moves) */
        const char *list = getenv("ISS_CAMERA_SCAN_ADDRS"), *at = getenv("ISS_CAMERA_SCAN_WATCH_MS");
        int n = 0;
        for (const char *p = list; p && *p && n < CS_WATCH;) {
            char *end;
            const unsigned long long off = strtoull(p, &end, 0);
            if (end == p) break;
            cs_watch_addr[n++] = (uint64_t)(uintptr_t)cs_image + off;
            p = *end == ',' ? end + 1 : end;
        }
        cs_wait(at && *at ? (uint32_t)atoi(at) : 20000u);
        if (n) cs_watch_run();
        return 0;
    }
    if (!strcmp(getenv("ISS_CAMERA_SCAN"), "readers")) {
        /* every code reading Delsin's position (hero+0x120, x) for ISS_CAMERA_SCAN_SECONDS (2)
         * from route ISS_CAMERA_SCAN_WATCH_MS (20000): who consumes where he is */
        const char *at = getenv("ISS_CAMERA_SCAN_WATCH_MS"), *sec = getenv("ISS_CAMERA_SCAN_SECONDS");
        cs_wait(at && *at ? (uint32_t)atoi(at) : 20000u);
        uint64_t hero = 0;
        cs_read((uint64_t)(uintptr_t)cs_image + 0x1d0cfd8, &hero, 8);
        if (hero < 0x10000) return 0;
        cs_watch_reads = 1;
        cs_watch_addr[0] = hero + 0x120;
        PVOID handler = AddVectoredExceptionHandler(1, cs_veh);
        const uint32_t r0 = runtime_route_ms;
        cs_set_watch(1);
        Sleep(300);
        cs_set_watch(1);
        Sleep(sec && *sec ? (DWORD)(atof(sec) * 1000.0) : 2000u);
        cs_set_watch(0);
        const uint32_t r1 = runtime_route_ms;
        Sleep(100);
        RemoveVectoredExceptionHandler(handler);
        printf("CAMERA_SCAN readers of %#llx over route %u..%u ms%s:\n", (unsigned long long)(hero + 0x120), r0, r1,
               cs_readers_full ? " (table full)" : "");
        for (int i = 0; i < CS_READERS && cs_readers[i].hits; ++i)
            printf("CAMERA_SCAN reader rip image+%llx caller image+%llx then image+%llx: %u reads\n",
                   (unsigned long long)cs_readers[i].rip, (unsigned long long)cs_readers[i].c1,
                   (unsigned long long)cs_readers[i].c2, cs_readers[i].hits);
        fflush(stdout);
        return 0;
    }
    if (!strcmp(getenv("ISS_CAMERA_SCAN"), "focus")) {
        cs_wait(5000);
        cs_focus_scan();
        cs_focus_and_watch();
        return 0;
    }
    if (!strcmp(getenv("ISS_CAMERA_SCAN"), "position")) {
        cs_position_scan();
        cs_position_and_watch();
        return 0;
    }
    const DWORD t0 = GetTickCount();
    cs_scan_all();
    printf("CAMERA_SCAN: scan took %lu ms (route at %u ms)\n", (unsigned long)(GetTickCount() - t0), runtime_route_ms);
    CsMat *snap[4];
    for (int s = 0; s < 4; ++s) snap[s] = calloc(cs_count ? cs_count : 1, sizeof(CsMat));
    const int player = !strcmp(getenv("ISS_CAMERA_SCAN"), "player");
    const uint32_t when[4] = {0, 1500, player ? 5000 : 4000, player ? 8000 : 7000};
    for (int s = 0; s < 4; ++s) {
        if (when[s]) cs_wait(when[s]);
        for (size_t i = 0; i < cs_count; ++i) cs_read(cs_addr[i], &snap[s][i], sizeof(CsMat));
        printf("CAMERA_SCAN: snapshot %d at route %u ms\n", s, runtime_route_ms);
        fflush(stdout);
    }
    if (player) cs_player_and_watch(snap); else cs_orbit_and_watch(snap);
    const char *out_path = getenv("ISS_CAMERA_SCAN_OUT");
    FILE *csv = out_path && *out_path ? fopen(out_path, "w") : NULL;
    if (csv) {
        fprintf(csv, "address,image_offset,layout");
        for (int s2 = 0; s2 < 4; ++s2) for (int i = 0; i < 16; ++i) fprintf(csv, ",s%d_%d", s2, i);
        fputc('\n', csv);
    }
    unsigned written = 0;
    for (size_t i = 0; csv && i < cs_count; ++i) {
        const int layout = cs_is_transform(snap[0][i].m);
        if (!layout) continue;
        CsMat r[4];
        int ok = 1;
        for (int s2 = 0; s2 < 4; ++s2) {
            if (layout == 2) cs_transpose(snap[s2][i].m, r[s2].m); else r[s2] = snap[s2][i];
            if (!cs_is_rows(r[s2].m)) ok = 0;
        }
        if (!ok || cs_rot_diff(&r[0], &r[1]) > 0.05f) continue;        /* still while the camera is still */
        if (cs_rot_diff(&r[1], &r[2]) < 0.05f && cs_pos_diff(&r[1], &r[2]) < 0.01f) continue; /* never moved */
        const uint64_t img = (uint64_t)(uintptr_t)cs_image;
        fprintf(csv, "%#llx,%#llx,%d", (unsigned long long)cs_addr[i],
                (unsigned long long)(cs_addr[i] >= img && cs_addr[i] < img + cs_image_size ? cs_addr[i] - img : 0), layout);
        for (int s2 = 0; s2 < 4; ++s2) for (int k = 0; k < 16; ++k) fprintf(csv, ",%.4f", r[s2].m[k]);
        fputc('\n', csv);
        ++written;
    }
    if (csv) { fclose(csv); printf("CAMERA_SCAN: %u moving transforms written to %s\n", written, out_path); }
    unsigned found = 0, moving = 0;
    for (size_t i = 0; i < cs_count; ++i) {
        CsMat *a = &snap[0][i], *b = &snap[1][i], *c = &snap[2][i], *d = &snap[3][i];
        if (!cs_is_transform(b->m) || !cs_is_transform(c->m) || !cs_is_transform(d->m)) continue;
        const float still = cs_rot_diff(a, b), turn1 = cs_rot_diff(b, c), turn2 = cs_rot_diff(c, d);
        if (turn1 > 0.2f && turn2 > 0.2f) ++moving;
        if (still > 0.05f || turn1 < 0.2f || turn2 < 0.2f) continue;
        if (cs_vertical_row(b, c) < 0 || cs_vertical_row(c, d) < 0) continue;
        if (found++ < 80) cs_print("candidate", cs_addr[i], b, c, d);
    }
    printf("CAMERA_SCAN: %u candidates (%u transforms turned at all)\n", found, moving);
    fflush(stdout);
    return 0;
}
static void iss_camera_scan_start(unsigned char *image_base, uint64_t image_size) {
    const char *on = getenv("ISS_CAMERA_SCAN");
    if (!on || (strcmp(on, "1") && strcmp(on, "player") && strcmp(on, "position") && strcmp(on, "focus") && strcmp(on, "watch") && strcmp(on, "readers"))) return;
    cs_image = image_base;
    cs_image_size = image_size;
    HANDLE t = CreateThread(NULL, 0, cs_thread, NULL, 0, NULL);
    if (t) CloseHandle(t);
    printf("CAMERA_SCAN: on\n");
}
#else
static void iss_camera_scan_start(unsigned char *image_base, uint64_t image_size) { (void)image_base; (void)image_size; }
#endif
#endif
