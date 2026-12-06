/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 The OpalineOS authors */
/*
 * User address spaces: areas (VMAs), demand paging, copy-on-write, shared
 * memory objects, and mmap/munmap/mprotect/mremap/msync/brk. See
 * opaline/uvm.h for the layout and the rules.
 *
 * References: every present page-table entry of a user page holds one
 * reference to the physical page; a memory object holds one more for each of
 * its pages. A private page with more than one reference (another address
 * space's, or a file's page cache) is shared copy-on-write and is mapped
 * read-only.
 *
 * Locks: mm->lock, then memobj->lock, then the file system's own lock. The
 * kernel never touches user memory while holding them; it reaches pages
 * through the direct map instead.
 */
#include <opaline/errno.h>
#include <opaline/mm.h>
#include <opaline/string.h>
#include <opaline/uvm.h>
#include <opaline/vfs.h>

#define PTE_WRITE (1ULL << 1)
#define PTE_USER  (1ULL << 2)
#define PTE_NX    (1ULL << 63)
#define PTE_PWT   (1ULL << 3)    /* write-combining (PAT entry 1) */
#define PTE_DEV   (1ULL << 9)    /* vmm.c's VMM_DEVICE */

/* Page-table flags for an area: PROT_NONE pages stay mapped for the kernel but not for the program. */
static u32 vmm_flags(u32 prot) {
    if (!(prot & (PROT_READ | PROT_WRITE | PROT_EXEC))) return 0;
    return VMM_USER | (prot & PROT_WRITE ? VMM_WRITE : 0) | (prot & PROT_EXEC ? VMM_EXEC : 0);
}

/* The same flags, back from a page-table entry. */
static u32 pte_flags(u64 pte) {
    return (pte & PTE_USER ? VMM_USER : 0) | (pte & PTE_WRITE ? VMM_WRITE : 0) | (pte & PTE_PWT ? VMM_WC : 0) |
           (pte & PTE_DEV ? VMM_DEVICE : 0) |
           (!(pte & PTE_NX) || !vmm_nx_enabled() ? VMM_EXEC : 0);
}

/* ---- memory objects (shared mappings, file page caches) --------------------------------- */

static struct mutex files_lock;   /* the link vnode->memobj */

static struct memobj *memobj_new(struct vnode *file) {
    struct memobj *obj = kcalloc(1, sizeof *obj);
    if (!obj) return NULL;
    obj->refs = 1;
    if (file) {
        vnode_ref(file);
        obj->file = file;
    }
    return obj;
}

/* The page cache of a file, created on its first mapping. */
static struct memobj *file_memobj(struct vnode *file) {
    mutex_lock(&files_lock);
    struct memobj *obj = file->memobj;
    if (obj) __atomic_add_fetch(&obj->refs, 1, __ATOMIC_ACQ_REL);
    else if ((obj = memobj_new(file))) file->memobj = obj;
    mutex_unlock(&files_lock);
    return obj;
}

/* pages[] entries: the physical address of the page, and PAGE_DIRTY if a shared mapping may have
   written it (the page was mapped writable): only those are written back. Shared pages of a file are
   mapped read-only at first; the first write faults and marks the page (ensure_page). The mark stays
   until the last shared mapping is gone (without a reverse map, a writable page-table entry of
   another address space cannot be found and write-protected again after a sync). */
#define PAGE_DIRTY 1ULL
#define page_of(obj, i) ((obj)->pages[i] & ~(u64)(PAGE_SIZE - 1))

/* The page at `index`, loaded (zero, or read from the file) if needed. obj->lock held. 0: no
   memory, or (*past_end set) a page of a file past its end, which the cache does not hold: the
   index array grows only up to the file's size, never to an offset a mapping asked for. */
static u64 memobj_page(struct memobj *obj, u64 index, bool *past_end) {
    *past_end = false;
    if (obj->bounded && index >= ALIGN_UP(obj->size, PAGE_SIZE) / PAGE_SIZE) {   /* past the end: nothing is kept there */
        *past_end = true;
        return 0;
    }
    if (index >= obj->count) {
        u64 count = MAX(index + 1, MAX(obj->count * 2, 16));
        if (obj->bounded) count = MIN(count, ALIGN_UP(obj->size, PAGE_SIZE) / PAGE_SIZE);   /* the array never outgrows the size */
        if (obj->file && obj->file->ops->stat) {
            struct vnode_stat st;
            u64 limit = obj->file->ops->stat(obj->file, &st) == 0 ? ALIGN_UP(st.size, PAGE_SIZE) / PAGE_SIZE : 0;
            if (index >= limit) {
                *past_end = true;
                return 0;
            }
            count = MIN(count, limit);
        }
        u64 *pages = krealloc(obj->pages, count * sizeof *pages);
        if (!pages) return 0;
        memset(pages + obj->count, 0, (count - obj->count) * sizeof *pages);
        obj->pages = pages;
        obj->count = count;
    }
    if (obj->pages[index]) return page_of(obj, index);
    u64 phys = pmm_alloc_page();
    if (!phys) return 0;
    memset(phys_to_virt(phys), 0, PAGE_SIZE);
    if (obj->file && obj->file->ops->read)
        obj->file->ops->read(obj->file, index * PAGE_SIZE, phys_to_virt(phys), PAGE_SIZE);   /* past the end: zero */
    obj->pages[index] = phys;
    return phys;
}

