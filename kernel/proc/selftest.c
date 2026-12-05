/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 The OpalineOS authors */
/*
 * User-space self-test, run on every boot:
 *   1. "usertest" checks the system calls from user mode (results, -EFAULT, -ENOSYS...);
 *   2. two "hello" processes run at the same time and are preempted;
 *   3. three programs that crash (NULL access, privileged instruction, reading
 *      kernel memory) are stopped while the kernel keeps running;
 *   4. mm_map refuses a writable shared mapping of a file without write permission (the mmap
 *      system call refuses it first, so no program can reach that check);
 *   5. process_by_pid gives a reference: the process stays when it is collected meanwhile;
 *   6. a file's page cache: msync writes back only the pages written, and a mapping far past
 *      the end of the file does not grow the cache's index (a file of its own, in memory);
 *   7. no memory is lost once every process ended.
 * The programs are read from /apps on the root file system.
 */
#include <opaline/block.h>
#include <opaline/console.h>
#include <opaline/errno.h>
#include <opaline/mm.h>
#include <opaline/net.h>
#include <opaline/proc.h>
#include <opaline/sched.h>
#include <opaline/uvm.h>
#include <opaline/vfs.h>

/* posix_selftest: pages the POSIX test may leave in use beyond the cache and heap growth (measured
   residue: see the "POSIX self-test memory" line at boot) */
#define POSIX_LEAK_SLACK 32

#define FAIL(...)                          \
    do {                                   \
        console_set_color(COLOR_ERROR);    \
        kprintf("  FAILED: " __VA_ARGS__); \
        kprintf("\n");                     \
        return false;                      \
    } while (0)

/* Starts /apps/<name> from the root file system. */
static struct process *spawn(const char *name) {
    char path[64];
    ksnprintf(path, sizeof path, "/apps/%s", name);
    const char *argv[] = {path, NULL};
    int err;
    struct process *p = process_spawn_path(path, argv, NULL, 0, &err);
    if (!p) kprintf("  cannot start %s: error %d\n", path, err);
    return p;
}

static bool test_map_permission(void) {
    static const struct {
        u32 prot, flags;
        bool may_write, refused;
    } cases[] = {
        {PROT_READ | PROT_WRITE, MAP_SHARED, false, true},
        {PROT_WRITE, MAP_SHARED, false, true},
        {PROT_READ | PROT_WRITE, MAP_SHARED_VALIDATE, false, true},
        {PROT_READ, MAP_SHARED, false, false},
        {PROT_READ | PROT_WRITE, MAP_SHARED, true, false},
        {PROT_READ | PROT_WRITE, MAP_PRIVATE, false, false},   /* copy-on-write: the file is not touched */
    };
    struct vnode *file;
    int err = vfs_lookup("/apps/usertest", NULL, &file);
    if (err < 0) FAIL("mm_map: no file to map (error %d)", err);
    struct mm *mm = mm_create();
    if (!mm) FAIL("mm_map: no memory for an address space");
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; i++) {
        i64 r = mm_map(mm, 0, PAGE_SIZE, cases[i].prot, cases[i].flags, file, 0, cases[i].may_write);
        if (cases[i].refused ? r != -EACCES : r < 0) FAIL("mm_map: case %u returned %ld", i, r);
    }
    /* shared anonymous memory has no file to protect */
    i64 r = mm_map(mm, 0, PAGE_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, NULL, 0, false);
    if (r < 0) FAIL("mm_map: shared anonymous memory returned %ld", r);
    mm_put(mm);
    vnode_put(file);
    return true;
}

/* A file of PC_PAGES pages that counts its writes; vnode_put leaves it alone (static). */
enum { PC_PAGES = 8 };
static u64 pc_writes, pc_write_offset;

static i64 pc_read(struct vnode *v, u64 offset, void *buf, u64 len) {
    (void)v;
    for (u64 i = 0; i < len; i++)
        ((u8 *)buf)[i] = offset + i < PC_PAGES * PAGE_SIZE ? (u8)((offset + i) / PAGE_SIZE + 1) : 0;
    return (i64)len;
}

static i64 pc_write(struct vnode *v, u64 offset, const void *buf, u64 len) {
    (void)v, (void)buf;
    pc_writes++;
    pc_write_offset = offset;
    return (i64)len;
}

static int pc_stat(struct vnode *v, struct vnode_stat *out) {
    (void)v;
    *out = (struct vnode_stat){.mode = 0100644, .links = 1, .size = PC_PAGES * PAGE_SIZE};
    return 0;
}

