/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 The OpalineOS authors */
/*
 * Memory self-test, run on every boot. It must leave the allocators exactly
 * as it found them (apart from at most one cached slab per size class).
 */
#include <opaline/console.h>
#include <opaline/mm.h>
#include <opaline/string.h>

#define FAIL(...)                       \
    do {                                \
        console_set_color(COLOR_ERROR); \
        kprintf("  FAILED: " __VA_ARGS__); \
        kprintf("\n");                  \
        return false;                   \
    } while (0)

static u64 rng_state = 0x9E3779B97F4A7C15ULL;

static u64 rng(void) {   /* xorshift64 */
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 7;
    rng_state ^= rng_state << 17;
    return rng_state;
}

static bool test_pmm(void) {
    enum { N = 512 };
    static u64 pages[N];
    struct pmm_stats before, after;
    pmm_get_stats(&before);

    for (int i = 0; i < N; i++) {
        pages[i] = pmm_alloc_page();
        if (!pages[i]) FAIL("pmm_alloc_page returned 0 after %d pages", i);
        if (pages[i] % PAGE_SIZE) FAIL("unaligned page %p", (void *)pages[i]);
        u64 *p = phys_to_virt(pages[i]);
        p[0] = pages[i] ^ 0xA5A5A5A5A5A5A5A5ULL;
        p[511] = ~pages[i];
    }
    for (int i = 0; i < N; i++) {
        u64 *p = phys_to_virt(pages[i]);
        if (p[0] != (pages[i] ^ 0xA5A5A5A5A5A5A5A5ULL) || p[511] != ~pages[i])
            FAIL("page %p was overwritten (two allocations share a page?)", (void *)pages[i]);
    }
    for (int i = 0; i < N; i++) pmm_free_page(pages[i]);

    u64 run = pmm_alloc_pages(64);
    if (!run) FAIL("no run of 64 contiguous pages");
    memset(phys_to_virt(run), 0x3C, 64 * PAGE_SIZE);
    pmm_free_pages(run, 64);

    pmm_get_stats(&after);
    if (after.free_pages != before.free_pages)
        FAIL("free pages %lu before, %lu after", before.free_pages, after.free_pages);
    return true;
}

/* 3.F4: a run is searched from where the last one ended, not from page 0: a run freed below
   is not the next one handed out. */
static bool test_pmm_next_fit(void) {
    u64 x = pmm_alloc_pages(2), y = pmm_alloc_pages(2);
    if (!x || !y) FAIL("no run of 2 pages");
    pmm_free_pages(x, 2);
    u64 z = pmm_alloc_pages(2);
    if (!z) FAIL("no run of 2 pages");
    bool again = z == x;
    pmm_free_pages(y, 2);
    pmm_free_pages(z, 2);
    if (again) FAIL("the run freed at %p was handed out again at once: the search starts at page 0", (void *)x);
    return true;
}

/* 3.F13: a freed kernel stack's address range is given to the next stack of its size. */
static bool test_stack_reuse(void) {
    u64 a = vmm_alloc_stack(4);
    if (!a) FAIL("no kernel stack");
    vmm_free_stack(a, 4);
    u64 b = vmm_alloc_stack(4);
    if (!b) FAIL("no kernel stack");
    for (u64 va = b - 4 * PAGE_SIZE; va < b; va += PAGE_SIZE)
        if (vmm_translate(va) == VMM_NOT_MAPPED) FAIL("stack page %p is not mapped", (void *)va);
    if (vmm_translate(b - 5 * PAGE_SIZE) != VMM_NOT_MAPPED) FAIL("the guard page below %p is mapped", (void *)b);
    vmm_free_stack(b, 4);
    if (b != a) FAIL("a freed stack range is not reused (top %p, then %p)", (void *)a, (void *)b);
    return true;
}

static bool test_vmm(void) {
    const u64 test_virt = 0xFFFFA00000000000ULL;   /* unused part of the kernel half */
    u64 phys = pmm_alloc_page();
    if (!phys) FAIL("no page for the VMM test");
    if (vmm_translate(test_virt) != VMM_NOT_MAPPED) FAIL("test address already mapped");
    if (!vmm_map(test_virt, phys, VMM_WRITE)) FAIL("vmm_map failed");
    if (vmm_translate(test_virt + 123) != phys + 123) FAIL("vmm_translate gives the wrong address");
    *(volatile u64 *)test_virt = 0x0123456789ABCDEFULL;
    if (*(volatile u64 *)phys_to_virt(phys) != 0x0123456789ABCDEFULL) FAIL("write not visible through the HHDM");
    vmm_unmap(test_virt);
    if (vmm_translate(test_virt) != VMM_NOT_MAPPED) FAIL("page still mapped after vmm_unmap");
    pmm_free_page(phys);
    if (vmm_translate(0) != VMM_NOT_MAPPED) FAIL("address 0 is mapped (the identity map should be gone)");
    return true;
}