/* obj->lock held: a truncate or write() cannot come between the size and the pages */
static void memobj_sync_locked(struct memobj *obj) {
    if (!obj->file || !obj->writable || !obj->file->ops->write || !obj->file->ops->stat) return;
    struct vnode_stat st;
    if (obj->file->ops->stat(obj->file, &st) == 0) {
        /* the pages a shared mapping may have changed, never past the end */
        for (u64 i = 0; i < obj->count && i * PAGE_SIZE < st.size; i++)
            if (obj->pages[i] & PAGE_DIRTY)
                obj->file->ops->write(obj->file, i * PAGE_SIZE, phys_to_virt(page_of(obj, i)),
                                      MIN(PAGE_SIZE, st.size - i * PAGE_SIZE));
    }
}

void memobj_sync(struct memobj *obj) {
    mutex_lock(&obj->lock);
    memobj_sync_locked(obj);
    mutex_unlock(&obj->lock);
}

/* A shared area of obj is gone: the last one writes the pages back, and the cache stops being
   writable, so later syncs do not rewrite pages private faults loaded and read() stops overlaying. */
static void memobj_unshare(struct memobj *obj) {
    mutex_lock(&obj->lock);
    if (__atomic_sub_fetch(&obj->shared_refs, 1, __ATOMIC_ACQ_REL) == 0) {
        memobj_sync_locked(obj);
        obj->writable = false;
        for (u64 i = 0; i < obj->count; i++) obj->pages[i] &= ~PAGE_DIRTY;   /* no writable mapping is left */
    }
    mutex_unlock(&obj->lock);
}

void memobj_read(struct memobj *obj, u64 offset, void *buf, u64 len) {
    /* as if memobj_sync had run first, but only for these pages: O(len), not O(cached pages) */
    if (!obj->file || !obj->writable || !obj->file->ops->write || !obj->file->ops->stat) return;
    for (u64 at = offset; at < offset + len;) {
        u64 index = at / PAGE_SIZE, in_page = at % PAGE_SIZE, n = MIN(PAGE_SIZE - in_page, offset + len - at);
        mutex_lock(&obj->lock);
        u64 phys = index < obj->count ? page_of(obj, index) : 0;
        mutex_unlock(&obj->lock);
        /* copied unlocked: buf may be user memory; the page stays while the caller holds obj */
        if (phys) memcpy((u8 *)buf + (at - offset), (const u8 *)phys_to_virt(phys) + in_page, n);
        at += n;
    }
}

i64 memobj_write(struct memobj *obj, u64 offset, const void *data, u64 len) {
    mutex_lock(&obj->lock);
    i64 r = obj->file->ops->write(obj->file, offset, data, len);
    for (u64 at = offset; r > 0 && at < offset + (u64)r;) {   /* the mappings see it */
        u64 index = at / PAGE_SIZE, in_page = at % PAGE_SIZE, n = MIN(PAGE_SIZE - in_page, offset + (u64)r - at);
        if (index < obj->count && obj->pages[index])
            memcpy((u8 *)phys_to_virt(page_of(obj, index)) + in_page, (const u8 *)data + (at - offset), n);
        at += n;
    }
    mutex_unlock(&obj->lock);
    return r;
}

void memobj_ref(struct memobj *obj) { __atomic_add_fetch(&obj->refs, 1, __ATOMIC_ACQ_REL); }

struct memobj *memobj_new_anon(u64 size) {
    if (size > MEMOBJ_ANON_MAX) return NULL;
    struct memobj *obj = memobj_new(NULL);
    if (!obj) return NULL;
    obj->bounded = true;
    obj->size = size;
    return obj;
}

struct memobj *memobj_new_device(u64 phys, u64 size) {
    struct memobj *obj = memobj_new(NULL);
    if (!obj) return NULL;
    obj->bounded = true;
    obj->size = size;
    obj->devphys = phys;
    obj->writable = true;
    return obj;
}

/* The pages are the object's own: a read or write goes through the same pages a mapping shows. A write past
   the end makes the object longer (up to MEMOBJ_ANON_MAX), as it does a file. buf is kernel memory. */
i64 memobj_anon_rw(struct memobj *obj, u64 offset, void *buf, u64 len, bool write) {
    i64 done = 0;
    mutex_lock(&obj->lock);
    if (write) {
        if (offset > MEMOBJ_ANON_MAX || len > MEMOBJ_ANON_MAX - offset) {
            mutex_unlock(&obj->lock);
            return -EFBIG;
        }
        if (offset + len > obj->size) obj->size = offset + len;
    } else {
        len = offset >= obj->size ? 0 : MIN(len, obj->size - offset);
    }
    while ((u64)done < len) {
        u64 at = offset + (u64)done, in_page = at % PAGE_SIZE, n = MIN(PAGE_SIZE - in_page, len - (u64)done);
        bool past_end;
        u64 phys = memobj_page(obj, at / PAGE_SIZE, &past_end);
        if (!phys) {
            if (!done) done = -ENOMEM;
            break;
        }
        if (write) memcpy((u8 *)phys_to_virt(phys) + in_page, (u8 *)buf + done, n);
        else memcpy((u8 *)buf + done, (const u8 *)phys_to_virt(phys) + in_page, n);
        done += (i64)n;
    }
    mutex_unlock(&obj->lock);
    return done;
}

