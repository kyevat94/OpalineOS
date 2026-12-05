/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 The OpalineOS authors */
/*
 * Pipes: a ring buffer between a read end and a write end, 4 KiB unless
 * fcntl(F_SETPIPE_SZ) changes it (stage E7.5: a power-of-two number of pages,
 * up to 1 MiB for a non-root process, as in Linux). read() waits for data and
 * returns 0 (end of file) once every write end is closed; write() waits for
 * room and fails with -EPIPE once every read end is closed. Writes of up to
 * PIPE_BUF (4 KiB) are atomic, whatever the capacity.
 */
#include <opaline/cred.h>
#include <opaline/errno.h>
#include <opaline/proc.h>
#include <opaline/mm.h>
#include <opaline/sched.h>
#include <opaline/spinlock.h>
#include <opaline/string.h>
#include <opaline/vfs.h>

#define PIPE_BUF 4096              /* the atomic write size (and the smallest capacity) */
#define PIPE_DEFAULT_SIZE 4096     /* Linux's default is 64 KiB */
#define PIPE_MAX_SIZE (1u << 20)   /* /proc/sys/fs/pipe-max-size: the most a non-root process may set */

struct pipe {
    u8 *buf;                    /* cap bytes (kmalloc) */
    u32 cap;                    /* a power-of-two number of pages */
    u32 head, len;              /* head: next byte to read */
    int readers, writers;
    struct waitqueue wait;      /* readers and writers both wait here */
};

/*
 * The ring is changed with interrupts off, but user memory is only touched with them on, through
 * a bounce buffer: a user access may fault (a copy-on-write page after another thread's fork, or
 * memory another thread unmapped), and the fault handler may sleep on mm->lock, which with
 * interrupts off would let another reader or writer change the ring under this one.
 */
static i64 ring_read(struct pipe *p, void *out, u64 n) {
    if (n == 0) return 0;
    /* The bounce buffer is the size of what is there to take, allocated once data came (6.11): not the whole
       capacity, and nothing held while the reader waits. Another reader may take the data meanwhile: then
       this one waits again. */
    u8 *bounce = NULL;
    u64 bsize = 0, got;
    for (;;) {
        u64 f = irq_save();
        i64 err = 0;
        while (p->len == 0 && p->writers > 0 && !err) {
            if (thread_current()->io_nonblock) err = -EAGAIN;
            else if (waitqueue_wait_intr(&p->wait) < 0) err = -EINTR;   /* a signal arrived */
        }
        if (err || (p->len && bsize) || !p->len) {   /* an error, data and a buffer, or the end of the file */
            got = err ? 0 : MIN(bsize, (u64)p->len);
            for (u64 i = 0; i < got; i++) bounce[i] = p->buf[(p->head + i) % p->cap];
            p->head = (u32)((p->head + got) % p->cap);
            p->len -= (u32)got;
            irq_restore(f);
            if (err) {
                kfree(bounce);
                return err;
            }
            break;
        }
        u64 want = MIN(n, (u64)p->len);   /* data, no buffer yet */
        irq_restore(f);
        bounce = kmalloc(want);
        if (!bounce) return -ENOMEM;
        bsize = want;
    }
    memcpy(out, bounce, got);
    kfree(bounce);
    if (got) {
        waitqueue_wake_all(&p->wait);
        vfs_poll_notify();
    }
    return (i64)got;
}

