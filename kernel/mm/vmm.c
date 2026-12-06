/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 The OpalineOS authors */
/*
 * Kernel page tables.
 *
 * vmm_init() replaces the bootloader's tables with the kernel's own:
 *   - the kernel image with real permissions: .text read+execute,
 *     .rodata read-only, .data/.bss read+write, both no-execute;
 *   - the higher-half direct map (HHDM) of all RAM-like memory, no-execute;
 *   - the framebuffer in the HHDM as write-combining;
 *   - nothing at low addresses: a NULL pointer access now faults.
 * The 256 upper-half PML4 entries are allocated up front so that future
 * process address spaces can share the kernel half by copying them.
 */
#include <opaline/arch/cpu.h>
#include <opaline/console.h>
#include <opaline/mm.h>
#include <opaline/panic.h>
#include <opaline/spinlock.h>
#include <opaline/string.h>

static spinlock_t lock = SPINLOCK_INIT;

#define PTE_PRESENT  (1ULL << 0)
#define PTE_WRITE    (1ULL << 1)
#define PTE_USER     (1ULL << 2)
#define PTE_PWT      (1ULL << 3)
#define PTE_PCD      (1ULL << 4)
#define PTE_DEV      (1ULL << 9)   /* available to the OS: a VMM_DEVICE page (no reference count) */
#define PTE_HUGE     (1ULL << 7)
#define PTE_GLOBAL   (1ULL << 8)
#define PTE_NX       (1ULL << 63)
#define PTE_ADDR     0x000FFFFFFFFFF000ULL

#define SIZE_2M (2 * MiB)

extern char __text_start[], __text_end[], __rodata_start[], __rodata_end[], __data_start[], __kernel_end[];

static u64 *kernel_pml4;
static u64 kernel_pml4_phys;
static u64 kernel_phys_base;
static bool nx_enabled;

bool vmm_nx_enabled(void) { return nx_enabled; }

static u64 *new_table(void) {
    u64 phys = pmm_alloc_page();
    if (!phys) panic("vmm: out of memory for page tables");
    u64 *t = phys_to_virt(phys);
    memset(t, 0, PAGE_SIZE);
    return t;
}

/* Next-level table for entry i, created if `create`. NULL if absent or if the entry is a huge page. */
static u64 *next_table(u64 *table, unsigned i, bool create, bool user) {
    u64 e = table[i];
    if (e & PTE_PRESENT) {
        if (e & PTE_HUGE) return NULL;
        if (user && !(e & PTE_USER)) table[i] = e | PTE_USER;
        return phys_to_virt(e & PTE_ADDR);
    }
    if (!create) return NULL;
    u64 *t = new_table();
    table[i] = hhdm_to_phys(t) | PTE_PRESENT | PTE_WRITE | (user ? PTE_USER : 0);
    return t;
}

static u64 pte_bits(u32 flags) {
    u64 b = PTE_PRESENT;
    if (flags & VMM_WRITE) b |= PTE_WRITE;
    if (flags & VMM_USER) b |= PTE_USER;
    if (flags & VMM_GLOBAL) b |= PTE_GLOBAL;
    if (flags & VMM_WC) b |= PTE_PWT;               /* PAT entry 1, programmed as WC below */
    if (flags & VMM_UC) b |= PTE_PCD | PTE_PWT;     /* PAT entry 3: UC */
    if (flags & VMM_DEVICE) b |= PTE_DEV;
    if (!(flags & VMM_EXEC) && nx_enabled) b |= PTE_NX;
    return b;
}

static bool map_4k(u64 *pml4, u64 virt, u64 phys, u32 flags) {
    bool user = flags & VMM_USER;
    u64 *pdpt = next_table(pml4, (virt >> 39) & 511, true, user);
    u64 *pd = pdpt ? next_table(pdpt, (virt >> 30) & 511, true, user) : NULL;
    u64 *pt = pd ? next_table(pd, (virt >> 21) & 511, true, user) : NULL;
    if (!pt) return false;   /* already covered by a huge page */
    pt[(virt >> 12) & 511] = phys | pte_bits(flags);
    return true;
}

