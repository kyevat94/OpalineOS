/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 The OpalineOS authors */
/*
 * System calls. Numbers, arguments, structures and error codes follow Linux
 * x86-64 (mixed ABI, project.md section 3.1); OpalineOS's own calls use
 * numbers from 1000 on. Anything not implemented returns -ENOSYS.
 *
 * Every user pointer is checked against the calling process's memory areas
 * before the kernel touches it (-EFAULT otherwise); the check also brings the
 * pages in, so the kernel can then read and write them directly.
 *
 * Another thread of the process may close a descriptor or change the current
 * directory at any moment (system calls sleep, and are preempted), so a call
 * uses only referenced files and directories (stage E7.8): get_file, get_sock,
 * at_dir and process_cwd give a reference, which FILE_REF and VNODE_REF
 * variables drop on every way out of their block.
 */
#include <opaline/arch/cpu.h>
#include <opaline/arch/idt.h>
#include <opaline/arch/syscall.h>
#include <opaline/console.h>
#include <opaline/cred.h>
#include <opaline/errno.h>
#include <opaline/keymap.h>
#include <opaline/mm.h>
#include <opaline/net.h>
#include <opaline/power.h>
#include <opaline/proc.h>
#include <opaline/sched.h>
#include <opaline/spinlock.h>
#include <opaline/string.h>
#include <opaline/time.h>
#include <opaline/uvm.h>
#include <opaline/version.h>
#include <opaline/vfs.h>

enum {
    SYS_read = 0, SYS_write = 1, SYS_open = 2, SYS_close = 3, SYS_stat = 4, SYS_fstat = 5, SYS_lstat = 6,
    SYS_lseek = 8, SYS_mmap = 9, SYS_mprotect = 10, SYS_munmap = 11, SYS_brk = 12, SYS_rt_sigaction = 13,
    SYS_rt_sigprocmask = 14, SYS_rt_sigreturn = 15, SYS_ioctl = 16, SYS_pread64 = 17, SYS_pwrite64 = 18,
    SYS_readv = 19, SYS_writev = 20, SYS_access = 21, SYS_pipe = 22, SYS_sched_yield = 24, SYS_mremap = 25,
    SYS_msync = 26, SYS_madvise = 28, SYS_dup = 32, SYS_dup2 = 33, SYS_pause = 34, SYS_nanosleep = 35,
    SYS_getpid = 39, SYS_clone = 56, SYS_fork = 57, SYS_vfork = 58, SYS_execve = 59, SYS_exit = 60,
    SYS_wait4 = 61, SYS_kill = 62, SYS_uname = 63, SYS_fcntl = 72, SYS_flock = 73, SYS_fsync = 74,
    SYS_fdatasync = 75, SYS_truncate = 76, SYS_ftruncate = 77, SYS_getcwd = 79, SYS_chdir = 80, SYS_fchdir = 81,
    SYS_rename = 82, SYS_mkdir = 83, SYS_rmdir = 84, SYS_unlink = 87, SYS_readlink = 89, SYS_chmod = 90,
    SYS_fchmod = 91, SYS_chown = 92, SYS_fchown = 93, SYS_umask = 95, SYS_gettimeofday = 96, SYS_getrlimit = 97,
    SYS_getuid = 102, SYS_getgid = 104, SYS_setuid = 105, SYS_setgid = 106, SYS_geteuid = 107, SYS_getegid = 108,
    SYS_setpgid = 109, SYS_getppid = 110, SYS_getpgrp = 111, SYS_setsid = 112, SYS_getgroups = 115,
    SYS_getpgid = 121, SYS_getsid = 124, SYS_rt_sigpending = 127, SYS_rt_sigtimedwait = 128, SYS_rt_sigsuspend = 130, SYS_sigaltstack = 131,
    SYS_arch_prctl = 158, SYS_setrlimit = 160, SYS_sync = 162, SYS_reboot = 169, SYS_gettid = 186,
    SYS_tkill = 200, SYS_time = 201, SYS_futex = 202, SYS_sched_getaffinity = 204, SYS_getdents64 = 217,
    SYS_set_tid_address = 218, SYS_clock_gettime = 228, SYS_clock_getres = 229, SYS_clock_nanosleep = 230,
    SYS_exit_group = 231, SYS_tgkill = 234, SYS_openat = 257, SYS_mkdirat = 258, SYS_newfstatat = 262,
    SYS_unlinkat = 263, SYS_renameat = 264, SYS_readlinkat = 267, SYS_fchmodat = 268, SYS_faccessat = 269,
    SYS_set_robust_list = 273, SYS_dup3 = 292, SYS_pipe2 = 293, SYS_prlimit64 = 302, SYS_renameat2 = 316,
    SYS_getrandom = 318, SYS_memfd_create = 319, SYS_faccessat2 = 439, SYS_creat = 85, SYS_lchown = 94, SYS_setreuid = 113,
    SYS_setregid = 114, SYS_setgroups = 116, SYS_setresuid = 117, SYS_getresuid = 118, SYS_setresgid = 119,
    SYS_getresgid = 120, SYS_setfsuid = 122, SYS_setfsgid = 123, SYS_settimeofday = 164, SYS_clock_settime = 227,
    SYS_fchownat = 260, SYS_utimensat = 280, SYS_sysinfo = 99, SYS_poll = 7, SYS_ppoll = 271,
    SYS_select = 23, SYS_pselect6 = 270,
    SYS_link = 86, SYS_symlink = 88, SYS_linkat = 265, SYS_symlinkat = 266,
    SYS_getitimer = 36, SYS_alarm = 37, SYS_setitimer = 38,
    SYS_sendto = 44, SYS_recvfrom = 45, SYS_socketpair = 53, SYS_socket = 41, SYS_connect = 42, SYS_accept = 43,
    SYS_shutdown = 48, SYS_bind = 49, SYS_listen = 50, SYS_accept4 = 288,
    SYS_sendmsg = 46, SYS_recvmsg = 47, SYS_setsockopt = 54, SYS_getsockopt = 55, SYS_recvmmsg = 299, SYS_sendmmsg = 307,
    SYS_sendfile = 40, SYS_getsockname = 51, SYS_getpeername = 52, SYS_prctl = 157, SYS_preadv = 295,
    SYS_pwritev = 296, SYS_membarrier = 324, SYS_copy_file_range = 326, SYS_statfs = 137, SYS_fstatfs = 138, SYS_preadv2 = 327, SYS_pwritev2 = 328,
    SYS_times = 100, SYS_getrusage = 98, SYS_getpriority = 140, SYS_setpriority = 141, SYS_mknod = 133, SYS_sched_get_priority_max = 146, SYS_sched_get_priority_min = 147,
    SYS_sched_setaffinity = 203, SYS_fadvise64 = 221, SYS_waitid = 247, SYS_mknodat = 259, SYS_fallocate = 285,
    SYS_execveat = 322, SYS_fchmodat2 = 452,
    SYS_opaline_spawn = 1000,   /* spawn(path, argv): starts a program, returns its pid */
};

#define AT_FDCWD (-100)
#define AT_SYMLINK_FOLLOW 0x400
#define AT_SYMLINK_NOFOLLOW 0x100
#define AT_REMOVEDIR 0x200
#define AT_EMPTY_PATH 0x1000
#define TIOCGWINSZ 0x5413
#define FD_CLOEXEC 1
#define ENODEV 19

struct timespec {
    i64 tv_sec;
    i64 tv_nsec;
};

struct linux_stat {   /* struct stat on Linux x86-64 */
    u64 st_dev, st_ino, st_nlink;
    u32 st_mode, st_uid, st_gid, pad0;
    u64 st_rdev;
    i64 st_size, st_blksize, st_blocks;
    i64 st_atime, st_atime_nsec, st_mtime, st_mtime_nsec, st_ctime, st_ctime_nsec;
    i64 reserved[3];
};

struct iovec {
    u64 base, len;
};

static struct process *self(void) { return thread_current()->process; }

static bool user_ok(u64 addr, u64 len, bool write) { return mm_user_access(self()->mm, addr, len, write); }

/* Copies a NUL-terminated user string; -EFAULT if unmapped, -ENAMETOOLONG if longer than max-1. */
static int copy_string(u64 src, char *dst, u64 max) {
    for (u64 i = 0; i < max; i++) {
        if ((i == 0 || (src + i) % PAGE_SIZE == 0) && !user_ok(src + i, 1, false)) return -EFAULT;
        dst[i] = ((const char *)src)[i];
        if (!dst[i]) return 0;
    }
    return -ENAMETOOLONG;
}

/* A path argument's buffer: PATH_MAX (Linux's 4096) is too big for the 16 KiB kernel stack, so it
   is on the heap and freed when the variable goes out of scope (every return path). */
static void path_buf_free(char **p) { kfree(*p); }
#define PATH_BUF(name) \
    char *name __attribute__((cleanup(path_buf_free))) = kmalloc(PATH_MAX); \
    if (!name) return -ENOMEM

/* ---- file descriptors ----------------------------------------------------------- */

/* A variable that drops its reference when it goes out of scope (NULL: none). */
static void file_drop(struct file **f) { file_put(*f); }
static void vnode_drop(struct vnode **v) { vnode_put(*v); }
#define FILE_REF __attribute__((cleanup(file_drop))) struct file
#define VNODE_REF __attribute__((cleanup(vnode_drop))) struct vnode

/* The open file of fd, referenced (NULL: none). */
static struct file *get_file(u64 fd) {
    if (fd >= PROCESS_MAX_FDS) return NULL;
    struct process *p = self();
    u64 fl = spin_lock(&p->files_lock);
    struct file *f = p->fds[fd];
    if (f) file_ref(f);
    spin_unlock(&p->files_lock, fl);
    return f;
}

/* Puts the n files (1 or 2) in the lowest free descriptors from min_fd on, which take over the
   references: all of them or (-EMFILE, the references stay with the caller) none. */
static int install_files(struct file *const *f, int n, int min_fd, bool cloexec, int *fds) {
    struct process *p = self();
    int found = 0;
    u64 fl = spin_lock(&p->files_lock);
    for (int i = min_fd; i < PROCESS_MAX_FDS && found < n; i++)
        if (!p->fds[i]) fds[found++] = i;
    for (int k = 0; k < n && found == n; k++) {
        p->fds[fds[k]] = f[k];
        p->fd_flags[fds[k]] = cloexec ? FD_CLOEXEC : 0;
    }
    spin_unlock(&p->files_lock, fl);
    return found == n ? 0 : -EMFILE;
}

static int install(struct file *f, int min_fd, bool cloexec) {
    int fd;
    int r = install_files(&f, 1, min_fd, cloexec, &fd);
    return r < 0 ? r : fd;
}

/* Both ends of a new pipe or socket pair; on failure both are closed. */
static i64 install_pair(struct file *a, struct file *b, bool cloexec, u64 fds_addr) {
    struct file *f[2] = {a, b};
    int fds[2];
    int r = install_files(f, 2, 0, cloexec, fds);
    if (r < 0) {
        file_put(a);
        file_put(b);
        return r;
    }
    ((int *)fds_addr)[0] = fds[0];
    ((int *)fds_addr)[1] = fds[1];
    return 0;
}

/* The file that was in fd, now free or holding f: its reference goes to the caller. */
static struct file *replace_file(u64 fd, struct file *f, bool cloexec) {
    struct process *p = self();
    u64 fl = spin_lock(&p->files_lock);
    struct file *old = p->fds[fd];
    p->fds[fd] = f;
    p->fd_flags[fd] = cloexec ? FD_CLOEXEC : 0;
    spin_unlock(&p->files_lock, fl);
    return old;
}

/* The directory a *at() call starts from, referenced: the current one, or an open directory. */
static int at_dir(i64 dirfd, struct vnode **out) {
    if (dirfd == AT_FDCWD) {
        *out = process_cwd(self());
        return 0;
    }
    FILE_REF *f = get_file((u64)dirfd);
    if (!f) return -EBADF;
    if (f->vn->type != VN_DIR) return -ENOTDIR;
    vnode_ref(f->vn);
    *out = f->vn;
    return 0;
}

static i64 do_read(struct file *f, u64 buf, u64 len) {
    if (!user_ok(buf, len, true)) return -EFAULT;
    return file_read(f, (void *)buf, len);
}

static i64 do_write(struct file *f, u64 buf, u64 len) {
    if (!user_ok(buf, len, false)) return -EFAULT;
    return file_write(f, (const void *)buf, len);
}

static i64 sys_read(u64 fd, u64 buf, u64 len) {
    FILE_REF *f = get_file(fd);
    return f ? do_read(f, buf, len) : -EBADF;
}

static i64 sys_write(u64 fd, u64 buf, u64 len) {
    FILE_REF *f = get_file(fd);
    return f ? do_write(f, buf, len) : -EBADF;
}

static i64 do_pread(struct file *f, u64 buf, u64 len, i64 off, bool write) {
    if (off < 0) return -EINVAL;
    if (f->vn->type != VN_FILE) return -ESPIPE;
    if (!user_ok(buf, len, !write)) return -EFAULT;
    u32 mode = f->flags & O_ACCMODE;
    if (write ? mode == O_RDONLY : mode == O_WRONLY) return -EBADF;
    if (write) return vnode_write_at(f->vn, (u64)off, (const void *)buf, len);
    return vnode_read_at(f->vn, (u64)off, (void *)buf, len);
}

static i64 sys_pread(u64 fd, u64 buf, u64 len, i64 off, bool write) {
    FILE_REF *f = get_file(fd);
    return f ? do_pread(f, buf, len, off, write) : -EBADF;
}

/* The whole vector goes to one file, even if another thread closes its descriptor meanwhile. */
static i64 do_rwv(struct file *f, u64 iov_addr, u64 count, bool write) {
    if (count > 1024) return -EINVAL;
    if (!user_ok(iov_addr, count * sizeof(struct iovec), false)) return -EFAULT;
    const struct iovec *iov = (const struct iovec *)iov_addr;
    i64 total = 0;
    for (u64 i = 0; i < count; i++) {
        if (!iov[i].len) continue;
        i64 r = write ? do_write(f, iov[i].base, iov[i].len) : do_read(f, iov[i].base, iov[i].len);
        if (r < 0) return total ? total : r;
        total += r;
        if ((u64)r < iov[i].len) break;   /* short read/write */
    }
    return total;
}

static i64 sys_rwv(u64 fd, u64 iov_addr, u64 count, bool write) {
    FILE_REF *f = get_file(fd);
    return f ? do_rwv(f, iov_addr, count, write) : -EBADF;
}

/* preadv/pwritev and preadv2/pwritev2: vectors at an offset; for the v2 calls offset -1 means the
   file offset. A write to an O_APPEND file appends (as Linux pwrite does) unless RWF_NOAPPEND, which
   musl's pwrite passes; RWF_APPEND appends. RWF_HIPRI is a hint, RWF_DSYNC/RWF_SYNC sync after
   writing; other flags: EOPNOTSUPP (what Linux answers for a file that lacks them). */
#define RWF_HIPRI 0x1
#define RWF_DSYNC 0x2
#define RWF_SYNC 0x4
#define RWF_APPEND 0x10
#define RWF_NOAPPEND 0x20

static i64 do_fsync(struct file *f);

