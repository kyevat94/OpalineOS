/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 The OpalineOS authors */
/*
 * memfd_create (stage E8.3): a regular file that lives only in memory. Its pages are a memory object
 * (kernel/mm/uvm.c) with a size: read, write, ftruncate and mmap(MAP_SHARED) all go to the same pages, so
 * processes that share the descriptor (through fork, or over a unix socket with SCM_RIGHTS) share the
 * memory. The pages go with the last descriptor and the last mapping. The size bounds the page array
 * (at most MEMOBJ_ANON_MAX, 1 GiB, so 2 MiB): a mapping may be longer, but the pages past the size are
 * private zero pages, never kept (as for a file; Linux sends SIGBUS there).
 *
 * User memory is only copied outside the object's lock, through a bounce buffer: a copy to or from a
 * mapping of this very object would fault on that lock.
 */
#include <opaline/cred.h>
#include <opaline/errno.h>
#include <opaline/mm.h>
#include <opaline/string.h>
#include <opaline/time.h>
#include <opaline/uvm.h>
#include <opaline/vfs.h>

struct memfd {
    struct vnode vn;
    struct memobj *obj;   /* the descriptor's reference */
    u32 uid, gid;
    u64 ctime;
};

static u64 next_ino = 1;

#define BOUNCE PAGE_SIZE

static i64 memfd_rw(struct vnode *v, u64 offset, void *buf, u64 len, bool write) {
    struct memfd *m = v->priv;
    u8 *bounce = kmalloc(MIN(len, (u64)BOUNCE) ? MIN(len, (u64)BOUNCE) : 1);
    if (!bounce) return -ENOMEM;
    i64 done = 0, r = 0;
    while ((u64)done < len) {
        u64 n = MIN(len - (u64)done, (u64)BOUNCE);
        if (write) memcpy(bounce, (const u8 *)buf + done, n);
        r = memobj_anon_rw(m->obj, offset + (u64)done, bounce, n, write);
        if (r <= 0) break;
        if (!write) memcpy((u8 *)buf + done, bounce, (u64)r);
        done += r;
        if ((u64)r < n) break;
    }
    kfree(bounce);
    return done ? done : r;
}

static i64 memfd_read(struct vnode *v, u64 offset, void *buf, u64 len) { return memfd_rw(v, offset, buf, len, false); }
static i64 memfd_write(struct vnode *v, u64 offset, const void *buf, u64 len) {
    return memfd_rw(v, offset, (void *)buf, len, true);
}

static int memfd_truncate(struct vnode *v, u64 size) { return memobj_anon_resize(((struct memfd *)v->priv)->obj, size); }

static int memfd_stat(struct vnode *v, struct vnode_stat *st) {
    struct memfd *m = v->priv;
    memset(st, 0, sizeof *st);
    st->ino = v->ino;
    st->mode = 0100000 | 0777;   /* S_IFREG; Linux's memfd is 0777 too */
    st->links = 0;               /* no name: Linux reports 0 */
    mutex_lock(&m->obj->lock);
    st->size = m->obj->size;
    mutex_unlock(&m->obj->lock);
    st->blocks = ALIGN_UP(st->size, PAGE_SIZE) / 512;
    st->dev = 3;
    st->uid = m->uid;
    st->gid = m->gid;
    st->atime = st->mtime = st->ctime = m->ctime;
    return 0;
}

static int memfd_mmap(struct vnode *v, u64 offset, u64 len, bool shared, struct memobj **out) {
    (void)offset, (void)len, (void)shared;
    struct memfd *m = v->priv;
    memobj_ref(m->obj);
    *out = m->obj;
    return 0;
}

static void memfd_release(struct vnode *v) {
    struct memfd *m = v->priv;
    memobj_put(m->obj);   /* the mappings that remain keep the pages */
    kfree(m);
}

static const struct vnode_ops memfd_ops = {
    .read = memfd_read, .write = memfd_write, .truncate = memfd_truncate, .stat = memfd_stat, .mmap = memfd_mmap,
    .release = memfd_release};

int memfd_create_file(struct file **out) {
    struct memfd *m = kcalloc(1, sizeof *m);
    if (!m) return -ENOMEM;
    m->obj = memobj_new_anon(0);
    if (!m->obj) {
        kfree(m);
        return -ENOMEM;
    }
    m->uid = cred_current()->euid;
    m->gid = cred_current()->egid;
    m->ctime = time_realtime_ns();
    m->vn.type = VN_FILE;
    m->vn.refs = 1;   /* the open file's */
    m->vn.ino = __atomic_fetch_add(&next_ino, 1, __ATOMIC_RELAXED);
    m->vn.ops = &memfd_ops;
    m->vn.priv = m;
    struct file *f = file_new(&m->vn, O_RDWR);
    if (!f) {   /* file_new took over the reference and freed the vnode (release) */
        return -ENOMEM;
    }
    *out = f;
    return 0;
}
