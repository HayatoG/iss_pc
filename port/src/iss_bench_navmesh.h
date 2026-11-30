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

static inline int iss_nav_ok(const unsigned char *image) {
    return !memcmp(image + ISS_NAV_FIND_MESH, iss_nav_find_code, 24) && !memcmp(image + ISS_NAV_NEAREST, iss_nav_nearest_code, 24);
}

/* p moved onto walkable ground: the surface under it, else the nearest navmesh point within
 * max_distance (cm, horizontal). Returns 0 when there is none (no navmesh streamed there). */
static int iss_nav_walkable(unsigned char *image, const float p[3], float max_distance, float out[3]) {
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

/* Writes every registered walkable polygon in world coordinates:
 *   mesh <index> mask <m> polys <n>
 *   p x y z x y z ...      (one line per polygon) */
static int iss_nav_export(unsigned char *image, const char *path) {
    unsigned char *mgr = image + ISS_NAV_MANAGER;
    unsigned char **refs = *(unsigned char ***)(mgr + 0x358);
    const int count = *(int *)(mgr + 0x360);
    FILE *f = fopen(path, "w");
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
