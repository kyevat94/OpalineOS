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
 *
 * Descriptors in flight (SCM_RIGHTS, queued and not yet received) are counted, as Linux counts them:
 * per socket whose file is in flight (s->inflight, and the sockets with any are on inflight_list),
 * and per user that sent them (struct unix_ucount: more than RLIMIT_NOFILE, and a non-root sender
 * gets ETOOMANYREFS). A socket whose file is held only by messages in flight can be reached only by
 * receiving those messages; when they are all in queues of sockets like it (sockets passed over
 * themselves, or in a cycle), nothing can ever receive them and nothing frees them. unix_gc, Linux's
 * garbage collector for them (net/unix/garbage.c, the algorithm Linux had until 6.9), finds such
 * sockets and frees their queues, which drops the last references to their files.
 */
#include <opaline/cred.h>
#include <opaline/errno.h>
#include <opaline/mm.h>
#include <opaline/net.h>
#include <opaline/proc.h>
#include <opaline/sched.h>
#include <opaline/spinlock.h>
#include <opaline/string.h>
#include <opaline/time.h>
#include <opaline/vfs.h>

#define UNIX_SNDBUF 212992     /* SO_SNDBUF and SO_RCVBUF: Linux's net.core.wmem_default */
#define UNIX_BUF_MAX 212992    /* net.core.wmem_max and rmem_max: setsockopt stores up to twice this */
#define UNIX_MIN_SNDBUF 4608   /* SOCK_MIN_SNDBUF, SOCK_MIN_RCVBUF */
#define UNIX_MIN_RCVBUF 2304
#define OVERFLOW_ID 65534      /* SO_PEERCRED's ids without a peer */
#define UNIX_CHUNK 32768       /* a stream send queues messages of at most this, a recv copies as much */
#define UNIX_DGRAM_QLEN 10     /* net.unix.max_dgram_qlen */

#define RCV_SHUTDOWN 1
#define SEND_SHUTDOWN 2
#define SHUTDOWN_MASK 3

enum { US_UNCONNECTED, US_LISTENING, US_CONNECTED, US_CLOSED };

/* A queued message: its data, and who sent it */
struct umsg {
    struct umsg *next;
    u32 len;                     /* bytes of data */
    u32 off;                     /* a stream message: the bytes recv has taken already */
    u32 size;                    /* what it counts against the receiver's queue */
    struct sock_addr from;       /* the sender's bound name (len 0: unnamed), as recvfrom reports it */
    struct sock_cred cred;       /* the sender's process and real ids (SCM_CREDENTIALS) */
    struct file **fds;           /* descriptors passed with it (SCM_RIGHTS: a record boundary) */
    u32 nfds;
    u32 fd_uid;                  /* the sender's real uid: whose count of descriptors in flight they are */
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
    u64 rcvtimeo, sndtimeo;      /* SO_RCVTIMEO, SO_SNDTIMEO in ns (0: none) */
    bool passcred, reuseaddr, keepalive, linger_on;
    int linger, rcvlowat;
    u32 inflight;                /* entries of its file in queued messages (SCM_RIGHTS) */
    struct file *inflight_file;  /* that file (while inflight > 0) */
    struct usock *if_next, *if_prev;   /* inflight_list, while inflight > 0 */
    u32 gc_count;                /* unix_gc: inflight less the entries in other candidates' queues */
    bool gc_cand;                /* unix_gc: a candidate not (yet) found reachable */
    struct usock *gc_next;       /* unix_gc: its list of reachable sockets to scan */
};

static struct usock *bound_list;   /* every bound socket */

static const struct vnode_ops unix_ops;

static u16 family_of(const struct sock_addr *a) { return (u16)(a->data[0] | a->data[1] << 8); }

static u64 live_sockets;

/* Descriptors in flight (interrupts off): the sockets whose files are, and each user's count */
struct unix_ucount {
    struct unix_ucount *next;
    u32 uid, n;
};