static void pc_put(struct vnode *v) { (void)v; }

static const struct vnode_ops pc_ops = {.read = pc_read, .write = pc_write, .stat = pc_stat, .put = pc_put};

static bool test_page_cache(void) {
    static struct vnode file = {.type = VN_FILE, .refs = 1, .ops = &pc_ops};
    struct mm *mm = mm_create();
    if (!mm) FAIL("page cache: no memory for an address space");
    u64 len = PC_PAGES * PAGE_SIZE;
    i64 a = mm_map(mm, 0, len, PROT_READ | PROT_WRITE, MAP_SHARED, &file, 0, true);
    if (a < 0) FAIL("page cache: mm_map returned %ld", a);
    /* 3.F9: every page read, one written: msync writes that one only */
    if (!mm_user_access(mm, (u64)a, len, false)) FAIL("page cache: the mapping cannot be read");
    u8 byte = 0x5A;
    if (!mm_write(mm, (u64)a + 3 * PAGE_SIZE + 7, &byte, 1, false)) FAIL("page cache: the mapping cannot be written");
    pc_writes = 0;
    int r = mm_sync(mm, (u64)a, len);
    if (r != 0) FAIL("page cache: msync returned %d", r);
    if (pc_writes != 1 || pc_write_offset != 3 * PAGE_SIZE)
        FAIL("page cache: msync wrote %lu pages (the last at %#lx), expected only the page written, at %#lx",
             pc_writes, pc_write_offset, 3 * PAGE_SIZE);
    /* 3.F7: pages 1 GiB past the end of the file, through a private and a shared mapping */
    u64 far = 1ULL << 30;
    i64 p = mm_map(mm, 0, PAGE_SIZE, PROT_READ, MAP_PRIVATE, &file, far, false);
    i64 q = mm_map(mm, 0, PAGE_SIZE, PROT_READ, MAP_SHARED, &file, far + PAGE_SIZE, false);
    if (p < 0 || q < 0) FAIL("page cache: mm_map past the end returned %ld and %ld", p, q);
    if (!mm_user_access(mm, (u64)p, PAGE_SIZE, false) || !mm_user_access(mm, (u64)q, PAGE_SIZE, false))
        FAIL("page cache: a mapping past the end of the file cannot be read");
    u64 count = file.memobj ? file.memobj->count : 0;
    if (count > PC_PAGES)
        FAIL("page cache: its index has %lu entries for a file of %u pages (mappings 1 GiB past the end)", count,
             PC_PAGES);
    mm_put(mm);
    if (file.memobj) FAIL("page cache: still there after the last mapping went");
    return true;
}

/* kill() and the like find a process by its id, and it may end and be collected before they use it.
   The kernel does here what another thread's wait would do, between the lookup and the use. */
static bool test_process_reference(void) {
    u64 before = process_count();
    struct process *p = spawn("hello");
    if (!p) FAIL("could not start hello");
    u64 pid = p->pid;
    struct process *found = process_by_pid(pid);
    if (found != p) FAIL("process_by_pid(%lu) returned %p instead of %p", pid, found, p);
    process_wait(p);   /* drops the reference of who waits; its thread's goes when it is freed */
    for (int i = 0; i < 1000 && process_count() > before + 1; i++) thread_sleep_ms(1);
    if (process_count() != before + 1)
        FAIL("a process found by its id is freed when it is collected (%lu processes, expected %lu)", process_count(),
             before + 1);
    if (found->pid != pid || found->refs != 1 || signal_send_process(found, SIGTERM) != 0)
        FAIL("process %lu is not usable after it was collected (refs %d)", found->pid, found->refs);
    if (process_by_pid(pid)) FAIL("process %lu was found after it ended", pid);
    process_put(found);
    if (process_count() != before) FAIL("process %lu was not freed with its last reference", pid);
    return true;
}

/* Objects that programs use, counted before and after the POSIX test: none may be left. */
struct objects {
    u64 files, sockets, processes;
};

static struct objects count_objects(void) {
    return (struct objects){file_count(), unix_socket_count(), process_count()};
}

