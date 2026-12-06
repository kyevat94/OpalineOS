/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 The OpalineOS authors */
#include <opaline/cred.h>
#include <opaline/errno.h>
#include <opaline/mm.h>
#include <opaline/sched.h>
#include <opaline/string.h>
#include <opaline/uvm.h>
#include <opaline/vfs.h>

static struct vnode *root;

/* ---- references --------------------------------------------------------------- */

void vnode_ref(struct vnode *v) { __atomic_add_fetch(&v->refs, 1, __ATOMIC_ACQ_REL); }

void vnode_put(struct vnode *v) {
    if (!v) return;
    if (v->ops->put) {
        v->ops->put(v);
        return;
    }
    if (__atomic_sub_fetch(&v->refs, 1, __ATOMIC_ACQ_REL) > 0) return;
    if (v->ops->release) v->ops->release(v);
}

/* ---- names ---------------------------------------------------------------------- */

#include "../lib/nfc_table.h"

/*
 * NFC (UAX #15), as tools/efs3.py stores names (6.5): every code point is decomposed (full canonical
 * decomposition; Hangul syllables by rule), the combining marks of each run are put in the canonical order
 * (stable, by combining class), then each mark composes with the last starter unless a mark of the same or
 * a higher class, or a starter, came between (it is blocked). So the same name typed with its marks in any
 * order, or with a precomposed letter and the rest as marks, is the same file.
 */
#define H_SBASE 0xAC00
#define H_LBASE 0x1100
#define H_VBASE 0x1161
#define H_TBASE 0x11A7
#define H_LCOUNT 19
#define H_VCOUNT 21
#define H_TCOUNT 28
#define H_NCOUNT (H_VCOUNT * H_TCOUNT)
#define H_SCOUNT (H_LCOUNT * H_NCOUNT)

static u8 ccc_of(u32 cp) {
    u32 lo = 0, hi = ARRAY_SIZE(nfc_ccc);
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (cp < nfc_ccc[mid].first) hi = mid;
        else if (cp > nfc_ccc[mid].last) lo = mid + 1;
        else return nfc_ccc[mid].ccc;
    }
    return 0;
}

static const u32 *decomp_of(u32 cp, u32 *n) {
    u32 lo = 0, hi = ARRAY_SIZE(nfc_decomp);
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (cp < nfc_decomp[mid].cp) hi = mid;
        else if (cp > nfc_decomp[mid].cp) lo = mid + 1;
        else {
            *n = nfc_decomp[mid].len;
            return nfc_pool + nfc_decomp[mid].start;
        }
    }
    return NULL;
}

static u32 compose(u32 base, u32 mark) {
    if (base >= H_LBASE && base < H_LBASE + H_LCOUNT && mark >= H_VBASE && mark < H_VBASE + H_VCOUNT)
        return H_SBASE + ((base - H_LBASE) * H_VCOUNT + (mark - H_VBASE)) * H_TCOUNT;   /* L + V */
    if (base >= H_SBASE && base < H_SBASE + H_SCOUNT && (base - H_SBASE) % H_TCOUNT == 0 && mark > H_TBASE &&
        mark < H_TBASE + H_TCOUNT)
        return base + (mark - H_TBASE);   /* LV + T */
    u32 lo = 0, hi = ARRAY_SIZE(nfc_pairs);
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (nfc_pairs[mid].base == base && nfc_pairs[mid].mark == mark) return nfc_pairs[mid].composed;
        if (nfc_pairs[mid].base < base || (nfc_pairs[mid].base == base && nfc_pairs[mid].mark < mark)) lo = mid + 1;
        else hi = mid;
    }
    return 0;
}

static u32 utf8_encode(u32 cp, char *out) {
    if (cp < 0x80) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        out[0] = (char)(0xC0 | cp >> 6);
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = (char)(0xE0 | cp >> 12);
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | cp >> 18);
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

/* A name of NAME_MAX bytes decomposes to at most 1.5 code points a byte (U+01D5: 2 bytes, 3 code points) */
#define DECOMP_MAX (NAME_MAX * 3 / 2 + 1)

