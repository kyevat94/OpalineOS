/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 The OpalineOS authors */
/*
 * AF_UNIX sockets (unix(7)): socket, socketpair, bind (a path or an abstract name), listen, accept,
 * connect, shutdown, send/recv and poll, as Linux's net/unix/af_unix.c does them, for SOCK_STREAM,
 * SOCK_DGRAM and SOCK_SEQPACKET. sendmsg/recvmsg with SCM_RIGHTS and SCM_CREDENTIALS, and the socket
 * options come next.
 *
 * One struct usock per socket. An open socket's vnode holds one reference, a connected peer holds
 * one (s->peer), and a listener's backlog holds one for each connection not yet accepted (an
 * "embryo": the server side, made by connect() at once, with no vnode until accept() gives it one).
 * When a socket's vnode goes (usock_release, Linux's unix_release_sock), it leaves the bound-name
 * table, a stream or seqpacket peer can no longer send or receive (both directions shut down;
 * ECONNRESET if data was left unread or the connection was never accepted), the embryos on its
 * backlog are released the same way, and it drops its reference to the peer (the peer's reference
 * to it goes when the peer goes): no cycle is left. A datagram socket connected to one that closed
 * finds it closed at its next send (ECONNREFUSED) and is disconnected then.
 *
 * Every socket has one receive queue of messages (struct umsg, Linux's skbs on sk_receive_queue),
 * whatever its type: a datagram or seqpacket send queues one message and a recv takes one; a stream
 * send queues its bytes in messages of up to 32 KiB and a recv reads across them. A sender waits for
 * room while the receiver's queue holds its sndbuf's worth of bytes (and a datagram sender, too,
 * while a receiver not connected back to it holds more than max_dgram_qlen messages).
 *
 * Everything below is changed with interrupts off (one CPU), and user memory is only touched with
 * them on: a message is filled before it is queued and emptied after it is taken off the queue
 * (or through a bounce buffer for a stream read or a peek), as a user access may fault and sleep.
 */
#include <opaline/cred.h>
#include <opaline/errno.h>
#include <opaline/mm.h>
#include <opaline/net.h>
#include <opaline/proc.h>
#include <opaline/sched.h>
#include <opaline/spinlock.h>
#include <opaline/string.h>
#include <opaline/vfs.h>

#define UNIX_SNDBUF 212992     /* SO_SNDBUF and SO_RCVBUF: Linux's net.core.wmem_default */
#define UNIX_CHUNK 32768       /* a stream send queues messages of at most this, a recv copies as much */
#define UNIX_DGRAM_QLEN 10     /* net.unix.max_dgram_qlen */

#define RCV_SHUTDOWN 1
#define SEND_SHUTDOWN 2
#define SHUTDOWN_MASK 3

enum { US_UNCONNECTED, US_LISTENING, US_CONNECTED, US_CLOSED };

struct sock_cred {   /* what SO_PEERCRED reports: the process and its effective ids */
    u64 pid;
    u32 uid, gid;
};

/* A queued message: its data, and who sent it */
struct umsg {
    struct umsg *next;
    u32 len;                     /* bytes of data */
    u32 off;                     /* a stream message: the bytes recv has taken already */
    u32 size;                    /* what it counts against the receiver's queue */
    struct sock_addr from;       /* the sender's bound name (len 0: unnamed), as recvfrom reports it */
    struct sock_cred cred;       /* the sender's process and real ids (SCM_CREDENTIALS) */
    struct file **fds;           /* descriptors passed with it (SCM_RIGHTS; none yet) */
    u32 nfds;
    u8 data[];
};

struct usock {
    int type;                    /* SOCK_STREAM, SOCK_DGRAM or SOCK_SEQPACKET */
    int state;                   /* US_*; bound or not is addr.len != 0 */
    int refs;
    struct usock *peer;          /* connected to (referenced); kept after the peer closes */
    struct umsg *q_head, *q_tail;   /* the receive queue */
    u32 q_len, q_bytes;          /* its messages, and the sum of their sizes */
    u32 shutdown;                /* RCV_SHUTDOWN | SEND_SHUTDOWN */
    int so_error;                /* a pending error (ECONNRESET), reported once */
    struct usock *bl_head, *bl_tail, *bl_next;   /* listener: connections not yet accepted */
    u32 bl_len, backlog;
    struct sock_addr addr;       /* the bound name (len 0: unnamed); an accepted socket: the listener's */
    bool binding;                /* a bind() is creating the socket inode */
    struct vnode *bound_vn;      /* the socket inode of a path name (referenced while bound) */
    struct usock *bound_next;    /* bound_list */
    struct waitqueue wait;       /* readers, accept(), and senders and connect() waiting for room */
    struct sock_cred cred;       /* a listener's own, given to the clients that connect to it */
    struct sock_cred peer_cred;  /* the peer's, at connect() (SO_PEERCRED) */
    u32 sndbuf, rcvbuf;          /* SO_SNDBUF, SO_RCVBUF */
};