static u8 pattern(u64 slot, u64 size, u64 i) { return (u8)(slot * 131 + size * 7 + i); }

static bool test_heap(u64 *peak_kib) {
    enum { SLOTS = 2048, OPS = 40000 };
    static u8 *ptr[SLOTS];
    static u32 len[SLOTS];
    struct heap_stats hs;
    struct pmm_stats before, after;
    pmm_get_stats(&before);
    u64 peak = 0;

    for (int op = 0; op < OPS; op++) {
        u64 s = rng() % SLOTS;
        if (!ptr[s]) {
            u64 r = rng() % 100;
            u64 size = r < 90 ? 1 + rng() % 512 : r < 99 ? 513 + rng() % 3584 : 4097 + rng() % 61440;
            ptr[s] = kmalloc(size);
            if (!ptr[s]) FAIL("kmalloc(%lu) returned NULL", size);
            if ((u64)ptr[s] % 16) FAIL("kmalloc(%lu) = %p is not 16-byte aligned", size, ptr[s]);
            if (ksize(ptr[s]) < size) FAIL("ksize %zu < requested %lu", ksize(ptr[s]), size);
            len[s] = (u32)size;
            for (u64 i = 0; i < size; i++) ptr[s][i] = pattern(s, size, i);
        } else {
            for (u64 i = 0; i < len[s]; i++)
                if (ptr[s][i] != pattern(s, len[s], i)) FAIL("block %p (%u bytes) corrupted at byte %lu", ptr[s], len[s], i);
            kfree(ptr[s]);
            ptr[s] = NULL;
        }
        heap_get_stats(&hs);
        peak = MAX(peak, hs.bytes_in_use);
    }
    for (int s = 0; s < SLOTS; s++) {
        kfree(ptr[s]);
        ptr[s] = NULL;
    }

    /* krealloc keeps the contents */
    u8 *p = kmalloc(40);
    for (int i = 0; i < 40; i++) p[i] = (u8)i;
    p = krealloc(p, 5000);
    for (int i = 0; i < 40; i++)
        if (p[i] != (u8)i) FAIL("krealloc lost the contents");
    kfree(p);

    heap_get_stats(&hs);
    if (hs.live_allocations || hs.bytes_in_use || hs.large_pages)
        FAIL("leak: %lu allocations, %lu bytes still in use", hs.live_allocations, hs.bytes_in_use);
    pmm_get_stats(&after);
    if (before.free_pages - after.free_pages > hs.slab_pages)
        FAIL("pages lost: %lu free before, %lu after", before.free_pages, after.free_pages);
    *peak_kib = peak / KiB;
    return true;
}

/* 3.F5: a size whose page count would wrap gets NULL, not a small block. */
static bool test_heap_limits(void) {
    static const size_t sizes[] = {(size_t)-1, (size_t)-1 - 63, (size_t)-1 - 64, (size_t)-1 - PAGE_SIZE,
                                   (size_t)-1 - 64 - PAGE_SIZE + 2};
    for (unsigned i = 0; i < ARRAY_SIZE(sizes); i++) {
        void *p = kmalloc(sizes[i]);
        if (p) {
            size_t got = ksize(p);
            kfree(p);
            FAIL("kmalloc(%#lx) returned a block of %lu bytes", sizes[i], got);
        }
    }
    void *p = kmalloc(16);
    void *q = krealloc(p, (size_t)-1 - 10);
    if (q) {   /* p is gone with it */
        kfree(q);
        FAIL("krealloc to %#lx bytes returned a block", (size_t)-1 - 10);
    }
    kfree(p);
    return true;
}

/* 3.F6: a freed object is not handed out again at once, so a stale pointer freed again after
   its object was reallocated is still caught as a double free (the quarantine's window). */
static bool test_heap_quarantine(void) {
    enum { N = 63 };
    static void *again[N];
    void *p = kmalloc(48);
    if (!p) FAIL("kmalloc(48) returned NULL");
    kfree(p);
    bool reused = false;
    for (int i = 0; i < N; i++) {
        again[i] = kmalloc(48);
        if (!again[i]) FAIL("kmalloc(48) returned NULL");
        reused |= again[i] == p;
    }
    for (int i = 0; i < N; i++) kfree(again[i]);
    if (reused) FAIL("a freed object was handed out again within %d allocations (%p)", N, p);
    return true;
}

bool mm_selftest(void) {
    u64 peak = 0;
    /* the stack test last: the freed range's list entry stays allocated, which test_heap counts */
    if (!test_pmm() || !test_pmm_next_fit() || !test_vmm() || !test_heap(&peak) || !test_heap_limits() ||
        !test_heap_quarantine() || !test_stack_reuse())
        return false;
    kprintf("Memory self-test passed: pages, page runs, stacks, mapping, 40000 heap operations (peak %lu KiB), sizes, quarantine\n", peak);
    return true;
}
