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

#endif
