/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 The OpalineOS authors */
/*
 * Physical page allocator: one bit per 4 KiB page (1 = used).
 *
 * Managed memory: the "usable" regions of the boot memory map plus the
 * "bootloader" regions (the bootloader's code and buffers are dead once the
 * kernel runs; everything the kernel keeps is in "kernel"/"boot data").
 * The first 1 MiB is never handed out (kept for SMP startup code later).
 *
 * Pages of user memory can be shared (copy-on-write after fork, shared
 * mappings), so every page also has a reference count: pmm_alloc_page()
 * returns it with one reference, pmm_page_ref() adds one and pmm_page_put()
 * frees the page when the last one goes. The counts are 32-bit (4 bytes per
 * page, 0.1% of memory); a page that would overflow refuses the new reference.
 */
#include <opaline/console.h>
#include <opaline/mm.h>
#include <opaline/panic.h>
#include <opaline/spinlock.h>
#include <opaline/string.h>

#define LOW_MEMORY_LIMIT (1 * MiB)

static spinlock_t lock = SPINLOCK_INIT;

static u64 *bitmap;          /* HHDM pointer */
static u32 *refs;            /* reference count per page (HHDM pointer), right after the bitmap */
static u64 page_count;       /* pages covered by the bitmap */
static u64 total_pages, free_pages;
static u64 search_hint;      /* word index where the next search starts */
static u64 run_hint;         /* page where the next search for a run starts */

static inline bool bit_used(u64 page) { return bitmap[page / 64] & (1ULL << (page % 64)); }
static inline void bit_set(u64 page) { bitmap[page / 64] |= 1ULL << (page % 64); }
static inline void bit_clear(u64 page) { bitmap[page / 64] &= ~(1ULL << (page % 64)); }

static bool managed(u32 type) { return type == BOOT_MEM_USABLE || type == BOOT_MEM_BOOTLOADER; }

void pmm_init(const struct boot_info *bi) {
    const struct boot_mem_region *r = (const struct boot_mem_region *)bi->mem_regions;
    u64 n = bi->mem_region_count;

    u64 top = 0;
    for (u64 i = 0; i < n; i++)
        if (managed(r[i].type)) top = MAX(top, r[i].base + r[i].length);
    page_count = top / PAGE_SIZE;
    u64 bitmap_only = ALIGN_UP((page_count + 63) / 64 * 8, 8);
    u64 bitmap_bytes = ALIGN_UP(bitmap_only + page_count * sizeof(u32), PAGE_SIZE);   /* + the counts */

    /* the bitmap and the counts go into the first usable region (above 1 MiB) that can hold them */
    u64 bitmap_phys = 0;
    for (u64 i = 0; i < n && !bitmap_phys; i++) {
        if (r[i].type != BOOT_MEM_USABLE) continue;
        u64 base = MAX(ALIGN_UP(r[i].base, PAGE_SIZE), LOW_MEMORY_LIMIT);
        u64 end = ALIGN_DOWN(r[i].base + r[i].length, PAGE_SIZE);
        if (end > base && end - base >= bitmap_bytes) bitmap_phys = base;
    }
    if (!bitmap_phys) panic("pmm: no room for the page bitmap (%lu KiB)", bitmap_bytes / KiB);

    bitmap = phys_to_virt(bitmap_phys);
    memset(bitmap, 0xFF, bitmap_only);   /* everything used until proven free */
    refs = (u32 *)((u8 *)bitmap + bitmap_only);
    memset(refs, 0, page_count * sizeof(u32));

    for (u64 i = 0; i < n; i++) {
        if (!managed(r[i].type)) continue;
        u64 first = ALIGN_UP(r[i].base, PAGE_SIZE) / PAGE_SIZE;
        u64 last = ALIGN_DOWN(r[i].base + r[i].length, PAGE_SIZE) / PAGE_SIZE;
        for (u64 p = first; p < last; p++) {
            if (p * PAGE_SIZE < LOW_MEMORY_LIMIT) continue;
            if (p * PAGE_SIZE >= bitmap_phys && p * PAGE_SIZE < bitmap_phys + bitmap_bytes) continue;
            if (bit_used(p)) {
                bit_clear(p);
                free_pages++;
            }
        }
    }
    total_pages = free_pages;
}

