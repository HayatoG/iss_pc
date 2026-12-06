/* Flexible-memory mapping splits keep the correct backing offset (regression test for split_at()).
 * Compiles runtime_memory.c into this test (its static allocator state is checked directly). Every flexible page holds
 * a pattern derived from its guest page number, so a wrong backing offset shows through the backing view and through
 * the guest views; after every step the flexible page bitmap must match the live flexible mappings exactly.
 * Covers protection changes, repeated splits, partial unmaps in different orders, a MAP_FIXED overlay, zeroed reuse,
 * aliasing and the full flexible budget. On Windows it also runs with TLG_FLEX_COMMIT_ON_DEMAND=0. */#include "runtime_memory.c"

int32_t *runtime_errno(void) { static int32_t e; return &e; }
uintptr_t runtime_lookup(const RuntimeExport *t, size_t n, const char *nid) { (void)t; (void)n; (void)nid; return 0; }
void runtime_wait_begin(const char *k, const void *o, const char *n, const void *const *w, uintptr_t f) { (void)k; (void)o; (void)n; (void)w; (void)f; }
void runtime_wait_end(void) {}
#ifdef _WIN32
void compat_sleep_ns(uint64_t ns) { Sleep((DWORD)(ns / 1000000)); }
#endif

static int fails, checks;
static void ok(int c, const char *what, const char *detail) {
    ++checks; printf("%s  %-66s %s\n", c ? "PASS" : "FAIL", what, detail ? detail : ""); if (!c) ++fails;
}
static long n_map, n_unmap, n_inval;
static void h_map(uintptr_t a, uint64_t s) { (void)a; (void)s; __atomic_add_fetch(&n_map, 1, __ATOMIC_RELAXED); }
static void h_unmap(uintptr_t a, uint64_t s) { (void)a; (void)s; __atomic_add_fetch(&n_unmap, 1, __ATOMIC_RELAXED); }
static void h_inval(uintptr_t a, uint64_t s) { (void)a; (void)s; __atomic_add_fetch(&n_inval, 1, __ATOMIC_RELAXED); }

static unsigned char pat(uintptr_t guest_page, unsigned salt) { return (unsigned char)(0x11 + (guest_page * 7 + salt) % 223); }
static void fill(void *p, uint64_t pages, unsigned salt) {
    for (uint64_t i = 0; i < pages; ++i) memset((unsigned char *)p + i * PAGE, pat(((uintptr_t)p + i * PAGE) / PAGE, salt), PAGE);
}
/* Each page's first and last byte through the backing view must equal the pattern (correct backing offset). */
static int backing_matches(void *p, uint64_t pages, unsigned salt) {
    for (uint64_t i = 0; i < pages; ++i) {
        unsigned char a = 0, z = 0; uintptr_t g = (uintptr_t)p + i * PAGE;
        if (!runtime_memory_read_backing(g, &a, 1) || !runtime_memory_read_backing(g + PAGE - 1, &z, 1)) return 0;
        if (a != pat(g / PAGE, salt) || z != pat(g / PAGE, salt)) return 0;
    }
    return 1;
}
/* Guest view contents (what the game itself would read). */
static int guest_matches(void *p, uint64_t pages, unsigned salt) {
    for (uint64_t i = 0; i < pages; ++i) {
        const unsigned char *b = (const unsigned char *)p + i * PAGE; unsigned char e = pat(((uintptr_t)b) / PAGE, salt);
        if (b[0] != e || b[PAGE / 2] != e || b[PAGE - 1] != e) return 0;
    }
    return 1;
}
static int zero(const unsigned char *p, uint64_t n) { for (uint64_t i = 0; i < n; ++i) if (p[i]) return 0; return 1; }
/* Invariant: the bitmap marks exactly the pages of live flexible VMAs, each VMA's [phys, phys+len) lies inside the span,
 * VMAs don't share pages, and flexible_bytes equals the live total. */