static i64 sys_prwv(u64 fd, u64 iov_addr, u64 count, i64 off, u64 flags, bool write) {
    FILE_REF *f = get_file(fd);
    if (!f) return -EBADF;
    if (flags & ~(u64)(RWF_HIPRI | RWF_DSYNC | RWF_SYNC | RWF_APPEND | RWF_NOAPPEND)) return -EOPNOTSUPP;
    if (off < -1) return -EINVAL;
    if (off == -1 && f->vn->type != VN_FILE) return do_rwv(f, iov_addr, count, write);   /* pipes, sockets... */
    u32 mode = f->flags & O_ACCMODE;
    if (write ? mode == O_RDONLY : mode == O_WRONLY) return -EBADF;
    if (f->vn->type != VN_FILE) return -ESPIPE;
    if (count > 1024) return -EINVAL;
    if (!user_ok(iov_addr, count * sizeof(struct iovec), false)) return -EFAULT;
    /* as file_read and file_write (6.4): the file offset under its lock, a write under the inode lock */
    if (off == -1) file_pos_lock(f);
    if (write) mutex_lock(&f->vn->lock);
    u64 pos = off == -1 ? f->offset : (u64)off;
    i64 total = 0, err = 0;
    if (write && ((f->flags & O_APPEND) || (flags & RWF_APPEND)) && !(flags & RWF_NOAPPEND)) {
        struct vnode_stat st;
        err = f->vn->ops->stat(f->vn, &st);
        pos = st.size;
    }
    const struct iovec *iov = (const struct iovec *)iov_addr;
    for (u64 i = 0; i < count && !err; i++) {
        if (!iov[i].len) continue;
        i64 r = do_pread(f, iov[i].base, iov[i].len, (i64)(pos + (u64)total), write);
        if (r < 0) {
            if (!total) err = r;
            break;
        }
        total += r;
        if ((u64)r < iov[i].len) break;
    }
    if (off == -1 && !err) f->offset = pos + (u64)total;
    if (write) mutex_unlock(&f->vn->lock);
    if (off == -1) file_pos_unlock(f);
    if (err) return err;
    if (write && total > 0 && (flags & (RWF_DSYNC | RWF_SYNC))) do_fsync(f);
    return total;
}

/* Copies up to len bytes of the regular file `in` from in_pos through a kernel bounce buffer: to
   out_pos of the regular file `out`, or (out_pos < 0) with file_write at out's offset, so any
   writable file works. Returns the bytes copied, or -errno if none were. */
#define COPY_CHUNK (64 * 1024)
#define MAX_RW_COUNT 0x7FFFF000ULL   /* Linux's limit for one transfer */

static i64 copy_between(struct file *in, u64 in_pos, struct file *out, i64 out_pos, u64 len) {
    u8 *buf = kmalloc(COPY_CHUNK);
    if (!buf) return -ENOMEM;
    i64 total = 0;
    while ((u64)total < len) {
        u64 n = MIN(len - (u64)total, (u64)COPY_CHUNK);
        i64 r = vnode_read_at(in->vn, in_pos + (u64)total, buf, n);
        if (r <= 0) {
            if (r < 0 && !total) total = r;
            break;
        }
        i64 w = out_pos < 0 ? file_write(out, buf, (u64)r) : vnode_write_at(out->vn, (u64)out_pos + (u64)total, buf, (u64)r);
        if (w <= 0) {
            if (w < 0 && !total) total = w;
            break;
        }
        total += w;
        if (w < r) break;
    }
    kfree(buf);
    return total;
}

/* sendfile(out, in, offset, count): from a regular file to any writable file (no O_APPEND). A NULL
   offset uses and advances in's file offset; otherwise *offset is used and updated instead. */
static i64 sys_sendfile(u64 out_fd, u64 in_fd, u64 off_addr, u64 count) {
    FILE_REF *in = get_file(in_fd), *out = get_file(out_fd);
    if (!in || (in->flags & O_ACCMODE) == O_WRONLY) return -EBADF;
    if (!out || (out->flags & O_ACCMODE) == O_RDONLY) return -EBADF;
    if (in->vn->type != VN_FILE || (out->flags & O_APPEND)) return -EINVAL;
    i64 pos = (i64)in->offset;
    if (off_addr) {
        if (!user_ok(off_addr, 8, true)) return -EFAULT;
        pos = *(const i64 *)off_addr;
        if (pos < 0) return -EINVAL;
    }
    count = MIN(count, MAX_RW_COUNT);
    if (!count) return 0;
    i64 r = copy_between(in, (u64)pos, out, -1, count);
    if (r > 0) {
        if (off_addr) *(i64 *)off_addr = pos + r;
        else in->offset = (u64)(pos + r);
    }
    return r;
}

/* copy_file_range(in, off_in, out, off_out, len, flags): between regular files of one file system
   (flags must be 0); each NULL offset pointer means that file's offset, which then advances. */
static i64 sys_copy_file_range(u64 in_fd, u64 in_addr, u64 out_fd, u64 out_addr, u64 len, u64 flags) {
    if (flags) return -EINVAL;
    FILE_REF *in = get_file(in_fd), *out = get_file(out_fd);
    if (!in || !out) return -EBADF;
    if (in->vn->type == VN_DIR || out->vn->type == VN_DIR) return -EISDIR;
    if (in->vn->type != VN_FILE || out->vn->type != VN_FILE) return -EINVAL;
    if ((in->flags & O_ACCMODE) == O_WRONLY || (out->flags & O_ACCMODE) == O_RDONLY || (out->flags & O_APPEND))
        return -EBADF;
    i64 pin = (i64)in->offset, pout = (i64)out->offset;
    if (in_addr) {
        if (!user_ok(in_addr, 8, true)) return -EFAULT;
        pin = *(const i64 *)in_addr;
    }
    if (out_addr) {
        if (!user_ok(out_addr, 8, true)) return -EFAULT;
        pout = *(const i64 *)out_addr;
    }
    if (pin < 0 || pout < 0) return -EINVAL;
    if ((u64)pin + len < (u64)pin || (u64)pout + len < (u64)pout) return -EOVERFLOW;
    struct vnode_stat si, so;
    int e = in->vn->ops->stat(in->vn, &si);
    if (e == 0) e = out->vn->ops->stat(out->vn, &so);
    if (e < 0) return e;
    len = (u64)pin >= si.size ? 0 : MIN(len, si.size - (u64)pin);   /* up to the end of the file */
    if (in->vn == out->vn && (u64)pout + len > (u64)pin && (u64)pout < (u64)pin + len) return -EINVAL;   /* overlap */
    if (!len) return 0;
    if (si.dev != so.dev) return -EXDEV;
    i64 r = copy_between(in, (u64)pin, out, pout, MIN(len, MAX_RW_COUNT));
    if (r > 0) {
        if (in_addr) *(i64 *)in_addr = pin + r;
        else in->offset = (u64)(pin + r);
        if (out_addr) *(i64 *)out_addr = pout + r;
        else out->offset = (u64)(pout + r);
    }
    return r;
}

static i64 sys_openat(i64 dirfd, u64 path_addr, u64 flags, u64 mode) {
    PATH_BUF(path);
    int r = copy_string(path_addr, path, PATH_MAX);
    if (r < 0) return r;
    VNODE_REF *dir = NULL;
    if (path[0] != '/' && (r = at_dir(dirfd, &dir)) < 0) return r;
    struct file *f;
    r = vfs_open(path, dir, (u32)flags & ~(u32)O_CLOEXEC, (u32)mode, &f);
    if (r < 0) return r;
    r = install(f, 0, flags & O_CLOEXEC);
    if (r < 0) file_put(f);
    return r;
}

static i64 sys_close(u64 fd) {
    struct file *f = fd < PROCESS_MAX_FDS ? replace_file(fd, NULL, false) : NULL;
    if (!f) return -EBADF;
    file_put(f);   /* the descriptor's reference: the file stays while another thread's call uses it */
    return 0;
}

static void to_linux_stat(const struct vnode_stat *s, struct linux_stat *out) {
    memset(out, 0, sizeof *out);
    out->st_dev = s->dev;
    out->st_ino = s->ino;
    out->st_nlink = s->links;
    out->st_mode = s->mode;
    out->st_rdev = s->rdev;
    out->st_size = (i64)s->size;
    out->st_blksize = 4096;
    out->st_blocks = (i64)s->blocks;
    out->st_uid = s->uid;
    out->st_gid = s->gid;
    out->st_atime = (i64)(s->atime / NS_PER_SEC), out->st_atime_nsec = (i64)(s->atime % NS_PER_SEC);
    out->st_mtime = (i64)(s->mtime / NS_PER_SEC), out->st_mtime_nsec = (i64)(s->mtime % NS_PER_SEC);
    out->st_ctime = (i64)(s->ctime / NS_PER_SEC), out->st_ctime_nsec = (i64)(s->ctime % NS_PER_SEC);
}

static i64 sys_fstat(u64 fd, u64 buf) {
    FILE_REF *f = get_file(fd);
    if (!f) return -EBADF;
    if (!user_ok(buf, sizeof(struct linux_stat), true)) return -EFAULT;
    struct vnode_stat s;
    int r = f->vn->ops->stat ? f->vn->ops->stat(f->vn, &s) : -EINVAL;
    if (r < 0) return r;
    to_linux_stat(&s, (struct linux_stat *)buf);
    return 0;
}

static i64 sys_fstatat(i64 dirfd, u64 path_addr, u64 buf, u64 flags) {
    PATH_BUF(path);
    int r = copy_string(path_addr, path, PATH_MAX);
    if (r < 0) return r;
    if (!path[0]) {
        if (!(flags & AT_EMPTY_PATH)) return -ENOENT;
        if (dirfd == AT_FDCWD) return -EBADF;
        return sys_fstat((u64)dirfd, buf);
    }
    if (!user_ok(buf, sizeof(struct linux_stat), true)) return -EFAULT;
    VNODE_REF *dir = NULL;
    if (path[0] != '/' && (r = at_dir(dirfd, &dir)) < 0) return r;
    struct vnode_stat s;
    r = (flags & AT_SYMLINK_NOFOLLOW) ? vfs_lstat(path, dir, &s) : vfs_stat(path, dir, &s);
    if (r < 0) return r;
    to_linux_stat(&s, (struct linux_stat *)buf);
    return 0;
}

/* access(): mode 0 = exists, else R_OK 4 | W_OK 2 | X_OK 1; real ids unless AT_EACCESS */
static i64 sys_faccessat(i64 dirfd, u64 path_addr, u64 mode, u64 flags) {
    PATH_BUF(path);
    if (mode & ~7ULL) return -EINVAL;
    int r = copy_string(path_addr, path, PATH_MAX);
    if (r < 0) return r;
    VNODE_REF *dir = NULL;
    if (path[0] != '/' && (r = at_dir(dirfd, &dir)) < 0) return r;
    return vfs_access(path, dir, (int)mode, !(flags & 0x200 /* AT_EACCESS */));
}

static i64 sys_readlinkat(i64 dirfd, u64 path_addr, u64 buf, i64 size) {
    PATH_BUF(path);
    if (size <= 0) return -EINVAL;
    int r = copy_string(path_addr, path, PATH_MAX);
    if (r < 0) return r;
    VNODE_REF *dir = NULL;
    if (path[0] != '/' && (r = at_dir(dirfd, &dir)) < 0) return r;
    if (!user_ok(buf, (u64)size, true)) return -EFAULT;
    char *target = kmalloc(PATH_MAX);
    if (!target) return -ENOMEM;
    r = vfs_readlink(path, dir, target, PATH_MAX);
    if (r > 0) {   /* no terminating zero, as POSIX says */
        r = (int)MIN((i64)r, size);
        memcpy((void *)buf, target, (u64)r);
    }
    kfree(target);
    return r;
}

static i64 sys_symlinkat(u64 target_addr, i64 dirfd, u64 path_addr) {
    PATH_BUF(target);
    PATH_BUF(path);
    int r = copy_string(target_addr, target, PATH_MAX);
    if (r == 0) r = copy_string(path_addr, path, PATH_MAX);
    VNODE_REF *dir = NULL;
    if (r == 0 && path[0] != '/') r = at_dir(dirfd, &dir);
    if (r == 0) r = vfs_symlink(target, path, dir);
    return r;
}

static i64 sys_linkat(i64 olddir, u64 old_addr, i64 newdir, u64 new_addr, u64 flags) {
    if (flags & ~(u64)(AT_SYMLINK_FOLLOW | AT_EMPTY_PATH)) return -EINVAL;
    PATH_BUF(a);
    PATH_BUF(b);
    int r = copy_string(old_addr, a, PATH_MAX);
    if (r < 0) return r;
    r = copy_string(new_addr, b, PATH_MAX);
    if (r < 0) return r;
    VNODE_REF *da = NULL, *db = NULL;
    if (a[0] != '/' && (r = at_dir(olddir, &da)) < 0) return r;
    if (b[0] != '/' && (r = at_dir(newdir, &db)) < 0) return r;
    return vfs_link(a, da, b, db, flags & AT_SYMLINK_FOLLOW);
}

static i64 sys_lseek(u64 fd, i64 offset, u64 whence) {
    FILE_REF *f = get_file(fd);
    if (!f) return -EBADF;
    if (f->vn->type == VN_CHARDEV && !f->vn->ops->ioctl) {
        /* /dev/null and /dev/zero (the devices with no ioctl; the console has one): Linux's
           null_lseek sets the offset to 0 and succeeds, so open("/dev/null", "r+") makes a seekable
           buffered file (test_subprocess *_are_single_inout_fd) */
        if (whence > 4) return -EINVAL;   /* past SEEK_HOLE, as lseek(2) checks first */
        f->offset = 0;
        return 0;
    }
    if (f->vn->type != VN_FILE && f->vn->type != VN_DIR) return -ESPIPE;
    if (whence > 2) return -EINVAL;
    file_pos_lock(f);   /* SEEK_CUR between two reads of another thread moves from where they left it (6.4) */
    i64 base = 0, r = 0;
    if (whence == 1) base = (i64)f->offset;
    else if (whence == 2) {
        struct vnode_stat s;
        r = f->vn->ops->stat(f->vn, &s);
        base = (i64)s.size;
    }
    if (r == 0 && base + offset < 0) r = -EINVAL;
    if (r == 0) r = (i64)(f->offset = (u64)(base + offset));
    file_pos_unlock(f);
    return r;
}

static i64 sys_ioctl(u64 fd, u64 request, u64 arg) {
    FILE_REF *f = get_file(fd);
    if (!f) return -EBADF;
    request = (u32)request;   /* an unsigned int in Linux; musl passes the read-direction ones sign-extended */
    if (request == 0x5421) {   /* FIONBIO: works on any file, like fcntl(F_SETFL, O_NONBLOCK) */
        if (!user_ok(arg, 4, false)) return -EFAULT;
        f->flags = *(const int *)arg ? f->flags | O_NONBLOCK : f->flags & ~(u32)O_NONBLOCK;
        return 0;
    }
    if (!f->vn->ops->ioctl) return -ENOTTY;
    if (request == TIOCGWINSZ && !user_ok(arg, 8, true)) return -EFAULT;
    if (request == 0x5401 && !user_ok(arg, 36, true)) return -EFAULT;                        /* TCGETS */
    if (request >= 0x5402 && request <= 0x5404 && !user_ok(arg, 36, false)) return -EFAULT;  /* TCSETS* */
    if ((request == 0x541B || request == 0x5411) && !user_ok(arg, 4, true)) return -EFAULT;  /* FIONREAD, TIOCOUTQ */
    if ((request == 0x540F || request == 0x5429) && !user_ok(arg, 4, true)) return -EFAULT;   /* TIOCGPGRP, TIOCGSID */
    if (request == 0x5410 && !user_ok(arg, 4, false)) return -EFAULT;                        /* TIOCSPGRP */
    if (request == 0x4B3B && !user_ok(arg, 4, true)) return -EFAULT;                         /* KDGETMODE */
    if (request == TIOC_KEYMAP_SET && !user_ok(arg, KEYMAP_NAME_MAX, false)) return -EFAULT;
    if (request == TIOC_KEYMAP_GET && !user_ok(arg, KEYMAP_NAME_MAX, true)) return -EFAULT;
    if (request == TIOC_KEYMAP_LIST && !user_ok(arg, KEYMAP_LIST_MAX, true)) return -EFAULT;
    return f->vn->ops->ioctl(f->vn, request, arg);
}