static struct usock *inflight_list;
static u64 inflight_sockets;     /* on inflight_list */
static struct unix_ucount *ucounts;
static bool gc_running;

#define UNIX_INFLIGHT_TRIGGER_GC 16000   /* Linux's: so many sockets in flight start a collection */

u64 unix_socket_count(void) { return __atomic_load_n(&live_sockets, __ATOMIC_ACQUIRE); }

static struct usock *usock_new(int type) {
    struct usock *s = kcalloc(1, sizeof *s);
    if (!s) return NULL;
    s->type = type;
    s->refs = 1;
    s->sndbuf = s->rcvbuf = UNIX_SNDBUF;
    s->rcvlowat = 1;
    __atomic_add_fetch(&live_sockets, 1, __ATOMIC_ACQ_REL);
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
    m->fd_uid = cr->uid;
    return m;
}

static struct usock *sock_of(struct file *f);

static struct unix_ucount *ucount_of(u32 uid) {
    struct unix_ucount *u = ucounts;
    while (u && u->uid != uid) u = u->next;
    return u;
}

/* m's descriptors are queued (interrupts off): counted for the sockets among them and for the
   sender's user, whose count is *spare when it had none (made by unix_sendmsg) */
static void inflight_add(const struct umsg *m, struct unix_ucount **spare) {
    for (u32 i = 0; i < m->nfds; i++) {
        struct usock *t = sock_of(m->fds[i]);
        if (!t) continue;
        if (!t->inflight++) {
            t->if_prev = NULL;
            t->if_next = inflight_list;
            if (inflight_list) inflight_list->if_prev = t;
            inflight_list = t;
            inflight_sockets++;
        }
        t->inflight_file = m->fds[i];
    }
    struct unix_ucount *u = ucount_of(m->fd_uid);
    if (!u) {
        u = *spare;
        *spare = NULL;
        u->uid = m->fd_uid;
        u->n = 0;
        u->next = ucounts;
        ucounts = u;
    }
    u->n += m->nfds;
}

/* A message's descriptors leave the queues: received, or freed with the message (interrupts off) */
static void inflight_del(const struct umsg *m) {
    for (u32 i = 0; i < m->nfds; i++) {
        struct usock *t = sock_of(m->fds[i]);
        if (!t || --t->inflight) continue;
        if (t->if_prev) t->if_prev->if_next = t->if_next;
        else inflight_list = t->if_next;
        if (t->if_next) t->if_next->if_prev = t->if_prev;
        t->if_next = t->if_prev = NULL;
        t->inflight_file = NULL;
        inflight_sockets--;
    }
    struct unix_ucount **pp = &ucounts;
    while ((*pp)->uid != m->fd_uid) pp = &(*pp)->next;
    struct unix_ucount *u = *pp;
    u->n -= m->nfds;
    if (!u->n) {
        *pp = u->next;
        kfree(u);
    }
}

/* Frees a list of messages (interrupts on: passed descriptors will be put here) */
void unix_put_fds(struct file **fds, u32 n) {
    for (u32 i = 0; i < n; i++) file_put(fds[i]);
    kfree(fds);
}