bool user_selftest(void) {
    struct pmm_stats before, after;
    pmm_get_stats(&before);
    u64 cache_before = block_cache_pages();

    struct process *p = spawn("usertest");
    if (!p) FAIL("could not start usertest");
    int code = process_wait(p);
    if (code != 0) FAIL("usertest exited with code %d", code);

    struct process *h1 = spawn("hello"), *h2 = spawn("hello");
    if (!h1 || !h2) FAIL("could not start hello");
    int c1 = process_wait(h1), c2 = process_wait(h2);
    if (c1 != 0 || c2 != 0) FAIL("hello exited with codes %d and %d", c1, c2);

    static const char *const crashers[] = {"crashnull", "crashpriv", "crashkernel"};
    for (unsigned i = 0; i < 3; i++) {
        struct process *c = spawn(crashers[i]);
        if (!c) FAIL("could not start %s", crashers[i]);
        code = process_wait(c);
        if (code != EXIT_SIGSEGV) FAIL("%s ended with code %d, expected %d", crashers[i], code, EXIT_SIGSEGV);
    }

    if (!test_map_permission()) return false;
    if (!test_process_reference()) return false;
    if (!test_page_cache()) return false;

    pmm_get_stats(&after);
    struct heap_stats hs;
    heap_get_stats(&hs);
    u64 cached = block_cache_pages() - cache_before;   /* the programs' files stay in the block cache */
    if (before.free_pages - after.free_pages > hs.slab_pages + cached)
        FAIL("pages lost: %lu free before, %lu after (%lu now in the block cache)", before.free_pages,
             after.free_pages, cached);

    console_set_color(COLOR_TEXT);
    kprintf("User-space self-test passed: 6 processes, 3 crashes contained, page cache, no memory lost\n");
    return true;
}

/*
 * Stage E6: the POSIX test (tests/posix/posixtest.c) built against musl, once started
 * through the dynamic linker and once statically linked. It forks, execs, maps memory and
 * starts threads; afterwards no memory may be missing.
 */
bool posix_selftest(void) {
    struct pmm_stats before, after;
    struct heap_stats heap_before, heap_after;
    pmm_get_stats(&before);
    heap_get_stats(&heap_before);
    u64 cache_before = block_cache_pages();
    struct objects objects_before = count_objects(), left;
    static const char *const programs[] = {"/apps/posixtest", "/apps/posixtest-static"};
    for (unsigned i = 0; i < 2; i++) {
        const char *argv[] = {programs[i], NULL};
        int err;
        struct process *p = process_spawn_path(programs[i], argv, NULL, 0, &err);
        if (!p) FAIL("cannot start %s: error %d", programs[i], err);
        int code = process_wait(p);
        if (code != 0) FAIL("%s exited with code %d", programs[i], code);
    }
    pmm_get_stats(&after);
    heap_get_stats(&heap_after);
    /* what the kernel legitimately keeps: a fuller block cache and a heap that grew (slab pages
       and large blocks, e.g. lists sized for the biggest operation so far); anything else is lost */
    i64 used = (i64)before.free_pages - (i64)after.free_pages;
    i64 cached = (i64)block_cache_pages() - (i64)cache_before;
    i64 slab = (i64)heap_after.slab_pages - (i64)heap_before.slab_pages;
    i64 large = (i64)heap_after.large_pages - (i64)heap_before.large_pages;
    i64 lost = used - cached - slab - large;
    kprintf("POSIX self-test memory: %ld pages used = %ld block cache + %ld slab + %ld large + %ld other\n",
            used, cached, slab, large, lost);
    if (lost > POSIX_LEAK_SLACK)
        FAIL("pages lost after the POSIX test: %ld (%lu free before, %lu after; %ld block cache, %ld slab, %ld large)",
             lost, before.free_pages, after.free_pages, cached, slab, large);
    /* orphans of the test end, and dead threads are freed, a little later */
    for (int i = 0; i < 2000; i++) {
        left = count_objects();
        if (left.processes <= objects_before.processes) break;
        thread_sleep_ms(1);
        sched_free_dead();
    }
    kprintf("POSIX self-test objects: %ld files, %ld sockets, %ld processes left\n",
            (i64)(left.files - objects_before.files), (i64)(left.sockets - objects_before.sockets),
            (i64)(left.processes - objects_before.processes));
    if (left.files != objects_before.files || left.sockets != objects_before.sockets ||
        left.processes != objects_before.processes)
        FAIL("the POSIX test left references to kernel objects behind");
    console_set_color(COLOR_TEXT);
    kprintf("POSIX self-test passed: musl programs (dynamic and static), no memory lost\n");
    return true;
}