static i64 sys_pipe2(u64 fds_addr, u64 flags) {
    if (flags & ~(u64)(O_CLOEXEC | O_NONBLOCK)) return -EINVAL;
    if (!user_ok(fds_addr, 8, true)) return -EFAULT;
    struct file *r, *w;
    int e = pipe_create(&r, &w);
    if (e < 0) return e;
    if (flags & O_NONBLOCK) {   /* both ends (test_posix test_pipe2) */
        r->flags |= O_NONBLOCK;
        w->flags |= O_NONBLOCK;
    }
    return install_pair(r, w, flags & O_CLOEXEC, fds_addr);
}

/* ---- sockets (AF_UNIX only: kernel/net/unix.c) ------------------------------------ */

/* The socket file of fd, referenced: -EBADF, or -ENOTSOCK for another file */
static int get_sock(u64 fd, struct file **out) {
    struct file *f = get_file(fd);
    if (!f) return -EBADF;
    if (f->vn->type != VN_SOCKET) {
        file_put(f);
        return -ENOTSOCK;
    }
    *out = f;
    return 0;
}

/* A socket address from the user (move_addr_to_kernel): at most a sockaddr_storage, else -EINVAL.
   The length is an int in Linux: only its low 32 bits count, for the check and for the copy. */
static int get_sockaddr(u64 addr, u64 len, struct sock_addr *out) {
    u32 n = (u32)len;
    if (n > SOCKADDR_MAX) return -EINVAL;
    memset(out, 0, sizeof *out);
    out->len = n;
    if (n && !user_ok(addr, n, false)) return -EFAULT;
    memcpy(out->data, (const void *)addr, n);
    return 0;
}

/* Where an address goes back to the user (move_addr_to_user): *len_addr, read first, must not be
   negative; at most that many bytes are copied, and *len_addr gets the address's full length. */
static int check_addr_out(u64 addr, u64 len_addr, int *len) {
    if (!user_ok(len_addr, 4, true)) return -EFAULT;
    *len = *(const int *)len_addr;
    if (*len < 0) return -EINVAL;
    if (*len && !user_ok(addr, (u64)*len, true)) return -EFAULT;
    return 0;
}

static void put_addr(u64 addr, u64 len_addr, int len, const struct sock_addr *a) {
    memcpy((void *)addr, a->data, MIN((u64)len, (u64)a->len));
    *(int *)len_addr = (int)a->len;
}

/* socket() and socketpair(): the flags, then the family (only AF_UNIX: EAFNOSUPPORT), then the type
   (past SOCK_PACKET: EINVAL) and the protocol (0 or PF_UNIX), in Linux's order */
static int sock_type(u64 domain, u64 type, u64 protocol) {
    if (type & ~(u64)(SOCK_TYPE_MASK | SOCK_CLOEXEC | SOCK_NONBLOCK)) return -EINVAL;
    if (domain != AF_UNIX) return -EAFNOSUPPORT;
    if ((type & SOCK_TYPE_MASK) >= SOCK_MAX) return -EINVAL;
    if (protocol != 0 && protocol != AF_UNIX) return -EPROTONOSUPPORT;
    return (int)(type & SOCK_TYPE_MASK);
}

static i64 sys_socket(u64 domain, u64 type, u64 protocol) {
    int t = sock_type(domain, type, protocol);
    if (t < 0) return t;
    struct file *f;
    int e = unix_socket(t, &f);
    if (e < 0) return e;
    if (type & SOCK_NONBLOCK) f->flags |= O_NONBLOCK;
    int fd = install(f, 0, type & SOCK_CLOEXEC);
    if (fd < 0) file_put(f);
    return fd;
}

/* socketpair(AF_UNIX, SOCK_STREAM [| SOCK_NONBLOCK | SOCK_CLOEXEC], 0, fds) */
static i64 sys_socketpair(u64 domain, u64 type, u64 protocol, u64 fds_addr) {
    int t = sock_type(domain, type, protocol);
    if (t < 0) return t;
    if (!user_ok(fds_addr, 8, true)) return -EFAULT;
    struct file *x, *y;
    int e = unix_socketpair(t, &x, &y);
    if (e < 0) return e;
    if (type & SOCK_NONBLOCK) {
        x->flags |= O_NONBLOCK;
        y->flags |= O_NONBLOCK;
    }
    return install_pair(x, y, type & SOCK_CLOEXEC, fds_addr);
}

static i64 sys_bind(u64 fd, u64 addr, u64 len) {
    FILE_REF *f = NULL;
    struct sock_addr a;
    int e = get_sock(fd, &f);
    if (!e) e = get_sockaddr(addr, len, &a);
    return e ? e : unix_bind(f, &a);
}

static i64 sys_connect(u64 fd, u64 addr, u64 len) {
    FILE_REF *f = NULL;
    struct sock_addr a;
    int e = get_sock(fd, &f);
    if (!e) e = get_sockaddr(addr, len, &a);
    return e ? e : unix_connect(f, &a);
}

static i64 sys_listen(u64 fd, u64 backlog) {
    FILE_REF *f = NULL;
    int e = get_sock(fd, &f);
    return e ? e : unix_listen(f, (int)backlog);
}

static i64 sys_shutdown(u64 fd, u64 how) {
    FILE_REF *f = NULL;
    int e = get_sock(fd, &f);
    return e ? e : unix_shutdown(f, (int)how);
}

static bool free_descriptor(void) {
    struct process *p = self();
    u64 fl = spin_lock(&p->files_lock);
    int i = 0;
    while (i < PROCESS_MAX_FDS && p->fds[i]) i++;
    spin_unlock(&p->files_lock, fl);
    return i < PROCESS_MAX_FDS;
}

/* accept/accept4: the new socket gets SOCK_NONBLOCK and SOCK_CLOEXEC from flags; addr (if given)
   the client's address. With no free descriptor the call fails before taking a connection. */
static i64 sys_accept4(u64 fd, u64 addr, u64 len_addr, u64 flags) {
    if (flags & ~(u64)(SOCK_CLOEXEC | SOCK_NONBLOCK)) return -EINVAL;
    FILE_REF *f = NULL;
    int e = get_sock(fd, &f);
    if (e) return e;
    int len = 0;
    if (addr && (e = check_addr_out(addr, len_addr, &len))) return e;
    if (!free_descriptor()) return -EMFILE;
    struct file *nf;
    struct sock_addr peer;
    e = unix_accept(f, &nf, &peer);
    if (e) return e;
    if (flags & SOCK_NONBLOCK) nf->flags |= O_NONBLOCK;
    int r = install(nf, 0, flags & SOCK_CLOEXEC);
    if (r < 0) {
        file_put(nf);
        return r;
    }
    if (addr) put_addr(addr, len_addr, len, &peer);
    return r;
}

/* sendto/recvfrom with the flags MSG_DONTWAIT, MSG_NOSIGNAL, MSG_PEEK, MSG_TRUNC and MSG_WAITALL
   (MSG_OOB: EOPNOTSUPP). A stream socket takes no address (sendto with one: EISCONN when connected,
   EOPNOTSUPP otherwise); recvfrom reports the sender's address (length 0 if unnamed). */
static i64 sys_sendrecv(u64 fd, u64 buf, u64 len, u64 flags, u64 addr, u64 addrlen, bool send) {
    FILE_REF *f = NULL;
    int e = get_sock(fd, &f);
    if (e) return e;
    int alen = 0;
    bool want_addr = !send && addr && addrlen;
    if (want_addr && (e = check_addr_out(addr, addrlen, &alen))) return e;
    struct sock_addr from;
    bool to = send && addr && (u32)addrlen;   /* an int length 0 is no address (Linux: msg_namelen 0) */
    if (to && (e = get_sockaddr(addr, addrlen, &from))) return e;
    if (!user_ok(buf, len, !send)) return -EFAULT;
    if (send) return unix_send(f, (const void *)buf, len, (int)flags, to ? &from : NULL);
    i64 r = unix_recv(f, (void *)buf, len, (int)flags, &from);
    if (r >= 0 && want_addr) put_addr(addr, addrlen, alen, &from);
    return r;
}

/* getsockname/getpeername: the bound name (a path, an abstract name), or for an unnamed socket the
   family alone (length 2, as Linux); getpeername without a peer: ENOTCONN */
static i64 sys_getname(u64 fd, u64 addr, u64 len_addr, bool peer) {
    FILE_REF *f = NULL;
    int e = get_sock(fd, &f);
    if (e) return e;
    int len;
    if ((e = check_addr_out(addr, len_addr, &len))) return e;
    struct sock_addr a;
    e = unix_getname(f, peer, &a);
    if (e) return e;
    put_addr(addr, len_addr, len, &a);
    return 0;
}

/* ---- sendmsg/recvmsg, sendmmsg/recvmmsg, socket options ---- */

struct msghdr_k {   /* struct msghdr */
    u64 name;
    i32 namelen;
    u32 pad;
    u64 iov, iovlen, control, controllen;
    i32 flags;
    u32 pad2;
};

struct cmsghdr_k {   /* struct cmsghdr, followed by its data */
    u64 len;
    i32 level, type;
};

#define CMSG_HDR 16
#define CMSG_ALIGN(n) (((n) + 7) & ~(u64)7)
#define OPTMEM_MAX 20480       /* net.core.optmem_max: a bigger control buffer is ENOBUFS */
#define MMSG_SIZE 64           /* struct mmsghdr: a msghdr, then msg_len */

/* A msghdr from the user (copy_msghdr_from_user, import_iovec): the name length negative -EINVAL
   (cut to a sockaddr_storage); more than UIO_MAXIOV buffers -EMSGSIZE, a negative length -EINVAL,
   the total cut to MAX_RW_COUNT; every buffer checked for reading (send) or writing (recv). */
static int get_msg(u64 addr, bool recv, struct msghdr_k *mh, struct uvec **iov, u64 *total) {
    *iov = NULL;
    *total = 0;
    if (!user_ok(addr, sizeof *mh, recv)) return -EFAULT;
    memcpy(mh, (const void *)addr, sizeof *mh);
    if (mh->namelen < 0) return -EINVAL;
    if (!mh->name) mh->namelen = 0;
    if (mh->namelen > SOCKADDR_MAX) mh->namelen = SOCKADDR_MAX;
    if (mh->iovlen > UIO_MAXIOV) return -EMSGSIZE;
    if (!mh->iovlen) return 0;
    if (!user_ok(mh->iov, mh->iovlen * sizeof(struct uvec), false)) return -EFAULT;
    struct uvec *v = kmalloc(mh->iovlen * sizeof *v);
    if (!v) return -ENOMEM;
    memcpy(v, (const void *)mh->iov, mh->iovlen * sizeof *v);
    u64 t = 0;
    for (u64 i = 0; i < mh->iovlen; i++) {
        int e = (i64)v[i].len < 0 ? -EINVAL : 0;
        if (!e) v[i].len = MIN(v[i].len, MAX_RW_COUNT - t);
        if (!e && v[i].len && !user_ok(v[i].base, v[i].len, recv)) e = -EFAULT;
        if (e) {
            kfree(v);
            return e;
        }
        t += v[i].len;
    }
    *iov = v;
    *total = t;
    return 0;
}

/* sendmsg's control messages (__scm_send), SOL_SOCKET ones (others are skipped): SCM_RIGHTS (at
   most SCM_MAX_FD descriptors in all, else -EINVAL; a bad one -EBADF), SCM_CREDENTIALS (an
   unprivileged sender may give only its own pid and one of its uids and gids, else -EPERM); another
   type, or a header that does not fit, -EINVAL. */
static int scm_send(const u8 *ctl, u64 clen, struct unix_msg *um) {
    for (u64 off = 0; off + CMSG_HDR <= clen;) {
        struct cmsghdr_k h;
        memcpy(&h, ctl + off, sizeof h);
        if (h.len < CMSG_HDR || h.len > clen - off) return -EINVAL;
        const u8 *d = ctl + off + CMSG_HDR;
        u64 dlen = h.len - CMSG_HDR;
        off += CMSG_ALIGN(h.len);
        if (h.level != SOL_SOCKET) continue;
        if (h.type == SCM_RIGHTS) {
            u64 n = dlen / 4;
            if (!n) continue;
            if (um->nfds + n > SCM_MAX_FD) return -EINVAL;
            if (!um->fds && !(um->fds = kmalloc(SCM_MAX_FD * sizeof *um->fds))) return -ENOMEM;
            for (u64 i = 0; i < n; i++) {
                i32 fd;
                memcpy(&fd, d + 4 * i, 4);
                struct file *f = fd < 0 ? NULL : get_file((u64)fd);
                if (!f) return -EBADF;
                um->fds[um->nfds++] = f;   /* the message takes over the reference */
            }
        } else if (h.type == SCM_CREDENTIALS) {
            if (dlen != 12) return -EINVAL;
            i32 u[3];
            memcpy(u, d, sizeof u);
            const struct cred *c = cred_current();
            u32 uid = (u32)u[1], gid = (u32)u[2];
            bool ok = (i64)u[0] == (i64)self()->pid && (uid == c->uid || uid == c->euid || uid == c->suid) &&
                      (gid == c->gid || gid == c->egid || gid == c->sgid);
            if (!ok && c->euid != 0) return -EPERM;
            um->creds = true;
            um->cred = (struct sock_cred){.pid = (u64)(u32)u[0], .uid = uid, .gid = gid};
        } else return -EINVAL;
    }
    return 0;
}

static i64 do_sendmsg(struct file *f, u64 addr, u64 flags) {
    struct msghdr_k mh;
    struct uvec *iov;
    struct unix_msg um = {0};
    int e = get_msg(addr, false, &mh, &iov, &um.len);
    um.iov = iov;
    um.iovcnt = (u32)mh.iovlen;
    struct sock_addr to;
    u8 *ctl = NULL;
    if (!e && mh.namelen) e = get_sockaddr(mh.name, (u64)mh.namelen, &to);
    if (!e && mh.controllen) {
        if (mh.controllen > OPTMEM_MAX) e = -ENOBUFS;
        else if (!user_ok(mh.control, mh.controllen, false)) e = -EFAULT;
        else if (!(ctl = kmalloc(mh.controllen))) e = -ENOMEM;
        else {
            memcpy(ctl, (const void *)mh.control, mh.controllen);
            e = scm_send(ctl, mh.controllen, &um);
        }
    }
    if (!e && um.nfds && um.nfds < SCM_MAX_FD) {   /* the queued array holds only the descriptors sent */
        struct file **fit = kmalloc(um.nfds * sizeof *fit);
        if (fit) {
            memcpy(fit, um.fds, um.nfds * sizeof *fit);
            kfree(um.fds);
            um.fds = fit;
        }
    }
    i64 r = e ? e : unix_sendmsg(f, &um, (int)flags, mh.namelen ? &to : NULL);
    unix_put_fds(um.fds, um.nfds);
    kfree(ctl);
    kfree(iov);
    return r;
}

/* recvmsg's control buffer (put_cmsg, scm_detach_fds): what does not fit sets MSG_CTRUNC */
struct cmsg_out {
    u64 p, left;
    int flags;
};