/* Maps a 2 MiB page if the slot is free; false if a 4 KiB table already sits there. */
static bool map_2m(u64 *pml4, u64 virt, u64 phys, u32 flags) {
    u64 *pdpt = next_table(pml4, (virt >> 39) & 511, true, false);
    u64 *pd = pdpt ? next_table(pdpt, (virt >> 30) & 511, true, false) : NULL;
    if (!pd || (pd[(virt >> 21) & 511] & PTE_PRESENT)) return false;
    pd[(virt >> 21) & 511] = phys | pte_bits(flags) | PTE_HUGE;
    return true;
}

/* Maps [phys, phys+size) at virt, using 2 MiB pages where alignment allows. */
static void map_range(u64 *pml4, u64 virt, u64 phys, u64 size, u32 flags) {
    u64 end = phys + size;
    while (phys < end) {
        if (!(virt % SIZE_2M) && !(phys % SIZE_2M) && end - phys >= SIZE_2M && map_2m(pml4, virt, phys, flags)) {
            virt += SIZE_2M;
            phys += SIZE_2M;
            continue;
        }
        map_4k(pml4, virt, phys, flags);
        virt += PAGE_SIZE;
        phys += PAGE_SIZE;
    }
}

static void map_kernel_section(const char *start, const char *end, u32 flags) {
    u64 vs = ALIGN_DOWN((u64)start, PAGE_SIZE), ve = ALIGN_UP((u64)end, PAGE_SIZE);
    for (u64 v = vs; v < ve; v += PAGE_SIZE)
        map_4k(kernel_pml4, v, kernel_phys_base + (v - KERNEL_BASE), flags | VMM_GLOBAL);
}

static bool in_hhdm(u32 type) {
    switch (type) {
    case BOOT_MEM_USABLE:
    case BOOT_MEM_BOOTLOADER:
    case BOOT_MEM_KERNEL:
    case BOOT_MEM_BOOT_DATA:
    case BOOT_MEM_ACPI_RECLAIMABLE:
    case BOOT_MEM_ACPI_NVS:
    case BOOT_MEM_FIRMWARE_RUNTIME:
        return true;
    default:
        return false;
    }
}

static void setup_cpu_features(void) {
    u32 a, b, c, d;
    cpuid(0x80000000, 0, &a, &b, &c, &d);
    if (a >= 0x80000001) {
        cpuid(0x80000001, 0, &a, &b, &c, &d);
        if (d & (1u << 20)) {
            wrmsr(MSR_EFER, rdmsr(MSR_EFER) | EFER_NXE);
            nx_enabled = true;
        }
    }
    cpuid(1, 0, &a, &b, &c, &d);
    if (d & (1u << 16)) {   /* PAT: make entry 1 write-combining (default is write-through) */
        u64 pat = rdmsr(MSR_PAT);
        pat = (pat & ~(0xFFULL << 8)) | (0x01ULL << 8);
        wrmsr(MSR_PAT, pat);
        wbinvd();
    }
    if (d & (1u << 13)) write_cr4(read_cr4() | CR4_PGE);   /* global pages */
    /* the kernel faults on read-only pages too: a copy-on-write page it writes gets copied first */
    write_cr0(read_cr0() | CR0_WP);
}