static struct usock *bound_list;   /* every bound socket */

static const struct vnode_ops unix_ops;

static u16 family_of(const struct sock_addr *a) { return (u16)(a->data[0] | a->data[1] << 8); }

static struct usock *usock_new(int type) {
    struct usock *s = kcalloc(1, sizeof *s);
    if (!s) return NULL;
    s->type = type;
    s->refs = 1;
    s->sndbuf = s->rcvbuf = UNIX_SNDBUF;
    return s;
}

/* A message of len bytes from s (the data still to be filled in), with s's name and credentials */
static struct umsg *msg_new(const struct usock *s, u64 len) {
    struct umsg *m = kmalloc(sizeof *m + len);
    if (!m) return NULL;
    const struct cred *cr = cred_current();
    m->next = NULL;
    m->len = (u32)len;
    m->off = 0;
    m->size = (u32)(sizeof *m + len);
    m->from = s->addr;
    m->cred = (struct sock_cred){.pid = thread_current()->process->pid, .uid = cr->uid, .gid = cr->gid};
    m->fds = NULL;
    m->nfds = 0;
    return m;
}

/* Frees a list of messages (interrupts on: passed descriptors will be put here) */
static void msg_free(struct umsg *m) {
    while (m) {
        struct umsg *n = m->next;
        kfree(m);
        m = n;
    }
}

/* The receive queue (interrupts off) */
static void q_push(struct usock *s, struct umsg *m) {
    m->next = NULL;
    if (s->q_tail) s->q_tail->next = m;
    else s->q_head = m;
    s->q_tail = m;
    s->q_len++;
    s->q_bytes += m->size;
}

static struct umsg *q_pop(struct usock *s) {
    struct umsg *m = s->q_head;
    s->q_head = m->next;
    if (!s->q_head) s->q_tail = NULL;
    s->q_len--;
    s->q_bytes -= m->size;
    m->next = NULL;
    return m;
}

static void usock_put(struct usock *s) {
    u64 f = irq_save();
    bool last = --s->refs == 0;
    irq_restore(f);
    if (!last) return;
    msg_free(s->q_head);
    kfree(s);
}

static void cred_now(struct sock_cred *c) {
    const struct cred *cr = cred_current();
    c->pid = thread_current()->process->pid;
    c->uid = cr->euid;
    c->gid = cr->egid;
}

static struct usock *sock_of(struct file *f) { return f->vn->ops == &unix_ops ? f->vn->priv : NULL; }

/* The socket's name as getsockname() reports it: unnamed is the family alone (length 2). */
static void name_of(const struct usock *s, struct sock_addr *out) {
    if (s->addr.len) {
        *out = s->addr;
        return;
    }
    memset(out, 0, sizeof *out);
    out->len = 2;
    out->data[0] = AF_UNIX;
}

/* Bound sockets (interrupts off): a path name by its inode, an abstract name byte by byte */
static struct usock *find_path(struct vnode *v) {
    for (struct usock *s = bound_list; s; s = s->bound_next)
        if (s->bound_vn == v) return s;
    return NULL;
}

static struct usock *find_abstract(const struct sock_addr *a) {
    for (struct usock *s = bound_list; s; s = s->bound_next)
        if (!s->bound_vn && s->addr.len == a->len && !memcmp(s->addr.data, a->data, a->len)) return s;
    return NULL;
}

static void usock_release(struct usock *s, bool embryo) {
    u64 f = irq_save();
    for (struct usock **pp = &bound_list; *pp; pp = &(*pp)->bound_next)
        if (*pp == s) {
            *pp = s->bound_next;
            break;
        }
    struct vnode *bvn = s->bound_vn;
    s->bound_vn = NULL;
    struct usock *peer = s->peer, *queue = s->bl_head;
    s->peer = NULL;
    s->bl_head = s->bl_tail = NULL;
    s->bl_len = 0;
    struct umsg *unread = s->q_head;
    s->q_head = s->q_tail = NULL;
    s->q_len = s->q_bytes = 0;
    s->state = US_CLOSED;
    s->shutdown = SHUTDOWN_MASK;
    if (peer && (s->type == SOCK_STREAM || s->type == SOCK_SEQPACKET)) {
        peer->shutdown = SHUTDOWN_MASK;
        if (unread || embryo) peer->so_error = ECONNRESET;
    }
    irq_restore(f);
    waitqueue_wake_all(&s->wait);
    if (peer) waitqueue_wake_all(&peer->wait);
    vfs_poll_notify();
    msg_free(unread);
    while (queue) {   /* connections never accepted: their clients see ECONNRESET */
        struct usock *e = queue;
        queue = e->bl_next;
        usock_release(e, true);
        usock_put(e);
    }
    if (peer) usock_put(peer);
    if (bvn) vnode_put(bvn);
}