static void put_cmsg(struct cmsg_out *o, int type, const void *data, u64 len) {
    if (o->left < CMSG_HDR) {
        o->flags |= MSG_CTRUNC;
        return;
    }
    u64 cl = CMSG_HDR + len;
    if (o->left < cl) {
        o->flags |= MSG_CTRUNC;
        cl = o->left;
    }
    struct cmsghdr_k h = {cl, SOL_SOCKET, type};
    memcpy((void *)o->p, &h, sizeof h);
    memcpy((void *)(o->p + CMSG_HDR), data, cl - CMSG_HDR);
    u64 adv = MIN(CMSG_ALIGN(CMSG_HDR + len), o->left);
    o->p += adv;
    o->left -= adv;
}

/* The descriptors received: installed as far as the buffer has room (and there are free
   descriptors), the rest closed */
static void put_fds(struct cmsg_out *o, struct unix_msg *um, bool cloexec) {
    u64 max = o->left > CMSG_HDR ? (o->left - CMSG_HDR) / 4 : 0;
    u32 i = 0;
    for (; i < um->nfds && i < max; i++) {
        int fd = install(um->fds[i], 0, cloexec);
        if (fd < 0) break;
        memcpy((void *)(o->p + CMSG_HDR + 4 * i), &fd, 4);
    }
    if (i) {
        struct cmsghdr_k h = {CMSG_HDR + 4 * (u64)i, SOL_SOCKET, SCM_RIGHTS};
        memcpy((void *)o->p, &h, sizeof h);
        u64 adv = MIN(CMSG_ALIGN(CMSG_HDR + 4 * (u64)i), o->left);
        o->p += adv;
        o->left -= adv;
    }
    if (i < um->nfds) o->flags |= MSG_CTRUNC;
    for (u32 j = i; j < um->nfds; j++) file_put(um->fds[j]);
    kfree(um->fds);
    um->fds = NULL;
    um->nfds = 0;
}

/* recvmsg: the data scattered over the buffers; msg_name gets the sender's address (msg_namelen
   its length, 0 if unnamed), the control buffer SCM_CREDENTIALS (with SO_PASSCRED) and then
   SCM_RIGHTS, msg_controllen what was written, msg_flags MSG_TRUNC and MSG_CTRUNC. */
static i64 do_recvmsg(struct file *f, u64 addr, u64 flags) {
    struct msghdr_k mh;
    struct uvec *iov;
    struct unix_msg um = {0};
    int e = get_msg(addr, true, &mh, &iov, &um.len);
    um.iov = iov;
    um.iovcnt = (u32)mh.iovlen;
    struct cmsg_out o = {mh.control, mh.control ? mh.controllen : 0, 0};
    if (!e && mh.namelen && !user_ok(mh.name, (u64)mh.namelen, true)) e = -EFAULT;
    if (!e && o.left && !user_ok(o.p, o.left, true)) e = -EFAULT;
    struct sock_addr from;
    i64 r = e ? e : unix_recvmsg(f, &um, (int)flags, &from);
    kfree(iov);
    if (r < 0) {
        unix_put_fds(um.fds, um.nfds);
        return r;
    }
    o.flags = um.flags_out;
    if (um.creds) {
        i32 u[3] = {(i32)um.cred.pid, (i32)um.cred.uid, (i32)um.cred.gid};
        put_cmsg(&o, SCM_CREDENTIALS, u, sizeof u);
    }
    if (um.nfds) put_fds(&o, &um, flags & MSG_CMSG_CLOEXEC);
    struct msghdr_k *u = (struct msghdr_k *)addr;
    if (mh.name) {
        memcpy((void *)mh.name, from.data, MIN((u64)mh.namelen, (u64)from.len));
        u->namelen = (i32)from.len;
    }
    u->controllen = o.p - mh.control;
    u->flags = o.flags;
    return r;
}

static i64 sys_msg(u64 fd, u64 addr, u64 flags, bool send) {
    FILE_REF *f = NULL;
    int e = get_sock(fd, &f);
    if (e) return e;
    return send ? do_sendmsg(f, addr, flags) : do_recvmsg(f, addr, flags);
}

/* sendmmsg/recvmmsg: sendmsg/recvmsg on each of up to UIO_MAXIOV messages, msg_len set; the
   number done, or the first one's error. recvmmsg: MSG_WAITFORONE stops waiting after the first;
   the timeout (EINVAL if invalid) is looked at after each message, as Linux, and gets the time left. */
static i64 sys_mmsg(u64 fd, u64 vec, u64 vlen, u64 flags, u64 timeout, bool send) {
    FILE_REF *f = NULL;
    int e = get_sock(fd, &f);
    if (e) return e;
    u64 deadline = 0;
    if (timeout) {
        if (!user_ok(timeout, 16, true)) return -EFAULT;
        i64 ts[2];
        memcpy(ts, (const void *)timeout, sizeof ts);
        if (ts[0] < 0 || ts[1] < 0 || ts[1] >= 1000000000) return -EINVAL;
        u64 sec = MIN((u64)ts[0], (u64)1000000000);
        deadline = time_monotonic_ns() + sec * 1000000000 + (u64)ts[1];
    }
    if (vlen > UIO_MAXIOV) vlen = UIO_MAXIOV;
    u64 i = 0;
    i64 r = 0;
    while (i < vlen) {
        u64 m = vec + i * MMSG_SIZE;
        if (!user_ok(m + 56, 4, true)) {
            r = -EFAULT;
            break;
        }
        r = send ? do_sendmsg(f, m, flags) : do_recvmsg(f, m, flags);
        if (r < 0) break;
        *(u32 *)(m + 56) = (u32)r;
        i++;
        if (flags & MSG_WAITFORONE) flags |= MSG_DONTWAIT;
        if (deadline && time_monotonic_ns() >= deadline) break;
    }
    if (deadline) {
        u64 now = time_monotonic_ns(), left = deadline > now ? deadline - now : 0;
        i64 ts[2] = {(i64)(left / 1000000000), (i64)(left % 1000000000)};
        memcpy((void *)timeout, ts, sizeof ts);
    }
    return i ? (i64)i : r;
}

/* getsockopt: *optlen (read first, negative EINVAL) gets the length written, at most the value's */
static i64 sys_getsockopt(u64 fd, u64 level, u64 name, u64 val, u64 len_addr) {
    FILE_REF *f = NULL;
    int e = get_sock(fd, &f);
    if (e) return e;
    if (!user_ok(len_addr, 4, true)) return -EFAULT;
    int len = *(const int *)len_addr;
    if (len < 0) return -EINVAL;
    u8 buf[16];
    int vlen;
    if ((e = unix_getsockopt(f, (int)level, (int)name, buf, &vlen))) return e;
    if (len > vlen) len = vlen;
    if (len && !user_ok(val, (u64)len, true)) return -EFAULT;
    memcpy((void *)val, buf, (u64)len);
    *(int *)len_addr = len;
    return 0;
}

/* setsockopt: optlen negative or shorter than an int EINVAL, an unreadable value EFAULT */
static i64 sys_setsockopt(u64 fd, u64 level, u64 name, u64 val, u64 len) {
    FILE_REF *f = NULL;
    int e = get_sock(fd, &f);
    if (e) return e;
    if ((i32)len < 0) return -EINVAL;
    u8 buf[16] = {0};
    u64 n = MIN((u64)(u32)len, sizeof buf);
    if ((int)level == SOL_SOCKET && n >= sizeof(int)) {
        if (!user_ok(val, n, false)) return -EFAULT;
        memcpy(buf, (const void *)val, n);
    }
    return unix_setsockopt(f, (int)level, (int)name, buf, (int)len);
}

static i64 sys_dup(u64 fd, int min_fd, bool cloexec) {
    FILE_REF *f = get_file(fd);
    if (!f) return -EBADF;
    if (min_fd < 0 || min_fd >= PROCESS_MAX_FDS) return -EINVAL;
    file_ref(f);   /* the new descriptor's */
    int r = install(f, min_fd, cloexec);
    if (r < 0) file_put(f);
    return r;
}

static i64 sys_dup3(u64 fd, u64 newfd, u64 flags, bool dup2) {
    FILE_REF *f = get_file(fd);
    if (!f) return -EBADF;
    if (newfd >= PROCESS_MAX_FDS) return -EBADF;
    if (fd == newfd) return dup2 ? (i64)newfd : -EINVAL;
    if (flags & ~(u64)O_CLOEXEC) return -EINVAL;
    file_ref(f);   /* the new descriptor's */
    file_put(replace_file(newfd, f, flags & O_CLOEXEC));
    return (i64)newfd;
}

static i64 sys_fcntl(u64 fd, u64 cmd, u64 arg) {
    FILE_REF *f = get_file(fd);
    if (!f) return -EBADF;
    struct process *p = self();
    switch (cmd) {
    case 0: return sys_dup(fd, (int)arg, false);      /* F_DUPFD */
    case 1030: return sys_dup(fd, (int)arg, true);    /* F_DUPFD_CLOEXEC */
    case 1031: return pipe_size(f->vn, true, (u32)arg);    /* F_SETPIPE_SZ */
    case 1032: return pipe_size(f->vn, false, 0);          /* F_GETPIPE_SZ */
    case 1: return p->fd_flags[fd];                   /* F_GETFD */
    case 2: p->fd_flags[fd] = arg & FD_CLOEXEC; return 0;   /* F_SETFD */
    case 3: return f->flags & (O_ACCMODE | O_APPEND | O_NONBLOCK);   /* F_GETFL */
    case 4: f->flags = (f->flags & ~(u32)(O_APPEND | O_NONBLOCK)) | ((u32)arg & (O_APPEND | O_NONBLOCK)); return 0;
    case 5:                                           /* F_GETLK: nothing is locked */
        if (!user_ok(arg, 2, true)) return -EFAULT;
        *(u16 *)arg = 2;                              /* F_UNLCK */
        return 0;
    case 6:
    case 7: return 0;                                 /* F_SETLK(W): one user, locks always succeed */
    default: return -EINVAL;
    }
}

static i64 sys_ftruncate(u64 fd, i64 size) {
    FILE_REF *f = get_file(fd);
    if (!f) return -EBADF;
    if (size < 0) return -EINVAL;
    if ((f->flags & O_ACCMODE) == O_RDONLY) return -EBADF;
    if (f->vn->type != VN_FILE || !f->vn->ops->truncate) return -EINVAL;
    return vnode_truncate(f->vn, (u64)size);
}

/* truncate(path, size): as ftruncate, on a file named by path (followed), which the caller must be
   allowed to write (Linux: EISDIR for a directory, EACCES without write permission) */
static i64 sys_truncate(u64 path_addr, i64 size) {
    PATH_BUF(path);
    int r = copy_string(path_addr, path, PATH_MAX);
    if (r < 0) return r;
    if (size < 0) return -EINVAL;
    struct vnode *v;
    VNODE_REF *cwd = process_cwd(self());
    r = vfs_lookup(path, cwd, &v);
    if (r < 0) return r;
    if (v->type == VN_DIR) r = -EISDIR;
    else if (v->type != VN_FILE || !v->ops->truncate) r = -EINVAL;
    else r = vfs_permission(v, MAY_WRITE);
    if (r == 0) r = vnode_truncate(v, (u64)size);
    vnode_put(v);
    return r;
}

static i64 do_fsync(struct file *f) {
    struct memobj *obj = vnode_memobj_get(f->vn);   /* shared mappings first */
    if (obj) {
        memobj_sync(obj);
        memobj_put(obj);
    }
    return f->vn->ops->sync ? f->vn->ops->sync(f->vn) : 0;
}

static i64 sys_fsync(u64 fd) {
    FILE_REF *f = get_file(fd);
    return f ? do_fsync(f) : -EBADF;
}

static i64 sys_flock(u64 fd) {   /* one user: a lock always succeeds */
    FILE_REF *f = get_file(fd);
    return f ? 0 : -EBADF;
}

static i64 sys_getdents64(u64 fd, u64 buf, u64 len) {
    FILE_REF *f = get_file(fd);
    if (!f) return -EBADF;
    if (f->vn->type != VN_DIR) return -ENOTDIR;
    if (!user_ok(buf, len, true)) return -EFAULT;
    struct dir_entry *de = kmalloc(sizeof *de);   /* too large for the kernel stack */
    if (!de) return -ENOMEM;
    u64 used = 0;
    for (;;) {
        u64 cookie = f->offset;
        int r = f->vn->ops->readdir(f->vn, &cookie, de);
        if (r < 0) {
            kfree(de);
            return used ? (i64)used : r;
        }
        if (r == 0) break;
        u64 reclen = ALIGN_UP(19 + (u64)de->name_len + 1, 8);
        if (used + reclen > len) {
            if (!used) {
                kfree(de);
                return -EINVAL;   /* buffer too small for one entry */
            }
            break;
        }
        u8 *rec = (u8 *)buf + used;
        *(u64 *)rec = de->ino;
        *(i64 *)(rec + 8) = (i64)cookie;
        *(u16 *)(rec + 16) = (u16)reclen;
        rec[18] = de->type == VN_DIR ? 4 : de->type == VN_CHARDEV ? 2 : de->type == VN_PIPE || de->type == VN_FIFO ? 1
                : de->type == VN_SOCKET ? 12
                : de->type == VN_SYMLINK ? 10 : 8;   /* DT_* */
        memcpy(rec + 19, de->name, de->name_len);
        memset(rec + 19 + de->name_len, 0, reclen - 19 - de->name_len);
        used += reclen;
        f->offset = cookie;
    }
    kfree(de);
    return (i64)used;
}

/* The current directory becomes v (which is referenced). Its path is not kept: getcwd finds it, so a
   directory of any depth can be the current one (stage E7.5; it was a 256-byte copy). */
static i64 set_cwd(struct vnode *v) {
    struct process *p = self();
    int r = v->type != VN_DIR ? -ENOTDIR : vfs_permission(v, MAY_EXEC);
    if (r < 0) {
        vnode_put(v);
        return r;
    }
    u64 fl = spin_lock(&p->files_lock);
    struct vnode *old = p->cwd;
    p->cwd = v;
    spin_unlock(&p->files_lock, fl);
    vnode_put(old);   /* it stays while another thread's call uses it */
    return 0;
}

static i64 sys_chdir(u64 path_addr) {
    PATH_BUF(path);
    int r = copy_string(path_addr, path, PATH_MAX);
    if (r < 0) return r;
    struct vnode *v;
    VNODE_REF *cwd = process_cwd(self());
    r = vfs_lookup(path, cwd, &v);
    return r < 0 ? r : set_cwd(v);
}

/* ---- statfs/fstatfs: struct statfs of Linux x86-64 (120 bytes) ---- */

struct linux_statfs {
    i64 f_type, f_bsize;
    u64 f_blocks, f_bfree, f_bavail, f_files, f_ffree;
    i32 f_fsid[2];
    i64 f_namelen, f_frsize, f_flags, f_spare[4];
};

static i64 statfs_of(struct vnode *v, u64 buf) {
    if (!user_ok(buf, sizeof(struct linux_statfs), true)) return -EFAULT;
    /* without a statfs op (devfs, the console): a memory file system with no blocks, as Linux's
       devtmpfs (TMPFS_MAGIC) */
    struct vnode_statfs s = {.type = 0x01021994, .bsize = 4096, .namelen = NAME_MAX};
    int r = v->ops->statfs ? v->ops->statfs(v, &s) : 0;
    if (r < 0) return r;
    *(struct linux_statfs *)buf = (struct linux_statfs){
        .f_type = (i64)s.type, .f_bsize = (i64)s.bsize, .f_blocks = s.blocks, .f_bfree = s.bfree,
        .f_bavail = s.bavail, .f_files = s.files, .f_ffree = s.ffree, .f_namelen = (i64)s.namelen,
        .f_frsize = (i64)s.bsize, .f_flags = 0x20};   /* ST_VALID, which Linux always sets */
    return 0;
}

