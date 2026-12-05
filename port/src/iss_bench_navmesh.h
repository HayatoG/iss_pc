/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The game's navigation mesh, for the benchmark (CUSA00223 1.07, 2026-11-30): export the walkable
 * polygons (a map of where Delsin can stand) and put teleport points on walkable ground.
 *
 * Found by static analysis (eboot): the path manager is the static object at image+0x1d2e6c0
 * (MoveToPoint's Start calls 0x381800 on it); +0x358 array of SMeshRef* (+8 = CPathMesh*, may be
 * null), +0x360 int count. CPathMesh: +0x28 SPathMeshData*, +0x160/+0x170/+0x180 the X/Y/Z rows and
 * +0x190 the translation of its local-to-world matrix (world = x*r0 + y*r1 + z*r2 + r3).
 * SPathMeshData: +0x98 float3 vertices (+0xa0 count), +0xa8 u16 polyStart[] (+0xb0 count), +0xb8
 * 4-byte index entries (u16 vertex at +0, +0xc0 count), +0xda u16 numPolys, +0xe0 bit0 disabled,
 * +0xf0 size-class mask (1 = human). Polygon i = indices polyStart[i]..polyStart[i+1]-1.
 * Queries (sysv, point in xmm0): 0x3847d0(mgr, group -1, mask 1, float *outZ, p) = the mesh with
 * the highest walkable surface at or below p (or the lowest above), outZ its height, NULL when no
 * walkable polygon is at that XY; 0x384560(mgr, -1, agent 0, hint 0, __m128 *out, mesh **outMesh,
 * u16 **outPoly, p) = the nearest valid navmesh point (no radius: compare yourself). Only the
 * meshes streamed in around the player are registered. */
#ifndef ISS_BENCH_NAVMESH_H
#define ISS_BENCH_NAVMESH_H
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <xmmintrin.h>

#define ISS_NAV_MANAGER 0x1d2e6c0u
#define ISS_NAV_FIND_MESH 0x3847d0u
#define ISS_NAV_NEAREST 0x384560u
static const unsigned char iss_nav_find_code[24] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
                                                    0x53, 0x48, 0x83, 0xec, 0x58, 0x41, 0x89, 0xd4, 0x48, 0x85, 0xc9, 0x74};
static const unsigned char iss_nav_nearest_code[24] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
                                                       0x53, 0x48, 0x83, 0xec, 0x68, 0x48, 0x8b, 0x05, 0x88, 0x98, 0xa1, 0x00};
typedef void *(__attribute__((sysv_abi)) *IssNavFindFn)(void *mgr, int group, uint32_t mask, float *out_z, __m128 p);
typedef void (__attribute__((sysv_abi)) *IssNavNearestFn)(void *mgr, int group, void *agent, void *hint, __m128 *out,
                                                          void **out_mesh, uint16_t **out_poly, __m128 p);

/* Raycast (0x3abeb0, the game's wrapper around hknpWorld::castRay on *(image+0x7f76e70)):
 * bool cast(xmm0 from, xmm1 to, filter, flags 0, float *frac, __m128 *pos, __m128 *normal,
 * void **body, int *shape_key); filter {object filter, hit filter, user} all zero accepts the
 * static world. The navmesh also covers building interiors (a warp ended on an interior floor).
 * A ray cast up from such a floor passed through the one-sided collision above it (a point under
 * the street counted as open), so the test casts DOWN from 50 m above: the first surface hit must
 * be the point's own floor (within 1.5 m), else something covers it. */
#define ISS_NAV_RAYCAST 0x3abeb0u
#define ISS_NAV_PHYSICS_WORLD 0x7f76e70u
static const unsigned char iss_nav_ray_code[24] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
                                                   0x53, 0x48, 0x83, 0xe4, 0xe0, 0x48, 0x81, 0xec, 0xa0, 0x0c, 0x00, 0x00};
typedef _Bool (__attribute__((sysv_abi)) *IssRayFn)(__m128 from, __m128 to, const void *filter, uint32_t flags, float *frac,
                                                   __m128 *pos, __m128 *normal, void **body, int *shape_key);
/* 1 when the first surface straight down from 50 m above p is p's floor (or the raycast is
 * unavailable: then assumed open). */