/* Sets the size. What lies past a smaller one is gone: a page nobody maps is freed, one that is mapped
   is zeroed (the mapping keeps it; Linux would send SIGBUS there). */
int memobj_anon_resize(struct memobj *obj, u64 size) {
    if (size > MEMOBJ_ANON_MAX) return -EFBIG;
    mutex_lock(&obj->lock);
    u64 old = obj->size;
    obj->size = size;
    if (size < old) {
        u64 first = size / PAGE_SIZE;
        for (u64 i = first; i < obj->count; i++) {
            if (!obj->pages[i]) continue;
            u64 phys = page_of(obj, i), from = i == first ? size % PAGE_SIZE : 0;
            if (from == 0 && pmm_page_refs(phys) == 1) {
                pmm_page_put(phys);
                obj->pages[i] = 0;
            } else {
                memset((u8 *)phys_to_virt(phys) + from, 0, PAGE_SIZE - from);
            }
        }
    }
    mutex_unlock(&obj->lock);
    return 0;
}

static void zero_past(struct memobj *obj, u64 size) {
    for (u64 i = size / PAGE_SIZE; i < obj->count; i++) {
        u64 from = i == size / PAGE_SIZE ? size % PAGE_SIZE : 0;
        if (obj->pages[i]) memset((u8 *)phys_to_virt(page_of(obj, i)) + from, 0, PAGE_SIZE - from);
    }
}

int memobj_truncate(struct memobj *obj, u64 size) {
    mutex_lock(&obj->lock);
    int r = obj->file->ops->truncate(obj->file, size);
    if (r == 0) zero_past(obj, size);
    mutex_unlock(&obj->lock);
    return r;
}

void memobj_put(struct memobj *obj) {
    if (obj->file) mutex_lock(&files_lock);   /* nobody may find it while it goes */
    bool last = __atomic_sub_fetch(&obj->refs, 1, __ATOMIC_ACQ_REL) == 0;
    if (last && obj->file) obj->file->memobj = NULL;
    if (obj->file) mutex_unlock(&files_lock);
    if (!last) return;
    memobj_sync(obj);
    for (u64 i = 0; i < obj->count; i++)
        if (obj->pages[i]) pmm_page_put(page_of(obj, i));
    vnode_put(obj->file);
    kfree(obj->pages);
    kfree(obj);
}

struct memobj *vnode_memobj_get(struct vnode *v) {
    if (!__atomic_load_n(&v->memobj, __ATOMIC_ACQUIRE)) return NULL;   /* no shared mapping: skip the lock */
    mutex_lock(&files_lock);   /* memobj_put clears the link under it before the object goes */
    struct memobj *obj = v->memobj;
    if (obj) __atomic_add_fetch(&obj->refs, 1, __ATOMIC_ACQ_REL);
    mutex_unlock(&files_lock);
    return obj;
}

/* ---- areas ------------------------------------------------------------------------------ */

static struct vma *find_vma(struct mm *mm, u64 addr) {
    for (struct vma *v = mm->vmas; v && v->start <= addr; v = v->next)
        if (addr < v->end) return v;
    return NULL;
}

static void insert_vma(struct mm *mm, struct vma *n) {
    struct vma **p = &mm->vmas;
    while (*p && (*p)->start < n->start) p = &(*p)->next;
    n->next = *p;
    *p = n;
}

static void unlink_vma(struct mm *mm, struct vma *v) {
    for (struct vma **p = &mm->vmas; *p; p = &(*p)->next)
        if (*p == v) {
            *p = v->next;
            return;
        }
}

static void hold_vma(struct vma *v) {
    if (v->file) vnode_ref(v->file);
    if (v->obj) {
        __atomic_add_fetch(&v->obj->refs, 1, __ATOMIC_ACQ_REL);
        /* never from 0: the area copied still holds one, so this needs no lock */
        __atomic_add_fetch(&v->obj->shared_refs, 1, __ATOMIC_ACQ_REL);
    }
    if (v->cache) __atomic_add_fetch(&v->cache->refs, 1, __ATOMIC_ACQ_REL);
}

static void free_vma(struct vma *v) {
    vnode_put(v->file);
    if (v->obj) {
        memobj_unshare(v->obj);
        memobj_put(v->obj);
    }
    if (v->cache) memobj_put(v->cache);
    kfree(v);
}

/* Splits v at `at` (start < at < end); the second half follows v in the list. */
static bool split_vma(struct vma *v, u64 at) {
    struct vma *n = kmalloc(sizeof *n);
    if (!n) return false;
    *n = *v;
    n->start = at;
    n->offset = v->offset + (at - v->start);
    hold_vma(n);
    v->end = at;
    v->next = n;
    return true;
}

/* The present pages of [start, end): untouched spans (a whole reservation) cost nothing. */
#define for_each_mapped(mm, a, start, end)                                        \
    for (u64 a = vmm_next_mapped_in((mm)->page_table, (start), (end)); a < (end); \
         a = vmm_next_mapped_in((mm)->page_table, a + PAGE_SIZE, (end)))

/* Drops the pages of [start, end) from the page table. */
static void release_pages(struct mm *mm, u64 start, u64 end) {
    for_each_mapped(mm, a, start, end) {
        u64 phys = vmm_unmap_in(mm->page_table, a);
        if (phys != VMM_NOT_MAPPED) pmm_page_put(phys);
    }
}