static i64 sys_statfs(u64 path_addr, u64 buf) {
    PATH_BUF(path);
    int r = copy_string(path_addr, path, PATH_MAX);
    if (r < 0) return r;
    struct vnode *v;
    VNODE_REF *cwd = process_cwd(self());
    if ((r = vfs_lookup(path, cwd, &v)) < 0) return r;
    i64 res = statfs_of(v, buf);
    vnode_put(v);
    return res;
}

static i64 sys_fstatfs(u64 fd, u64 buf) {
    FILE_REF *f = get_file(fd);
    return f ? statfs_of(f->vn, buf) : -EBADF;
}

static i64 sys_fchdir(u64 fd) {
    FILE_REF *f = get_file(fd);
    if (!f) return -EBADF;
    vnode_ref(f->vn);
    return set_cwd(f->vn);
}

static i64 sys_getcwd(u64 buf, u64 size) {
    char *path = kmalloc(CWD_MAX);
    if (!path) return -ENOMEM;
    VNODE_REF *cwd = process_cwd(self());
    int r = vfs_path_of(cwd, path, CWD_MAX);   /* where the directory is now (it may have moved) */
    u64 n = r < 0 ? 0 : strlen(path) + 1;
    if (r == 0 && size < n) r = -ERANGE;
    if (r == 0 && !user_ok(buf, n, true)) r = -EFAULT;
    if (r == 0) memcpy((void *)buf, path, n);
    kfree(path);
    return r < 0 ? r : (i64)n;
}

/* mkdir(at), rmdir, unlink(at): op 0 = mkdir, 1 = rmdir, 2 = unlink */
static i64 path_call(i64 dirfd, u64 path_addr, int op, u64 mode) {
    PATH_BUF(path);
    int r = copy_string(path_addr, path, PATH_MAX);
    if (r < 0) return r;
    VNODE_REF *dir = NULL;
    if (path[0] != '/' && (r = at_dir(dirfd, &dir)) < 0) return r;
    if (op == 0) return vfs_mkdir(path, dir, (u32)mode);
    return vfs_remove(path, dir, op == 1);
}

/* mknod(at): regular files, named pipes and socket names; no device files (vfs_mknod) */
static i64 sys_mknodat(i64 dirfd, u64 path_addr, u64 mode) {
    PATH_BUF(path);
    int r = copy_string(path_addr, path, PATH_MAX);
    if (r < 0) return r;
    VNODE_REF *dir = NULL;
    if (path[0] != '/' && (r = at_dir(dirfd, &dir)) < 0) return r;
    return vfs_mknod(path, dir, (u32)mode);
}

/* fallocate(fd, mode, offset, len): mode 0 or FALLOC_FL_KEEP_SIZE on a regular file (efs3), in
   Linux's order of checks; punching holes and the other modes are EOPNOTSUPP */
static i64 sys_fallocate(u64 fd, u64 mode, i64 offset, i64 len) {
    FILE_REF *f = get_file(fd);
    if (!f) return -EBADF;
    if (offset < 0 || len <= 0) return -EINVAL;
    if (mode & ~(u64)FALLOC_FL_KEEP_SIZE) return -EOPNOTSUPP;
    if ((f->flags & O_ACCMODE) == O_RDONLY) return -EBADF;
    if (f->vn->type == VN_PIPE) return -ESPIPE;
    if (f->vn->type == VN_DIR) return -EISDIR;
    if (f->vn->type != VN_FILE) return -ENODEV;
    if (offset + len < 0) return -EFBIG;
    if (!f->vn->ops->fallocate) return -EOPNOTSUPP;
    return f->vn->ops->fallocate(f->vn, (int)mode, (u64)offset, (u64)len);
}

static i64 sys_renameat(i64 olddir, u64 old_addr, i64 newdir, u64 new_addr) {
    PATH_BUF(a);
    PATH_BUF(b);
    int r = copy_string(old_addr, a, PATH_MAX);
    if (r < 0) return r;
    r = copy_string(new_addr, b, PATH_MAX);
    if (r < 0) return r;
    VNODE_REF *da = NULL, *db = NULL;
    if (a[0] != '/' && (r = at_dir(olddir, &da)) < 0) return r;
    if (b[0] != '/' && (r = at_dir(newdir, &db)) < 0) return r;
    return vfs_rename2(a, da, b, db);
}

/* ---- poll ------------------------------------------------------------------------------------- */

struct pollfd_k {
    i32 fd;
    i16 events, revents;
};

/* What the entries say now, in `held` (the files poll started with) or, if it is NULL, in the files
   the descriptors name now: sets revents and returns how many are not 0. select skips a descriptor
   closed meanwhile, where poll reports POLLNVAL (as Linux). */
static i64 poll_scan(struct pollfd_k *fds, u64 nfds, struct file **held, bool select) {
    i64 ready = 0;
    for (u64 i = 0; i < nfds; i++) {
        i32 fd = fds[i].fd;
        u32 ev = 0;
        if (held ? held[i] != NULL : fd >= 0) {
            struct file *f = held ? held[i] : get_file((u64)fd);
            ev = f ? file_poll(f) : select ? 0 : POLLNVAL;
            if (!held) file_put(f);
        } else if (fd >= 0) {
            ev = POLLNVAL;
        }
        ev &= (u32)(u16)fds[i].events | POLLERR | POLLHUP | POLLNVAL;   /* these three always count */
        fds[i].revents = (i16)ev;
        if (ev) ready++;
    }
    return ready;
}

/* Waits until one of the files is ready, the time (ms; ~0 = for ever) passes or a signal comes.
 * fds is user memory already checked (poll) or a kernel array (select). As on Linux, the files are
 * referenced until the wait ends: closing a descriptor in another thread neither ends the wait nor
 * closes its file meanwhile; what the descriptors name is looked at again only at the end. */
#define POLL_ON_STACK 16

static i64 poll_wait(struct pollfd_k *fds, u64 nfds, u64 timeout_ms, bool select) {
    struct file *small[POLL_ON_STACK], **held = small;
    if (nfds > POLL_ON_STACK && !(held = kmalloc(nfds * sizeof *held))) return -ENOMEM;
    for (u64 i = 0; i < nfds; i++) held[i] = fds[i].fd < 0 ? NULL : get_file((u64)fds[i].fd);
    u64 deadline = timeout_ms == ~0ULL ? 0 : time_ms() + timeout_ms;
    i64 r;
    for (bool first = true;; first = false) {
        u64 gen = vfs_poll_generation();
        r = poll_scan(fds, nfds, held, select);
        if (r && !first) r = poll_scan(fds, nfds, NULL, select);
        if (r || timeout_ms == 0) break;
        u64 now = time_ms();
        if (deadline && now >= deadline) {
            r = poll_scan(fds, nfds, NULL, select);
            break;
        }
        u64 fl = irq_save();
        int e = 0;
        if (vfs_poll_generation() == gen) e = waitqueue_wait_timeout(vfs_poll_queue(), deadline ? deadline - now : 0);
        irq_restore(fl);
        if (e == -EINTR) {
            r = -EINTR;
            break;
        }
    }
    for (u64 i = 0; i < nfds; i++) file_put(held[i]);
    if (held != small) kfree(held);
    return r;
}

static i64 do_poll(u64 fds_addr, u64 nfds, u64 timeout_ms) {
    if (nfds > PROCESS_MAX_FDS * 4) return -EINVAL;
    if (nfds && !user_ok(fds_addr, nfds * sizeof(struct pollfd_k), true)) return -EFAULT;
    return poll_wait((struct pollfd_k *)fds_addr, nfds, timeout_ms, false);
}

/* A timespec timeout in ms, rounded up (~0 = none). */
static i64 timespec_ms(u64 tsp, u64 *ms) {
    *ms = ~0ULL;
    if (!tsp) return 0;
    if (!user_ok(tsp, sizeof(struct timespec), false)) return -EFAULT;
    struct timespec t = *(const struct timespec *)tsp;
    if (t.tv_sec < 0 || t.tv_nsec < 0 || t.tv_nsec >= 1000000000) return -EINVAL;
    *ms = (u64)t.tv_sec * 1000 + ((u64)t.tv_nsec + 999999) / 1000000;
    return 0;
}

/* ppoll/pselect6: the signal mask given applies only while waiting. */
static i64 mask_begin(u64 sigmask, u64 size, u64 *old) {
    struct thread *t = thread_current();
    *old = t->sigmask;
    if (!sigmask) return 0;
    if (size != 8) return -EINVAL;
    if (!user_ok(sigmask, 8, false)) return -EFAULT;
    t->sigmask = *(const u64 *)sigmask & ~((1ULL << 8) | (1ULL << 18));   /* never SIGKILL/SIGSTOP */
    /* a signal already pending that the new mask lets in must end the wait at once */
    if ((t->sigpending | t->process->sigpending) & ~t->sigmask) t->intr = true;
    return 0;
}

static void mask_end(u64 sigmask, u64 old, i64 r) {
    if (!sigmask) return;
    struct thread *t = thread_current();
    if (r == -EINTR) {   /* a handler must run with the temporary mask: restore at sigreturn */
        t->saved_sigmask = old;
        t->restore_sigmask = true;
    } else {
        t->sigmask = old;
    }
}

static i64 sys_ppoll(u64 fds, u64 nfds, u64 tsp, u64 sigmask, u64 size) {
    u64 ms, old;
    i64 r = timespec_ms(tsp, &ms);
    if (r < 0 || (r = mask_begin(sigmask, size, &old)) < 0) return r;
    r = do_poll(fds, nfds, ms);
    mask_end(sigmask, old, r);
    return r;
}

/* select: the three fd_sets become pollfds, and the answer goes back into them. */
static i64 do_select(u64 nfds, u64 rd, u64 wr, u64 ex, u64 timeout_ms) {
    if ((i64)nfds < 0) return -EINVAL;
    if (nfds > PROCESS_MAX_FDS) nfds = PROCESS_MAX_FDS;   /* no fd can be higher (Linux trims too) */
    u64 bytes = (nfds + 63) / 64 * 8;
    u64 *set[3] = {(u64 *)rd, (u64 *)wr, (u64 *)ex};
    for (int k = 0; k < 3; k++)
        if (set[k] && bytes && !user_ok((u64)set[k], bytes, true)) return -EFAULT;
    static const u16 want[3] = {POLLIN, POLLOUT, POLLPRI};
    struct pollfd_k fds[PROCESS_MAX_FDS];
    u64 n = 0;
    for (u64 fd = 0; fd < nfds; fd++) {
        u16 ev = 0;
        for (int k = 0; k < 3; k++)
            if (set[k] && (set[k][fd / 64] >> (fd % 64) & 1)) ev |= want[k];
        if (!ev) continue;
        fds[n].fd = (i32)fd;
        fds[n].events = (i16)ev;
        fds[n++].revents = 0;
    }
    i64 r = poll_wait(fds, n, timeout_ms, true);
    if (r < 0) return r;
    for (u64 i = 0; i < n; i++)
        if (fds[i].revents & POLLNVAL) return -EBADF;
    for (int k = 0; k < 3; k++)
        if (set[k]) memset(set[k], 0, bytes);
    i64 count = 0;
    for (u64 i = 0; i < n; i++) {
        u16 ev = (u16)fds[i].revents, asked = (u16)fds[i].events;
        bool hit[3] = {(asked & POLLIN) && (ev & (POLLIN | POLLHUP | POLLERR)),
                       (asked & POLLOUT) && (ev & (POLLOUT | POLLERR)),
                       (asked & POLLPRI) && (ev & POLLPRI)};
        for (int k = 0; k < 3; k++)
            if (hit[k]) {
                set[k][fds[i].fd / 64] |= 1ULL << (fds[i].fd % 64);
                count++;
            }
    }
    return count;
}

/* The time left goes back into the timeout, as Linux does. */
static void time_left(u64 start, u64 ms, u64 *sec, u64 *frac, u64 frac_per_ms) {
    u64 used = time_ms() - start, left = used >= ms ? 0 : ms - used;
    *sec = left / 1000;
    *frac = left % 1000 * frac_per_ms;
}

struct timeval_k {
    i64 tv_sec, tv_usec;
};

static i64 sys_select(u64 nfds, u64 rd, u64 wr, u64 ex, u64 tvp) {
    u64 ms = ~0ULL;
    if (tvp) {
        if (!user_ok(tvp, sizeof(struct timeval_k), true)) return -EFAULT;
        struct timeval_k tv = *(const struct timeval_k *)tvp;
        if (tv.tv_sec < 0 || tv.tv_usec < 0 || tv.tv_usec >= 1000000) return -EINVAL;
        ms = (u64)tv.tv_sec * 1000 + ((u64)tv.tv_usec + 999) / 1000;
    }
    u64 start = time_ms();
    i64 r = do_select(nfds, rd, wr, ex, ms);
    if (tvp) {
        struct timeval_k *tv = (struct timeval_k *)tvp;
        time_left(start, ms, (u64 *)&tv->tv_sec, (u64 *)&tv->tv_usec, 1000);
    }
    return r;
}

/* pselect6: the sixth argument points to {const sigset_t *mask; size_t size}. */
static i64 sys_pselect6(u64 nfds, u64 rd, u64 wr, u64 ex, u64 tsp, u64 sig) {
    u64 ms, old, mask = 0, size = 0;
    i64 r = timespec_ms(tsp, &ms);
    if (r < 0) return r;
    if (sig) {
        if (!user_ok(sig, 16, false)) return -EFAULT;
        mask = ((const u64 *)sig)[0];
        size = ((const u64 *)sig)[1];
    }
    if ((r = mask_begin(mask, size, &old)) < 0) return r;
    u64 start = time_ms();
    r = do_select(nfds, rd, wr, ex, ms);
    mask_end(mask, old, r);
    if (tsp && user_ok(tsp, sizeof(struct timespec), true)) {
        struct timespec *ts = (struct timespec *)tsp;
        time_left(start, ms, (u64 *)&ts->tv_sec, (u64 *)&ts->tv_nsec, 1000000);
    }
    return r;
}

/* ---- programs --------------------------------------------------------------------------- */

/* Strings copied from user memory into one kernel buffer (argv and envp of execve/spawn). */
struct str_vec {
    char *buf;
    u64 used;
    const char **ptrs;
    u64 count;
};

static int copy_vec(u64 addr, struct str_vec *v, const char ***out) {
    u64 first = v->count;
    for (u64 i = 0; addr; i++) {
        if (!user_ok(addr + i * 8, 8, false)) return -EFAULT;
        u64 s = ((const u64 *)addr)[i];
        if (!s) break;
        if (v->count >= ARGV_MAX) return -E2BIG;
        int r = copy_string(s, v->buf + v->used, ARGS_BYTES_MAX - v->used);
        if (r < 0) return r == -ENAMETOOLONG ? -E2BIG : r;
        v->ptrs[v->count++] = v->buf + v->used;
        v->used += strlen(v->buf + v->used) + 1;
    }
    v->ptrs[v->count++] = NULL;
    *out = v->ptrs + first;
    return 0;
}

/* execve, execveat (dirfd + path; AT_EMPTY_PATH with "" runs the open file dirfd, AT_SYMLINK_NOFOLLOW
   makes a final link fail with ELOOP) and opaline_spawn (path only) */