/* ---- the socket's vnode ---------------------------------------------------------- */

/* unix_validate_addr: longer than the family, at most a sockaddr_un, and AF_UNIX */
static int check_addr(const struct sock_addr *a) {
    if (a->len <= 2 || a->len > UNIX_ADDR_MAX || family_of(a) != AF_UNIX) return -EINVAL;
    return 0;
}

/* unix_find_other: the socket bound to the name a (already checked), referenced. A path must name
   a socket inode the caller may write (-ENOENT, -EACCES...); another file, or one no socket is bound
   to: -ECONNREFUSED; a socket of another type: -EPROTOTYPE. */
static int find_other(const struct sock_addr *a, int type, struct usock **out) {
    struct vnode *v = NULL;
    if (a->data[2]) {
        int err = vfs_lookup((const char *)a->data + 2, thread_current()->process->cwd, &v);
        if (err) return err;
        err = vfs_permission(v, MAY_WRITE);
        if (!err && v->type != VN_SOCKET) err = -ECONNREFUSED;
        if (err) {
            vnode_put(v);
            return err;
        }
    }
    u64 fl = irq_save();
    struct usock *o = v ? find_path(v) : find_abstract(a);
    int err = !o ? -ECONNREFUSED : o->type != type ? -EPROTOTYPE : 0;
    if (!err) o->refs++;
    irq_restore(fl);
    vnode_put(v);
    *out = err ? NULL : o;
    return err;
}

/* A stream recv: as Linux's unix_stream_read_generic. Waits (unless io_nonblock) until something
   can be read, then takes what is queued, across messages, up to len; MSG_WAITALL waits for all of
   len, MSG_PEEK leaves the data in the queue. End of file once the receive side is shut down and
   the queue is empty; a pending error (ECONNRESET) is reported once before that. */
static i64 stream_recv(struct usock *s, void *out, u64 len, int flags, struct sock_addr *from) {
    if (from) from->len = 0;
    bool peek = flags & MSG_PEEK, nb = thread_current()->io_nonblock;
    u64 target = (flags & MSG_WAITALL) && !peek ? len : 1;
    u64 cap = MIN(len, (u64)UNIX_CHUNK);
    u8 *bounce = len ? kmalloc(cap) : NULL;
    if (len && !bounce) return -ENOMEM;
    u64 done = 0;
    i64 err = 0;
    for (;;) {
        u64 f = irq_save();
        if (s->state != US_CONNECTED) {   /* Linux: EINVAL, not ENOTCONN */
            irq_restore(f);
            err = -EINVAL;
            break;
        }
        while (!s->q_head && done < len) {
            if (done >= target) break;
            if (s->so_error) {
                err = -s->so_error;
                s->so_error = 0;
                break;
            }
            if (s->shutdown & RCV_SHUTDOWN) break;
            if (nb) {
                err = -EAGAIN;
                break;
            }
            if (waitqueue_wait_intr(&s->wait) < 0) {
                err = -EINTR;
                break;
            }
        }
        u64 want = err ? 0 : MIN(len - done, cap), got = 0;
        struct umsg *dead = NULL;
        for (struct umsg *m = s->q_head; m && got < want;) {
            u32 n = (u32)MIN((u64)(m->len - m->off), want - got);
            memcpy(bounce + got, m->data + m->off, n);
            got += n;
            if (peek) {
                m = m->next;
                continue;
            }
            m->off += n;
            if (m->off < m->len) break;
            struct umsg *x = q_pop(s);   /* m, read to its end */
            x->next = dead;
            dead = x;
            m = s->q_head;
        }
        if (got && from && !from->len && s->peer && s->peer->addr.len) *from = s->peer->addr;
        irq_restore(f);
        msg_free(dead);
        if (!got) break;
        memcpy((u8 *)out + done, bounce, got);
        done += got;
        if (!peek) {   /* room for the peer's sends */
            waitqueue_wake_all(&s->wait);
            vfs_poll_notify();
        }
        if (peek || done >= len) break;
    }
    kfree(bounce);
    return done ? (i64)done : err;
}

/* A stream send (unix_stream_sendmsg): into the peer's queue, in messages of up to 32 KiB, each
   waiting (unless io_nonblock: -EAGAIN, or the bytes sent so far) while the peer holds sndbuf bytes.
   -ENOTCONN without a peer, -EPIPE (and SIGPIPE unless MSG_NOSIGNAL, if nothing was sent) once
   either side shut it down or the peer closed. */