/* Page-table flags of area v at protection `prot`: device memory is write-combining and has no counts. */
static u32 vma_flags(const struct vma *v, u32 prot) {
    u32 f = vmm_flags(prot);
    if (v->obj && v->obj->devphys) f |= VMM_WC | VMM_DEVICE;
    return f;
}

/*
 * Makes sure the page at `page` of area v is present (and, for `write`, private to this
 * address space); returns its physical address, 0 if out of memory. mm->lock held.
 */
static u64 ensure_page(struct mm *mm, struct vma *v, u64 page, bool write) {
    u64 pte, phys = vmm_translate_in(mm->page_table, page, &pte);
    if (phys != VMM_NOT_MAPPED) {
        phys = ALIGN_DOWN(phys, PAGE_SIZE);
        if (v->obj) {
            if (write && !(pte & PTE_WRITE)) {   /* a file's shared page, read-only until now: dirty */
                u64 index = (v->offset + (page - v->start)) / PAGE_SIZE;
                mutex_lock(&v->obj->lock);
                if (index < v->obj->count && page_of(v->obj, index) == phys) v->obj->pages[index] |= PAGE_DIRTY;
                mutex_unlock(&v->obj->lock);
                if (v->prot & PROT_WRITE) vmm_map_in(mm->page_table, page, phys, vma_flags(v, v->prot));
            }
            return phys;
        }
        if (!write) return phys;
        if (pmm_page_refs(phys) > 1) {   /* copy-on-write: this address space gets its own copy */
            u64 copy = pmm_alloc_page();
            if (!copy) return 0;
            if (v->cache) mutex_lock(&v->cache->lock);   /* a cached page: write() or truncate must not tear the copy */
            memcpy(phys_to_virt(copy), phys_to_virt(phys), PAGE_SIZE);
            if (v->cache) mutex_unlock(&v->cache->lock);
            if (!vmm_map_in(mm->page_table, page, copy, vmm_flags(v->prot))) {
                pmm_free_page(copy);
                return 0;
            }
            pmm_page_put(phys);
            return copy;
        }
        if (!(pte & PTE_WRITE) && (v->prot & PROT_WRITE))   /* the other copy is gone: writable again */
            vmm_map_in(mm->page_table, page, phys, vmm_flags(v->prot));
        return phys;
    }
    u32 flags = vmm_flags(v->prot);
    if (v->obj && v->obj->devphys) {   /* device memory: the page is at a fixed place and has no reference to take */
        u64 index = (v->offset + (page - v->start)) / PAGE_SIZE;
        if (index >= ALIGN_UP(v->obj->size, PAGE_SIZE) / PAGE_SIZE) return 0;
        phys = v->obj->devphys + index * PAGE_SIZE;
        return vmm_map_in(mm->page_table, page, phys, vma_flags(v, v->prot)) ? phys : 0;
    }
    if (v->obj) {
        u64 index = (v->offset + (page - v->start)) / PAGE_SIZE;
        bool past_end;
        mutex_lock(&v->obj->lock);
        phys = memobj_page(v->obj, index, &past_end);
        if (phys && !pmm_page_ref(phys)) phys = 0;   /* the page-table entry's reference (fails if mapped too often) */
        if (phys && v->obj->file) {
            /* a file's page is writable only once written, so a sync writes back only what changed */
            if (write) v->obj->pages[index] |= PAGE_DIRTY;
            else flags &= ~(u32)VMM_WRITE;
        }
        mutex_unlock(&v->obj->lock);
        if (past_end && (phys = pmm_alloc_page())) {
            /* past the end of the file (Linux sends SIGBUS): a zero page of this mapping only, never
               written back, as a sync never writes past the end */
            memset(phys_to_virt(phys), 0, PAGE_SIZE);
        }
        if (!phys) return 0;
    } else if (v->cache) {
        /* the file's cached page, read-only: the cache's own reference keeps it copy-on-write, so the
           first write copies it. A write now, or a page mapped too often, gets its own copy at once. */
        struct memobj *obj = v->cache;
        u64 index = (v->offset + (page - v->start)) / PAGE_SIZE;
        mutex_lock(&obj->lock);
        bool past_end;
        u64 cached = memobj_page(obj, index, &past_end);
        phys = 0;
        if (cached && !write && pmm_page_ref(cached)) {
            phys = cached;
            flags &= ~(u32)VMM_WRITE;
        } else if ((phys = pmm_alloc_page())) {
            if (cached) {
                memcpy(phys_to_virt(phys), phys_to_virt(cached), PAGE_SIZE);
            } else {   /* past the end of the file, or no memory for the cache's list: a private page, from the file */
                memset(phys_to_virt(phys), 0, PAGE_SIZE);
                if (obj->file && obj->file->ops->read)
                    obj->file->ops->read(obj->file, index * PAGE_SIZE, phys_to_virt(phys), PAGE_SIZE);
            }
        }
        mutex_unlock(&obj->lock);
        if (!phys) return 0;
    } else {
        phys = pmm_alloc_page();   /* anonymous: zero */
        if (!phys) return 0;
        memset(phys_to_virt(phys), 0, PAGE_SIZE);
    }
    if (!vmm_map_in(mm->page_table, page, phys, flags)) {
        pmm_page_put(phys);
        return 0;
    }
    return phys;
}