static void msg_free(struct umsg *m) {
    while (m) {
        struct umsg *n = m->next;
        if (m->nfds) {   /* every message with descriptors was queued, so counted */
            u64 f = irq_save();
            inflight_del(m);
            irq_restore(f);
        }
        unix_put_fds(m->fds, m->nfds);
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
    __atomic_sub_fetch(&live_sockets, 1, __ATOMIC_ACQ_REL);
}

static void cred_now(struct sock_cred *c) {
    const struct cred *cr = cred_current();
    c->pid = thread_current()->process->pid;
    c->uid = cr->euid;
    c->gid = cr->egid;
}

/* Copies n bytes between a kernel buffer and the next bytes of a message's user buffers */
struct ucur {
    const struct uvec *iov;
    u32 i;
    u64 off;
};

static void cur_copy(struct ucur *c, void *k, u64 n, bool to_user) {
    while (n) {
        const struct uvec *v = &c->iov[c->i];
        u64 t = MIN(v->len - c->off, n);
        if (!t) {
            c->i++;
            c->off = 0;
            continue;
        }
        void *u = (void *)(v->base + c->off);
        if (to_user) memcpy(u, k, t);
        else memcpy(k, u, t);
        k = (u8 *)k + t;
        n -= t;
        c->off += t;
    }
}

/* The end of a wait with SO_RCVTIMEO or SO_SNDTIMEO (0: none) */
static u64 deadline_of(u64 timeo) { return timeo ? time_monotonic_ns() + timeo : 0; }

/* waitqueue_wait_intr until the deadline (0: none): 0, -EINTR, or -EAGAIN once it passed */
static int sock_wait(struct waitqueue *wq, u64 deadline) {
    if (!deadline) return waitqueue_wait_intr(wq);
    u64 now = time_monotonic_ns();
    if (now >= deadline) return -EAGAIN;
    int r = waitqueue_wait_timeout(wq, (deadline - now + 999999) / 1000000);
    return r == -ETIMEDOUT ? -EAGAIN : r;
}

/* The descriptors of the message at the head of the queue, for a recv (interrupts off): taken from
   it, or (MSG_PEEK) referenced again into pk */
static void take_fds(struct umsg *m, struct unix_msg *um, struct file **pk) {
    if (!m->nfds) return;
    um->nfds = m->nfds;
    if (pk) {
        for (u32 i = 0; i < m->nfds; i++) {
            pk[i] = m->fds[i];
            file_ref(pk[i]);
        }
        um->fds = pk;
        return;
    }
    inflight_del(m);
    um->fds = m->fds;
    m->fds = NULL;
    m->nfds = 0;
}

static bool cred_eq(const struct sock_cred *a, const struct sock_cred *b) {
    return a->pid == b->pid && a->uid == b->uid && a->gid == b->gid;
}

static struct usock *sock_of(struct file *f) { return f->vn->ops == &unix_ops ? f->vn->priv : NULL; }

/* ---- the garbage collector of sockets in flight (unix_gc) ---- */

/* Calls fn for each socket among the descriptors queued in s's receive queue, and, for a listener,
   in the queues of its connections not yet accepted (they come with it: only accept() reaches them) */
static void gc_scan(struct usock *s, void (*fn)(struct usock *, struct usock **), struct usock **work) {
    struct usock *e = s->state == US_LISTENING ? s->bl_head : NULL;
    for (struct usock *q = s; q; q = q == s ? e : q->bl_next)
        for (struct umsg *m = q->q_head; m; m = m->next)
            for (u32 i = 0; i < m->nfds; i++) {
                struct usock *t = sock_of(m->fds[i]);
                if (t && t->gc_cand) fn(t, work);
            }
}

static void gc_dec(struct usock *t, struct usock **work) {
    (void)work;
    t->gc_count--;
}

static void gc_reach(struct usock *t, struct usock **work) {
    t->gc_cand = false;
    t->gc_next = *work;
    *work = t;
}

/* Moves s's queue to the end of the list *tail points at (interrupts off) */
static void gc_take_queue(struct usock *s, struct umsg ***tail) {
    if (!s->q_head) return;
    **tail = s->q_head;
    *tail = &s->q_tail->next;
    s->q_head = s->q_tail = NULL;
    s->q_len = s->q_bytes = 0;
}

/* With interrupts off, so nothing changes meanwhile: the candidates are the sockets in flight whose
   file has no other reference (no descriptor, no call using it, no peek) and whose vnode has no other
   file. Each entry of a candidate in another candidate's queue is subtracted from its count; one with
   entries left is held by a queue that something can still read, so it is reachable, and so is every
   candidate in the queue of a reachable one. The others are garbage: their queues (and those of their
   connections not yet accepted) are taken, and freed with interrupts on, which puts their files and
   releases them. Not run inside itself (the release of a socket starts one). */
static void unix_gc(void) {
    u64 f = irq_save();
    if (gc_running || !inflight_list) {
        irq_restore(f);
        return;
    }
    gc_running = true;
    for (struct usock *s = inflight_list; s; s = s->if_next) {
        struct file *fl = s->inflight_file;
        s->gc_cand = fl->refs == (int)s->inflight && fl->vn->refs == 1;
        s->gc_count = s->inflight;
    }
    for (struct usock *s = inflight_list; s; s = s->if_next)
        if (s->gc_cand) gc_scan(s, gc_dec, NULL);
    struct usock *work = NULL;
    for (struct usock *s = inflight_list; s; s = s->if_next)
        if (s->gc_cand && s->gc_count) gc_reach(s, &work);
    while (work) {
        struct usock *s = work;
        work = s->gc_next;
        gc_scan(s, gc_reach, &work);
    }
    struct umsg *hit = NULL, **tail = &hit;
    for (struct usock *s = inflight_list; s; s = s->if_next) {
        if (!s->gc_cand) continue;
        s->gc_cand = false;
        gc_take_queue(s, &tail);
        if (s->state == US_LISTENING)
            for (struct usock *e = s->bl_head; e; e = e->bl_next) gc_take_queue(e, &tail);
    }
    irq_restore(f);
    msg_free(hit);
    f = irq_save();
    gc_running = false;
    irq_restore(f);
}

/* Before a send with descriptors: a collection when too many sockets are in flight, or when the
   sender's user is over its limit (what it sent may be garbage); then -ETOOMANYREFS if it still is */
static int inflight_check(void) {
    const struct cred *c = cred_current();
    for (int pass = 0;; pass++) {
        u64 f = irq_save();
        bool many = inflight_sockets > UNIX_INFLIGHT_TRIGGER_GC;
        struct unix_ucount *u = ucount_of(c->uid);
        bool over = c->euid != 0 && u && u->n > PROCESS_MAX_FDS;   /* RLIMIT_NOFILE */
        irq_restore(f);
        if (!over && (!many || pass)) return 0;
        if (pass) return -ETOOMANYREFS;
        unix_gc();
    }
}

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
        struct vnode *cwd = process_cwd(thread_current()->process);
        int err = vfs_lookup((const char *)a->data + 2, cwd, &v);
        vnode_put(cwd);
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

/* A stream recv: as Linux's unix_stream_read_generic. Waits (unless io_nonblock; SO_RCVTIMEO:
   -EAGAIN when it passes) until something can be read, then takes what is queued, across messages,
   up to um->len; MSG_WAITALL waits for all of it, MSG_PEEK leaves the data in the queue. A message
   carrying descriptors is a record boundary: the recv stops before it once it has bytes, and right
   after taking its descriptors; with SO_PASSCRED it does not join messages of different senders.
   End of file once the receive side is shut down and the queue is empty; a pending error
   (ECONNRESET) is reported once before that. */
static i64 stream_recv(struct usock *s, struct unix_msg *um, int flags, struct sock_addr *from) {
    if (from) from->len = 0;
    u64 len = um->len;
    struct ucur cur = {um->iov, 0, 0};
    bool peek = flags & MSG_PEEK, nb = thread_current()->io_nonblock;
    u64 deadline = deadline_of(s->rcvtimeo);
    u64 target = (flags & MSG_WAITALL) && !peek ? len : 1;
    u64 cap = MIN(len, (u64)UNIX_CHUNK);
    u8 *bounce = len ? kmalloc(cap) : NULL;
    struct file **pk = peek ? kmalloc(SCM_MAX_FD * sizeof *pk) : NULL;
    if ((len && !bounce) || (peek && !pk)) {
        kfree(bounce);
        kfree(pk);
        return -ENOMEM;
    }
    u64 done = 0;
    i64 err = 0;
    bool took = false, stop = false;   /* a message's credentials are in um->cred; a record ends */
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
            int e = sock_wait(&s->wait, deadline);
            if (e) {
                err = e;
                break;
            }
        }
        u64 want = err ? 0 : MIN(len - done, cap), got = 0;
        struct umsg *dead = NULL;
        for (struct umsg *m = s->q_head; m && got < want;) {
            if ((m->nfds && (done || got)) || (took && s->passcred && !cred_eq(&m->cred, &um->cred))) {
                stop = true;
                break;
            }
            if (!took) um->cred = m->cred;
            took = true;
            u32 n = (u32)MIN((u64)(m->len - m->off), want - got);
            memcpy(bounce + got, m->data + m->off, n);
            got += n;
            if (m->nfds) {
                take_fds(m, um, pk);
                if (pk) pk = NULL;
                stop = true;
            }
            if (peek) {
                if (stop) break;
                m = m->next;
                continue;
            }
            m->off += n;
            if (m->off < m->len) break;
            struct umsg *x = q_pop(s);   /* m, read to its end */
            x->next = dead;
            dead = x;
            m = stop ? NULL : s->q_head;
        }
        if (got && from && !from->len && s->peer && s->peer->addr.len) *from = s->peer->addr;
        irq_restore(f);
        msg_free(dead);
        if (!got) break;
        cur_copy(&cur, bounce, got, true);
        done += got;
        if (!peek) {   /* room for the peer's sends */
            waitqueue_wake_all(&s->wait);
            vfs_poll_notify();
        }
        if (peek || stop || done >= len) break;
    }
    kfree(bounce);
    kfree(pk);
    um->creds = took && s->passcred;
    return done ? (i64)done : err;
}