static i64 stream_send(struct usock *s, const void *in, u64 len, int flags) {
    bool nb = thread_current()->io_nonblock;
    u64 done = 0;
    i64 err = 0;
    do {
        u64 want = MIN(len - done, (u64)UNIX_CHUNK);
        struct umsg *m = NULL;
        if (want) {   /* filled before it is queued */
            m = msg_new(s, want);
            if (!m) {
                err = -ENOMEM;
                break;
            }
            memcpy(m->data, (const u8 *)in + done, want);
        }
        u64 f = irq_save();
        struct usock *o;
        for (;;) {
            o = s->peer;
            if (!o) {
                err = -ENOTCONN;
                break;
            }
            if ((s->shutdown & SEND_SHUTDOWN) || o->state == US_CLOSED || (o->shutdown & RCV_SHUTDOWN)) {
                err = -EPIPE;
                break;
            }
            if (!want || o->q_bytes < s->sndbuf) break;
            if (nb) {
                err = -EAGAIN;
                break;
            }
            if (waitqueue_wait_intr(&o->wait) < 0) {
                err = -EINTR;
                break;
            }
        }
        if (err) {
            irq_restore(f);
            msg_free(m);
            struct thread *t = thread_current();
            if (err == -EPIPE && !done && !(flags & MSG_NOSIGNAL) && t->process->user) signal_send_thread(t, SIGPIPE);
            break;
        }
        if (m) q_push(o, m);
        done += want;
        irq_restore(f);
        waitqueue_wake_all(&o->wait);
        vfs_poll_notify();
    } while (done < len);
    return done ? (i64)done : err;
}

/* A datagram send (unix_dgram_sendmsg), and a seqpacket one (unix_seqpacket_sendmsg: a pending
   error first, then -ENOTCONN unless connected; the address is ignored). One message, to `to` or
   else the peer, in Linux's order of checks: the address (-EINVAL), the size (-EMSGSIZE), no
   receiver (-ENOTCONN); then the receiver: closed (-ECONNREFUSED, and a datagram socket connected
   to it is disconnected; seqpacket: -EPIPE), connected to another socket (-EPERM), its receive side
   shut down (-EPIPE), its queue full (wait, or -EAGAIN). The socket's own SEND_SHUTDOWN is not
   looked at, as in Linux. */
static i64 dgram_send(struct usock *s, const void *in, u64 len, const struct sock_addr *to) {
    if (s->type == SOCK_SEQPACKET) {
        u64 f = irq_save();
        int e = s->so_error;
        s->so_error = 0;
        if (!e && s->state != US_CONNECTED) e = ENOTCONN;
        irq_restore(f);
        if (e) return -e;
        to = NULL;
    } else if (to && check_addr(to)) return -EINVAL;
    if (len > s->sndbuf - 32) return -EMSGSIZE;
    struct usock *o = NULL;
    if (to) {
        int e = find_other(to, s->type, &o);
        if (e) return e;
    } else {
        u64 f = irq_save();
        o = s->peer;
        if (o) o->refs++;
        irq_restore(f);
        if (!o) return -ENOTCONN;
    }
    struct umsg *m = msg_new(s, len);
    if (!m) {
        usock_put(o);
        return -ENOMEM;
    }
    memcpy(m->data, in, len);
    bool nb = thread_current()->io_nonblock;
    struct usock *drop = NULL;   /* the peer reference a disconnect gives up */
    i64 err = 0;
    u64 f = irq_save();
    for (;;) {
        if (o->state == US_CLOSED) {
            if (s->type == SOCK_SEQPACKET) err = -EPIPE;
            else {
                err = -ECONNREFUSED;
                if (s->peer == o) {
                    s->peer = NULL;
                    s->state = US_UNCONNECTED;
                    drop = o;
                }
            }
            break;
        }
        if (o->peer && o->peer != s) {
            err = -EPERM;
            break;
        }
        if (o->shutdown & RCV_SHUTDOWN) {
            err = -EPIPE;
            break;
        }
        if (o->q_bytes < s->sndbuf && (o->peer == s || o->q_len <= UNIX_DGRAM_QLEN)) break;
        if (nb) {
            err = -EAGAIN;
            break;
        }
        if (waitqueue_wait_intr(&o->wait) < 0) {
            err = -EINTR;
            break;
        }
    }
    if (!err) {
        q_push(o, m);
        m = NULL;
    }
    irq_restore(f);
    msg_free(m);
    if (!err) {
        waitqueue_wake_all(&o->wait);
        vfs_poll_notify();
    }
    if (drop) usock_put(drop);
    usock_put(o);
    return err ? err : (i64)len;
}

