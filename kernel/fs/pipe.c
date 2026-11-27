/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 The OpalineOS authors */
/*
 * Pipes: a 4 KiB ring buffer between a read end and a write end.
 * read() waits for data and returns 0 (end of file) once every write end is
 * closed; write() waits for room and fails with -EPIPE once every read end is
 * closed. Writes of up to 4 KiB are atomic.
 */
#include <opaline/errno.h>
#include <opaline/proc.h>
#include <opaline/mm.h>
#include <opaline/sched.h>
#include <opaline/spinlock.h>
#include <opaline/string.h>
#include <opaline/vfs.h>

#define PIPE_SIZE 4096

struct pipe {
    u8 buf[PIPE_SIZE];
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
    u8 *bounce = kmalloc(MIN(n, (u64)PIPE_SIZE));
    if (!bounce) return -ENOMEM;
    u64 f = irq_save();
    i64 err = 0;
    while (p->len == 0 && p->writers > 0 && !err) {
        if (thread_current()->io_nonblock) err = -EAGAIN;
        else if (waitqueue_wait_intr(&p->wait) < 0) err = -EINTR;   /* a signal arrived */
    }
    if (err) {
        irq_restore(f);
        kfree(bounce);
        return err;
    }
    u64 got = MIN(MIN(n, (u64)PIPE_SIZE), (u64)p->len);
    for (u64 i = 0; i < got; i++) bounce[i] = p->buf[(p->head + i) % PIPE_SIZE];
    p->head = (u32)((p->head + got) % PIPE_SIZE);
    p->len -= (u32)got;
    irq_restore(f);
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
    u8 *bounce = kmalloc(MIN(n, (u64)PIPE_SIZE));
    if (!bounce) return -ENOMEM;
    u64 done = 0;
    i64 err = 0;
    while (done < n && !err) {
        u64 want = MIN(n - done, (u64)PIPE_SIZE);   /* small writes go in one piece */
        memcpy(bounce, (const u8 *)in + done, want);
        u64 f = irq_save();
        if (thread_current()->io_nonblock && p->readers > 0 && PIPE_SIZE - p->len < want) {
            /* O_NONBLOCK: a small write goes whole or not at all; a big one takes what fits */
            u64 room = PIPE_SIZE - p->len;
            if (n - done <= PIPE_SIZE || room == 0) {
                irq_restore(f);
                err = -EAGAIN;
                break;
            }
            want = room;
        }
        while (p->readers > 0 && PIPE_SIZE - p->len < want && !err)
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
        for (u64 i = 0; i < want; i++) p->buf[(p->head + p->len + i) % PIPE_SIZE] = bounce[i];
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
       whole or not at all, and the ring is one PIPE_BUF, so that means empty */
    return (p->readers == 0 ? POLLERR : 0) | (PIPE_SIZE - p->len >= PIPE_SIZE ? POLLOUT : 0);
}

static void pipe_release(struct vnode *v) {
    kfree(v->priv);
    kfree(v);
}

/* pipes and sockets live in no directory: Linux reports its pipefs and sockfs, with no blocks */
static u32 sock_poll(struct vnode *v, u32 flags);

static int pipe_statfs(struct vnode *v, struct vnode_statfs *out) {
    *out = (struct vnode_statfs){.type = v->ops->poll == sock_poll ? 0x534F434B : 0x50495045,   /* SOCKFS_MAGIC, PIPEFS_MAGIC */
                                 .bsize = 4096, .namelen = NAME_MAX};
    return 0;
}

static const struct vnode_ops pipe_ops = {
    .read = pipe_read, .write = pipe_write, .stat = pipe_stat, .close = pipe_close, .release = pipe_release,
    .poll = pipe_poll, .statfs = pipe_statfs};

int pipe_create(struct file **read_end, struct file **write_end) {
    static u64 next_ino = 1;
    struct pipe *p = kcalloc(1, sizeof *p);
    struct vnode *v = kcalloc(1, sizeof *v);
    if (!p || !v) {
        kfree(p);
        kfree(v);
        return -ENOMEM;
    }
    p->readers = p->writers = 1;
    v->type = VN_PIPE;
    v->refs = 2;   /* one per end */
    v->ino = next_ino++;
    v->ops = &pipe_ops;
    v->priv = p;
    *read_end = file_new(v, O_RDONLY);
    *write_end = file_new(v, O_WRONLY);
    if (!*read_end || !*write_end) return -ENOMEM;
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
    kfree(fi);
    kfree(v);
}

static const struct vnode_ops fifo_ops = {
    .read = pipe_read, .write = pipe_write, .stat = fifo_stat, .setattr = fifo_setattr, .close = fifo_close,
    .put = fifo_put, .poll = fifo_poll, .statfs = fifo_statfs};

int fifo_open(struct vnode *node, u32 flags, struct file **out) {
    struct fifo *fresh = kcalloc(1, sizeof *fresh);
    struct vnode *fv = kcalloc(1, sizeof *fv);
    if (!fresh || !fv) {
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
    *out = file_new(v, flags);
    return *out ? 0 : -ENOMEM;
}

/*
 * socketpair(AF_UNIX, SOCK_STREAM): two connected stream sockets, made of two rings (one per
 * direction) with the pipe semantics above: a read waits for data and returns 0 once the peer is
 * closed; a write waits for room and fails with -EPIPE (and SIGPIPE) once the peer is closed.
 * There are no addresses and no listening sockets (socket(), bind() and connect() are not
 * implemented).
 */
struct sockpair {
    struct pipe ring[2];   /* ring[i]: what end i reads */
    int ends;              /* vnodes not yet released */
};

struct sockend {
    struct sockpair *pair;
    struct pipe *in, *out;
};

static i64 sock_read(struct vnode *v, u64 off, void *out, u64 n) {
    (void)off;
    return ring_read(((struct sockend *)v->priv)->in, out, n);
}

static i64 sock_write(struct vnode *v, u64 off, const void *in, u64 n) {
    (void)off;
    return ring_write(((struct sockend *)v->priv)->out, in, n, true);
}

static int sock_stat(struct vnode *v, struct vnode_stat *st) {
    memset(st, 0, sizeof *st);
    st->ino = v->ino;
    st->mode = 0xC000 | 0777;   /* S_IFSOCK, as Linux shows a socketpair */
    st->links = 1;
    return 0;
}

static void sock_close(struct vnode *v, u32 flags) {
    (void)flags;
    struct sockend *e = v->priv;
    u64 f = irq_save();
    e->in->readers--;
    e->out->writers--;
    irq_restore(f);
    waitqueue_wake_all(&e->in->wait);
    waitqueue_wake_all(&e->out->wait);
    vfs_poll_notify();
}

static u32 sock_poll(struct vnode *v, u32 flags) {
    (void)flags;
    struct sockend *e = v->priv;
    u32 r = e->in->len ? POLLIN : 0;
    if (e->in->writers == 0) r |= POLLIN | POLLHUP;                   /* the peer is gone: reads see EOF */
    if (e->out->readers == 0 || e->out->len == 0) r |= POLLOUT;      /* as for a pipe: a whole 4 KiB fits */
    return r;
}

static void sock_release(struct vnode *v) {
    struct sockend *e = v->priv;
    u64 f = irq_save();
    bool last = --e->pair->ends == 0;
    irq_restore(f);
    if (last) kfree(e->pair);
    kfree(e);
    kfree(v);
}

static const struct vnode_ops sock_ops = {
    .read = sock_read, .write = sock_write, .stat = sock_stat, .close = sock_close, .release = sock_release,
    .poll = sock_poll, .statfs = pipe_statfs};

int socketpair_create(struct file **a, struct file **b) {
    static u64 next_ino = 1;
    struct sockpair *pair = kcalloc(1, sizeof *pair);
    struct sockend *e[2] = {kcalloc(1, sizeof(struct sockend)), kcalloc(1, sizeof(struct sockend))};
    struct vnode *v[2] = {kcalloc(1, sizeof(struct vnode)), kcalloc(1, sizeof(struct vnode))};
    if (!pair || !e[0] || !e[1] || !v[0] || !v[1]) {
        kfree(pair);
        for (int i = 0; i < 2; i++) {
            kfree(e[i]);
            kfree(v[i]);
        }
        return -ENOMEM;
    }
    pair->ends = 2;
    for (int i = 0; i < 2; i++) {
        pair->ring[i].readers = pair->ring[i].writers = 1;
        e[i]->pair = pair;
        e[i]->in = &pair->ring[i];
        e[i]->out = &pair->ring[1 - i];
        v[i]->type = VN_SOCKET;
        v[i]->refs = 1;
        v[i]->ino = next_ino++;
        v[i]->ops = &sock_ops;
        v[i]->priv = e[i];
    }
    *a = file_new(v[0], O_RDWR);
    *b = file_new(v[1], O_RDWR);
    if (!*a || !*b) return -ENOMEM;
    return 0;
}

/* send() and recv() on a socket: `dontwait` (MSG_DONTWAIT) makes this one call non-blocking,
   `nosignal` (MSG_NOSIGNAL) keeps a send to a closed peer from raising SIGPIPE. */
i64 socket_transfer(struct file *f, void *buf, u64 len, bool send, bool dontwait, bool nosignal) {
    struct sockend *e = f->vn->priv;
    struct thread *t = thread_current();
    bool nb = t->io_nonblock;
    t->io_nonblock = (f->flags & O_NONBLOCK) || dontwait;
    i64 r = send ? ring_write(e->out, buf, len, !nosignal) : ring_read(e->in, buf, len);
    t->io_nonblock = nb;
    return r;
}