int vfs_normalize_name(const char *name, u32 len, char *out) {
    if (len == 0) return -ENOENT;
    u32 cps[DECOMP_MAX], n = 0;
    u8 cc[DECOMP_MAX];
    for (u32 i = 0; i < len;) {   /* decode and decompose */
        u8 c = (u8)name[i];
        u32 cp, need;
        if (c < 0x80) cp = c, need = 0;
        else if ((c & 0xE0) == 0xC0) cp = c & 0x1F, need = 1;
        else if ((c & 0xF0) == 0xE0) cp = c & 0x0F, need = 2;
        else if ((c & 0xF8) == 0xF0) cp = c & 0x07, need = 3;
        else return -EINVAL;
        if (i + need >= len + (need == 0)) return -EINVAL;
        for (u32 k = 1; k <= need; k++) {
            u8 cc8 = (u8)name[i + k];
            if ((cc8 & 0xC0) != 0x80) return -EINVAL;
            cp = cp << 6 | (cc8 & 0x3F);
        }
        static const u32 min_for[] = {0, 0x80, 0x800, 0x10000};
        if (cp < min_for[need] || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return -EINVAL;   /* overlong/invalid */
        if (cp == 0 || cp == '/') return -EINVAL;
        i += need + 1;
        u32 parts[3], k = 1;
        const u32 *d = parts;
        parts[0] = cp;
        if (cp >= H_SBASE && cp < H_SBASE + H_SCOUNT) {
            u32 s = cp - H_SBASE;
            parts[0] = H_LBASE + s / H_NCOUNT;
            parts[1] = H_VBASE + s % H_NCOUNT / H_TCOUNT;
            parts[2] = H_TBASE + s % H_TCOUNT;
            k = parts[2] == H_TBASE ? 2 : 3;
        } else {
            const u32 *t = decomp_of(cp, &k);
            if (t) d = t;
            else k = 1;
        }
        for (u32 j = 0; j < k; j++) {
            if (n == DECOMP_MAX) return -ENAMETOOLONG;
            cps[n] = d[j];
            cc[n++] = ccc_of(d[j]);
        }
    }
    for (u32 i = 1; i < n; i++)   /* canonical order: marks sorted by class, stable, never across a starter */
        for (u32 j = i; j > 0 && cc[j] && cc[j - 1] > cc[j]; j--) {
            u32 t = cps[j];
            cps[j] = cps[j - 1];
            cps[j - 1] = t;
            u8 tc = cc[j];
            cc[j] = cc[j - 1];
            cc[j - 1] = tc;
        }
    /* composition: 256 as the last class means no starter yet (nothing composes) */
    u32 starter = 0, kept = 1, last = cc[0] ? 256 : 0;
    for (u32 i = 1; i < n; i++) {
        u32 c = cps[i], composed = compose(cps[starter], c);
        if (composed && (last < cc[i] || last == 0)) {   /* not blocked: last == 0 means right after the starter */
            cps[starter] = composed;
            continue;
        }
        if (cc[i] == 0) starter = kept;
        last = cc[i];
        cps[kept++] = c;
    }
    u32 bytes = 0;
    for (u32 i = 0; i < kept; i++) {
        char tmp[4];
        u32 k = utf8_encode(cps[i], tmp);
        if (bytes + k > NAME_MAX) return -ENAMETOOLONG;
        memcpy(out + bytes, tmp, k);
        bytes += k;
    }
    out[bytes] = 0;
    return (int)bytes;
}

/* Self-test (E7.14): names and their NFC from Python's unicodedata; the number that came out wrong. */
u32 vfs_nfc_selftest(void) {
    u32 wrong = 0;
    for (u32 i = 0; i < ARRAY_SIZE(nfc_tests); i++) {
        char out[NAME_MAX + 1];
        int r = vfs_normalize_name(nfc_tests[i].in, (u32)strlen(nfc_tests[i].in), out);
        if (r != (int)strlen(nfc_tests[i].nfc) || memcmp(out, nfc_tests[i].nfc, (u64)r) != 0) wrong++;
    }
    return wrong;
}

static bool is_dot(const char *s, u32 len) { return (len == 1 && s[0] == '.') || (len == 2 && s[0] == '.' && s[1] == '.'); }

/* ---- mounts and lookup --------------------------------------------------------- */

void vfs_init(void) { root = NULL; }

int vfs_mount_root(struct vnode *r) {
    root = r;
    vnode_ref(r);
    return 0;
}

struct vnode *vfs_root(void) { return root; }

int vfs_mount(const char *path, struct vnode *fs_root) {
    struct vnode *dir;
    int r = vfs_lookup(path, NULL, &dir);
    if (r < 0) return r;
    if (dir->type != VN_DIR) {
        vnode_put(dir);
        return -ENOTDIR;
    }
    dir->mounted = fs_root;   /* the mount point keeps its reference */
    fs_root->covers = dir;
    vnode_ref(fs_root);
    return 0;
}

static int may(struct vnode *v, int want, bool real) {
    if (!v->ops->stat) return 0;
    struct vnode_stat st;
    int r = v->ops->stat(v, &st);
    if (r < 0) return r;
    return cred_may(cred_current(), st.mode, st.uid, st.gid, want, real) ? 0 : -EACCES;
}

int vfs_permission(struct vnode *v, int want) { return may(v, want, false); }

int vfs_setattr(struct vnode *v, const struct vnode_attr *attr) {
    if (!v->ops->setattr) return -EPERM;
    mutex_lock(&v->lock);   /* a directory's mode does not change between another call's checks and its change */
    int r = v->ops->setattr(v, attr);
    mutex_unlock(&v->lock);
    return r;
}

/*
 * The inode lock of a directory (6.13): a change of its entries holds it from its permission checks (write and
 * search, the sticky bit, a busy mount point) to the change, so no other change of the same directory, and no
 * chmod or chown of it, comes in between, as Linux holds the parent's i_rwsem. The walk to the directory
 * happens before; the checks look up the name again under the lock. A rename takes both directories, in
 * address order: no call holds one directory's lock while it waits for another's otherwise.
 */
static void dir_lock(struct vnode *d) { mutex_lock(&d->lock); }
static void dir_unlock(struct vnode *d) { mutex_unlock(&d->lock); }

static void dirs_lock(struct vnode *a, struct vnode *b) {
    if (a == b) return dir_lock(a);
    if ((u64)a > (u64)b) {
        struct vnode *t = a;
        a = b;
        b = t;
    }
    dir_lock(a);
    dir_lock(b);
}

static void dirs_unlock(struct vnode *a, struct vnode *b) {
    dir_unlock(a);
    if (b != a) dir_unlock(b);
}

/* Mode, owner and group of a file created in `parent`. */
static int new_attr(struct vnode *parent, int type, u32 mode, struct vnode_attr *a) {
    const struct cred *c = cred_current();
    struct vnode_stat st;
    int r = parent->ops->stat ? parent->ops->stat(parent, &st) : -EIO;
    if (r < 0) return r;
    a->mask = ATTR_MODE | ATTR_UID | ATTR_GID;
    a->mode = mode & 07777 & ~cred_umask();
    a->uid = c->euid;
    a->gid = c->egid;
    if (st.mode & S_ISGID) {   /* a set-group-id directory gives its group to new files */
        a->gid = st.gid;
        if (type == VN_DIR) a->mode |= S_ISGID;
    }
    return 0;
}

/* The sticky bit: in such a directory only root and the owners may delete or rename a file. */
static int sticky_ok(struct vnode *dir, const char *name, u32 len) {
    struct vnode_stat ds, ts;
    if (!dir->ops->stat || dir->ops->stat(dir, &ds) < 0 || !(ds.mode & S_ISVTX)) return 0;
    const struct cred *c = cred_current();
    if (c->euid == 0 || c->euid == ds.uid) return 0;
    struct vnode *t;
    if (dir->ops->lookup(dir, name, len, &t) < 0) return 0;   /* not there: the operation says so */
    int r = t->ops->stat && t->ops->stat(t, &ts) == 0 && ts.uid == c->euid ? 0 : -EPERM;
    vnode_put(t);
    return r;
}

/* One step of a path walk: `cur` (referenced) -> child (referenced). */
static int step(struct vnode *cur, const char *name, u32 len, struct vnode **next) {
    if (cur->type == VN_DIR && !(len == 1 && name[0] == '.')) {
        int r = may(cur, MAY_EXEC, false);   /* searching a directory needs its x bit */
        if (r < 0) return r;
    }
    if (len == 1 && name[0] == '.') {
        vnode_ref(cur);
        *next = cur;
        return 0;
    }
    if (len == 2 && name[0] == '.' && name[1] == '.') {
        if (cur == root) {
            vnode_ref(cur);
            *next = cur;
            return 0;
        }
        if (cur->covers) cur = cur->covers;   /* leave a mounted file system */
    }
    if (cur->type != VN_DIR) return -ENOTDIR;
    char norm[NAME_MAX + 1];
    int n = is_dot(name, len) ? (int)len : vfs_normalize_name(name, len, norm);
    if (n < 0) return n;
    if (is_dot(name, len)) memcpy(norm, name, len);
    struct vnode *child;
    int r = cur->ops->lookup(cur, norm, (u32)n, &child);
    if (r < 0) return r;
    if (child->mounted) {   /* enter the file system mounted here */
        struct vnode *m = child->mounted;
        vnode_ref(m);
        vnode_put(child);
        child = m;
    }
    *next = child;
    return 0;
}

#define SYMLINK_MAX 40

/*
 * Walks `path` from `cwd`, following symbolic links (a link's target replaces it in the
 * path: relative targets start from the link's directory). The last component is followed
 * only with W_FOLLOW, or if a slash comes after it (then it must also be a directory, as in
 * Linux). With W_PARENT, stops before the last component, returns its directory and copies
 * the name (raw) into `last` (NAME_MAX + 1 bytes), and into `last_slash` (if not NULL) whether a
 * slash came after it: the caller decides what that means. W_CREATE (with W_PARENT, for open with
 * O_CREAT) returns 0 and the file if the last component exists (a link to it followed with
 * W_FOLLOW, so a dangling link names the file to create), else 1 and its directory and name.
 */
#define W_PARENT 1
#define W_FOLLOW 2
#define W_CREATE 4

static int walk(const char *path, struct vnode *cwd, int flags, struct vnode **out, char *last, u32 *last_len,
                bool *last_slash) {
    bool want_parent = flags & W_PARENT, create = flags & W_CREATE;
    if (!root) return -ENOENT;
    if (!path[0]) return -ENOENT;
    char *buf = NULL;   /* the path once a link was expanded */
    int links = 0, r = 0;
    struct vnode *cur = (path[0] == '/' || !cwd) ? root : cwd;
    vnode_ref(cur);
    const char *p = path;
    for (;;) {
        while (*p == '/') p++;
        const char *start = p;
        while (*p && *p != '/') p++;
        u32 len = (u32)(p - start);
        const char *rest = p;
        while (*rest == '/') rest++;
        if (len == 0) break;                          /* trailing slash or the root itself */
        if (len > NAME_MAX) {
            r = -ENAMETOOLONG;
            goto fail;
        }
        bool final = !*rest, dir_slash = final && *p == '/';   /* "name/": must be a directory */
        if (create && dir_slash) {   /* O_CREAT cannot make a directory */
            r = -EISDIR;
            goto fail;
        }
        struct vnode *next;
        if (want_parent && final) {
            r = create ? step(cur, start, len, &next) : -ENOENT;
            if (r == -ENOENT) {
                memcpy(last, start, len);
                last[len] = 0;
                *last_len = len;
                if (last_slash) *last_slash = dir_slash;
                *out = cur;
                kfree(buf);
                return create ? 1 : 0;
            }
        } else {
            r = step(cur, start, len, &next);
        }
        if (r < 0) goto fail;
        if (next->type == VN_SYMLINK && (!final || dir_slash || (flags & W_FOLLOW))) {
            char *target = kmalloc(PATH_MAX), *nb = kmalloc(PATH_MAX);
            int n = !target || !nb ? -ENOMEM : ++links > SYMLINK_MAX ? -ELOOP
                  : next->ops->readlink ? next->ops->readlink(next, target, PATH_MAX - 1) : -EINVAL;
            vnode_put(next);
            u64 rlen = strlen(p);   /* from the slash on: a trailing slash stays */
            if (n == 0) n = -ENOENT;
            if (n > 0 && (u64)n + rlen >= PATH_MAX) n = -ENAMETOOLONG;
            if (n < 0) {
                kfree(target);
                kfree(nb);
                r = n;
                goto fail;
            }
            memcpy(nb, target, (u64)n);   /* the target, then what was left of the path */
            memcpy(nb + n, p, rlen);
            nb[(u64)n + rlen] = 0;
            kfree(target);
            kfree(buf);
            buf = nb;
            p = nb;
            if (nb[0] == '/') {   /* absolute target: from the root again */
                vnode_put(cur);
                cur = root;
                vnode_ref(cur);
            }
            continue;   /* a relative target starts from the link's directory, which is cur */
        }
        if (dir_slash && next->type != VN_DIR) {
            vnode_put(next);
            r = -ENOTDIR;
            goto fail;
        }
        vnode_put(cur);
        cur = next;
    }
    if (want_parent && !create) {   /* "/": there is no final name */
        r = -EINVAL;
        goto fail;
    }
    *out = cur;
    kfree(buf);
    return 0;
fail:
    vnode_put(cur);
    kfree(buf);
    return r;
}

int vfs_lookup(const char *path, struct vnode *cwd, struct vnode **out) {
    return walk(path, cwd, W_FOLLOW, out, NULL, NULL, NULL);
}

int vfs_lookup_nofollow(const char *path, struct vnode *cwd, struct vnode **out) {
    return walk(path, cwd, 0, out, NULL, NULL, NULL);
}

/* vfs_lookup_parent, and *slash: whether a slash followed the name ("name/"). */
static int lookup_parent(const char *path, struct vnode *cwd, struct vnode **parent, char *name, u32 *len, bool *slash) {
    char raw[NAME_MAX + 1];
    u32 raw_len;
    *slash = false;
    int r = walk(path, cwd, W_PARENT | W_FOLLOW, parent, raw, &raw_len, slash);
    if (r < 0) return r;
    if (is_dot(raw, raw_len)) {
        vnode_put(*parent);
        return -EINVAL;
    }
    int n = vfs_normalize_name(raw, raw_len, name);
    if (n < 0) {
        vnode_put(*parent);
        return n;
    }
    if ((*parent)->type != VN_DIR) {
        vnode_put(*parent);
        return -ENOTDIR;
    }
    *len = (u32)n;
    return 0;
}

int vfs_lookup_parent(const char *path, struct vnode *cwd, struct vnode **parent, char *name, u32 *len) {
    bool slash;
    return lookup_parent(path, cwd, parent, name, len, &slash);
}

/* For a name written with a trailing slash ("name/" asks for a directory): 0 if it is one, else
   -ENOENT or -ENOTDIR. As in Linux, a link there is not followed: "link/" is not a directory. */
static int must_be_dir(struct vnode *dir, const char *name, u32 len) {
    struct vnode *t;
    if (dir->ops->lookup(dir, name, len, &t) < 0) return -ENOENT;
    int r = t->type == VN_DIR ? 0 : -ENOTDIR;
    vnode_put(t);
    return r;
}

/* ---- open files ------------------------------------------------------------------ */

static u64 live_files;

u64 file_count(void) { return __atomic_load_n(&live_files, __ATOMIC_ACQUIRE); }

u32 vfs_test_fail_file_new;

struct file *file_new(struct vnode *v, u32 flags) {
    bool fail = vfs_test_fail_file_new && --vfs_test_fail_file_new == 0;   /* a self-test's simulated failure */
    struct file *f = fail ? NULL : kcalloc(1, sizeof *f);
    if (!f) {
        vnode_put(v);
        return NULL;
    }
    f->vn = v;
    f->flags = flags;
    f->refs = 1;
    __atomic_add_fetch(&live_files, 1, __ATOMIC_ACQ_REL);
    return f;
}

void file_pos_lock(struct file *f) {
    if (f->vn->type == VN_FILE) mutex_lock(&f->pos_lock);
}

void file_pos_unlock(struct file *f) {
    if (f->vn->type == VN_FILE) mutex_unlock(&f->pos_lock);
}

void file_ref(struct file *f) { __atomic_add_fetch(&f->refs, 1, __ATOMIC_ACQ_REL); }

void file_put(struct file *f) {
    if (!f || __atomic_sub_fetch(&f->refs, 1, __ATOMIC_ACQ_REL) > 0) return;
    if (f->vn->ops->close) f->vn->ops->close(f->vn, f->flags);
    vnode_put(f->vn);
    kfree(f);
    __atomic_sub_fetch(&live_files, 1, __ATOMIC_ACQ_REL);
}

/* open() with O_CREAT: the existing file, or a new one. As in Linux, a dangling link names the
   file to create, and with O_EXCL (or O_NOFOLLOW) a link is not followed: it exists. */
static int open_create(const char *path, struct vnode *cwd, u32 flags, u32 mode, struct vnode **out, bool *created) {
    int walk_flags = W_PARENT | W_CREATE | (flags & (O_EXCL | O_NOFOLLOW) ? 0 : W_FOLLOW);
    for (int tries = 0;; tries++) {
        struct vnode *parent;
        char raw[NAME_MAX + 1], name[NAME_MAX + 1];
        u32 raw_len;
        int r = walk(path, cwd, walk_flags, &parent, raw, &raw_len, NULL);
        if (r < 0) return r;
        if (r == 0) {   /* it exists */
            if (flags & O_EXCL) {
                vnode_put(parent);
                return -EEXIST;
            }
            *out = parent;
            return 0;
        }
        int len = vfs_normalize_name(raw, raw_len, name);
        struct vnode_attr attr;
        dir_lock(parent);
        r = len < 0 ? len : may(parent, MAY_WRITE | MAY_EXEC, false);
        if (r == 0) r = new_attr(parent, VN_FILE, mode, &attr);
        if (r == 0) r = parent->ops->create ? parent->ops->create(parent, name, (u32)len, VN_FILE, &attr, out) : -EPERM;
        dir_unlock(parent);
        vnode_put(parent);
        if (r == -EEXIST && !(flags & O_EXCL) && tries < 3) continue;   /* created meanwhile */
        *created = r == 0;
        return r;
    }
}

int vfs_open(const char *path, struct vnode *cwd, u32 flags, u32 mode, struct file **out) {
    struct vnode *v;
    bool created = false;
    int r = (flags & O_CREAT) ? open_create(path, cwd, flags, mode, &v, &created)
          : (flags & O_NOFOLLOW) ? vfs_lookup_nofollow(path, cwd, &v) : vfs_lookup(path, cwd, &v);
    if (r < 0) return r;
    if (v->type == VN_SYMLINK) {   /* only with O_NOFOLLOW: a link cannot be opened */
        vnode_put(v);
        return -ELOOP;
    }
    u32 acc = flags & O_ACCMODE;
    if (v->type == VN_DIR && (acc != O_RDONLY || (flags & O_CREAT))) {   /* O_CREAT on a directory too (Linux) */
        vnode_put(v);
        return -EISDIR;
    }
    if (!created) {   /* the creator may write its new file even if the mode says otherwise */
        int want = (acc != O_WRONLY ? MAY_READ : 0) | (acc != O_RDONLY || (flags & O_TRUNC) ? MAY_WRITE : 0);
        r = v->type == VN_PIPE ? 0 : may(v, want, false);
        if (r < 0) {
            vnode_put(v);
            return r;
        }
    }
    if ((flags & O_DIRECTORY) && v->type != VN_DIR) {
        vnode_put(v);
        return -ENOTDIR;
    }
    if (v->type == VN_SOCKET) {   /* a socket's name: only connect() uses it (Linux) */
        vnode_put(v);
        return -ENXIO;
    }
    if (v->type == VN_FIFO) return fifo_open(v, flags, out);
    if (v->ops->open) {   /* a vnode of this open's own replaces the node */
        struct vnode *nv;
        r = v->ops->open(v, flags, &nv);
        vnode_put(v);
        if (r < 0) return r;
        *out = file_new(nv, flags);
        return *out ? 0 : -ENOMEM;
    }
    /* O_TRUNC cuts a regular file whatever the access mode, as Linux does (6.10): the write permission it needs
       was checked above */
    if ((flags & O_TRUNC) && v->type == VN_FILE && v->ops->truncate) {
        r = vnode_truncate(v, 0);
        if (r < 0) {
            vnode_put(v);
            return r;
        }
    }
    *out = file_new(v, flags);
    return *out ? 0 : -ENOMEM;
}

/* ---- poll ------------------------------------------------------------------------------ */

static volatile u64 poll_generation;
static struct waitqueue poll_wq;

void vfs_poll_notify(void) {
    __atomic_add_fetch(&poll_generation, 1, __ATOMIC_ACQ_REL);
    waitqueue_wake_all(&poll_wq);
}

u64 vfs_poll_generation(void) { return __atomic_load_n(&poll_generation, __ATOMIC_ACQUIRE); }

struct waitqueue *vfs_poll_queue(void) { return &poll_wq; }

u32 file_poll(struct file *f) {
    u32 acc = f->flags & O_ACCMODE;
    u32 all = (acc != O_WRONLY ? POLLIN : 0) | (acc != O_RDONLY ? POLLOUT : 0);
    return f->vn->ops->poll ? f->vn->ops->poll(f->vn, f->flags) : all;
}

/* A file with shared mappings: its mapped pages hold the newest data (see opaline/uvm.h). */
i64 vnode_read_at(struct vnode *v, u64 offset, void *buf, u64 len) {
    if (!v->ops->read) return -EINVAL;
    struct memobj *obj = vnode_memobj_get(v);   /* referenced: the last munmap may free it meanwhile */
    i64 r = v->ops->read(v, offset, buf, len);
    if (obj) {
        /* what the mappings wrote replaces the file data (syncing every page here would make each read
           cost the whole cache) */
        if (r > 0) memobj_read(obj, offset, buf, (u64)r);
        memobj_put(obj);
    }
    return r;
}

#define WRITE_BOUNCE (16 * 1024)

/* A mapped file: the file and its cached pages change together under the cache's lock, so the data goes
   through a kernel buffer first. buf may be user memory, even a mapping of this very file, and must not be
   touched (faulted, or copied onto itself) under that lock. */
static i64 write_through_cache(struct memobj *obj, u64 offset, const void *buf, u64 len) {
    u8 small[512];   /* out of memory: slower, but the write still goes */
    u64 size = MIN(len, WRITE_BOUNCE);
    u8 *heap = kmalloc(size), *bounce = heap ? heap : small;
    if (!heap) size = MIN(size, sizeof small);
    i64 done = 0, r = 0;
    for (u64 n; (u64)done < len; done += r) {
        n = MIN(len - (u64)done, size);
        memcpy(bounce, (const u8 *)buf + done, n);
        r = memobj_write(obj, offset + (u64)done, bounce, n);
        if (r <= 0) break;
        if ((u64)r < n) {   /* short: what went is the result */
            done += r;
            break;
        }
    }
    kfree(heap);
    return done ? done : r;
}

i64 vnode_write_at(struct vnode *v, u64 offset, const void *buf, u64 len) {
    if (!v->ops->write) return -EINVAL;
    struct memobj *obj = len ? vnode_memobj_get(v) : NULL;
    if (obj) {
        i64 r = write_through_cache(obj, offset, buf, len);
        memobj_put(obj);
        return r;
    }
    i64 r = v->ops->write(v, offset, buf, len);   /* not mapped: straight from the caller's buffer */
    /* Mapped meanwhile: a fault may have cached the old data, which a later sync would write back over
       this write. Writing the same bytes again under the cache's lock puts file and cache in step, as if
       the write happened now. */
    if (r > 0 && (obj = vnode_memobj_get(v))) {
        write_through_cache(obj, offset, buf, (u64)r);
        memobj_put(obj);
    }
    return r;
}

int vnode_truncate(struct vnode *v, u64 size) {
    /* mapped: the cut and the zeroing in one step under the cache's lock, with no write() or sync between */
    struct memobj *obj = vnode_memobj_get(v);
    int r = obj ? memobj_truncate(obj, size) : v->ops->truncate(v, size);
    /* mapped meanwhile: the cache may hold the old data, and a write() may have gone in since. Cutting
       again under the cache's lock puts file and cache in step, as if the truncate happened now. */
    if (!obj && r == 0 && (obj = vnode_memobj_get(v))) r = memobj_truncate(obj, size);
    if (obj) memobj_put(obj);
    return r;
}

i64 file_read(struct file *f, void *buf, u64 len) {
    if ((f->flags & O_ACCMODE) == O_WRONLY) return -EBADF;
    if (!f->vn->ops->read) return -EINVAL;
    struct thread *t = thread_current();
    bool nb = t->io_nonblock;
    t->io_nonblock = f->flags & O_NONBLOCK;   /* pipes and the terminal look at it instead of waiting */
    file_pos_lock(f);   /* two threads reading through one open file never read the same bytes (6.4) */
    i64 r = vnode_read_at(f->vn, f->offset, buf, len);
    if (r > 0 && f->vn->type == VN_FILE) f->offset += (u64)r;
    file_pos_unlock(f);
    t->io_nonblock = nb;
    return r;
}

i64 file_write(struct file *f, const void *buf, u64 len) {
    if ((f->flags & O_ACCMODE) == O_RDONLY) return -EBADF;
    if (!f->vn->ops->write) return -EINVAL;
    /* A regular file (6.4): the offset lock, so writes through one open file (dup'ed, or shared by threads) each
       get their own bytes; and the inode lock, so an O_APPEND write finds the end and writes there with no other
       write in between, even through another open of the file, as Linux does. */
    bool reg = f->vn->type == VN_FILE;
    file_pos_lock(f);
    if (reg) mutex_lock(&f->vn->lock);
    i64 r = 0;
    if ((f->flags & O_APPEND) && reg) {
        struct vnode_stat st;
        r = f->vn->ops->stat(f->vn, &st);
        if (r == 0) f->offset = st.size;
    }
    struct thread *t = thread_current();
    bool nb = t->io_nonblock;
    t->io_nonblock = f->flags & O_NONBLOCK;
    if (r == 0) r = vnode_write_at(f->vn, f->offset, buf, len);
    t->io_nonblock = nb;
    if (r > 0 && reg) f->offset += (u64)r;
    if (reg) mutex_unlock(&f->vn->lock);
    file_pos_unlock(f);
    return r;
}

/* ---- path operations ---------------------------------------------------------------- */

int vfs_mkdir(const char *path, struct vnode *cwd, u32 mode) {
    struct vnode *parent, *v;
    char name[NAME_MAX + 1];
    u32 len;
    int r = vfs_lookup_parent(path, cwd, &parent, name, &len);
    if (r < 0) return r;
    struct vnode_attr attr;
    dir_lock(parent);
    r = may(parent, MAY_WRITE | MAY_EXEC, false);
    if (r == 0) r = new_attr(parent, VN_DIR, mode, &attr);
    if (r == 0) r = parent->ops->create ? parent->ops->create(parent, name, len, VN_DIR, &attr, &v) : -EPERM;
    dir_unlock(parent);
    vnode_put(parent);
    if (r == 0) vnode_put(v);
    return r;
}

/* A new inode of `type` (VN_FILE, VN_FIFO, VN_SOCKET) at `path`, as mknod: like symlink, "name/"
   asks for a directory, so it fails (EEXIST or ENOENT). out: the new vnode, or NULL to drop it. */
static int make_node(const char *path, struct vnode *cwd, int type, u32 mode, struct vnode **out) {
    struct vnode *parent, *v;
    char name[NAME_MAX + 1];
    u32 len;
    bool slash;
    int r = lookup_parent(path, cwd, &parent, name, &len, &slash);
    if (r < 0) return r;
    if (slash) {
        r = must_be_dir(parent, name, len) == -ENOENT ? -ENOENT : -EEXIST;
        vnode_put(parent);
        return r;
    }
    struct vnode_attr attr;
    dir_lock(parent);
    r = may(parent, MAY_WRITE | MAY_EXEC, false);
    if (r == 0) r = new_attr(parent, type, mode, &attr);
    if (r == 0 && type == VN_CHARDEV) {   /* device files: EEXIST first, then EPERM (no devices on EFS3) */
        r = parent->ops->lookup(parent, name, len, &v) == 0 ? -EEXIST : -EPERM;
        if (r == -EEXIST) vnode_put(v);
    }
    if (r == 0) r = parent->ops->create ? parent->ops->create(parent, name, len, type, &attr, &v) : -EPERM;
    dir_unlock(parent);
    vnode_put(parent);
    if (r == 0) {
        if (out) *out = v;
        else vnode_put(v);
    }
    return r;
}

int vfs_mknod(const char *path, struct vnode *cwd, u32 mode) {
    switch (mode & S_IFMT) {
    case 0:
    case S_IFREG: return make_node(path, cwd, VN_FILE, mode, NULL);
    case S_IFIFO: return make_node(path, cwd, VN_FIFO, mode, NULL);
    case S_IFSOCK: return make_node(path, cwd, VN_SOCKET, mode, NULL);
    case S_IFCHR:
    case S_IFBLK: return make_node(path, cwd, VN_CHARDEV, mode, NULL);
    case S_IFDIR: return -EPERM;   /* as Linux: mkdir makes directories */
    default: return -EINVAL;
    }
}

int vfs_mksock(const char *path, struct vnode *cwd, u32 mode, struct vnode **out) {
    int r = make_node(path, cwd, VN_SOCKET, mode, out);
    return r == -EEXIST ? -EADDRINUSE : r;
}

/* The last name in `path` is "." or ".." (trailing slashes aside). */
static bool ends_in_dot(const char *path) {
    u64 n = strlen(path);
    while (n > 1 && path[n - 1] == '/') n--;
    u64 at = n;
    while (at > 0 && path[at - 1] != '/') at--;
    return is_dot(path + at, (u32)(n - at));
}

int vfs_remove(const char *path, struct vnode *cwd, bool is_dir) {
    struct vnode *parent;
    char name[NAME_MAX + 1];
    u32 len;
    bool slash;
    int r = lookup_parent(path, cwd, &parent, name, &len, &slash);
    if (r == -EINVAL && !is_dir && ends_in_dot(path)) return -EISDIR;   /* unlink(".") (Linux); rmdir(".") stays EINVAL */
    if (r < 0) return r;
    if (slash && !is_dir) {   /* unlink("name/") removes nothing (Linux): ENOENT, EISDIR or ENOTDIR */
        r = must_be_dir(parent, name, len);
        vnode_put(parent);
        return r == 0 ? -EISDIR : r;
    }
    dir_lock(parent);   /* the checks and the removal in one step (6.13) */
    r = may(parent, MAY_WRITE | MAY_EXEC, false);
    if (r == 0) r = sticky_ok(parent, name, len);
    struct vnode *target;
    if (r == 0 && parent->ops->lookup(parent, name, len, &target) == 0) {
        bool busy = target->mounted != NULL || target->covers != NULL || target == root;
        vnode_put(target);
        if (busy) r = -EBUSY;
    }
    if (r == 0) r = parent->ops->remove ? parent->ops->remove(parent, name, len, is_dir) : -EPERM;
    dir_unlock(parent);
    vnode_put(parent);
    return r;
}

/* A mount point, a mounted directory (/dev/shm's) or the root cannot be replaced. */
static int not_busy(struct vnode *dir, const char *name, u32 len) {
    struct vnode *t;
    if (dir->ops->lookup(dir, name, len, &t) < 0) return 0;
    bool busy = t->mounted != NULL || t->covers != NULL || t == root;
    vnode_put(t);
    return busy ? -EBUSY : 0;
}

/* What is renamed (6.3): a mount point (a directory something is mounted on, as /dev) or the root cannot move,
   EBUSY as on Linux. The directory mounted elsewhere (/tmp/.shm, mounted on /dev/shm) may: as Linux's bind
   mount, the mount follows it. */
static int source_not_busy(struct vnode *dir, const char *name, u32 len) {
    struct vnode *t;
    if (dir->ops->lookup(dir, name, len, &t) < 0) return 0;   /* not there: the rename says so */
    bool busy = t->mounted != NULL || t == root;
    vnode_put(t);
    return busy ? -EBUSY : 0;
}

int vfs_rename(const char *old_path, const char *new_path, struct vnode *cwd) {
    return vfs_rename2(old_path, cwd, new_path, cwd);
}

/* renameat(): each relative name has its own base directory. */
int vfs_rename2(const char *old_path, struct vnode *old_cwd, const char *new_path, struct vnode *new_cwd) {
    struct vnode *od, *nd;
    char on[NAME_MAX + 1], nn[NAME_MAX + 1];
    u32 ol, nl;
    bool os, ns;
    int r = lookup_parent(old_path, old_cwd, &od, on, &ol, &os);
    if (r < 0) return r;
    r = lookup_parent(new_path, new_cwd, &nd, nn, &nl, &ns);
    if (r < 0) {
        vnode_put(od);
        return r;
    }
    if (od->fs != nd->fs) r = -EXDEV;
    else {
        dirs_lock(od, nd);   /* the checks and the rename in one step (6.13) */
        if ((os || ns) && (r = must_be_dir(od, on, ol)) < 0) {}   /* a slash on either name: only a directory moves */
        else if ((r = may(od, MAY_WRITE | MAY_EXEC, false)) < 0 || (r = may(nd, MAY_WRITE | MAY_EXEC, false)) < 0) {}
        else if ((r = sticky_ok(od, on, ol)) < 0 || (r = sticky_ok(nd, nn, nl)) < 0) {}
        else if ((r = source_not_busy(od, on, ol)) < 0) {}   /* a mount point stays where it is (6.3) */
        else if ((r = not_busy(nd, nn, nl)) < 0) {}   /* a directory may now replace an empty one */
        else r = od->ops->rename ? od->ops->rename(od, on, ol, nd, nn, nl) : -EPERM;
        dirs_unlock(od, nd);
    }
    vnode_put(od);
    vnode_put(nd);
    return r;
}

int vfs_stat(const char *path, struct vnode *cwd, struct vnode_stat *out) {
    struct vnode *v;
    int r = vfs_lookup(path, cwd, &v);
    if (r < 0) return r;
    r = v->ops->stat(v, out);
    vnode_put(v);
    return r;
}

int vfs_lstat(const char *path, struct vnode *cwd, struct vnode_stat *out) {
    struct vnode *v;
    int r = vfs_lookup_nofollow(path, cwd, &v);
    if (r < 0) return r;
    r = v->ops->stat(v, out);
    vnode_put(v);
    return r;
}

int vfs_symlink(const char *target, const char *path, struct vnode *cwd) {
    if (!target[0]) return -ENOENT;
    struct vnode *parent;
    char name[NAME_MAX + 1];
    u32 len;
    bool slash;
    int r = lookup_parent(path, cwd, &parent, name, &len, &slash);
    if (r < 0) return r;
    if (slash) {   /* "name/" asks for a directory, which symlink cannot make (Linux): EEXIST or ENOENT */
        r = must_be_dir(parent, name, len) == -ENOENT ? -ENOENT : -EEXIST;
        vnode_put(parent);
        return r;
    }
    struct vnode_attr attr;
    dir_lock(parent);
    r = may(parent, MAY_WRITE | MAY_EXEC, false);
    if (r == 0) r = new_attr(parent, VN_SYMLINK, 0777, &attr);
    attr.mode = 0777;   /* links are always rwx for everyone: the target's mode is what counts */
    if (r == 0) r = parent->ops->symlink ? parent->ops->symlink(parent, name, len, target, &attr) : -EPERM;
    dir_unlock(parent);
    vnode_put(parent);
    return r;
}

int vfs_readlink(const char *path, struct vnode *cwd, char *buf, u32 size) {
    struct vnode *v;
    int r = vfs_lookup_nofollow(path, cwd, &v);
    if (r < 0) return r;
    r = v->type == VN_SYMLINK && v->ops->readlink ? v->ops->readlink(v, buf, size) : -EINVAL;
    vnode_put(v);
    return r;
}

int vfs_link(const char *old_path, struct vnode *old_cwd, const char *new_path, struct vnode *new_cwd, bool follow) {
    struct vnode *v, *parent;
    int r = follow ? vfs_lookup(old_path, old_cwd, &v) : vfs_lookup_nofollow(old_path, old_cwd, &v);
    if (r < 0) return r;
    if (v->type == VN_DIR) {
        vnode_put(v);
        return -EPERM;   /* no hard links to directories */
    }
    char name[NAME_MAX + 1];
    u32 len;
    bool slash;
    r = lookup_parent(new_path, new_cwd, &parent, name, &len, &slash);
    if (r < 0) {
        vnode_put(v);
        return r;
    }
    dir_lock(parent);
    if (slash) r = must_be_dir(parent, name, len) == -ENOENT ? -ENOENT : -EEXIST;   /* as symlink */
    else r = may(parent, MAY_WRITE | MAY_EXEC, false);
    if (r == 0 && parent->fs != v->fs) r = -EXDEV;
    if (r == 0) r = parent->ops->link ? parent->ops->link(parent, name, len, v) : -EPERM;
    dir_unlock(parent);
    vnode_put(parent);
    vnode_put(v);
    return r;
}

int vfs_path_of(struct vnode *dir, char *out, u64 size) {
    char *tmp = kmalloc(CWD_MAX);
    struct dir_entry *de = kmalloc(sizeof *de);
    if (!tmp || !de) {
        kfree(tmp);
        kfree(de);
        return -ENOMEM;
    }
    u64 pos = CWD_MAX - 1;
    tmp[pos] = 0;
    struct vnode *cur = dir;
    vnode_ref(cur);
    int r = 0;
    for (int depth = 0; cur != root; depth++) {
        if (depth > CWD_MAX / 2) {
            r = -ELOOP;
            break;
        }
        if (cur->covers) {   /* the root of a mounted file system: continue from the mount point */
            struct vnode *c = cur->covers;
            vnode_ref(c);
            vnode_put(cur);
            cur = c;
            continue;
        }
        struct vnode *parent;
        r = cur->ops->lookup ? cur->ops->lookup(cur, "..", 2, &parent) : -ENOENT;
        if (r < 0) break;
        u64 cookie = 0;
        bool found = false;
        while ((r = parent->ops->readdir(parent, &cookie, de)) > 0)
            if (de->ino == cur->ino && !is_dot(de->name, de->name_len)) {
                found = true;
                break;
            }
        if (!found || pos < (u64)de->name_len + 2) {
            vnode_put(parent);
            r = r < 0 ? r : !found ? -ENOENT : -ENAMETOOLONG;
            break;
        }
        pos -= de->name_len;
        memcpy(tmp + pos, de->name, de->name_len);
        tmp[--pos] = '/';
        vnode_put(cur);
        cur = parent;
        r = 0;
    }
    vnode_put(cur);
    if (r == 0) {
        if (pos == CWD_MAX - 1) tmp[--pos] = '/';   /* the root itself */
        u64 n = CWD_MAX - pos;                      /* with the terminating zero */
        if (n > size) r = -ERANGE;
        else memcpy(out, tmp + pos, n);
    }
    kfree(tmp);
    kfree(de);
    return r;
}

int vfs_access(const char *path, struct vnode *cwd, int want, bool real_ids) {
    struct vnode *v;
    int r = vfs_lookup(path, cwd, &v);
    if (r < 0) return r;
    r = want ? may(v, want, real_ids) : 0;
    vnode_put(v);
    return r;
}

int vfs_read_file(const char *path, struct vnode *cwd, void **data, u64 *size) {
    struct vnode *v;
    int r = vfs_lookup(path, cwd, &v);
    if (r < 0) return r;
    r = vfs_read_vnode(v, data, size);
    vnode_put(v);
    return r;
}

int vfs_read_vnode(struct vnode *v, void **data, u64 *size) {
    struct vnode_stat st;
    int r;
    if (v->type != VN_FILE) r = v->type == VN_DIR ? -EISDIR : -EINVAL;
    else r = v->ops->stat(v, &st);
    if (r < 0) return r;
    void *buf = kmalloc(st.size ? st.size : 1);
    if (!buf) return -ENOMEM;
    i64 n = vnode_read_at(v, 0, buf, st.size);   /* with what shared mappings wrote, as read() sees it */
    if (n < 0 || (u64)n != st.size) {
        kfree(buf);
        return n < 0 ? (int)n : -EIO;
    }
    *data = buf;
    *size = st.size;
    return 0;
}