void vmm_init(const struct boot_info *bi) {
    setup_cpu_features();
    kernel_phys_base = bi->kernel_phys;
    kernel_pml4 = new_table();
    kernel_pml4_phys = hhdm_to_phys(kernel_pml4);
    for (unsigned i = 256; i < 512; i++) next_table(kernel_pml4, i, true, false);

    map_kernel_section(__text_start, __text_end, VMM_EXEC);
    map_kernel_section(__rodata_start, __rodata_end, 0);
    map_kernel_section(__data_start, __kernel_end, VMM_WRITE);

    /* HHDM: merge neighbouring RAM-like regions, then map each run */
    const struct boot_mem_region *r = (const struct boot_mem_region *)bi->mem_regions;
    u64 run_base = 0, run_end = 0;
    for (u64 i = 0; i <= bi->mem_region_count; i++) {
        bool last = i == bi->mem_region_count;
        if (!last && !in_hhdm(r[i].type)) continue;
        u64 b = last ? 0 : ALIGN_DOWN(r[i].base, PAGE_SIZE), e = last ? 0 : ALIGN_UP(r[i].base + r[i].length, PAGE_SIZE);
        if (!last && run_end && b <= run_end) {
            run_end = MAX(run_end, e);
            continue;
        }
        if (run_end) map_range(kernel_pml4, HHDM_BASE + run_base, run_base, run_end - run_base, VMM_WRITE | VMM_GLOBAL);
        run_base = b;
        run_end = e;
    }

    if (bi->fb.base_phys) {
        u64 b = ALIGN_DOWN(bi->fb.base_phys, PAGE_SIZE), e = ALIGN_UP(bi->fb.base_phys + bi->fb.size, PAGE_SIZE);
        map_range(kernel_pml4, HHDM_BASE + b, b, e - b, VMM_WRITE | VMM_GLOBAL | VMM_WC);
    }

    write_cr3(kernel_pml4_phys);
}

static u64 *find_pte(u64 virt) {
    u64 *pdpt = next_table(kernel_pml4, (virt >> 39) & 511, false, false);
    u64 *pd = pdpt ? next_table(pdpt, (virt >> 30) & 511, false, false) : NULL;
    u64 *pt = pd ? next_table(pd, (virt >> 21) & 511, false, false) : NULL;
    return pt ? &pt[(virt >> 12) & 511] : NULL;
}

bool vmm_map(u64 virt, u64 phys, u32 flags) {
    if ((virt | phys) % PAGE_SIZE) panic("vmm_map: unaligned %p -> %p", (void *)virt, (void *)phys);
    u64 f = spin_lock(&lock);
    bool ok = map_4k(kernel_pml4, virt, phys, flags);
    invlpg(virt);
    spin_unlock(&lock, f);
    return ok;
}

void vmm_unmap(u64 virt) {
    u64 f = spin_lock(&lock);
    u64 *pte = find_pte(virt);
    if (pte) *pte = 0;
    invlpg(virt);
    spin_unlock(&lock, f);
}

/*
 * Kernel stacks live in their own region, each below an unmapped guard page:
 * running off the end of a stack faults (and becomes a double fault, which has
 * its own IST stack) instead of silently corrupting memory.
 *
 * A freed stack's address range (and the page tables under it) is kept on a list
 * and given to the next stack of the same size, so the region does not grow with
 * every thread ever started. Only if there is no memory for the list entry is the
 * range dropped, as before.
 */
#define STACK_REGION_BASE 0xFFFFB00000000000ULL
static u64 stack_region_next = STACK_REGION_BASE;

struct free_stack {
    u64 top;
    size_t pages;
    struct free_stack *next;
};
static struct free_stack *free_stacks;   /* under `lock` */

u64 vmm_alloc_stack(size_t pages) {
    u64 f = spin_lock(&lock);
    struct free_stack *reuse = NULL;
    for (struct free_stack **p = &free_stacks; *p; p = &(*p)->next)
        if ((*p)->pages == pages) {
            reuse = *p;
            *p = reuse->next;
            break;
        }
    u64 bottom;
    if (reuse) {
        bottom = reuse->top - pages * PAGE_SIZE;
    } else {
        bottom = stack_region_next + PAGE_SIZE;           /* skip the guard page */
        stack_region_next = bottom + pages * PAGE_SIZE;
    }
    spin_unlock(&lock, f);
    kfree(reuse);
    for (size_t i = 0; i < pages; i++) {
        u64 phys = pmm_alloc_page();
        if (!phys) {
            vmm_free_stack(bottom + pages * PAGE_SIZE, pages);   /* frees the pages mapped so far */
            return 0;
        }
        vmm_map(bottom + i * PAGE_SIZE, phys, VMM_WRITE | VMM_GLOBAL);
    }
    return bottom + pages * PAGE_SIZE;                     /* the stack grows down from here */
}