static inline int iss_nav_sky_open(unsigned char *image, const float p[3]) {
    if (memcmp(image + ISS_NAV_RAYCAST, iss_nav_ray_code, 24)) return 1;
    uint64_t world;
    memcpy(&world, image + ISS_NAV_PHYSICS_WORLD, 8);
    if (world < 0x10000) return 1;
    const void *filter[3] = {NULL, NULL, NULL};
    float frac = 2.0f;
    __m128 pos, normal;
    void *body = NULL;
    int key = -1;
    const _Bool hit = ((IssRayFn)(uintptr_t)(image + ISS_NAV_RAYCAST))(_mm_setr_ps(p[0], p[1], p[2] + 5000.0f, 1.0f),
                                                                        _mm_setr_ps(p[0], p[1], p[2] - 200.0f, 1.0f),
                                                                        filter, 0, &frac, &pos, &normal, &body, &key);
    if (!hit) return 0;  /* not even the floor: not trustworthy */
    float at[4];
    _mm_storeu_ps(at, pos);
    return at[2] <= p[2] + 150.0f && at[2] >= p[2] - 150.0f;
}

/* Distance (cm) from a to the first static surface on the segment a->b, or -1 if none (or the
 * raycast is unavailable). */
static inline float iss_nav_ray(unsigned char *image, const float a[3], const float b[3]) {
    if (memcmp(image + ISS_NAV_RAYCAST, iss_nav_ray_code, 24)) return -1.0f;
    uint64_t world;
    memcpy(&world, image + ISS_NAV_PHYSICS_WORLD, 8);
    if (world < 0x10000) return -1.0f;
    const void *filter[3] = {NULL, NULL, NULL};
    float frac = 2.0f;
    __m128 pos, normal;
    void *body = NULL;
    int key = -1;
    if (!((IssRayFn)(uintptr_t)(image + ISS_NAV_RAYCAST))(_mm_setr_ps(a[0], a[1], a[2], 1.0f), _mm_setr_ps(b[0], b[1], b[2], 1.0f),
                                                         filter, 0, &frac, &pos, &normal, &body, &key))
        return -1.0f;
    float at[4];
    _mm_storeu_ps(at, pos);
    return sqrtf((at[0] - a[0]) * (at[0] - a[0]) + (at[1] - a[1]) * (at[1] - a[1]) + (at[2] - a[2]) * (at[2] - a[2]));
}

/* The view around p (eye height 1.7 m): for 24 headings, three parallel rays (1 m left, centre,
 * 1 m right) up to 150 m; one line per heading "v x y z heading_deg left centre right" (cm, -1 =
 * nothing hit) appended to f. */
static inline void iss_nav_viewscan(unsigned char *image, const float p[3], FILE *f) {
    for (int h = 0; h < 24; ++h) {
        const float ang = 6.2831853f * (float)h / 24.0f, c = cosf(ang), s = sinf(ang);
        float d[3];
        for (int k = 0; k < 3; ++k) {
            const float off = (float)(k - 1) * 100.0f;
            /* from 60 cm out: the centre ray started inside Delsin's own collision capsule */
            const float a[3] = {p[0] - s * off + c * 60.0f, p[1] + c * off + s * 60.0f, p[2] + 170.0f};
            const float b[3] = {a[0] + c * 15000.0f, a[1] + s * 15000.0f, a[2]};
            d[k] = iss_nav_ray(image, a, b);
            if (d[k] >= 0.0f) d[k] += 60.0f;
        }
        fprintf(f, "v %.0f %.0f %.0f %d %.0f %.0f %.0f\n", p[0], p[1], p[2], h * 15, d[0], d[1], d[2]);
    }
}

static inline int iss_nav_ok(const unsigned char *image) {
    return !memcmp(image + ISS_NAV_FIND_MESH, iss_nav_find_code, 24) && !memcmp(image + ISS_NAV_NEAREST, iss_nav_nearest_code, 24);
}

/* p moved onto walkable ground: the surface under it, else the nearest navmesh point within
 * max_distance (cm, horizontal). Returns 0 when there is none (no navmesh streamed there). */
static inline int iss_nav_walkable(unsigned char *image, const float p[3], float max_distance, float out[3]) {
    if (!iss_nav_ok(image)) return 0;
    void *mgr = image + ISS_NAV_MANAGER;
    const __m128 at = _mm_setr_ps(p[0], p[1], p[2], 1.0f);
    float z = 0.0f;
    if (((IssNavFindFn)(uintptr_t)(image + ISS_NAV_FIND_MESH))(mgr, -1, 1u, &z, at)) {
        out[0] = p[0]; out[1] = p[1]; out[2] = z;
        return 1;
    }
    __m128 q = _mm_setzero_ps();
    void *mesh = NULL;
    uint16_t *poly = NULL;
    ((IssNavNearestFn)(uintptr_t)(image + ISS_NAV_NEAREST))(mgr, -1, NULL, NULL, &q, &mesh, &poly, at);
    if (!mesh) return 0;
    float v[4];
    _mm_storeu_ps(v, q);
    const float dx = v[0] - p[0], dy = v[1] - p[1];
    if (dx * dx + dy * dy > max_distance * max_distance) return 0;
    memcpy(out, v, 12);
    return 1;
}