/* A stream send (unix_stream_sendmsg): into the peer's queue, in messages of up to 32 KiB, each
   waiting (unless io_nonblock: -EAGAIN, or the bytes sent so far; SO_SNDTIMEO likewise) while the
   peer holds sndbuf bytes. The first message carries the descriptors and every one the credentials.
   -ENOTCONN without a peer, -EPIPE (and SIGPIPE unless MSG_NOSIGNAL, if nothing was sent) once
   either side shut it down or the peer closed. */
static i64 stream_send(struct usock *s, struct unix_msg *um, int flags) {
    bool nb = thread_current()->io_nonblock;
    u64 deadline = deadline_of(s->sndtimeo);
    struct ucur cur = {um->iov, 0, 0};
    u64 len = um->len, done = 0;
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
            if (um->creds) m->cred = um->cred;
            cur_copy(&cur, m->data, want, false);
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
            int e = sock_wait(&o->wait, deadline);
            if (e) {
                err = e;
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
        if (m) {
            m->fds = um->fds;
            m->nfds = um->nfds;
            um->fds = NULL;
            um->nfds = 0;
            if (m->nfds) inflight_add(m, &um->uc_spare);
            q_push(o, m);
        }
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
static i64 dgram_send(struct usock *s, struct unix_msg *um, const struct sock_addr *to) {
    u64 len = um->len;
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
    if (um->creds) m->cred = um->cred;
    struct ucur cur = {um->iov, 0, 0};
    cur_copy(&cur, m->data, len, false);
    bool nb = thread_current()->io_nonblock;
    u64 deadline = deadline_of(s->sndtimeo);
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
        int e = sock_wait(&o->wait, deadline);
        if (e) {
            err = e;
            break;
        }
    }
    if (!err) {
        m->fds = um->fds;
        m->nfds = um->nfds;
        um->fds = NULL;
        um->nfds = 0;
        if (m->nfds) inflight_add(m, &um->uc_spare);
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
   message, waiting for one unless io_nonblock (SO_RCVTIMEO: -EAGAIN when it passes). What does not
   fit in um->len is discarded (MSG_PEEK: left in the queue) and MSG_TRUNC set in um->flags_out; the
   result is the bytes copied, or with MSG_TRUNC the message's length. The message's descriptors are
   handed back (MSG_PEEK: new references). *from gets the sender's bound name (len 0 if unnamed).
   End of file (0) with the receive side shut down and the queue empty; a pending error is reported
   once before that. */
static i64 dgram_recv(struct usock *s, struct unix_msg *um, int flags, struct sock_addr *from) {
    if (from) from->len = 0;
    u64 len = um->len;
    bool peek = flags & MSG_PEEK, nb = thread_current()->io_nonblock;
    u64 deadline = deadline_of(s->rcvtimeo);
    u8 *bounce = NULL;
    struct file **pk = NULL;
    if (peek) {
        bounce = len ? kmalloc(MIN(len, 2 * (u64)UNIX_BUF_MAX)) : NULL;
        pk = kmalloc(SCM_MAX_FD * sizeof *pk);
        if ((len && !bounce) || !pk) {
            kfree(bounce);
            kfree(pk);
            return -ENOMEM;
        }
    }
    struct umsg *m = NULL;
    u64 real = 0, n = 0;
    i64 err = 0;
    bool took = false;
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
        int e = sock_wait(&s->wait, deadline);
        if (e) {
            err = e;
            break;
        }
    }
    if (!err && s->q_head) {
        struct umsg *h = s->q_head;
        took = true;
        real = h->len;
        n = MIN(len, real);
        if (from) *from = h->from;
        um->cred = h->cred;
        if (peek) memcpy(bounce, h->data, n);
        else m = q_pop(s);
        take_fds(h, um, pk);
        if (um->fds == pk) pk = NULL;
    }
    irq_restore(f);
    if (!err) {
        struct ucur cur = {um->iov, 0, 0};
        cur_copy(&cur, m ? m->data : bounce, n, true);
        if (m) {   /* room for the senders */
            msg_free(m);
            waitqueue_wake_all(&s->wait);
            vfs_poll_notify();
        }
    }
    kfree(bounce);
    kfree(pk);
    if (err) return err;
    if (real > n) um->flags_out |= MSG_TRUNC;
    um->creds = took && s->passcred;
    return (i64)((flags & MSG_TRUNC) ? real : n);
}

/* The type's send and receive. to: sendto()'s address (NULL: none). */
static i64 sock_send(struct usock *s, struct unix_msg *um, int flags, const struct sock_addr *to) {
    return s->type == SOCK_STREAM ? stream_send(s, um, flags) : dgram_send(s, um, to);
}

static i64 sock_recv(struct usock *s, struct unix_msg *um, int flags, struct sock_addr *from) {
    return s->type == SOCK_STREAM ? stream_recv(s, um, flags, from) : dgram_recv(s, um, flags, from);
}

/* read() and write(), and send() and recv(): one buffer; descriptors received are closed */
static i64 sock_io(struct usock *s, void *buf, u64 len, int flags, struct sock_addr *addr, bool send) {
    struct uvec v = {(u64)buf, len};
    struct unix_msg um = {.iov = &v, .iovcnt = 1, .len = len};
    i64 r = send ? sock_send(s, &um, flags, addr) : sock_recv(s, &um, flags, addr);
    unix_put_fds(um.fds, um.nfds);
    return r;
}

static i64 unix_vn_read(struct vnode *v, u64 off, void *out, u64 n) {
    (void)off;
    return sock_io(v->priv, out, n, 0, NULL, false);
}

static i64 unix_vn_write(struct vnode *v, u64 off, const void *in, u64 n) {
    (void)off;
    return sock_io(v->priv, (void *)in, n, 0, NULL, true);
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
    if (__atomic_load_n(&inflight_sockets, __ATOMIC_RELAXED)) unix_gc();   /* as Linux's unix_release_sock */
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
        struct vnode *cwd = process_cwd(thread_current()->process);
        err = vfs_mksock(path, cwd, 0777, &v);
        vnode_put(cwd);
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

/* accept(): the oldest pending connection. Waits (interruptible; SO_RCVTIMEO: -EAGAIN when it
   passes) unless the listener is O_NONBLOCK. */
int unix_accept(struct file *f, struct file **out, struct sock_addr *peer) {
    struct usock *s = sock_of(f);
    if (!s) return -ENOTSOCK;
    if (s->type != SOCK_STREAM && s->type != SOCK_SEQPACKET) return -EOPNOTSUPP;
    bool nb = f->flags & O_NONBLOCK;
    u64 deadline = deadline_of(s->rcvtimeo);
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
        if ((err = sock_wait(&s->wait, deadline))) break;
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
        struct vnode *cwd = process_cwd(thread_current()->process);
        err = vfs_lookup((const char *)a->data + 2, cwd, &v);
        vnode_put(cwd);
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

i64 unix_sendmsg(struct file *f, struct unix_msg *um, int flags, const struct sock_addr *to) {
    struct usock *s = sock_of(f);
    if (!s) return -ENOTSOCK;
    if (flags & MSG_OOB) return -EOPNOTSUPP;
    if (to && s->type == SOCK_STREAM) return s->state == US_CONNECTED ? -EISCONN : -EOPNOTSUPP;
    if (um->nfds) {
        int e = inflight_check();
        if (e) return e;
        if (!(um->uc_spare = kmalloc(sizeof *um->uc_spare))) return -ENOMEM;
    }
    struct thread *t = thread_current();
    bool nb = t->io_nonblock;
    t->io_nonblock = (f->flags & O_NONBLOCK) || (flags & MSG_DONTWAIT);
    i64 r = sock_send(s, um, flags, to);
    t->io_nonblock = nb;
    kfree(um->uc_spare);
    um->uc_spare = NULL;
    return r;
}

i64 unix_recvmsg(struct file *f, struct unix_msg *um, int flags, struct sock_addr *from) {
    struct usock *s = sock_of(f);
    if (!s) return -ENOTSOCK;
    if (flags & MSG_OOB) return -EOPNOTSUPP;
    struct thread *t = thread_current();
    bool nb = t->io_nonblock;
    t->io_nonblock = (f->flags & O_NONBLOCK) || (flags & MSG_DONTWAIT);
    i64 r = sock_recv(s, um, flags, from);
    t->io_nonblock = nb;
    return r;
}

i64 unix_send(struct file *f, const void *buf, u64 len, int flags, const struct sock_addr *to) {
    struct uvec v = {(u64)buf, len};
    struct unix_msg um = {.iov = &v, .iovcnt = 1, .len = len};
    return unix_sendmsg(f, &um, flags, to);
}

i64 unix_recv(struct file *f, void *buf, u64 len, int flags, struct sock_addr *from) {
    struct uvec v = {(u64)buf, len};
    struct unix_msg um = {.iov = &v, .iovcnt = 1, .len = len};
    i64 r = unix_recvmsg(f, &um, flags, from);
    unix_put_fds(um.fds, um.nfds);
    return r;
}

/* ---- socket options (sock_getsockopt, sock_setsockopt) ---- */

int unix_getsockopt(struct file *f, int level, int name, void *val, int *len) {
    struct usock *s = sock_of(f);
    if (!s) return -ENOTSOCK;
    if (level != SOL_SOCKET) return -EOPNOTSUPP;   /* AF_UNIX has no protocol options */
    int v;
    u64 fl;
    switch (name) {
    case SO_TYPE: v = s->type; break;
    case SO_DOMAIN: v = AF_UNIX; break;
    case SO_PROTOCOL: v = 0; break;
    case SO_ERROR:
        fl = irq_save();
        v = s->so_error;
        s->so_error = 0;
        irq_restore(fl);
        break;
    case SO_ACCEPTCONN: v = s->state == US_LISTENING; break;
    case SO_SNDBUF: v = (int)s->sndbuf; break;
    case SO_RCVBUF: v = (int)s->rcvbuf; break;
    case SO_REUSEADDR: v = s->reuseaddr; break;
    case SO_KEEPALIVE: v = s->keepalive; break;
    case SO_PASSCRED: v = s->passcred; break;
    case SO_RCVLOWAT: v = s->rcvlowat; break;
    case SO_LINGER: {
        i32 l[2] = {s->linger_on, s->linger};
        memcpy(val, l, sizeof l);
        *len = sizeof l;
        return 0;
    }
    case SO_PEERCRED: {   /* a listener: its own (as Linux's listen); no peer: the overflow ids */
        struct sock_cred c = {0, OVERFLOW_ID, OVERFLOW_ID};
        fl = irq_save();
        if (s->state == US_LISTENING) c = s->cred;
        else if (s->peer_cred.pid) c = s->peer_cred;
        irq_restore(fl);
        i32 u[3] = {(i32)c.pid, (i32)c.uid, (i32)c.gid};
        memcpy(val, u, sizeof u);
        *len = sizeof u;
        return 0;
    }
    case SO_RCVTIMEO:
    case SO_SNDTIMEO: {
        u64 ns = name == SO_RCVTIMEO ? s->rcvtimeo : s->sndtimeo;
        i64 tv[2] = {(i64)(ns / 1000000000), (i64)(ns % 1000000000 / 1000)};
        memcpy(val, tv, sizeof tv);
        *len = sizeof tv;
        return 0;
    }
    default: return -ENOPROTOOPT;
    }
    memcpy(val, &v, sizeof v);
    *len = sizeof v;
    return 0;
}

/* A buffer size: at most twice the maximum, at least the minimum */
static u32 buf_size(int v, u32 min) {
    u32 x = MIN((u32)v, (u32)UNIX_BUF_MAX);
    return MAX(x * 2, min);
}

int unix_setsockopt(struct file *f, int level, int name, const void *val, int len) {
    struct usock *s = sock_of(f);
    if (!s) return -ENOTSOCK;
    if (level != SOL_SOCKET) return -EOPNOTSUPP;
    if (len < (int)sizeof(int)) return -EINVAL;
    int v;
    memcpy(&v, val, sizeof v);
    switch (name) {
    case SO_SNDBUF: s->sndbuf = buf_size(v, UNIX_MIN_SNDBUF); break;
    case SO_RCVBUF: s->rcvbuf = buf_size(v, UNIX_MIN_RCVBUF); break;
    case SO_REUSEADDR: s->reuseaddr = v != 0; break;
    case SO_KEEPALIVE: s->keepalive = v != 0; break;
    case SO_PASSCRED: s->passcred = v != 0; break;
    case SO_RCVLOWAT: s->rcvlowat = v < 0 ? 0x7fffffff : v ? v : 1; break;
    case SO_LINGER: {
        i32 l[2];
        if (len < (int)sizeof l) return -EINVAL;
        memcpy(l, val, sizeof l);
        s->linger_on = l[0] != 0;
        if (l[0]) s->linger = l[1];
        break;
    }
    case SO_RCVTIMEO:
    case SO_SNDTIMEO: {   /* sock_set_timeout: 0 is no timeout, a negative one does not wait */
        i64 tv[2];
        if (len < (int)sizeof tv) return -EINVAL;
        memcpy(tv, val, sizeof tv);
        if (tv[1] < 0 || tv[1] >= 1000000) return -EDOM;
        u64 ns;
        if (tv[0] < 0) ns = 1;
        else if (tv[0] >= 1000000000) ns = 0;   /* beyond the scheduler's limit: none */
        else ns = (u64)tv[0] * 1000000000 + (u64)tv[1] * 1000;
        if (name == SO_RCVTIMEO) s->rcvtimeo = ns;
        else s->sndtimeo = ns;
        break;
    }
    default: return -ENOPROTOOPT;
    }
    return 0;
}