static int invariants(char *why, size_t n) {
    static unsigned char owner[FLEX_SPAN / PAGE];
    memset(owner, 0, sizeof owner);
    uint64_t live = 0;
    for (size_t i = 0; i < vma_count; ++i) {
        if (vmas[i].kind != KIND_FLEXIBLE) continue;
        uint64_t len = vmas[i].end - vmas[i].start; live += len;
        if (vmas[i].phys < POOL_SIZE || vmas[i].phys + len > POOL_SIZE + FLEX_SPAN) { snprintf(why, n, "vma %zu phys out of span", i); return 0; }
        for (uint64_t p = (vmas[i].phys - POOL_SIZE) / PAGE, e = p + len / PAGE; p < e; ++p) {
            if (owner[p]) { snprintf(why, n, "page %llu shared by two flexible VMAs", (unsigned long long)p); return 0; }
            owner[p] = 1;
            if (!flex_test(p)) { snprintf(why, n, "live page %llu not marked used", (unsigned long long)p); return 0; }
        }
    }
    for (uint64_t p = 0; p < FLEX_SPAN / PAGE; ++p)
        if (flex_test(p) && !owner[p]) { snprintf(why, n, "page %llu marked used but owned by no VMA", (unsigned long long)p); return 0; }
    if (live != flexible_bytes) { snprintf(why, n, "flexible_bytes %llu != live %llu", (unsigned long long)flexible_bytes, (unsigned long long)live); return 0; }
    snprintf(why, n, "%llu live pages consistent", (unsigned long long)(live / PAGE));
    return 1;
}
static void inv(const char *what) { char w[160]; int r = invariants(w, sizeof w); char t[200]; snprintf(t, sizeof t, "invariants: %s", what); ok(r, t, w); }
static void *mapf(uint64_t pages) { void *p = NULL; return map_flexible(&p, pages * PAGE, 0x3, 0) ? NULL : p; }

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    const char *mode = getenv("TLG_FLEX_COMMIT_ON_DEMAND");
    printf("mode: %s\n", (mode && mode[0] == '0') ? "rollback (SEC_COMMIT)" : "on demand (default)");
    runtime_memory_reserve();
    runtime_memory_set_gpu_hooks(h_map, h_unmap, h_inval);
    char d[200]; void *qs, *qe; uint32_t qp;

    /* 1. The original reproduction: 8 pages, protection change splits at page 2, backing read of page 6. */
    unsigned char *a = mapf(8);
    fill(a, 8, 1);
    long inv0 = __atomic_load_n(&n_inval, __ATOMIC_RELAXED);
    kernel_mprotect(a, 2 * PAGE, 0x1);
    unsigned char got = 0; runtime_memory_read_backing((uintptr_t)a + 6 * PAGE, &got, 1);
    snprintf(d, sizeof d, "page 6 read 0x%02x, expected 0x%02x", got, pat(((uintptr_t)a + 6 * PAGE) / PAGE, 1));
    ok(got == pat(((uintptr_t)a + 6 * PAGE) / PAGE, 1), "original repro: backing read after a split at page 2", d);
    ok(backing_matches(a, 8, 1) && guest_matches(a, 8, 1), "all 8 pages: backing view and guest view intact after split", NULL);
    ok(query_protection(a, &qs, &qe, &qp) == 0 && qp == 0x1 && query_protection(a + 4 * PAGE, &qs, &qe, &qp) == 0 && qp == 0x3,
       "protections: left piece RO, right piece RW", NULL);
    ok(__atomic_load_n(&n_inval, __ATOMIC_RELAXED) > inv0, "GPU invalidate hook for the protection change", NULL);
    inv("after one split");
    /* Writes through the backing view land in the right guest page (aliasing in both directions). */
    unsigned char v = 0xEE;
    runtime_memory_write_backing((uintptr_t)a + 5 * PAGE + 100, &v, 1);
    a[7 * PAGE + 200] = 0xDD; unsigned char r7 = 0; runtime_memory_read_backing((uintptr_t)a + 7 * PAGE + 200, &r7, 1);
    ok(a[5 * PAGE + 100] == 0xEE && r7 == 0xDD && a[100] == pat((uintptr_t)a / PAGE, 1), "aliasing in the right piece: backing<->guest, left untouched", NULL);
    a[5 * PAGE + 100] = pat(((uintptr_t)a + 5 * PAGE) / PAGE, 1); a[7 * PAGE + 200] = pat(((uintptr_t)a + 7 * PAGE) / PAGE, 1);
    kernel_mprotect(a, 2 * PAGE, 0x3);

    /* 2. Repeated splits: every other page read-only -> 8 pieces. */
    for (int i = 0; i < 8; i += 2) kernel_mprotect(a + i * PAGE, PAGE, 0x1);
    ok(backing_matches(a, 8, 1) && guest_matches(a, 8, 1), "8 pieces after repeated splits: data and offsets intact", NULL);
    inv("after repeated splits");
    for (int i = 0; i < 8; i += 2) kernel_mprotect(a + i * PAGE, PAGE, 0x3);

    /* 3. Free the SECOND portion only: the first must keep its data (the old free zeroed the wrong pages). */
    long un0 = __atomic_load_n(&n_unmap, __ATOMIC_RELAXED);
    ok(release_flexible(a + 4 * PAGE, 4 * PAGE) == 0, "release the second half (pages 4-7)", NULL);
    ok(guest_matches(a, 4, 1) && backing_matches(a, 4, 1), "first half intact after freeing the second half", NULL);
    ok(__atomic_load_n(&n_unmap, __ATOMIC_RELAXED) > un0, "GPU unmap hook for the partial release", NULL);
    inv("after freeing the second half");
    unsigned char *b = mapf(4);
    ok(b && zero(b, 4 * PAGE), "new 4-page map is zero-initialized (page reuse)", NULL);
    fill(b, 4, 2);
    ok(guest_matches(a, 4, 1) && backing_matches(b, 4, 2), "first half still intact; new map has its own pages", NULL);
    inv("after reuse");
    release_flexible(a, 4 * PAGE); release_flexible(b, 4 * PAGE);
    inv("after releasing everything");

    /* 4. Free the FIRST portion only. */
    unsigned char *c = mapf(8); fill(c, 8, 3);
    kernel_mprotect(c + 4 * PAGE, PAGE, 0x1);              /* split at 4 and 5 */
    release_flexible(c, 4 * PAGE);
    ok(guest_matches(c + 4 * PAGE, 4, 3) && backing_matches(c + 4 * PAGE, 4, 3), "second half intact after freeing the first half", NULL);
    inv("after freeing the first half");
    release_flexible(c + 4 * PAGE, 4 * PAGE);
    inv("after releasing the rest");

    /* 5. Free order: three pieces, middle first, then last, then first. */
    unsigned char *m = mapf(12); fill(m, 12, 4);
    kernel_mprotect(m + 4 * PAGE, 4 * PAGE, 0x1);
    release_flexible(m + 4 * PAGE, 4 * PAGE);
    ok(guest_matches(m, 4, 4) && guest_matches(m + 8 * PAGE, 4, 4) && backing_matches(m, 4, 4) && backing_matches(m + 8 * PAGE, 4, 4),
       "outer pieces intact after freeing the middle", NULL);
    inv("middle freed");
    release_flexible(m + 8 * PAGE, 4 * PAGE);
    ok(guest_matches(m, 4, 4) && backing_matches(m, 4, 4), "first piece intact after freeing the last", NULL);
    inv("last freed");
    release_flexible(m, 4 * PAGE);
    inv("all freed (order middle, last, first)");

    /* 6. MAP_FIXED over the middle of a live flexible mapping (place -> drop_range -> split). */
    unsigned char *o = mapf(12); fill(o, 12, 5);
    void *fixed = o + 4 * PAGE;
    int32_t rf = map_flexible(&fixed, 4 * PAGE, 0x3, 0x10);
    ok(rf == 0 && fixed == o + 4 * PAGE && zero(o + 4 * PAGE, 4 * PAGE), "MAP_FIXED flexible map over the middle: zeroed replacement", NULL);
    ok(guest_matches(o, 4, 5) && guest_matches(o + 8 * PAGE, 4, 5) && backing_matches(o, 4, 5) && backing_matches(o + 8 * PAGE, 4, 5),
       "outer parts intact after the MAP_FIXED overlay", NULL);
    inv("after MAP_FIXED overlay");
    release_flexible(o, 12 * PAGE);
    inv("overlay released");

    /* 7. Capacity: after all of the above the full 448 MiB budget maps again (no leaked or double-freed pages). */
    void *big = NULL;
    int32_t rb = map_flexible(&big, FLEXIBLE_SIZE, 0x3, 0);
    snprintf(d, sizeof d, "result 0x%x, committed %llu MiB", (unsigned)rb, (unsigned long long)(flex_committed_bytes >> 20));
    ok(rb == 0 && zero(big, FLEXIBLE_SIZE), "full 448 MiB budget maps again and is zero", d);
    if (!rb) release_flexible(big, FLEXIBLE_SIZE);
    inv("final");

    runtime_memory_report();
    printf("%d of %d checks failed\n", fails, checks);
    return fails;
}