/* sigpipe: a write with no reader left raises SIGPIPE (send() with MSG_NOSIGNAL does not) */
static i64 ring_write(struct pipe *p, const void *in, u64 n, bool sigpipe) {
    if (n == 0) return 0;
    u8 *bounce = kmalloc(MIN(n, (u64)PIPE_BUF));
    if (!bounce) return -ENOMEM;
    u64 done = 0;
    i64 err = 0;
    while (done < n && !err) {
        u64 want = MIN(n - done, (u64)PIPE_BUF);   /* small writes go in one piece */
        memcpy(bounce, (const u8 *)in + done, want);
        u64 f = irq_save();
        if (thread_current()->io_nonblock && p->readers > 0 && p->cap - p->len < want) {
            /* O_NONBLOCK: a small write goes whole or not at all; a big one takes what fits */
            u64 room = p->cap - p->len;
            if (n - done <= PIPE_BUF || room == 0) {
                irq_restore(f);
                err = -EAGAIN;
                break;
            }
            want = room;
        }
        while (p->readers > 0 && p->cap - p->len < want && !err)
            if (waitqueue_wait_intr(&p->wait) < 0) err = -EINTR;
        if (err) {
            irq_restore(f);
            break;
        }
        if (p->readers == 0) {
            irq_restore(f);
            struct thread *t = thread_current();
            if (!done && sigpipe && t->process->user) signal_send_thread(t, SIGPIPE);   /* as POSIX asks */
            err = -EPIPE;
            break;
        }
        for (u64 i = 0; i < want; i++) p->buf[(p->head + p->len + i) % p->cap] = bounce[i];
        p->len += (u32)want;
        done += want;
        irq_restore(f);
        waitqueue_wake_all(&p->wait);
        vfs_poll_notify();
    }
    kfree(bounce);
    return done ? (i64)done : err;
}

static i64 pipe_read(struct vnode *v, u64 off, void *out, u64 n) {
    (void)off;
    return ring_read(v->priv, out, n);
}

static i64 pipe_write(struct vnode *v, u64 off, const void *in, u64 n) {
    (void)off;
    return ring_write(v->priv, in, n, true);
}

static int pipe_stat(struct vnode *v, struct vnode_stat *st) {
    memset(st, 0, sizeof *st);
    st->ino = v->ino;
    st->mode = 0x1000 | 0600;   /* S_IFIFO */
    st->links = 1;
    return 0;
}

static void pipe_close(struct vnode *v, u32 flags) {
    struct pipe *p = v->priv;
    u64 f = irq_save();
    if ((flags & O_ACCMODE) == O_RDONLY) p->readers--;
    else p->writers--;
    irq_restore(f);
    waitqueue_wake_all(&p->wait);
    vfs_poll_notify();
}

static u32 pipe_poll(struct vnode *v, u32 flags) {
    struct pipe *p = v->priv;
    if ((flags & O_ACCMODE) == O_RDONLY)
        return (p->len ? POLLIN : 0) | (p->writers == 0 ? POLLHUP : 0);   /* EOF reads as POLLHUP */
    /* writable only if a PIPE_BUF write would not block (as in Linux): a write of up to 4 KiB goes
       whole or not at all (with the default capacity, one PIPE_BUF, that means empty) */
    return (p->readers == 0 ? POLLERR : 0) | (p->cap - p->len >= PIPE_BUF ? POLLOUT : 0);
}

static void pipe_release(struct vnode *v) {
    struct pipe *p = v->priv;
    kfree(p->buf);
    kfree(p);
    kfree(v);
}

/* pipes live in no directory: Linux reports its pipefs, with no blocks */
static int pipe_statfs(struct vnode *v, struct vnode_statfs *out) {
    (void)v;
    *out = (struct vnode_statfs){.type = 0x50495045, .bsize = 4096, .namelen = NAME_MAX};   /* PIPEFS_MAGIC */
    return 0;
}

static const struct vnode_ops pipe_ops = {
    .read = pipe_read, .write = pipe_write, .stat = pipe_stat, .close = pipe_close, .release = pipe_release,
    .poll = pipe_poll, .statfs = pipe_statfs};

int pipe_create(struct file **read_end, struct file **write_end) {
    static u64 next_ino = 1;
    struct pipe *p = kcalloc(1, sizeof *p);
    struct vnode *v = kcalloc(1, sizeof *v);
    u8 *buf = kmalloc(PIPE_DEFAULT_SIZE);
    if (!p || !v || !buf) {
        kfree(p);
        kfree(v);
        kfree(buf);
        return -ENOMEM;
    }
    p->buf = buf;
    p->cap = PIPE_DEFAULT_SIZE;
    p->readers = p->writers = 1;
    v->type = VN_PIPE;
    v->refs = 2;   /* one per end */
    v->ino = next_ino++;
    v->ops = &pipe_ops;
    v->priv = p;
    *read_end = file_new(v, O_RDONLY);
    *write_end = file_new(v, O_WRONLY);
    if (!*read_end || !*write_end) {   /* both or neither (6.12): the end that was made goes, and the pipe with it */
        file_put(*read_end);
        file_put(*write_end);
        *read_end = *write_end = NULL;
        return -ENOMEM;
    }
    return 0;
}