void vmm_free_stack(u64 top, size_t pages) {
    for (size_t i = 1; i <= pages; i++) {
        u64 va = top - i * PAGE_SIZE;
        u64 phys = vmm_translate(va);
        if (phys == VMM_NOT_MAPPED) continue;
        vmm_unmap(va);
        pmm_free_page(phys);
    }
    struct free_stack *n = kmalloc(sizeof *n);
    if (!n) return;   /* the range is not reused */
    n->top = top;
    n->pages = pages;
    u64 f = spin_lock(&lock);
    n->next = free_stacks;
    free_stacks = n;
    spin_unlock(&lock, f);
}

u64 vmm_translate(u64 virt) {
    u64 e = kernel_pml4[(virt >> 39) & 511];
    if (!(e & PTE_PRESENT)) return VMM_NOT_MAPPED;
    u64 *pdpt = phys_to_virt(e & PTE_ADDR);
    e = pdpt[(virt >> 30) & 511];
    if (!(e & PTE_PRESENT)) return VMM_NOT_MAPPED;
    if (e & PTE_HUGE) return (e & PTE_ADDR & ~(GiB - 1)) + (virt & (GiB - 1));
    u64 *pd = phys_to_virt(e & PTE_ADDR);
    e = pd[(virt >> 21) & 511];
    if (!(e & PTE_PRESENT)) return VMM_NOT_MAPPED;
    if (e & PTE_HUGE) return (e & PTE_ADDR & ~(SIZE_2M - 1)) + (virt & (SIZE_2M - 1));
    u64 *pt = phys_to_virt(e & PTE_ADDR);
    e = pt[(virt >> 12) & 511];
    if (!(e & PTE_PRESENT)) return VMM_NOT_MAPPED;
    return (e & PTE_ADDR) + (virt & (PAGE_SIZE - 1));
}

void *vmm_map_mmio(u64 phys, size_t size) {
    u64 b = ALIGN_DOWN(phys, PAGE_SIZE), e = ALIGN_UP(phys + size, PAGE_SIZE);
    u64 f = spin_lock(&lock);
    for (u64 p = b; p < e; p += PAGE_SIZE) {
        if (vmm_translate(HHDM_BASE + p) != VMM_NOT_MAPPED) continue;   /* already in the HHDM */
        map_4k(kernel_pml4, HHDM_BASE + p, p, VMM_WRITE | VMM_GLOBAL | VMM_UC);
        invlpg(HHDM_BASE + p);
    }
    spin_unlock(&lock, f);
    return phys_to_virt(phys);
}

/* ---- process address spaces ---------------------------------------------- */

u64 vmm_kernel_page_table(void) { return kernel_pml4_phys; }

u64 vmm_create_address_space(void) {
    u64 phys = pmm_alloc_page();
    if (!phys) return 0;
    u64 *pml4 = phys_to_virt(phys);
    memset(pml4, 0, PAGE_SIZE / 2);
    /* the kernel half points at the same (preallocated) tables in every address space */
    for (unsigned i = 256; i < 512; i++) pml4[i] = kernel_pml4[i];
    return phys;
}

bool vmm_map_in(u64 page_table, u64 virt, u64 phys, u32 flags) {
    u64 f = spin_lock(&lock);
    bool ok = map_4k(phys_to_virt(page_table), virt, phys, flags);
    if (read_cr3() == page_table) invlpg(virt);
    spin_unlock(&lock, f);
    return ok;
}