static i64 run_program(struct interrupt_frame *f, i64 dirfd, u64 path_addr, u64 argv_addr, u64 envp_addr,
                       u64 at_flags, bool spawn) {
    if (at_flags & ~(u64)(AT_EMPTY_PATH | AT_SYMLINK_NOFOLLOW)) return -EINVAL;
    PATH_BUF(path);
    int r = copy_string(path_addr, path, PATH_MAX);
    if (r < 0) return r;
    struct exec_at at = {.nofollow = at_flags & AT_SYMLINK_NOFOLLOW};
    if (!path[0]) {   /* "" names dirfd itself, with AT_EMPTY_PATH (else ENOENT, as for any empty path) */
        if (!(at_flags & AT_EMPTY_PATH)) return -ENOENT;
        struct file *df = get_file((u64)dirfd);
        if (!df) return -EBADF;
        at.file = df->vn;
        vnode_ref(at.file);
        file_put(df);
        /* AT_EXECFN, as Linux: /dev/fd/N */
        static const char prefix[] = "/dev/fd/";
        memcpy(path, prefix, sizeof prefix - 1);
        char digits[24];
        int n = 0;
        u64 fdn = (u64)dirfd;
        do digits[n++] = (char)('0' + fdn % 10); while ((fdn /= 10));
        u64 at_pos = sizeof prefix - 1;
        while (n) path[at_pos++] = digits[--n];
        path[at_pos] = 0;
    } else if (path[0] != '/' && (r = at_dir(dirfd, &at.dir)) < 0) {
        return r;
    }
    /* both stay referenced until the end: another thread may close dirfd meanwhile */
    struct str_vec v = {kmalloc(ARGS_BYTES_MAX), 0, kmalloc((ARGV_MAX + 2) * sizeof(char *)), 0};
    i64 result = -ENOMEM;
    const char **argv = NULL, **envp = NULL;
    if (v.buf && v.ptrs) {
        result = copy_vec(argv_addr, &v, &argv);
        if (result == 0 && !spawn) result = copy_vec(envp_addr, &v, &envp);
    }
    if (result == 0) {
        if (spawn) {
            int err;
            struct process *child = process_spawn_path(path, argv, self(), (int)envp_addr & SPAWN_FOREGROUND, &err);
            result = child ? (i64)child->pid : err;
            if (child) process_put(child);
        } else {
            result = process_execve(f, path, &at, argv, envp);
        }
    }
    kfree(v.buf);
    kfree(v.ptrs);
    vnode_put(at.file);
    vnode_put(at.dir);
    return result;
}

static i64 sys_wait4(i64 pid, u64 status_addr, u64 options, u64 rusage) {
    if (status_addr && !user_ok(status_addr, 4, true)) return -EFAULT;
    if (rusage && !user_ok(rusage, 144, true)) return -EFAULT;
    int status = 0;
    if (options & ~(u64)(1 | 2 | 8 | 0x40000000 /* __WNOTHREAD */)) return -EINVAL;
    u32 uid;
    struct cpu_usage usage;
    i64 r = process_wait_child(self(), pid, &status, options | WAIT_EXITED, &uid, &usage);
    if (r > 0 && status_addr) *(int *)status_addr = status;
    if (r > 0 && rusage) cputime_rusage((void *)rusage, &usage);   /* the collected child's */
    return r;
}

/* waitid(idtype, id, siginfo, options, rusage): P_ALL 0, P_PID 1, P_PGID 2 (id 0: the caller's group);
   one of WEXITED 4, WSTOPPED 2, WCONTINUED 8 is needed; WNOHANG 1, WNOWAIT. The siginfo_t (128 bytes):
   si_signo SIGCHLD, si_code CLD_*, si_pid, si_uid, si_status; all zero if WNOHANG found nothing.
   rusage: the collected child's CPU time (zeros if none was collected). */
static i64 sys_waitid(u64 idtype, i64 id, u64 info, u64 options, u64 rusage) {
    const u64 allowed = 1 | 2 | 4 | 8 | WAIT_NOWAIT | 0x20000000 /* __WALL */ | 0x40000000 /* __WNOTHREAD */ |
                        0x80000000 /* __WCLONE */;
    if ((options & ~allowed) || !(options & (2 | 4 | 8))) return -EINVAL;
    i64 pid;
    if (idtype == 0) pid = -1;
    else if (idtype == 1) {
        if (id <= 0) return -EINVAL;
        pid = id;
    } else if (idtype == 2) {
        if (id < 0) return -EINVAL;
        pid = id == 0 ? 0 : -id;
    } else {
        return -EINVAL;
    }
    if (info && !user_ok(info, 128, true)) return -EFAULT;
    if (rusage && !user_ok(rusage, 144, true)) return -EFAULT;
    int status = 0;
    u32 uid = 0;
    struct cpu_usage usage;
    i64 r = process_wait_child(self(), pid, &status, options, &uid, &usage);
    if (r < 0) return r;
    if (rusage) cputime_rusage((void *)rusage, &usage);
    if (!info) return 0;
    memset((void *)info, 0, 128);
    if (r == 0) return 0;   /* WNOHANG and nothing to report */
    int code, value;
    if ((status & 0xFF) == 0x7F) code = 5, value = (status >> 8) & 0xFF;          /* CLD_STOPPED */
    else if (status == 0xFFFF) code = 6, value = SIGCONT;                          /* CLD_CONTINUED */
    else if (status & 0x7F) code = status & 0x80 ? 3 : 2, value = status & 0x7F;  /* CLD_DUMPED, CLD_KILLED */
    else code = 1, value = (status >> 8) & 0xFF;                                   /* CLD_EXITED */
    i32 *si = (i32 *)info;
    si[0] = SIGCHLD;
    si[2] = code;
    si[4] = (i32)r;
    si[5] = (i32)uid;
    si[6] = value;
    return 0;
}

/* times(): the CPU time of the process and of the children it collected, in clock ticks (100 per
   second, the AT_CLKTCK given to programs); returns the ticks since boot */
static i64 sys_times(u64 buf) {
    struct process *p = self();
    const u64 div = TIMER_HZ / 100;
    if (buf) {
        if (!user_ok(buf, 32, true)) return -EFAULT;
        i64 *t = (i64 *)buf;
        t[0] = (i64)(p->utime / div);
        t[1] = (i64)(p->stime / div);
        t[2] = (i64)(p->cutime / div);
        t[3] = (i64)(p->cstime / div);
    }
    return (i64)(sched_ticks() / div);
}

/* sched_get_priority_max/min: SCHED_OTHER 0, BATCH 3, IDLE 5 and DEADLINE 6 have only priority 0;
   SCHED_FIFO 1 and SCHED_RR 2 go from 1 to 99 (as Linux) */
static i64 sys_sched_priority(u64 policy, bool max) {
    switch (policy) {
    case 0: case 3: case 5: case 6: return 0;
    case 1: case 2: return max ? 99 : 1;
    default: return -EINVAL;
    }
}

/* sched_setaffinity: there is one CPU, so the mask must contain CPU 0 (Linux: EINVAL for a mask with
   no online CPU); the process stays where it is */
static i64 sys_sched_setaffinity(u64 pid, u64 len, u64 mask) {
    if (pid && !thread_by_tid(pid)) return -ESRCH;
    if (len == 0) return -EINVAL;
    if (!user_ok(mask, 1, false)) return -EFAULT;
    return *(const u8 *)mask & 1 ? 0 : -EINVAL;
}

/* fadvise64(fd, offset, len, advice): a hint, so nothing to do once it is valid (POSIX_FADV_NORMAL 0 ..
   NOREUSE 5); ESPIPE on a pipe, as Linux */
static i64 sys_fadvise64(u64 fd, i64 offset, i64 len, u64 advice) {
    (void)offset;
    FILE_REF *f = get_file(fd);
    if (!f) return -EBADF;
    if (f->vn->type == VN_PIPE) return -ESPIPE;
    if (len < 0 || advice > 5) return -EINVAL;
    return 0;
}

static bool may_signal(struct process *p);

static i64 sys_kill(i64 pid, u64 sig) {
    if (sig >= NSIG) return -EINVAL;
    if (pid == 0) return process_signal_group(self()->pgid, (int)sig, true);   /* the caller's group */
    if (pid < -1) return process_signal_group((u64)-pid, (int)sig, true);
    if (pid == -1) return process_signal_all(self(), (int)sig);
    struct process *p = process_by_pid((u64)pid);
    if (!p) return -ESRCH;
    i64 r = !may_signal(p) ? -EPERM : sig ? signal_send_process(p, (int)sig) : 0;
    process_put(p);
    return r;
}

static i64 sys_tgkill(i64 tgid, i64 tid, u64 sig) {
    if (sig >= NSIG || tid <= 0) return -EINVAL;
    u64 fl = irq_save();   /* a thread has no references: it must not end meanwhile */
    struct thread *t = thread_by_tid((u64)tid);
    i64 r = !t || (tgid > 0 && t->process->pid != (u64)tgid) ? -ESRCH
          : !may_signal(t->process) ? -EPERM
          : sig ? signal_send_thread(t, (int)sig) : 0;
    irq_restore(fl);
    return r;
}

/* reboot(magic1, magic2, cmd): the Linux interface; only root may call it. */
static i64 sys_reboot(u64 magic1, u64 magic2, u64 cmd) {
    if ((u32)magic1 != 0xFEE1DEAD || (u32)magic2 != 672274793) return -EINVAL;
    if (cred_current()->euid != 0) return -EPERM;
    if ((u32)cmd == 0x4321FEDC) system_poweroff();   /* LINUX_REBOOT_CMD_POWER_OFF */
    if ((u32)cmd == 0x01234567) system_reboot();     /* LINUX_REBOOT_CMD_RESTART */
    return -EINVAL;
}

/* ---- memory ----------------------------------------------------------------------------- */

static i64 sys_mmap(u64 addr, u64 len, u64 prot, u64 flags, i64 fd, u64 off) {
    FILE_REF *f = NULL;   /* until mm_map has its own references */
    struct vnode *file = NULL;
    bool may_write = false;
    if (!(flags & MAP_ANONYMOUS)) {
        f = get_file((u64)fd);
        if (!f) return -EBADF;
        if (f->vn->type != VN_FILE && !(f->vn->type == VN_CHARDEV && f->vn->ops->mmap)) return -ENODEV;
        if ((f->flags & O_ACCMODE) == O_WRONLY) return -EACCES;
        bool shared = (flags & MAP_SHARED_VALIDATE) != MAP_PRIVATE;
        if (shared && (prot & PROT_WRITE) && (f->flags & O_ACCMODE) != O_RDWR) return -EACCES;
        file = f->vn;
        may_write = (f->flags & O_ACCMODE) == O_RDWR;
    }
    return mm_map(self()->mm, addr, len, (u32)prot, (u32)flags, file, off, may_write);
}

#define MFD_CLOEXEC       1
#define MFD_ALLOW_SEALING 2   /* accepted; seals are not implemented */

/* memfd_create(name, flags): a file in memory (kernel/fs/memfd.c). The name only shows in /proc on Linux. */
static i64 sys_memfd_create(u64 name_addr, u64 flags) {
    if (flags & ~(u64)(MFD_CLOEXEC | MFD_ALLOW_SEALING)) return -EINVAL;
    char name[250];   /* NAME_MAX - 5 (the "memfd:" prefix) + the zero: Linux's limit */
    int r = copy_string(name_addr, name, sizeof name);
    if (r < 0) return r == -ENAMETOOLONG ? -EINVAL : r;
    struct file *f;
    r = memfd_create_file(&f);
    if (r < 0) return r;
    r = install(f, 0, flags & MFD_CLOEXEC);
    if (r < 0) file_put(f);
    return r;
}

/* ---- time --------------------------------------------------------------------------------- */

/* CLOCK_REALTIME (0) and CLOCK_REALTIME_COARSE (5) are the wall clock; the others count from boot. */
static bool realtime_clock(u64 clock) { return clock == 0 || clock == 5; }

static u64 clock_ns(u64 clock) { return realtime_clock(clock) ? time_realtime_ns() : time_monotonic_ns(); }

/* a CPU-time clock: CLOCK_PROCESS_CPUTIME_ID 2, CLOCK_THREAD_CPUTIME_ID 3 or a negative clockid
   (clock_getcpuclockid, pthread_getcpuclockid: kernel/proc/cputime.c) */
static bool cpu_clock(u64 clock) { return (i32)clock == 2 || (i32)clock == 3 || (i32)clock < 0; }

static i64 sys_clock_gettime(u64 clock, u64 tp) {
    u64 ns = 0;
    int err = cpu_clock(clock) ? cputime_clock((i32)clock, &ns, false) : clock > 7 ? -EINVAL : 0;
    if (err) return err;
    if (!user_ok(tp, sizeof(struct timespec), true)) return -EFAULT;
    if (!cpu_clock(clock)) ns = clock_ns(clock);
    *(struct timespec *)tp = (struct timespec){(i64)(ns / NS_PER_SEC), (i64)(ns % NS_PER_SEC)};
    return 0;
}

static i64 sys_clock_settime(u64 clock, u64 tp) {
    if (clock != 0) return -EINVAL;
    if (cred_current()->euid != 0) return -EPERM;
    if (!user_ok(tp, sizeof(struct timespec), false)) return -EFAULT;
    struct timespec t = *(const struct timespec *)tp;
    if (t.tv_sec < 0 || t.tv_nsec < 0 || t.tv_nsec >= 1000000000) return -EINVAL;
    time_set_realtime_ns((u64)t.tv_sec * NS_PER_SEC + (u64)t.tv_nsec);
    return 0;
}

static i64 sys_clock_nanosleep(u64 clock, u64 flags, u64 req, u64 rem) {
    if (clock > 7) return -EINVAL;
    if (!user_ok(req, sizeof(struct timespec), false)) return -EFAULT;
    if (rem && !user_ok(rem, sizeof(struct timespec), true)) return -EFAULT;
    struct timespec t = *(const struct timespec *)req;
    if (t.tv_sec < 0 || t.tv_nsec < 0 || t.tv_nsec >= 1000000000) return -EINVAL;
    u64 ms = (u64)t.tv_sec * 1000 + ((u64)t.tv_nsec + 999999) / 1000000;
    u64 start = time_ms();
    if (flags & 1) {   /* TIMER_ABSTIME: until that time of the clock */
        u64 now = clock_ns(clock) / 1000000;
        ms = ms > now ? ms - now : 0;
    }
    int r = thread_sleep_intr(ms);
    if (r < 0 && rem && !(flags & 1)) {
        u64 left = ms - MIN(ms, time_ms() - start);
        *(struct timespec *)rem = (struct timespec){(i64)(left / 1000), (i64)(left % 1000) * 1000000};
    }
    return r;
}

/* ---- information ---------------------------------------------------------------------- */

static i64 sys_uname(u64 buf) {
    if (!user_ok(buf, 6 * 65, true)) return -EFAULT;
    static const char *const fields[6] = {"OpalineOS", "opaline", OPALINE_VERSION, "#1 OpalineOS", "x86_64", "(none)"};
    char *out = (char *)buf;
    memset(out, 0, 6 * 65);
    for (int i = 0; i < 6; i++) memcpy(out + i * 65, fields[i], strlen(fields[i]));
    return 0;
}

static i64 sys_prlimit(u64 pid, u64 resource, u64 new_limit, u64 old) {
    (void)new_limit;   /* limits cannot be changed yet */
    if (pid && pid != self()->pid) return -ESRCH;
    if (resource > 15) return -EINVAL;
    if (old) {
        if (!user_ok(old, 16, true)) return -EFAULT;
        u64 v = resource == 3 ? USER_STACK_SIZE : resource == 7 ? PROCESS_MAX_FDS : ~0ULL;   /* STACK, NOFILE */
        ((u64 *)old)[0] = ((u64 *)old)[1] = v;
    }
    return 0;
}

/* sysinfo(): uptime, memory and the number of processes (struct sysinfo of Linux, 112 bytes).
   procs counts threads, as Linux counts tasks (kernel threads included). */