/* Walkable AND open to the sky (not inside a building): the walkable point at p if open, else the
 * first open one on rings of 3 m around p (8 directions) up to max_radius. Returns 0 if none. */
static inline int iss_nav_open_walkable(unsigned char *image, const float p[3], float max_radius, float out[3]) {
    if (!iss_nav_ok(image)) return 0;
    void *mgr = image + ISS_NAV_MANAGER;
    for (float r = 0.0f; r <= max_radius; r += 300.0f) {
        const int dirs = r == 0.0f ? 1 : 8;
        for (int d = 0; d < dirs; ++d) {
            const float a = 6.2831853f * (float)d / (float)dirs;
            const float q[3] = {p[0] + r * cosf(a), p[1] + r * sinf(a), p[2]};
            float z = 0.0f;
            if (!((IssNavFindFn)(uintptr_t)(image + ISS_NAV_FIND_MESH))(mgr, -1, 1u, &z, _mm_setr_ps(q[0], q[1], q[2], 1.0f)))
                continue;
            const float g[3] = {q[0], q[1], z};
            if (!iss_nav_sky_open(image, g)) continue;
            memcpy(out, g, sizeof(g));
            return 1;
        }
    }
    return 0;
}

/* Writes every registered walkable polygon in world coordinates:
 *   mesh <index> mask <m> polys <n>
 *   p x y z x y z ...      (one line per polygon) */
static inline int iss_nav_export(unsigned char *image, const char *path, int append) {
    unsigned char *mgr = image + ISS_NAV_MANAGER;
    unsigned char **refs = *(unsigned char ***)(mgr + 0x358);
    const int count = *(int *)(mgr + 0x360);
    FILE *f = fopen(path, append ? "a" : "w");
    if (!f || !refs || count <= 0 || count > 100000) {
        if (f) fclose(f);
        return -1;
    }
    fprintf(f, "# inFAMOUS Second Son navmesh (walkable polygons), world cm, Z up\n");
    int polys_total = 0;
    for (int m = 0; m < count; ++m) {
        unsigned char *ref = refs[m];
        unsigned char *mesh = ref ? *(unsigned char **)(ref + 8) : NULL;
        unsigned char *data = mesh ? *(unsigned char **)(mesh + 0x28) : NULL;
        if (!data || (data[0xe0] & 1)) continue;
        const float *verts = *(const float **)(data + 0x98);
        const int nverts = *(int *)(data + 0xa0);
        const uint16_t *start = *(const uint16_t **)(data + 0xa8);
        const int nstart = *(int *)(data + 0xb0);
        const unsigned char *idx = *(const unsigned char **)(data + 0xb8);
        const int nidx = *(int *)(data + 0xc0);
        const int npolys = *(uint16_t *)(data + 0xda);
        if (!verts || !start || !idx || npolys <= 0 || npolys >= nstart) continue;
        const float *r0 = (const float *)(mesh + 0x160), *r1 = (const float *)(mesh + 0x170),
                    *r2 = (const float *)(mesh + 0x180), *r3 = (const float *)(mesh + 0x190);
        fprintf(f, "mesh %d mask %u polys %d\n", m, *(uint32_t *)(data + 0xf0), npolys);
        for (int i = 0; i < npolys; ++i) {
            const int s = start[i], e = start[i + 1];
            if (s < 0 || e > nidx || e - s < 3 || e - s > 64) continue;
            fputc('p', f);
            for (int k = s; k < e; ++k) {
                const int v = *(const uint16_t *)(idx + 4 * k);
                if (v >= nverts) continue;
                const float *l = verts + 3 * v;
                for (int c = 0; c < 3; ++c) fprintf(f, " %.0f", l[0] * r0[c] + l[1] * r1[c] + l[2] * r2[c] + r3[c]);
            }
            fputc('\n', f);
            ++polys_total;
        }
    }
    fclose(f);
    return polys_total;
}
#endif