/* A datagram or seqpacket recv (unix_dgram_recvmsg; seqpacket: -ENOTCONN unless connected): one
   message, waiting for one unless io_nonblock. What does not fit in len is discarded (MSG_PEEK:
   left in the queue); the result is the bytes copied, or with MSG_TRUNC the message's length. *from
   gets the sender's bound name (len 0 if unnamed). End of file (0) with the receive side shut down
   and the queue empty; a pending error is reported once before that. */
static i64 dgram_recv(struct usock *s, void *out, u64 len, int flags, struct sock_addr *from) {
    if (from) from->len = 0;
    bool peek = flags & MSG_PEEK, nb = thread_current()->io_nonblock;
    u8 *bounce = NULL;
    if (peek && len) {
        bounce = kmalloc(MIN(len, (u64)UNIX_SNDBUF));
        if (!bounce) return -ENOMEM;
    }
    struct umsg *m = NULL;
    u64 real = 0, n = 0;
    i64 err = 0;
    u64 f = irq_save();
    for (;;) {
        if (s->type == SOCK_SEQPACKET && s->state != US_CONNECTED) {
            err = -ENOTCONN;
            break;
        }
        if (s->q_head) break;
        if (s->so_error) {
            err = -s->so_error;
            s->so_error = 0;
            break;
        }
        if (s->shutdown & RCV_SHUTDOWN) break;
        if (nb) {
            err = -EAGAIN;
            break;
        }
        if (waitqueue_wait_intr(&s->wait) < 0) {
            err = -EINTR;
            break;
        }
    }
    if (!err && s->q_head) {
        real = s->q_head->len;
        n = MIN(len, real);
        if (from) *from = s->q_head->from;
        if (peek) memcpy(bounce, s->q_head->data, n);
        else m = q_pop(s);
    }
    irq_restore(f);
    if (!err) {
        memcpy(out, m ? m->data : bounce, n);
        if (m) {   /* room for the senders */
            msg_free(m);
            waitqueue_wake_all(&s->wait);
            vfs_poll_notify();
        }
    }
    kfree(bounce);
    if (err) return err;
    return (i64)((flags & MSG_TRUNC) ? real : n);
}

/* The type's send and receive. to: sendto()'s address (NULL: none). */
static i64 sock_send(struct usock *s, const void *in, u64 len, int flags, const struct sock_addr *to) {
    return s->type == SOCK_STREAM ? stream_send(s, in, len, flags) : dgram_send(s, in, len, to);
}

static i64 sock_recv(struct usock *s, void *out, u64 len, int flags, struct sock_addr *from) {
    return s->type == SOCK_STREAM ? stream_recv(s, out, len, flags, from) : dgram_recv(s, out, len, flags, from);
}

static i64 unix_vn_read(struct vnode *v, u64 off, void *out, u64 n) {
    (void)off;
    return sock_recv(v->priv, out, n, 0, NULL);
}

static i64 unix_vn_write(struct vnode *v, u64 off, const void *in, u64 n) {
    (void)off;
    return sock_send(v->priv, in, n, 0, NULL);
}

static int unix_vn_stat(struct vnode *v, struct vnode_stat *st) {
    memset(st, 0, sizeof *st);
    st->ino = v->ino;
    st->mode = S_IFSOCK | 0777;   /* as Linux shows a socket's sockfs inode */
    st->links = 1;
    return 0;
}

/* unix_poll and unix_dgram_poll: a listener is readable with a connection pending; a stream or
   seqpacket socket that is not connected reports POLLHUP; writable when a send would not wait: the
   peer's queue has room (a datagram peer not connected back: at most max_dgram_qlen messages), or
   the peer can no longer take data (the send fails at once), or there is no peer. */
static u32 unix_vn_poll(struct vnode *v, u32 flags) {
    (void)flags;
    struct usock *s = v->priv;
    u64 f = irq_save();
    u32 m = 0;
    if (s->so_error) m |= POLLERR;
    if (s->shutdown == SHUTDOWN_MASK) m |= POLLHUP;
    if (s->shutdown & RCV_SHUTDOWN) m |= POLLRDHUP | POLLIN;
    if (s->state == US_LISTENING) {
        if (s->bl_len) m |= POLLIN;
    } else {
        if (s->q_head) m |= POLLIN;
        if (s->type != SOCK_DGRAM && s->state != US_CONNECTED) m |= POLLHUP;
        struct usock *o = s->peer;
        if (!o || o->state == US_CLOSED || (o->shutdown & RCV_SHUTDOWN) ||
            (o->q_bytes < s->sndbuf && (s->type != SOCK_DGRAM || o->peer == s || o->q_len <= UNIX_DGRAM_QLEN)))
            m |= POLLOUT;
    }
    irq_restore(f);
    return m;
}