static i64 sys_sysinfo(u64 buf) {
    if (!user_ok(buf, 112, true)) return -EFAULT;
    struct pmm_stats ps;
    pmm_get_stats(&ps);
    u8 *out = (u8 *)buf;
    memset(out, 0, 112);
    *(i64 *)out = (i64)(time_monotonic_ns() / NS_PER_SEC);   /* uptime */
    *(u64 *)(out + 32) = ps.total_pages;                       /* totalram */
    *(u64 *)(out + 40) = ps.free_pages;                        /* freeram */
    u64 tasks = sched_task_count();
    *(u16 *)(out + 80) = (u16)(tasks < 0xFFFF ? tasks : 0xFFFF);   /* procs */
    *(u32 *)(out + 104) = (u32)PAGE_SIZE;                      /* mem_unit: the values count pages */
    return 0;
}

static i64 sys_arch_prctl(u64 code, u64 addr) {
    struct thread *t = thread_current();
    if (code == 0x1002) {   /* ARCH_SET_FS: the thread pointer of the C library */
        if (addr >= USER_TOP) return -EPERM;
        t->fs_base = addr;
        wrmsr(MSR_FS_BASE, addr);
        return 0;
    }
    if (code == 0x1003) {   /* ARCH_GET_FS */
        if (!user_ok(addr, 8, true)) return -EFAULT;
        *(u64 *)addr = t->fs_base;
        return 0;
    }
    return -EINVAL;
}

/* prctl: PR_SET_NAME / PR_GET_NAME, the calling thread's name (16 bytes with the NUL, as Linux's comm) */
#define PR_SET_NAME 15
#define PR_GET_NAME 16

static i64 sys_prctl(u64 option, u64 arg) {
    struct thread *t = thread_current();
    if (option == PR_SET_NAME) {
        char name[16];
        u64 i = 0;
        for (; i < sizeof name - 1; i++) {
            if ((i == 0 || (arg + i) % PAGE_SIZE == 0) && !user_ok(arg + i, 1, false)) return -EFAULT;
            name[i] = ((const char *)arg)[i];
            if (!name[i]) break;
        }
        name[i] = 0;
        memcpy(t->name, name, i + 1);
        return 0;
    }
    if (option == PR_GET_NAME) {
        if (!user_ok(arg, 16, true)) return -EFAULT;
        char *out = (char *)arg;
        memset(out, 0, 16);
        memcpy(out, t->name, MIN(strlen(t->name), (u64)15));
        return 0;
    }
    return -EINVAL;
}

/* membarrier: with one CPU the other threads of the process are switched out, and a switch is a
   full barrier, so the barrier commands only check the registration the expedited private one needs. */
enum {
    MB_GLOBAL = 1, MB_GLOBAL_EXPEDITED = 2, MB_REGISTER_GLOBAL_EXPEDITED = 4, MB_PRIVATE_EXPEDITED = 8,
    MB_REGISTER_PRIVATE_EXPEDITED = 16, MB_GET_REGISTRATIONS = 512,
};

static i64 sys_membarrier(u64 cmd, u64 flags) {
    struct process *p = self();
    if (flags) return -EINVAL;   /* only the rseq commands (not supported) take flags */
    switch (cmd) {
    case 0:   /* MEMBARRIER_CMD_QUERY */
        return MB_GLOBAL | MB_GLOBAL_EXPEDITED | MB_REGISTER_GLOBAL_EXPEDITED | MB_PRIVATE_EXPEDITED |
               MB_REGISTER_PRIVATE_EXPEDITED | MB_GET_REGISTRATIONS;
    case MB_GLOBAL:
    case MB_GLOBAL_EXPEDITED: return 0;
    case MB_REGISTER_GLOBAL_EXPEDITED:
    case MB_REGISTER_PRIVATE_EXPEDITED: p->membarrier |= (u32)cmd; return 0;
    case MB_PRIVATE_EXPEDITED: return p->membarrier & MB_REGISTER_PRIVATE_EXPEDITED ? 0 : -EPERM;
    case MB_GET_REGISTRATIONS: return p->membarrier;
    default: return -EINVAL;
    }
}

static i64 sys_getrandom(u64 buf, u64 len) {
    if (len > 33554431) len = 33554431;
    if (!user_ok(buf, len, true)) return -EFAULT;
    random_bytes((void *)buf, len);
    return (i64)len;
}

/* ---- owners, permissions and times --------------------------------------------------------- */

#define UTIME_NOW  ((1L << 30) - 1)
#define UTIME_OMIT ((1L << 30) - 2)

/*
 * chmod (op 'm', a = mode), chown (op 'o', b = uid, c = gid, -1 keeps) and utimensat
 * (op 't', a = struct timespec[2] or 0) on a path relative to dirfd, or on the open file
 * dirfd itself with AT_EMPTY_PATH and no path.
 */
static i64 sys_attr(i64 dirfd, u64 path_addr, u64 flags, int op, u64 a, u64 b, u64 c) {
    bool nofollow = flags & AT_SYMLINK_NOFOLLOW;
    struct vnode *v;
    int r;
    if (!path_addr && (flags & AT_EMPTY_PATH)) {
        FILE_REF *f = get_file((u64)dirfd);
        if (!f) return -EBADF;
        v = f->vn;
        vnode_ref(v);
    } else {
        PATH_BUF(path);
        r = copy_string(path_addr, path, PATH_MAX);
        if (r < 0) return r;
        if (!path[0] && (flags & AT_EMPTY_PATH)) {   /* "" with AT_EMPTY_PATH: dirfd itself */
            FILE_REF *f = dirfd == AT_FDCWD ? NULL : get_file((u64)dirfd);
            if (dirfd != AT_FDCWD && !f) return -EBADF;
            v = f ? f->vn : process_cwd(self());
            if (f) vnode_ref(v);
        } else {
            VNODE_REF *dir = NULL;
            if (path[0] != '/' && (r = at_dir(dirfd, &dir)) < 0) return r;
            r = nofollow ? vfs_lookup_nofollow(path, dir, &v) : vfs_lookup(path, dir, &v);
            if (r < 0) return r;
        }
    }
    if (op == 'm' && v->type == VN_SYMLINK) {   /* a link has no mode of its own (as Linux) */
        vnode_put(v);
        return -EOPNOTSUPP;
    }
    struct vnode_stat st;
    r = v->ops->stat ? v->ops->stat(v, &st) : -EPERM;
    const struct cred *cr = cred_current();
    bool owner = cr->euid == 0 || cr->euid == st.uid;
    struct vnode_attr attr = {0};
    if (r == 0 && op == 'm') {
        if (!owner) r = -EPERM;
        attr.mask = ATTR_MODE;
        attr.mode = (u32)a & 07777;
        if (cr->euid && !cred_in_group(cr, st.gid)) attr.mode &= ~(u32)S_ISGID;   /* as Linux */
    } else if (r == 0 && op == 'o') {
        u32 uid = (u32)b, gid = (u32)c;
        bool change_uid = uid != (u32)-1 && uid != st.uid, change_gid = gid != (u32)-1 && gid != st.gid;
        if (change_uid && cr->euid) r = -EPERM;   /* only root gives files away */
        if (change_gid && cr->euid && (cr->euid != st.uid || !cred_in_group(cr, gid))) r = -EPERM;
        attr.mask = (change_uid ? ATTR_UID : 0) | (change_gid ? ATTR_GID : 0);
        attr.uid = uid;
        attr.gid = gid;
        if ((st.mode & S_IFMT) == S_IFREG && (st.mode & (S_ISUID | S_ISGID)) && attr.mask) {
            attr.mask |= ATTR_MODE;   /* a new owner does not inherit the set-id bits */
            attr.mode = st.mode & 07777 & ~(u32)(S_ISUID | S_ISGID);
        }
    } else if (r == 0 && op == 't') {
        u64 now = time_realtime_ns();
        struct timespec ts[2] = {{0, UTIME_NOW}, {0, UTIME_NOW}};
        if (a) {
            if (!user_ok(a, sizeof ts, false)) r = -EFAULT;
            else memcpy(ts, (const void *)a, sizeof ts);
        }
        bool only_now = ts[0].tv_nsec == UTIME_NOW && ts[1].tv_nsec == UTIME_NOW;
        for (int i = 0; i < 2 && r == 0; i++) {
            if (ts[i].tv_nsec == UTIME_OMIT) continue;
            if (ts[i].tv_nsec != UTIME_NOW && (ts[i].tv_nsec < 0 || ts[i].tv_nsec >= 1000000000 || ts[i].tv_sec < 0)) {
                r = -EINVAL;
                break;
            }
            u64 t = ts[i].tv_nsec == UTIME_NOW ? now : (u64)ts[i].tv_sec * NS_PER_SEC + (u64)ts[i].tv_nsec;
            attr.mask |= i == 0 ? ATTR_ATIME : ATTR_MTIME;
            if (i == 0) attr.atime = t;
            else attr.mtime = t;
        }
        /* "now" needs write permission; any other time needs ownership */
        if (r == 0 && !owner && (!only_now || vfs_permission(v, MAY_WRITE) < 0)) r = only_now ? -EACCES : -EPERM;
    }
    if (r == 0 && attr.mask) r = vfs_setattr(v, &attr);
    vnode_put(v);
    return r;
}

/* setuid family: root may set anything; others only switch among their real, effective
   and saved ids. -1 keeps an id. */
static bool id_allowed(u32 id, u32 a, u32 b, u32 c) { return id == (u32)-1 || id == a || id == b || id == c; }

static i64 set_ids(bool group, u64 r_in, u64 e_in, u64 s_in) {
    struct cred *c = &self()->cred;
    u32 *real = group ? &c->gid : &c->uid, *eff = group ? &c->egid : &c->euid, *saved = group ? &c->sgid : &c->suid;
    u32 r = (u32)r_in, e = (u32)e_in, s = (u32)s_in;
    if (c->euid != 0 && !(id_allowed(r, *real, *eff, *saved) && id_allowed(e, *real, *eff, *saved) &&
                          id_allowed(s, *real, *eff, *saved)))
        return -EPERM;
    if (r != (u32)-1) *real = r;
    if (e != (u32)-1) *eff = e;
    if (s != (u32)-1) *saved = s;
    return 0;
}

static i64 sys_setid(bool group, u64 id) {   /* setuid / setgid */
    struct cred *c = &self()->cred;
    u32 v = (u32)id;
    if (v == (u32)-1) return -EINVAL;
    if (c->euid == 0) return set_ids(group, v, v, v);
    return set_ids(group, (u64)-1, v, (u64)-1);   /* allowed only if v is the real or saved id */
}

static i64 sys_setreid(bool group, u64 r_in, u64 e_in) {   /* setreuid / setregid */
    struct cred *c = &self()->cred;
    u32 *real = group ? &c->gid : &c->uid, *eff = group ? &c->egid : &c->euid, *saved = group ? &c->sgid : &c->suid;
    u32 r = (u32)r_in, e = (u32)e_in, none = (u32)-1;
    if (c->euid != 0 && ((r != none && r != *real && r != *eff) || !id_allowed(e, *real, *eff, *saved))) return -EPERM;
    u32 old_real = *real;
    if (r != none) *real = r;
    if (e != none) *eff = e;
    if (r != none || (e != none && e != old_real)) *saved = *eff;   /* as Linux */
    return 0;
}

static i64 sys_getresid(bool group, u64 ra, u64 ea, u64 sa) {
    if (!user_ok(ra, 4, true) || !user_ok(ea, 4, true) || !user_ok(sa, 4, true)) return -EFAULT;
    const struct cred *c = &self()->cred;
    *(u32 *)ra = group ? c->gid : c->uid;
    *(u32 *)ea = group ? c->egid : c->euid;
    *(u32 *)sa = group ? c->sgid : c->suid;
    return 0;
}

static i64 sys_groups(bool set, u64 size, u64 list) {
    struct cred *c = &self()->cred;
    if (!set) {
        if (!size) return c->ngroups;
        if (size < c->ngroups) return -EINVAL;
        if (!user_ok(list, c->ngroups * 4, true)) return -EFAULT;
        memcpy((void *)list, c->groups, c->ngroups * 4);
        return c->ngroups;
    }
    if (c->euid) return -EPERM;
    if (size > NGROUPS_MAX) return -EINVAL;
    if (size && !user_ok(list, size * 4, false)) return -EFAULT;
    memcpy(c->groups, (const void *)list, size * 4);
    c->ngroups = (u32)size;
    return 0;
}

/* After a handler ran, Linux never restarts the calls that wait for a signal or for a time
 * (ERESTARTNOHAND, and nanosleep's restart block): they fail with EINTR even with SA_RESTART. */
bool syscall_restartable(u64 nr) {
    switch (nr) {
    case SYS_pause: case SYS_rt_sigsuspend: case SYS_poll: case SYS_ppoll: case SYS_select:
    case SYS_pselect6: case SYS_nanosleep: case SYS_clock_nanosleep: case SYS_rt_sigtimedwait:
        return false;
    default:
        return true;
    }
}

/* May the caller send a signal to p? Root, or the same user (real or effective vs real or saved). */
static bool may_signal(struct process *p) { return cred_may_signal(cred_current(), &p->cred); }

/* An unknown system call is logged once per number per boot (numbers from 1024 on share one entry),
   so the serial log shows what a ported program still needs without flooding the console. */
static void report_unknown(u64 nr, struct process *p) {
    static u64 seen[1024 / 64 + 1];
    u64 slot = nr < 1024 ? nr : 1024;
    u64 bit = 1ULL << (slot % 64);
    if (seen[slot / 64] & bit) return;
    seen[slot / 64] |= bit;
    kprintf("syscall %llu not implemented (process %s)\n", (unsigned long long)nr, p->name);
}

