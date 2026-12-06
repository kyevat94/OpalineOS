/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 The OpalineOS authors */
/*
 * POSIX test for OpalineOS (stage E6): an ordinary C program built against
 * musl. The build makes two copies: /apps/posixtest (dynamically linked,
 * started through /lib/ld-musl-x86_64.so.1) and /apps/posixtest-static.
 *
 * It checks files and directories, malloc, mmap/munmap/mprotect, signals,
 * fork/exec/wait, posix_spawn, pipes between processes, pthreads (mutexes,
 * condition variables, thread-local storage) and a few system queries; and,
 * since stage SE1, copy-on-write fork, shared memory (anonymous and file),
 * mremap, execve from a process with threads, the real clock and file times,
 * users and permissions (as an ordinary user, set-user-id programs) and job
 * control (stop/continue, process groups, restarted system calls); since
 * stage SE2, symbolic and hard links; and, since stage SE3, the terminal
 * settings (termios: canonical and raw mode), select/pselect and O_NONBLOCK;
 * and, since stage SE4, signals and CPU state (hostile signal frames, the NT
 * flag, si_addr, copy-on-write under kernel writes, which calls SA_RESTART
 * restarts, kill(-1), sigaltstack), file system details (pipe POLLOUT,
 * O_CREAT through links, readdir while unlinking, directory renames, slashes),
 * limits of shared and brk memory, trailing slashes on names to create,
 * remove or rename (as in Linux), brk over an mprotected heap top, interval
 * timers (alarm, setitimer, getitimer), the process count of sysinfo, and the
 * cost of huge untouched reservations and of reading a file that has a shared
 * mapping (whose unsynced changes a new private mapping shows); and, since
 * stage E7.6, rt_sigreturn while another thread changes the signal frame,
 * and addresses that are not canonical in registers the kernel loads; and,
 * since stage E7.7, CLONE_CHILD_SETTID with addresses the program cannot write;
 * and, since stage E7.8, calls that block while another thread closes what they
 * use, and that no call leaves a reference behind; and, since stage E7.9, the
 * biggest file size and every call that could go past it; and, since stage E7.10,
 * kernel copies of user memory that another thread unmaps, and a big getrandom
 * that keeps interrupts on; and, since stage E7.14, file offsets and O_APPEND
 * shared by threads and processes, /dev/shm's "..", a mount point that cannot be
 * renamed, O_TRUNC with O_RDONLY, names in NFC, the sticky bit under a race, and
 * a read or write whose buffer becomes a mapping of another file meanwhile.
 * "posixtest rawkeys", "vmin", "flushraw", "sleep" and "env NAME" are used by the shell test.
 * Prints "ok"/"FAIL" per check and ends with exit code 0 only if all passed.
 */
#define _GNU_SOURCE
#include <complex.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <spawn.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/membarrier.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/auxv.h>
#include <sys/ioctl.h>
#include <sys/random.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <sys/sendfile.h>
#include <sys/socket.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/statvfs.h>
#include <sys/sysmacros.h>
#include <sys/syscall.h>
#include <sys/sysinfo.h>
#include <sys/time.h>
#include <sys/times.h>
#include <sched.h>
#include <semaphore.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <grp.h>
#include <poll.h>
#define FUTEX_WAIT 0   /* linux/futex.h; musl has no kernel headers */
#define FUTEX_WAKE 1
#include <termios.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

static int checks, failures;
static const char *self_path;

#define CHECK(cond, what)                                    \
    do {                                                     \
        checks++;                                            \
        if (cond) {                                          \
            printf("  ok   %s\n", what);                     \
        } else {                                             \
            failures++;                                      \
            printf("  FAIL %s (errno %d)\n", what, errno);   \
        }                                                    \
    } while (0)

/* Removes `path` and, if it is a directory, everything in it (links are removed, not followed).
   The tests below use fixed names under /tmp; a run that was cut off (a VM stopped in the
   middle of a test) leaves them on the disk, so each test first removes what it is about to make. */
static void remove_tree(const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0) return;
    if (!S_ISDIR(st.st_mode)) {
        unlink(path);
        return;
    }
    DIR *d = opendir(path);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            char sub[256];
            snprintf(sub, sizeof sub, "%s/%s", path, e->d_name);
            remove_tree(sub);
        }
        closedir(d);
    }
    rmdir(path);
}

/* ---- statfs (stage E7.4) ---------------------------------------------------------------- */

static void test_statfs(void) {
    printf("statfs, fstatfs:\n");
    struct statfs a, b;
    int r = statfs("/", &a);
    CHECK(r == 0 && a.f_type == 0x45465333 && a.f_bsize == 4096 && a.f_frsize == 4096 && a.f_namelen == 255,
          "statfs(\"/\"): EFS3 (f_type 0x45465333), 4096-byte blocks, names up to 255 bytes");
    CHECK(r == 0 && a.f_blocks > 1000 && a.f_bfree > 0 && a.f_bfree <= a.f_blocks && a.f_bavail == a.f_bfree &&
          a.f_files > 0 && a.f_ffree > 0 && a.f_ffree < a.f_files, "statfs(\"/\"): block and inode counts");
    remove_tree("/tmp/statfs.bin");
    int fd = open("/tmp/statfs.bin", O_CREAT | O_WRONLY | O_TRUNC, 0644);
    static char chunk[65536];
    memset(chunk, 'z', sizeof chunk);
    for (int i = 0; i < 16; i++) write(fd, chunk, sizeof chunk);   /* 1 MiB: 256 blocks */
    fsync(fd);
    CHECK(fstatfs(fd, &b) == 0 && b.f_type == a.f_type && b.f_bfree + 256 <= a.f_bfree && b.f_ffree < a.f_ffree,
          "fstatfs of a new 1 MiB file: 256 fewer free blocks, one fewer free inode");
    close(fd);
    unlink("/tmp/statfs.bin");
    struct statvfs v;
    CHECK(statvfs("/", &v) == 0 && v.f_bsize == 4096 && v.f_blocks == (unsigned long)a.f_blocks && v.f_namemax == 255,
          "statvfs(\"/\") agrees");
    int p[2];
    CHECK(pipe(p) == 0 && fstatfs(p[0], &b) == 0 && b.f_type == 0x50495045 && b.f_blocks == 0,
          "fstatfs of a pipe: PIPEFS_MAGIC, no blocks");
    close(p[0]);
    close(p[1]);
    CHECK(statfs("/dev/null", &b) == 0 && b.f_type == 0x01021994 && b.f_bsize == 4096,
          "statfs(\"/dev/null\"): devfs reports TMPFS_MAGIC");
    errno = 0;
    CHECK(statfs("/no/such/path", &b) == -1 && errno == ENOENT, "statfs of a missing path: ENOENT");
    errno = 0;
    CHECK(fstatfs(9999, &b) == -1 && errno == EBADF, "fstatfs of a bad descriptor: EBADF");
}

/* ---- files ---------------------------------------------------------------------------- */

static void test_files(void) {
    printf("files:\n");
    mkdir("/tmp", 0755);
    remove_tree("/tmp/ptest");
    CHECK(mkdir("/tmp/ptest", 0755) == 0 || errno == EEXIST, "mkdir /tmp/ptest");
    FILE *f = fopen("/tmp/ptest/a.txt", "w");
    CHECK(f != NULL, "fopen for writing");
    if (!f) return;
    for (int i = 0; i < 1000; i++) fprintf(f, "line %d: %s\n", i, "Olá, ação, 漢字");
    CHECK(fclose(f) == 0, "fclose");
    f = fopen("/tmp/ptest/a.txt", "r");
    char line[128];
    int n = 0, good = 1;
    while (f && fgets(line, sizeof line, f)) {
        char want[128];
        snprintf(want, sizeof want, "line %d: %s\n", n, "Olá, ação, 漢字");
        good &= !strcmp(line, want);
        n++;
    }
    CHECK(f && n == 1000 && good, "fgets reads back 1000 UTF-8 lines");
    CHECK(f && fseek(f, 0, SEEK_END) == 0 && ftell(f) > 20000, "fseek/ftell");
    if (f) fclose(f);
    struct stat st;
    CHECK(stat("/tmp/ptest/a.txt", &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 20000, "stat");
    CHECK(rename("/tmp/ptest/a.txt", "/tmp/ptest/b.txt") == 0 && access("/tmp/ptest/b.txt", F_OK) == 0 &&
              access("/tmp/ptest/a.txt", F_OK) != 0,
          "rename + access");
    int fd = open("/tmp/ptest", O_RDONLY | O_DIRECTORY);
    CHECK(fd >= 0 && fstatat(fd, "b.txt", &st, 0) == 0, "fstatat relative to a directory");
    if (fd >= 0) close(fd);
    DIR *d = opendir("/tmp/ptest");
    int found = 0;
    struct dirent *e;
    while (d && (e = readdir(d)))
        if (!strcmp(e->d_name, "b.txt")) found = 1;
    if (d) closedir(d);
    CHECK(found, "opendir/readdir finds the file");
    fd = open("/tmp/ptest/b.txt", O_RDONLY | O_CLOEXEC);
    CHECK(fd >= 0 && (fcntl(fd, F_GETFD) & FD_CLOEXEC), "O_CLOEXEC sets FD_CLOEXEC");
    if (fd >= 0) close(fd);
    CHECK(unlink("/tmp/ptest/b.txt") == 0 && rmdir("/tmp/ptest") == 0, "unlink + rmdir");
}

/* ---- memory --------------------------------------------------------------------------- */

static sigjmp_buf jump;
static volatile sig_atomic_t segv_count;
static volatile void *segv_addr;

static void on_segv(int sig, siginfo_t *info, void *uc) {
    (void)sig, (void)uc;
    segv_count++;
    segv_addr = info->si_addr;
    siglongjmp(jump, 1);
}

/* True if writing (or reading) *p raises SIGSEGV. */
static int faults(volatile char *p, int write) {
    if (sigsetjmp(jump, 1)) return 1;
    if (write) *p = 1;
    else (void)*p;
    return 0;
}

static void test_memory(void) {
    printf("memory:\n");
    /* malloc: many sizes, freed in a scrambled order */
    enum { N = 2000 };
    static void *blocks[N];
    static size_t sizes[N];
    int good = 1;
    for (int i = 0; i < N; i++) {
        sizes[i] = (size_t)(i * 37 % 3000) + 1;
        blocks[i] = malloc(sizes[i]);
        if (!blocks[i]) good = 0;
        else memset(blocks[i], i & 0xFF, sizes[i]);
    }
    for (int i = 0; i < N; i += 2) {
        unsigned char *b = blocks[i];
        for (size_t k = 0; b && k < sizes[i]; k++) good &= b[k] == (i & 0xFF);
        free(blocks[i]);
    }
    for (int i = 1; i < N; i += 2) {
        blocks[i] = realloc(blocks[i], sizes[i] * 3);
        unsigned char *b = blocks[i];
        for (size_t k = 0; b && k < sizes[i]; k++) good &= b[k] == (i & 0xFF);
        free(blocks[i]);
    }
    CHECK(good, "malloc/realloc/free of 2000 blocks keeps their contents");
    char *big = malloc(8 << 20);   /* large blocks come from mmap */
    CHECK(big != NULL, "malloc of 8 MiB");
    if (big) {
        big[0] = 1;
        big[(8 << 20) - 1] = 2;
        CHECK(big[0] == 1 && big[(8 << 20) - 1] == 2, "both ends of the 8 MiB block are usable");
        free(big);
    }

    struct sigaction sa = {0};
    sa.sa_sigaction = on_segv;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, NULL);

    long page = sysconf(_SC_PAGESIZE);
    CHECK(page == 4096, "page size is 4096");
    char *m = mmap(NULL, 4 * page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(m != MAP_FAILED, "anonymous mmap");
    if (m == MAP_FAILED) return;
    CHECK(m[0] == 0 && m[4 * page - 1] == 0, "new anonymous memory is zero");
    memset(m, 0x5A, 4 * page);
    CHECK(mprotect(m + page, page, PROT_READ) == 0, "mprotect one page read-only");
    CHECK(!faults(m + page, 0), "reading the read-only page works");
    CHECK(faults(m + page, 1), "writing the read-only page raises SIGSEGV");
    CHECK(segv_addr == m + page, "si_addr is the faulting address");
    CHECK(!faults(m + 2 * page, 1), "the next page is still writable");
    CHECK(munmap(m + 3 * page, page) == 0, "munmap the last page");
    CHECK(faults(m + 3 * page, 0), "reading the unmapped page raises SIGSEGV");
    CHECK(munmap(m, 3 * page) == 0, "munmap the rest");
    CHECK(faults((char *)16, 0), "a NULL-page access raises SIGSEGV");

    /* a file mapping */
    remove_tree("/tmp/map.bin");
    int fd = open("/tmp/map.bin", O_RDWR | O_CREAT | O_TRUNC, 0644);
    char data[6000];
    for (int i = 0; i < (int)sizeof data; i++) data[i] = (char)(i * 7);
    CHECK(fd >= 0 && write(fd, data, sizeof data) == sizeof data, "write a 6000-byte file");
    char *fm = mmap(NULL, sizeof data, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0);
    CHECK(fm != MAP_FAILED && !memcmp(fm, data, sizeof data), "mmap of the file shows its contents");
    if (fm != MAP_FAILED) {
        CHECK(fm[6000] == 0 && fm[8191] == 0, "the rest of the last page is zero");
        fm[0] = 'X';
        char first;
        CHECK(pread(fd, &first, 1, 0) == 1 && first == data[0], "MAP_PRIVATE writes do not reach the file");
        munmap(fm, sizeof data);
    }
    if (fd >= 0) close(fd);
    unlink("/tmp/map.bin");
    signal(SIGSEGV, SIG_DFL);
}

static char peek(const char *p) { return *(const volatile char *)p; }   /* a real read: faults the page in */

static int all_bytes(const void *p, int byte, size_t n) {
    for (size_t i = 0; i < n; i++)
        if (((const unsigned char *)p)[i] != byte) return 0;
    return 1;
}

/* MAP_PRIVATE of a file maps the file's page cache read-only; the first write copies the page */
static void test_private_file_maps(void) {
    printf("private file mappings:\n");
    remove_tree("/tmp/private.bin");
    int fd = open("/tmp/private.bin", O_RDWR | O_CREAT | O_TRUNC, 0644);
    char data[8192];
    memset(data, 'a', sizeof data);
    CHECK(fd >= 0 && write(fd, data, sizeof data) == sizeof data, "write an 8 KiB file");
    char *m1 = mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0);
    char *m2 = mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0);
    char *m3 = mmap(NULL, 4096, PROT_READ, MAP_PRIVATE, fd, 0);
    CHECK(m1 != MAP_FAILED && m2 != MAP_FAILED && m3 != MAP_FAILED, "three private mappings of one file");
    if (m1 == MAP_FAILED || m2 == MAP_FAILED || m3 == MAP_FAILED) {
        close(fd);
        unlink("/tmp/private.bin");
        return;
    }
    char b = 0;
    /* both read the page first, so both map the same cached page */
    CHECK(peek(m1) == 'a' && peek(m2) == 'a', "both private mappings show the file");
    m1[0] = 'b';
    CHECK(m1[0] == 'b' && m2[0] == 'a' && pread(fd, &b, 1, 0) == 1 && b == 'a',
          "a write through one private mapping changes neither the other nor the file");

    peek(m2 + 4096);
    pid_t pid = fork();
    if (pid == 0) {
        m2[4096] = 'c';
        _exit(m2[4096] == 'c' ? 0 : 1);
    }
    int status;
    waitpid(pid, &status, 0);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0 && m2[4096] == 'a' && peek(m1 + 4096) == 'a' &&
              pread(fd, &b, 1, 4096) == 1 && b == 'a',
          "a forked child's write to a private file page changes neither the parent nor the file");

    CHECK(peek(m3) == 'a' && mprotect(m3, 4096, PROT_READ | PROT_WRITE) == 0, "mprotect a read private file page writable");
    m3[1] = 'd';
    CHECK(m3[1] == 'd' && m2[1] == 'a' && pread(fd, &b, 1, 1) == 1 && b == 'a',
          "writing it after mprotect changes neither the file nor another mapping");

    /* Linux: a private page that was only read follows the file; a written one keeps its copy */
    CHECK(pwrite(fd, "new", 3, 0) == 3 && !memcmp(m2, "new", 3), "a private page only read shows a later write()");
    CHECK(m1[0] == 'b' && m3[0] == 'a' && m3[1] == 'd', "a written private page keeps its own copy");
    munmap(m1, 8192);
    munmap(m2, 8192);
    munmap(m3, 4096);
    close(fd);
    unlink("/tmp/private.bin");

    /* truncate: cached data past the new end becomes zero (a shared mapping keeps the cache alive) */
    remove_tree("/tmp/trunc.bin");
    fd = open("/tmp/trunc.bin", O_RDWR | O_CREAT | O_TRUNC, 0644);
    memset(data, 'x', sizeof data);
    char *s = fd >= 0 && write(fd, data, sizeof data) == sizeof data
                  ? mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : MAP_FAILED;
    CHECK(s != MAP_FAILED && peek(s) == 'x' && peek(s + 4096) == 'x', "shared mapping of an 8 KiB file of 'x'");
    if (s == MAP_FAILED) {
        if (fd >= 0) close(fd);
        unlink("/tmp/trunc.bin");
        return;
    }
    CHECK(ftruncate(fd, 100) == 0 && ftruncate(fd, 8192) == 0, "ftruncate to 100 bytes and back to 8 KiB");
    char back[8192];
    memset(back, '?', sizeof back);
    CHECK(pread(fd, back, 8192, 0) == 8192 && all_bytes(back, 'x', 100) && all_bytes(back + 100, 0, 8092),
          "read() shows zeros past the cut");
    char *p = mmap(NULL, 8192, PROT_READ, MAP_PRIVATE, fd, 0);
    CHECK(p != MAP_FAILED && all_bytes(p, 'x', 100) && all_bytes(p + 100, 0, 8092) && all_bytes(s + 100, 0, 8092),
          "a new private mapping and the shared one show zeros past the cut");
    if (p != MAP_FAILED) munmap(p, 8192);

    /* O_TRUNC, then shorter content: the rest of its last page is zero */
    CHECK(pwrite(fd, data, sizeof data, 0) == sizeof data && peek(s) == 'x', "fill the file with 'x' again");
    int fd2 = open("/tmp/trunc.bin", O_RDWR | O_TRUNC);
    CHECK(fd2 >= 0 && write(fd2, "short", 5) == 5, "open with O_TRUNC and write 5 bytes");
    p = fd2 >= 0 ? mmap(NULL, 4096, PROT_READ, MAP_PRIVATE, fd2, 0) : MAP_FAILED;
    CHECK(p != MAP_FAILED && !memcmp(p, "short", 5) && all_bytes(p + 5, 0, 4091),
          "a new private mapping shows zeros after the shorter content");
    if (p != MAP_FAILED) munmap(p, 4096);
    if (fd2 >= 0) close(fd2);
    munmap(s, 8192);
    close(fd);
    unlink("/tmp/trunc.bin");

    /* a write as the first access to a page copies it at once: the cache stays the file's */
    remove_tree("/tmp/private2.bin");
    fd = open("/tmp/private2.bin", O_RDWR | O_CREAT | O_TRUNC, 0644);
    memset(data, 'a', sizeof data);
    m1 = fd >= 0 && write(fd, data, sizeof data) == sizeof data
             ? mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0) : MAP_FAILED;
    if (m1 != MAP_FAILED) m1[4096] = 'w';
    m2 = fd >= 0 ? mmap(NULL, 8192, PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
    b = 0;
    CHECK(m1 != MAP_FAILED && m2 != MAP_FAILED && m1[4096] == 'w' && peek(m2 + 4096) == 'a' &&
              pread(fd, &b, 1, 4096) == 1 && b == 'a',
          "a private page written before it was read changes neither the file nor another mapping");
    if (m1 != MAP_FAILED) munmap(m1, 8192);
    if (m2 != MAP_FAILED) munmap(m2, 8192);

    /* truncate(path) while a private mapping holds the cache: as ftruncate above */
    memset(data, 'x', sizeof data);
    m1 = fd >= 0 && pwrite(fd, data, sizeof data, 0) == sizeof data
             ? mmap(NULL, 8192, PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
    CHECK(m1 != MAP_FAILED && peek(m1) == 'x' && peek(m1 + 4096) == 'x' && truncate("/tmp/private2.bin", 100) == 0 &&
              truncate("/tmp/private2.bin", 8192) == 0,
          "truncate() a privately mapped file to 100 bytes and back to 8 KiB");
    p = fd >= 0 ? mmap(NULL, 8192, PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
    CHECK(p != MAP_FAILED && all_bytes(p, 'x', 100) && all_bytes(p + 100, 0, 8092) &&
              (m1 == MAP_FAILED || all_bytes(m1 + 100, 0, 8092)),
          "after truncate(), a new private mapping and the old one show zeros past the cut");
    if (p != MAP_FAILED) munmap(p, 8192);
    if (m1 != MAP_FAILED) munmap(m1, 8192);

    /* write() from a private mapping of the same file, overlapping its target: the data written is
       what the mapping showed before the write, in the file and in its cache */
    static unsigned char pattern[8192], want[8192 + 100], got[8192 + 100];
    for (size_t i = 0; i < sizeof pattern; i++) pattern[i] = (unsigned char)(i % 251);
    memcpy(want, pattern, 100);
    memcpy(want + 100, pattern, sizeof pattern);
    m1 = fd >= 0 && pwrite(fd, pattern, sizeof pattern, 0) == sizeof pattern
             ? mmap(NULL, 8192, PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
    CHECK(m1 != MAP_FAILED && pwrite(fd, m1, 8192, 100) == 8192, "pwrite() a private mapping of the file into it at +100");
    p = fd >= 0 ? mmap(NULL, sizeof want, PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
    CHECK(p != MAP_FAILED && !memcmp(p, want, sizeof want) && pread(fd, got, sizeof got, 0) == sizeof got &&
              !memcmp(got, want, sizeof want),
          "a new private mapping and read() show the data shifted by 100, not smeared");
    if (p != MAP_FAILED) munmap(p, sizeof want);
    if (m1 != MAP_FAILED) munmap(m1, 8192);

    /* the last shared munmap writes the pages back, even while a private mapping keeps the cache. This
       pins "sync before read() stops overlaying the cache"; that the data reaches the disk is only
       visible after a reboot. */
    m1 = fd >= 0 ? mmap(NULL, 8192, PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
    s = fd >= 0 ? mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : MAP_FAILED;
    b = 0;
    if (m1 != MAP_FAILED) peek(m1);
    if (s != MAP_FAILED) {
        s[0] = 'S';
        munmap(s, 8192);
    }
    CHECK(m1 != MAP_FAILED && s != MAP_FAILED && pread(fd, &b, 1, 0) == 1 && b == 'S',
          "a shared write is in the file after its munmap while a private mapping remains");
    if (m1 != MAP_FAILED) munmap(m1, 8192);

    /* a private file mapping split by munmap, and its first part moved bigger by mremap */
    memset(data, 'p', 4096);
    memset(data + 4096, 'q', 4096);
    m1 = fd >= 0 && ftruncate(fd, 0) == 0 && pwrite(fd, data, sizeof data, 0) == sizeof data &&
                 pwrite(fd, "rrrr", 4, 8192) == 4
             ? mmap(NULL, 3 * 4096, PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
    m2 = MAP_FAILED;
    if (m1 != MAP_FAILED) {
        peek(m1);
        peek(m1 + 4096);
        peek(m1 + 8192);
        if (munmap(m1 + 4096, 4096) == 0) m2 = mremap(m1, 4096, 3 * 4096, MREMAP_MAYMOVE);
    }
    CHECK(m2 != MAP_FAILED && all_bytes(m2, 'p', 4096) && all_bytes(m2 + 4096, 'q', 4096) &&
              all_bytes(m2 + 8192, 'r', 4) && all_bytes(m2 + 8196, 0, 4092) && all_bytes(m1 + 8192, 'r', 4),
          "munmap the middle of a private file mapping, then mremap its first page bigger");
    if (m2 != MAP_FAILED) munmap(m2, 3 * 4096);
    if (m1 != MAP_FAILED) munmap(m1 + 8192, 4096);
    if (fd >= 0) close(fd);
    unlink("/tmp/private2.bin");
}

/* ---- signals -------------------------------------------------------------------------- */

static volatile sig_atomic_t got_usr1, got_usr2_signo;

static void on_usr1(int sig) { got_usr1 += sig == SIGUSR1; }
static void on_usr2(int sig, siginfo_t *info, void *uc) {
    (void)sig, (void)uc;
    got_usr2_signo = info->si_signo;
}

static void test_signals(void) {
    printf("signals:\n");
    signal(SIGUSR1, on_usr1);
    CHECK(raise(SIGUSR1) == 0 && got_usr1 == 1, "raise() runs the handler");
    struct sigaction sa = {0};
    sa.sa_sigaction = on_usr2;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGUSR2, &sa, NULL);
    CHECK(kill(getpid(), SIGUSR2) == 0 && got_usr2_signo == SIGUSR2, "kill(getpid()) with SA_SIGINFO");
    sigset_t set, pending;
    sigemptyset(&set);
    sigaddset(&set, SIGUSR1);
    sigprocmask(SIG_BLOCK, &set, NULL);
    raise(SIGUSR1);
    sigpending(&pending);
    CHECK(got_usr1 == 1 && sigismember(&pending, SIGUSR1), "a blocked signal stays pending");
    sigprocmask(SIG_UNBLOCK, &set, NULL);
    CHECK(got_usr1 == 2, "unblocking delivers it");
    signal(SIGUSR1, SIG_IGN);
    CHECK(raise(SIGUSR1) == 0 && got_usr1 == 2, "an ignored signal does nothing");
    double x = 1.5;   /* the FPU state survives a handler */
    raise(SIGUSR2);
    CHECK(x * 2 == 3.0, "floating point after a handler");
}

/* ---- processes ------------------------------------------------------------------------ */

static int global_value = 1;

static void test_processes(void) {
    printf("processes:\n");
    int p[2];
    CHECK(pipe(p) == 0, "pipe");
    pid_t pid = fork();
    if (pid == 0) {
        global_value = 99;
        close(p[0]);
        const char msg[] = "from the child";
        write(p[1], msg, sizeof msg);
        _exit(42);
    }
    CHECK(pid > 0, "fork");
    close(p[1]);
    char buf[64] = {0};
    CHECK(read(p[0], buf, sizeof buf) == 15 && !strcmp(buf, "from the child"), "the child writes into a pipe");
    close(p[0]);
    int status = 0;
    CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 42, "waitpid: exit code 42");
    CHECK(global_value == 1, "the child's memory is a copy");

    /* a big transfer through a pipe between two processes */
    pipe(p);
    pid = fork();
    if (pid == 0) {
        close(p[1]);
        unsigned sum = 0;
        long total = 0;
        unsigned char chunk[1000];
        ssize_t r;
        while ((r = read(p[0], chunk, sizeof chunk)) > 0) {
            for (ssize_t i = 0; i < r; i++) sum += chunk[i];
            total += r;
        }
        _exit(total == 200000 && sum == 200000u * 3 ? 0 : 1);
    }
    close(p[0]);
    unsigned char block[5000];
    memset(block, 3, sizeof block);
    int ok = 1;
    for (int i = 0; i < 40; i++) ok &= write(p[1], block, sizeof block) == sizeof block;
    close(p[1]);
    waitpid(pid, &status, 0);
    CHECK(ok && WIFEXITED(status) && WEXITSTATUS(status) == 0, "200 KB through a pipe between processes");

    /* execve: the child runs this program again with other arguments and environment */
    pid = fork();
    if (pid == 0) {
        char *argv[] = {(char *)self_path, "exec-child", "arg with spaces", NULL};
        char *envp[] = {"OPALINE_TEST=yes", "HOME=/home", NULL};
        execve(self_path, argv, envp);
        _exit(127);
    }
    waitpid(pid, &status, 0);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 7, "fork + execve with arguments and environment");

    /* posix_spawn (vfork-style clone + execve inside musl) */
    char *sargv[] = {(char *)self_path, "spawn-child", NULL};
    pid = 0;
    int r = posix_spawn(&pid, self_path, NULL, NULL, sargv, environ);
    CHECK(r == 0 && pid > 0, "posix_spawn");
    CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 9, "the spawned child exits 9");
    r = posix_spawn(&pid, "/apps/does-not-exist", NULL, NULL, sargv, environ);
    CHECK(r == ENOENT, "posix_spawn of a missing program gives ENOENT");

    /* children killed by signals */
    pid = fork();
    if (pid == 0) abort();
    waitpid(pid, &status, 0);
    CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT, "abort() kills the child with SIGABRT");
    pid = fork();
    if (pid == 0) {
        pause();
        _exit(0);
    }
    kill(pid, SIGTERM);
    waitpid(pid, &status, 0);
    CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGTERM, "kill(child, SIGTERM) ends a child in pause()");
    CHECK(waitpid(-1, &status, WNOHANG) == -1 && errno == ECHILD, "no children left");
}

/* ---- threads -------------------------------------------------------------------------- */

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
static long counter;
static __thread int tls_value = 5;
static int queue[16], queue_len, produced_sum, consumed_sum;

static void *adder(void *arg) {
    tls_value = (int)(intptr_t)arg;
    for (int i = 0; i < 20000; i++) {
        pthread_mutex_lock(&lock);
        counter++;
        pthread_mutex_unlock(&lock);
        if (i % 1000 == 0) sched_yield();
    }
    return (void *)(intptr_t)(tls_value * 10);
}

static void *consumer(void *arg) {
    (void)arg;
    for (int got = 0; got < 500; got++) {
        pthread_mutex_lock(&lock);
        while (queue_len == 0) pthread_cond_wait(&cond, &lock);
        consumed_sum += queue[--queue_len];
        pthread_cond_broadcast(&cond);
        pthread_mutex_unlock(&lock);
    }
    return NULL;
}

static void test_threads(void) {
    printf("threads:\n");
    pthread_t t[4];
    int ok = 1;
    for (int i = 0; i < 4; i++) ok &= pthread_create(&t[i], NULL, adder, (void *)(intptr_t)(i + 1)) == 0;
    CHECK(ok, "pthread_create x4");
    int results = 0;
    for (int i = 0; i < 4; i++) {
        void *r;
        pthread_join(t[i], &r);
        results += (int)(intptr_t)r;
    }
    CHECK(counter == 80000, "a mutex protects a shared counter (4 x 20000)");
    CHECK(results == 100, "pthread_join returns each thread's result (thread-local values)");
    CHECK(tls_value == 5, "the main thread's __thread variable is its own");

    pthread_t c;
    pthread_create(&c, NULL, consumer, NULL);
    for (int i = 1; i <= 500; i++) {
        pthread_mutex_lock(&lock);
        while (queue_len == 16) pthread_cond_wait(&cond, &lock);
        queue[queue_len++] = i;
        produced_sum += i;
        pthread_cond_broadcast(&cond);
        pthread_mutex_unlock(&lock);
    }
    pthread_join(c, NULL);
    CHECK(consumed_sum == produced_sum && produced_sum == 125250, "condition variables: producer/consumer");

    pthread_t d;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    CHECK(pthread_create(&d, &attr, adder, (void *)(intptr_t)9) == 0, "a detached thread");
    struct timespec ts = {0, 100 * 1000000};
    nanosleep(&ts, NULL);
    pthread_mutex_lock(&lock);
    long now = counter;
    pthread_mutex_unlock(&lock);
    CHECK(now == 100000, "the detached thread finished its work");
}

/* ---- system queries ------------------------------------------------------------------- */

static void test_system(void) {
    printf("system:\n");
    struct utsname u;
    CHECK(uname(&u) == 0 && !strcmp(u.sysname, "OpalineOS") && !strcmp(u.machine, "x86_64"), "uname");
    CHECK(getenv("PATH") && getenv("HOME") && !strcmp(getenv("LANG"), "C.UTF-8"), "default environment");
    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    usleep(30000);
    clock_gettime(CLOCK_MONOTONIC, &b);
    long ms = (b.tv_sec - a.tv_sec) * 1000 + (b.tv_nsec - a.tv_nsec) / 1000000;
    CHECK(ms >= 30 && ms < 1000, "usleep(30 ms) and clock_gettime");
    unsigned char r1[16] = {0}, r2[16] = {0};
    CHECK(getrandom(r1, 16, 0) == 16 && getrandom(r2, 16, 0) == 16 && memcmp(r1, r2, 16), "getrandom");
    char cwd[64];
    CHECK(chdir("/home") == 0 && getcwd(cwd, sizeof cwd) && !strcmp(cwd, "/home"), "chdir + getcwd");
    double complex z = (1.0 + 2.0 * I) * (3.0 - 1.0 * I);
    char text[64];
    snprintf(text, sizeof text, "%.3f %g %g", 3.14159265, creal(z), cimag(z));
    CHECK(!strcmp(text, "3.142 5 5"), "printf of floats, complex multiplication");
    CHECK(strtod("2.5e3", NULL) == 2500.0, "strtod");
}

/* ---- stage SE1: memory -------------------------------------------------------------- */

static long free_kib(void) {
    struct sysinfo si;
    return sysinfo(&si) == 0 ? (long)(si.freeram * si.mem_unit / 1024) : -1;
}

static void test_memory_sharing(void) {
    printf("memory sharing:\n");
    /* copy-on-write: a fork of 16 MiB of touched memory costs almost nothing until someone writes */
    size_t size = 16 << 20;
    char *big = malloc(size);
    if (!big) {
        CHECK(0, "malloc 16 MiB");
        return;
    }
    memset(big, 0x11, size);
    int p[2];
    pipe(p);
    long before = free_kib();
    pid_t pid = fork();
    if (pid == 0) {
        long after = free_kib();
        write(p[1], &after, sizeof after);
        for (size_t i = 0; i < size; i += 4096) big[i] = 0x22;   /* now the child gets its own copies */
        int ok = big[0] == 0x22 && big[size - 4096] == 0x22 && big[1] == 0x11;
        _exit(ok ? 0 : 1);
    }
    long after = -1;
    read(p[0], &after, sizeof after);
    close(p[0]);
    close(p[1]);
    int status;
    waitpid(pid, &status, 0);
    CHECK(before > 0 && after > 0 && before - after < 4096, "fork shares 16 MiB copy-on-write (less than 4 MiB used)");
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0, "the child's writes get private copies");
    CHECK(big[0] == 0x11 && big[size - 4096] == 0x11, "the parent's memory is unchanged");
    free(big);

    /* MAP_SHARED | MAP_ANONYMOUS across fork, with a futex between the processes */
    volatile int *shared = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    CHECK(shared != MAP_FAILED, "shared anonymous mmap");
    if (shared == MAP_FAILED) return;
    shared[0] = 0;
    shared[1] = 0;
    pid = fork();
    if (pid == 0) {
        for (int i = 0; i < 1000; i++) __atomic_add_fetch(&shared[1], 1, __ATOMIC_SEQ_CST);
        __atomic_store_n(&shared[0], 1, __ATOMIC_SEQ_CST);
        syscall(SYS_futex, &shared[0], FUTEX_WAKE, 1, NULL, NULL, 0);   /* not private: across processes */
        _exit(0);
    }
    while (__atomic_load_n(&shared[0], __ATOMIC_SEQ_CST) == 0)
        syscall(SYS_futex, &shared[0], FUTEX_WAIT, 0, NULL, NULL, 0);
    waitpid(pid, &status, 0);
    CHECK(shared[1] == 1000, "the child's writes to shared memory are seen by the parent");
    CHECK(1, "a shared futex wakes a waiter in another process");
    munmap((void *)shared, 4096);

    /* MAP_SHARED of a file: changes reach the file, and write() reaches the mapping */
    remove_tree("/tmp/shared.bin");
    int fd = open("/tmp/shared.bin", O_RDWR | O_CREAT | O_TRUNC, 0644);
    char zero[8192] = {0};
    write(fd, zero, sizeof zero);
    char *m = mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    CHECK(m != MAP_FAILED, "shared mmap of a file");
    if (m != MAP_FAILED) {
        strcpy(m + 5000, "written through the mapping");
        char back[32] = {0};
        CHECK(pread(fd, back, 27, 5000) == 27 && !strcmp(back, "written through the mapping"),
              "read() sees what the mapping wrote");
        CHECK(m[100] == 0, "the first page is mapped (and now in memory)");   /* so write() must update it */
        pwrite(fd, "via write()", 11, 100);
        CHECK(!memcmp(m + 100, "via write()", 11), "the mapping sees what write() wrote");
        pid = fork();
        if (pid == 0) {
            strcpy(m + 200, "from the child");
            _exit(0);
        }
        waitpid(pid, &status, 0);
        CHECK(!strcmp(m + 200, "from the child"), "a forked child writes the same file pages");
        CHECK(msync(m, 8192, MS_SYNC) == 0 && munmap(m, 8192) == 0, "msync + munmap");
    }
    close(fd);
    fd = open("/tmp/shared.bin", O_RDONLY);
    char back[16] = {0};
    CHECK(fd >= 0 && pread(fd, back, 14, 200) == 14 && !strcmp(back, "from the child"), "the file keeps the changes");
    close(fd);
    unlink("/tmp/shared.bin");
    CHECK(mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, open("/etc/motd", O_RDONLY), 0) == MAP_FAILED &&
              errno == EACCES,
          "a writable shared mapping needs a file opened for writing");

    /* mremap */
    char *r = mmap(NULL, 2 * 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    mmap(r + 2 * 4096, 4096, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);   /* a neighbour: no room */
    strcpy(r, "keep me");
    strcpy(r + 4096, "and me");
    char *moved = mremap(r, 2 * 4096, 64 * 4096, MREMAP_MAYMOVE);
    CHECK(moved != MAP_FAILED && moved != r && !strcmp(moved, "keep me") && !strcmp(moved + 4096, "and me"),
          "mremap moves a mapping that cannot grow in place, with its contents");
    CHECK(moved != MAP_FAILED && (moved[64 * 4096 - 1] = 1) == 1, "the grown part is usable");
    char *same = mremap(moved, 64 * 4096, 128 * 4096, 0);
    CHECK(same == moved || same == MAP_FAILED, "mremap without MAYMOVE grows in place or fails");
    munmap(r + 2 * 4096, 4096);
    munmap(same != MAP_FAILED ? same : moved, same != MAP_FAILED ? 128 * 4096 : 64 * 4096);
}

/* ---- stage SE1: execve with threads, clock and file times --------------------------------- */

static void *sleeper(void *arg) {
    (void)arg;
    for (;;) sleep(10);
    return NULL;
}

static void test_exec_threads_and_time(void) {
    printf("execve with threads, time:\n");
    pid_t pid = fork();
    if (pid == 0) {
        pthread_t t[3];
        for (int i = 0; i < 3; i++) pthread_create(&t[i], NULL, sleeper, NULL);
        char *argv[] = {(char *)self_path, "exec-child", "arg with spaces", NULL};
        char *envp[] = {"OPALINE_TEST=yes", NULL};
        execve(self_path, argv, envp);
        _exit(100 + errno);
    }
    int status;
    waitpid(pid, &status, 0);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 7, "execve from a process with 4 threads");

    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    CHECK(now.tv_sec > 1767225600, "the real clock is past 2026-01-01");
    remove_tree("/tmp/times.txt");
    int fd = open("/tmp/times.txt", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    write(fd, "x", 1);
    close(fd);
    struct stat st;
    stat("/tmp/times.txt", &st);
    CHECK(st.st_mtime >= now.tv_sec - 5 && st.st_mtime <= now.tv_sec + 5, "a new file's mtime is now");
    struct timespec times[2] = {{1000000000, 0}, {1234567890, 500}};
    CHECK(utimensat(AT_FDCWD, "/tmp/times.txt", times, 0) == 0 && stat("/tmp/times.txt", &st) == 0 &&
              st.st_mtime == 1234567890 && st.st_mtim.tv_nsec == 500 && st.st_atime == 1000000000,
          "utimensat sets both times");
    unlink("/tmp/times.txt");
}

/* ---- stage SE1: users and permissions ------------------------------------------------------- */

static int stime_check(void);

static int copy_file(const char *from, const char *to, mode_t mode) {
    int in = open(from, O_RDONLY), out = open(to, O_WRONLY | O_CREAT | O_TRUNC, mode);
    char buf[4096];
    ssize_t n;
    int ok = in >= 0 && out >= 0;
    while (ok && (n = read(in, buf, sizeof buf)) > 0) ok = write(out, buf, (size_t)n) == n;
    close(in);
    close(out);
    return ok;
}

static int unprivileged_checks(void) {   /* runs as user 1000 in a child; returns the number of failures */
    int bad = 0;
#define SUB(cond) bad += !(cond)
    SUB(getuid() == 1000 && geteuid() == 1000 && getgid() == 1000);
    SUB(open("/tmp/perm/secret", O_RDONLY) < 0 && errno == EACCES);       /* 0600 root */
    SUB(access("/tmp/perm/secret", R_OK) < 0 && access("/tmp/perm/secret", F_OK) == 0);
    SUB(open("/tmp/perm/x", O_WRONLY | O_CREAT, 0644) < 0 && errno == EACCES);   /* 0755 root directory */
    SUB(unlink("/tmp/perm/public") < 0 && errno == EACCES);
    int fd = open("/tmp/mine.txt", O_WRONLY | O_CREAT | O_TRUNC, 0644);   /* /tmp is 1777 */
    SUB(fd >= 0);
    close(fd);
    struct stat st;
    SUB(stat("/tmp/mine.txt", &st) == 0 && st.st_uid == 1000 && st.st_gid == 1000);
    SUB(unlink("/tmp/rootfile") < 0 && errno == EPERM);                   /* sticky /tmp, root's file */
    SUB(chmod("/tmp/perm/public", 0777) < 0 && errno == EPERM);
    SUB(chown("/tmp/mine.txt", 0, 0) < 0 && errno == EPERM);
    SUB(chmod("/tmp/mine.txt", 0600) == 0);
    SUB(unlink("/tmp/mine.txt") == 0);
    SUB(setuid(0) < 0 && errno == EPERM);
    SUB(kill(getppid(), 0) < 0 && errno == EPERM);                        /* the parent is root */
    SUB(reboot(RB_POWER_OFF) < 0 && errno == EPERM);
    SUB(stime_check());
    /* a set-user-id program owned by root runs with euid 0 */
    pid_t pid = fork();
    if (pid == 0) {
        char *argv[] = {"/tmp/suid-posixtest", "suid-child", NULL};
        execve(argv[0], argv, environ);
        _exit(99);
    }
    int status;
    waitpid(pid, &status, 0);
    SUB(WIFEXITED(status) && WEXITSTATUS(status) == 5);
    /* a file without x for others cannot be run */
    pid = fork();
    if (pid == 0) {
        char *argv[] = {"/tmp/perm/noexec", NULL};
        execve(argv[0], argv, environ);
        _exit(errno == EACCES ? 6 : 98);
    }
    waitpid(pid, &status, 0);
    SUB(WIFEXITED(status) && WEXITSTATUS(status) == 6);
#undef SUB
    return bad;
}

static int stime_check(void) {
    struct timespec t = {1000, 0};
    return clock_settime(CLOCK_REALTIME, &t) < 0 && errno == EPERM;
}

static void test_permissions(void) {
    printf("users and permissions:\n");
    CHECK(getuid() == 0 && geteuid() == 0, "the system starts as root");
    remove_tree("/tmp/perm");
    remove_tree("/tmp/mine.txt");
    remove_tree("/tmp/rootfile");
    remove_tree("/tmp/suid-posixtest");
    mkdir("/tmp/perm", 0755);
    int fd = open("/tmp/perm/secret", O_WRONLY | O_CREAT | O_TRUNC, 0600);
    write(fd, "s", 1);
    close(fd);
    close(open("/tmp/perm/public", O_WRONLY | O_CREAT | O_TRUNC, 0666));
    close(open("/tmp/rootfile", O_WRONLY | O_CREAT | O_TRUNC, 0666));
    struct stat st;
    stat("/tmp/perm/public", &st);
    CHECK((st.st_mode & 0777) == 0644, "the umask (022) applies to new files");
    mode_t old = umask(077);
    close(open("/tmp/perm/private", O_WRONLY | O_CREAT | O_TRUNC, 0666));
    stat("/tmp/perm/private", &st);
    CHECK(old == 022 && (st.st_mode & 0777) == 0600, "umask(077)");
    umask(old);
    CHECK(stat("/tmp", &st) == 0 && (st.st_mode & 07777) == 01777, "/tmp is 1777 (sticky)");
    CHECK(copy_file(self_path, "/tmp/suid-posixtest", 0755) && chmod("/tmp/suid-posixtest", 04755) == 0 &&
              stat("/tmp/suid-posixtest", &st) == 0 && (st.st_mode & 04000),
          "chmod 04755 (set-user-id)");
    CHECK(copy_file(self_path, "/tmp/perm/noexec", 0744), "a program only root may run (0744)");
    CHECK(chown("/tmp/perm/private", 1000, 100) == 0 && stat("/tmp/perm/private", &st) == 0 && st.st_uid == 1000 &&
              st.st_gid == 100,
          "root gives a file away (chown)");
    pid_t pid = fork();
    if (pid == 0) {
        setgroups(0, NULL);
        if (setgid(1000) || setuid(1000)) _exit(200);
        _exit(unprivileged_checks());
    }
    int status;
    waitpid(pid, &status, 0);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0, "as user 1000: permissions refuse and allow as they should");
    if (!WIFEXITED(status) || WEXITSTATUS(status)) printf("       (%d checks failed as user 1000)\n", WEXITSTATUS(status));
    CHECK(access("/tmp/perm/secret", R_OK | W_OK) == 0, "root reads and writes anything");
    unlink("/tmp/perm/secret");
    unlink("/tmp/perm/public");
    unlink("/tmp/perm/private");
    unlink("/tmp/perm/noexec");
    unlink("/tmp/suid-posixtest");
    unlink("/tmp/rootfile");
    rmdir("/tmp/perm");
}

/* ---- stage SE1: job control ------------------------------------------------------------------ */

static volatile sig_atomic_t chld_count, usr1_count;
static void on_chld(int sig) { chld_count += sig == SIGCHLD; }
static void on_usr1_job(int sig) { usr1_count += sig == SIGUSR1; }

static void test_jobs(void) {
    printf("job control:\n");
    struct sigaction sa = {0};
    sa.sa_handler = on_chld;
    sa.sa_flags = SA_RESTART;   /* waitpid must not fail with EINTR because of it */
    sigaction(SIGCHLD, &sa, NULL);

    pid_t pid = fork();
    if (pid == 0) {
        for (;;) pause();
    }
    int status;
    CHECK(kill(pid, SIGSTOP) == 0 && waitpid(pid, &status, WUNTRACED) == pid && WIFSTOPPED(status) &&
              WSTOPSIG(status) == SIGSTOP,
          "SIGSTOP stops a child (waitpid WUNTRACED)");
    CHECK(kill(pid, SIGCONT) == 0 && waitpid(pid, &status, WCONTINUED) == pid && WIFCONTINUED(status),
          "SIGCONT continues it (waitpid WCONTINUED)");
    CHECK(kill(pid, SIGTSTP) == 0 && waitpid(pid, &status, WUNTRACED) == pid && WIFSTOPPED(status) &&
              WSTOPSIG(status) == SIGTSTP,
          "SIGTSTP (Ctrl+Z) stops it too");
    kill(pid, SIGKILL);
    CHECK(waitpid(pid, &status, 0) == pid && WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL,
          "SIGKILL ends a stopped child");
    CHECK(chld_count >= 3, "SIGCHLD arrives for stop, continue and end");

    /* a read interrupted by a stop starts again after SIGCONT instead of failing with EINTR */
    int p[2];
    pipe(p);
    pid = fork();
    if (pid == 0) {
        close(p[1]);
        char buf[8] = {0};
        ssize_t n = read(p[0], buf, sizeof buf);
        _exit(n == 5 && !memcmp(buf, "hello", 5) ? 0 : n < 0 ? 100 + errno : 1);
    }
    close(p[0]);
    struct timespec ms20 = {0, 20 * 1000000};
    nanosleep(&ms20, NULL);   /* let it block in read() */
    kill(pid, SIGSTOP);
    waitpid(pid, &status, WUNTRACED);
    kill(pid, SIGCONT);
    nanosleep(&ms20, NULL);
    signal(SIGPIPE, SIG_IGN);   /* if the child is gone already, report it instead of dying */
    write(p[1], "hello", 5);
    signal(SIGPIPE, SIG_DFL);
    close(p[1]);
    waitpid(pid, &status, 0);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0, "a system call stopped in the middle starts again");
    if (!WIFEXITED(status) || WEXITSTATUS(status)) printf("       (child status 0x%x)\n", status);

    /* process groups and sessions */
    CHECK(getpgrp() == getpgid(0) && getsid(0) > 0, "getpgrp, getpgid, getsid");
    signal(SIGUSR1, on_usr1_job);
    pid_t a = fork();
    if (a == 0) {
        setpgid(0, 0);
        for (;;) pause();
    }
    setpgid(a, a);   /* both sides set it, as shells do */
    pid_t b = fork();
    if (b == 0) {
        setpgid(0, a);
        for (;;) pause();
    }
    setpgid(b, a);
    nanosleep(&ms20, NULL);
    CHECK(getpgid(a) == a && getpgid(b) == a, "setpgid puts two children in one group");
    CHECK(kill(-a, SIGTERM) == 0, "kill(-pgid) signals the group");
    int st1, st2;
    waitpid(a, &st1, 0);
    waitpid(b, &st2, 0);
    CHECK(WIFSIGNALED(st1) && WIFSIGNALED(st2), "both members of the group got it");
    raise(SIGUSR1);
    CHECK(kill(0, SIGUSR1) == 0 && usr1_count == 2, "kill(0) signals the caller's own group");
    pid = fork();
    if (pid == 0) _exit(setsid() == getpid() && getsid(0) == getpid() && getpgrp() == getpid() ? 0 : 1);
    waitpid(pid, &status, 0);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0, "setsid makes a new session");
    signal(SIGCHLD, SIG_DFL);
    signal(SIGUSR1, SIG_DFL);
}

/* ---- stage SE2: symbolic and hard links ------------------------------------------------------ */

static void test_links(void) {
    printf("links:\n");
    remove_tree("/tmp/lk");
    mkdir("/tmp/lk", 0755);
    mkdir("/tmp/lk/real", 0755);
    int fd = open("/tmp/lk/real/target.txt", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    write(fd, "hello links", 11);
    close(fd);
    CHECK(symlink("real/target.txt", "/tmp/lk/sym") == 0, "symlink");
    char buf[64] = {0};
    CHECK(readlink("/tmp/lk/sym", buf, sizeof buf) == 15 && !memcmp(buf, "real/target.txt", 15), "readlink gives the target");
    struct stat st, lst;
    CHECK(lstat("/tmp/lk/sym", &lst) == 0 && S_ISLNK(lst.st_mode) && lst.st_size == 15, "lstat sees the link itself");
    CHECK(stat("/tmp/lk/sym", &st) == 0 && S_ISREG(st.st_mode) && st.st_size == 11, "stat follows the link");
    fd = open("/tmp/lk/sym", O_RDONLY);
    memset(buf, 0, sizeof buf);
    CHECK(fd >= 0 && read(fd, buf, sizeof buf) == 11 && !strcmp(buf, "hello links"), "open follows a relative link");
    close(fd);
    CHECK(open("/tmp/lk/sym", O_RDONLY | O_NOFOLLOW) < 0 && errno == ELOOP, "O_NOFOLLOW refuses a link");
    symlink("/tmp/lk/nowhere", "/tmp/lk/dangling");
    CHECK(stat("/tmp/lk/dangling", &st) < 0 && errno == ENOENT && lstat("/tmp/lk/dangling", &lst) == 0,
          "a dangling link: stat fails, lstat works");
    symlink("loop2", "/tmp/lk/loop1");
    symlink("loop1", "/tmp/lk/loop2");
    CHECK(open("/tmp/lk/loop1", O_RDONLY) < 0 && errno == ELOOP, "a loop of links gives ELOOP");
    CHECK(symlink("/tmp/lk/real", "/tmp/lk/dir") == 0 && access("/tmp/lk/dir/target.txt", R_OK) == 0,
          "an absolute link to a directory works in the middle of a path");
    char cwd[128];
    CHECK(chdir("/tmp/lk/dir") == 0 && getcwd(cwd, sizeof cwd) && !strcmp(cwd, "/tmp/lk/real"),
          "chdir through a link: getcwd shows the real path");
    chdir("/");
    char *real = realpath("/tmp/lk/dir/../sym", NULL);
    CHECK(real && !strcmp(real, "/tmp/lk/real/target.txt"), "realpath resolves every link");
    free(real);
    DIR *d = opendir("/tmp/lk");
    int lnk = 0;
    struct dirent *e;
    while (d && (e = readdir(d)))
        if (!strcmp(e->d_name, "sym") && e->d_type == DT_LNK) lnk = 1;
    if (d) closedir(d);
    CHECK(lnk, "readdir reports DT_LNK");
    CHECK(rename("/tmp/lk/sym", "/tmp/lk/sym2") == 0 && lstat("/tmp/lk/sym2", &lst) == 0 && S_ISLNK(lst.st_mode),
          "a renamed link is still a link");
    CHECK(unlink("/tmp/lk/sym2") == 0 && access("/tmp/lk/real/target.txt", F_OK) == 0, "unlink removes the link, not the target");
    CHECK(chmod("/tmp/lk/dir", 0700) == 0 && stat("/tmp/lk/real", &st) == 0 && (st.st_mode & 0777) == 0700,
          "chmod through a link changes the target");
    chmod("/tmp/lk/real", 0755);

    /* hard links */
    CHECK(link("/tmp/lk/real/target.txt", "/tmp/lk/hard") == 0, "link");
    struct stat a, b;
    CHECK(stat("/tmp/lk/real/target.txt", &a) == 0 && stat("/tmp/lk/hard", &b) == 0 && a.st_ino == b.st_ino &&
              a.st_nlink == 2, "both names are the same file (2 links)");
    fd = open("/tmp/lk/hard", O_WRONLY | O_APPEND);
    write(fd, "!", 1);
    close(fd);
    CHECK(stat("/tmp/lk/real/target.txt", &a) == 0 && a.st_size == 12, "writing through one name changes the other");
    CHECK(unlink("/tmp/lk/real/target.txt") == 0 && stat("/tmp/lk/hard", &b) == 0 && b.st_nlink == 1 && b.st_size == 12,
          "the file lives on under its other name");
    CHECK(link("/tmp/lk/real", "/tmp/lk/dirhard") < 0 && errno == EPERM, "no hard links to directories");
    CHECK(link("/tmp/lk/hard", "/tmp/lk/dir") < 0 && errno == EEXIST, "link onto an existing name gives EEXIST");
    const char *gone[] = {"/tmp/lk/hard", "/tmp/lk/dangling", "/tmp/lk/loop1", "/tmp/lk/loop2", "/tmp/lk/dir"};
    for (unsigned i = 0; i < sizeof gone / sizeof gone[0]; i++) unlink(gone[i]);
    CHECK(rmdir("/tmp/lk/real") == 0 && rmdir("/tmp/lk") == 0, "everything cleaned up");
}

/* ---- terminal, select, O_NONBLOCK (SE3) --------------------------------------------------- */

static long ms_since(const struct timespec *t0) {
    struct timespec t1;
    clock_gettime(CLOCK_MONOTONIC, &t1);
    return (t1.tv_sec - t0->tv_sec) * 1000 + (t1.tv_nsec - t0->tv_nsec) / 1000000;
}

static void test_terminal(void) {
    printf("terminal (termios):\n");
    struct termios orig, t;
    CHECK(isatty(0) && tcgetattr(0, &orig) == 0, "tcgetattr on the terminal");
    CHECK((orig.c_lflag & (ICANON | ECHO | ISIG)) == (ICANON | ECHO | ISIG) && (orig.c_iflag & ICRNL) &&
              orig.c_cc[VMIN] == 1 && orig.c_cc[VINTR] == 3 && orig.c_cc[VERASE] == 0x7F,
          "it starts canonical, with echo, signal keys and CR -> NL");
    t = orig;
    t.c_lflag &= ~(tcflag_t)(ICANON | ECHO);
    t.c_cc[VMIN] = 0;
    t.c_cc[VTIME] = 0;
    /* Someone may press keys while this runs (during boot): TCSAFLUSH throws away what was typed,
       and each check that expects no input flushes again and gets a few tries, so a stray key
       cannot fail it. */
    struct termios back;
    CHECK(tcsetattr(0, TCSAFLUSH, &t) == 0 && tcgetattr(0, &back) == 0 && !(back.c_lflag & ICANON) &&
              back.c_cc[VMIN] == 0,
          "tcsetattr: raw mode, read back the same");
    char c;
    struct timespec t0;
    int ok = 0;
    for (int i = 0; i < 3 && !ok; i++) {
        tcflush(0, TCIFLUSH);
        clock_gettime(CLOCK_MONOTONIC, &t0);
        ok = read(0, &c, 1) == 0 && ms_since(&t0) < 1000;
    }
    CHECK(ok, "raw, VMIN=0 VTIME=0: read returns 0 at once");
    t.c_cc[VTIME] = 3;   /* tenths of a second */
    tcsetattr(0, TCSANOW, &t);
    int timed_out = 0, empty = 0;
    for (int i = 0; i < 3 && !(timed_out && empty); i++) {
        tcflush(0, TCIFLUSH);
        clock_gettime(CLOCK_MONOTONIC, &t0);
        long r = read(0, &c, 1);
        long took = ms_since(&t0);
        int n = -1;
        timed_out = r == 0 && took >= 250 && took < 2000;
        empty = ioctl(0, FIONREAD, &n) == 0 && n == 0;
    }
    CHECK(timed_out, "raw, VMIN=0 VTIME=3: read gives up after 0.3 s");
    CHECK(empty, "FIONREAD: nothing waiting");
    CHECK(tcsetattr(0, TCSAFLUSH, &orig) == 0 && tcgetattr(0, &back) == 0 && (back.c_lflag & ICANON) &&
              (back.c_lflag & ECHO),
          "back to canonical mode");
    int fl = fcntl(0, F_GETFL);
    fcntl(0, F_SETFL, fl | O_NONBLOCK);
    ok = 0;
    for (int i = 0; i < 3 && !ok; i++) {
        tcflush(0, TCIFLUSH);
        errno = 0;
        ok = read(0, &c, 1) == -1 && errno == EAGAIN;
    }
    CHECK(ok, "O_NONBLOCK terminal: read gives EAGAIN, no wait");
    fcntl(0, F_SETFL, fl);
    struct winsize ws;
    CHECK(ioctl(0, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0 && ws.ws_row > 0, "TIOCGWINSZ: the size in cells");
    errno = 0;
    CHECK(ioctl(0, TCGETS, (void *)8) == -1 && errno == EFAULT, "TCGETS to a bad pointer: EFAULT");
}

static volatile sig_atomic_t usr1_seen;
static void on_usr1_seen(int s) {
    (void)s;
    usr1_seen = 1;
}

/* E7.1: socketpair(AF_UNIX, SOCK_STREAM), what asyncio's self-pipe needs */
static void test_socketpair(void) {
    printf("socketpair, send, recv, FIONBIO:\n");
    int sv[2];
    CHECK(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) == 0, "socketpair(AF_UNIX, SOCK_STREAM)");
    struct stat st;
    CHECK(fstat(sv[0], &st) == 0 && S_ISSOCK(st.st_mode), "fstat says S_IFSOCK");
    CHECK(fcntl(sv[1], F_GETFD) & FD_CLOEXEC, "SOCK_CLOEXEC sets FD_CLOEXEC");
    char buf[16] = {0};
    CHECK(send(sv[0], "ab", 2, 0) == 2 && recv(sv[1], buf, sizeof buf, 0) == 2 && memcmp(buf, "ab", 2) == 0,
          "send on one end, recv on the other");
    CHECK(write(sv[1], "cd", 2) == 2 && read(sv[0], buf, sizeof buf) == 2 && memcmp(buf, "cd", 2) == 0,
          "write and read work the other way");
    int on = 1;
    CHECK(ioctl(sv[0], FIONBIO, &on) == 0 && (fcntl(sv[0], F_GETFL) & O_NONBLOCK), "FIONBIO sets O_NONBLOCK");
    errno = 0;
    CHECK(recv(sv[0], buf, sizeof buf, 0) == -1 && errno == EAGAIN, "non-blocking recv with no data: EAGAIN");
    errno = 0;
    CHECK(recv(sv[1], buf, sizeof buf, MSG_DONTWAIT) == -1 && errno == EAGAIN, "MSG_DONTWAIT: EAGAIN");
    struct pollfd pf = {sv[1], POLLIN | POLLOUT, 0};
    CHECK(poll(&pf, 1, 0) == 1 && pf.revents == POLLOUT, "poll: writable, not readable");
    errno = 0;
    CHECK(sendto(sv[0], "x", 1, 0, (const struct sockaddr *)&st, 16) == -1 && errno == EISCONN,
          "sendto with an address: EISCONN");
    errno = 0;
    CHECK(recv(0, buf, 1, MSG_DONTWAIT) == -1 && errno == ENOTSOCK, "recv on a non-socket: ENOTSOCK");
    close(sv[1]);
    CHECK(recv(sv[0], buf, sizeof buf, 0) == 0, "recv after the peer closed: end of file");
    errno = 0;
    CHECK(send(sv[0], "x", 1, MSG_NOSIGNAL) == -1 && errno == EPIPE, "send to a closed peer: EPIPE");
    close(sv[0]);
    errno = 0;
    CHECK(socketpair(AF_INET, SOCK_STREAM, 0, sv) == -1 && errno == EAFNOSUPPORT, "AF_INET: EAFNOSUPPORT");
}

/* E7.3: what CPython calls at startup and in shutil: prctl names, socket names, sendfile,
   copy_file_range; and the calls musl makes by itself (membarrier, pwritev2 for pwrite) */
static void *name_thread(void *arg) {
    char *out = arg;
    int ok = prctl(PR_SET_NAME, (unsigned long)"a-thread-name-longer-than-15", 0UL, 0UL, 0UL) == 0;
    ok &= prctl(PR_GET_NAME, (unsigned long)out, 0UL, 0UL, 0UL) == 0;
    ok &= pthread_setname_np(pthread_self(), "worker") == 0;
    char again[16] = {0};
    ok &= pthread_getname_np(pthread_self(), again, sizeof again) == 0 && !strcmp(again, "worker");
    errno = 0;
    ok &= prctl(9999, 0UL, 0UL, 0UL, 0UL) == -1 && errno == EINVAL;
    return (void *)(intptr_t)ok;
}

static char e73_buf[100000];

static int fill_file(const char *path, int size) {
    int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
    for (int i = 0; i < size; i++) e73_buf[i] = (char)('a' + i % 23);
    if (write(fd, e73_buf, (size_t)size) != size) return -1;
    lseek(fd, 0, SEEK_SET);
    return fd;
}

static int same_bytes(int fd, int file_off, int size) {   /* fd's start holds bytes file_off.. of fill_file */
    if (pread(fd, e73_buf, (size_t)size, 0) != size) return 0;
    for (int i = 0; i < size; i++)
        if (e73_buf[i] != (char)('a' + (file_off + i) % 23)) return 0;
    return 1;
}

static void test_e73_syscalls(void) {
    printf("prctl, getsockname, sendfile, copy_file_range, pwritev2, membarrier:\n");
    pthread_t th;
    char got[16] = {0};
    void *ok = NULL;
    pthread_create(&th, NULL, name_thread, got);
    pthread_join(th, &ok);
    CHECK(ok && !strcmp(got, "a-thread-name-l"), "PR_SET_NAME keeps 15 bytes, PR_GET_NAME, pthread_[gs]etname_np, others EINVAL");

    int sv[2];
    socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
    struct sockaddr_storage ss;
    memset(&ss, 0x55, sizeof ss);
    socklen_t len = sizeof ss;
    int good = getsockname(sv[0], (struct sockaddr *)&ss, &len) == 0 && len == 2 && ss.ss_family == AF_UNIX;
    memset(&ss, 0x55, sizeof ss);
    len = 1;
    good &= getpeername(sv[1], (struct sockaddr *)&ss, &len) == 0 && len == 2 && ((unsigned char *)&ss)[1] == 0x55;
    CHECK(good, "getsockname/getpeername: unnamed AF_UNIX, length 2, at most len bytes copied");
    errno = 0;
    len = sizeof ss;
    good = getsockname(1000, (struct sockaddr *)&ss, &len) == -1 && errno == EBADF;
    errno = 0;
    good &= getpeername(0, (struct sockaddr *)&ss, &len) == -1 && errno == ENOTSOCK;
    errno = 0;
    len = (socklen_t)-1;
    good &= getsockname(sv[0], (struct sockaddr *)&ss, &len) == -1 && errno == EINVAL;
    CHECK(good, "getsockname/getpeername: EBADF, ENOTSOCK, EINVAL for a negative length");

    /* sendfile: 100000 bytes cross the 64 KiB bounce buffer */
    int in = fill_file("/tmp/e73-in", 100000);
    int out = open("/tmp/e73-out", O_RDWR | O_CREAT | O_TRUNC, 0644);
    CHECK(sendfile(out, in, NULL, 200000) == 100000 && lseek(in, 0, SEEK_CUR) == 100000 &&
          lseek(out, 0, SEEK_CUR) == 100000 && same_bytes(out, 0, 100000),
          "sendfile with no offset: copies to the end, advances both file offsets");
    off_t off = 10;
    ftruncate(out, 0);
    lseek(out, 0, SEEK_SET);
    lseek(in, 5, SEEK_SET);
    CHECK(sendfile(out, in, &off, 50) == 50 && off == 60 && lseek(in, 0, SEEK_CUR) == 5 && same_bytes(out, 10, 50),
          "sendfile with an offset: updates it, leaves the file offset");
    int p[2];
    pipe(p);
    off = 0;
    char pbuf[8] = {0};
    CHECK(sendfile(p[1], in, &off, 4) == 4 && read(p[0], pbuf, 8) == 4 && !memcmp(pbuf, "abcd", 4), "sendfile into a pipe");
    int wonly = open("/tmp/e73-in", O_WRONLY), app = open("/tmp/e73-out", O_WRONLY | O_APPEND);
    errno = 0;
    good = sendfile(out, wonly, NULL, 1) == -1 && errno == EBADF;
    errno = 0;
    good &= sendfile(out, p[0], NULL, 1) == -1 && errno == EINVAL;
    errno = 0;
    good &= sendfile(app, in, NULL, 1) == -1 && errno == EINVAL;
    off = -1;
    errno = 0;
    good &= sendfile(out, in, &off, 1) == -1 && errno == EINVAL;
    CHECK(good, "sendfile: EBADF (write-only input), EINVAL (pipe input, O_APPEND output, negative offset)");

    /* copy_file_range */
    ftruncate(out, 0);
    lseek(out, 0, SEEK_SET);
    lseek(in, 0, SEEK_SET);
    CHECK(copy_file_range(in, NULL, out, NULL, 1 << 27, 0) == 100000 && lseek(in, 0, SEEK_CUR) == 100000 &&
          lseek(out, 0, SEEK_CUR) == 100000 && same_bytes(out, 0, 100000) &&
          copy_file_range(in, NULL, out, NULL, 10, 0) == 0,
          "copy_file_range with no offsets: whole file, both offsets advance, 0 at the end");
    off_t oi = 100, oo = 3;
    lseek(in, 7, SEEK_SET);
    lseek(out, 9, SEEK_SET);
    CHECK(copy_file_range(in, &oi, out, &oo, 20, 0) == 20 && oi == 120 && oo == 23 && lseek(in, 0, SEEK_CUR) == 7 &&
          lseek(out, 0, SEEK_CUR) == 9 && pread(out, pbuf, 1, 3) == 1 && pbuf[0] == (char)('a' + 100 % 23),
          "copy_file_range with offsets: updates them, leaves the file offsets");
    int dir = open("/tmp", O_RDONLY | O_DIRECTORY);
    errno = 0;
    good = copy_file_range(in, NULL, out, NULL, 1, 1) == -1 && errno == EINVAL;
    errno = 0;
    good &= copy_file_range(dir, NULL, out, NULL, 1, 0) == -1 && errno == EISDIR;
    errno = 0;
    good &= copy_file_range(p[0], NULL, out, NULL, 1, 0) == -1 && errno == EINVAL;
    errno = 0;
    good &= copy_file_range(in, NULL, app, NULL, 1, 0) == -1 && errno == EBADF;
    errno = 0;
    good &= copy_file_range(wonly, NULL, out, NULL, 1, 0) == -1 && errno == EBADF;
    oi = 0, oo = 10;
    errno = 0;
    good &= copy_file_range(in, &oi, in, &oo, 20, 0) == -1 && errno == EINVAL;
    CHECK(good, "copy_file_range: EINVAL (flags, pipe, overlap), EISDIR, EBADF (O_APPEND, write-only input)");
    close(dir);
    close(wonly);

    /* pwritev2/preadv2 (musl's pwrite uses pwritev2 with RWF_NOAPPEND) and preadv/pwritev */
    char a[4] = "AB", b[4] = "CDE", r1[4] = {0}, r2[4] = {0};
    struct iovec wv[2] = {{a, 2}, {b, 3}}, rv[2] = {{r1, 2}, {r2, 3}};
    ftruncate(out, 0);
    lseek(out, 0, SEEK_SET);
    CHECK(syscall(SYS_pwritev2, out, wv, 2, 4L, 0L, 0) == 5 && lseek(out, 0, SEEK_CUR) == 0 &&
          syscall(SYS_preadv2, out, rv, 2, 4L, 0L, 0) == 5 && !memcmp(r1, "AB", 2) && !memcmp(r2, "CDE", 3),
          "pwritev2/preadv2 at an offset, file offset unchanged");
    memset(r1, 0, 4);
    lseek(out, 7, SEEK_SET);
    CHECK(syscall(SYS_preadv2, out, rv, 1, -1L, 0L, 0) == 2 && !memcmp(r1, "DE", 2) && lseek(out, 0, SEEK_CUR) == 9 &&
          syscall(SYS_pwritev2, out, wv, 1, -1L, 0L, RWF_HIPRI) == 2 && lseek(out, 0, SEEK_CUR) == 11,
          "preadv2/pwritev2 with offset -1 use and advance the file offset");
    errno = 0;
    good = syscall(SYS_preadv2, out, rv, 1, -2L, 0L, 0) == -1 && errno == EINVAL;
    errno = 0;
    good &= syscall(SYS_pwritev2, out, wv, 1, 0L, 0L, 0x10000) == -1 && errno == EOPNOTSUPP;
    errno = 0;
    good &= syscall(SYS_pwritev2, p[1], wv, 1, 0L, 0L, 0) == -1 && errno == ESPIPE;
    good &= syscall(SYS_pwritev2, p[1], wv, 1, -1L, 0L, 0) == 2 && read(p[0], pbuf, 8) == 2;
    CHECK(good, "preadv2/pwritev2: EINVAL (offset -2), EOPNOTSUPP (unknown flag), ESPIPE; a pipe with -1");
    CHECK(pwrite(app, "xy", 2, 0) == 2 && pread(out, pbuf, 2, 0) == 2 && !memcmp(pbuf, "xy", 2) &&
          syscall(SYS_pwritev2, app, wv, 1, 0L, 0L, 0) == 2 && lseek(out, 0, SEEK_END) == 13,
          "O_APPEND: pwrite (RWF_NOAPPEND) writes at its offset, pwritev2 without it appends");
    memset(r1, 0, 4);
    CHECK(preadv(out, rv, 1, 0) == 2 && !memcmp(r1, "xy", 2) && syscall(SYS_pwritev, out, wv, 1, 1L) == 2 &&
          pread(out, pbuf, 3, 0) == 3 && !memcmp(pbuf, "xAB", 3), "preadv/pwritev");
    close(app);
    close(p[0]);
    close(p[1]);
    close(in);
    close(out);
    close(sv[0]);
    close(sv[1]);
    unlink("/tmp/e73-in");
    unlink("/tmp/e73-out");

    /* membarrier (musl registers in pthread_create when the dynamic linker is in) */
    long q = syscall(SYS_membarrier, MEMBARRIER_CMD_QUERY, 0);
    CHECK(q > 0 && (q & MEMBARRIER_CMD_PRIVATE_EXPEDITED) && (q & MEMBARRIER_CMD_REGISTER_PRIVATE_EXPEDITED),
          "membarrier QUERY lists the private expedited commands");
    errno = 0;
    good = syscall(SYS_membarrier, MEMBARRIER_CMD_QUERY, 1) == -1 && errno == EINVAL;
    errno = 0;
    good &= syscall(SYS_membarrier, 1 << 20, 0) == -1 && errno == EINVAL;
    good &= syscall(SYS_membarrier, MEMBARRIER_CMD_REGISTER_PRIVATE_EXPEDITED, 0) == 0 &&
            syscall(SYS_membarrier, MEMBARRIER_CMD_PRIVATE_EXPEDITED, 0) == 0 &&
            syscall(SYS_membarrier, MEMBARRIER_CMD_GLOBAL, 0) == 0;
    CHECK(good, "membarrier: EINVAL (flags, unknown command); registered private expedited and global: 0");
    pid_t pid = fork();
    if (pid == 0) {
        execl(self_path, self_path, "membarrier-child", (char *)NULL);
        _exit(1);
    }
    int st = 0;
    waitpid(pid, &st, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 4, "membarrier after execve: EPERM until registered");
}

static void test_select(void) {
    printf("select, pselect, O_NONBLOCK:\n");
    int p[2];
    pipe(p);
    fd_set rd, wr;
    struct timeval tv = {0, 0};
    FD_ZERO(&rd);
    FD_SET(p[0], &rd);
    CHECK(select(p[0] + 1, &rd, NULL, NULL, &tv) == 0 && !FD_ISSET(p[0], &rd), "select: empty pipe not readable");
    write(p[1], "x", 1);
    int q[2];   /* writable means a 4 KiB write would not block (SE4): an empty pipe */
    pipe(q);
    FD_ZERO(&rd);
    FD_SET(p[0], &rd);
    FD_ZERO(&wr);
    FD_SET(q[1], &wr);
    int maxfd = p[0] > q[1] ? p[0] : q[1];
    CHECK(select(maxfd + 1, &rd, &wr, NULL, NULL) == 2 && FD_ISSET(p[0], &rd) && FD_ISSET(q[1], &wr),
          "select: readable and writable (2 bits set)");
    close(q[0]);
    close(q[1]);
    char c;
    read(p[0], &c, 1);
    FD_ZERO(&rd);
    FD_SET(p[0], &rd);
    tv.tv_sec = 0;
    tv.tv_usec = 150000;
    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    /* the system call itself: musl passes the kernel a copy of the timeval */
    int r = (int)syscall(SYS_select, p[0] + 1, &rd, NULL, NULL, &tv);
    long took = ms_since(&t0);
    CHECK(r == 0 && took >= 140 && took < 2000 && tv.tv_sec == 0 && tv.tv_usec == 0,
          "select: 0.15 s timeout, and the time left goes back (0)");
    FD_ZERO(&rd);
    FD_SET(40, &rd);
    errno = 0;
    CHECK(select(41, &rd, NULL, NULL, &tv) == -1 && errno == EBADF, "select on a closed fd: EBADF");

    /* pselect: SIGUSR1 is blocked; the mask given only while waiting lets it in */
    struct sigaction sa = {0};
    sa.sa_handler = on_usr1_seen;
    sigaction(SIGUSR1, &sa, NULL);
    sigset_t block, old, during, now;
    sigemptyset(&block);
    sigaddset(&block, SIGUSR1);
    sigprocmask(SIG_BLOCK, &block, &old);
    raise(SIGUSR1);
    CHECK(!usr1_seen, "SIGUSR1 blocked and pending");
    sigemptyset(&during);
    FD_ZERO(&rd);
    FD_SET(p[0], &rd);
    errno = 0;
    struct timespec limit = {1, 0};
    r = pselect(p[0] + 1, &rd, NULL, NULL, &limit, &during);
    sigprocmask(SIG_BLOCK, NULL, &now);
    CHECK(r == -1 && errno == EINTR && usr1_seen && sigismember(&now, SIGUSR1),
          "pselect: its mask lets the signal in (EINTR), the old mask comes back");
    sigprocmask(SIG_SETMASK, &old, NULL);
    struct timespec ts = {0, 50000000};
    FD_ZERO(&rd);
    FD_SET(p[0], &rd);
    CHECK(pselect(p[0] + 1, &rd, NULL, NULL, &ts, NULL) == 0, "pselect: 0.05 s timeout");
    close(p[1]);
    FD_ZERO(&rd);
    FD_SET(p[0], &rd);
    CHECK(select(p[0] + 1, &rd, NULL, NULL, NULL) == 1 && FD_ISSET(p[0], &rd) && read(p[0], &c, 1) == 0,
          "select: a pipe with no writers is readable (end of file)");
    close(p[0]);

    pipe(p);
    fcntl(p[0], F_SETFL, O_NONBLOCK);
    fcntl(p[1], F_SETFL, O_NONBLOCK);
    errno = 0;
    CHECK(read(p[0], &c, 1) == -1 && errno == EAGAIN, "O_NONBLOCK pipe: empty read gives EAGAIN");
    static char big[8192];
    CHECK(write(p[1], big, 4096) == 4096, "O_NONBLOCK pipe: 4 KiB fills it");
    errno = 0;
    CHECK(write(p[1], big, 1) == -1 && errno == EAGAIN, "full pipe: write gives EAGAIN");
    while (read(p[0], big, sizeof big) > 0) {}
    write(p[1], big, 100);
    CHECK(write(p[1], big, sizeof big) == 4096 - 100, "a big write takes only what fits");
    close(p[0]);
    close(p[1]);
}

/* ---- file system details (SE4) ------------------------------------------------------------- */

struct dent64 {
    uint64_t ino;
    int64_t off;
    unsigned short reclen;
    unsigned char type;
    char name[];
};

static void test_fs_details(void) {
    printf("file system details:\n");
    int p[2];
    static char page[4096];
    pipe(p);
    fcntl(p[0], F_SETFL, O_NONBLOCK);
    fcntl(p[1], F_SETFL, O_NONBLOCK);
    write(p[1], "x", 1);
    struct pollfd pf = {p[1], POLLOUT, 0};
    int pr = poll(&pf, 1, 0);
    errno = 0;
    CHECK(!(pr == 1 && (pf.revents & POLLOUT)) || write(p[1], page, sizeof page) == (ssize_t)sizeof page,
          "poll: POLLOUT only if a 4 KiB O_NONBLOCK write does not get EAGAIN");
    while (read(p[0], page, sizeof page) > 0) {}
    pf.revents = 0;
    CHECK(poll(&pf, 1, 0) == 1 && (pf.revents & POLLOUT), "poll: an empty pipe is writable");
    close(p[0]);
    close(p[1]);

    /* open with O_CREAT and links */
    struct stat st;
    remove_tree("/tmp/fs4");
    CHECK(mkdir("/tmp/fs4", 0755) == 0, "mkdir /tmp/fs4");
    symlink("/tmp/fs4/target", "/tmp/fs4/l");
    int fd = open("/tmp/fs4/l", O_WRONLY | O_CREAT, 0644);
    CHECK(fd >= 0 && stat("/tmp/fs4/target", &st) == 0 && S_ISREG(st.st_mode), "O_CREAT through a dangling link creates its target");
    if (fd >= 0) close(fd);
    errno = 0;
    CHECK(open("/tmp/fs4/l", O_WRONLY | O_CREAT | O_EXCL, 0644) < 0 && errno == EEXIST, "O_CREAT|O_EXCL on a link: EEXIST");
    symlink("/tmp/fs4/nothing", "/tmp/fs4/l2");
    errno = 0;
    CHECK(open("/tmp/fs4/l2", O_WRONLY | O_CREAT | O_EXCL, 0644) < 0 && errno == EEXIST && access("/tmp/fs4/nothing", F_OK) < 0,
          "O_CREAT|O_EXCL on a dangling link: EEXIST, nothing created");

    /* a trailing slash: the name must be a directory, and a link there is followed */
    errno = 0;
    CHECK(open("/tmp/fs4/new/", O_WRONLY | O_CREAT, 0644) < 0 && errno == EISDIR && access("/tmp/fs4/new", F_OK) < 0,
          "open(\"new/\", O_CREAT): EISDIR, nothing created");
    errno = 0;
    CHECK(stat("/tmp/fs4/target/", &st) < 0 && errno == ENOTDIR, "stat(\"file/\"): ENOTDIR");
    errno = 0;
    CHECK(open("/tmp/fs4/target/", O_RDONLY) < 0 && errno == ENOTDIR, "open(\"file/\"): ENOTDIR");
    CHECK(mkdir("/tmp/fs4/d/", 0755) == 0 && stat("/tmp/fs4/d", &st) == 0 && S_ISDIR(st.st_mode), "mkdir(\"dir/\") works");
    symlink("d", "/tmp/fs4/dl");
    CHECK(lstat("/tmp/fs4/dl/", &st) == 0 && S_ISDIR(st.st_mode), "lstat(\"link/\") follows the link");

    /* readdir while names go away: a removed entry is never returned */
    mkdir("/tmp/fs4/many", 0755);
    char path[64];
    for (int i = 0; i < 40; i++) {
        snprintf(path, sizeof path, "/tmp/fs4/many/file%02d", i);
        close(open(path, O_WRONLY | O_CREAT, 0644));
    }
    int seen[41] = {0}, gone[41] = {0}, bad = 0;
    int dfd = open("/tmp/fs4/many", O_RDONLY | O_DIRECTORY);
    char dbuf[40];   /* one entry per call */
    long n;
    while (dfd >= 0 && (n = syscall(SYS_getdents64, dfd, dbuf, sizeof dbuf)) > 0)
        for (long o = 0; o < n; o += ((struct dent64 *)(dbuf + o))->reclen) {
            const char *name = ((struct dent64 *)(dbuf + o))->name;
            if (strncmp(name, "file", 4)) continue;
            int k = atoi(name + 4);
            if (k < 0 || k >= 40 || gone[k] || seen[k]++) {
                bad++;
                continue;
            }
            for (int j = k; j <= k + 1 && j < 40; j++) {   /* this one, and the next before it is read */
                snprintf(path, sizeof path, "/tmp/fs4/many/file%02d", j);
                if (!gone[j] && unlink(path) == 0) gone[j] = 1;
            }
        }
    if (dfd >= 0) close(dfd);
    int all = 1;
    for (int i = 0; i < 40; i++)
        if (!gone[i]) all = 0;
    CHECK(dfd >= 0 && !bad && all, "readdir while unlinking: no name twice, none after its unlink");
    CHECK(rmdir("/tmp/fs4/many") == 0, "the directory is empty afterwards");

    /* rename of directories */
    struct stat before, after, b, dotdot;
    mkdir("/tmp/fs4/a", 0755);
    mkdir("/tmp/fs4/b", 0755);
    close(open("/tmp/fs4/a/inside", O_WRONLY | O_CREAT, 0644));
    stat("/tmp/fs4", &before);
    CHECK(rename("/tmp/fs4/a", "/tmp/fs4/b") == 0 && access("/tmp/fs4/a", F_OK) < 0 && access("/tmp/fs4/b/inside", F_OK) == 0,
          "rename a directory over an empty one");
    CHECK(stat("/tmp/fs4", &after) == 0 && after.st_nlink == before.st_nlink - 1, "the parent has one link less");
    mkdir("/tmp/fs4/c", 0755);
    errno = 0;
    CHECK(rename("/tmp/fs4/c", "/tmp/fs4/b") < 0 && errno == ENOTEMPTY, "onto a non-empty directory: ENOTEMPTY");
    errno = 0;
    CHECK(rename("/tmp/fs4/c", "/tmp/fs4/target") < 0 && errno == ENOTDIR, "a directory onto a file: ENOTDIR");
    errno = 0;
    CHECK(rename("/tmp/fs4/target", "/tmp/fs4/c") < 0 && errno == EISDIR, "a file onto a directory: EISDIR");
    mkdir("/tmp/fs4/b/e", 0755);
    stat("/tmp/fs4", &before);
    CHECK(rename("/tmp/fs4/c", "/tmp/fs4/b/e") == 0 && stat("/tmp/fs4", &after) == 0 && after.st_nlink == before.st_nlink - 1 &&
              stat("/tmp/fs4/b", &b) == 0 && b.st_nlink == 3 && stat("/tmp/fs4/b/e/..", &dotdot) == 0 && dotdot.st_ino == b.st_ino,
          "over an empty directory in another parent: link counts and \"..\"");
    const char *files[] = {"/tmp/fs4/target", "/tmp/fs4/l", "/tmp/fs4/l2", "/tmp/fs4/dl", "/tmp/fs4/b/inside"};
    for (unsigned i = 0; i < sizeof files / sizeof files[0]; i++) unlink(files[i]);
    CHECK(rmdir("/tmp/fs4/b/e") == 0 && rmdir("/tmp/fs4/b") == 0 && rmdir("/tmp/fs4/d") == 0 && rmdir("/tmp/fs4") == 0,
          "file system details cleaned up");
}

/* "posixtest rawkeys": raw mode, one line per key until q (x: exit without restoring the terminal). */
static int raw_keys(void) {
    struct termios orig, t;
    if (tcgetattr(0, &orig) < 0) return 2;
    t = orig;
    t.c_lflag &= ~(tcflag_t)(ICANON | ECHO);
    t.c_cc[VMIN] = 1;
    t.c_cc[VTIME] = 0;
    tcsetattr(0, TCSANOW, &t);
    printf("rawkeys: press keys, q quits\n");
    char c;
    while (read(0, &c, 1) == 1) {
        printf("key %d\n", (unsigned char)c);
        if (c == 'x') {
            printf("rawkeys: leaving raw\n");
            return 3;
        }
        if (c == 'q') break;
    }
    tcsetattr(0, TCSANOW, &orig);
    printf("rawkeys done\n");
    return 0;
}

/* "posixtest vmin": raw with VMIN=3 VTIME=5, one line per read() until q. Three keys typed quickly
   come back from one read; fewer come back once 0.5 s has passed after the last one. */
static int vmin_reads(void) {
    struct termios orig, t;
    if (tcgetattr(0, &orig) < 0) return 2;
    t = orig;
    t.c_lflag &= ~(tcflag_t)(ICANON | ECHO);
    t.c_cc[VMIN] = 3;
    t.c_cc[VTIME] = 5;
    tcsetattr(0, TCSAFLUSH, &t);
    printf("vmin: type keys, q quits\n");
    char buf[16];
    ssize_t n;
    while ((n = read(0, buf, sizeof buf)) > 0) {
        printf("vmin got %d bytes\n", (int)n);
        if (memchr(buf, 'q', (size_t)n)) break;
    }
    tcsetattr(0, TCSANOW, &orig);
    printf("vmin done\n");
    return 0;
}

/* "posixtest flushraw": what is typed (without Enter) during a 3 s sleep must be thrown away by
   tcsetattr(TCSAFLUSH) into raw mode, not handed to the next read. */
static int flush_raw(void) {
    struct termios orig, t;
    if (tcgetattr(0, &orig) < 0) return 2;
    printf("flushraw: type now\n");
    sleep(3);
    t = orig;
    t.c_lflag &= ~(tcflag_t)(ICANON | ECHO);
    t.c_cc[VMIN] = 0;
    t.c_cc[VTIME] = 5;
    tcsetattr(0, TCSAFLUSH, &t);
    char buf[16];
    ssize_t n = read(0, buf, sizeof buf);
    printf("\nflushraw got %d bytes\n", (int)n);
    tcsetattr(0, TCSANOW, &orig);
    return 0;
}

/* ---- stage SE4: signals and CPU state -------------------------------------------------------- */

/* Waits up to `ms` for the child, sending it `sig` every 10 ms meanwhile (0: none).
 * 0 if it had to be killed because it did not end. */
static int wait_poking(pid_t pid, int sig, int ms, int *status) {
    struct timespec ms5 = {0, 5 * 1000000};
    for (int i = 0; i < ms / 5; i++) {
        if (sig && i % 2 == 0) kill(pid, sig);
        if (waitpid(pid, status, WNOHANG) == pid) return 1;
        nanosleep(&ms5, NULL);
    }
    kill(pid, SIGKILL);
    waitpid(pid, status, 0);
    return 0;
}

static int exited_with(int status, int code) { return WIFEXITED(status) && WEXITSTATUS(status) == code; }

static void on_mxcsr(int sig, siginfo_t *info, void *ctx) {
    (void)sig, (void)info;
    ucontext_t *uc = ctx;
    uc->uc_mcontext.fpregs->mxcsr = 0x10000 | 0x1F80;   /* bit 16 is reserved on every CPU */
    uc->uc_mcontext.fpregs->mxcr_mask = 0xFFFFFFFF;    /* and the frame claims it is not */
}

static volatile sig_atomic_t nt_count;
static void on_nt(int sig, siginfo_t *info, void *ctx) {
    (void)sig, (void)info;
    nt_count++;
    ((ucontext_t *)ctx)->uc_mcontext.gregs[REG_EFL] |= 0x4000;   /* NT in the frame to return to */
}

static unsigned long read_rflags(void) {
    unsigned long f;
    __asm__ volatile("pushfq\n\tpopq %0" : "=r"(f));
    return f;
}

static int nt_child(void) {
    struct sigaction sa = {0};
    sa.sa_sigaction = on_nt;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGUSR1, &sa, NULL);
    __asm__ volatile("pushfq\n\torq $0x4000, (%%rsp)\n\tpopfq" ::: "cc", "memory");   /* NT=1 */
    raise(SIGUSR1);   /* system calls with NT=1, and one leaves through IRETQ (the handler) */
    int ok = nt_count == 1 && !(read_rflags() & 0x4000);
    raise(SIGUSR1);
    ok = ok && nt_count == 2 && !(read_rflags() & 0x4000);   /* sigreturn drops NT, as Linux does */
    return ok ? 0 : 1;
}

static char *cow_buf;
static int cow_pipe[2];
static void *cow_reader(void *arg) {
    (void)arg;
    return (void *)(intptr_t)read(cow_pipe[0], cow_buf, 8);
}

static volatile sig_atomic_t restart_hits;
static void on_restart(int sig) { restart_hits += sig == SIGUSR1; }
static void on_usr2_exit(int sig) { _exit(sig == SIGUSR2 ? 42 : 1); }

/* A call that waits for a signal or a time fails with EINTR after a SA_RESTART handler. */
static int no_restart_child(int kind) {
    if (kind == 0) {
        signal(SIGUSR1, on_restart);   /* musl's signal() sets SA_RESTART */
    } else {
        struct sigaction sa = {0};
        sa.sa_handler = on_restart;
        sa.sa_flags = SA_RESTART;
        sigaction(SIGUSR1, &sa, NULL);
    }
    sigset_t none;
    sigemptyset(&none);
    struct timespec five = {5, 0}, rem = {0, 0};
    fd_set rd;
    FD_ZERO(&rd);
    int r;
    switch (kind) {
    case 0: r = pause(); break;
    case 1: r = sigsuspend(&none); break;
    case 2: r = nanosleep(&five, &rem); break;
    case 3: r = poll(NULL, 0, -1); break;
    default: r = select(0, &rd, NULL, NULL, NULL); break;
    }
    if (r != -1 || errno != EINTR || !restart_hits) return 1;
    if (kind == 2 && !(rem.tv_sec < 5 && (rem.tv_sec > 0 || rem.tv_nsec > 0))) return 2;   /* the time left */
    return 0;
}

static stack_t alt_seen;
static int alt_change;
static void on_alt(int sig) {
    (void)sig;
    sigaltstack(NULL, &alt_seen);
    stack_t other = {.ss_sp = alt_seen.ss_sp, .ss_size = alt_seen.ss_size, .ss_flags = 0};
    alt_change = sigaltstack(&other, NULL) == -1 && errno == EPERM;
}

static void test_signals_cpu(void) {
    printf("signals and CPU state:\n");
    int status;

    /* rt_sigreturn: MXCSR is checked against the CPU's mask, not the one in the frame */
    pid_t pid = fork();
    if (pid == 0) {
        struct sigaction sa = {0};
        sa.sa_sigaction = on_mxcsr;
        sa.sa_flags = SA_SIGINFO;
        sigaction(SIGUSR1, &sa, NULL);
        raise(SIGUSR1);
        unsigned m;
        __asm__ volatile("stmxcsr %0" : "=m"(m));
        _exit(m == 0x1F80 ? 0 : 1);
    }
    waitpid(pid, &status, 0);
    CHECK(exited_with(status, 0), "a reserved MXCSR bit in a signal frame is dropped (the kernel survives)");

    /* NT (nested task) never reaches the kernel's IRETQ */
    pid = fork();
    if (pid == 0) _exit(nt_child());
    waitpid(pid, &status, 0);
    CHECK(exited_with(status, 0), "NT set by a program or in a signal frame does not break IRETQ");

    /* si_addr comes from the fault itself, even when another process faults meanwhile */
    long page = sysconf(_SC_PAGESIZE);
    char *none = mmap(NULL, 16 * page, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    pid_t busy = fork();
    if (busy == 0) {
        for (;;) {   /* page faults all the time */
            char *m = mmap(NULL, 64 * page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            for (int i = 0; m != MAP_FAILED && i < 64; i++) m[i * page] = 1;
            if (m != MAP_FAILED) munmap(m, 64 * page);
        }
    }
    struct sigaction sa = {0}, old_segv;
    sa.sa_sigaction = on_segv;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, &old_segv);
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    int n = 0, wrong = 0;
    for (;; n++) {
        if (n % 32 == 0) {
            clock_gettime(CLOCK_MONOTONIC, &t1);
            if ((t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000 > 600) break;
        }
        char *p = none + (n % 16) * page + n % 64;
        segv_addr = NULL;
        if (!faults(p, n & 1) || segv_addr != p) wrong++;
    }
    sigaction(SIGSEGV, &old_segv, NULL);
    kill(busy, SIGKILL);
    waitpid(busy, &status, 0);
    munmap(none, 16 * page);
    CHECK(n > 100 && wrong == 0, "si_addr is right while another process takes page faults");
    if (wrong) printf("       (%d of %d faults reported another address)\n", wrong, n);

    /* a read() blocked across fork(): its data goes to the caller's copy only (CR0.WP) */
    cow_buf = mmap(NULL, page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    memcpy(cow_buf, "original", 8);
    int sync[2];
    pipe(cow_pipe);
    pipe(sync);
    pthread_t th;
    pthread_create(&th, NULL, cow_reader, NULL);
    struct timespec ms30 = {0, 30 * 1000000};
    nanosleep(&ms30, NULL);   /* let it block in read() */
    pid = fork();
    if (pid == 0) {
        char c;
        read(sync[0], &c, 1);
        _exit(memcmp(cow_buf, "original", 8) ? 1 : 0);
    }
    write(cow_pipe[1], "changed!", 8);
    void *got = NULL;
    pthread_join(th, &got);
    write(sync[1], "x", 1);
    waitpid(pid, &status, 0);
    CHECK((intptr_t)got == 8 && !memcmp(cow_buf, "changed!", 8), "a read() blocked across fork() fills the buffer");
    CHECK(exited_with(status, 0), "the forked child's copy of that buffer is untouched (copy-on-write)");
    close(cow_pipe[0]), close(cow_pipe[1]), close(sync[0]), close(sync[1]);
    munmap(cow_buf, page);

    /* SA_RESTART does not restart the waits for a signal or a time */
    static const char *const names[5] = {"pause()", "sigsuspend()", "nanosleep()", "poll()", "select()"};
    for (int kind = 0; kind < 5; kind++) {
        pid = fork();
        if (pid == 0) _exit(no_restart_child(kind));
        char what[96];
        snprintf(what, sizeof what, "%s fails with EINTR after a SA_RESTART handler", names[kind]);
        CHECK(wait_poking(pid, SIGUSR1, 3000, &status) && exited_with(status, 0), what);
    }
    /* but a read() still starts again */
    int rp[2];
    pipe(rp);
    pid = fork();
    if (pid == 0) {
        struct sigaction ra = {0};
        ra.sa_handler = on_restart;
        ra.sa_flags = SA_RESTART;
        sigaction(SIGUSR1, &ra, NULL);
        close(rp[1]);
        char buf[4] = {0};
        _exit(read(rp[0], buf, 2) == 2 && !memcmp(buf, "hi", 2) && restart_hits ? 0 : 1);
    }
    close(rp[0]);
    for (int i = 0; i < 5; i++) {
        struct timespec ms10 = {0, 10 * 1000000};
        nanosleep(&ms10, NULL);
        kill(pid, SIGUSR1);
    }
    nanosleep(&ms30, NULL);
    write(rp[1], "hi", 2);
    close(rp[1]);
    CHECK(wait_poking(pid, 0, 3000, &status) && exited_with(status, 0), "a read() with a SA_RESTART handler starts again");

    /* sigsuspend ended by a stop: the mask it restores lets a pending signal in at once */
    int ready[2];
    pipe(ready);
    pid = fork();
    if (pid == 0) {
        signal(SIGUSR2, on_usr2_exit);
        sigset_t m;
        sigemptyset(&m);
        sigaddset(&m, SIGUSR2);
        write(ready[1], "r", 1);
        sigsuspend(&m);   /* SIGUSR2 waits blocked; the stop ends the wait */
        _exit(1);
    }
    char c;
    read(ready[0], &c, 1);
    nanosleep(&ms30, NULL);
    kill(pid, SIGUSR2);
    kill(pid, SIGSTOP);
    waitpid(pid, &status, WUNTRACED);
    kill(pid, SIGCONT);
    CHECK(wait_poking(pid, 0, 2000, &status) && exited_with(status, 42),
          "after sigsuspend the restored mask delivers a pending signal at once");
    close(ready[0]), close(ready[1]);
    struct timespec zero = {0, 0};
    struct { const void *mask; size_t size; } bad = {(const void *)8, 8};
    CHECK(syscall(SYS_ppoll, NULL, 0, &zero, (void *)8, 8) == -1 && errno == EFAULT, "ppoll with a bad mask pointer: EFAULT");
    CHECK(syscall(SYS_pselect6, 0, NULL, NULL, NULL, &zero, &bad) == -1 && errno == EFAULT,
          "pselect6 with a bad mask pointer: EFAULT");
    sigset_t empty;
    sigemptyset(&empty);
    CHECK(syscall(SYS_ppoll, NULL, 0, &zero, &empty, 4) == -1 && errno == EINVAL, "ppoll with a wrong mask size: EINVAL");

    /* kill(-1): every process the caller may signal, but not the caller */
    int pp[2];
    pipe(pp);
    pid = fork();
    if (pid == 0) {
        uid_t uid = 20000 + (uid_t)(getpid() % 10000);   /* a user nobody else runs as */
        setgroups(0, NULL);
        if (setgid(uid) || setuid(uid)) _exit(200);
        pid_t victim = fork();
        if (victim == 0) {
            for (;;) pause();
        }
        write(pp[1], &victim, sizeof victim);
        struct timespec ms20 = {0, 20 * 1000000};
        nanosleep(&ms20, NULL);
        if (kill(-1, 0) != 0) _exit(2);
        if (kill(-1, SIGTERM) != 0) _exit(3);
        int st;
        if (waitpid(victim, &st, 0) != victim || !WIFSIGNALED(st) || WTERMSIG(st) != SIGTERM) _exit(4);
        _exit(0);
    }
    pid_t victim = 0;
    read(pp[0], &victim, sizeof victim);
    int done = wait_poking(pid, 0, 3000, &status);
    CHECK(done && exited_with(status, 0), "kill(-1) signals the caller's other processes, not itself");
    if (victim > 0) kill(victim, SIGKILL);   /* only left if the check failed */
    close(pp[0]), close(pp[1]);

    /* sigaltstack */
    stack_t s = {.ss_sp = malloc(SIGSTKSZ), .ss_size = SIGSTKSZ, .ss_flags = 0}, q;
    void *mine = s.ss_sp;
    CHECK(sigaltstack(&s, &s) == 0 && (s.ss_flags & SS_DISABLE) && sigaltstack(NULL, &q) == 0 && q.ss_sp == mine &&
              !(q.ss_flags & SS_DISABLE),
          "sigaltstack(&s, &s) installs s and returns the old one");
    stack_t on = {.ss_sp = mine, .ss_size = SIGSTKSZ, .ss_flags = SS_ONSTACK};
    CHECK(syscall(SYS_sigaltstack, &on, NULL) == 0, "sigaltstack accepts ss_flags SS_ONSTACK");
    struct sigaction aa = {0};
    aa.sa_handler = on_alt;
    aa.sa_flags = SA_ONSTACK;
    sigaction(SIGUSR1, &aa, NULL);
    raise(SIGUSR1);
    CHECK(alt_seen.ss_flags == SS_ONSTACK && alt_change, "on the alternate stack: SS_ONSTACK, and changing it gives EPERM");
    signal(SIGUSR1, SIG_DFL);
    stack_t off = {.ss_flags = SS_DISABLE};
    sigaltstack(&off, NULL);
    free(mine);
}

/* ---- stage SE4: memory limits --------------------------------------------------------------- */

static void test_memory_limits(void) {
    printf("memory limits:\n");
    const long page = 4096;

    /* a shared mapping of a file opened read-only can never become writable; a private one can */
    remove_tree("/tmp/readonly.bin");
    int fd = open("/tmp/readonly.bin", O_RDWR | O_CREAT | O_TRUNC, 0644);
    char text[4096];
    memset(text, 'r', sizeof text);
    write(fd, text, sizeof text);
    close(fd);
    fd = open("/tmp/readonly.bin", O_RDONLY);
    char *m = mmap(NULL, page, PROT_READ, MAP_SHARED, fd, 0);
    errno = 0;
    CHECK(m != MAP_FAILED && mprotect(m, page, PROT_READ | PROT_WRITE) == -1 && errno == EACCES,
          "mprotect cannot make a shared mapping of a read-only file writable");
    if (m != MAP_FAILED) munmap(m, page);
    char *pm = mmap(NULL, page, PROT_READ, MAP_PRIVATE, fd, 0);
    CHECK(pm != MAP_FAILED && mprotect(pm, page, PROT_READ | PROT_WRITE) == 0 && (pm[0] = 'w') == 'w',
          "a private mapping of the same file can (copy-on-write)");
    char back = 0;
    CHECK(pread(fd, &back, 1, 0) == 1 && back == 'r', "the file keeps its contents");
    if (pm != MAP_FAILED) munmap(pm, page);

    /* one file page mapped more than 65535 times (the old 16-bit page reference count) */
    enum { MAPS = 66000 };
    char *area = mmap(NULL, MAPS * page, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);   /* find room */
    int mapped = 0;
    if (area != MAP_FAILED) {
        munmap(area, MAPS * page);
        /* from the top down, so each new area is the lowest: the kernel finds it at once */
        for (int i = MAPS - 1; i >= 0; i--, mapped++) {
            volatile char *at = mmap(area + i * page, page, PROT_READ, MAP_SHARED | MAP_FIXED, fd, 0);
            if (at == MAP_FAILED || at[0] != 'r') break;
        }
        munmap(area, MAPS * page);
    }
    CHECK(mapped == MAPS, "one file page mapped and touched 66000 times");
    close(fd);
    unlink("/tmp/readonly.bin");

    /* brk: grow, mprotect the middle, shrink below it, grow again */
    char *cur = (char *)syscall(SYS_brk, 0);
    char *start = (char *)(((uintptr_t)cur + page - 1) & ~(uintptr_t)(page - 1));
    int grown = (char *)syscall(SYS_brk, start + 16 * page) == start + 16 * page;
    if (grown) memset(start, 'h', 16 * page);
    int prot = grown && mprotect(start + 8 * page, 2 * page, PROT_READ) == 0;
    int shrunk = (char *)syscall(SYS_brk, start + 4 * page) == start + 4 * page;
    int regrown = (char *)syscall(SYS_brk, start + 16 * page) == start + 16 * page;
    int usable = 0;
    if (regrown) {
        memset(start + 4 * page, 'g', 12 * page);   /* the read-only middle went with the shrink */
        usable = start[4 * page - 1] == 'h' && start[9 * page] == 'g';
    }
    syscall(SYS_brk, cur);   /* back to where malloc left it */
    CHECK(grown && prot && shrunk, "brk grows, its middle can be mprotected, brk shrinks below that");
    CHECK(regrown && usable, "brk grows again afterwards and the memory is usable");
}

/* ---- trailing slashes on names that are created or removed, brk over an mprotected top ---- */

static int err_of(int r) { return r < 0 ? errno : 0; }

static void test_slashes_and_brk(void) {
    printf("slashes and brk:\n");
    struct stat st;
    remove_tree("/tmp/sl");
    CHECK(mkdir("/tmp/sl", 0755) == 0, "mkdir /tmp/sl");
    close(open("/tmp/sl/f", O_WRONLY | O_CREAT, 0644));
    mkdir("/tmp/sl/d", 0755);
    symlink("d", "/tmp/sl/dl");
    symlink("f", "/tmp/sl/fl");

    /* as in Linux: "name/" asks for a directory, and a link there is the link, not its target */
    CHECK(err_of(unlink("/tmp/sl/f/")) == ENOTDIR && access("/tmp/sl/f", F_OK) == 0, "unlink(\"file/\"): ENOTDIR, file kept");
    CHECK(err_of(unlink("/tmp/sl/d/")) == EISDIR, "unlink(\"dir/\"): EISDIR");
    CHECK(err_of(unlink("/tmp/sl/dl/")) == ENOTDIR && lstat("/tmp/sl/dl", &st) == 0 && S_ISLNK(st.st_mode),
          "unlink(\"dirlink/\"): ENOTDIR, link kept");
    CHECK(err_of(unlink("/tmp/sl/none/")) == ENOENT, "unlink(\"missing/\"): ENOENT");
    CHECK(err_of(rmdir("/tmp/sl/dl/")) == ENOTDIR && lstat("/tmp/sl/dl", &st) == 0 && S_ISLNK(st.st_mode),
          "rmdir(\"dirlink/\"): ENOTDIR, link kept");
    CHECK(err_of(rename("/tmp/sl/f", "/tmp/sl/g/")) == ENOTDIR && access("/tmp/sl/f", F_OK) == 0 && access("/tmp/sl/g", F_OK) < 0,
          "rename(\"file\", \"new/\"): ENOTDIR, nothing moved");
    CHECK(err_of(rename("/tmp/sl/f/", "/tmp/sl/g")) == ENOTDIR && access("/tmp/sl/f", F_OK) == 0 && access("/tmp/sl/g", F_OK) < 0,
          "rename(\"file/\", \"new\"): ENOTDIR, nothing moved");
    CHECK(err_of(rename("/tmp/sl/f", "/tmp/sl/d/")) == ENOTDIR, "rename(\"file\", \"dir/\"): ENOTDIR");
    CHECK(err_of(rename("/tmp/sl/dl/", "/tmp/sl/g")) == ENOTDIR && lstat("/tmp/sl/dl", &st) == 0 && S_ISLNK(st.st_mode),
          "rename(\"dirlink/\", \"new\"): ENOTDIR, link kept");
    CHECK(rename("/tmp/sl/d/", "/tmp/sl/e/") == 0 && stat("/tmp/sl/e", &st) == 0 && S_ISDIR(st.st_mode) && rename("/tmp/sl/e/", "/tmp/sl/d") == 0,
          "rename(\"dir/\", \"new/\") works");
    CHECK(err_of(link("/tmp/sl/f", "/tmp/sl/g/")) == ENOENT && access("/tmp/sl/g", F_OK) < 0, "link(\"file\", \"new/\"): ENOENT, nothing made");
    CHECK(err_of(link("/tmp/sl/f", "/tmp/sl/fl/")) == EEXIST, "link(\"file\", \"existing/\"): EEXIST");
    CHECK(err_of(symlink("t", "/tmp/sl/s/")) == ENOENT && lstat("/tmp/sl/s", &st) < 0, "symlink(\"t\", \"new/\"): ENOENT, nothing made");
    CHECK(err_of(symlink("t", "/tmp/sl/f/")) == EEXIST, "symlink(\"t\", \"existing/\"): EEXIST");
    CHECK(mkdir("/tmp/sl/x/", 0755) == 0 && rmdir("/tmp/sl/x/") == 0, "mkdir(\"dir/\") and rmdir(\"dir/\") work");
    const char *names[] = {"/tmp/sl/f", "/tmp/sl/fl", "/tmp/sl/dl", "/tmp/sl/g", "/tmp/sl/s"};
    for (unsigned i = 0; i < sizeof names / sizeof names[0]; i++) unlink(names[i]);
    CHECK(rmdir("/tmp/sl/d") == 0 && rmdir("/tmp/sl") == 0, "slash tests cleaned up");

    /* brk grows over a top heap page that was mprotected: the new memory is still read-write
       (in a child: a SIGSEGV there is a failed check, not the end of the test) */
    pid_t pid = fork();
    if (pid == 0) {
        const long page = 4096;
        char *cur = (char *)syscall(SYS_brk, 0);
        char *start = (char *)(((uintptr_t)cur + page - 1) & ~(uintptr_t)(page - 1));
        if ((char *)syscall(SYS_brk, start + 4 * page) != start + 4 * page) _exit(2);
        memset(start, 'h', 4 * page);
        if (mprotect(start + 3 * page, page, PROT_READ) != 0) _exit(3);
        if ((char *)syscall(SYS_brk, start + 8 * page) != start + 8 * page) _exit(4);
        memset(start + 4 * page, 'g', 4 * page);
        if (mprotect(start + 7 * page, page, PROT_NONE) != 0) _exit(5);
        if ((char *)syscall(SYS_brk, start + 12 * page) != start + 12 * page) _exit(6);
        memset(start + 8 * page, 'n', 4 * page);
        _exit(start[3 * page] == 'h' && start[4 * page] == 'g' && start[8 * page] == 'n' ? 0 : 7);
    }
    int status = 0;
    CHECK(pid > 0 && waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0,
          "brk over a PROT_READ or PROT_NONE top page: the new memory is writable");
}

/* ---- stage SE4: kernel core (review fixes) -------------------------------------------------- */

static pthread_barrier_t exec_barrier;
static void *exec_racer(void *arg) {
    (void)arg;
    char *argv[] = {(char *)self_path, "exec-child", "arg with spaces", NULL};
    char *envp[] = {"OPALINE_TEST=yes", NULL};
    pthread_barrier_wait(&exec_barrier);
    execve(self_path, argv, envp);
    return NULL;   /* the other thread's execve won: this one ends with it */
}

static stack_t alt_old;
static int alt_old_err;
static void on_alt_old(int sig) {
    (void)sig;
    stack_t other = {.ss_sp = malloc(SIGSTKSZ), .ss_size = SIGSTKSZ, .ss_flags = 0};
    memset(&alt_old, 0x5A, sizeof alt_old);
    alt_old_err = sigaltstack(&other, &alt_old) == -1 ? errno : 0;
    free(other.ss_sp);
}

static void test_kernel_core(void) {
    printf("kernel core:\n");
    int status;

    /* kill(-1) reaches every process, however many: 80 of them, more than one batch of 64 */
    pid_t pid = fork();
    if (pid == 0) {
        uid_t uid = 30000 + (uid_t)(getpid() % 10000);   /* a user nobody else runs as */
        setsid();
        setgroups(0, NULL);
        if (setgid(uid) || setuid(uid)) _exit(200);
        enum { N = 80 };
        pid_t kids[N];
        for (int i = 0; i < N; i++) {
            if ((kids[i] = fork()) == 0) {
                for (;;) pause();
            }
            if (kids[i] < 0) _exit(2);
        }
        struct timespec ms10 = {0, 10 * 1000000};
        nanosleep(&ms10, NULL);
        if (kill(-1, SIGTERM) != 0) _exit(3);
        int dead = 0;
        for (int tries = 0; tries < 300 && dead < N; tries++) {   /* up to 3 s */
            int st;
            while (waitpid(-1, &st, WNOHANG) > 0) dead += WIFSIGNALED(st) && WTERMSIG(st) == SIGTERM;
            if (dead < N) nanosleep(&ms10, NULL);
        }
        for (int i = 0; i < N; i++) kill(kids[i], SIGKILL);   /* survivors, if the check fails */
        while (wait(NULL) > 0) {}
        _exit(dead == N ? 0 : 4);
    }
    int done = wait_poking(pid, 0, 10000, &status);
    CHECK(done && exited_with(status, 0), "kill(-1) as an ordinary user ends all 80 of its processes");

    /* two threads call execve at once: one wins, the other ends (no deadlock); a few rounds, since
       both must be inside execve together for the old deadlock */
    int rounds_ok = 0;
    for (int round = 0; round < 5; round++) {
        pid = fork();
        if (pid == 0) {
            pthread_barrier_init(&exec_barrier, NULL, 2);
            pthread_t t[2];
            for (int i = 0; i < 2; i++) pthread_create(&t[i], NULL, exec_racer, NULL);
            for (;;) pause();
        }
        rounds_ok += wait_poking(pid, 0, 5000, &status) && exited_with(status, 7);
    }
    CHECK(rounds_ok == 5, "two threads calling execve at once: one program runs");

    /* the terminal of a session whose leader exited is free again. Only when this test leads its
       session (as at boot): run from the shell, it would take the shell's terminal and could not
       take it back (TIOCSCTTY needs a session leader) */
    if (getsid(0) == getpid()) {
        pid = fork();
        if (pid == 0) _exit(setsid() > 0 && ioctl(0, TIOCSCTTY, 1) == 0 ? 0 : 1);   /* root takes it */
        waitpid(pid, &status, 0);
        int taken = exited_with(status, 0);
        pid = fork();
        if (pid == 0) {
            uid_t uid = 30000 + (uid_t)(getpid() % 10000);
            setsid();
            setgroups(0, NULL);
            if (setgid(uid) || setuid(uid)) _exit(200);
            _exit(ioctl(0, TIOCSCTTY, 0) == 0 ? 0 : 1);
        }
        waitpid(pid, &status, 0);
        CHECK(taken && exited_with(status, 0), "after a session leader with the terminal exits, another session takes it");
        CHECK(ioctl(0, TIOCSCTTY, 1) == 0 && tcgetpgrp(0) == getpgrp(), "and this test takes it back");
    } else {
        printf("  (not a session leader, as when run from the shell: the 2 terminal takeover checks are not run)\n");
    }

    /* sigaltstack on the alternate stack: EPERM, and the old stack is not written */
    stack_t s = {.ss_sp = malloc(SIGSTKSZ), .ss_size = SIGSTKSZ, .ss_flags = 0};
    sigaltstack(&s, NULL);
    struct sigaction aa = {0};
    aa.sa_handler = on_alt_old;
    aa.sa_flags = SA_ONSTACK;
    sigaction(SIGUSR1, &aa, NULL);
    raise(SIGUSR1);
    CHECK(alt_old_err == EPERM && all_bytes(&alt_old, 0x5A, sizeof alt_old),
          "sigaltstack failing with EPERM leaves the old stack untouched");
    signal(SIGUSR1, SIG_DFL);
    stack_t off = {.ss_flags = SS_DISABLE};
    sigaltstack(&off, NULL);
    free(s.ss_sp);
}

/* ---- stage SE4: futex words on a page another thread unmaps ------------------------------ */

static volatile uint32_t *futex_page;
static volatile int futex_stop;
static void *futex_unmap_waiter(void *arg) {
    int *odd = arg;   /* results other than 0, EAGAIN, EFAULT, ETIMEDOUT, EINTR */
    for (unsigned i = 0; !futex_stop; i++) {
        struct timespec t = {0, i % 2 ? 1000000 : 0};   /* 1 ms, or only a look at the word */
        long r = syscall(SYS_futex, futex_page, FUTEX_WAIT, 0, &t, NULL, 0);
        if (r != 0 && errno != EAGAIN && errno != EFAULT && errno != ETIMEDOUT && errno != EINTR) (*odd)++;
    }
    return NULL;
}

static void test_futex_unmap(void) {
    printf("futex and munmap:\n");
    /* FUTEX_WAIT reads the word with interrupts off: a page unmapped meanwhile by another thread
       must give EFAULT (or a fresh look), never a kernel fault */
    futex_page = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    void *where = (void *)futex_page;
    pthread_t t[3];
    int odd[3] = {0};
    futex_stop = 0;
    for (int i = 0; i < 3; i++) pthread_create(&t[i], NULL, futex_unmap_waiter, &odd[i]);
    int remapped = 0;
    for (int round = 0; round < 300; round++) {
        munmap(where, 4096);
        sched_yield();
        remapped += mmap(where, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == where;
        syscall(SYS_futex, futex_page, FUTEX_WAKE, 3, NULL, NULL, 0);
        sched_yield();
    }
    futex_stop = 1;
    syscall(SYS_futex, futex_page, FUTEX_WAKE, 3, NULL, NULL, 0);
    for (int i = 0; i < 3; i++) pthread_join(t[i], NULL);
    munmap(where, 4096);
    CHECK(remapped == 300 && !odd[0] && !odd[1] && !odd[2],
          "FUTEX_WAIT on a page unmapped and mapped again by another thread: 0, EAGAIN, EFAULT or ETIMEDOUT");
}

/* ---- interval timers and sysinfo (stage SE4) ------------------------------------------- */

static volatile sig_atomic_t alarms, vtalarms, profs;
static void on_alarm(int sig) { alarms += sig == SIGALRM; }
static void on_vtalarm(int sig) { vtalarms += sig == SIGVTALRM; }
static void on_prof(int sig) { profs += sig == SIGPROF; }

static long usec_left(int which) {
    struct itimerval it;
    if (getitimer(which, &it) != 0) return -1;
    return it.it_value.tv_sec * 1000000L + it.it_value.tv_usec;
}

static void sleep_ms(long ms) {
    struct timespec ts = {ms / 1000, ms % 1000 * 1000000};
    nanosleep(&ts, NULL);
}

static int wait_child(pid_t c) {
    int st = -1;
    while (waitpid(c, &st, 0) < 0 && errno == EINTR) {}
    return st;
}

/* User-mode work until *flag is set or `limit_ms` passed. */
static void spin_until(volatile sig_atomic_t *flag, long limit_ms) {
    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    while (!*flag && ms_since(&t0) < limit_ms)
        for (volatile int i = 0; i < 100000; i++) {}
}

/* Runs in a child process: without timers, pause() would wait for ever (test_timers sets a limit). */
static void timer_checks(void) {
    char what[160];
    struct sigaction sa = {0};
    sa.sa_handler = on_alarm;
    sigaction(SIGALRM, &sa, NULL);
    sa.sa_handler = on_vtalarm;
    sigaction(SIGVTALRM, &sa, NULL);
    sa.sa_handler = on_prof;
    sigaction(SIGPROF, &sa, NULL);

    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    CHECK(alarm(1) == 0, "alarm(1): no alarm was set (0)");
    errno = 0;
    int r = pause();
    long took = ms_since(&t0);
    snprintf(what, sizeof what, "alarm(1) + pause(): SIGALRM after 1 s, EINTR (%ld ms)", took);
    CHECK(r == -1 && errno == EINTR && alarms == 1 && took >= 990 && took < 3000, what);

    alarms = 0;
    struct itimerval it = {{0, 50000}, {0, 50000}}, old, zero = {{0, 0}, {0, 0}};
    clock_gettime(CLOCK_MONOTONIC, &t0);
    CHECK(setitimer(ITIMER_REAL, &it, NULL) == 0, "setitimer: ITIMER_REAL every 50 ms");
    while (ms_since(&t0) < 400) sleep_ms(10);
    int fired = alarms;
    setitimer(ITIMER_REAL, &zero, &old);
    snprintf(what, sizeof what, "the periodic timer fires 5-10 times in 0.4 s (%d)", fired);
    CHECK(fired >= 5 && fired <= 10, what);
    CHECK(old.it_interval.tv_sec == 0 && old.it_interval.tv_usec == 50000 && old.it_value.tv_sec == 0 &&
          old.it_value.tv_usec > 0 && old.it_value.tv_usec <= 50000,
          "setitimer returns the old interval and time left");
    sleep_ms(120);
    CHECK(alarms == fired && usec_left(ITIMER_REAL) == 0, "a stopped timer stays stopped");

    struct itimerval one = {{0, 0}, {1, 0}};
    setitimer(ITIMER_REAL, &one, NULL);
    long left1 = usec_left(ITIMER_REAL);
    sleep_ms(50);
    long left2 = usec_left(ITIMER_REAL);
    snprintf(what, sizeof what, "getitimer: the time left goes down (%ld, then %ld us)", left1, left2);
    CHECK(left1 > 900000 && left1 <= 1000000 && left2 > 0 && left2 <= left1 - 40000, what);
    CHECK(alarm(5) == 1, "alarm(5) returns what the 1 s timer had left (1)");
    CHECK(alarm(3) == 5, "alarm(3) returns the seconds left of alarm(5)");
    CHECK(syscall(SYS_alarm, 2) == 3, "the alarm system call rounds the seconds left (3)");
    CHECK(alarm(0) == 2 && usec_left(ITIMER_REAL) == 0, "alarm(0) returns the seconds left and stops it");
    alarms = 0;
    struct itimerval short_timer = {{0, 0}, {0, 100000}};
    setitimer(ITIMER_REAL, &short_timer, NULL);
    alarm(0);
    sleep_ms(200);
    CHECK(alarms == 0, "alarm(0) cancels a running timer: no SIGALRM");
    struct itimerval bad = {{0, 0}, {0, 1000000}};
    errno = 0;
    CHECK(setitimer(ITIMER_REAL, &bad, NULL) == -1 && errno == EINVAL, "setitimer: tv_usec 1000000 is EINVAL");
    errno = 0;
    CHECK(getitimer(7, &old) == -1 && errno == EINVAL, "getitimer: an unknown timer is EINVAL");

    /* fork: the child has no timer; execve keeps it */
    alarms = 0;
    struct itimerval t200 = {{0, 0}, {0, 200000}};
    setitimer(ITIMER_REAL, &t200, NULL);
    pid_t c = fork();
    if (c == 0) {
        signal(SIGALRM, SIG_DFL);   /* a SIGALRM would end the child */
        long left = usec_left(ITIMER_REAL);
        sleep_ms(400);
        _exit(left == 0 ? 0 : 1);
    }
    int st = wait_child(c);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0 && alarms == 1,
          "fork: the parent's timer fires, the child has none (no SIGALRM there)");
    c = fork();
    if (c == 0) {
        struct itimerval t30 = {{0, 0}, {30, 0}};
        setitimer(ITIMER_REAL, &t30, NULL);
        execl(self_path, self_path, "itimer-child", (char *)NULL);
        printf("itimer-child: execl: errno %d\n", errno);
        fflush(stdout);
        _exit(4);
    }
    st = wait_child(c);
    snprintf(what, sizeof what, "execve keeps the interval timer (and exit stops it) (status 0x%x)", st);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 6, what);

    /* ITIMER_VIRTUAL counts user time only; ITIMER_PROF user and system time */
    struct itimerval v1 = {{0, 0}, {1, 0}};
    setitimer(ITIMER_VIRTUAL, &v1, NULL);
    sleep_ms(100);
    long vleft = usec_left(ITIMER_VIRTUAL);
    setitimer(ITIMER_VIRTUAL, &zero, NULL);
    snprintf(what, sizeof what, "ITIMER_VIRTUAL does not count time asleep (%ld us left)", vleft);
    CHECK(vleft > 950000 && vleft <= 1000000, what);
    struct itimerval t20 = {{0, 0}, {0, 20000}};
    setitimer(ITIMER_VIRTUAL, &t20, NULL);
    spin_until(&vtalarms, 3000);
    CHECK(vtalarms == 1, "ITIMER_VIRTUAL: SIGVTALRM after 20 ms of user time");
    setitimer(ITIMER_PROF, &t20, NULL);
    spin_until(&profs, 3000);
    CHECK(profs == 1, "ITIMER_PROF: SIGPROF after 20 ms of CPU time");
}

static void test_timers(void) {
    printf("interval timers, sysinfo:\n");
    struct sysinfo si;
    CHECK(sysinfo(&si) == 0 && si.procs > 1, "sysinfo: procs counts the running tasks (> 1)");

    int p[2];
    pipe(p);
    int base_checks = checks, base_failures = failures;
    fflush(stdout);
    pid_t c = fork();
    if (c == 0) {
        close(p[0]);
        timer_checks();
        int counts[2] = {checks - base_checks, failures - base_failures};
        write(p[1], counts, sizeof counts);
        fflush(stdout);
        _exit(0);
    }
    close(p[1]);
    int counts[2] = {0, 0};
    fd_set rd;
    FD_ZERO(&rd);
    FD_SET(p[0], &rd);
    struct timeval limit = {20, 0};
    int r;
    while ((r = select(p[0] + 1, &rd, NULL, NULL, &limit)) < 0 && errno == EINTR) {}
    int done = r == 1 && read(p[0], counts, sizeof counts) == sizeof counts;
    if (!done) kill(c, SIGKILL);
    wait_child(c);
    close(p[0]);
    checks += counts[0];
    failures += counts[1];
    CHECK(done, "the timer checks finished within 20 s");
}

/* Writes `mib` MiB to `fd`, each MiB filled with its own letter ('a' + MiB number). */
static int write_mib(int fd, int mib) {
    char *buf = malloc(1 << 20);
    int ok = buf != NULL;
    for (int m = 0; m < mib && ok; m++) {
        memset(buf, 'a' + m % 26, 1 << 20);
        ok = write(fd, buf, 1 << 20) == 1 << 20;
    }
    free(buf);
    return ok;
}

static void test_fs_wave2(void) {
    printf("file systems (2):\n");

    /* unlink of a directory, "." and ".." included: EISDIR; rmdir(".") stays EINVAL */
    remove_tree("/tmp/w2dir");
    remove_tree("/tmp/w2big");
    mkdir("/tmp/w2dir", 0755);
    errno = 0;
    int r1 = unlink("/tmp/w2dir/.");
    int e1 = errno;
    errno = 0;
    int r2 = unlink("/tmp/w2dir/..");
    int e2 = errno;
    errno = 0;
    int r3 = unlink(".");
    int e3 = errno;
    CHECK(r1 == -1 && e1 == EISDIR && r2 == -1 && e2 == EISDIR && r3 == -1 && e3 == EISDIR,
          "unlink(\"dir/.\"), unlink(\"dir/..\") and unlink(\".\") fail with EISDIR");
    errno = 0;
    CHECK(rmdir("/tmp/w2dir/.") == -1 && errno == EINVAL, "rmdir(\"dir/.\") fails with EINVAL");

    /* open of an existing directory with O_CREAT, or for writing: EISDIR */
    const int creat_modes[] = {O_CREAT | O_WRONLY, O_CREAT | O_RDONLY, O_CREAT | O_RDWR};
    int eisdir = 0;
    for (int i = 0; i < 3; i++) {
        errno = 0;
        int fd = open("/tmp/w2dir", creat_modes[i], 0644);
        if (fd >= 0) close(fd);
        eisdir += fd == -1 && errno == EISDIR;
    }
    CHECK(eisdir == 3, "open(directory, O_CREAT | any access) fails with EISDIR");
    errno = 0;
    int fd = open("/tmp/w2dir", O_WRONLY);
    int ew = errno;
    if (fd >= 0) close(fd);
    errno = 0;
    int fd2 = open("/tmp/w2dir", O_RDWR);
    int erw = errno;
    if (fd2 >= 0) close(fd2);
    CHECK(fd == -1 && ew == EISDIR && fd2 == -1 && erw == EISDIR, "open(directory, O_WRONLY or O_RDWR) fails with EISDIR");
    rmdir("/tmp/w2dir");

    /* big truncations and deletions run in several transactions (at most 16 MiB freed in each) */
    const off_t cut = (1 << 20) + 1234;
    fd = open("/tmp/w2big", O_CREAT | O_RDWR | O_TRUNC, 0644);
    int ok = fd >= 0 && write_mib(fd, 20);
    struct stat st;
    ok = ok && ftruncate(fd, cut) == 0 && fstat(fd, &st) == 0 && st.st_size == cut;
    ok = ok && ftruncate(fd, 3 << 20) == 0;   /* grown again: zeros after the cut */
    char c[2] = {0, 1};
    ok = ok && pread(fd, c, 2, cut - 1) == 2 && c[0] == 'b' && c[1] == 0;
    ok = ok && pread(fd, c, 1, (2 << 20) + 5) == 1 && c[0] == 0;
    ok = ok && pread(fd, c, 1, 5) == 1 && c[0] == 'a';
    CHECK(ok, "ftruncate of a 20 MiB file to 1 MiB keeps its start, and growing it again shows zeros");
    if (fd >= 0) close(fd);
    /* truncate(path): the same by name; a directory gives EISDIR, a negative size EINVAL */
    ok = truncate("/tmp/w2big", 100) == 0 && stat("/tmp/w2big", &st) == 0 && st.st_size == 100;
    errno = 0;
    ok = ok && truncate("/tmp", 0) == -1 && errno == EISDIR;
    errno = 0;
    ok = ok && truncate("/tmp/w2big", -1) == -1 && errno == EINVAL;
    errno = 0;
    ok = ok && truncate("/tmp/w2none", 0) == -1 && errno == ENOENT;
    CHECK(ok, "truncate(path) cuts a file by name; EISDIR for a directory, EINVAL for a negative size");
    unlink("/tmp/w2big");
    /* three times 20 MiB: deleted closed, deleted while open, emptied with O_TRUNC then deleted */
    int rounds = 0;
    for (int round = 0; round < 3; round++) {
        fd = open("/tmp/w2big", O_CREAT | O_RDWR | O_TRUNC, 0644);
        ok = fd >= 0 && write_mib(fd, 20);
        if (round == 1) ok = ok && unlink("/tmp/w2big") == 0 && pread(fd, c, 1, 19 << 20) == 1 && c[0] == 't';
        if (fd >= 0) close(fd);
        if (round == 2) {
            fd = open("/tmp/w2big", O_RDWR | O_TRUNC);
            ok = ok && fd >= 0 && fstat(fd, &st) == 0 && st.st_size == 0;
            if (fd >= 0) close(fd);
        }
        if (round != 1) ok = ok && unlink("/tmp/w2big") == 0;
        ok = ok && stat("/tmp/w2big", &st) == -1 && errno == ENOENT;
        rounds += ok;
        unlink("/tmp/w2big");
    }
    CHECK(rounds == 3, "20 MiB files deleted (closed, while open, after O_TRUNC) three times over");
}

/* ---- stage SE4: memory performance ------------------------------------------------------- */

static void test_memory_performance(void) {
    printf("memory performance:\n");
    struct timespec t0;
    int status;
    struct sigaction sa = {0};
    sa.sa_sigaction = on_segv;   /* for faults() */
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, NULL);

    /* a reservation with one touched page: mprotect, fork and munmap skip its absent page tables
       (they used to visit each of its 64M pages) */
    const size_t huge = (size_t)256 << 30, mid = huge / 2;
    char *r = mmap(NULL, huge, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    CHECK(r != MAP_FAILED, "mmap of a 256 GiB PROT_NONE reservation");
    if (r != MAP_FAILED) {
        CHECK(mprotect(r + mid, 4096, PROT_READ | PROT_WRITE) == 0 && (r[mid] = 7) == 7, "one page of it in use");
        clock_gettime(CLOCK_MONOTONIC, &t0);
        int ok = mprotect(r, huge, PROT_READ) == 0;
        long ms = ms_since(&t0);
        printf("  (mprotect of 256 GiB: %ld ms)\n", ms);
        CHECK(ok && ms < 1000 && r[mid] == 7 && faults(r + mid, 1), "mprotect of the reservation is fast and keeps the page");
        clock_gettime(CLOCK_MONOTONIC, &t0);
        pid_t pid = fork();
        if (pid == 0) _exit(r[mid] == 7 ? 0 : 1);
        ok = pid > 0 && waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0;
        ms = ms_since(&t0);
        printf("  (fork with it: %ld ms)\n", ms);
        CHECK(ok && ms < 1000, "fork with the reservation is fast and the child sees the page");
        clock_gettime(CLOCK_MONOTONIC, &t0);
        ok = munmap(r, huge) == 0;
        ms = ms_since(&t0);
        printf("  (munmap of 256 GiB: %ld ms)\n", ms);
        CHECK(ok && ms < 1000 && faults(r + mid, 0), "munmap of the reservation is fast and drops the page");
    }
    signal(SIGSEGV, SIG_DFL);

    /* read() of a file with a writable shared mapping costs the pages read, not every cached page
       (each read used to write all 4096 cached pages back first) */
    enum { FILE_SIZE = 16 << 20, CHUNK = 4096, BUF = 64 << 10 };
    int fd = open("/tmp/perf.bin", O_RDWR | O_CREAT | O_TRUNC, 0644);
    char *buf = malloc(BUF);
    int wrote = fd >= 0 && buf;
    for (long at = 0; wrote && at < FILE_SIZE; at += BUF) {
        for (long i = 0; i < BUF; i++) buf[i] = (char)((at + i) / 4096);   /* each page holds its index */
        wrote = write(fd, buf, BUF) == BUF;
    }
    CHECK(wrote, "write a 16 MiB file");
    char *m = wrote ? mmap(NULL, FILE_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : MAP_FAILED;
    CHECK(m != MAP_FAILED, "a writable shared mapping of it");
    if (m != MAP_FAILED) {
        volatile char sum = 0;
        for (long at = 0; at < FILE_SIZE; at += 4096) sum += m[at];   /* every page into the cache */
        m[5 * 4096 + 9] = 'X';   /* a change only the mapping has, so far */
        int same = lseek(fd, 0, SEEK_SET) == 0;
        long at, ms = 0;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        for (at = 0; same && at < FILE_SIZE && ms < 5000; at += CHUNK) {   /* gives up on a slow kernel */
            same = read(fd, buf, CHUNK) == CHUNK && !memcmp(buf, m + at, CHUNK) && buf[CHUNK - 1] == (char)(at / 4096);
            ms = ms_since(&t0);
        }
        printf("  (16 MiB read in 4 KiB chunks: %ld ms, %ld KiB)\n", ms, at / 1024);
        CHECK(same && at == FILE_SIZE && ms < 5000, "reading it in 4 KiB chunks is fast and shows the mapping's change");
        m[7 * 4096 + 2] = 'Z';   /* not synced: a new private mapping still shows it, as on Linux */
        char *p = mmap(NULL, 8 * 4096, PROT_READ, MAP_PRIVATE, fd, 0);
        CHECK(p != MAP_FAILED && p[7 * 4096 + 2] == 'Z' && p[5 * 4096 + 9] == 'X' && p[6 * 4096] == 6,
              "a new private mapping shows the shared mapping's unsynced changes");
        if (p != MAP_FAILED) munmap(p, 8 * 4096);
        m[3 * 4096 + 1] = 'Y';
        char c = 0;
        CHECK(pread(fd, &c, 1, 3 * 4096 + 1) == 1 && c == 'Y', "read() sees a byte then changed through the mapping");
        c = 0;
        CHECK(msync(m, FILE_SIZE, MS_SYNC) == 0 && pread(fd, &c, 1, 3 * 4096 + 1) == 1 && c == 'Y', "and after msync");
        munmap(m, FILE_SIZE);
        char x = 0, y = 0;   /* no mapping left: this reads the file itself */
        CHECK(pread(fd, &x, 1, 5 * 4096 + 9) == 1 && x == 'X' && pread(fd, &y, 1, 3 * 4096 + 1) == 1 && y == 'Y',
              "after munmap the file holds both changes");
    }
    if (fd >= 0) close(fd);
    unlink("/tmp/perf.bin");
    free(buf);
}

/* ---- stage E7.5: system calls CPython's test suite found missing ---- */

static void burn_cpu_ms(long ms) {
    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    volatile unsigned long x = 0;
    do {
        for (int i = 0; i < 10000; i++) x += (unsigned long)i;
        clock_gettime(CLOCK_MONOTONIC, &b);
    } while ((b.tv_sec - a.tv_sec) * 1000L + (b.tv_nsec - a.tv_nsec) / 1000000L < ms);
}

static void test_e75_syscalls(void) {
    printf("-- E7.5 system calls (execveat, times, waitid, sched_*, fadvise, fchmodat2)\n");
    char *sargv[] = {(char *)self_path, "spawn-child", NULL};
    char before[512], after[512];
    CHECK(getcwd(before, sizeof before) != NULL, "getcwd before the fexecve test");

    /* fexecve (execveat with AT_EMPTY_PATH) in a fork child that changed its directory: the child
       runs the program, and the parent's directory stays (regrtest saw "cwd was modified" when the
       fexecve failed and the child carried on running the tests) */
    int fd = open(self_path, O_RDONLY | O_CLOEXEC);
    int status = 0;
    pid_t pid = fork();
    if (pid == 0) {
        chdir("/");
        fexecve(fd, sargv, environ);
        _exit(42);
    }
    CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 9,
          "fexecve (execveat AT_EMPTY_PATH) runs the open file");
    CHECK(getcwd(after, sizeof after) && !strcmp(before, after), "the parent's directory is unchanged");
    close(fd);

    /* execveat with a directory descriptor and a relative name */
    char dir[256];
    snprintf(dir, sizeof dir, "%s", self_path);
    char *slash = strrchr(dir, '/');
    const char *base = slash ? slash + 1 : dir;
    if (slash) *slash = 0;
    int dfd = open(slash ? (dir[0] ? dir : "/") : ".", O_RDONLY | O_DIRECTORY);
    pid = fork();
    if (pid == 0) {
        syscall(SYS_execveat, dfd, base, sargv, environ, 0);
        _exit(42);
    }
    CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 9,
          "execveat(dirfd, relative name) runs it");
    close(dfd);
    unlink("/tmp/e75-link");
    symlink(self_path, "/tmp/e75-link");
    errno = 0;
    CHECK(syscall(SYS_execveat, AT_FDCWD, "/tmp/e75-link", sargv, environ, AT_SYMLINK_NOFOLLOW) == -1 && errno == ELOOP,
          "execveat AT_SYMLINK_NOFOLLOW on a link: ELOOP");
    errno = 0;
    CHECK(syscall(SYS_execveat, AT_FDCWD, "/tmp/e75-link", sargv, environ, 0x8) == -1 && errno == EINVAL,
          "execveat with an unknown flag: EINVAL");

    /* times(): own CPU time, and a collected child's */
    struct tms t0, t1;
    clock_t c0 = times(&t0);
    burn_cpu_ms(60);
    clock_t c1 = times(&t1);
    CHECK(c0 != (clock_t)-1 && c1 > c0 && (t1.tms_utime + t1.tms_stime) - (t0.tms_utime + t0.tms_stime) >= 3,
          "times() counts the process's CPU time");
    pid = fork();
    if (pid == 0) {
        burn_cpu_ms(60);
        _exit(0);
    }
    waitpid(pid, &status, 0);
    times(&t1);
    CHECK(t1.tms_cutime + t1.tms_cstime - (t0.tms_cutime + t0.tms_cstime) >= 3, "times() counts a collected child's time");

    /* waitid */
    pid = fork();
    if (pid == 0) _exit(5);
    siginfo_t si;
    memset(&si, 0xAA, sizeof si);
    CHECK(waitid(P_PID, pid, &si, WEXITED | WNOWAIT) == 0 && si.si_signo == SIGCHLD && si.si_pid == pid &&
              si.si_code == CLD_EXITED && si.si_status == 5 && si.si_uid == getuid(),
          "waitid(P_PID, WEXITED|WNOWAIT) fills the siginfo");
    CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 5,
          "after WNOWAIT the child is still waitable");
    pid = fork();
    if (pid == 0) {
        for (;;) pause();
    }
    memset(&si, 0xAA, sizeof si);
    CHECK(waitid(P_PID, pid, &si, WEXITED | WNOHANG) == 0 && si.si_pid == 0, "waitid WNOHANG with a running child: si_pid 0");
    kill(pid, SIGKILL);
    CHECK(waitid(P_ALL, 0, &si, WEXITED) == 0 && si.si_pid == pid && si.si_code == CLD_KILLED && si.si_status == SIGKILL,
          "waitid(P_ALL): a killed child gives CLD_KILLED");
    errno = 0;
    CHECK(waitid(P_ALL, 0, &si, WNOHANG) == -1 && errno == EINVAL, "waitid without WEXITED/WSTOPPED/WCONTINUED: EINVAL");
    errno = 0;
    CHECK(waitid(P_ALL, 0, &si, WEXITED) == -1 && errno == ECHILD, "waitid with no children: ECHILD");

    /* scheduling */
    CHECK(sched_get_priority_max(SCHED_FIFO) == 99 && sched_get_priority_min(SCHED_FIFO) == 1 &&
              sched_get_priority_max(SCHED_RR) == 99 && sched_get_priority_max(SCHED_OTHER) == 0 &&
              sched_get_priority_min(SCHED_OTHER) == 0,
          "sched_get_priority_max/min");
    errno = 0;
    CHECK(sched_get_priority_max(77) == -1 && errno == EINVAL, "sched_get_priority_max of an unknown policy: EINVAL");
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(0, &set);
    CHECK(sched_setaffinity(0, sizeof set, &set) == 0, "sched_setaffinity to CPU 0");
    CPU_ZERO(&set);
    CPU_SET(5, &set);
    errno = 0;
    CHECK(sched_setaffinity(0, sizeof set, &set) == -1 && errno == EINVAL, "sched_setaffinity without CPU 0: EINVAL");

    /* posix_fadvise */
    fd = open("/tmp/e75-advise", O_RDWR | O_CREAT | O_TRUNC, 0644);
    int pp[2];
    pipe(pp);
    CHECK(posix_fadvise(fd, 0, 0, POSIX_FADV_SEQUENTIAL) == 0, "posix_fadvise on a file");
    CHECK(posix_fadvise(fd, 0, 0, 77) == EINVAL, "posix_fadvise with bad advice: EINVAL");
    CHECK(posix_fadvise(pp[0], 0, 0, POSIX_FADV_NORMAL) == ESPIPE, "posix_fadvise on a pipe: ESPIPE");
    CHECK(posix_fadvise(999, 0, 0, POSIX_FADV_NORMAL) == EBADF, "posix_fadvise on a bad descriptor: EBADF");
    close(pp[0]);
    close(pp[1]);
    close(fd);

    /* fchmodat2 (452) */
    struct stat st;
    CHECK(syscall(452, AT_FDCWD, "/tmp/e75-advise", 0600, AT_SYMLINK_NOFOLLOW) == 0 && stat("/tmp/e75-advise", &st) == 0 &&
              (st.st_mode & 07777) == 0600,
          "fchmodat2 AT_SYMLINK_NOFOLLOW on a file");
    errno = 0;
    CHECK(syscall(452, AT_FDCWD, "/tmp/e75-link", 0600, AT_SYMLINK_NOFOLLOW) == -1 && errno == EOPNOTSUPP,
          "fchmodat2 AT_SYMLINK_NOFOLLOW on a link: EOPNOTSUPP");
    errno = 0;
    CHECK(syscall(452, AT_FDCWD, "/tmp/e75-advise", 0600, 0x2) == -1 && errno == EINVAL, "fchmodat2 with a bad flag: EINVAL");
    fd = open("/tmp/e75-advise", O_RDONLY);
    CHECK(syscall(452, fd, "", 0640, AT_EMPTY_PATH) == 0 && fstat(fd, &st) == 0 && (st.st_mode & 07777) == 0640,
          "fchmodat2 AT_EMPTY_PATH on a descriptor");
    close(fd);
    unlink("/tmp/e75-advise");
    unlink("/tmp/e75-link");
}

/* Named pipes, socket names, mknod and fallocate (stage E7.5, before AF_UNIX sockets). A named pipe
   and a socket name are left in /tmp on purpose (removed at the next run), for the host fsck of the
   persistence test. */
static void on_alarm_noop(int sig) { (void)sig; }

static int dir_type_of(const char *dir, const char *name) {
    DIR *d = opendir(dir);
    int t = -1;
    struct dirent *e;
    while (d && (e = readdir(d)))
        if (!strcmp(e->d_name, name)) t = e->d_type;
    if (d) closedir(d);
    return t;
}

static void test_special_files(void) {
    printf("-- E7.5 named pipes, socket names, mknod, fallocate\n");
    const char *fifo = "/tmp/e75-fifo", *sock = "/tmp/e75-sock", *reg = "/tmp/e75-mknod", *fal = "/tmp/e75-falloc";
    const char *keep_fifo = "/tmp/e75-keep-fifo", *keep_sock = "/tmp/e75-keep-sock";
    unlink(fifo); unlink(sock); unlink(reg); unlink(fal); unlink(keep_fifo); unlink(keep_sock);
    struct stat st;

    CHECK(mkfifo(fifo, 0644) == 0, "mkfifo");
    CHECK(stat(fifo, &st) == 0 && S_ISFIFO(st.st_mode) && (st.st_mode & 0777) == (0644 & ~umask(022)),
          "stat: S_ISFIFO, mode & ~umask");
    umask(022);
    CHECK(dir_type_of("/tmp", "e75-fifo") == DT_FIFO, "readdir: DT_FIFO");
    errno = 0;
    CHECK(mkfifo(fifo, 0644) == -1 && errno == EEXIST, "mkfifo on an existing name: EEXIST");

    /* a writer and a reader in two processes: the reader's open waits for the writer */
    int status = 0;
    pid_t pid = fork();
    if (pid == 0) {
        usleep(100000);   /* the parent's open waits meanwhile */
        int w = open(fifo, O_WRONLY);
        if (w < 0 || write(w, "hello fifo", 10) != 10) _exit(1);
        close(w);
        _exit(0);
    }
    int r = open(fifo, O_RDONLY);
    char buf[64] = {0};
    ssize_t n = r >= 0 ? read(r, buf, sizeof buf) : -1;
    ssize_t eof = r >= 0 ? read(r, buf + 32, 8) : -1;
    CHECK(r >= 0 && n == 10 && !memcmp(buf, "hello fifo", 10), "FIFO: a reader gets what a writer process wrote");
    CHECK(eof == 0, "FIFO: end of file once the writer closed");
    CHECK(fstat(r, &st) == 0 && S_ISFIFO(st.st_mode), "fstat of an open FIFO: S_ISFIFO");
    CHECK(lseek(r, 0, SEEK_SET) == -1 && errno == ESPIPE, "lseek on a FIFO: ESPIPE");
    close(r);
    CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0, "the writer process exited 0");

    /* the writer's open waits for a reader too */
    pid = fork();
    if (pid == 0) {
        usleep(100000);
        int rr = open(fifo, O_RDONLY);
        char b[8];
        _exit(rr >= 0 && read(rr, b, 8) == 3 && !memcmp(b, "abc", 3) ? 0 : 1);
    }
    int w = open(fifo, O_WRONLY);
    CHECK(w >= 0 && write(w, "abc", 3) == 3, "FIFO: O_WRONLY open waits for a reader, then writes");
    if (w >= 0) close(w);
    CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0, "the reader process read it");

    /* O_NONBLOCK */
    errno = 0;
    CHECK(open(fifo, O_WRONLY | O_NONBLOCK) == -1 && errno == ENXIO, "O_WRONLY|O_NONBLOCK without a reader: ENXIO");
    r = open(fifo, O_RDONLY | O_NONBLOCK);
    CHECK(r >= 0, "O_RDONLY|O_NONBLOCK opens without a writer");
    CHECK(r >= 0 && read(r, buf, 8) == 0, "  and reads end of file (no writer)");
    w = open(fifo, O_WRONLY | O_NONBLOCK);
    CHECK(w >= 0, "O_WRONLY|O_NONBLOCK with a reader opens");
    errno = 0;
    CHECK(r >= 0 && read(r, buf, 8) == -1 && errno == EAGAIN, "  an empty FIFO with a writer: EAGAIN");
    CHECK(w >= 0 && write(w, "xy", 2) == 2 && read(r, buf, 8) == 2, "  data goes through");
    struct pollfd pf = {.fd = r, .events = POLLIN};
    write(w, "z", 1);
    CHECK(poll(&pf, 1, 0) == 1 && (pf.revents & POLLIN), "poll: POLLIN on the read end");
    close(w);
    close(r);
    signal(SIGPIPE, SIG_IGN);
    int rw = open(fifo, O_RDWR);
    CHECK(rw >= 0 && write(rw, "q", 1) == 1 && read(rw, buf, 1) == 1 && buf[0] == 'q', "O_RDWR never waits, reads its own data");
    close(rw);
    r = open(fifo, O_RDONLY | O_NONBLOCK);
    w = open(fifo, O_WRONLY | O_NONBLOCK);
    close(r);
    errno = 0;
    CHECK(w >= 0 && write(w, "x", 1) == -1 && errno == EPIPE, "writing with no reader left: EPIPE");
    close(w);
    signal(SIGPIPE, SIG_DFL);

    /* an open interrupted by a signal fails with EINTR (no SA_RESTART) */
    struct sigaction sa = {0}, old;
    sa.sa_handler = on_alarm_noop;
    sigaction(SIGALRM, &sa, &old);
    alarm(1);
    errno = 0;
    CHECK(open(fifo, O_RDONLY) == -1 && errno == EINTR, "a waiting FIFO open is interrupted by a signal: EINTR");
    sigaction(SIGALRM, &old, NULL);

    CHECK(unlink(fifo) == 0 && stat(fifo, &st) == -1 && errno == ENOENT, "unlink of a FIFO");

    /* mknod */
    CHECK(mknod(reg, S_IFREG | 0600, 0) == 0 && stat(reg, &st) == 0 && S_ISREG(st.st_mode) && st.st_size == 0,
          "mknod S_IFREG: an empty regular file");
    errno = 0;
    CHECK(mknod(reg, S_IFREG | 0600, 0) == -1 && errno == EEXIST, "mknod on an existing name: EEXIST");
    unlink(reg);
    CHECK(mknod(reg, 0600, 0) == 0 && stat(reg, &st) == 0 && S_ISREG(st.st_mode), "mknod type 0: a regular file");
    unlink(reg);
    errno = 0;
    CHECK(mknod("/tmp/e75-chr", S_IFCHR | 0600, makedev(1, 3)) == -1 && errno == EPERM, "mknod S_IFCHR: EPERM");
    errno = 0;
    CHECK(mknod("/tmp/no-such-dir/x", S_IFIFO | 0600, 0) == -1 && errno == ENOENT, "mknod in a missing directory: ENOENT");
    pid = fork();
    if (pid == 0) {   /* an ordinary user may not write in / */
        if (setuid(1000) != 0) _exit(2);
        _exit(mknod("/e75-fifo", S_IFIFO | 0600, 0) == -1 && errno == EACCES ? 0 : 1);
    }
    CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0,
          "mknod without write permission: EACCES");

    /* a socket's name */
    CHECK(mknod(sock, S_IFSOCK | 0755, 0) == 0, "mknod S_IFSOCK");
    CHECK(stat(sock, &st) == 0 && S_ISSOCK(st.st_mode), "stat: S_ISSOCK");
    CHECK(dir_type_of("/tmp", "e75-sock") == DT_SOCK, "readdir: DT_SOCK");
    errno = 0;
    CHECK(open(sock, O_RDONLY) == -1 && errno == ENXIO, "open of a socket name: ENXIO");
    CHECK(unlink(sock) == 0, "unlink of a socket name");

    /* fallocate */
    int fd = open(fal, O_RDWR | O_CREAT | O_TRUNC, 0644);
    CHECK(fd >= 0 && write(fd, "abc", 3) == 3, "a file to fallocate");
    CHECK(fallocate(fd, 0, 0, 20000) == 0 && fstat(fd, &st) == 0 && st.st_size == 20000, "fallocate grows the file");
    char *z = calloc(1, 20000);
    int zeros = pread(fd, z, 20000, 0) == 20000 && !memcmp(z, "abc", 3);
    for (int i = 3; i < 20000 && zeros; i++)
        if (z[i]) zeros = 0;
    CHECK(zeros, "  with zeros after the old data");
    CHECK(fallocate(fd, 0, 0, 100) == 0 && fstat(fd, &st) == 0 && st.st_size == 20000, "fallocate inside: no shrink");
    CHECK(fallocate(fd, FALLOC_FL_KEEP_SIZE, 4096, 8192) == 0 && fstat(fd, &st) == 0 && st.st_size == 20000,
          "FALLOC_FL_KEEP_SIZE keeps the size");
    errno = 0;
    CHECK(fallocate(fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, 0, 4096) == -1 && errno == EOPNOTSUPP,
          "FALLOC_FL_PUNCH_HOLE: EOPNOTSUPP");
    errno = 0;
    CHECK(fallocate(fd, 0, -1, 10) == -1 && errno == EINVAL, "fallocate with a negative offset: EINVAL");
    errno = 0;
    CHECK(fallocate(fd, 0, 0, 0) == -1 && errno == EINVAL, "fallocate of 0 bytes: EINVAL");
    CHECK(posix_fallocate(fd, 30000, 1000) == 0 && fstat(fd, &st) == 0 && st.st_size == 31000, "posix_fallocate");
    close(fd);
    fd = open(fal, O_RDONLY);
    errno = 0;
    CHECK(fallocate(fd, 0, 0, 10) == -1 && errno == EBADF, "fallocate on a read-only descriptor: EBADF");
    close(fd);
    int p[2];
    pipe(p);
    errno = 0;
    CHECK(fallocate(p[1], 0, 0, 10) == -1 && errno == ESPIPE, "fallocate on a pipe: ESPIPE");
    close(p[0]);
    close(p[1]);
    unlink(fal);

    /* left on the disk for the host fsck */
    CHECK(mkfifo(keep_fifo, 0600) == 0 && mknod(keep_sock, S_IFSOCK | 0600, 0) == 0, "a named pipe and a socket name stay");
}

/* E7.5: AF_UNIX stream sockets (unix(7)): socket, bind to a path or an abstract name, listen,
   accept, connect, shutdown, the names, poll; and a server and a client in two processes */
static socklen_t unix_name(struct sockaddr_un *a, const char *path) {
    memset(a, 0, sizeof *a);
    a->sun_family = AF_UNIX;
    strcpy(a->sun_path, path);
    return (socklen_t)(offsetof(struct sockaddr_un, sun_path) + strlen(path) + 1);
}

static void test_unix_sockets(void) {
    printf("-- E7.5 AF_UNIX stream sockets\n");
    const char *path = "/tmp/e75-usock", *path2 = "/tmp/e75-usock2", *plain = "/tmp/e75-uplain";
    unlink(path);
    unlink(path2);
    unlink(plain);
    struct sockaddr_un a, b, n;
    socklen_t alen = unix_name(&a, path), len;
    struct stat st;
    char buf[64];

    errno = 0;
    CHECK(socket(AF_INET, SOCK_STREAM, 0) == -1 && errno == EAFNOSUPPORT, "socket(AF_INET): EAFNOSUPPORT");
    errno = 0;
    CHECK(socket(AF_UNIX, SOCK_STREAM, 7) == -1 && errno == EPROTONOSUPPORT, "socket with protocol 7: EPROTONOSUPPORT");
    errno = 0;
    CHECK(socket(AF_UNIX, 15, 0) == -1 && errno == EINVAL, "socket with a bad type: EINVAL");
    int l = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    CHECK(l >= 0 && (fcntl(l, F_GETFD) & FD_CLOEXEC), "socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC)");
    CHECK(fstat(l, &st) == 0 && S_ISSOCK(st.st_mode), "fstat: S_IFSOCK");
    errno = 0;
    CHECK(listen(l, 4) == -1 && errno == EINVAL, "listen on an unbound socket: EINVAL");
    errno = 0;
    CHECK(bind(l, (struct sockaddr *)&a, 1) == -1 && errno == EINVAL, "bind with addrlen 1: EINVAL");
    CHECK(bind(l, (struct sockaddr *)&a, alen) == 0, "bind to a path");
    CHECK(stat(path, &st) == 0 && S_ISSOCK(st.st_mode), "bind made a socket inode");
    socklen_t blen = unix_name(&b, path2);
    errno = 0;
    CHECK(bind(l, (struct sockaddr *)&b, blen) == -1 && errno == EINVAL, "bind of a bound socket: EINVAL");
    int l2 = socket(AF_UNIX, SOCK_STREAM, 0);
    errno = 0;
    CHECK(bind(l2, (struct sockaddr *)&a, alen) == -1 && errno == EADDRINUSE, "bind to a used path: EADDRINUSE");
    len = sizeof b;
    CHECK(getsockname(l, (struct sockaddr *)&b, &len) == 0 && len == alen && !strcmp(b.sun_path, path),
          "getsockname: the bound path");
    CHECK(listen(l, 4) == 0, "listen");
    struct pollfd pf = {l, POLLIN, 0};
    CHECK(poll(&pf, 1, 0) == 0, "poll: a listener with nothing pending is not readable");
    int fl = fcntl(l, F_GETFL);
    fcntl(l, F_SETFL, fl | O_NONBLOCK);
    errno = 0;
    CHECK(accept(l, NULL, NULL) == -1 && errno == EAGAIN, "non-blocking accept: EAGAIN");
    fcntl(l, F_SETFL, fl);

    int c = socket(AF_UNIX, SOCK_STREAM, 0);
    errno = 0;
    CHECK(send(c, "x", 1, MSG_NOSIGNAL) == -1 && errno == ENOTCONN, "send before connect: ENOTCONN");
    socklen_t nlen = unix_name(&n, "/tmp/e75-nothing-here");
    errno = 0;
    CHECK(connect(c, (struct sockaddr *)&n, nlen) == -1 && errno == ENOENT, "connect to no file: ENOENT");
    close(open(plain, O_CREAT | O_WRONLY, 0644));
    nlen = unix_name(&n, plain);
    errno = 0;
    CHECK(connect(c, (struct sockaddr *)&n, nlen) == -1 && errno == ECONNREFUSED, "connect to a regular file: ECONNREFUSED");
    unlink(plain);
    mknod(plain, S_IFSOCK | 0644, 0);
    errno = 0;
    CHECK(connect(c, (struct sockaddr *)&n, nlen) == -1 && errno == ECONNREFUSED,
          "connect to a socket name nothing is bound to: ECONNREFUSED");
    unlink(plain);
    CHECK(connect(c, (struct sockaddr *)&a, alen) == 0, "connect");
    pf.revents = 0;
    CHECK(poll(&pf, 1, 0) == 1 && (pf.revents & POLLIN), "poll: a pending connection makes the listener readable");
    errno = 0;
    CHECK(connect(c, (struct sockaddr *)&a, alen) == -1 && errno == EISCONN, "connect again: EISCONN");
    len = sizeof b;
    memset(&b, 0x55, sizeof b);
    int s = accept4(l, (struct sockaddr *)&b, &len, SOCK_CLOEXEC);
    CHECK(s >= 0 && len == 2 && b.sun_family == AF_UNIX && (fcntl(s, F_GETFD) & FD_CLOEXEC),
          "accept4: an unnamed client (address length 2), SOCK_CLOEXEC");
    len = sizeof b;
    CHECK(getpeername(c, (struct sockaddr *)&b, &len) == 0 && len == alen && !strcmp(b.sun_path, path),
          "getpeername of the client: the listener's path");
    len = sizeof b;
    CHECK(getsockname(s, (struct sockaddr *)&b, &len) == 0 && len == alen && !strcmp(b.sun_path, path),
          "getsockname of the accepted socket: the listener's path");
    len = sizeof b;
    errno = 0;
    CHECK(getpeername(l, (struct sockaddr *)&b, &len) == -1 && errno == ENOTCONN, "getpeername of a listener: ENOTCONN");
    CHECK(write(c, "ping", 4) == 4 && read(s, buf, sizeof buf) == 4 && !memcmp(buf, "ping", 4), "client to server");
    CHECK(send(s, "pong!", 5, 0) == 5 && recv(c, buf, 2, MSG_PEEK) == 2 && recv(c, buf, 5, MSG_WAITALL) == 5 &&
              !memcmp(buf, "pong!", 5), "server to client, MSG_PEEK, MSG_WAITALL");
    CHECK(shutdown(c, SHUT_WR) == 0 && read(s, buf, sizeof buf) == 0, "shutdown(SHUT_WR): end of file for the peer");
    CHECK(send(s, "x", 1, 0) == 1 && recv(c, buf, sizeof buf, 0) == 1, "the other direction still works");
    errno = 0;
    CHECK(send(c, "x", 1, MSG_NOSIGNAL) == -1 && errno == EPIPE, "send after SHUT_WR: EPIPE");
    errno = 0;
    CHECK(shutdown(c, 7) == -1 && errno == EINVAL, "shutdown with a bad how: EINVAL");
    close(s);
    CHECK(recv(c, buf, sizeof buf, 0) == 0, "recv after the peer closed: end of file");
    pf = (struct pollfd){c, POLLIN | POLLRDHUP, 0};
    CHECK(poll(&pf, 1, 0) == 1 && (pf.revents & POLLHUP) && (pf.revents & POLLRDHUP), "poll: POLLHUP and POLLRDHUP");
    close(c);

    /* a server and a client in two processes */
    pid_t pid = fork();
    if (pid == 0) {
        int k = socket(AF_UNIX, SOCK_STREAM, 0);
        char r[8] = {0};
        int ok = connect(k, (struct sockaddr *)&a, alen) == 0 && write(k, "hello", 5) == 5 &&
                 recv(k, r, 5, MSG_WAITALL) == 5 && !memcmp(r, "HELLO", 5);
        close(k);
        _exit(ok ? 0 : 1);
    }
    s = accept(l, NULL, NULL);
    int got = 0, r;
    while (s >= 0 && got < 5 && (r = (int)read(s, buf + got, (size_t)(5 - got))) > 0) got += r;
    for (int i = 0; i < got; i++) buf[i] = (char)(buf[i] - 'a' + 'A');
    CHECK(got == 5 && write(s, buf, 5) == 5 && read(s, buf, sizeof buf) == 0,
          "fork: accept, echo both ways, end of file when the client closes");
    int status = -1;
    CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0, "fork: the client saw the reply");
    close(s);

    /* an abstract name, and autobind */
    struct sockaddr_un ab = {.sun_family = AF_UNIX};
    memcpy(ab.sun_path, "\0e75-abstract", 13);
    socklen_t ablen = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 13);
    int al = socket(AF_UNIX, SOCK_STREAM, 0), ac = socket(AF_UNIX, SOCK_STREAM, 0);
    CHECK(bind(al, (struct sockaddr *)&ab, ablen) == 0 && listen(al, 1) == 0, "bind to an abstract name, listen");
    errno = 0;
    CHECK(bind(l2, (struct sockaddr *)&ab, ablen) == -1 && errno == EADDRINUSE, "an abstract name in use: EADDRINUSE");
    int as = -1;
    CHECK(connect(ac, (struct sockaddr *)&ab, ablen) == 0 && (as = accept(al, NULL, NULL)) >= 0 && write(ac, "ab", 2) == 2 &&
              read(as, buf, sizeof buf) == 2, "connect to an abstract name, accept, a round trip");
    len = sizeof b;
    CHECK(getpeername(ac, (struct sockaddr *)&b, &len) == 0 && len == ablen && !memcmp(b.sun_path, ab.sun_path, 13),
          "getpeername: the abstract name");
    close(as);
    close(ac);
    close(al);
    sa_family_t fam = AF_UNIX;
    len = sizeof b;
    CHECK(bind(l2, (struct sockaddr *)&fam, sizeof fam) == 0 && getsockname(l2, (struct sockaddr *)&b, &len) == 0 &&
              len == offsetof(struct sockaddr_un, sun_path) + 6 && b.sun_path[0] == 0,
          "bind with the family alone: an automatic abstract name");
    close(l2);

    /* the name stays after close, and unlink removes it */
    close(l);
    CHECK(stat(path, &st) == 0 && S_ISSOCK(st.st_mode), "the socket file stays after close");
    c = socket(AF_UNIX, SOCK_STREAM, 0);
    errno = 0;
    CHECK(connect(c, (struct sockaddr *)&a, alen) == -1 && errno == ECONNREFUSED, "connect after the listener closed: ECONNREFUSED");
    close(c);
    CHECK(unlink(path) == 0 && stat(path, &st) == -1 && errno == ENOENT, "unlink removes the socket file");

    /* a listener closed with a connection not accepted: the client sees ECONNRESET */
    l = socket(AF_UNIX, SOCK_STREAM, 0);
    c = socket(AF_UNIX, SOCK_STREAM, 0);
    blen = unix_name(&b, path2);
    bind(l, (struct sockaddr *)&b, blen);
    listen(l, 0);
    CHECK(connect(c, (struct sockaddr *)&b, blen) == 0, "connect with backlog 0 (one pending connection fits)");
    close(l);
    errno = 0;
    CHECK(recv(c, buf, sizeof buf, 0) == -1 && errno == ECONNRESET, "the listener closed before accept: ECONNRESET");
    CHECK(recv(c, buf, sizeof buf, 0) == 0, "then end of file");
    close(c);
    unlink(path2);
}

static void test_unix_messages(void) {
    printf("-- E7.5 AF_UNIX datagram and seqpacket sockets\n");
    const char *pa = "/tmp/e75-dga", *pb = "/tmp/e75-dgb", *pc = "/tmp/e75-dgc", *ps = "/tmp/e75-seq";
    unlink(pa);
    unlink(pb);
    unlink(pc);
    unlink(ps);
    struct sockaddr_un a, b, c, s, from;
    socklen_t alen = unix_name(&a, pa), blen = unix_name(&b, pb), clen = unix_name(&c, pc), slen = unix_name(&s, ps);
    socklen_t flen;
    char buf[256];

    /* datagrams between two bound sockets, and from an unnamed one */
    int x = socket(AF_UNIX, SOCK_DGRAM, 0), y = socket(AF_UNIX, SOCK_DGRAM, 0), u = socket(AF_UNIX, SOCK_DGRAM, 0);
    CHECK(x >= 0 && y >= 0 && u >= 0 && bind(x, (struct sockaddr *)&a, alen) == 0 && bind(y, (struct sockaddr *)&b, blen) == 0,
          "socket(AF_UNIX, SOCK_DGRAM) and bind");
    CHECK(sendto(x, "hello", 5, 0, (struct sockaddr *)&b, blen) == 5, "sendto a bound datagram socket");
    memset(&from, 0, sizeof from);
    flen = sizeof from;
    CHECK(recvfrom(y, buf, sizeof buf, 0, (struct sockaddr *)&from, &flen) == 5 && !memcmp(buf, "hello", 5) &&
              flen == alen && !strcmp(from.sun_path, pa),
          "recvfrom: the datagram and the sender's name");
    memset(&from, 0, sizeof from);
    flen = sizeof from;
    CHECK(sendto(y, "back", 4, 0, (struct sockaddr *)&a, alen) == 4 &&
              recvfrom(x, buf, sizeof buf, 0, (struct sockaddr *)&from, &flen) == 4 && !memcmp(buf, "back", 4) &&
              flen == blen && !strcmp(from.sun_path, pb),
          "and the other way");
    flen = sizeof from;
    CHECK(sendto(u, "u", 1, 0, (struct sockaddr *)&b, blen) == 1 &&
              recvfrom(y, buf, sizeof buf, 0, (struct sockaddr *)&from, &flen) == 1 && flen == 0,
          "from an unnamed socket: address length 0");
    CHECK(sendto(x, "one", 3, 0, (struct sockaddr *)&b, blen) == 3 && sendto(x, "three", 5, 0, (struct sockaddr *)&b, blen) == 5 &&
              recv(y, buf, sizeof buf, 0) == 3 && recv(y, buf + 3, sizeof buf - 3, 0) == 5 && !memcmp(buf, "onethree", 8),
          "message boundaries are kept");
    sendto(x, "truncated", 9, 0, (struct sockaddr *)&b, blen);
    errno = 0;
    CHECK(recv(y, buf, 4, 0) == 4 && !memcmp(buf, "trun", 4) && recv(y, buf, sizeof buf, MSG_DONTWAIT) == -1 && errno == EAGAIN,
          "a short buffer takes the start, the rest is discarded");
    sendto(x, "truncated", 9, 0, (struct sockaddr *)&b, blen);
    CHECK(recv(y, buf, 4, MSG_TRUNC) == 9, "MSG_TRUNC: the datagram's real length");

    int z = socket(AF_UNIX, SOCK_DGRAM, 0);
    bind(z, (struct sockaddr *)&c, clen);
    close(z);
    errno = 0;
    CHECK(sendto(x, "z", 1, 0, (struct sockaddr *)&c, clen) == -1 && errno == ECONNREFUSED, "sendto a name whose socket closed: ECONNREFUSED");
    static char big[256 << 10];
    errno = 0;
    CHECK(sendto(x, big, sizeof big, 0, (struct sockaddr *)&b, blen) == -1 && errno == EMSGSIZE,
          "a datagram bigger than the send buffer: EMSGSIZE");
    errno = 0;
    CHECK(send(u, "n", 1, 0) == -1 && errno == ENOTCONN, "send with no address and no peer: ENOTCONN");
    int queued = 0;
    for (int i = 0; i < 11; i++) queued += sendto(x, "q", 1, MSG_DONTWAIT, (struct sockaddr *)&b, blen) == 1;
    errno = 0;
    CHECK(queued == 11 && sendto(x, "q", 1, MSG_DONTWAIT, (struct sockaddr *)&b, blen) == -1 && errno == EAGAIN,
          "11 datagrams queue, then MSG_DONTWAIT: EAGAIN (max_dgram_qlen 10)");
    while (recv(y, buf, sizeof buf, MSG_DONTWAIT) > 0) {}

    /* connected datagram sockets */
    CHECK(connect(y, (struct sockaddr *)&a, alen) == 0, "connect a datagram socket");
    errno = 0;
    CHECK(sendto(u, "p", 1, 0, (struct sockaddr *)&b, blen) == -1 && errno == EPERM, "sendto a socket connected to another: EPERM");
    CHECK(send(y, "c", 1, 0) == 1 && recv(x, buf, sizeof buf, 0) == 1 && buf[0] == 'c', "send on it goes to its peer");
    struct sockaddr unspec = {.sa_family = AF_UNSPEC};
    CHECK(connect(y, &unspec, sizeof unspec) == 0 && sendto(u, "p", 1, 0, (struct sockaddr *)&b, blen) == 1 &&
              recv(y, buf, sizeof buf, 0) == 1,
          "connect(AF_UNSPEC) disconnects it");
    close(x);
    close(y);
    close(u);
    int sv[2];
    CHECK(socketpair(AF_UNIX, SOCK_DGRAM, 0, sv) == 0 && send(sv[0], "ab", 2, 0) == 2 && send(sv[0], "c", 1, 0) == 1 &&
              recv(sv[1], buf, sizeof buf, 0) == 2 && recv(sv[1], buf, sizeof buf, 0) == 1 && buf[0] == 'c',
          "socketpair(SOCK_DGRAM): two messages");
    close(sv[0]);
    close(sv[1]);

    /* seqpacket: a server and a client in another process */
    int l = socket(AF_UNIX, SOCK_SEQPACKET, 0);
    CHECK(l >= 0 && bind(l, (struct sockaddr *)&s, slen) == 0 && listen(l, 4) == 0, "socket(SOCK_SEQPACKET), bind and listen");
    int lone = socket(AF_UNIX, SOCK_SEQPACKET, 0);
    errno = 0;
    CHECK(send(lone, "x", 1, MSG_NOSIGNAL) == -1 && errno == ENOTCONN, "send on an unconnected seqpacket socket: ENOTCONN");
    close(lone);
    pid_t pid = fork();
    if (pid == 0) {
        int cfd = socket(AF_UNIX, SOCK_SEQPACKET, 0);
        char r[16];
        int ok = connect(cfd, (struct sockaddr *)&s, slen) == 0 && send(cfd, "first", 5, 0) == 5 && send(cfd, "second", 6, 0) == 6 &&
                 recv(cfd, r, sizeof r, 0) == 3 && !memcmp(r, "ack", 3);
        close(cfd);
        _exit(ok ? 0 : 1);
    }
    int sfd = accept(l, NULL, NULL);
    char r1[16], r2[16];
    ssize_t n1 = recv(sfd, r1, sizeof r1, 0), n2 = recv(sfd, r2, sizeof r2, 0);
    CHECK(n1 == 5 && n2 == 6 && !memcmp(r1, "first", 5) && !memcmp(r2, "second", 6), "seqpacket: message boundaries are kept");
    send(sfd, "ack", 3, 0);
    int status = -1;
    waitpid(pid, &status, 0);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0, "seqpacket: the client connected, sent, and got the reply");
    CHECK(recv(sfd, r1, sizeof r1, 0) == 0, "seqpacket: end of file after the peer closed");
    close(sfd);
    close(l);
    CHECK(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sv) == 0 && send(sv[0], "xyz", 3, 0) == 3 && send(sv[0], "w", 1, 0) == 1 &&
              recv(sv[1], buf, 2, 0) == 2 && recv(sv[1], buf, sizeof buf, 0) == 1 && buf[0] == 'w',
          "socketpair(SOCK_SEQPACKET): boundaries kept, a short read discards the rest");
    close(sv[0]);
    CHECK(recv(sv[1], buf, sizeof buf, 0) == 0, "  then end of file once the peer closed");
    close(sv[1]);

    /* a big stream transfer between processes */
    enum { BIG = 1 << 20 };
    char *out = malloc(BIG), *in = malloc(BIG);
    for (long i = 0; i < BIG; i++) out[i] = (char)(i * 7 + (i >> 12));
    socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    pid = fork();
    if (pid == 0) {
        close(sv[1]);
        for (long off = 0; off < BIG;) {
            ssize_t w = write(sv[0], out + off, (size_t)(BIG - off));
            if (w <= 0) _exit(1);
            off += w;
        }
        _exit(0);
    }
    close(sv[0]);
    long got = 0;
    ssize_t r;
    while (got < BIG && (r = read(sv[1], in + got, (size_t)(BIG - got))) > 0) got += r;
    clock_gettime(CLOCK_MONOTONIC, &t1);
    status = -1;
    waitpid(pid, &status, 0);
    long us = (t1.tv_sec - t0.tv_sec) * 1000000L + (t1.tv_nsec - t0.tv_nsec) / 1000L;
    CHECK(got == BIG && !memcmp(in, out, BIG) && WIFEXITED(status) && WEXITSTATUS(status) == 0,
          "a 1 MiB stream transfer between processes is byte-exact");
    printf("  1 MiB over a stream socket: %ld us\n", us);
    close(sv[1]);
    free(out);
    free(in);
    unlink(pa);
    unlink(pb);
    unlink(pc);
    unlink(ps);
}

/* ---- E7.5: sendmsg/recvmsg, SCM_RIGHTS, SCM_CREDENTIALS, socket options ---- */

static int send_fds(int s, const int *fds, int n, const char *byte) {
    union {
        char buf[CMSG_SPACE(4 * 4)];
        struct cmsghdr align;
    } u;
    memset(&u, 0, sizeof u);
    struct iovec v = {(void *)byte, 1};
    struct msghdr m = {0};
    m.msg_iov = &v;
    m.msg_iovlen = 1;
    m.msg_control = u.buf;
    m.msg_controllen = CMSG_SPACE(4 * n);
    struct cmsghdr *c = CMSG_FIRSTHDR(&m);
    c->cmsg_level = SOL_SOCKET;
    c->cmsg_type = SCM_RIGHTS;
    c->cmsg_len = CMSG_LEN(4 * n);
    memcpy(CMSG_DATA(c), fds, 4 * n);
    return (int)sendmsg(s, &m, 0);
}

/* One byte and room for `room` descriptors: the number received (-1: error), *mflags msg_flags */
static int recv_fds(int s, int *fds, int room, int flags, int *mflags) {
    union {
        char buf[CMSG_SPACE(4 * 4)];
        struct cmsghdr align;
    } u;
    char byte;
    struct iovec v = {&byte, 1};
    struct msghdr m = {0};
    m.msg_iov = &v;
    m.msg_iovlen = 1;
    m.msg_control = u.buf;
    m.msg_controllen = CMSG_LEN(4 * room);
    if (recvmsg(s, &m, flags) != 1) return -1;
    *mflags = m.msg_flags;
    int n = 0;
    struct cmsghdr *c = CMSG_FIRSTHDR(&m);   /* the only one: musl's CMSG_NXTHDR trips -Wsign-compare */
    if (c)
        if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) {
            n = (int)((c->cmsg_len - CMSG_LEN(0)) / 4);
            memcpy(fds, CMSG_DATA(c), 4 * n);
        }
    return n;
}

static int get_int_opt(int s, int name) {
    int v = -1;
    socklen_t l = sizeof v;
    return getsockopt(s, SOL_SOCKET, name, &v, &l) == 0 && l == sizeof v ? v : -100;
}

static void test_unix_msghdr(void) {
    int sv[2], p[2], q[2], fl = 0, got[4], r;
    char b[16] = {0};
    /* iovecs both ways */
    socketpair(AF_UNIX, SOCK_DGRAM, 0, sv);
    char x1[] = "ab", x2[] = "cde", x3[] = "f", y1[2], y2[2], y3[10];
    struct iovec out[3] = {{x1, 2}, {x2, 3}, {x3, 1}}, in[3] = {{y1, 2}, {y2, 2}, {y3, 10}};
    struct msghdr m = {0};
    m.msg_iov = out;
    m.msg_iovlen = 3;
    ssize_t s1 = sendmsg(sv[0], &m, 0);
    struct sockaddr_un from;
    memset(&m, 0, sizeof m);
    m.msg_name = &from;
    m.msg_namelen = sizeof from;
    m.msg_iov = in;
    m.msg_iovlen = 3;
    ssize_t s2 = recvmsg(sv[1], &m, 0);
    CHECK(s1 == 6 && s2 == 6 && !memcmp(y1, "ab", 2) && !memcmp(y2, "cd", 2) && !memcmp(y3, "ef", 2) && m.msg_namelen == 0 &&
              m.msg_flags == 0,
          "sendmsg/recvmsg gather and scatter three iovecs (unnamed sender: msg_namelen 0)");
    /* truncation */
    send(sv[0], "0123456789", 10, 0);
    memset(&m, 0, sizeof m);
    struct iovec small = {b, 4};
    m.msg_iov = &small;
    m.msg_iovlen = 1;
    CHECK(recvmsg(sv[1], &m, 0) == 4 && (m.msg_flags & MSG_TRUNC), "recvmsg of a datagram cut short sets MSG_TRUNC");
    struct iovec many = {b, 1};
    m.msg_iov = &many;
    m.msg_iovlen = 1025;
    CHECK(sendmsg(sv[0], &m, 0) < 0 && errno == EMSGSIZE, "sendmsg with more than UIO_MAXIOV iovecs: EMSGSIZE");
    /* a descriptor over a dgram socketpair */
    pipe(p);
    r = send_fds(sv[0], &p[1], 1, "x");
    int n = recv_fds(sv[1], got, 1, 0, &fl);
    CHECK(r == 1 && n == 1 && got[0] != p[1] && write(got[0], "z", 1) == 1 && read(p[0], b, 1) == 1 && b[0] == 'z' &&
              !(fcntl(got[0], F_GETFD) & FD_CLOEXEC),
          "SCM_RIGHTS over a datagram socketpair: the new descriptor writes into the pipe");
    close(got[0]);
    /* MSG_CMSG_CLOEXEC */
    send_fds(sv[0], &p[1], 1, "x");
    n = recv_fds(sv[1], got, 1, MSG_CMSG_CLOEXEC, &fl);
    CHECK(n == 1 && (fcntl(got[0], F_GETFD) & FD_CLOEXEC), "MSG_CMSG_CLOEXEC sets FD_CLOEXEC on received descriptors");
    close(got[0]);
    /* two descriptors in one message */
    pipe(q);
    int two[2] = {p[1], q[1]};
    send_fds(sv[0], two, 2, "x");
    n = recv_fds(sv[1], got, 2, 0, &fl);
    CHECK(n == 2 && !(fl & MSG_CTRUNC) && write(got[0], "1", 1) == 1 && write(got[1], "2", 1) == 1 && read(p[0], b, 1) == 1 &&
              b[0] == '1' && read(q[0], b, 1) == 1 && b[0] == '2',
          "SCM_RIGHTS passes two descriptors in one message");
    close(got[0]);
    close(got[1]);
    /* room for one: MSG_CTRUNC, the second is closed */
    int qq[2] = {q[1], q[1]};
    send_fds(sv[0], qq, 2, "x");
    close(q[1]);
    n = recv_fds(sv[1], got, 1, 0, &fl);
    int g0 = n == 1 ? got[0] : -1;
    if (g0 >= 0) close(g0);
    CHECK(n == 1 && (fl & MSG_CTRUNC) && read(q[0], b, 1) == 0,
          "a control buffer with room for one descriptor: MSG_CTRUNC, and the other one is closed");
    close(q[0]);
    /* a bad descriptor */
    int bad = 999;
    CHECK(send_fds(sv[0], &bad, 1, "x") < 0 && errno == EBADF, "SCM_RIGHTS with a bad descriptor: EBADF");
    close(sv[0]);
    close(sv[1]);

    /* over a stream socketpair to a forked child */
    socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
    pid_t pid = fork();
    if (pid == 0) {
        close(p[1]);
        close(sv[0]);
        int fd = -1, f2;
        if (recv_fds(sv[1], &fd, 1, 0, &f2) != 1) _exit(1);
        _exit(write(fd, "hi", 2) == 2 ? 0 : 2);
    }
    close(sv[1]);
    r = send_fds(sv[0], &p[1], 1, "x");
    close(p[1]);
    int st = 0;
    waitpid(pid, &st, 0);
    CHECK(r == 1 && WIFEXITED(st) && WEXITSTATUS(st) == 0 && read(p[0], b, 3) == 2 && !memcmp(b, "hi", 2) && read(p[0], b, 1) == 0,
          "SCM_RIGHTS over a stream socketpair: a forked child writes through the pipe it received");
    close(p[0]);
    close(sv[0]);

    /* a stream record boundary */
    socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
    pipe(p);
    send(sv[0], "abc", 3, 0);
    send_fds(sv[0], &p[1], 1, "x");
    send(sv[0], "def", 3, 0);
    ssize_t first = recv(sv[1], b, sizeof b, 0);
    n = recv_fds(sv[1], got, 1, 0, &fl);
    ssize_t last = recv(sv[1], b + 3, sizeof b - 3, MSG_DONTWAIT);
    CHECK(first == 3 && !memcmp(b, "abc", 3) && n == 1 && last == 3 && !memcmp(b + 3, "def", 3),
          "stream: a message carrying descriptors is a record boundary");
    if (n == 1) close(got[0]);
    close(p[0]);
    close(p[1]);

    /* socket options */
    CHECK(get_int_opt(sv[0], SO_TYPE) == SOCK_STREAM && get_int_opt(sv[0], SO_DOMAIN) == AF_UNIX &&
              get_int_opt(sv[0], SO_PROTOCOL) == 0 && get_int_opt(sv[0], SO_ERROR) == 0 &&
              get_int_opt(sv[0], SO_ACCEPTCONN) == 0,
          "getsockopt: SO_TYPE, SO_DOMAIN, SO_PROTOCOL, SO_ERROR, SO_ACCEPTCONN");
    struct ucred uc = {0};
    socklen_t ul = sizeof uc;
    CHECK(getsockopt(sv[0], SOL_SOCKET, SO_PEERCRED, &uc, &ul) == 0 && ul == sizeof uc && uc.pid == getpid() &&
              uc.uid == geteuid() && uc.gid == getegid(),
          "SO_PEERCRED of a socketpair: this process and its ids");
    int v = 10000;
    CHECK(setsockopt(sv[0], SOL_SOCKET, SO_RCVBUF, &v, sizeof v) == 0 && get_int_opt(sv[0], SO_RCVBUF) == 20000,
          "SO_RCVBUF stores twice the value set");
    socklen_t l1 = 4;
    CHECK(getsockopt(sv[0], SOL_SOCKET, 12345, &v, &l1) < 0 && errno == ENOPROTOOPT &&
              setsockopt(sv[0], SOL_SOCKET, 12345, &v, sizeof v) < 0 && errno == ENOPROTOOPT,
          "an unknown SOL_SOCKET option: ENOPROTOOPT");
    CHECK(getsockopt(sv[0], 6, 1, &v, &l1) < 0 && errno == EOPNOTSUPP && setsockopt(sv[0], 6, 1, &v, sizeof v) < 0 &&
              errno == EOPNOTSUPP,
          "another level on an AF_UNIX socket: EOPNOTSUPP");
    CHECK(setsockopt(sv[0], SOL_SOCKET, SO_RCVBUF, &v, 2) < 0 && errno == EINVAL, "setsockopt with a short optlen: EINVAL");
    close(sv[0]);
    close(sv[1]);
    int ls = socket(AF_UNIX, SOCK_STREAM, 0), us = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    strcpy(a.sun_path, "/tmp/e75-opts.sock");
    unlink(a.sun_path);
    ul = sizeof uc;
    CHECK(bind(ls, (struct sockaddr *)&a, sizeof a) == 0 && listen(ls, 1) == 0 && get_int_opt(ls, SO_ACCEPTCONN) == 1 &&
              getsockopt(us, SOL_SOCKET, SO_PEERCRED, &uc, &ul) == 0 && uc.pid == 0 && uc.uid == 65534 && uc.gid == 65534,
          "SO_ACCEPTCONN of a listener; SO_PEERCRED without a peer: pid 0, the overflow ids");
    close(ls);
    close(us);
    unlink(a.sun_path);

    /* SO_RCVTIMEO */
    socketpair(AF_UNIX, SOCK_DGRAM, 0, sv);
    struct timeval tv = {0, 200000}, tv2 = {0};
    socklen_t tl = sizeof tv2;
    struct timespec t0, t1;
    setsockopt(sv[1], SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    getsockopt(sv[1], SOL_SOCKET, SO_RCVTIMEO, &tv2, &tl);
    clock_gettime(CLOCK_MONOTONIC, &t0);
    r = (int)recv(sv[1], b, 1, 0);
    int e = errno;
    clock_gettime(CLOCK_MONOTONIC, &t1);
    long ms = (t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000;
    CHECK(r < 0 && e == EAGAIN && ms >= 190 && ms < 3000 && tv2.tv_sec == 0 && tv2.tv_usec == 200000,
          "SO_RCVTIMEO 200 ms: recv fails with EAGAIN after the timeout");
    tv.tv_usec = 1000000;
    CHECK(setsockopt(sv[1], SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv) < 0 && errno == EDOM, "SO_RCVTIMEO with tv_usec 1000000: EDOM");

    /* SCM_CREDENTIALS with SO_PASSCRED */
    int one = 1;
    setsockopt(sv[1], SOL_SOCKET, SO_PASSCRED, &one, sizeof one);
    send(sv[0], "c", 1, 0);
    union {
        char buf[CMSG_SPACE(sizeof(struct ucred))];
        struct cmsghdr align;
    } cu;
    struct iovec cv = {b, 1};
    memset(&m, 0, sizeof m);
    m.msg_iov = &cv;
    m.msg_iovlen = 1;
    m.msg_control = cu.buf;
    m.msg_controllen = sizeof cu.buf;
    r = (int)recvmsg(sv[1], &m, 0);
    struct cmsghdr *c = CMSG_FIRSTHDR(&m);
    struct ucred rc = {0};
    if (c) memcpy(&rc, CMSG_DATA(c), sizeof rc);
    CHECK(r == 1 && c && c->cmsg_type == SCM_CREDENTIALS && c->cmsg_len == CMSG_LEN(sizeof rc) && rc.pid == getpid() &&
              rc.uid == getuid() && rc.gid == getgid() && get_int_opt(sv[1], SO_PASSCRED) == 1,
          "SO_PASSCRED: recvmsg delivers the sender's SCM_CREDENTIALS");
    pid = fork();
    if (pid == 0) {
        if (setgid(1000) || setuid(1000)) _exit(10);
        struct ucred cr = {getpid(), 0, 0};
        memset(&m, 0, sizeof m);
        memset(&cu, 0, sizeof cu);
        m.msg_iov = &cv;
        m.msg_iovlen = 1;
        m.msg_control = cu.buf;
        m.msg_controllen = sizeof cu.buf;
        c = CMSG_FIRSTHDR(&m);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_CREDENTIALS;
        c->cmsg_len = CMSG_LEN(sizeof cr);
        memcpy(CMSG_DATA(c), &cr, sizeof cr);
        if (sendmsg(sv[0], &m, 0) >= 0 || errno != EPERM) _exit(11);
        cr.uid = 1000;
        cr.gid = 1000;
        memcpy(CMSG_DATA(c), &cr, sizeof cr);
        _exit(sendmsg(sv[0], &m, 0) == 1 ? 0 : 12);
    }
    waitpid(pid, &st, 0);
    memset(&m, 0, sizeof m);
    m.msg_iov = &cv;
    m.msg_iovlen = 1;
    m.msg_control = cu.buf;
    m.msg_controllen = sizeof cu.buf;
    r = (int)recvmsg(sv[1], &m, MSG_DONTWAIT);
    c = CMSG_FIRSTHDR(&m);
    if (c) memcpy(&rc, CMSG_DATA(c), sizeof rc);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0 && r == 1 && c && rc.pid == pid && rc.uid == 1000,
          "SCM_CREDENTIALS as user 1000: forging uid 0 is EPERM, its own ids are delivered");

    /* sendmmsg/recvmmsg */
    char *txt[3] = {"1", "22", "333"};
    struct iovec sio[3], rio[3];
    char rb[3][8];
    struct mmsghdr mm[3], rm[3];
    memset(mm, 0, sizeof mm);
    memset(rm, 0, sizeof rm);
    for (int i = 0; i < 3; i++) {
        sio[i] = (struct iovec){txt[i], strlen(txt[i])};
        rio[i] = (struct iovec){rb[i], 8};
        mm[i].msg_hdr.msg_iov = &sio[i];
        mm[i].msg_hdr.msg_iovlen = 1;
        rm[i].msg_hdr.msg_iov = &rio[i];
        rm[i].msg_hdr.msg_iovlen = 1;
    }
    one = 0;
    setsockopt(sv[1], SOL_SOCKET, SO_PASSCRED, &one, sizeof one);
    int ns = sendmmsg(sv[0], mm, 3, 0), nr = recvmmsg(sv[1], rm, 3, MSG_DONTWAIT, NULL);
    CHECK(ns == 3 && nr == 3 && mm[2].msg_len == 3 && rm[0].msg_len == 1 && rm[1].msg_len == 2 && rm[2].msg_len == 3 &&
              !memcmp(rb[2], "333", 3),
          "sendmmsg and recvmmsg of three messages");
    close(sv[0]);
    close(sv[1]);
}

/* /dev/shm (stage E7.5): musl's shm_open() and sem_open() make their files there; shared mappings
   of them are shared memory between processes, and a semaphore in one is a futex that a process
   waits on and another one wakes up, through mappings at different addresses. */
static int exited_0(pid_t pid) {
    int status;
    return pid > 0 && waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static struct timespec realtime_in_ms(long ms) {
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    t.tv_nsec += (ms % 1000) * 1000000;
    t.tv_sec += ms / 1000 + t.tv_nsec / 1000000000;
    t.tv_nsec %= 1000000000;
    return t;
}

/* ---- E8.3: memfd_create and /dev/fb0 ---- */

struct pt_fb_var {   /* Linux's struct fb_var_screeninfo (musl has no kernel headers) */
    uint32_t xres, yres, xres_virtual, yres_virtual, xoffset, yoffset, bits_per_pixel, grayscale;
    uint32_t color[12], rest[24];
};

struct pt_fb_fix {   /* struct fb_fix_screeninfo, x86-64 */
    char id[16];
    uint64_t smem_start;
    uint32_t smem_len, type, type_aux, visual;
    uint16_t xpanstep, ypanstep, ywrapstep;
    uint32_t line_length;
    uint64_t mmio_start;
    uint32_t mmio_len, accel;
    uint16_t capabilities, reserved[2];
};

static void test_memfd(void) {
    struct stat st;
    char b[64];
    int fd = memfd_create("ptest", MFD_CLOEXEC);
    CHECK(fd >= 0 && fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size == 0 && (fcntl(fd, F_GETFD) & FD_CLOEXEC),
          "memfd_create: a regular file of size 0, close-on-exec with MFD_CLOEXEC");
    int plain = memfd_create("plain", 0);
    CHECK(plain >= 0 && !(fcntl(plain, F_GETFD) & FD_CLOEXEC), "memfd_create without MFD_CLOEXEC: the descriptor stays open on exec");
    if (plain >= 0) close(plain);
    char longname[260];
    memset(longname, 'n', sizeof longname - 1);
    longname[sizeof longname - 1] = 0;
    CHECK(memfd_create("x", 0x80) == -1 && errno == EINVAL, "memfd_create with an unknown flag: EINVAL");
    CHECK(memfd_create(longname, 0) == -1 && errno == EINVAL, "memfd_create with a name over 249 bytes: EINVAL");
    CHECK(memfd_create((const char *)8, 0) == -1 && errno == EFAULT, "memfd_create with a bad name pointer: EFAULT");

    CHECK(write(fd, "hello", 5) == 5 && fstat(fd, &st) == 0 && st.st_size == 5 && pread(fd, b, 16, 0) == 5 &&
              !memcmp(b, "hello", 5) && lseek(fd, 0, SEEK_SET) == 0 && read(fd, b, 2) == 2 && !memcmp(b, "he", 2),
          "memfd: write grows the file, pread and read give the bytes back");
    CHECK(ftruncate(fd, 8192) == 0 && fstat(fd, &st) == 0 && st.st_size == 8192 && pread(fd, b, 8, 4096) == 8 &&
              !memcmp(b, "\0\0\0\0\0\0\0\0", 8) && pread(fd, b, 4, 2) == 4 && !memcmp(b, "llo\0", 4),
          "memfd: ftruncate grows it with zeros; pread past the data reads zeros");
    CHECK(ftruncate(fd, 3) == 0 && ftruncate(fd, 8192) == 0 && pread(fd, b, 5, 0) == 5 && !memcmp(b, "hel\0\0", 5),
          "memfd: what a shrink cut off is gone when it grows again");
    CHECK(pread(fd, b, 8, 8192) == 0, "memfd: pread at the end gives 0");

    /* sharing: a mapping, write()/pwrite() through the descriptor, a forked child, a descriptor sent over a socket */
    int fd2 = memfd_create("map", 0);
    volatile char *m = fd2 >= 0 && ftruncate(fd2, 8192) == 0 ? mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, fd2, 0)
                                                           : MAP_FAILED;
    int ok = m != MAP_FAILED;
    if (ok) {
        m[0] = 'A';
        m[4096 + 7] = 'B';
        ok = pread(fd2, b, 1, 0) == 1 && b[0] == 'A' && pread(fd2, b, 1, 4096 + 7) == 1 && b[0] == 'B';
    }
    CHECK(ok, "memfd: what a MAP_SHARED mapping writes is what read() gives");
    ok = m != MAP_FAILED && pwrite(fd2, "Z", 1, 1) == 1 && m[1] == 'Z';
    CHECK(ok, "memfd: what write() puts in is in the mapping");
    ok = m != MAP_FAILED;
    if (ok) {
        pid_t pid = fork();
        if (pid == 0) {   /* through the inherited mapping and through one of its own */
            volatile char *c = mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, fd2, 0);
            if (c == MAP_FAILED || c == m) _exit(1);
            c[100] = 42;
            m[101] = 43;
            _exit(0);
        }
        ok = exited_0(pid) && m[100] == 42 && m[101] == 43;
    }
    CHECK(ok, "memfd: a forked child's writes (inherited mapping, and one it makes of the same descriptor) reach the parent");

    int sv[2], got[4], mflags = 0;
    ok = m != MAP_FAILED && socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0;
    if (ok) {
        pid_t pid = fork();
        if (pid == 0) {   /* receives the descriptor: another process that never saw fd2 */
            close(sv[0]);
            if (recv_fds(sv[1], got, 4, 0, &mflags) != 1) _exit(1);
            volatile char *c = mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, got[0], 0);
            if (c == MAP_FAILED || c[100] != 42) _exit(2);   /* what the parent's other child wrote */
            c[200] = 44;
            _exit(0);
        }
        close(sv[1]);
        ok = send_fds(sv[0], &fd2, 1, "x") == 1;
        ok = exited_0(pid) && ok && m[200] == 44;
        close(sv[0]);
    }
    CHECK(ok, "memfd sent with SCM_RIGHTS: the receiver maps the same memory (it sees the data, its write reaches the sender)");
    if (fd2 >= 0) close(fd2);
    CHECK(m != MAP_FAILED && m[200] == 44 && (m[300] = 5, m[300] == 5), "memfd: the mapping stays after the last close");
    if (m != MAP_FAILED) munmap((void *)m, 8192);

    /* a shrink under a mapping: the page is zeroed, not left with the old data */
    int fd3 = memfd_create("shrink", 0);
    volatile char *s3 = fd3 >= 0 && ftruncate(fd3, 8192) == 0 ? mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, fd3, 0)
                                                              : MAP_FAILED;
    ok = s3 != MAP_FAILED;
    if (ok) {
        s3[4096 + 5] = 9;
        s3[10] = 8;
        ok = ftruncate(fd3, 4096) == 0 && s3[4096 + 5] == 0 && s3[10] == 8 && ftruncate(fd3, 8192) == 0 && s3[4096 + 5] == 0;
    }
    CHECK(ok, "memfd: a shrink zeroes the pages a mapping still has past the new end");
    if (s3 != MAP_FAILED) munmap((void *)s3, 8192);
    if (fd3 >= 0) close(fd3);

    /* a private mapping: copy on write */
    int fd4 = memfd_create("private", 0);
    ok = fd4 >= 0 && write(fd4, "xx", 2) == 2;
    volatile char *p4 = ok ? mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd4, 0) : MAP_FAILED;
    ok = p4 != MAP_FAILED && p4[0] == 'x';
    if (ok) {
        p4[0] = 'y';
        ok = p4[0] == 'y' && pread(fd4, b, 2, 0) == 2 && !memcmp(b, "xx", 2);
    }
    CHECK(ok, "memfd: a MAP_PRIVATE mapping reads the data and a write to it stays private");
    if (p4 != MAP_FAILED) munmap((void *)p4, 4096);
    if (fd4 >= 0) close(fd4);

    /* the size bounds the page array (E7.16's open point, for memfd): a mapping far longer than the file, touched
       at its end, must not make the kernel ask for an index that long (a 1 TiB mapping: 2 GiB) */
    int fd5 = memfd_create("bound", 0);
    ok = fd5 >= 0 && ftruncate(fd5, 4096) == 0;
    if (ok) {
        pid_t pid = fork();
        if (pid == 0) {
            volatile char *w = mmap(NULL, 1ULL << 40, PROT_READ | PROT_WRITE, MAP_SHARED, fd5, 0);
            if (w == MAP_FAILED) _exit(1);
            volatile char *end = w + (1ULL << 40) - 4096;
            if (end[0] != 0) _exit(2);
            end[0] = 7;
            _exit(end[0] == 7 ? 0 : 3);
        }
        ok = exited_0(pid) && fstat(fd5, &st) == 0 && st.st_size == 4096 && pread(fd5, b, 1, 0) == 1 && b[0] == 0;
    }
    CHECK(ok, "memfd: touching the end of a 1 TiB mapping of a 4 KiB file works, and the file keeps its size");
    CHECK(fd5 >= 0 && ftruncate(fd5, 1LL << 40) == -1 && errno == EFBIG && fstat(fd5, &st) == 0 && st.st_size == 4096,
          "memfd: ftruncate past 1 GiB: EFBIG, the size stays");
    CHECK(fd5 >= 0 && pwrite(fd5, "x", 1, 1LL << 30) == -1 && errno == EFBIG, "memfd: a write past 1 GiB: EFBIG");
    if (fd5 >= 0) close(fd5);
    int fd6 = memfd_create("big", 0);
    ok = fd6 >= 0 && ftruncate(fd6, 1LL << 30) == 0;
    if (ok) {
        volatile char *w = mmap(NULL, 1ULL << 30, PROT_READ | PROT_WRITE, MAP_SHARED, fd6, 0);
        ok = w != MAP_FAILED;
        if (ok) {
            w[(1ULL << 30) - 1] = 77;
            ok = w[(1ULL << 30) - 1] == 77 && pread(fd6, b, 1, (1LL << 30) - 1) == 1 && b[0] == 77;
            munmap((void *)w, 1ULL << 30);
        }
    }
    CHECK(ok, "memfd: the largest size (1 GiB) maps, and its last byte is written and read");
    if (fd6 >= 0) close(fd6);

    /* /dev/fb0 (where there is a screen): the mode, the mapping and its limits; no pixel is written here */
    int fb = open("/dev/fb0", O_RDWR);
    if (fb < 0 && errno == ENOENT) {
        printf("  skip /dev/fb0: this machine has no framebuffer\n");
        return;
    }
    struct pt_fb_var var;
    struct pt_fb_fix fix;
    CHECK(fb >= 0 && fstat(fb, &st) == 0 && S_ISCHR(st.st_mode) && (st.st_mode & 07777) == 0600 && st.st_uid == 0,
          "/dev/fb0: a character device, mode 0600, root's");
    ok = fb >= 0 && ioctl(fb, 0x4600, &var) == 0 && ioctl(fb, 0x4602, &fix) == 0;
    CHECK(ok && var.bits_per_pixel == 32 && var.xres >= 640 && var.yres >= 480 && fix.line_length >= var.xres * 4 &&
              fix.smem_len >= (uint64_t)fix.line_length * var.yres && fix.type == 0 && fix.visual == 2,
          "/dev/fb0: FBIOGET_VSCREENINFO and FBIOGET_FSCREENINFO describe a 32-bit true-color screen");
    CHECK(ok && ioctl(fb, 0x4601, &var) == 0 && (var.xres = 1, ioctl(fb, 0x4601, &var) == -1 && errno == EINVAL),
          "/dev/fb0: FBIOPUT_VSCREENINFO accepts the mode it has and refuses another");
    volatile uint32_t *px = ok ? mmap(NULL, fix.smem_len, PROT_READ, MAP_SHARED, fb, 0) : MAP_FAILED;
    CHECK(px != MAP_FAILED && ((void)px[0], (void)px[var.yres / 2 * (fix.line_length / 4)], 1),
          "/dev/fb0: the screen memory maps (MAP_SHARED) and its pixels read");
    if (px != MAP_FAILED) munmap((void *)px, fix.smem_len);
    CHECK(ok && mmap(NULL, fix.smem_len + 4096, PROT_READ, MAP_SHARED, fb, 0) == MAP_FAILED && errno == EINVAL,
          "/dev/fb0: a mapping past the end of the screen memory: EINVAL");
    CHECK(ok && mmap(NULL, 4096, PROT_READ, MAP_SHARED, fb, fix.smem_len) == MAP_FAILED && errno == EINVAL,
          "/dev/fb0: a mapping at an offset past the end: EINVAL");
    CHECK(ok && mmap(NULL, 4096, PROT_READ, MAP_PRIVATE, fb, 0) == MAP_FAILED && errno == ENODEV,
          "/dev/fb0: MAP_PRIVATE: ENODEV");
    int tty = open("/dev/console", O_RDWR);
    int kd = -1;
    CHECK(tty >= 0 && ioctl(tty, 0x4B3B, &kd) == 0 && kd == 0, "KDGETMODE: the console is in text mode (KD_TEXT)");
    CHECK(tty >= 0 && ioctl(tty, 0x4B3A, 5) == -1 && errno == EINVAL, "KDSETMODE with a mode that does not exist: EINVAL");
    if (tty >= 0) close(tty);
    pid_t pid = fork();
    if (pid == 0) {   /* an ordinary user may not open the screen */
        if (setgid(1000) != 0 || setuid(1000) != 0) _exit(1);
        _exit(open("/dev/fb0", O_RDWR) == -1 && errno == EACCES ? 0 : 2);
    }
    CHECK(exited_0(pid), "/dev/fb0: an unprivileged user cannot open it (EACCES)");
    if (fb >= 0) close(fb);
}

/* Stage E7.5: what CPython's own tests (test_posix, test_signal) found */
static void test_cpython_findings(void) {
    /* renameat() with two different directory descriptors (test_posix test_rename_dir_fd) */
    mkdir("/tmp/ptest-rd1", 0755);
    mkdir("/tmp/ptest-rd2", 0755);
    int d1 = open("/tmp/ptest-rd1", O_RDONLY | O_DIRECTORY), d2 = open("/tmp/ptest-rd2", O_RDONLY | O_DIRECTORY);
    close(open("/tmp/ptest-rd1/f", O_WRONLY | O_CREAT, 0644));
    struct stat st;
    CHECK(renameat(d1, "f", d2, "g") == 0 && stat("/tmp/ptest-rd2/g", &st) == 0 && stat("/tmp/ptest-rd1/f", &st) == -1,
          "renameat() between two directory descriptors (relative names)");
    unlink("/tmp/ptest-rd2/g");
    close(d1);
    close(d2);
    rmdir("/tmp/ptest-rd1");
    rmdir("/tmp/ptest-rd2");

    /* sched_getaffinity: size, then pid, then buffer, as Linux (test_posix test_sched_getaffinity) */
    unsigned long mask = 0;
    CHECK(syscall(SYS_sched_getaffinity, -1, sizeof mask, &mask) == -1 && errno == ESRCH,
          "sched_getaffinity(-1): ESRCH");
    CHECK(syscall(SYS_sched_getaffinity, 0, 4, &mask) == -1 && errno == EINVAL, "sched_getaffinity size 4: EINVAL");
    CHECK(syscall(SYS_sched_getaffinity, 0, sizeof mask, &mask) == 8 && mask == 1, "sched_getaffinity(0): CPU 0");

    /* rt_sigtimedwait (sigwait, sigwaitinfo, sigtimedwait; test_signal PendingSignalsTests) */
    sigset_t set, old;
    sigemptyset(&set);
    sigaddset(&set, SIGUSR1);
    sigaddset(&set, SIGUSR2);
    sigprocmask(SIG_BLOCK, &set, &old);
    siginfo_t si;
    memset(&si, 0, sizeof si);
    kill(getpid(), SIGUSR1);
    struct timespec ts = {1, 0};
    CHECK(sigtimedwait(&set, &si, &ts) == SIGUSR1 && si.si_signo == SIGUSR1, "sigtimedwait takes a pending signal");
    sigset_t pend;
    sigpending(&pend);
    CHECK(!sigismember(&pend, SIGUSR1), "the signal taken by sigtimedwait is no longer pending");
    ts = (struct timespec){0, 50000000};
    CHECK(sigtimedwait(&set, &si, &ts) == -1 && errno == EAGAIN, "sigtimedwait: EAGAIN after its timeout");
    pid_t child = fork();
    if (child == 0) {
        usleep(100000);
        kill(getppid(), SIGUSR2);
        _exit(0);
    }
    CHECK(sigwaitinfo(&set, &si) == SIGUSR2 && si.si_signo == SIGUSR2,
          "sigwaitinfo wakes up for a blocked signal sent later");
    waitpid(child, NULL, 0);
    int sig = 0;
    kill(getpid(), SIGUSR2);
    CHECK(sigwait(&set, &sig) == 0 && sig == SIGUSR2, "sigwait");
    sigprocmask(SIG_SETMASK, &old, NULL);
}

static void test_shm(void) {
    struct stat st;
    CHECK(stat("/dev/shm", &st) == 0 && S_ISDIR(st.st_mode) && (st.st_mode & 07777) == 01777 && st.st_uid == 0,
          "/dev/shm: a directory, mode 01777, owned by root");
    CHECK(rmdir("/tmp/.shm") == -1 && errno == EBUSY, "the directory mounted on /dev/shm cannot be removed: EBUSY");

    shm_unlink("/ptest-shm");
    int fd = shm_open("/ptest-shm", O_RDWR | O_CREAT | O_EXCL, 0600);
    CHECK(fd >= 0 && ftruncate(fd, 8192) == 0 && fstat(fd, &st) == 0 && st.st_size == 8192,
          "shm_open(O_CREAT|O_EXCL) + ftruncate");
    CHECK(shm_open("/ptest-shm", O_RDWR | O_CREAT | O_EXCL, 0600) == -1 && errno == EEXIST,
          "shm_open(O_CREAT|O_EXCL) of an existing name: EEXIST");
    CHECK(stat("/dev/shm/ptest-shm", &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0777) == 0600,
          "shm_open's object is the file /dev/shm/NAME");
    volatile int *m = fd >= 0 ? mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : MAP_FAILED;
    int ok = m != MAP_FAILED;
    if (ok) {
        m[0] = m[1500] = 0;
        pid_t pid = fork();
        if (pid == 0) {   /* writes through the inherited mapping and through a new one */
            int cfd = shm_open("/ptest-shm", O_RDWR, 0);
            volatile int *c = cfd >= 0 ? mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, cfd, 0) : MAP_FAILED;
            if (c == MAP_FAILED || c == m) _exit(1);
            c[0] = 4242;
            m[1500] = 77;
            _exit(0);
        }
        ok = exited_0(pid) && m[0] == 4242 && m[1500] == 77;
    }
    CHECK(ok, "a child's writes to a shm_open object (MAP_SHARED, two mappings) reach the parent");

    /* a process-shared semaphore in the object: the parent waits, a child posts through its own mapping */
    sem_t *ps = (sem_t *)(m + 512);
    ok = m != MAP_FAILED && sem_init(ps, 1, 0) == 0;
    if (ok) {
        pid_t pid = fork();
        if (pid == 0) {
            int cfd = shm_open("/ptest-shm", O_RDWR, 0);
            volatile int *c = cfd >= 0 ? mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, cfd, 0) : MAP_FAILED;
            if (c == MAP_FAILED) _exit(1);
            usleep(100000);   /* the parent is asleep in the futex by now */
            _exit(sem_post((sem_t *)(c + 512)) == 0 ? 0 : 1);
        }
        struct timespec t = realtime_in_ms(5000);
        int r = sem_timedwait(ps, &t);
        ok = exited_0(pid) && r == 0;
    }
    CHECK(ok, "sem_timedwait on a shared semaphore wakes up on a child's sem_post at another address");
    if (m != MAP_FAILED) munmap((void *)m, 8192);
    if (fd >= 0) close(fd);
    CHECK(shm_unlink("/ptest-shm") == 0 && shm_open("/ptest-shm", O_RDWR, 0) == -1 && errno == ENOENT,
          "shm_unlink removes the name");
    CHECK(shm_unlink("/ptest-shm") == -1 && errno == ENOENT, "shm_unlink of a missing name: ENOENT");

    /* named semaphores */
    sem_unlink("/ptest-sem");
    sem_t *s = sem_open("/ptest-sem", O_CREAT | O_EXCL, 0600, 0);
    CHECK(s != SEM_FAILED && stat("/dev/shm/ptest-sem", &st) == 0 && S_ISREG(st.st_mode),
          "sem_open(O_CREAT|O_EXCL) makes /dev/shm/NAME (musl; glibc's is sem.NAME)");
    CHECK(sem_open("/ptest-sem", O_CREAT | O_EXCL, 0600, 0) == SEM_FAILED && errno == EEXIST,
          "sem_open(O_CREAT|O_EXCL) of an existing name: EEXIST");
    ok = s != SEM_FAILED;
    if (ok) {
        struct timespec t = realtime_in_ms(200);
        int r = sem_timedwait(s, &t);
        ok = r == -1 && errno == ETIMEDOUT;
    }
    CHECK(ok, "sem_timedwait on a named semaphore at 0: ETIMEDOUT after its timeout");
    ok = s != SEM_FAILED;
    if (ok) {
        pid_t pid = fork();
        if (pid == 0) {
            sem_t *c = sem_open("/ptest-sem", 0);
            usleep(100000);
            _exit(c != SEM_FAILED && sem_post(c) == 0 && sem_post(c) == 0 ? 0 : 1);
        }
        struct timespec t = realtime_in_ms(5000);
        int r1 = sem_timedwait(s, &t), r2 = sem_timedwait(s, &t), v = -1;
        ok = exited_0(pid) && r1 == 0 && r2 == 0 && sem_getvalue(s, &v) == 0 && v == 0;
    }
    CHECK(ok, "a named semaphore across fork: two sem_posts in the child, two sem_timedwaits in the parent");
    ok = s != SEM_FAILED;
    if (ok) {   /* the other way: the child waits, the parent posts */
        pid_t pid = fork();
        if (pid == 0) {
            struct timespec t = realtime_in_ms(5000);
            _exit(sem_timedwait(s, &t) == 0 ? 0 : 1);
        }
        usleep(100000);
        ok = sem_post(s) == 0 && exited_0(pid);
    }
    CHECK(ok, "a child waiting on a named semaphore wakes up on the parent's sem_post");
    CHECK(sem_unlink("/ptest-sem") == 0 && sem_open("/ptest-sem", 0) == SEM_FAILED && errno == ENOENT,
          "sem_unlink removes the name");
    CHECK(s != SEM_FAILED && sem_post(s) == 0 && sem_close(s) == 0, "an unlinked semaphore still works until sem_close");
    DIR *d = opendir("/dev/shm");
    int left = 0;
    for (struct dirent *e; d && (e = readdir(d));)
        if (!strncmp(e->d_name, "tmp-", 4) || !strcmp(e->d_name, "ptest-sem") || !strcmp(e->d_name, "ptest-shm"))
            left++;
    if (d) closedir(d);
    CHECK(d && left == 0, "sem_open's temporary files are gone, and the unlinked names");
}

static uint64_t gap_ns(clockid_t c) {
    struct timespec t;
    if (clock_gettime(c, &t)) return 0;
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}

static void gap_spin_ms(int ms) {   /* burns CPU for ms of real time */
    uint64_t end = gap_ns(CLOCK_MONOTONIC) + (uint64_t)ms * 1000000u;
    while (gap_ns(CLOCK_MONOTONIC) < end) {
    }
}

static void *gap_thread(void *arg) {   /* runs until *arg becomes 0 */
    while (*(volatile clockid_t *)arg) sched_yield();
    return NULL;
}

/* Kernel gaps CPython's test suite found (stage E7.5, second part) */
static void test_kernel_gaps(void) {
    /* getcwd of a path of ~3000 bytes (15 levels of 200-byte names), and past 4096 bytes */
    char name[201], start[256], *buf = malloc(8192);
    memset(name, 'd', 200);
    name[200] = 0;
    int ok = getcwd(start, sizeof start) != NULL && chdir("/tmp") == 0 && mkdir("ptest-deep", 0755) == 0 &&
             chdir("ptest-deep") == 0;
    int levels = 0;
    for (; ok && levels < 15; levels++)
        if (mkdir(name, 0755) || chdir(name)) ok = 0;
    char small[64];
    CHECK(ok && getcwd(buf, 4096) == buf && strlen(buf) == strlen("/tmp/ptest-deep") + 15 * 201 &&
              strncmp(buf, "/tmp/ptest-deep/ddd", 19) == 0,
          "getcwd of a 3030-byte path (chdir 15 levels deep)");
    CHECK(getcwd(small, sizeof small) == NULL && errno == ERANGE, "getcwd of a long path into a small buffer: ERANGE");
    for (; ok && levels < 21; levels++)
        if (mkdir(name, 0755) || chdir(name)) ok = 0;
    CHECK(ok && getcwd(buf, 8192) == NULL && errno == ENAMETOOLONG, "getcwd of a path longer than 4096 bytes: ENAMETOOLONG");
    for (; levels > 0; levels--)
        if (chdir("..") || rmdir(name)) break;
    CHECK(levels == 0 && chdir("..") == 0 && rmdir("ptest-deep") == 0 && chdir(start) == 0, "the deep tree is removed");
    free(buf);

    /* getrusage and wait4's rusage */
    gap_spin_ms(30);
    struct rusage ru, rt, rc;
    ok = getrusage(RUSAGE_SELF, &ru) == 0 && getrusage(RUSAGE_THREAD, &rt) == 0;
    long self_us = ru.ru_utime.tv_sec * 1000000 + ru.ru_utime.tv_usec + ru.ru_stime.tv_sec * 1000000 + ru.ru_stime.tv_usec;
    long thr_us = rt.ru_utime.tv_sec * 1000000 + rt.ru_utime.tv_usec + rt.ru_stime.tv_sec * 1000000 + rt.ru_stime.tv_usec;
    CHECK(ok && self_us >= 20000 && thr_us >= 20000 && thr_us <= self_us + 1000 && ru.ru_utime.tv_usec < 1000000 &&
              ru.ru_maxrss > 0,
          "getrusage RUSAGE_SELF / RUSAGE_THREAD: the CPU time spent, ru_maxrss");
    CHECK(getrusage(5, &ru) == -1 && errno == EINVAL, "getrusage of an unknown who: EINVAL");
    struct rusage before;
    getrusage(RUSAGE_CHILDREN, &before);
    pid_t pid = fork();
    if (pid == 0) {
        gap_spin_ms(40);
        _exit(0);
    }
    struct rusage wr;
    memset(&wr, 0xff, sizeof wr);
    int status;
    ok = wait4(pid, &status, 0, &wr) == pid && getrusage(RUSAGE_CHILDREN, &rc) == 0;
    long w_us = wr.ru_utime.tv_sec * 1000000 + wr.ru_utime.tv_usec + wr.ru_stime.tv_sec * 1000000 + wr.ru_stime.tv_usec;
    long c_us = (rc.ru_utime.tv_sec - before.ru_utime.tv_sec) * 1000000 + rc.ru_utime.tv_usec - before.ru_utime.tv_usec +
                (rc.ru_stime.tv_sec - before.ru_stime.tv_sec) * 1000000 + rc.ru_stime.tv_usec - before.ru_stime.tv_usec;
    CHECK(ok && w_us >= 25000 && w_us < 5000000 && wr.ru_nsignals == 0, "wait4 fills the rusage of the child it collected");
    CHECK(ok && c_us >= 25000 && c_us < 5000000, "getrusage RUSAGE_CHILDREN counts a collected child");

    /* getpriority / setpriority / nice */
    errno = 0;
    ok = getpriority(PRIO_PROCESS, 0) == 0 && errno == 0;
    CHECK(ok && setpriority(PRIO_PROCESS, 0, 5) == 0 && getpriority(PRIO_PROCESS, getpid()) == 5 &&
              getpriority(PRIO_PGRP, 0) <= 5 && nice(1) == 6 && getpriority(PRIO_PROCESS, 0) == 6,
          "setpriority / getpriority / nice of the process");
    CHECK(setpriority(PRIO_PROCESS, 0, 40) == 0 && getpriority(PRIO_PROCESS, 0) == 19 &&
              syscall(SYS_getpriority, PRIO_PROCESS, 0) == 1,
          "a nice value is clamped to 19; the system call returns 20 - nice");
    CHECK(setpriority(PRIO_PROCESS, 999999, 0) == -1 && errno == ESRCH && getpriority(PRIO_PROCESS, 999999) == -1 &&
              errno == ESRCH && setpriority(7, 0, 0) == -1 && errno == EINVAL,
          "setpriority / getpriority: ESRCH for nobody, EINVAL for an unknown which");
    setpriority(PRIO_PROCESS, 0, 6);
    int fds[2];
    pid = fork();
    if (pid == 0) {
        int r = 0;
        if (getpriority(PRIO_PROCESS, 0) != 6) r |= 1;   /* fork keeps it */
        if (setgid(1000) || setuid(1000)) _exit(200);
        if (setpriority(PRIO_PROCESS, 0, 3) != -1 || errno != EACCES) r |= 2;   /* lowering it */
        if (setpriority(PRIO_PROCESS, 0, 8) != 0 || getpriority(PRIO_PROCESS, 0) != 8) r |= 4;
        if (setpriority(PRIO_PROCESS, getppid(), 10) != -1 || errno != EPERM) r |= 8;   /* root's */
        if (pipe(fds) || fcntl(fds[0], F_SETPIPE_SZ, 2 << 20) != -1 || errno != EPERM) r |= 16;
        _exit(r);
    }
    ok = waitpid(pid, &status, 0) == pid && WIFEXITED(status);
    CHECK(ok && WEXITSTATUS(status) == 0, "as a user: EACCES lowering nice, EPERM for root's process, pipe size > 1 MiB EPERM");
    CHECK(setpriority(PRIO_PROCESS, 0, 0) == 0 && getpriority(PRIO_PROCESS, 0) == 0, "root may lower its nice value");

    /* F_GETPIPE_SZ / F_SETPIPE_SZ */
    ok = pipe(fds) == 0;
    CHECK(ok && fcntl(fds[1], F_GETPIPE_SZ) == 4096 && fcntl(fds[0], F_SETPIPE_SZ, 65536) == 65536 &&
              fcntl(fds[1], F_GETPIPE_SZ) == 65536,
          "F_GETPIPE_SZ: 4096; F_SETPIPE_SZ 65536 grows the pipe");
    char *big = calloc(1, 65536);
    fcntl(fds[1], F_SETFL, O_NONBLOCK);
    CHECK(write(fds[1], big, 20000) == 20000 && write(fds[1], big, 65536) == 65536 - 20000,
          "a grown pipe holds 64 KiB");
    CHECK(fcntl(fds[1], F_SETPIPE_SZ, 4096) == -1 && errno == EBUSY, "F_SETPIPE_SZ below the bytes in the pipe: EBUSY");
    ok = read(fds[0], big, 65536) == 65536 && big[0] == 0;
    CHECK(ok && fcntl(fds[1], F_SETPIPE_SZ, 5000) == 8192 && fcntl(fds[1], F_SETPIPE_SZ, 0) == 4096 &&
              write(fds[1], big, 5000) == 4096,
          "F_SETPIPE_SZ rounds up to a power-of-two number of pages (at least one)");
    int fd = open("/tmp/ptest-psz", O_RDWR | O_CREAT, 0600);
    CHECK(fcntl(fd, F_GETPIPE_SZ) == -1 && errno == EBADF, "F_GETPIPE_SZ of a regular file: EBADF");
    close(fd);
    unlink("/tmp/ptest-psz");
    close(fds[0]);
    close(fds[1]);
    free(big);

    /* CPU-time clocks */
    uint64_t p0 = gap_ns(CLOCK_PROCESS_CPUTIME_ID), t0 = gap_ns(CLOCK_THREAD_CPUTIME_ID);
    usleep(50000);
    uint64_t p1 = gap_ns(CLOCK_PROCESS_CPUTIME_ID), t1 = gap_ns(CLOCK_THREAD_CPUTIME_ID);
    CHECK(p0 && t0 && p1 - p0 < 10000000 && t1 - t0 < 10000000, "CPU-time clocks do not count a 50 ms sleep");
    uint64_t end = gap_ns(CLOCK_MONOTONIC) + 5000000, last = gap_ns(CLOCK_THREAD_CPUTIME_ID);
    int changes = 0;
    while (gap_ns(CLOCK_MONOTONIC) < end) {
        uint64_t now = gap_ns(CLOCK_THREAD_CPUTIME_ID);
        if (now != last) changes++;
        last = now;
    }
    uint64_t t2 = gap_ns(CLOCK_THREAD_CPUTIME_ID);
    CHECK(t2 - t1 >= 3000000 && t2 - t1 < 1000000000 && changes > 50,
          "CLOCK_THREAD_CPUTIME_ID advances smoothly over 5 ms of spinning");
    CHECK(gap_ns(CLOCK_PROCESS_CPUTIME_ID) >= t2, "the process clock includes the thread's time");
    struct timespec res;
    CHECK(clock_getres(CLOCK_THREAD_CPUTIME_ID, &res) == 0 && res.tv_sec == 0 && res.tv_nsec <= 1000000 &&
              clock_getres(CLOCK_PROCESS_CPUTIME_ID, &res) == 0 && res.tv_sec == 0 && res.tv_nsec <= 1000000,
          "clock_getres of the CPU-time clocks: at most 1 ms");
    clockid_t cid = 0, tid_clock = 0;
    pthread_t th;
    ok = clock_getcpuclockid(0, &cid) == 0 && gap_ns(cid) >= t2 && clock_getcpuclockid(getpid(), &cid) == 0 &&
         gap_ns(cid) >= t2 && pthread_getcpuclockid(pthread_self(), &tid_clock) == 0 && gap_ns(tid_clock) >= t2;
    CHECK(ok, "clock_getcpuclockid / pthread_getcpuclockid clocks of the caller");
    clockid_t other = 1;
    ok = pthread_create(&th, NULL, gap_thread, &other) == 0;
    clockid_t th_clock = 0;
    ok = ok && pthread_getcpuclockid(th, &th_clock) == 0 && clock_getres(th_clock, &res) == 0 &&
         clock_gettime(th_clock, &res) == 0;
    other = 0;
    pthread_join(th, NULL);
    CHECK(ok, "pthread_getcpuclockid of another thread of the process");
    struct timespec ts;
    pid = fork();   /* another process: its process clock may be read, not its threads' */
    if (pid == 0) {
        pause();
        _exit(0);
    }
    clockid_t virt = (clockid_t)((~0u << 3) | 1), child_thread = (clockid_t)((~(unsigned)pid << 3) | 6);
    ok = clock_getcpuclockid(pid, &cid) == 0 && clock_gettime(cid, &ts) == 0;
    CHECK(ok && clock_gettime(virt, &ts) == 0 && clock_gettime((clockid_t)((~0u << 3) | 0), &ts) == 0 &&
              clock_gettime(child_thread, &ts) == -1 && errno == EINVAL &&
              clock_gettime((clockid_t)((~0u << 3) | 3), &ts) == -1 && errno == EINVAL &&
              clock_getcpuclockid(999999, &cid) == ESRCH,
          "another process's clock, CPUCLOCK_VIRT / PROF; its thread, a bad type and nobody: EINVAL / ESRCH");
    kill(pid, SIGKILL);
    waitpid(pid, &status, 0);
}

/* ---- "#!" scripts, /bin/sh (stage E7.5: CPython's test_subprocess) ---------------------- */

/* fork + execve(path, argv); the child's exit code, or -errno of execve, or -1000 */
static int exec_code(const char *path, char *const argv[]) {
    int p[2];
    if (pipe2(p, O_CLOEXEC) != 0) return -1000;
    pid_t pid = fork();
    if (pid == 0) {
        execve(path, argv, environ);
        int e = errno;
        write(p[1], &e, sizeof e);
        _exit(127);
    }
    close(p[1]);
    int e = 0, status = 0;
    ssize_t n = read(p[0], &e, sizeof e);
    close(p[0]);
    if (pid < 0 || waitpid(pid, &status, 0) != pid) return -1000;
    if (n == sizeof e) return -e;
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1000;
}

static void write_script(const char *path, const char *text) {
    unlink(path);
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0755);
    if (fd >= 0) {
        write(fd, text, strlen(text));
        close(fd);
    }
}

static void test_scripts(void) {
    char text[512];
    snprintf(text, sizeof text, "#!%s  script-child  \nignored\n", self_path);
    write_script("/tmp/ptest-script", text);
    char *a1[] = {"name-ignored", "one", "two", NULL};
    CHECK(exec_code("/tmp/ptest-script", a1) == 11,
          "execve of a #! script runs its interpreter: INTERP ARG PATH argv[1]...");
    snprintf(text, sizeof text, "#!/tmp/ptest-script\n");
    write_script("/tmp/ptest-script2", text);
    char *a2[] = {"x", NULL};
    CHECK(exec_code("/tmp/ptest-script2", a2) == 12, "a #! script may name another script as its interpreter");
    write_script("/tmp/ptest-loop", "#!/tmp/ptest-loop\n");
    CHECK(exec_code("/tmp/ptest-loop", a2) == -ELOOP, "a script that is its own interpreter: ELOOP");
    write_script("/tmp/ptest-noexec", "plain text\n");
    CHECK(exec_code("/tmp/ptest-noexec", a2) == -ENOEXEC, "a file that is neither ELF nor #!: ENOEXEC");
    unlink("/tmp/ptest-script");
    unlink("/tmp/ptest-script2");
    unlink("/tmp/ptest-loop");
    unlink("/tmp/ptest-noexec");

    char target[64] = {0};
    struct stat st;
    CHECK(lstat("/bin/sh", &st) == 0 && S_ISLNK(st.st_mode) && readlink("/bin/sh", target, sizeof target - 1) > 0 &&
              !strcmp(target, "/system/bin/sh"),
          "/bin/sh is a symbolic link to /system/bin/sh");
    CHECK(stat("/usr/bin/env", &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0111), "/usr/bin/env is a program");
    char *s1[] = {"sh", "-c", "exit 3", NULL};
    CHECK(exec_code("/bin/sh", s1) == 3, "/bin/sh -c 'exit 3': 3");
    char *s2[] = {"sh", "-c", "cd /nonexistent; exit 9", NULL};
    CHECK(exec_code("/bin/sh", s2) == 9, "sh -c 'A; B' runs B after A failed");
    char *s3[] = {"sh", "-c", "cd /tmp && exit 7 || exit 8", NULL};
    char *s4[] = {"sh", "-c", "cd /nonexistent && exit 7 || exit 8", NULL};
    CHECK(exec_code("/bin/sh", s3) == 7 && exec_code("/bin/sh", s4) == 8, "sh -c: && and || as in POSIX");
    char *s5[] = {"sh", "-c", "exit 'a;b' ; exit 6", NULL};
    CHECK(exec_code("/bin/sh", s5) == 0, "sh -c: a quoted ; does not separate commands");
    char *e2[] = {"env", "-i", "OPALINE_TEST=yes", (char *)self_path, "exec-child", "arg with spaces", NULL};
    CHECK(exec_code("/usr/bin/env", e2) == 7, "/usr/bin/env -i NAME=VALUE PROGRAM ARG");
    /* test_subprocess test_args_string: a "#!/bin/sh" script; sh FILE runs it, exec replaces sh */
    snprintf(text, sizeof text, "#!/bin/sh\n# a comment\ncd /nonexistent; exec '%s' exec-child 'arg with spaces'\nexit 1\n",
             self_path);
    write_script("/tmp/ptest-shscript", text);
    char *e3[] = {"x", NULL};
    char *e4[] = {"env", "-i", "OPALINE_TEST=yes", "/tmp/ptest-shscript", NULL};
    CHECK(exec_code("/tmp/ptest-shscript", e3) == 1 && exec_code("/usr/bin/env", e4) == 7,
          "a #!/bin/sh script runs its lines; exec replaces the shell");
    unlink("/tmp/ptest-shscript");
}

/* ---- what the E7.5 CPython test-suite subset found (tests/python/cpython_tests.txt) --------- */
static void test_cpython_suite(void) {
    int p[2];
    char c;
    CHECK(pipe2(p, O_NONBLOCK | O_CLOEXEC) == 0 && (fcntl(p[0], F_GETFL) & O_NONBLOCK) &&
              (fcntl(p[1], F_GETFL) & O_NONBLOCK) && read(p[0], &c, 1) == -1 && errno == EAGAIN,
          "pipe2(O_NONBLOCK): both ends non-blocking, an empty read fails with EAGAIN");
    close(p[0]);
    close(p[1]);
    int n = open("/dev/null", O_RDWR);
    CHECK(n >= 0 && lseek(n, 10, SEEK_SET) == 0 && lseek(n, 0, SEEK_END) == 0 && lseek(n, 0, 99) == -1 &&
              errno == EINVAL,
          "lseek on /dev/null succeeds with 0 (Linux null_lseek); a bad whence is EINVAL");
    close(n);
    struct rlimit rl;
    int got = 0, fds[200];
    for (int i = 0; i < 200; i++)
        if ((fds[i] = dup(1)) >= 0) got++;
    for (int i = 0; i < 200; i++)
        if (fds[i] >= 0) close(fds[i]);
    CHECK(getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur >= 256 && got == 200,
          "200 more open files (test_tempfile keeps 100 open); RLIMIT_NOFILE is 256");
}

/* test_tarfile test_realpath_limit_attack: a path argument may be up to Linux's PATH_MAX (4096 with
   its zero); 15 directories of 240 characters make one of about 3.6 KB */
static void test_path_max(void) {
    static char path[4096 + 16], longer[4096 + 1];   /* 4096: Linux's PATH_MAX */
    char comp[241];
    memset(comp, 'd', 240);
    comp[240] = 0;
    strcpy(path, "/tmp/ptest-pathmax");
    int ok = mkdir(path, 0755) == 0;
    for (int i = 0; ok && i < 15; i++) {
        strcat(path, "/");
        strcat(path, comp);
        ok = mkdir(path, 0755) == 0;
    }
    size_t dirlen = strlen(path);
    strcat(path, "/f");
    int fd = ok ? open(path, O_CREAT | O_WRONLY, 0644) : -1;
    struct stat st;
    CHECK(ok && dirlen > 3600 && fd >= 0 && write(fd, "x", 1) == 1 && stat(path, &st) == 0 && st.st_size == 1,
          "a 3.6 KB path (< PATH_MAX 4096): mkdir, open(O_CREAT), stat");
    if (fd >= 0) close(fd);
    memset(longer, 'a', 4096);
    longer[0] = '/';
    longer[4096] = 0;
    CHECK(stat(longer, &st) == -1 && errno == ENAMETOOLONG, "a path of PATH_MAX bytes without its zero: ENAMETOOLONG");
    unlink(path);
    path[dirlen] = 0;
    while (strlen(path) > strlen("/tmp/ptest-pathmax")) {
        rmdir(path);
        *strrchr(path, '/') = 0;
    }
    CHECK(rmdir(path) == 0, "the long path's directories removed with their full paths");
}

/*
 * rt_sigreturn must read the signal frame once (stage E7.6). Each child calls it in a loop with a
 * hand-made frame while a second thread overwrites one field of that frame with a kernel address.
 * There is one CPU, so that thread only runs when the timer preempts the loop: before the kernel
 * looks at the frame (the child is killed: fine), or between its check and its use of the field,
 * which must have no effect. The address is a mapped one (the kernel image), so that a kernel with
 * the bug shows it here instead of panicking.
 */
#define KERNEL_IMAGE 0xFFFFFFFF80000000UL
#define RACE_SENTINEL 0x5A5A1234ABCD5A5AUL
#define RACE_BUG 77
#define RACE_BUDGET 78   /* the child ended by itself: no preemption landed in a bad place */
enum { UC_RSP = 160 / 8, UC_RIP = 168 / 8, UC_EFLAGS = 176 / 8, UC_FPSTATE = 224 / 8 };

/* what rt_sigreturn reads: the return address (already popped), ucontext, siginfo */
static struct { unsigned long pretcode, uc[38 + 16]; } race_frame __attribute__((aligned(16)));
static unsigned char race_fx[512] __attribute__((aligned(64)));
static volatile int race_armed;
static int race_field;

static void *race_writer(void *arg) {
    (void)arg;
    for (;;) {
        if (race_armed) ((volatile unsigned long *)race_frame.uc)[race_field] = KERNEL_IMAGE;
        sched_yield();
    }
    return NULL;
}

/* rt_sigreturn to the instruction after it; returns the XMM0 it loaded. */
static unsigned long race_sigreturn(void) {
    unsigned long *uc = race_frame.uc, xmm0;
    __asm__ volatile(
        "addq $-128, %%rsp\n\t"            /* past the red zone */
        "pushq %%rbp\n\tpushq %%rbx\n\t"
        "movq %%rsp, 160(%%rdi)\n\t"
        "leaq 1f(%%rip), %%rax\n\tmovq %%rax, 168(%%rdi)\n\t"
        "movl $1, race_armed(%%rip)\n\t"
        "movq %%rdi, %%rsp\n\t"
        "movl $15, %%eax\n\tsyscall\n"
        "1:\n\t"
        "movl $0, race_armed(%%rip)\n\t"
        "popq %%rbx\n\tpopq %%rbp\n\t"
        "subq $-128, %%rsp\n\t"
        "movq %%xmm0, %0\n\t"
        : "=r"(xmm0), "+D"(uc) :
        : "rax", "rcx", "rdx", "rsi", "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15",
          "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7", "xmm8", "xmm9", "xmm10",
          "xmm11", "xmm12", "xmm13", "xmm14", "xmm15", "cc", "memory");
    return xmm0;
}

static void on_race_segv(int sig, siginfo_t *info, void *ctx) {
    (void)sig, (void)info;
    _exit((unsigned long)((ucontext_t *)ctx)->uc_mcontext.gregs[REG_RIP] == KERNEL_IMAGE ? RACE_BUG : 79);
}

static int race_child(int field, long ms) {
    static char stack[16384];
    stack_t ss = {.ss_sp = stack, .ss_size = sizeof stack};
    struct sigaction sa = {.sa_sigaction = on_race_segv, .sa_flags = SA_SIGINFO | SA_ONSTACK};
    sigaltstack(&ss, NULL);
    sigaction(SIGSEGV, &sa, NULL);   /* reached only if user code faults: rt_sigreturn's own kill is not catchable */
    race_field = field;
    __asm__ volatile("fxsave64 %0" : "=m"(race_fx));
    *(unsigned long *)(race_fx + 160) = RACE_SENTINEL;   /* XMM0 */
    pthread_t th;
    if (pthread_create(&th, NULL, race_writer, NULL)) return 80;
    struct timespec t0, t;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    do {
        for (int i = 0; i < 200; i++) {
            memset(race_frame.uc, 0, sizeof race_frame.uc);
            race_frame.uc[UC_EFLAGS] = 0x202;
            race_frame.uc[UC_FPSTATE] = (unsigned long)race_fx;
            if (race_sigreturn() != RACE_SENTINEL) _exit(RACE_BUG);
        }
        clock_gettime(CLOCK_MONOTONIC, &t);
    } while ((t.tv_sec - t0.tv_sec) * 1000 + (t.tv_nsec - t0.tv_nsec) / 1000000 < ms);
    _exit(RACE_BUDGET);
}

/* Runs children until one shows the bug, or until enough preemptions hit the call (the kernel killed
   the child: the writer really ran in the middle of it). */
static void race_check(int field, const char *what, const char *hit) {
    int bugs = 0, kills = 0, other = 0;
    struct timespec t0, t;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    long ms = 0;
    while (!bugs && !other && (ms < 2000 || (kills < 10 && ms < 15000))) {
        int status = 0;
        pid_t pid = fork();
        if (pid == 0) _exit(race_child(field, 1000));
        if (pid < 0) break;
        waitpid(pid, &status, 0);
        if (exited_with(status, RACE_BUG)) bugs++;
        else if (WIFSIGNALED(status) && WTERMSIG(status) == SIGSEGV) kills++;
        else if (!exited_with(status, RACE_BUDGET)) other++;
        clock_gettime(CLOCK_MONOTONIC, &t);
        ms = (t.tv_sec - t0.tv_sec) * 1000 + (t.tv_nsec - t0.tv_nsec) / 1000000;
    }
    printf("  sigreturn race: %d bugs, %d killed, %d other in %ld ms\n", bugs, kills, other, ms);
    CHECK(!bugs && !other, what);
    CHECK(kills >= 10 || bugs, hit);
}

static void test_sigreturn_race(void) {
    race_check(UC_RIP, "rt_sigreturn reads the frame's RIP once",
               "the RIP race was exercised (10 writes landed around the call)");
    race_check(UC_FPSTATE, "rt_sigreturn reads the frame's fpstate pointer once",
               "the fpstate race was exercised (10 writes landed around the call)");
}

/*
 * Addresses that are not canonical (or not user space) must never reach IRETQ or SYSRET as a RIP:
 * the CPU would fault in the kernel. A handler at such an address ends the process with SIGSEGV
 * (not catchable here, like a signal frame that cannot be written; the SIGSEGV handler below exits
 * with 77 if it runs).
 */
enum { NC_KILL, NC_TIMER, NC_UD2 };

static void on_nc_segv(int sig) {
    (void)sig;
    _exit(77);
}

static int nc_handler_child(unsigned long handler, int how) {
    pid_t pid = fork();
    if (pid == 0) {
        struct sigaction sa = {.sa_handler = on_nc_segv};
        sigaction(SIGSEGV, &sa, NULL);
        sa.sa_handler = (void (*)(int))handler;
        int sig = how == NC_KILL ? SIGUSR1 : how == NC_TIMER ? SIGALRM : SIGILL;
        if (sigaction(sig, &sa, NULL)) _exit(70);
        if (how == NC_KILL) {                      /* back through SYSCALL's exit */
            kill(getpid(), sig);
        } else if (how == NC_TIMER) {              /* back through an interrupt's exit */
            struct itimerval it = {.it_value = {.tv_usec = 20000}};
            struct timespec t0, t;
            setitimer(ITIMER_REAL, &it, NULL);
            clock_gettime(CLOCK_MONOTONIC, &t0);
            do {
                for (volatile int i = 0; i < 100000; i++) {}
                clock_gettime(CLOCK_MONOTONIC, &t);
            } while (t.tv_sec - t0.tv_sec < 5);
        } else {                                   /* back through a CPU exception's exit */
            __asm__ volatile("ud2");
        }
        _exit(71);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    return status;
}

static int nc_killed(int status) { return WIFSIGNALED(status) && WTERMSIG(status) == SIGSEGV; }

static void on_nc_usr1(int sig) { (void)sig; }

static void test_non_canonical(void) {
    static const unsigned long bad[] = {
        0x0000800000000000UL, 0x8000000000000000UL, 0xFFFF7FFFFFFFFFFFUL, 0xFFFFFFFF80000000UL,
    };
    static const char *const where[] = {"after a system call", "after an interrupt", "after a CPU exception"};
    puts("non-canonical addresses:");
    for (int how = NC_KILL; how <= NC_UD2; how++) {
        int n = 0;
        for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
            int status = nc_handler_child(bad[i], how);
            if (nc_killed(status)) n++;
            else printf("  handler %#lx: status %#x\n", bad[i], status);
        }
        char what[96];
        snprintf(what, sizeof what, "a signal handler outside user space ends the process (%s)", where[how]);
        CHECK(n == sizeof bad / sizeof *bad, what);
    }
    CHECK(exited_with(nc_handler_child(0x00007FFFFFFFFFFFUL, NC_KILL), 77),
          "a handler at the last user address is called: an ordinary SIGSEGV");

    /* a restorer: the handler's own RET faults, in user mode */
    pid_t pid = fork();
    if (pid == 0) {
        struct { void (*handler)(int); unsigned long flags, restorer, mask; } ka =
            {on_nc_usr1, 0x04000000 /* SA_RESTORER */, 1UL << 63, 0};
        if (syscall(SYS_rt_sigaction, SIGUSR1, &ka, NULL, 8)) _exit(70);
        kill(getpid(), SIGUSR1);
        _exit(71);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    CHECK(nc_killed(status), "a signal restorer at a non-canonical address ends the process");

    /* a new process whose stack pointer is not canonical: IRETQ loads it, the first use faults */
    pid = fork();
    if (pid == 0) {
        long r = syscall(SYS_clone, SIGCHLD, 1UL << 63, NULL, NULL, 0);   /* the child returns on the bad stack */
        if (r <= 0) _exit(70);
        waitpid((pid_t)r, &status, 0);
        _exit(nc_killed(status) ? 0 : 71);
    }
    waitpid(pid, &status, 0);
    CHECK(exited_with(status, 0), "a new process with a non-canonical stack pointer is killed, not the system");

    /* SYSRET needs a canonical RIP: no code can end at the top of user space, where the address after
       a SYSCALL would not be canonical */
    int mapped = 0;
    for (unsigned long a = 0x00007FFFFFFFE000UL; a <= 0x0000800000000000UL; a += 4096)
        if (mmap((void *)a, 4096, PROT_READ | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) != MAP_FAILED)
            mapped++;
    CHECK(!mapped, "the last pages of user space cannot be mapped");
}

/*
 * CLONE_CHILD_SETTID (stage E7.7): the kernel writes the new thread's id at an address the caller
 * chooses, and may only do it where the program itself could write. An address it cannot write does
 * not make the fork fail (as on Linux). Three forms: a forked process, a process that shares the
 * caller's memory (vfork) and a thread.
 */
enum { ST_FORK, ST_VFORK, ST_THREAD, ST_FORMS };

#define ST_PAGE 4096
#define ST_AT   100   /* where the word is, inside its page */

static char st_stack[16384] __attribute__((aligned(16)));

static int st_child(void *arg) {
    (void)arg;
    return 7;
}

/* a fork with a given place for the id: 0 in the child, as fork() */
static pid_t st_fork(void *word) {
    return (pid_t)syscall(SYS_clone, (long)(CLONE_CHILD_SETTID | SIGCHLD), 0L, 0L, word, 0L);
}

/* a raw thread that sets *done and ends without touching its stack; its id, or -errno */
static long st_thread(void *word, volatile int *done) {
    long r = SYS_clone;
    register void *r10 __asm__("r10") = word;
    register long r8 __asm__("r8") = 0;
    register volatile int *r12 __asm__("r12") = done;
    __asm__ volatile("syscall\n\t"
                     "test %%rax, %%rax\n\t"
                     "jnz 1f\n\t"
                     "movl $1, (%%r12)\n\t"
                     "mov $60, %%eax\n\t"        /* exit(0) */
                     "xor %%edi, %%edi\n\t"
                     "syscall\n"
                     "1:"
                     : "+a"(r)
                     : "D"((long)(CLONE_VM | CLONE_FS | CLONE_FILES | CLONE_SIGHAND | CLONE_THREAD | CLONE_CHILD_SETTID)),
                       "S"(st_stack + sizeof st_stack), "d"(0L), "r"(r10), "r"(r8), "r"(r12)
                     : "rcx", "r11", "memory");
    return r;
}

/* Clones with the id going to `word`. The new id if the child ran to its end, -1 if the call
   failed (the thread form, if the word cannot be written), 0 if the child did not run. */
static long st_run(int form, void *word) {
    int status = 0;
    if (form == ST_THREAD) {
        static volatile int done;
        done = 0;
        long tid = st_thread(word, &done);
        if (tid <= 0) return -1;
        for (int i = 0; i < 100000 && !done; i++) sched_yield();
        return done ? tid : 0;
    }
    pid_t pid = form == ST_FORK ? st_fork(word)
                                : clone(st_child, st_stack + sizeof st_stack,
                                        CLONE_VM | CLONE_VFORK | CLONE_CHILD_SETTID | SIGCHLD, NULL, NULL, NULL, word);
    if (pid == 0) _exit(7);
    if (pid < 0) return -1;
    return waitpid(pid, &status, 0) == pid && exited_with(status, 7) ? pid : 0;
}

/* every byte of the page is c */
static int st_all(const volatile char *page, char c) {
    for (int i = 0; i < ST_PAGE; i++)
        if (page[i] != c) return 0;
    return 1;
}

/* A fork with the id going into `page`, which must not change: the child makes the page readable
   and looks at it. 1: the child ran and every byte is still c. */
static int st_untouched(char *page, char c) {
    int status = 0;
    pid_t pid = st_fork(page + ST_AT);
    if (pid == 0) _exit(mprotect(page, ST_PAGE, PROT_READ) ? 2 : st_all(page, c) ? 7 : 1);
    return pid > 0 && waitpid(pid, &status, 0) == pid && exited_with(status, 7);
}

static void test_child_settid(void) {
    static const char path[] = "/tmp/settid.bin";
    const long page = ST_PAGE;
    char text[ST_PAGE], back[ST_PAGE];
    int status = 0;
    puts("CLONE_CHILD_SETTID and page protection:");

    remove_tree(path);
    int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
    memset(text, 'r', sizeof text);
    int made = fd >= 0 && write(fd, text, sizeof text) == (ssize_t)sizeof text && close(fd) == 0;
    fd = open(path, O_RDONLY);
    char *other = made ? mmap(NULL, page, PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;   /* somebody else's mapping */
    CHECK(other != MAP_FAILED && st_all(other, 'r'), "a file of root, mapped by root");
    if (other == MAP_FAILED) return;

    /* an ordinary user, the file open read-only, a shared mapping it can only read */
    pid_t pid = fork();
    if (pid == 0) {
        if (setgid(1000) || setuid(1000)) _exit(200);
        if (open(path, O_RDWR) >= 0) _exit(201);
        int ufd = open(path, O_RDONLY);
        char *m = mmap(NULL, page, PROT_READ, MAP_SHARED, ufd, 0);
        if (ufd < 0 || m == MAP_FAILED || !st_all(m, 'r')) _exit(202);
        int r = 0;
        for (int form = 0; form < ST_FORMS; form++) {
            long id = st_run(form, m + ST_AT + form * 64);
            if (form != ST_THREAD && id <= 0) r |= 8;   /* fork and vfork go ahead without the id */
            for (int i = 0; i < 4; i++)
                if (m[ST_AT + form * 64 + i] != 'r') r |= 1 << form;
        }
        _exit(r);
    }
    waitpid(pid, &status, 0);
    int bits = WIFEXITED(status) ? WEXITSTATUS(status) : 255;
    if (bits) printf("  user: status %#x\n", status);
    CHECK(!(bits & 1), "fork: the id is not written to a read-only shared mapping of a file");
    CHECK(!(bits & 2), "vfork: nor there");
    CHECK(!(bits & 4), "a thread: nor there");
    CHECK(!(bits & 8) && bits < 200, "fork and vfork work although the id cannot be written");
    CHECK(st_all(other, 'r'), "another process's mapping of the file is unchanged");

    /* a writable mapping syncs every cached page: what was written there would reach the disk */
    int wfd = open(path, O_RDWR);
    char *w = mmap(NULL, page, PROT_READ | PROT_WRITE, MAP_SHARED, wfd, 0);
    int synced = w != MAP_FAILED && msync(w, page, MS_SYNC) == 0 && munmap(w, page) == 0;
    munmap(other, page);
    close(wfd);
    close(fd);
    fd = open(path, O_RDONLY);
    CHECK(synced && pread(fd, back, sizeof back, 0) == (ssize_t)sizeof back && !memcmp(back, text, sizeof back),
          "after a writable sync the file itself is unchanged");

    /* other areas the program cannot write; the file is rewritten first, so each check stands alone */
    wfd = open(path, O_RDWR);
    pwrite(wfd, text, sizeof text, 0);
    char *m = mmap(NULL, page, PROT_READ, MAP_SHARED, wfd, 0);
    CHECK(m != MAP_FAILED && st_run(ST_FORK, m + ST_AT) > 0 && st_all(m, 'r'),
          "a read-only shared mapping of a file open for writing is unchanged");
    munmap(m, page);
    pwrite(wfd, text, sizeof text, 0);
    m = mmap(NULL, page, PROT_NONE, MAP_SHARED, wfd, 0);
    CHECK(m != MAP_FAILED && st_untouched(m, 'r'), "so is a PROT_NONE shared mapping of it");
    munmap(m, page);
    pwrite(wfd, text, sizeof text, 0);
    m = mmap(NULL, page, PROT_READ, MAP_PRIVATE, fd, 0);
    CHECK(m != MAP_FAILED && st_untouched(m, 'r'), "so is the child's read-only private mapping of a file");
    munmap(m, page);
    m = mmap(NULL, page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    memset(m, 'p', page);
    mprotect(m, page, PROT_READ);
    CHECK(st_untouched(m, 'p') && st_all(m, 'p'), "so is its memory made read-only by mprotect");
    mprotect(m, page, PROT_NONE);
    CHECK(st_untouched(m, 'p'), "so is its PROT_NONE memory");
    munmap(m, page);
    CHECK(st_run(ST_FORK, m + ST_AT) > 0, "fork works with an unmapped address");
    CHECK(st_run(ST_FORK, (void *)0xFFFFFFFF80000000UL) > 0 && st_run(ST_FORK, (void *)-2L) > 0 &&
              st_run(ST_FORK, (void *)0x00007FFFFFFFFFFEUL) > 0,
          "fork works with addresses outside user space");

    /* a word half in a writable page and half in one that is not: nothing of it is written */
    m = mmap(NULL, 2 * page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    memset(m, 'h', 2 * page);
    mprotect(m + page, page, PROT_READ);
    pid = st_fork(m + page - 2);
    if (pid == 0) _exit(st_all(m, 'h') && st_all(m + page, 'h') ? 7 : 1);
    CHECK(pid > 0 && waitpid(pid, &status, 0) == pid && exited_with(status, 7),
          "a word that ends in a read-only page is not written at all");

    /* where the program may write, the id arrives */
    mprotect(m + page, page, PROT_READ | PROT_WRITE);
    pid = st_fork(m + page - 2);
    if (pid == 0) {
        int id;
        memcpy(&id, m + page - 2, sizeof id);
        _exit(id == syscall(SYS_gettid) ? 7 : 1);
    }
    CHECK(pid > 0 && waitpid(pid, &status, 0) == pid && exited_with(status, 7) && st_all(m, 'h') && st_all(m + page, 'h'),
          "fork: the id is in the child's private memory (even across two pages), not in the parent's");
    long id = st_run(ST_VFORK, m);
    CHECK(id > 0 && *(volatile int *)m == id, "vfork: the id is in the memory both share");
    id = st_run(ST_THREAD, m + 8);
    CHECK(id > 0 && *(volatile int *)(m + 8) == id, "a thread: the id is in the memory both share");
    munmap(m, 2 * page);
    m = mmap(NULL, page, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    id = st_run(ST_FORK, m + ST_AT);
    CHECK(id > 0 && *(volatile int *)(m + ST_AT) == id, "fork: the id is in writable shared memory");
    munmap(m, page);
    m = mmap(NULL, page, PROT_READ | PROT_WRITE, MAP_SHARED, wfd, 0);
    id = m != MAP_FAILED ? st_run(ST_FORK, m + ST_AT) : 0;
    munmap(m, page);
    close(wfd);
    int got = 0;
    CHECK(id > 0 && pread(fd, &got, sizeof got, ST_AT) == (ssize_t)sizeof got && got == id,
          "fork: through a writable shared mapping the id reaches the file");
    close(fd);
    unlink(path);
}

/* ---- references to kernel objects (stage E7.8) ------------------------------------------ */

/* A call that blocks in another thread while this one closes what it uses. As on Linux the call keeps
   its file: the close neither ends it nor closes the file until it returns. */
struct rf_call {
    int kind, fd, timeout;
    volatile int started, done;
    long r;
    int err;
    char buf[8];
    short revents;
    pthread_t t;
};

enum { RF_READ, RF_READV, RF_WRITE, RF_RECV, RF_RECVMSG, RF_ACCEPT, RF_POLL, RF_POLL_MANY, RF_SELECT };

static long rf_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void rf_sleep(long ms) {
    struct timespec ts = {ms / 1000, ms % 1000 * 1000000};
    nanosleep(&ts, NULL);
}

static void *rf_thread(void *arg) {
    struct rf_call *c = arg;
    struct iovec iov[2] = {{c->buf, 1}, {c->buf + 1, 1}};
    struct msghdr mh = {.msg_iov = iov, .msg_iovlen = 1};
    struct pollfd p[40];
    for (int i = 0; i < 40; i++) p[i] = (struct pollfd){i ? -1 : c->fd, POLLIN, 0};
    struct timeval tv = {c->timeout / 1000, c->timeout % 1000 * 1000};
    fd_set set;
    c->started = 1;
    switch (c->kind) {
    case RF_READ: c->r = read(c->fd, c->buf, 8); break;
    case RF_READV: c->r = readv(c->fd, iov, 2); break;
    case RF_WRITE: c->r = write(c->fd, "wxyz", 4); break;
    case RF_RECV: c->r = recv(c->fd, c->buf, 8, 0); break;
    case RF_RECVMSG: c->r = recvmsg(c->fd, &mh, 0); break;
    case RF_ACCEPT: c->r = accept(c->fd, NULL, NULL); break;
    case RF_POLL: c->r = poll(p, 1, c->timeout); break;
    case RF_POLL_MANY: c->r = poll(p, 40, c->timeout); break;   /* more than fit on the kernel's stack */
    default:
        FD_ZERO(&set);
        FD_SET(c->fd, &set);
        c->r = select(c->fd + 1, &set, NULL, NULL, &tv);
    }
    c->err = errno;
    c->revents = p[0].revents;
    c->done = 1;
    return NULL;
}

/* Starts the call and gives it time to block; false if it did not. */
static int rf_start(struct rf_call *c, int kind, int fd, int timeout) {
    memset(c, 0, sizeof *c);
    c->kind = kind, c->fd = fd, c->timeout = timeout;
    if (pthread_create(&c->t, NULL, rf_thread, c) != 0) return 0;
    while (!c->started) rf_sleep(1);
    rf_sleep(10);
    return !c->done;
}

/* Closes the descriptor the call uses, then makes new objects of the same sizes, so that memory freed
   too early does not keep its contents. True if the call goes on. */
static int rf_close(struct rf_call *c) {
    int p[8][2], ok = close(c->fd) == 0;
    for (int i = 0; i < 8; i++) pipe(p[i]);
    rf_sleep(10);
    for (int i = 0; i < 8; i++) close(p[i][0]), close(p[i][1]);
    return ok && !c->done;
}

static int rf_addr(struct sockaddr_un *a, const char *name) {   /* an abstract name; its length */
    memset(a, 0, sizeof *a);
    a->sun_family = AF_UNIX;
    strcpy(a->sun_path + 1, name);
    return (int)(offsetof(struct sockaddr_un, sun_path) + 1 + strlen(name));
}

static void rf_blocked_calls(void) {
    struct rf_call c;
    int p[2], q[2], s[2];
    char b[8];
    struct sockaddr_un a;

    pipe(p);
    int ok = rf_start(&c, RF_READ, p[0], 0);
    CHECK(ok && rf_close(&c), "read: closing the pipe's descriptor in another thread does not end it");
    CHECK(write(p[1], "x", 1) == 1, "read: its pipe still has a reader");
    close(p[1]);
    pthread_join(c.t, NULL);
    CHECK(c.r == 1 && c.buf[0] == 'x', "read: it gets what is written");

    pipe(p);
    ok = rf_start(&c, RF_READ, p[0], 0);
    ok = ok && rf_close(&c);
    close(p[1]);   /* the last writer */
    pthread_join(c.t, NULL);
    CHECK(ok && c.r == 0, "read: end of file once the last writer closes too");

    pipe(p);
    pipe(q);
    write(q[1], "ZZ", 2);
    ok = rf_start(&c, RF_READV, p[0], 0);
    dup2(q[0], p[0]);   /* the descriptor names another pipe now */
    rf_sleep(5);
    long w = write(p[1], "ab", 2);
    if (w != 2) close(p[1]);   /* no reader: the call would wait for ever */
    pthread_join(c.t, NULL);
    CHECK(ok && w == 2 && c.r == 2 && c.buf[0] == 'a' && c.buf[1] == 'b', "readv: the whole vector comes from one file");
    close(p[0]), close(p[1]), close(q[0]), close(q[1]);

    pipe(p);
    static char full[65536];
    fcntl(p[1], F_SETFL, O_NONBLOCK);
    while (write(p[1], full, 4096) > 0) {}
    fcntl(p[1], F_SETFL, 0);
    ok = rf_start(&c, RF_WRITE, p[1], 0);
    ok = ok && rf_close(&c);
    while (read(p[0], full, sizeof full) > 0 && full[0] != 'w') {}
    pthread_join(c.t, NULL);
    CHECK(ok && c.r == 4 && !memcmp(full, "wxyz", 4), "write: it ends after its descriptor was closed");
    CHECK(read(p[0], b, 1) == 0, "write: and only then is there no writer");
    close(p[0]);

    for (int kind = RF_RECV; kind <= RF_RECVMSG; kind++) {
        socketpair(AF_UNIX, kind == RF_RECV ? SOCK_STREAM : SOCK_DGRAM, 0, s);
        ok = rf_start(&c, kind, s[0], 0);
        ok = ok && rf_close(&c);
        long sent = send(s[1], "m", 1, MSG_NOSIGNAL);
        if (sent != 1) shutdown(s[1], SHUT_RDWR);
        close(s[1]);
        pthread_join(c.t, NULL);
        CHECK(ok && sent == 1 && c.r == 1 && c.buf[0] == 'm',
              kind == RF_RECV ? "recv: closing its socket in another thread does not end it"
                              : "recvmsg: nor this, on a datagram socket");
    }

    int len = rf_addr(&a, "rf-listener");
    int l = socket(AF_UNIX, SOCK_STREAM, 0), k = socket(AF_UNIX, SOCK_STREAM, 0);
    bind(l, (void *)&a, (socklen_t)len);
    listen(l, 4);
    ok = rf_start(&c, RF_ACCEPT, l, 0);
    ok = ok && rf_close(&c);
    int conn = connect(k, (void *)&a, (socklen_t)len);
    pthread_join(c.t, NULL);
    CHECK(ok && conn == 0 && c.r >= 0 && write(k, "c", 1) == 1 && read((int)c.r, b, 1) == 1,
          "accept: closing the listener in another thread does not end it, and a client still connects");
    if (c.r >= 0) close((int)c.r);
    close(k);
    k = socket(AF_UNIX, SOCK_STREAM, 0);
    CHECK(connect(k, (void *)&a, (socklen_t)len) == -1 && errno == ECONNREFUSED,
          "accept: the listener goes once it returned");
    close(k);

    for (int kind = RF_POLL; kind <= RF_POLL_MANY; kind++) {
        pipe(p);
        ok = rf_start(&c, kind, p[0], 2000);
        ok = ok && rf_close(&c);
        long w = write(p[1], "x", 1);
        pthread_join(c.t, NULL);
        CHECK(ok && w == 1 && c.r == 1 && c.revents == POLLNVAL,
              kind == RF_POLL ? "poll: a close in another thread is seen (POLLNVAL) only when the file is ready"
                              : "poll of 40 entries: the same");
        close(p[1]);
    }
    for (int kind = RF_POLL; kind <= RF_SELECT; kind += RF_SELECT - RF_POLL) {
        pipe(p);
        long t = rf_now_ms();
        ok = rf_start(&c, kind, p[0], 60);
        close(p[0]);
        pthread_join(c.t, NULL);
        t = rf_now_ms() - t;
        if (kind == RF_POLL) CHECK(ok && t >= 55 && c.r == 1 && c.revents == POLLNVAL, "poll: or when the time passes");
        else CHECK(ok && t >= 55 && c.r == 0, "select: a descriptor closed meanwhile is never ready");
        close(p[1]);
    }
}

/* Every call that takes a descriptor drops its reference on every way out. Each one runs on a fresh
   object, then the object's only descriptor is closed and something that happens only when the last
   reference goes must have happened: a pipe or socket reads end of file, a listener refuses, an
   unlinked file or directory gives its inode back. */
static struct iovec rf_iov[2];
static char rf_buf[512];
static void *const rf_bad = (void *)0x10;   /* not mapped */

static void rf_op_io(int fd, int n) {
    struct stat st;
    struct statfs fs;
    struct pollfd many[20];
    struct timeval tv = {0, 0};
    fd_set set;
    off_t off = 0;
    long r = 0;
    int v = 0;
    switch (n) {
    case 0: r = write(fd, "", 0); break;
    case 1: r = write(fd, rf_bad, 4); break;
    case 2: r = read(fd, rf_buf, 0); break;
    case 3: r = read(fd, rf_bad, 4); break;
    case 4: r = pread(fd, rf_buf, 1, 0); break;
    case 5: r = pwrite(fd, "", 0, -1); break;
    case 6: r = readv(fd, rf_bad, 1); break;
    case 7: r = writev(fd, rf_iov, 2000); break;
    case 8: r = preadv(fd, rf_iov, 1, 0); break;
    case 9: r = pwritev(fd, rf_iov, 1, -5); break;
    case 10: r = syscall(SYS_preadv2, fd, rf_iov, 1, -1L, -1L, 0x4000); break;
    case 11: r = syscall(SYS_pwritev2, fd, rf_iov, 0, -1L, -1L, 0x2); break;
    case 12: r = sendfile(fd, fd, NULL, 4); break;
    case 13: r = sendfile(fd, 999, NULL, 4); break;
    case 14: r = sendfile(999, fd, NULL, 4); break;
    case 15: r = copy_file_range(fd, &off, fd, NULL, 4, 0); break;
    case 16: r = copy_file_range(fd, NULL, 999, NULL, 4, 0); break;
    case 17: r = fstat(fd, &st); break;
    case 18: r = syscall(SYS_fstat, fd, rf_bad); break;
    case 19: r = fstatat(fd, "x", &st, 0); break;
    case 20: r = fstatat(fd, "", &st, AT_EMPTY_PATH); break;
    case 21: r = lseek(fd, 0, SEEK_CUR); break;
    case 22: r = lseek(fd, 0, 77); break;
    case 23: r = ioctl(fd, FIONBIO, &v); break;
    case 24: r = ioctl(fd, FIONBIO, rf_bad); break;
    case 25: r = ioctl(fd, TIOCGWINSZ, rf_buf); break;
    case 26: r = dup(fd); if (r >= 0) close((int)r); break;
    case 27: r = fcntl(fd, F_DUPFD, 100000); break;
    case 28: r = fcntl(fd, F_DUPFD_CLOEXEC, 3); if (r >= 0) close((int)r); break;
    case 29: r = fcntl(fd, F_GETFL); break;
    case 30: r = fcntl(fd, F_GETPIPE_SZ); break;
    case 31: r = fcntl(fd, 12345); break;
    case 32: r = dup2(fd, fd); break;
    case 33: r = dup2(fd, 100000); break;
    case 34: r = dup2(fd, 200); if (r >= 0) close(200); break;
    case 35: r = dup3(fd, fd, 0); break;
    case 36: r = dup3(fd, 200, 0x4000); break;
    case 37: r = ftruncate(fd, 10); break;
    case 38: r = ftruncate(fd, -1); break;
    case 39: r = fsync(fd); break;
    case 40: r = syscall(SYS_flock, fd, 1); break;
    case 41: r = syscall(SYS_getdents64, fd, rf_buf, sizeof rf_buf); break;
    case 42: r = syscall(SYS_getdents64, fd, rf_buf, 1); break;
    case 43: r = fstatfs(fd, &fs); break;
    case 44: r = syscall(SYS_fstatfs, fd, rf_bad); break;
    case 45: r = syscall(SYS_fallocate, fd, 0, 0L, 4096L); break;
    case 46: r = syscall(SYS_fallocate, fd, 77, 0L, 4096L); break;
    case 47: r = syscall(SYS_fadvise64, fd, 0L, 0L, 0); break;
    case 48: r = fchmod(fd, 0600); break;
    case 49: r = fchown(fd, -1, -1); break;
    case 50: r = futimens(fd, NULL); break;
    case 51: r = fchdir(fd); if (r == 0) chdir("/"); break;
    case 52: {
        void *m = mmap(NULL, 4096, PROT_READ, MAP_PRIVATE, fd, 0);
        if (m != MAP_FAILED) munmap(m, 4096);
        break;
    }
    case 53: {
        void *m = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (m != MAP_FAILED) munmap(m, 4096);
        break;
    }
    case 54: mmap(NULL, 4096, PROT_READ, MAP_PRIVATE, fd, 1); break;
    case 55: for (int i = 0; i < 20; i++) many[i] = (struct pollfd){fd, POLLIN | POLLOUT, 0};
             r = poll(many, 20, 1); break;
    case 56: many[0] = (struct pollfd){fd, 0, 0}; r = poll(many, 1, 2); break;
    case 57: FD_ZERO(&set); FD_SET(fd, &set); r = select(fd + 1, NULL, NULL, &set, &tv); break;
    case 58: r = openat(fd, "x", O_RDONLY); if (r >= 0) close((int)r); break;
    case 59: r = openat(fd, "x", O_RDONLY | O_DIRECTORY); if (r >= 0) close((int)r); break;
    case 60: r = mkdirat(fd, "d", 0700); unlinkat(fd, "d", AT_REMOVEDIR); break;
    case 61: r = unlinkat(fd, "nothing", 0); break;
    case 62: r = renameat(fd, "nothing", fd, "y"); break;
    case 63: r = linkat(fd, "nothing", fd, "y", 0); break;
    case 64: r = symlinkat("t", fd, "x/y/z"); break;
    case 65: r = readlinkat(fd, "x", rf_buf, sizeof rf_buf); break;
    case 66: r = faccessat(fd, "x", R_OK, 0); break;
    case 67: r = fchmodat(fd, "nothing", 0600, 0); break;
    case 68: r = mknodat(fd, "nothing/x", S_IFREG | 0600, 0); break;
    case 69: r = syscall(SYS_execveat, fd, "nothing", NULL, NULL, 0); break;
    case 70: r = syscall(SYS_execveat, fd, "", NULL, NULL, AT_EMPTY_PATH); break;   /* not executable */
    case 71: r = syscall(SYS_execveat, fd, "", rf_bad, NULL, AT_EMPTY_PATH); break;
    case 72: r = syscall(SYS_fchmodat2, fd, "", 0600, AT_EMPTY_PATH); break;
    case 73: r = renameat(fd, "nothing", 999, "y"); break;
    case 74: r = listen(fd, 1); break;   /* not a socket */
    case 75: r = send(fd, "", 0, 0); break;
    }
    (void)r;
}
#define RF_IO_OPS 76

static void rf_op_sock(int fd, int n) {
    struct sockaddr_un a = {0};
    socklen_t len = sizeof a, one = 4;
    int v = 0;
    long r = 0;
    char ctl[CMSG_SPACE(2 * sizeof(int))];
    struct iovec iov = {rf_buf, 1};
    struct msghdr mh = {.msg_iov = &iov, .msg_iovlen = 1}, bad = {.msg_iov = rf_bad, .msg_iovlen = 1};
    struct mmsghdr mm[2] = {{.msg_hdr = mh}, {.msg_hdr = mh}};
    switch (n) {
    case 0: r = recv(fd, rf_buf, 4, MSG_DONTWAIT); break;
    case 1: r = recv(fd, rf_bad, 4, MSG_DONTWAIT); break;
    case 2: r = recvfrom(fd, rf_buf, 4, MSG_DONTWAIT, rf_bad, &len); break;
    case 3: r = send(fd, rf_bad, 4, 0); break;
    case 4: r = send(fd, "", 1, MSG_OOB); break;
    case 5: r = sendto(fd, "", 1, 0, (void *)&a, 2); break;
    case 6: r = recvmsg(fd, &mh, MSG_DONTWAIT); break;
    case 7: r = recvmsg(fd, &bad, MSG_DONTWAIT); break;
    case 8: r = sendmsg(fd, &bad, 0); break;
    case 9: r = syscall(SYS_recvmmsg, fd, mm, 2, MSG_DONTWAIT, NULL); break;
    case 10: r = syscall(SYS_recvmmsg, fd, rf_bad, 2, MSG_DONTWAIT, NULL); break;
    case 11: r = syscall(SYS_sendmmsg, fd, rf_bad, 2, 0); break;
    case 12: r = getsockname(fd, (void *)&a, &len); break;
    case 13: r = getpeername(fd, rf_bad, &len); break;
    case 14: r = getsockopt(fd, SOL_SOCKET, SO_TYPE, &v, &one); break;
    case 15: r = getsockopt(fd, SOL_SOCKET, SO_TYPE, &v, rf_bad); break;
    case 16: r = getsockopt(fd, 77, 1, &v, &one); break;
    case 17: r = setsockopt(fd, SOL_SOCKET, SO_PASSCRED, &v, 4); break;
    case 18: r = setsockopt(fd, SOL_SOCKET, SO_PASSCRED, rf_bad, 4); break;
    case 19: r = listen(fd, 1); break;
    case 20: r = accept4(fd, NULL, NULL, 77); break;
    case 21: r = accept(fd, NULL, NULL); break;   /* not listening */
    case 22: r = accept(fd, rf_bad, rf_bad); break;
    case 23: r = bind(fd, rf_bad, 10); break;
    case 24: r = connect(fd, rf_bad, 10); break;
    case 25: a.sun_family = AF_UNIX; strcpy(a.sun_path, "/tmp/nothing"); r = connect(fd, (void *)&a, sizeof a); break;
    case 26: r = shutdown(fd, 77); break;
    case 27: r = getdents(fd, (void *)rf_buf, sizeof rf_buf); break;
    case 28: case 29: {   /* descriptors passed: one good and one bad; a control message cut short */
        memset(ctl, 0, sizeof ctl);
        mh.msg_control = ctl;
        mh.msg_controllen = sizeof ctl;
        struct cmsghdr *h = CMSG_FIRSTHDR(&mh);
        h->cmsg_level = SOL_SOCKET;
        h->cmsg_type = SCM_RIGHTS;
        h->cmsg_len = n == 28 ? CMSG_LEN(2 * sizeof(int)) : 4000;
        int fds[2] = {fd, 999};
        memcpy(CMSG_DATA(h), fds, sizeof fds);
        r = sendmsg(fd, &mh, 0);
        break;
    }
    }
    (void)r;
}
#define RF_SOCK_OPS 30

static long rf_free_inodes(void) {
    struct statfs s;
    return statfs("/tmp", &s) == 0 ? (long)s.f_ffree : -1;
}

static void rf_leaks(void) {
    int p[2], s[2], bad = 0;
    char b, cwd[256];
    getcwd(cwd, sizeof cwd);
    rf_iov[0] = rf_iov[1] = (struct iovec){rf_buf, 0};
    for (int n = 0; n < RF_IO_OPS; n++) {
        pipe(p);
        fcntl(p[0], F_SETFL, O_NONBLOCK);
        rf_op_io(p[1], n);
        close(p[1]);
        while ((errno = 0, read(p[0], &b, 1)) == 1) {}
        if (errno) bad++, printf("  pipe: a reference is left by call %d\n", n);
        close(p[0]);
    }
    CHECK(!bad, "76 calls on a pipe, each then closed: no reference left");

    bad = 0;
    for (int n = 0; n < RF_IO_OPS + RF_SOCK_OPS; n++)
        for (int type = 0; type < 2; type++) {
            socketpair(AF_UNIX, type ? SOCK_SEQPACKET : SOCK_STREAM, 0, s);
            if (n < RF_IO_OPS) {
                fcntl(s[0], F_SETFL, O_NONBLOCK);
                rf_op_io(s[0], n);
            } else {
                rf_op_sock(s[0], n - RF_IO_OPS);
            }
            close(s[0]);
            long r;
            for (int i = 0; i < 8 && (r = recv(s[1], &b, 1, MSG_DONTWAIT)) > 0; i++) {}
            if (r < 0 && errno == ECONNRESET) r = recv(s[1], &b, 1, MSG_DONTWAIT);
            if (r == 0) r = recv(s[1], &b, 1, MSG_DONTWAIT);   /* a message of no bytes is not the end of file */
            if (r != 0) bad++, printf("  socket: a reference is left by call %d (type %d)\n", n, type);
            close(s[1]);
        }
    CHECK(!bad, "106 calls on a stream and on a seqpacket socket: no reference left");

    struct sockaddr_un a;
    int len = rf_addr(&a, "rf-leak"), k = socket(AF_UNIX, SOCK_STREAM, 0);
    int l = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0);
    bind(l, (void *)&a, (socklen_t)len);
    listen(l, 4);
    accept(l, NULL, NULL);
    connect(k, (void *)&a, (socklen_t)len);
    int taken[256], nt = 0, t;
    while (nt < 256 && (t = dup(l)) >= 0) taken[nt++] = t;
    int full = accept(l, NULL, NULL) == -1 && errno == EMFILE && pipe(p) == -1 && errno == EMFILE &&
               socketpair(AF_UNIX, SOCK_STREAM, 0, s) == -1 && errno == EMFILE && dup(l) == -1 && errno == EMFILE &&
               open("/dev/null", O_RDONLY) == -1 && errno == EMFILE;
    /* one free descriptor is not enough for a pair, which must then leave it free */
    close(taken[--nt]);
    full = full && pipe(p) == -1 && errno == EMFILE && socketpair(AF_UNIX, SOCK_STREAM, 0, s) == -1 &&
           errno == EMFILE && (t = dup(l)) == taken[nt];
    taken[nt++] = t;
    while (nt) close(taken[--nt]);
    CHECK(full, "with no descriptor free, accept, pipe, socketpair, dup and open fail with EMFILE");
    int acc = accept(l, NULL, NULL);
    CHECK(acc >= 0, "accept failed without taking the connection");
    close(acc);
    close(l);
    close(k);
    k = socket(AF_UNIX, SOCK_STREAM, 0);
    CHECK(connect(k, (void *)&a, (socklen_t)len) == -1 && errno == ECONNREFUSED, "and no reference to the listener is left");
    close(k);

    long before = rf_free_inodes();
    bad = 0;
    for (int n = 0; n < RF_IO_OPS; n++) {
        int fd = open("/tmp/rf.bin", O_RDWR | O_CREAT | O_TRUNC, 0600);
        rf_op_io(fd, n);
        unlink("/tmp/rf.bin");
        close(fd);
        if (rf_free_inodes() != before) {
            bad++, printf("  file: a reference is left by call %d\n", n);
            before = rf_free_inodes();
        }
    }
    CHECK(!bad, "the same calls on a file: its inode is free again");
    bad = 0;
    for (int n = 0; n < RF_IO_OPS; n++) {
        mkdir("/tmp/rf.dir", 0700);
        int fd = open("/tmp/rf.dir", O_RDONLY | O_DIRECTORY);
        rf_op_io(fd, n);
        unlinkat(fd, "x", 0);
        rmdir("/tmp/rf.dir");
        close(fd);
        if (rf_free_inodes() != before) {
            bad++, printf("  directory: a reference is left by call %d\n", n);
            before = rf_free_inodes();
        }
    }
    CHECK(!bad, "and on a directory");

    /* the current directory */
    struct stat st;
    struct statfs fs;
    char *none[] = {"none", NULL};
    mkdir("/tmp/rf.dir", 0700);
    chdir("/tmp/rf.dir");
    int fd = open("f", O_RDWR | O_CREAT, 0600);
    close(fd);
    open("nothing", O_RDONLY);
    stat("f", &st);
    stat("nothing", &st);
    statfs("f", &fs);
    statfs("nothing", &fs);
    truncate("f", 3);
    truncate("nothing", 3);
    chdir("nothing");
    chdir("f");
    access("f", R_OK);
    mkdir("d", 0700);
    rmdir("d");
    link("f", "g");
    rename("g", "h");
    symlink("f", "s");
    readlink("s", rf_buf, sizeof rf_buf);
    chmod("f", 0644);
    lchown("s", -1, -1);
    utimensat(AT_FDCWD, "f", NULL, 0);
    syscall(SYS_fchmodat2, AT_FDCWD, "", 0700, AT_EMPTY_PATH);
    mkfifo("p", 0600);
    char got[256];
    getcwd(got, sizeof got);
    int named = !strcmp(got, "/tmp/rf.dir");
    getcwd(got, 2);
    execv("nothing", none);
    execv("f", none);
    struct sockaddr_un la = {.sun_family = AF_UNIX, .sun_path = "sock"};
    l = socket(AF_UNIX, SOCK_STREAM, 0);
    k = socket(AF_UNIX, SOCK_STREAM, 0);
    int dg = socket(AF_UNIX, SOCK_DGRAM, 0);
    int conn = bind(l, (void *)&la, sizeof la) == 0 && listen(l, 1) == 0 && connect(k, (void *)&la, sizeof la) == 0;
    sendto(dg, "x", 1, 0, (void *)&la, sizeof la);   /* EPROTOTYPE */
    bind(dg, (void *)&la, sizeof la);                /* EADDRINUSE */
    close(l), close(k), close(dg);
    int status = 0;
    pid_t c = fork();
    if (c == 0) _exit(chdir("/") == 0 ? 3 : 4);
    waitpid(c, &status, 0);
    chdir(cwd);
    remove_tree("/tmp/rf.dir");
    CHECK(named && conn && exited_with(status, 3) && rf_free_inodes() == before,
          "relative paths, getcwd, exec, sockets and fork: no reference to the current directory left");

    /* programs: execveat of an open file, posix_spawn with a directory; the child takes nothing with it */
    c = fork();
    if (c == 0) {
        char *av[] = {"posixtest", "spawn-child", NULL};
        int self = open(self_path, O_RDONLY);
        syscall(SYS_execveat, self, "", av, environ, AT_EMPTY_PATH);
        _exit(1);
    }
    waitpid(c, &status, 0);
    CHECK(exited_with(status, 9), "execveat of an open file");

    /* processes: the kernel's self-test counts the process structures once this program ended */
    c = fork();
    if (c == 0) {
        pause();
        _exit(0);
    }
    clockid_t ck;
    struct timespec ts;
    int ok = kill(c, 0) == 0 && getpgid(c) == getpgrp() && getsid(c) == getsid(0) && setpgid(c, c) == 0 &&
             getpgid(c) == c && setpgid(c, -1) == -1 && errno == EINVAL && setpgid(1, 1) == -1 && errno == ESRCH &&
             clock_getcpuclockid(c, &ck) == 0 && clock_gettime(ck, &ts) == 0 && clock_getres(ck, &ts) == 0 &&
             syscall(SYS_tgkill, c, c, 0) == 0 && syscall(SYS_tkill, c, SIGKILL) == 0 && waitpid(c, &status, 0) == c &&
             WIFSIGNALED(status) && kill(c, 0) == -1 && errno == ESRCH && getpgid(c) == -1 && errno == ESRCH &&
             syscall(SYS_tgkill, c, c, 0) == -1 && errno == ESRCH;
    CHECK(ok, "kill, tkill, getpgid, getsid, setpgid and CPU clocks of a child, before and after it ended");
}

/* Two threads use the same descriptor, current directory and children as fast as they can. Whether a
   switch falls inside a call is chance: without the fix this fails for certain only in a kernel made
   to yield there (reports/e7.8-references.md). */
static volatile int rf_stop, rf_wrong, rf_x;
static volatile pid_t rf_child;
static volatile long rf_turns[2];

static void *rf_use_files(void *arg) {   /* rf_x is rf.x or a pipe, never another file */
    char b, name[64];
    struct stat st;
    (void)arg;
    while (!rf_stop) {
        char *m = mmap(NULL, 4096, PROT_READ, MAP_PRIVATE, rf_x, 0);
        if (m != MAP_FAILED) {
            if (m[0] != 'X') rf_wrong |= 1;
            munmap(m, 4096);
        } else if (errno != ENODEV) rf_wrong |= 2;
        if (pread(rf_x, &b, 1, 0) == 1 ? b != 'X' : errno != ESPIPE) rf_wrong |= 4;
        if (fstat(rf_x, &st) != 0 || !(S_ISFIFO(st.st_mode) || (S_ISREG(st.st_mode) && st.st_size == 1))) rf_wrong |= 8;
        int d = dup(rf_x);
        if (d < 0) rf_wrong |= 16;
        close(d);
        if (fchdir(rf_x) == 0 || errno != ENOTDIR) rf_wrong |= 32;
        if (stat("rf.x", &st) != 0 && errno != ENOENT) rf_wrong |= 64;
        if (!getcwd(name, sizeof name) || (strcmp(name, "/tmp") && strcmp(name, "/tmp/rf.dir"))) rf_wrong |= 128;
        rf_turns[0]++;
    }
    return NULL;
}

static void *rf_use_processes(void *arg) {
    clockid_t ck;
    (void)arg;
    while (!rf_stop) {
        pid_t c = rf_child;
        if (kill(c, 0) != 0 && errno != ESRCH) rf_wrong |= 1;
        if (getpgid(c) != getpgrp() && errno != ESRCH) rf_wrong |= 2;
        if (syscall(SYS_tgkill, c, c, 0) != 0 && errno != ESRCH) rf_wrong |= 4;
        if (kill(-1, 0) != 0 && errno != ESRCH) rf_wrong |= 8;
        if (kill(0, 0) != 0) rf_wrong |= 16;
        clock_getcpuclockid(c, &ck);
        rf_turns[0]++;
    }
    return NULL;
}

static void rf_race(const char *what, void *(*user)(void *), long ms) {
    char cwd[256];
    int pz[2], n = 0;
    pthread_t t;
    getcwd(cwd, sizeof cwd);
    chdir("/tmp");
    mkdir("/tmp/rf.dir", 0700);
    for (const char *f = "x"; f; f = *f == 'x' ? "y" : NULL) {
        char name[16];
        snprintf(name, sizeof name, "/tmp/rf.%s", f);
        int fd = open(name, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        write(fd, *f == 'x' ? "X" : "Y", 1);
        close(fd);
    }
    pipe(pz);
    rf_stop = rf_wrong = 0;
    rf_turns[0] = rf_turns[1] = 0;
    rf_x = open("/tmp/rf.x", O_RDONLY);
    rf_child = getpid();
    struct sigaction ign = {.sa_handler = SIG_IGN}, old;
    if (user == rf_use_processes) sigaction(SIGCHLD, &ign, &old);   /* children are collected as they end */
    pthread_create(&t, NULL, user, NULL);
    /* at most 200 children: the kernel does not reuse the addresses of thread stacks, so each thread
       ever made costs page-table memory, which the kernel's self-test counts */
    for (long end = rf_now_ms() + ms; n < (user == rf_use_processes ? 200 : 100000); n++) {
        if (rf_now_ms() >= end && rf_turns[0] >= 3) break;
        if (n % 16 == 0) sched_yield();   /* all 200 children could fit in one time slice */
        if (user == rf_use_processes) {
            pid_t c = fork();
            if (c == 0) _exit(0);
            if (c < 0) rf_wrong |= 256;
            else rf_child = c;
        } else {
            dup2(pz[0], rf_x);                        /* closes rf.x, unless a call is using it */
            int other = open("/tmp/rf.y", O_RDONLY);  /* may take the memory of what was closed */
            chdir("/tmp/rf.dir");
            chdir("/tmp");
            int again = open("/tmp/rf.x", O_RDONLY);
            dup2(again, rf_x);
            close(again);
            close(other);
        }
        rf_turns[1]++;
    }
    rf_stop = 1;
    pthread_join(t, NULL);
    if (user == rf_use_processes) {
        while (wait(NULL) > 0) {}
        sigaction(SIGCHLD, &old, NULL);
    }
    close(rf_x), close(pz[0]), close(pz[1]);
    chdir(cwd);
    rmdir("/tmp/rf.dir");
    unlink("/tmp/rf.x");
    unlink("/tmp/rf.y");
    if (rf_wrong) printf("  wrong results: %#x\n", rf_wrong);
    CHECK(!rf_wrong && rf_turns[0] > 0 && rf_turns[1] > 0, what);
}

static void test_references(void) {
    puts("references to files, sockets, directories and processes:");
    struct sigaction ign = {.sa_handler = SIG_IGN}, old;
    sigaction(SIGPIPE, &ign, &old);
    rf_blocked_calls();
    rf_leaks();
    sigaction(SIGPIPE, &old, NULL);
    rf_race("files and the current directory used by one thread while another changes them", rf_use_files, 80);
    rf_race("processes signalled by one thread while another makes them and they end", rf_use_processes, 80);
}

/* ---- the biggest file size (stage E7.9) ------------------------------------------------------- */

#define SZ_MAX ((12 + 1024 + 1024 * 1024LL) * 4096)   /* EFS3: 12 direct blocks, one indirect, one double indirect */

/* Every size in `sizes` is refused with EFBIG by ftruncate (and truncate, with a path) and leaves the file as it is. */
static int sz_refused(int fd, const char *path, off_t size) {
    const off_t sizes[] = {SZ_MAX + 1, SZ_MAX + 4096, 1LL << 40, 1LL << 62, 0x7FFFFFFFFFFFFFFF};
    struct stat st;
    int ok = 1;
    for (unsigned i = 0; i < sizeof sizes / sizeof *sizes; i++) {
        errno = 0;
        ok &= ftruncate(fd, sizes[i]) == -1 && errno == EFBIG;
        errno = 0;
        ok &= !path || (truncate(path, sizes[i]) == -1 && errno == EFBIG);
        ok &= fstat(fd, &st) == 0 && st.st_size == size;
    }
    return ok;
}

static int sz_efbig(ssize_t r) {
    int ok = r == -1 && errno == EFBIG;
    errno = 0;
    return ok;
}

static void test_size_limits(void) {
    puts("the biggest file size:");
    const char *path = "/tmp/sz.big";
    unlink(path), unlink("/tmp/sz.in");
    struct statfs before, after;
    struct stat st;
    static char buf[8192];
    statfs("/tmp", &before);

    /* a file with double indirect blocks: no bigger size sticks, and it is cut and deleted as any other */
    int fd = open(path, O_CREAT | O_RDWR | O_TRUNC, 0644);
    int ok = fd >= 0 && write_mib(fd, 5);
    CHECK(ok && sz_refused(fd, path, 5 << 20), "ftruncate and truncate past the biggest size: EFBIG, the size stays");
    char c[2] = {0};
    CHECK(pread(fd, c, 1, (5 << 20) - 1) == 1 && c[0] != 0 && ftruncate(fd, 0) == 0 && fstat(fd, &st) == 0 && st.st_size == 0,
          "the file keeps its data, and is cut to nothing");
    CHECK(ftruncate(fd, SZ_MAX) == 0 && fstat(fd, &st) == 0 && st.st_size == SZ_MAX && sz_refused(fd, path, SZ_MAX),
          "ftruncate to exactly the biggest size works, and one byte more does not");

    /* writes up to it, across it and from it on */
    CHECK(pwrite(fd, "x", 1, SZ_MAX - 1) == 1 && pread(fd, c, 2, SZ_MAX - 1) == 1 && c[0] == 'x', "pwrite of the last byte");
    CHECK(pwrite(fd, "0123456789abcdef", 16, SZ_MAX - 10) == 10 && pread(fd, buf, 16, SZ_MAX - 10) == 10 &&
              !memcmp(buf, "0123456789", 10) && pwrite(fd, buf, 8192, SZ_MAX - 4096) == 4096,
          "a write that crosses the biggest size is cut there");
    const off_t at[] = {SZ_MAX, SZ_MAX + 1, 1LL << 40, 1LL << 62, 0x7FFFFFFFFFFFE000};
    errno = 0;
    ok = 1;
    for (unsigned i = 0; i < sizeof at / sizeof *at; i++) ok &= sz_efbig(pwrite(fd, buf, 4096, at[i])) && sz_efbig(pwrite(fd, "x", 1, at[i]));
    CHECK(ok, "pwrite from the biggest size on: EFBIG");
    CHECK(pwrite(fd, "x", 0, SZ_MAX) == 0, "pwrite of nothing there: 0");
    struct iovec iov[2] = {{"x", 1}, {"y", 1}};
    ok = lseek(fd, SZ_MAX, SEEK_SET) == SZ_MAX && sz_efbig(write(fd, "x", 1)) && sz_efbig(writev(fd, iov, 2)) &&
         lseek(fd, 0, SEEK_CUR) == SZ_MAX && sz_efbig(pwritev(fd, iov, 2, SZ_MAX)) &&
         sz_efbig(pwritev2(fd, iov, 2, SZ_MAX, 0)) && sz_efbig(pwritev2(fd, iov, 2, 0, 0x10 /* RWF_APPEND */));
    CHECK(ok && lseek(fd, SZ_MAX - 1, SEEK_SET) == SZ_MAX - 1 && writev(fd, iov, 2) == 1 && lseek(fd, 0, SEEK_CUR) == SZ_MAX,
          "write, writev, pwritev and pwritev2 too; a vector is cut at the biggest size");
    int app = open(path, O_WRONLY | O_APPEND);
    CHECK(app >= 0 && sz_efbig(write(app, "x", 1)), "a write with O_APPEND to the biggest file: EFBIG");
    close(app);
    int in = fill_file("/tmp/sz.in", 100);
    off_t in_at = 0, out_at = SZ_MAX;
    lseek(fd, SZ_MAX, SEEK_SET);
    ok = sz_efbig(sendfile(fd, in, &in_at, 100)) && sz_efbig(copy_file_range(in, &in_at, fd, &out_at, 100, 0));
    in_at = 0, out_at = SZ_MAX - 7;
    ok = ok && copy_file_range(in, &in_at, fd, &out_at, 100, 0) == 7 && in_at == 7 && out_at == SZ_MAX;
    CHECK(ok, "sendfile and copy_file_range: EFBIG from the biggest size on, cut across it");
    close(in);
    ok = sz_efbig(fallocate(fd, 0, SZ_MAX, 1)) && sz_efbig(fallocate(fd, 0, SZ_MAX - 1, 2)) &&
         sz_efbig(fallocate(fd, 0, 1LL << 40, 1)) && sz_efbig(fallocate(fd, FALLOC_FL_KEEP_SIZE, SZ_MAX, 1));
    CHECK(ok && fallocate(fd, 0, SZ_MAX - 1, 1) == 0 && fstat(fd, &st) == 0 && st.st_size == SZ_MAX,
          "fallocate: EFBIG past the biggest size, and up to it");

    /* the same with the file mapped: the calls go through its page cache */
    char *m = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    ok = m != MAP_FAILED;
    if (ok) strcpy(m, "mapped");
    ok = ok && sz_refused(fd, path, SZ_MAX) && sz_efbig(pwrite(fd, "x", 1, SZ_MAX)) && pwrite(fd, buf, 8192, SZ_MAX - 4096) == 4096;
    CHECK(ok && !strcmp(m, "mapped") && pread(fd, buf, 7, 0) == 7 && !strcmp(buf, "mapped"),
          "with a shared mapping: the same, and the mapping keeps its data");
    if (m != MAP_FAILED) munmap(m, 4096);

    /* the biggest file goes as any other: O_TRUNC, unlink */
    int t = open(path, O_RDWR | O_TRUNC);
    CHECK(t >= 0 && fstat(t, &st) == 0 && st.st_size == 0 && ftruncate(t, SZ_MAX) == 0 && pwrite(t, "x", 1, SZ_MAX - 1) == 1,
          "O_TRUNC cuts the biggest file, which can grow again");
    close(t), close(fd);
    unlink(path), unlink("/tmp/sz.in");
    sync();
    statfs("/tmp", &after);
    CHECK(after.f_bfree == before.f_bfree && after.f_ffree == before.f_ffree, "no block or inode is lost by any of it");

    /* /dev/shm files are ordinary files */
    fd = shm_open("/sz", O_CREAT | O_RDWR, 0600);
    CHECK(fd >= 0 && sz_refused(fd, NULL, 0) && sz_efbig(pwrite(fd, "x", 1, SZ_MAX)), "shared memory files: EFBIG too");
    close(fd);
    shm_unlink("/sz");
}

/* ---- user memory and interrupts (stage E7.10) -------------------------------------------------- */

static volatile int ir_stop;
static volatile long ir_spins;
static char *ir_page;
static int ir_file = -1;

static unsigned ir_next(unsigned *s) { return (*s = *s * 1103515245u + 12345u) >> 16; }

/* Unmaps ir_page and maps it again (ir_file, or zeros), with a varied number of yields in between:
   fixed counts can fall into step with the other thread and never hit the window. */
static void *ir_unmapper(void *arg) {
    unsigned seed = (unsigned)(uintptr_t)arg;
    while (!ir_stop) {
        munmap(ir_page, 4096);
        for (unsigned k = ir_next(&seed) % 4; k; k--) sched_yield();
        if (ir_file >= 0) mmap(ir_page, 4096, PROT_READ, MAP_PRIVATE | MAP_FIXED, ir_file, 0);
        else mmap(ir_page, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
        for (unsigned k = ir_next(&seed) % 3; k; k--) sched_yield();
    }
    return NULL;
}

/* A child calls TCSETS (or getrandom) on ir_page for `ms` while its other thread unmaps the page.
   How it ended: 0 (exit 0), SIGSEGV (a kernel copy found the page gone), or -1 (anything else). */
static int ir_child(int tcsets, long ms, unsigned seed) {
    pid_t c = fork();
    if (c == 0) {
        pthread_t t;
        ir_stop = 0;
        pthread_create(&t, NULL, ir_unmapper, (void *)(uintptr_t)seed);
        for (long end = rf_now_ms() + ms; rf_now_ms() < end;) {
            if (tcsets) ioctl(0, TCSETS, ir_page);
            else syscall(SYS_getrandom, ir_page, 4096, 0);
        }
        ir_stop = 1;
        pthread_join(t, NULL);
        _exit(0);
    }
    int st;
    if (c < 0 || waitpid(c, &st, 0) != c) return -1;
    return WIFEXITED(st) && WEXITSTATUS(st) == 0 ? 0 : WIFSIGNALED(st) && WTERMSIG(st) == SIGSEGV ? SIGSEGV : -1;
}

static void *ir_spinner(void *arg) {
    (void)arg;
    while (!ir_stop) ir_spins++;
    return NULL;
}

static void test_irq_sleep(void) {
    puts("user memory and interrupts:");
    /* The kernel copies the terminal settings and writes random bytes with a lock held (interrupts
       off). User memory is copied outside it: a page another thread unmapped meanwhile can then end
       the process with SIGSEGV, never stop or hang the kernel, and an ending process leaves the
       terminal as it was (the copy it made of an unmapped page is zeros). */
    struct termios orig, now;
    memset(&orig, 0, sizeof orig);
    memset(&now, 0, sizeof now);
    int tty = tcgetattr(0, &orig) == 0;
    ir_page = mmap(NULL, 4096, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    unlink("/tmp/ir.tio");
    ir_file = open("/tmp/ir.tio", O_RDWR | O_CREAT | O_TRUNC, 0600);
    int ready = ir_page != MAP_FAILED && ir_file >= 0 && write(ir_file, &orig, sizeof orig) == (ssize_t)sizeof orig &&
                mmap(ir_page, 4096, PROT_READ, MAP_PRIVATE | MAP_FIXED, ir_file, 0) == ir_page;
    int segv = 0, bad = 0;
    for (int i = 0; ready && i < 4; i++) {
        int r = ir_child(1, 60, 7 + i * 13);
        segv += r == SIGSEGV;
        bad += r < 0;
    }
    int same = tty && tcgetattr(0, &now) == 0 && !memcmp(&now, &orig, sizeof now);
    if (tty) tcsetattr(0, TCSANOW, &orig);
    printf("  (TCSETS: %d of 4 children ended by SIGSEGV)\n", segv);
    CHECK(tty && ready && !bad && same,
          "TCSETS while another thread unmaps the settings: SIGSEGV at most, the terminal keeps its settings");
    close(ir_file);
    ir_file = -1;
    unlink("/tmp/ir.tio");

    ready = mmap(ir_page, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == ir_page;
    segv = bad = 0;
    for (int i = 0; ready && i < 4; i++) {
        int r = ir_child(0, 60, 11 + i * 17);
        segv += r == SIGSEGV;
        bad += r < 0;
    }
    printf("  (getrandom: %d of 4 children ended by SIGSEGV)\n", segv);
    CHECK(ready && !bad, "getrandom while another thread unmaps the buffer: SIGSEGV at most");
    munmap(ir_page, 4096);

    /* A big getrandom keeps interrupts on: this thread is preempted during the call, so the other
       one runs. The call must last several time slices (10 ms) of this thread's CPU time: the size grows
       until it does (RDRAND makes it about 2 s per MiB in VirtualBox; QEMU has none, 6 ms per MiB). */
    size_t sizes[] = {64 << 10, 256 << 10, 1 << 20, 4 << 20, 16 << 20, (32 << 20) - 1};
    size_t size = 0;
    char *buf = mmap(NULL, 32 << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    pthread_t sp;
    ir_stop = 0;
    ir_spins = 0;
    int decided = 0, ran = 0;
    long cpu_ms = 0;
    /* the pages are made first: bringing them in (in the call's check of the buffer, with interrupts
       on) takes long enough for the other thread to run, whatever the copy does */
    if (buf != MAP_FAILED) memset(buf, 1, 32 << 20);
    if (buf != MAP_FAILED && pthread_create(&sp, NULL, ir_spinner, NULL) == 0) {
        for (unsigned i = 0; i < sizeof sizes / sizeof *sizes && !decided; i++) {
            struct timespec c0, c1;
            sched_yield();   /* the call starts with a fresh time slice */
            clock_gettime(CLOCK_THREAD_CPUTIME_ID, &c0);
            long before = ir_spins;
            long r = syscall(SYS_getrandom, buf, sizes[i], 0);
            long after = ir_spins;
            clock_gettime(CLOCK_THREAD_CPUTIME_ID, &c1);
            cpu_ms = (c1.tv_sec - c0.tv_sec) * 1000 + (c1.tv_nsec - c0.tv_nsec) / 1000000;
            size = sizes[i];
            if (r != (long)sizes[i]) break;
            if (cpu_ms >= 40) {
                decided = 1;
                ran = after != before;
            }
        }
        ir_stop = 1;
        pthread_join(sp, NULL);
    }
    if (buf != MAP_FAILED) munmap(buf, 32 << 20);
    printf("  (the last getrandom, of %zu KiB, took %ld ms of CPU time)\n", size >> 10, cpu_ms);
    CHECK(decided && ran, "another thread runs during a long getrandom: interrupts stay on");
}

/* ---- E7.12: socket address lengths, descriptors in flight ---- */

/* An abstract AF_UNIX name ("\0" + name); its length */
static socklen_t abstract_name(struct sockaddr_un *a, const char *name) {
    memset(a, 0, sizeof *a);
    a->sun_family = AF_UNIX;
    size_t n = strlen(name);
    memcpy(a->sun_path + 1, name, n);
    return (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + n);
}

/* Closes a new socket: the release of a socket starts the kernel's collection of sockets in flight */
static void release_a_socket(void) {
    int t = socket(AF_UNIX, SOCK_DGRAM, 0);
    if (t >= 0) close(t);
}

/* Sends four descriptors per message on a non-blocking socket until a send fails: the messages sent */
static int send_until_refused(int s, const int *four, int *err) {
    int n = 0;
    while (n < 100 && send_fds(s, four, 4, "x") == 1) n++;
    *err = errno;
    return n;
}

/* As uid 1000: 65 messages of four descriptors are sent (the 65th makes 260 in flight, more than
   RLIMIT_NOFILE's 256), the 66th is ETOOMANYREFS; receiving one message lets one more go; closing the
   sockets frees the count. 0 if all of it held. */
static int inflight_limit_child(void) {
    if (setgid(1000) || setuid(1000)) return 1;
    int pp[2], sv[2], err = 0, got[4], fl = 0;
    if (pipe(pp) || socketpair(AF_UNIX, SOCK_DGRAM, 0, sv) || fcntl(sv[0], F_SETFL, O_NONBLOCK)) return 2;
    int four[4] = {pp[0], pp[0], pp[0], pp[0]};
    int n = send_until_refused(sv[0], four, &err);
    if (n != 65 || err != ETOOMANYREFS) {
        printf("  (uid 1000: %d messages sent, then errno %d)\n", n, err);
        return 3;
    }
    if (recv_fds(sv[1], got, 4, 0, &fl) != 4) return 4;
    for (int i = 0; i < 4; i++) close(got[i]);
    if (send_fds(sv[0], four, 4, "x") != 1) return 5;
    if (send_fds(sv[0], four, 4, "x") != -1 || errno != ETOOMANYREFS) return 6;
    close(sv[0]);
    close(sv[1]);
    if (socketpair(AF_UNIX, SOCK_DGRAM, 0, sv) || fcntl(sv[0], F_SETFL, O_NONBLOCK)) return 7;
    n = send_until_refused(sv[0], four, &err);
    if (n != 65 || err != ETOOMANYREFS) {
        printf("  (uid 1000, after closing the first pair: %d messages sent, then errno %d)\n", n, err);
        return 8;
    }
    return 0;
}

static void test_socket_refs(void) {
    puts("sockets: address lengths and descriptors in flight:");
    /* An address length is an int (Linux's move_addr_to_kernel): the upper half of the 64-bit register
       is not looked at, for the check nor for the copy. */
    struct sockaddr_un a;
    socklen_t alen = abstract_name(&a, "e712-len");
    int s = socket(AF_UNIX, SOCK_DGRAM, 0), c = socket(AF_UNIX, SOCK_DGRAM, 0);
    long r1 = syscall(SYS_bind, s, &a, (1UL << 32) + alen);
    CHECK(s >= 0 && r1 == 0, "bind with an addrlen of 2^32 + n: n counts (the length is an int)");
    long r2 = syscall(SYS_connect, c, &a, (1UL << 32) + alen);
    long r3 = syscall(SYS_sendto, c, "p", 1, 0, &a, (1UL << 32) + alen);
    long r4 = syscall(SYS_sendto, c, "q", 1, 0, &a, 1UL << 32);   /* an int 0: no address, the peer */
    char buf[2] = {0, 0};
    long r5 = recv(s, buf, 1, MSG_DONTWAIT), r6 = recv(s, buf + 1, 1, MSG_DONTWAIT);
    CHECK(r2 == 0 && r3 == 1 && r4 == 1 && r5 == 1 && r6 == 1 && !memcmp(buf, "pq", 2),
          "connect and sendto with an address length of 2^32 + n, and of 2^32 (no address)");
    long r7 = syscall(SYS_bind, c, &a, (1UL << 32) + sizeof(struct sockaddr_storage) + 1);
    CHECK(r7 == -1 && errno == EINVAL, "bind with an addrlen of 2^32 + 129: EINVAL");
    close(s);
    close(c);

    /* Two sockets passed over themselves (each one's file is queued on the other): nothing can receive
       them, so the collector frees them at the next release of a socket, with their name. */
    int p[2], fl = 0, got[4];
    struct sockaddr_un n;
    socklen_t nlen = abstract_name(&n, "e712-cycle");
    int ok = socketpair(AF_UNIX, SOCK_DGRAM, 0, p) == 0 && bind(p[0], (struct sockaddr *)&n, nlen) == 0 &&
             send_fds(p[0], &p[0], 1, "a") == 1 && send_fds(p[1], &p[1], 1, "b") == 1;
    close(p[0]);
    close(p[1]);
    release_a_socket();
    int nb = socket(AF_UNIX, SOCK_DGRAM, 0);
    int rebound = bind(nb, (struct sockaddr *)&n, nlen) == 0;
    CHECK(ok && rebound, "a cycle of sockets passed over themselves (SCM_RIGHTS) is freed: its name binds again");
    close(nb);

    /* Reachable ones are kept: d is queued on c, c on b, and b has a descriptor; d's queue holds a byte.
       After a collection, b gives c, c gives d, d still has its byte, and d still sends to c. */
    int ab[2], cd[2], c2 = -1, d2 = -1;
    ok = socketpair(AF_UNIX, SOCK_DGRAM, 0, ab) == 0 && socketpair(AF_UNIX, SOCK_DGRAM, 0, cd) == 0 &&
         send(cd[0], "w", 1, 0) == 1 && send_fds(cd[1], &cd[1], 1, "d") == 1 && send_fds(ab[0], &cd[0], 1, "c") == 1;
    close(cd[0]);
    close(cd[1]);
    release_a_socket();
    if (ok && recv_fds(ab[1], got, 1, MSG_DONTWAIT, &fl) == 1) c2 = got[0];
    if (c2 >= 0 && recv_fds(c2, got, 1, MSG_DONTWAIT, &fl) == 1) d2 = got[0];
    char z = 0, w = 0;
    int works = d2 >= 0 && recv(d2, &w, 1, MSG_DONTWAIT) == 1 && w == 'w' && write(d2, "z", 1) == 1 &&
                recv(c2, &z, 1, MSG_DONTWAIT) == 1 && z == 'z';
    CHECK(ok && works, "sockets in flight that a descriptor still reaches are kept by the collection");
    close(ab[0]);
    close(ab[1]);
    if (c2 >= 0) close(c2);
    if (d2 >= 0) close(d2);

    /* A cycle that one descriptor still holds is kept: x and y are queued on each other, x stays open */
    int xy[2], y2 = -1, x2 = -1;
    ok = socketpair(AF_UNIX, SOCK_DGRAM, 0, xy) == 0 && send_fds(xy[0], &xy[0], 1, "x") == 1 &&
         send_fds(xy[1], &xy[1], 1, "y") == 1;
    close(xy[1]);
    release_a_socket();
    if (ok && recv_fds(xy[0], got, 1, MSG_DONTWAIT, &fl) == 1) y2 = got[0];
    if (y2 >= 0 && recv_fds(y2, got, 1, MSG_DONTWAIT, &fl) == 1) x2 = got[0];
    CHECK(ok && y2 >= 0 && x2 >= 0, "a cycle that a descriptor still holds is kept by the collection");
    close(xy[0]);
    if (y2 >= 0) close(y2);
    if (x2 >= 0) close(x2);

    /* A listener whose file is queued only on a connection it has not accepted: only accept() could
       reach that queue, so it is garbage too. Its client then finds the connection reset. */
    struct sockaddr_un ln;
    socklen_t lnlen = abstract_name(&ln, "e712-listener");
    int l = socket(AF_UNIX, SOCK_STREAM, 0), cl = socket(AF_UNIX, SOCK_STREAM, 0);
    ok = l >= 0 && cl >= 0 && bind(l, (struct sockaddr *)&ln, lnlen) == 0 && listen(l, 1) == 0 &&
         connect(cl, (struct sockaddr *)&ln, lnlen) == 0 && send_fds(cl, &l, 1, "l") == 1;
    close(l);
    release_a_socket();
    char y;
    errno = 0;
    long rr = recv(cl, &y, 1, MSG_DONTWAIT);
    int reset = rr == -1 && errno == ECONNRESET;
    nb = socket(AF_UNIX, SOCK_STREAM, 0);
    rebound = bind(nb, (struct sockaddr *)&ln, lnlen) == 0;
    CHECK(ok && reset && rebound,
          "a listener queued only on a connection it never accepted is freed: the client gets ECONNRESET");
    close(nb);
    close(cl);

    /* Descriptors in flight are limited per user, as Linux's too_many_unix_fds; root is not limited */
    pid_t pid = fork();
    if (pid == 0) _exit(inflight_limit_child());
    int st = 0;
    waitpid(pid, &st, 0);
    CHECK(pid > 0 && WIFEXITED(st) && WEXITSTATUS(st) == 0,
          "more than RLIMIT_NOFILE descriptors in flight: ETOOMANYREFS, freed when received or closed");
    if (pid > 0 && !(WIFEXITED(st) && WEXITSTATUS(st) == 0)) printf("  (child status %d)\n", st);
    int pp[2], sv[2], err = 0;
    ok = pipe(pp) == 0 && socketpair(AF_UNIX, SOCK_DGRAM, 0, sv) == 0 && fcntl(sv[0], F_SETFL, O_NONBLOCK) == 0;
    int four[4] = {pp[0], pp[0], pp[0], pp[0]}, sent = 0;
    while (ok && sent < 70 && send_fds(sv[0], four, 4, "x") == 1) sent++;
    err = errno;
    CHECK(ok && sent == 70, "root is not limited (280 descriptors in flight)");
    if (sent != 70) printf("  (root: %d messages sent, then errno %d)\n", sent, err);
    close(sv[0]);
    close(sv[1]);
    close(pp[0]);
    close(pp[1]);
}

/* The program's own path, for the checks that run it again. A shell that found it in $PATH passes only
   its name as argv[0] ("posixtest"); the path the kernel ran is in AT_EXECFN. A relative path is made
   absolute, since some checks change directory. */
static const char *find_self(const char *argv0) {
    const char *p = argv0;
    const char *execfn = (const char *)getauxval(AT_EXECFN);
    if (!strchr(p, '/') && execfn && strchr(execfn, '/')) p = execfn;
    static char abs_path[4096];
    if (p[0] != '/' && getcwd(abs_path, sizeof abs_path) &&
        strlen(abs_path) + 1 + strlen(p) < sizeof abs_path) {
        strcat(abs_path, "/");
        strcat(abs_path, p);
        p = abs_path;
    }
    return p;
}

/* ---- E7.14: the VFS ------------------------------------------------------------------------ */

/* A record of 64 bytes: who wrote it and its number */
#define VF_REC 64
#define VF_N 120

static int vf_fd;

static void vf_record(char *rec, int who, int i) {
    memset(rec, 'a' + who, VF_REC);
    snprintf(rec, VF_REC, "w%d.%05d", who, i);
    rec[VF_REC - 1] = '\n';
}

static void *vf_writer(void *arg) {
    int who = (int)(intptr_t)arg;
    char rec[VF_REC];
    for (int i = 0; i < VF_N; i++) {
        vf_record(rec, who, i);
        if (write(vf_fd, rec, VF_REC) != VF_REC) return (void *)1;
    }
    return NULL;
}

/* The file holds exactly VF_N records of each writer in `whos`, each whole and once: 1 if so */
static int vf_records_ok(const char *path, int whos) {
    struct stat st;
    memset(&st, 0, sizeof st);
    if (stat(path, &st) != 0 || st.st_size != (off_t)whos * VF_N * VF_REC) {
        printf("  (%s: %lld bytes, %d expected)\n", path, (long long)st.st_size, whos * VF_N * VF_REC);
        return 0;
    }
    int fd = open(path, O_RDONLY);
    static unsigned char seen[4][VF_N];
    memset(seen, 0, sizeof seen);
    char rec[VF_REC], want[VF_REC];
    int ok = fd >= 0;
    while (ok && read(fd, rec, VF_REC) == VF_REC) {
        int who = rec[1] - '0', i = atoi(rec + 3);
        ok = rec[0] == 'w' && who >= 0 && who < whos && i >= 0 && i < VF_N && !seen[who][i]++;
        if (ok) vf_record(want, who, i);
        ok = ok && !memcmp(rec, want, VF_REC);
    }
    if (fd >= 0) close(fd);
    return ok;
}

static int vf_read_seen[2 * VF_N], vf_read_bad;

static void *vf_reader(void *arg) {
    (void)arg;
    char rec[VF_REC];
    ssize_t n;
    while ((n = read(vf_fd, rec, VF_REC)) == VF_REC) {
        int who = rec[1] - '0', i = atoi(rec + 3);
        if (who < 0 || who > 1 || i < 0 || i >= VF_N) vf_read_bad++;
        else __atomic_add_fetch(&vf_read_seen[who * VF_N + i], 1, __ATOMIC_RELAXED);
    }
    if (n != 0) vf_read_bad++;
    return NULL;
}

/* 6.13: as uid 1000, unlinks the name in the sticky directory until killed */
static void vf_unlinker(const char *name) {
    if (setgid(1000) || setuid(1000)) _exit(1);
    for (;;) {
        unlink(name);
        sched_yield();   /* root gets the directory between two unlinks */
    }
}

/* EFS3's copies (E7.14): another thread moves a mapping of a file of the same file system, never touched yet,
   onto the last page of the buffer of a big read or write */
static char *vf_buf;
static size_t vf_size;
static int vf_trap, vf_ready;
static volatile int vf_go, vf_moved;

static void *vf_mover(void *arg) {
    (void)arg;
    void *m = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE, vf_trap, 0);
    __atomic_store_n(&vf_ready, 1, __ATOMIC_RELEASE);
    while (!vf_go) {}
    if (m != MAP_FAILED &&
        mremap(m, 4096, 4096, MREMAP_MAYMOVE | MREMAP_FIXED, vf_buf + vf_size - 4096) == vf_buf + vf_size - 4096)
        vf_moved = 1;
    return NULL;
}

/* One round: the mover is set off as the call starts; returns the call's result */
static long vf_round(int fd, int write_it) {
    pthread_t t;
    vf_go = vf_moved = 0;
    vf_ready = 0;
    if (mmap(vf_buf, vf_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) != vf_buf)
        return -2;
    memset(vf_buf, 'B', vf_size);   /* the pages exist: the call's check of the buffer finds them */
    if (pthread_create(&t, NULL, vf_mover, NULL)) return -3;
    while (!__atomic_load_n(&vf_ready, __ATOMIC_ACQUIRE)) sched_yield();
    vf_go = 1;
    long r = write_it ? pwrite(fd, vf_buf, vf_size, 0) : pread(fd, vf_buf, vf_size, 0);
    pthread_join(t, NULL);
    return r;
}

static void test_vfs_e714(void) {
    puts("the VFS (E7.14):");
    char rec[VF_REC];

    /* 6.4: one open file, its offset shared by two threads: each write gets its own place */
    remove_tree("/tmp/vf");
    mkdir("/tmp/vf", 0755);
    vf_fd = open("/tmp/vf/shared", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    pthread_t a, b;
    void *ra = (void *)1, *rb = (void *)1;
    if (vf_fd >= 0 && !pthread_create(&a, NULL, vf_writer, (void *)0)) {
        if (!pthread_create(&b, NULL, vf_writer, (void *)1)) pthread_join(b, &rb);
        pthread_join(a, &ra);
    }
    close(vf_fd);
    CHECK(!ra && !rb && vf_records_ok("/tmp/vf/shared", 2),
          "two threads writing through one open file: every record whole, none overwritten");

    /* the same with O_APPEND */
    vf_fd = open("/tmp/vf/append", O_WRONLY | O_CREAT | O_TRUNC | O_APPEND, 0644);
    ra = rb = (void *)1;
    if (vf_fd >= 0 && !pthread_create(&a, NULL, vf_writer, (void *)0)) {
        if (!pthread_create(&b, NULL, vf_writer, (void *)1)) pthread_join(b, &rb);
        pthread_join(a, &ra);
    }
    close(vf_fd);
    CHECK(!ra && !rb && vf_records_ok("/tmp/vf/append", 2), "two threads appending through one O_APPEND file");

    /* two processes, each with its own O_APPEND open of the file */
    close(open("/tmp/vf/procs", O_WRONLY | O_CREAT | O_TRUNC, 0644));
    pid_t kids[2];
    for (int k = 0; k < 2; k++)
        if ((kids[k] = fork()) == 0) {
            vf_fd = open("/tmp/vf/procs", O_WRONLY | O_APPEND);
            _exit(vf_fd < 0 || vf_writer((void *)(intptr_t)k) ? 1 : 0);
        }
    int st0 = -1, st1 = -1;
    if (kids[0] > 0) waitpid(kids[0], &st0, 0);
    if (kids[1] > 0) waitpid(kids[1], &st1, 0);
    CHECK(st0 == 0 && st1 == 0 && vf_records_ok("/tmp/vf/procs", 2),
          "two processes appending, each through its own open: every record whole, none overwritten");

    /* two threads reading through one open file: each record read once */
    vf_fd = open("/tmp/vf/shared", O_RDONLY);
    memset(vf_read_seen, 0, sizeof vf_read_seen);
    vf_read_bad = 0;
    if (vf_fd >= 0 && !pthread_create(&a, NULL, vf_reader, NULL)) {
        if (!pthread_create(&b, NULL, vf_reader, NULL)) pthread_join(b, NULL);
        pthread_join(a, NULL);
    }
    close(vf_fd);
    int once = vf_fd >= 0 && !vf_read_bad;
    for (int i = 0; i < 2 * VF_N; i++) once = once && vf_read_seen[i] == 1;
    CHECK(once, "two threads reading through one open file: each record read once");

    /* 6.10: O_TRUNC cuts the file even with O_RDONLY (Linux) */
    int fd = open("/tmp/vf/trunc", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    int w = fd >= 0 && write(fd, "contents", 8) == 8;
    close(fd);
    fd = open("/tmp/vf/trunc", O_RDONLY | O_TRUNC);
    struct stat s;
    CHECK(w && fd >= 0 && fstat(fd, &s) == 0 && s.st_size == 0, "open with O_RDONLY | O_TRUNC truncates (Linux)");
    close(fd);

    /* 6.2: ".." and getcwd in /dev/shm */
    char cwd[256], here[256];
    struct stat dev, up;
    int got = getcwd(here, sizeof here) != NULL;
    int in = chdir("/dev/shm") == 0;
    char *c = in ? getcwd(cwd, sizeof cwd) : NULL;
    CHECK(got && in && c && !strcmp(cwd, "/dev/shm"), "getcwd in /dev/shm");
    CHECK(stat("/dev", &dev) == 0 && stat("/dev/shm/..", &up) == 0 && up.st_ino == dev.st_ino && up.st_dev == dev.st_dev,
          "/dev/shm/.. is /dev");
    CHECK(in && chdir("..") == 0 && getcwd(cwd, sizeof cwd) && !strcmp(cwd, "/dev"), "chdir(\"..\") from /dev/shm: /dev");
    if (got) chdir(here);

    /* 6.3: a mount point does not move (EBUSY, as Linux) */
    remove_tree("/devx");
    errno = 0;
    int r = rename("/dev", "/devx");
    int e = errno;
    if (r == 0) rename("/devx", "/dev");   /* put back what the old kernel moved */
    errno = e;
    CHECK(r == -1 && e == EBUSY, "rename of the mount point /dev: EBUSY");

    /* 6.5: a name is the same file whatever the order of its marks, or a precomposed letter in it */
    fd = open("/tmp/vf/a\xcc\x81\xcc\xa3", O_WRONLY | O_CREAT | O_TRUNC, 0644);   /* a + U+0301 + U+0323 */
    close(fd);
    struct stat n1, n2, n3, n4;
    CHECK(fd >= 0 && stat("/tmp/vf/a\xcc\xa3\xcc\x81", &n1) == 0 &&    /* a + U+0323 + U+0301 */
          stat("/tmp/vf/\xc3\xa1\xcc\xa3", &n2) == 0 &&                  /* U+00E1 + U+0323 */
          stat("/tmp/vf/\xe1\xba\xa1\xcc\x81", &n3) == 0 &&              /* U+1EA1 + U+0301 */
          stat("/tmp/vf/a\xcc\x81\xcc\xa3", &n4) == 0 && n1.st_ino == n4.st_ino && n2.st_ino == n4.st_ino &&
          n3.st_ino == n4.st_ino,
          "one name with two marks in any order, or a precomposed letter and a mark: one file (NFC)");
    DIR *d = opendir("/tmp/vf");
    struct dirent *de;
    int listed = 0;
    while (d && (de = readdir(d)))
        if (!strcmp(de->d_name, "\xe1\xba\xa1\xcc\x81")) listed = 1;   /* stored as NFC: U+1EA1 U+0301 */
    if (d) closedir(d);
    CHECK(listed, "the name is stored in NFC (U+1EA1 U+0301)");
    fd = open("/tmp/vf/\xe1\x84\x80\xe1\x85\xa1\xe1\x86\xa8", O_WRONLY | O_CREAT | O_TRUNC, 0644);   /* Hangul L V T */
    close(fd);
    CHECK(fd >= 0 && stat("/tmp/vf/\xea\xb0\x81", &n1) == 0, "Hangul jamo compose to their syllable (U+AC01)");

    /* 6.13: in a sticky directory, uid 1000 unlinks a name over and over, while root puts its own file there
       and back; a file of root's is never removed */
    remove_tree("/tmp/vf/st");
    mkdir("/tmp/vf/st", 0777);
    chmod("/tmp/vf/st", 01777);
    pid_t u = fork();
    if (u == 0) vf_unlinker("/tmp/vf/st/n");
    int lost = 0, rounds = 0;
    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    long ms;   /* 1.5 s, and at least 20 rounds (VirtualBox's disk is slower), at most 6 s */
    while (u > 0 && ((ms = ms_since(&t0)) < 1500 || (rounds < 20 && ms < 6000))) {
        fd = open("/tmp/vf/st/a", O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0) {
            fchown(fd, 1000, 1000);
            close(fd);
            rename("/tmp/vf/st/a", "/tmp/vf/st/n");   /* the name is uid 1000's: it may go */
        }
        sched_yield();   /* the unlinker looks at it now */
        fd = open("/tmp/vf/st/r", O_WRONLY | O_CREAT | O_TRUNC, 0644);
        close(fd);
        if (rename("/tmp/vf/st/r", "/tmp/vf/st/n") != 0) continue;   /* now it is root's: it must stay */
        sched_yield();   /* an unlink allowed by a look at the old file would remove it now */
        struct stat sn;
        if (lstat("/tmp/vf/st/n", &sn) != 0 || sn.st_uid != 0) lost++;
        rounds++;
    }
    if (u > 0) {
        kill(u, SIGKILL);
        waitpid(u, NULL, 0);
    }
    printf("  (%d rounds, root's file removed by uid 1000 in %d)\n", rounds, lost);
    CHECK(u > 0 && rounds >= 20 && lost == 0, "sticky directory: a check and the unlink it allows are one step");
    remove_tree("/tmp/vf/st");

    /* EFS3 (E7.14): a fault on the buffer of a read or a write, which reads another file of the same file system,
       is served (it never meets the file system's lock held by the call) */
    vf_size = 1 << 20;   /* small: the check runs in every boot with selftest (VirtualBox's disk is slow) */
    remove_tree("/tmp/vf/big");
    fd = open("/tmp/vf/big", O_RDWR | O_CREAT | O_TRUNC, 0644);
    vf_trap = open("/tmp/vf/trap", O_RDWR | O_CREAT | O_TRUNC, 0644);
    memset(rec, 'T', sizeof rec);
    int ready = fd >= 0 && vf_trap >= 0 && write(vf_trap, rec, sizeof rec) == (ssize_t)sizeof rec &&
                ftruncate(vf_trap, 4096) == 0;
    vf_buf = mmap(NULL, vf_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    ready = ready && vf_buf != MAP_FAILED;
    for (size_t i = 0; ready && i < vf_size; i += 4096) vf_buf[i] = (char)('a' + i / 4096 % 26);
    ready = ready && pwrite(fd, vf_buf, vf_size, 0) == (ssize_t)vf_size;
    int moved_w = 0, moved_r = 0, ok_w = ready, ok_r = ready;
    for (int i = 0; ready && i < 3; i++) {
        long rw = vf_round(fd, 1);
        ok_w = ok_w && rw == (long)vf_size;
        moved_w += vf_moved;
    }
    /* the file as it was, for the reads */
    for (size_t i = 0; ready && i < vf_size; i += 4096) vf_buf[i] = (char)('a' + i / 4096 % 26);
    ready = ready && pwrite(fd, vf_buf, vf_size, 0) == (ssize_t)vf_size;
    for (int i = 0; ready && i < 6; i++) {
        long rr = vf_round(fd, 0);
        ok_r = ok_r && rr == (long)vf_size && vf_buf[vf_size - 4096] == (char)('a' + (vf_size / 4096 - 1) % 26);
        moved_r += vf_moved;
    }
    printf("  (the mapping moved onto the buffer in %d of 3 writes and %d of 6 reads)\n", moved_w, moved_r);
    CHECK(ready && ok_w, "a write whose buffer becomes a mapping of another file meanwhile: written whole");
    CHECK(ready && ok_r, "a read whose buffer becomes a mapping of another file meanwhile: read whole");
    if (vf_buf != MAP_FAILED) munmap(vf_buf, vf_size);
    close(fd);
    close(vf_trap);
    remove_tree("/tmp/vf");
}

int main(int argc, char **argv) {
    self_path = find_self(argv[0]);
    if (argc >= 2 && !strcmp(argv[1], "rawkeys")) {
        setvbuf(stdout, NULL, _IONBF, 0);
        return raw_keys();
    }
    if (argc >= 2 && !strcmp(argv[1], "vmin")) {
        setvbuf(stdout, NULL, _IONBF, 0);
        return vmin_reads();
    }
    if (argc >= 2 && !strcmp(argv[1], "flushraw")) {
        setvbuf(stdout, NULL, _IONBF, 0);
        return flush_raw();
    }
    if (argc >= 3 && !strcmp(argv[1], "env")) {   /* for the shell test: the environment it passed */
        const char *v = getenv(argv[2]);
        if (v) printf("env %s=%s\n", argv[2], v);
        else printf("env %s unset\n", argv[2]);
        return 0;
    }
    if (argc >= 2 && !strcmp(argv[1], "exec-child")) {
        const char *t = getenv("OPALINE_TEST");
        return argc == 3 && !strcmp(argv[2], "arg with spaces") && t && !strcmp(t, "yes") && !getenv("PATH") ? 7 : 1;
    }
    if (argc >= 2 && !strcmp(argv[1], "spawn-child")) return 9;
    if (argc == 5 && !strcmp(argv[1], "script-child"))   /* run by test_scripts' "#!" script */
        return !strcmp(argv[2], "/tmp/ptest-script") && !strcmp(argv[3], "one") && !strcmp(argv[4], "two") ? 11 : 1;
    if (argc == 4 && !strcmp(argv[1], "script-child"))   /* the same script, as another script's interpreter */
        return !strcmp(argv[2], "/tmp/ptest-script") && !strcmp(argv[3], "/tmp/ptest-script2") ? 12 : 2;
    if (argc >= 2 && !strcmp(argv[1], "membarrier-child")) {   /* a new program starts unregistered */
        if (syscall(SYS_membarrier, MEMBARRIER_CMD_PRIVATE_EXPEDITED, 0) != -1 || errno != EPERM) return 1;
        if (syscall(SYS_membarrier, 512 /* MEMBARRIER_CMD_GET_REGISTRATIONS */, 0) != 0) return 2;
        if (syscall(SYS_membarrier, MEMBARRIER_CMD_REGISTER_PRIVATE_EXPEDITED, 0) != 0) return 3;
        return syscall(SYS_membarrier, MEMBARRIER_CMD_PRIVATE_EXPEDITED, 0) == 0 ? 4 : 5;
    }
    if (argc >= 2 && !strcmp(argv[1], "itimer-child")) {   /* the timer set before execve still runs */
        struct itimerval it;
        if (getitimer(ITIMER_REAL, &it) != 0) {
            printf("itimer-child: getitimer: errno %d\n", errno);
            return 2;
        }
        /* Time is counted in 1 ms ticks and the time left is rounded up to a tick, so exactly 30 s is
           right if no tick passed since setitimer (fork + execve can fit in one tick when the host
           is busy). A timer execve dropped reads 0. */
        long us = it.it_value.tv_sec * 1000000L + it.it_value.tv_usec;
        if (us >= 25000000L && us <= 30000000L) return 6;
        printf("itimer-child: %ld.%06ld s left, interval %ld.%06ld s\n", (long)it.it_value.tv_sec,
               (long)it.it_value.tv_usec, (long)it.it_interval.tv_sec, (long)it.it_interval.tv_usec);
        return 3;
    }
    if (argc >= 2 && !strcmp(argv[1], "suid-child")) return geteuid() == 0 && getuid() == 1000 && getauxval(AT_SECURE) ? 5 : 1;
    if (argc >= 2 && !strcmp(argv[1], "sleep")) {   /* for the shell test: Ctrl+C and Ctrl+Z */
        printf("sleeping...\n");
        sleep(300);
        return 0;
    }

    setvbuf(stdout, NULL, _IOLBF, 0);
    printf("posixtest (%s): musl C library on OpalineOS, pid %d\n", argv[0], (int)getpid());
    test_files();
    test_memory();
    test_private_file_maps();
    test_signals();
    test_processes();
    test_threads();
    test_system();
    test_memory_sharing();
    test_exec_threads_and_time();
    test_permissions();
    test_jobs();
    test_links();
    test_terminal();
    test_select();
    test_socketpair();
    test_e73_syscalls();
    test_fs_details();
    test_signals_cpu();
    test_memory_limits();
    test_slashes_and_brk();
    test_kernel_core();
    test_futex_unmap();
    test_timers();
    test_fs_wave2();
    test_memory_performance();
    test_statfs();
    test_e75_syscalls();
    test_special_files();
    test_unix_sockets();
    test_unix_messages();
    test_unix_msghdr();
    test_shm();
    test_memfd();
    test_cpython_findings();
    test_kernel_gaps();
    test_scripts();
    test_cpython_suite();
    test_path_max();
    test_sigreturn_race();
    test_non_canonical();
    test_child_settid();
    test_references();
    test_size_limits();
    test_irq_sleep();
    test_socket_refs();
    test_vfs_e714();
    printf("posixtest: %d checks, %d failures\n", checks, failures);
    if (!failures) printf("POSIXTEST_OK %s\n", argv[0]);
    return failures ? 1 : 0;
}