u64 vmm_unmap_in(u64 page_table, u64 virt) {
    u64 f = spin_lock(&lock);
    u64 *pml4 = phys_to_virt(page_table);
    u64 *pdpt = next_table(pml4, (virt >> 39) & 511, false, false);
    u64 *pd = pdpt ? next_table(pdpt, (virt >> 30) & 511, false, false) : NULL;
    u64 *pt = pd ? next_table(pd, (virt >> 21) & 511, false, false) : NULL;
    u64 phys = VMM_NOT_MAPPED;
    if (pt && (pt[(virt >> 12) & 511] & PTE_PRESENT)) {
        u64 e = pt[(virt >> 12) & 511];
        phys = e & PTE_DEV ? VMM_NOT_MAPPED : e & PTE_ADDR;   /* a device page has no reference to drop */
        pt[(virt >> 12) & 511] = 0;
        if (read_cr3() == page_table) invlpg(virt);
    }
    spin_unlock(&lock, f);
    return phys;
}

u64 vmm_translate_in(u64 page_table, u64 virt, u64 *pte_out) {
    u64 *pml4 = phys_to_virt(page_table);
    u64 *pdpt = next_table(pml4, (virt >> 39) & 511, false, false);
    u64 *pd = pdpt ? next_table(pdpt, (virt >> 30) & 511, false, false) : NULL;
    u64 *pt = pd ? next_table(pd, (virt >> 21) & 511, false, false) : NULL;
    u64 e = pt ? pt[(virt >> 12) & 511] : 0;
    if (pte_out) *pte_out = e;
    if (!(e & PTE_PRESENT)) return VMM_NOT_MAPPED;
    return (e & PTE_ADDR) + (virt & (PAGE_SIZE - 1));
}

u64 vmm_next_mapped_in(u64 page_table, u64 virt, u64 end) {
    u64 *pml4 = phys_to_virt(page_table);
    while (virt < end) {   /* an absent table skips its whole span: 512 GiB, 1 GiB or 2 MiB */
        u64 *pdpt = next_table(pml4, (virt >> 39) & 511, false, false);
        if (!pdpt) {
            virt = ALIGN_DOWN(virt, 512 * GiB) + 512 * GiB;
            continue;
        }
        u64 *pd = next_table(pdpt, (virt >> 30) & 511, false, false);
        if (!pd) {
            virt = ALIGN_DOWN(virt, GiB) + GiB;
            continue;
        }
        u64 *pt = next_table(pd, (virt >> 21) & 511, false, false);
        u64 stop = MIN(end, ALIGN_DOWN(virt, SIZE_2M) + SIZE_2M);
        for (; pt && virt < stop; virt += PAGE_SIZE)
            if (pt[(virt >> 12) & 511] & PTE_PRESENT) return virt;
        virt = stop;
    }
    return end;
}

void vmm_destroy_address_space(u64 page_table) {
    if (page_table == kernel_pml4_phys) panic("vmm: refusing to destroy the kernel address space");
    if (read_cr3() == page_table) panic("vmm: destroying the active address space");
    u64 *pml4 = phys_to_virt(page_table);
    for (unsigned i = 0; i < 256; i++) {               /* user half only */
        if (!(pml4[i] & PTE_PRESENT)) continue;
        u64 *pdpt = phys_to_virt(pml4[i] & PTE_ADDR);
        for (unsigned j = 0; j < 512; j++) {
            if (!(pdpt[j] & PTE_PRESENT)) continue;
            u64 *pd = phys_to_virt(pdpt[j] & PTE_ADDR);
            for (unsigned k = 0; k < 512; k++) {
                if (!(pd[k] & PTE_PRESENT)) continue;
                u64 *pt = phys_to_virt(pd[k] & PTE_ADDR);
                for (unsigned l = 0; l < 512; l++)
                    if ((pt[l] & (PTE_PRESENT | PTE_DEV)) == PTE_PRESENT) pmm_page_put(pt[l] & PTE_ADDR);   /* may be shared */
                pmm_free_page(pd[k] & PTE_ADDR);
            }
            pmm_free_page(pdpt[j] & PTE_ADDR);
        }
        pmm_free_page(pml4[i] & PTE_ADDR);
    }
    pmm_free_page(page_table);
}
