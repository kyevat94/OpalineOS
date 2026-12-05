/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 The OpalineOS authors */
/*
 * Sockets (stage E7.5): AF_UNIX, as unix(7) describes it (kernel/net/unix.c). The system call
 * wrappers in kernel/proc/syscalls.c copy addresses and check user buffers; the functions below take
 * kernel copies of the addresses and buffers the caller already checked.
 */
#ifndef OPALINE_NET_H
#define OPALINE_NET_H

#include <opaline/types.h>
#include <opaline/vfs.h>

/* Linux's values */
#define AF_UNSPEC 0
#define AF_UNIX 1
#define AF_INET 2
#define AF_INET6 10

#define SOCK_STREAM 1
#define SOCK_DGRAM 2
#define SOCK_RAW 3
#define SOCK_SEQPACKET 5
#define SOCK_MAX 11            /* types above SOCK_PACKET (10): EINVAL */
#define SOCK_TYPE_MASK 0xF
#define SOCK_NONBLOCK O_NONBLOCK
#define SOCK_CLOEXEC O_CLOEXEC

#define MSG_OOB 0x1
#define MSG_PEEK 0x2
#define MSG_TRUNC 0x20
#define MSG_DONTWAIT 0x40
#define MSG_WAITALL 0x100
#define MSG_NOSIGNAL 0x4000
#define MSG_CTRUNC 0x8
#define MSG_WAITFORONE 0x10000
#define MSG_CMSG_CLOEXEC 0x40000000

#define SOL_SOCKET 1
#define SO_REUSEADDR 2
#define SO_TYPE 3
#define SO_ERROR 4
#define SO_SNDBUF 7
#define SO_RCVBUF 8
#define SO_KEEPALIVE 9
#define SO_LINGER 13
#define SO_PASSCRED 16
#define SO_PEERCRED 17
#define SO_RCVLOWAT 18
#define SO_RCVTIMEO 20
#define SO_SNDTIMEO 21
#define SO_ACCEPTCONN 30
#define SO_PROTOCOL 38
#define SO_DOMAIN 39

#define SCM_RIGHTS 1
#define SCM_CREDENTIALS 2
#define SCM_MAX_FD 253         /* descriptors in one SCM_RIGHTS message */
#define UIO_MAXIOV 1024

#define SHUT_RD 0
#define SHUT_WR 1
#define SHUT_RDWR 2

#define POLLRDHUP 0x2000

#define SOMAXCONN 4096         /* listen() backlogs are clamped to it, as Linux's net.core.somaxconn */
#define UNIX_ADDR_MAX 110      /* sizeof(struct sockaddr_un): sun_family + sun_path[108] */
#define SOCKADDR_MAX 128       /* sizeof(struct sockaddr_storage): longer addresses are EINVAL */

/* A socket address: `len` bytes of a struct sockaddr (the family first). As copied from the user,
   len is the caller's addrlen (at most SOCKADDR_MAX) and the byte after it is 0; as returned, len is
   what Linux reports (an unnamed AF_UNIX socket: 2 from getsockname/getpeername/accept, 0 from recvfrom). */
struct sock_addr {
    u32 len;
    u8 data[SOCKADDR_MAX + 1];
};

/* socket(AF_UNIX, type, 0) without the flags: type already checked against SOCK_MAX. -ESOCKTNOSUPPORT
   for a type not implemented. */
int unix_socket(int type, struct file **out);
int unix_socketpair(int type, struct file **a, struct file **b);
/* The calls on an AF_UNIX socket file (-ENOTSOCK for another file) */
int unix_bind(struct file *f, const struct sock_addr *a);
int unix_listen(struct file *f, int backlog);
/* accept(): waits for a connection (unless f is O_NONBLOCK); *peer gets the client's address. */
int unix_accept(struct file *f, struct file **out, struct sock_addr *peer);
int unix_connect(struct file *f, const struct sock_addr *a);
int unix_shutdown(struct file *f, int how);
int unix_getname(struct file *f, bool peer, struct sock_addr *out);
/* send/recv with MSG_* flags; to: sendto()'s address (NULL: none). *from (may be NULL) gets the
   sender's address (len 0 if unnamed or nothing was received). */
i64 unix_send(struct file *f, const void *buf, u64 len, int flags, const struct sock_addr *to);
i64 unix_recv(struct file *f, void *buf, u64 len, int flags, struct sock_addr *from);

/* A process and its ids: SO_PEERCRED's (effective ids), SCM_CREDENTIALS' (what the sender gave, by
   default its real ids) */
struct sock_cred {
    u64 pid;
    u32 uid, gid;
};

/* A user buffer (checked by the caller) */
struct uvec {
    u64 base, len;
};

/* sendmsg/recvmsg: the data in iovcnt user buffers (len bytes in all), and the ancillary data.
   fds: an array of SCM_MAX_FD file pointers (kmalloc'd) holding nfds references. A send takes the
   array and its references when it queues them (fds then NULL, nfds 0); a recv hands back the
   descriptors received; either way the caller puts what is left with unix_put_fds. creds: on a send,
   cred is the SCM_CREDENTIALS to send (already checked); on a recv, the receiver has SO_PASSCRED
   and cred is the message's. flags_out: MSG_TRUNC (a datagram was cut short). uc_spare: unix.c's
   own (a sender's count of descriptors in flight, made before the send in case it has none). */
struct unix_ucount;
struct unix_msg {
    const struct uvec *iov;
    u32 iovcnt;
    u64 len;
    struct file **fds;
    u32 nfds;
    bool creds;
    struct sock_cred cred;
    int flags_out;
    struct unix_ucount *uc_spare;
};
/* A send with descriptors: -ETOOMANYREFS when the sender's user (its real uid) already has more than
   RLIMIT_NOFILE descriptors in flight (queued and not yet received), as Linux's too_many_unix_fds;
   root is not limited. */
i64 unix_sendmsg(struct file *f, struct unix_msg *m, int flags, const struct sock_addr *to);
i64 unix_recvmsg(struct file *f, struct unix_msg *m, int flags, struct sock_addr *from);
void unix_put_fds(struct file **fds, u32 n);   /* interrupts on */
/* getsockopt/setsockopt: val is a kernel buffer (get: 16 bytes, *len gets the value's length; set:
   the first MIN(len, 16) bytes of the user's). Level SOL_SOCKET only (-EOPNOTSUPP), unknown
   options -ENOPROTOOPT. */
int unix_getsockopt(struct file *f, int level, int name, void *val, int *len);
int unix_setsockopt(struct file *f, int level, int name, const void *val, int len);

u64 unix_socket_count(void);   /* sockets not yet freed (for the self-tests) */

#endif