/* ---- creation and destruction ---------------------------------------------------------- */

struct mm *mm_create(void) {
    struct mm *mm = kcalloc(1, sizeof *mm);
    if (!mm) return NULL;
    mm->page_table = vmm_create_address_space();
    if (!mm->page_table) {
        kfree(mm);
        return NULL;
    }
    mm->refs = 1;
    return mm;
}

void mm_get(struct mm *mm) { __atomic_add_fetch(&mm->refs, 1, __ATOMIC_ACQ_REL); }

void mm_put(struct mm *mm) {
    if (!mm || __atomic_sub_fetch(&mm->refs, 1, __ATOMIC_ACQ_REL) > 0) return;
    while (mm->vmas) {
        struct vma *v = mm->vmas;
        mm->vmas = v->next;
        free_vma(v);
    }
    vmm_destroy_address_space(mm->page_table);   /* drops every page reference and frees the tables */
    kfree(mm);
}

struct mm *mm_fork(struct mm *src) {
    struct mm *mm = mm_create();
    if (!mm) return NULL;
    mutex_lock(&src->lock);
    mm->brk_start = src->brk_start;
    mm->brk = src->brk;
    struct vma **tail = &mm->vmas;
    bool ok = true;
    for (struct vma *v = src->vmas; v && ok; v = v->next) {
        struct vma *n = kmalloc(sizeof *n);
        if (!n) {
            ok = false;
            break;
        }
        *n = *v;
        n->next = NULL;
        hold_vma(n);
        *tail = n;
        tail = &n->next;
        if (v->obj) continue;   /* shared: the child finds the same pages when it touches them */
        /* private: both sides keep the pages read-only until one of them writes */
        u32 flags = vmm_flags(v->prot) & ~(u32)VMM_WRITE;
        for_each_mapped(src, a, v->start, v->end) {
            u64 pte, phys = vmm_translate_in(src->page_table, a, &pte);
            if (phys == VMM_NOT_MAPPED) continue;
            phys = ALIGN_DOWN(phys, PAGE_SIZE);
            if (!pmm_page_ref(phys)) {   /* shared too often already */
                ok = false;
                break;
            }
            if (!vmm_map_in(mm->page_table, a, phys, flags)) {
                pmm_page_put(phys);
                ok = false;
                break;
            }
            if (pte & PTE_WRITE) vmm_map_in(src->page_table, a, phys, flags);
        }
    }
    mutex_unlock(&src->lock);
    if (!ok) {
        mm_put(mm);
        return NULL;
    }
    return mm;
}

/* ---- mmap and friends ------------------------------------------------------------------- */

static bool range_free(struct mm *mm, u64 start, u64 end) {
    for (struct vma *v = mm->vmas; v && v->start < end; v = v->next)
        if (v->end > start) return false;
    return true;
}

/* Highest free range of `len` bytes below MMAP_TOP. */
static u64 find_free(struct mm *mm, u64 len) {
    u64 best = 0, prev_end = MAX(USER_LOAD_MIN, ALIGN_UP(mm->brk, PAGE_SIZE) + 64 * MiB);
    for (struct vma *v = mm->vmas;; v = v->next) {
        u64 gap_end = v ? MIN(v->start, MMAP_TOP) : MMAP_TOP;
        if (gap_end > prev_end && gap_end - prev_end >= len) best = gap_end - len;
        if (!v || v->start >= MMAP_TOP) break;
        prev_end = MAX(prev_end, v->end);
    }
    return best;
}

/* Removes [start, end) from the area list and drops its pages. Lock held. */
static int unmap_locked(struct mm *mm, u64 start, u64 end) {
    for (struct vma **p = &mm->vmas; *p;) {
        struct vma *v = *p;
        if (v->end <= start) {
            p = &v->next;
            continue;
        }
        if (v->start >= end) break;
        if (v->start < start) {   /* keep the part below */
            if (!split_vma(v, start)) return -ENOMEM;
            p = &v->next;
            continue;
        }
        if (v->end > end && !split_vma(v, end)) return -ENOMEM;
        release_pages(mm, v->start, v->end);
        *p = v->next;
        free_vma(v);
    }
    return 0;
}