static int unix_vn_statfs(struct vnode *v, struct vnode_statfs *out) {
    (void)v;
    *out = (struct vnode_statfs){.type = 0x534F434B, .bsize = 4096, .namelen = NAME_MAX};   /* SOCKFS_MAGIC */
    return 0;
}

static void unix_vn_release(struct vnode *v) {
    struct usock *s = v->priv;
    usock_release(s, false);
    usock_put(s);
    kfree(v);
}

static const struct vnode_ops unix_ops = {
    .read = unix_vn_read, .write = unix_vn_write, .stat = unix_vn_stat, .release = unix_vn_release,
    .poll = unix_vn_poll, .statfs = unix_vn_statfs};

/* An open file for s; takes over a reference to s (dropped, with the socket released, on failure). */
static int unix_file(struct usock *s, struct file **out) {
    static u64 next_ino = 1;
    struct vnode *v = kcalloc(1, sizeof *v);
    if (!v) {
        usock_release(s, false);
        usock_put(s);
        return -ENOMEM;
    }
    v->type = VN_SOCKET;
    v->refs = 1;
    v->ino = __atomic_fetch_add(&next_ino, 1, __ATOMIC_RELAXED);
    v->ops = &unix_ops;
    v->priv = s;
    *out = file_new(v, O_RDWR);   /* on failure it puts v, which releases s */
    return *out ? 0 : -ENOMEM;
}

/* ---- the calls ------------------------------------------------------------------- */

int unix_socket(int type, struct file **out) {
    if (type != SOCK_STREAM && type != SOCK_DGRAM && type != SOCK_SEQPACKET) return -ESOCKTNOSUPPORT;
    struct usock *s = usock_new(type);
    if (!s) return -ENOMEM;
    return unix_file(s, out);
}

int unix_socketpair(int type, struct file **a, struct file **b) {
    if (type != SOCK_STREAM && type != SOCK_DGRAM && type != SOCK_SEQPACKET) return -ESOCKTNOSUPPORT;
    struct usock *x = usock_new(type), *y = usock_new(type);
    if (!x || !y) {
        if (x) usock_put(x);
        if (y) usock_put(y);
        return -ENOMEM;
    }
    x->peer = y;
    y->peer = x;
    x->refs = y->refs = 2;
    x->state = y->state = US_CONNECTED;
    cred_now(&x->peer_cred);
    y->peer_cred = x->peer_cred;
    int e = unix_file(y, b);   /* on failure it released y, which dropped y's reference to x */
    if (e) {
        usock_release(x, false);
        usock_put(x);
        return e;
    }
    e = unix_file(x, a);
    if (e) file_put(*b);
    return e;
}

/* bind(): a path makes a socket inode there (-EADDRINUSE if the path exists); sun_path ends at its
   first NUL or at addrlen, and the name is kept as Linux keeps it (length 2 + strlen + 1). An
   abstract name (sun_path[0] == 0) is all addrlen bytes. addrlen 2 (the family alone) autobinds
   to an abstract name of 5 hex digits, as Linux does. -EINVAL if the socket is already bound. */
int unix_bind(struct file *f, const struct sock_addr *a) {
    struct usock *s = sock_of(f);
    if (!s) return -ENOTSOCK;
    bool autobind = a->len == 2 && family_of(a) == AF_UNIX;
    if (!autobind) {
        int e = check_addr(a);
        if (e) return e;
    }
    u64 fl = irq_save();
    int err = s->addr.len || s->binding ? -EINVAL : 0;
    if (!err) s->binding = true;
    irq_restore(fl);
    if (err) return err;

    struct sock_addr na;
    memset(&na, 0, sizeof na);
    struct vnode *v = NULL;
    if (!autobind && a->data[2]) {   /* a path */
        const char *path = (const char *)a->data + 2;
        na.len = (u32)(2 + strlen(path) + 1);
        memcpy(na.data, a->data, na.len);
        err = vfs_mksock(path, thread_current()->process->cwd, 0777, &v);
        fl = irq_save();
    } else {
        fl = irq_save();
        if (autobind) {
            static u32 order;
            na.len = 8;   /* family, NUL, 5 hex digits */
            na.data[0] = AF_UNIX;
            for (u32 tries = 0;; tries++) {
                if (tries > 0xFFFFF) {
                    err = -ENOSPC;
                    break;
                }
                for (int i = 0; i < 5; i++) na.data[3 + i] = (u8)"0123456789abcdef"[(order >> (16 - 4 * i)) & 0xF];
                order = (order + 1) & 0xFFFFF;
                if (!find_abstract(&na)) break;
            }
        } else {
            na.len = a->len;
            memcpy(na.data, a->data, a->len);
            if (find_abstract(&na)) err = -EADDRINUSE;
        }
    }
    if (!err) {
        s->addr = na;
        s->bound_vn = v;
        s->bound_next = bound_list;
        bound_list = s;
    }
    s->binding = false;
    irq_restore(fl);
    return err;
}