/*
 * Named pipes (fifo(7)). A FIFO inode (VN_FIFO) opens as one pipe vnode that all its openers share:
 * made by the first open, kept in node->fifo, freed when the last open file closes. Its stat and
 * attributes are the inode's. An O_RDONLY open waits until a writer opens, an O_WRONLY one until a
 * reader opens (with O_NONBLOCK: a reader goes on at once, a writer fails with -ENXIO); O_RDWR never
 * waits. As in Linux, a waiting opener counts the opens of the other side, so a writer that opens and
 * closes at once still lets it go. The wait ends with -EINTR on a signal (SA_RESTART restarts open).
 */
struct fifo {
    struct pipe p;              /* first: pipe_read and pipe_write take the vnode's priv as a pipe */
    struct vnode *node;         /* the FIFO inode (referenced) */
    u64 r_opens, w_opens;       /* opens for reading / writing so far */
};

static void fifo_close(struct vnode *v, u32 flags) {
    struct pipe *p = v->priv;
    u32 acc = flags & O_ACCMODE;
    u64 f = irq_save();
    if (acc != O_WRONLY) p->readers--;
    if (acc != O_RDONLY) p->writers--;
    irq_restore(f);
    waitqueue_wake_all(&p->wait);
    vfs_poll_notify();
}

static u32 fifo_poll(struct vnode *v, u32 flags) {
    u32 acc = flags & O_ACCMODE;
    if (acc != O_RDWR) return pipe_poll(v, flags);
    return (pipe_poll(v, O_RDONLY) & POLLIN) | (pipe_poll(v, O_WRONLY) & POLLOUT);   /* itself a reader and a writer */
}

static int fifo_stat(struct vnode *v, struct vnode_stat *st) {
    struct vnode *node = ((struct fifo *)v->priv)->node;
    return node->ops->stat(node, st);
}

static int fifo_setattr(struct vnode *v, const struct vnode_attr *a) {
    struct vnode *node = ((struct fifo *)v->priv)->node;
    return node->ops->setattr ? node->ops->setattr(node, a) : -EPERM;
}

static int fifo_statfs(struct vnode *v, struct vnode_statfs *out) {
    struct vnode *node = ((struct fifo *)v->priv)->node;
    return node->ops->statfs ? node->ops->statfs(node, out) : pipe_statfs(v, out);
}

/* The last reference goes with interrupts off, in the same section that unhooks it from the inode,
   so fifo_open never finds a pipe vnode on its way out. */
static void fifo_put(struct vnode *v) {
    struct fifo *fi = v->priv;
    u64 f = irq_save();
    bool last = __atomic_sub_fetch(&v->refs, 1, __ATOMIC_ACQ_REL) == 0;
    if (last) fi->node->fifo = NULL;
    irq_restore(f);
    if (!last) return;
    vnode_put(fi->node);
    kfree(fi->p.buf);
    kfree(fi);
    kfree(v);
}

static const struct vnode_ops fifo_ops = {
    .read = pipe_read, .write = pipe_write, .stat = fifo_stat, .setattr = fifo_setattr, .close = fifo_close,
    .put = fifo_put, .poll = fifo_poll, .statfs = fifo_statfs};