static u64 alloc_one(void) {
    u64 words = (page_count + 63) / 64;
    for (u64 k = 0; k < words; k++) {
        u64 w = (search_hint + k) % words;
        if (bitmap[w] == ~0ULL) continue;
        u64 page = w * 64 + (u64)__builtin_ctzll(~bitmap[w]);
        if (page >= page_count) continue;
        bit_set(page);
        refs[page] = 1;
        free_pages--;
        search_hint = w;
        return page * PAGE_SIZE;
    }
    return 0;
}

/* First page of a free run of `count` pages within [from, to), or page_count if there is none.
   Whole words are tested at once: a full word (64 used pages) costs one test, not 64. */
static u64 find_run(u64 from, u64 to, u64 count) {
    u64 run = 0;
    for (u64 p = from; p < to;) {
        if (p % 64 == 0 && p + 64 <= to) {
            u64 w = bitmap[p / 64];
            if (w == ~0ULL) {
                run = 0;
                p += 64;
                continue;
            }
            if (w == 0) {
                run += 64;
                p += 64;
                if (run >= count) return p - run;
                continue;
            }
        }
        if (bit_used(p)) run = 0;
        else if (++run == count) return p + 1 - count;
        p++;
    }
    return page_count;
}

/* Next fit: the search starts where the last run ended, not at page 0 (where the kernel's
   long-lived allocations are), and wraps around once. */
static u64 alloc_run(size_t count) {
    if (count > page_count) return 0;
    u64 start = run_hint < page_count ? run_hint : 0;
    u64 first = find_run(start, page_count, count);
    if (first == page_count && start) first = find_run(0, MIN(page_count, start + count - 1), count);
    if (first == page_count) return 0;
    for (u64 q = first; q < first + count; q++) {
        bit_set(q);
        refs[q] = 1;
    }
    free_pages -= count;
    run_hint = first + count;
    return first * PAGE_SIZE;
}

u64 pmm_alloc_page(void) {
    u64 flags = spin_lock(&lock);
    u64 phys = alloc_one();
    spin_unlock(&lock, flags);
    return phys;
}

u64 pmm_alloc_pages(size_t count) {
    if (count == 0) return 0;
    u64 flags = spin_lock(&lock);
    u64 phys = count == 1 ? alloc_one() : alloc_run(count);
    spin_unlock(&lock, flags);
    return phys;
}

void pmm_free_pages(u64 phys, size_t count) {
    if (phys % PAGE_SIZE) panic("pmm: freeing unaligned address %p", (void *)phys);
    u64 flags = spin_lock(&lock);
    for (u64 p = phys / PAGE_SIZE; p < phys / PAGE_SIZE + count; p++) {
        if (p >= page_count) panic("pmm: freeing page %p outside managed memory", (void *)(p * PAGE_SIZE));
        if (!bit_used(p)) panic("pmm: double free of page %p", (void *)(p * PAGE_SIZE));
        if (refs[p] > 1) panic("pmm: freeing page %p that is still shared (%u references)", (void *)(p * PAGE_SIZE), refs[p]);
        refs[p] = 0;
        bit_clear(p);
        free_pages++;
    }
    spin_unlock(&lock, flags);
}

void pmm_free_page(u64 phys) { pmm_free_pages(phys, 1); }

static u64 checked_page(u64 phys, const char *what) {
    u64 p = phys / PAGE_SIZE;
    if (phys % PAGE_SIZE || p >= page_count || !bit_used(p) || !refs[p])
        panic("pmm: %s of page %p, which is not allocated", what, (void *)phys);
    return p;
}

bool pmm_page_ref(u64 phys) {
    u64 flags = spin_lock(&lock);
    u64 p = checked_page(phys, "pmm_page_ref");
    bool ok = refs[p] != 0xFFFFFFFFu;   /* user space can share a page this often: it fails, never wraps */
    if (ok) refs[p]++;
    spin_unlock(&lock, flags);
    return ok;
}

void pmm_page_put(u64 phys) {
    u64 flags = spin_lock(&lock);
    u64 p = checked_page(phys, "pmm_page_put");
    if (--refs[p] == 0) {
        bit_clear(p);
        free_pages++;
    }
    spin_unlock(&lock, flags);
}

u32 pmm_page_refs(u64 phys) {
    u64 flags = spin_lock(&lock);
    u32 r = refs[checked_page(phys, "pmm_page_refs")];
    spin_unlock(&lock, flags);
    return r;
}

void pmm_get_stats(struct pmm_stats *out) {
    u64 flags = spin_lock(&lock);
    out->total_pages = total_pages;
    out->free_pages = free_pages;
    spin_unlock(&lock, flags);
}