int syscall_dispatch(struct interrupt_frame *f) {
    u64 nr = f->rax;
    f->error = nr;   /* kept for SA_RESTART (signal.c) */
    u64 a = f->rdi, b = f->rsi, c = f->rdx, d = f->r10, e = f->r8, g = f->r9;
    struct thread *t = thread_current();
    struct process *p = t->process;
    i64 r;
    switch (nr) {
    /* files */
    case SYS_read:          r = sys_read(a, b, c); break;
    case SYS_write:         r = sys_write(a, b, c); break;
    case SYS_pread64:       r = sys_pread(a, b, c, (i64)d, false); break;
    case SYS_pwrite64:      r = sys_pread(a, b, c, (i64)d, true); break;
    case SYS_open:          r = sys_openat(AT_FDCWD, a, b, c); break;
    case SYS_openat:        r = sys_openat((i64)a, b, c, d); break;
    case SYS_creat:         r = sys_openat(AT_FDCWD, a, O_CREAT | O_WRONLY | O_TRUNC, b); break;
    case SYS_close:         r = sys_close(a); break;
    case SYS_stat:          r = sys_fstatat(AT_FDCWD, a, b, 0); break;
    case SYS_lstat:         r = sys_fstatat(AT_FDCWD, a, b, AT_SYMLINK_NOFOLLOW); break;
    case SYS_fstat:         r = sys_fstat(a, b); break;
    case SYS_newfstatat:    r = sys_fstatat((i64)a, b, c, d); break;
    case SYS_access:        r = sys_faccessat(AT_FDCWD, a, b, 0); break;
    case SYS_faccessat:     r = sys_faccessat((i64)a, b, c, 0); break;
    case SYS_faccessat2:    r = sys_faccessat((i64)a, b, c, d); break;
    case SYS_readlink:      r = sys_readlinkat(AT_FDCWD, a, b, (i64)c); break;
    case SYS_readlinkat:    r = sys_readlinkat((i64)a, b, c, (i64)d); break;
    case SYS_symlink:       r = sys_symlinkat(a, AT_FDCWD, b); break;
    case SYS_symlinkat:     r = sys_symlinkat(a, (i64)b, c); break;
    case SYS_link:          r = sys_linkat(AT_FDCWD, a, AT_FDCWD, b, 0); break;
    case SYS_linkat:        r = sys_linkat((i64)a, b, (i64)c, d, e); break;
    case SYS_fchdir:        r = sys_fchdir(a); break;
    case SYS_statfs:        r = sys_statfs(a, b); break;
    case SYS_fstatfs:       r = sys_fstatfs(a, b); break;
    case SYS_lseek:         r = sys_lseek(a, (i64)b, c); break;
    case SYS_ioctl:         r = sys_ioctl(a, b, c); break;
    case SYS_readv:         r = sys_rwv(a, b, c, false); break;
    case SYS_writev:        r = sys_rwv(a, b, c, true); break;
    case SYS_pipe:          r = sys_pipe2(a, 0); break;
    case SYS_pipe2:         r = sys_pipe2(a, b); break;
    case SYS_socketpair:    r = sys_socketpair(a, b, c, d); break;
    case SYS_sendto:        r = sys_sendrecv(a, b, c, d, e, g, true); break;
    case SYS_recvfrom:      r = sys_sendrecv(a, b, c, d, e, g, false); break;
    case SYS_sendmsg:       r = sys_msg(a, b, c, true); break;
    case SYS_recvmsg:       r = sys_msg(a, b, c, false); break;
    case SYS_sendmmsg:      r = sys_mmsg(a, b, c, d, 0, true); break;
    case SYS_recvmmsg:      r = sys_mmsg(a, b, c, d, e, false); break;
    case SYS_getsockopt:    r = sys_getsockopt(a, b, c, d, e); break;
    case SYS_setsockopt:    r = sys_setsockopt(a, b, c, d, e); break;
    case SYS_getsockname:   r = sys_getname(a, b, c, false); break;
    case SYS_getpeername:   r = sys_getname(a, b, c, true); break;
    case SYS_socket:        r = sys_socket(a, b, c); break;
    case SYS_bind:          r = sys_bind(a, b, c); break;
    case SYS_listen:        r = sys_listen(a, b); break;
    case SYS_accept:        r = sys_accept4(a, b, c, 0); break;
    case SYS_accept4:       r = sys_accept4(a, b, c, d); break;
    case SYS_connect:       r = sys_connect(a, b, c); break;
    case SYS_shutdown:      r = sys_shutdown(a, b); break;
    case SYS_preadv:        r = (i64)d < 0 ? -EINVAL : sys_prwv(a, b, c, (i64)d, 0, false); break;
    case SYS_pwritev:       r = (i64)d < 0 ? -EINVAL : sys_prwv(a, b, c, (i64)d, 0, true); break;
    case SYS_preadv2:       r = sys_prwv(a, b, c, (i64)d, g, false); break;
    case SYS_pwritev2:      r = sys_prwv(a, b, c, (i64)d, g, true); break;
    case SYS_sendfile:      r = sys_sendfile(a, b, c, d); break;
    case SYS_copy_file_range: r = sys_copy_file_range(a, b, c, d, e, g); break;
    case SYS_dup:           r = sys_dup(a, 0, false); break;
    case SYS_dup2:          r = sys_dup3(a, b, 0, true); break;
    case SYS_dup3:          r = sys_dup3(a, b, c, false); break;
    case SYS_fcntl:         r = sys_fcntl(a, b, c); break;
    case SYS_flock:         r = sys_flock(a); break;
    case SYS_fsync:
    case SYS_fdatasync:     r = sys_fsync(a); break;
    case SYS_sync:          r = 0; break;
    case SYS_ftruncate:     r = sys_ftruncate(a, (i64)b); break;
    case SYS_truncate:      r = sys_truncate(a, (i64)b); break;
    case SYS_getcwd:        r = sys_getcwd(a, b); break;
    case SYS_chdir:         r = sys_chdir(a); break;
    case SYS_rename:        r = sys_renameat(AT_FDCWD, a, AT_FDCWD, b); break;
    case SYS_renameat:
    case SYS_renameat2:     r = d && nr == SYS_renameat2 ? -EINVAL : sys_renameat((i64)a, b, (i64)c, d); break;
    case SYS_mkdir:         r = path_call(AT_FDCWD, a, 0, b); break;
    case SYS_mkdirat:       r = path_call((i64)a, b, 0, c); break;
    case SYS_rmdir:         r = path_call(AT_FDCWD, a, 1, 0); break;
    case SYS_unlink:        r = path_call(AT_FDCWD, a, 2, 0); break;
    case SYS_unlinkat:      r = path_call((i64)a, b, c & AT_REMOVEDIR ? 1 : 2, 0); break;
    case SYS_chmod:         r = sys_attr(AT_FDCWD, a, 0, 'm', b, 0, 0); break;
    case SYS_fchmod:        r = sys_attr((i64)a, 0, AT_EMPTY_PATH, 'm', b, 0, 0); break;
    case SYS_fchmodat:      r = sys_attr((i64)a, b, 0, 'm', c, 0, 0); break;   /* no flags argument */
    case SYS_fchmodat2:     /* Linux 6.6: AT_SYMLINK_NOFOLLOW (a link itself: EOPNOTSUPP) and AT_EMPTY_PATH */
        r = d & ~(u64)(AT_SYMLINK_NOFOLLOW | AT_EMPTY_PATH) ? -EINVAL : sys_attr((i64)a, b, d, 'm', c, 0, 0);
        break;
    case SYS_chown:         r = sys_attr(AT_FDCWD, a, 0, 'o', 0, b, c); break;
    case SYS_lchown:        r = sys_attr(AT_FDCWD, a, AT_SYMLINK_NOFOLLOW, 'o', 0, b, c); break;
    case SYS_fchown:        r = sys_attr((i64)a, 0, AT_EMPTY_PATH, 'o', 0, b, c); break;
    case SYS_fchownat:      r = sys_attr((i64)a, b, e, 'o', 0, c, d); break;
    case SYS_utimensat:     r = sys_attr((i64)a, b, d | (b ? 0 : AT_EMPTY_PATH), 't', c, 0, 0); break;
    case SYS_umask: {
        u32 old = p->umask;
        p->umask = (u32)a & 0777;
        r = old;
        break;
    }
    case SYS_getdents64:    r = sys_getdents64(a, b, c); break;
    case SYS_fadvise64:     r = sys_fadvise64(a, (i64)b, (i64)c, d); break;
    case SYS_fallocate:     r = sys_fallocate(a, b, (i64)c, (i64)d); break;
    case SYS_mknod:         r = sys_mknodat(AT_FDCWD, a, b); break;
    case SYS_mknodat:       r = sys_mknodat((i64)a, b, c); break;
    /* memory */
    case SYS_mmap:          r = sys_mmap(a, b, c, d, (i64)e, g); break;
    case SYS_munmap:        r = mm_unmap(p->mm, a, b); break;
    case SYS_mprotect:      r = mm_protect(p->mm, a, b, (u32)c); break;
    case SYS_brk:           r = (i64)mm_brk(p->mm, a); break;
    case SYS_mremap:        r = mm_remap(p->mm, a, b, c, (u32)d, e); break;
    case SYS_msync:         r = mm_sync(p->mm, a, b); break;
    case SYS_madvise:       r = 0; break;
    /* processes and threads */
    case SYS_clone:         r = process_clone(f, a, b, c, d, e); break;
    case SYS_fork:          r = process_clone(f, SIGCHLD, 0, 0, 0, 0); break;
    case SYS_vfork:         r = process_clone(f, 0x4000 | 0x100 | SIGCHLD, 0, 0, 0, 0); break;
    case SYS_execve:        r = run_program(f, AT_FDCWD, a, b, c, 0, false); break;
    case SYS_execveat:      r = run_program(f, (i64)a, b, c, d, e, false); break;
    case SYS_opaline_spawn: r = run_program(f, AT_FDCWD, a, b, c, 0, true); break;   /* c: SPAWN_* flags */
    case SYS_exit:          thread_exit_user((int)(a & 0xFF));
    case SYS_exit_group:    process_exit((int)(a & 0xFF));
    case SYS_wait4:         r = sys_wait4((i64)a, b, c, d); break;
    case SYS_getrusage:     r = sys_getrusage((i64)a, b); break;
    case SYS_getpriority:   r = process_priority(a, b, false, 0); break;
    case SYS_setpriority:   r = process_priority(a, b, true, (i64)(i32)c); break;
    case SYS_waitid:        r = sys_waitid(a, (i64)b, c, d, e); break;
    case SYS_times:         r = sys_times(a); break;
    case SYS_getpid:        r = (i64)p->pid; break;
    case SYS_getppid:       r = process_getppid(); break;
    case SYS_gettid:        r = (i64)t->tid; break;
    case SYS_set_tid_address: t->clear_child_tid = a; r = (i64)t->tid; break;
    case SYS_set_robust_list: r = 0; break;
    case SYS_arch_prctl:    r = sys_arch_prctl(a, b); break;
    case SYS_prctl:         r = sys_prctl(a, b); break;
    case SYS_membarrier:    r = sys_membarrier(a, b); break;
    case SYS_futex:         r = sys_futex(a, b, c, d, e, g); break;
    case SYS_sched_yield:   thread_yield(); r = 0; break;
    case SYS_sched_get_priority_max: r = sys_sched_priority(a, true); break;
    case SYS_sched_get_priority_min: r = sys_sched_priority(a, false); break;
    case SYS_sched_setaffinity: r = sys_sched_setaffinity(a, b, c); break;
    case SYS_sched_getaffinity:   /* one CPU; Linux checks the size, then the pid, then the buffer */
        r = b < 8 || (b & 7) ? -EINVAL : (i32)a && !thread_by_tid((u64)(i64)(i32)a) ? -ESRCH
            : !user_ok(c, 8, true) ? -EFAULT : (*(u64 *)c = 1, 8);
        break;
    case SYS_getpgid:       r = process_getpgid(a); break;
    case SYS_getpgrp:       r = (i64)p->pgid; break;
    case SYS_getsid:        r = process_getsid(a); break;
    case SYS_setsid:        r = process_setsid(); break;
    case SYS_setpgid:       r = process_setpgid(a, b); break;
    case SYS_getuid:        r = p->cred.uid; break;
    case SYS_geteuid:       r = p->cred.euid; break;
    case SYS_getgid:        r = p->cred.gid; break;
    case SYS_getegid:       r = p->cred.egid; break;
    case SYS_setuid:        r = sys_setid(false, a); break;
    case SYS_setgid:        r = sys_setid(true, a); break;
    case SYS_setreuid:      r = sys_setreid(false, a, b); break;
    case SYS_setregid:      r = sys_setreid(true, a, b); break;
    case SYS_setresuid:     r = set_ids(false, a, b, c); break;
    case SYS_setresgid:     r = set_ids(true, a, b, c); break;
    case SYS_getresuid:     r = sys_getresid(false, a, b, c); break;
    case SYS_getresgid:     r = sys_getresid(true, a, b, c); break;
    case SYS_setfsuid:      r = p->cred.euid; break;   /* the file-system ids are the effective ones */
    case SYS_setfsgid:      r = p->cred.egid; break;
    case SYS_getgroups:     r = sys_groups(false, a, b); break;
    case SYS_setgroups:     r = sys_groups(true, a, b); break;
    case SYS_getrlimit:     r = sys_prlimit(0, a, 0, b); break;
    case SYS_setrlimit:     r = 0; break;
    case SYS_prlimit64:     r = sys_prlimit(a, b, c, d); break;
    case SYS_uname:         r = sys_uname(a); break;
    case SYS_sysinfo:       r = sys_sysinfo(a); break;
    case SYS_poll:          r = do_poll(a, b, (i64)c < 0 ? ~0ULL : c); break;
    case SYS_ppoll:         r = sys_ppoll(a, b, c, d, e); break;
    case SYS_select:        r = sys_select(a, b, c, d, e); break;
    case SYS_pselect6:      r = sys_pselect6(a, b, c, d, e, g); break;
    case SYS_getrandom:     r = sys_getrandom(a, b); break;
    case SYS_memfd_create:  r = sys_memfd_create(a, b); break;
    case SYS_reboot:        r = sys_reboot(a, b, c); break;
    /* signals */
    case SYS_rt_sigaction:  r = sys_rt_sigaction(a, b, c, d); break;
    case SYS_rt_sigprocmask: r = sys_rt_sigprocmask(a, b, c, d); break;
    case SYS_rt_sigreturn:  r = sys_rt_sigreturn(f); break;
    case SYS_rt_sigpending: r = sys_rt_sigpending(a, b); break;
    case SYS_rt_sigsuspend: r = sys_rt_sigsuspend(a, b); break;
    case SYS_rt_sigtimedwait: r = sys_rt_sigtimedwait(a, b, c, d); break;
    case SYS_sigaltstack:   r = sys_sigaltstack(a, b, f->rsp); break;
    case SYS_pause:         r = signal_suspend(t->sigmask); break;
    case SYS_kill:          r = sys_kill((i64)a, b); break;
    case SYS_tkill:         r = sys_tgkill(0, (i64)a, b); break;
    case SYS_tgkill:        r = sys_tgkill((i64)a, (i64)b, c); break;
    /* time */
    case SYS_nanosleep:     r = sys_clock_nanosleep(1, 0, a, b); break;
    case SYS_clock_nanosleep: r = sys_clock_nanosleep(a, b, c, d); break;
    case SYS_setitimer:     r = sys_setitimer(a, b, c); break;
    case SYS_getitimer:     r = sys_getitimer(a, b); break;
    case SYS_alarm:         r = sys_alarm(a); break;
    case SYS_clock_gettime: r = sys_clock_gettime(a, b); break;
    case SYS_clock_settime: r = sys_clock_settime(a, b); break;
    case SYS_settimeofday:
        if (!a) r = 0;
        else if (!user_ok(a, 16, false)) r = -EFAULT;
        else {
            i64 sec = ((const i64 *)a)[0], usec = ((const i64 *)a)[1];
            if (sec < 0 || usec < 0 || usec >= 1000000) r = -EINVAL;
            else if (cred_current()->euid != 0) r = -EPERM;
            else {
                time_set_realtime_ns((u64)sec * NS_PER_SEC + (u64)usec * 1000);
                r = 0;
            }
        }
        break;
    case SYS_clock_getres: {
        u64 res = 1000000;   /* the timer tick; CPU-time clocks: cputime_clock */
        r = cpu_clock(a) ? cputime_clock((i32)a, &res, true) : a > 7 ? -EINVAL : 0;
        if (!r && b) r = user_ok(b, 16, true) ? (*(struct timespec *)b = (struct timespec){0, (i64)res}, 0) : -EFAULT;
        break;
    }
    case SYS_gettimeofday: {
        u64 ns = time_realtime_ns();
        r = !a ? 0 : user_ok(a, 16, true) ? (((i64 *)a)[0] = (i64)(ns / NS_PER_SEC), ((i64 *)a)[1] = (i64)(ns % NS_PER_SEC) / 1000, 0) : -EFAULT;
        break;
    }
    case SYS_time:
        r = (i64)(time_realtime_ns() / NS_PER_SEC);
        if (a) {
            if (user_ok(a, 8, true)) *(i64 *)a = r;
            else r = -EFAULT;
        }
        break;
    default:
        r = -ENOSYS;
        report_unknown(nr, p);
        break;
    }
    f->rax = (u64)r;
    user_return(f);
    bool full = t->iret_return;
    t->iret_return = false;
    return full;
}