int fifo_open(struct vnode *node, u32 flags, struct file **out) {
    struct fifo *fresh = kcalloc(1, sizeof *fresh);
    struct vnode *fv = kcalloc(1, sizeof *fv);
    if (fresh) fresh->p.buf = kmalloc(PIPE_DEFAULT_SIZE);
    if (!fresh || !fv || !fresh->p.buf) {
        if (fresh) kfree(fresh->p.buf);
        kfree(fresh);
        kfree(fv);
        vnode_put(node);
        return -ENOMEM;
    }
    u32 acc = flags & O_ACCMODE;
    bool nb = flags & O_NONBLOCK;
    u64 f = irq_save();
    struct vnode *v = node->fifo;
    bool made = !v;
    if (made) {   /* the first opener: the new pipe vnode takes over its reference to the inode */
        fresh->node = node;
        fresh->p.cap = PIPE_DEFAULT_SIZE;
        fv->type = VN_PIPE;
        fv->ino = node->ino;
        fv->ops = &fifo_ops;
        fv->fs = node->fs;
        fv->priv = fresh;
        node->fifo = v = fv;
    }
    struct fifo *fi = v->priv;
    struct pipe *p = &fi->p;
    if (acc == O_WRONLY && nb && p->readers == 0) {   /* no reader: nothing to wait for */
        if (made) node->fifo = NULL;
        irq_restore(f);
        kfree(fresh->p.buf);
        kfree(fresh);
        kfree(fv);
        vnode_put(node);
        return -ENXIO;
    }
    __atomic_add_fetch(&v->refs, 1, __ATOMIC_ACQ_REL);   /* the open file's */
    if (acc != O_WRONLY) {
        p->readers++;
        fi->r_opens++;
    }
    if (acc != O_RDONLY) {
        p->writers++;
        fi->w_opens++;
    }
    u64 seen_r = fi->r_opens, seen_w = fi->w_opens;
    int err = 0;
    if (acc == O_RDONLY && !nb)
        while (p->writers == 0 && fi->w_opens == seen_w && !err)
            if (waitqueue_wait_intr(&p->wait) < 0) err = -EINTR;
    if (acc == O_WRONLY)
        while (p->readers == 0 && fi->r_opens == seen_r && !err)
            if (waitqueue_wait_intr(&p->wait) < 0) err = -EINTR;
    if (err) {   /* interrupted: as if it never opened */
        if (acc != O_WRONLY) p->readers--;
        if (acc != O_RDONLY) p->writers--;
    }
    irq_restore(f);
    if (!made) {   /* the pipe vnode was there: this reference to the inode is not needed */
        kfree(fresh->p.buf);
        kfree(fresh);
        kfree(fv);
        vnode_put(node);
    }
    waitqueue_wake_all(&p->wait);   /* openers waiting for this side */
    vfs_poll_notify();
    if (err) {
        vnode_put(v);
        return err;
    }
    /* No memory for the open file (M6.1): this open is undone, its counts too, or the other side would wait
       for ever for an end of file or an EPIPE. The extra reference keeps the pipe while that is done. */
    vnode_ref(v);
    *out = file_new(v, flags);
    if (!*out) fifo_close(v, flags);
    vnode_put(v);
    return *out ? 0 : -ENOMEM;
}

/*
 * fcntl F_GETPIPE_SZ (set false) and F_SETPIPE_SZ (set true, size: the new capacity), as Linux does:
 * the size is rounded up to a power-of-two number of pages (at least one); growing past
 * PIPE_MAX_SIZE needs root (-EPERM), less than the bytes in the pipe fails with -EBUSY.
 * Returns the capacity, or -EBADF if v is not a pipe or FIFO.
 */
i64 pipe_size(struct vnode *v, bool set, u32 size) {
    if (v->ops != &pipe_ops && v->ops != &fifo_ops) return -EBADF;
    struct pipe *p = v->priv;   /* a fifo starts with its pipe */
    if (!set) return p->cap;
    if (size > (1u << 31)) return -EINVAL;
    u64 cap = PIPE_BUF;
    while (cap < size) cap <<= 1;
    if (cap > p->cap && cap > PIPE_MAX_SIZE && cred_current()->euid != 0) return -EPERM;
    u8 *buf = kmalloc(cap);
    if (!buf) return -ENOMEM;
    u64 f = irq_save();
    if (p->len > cap) {
        irq_restore(f);
        kfree(buf);
        return -EBUSY;
    }
    for (u32 i = 0; i < p->len; i++) buf[i] = p->buf[(p->head + i) % p->cap];
    u8 *old = p->buf;
    p->buf = buf;
    p->cap = (u32)cap;
    p->head = 0;
    irq_restore(f);
    kfree(old);
    waitqueue_wake_all(&p->wait);   /* writers waiting for room */
    vfs_poll_notify();
    return (i64)cap;
}