i64 mm_map(struct mm *mm, u64 addr, u64 len, u32 prot, u32 flags, struct vnode *file, u64 offset, bool may_write) {
    if (!len || len > USER_TOP) return -EINVAL;
    if (offset % PAGE_SIZE) return -EINVAL;
    u32 type = flags & MAP_SHARED_VALIDATE;
    if (type != MAP_SHARED && type != MAP_PRIVATE && type != MAP_SHARED_VALIDATE) return -EINVAL;
    bool shared = type != MAP_PRIVATE;
    if (shared && file && !may_write && (prot & PROT_WRITE)) return -EACCES;
    len = ALIGN_UP(len, PAGE_SIZE);
    bool fixed = flags & (MAP_FIXED | MAP_FIXED_NOREPLACE);
    if (fixed && (addr % PAGE_SIZE || addr < USER_LOAD_MIN || addr + len > USER_STACK_TOP || addr + len < addr))
        return (flags & MAP_FIXED) ? -EINVAL : -ENOMEM;

    struct vma *v = kcalloc(1, sizeof *v);
    if (!v) return -ENOMEM;
    v->prot = prot & (PROT_READ | PROT_WRITE | PROT_EXEC);
    v->kind = VMA_NORMAL;
    v->offset = offset;
    v->may_write = !shared || !file || may_write;
    if (shared) {
        int err = 0;
        if (file && file->ops->mmap) err = file->ops->mmap(file, offset, len, true, &v->obj);
        else v->obj = file ? file_memobj(file) : memobj_new(NULL);
        if (!err && !v->obj) err = -ENOMEM;
        if (err) {
            kfree(v);
            return err;
        }
        /* under the lock: a last shared munmap running now must not clear it after we set it */
        mutex_lock(&v->obj->lock);
        __atomic_add_fetch(&v->obj->shared_refs, 1, __ATOMIC_ACQ_REL);
        if (prot & PROT_WRITE) v->obj->writable = true;
        mutex_unlock(&v->obj->lock);
        if (!file) v->offset = 0;
    } else if (file && file->ops->mmap) {   /* a private mapping of a memory file: copy-on-write of its pages */
        int err = file->ops->mmap(file, offset, len, false, &v->cache);
        if (err) {
            kfree(v);
            return err;
        }
    } else if (file) {
        vnode_ref(file);
        v->file = file;
        v->cache = file_memobj(file);   /* not writable: a private mapping never writes it back */
        if (!v->cache) {
            free_vma(v);
            return -ENOMEM;
        }
    }

    mutex_lock(&mm->lock);
    int err = 0;
    if (fixed) {
        if (!range_free(mm, addr, addr + len)) {
            if (flags & MAP_FIXED_NOREPLACE) err = -EEXIST;
            else err = unmap_locked(mm, addr, addr + len);
        }
    } else {
        addr = ALIGN_DOWN(addr, PAGE_SIZE);
        if (!addr || addr < USER_LOAD_MIN || addr + len > MMAP_TOP || addr + len < addr || !range_free(mm, addr, addr + len))
            addr = find_free(mm, len);
        if (!addr) err = -ENOMEM;
    }
    if (err) {
        mutex_unlock(&mm->lock);
        free_vma(v);
        return err;
    }
    v->start = addr;
    v->end = addr + len;
    insert_vma(mm, v);
    mutex_unlock(&mm->lock);
    return (i64)addr;
}

int mm_unmap(struct mm *mm, u64 addr, u64 len) {
    if (addr % PAGE_SIZE || !len || addr >= USER_TOP || addr + len > USER_TOP || addr + len < addr) return -EINVAL;
    mutex_lock(&mm->lock);
    int r = unmap_locked(mm, addr, addr + ALIGN_UP(len, PAGE_SIZE));
    mutex_unlock(&mm->lock);
    return r;
}

/* True if every page of [start, end) belongs to some area. Lock held. */
static bool range_mapped(struct mm *mm, u64 start, u64 end) {
    u64 at = start;
    for (struct vma *v = mm->vmas; v && at < end; v = v->next) {
        if (v->end <= at) continue;
        if (v->start > at) break;
        at = v->end;
    }
    return at >= end;
}

int mm_protect(struct mm *mm, u64 addr, u64 len, u32 prot) {
    if (addr % PAGE_SIZE || addr + len < addr || addr + len > USER_TOP) return -EINVAL;
    u64 end = addr + ALIGN_UP(len, PAGE_SIZE);
    prot &= PROT_READ | PROT_WRITE | PROT_EXEC;
    mutex_lock(&mm->lock);
    if (!range_mapped(mm, addr, end)) {
        mutex_unlock(&mm->lock);
        return -ENOMEM;
    }
    /* a shared file area may only become writable if its file was opened for writing */
    for (struct vma *v = mm->vmas; v && v->start < end; v = v->next)
        if (v->end > addr && (prot & PROT_WRITE) && !v->may_write) {
            mutex_unlock(&mm->lock);
            return -EACCES;
        }
    int r = 0;
    for (struct vma *v = mm->vmas; v && v->start < end; v = v->next) {
        if (v->end <= addr) continue;
        if (v->start < addr) {
            if (!split_vma(v, addr)) {
                r = -ENOMEM;
                break;
            }
            continue;   /* the next iteration handles the second half */
        }
        if (v->end > end && !split_vma(v, end)) {
            r = -ENOMEM;
            break;
        }
        v->prot = prot;
        if (v->obj && (prot & PROT_WRITE)) {
            mutex_lock(&v->obj->lock);   /* see mm_map */
            v->obj->writable = true;
            mutex_unlock(&v->obj->lock);
        }
        for_each_mapped(mm, a, v->start, v->end) {
            u64 pte, phys = vmm_translate_in(mm->page_table, a, &pte);
            if (phys == VMM_NOT_MAPPED) continue;
            u32 flags = vma_flags(v, prot);
            if (!v->obj && pmm_page_refs(ALIGN_DOWN(phys, PAGE_SIZE)) > 1) flags &= ~(u32)VMM_WRITE;   /* still COW */
            if (v->obj && v->obj->file && !(pte & PTE_WRITE)) flags &= ~(u32)VMM_WRITE;   /* not dirty yet */
            vmm_map_in(mm->page_table, a, ALIGN_DOWN(phys, PAGE_SIZE), flags);
        }
    }
    mutex_unlock(&mm->lock);
    return r;
}