/* listen(): only on a bound stream socket (Linux does not autobind here: EINVAL) that is not
   connected; the backlog is clamped to SOMAXCONN, and the queue is full when it holds more. */
int unix_listen(struct file *f, int backlog) {
    struct usock *s = sock_of(f);
    if (!s) return -ENOTSOCK;
    if (s->type != SOCK_STREAM && s->type != SOCK_SEQPACKET) return -EOPNOTSUPP;
    if ((u32)backlog > SOMAXCONN) backlog = SOMAXCONN;
    struct sock_cred c;
    cred_now(&c);
    u64 fl = irq_save();
    int err = 0;
    if (!s->addr.len || (s->state != US_UNCONNECTED && s->state != US_LISTENING)) err = -EINVAL;
    else {
        s->backlog = (u32)backlog;
        s->state = US_LISTENING;
        s->cred = c;
    }
    irq_restore(fl);
    waitqueue_wake_all(&s->wait);   /* a bigger backlog lets waiting connects in */
    vfs_poll_notify();
    return err;
}

/* accept(): the oldest pending connection. Waits (interruptible) unless the listener is O_NONBLOCK. */
int unix_accept(struct file *f, struct file **out, struct sock_addr *peer) {
    struct usock *s = sock_of(f);
    if (!s) return -ENOTSOCK;
    if (s->type != SOCK_STREAM && s->type != SOCK_SEQPACKET) return -EOPNOTSUPP;
    bool nb = f->flags & O_NONBLOCK;
    struct usock *e = NULL;
    int err = 0;
    u64 fl = irq_save();
    for (;;) {
        if (s->state != US_LISTENING) {
            err = -EINVAL;
            break;
        }
        if (s->bl_head) break;
        if (nb) {
            err = -EAGAIN;
            break;
        }
        if (waitqueue_wait_intr(&s->wait) < 0) {
            err = -EINTR;
            break;
        }
    }
    if (!err) {
        e = s->bl_head;
        s->bl_head = e->bl_next;
        if (!s->bl_head) s->bl_tail = NULL;
        s->bl_len--;
        e->bl_next = NULL;
        name_of(e->peer, peer);   /* the client (kept even if it closed since) */
    }
    irq_restore(fl);
    if (err) return err;
    waitqueue_wake_all(&s->wait);   /* room in the backlog */
    vfs_poll_notify();
    return unix_file(e, out);
}

/* connect(): a path must name a socket inode the caller may write (-ENOENT, -EACCES...; another
   file or one no socket is bound to: -ECONNREFUSED), an abstract name a bound socket. The listener's
   server-side socket is made now and queued on its backlog; with the backlog full, connect waits
   for room (interruptible), or fails with -EAGAIN if the socket is O_NONBLOCK. */
/* connect() on a datagram socket (unix_dgram_connect): sets the default peer, which must not be
   connected to another socket (-EPERM); AF_UNSPEC disconnects. */
static int dgram_connect(struct usock *s, const struct sock_addr *a) {
    struct usock *o = NULL, *old = NULL;
    int err = 0;
    if (a->len < 2) return -EINVAL;
    if (family_of(a) != AF_UNSPEC) {
        err = check_addr(a);
        if (!err) err = find_other(a, s->type, &o);
        if (err) return err;
    }
    u64 fl = irq_save();
    if (!o) {
        old = s->peer;
        s->peer = NULL;
        s->state = US_UNCONNECTED;
    } else if (o->state == US_CLOSED) err = -ECONNREFUSED;
    else if (o->peer && o->peer != s) err = -EPERM;
    else {
        old = s->peer;
        s->peer = o;   /* takes over the reference */
        o = NULL;
        s->state = US_CONNECTED;
    }
    irq_restore(fl);
    if (o) usock_put(o);
    if (old) usock_put(old);
    return err;
}

