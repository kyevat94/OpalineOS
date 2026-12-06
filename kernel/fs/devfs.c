/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 The OpalineOS authors */
/* /dev: console and tty (the terminal), null and zero, shm (shared memory, see devfs_mount_shm), input
   (the evdev devices, kernel/dev/evdev.c) and fb0 (the screen, kernel/dev/fbdev.c). */
#include <opaline/errno.h>
#include <opaline/input.h>
#include <opaline/string.h>
#include <opaline/vfs.h>

static i64 null_read(struct vnode *v, u64 off, void *buf, u64 len) {
    (void)v, (void)off, (void)buf, (void)len;
    return 0;
}

static i64 null_write(struct vnode *v, u64 off, const void *buf, u64 len) {
    (void)v, (void)off, (void)buf;
    return (i64)len;
}

static i64 zero_read(struct vnode *v, u64 off, void *buf, u64 len) {
    (void)v, (void)off;
    memset(buf, 0, len);
    return (i64)len;
}

static int dev_stat(struct vnode *v, struct vnode_stat *st) {
    memset(st, 0, sizeof *st);
    st->ino = v->ino;
    st->mode = v->type == VN_DIR ? 0x4000 | 0755 : 0x2000 | 0666;   /* S_IFDIR / S_IFCHR */
    st->links = 1;
    st->dev = 2;
    st->rdev = v->ino;
    return 0;
}

static const struct vnode_ops null_ops = {.read = null_read, .write = null_write, .stat = dev_stat};
static const struct vnode_ops zero_ops = {.read = zero_read, .write = null_write, .stat = dev_stat};

static struct vnode null_vnode = {.type = VN_CHARDEV, .refs = 1, .ino = 3, .ops = &null_ops};
static struct vnode zero_vnode = {.type = VN_CHARDEV, .refs = 1, .ino = 4, .ops = &zero_ops};

static struct {
    const char *name;
    struct vnode *(*get)(void);
} entries[7];
static unsigned entry_count;

static struct vnode *get_null(void) { return &null_vnode; }
static struct vnode *get_zero(void) { return &zero_vnode; }

static struct vnode devfs_root;

/* the shm directory: "." and ".." (6.2: the walk and getcwd come here for ".." of the directory mounted on it) */
static int empty_lookup(struct vnode *dir, const char *name, u32 len, struct vnode **out) {
    if (len == 1 && name[0] == '.') {
        vnode_ref(dir);
        *out = dir;
        return 0;
    }
    if (len == 2 && name[0] == '.' && name[1] == '.') {
        vnode_ref(&devfs_root);
        *out = &devfs_root;
        return 0;
    }
    return -ENOENT;
}
static int empty_readdir(struct vnode *dir, u64 *cookie, struct dir_entry *out) {
    (void)dir, (void)cookie, (void)out;
    return 0;
}
/* the mount point of /dev/shm: an empty directory, covered at boot by devfs_mount_shm */
static const struct vnode_ops shm_ops = {.lookup = empty_lookup, .readdir = empty_readdir, .stat = dev_stat};
static struct vnode shm_vnode = {.type = VN_DIR, .refs = 1, .ino = 5, .ops = &shm_ops};
static struct vnode *get_shm(void) { return &shm_vnode; }

/* the input directory: event0 (the keyboard) and event1 (the mouse) */
static const char *const input_names[] = {"event0", "event1"};

static int input_lookup(struct vnode *dir, const char *name, u32 len, struct vnode **out) {
    for (u32 i = 0; i < ARRAY_SIZE(input_names); i++)
        if (strlen(input_names[i]) == len && !memcmp(input_names[i], name, len)) {
            *out = evdev_node(i);
            vnode_ref(*out);
            return 0;
        }
    return empty_lookup(dir, name, len, out);   /* "." and ".." */
}

static int input_readdir(struct vnode *dir, u64 *cookie, struct dir_entry *out) {
    (void)dir;
    if (*cookie >= ARRAY_SIZE(input_names)) return 0;
    struct vnode *v = evdev_node((u32)*cookie);
    out->ino = v->ino;
    out->type = (u8)v->type;
    out->name_len = (u16)strlen(input_names[*cookie]);
    memcpy(out->name, input_names[*cookie], out->name_len + 1);
    (*cookie)++;
    return 1;
}

static const struct vnode_ops input_ops = {.lookup = input_lookup, .readdir = input_readdir, .stat = dev_stat};
static struct vnode input_vnode = {.type = VN_DIR, .refs = 1, .ino = 6, .ops = &input_ops};
static struct vnode *get_input(void) { return &input_vnode; }