u64 mm_brk(struct mm *mm, u64 addr) {
    mutex_lock(&mm->lock);
    u64 result = mm->brk;
    if (addr >= mm->brk_start && addr < MMAP_TOP) {
        u64 old_end = ALIGN_UP(mm->brk, PAGE_SIZE), new_end = ALIGN_UP(addr, PAGE_SIZE);
        bool ok = true;
        /* The heap may be in pieces (mprotect splits it); every piece is VMA_HEAP. Areas mapped over
           the old heap range (MAP_FIXED) are not: brk never touches them. */
        if (new_end > old_end) {
            struct vma *heap = old_end > mm->brk_start ? find_vma(mm, old_end - 1) : NULL;   /* ends at the break */
            /* only a read-write piece grows: one mprotected otherwise must not lend its protection */
            if (heap && (heap->kind != VMA_HEAP || heap->prot != (PROT_READ | PROT_WRITE))) heap = NULL;
            ok = range_free(mm, old_end, new_end);
            if (ok && heap) {
                heap->end = new_end;
            } else if (ok) {   /* no read-write heap below the break (none yet, unmapped, mprotected): a new piece */
                heap = kcalloc(1, sizeof *heap);
                ok = heap != NULL;
                if (ok) {
                    heap->start = old_end;
                    heap->end = new_end;
                    heap->prot = PROT_READ | PROT_WRITE;
                    heap->kind = VMA_HEAP;
                    heap->may_write = true;
                    insert_vma(mm, heap);
                }
            }
        } else if (new_end < old_end) {   /* the heap pieces above the new break go */
            for (struct vma **p = &mm->vmas; *p && (*p)->start < old_end;) {
                struct vma *v = *p;
                if (v->end <= new_end || v->kind != VMA_HEAP) {
                    p = &v->next;
                    continue;
                }
                if (v->start < new_end) {   /* keep the part below (the first piece: nothing changed yet) */
                    if (!split_vma(v, new_end)) {
                        ok = false;
                        break;
                    }
                    p = &v->next;
                    continue;
                }
                release_pages(mm, v->start, v->end);
                *p = v->next;
                free_vma(v);
            }
        }
        if (ok) result = mm->brk = addr;
    }
    mutex_unlock(&mm->lock);
    return result;
}

i64 mm_remap(struct mm *mm, u64 old, u64 old_len, u64 new_len, u32 flags, u64 new_addr) {
    if (old % PAGE_SIZE || !new_len || !old_len || (flags & ~(u32)(MREMAP_MAYMOVE | MREMAP_FIXED))) return -EINVAL;
    if ((flags & MREMAP_FIXED) && !(flags & MREMAP_MAYMOVE)) return -EINVAL;
    old_len = ALIGN_UP(old_len, PAGE_SIZE);
    new_len = ALIGN_UP(new_len, PAGE_SIZE);
    if (old + old_len < old || old + old_len > USER_TOP || new_len > USER_TOP) return -EINVAL;
    bool fixed = flags & MREMAP_FIXED;
    if (fixed && (new_addr % PAGE_SIZE || new_addr < USER_LOAD_MIN || new_addr + new_len > MMAP_TOP ||
                  (new_addr < old + old_len && new_addr + new_len > old)))
        return -EINVAL;

    mutex_lock(&mm->lock);
    i64 result;
    struct vma *v = find_vma(mm, old);
    if (!v || old + old_len > v->end) {   /* the old range must be one area */
        result = -EFAULT;
        goto out;
    }
    if (!fixed && new_len <= old_len) {   /* shrinking in place */
        result = unmap_locked(mm, old + new_len, old + old_len);
        if (result == 0) result = (i64)old;
        goto out;
    }
    if (!fixed && old + old_len == v->end && old + new_len <= MMAP_TOP && range_free(mm, v->end, old + new_len)) {
        v->end = old + new_len;   /* growing in place */
        if (v->kind == VMA_HEAP) v->kind = VMA_NORMAL;
        result = (i64)old;
        goto out;
    }
    if (!(flags & MREMAP_MAYMOVE)) {
        result = -ENOMEM;
        goto out;
    }
    u64 dest = new_addr;
    if (fixed) {
        result = unmap_locked(mm, dest, dest + new_len);
        if (result < 0) goto out;
    } else if (!(dest = find_free(mm, new_len))) {
        result = -ENOMEM;
        goto out;
    }
    /* the old range becomes an area of its own, which moves */
    v = find_vma(mm, old);
    if (v->start < old) {
        if (!split_vma(v, old)) {
            result = -ENOMEM;
            goto out;
        }
        v = v->next;
    }
    if (v->end > old + old_len && !split_vma(v, old + old_len)) {
        result = -ENOMEM;
        goto out;
    }
    if (new_len < old_len) release_pages(mm, old + new_len, old + old_len);
    unlink_vma(mm, v);
    for (u64 i = 0; i < MIN(old_len, new_len); i += PAGE_SIZE) {   /* the pages move, their references with them */
        u64 pte, phys = vmm_translate_in(mm->page_table, old + i, &pte);
        if (phys == VMM_NOT_MAPPED) continue;
        vmm_unmap_in(mm->page_table, old + i);
        if (!vmm_map_in(mm->page_table, dest + i, ALIGN_DOWN(phys, PAGE_SIZE), pte_flags(pte)))
            pmm_page_put(ALIGN_DOWN(phys, PAGE_SIZE));   /* out of page-table memory: the page is lost, not leaked */
    }
    v->start = dest;
    v->end = dest + new_len;
    if (v->kind == VMA_HEAP) v->kind = VMA_NORMAL;
    insert_vma(mm, v);
    result = (i64)dest;
out:
    mutex_unlock(&mm->lock);
    return result;
}