int unix_connect(struct file *f, const struct sock_addr *a) {
    struct usock *s = sock_of(f);
    if (!s) return -ENOTSOCK;
    if (s->type == SOCK_DGRAM) return dgram_connect(s, a);
    int err = check_addr(a);
    if (err) return err;
    struct vnode *v = NULL;
    if (a->data[2]) {
        err = vfs_lookup((const char *)a->data + 2, thread_current()->process->cwd, &v);
        if (err) return err;
        err = vfs_permission(v, MAY_WRITE);
        if (!err && v->type != VN_SOCKET) err = -ECONNREFUSED;
        if (err) {
            vnode_put(v);
            return err;
        }
    }
    struct usock *e = usock_new(s->type);
    if (!e) {
        vnode_put(v);
        return -ENOMEM;
    }
    struct sock_cred me;
    cred_now(&me);
    bool nb = f->flags & O_NONBLOCK;
    u64 fl = irq_save();
    struct usock *l = v ? find_path(v) : find_abstract(a);
    if (l) l->refs++;
    for (;;) {
        if (l && l->type != s->type) {
            err = -EPROTOTYPE;
            break;
        }
        if (!l || l->state != US_LISTENING || (l->shutdown & RCV_SHUTDOWN)) {
            err = -ECONNREFUSED;
            break;
        }
        if (s->state != US_UNCONNECTED) {
            err = s->state == US_CONNECTED ? -EISCONN : -EINVAL;
            break;
        }
        if (l->bl_len <= l->backlog) break;
        if (nb) {
            err = -EAGAIN;
            break;
        }
        if (waitqueue_wait_intr(&l->wait) < 0) {
            err = -EINTR;
            break;
        }
    }
    if (!err) {
        e->state = US_CONNECTED;
        e->peer = s;
        s->refs++;
        e->addr = l->addr;
        e->peer_cred = me;
        e->refs++;   /* the backlog's and s->peer */
        s->peer = e;
        s->state = US_CONNECTED;
        s->peer_cred = l->cred;
        if (l->bl_tail) l->bl_tail->bl_next = e;
        else l->bl_head = e;
        l->bl_tail = e;
        l->bl_len++;
    }
    irq_restore(fl);
    if (!err) {
        waitqueue_wake_all(&l->wait);
        vfs_poll_notify();
        e = NULL;
    }
    if (l) usock_put(l);
    if (e) usock_put(e);
    vnode_put(v);
    return err;
}

/* shutdown(): SHUT_RD, SHUT_WR or both; on a connected stream socket the peer's opposite side too
   (SHUT_WR here: end of file there). Succeeds on a socket that is not connected, as in Linux. */
int unix_shutdown(struct file *f, int how) {
    struct usock *s = sock_of(f);
    if (!s) return -ENOTSOCK;
    if (how < SHUT_RD || how > SHUT_RDWR) return -EINVAL;
    u32 mode = (u32)how + 1;   /* SHUT_RD -> RCV_SHUTDOWN, SHUT_WR -> SEND_SHUTDOWN, SHUT_RDWR -> both */
    u64 fl = irq_save();
    s->shutdown |= mode;
    struct usock *o = s->peer;
    if (o && (s->type == SOCK_STREAM || s->type == SOCK_SEQPACKET)) {
        if (mode & RCV_SHUTDOWN) o->shutdown |= SEND_SHUTDOWN;
        if (mode & SEND_SHUTDOWN) o->shutdown |= RCV_SHUTDOWN;
    }
    if (o) o->refs++;
    irq_restore(fl);
    waitqueue_wake_all(&s->wait);
    if (o) {
        waitqueue_wake_all(&o->wait);
        usock_put(o);
    }
    vfs_poll_notify();
    return 0;
}

int unix_getname(struct file *f, bool peer, struct sock_addr *out) {
    struct usock *s = sock_of(f);
    if (!s) return -ENOTSOCK;
    u64 fl = irq_save();
    struct usock *t = peer ? s->peer : s;
    if (t) name_of(t, out);
    irq_restore(fl);
    return t ? 0 : -ENOTCONN;
}

i64 unix_send(struct file *f, const void *buf, u64 len, int flags, const struct sock_addr *to) {
    struct usock *s = sock_of(f);
    if (!s) return -ENOTSOCK;
    if (flags & MSG_OOB) return -EOPNOTSUPP;
    if (to && s->type == SOCK_STREAM) return s->state == US_CONNECTED ? -EISCONN : -EOPNOTSUPP;
    struct thread *t = thread_current();
    bool nb = t->io_nonblock;
    t->io_nonblock = (f->flags & O_NONBLOCK) || (flags & MSG_DONTWAIT);
    i64 r = sock_send(s, buf, len, flags, to);
    t->io_nonblock = nb;
    return r;
}

i64 unix_recv(struct file *f, void *buf, u64 len, int flags, struct sock_addr *from) {
    struct usock *s = sock_of(f);
    if (!s) return -ENOTSOCK;
    if (flags & MSG_OOB) return -EOPNOTSUPP;
    struct thread *t = thread_current();
    bool nb = t->io_nonblock;
    t->io_nonblock = (f->flags & O_NONBLOCK) || (flags & MSG_DONTWAIT);
    i64 r = sock_recv(s, buf, len, flags, from);
    t->io_nonblock = nb;
    return r;
}