static int devfs_lookup(struct vnode *dir, const char *name, u32 len, struct vnode **out) {
    for (unsigned i = 0; i < entry_count; i++)
        if (strlen(entries[i].name) == len && !memcmp(entries[i].name, name, len)) {
            *out = entries[i].get();
            vnode_ref(*out);
            return 0;
        }
    if (len == 1 && name[0] == '.') {
        vnode_ref(dir);
        *out = dir;
        return 0;
    }
    return -ENOENT;
}

static int devfs_readdir(struct vnode *dir, u64 *cookie, struct dir_entry *out) {
    (void)dir;
    if (*cookie >= entry_count) return 0;
    struct vnode *v = entries[*cookie].get();
    out->ino = v->ino;
    out->type = (u8)v->type;
    out->name_len = (u16)strlen(entries[*cookie].name);
    memcpy(out->name, entries[*cookie].name, out->name_len + 1);
    (*cookie)++;
    return 1;
}

static const struct vnode_ops dir_ops = {.lookup = devfs_lookup, .readdir = devfs_readdir, .stat = dev_stat};
static struct vnode devfs_root = {.type = VN_DIR, .refs = 1, .ino = 1, .ops = &dir_ops};

struct vnode *devfs_init(void) {
    entries[0].name = "console";
    entries[0].get = tty_vnode;
    entries[1].name = "tty";
    entries[1].get = tty_vnode;
    entries[2].name = "null";
    entries[2].get = get_null;
    entries[3].name = "zero";
    entries[3].get = get_zero;
    entries[4].name = "shm";
    entries[4].get = get_shm;
    entries[5].name = "input";
    entries[5].get = get_input;
    entry_count = 6;
    if (fbdev_node()) {   /* only where there is a screen */
        entries[6].name = "fb0";
        entries[6].get = fbdev_node;
        entry_count = 7;
    }
    return &devfs_root;
}

/* Removes everything in `dir` (subdirectories first, at most 8 levels deep); what cannot be
   removed stays. */
static void remove_contents(struct vnode *dir, int depth) {
    static struct dir_entry e;   /* boot time only: one thread */
    for (bool removed = true; removed;) {
        removed = false;
        u64 cookie = 0;
        while (!removed && dir->ops->readdir(dir, &cookie, &e) == 1) {
            if ((e.name_len == 1 && e.name[0] == '.') || (e.name_len == 2 && e.name[0] == '.' && e.name[1] == '.'))
                continue;
            struct vnode *child;
            u16 len = e.name_len;
            char name[NAME_MAX + 1];
            memcpy(name, e.name, len + 1);
            bool is_dir = e.type == VN_DIR;
            if (is_dir && depth < 8 && dir->ops->lookup(dir, name, len, &child) == 0) {
                remove_contents(child, depth + 1);
                vnode_put(child);
            }
            removed = dir->ops->remove(dir, name, len, is_dir) == 0;
        }
    }
}

/*
 * /dev/shm, where musl's shm_open() and sem_open() make their files: Linux mounts a tmpfs there.
 * OpalineOS mounts SHM_DIR, a directory on the root file system, on the empty devfs directory
 * "shm" (a bind mount: vfs_mount of a directory that is not a file system's root), so the files
 * there are ordinary EFS3 files, and MAP_SHARED mappings of them share their pages (the page cache).
 * At boot SHM_DIR is emptied (made if missing, replaced if it is not a directory) and set to
 * root:root 01777, as Linux's tmpfs: everyone may create files, only the owner removes them, and
 * nothing is left from the previous boot. ".." of /dev/shm is /dev; SHM_DIR itself cannot be
 * removed or replaced while it is mounted (EBUSY).
 */
#define SHM_DIR "/tmp/.shm"
int devfs_mount_shm(void) {
    struct vnode *v;
    int r = vfs_lookup_nofollow(SHM_DIR, NULL, &v);
    if (r == 0 && v->type != VN_DIR) {
        vnode_put(v);
        if ((r = vfs_remove(SHM_DIR, NULL, false)) < 0) return r;
        r = -ENOENT;
    }
    if (r == -ENOENT) {
        if ((r = vfs_mkdir(SHM_DIR, NULL, 01777)) < 0) return r;
        r = vfs_lookup_nofollow(SHM_DIR, NULL, &v);
    }
    if (r < 0) return r;
    remove_contents(v, 0);
    struct vnode_attr a = {.mask = ATTR_MODE | ATTR_UID | ATTR_GID, .mode = 01777, .uid = 0, .gid = 0};
    r = vfs_setattr(v, &a);
    if (r == 0) r = vfs_mount("/dev/shm", v);
    vnode_put(v);
    return r;
}