int mm_sync(struct mm *mm, u64 addr, u64 len) {
    if (addr % PAGE_SIZE || addr + len < addr || addr + len > USER_TOP) return -EINVAL;
    u64 end = addr + ALIGN_UP(len, PAGE_SIZE);
    mutex_lock(&mm->lock);
    int r = range_mapped(mm, addr, end) ? 0 : -ENOMEM;
    mutex_unlock(&mm->lock);
    /* one object at a time, with a reference: the writes happen without mm->lock, so the program's
       other threads can fault meanwhile */
    for (u64 at = addr;;) {
        struct memobj *obj = NULL;
        mutex_lock(&mm->lock);
        for (struct vma *v = mm->vmas; v && v->start < end; v = v->next)
            if (v->end > at && v->obj) {
                obj = v->obj;
                __atomic_add_fetch(&obj->refs, 1, __ATOMIC_ACQ_REL);
                at = v->end;
                break;
            }
        mutex_unlock(&mm->lock);
        if (!obj) break;
        memobj_sync(obj);
        memobj_put(obj);
    }
    return r;
}

/* ---- faults and kernel access ----------------------------------------------------------- */

static bool allowed(const struct vma *v, u32 access) {
    if (!(v->prot & (PROT_READ | PROT_WRITE | PROT_EXEC))) return false;
    if ((access & PROT_WRITE) && !(v->prot & PROT_WRITE)) return false;
    if ((access & PROT_EXEC) && !(v->prot & PROT_EXEC)) return false;
    return true;
}

bool mm_fault(struct mm *mm, u64 addr, u32 access) {
    if (addr >= USER_TOP) return false;
    mutex_lock(&mm->lock);
    struct vma *v = find_vma(mm, addr);
    bool ok = v && allowed(v, access);
    if (ok) {
        u64 pte, page = ALIGN_DOWN(addr, PAGE_SIZE);
        u64 phys = vmm_translate_in(mm->page_table, page, &pte);
        if (phys != VMM_NOT_MAPPED && !(pte & PTE_USER))   /* left from an earlier protection */
            vmm_map_in(mm->page_table, page, ALIGN_DOWN(phys, PAGE_SIZE), vmm_flags(v->prot) & ~(u32)VMM_WRITE);
        ok = ensure_page(mm, v, page, access & PROT_WRITE) != 0;   /* also copies a copy-on-write page */
    }
    mutex_unlock(&mm->lock);
    return ok;
}

bool mm_user_access(struct mm *mm, u64 addr, u64 len, bool write) {
    if (addr >= USER_TOP || addr + len > USER_TOP || addr + len < addr) return false;
    if (!len) return true;
    mutex_lock(&mm->lock);
    bool ok = true;
    struct vma *v = NULL;
    for (u64 page = ALIGN_DOWN(addr, PAGE_SIZE); page < addr + len; page += PAGE_SIZE) {
        if (!v || page >= v->end) v = find_vma(mm, page);
        if (!v || !allowed(v, write ? PROT_WRITE : PROT_READ) || !ensure_page(mm, v, page, write)) {
            ok = false;
            break;
        }
    }
    mutex_unlock(&mm->lock);
    return ok;
}

bool mm_write(struct mm *mm, u64 addr, const void *src, u64 len, bool force) {
    if (addr + len < addr) return false;
    mutex_lock(&mm->lock);
    bool ok = true;
    if (!force)   /* the whole range first: a write that is not allowed changes nothing */
        for (u64 at = addr; ok && at < addr + len;) {
            struct vma *v = find_vma(mm, at);
            ok = v && allowed(v, PROT_WRITE);
            if (ok) at = v->end;
        }
    while (ok && len) {
        struct vma *v = find_vma(mm, addr);
        u64 phys = v ? ensure_page(mm, v, ALIGN_DOWN(addr, PAGE_SIZE), true) : 0;
        if (!phys) {
            ok = false;
            break;
        }
        u64 n = MIN(len, PAGE_SIZE - addr % PAGE_SIZE);
        memcpy((u8 *)phys_to_virt(phys) + addr % PAGE_SIZE, src, n);
        addr += n;
        src = (const u8 *)src + n;
        len -= n;
    }
    mutex_unlock(&mm->lock);
    return ok;
}

u64 mm_pages(struct mm *mm) {
    u64 n = 0;
    mutex_lock(&mm->lock);
    for (struct vma *v = mm->vmas; v; v = v->next)
        for_each_mapped(mm, a, v->start, v->end) n++;
    mutex_unlock(&mm->lock);
    return n;
}

void mm_futex_key(struct mm *mm, u64 addr, bool private_op, void **space, u64 *offset) {
    *space = mm;
    *offset = addr;
    if (private_op) return;
    mutex_lock(&mm->lock);
    struct vma *v = find_vma(mm, addr);
    if (v && v->obj) {   /* shared memory: the same key in every process that maps it */
        *space = v->obj;
        *offset = v->offset + (addr - v->start);
    }
    mutex_unlock(&mm->lock);
}
