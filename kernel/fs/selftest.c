/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 The OpalineOS authors */
/*
 * EFS3 self-test (stage E7.9), run with the other boot self-tests. It mounts small file systems on a
 * disk in memory, which it can fill with anything and make fail:
 *   1. good images mount (with a journal and without one) and keep what is written;
 *   2. a superblock whose areas overlap, or do not fit, is refused;
 *   3. a journal transaction that no kernel could have written is refused or ignored;
 *   4. a directory record whose name does not fit it is an error;
 *   5. the biggest file size: what reaches it, and a file already on the disk that is bigger;
 *   6. writes report a failed read or write of the disk as EIO, and a full disk as ENOSPC;
 *   7. no memory is lost.
 * The images are made here, independently of efs3.c's structures (the format is in tools/efs3.py).
 */
#include <opaline/block.h>
#include <opaline/console.h>
#include <opaline/errno.h>
#include <opaline/mm.h>
#include <opaline/panic.h>
#include <opaline/string.h>
#include <opaline/vfs.h>

#define FAIL(...)                          \
    do {                                   \
        console_set_color(COLOR_ERROR);    \
        kprintf("  FAILED: " __VA_ARGS__); \
        kprintf("\n");                     \
        return false;                      \
    } while (0)

/* ---- the disk: blocks never written read as zeros ------------------------------------- */

#define DISK_BLOCKS 1400          /* what the device holds; the file system may be smaller */
#define NO_BLOCK ~0ULL

static u64 page_of[DISK_BLOCKS];
static u64 reads_of[DISK_BLOCKS];
static u64 fail_read = NO_BLOCK, fail_write = NO_BLOCK;

static bool ram_read(struct block_device *dev, u64 lba, u32 count, u64 phys) {
    (void)dev, (void)count;
    u64 b = lba / SECTORS_PER_BLOCK;
    if (b == fail_read) return false;
    reads_of[b]++;
    if (page_of[b]) memcpy(phys_to_virt(phys), phys_to_virt(page_of[b]), BLOCK_SIZE);
    else memset(phys_to_virt(phys), 0, BLOCK_SIZE);
    return true;
}

static bool ram_write(struct block_device *dev, u64 lba, u32 count, u64 phys) {
    (void)dev, (void)count;
    u64 b = lba / SECTORS_PER_BLOCK;
    if (b == fail_write) return false;
    if (!page_of[b] && !(page_of[b] = pmm_alloc_page())) return false;
    memcpy(phys_to_virt(page_of[b]), phys_to_virt(phys), BLOCK_SIZE);
    return true;
}

static struct block_device ram = {
    .name = "ram", .sector_count = DISK_BLOCKS * SECTORS_PER_BLOCK, .read = ram_read, .write = ram_write};

/* A block of the disk, to look at or change behind the file system's back. */
static u8 *raw(u64 b) {
    block_forget(&ram, b);
    if (!page_of[b]) {
        page_of[b] = pmm_alloc_page();
        if (!page_of[b]) panic("EFS3 self-test: out of memory");
        memset(phys_to_virt(page_of[b]), 0, BLOCK_SIZE);
    }
    return phys_to_virt(page_of[b]);
}

static void erase(void) {
    fail_read = fail_write = NO_BLOCK;
    for (u64 b = 0; b < DISK_BLOCKS; b++) {
        block_forget(&ram, b);
        if (page_of[b]) pmm_free_page(page_of[b]);
        page_of[b] = reads_of[b] = 0;
    }
}

/* ---- images --------------------------------------------------------------------------- */

/* the superblock's fields, as 32-bit words */
enum { S_MAGIC, S_VERSION, S_BLOCK_SIZE, S_BLOCK_COUNT, S_INODE_COUNT, S_INODE_BITMAP, S_BLOCK_BITMAP, S_BITMAP_BLOCKS,
       S_INODE_TABLE, S_TABLE_BLOCKS, S_FIRST_DATA, S_ROOT, S_FREE_BLOCKS, S_FREE_INODES, S_JOURNAL = 27,
       S_JOURNAL_BLOCKS = 28 };
#define EFS3_MAGIC 0x33534645u    /* "EFS3" */
#define INODES 64
#define TABLE 3                   /* two blocks of inodes, then the journal */
#define JOURNAL 5

static u32 *inode_words(u32 ino) { return (u32 *)(raw(TABLE + ino / 32) + ino % 32 * 128); }
enum { I_MODE_LINKS = 0, I_SIZE = 2, I_DIRECT = 8, I_INDIRECT = 20, I_DINDIRECT = 21 };

static void set_bits(u8 *bitmap, u32 from, u32 to) {
    for (u32 i = from; i < to; i++) bitmap[i / 8] |= (u8)(1 << (i % 8));
}

static bool get_bit(u64 bitmap_block, u32 i) { return raw(bitmap_block)[i / 8] & (1 << (i % 8)); }

/* An empty file system of `blocks` blocks: the root directory is the first data block. */
static void make_image(u32 blocks, u32 journal_blocks) {
    erase();
    u32 data = JOURNAL + journal_blocks;
    u32 *s = (u32 *)raw(0);
    s[S_MAGIC] = EFS3_MAGIC;
    s[S_VERSION] = journal_blocks ? 2 : 1;
    s[S_BLOCK_SIZE] = BLOCK_SIZE;
    s[S_BLOCK_COUNT] = blocks;
    s[S_INODE_COUNT] = INODES;
    s[S_INODE_BITMAP] = 1;
    s[S_BLOCK_BITMAP] = 2;
    s[S_BITMAP_BLOCKS] = 1;
    s[S_INODE_TABLE] = TABLE;
    s[S_TABLE_BLOCKS] = 2;
    s[S_FIRST_DATA] = data;
    s[S_ROOT] = 1;
    s[S_FREE_BLOCKS] = blocks - data - 1;
    s[S_FREE_INODES] = INODES - 2;
    s[S_JOURNAL] = journal_blocks ? JOURNAL : 0;
    s[S_JOURNAL_BLOCKS] = journal_blocks;
    set_bits(raw(1), 0, 2);
    set_bits(raw(2), 0, data + 1);
    set_bits(raw(2), blocks, BLOCK_SIZE * 8);
    u32 *root = inode_words(1);
    root[I_MODE_LINKS] = 0x41ED | 2 << 16;   /* a directory, 0755, two links */
    root[I_SIZE] = BLOCK_SIZE;
    root[I_DIRECT] = data;
    u32 *d = (u32 *)raw(data);
    d[0] = 1, d[1] = 12 | 1 << 16 | 2 << 24, d[2] = '.';   /* inode, record length, name length, type (directory) */
    d[3] = 1, d[4] = (BLOCK_SIZE - 12) | 2 << 16 | 2 << 24, d[5] = '.' | '.' << 8;
    if (journal_blocks) {
        u32 *j = (u32 *)raw(JOURNAL);
        j[0] = 0x484A4645u, j[1] = 1, j[2] = 1;   /* "EFJH", version, the next transaction's number */
    }
}

static int mount(struct vnode **root) { return efs3_mount(&ram, root); }

static const struct vnode_attr attr = {.mode = 0644};

static u64 free_blocks(struct vnode *v) {
    struct vnode_statfs st;
    v->ops->statfs(v, &st);
    return st.bfree;
}

static u32 fnv1a(u32 h, const void *data, u64 len) {
    const u8 *p = data;
    for (u64 i = 0; i < len; i++) h = (h ^ p[i]) * 16777619u;
    return h;
}

/* Leaves a committed transaction in the journal, not yet written in place: `count` copies (what is
   already in the journal's blocks) for targets[0], targets[1]... (the last one given repeats). */
static void make_transaction(u32 count, const u32 *targets, u32 given) {
    u32 *d = (u32 *)raw(JOURNAL + 1);
    memset(d, 0, BLOCK_SIZE);
    d[0] = 0x444A4645u, d[1] = count, d[2] = 1;   /* "EFJD", count, number */
    u32 h = fnv1a(2166136261u, &d[1], 4);
    h = fnv1a(h, &d[2], 8);
    for (u32 i = 0; i < count; i++) {
        u32 t = targets[MIN(i, given - 1)];
        if (4 + i < BLOCK_SIZE / 4) d[4 + i] = t;
        h = fnv1a(h, &t, 4);
    }
    for (u32 i = 0; i < count; i++) h = fnv1a(h, raw(JOURNAL + 2 + i), BLOCK_SIZE);
    u32 *c = (u32 *)raw(JOURNAL + 2 + count);
    memset(c, 0, BLOCK_SIZE);
    c[0] = 0x434A4645u, c[1] = count, c[2] = 1, c[4] = h;   /* "EFJC" */
}

/* ---- the tests ------------------------------------------------------------------------ */

static bool test_good_images(void) {
    for (int journal = 0; journal < 2; journal++) {
        make_image(128, journal ? 16 : 0);
        struct vnode *root, *f;
        char got[6] = {0};
        for (int turn = 0; turn < 2; turn++) {
            int r = mount(&root);
            if (r < 0) FAIL("a good image %s a journal does not mount (error %d)", journal ? "with" : "without", r);
            if (turn == 0) r = root->ops->create(root, "a", 1, VN_FILE, &attr, &f);
            else r = root->ops->lookup(root, "a", 1, &f);
            if (r < 0) FAIL("turn %d: no file (error %d)", turn, r);
            if (turn == 0 && f->ops->write(f, 0, "hello", 5) != 5) FAIL("write");
            if (turn == 1 && (f->ops->read(f, 0, got, 6) != 5 || memcmp(got, "hello", 5))) FAIL("read after mounting again");
            vnode_put(f);
            efs3_unmount(root);
        }
    }
    return true;
}

static bool test_superblocks(void) {
    static const struct {
        u32 field, value;
    } bad[] = {
        /* the journal: its end wraps in 32 bits; over the superblock, each bitmap and the inode table; past the data */
        {S_JOURNAL, 0xFFFFFFF8u}, {S_JOURNAL, 0}, {S_JOURNAL, 1}, {S_JOURNAL, 2}, {S_JOURNAL, 4}, {S_JOURNAL, 6},
        {S_JOURNAL, 100}, {S_JOURNAL_BLOCKS, 17}, {S_JOURNAL_BLOCKS, 0xFFFFFFFFu}, {S_JOURNAL_BLOCKS, 7},
        {S_JOURNAL_BLOCKS, 0},
        /* the size, and where the data starts */
        {S_BLOCK_COUNT, DISK_BLOCKS + 1}, {S_BLOCK_COUNT, 0}, {S_BLOCK_COUNT, JOURNAL + 16}, {S_FIRST_DATA, 128},
        {S_FIRST_DATA, 0xFFFFFFFFu}, {S_FIRST_DATA, JOURNAL + 15}, {S_FIRST_DATA, 0},
        /* the bitmaps and the inode table: over the superblock or each other, too small, past the data, wrapping */
        {S_INODE_BITMAP, 0}, {S_INODE_BITMAP, 2}, {S_INODE_BITMAP, TABLE + 1}, {S_INODE_BITMAP, 127},
        {S_INODE_BITMAP, 0xFFFFFFFFu},
        {S_BLOCK_BITMAP, 0}, {S_BLOCK_BITMAP, 1}, {S_BLOCK_BITMAP, TABLE}, {S_BLOCK_BITMAP, 127},
        {S_BLOCK_BITMAP, 0xFFFFFFFFu}, {S_BITMAP_BLOCKS, 0}, {S_BITMAP_BLOCKS, 2}, {S_BITMAP_BLOCKS, 0xFFFFFFFFu},
        {S_INODE_TABLE, 0}, {S_INODE_TABLE, 1}, {S_INODE_TABLE, 2}, {S_INODE_TABLE, JOURNAL}, {S_INODE_TABLE, 126},
        {S_INODE_TABLE, 0xFFFFFFFFu}, {S_TABLE_BLOCKS, 1}, {S_TABLE_BLOCKS, 3}, {S_TABLE_BLOCKS, 0xFFFFFFFFu},
        {S_INODE_COUNT, 65}, {S_INODE_COUNT, 4096}, {S_INODE_COUNT, 0},
        {S_ROOT, 0}, {S_ROOT, INODES}, {S_ROOT, 0xFFFFFFFFu},
        {S_MAGIC, 0}, {S_VERSION, 0}, {S_VERSION, 3}, {S_BLOCK_SIZE, 1024},
    };
    for (u32 i = 0; i < ARRAY_SIZE(bad); i++) {
        make_image(128, 16);
        ((u32 *)raw(0))[bad[i].field] = bad[i].value;
        struct vnode *root;
        int r = mount(&root);
        if (r != -EINVAL) FAIL("superblock %u (word %u = %#x): mount returned %d", i, bad[i].field, bad[i].value, r);
    }
    return true;
}

static bool test_journal(void) {
    enum { data = JOURNAL + 16 };   /* of the images with 16 journal blocks; free blocks follow the root directory */
    struct vnode *root;
    int r;

    /* a transaction the kernel could have left: it is written in place */
    make_image(128, 16);
    memset(raw(JOURNAL + 2), 0x5A, BLOCK_SIZE);
    make_transaction(1, (const u32[]){data + 5}, 1);
    r = mount(&root);
    if (r < 0) FAIL("a good transaction: mount returned %d", r);
    efs3_unmount(root);
    if (raw(data + 5)[7] != 0x5A) FAIL("a good transaction was not written in place");

    /* one that writes past the file system (but on the device), past the device, or over the journal: refused,
       and not even its good block is written */
    const u32 bad[] = {128, DISK_BLOCKS - 1, 0xFFFFFFFFu, JOURNAL, JOURNAL + 1, JOURNAL + 15};
    for (u32 i = 0; i < ARRAY_SIZE(bad); i++) {
        make_image(128, 16);
        memset(raw(JOURNAL + 2), 0x5A, BLOCK_SIZE);
        memset(raw(JOURNAL + 3), 0x5A, BLOCK_SIZE);
        make_transaction(2, (const u32[]){data + 5, bad[i]}, 2);
        r = mount(&root);
        if (r != -EINVAL) FAIL("a transaction that writes block %#x: mount returned %d", bad[i], r);
        if (raw(data + 5)[0] || (bad[i] < DISK_BLOCKS && raw(bad[i])[100] == 0x5A))
            FAIL("a transaction that writes block %#x was written", bad[i]);
    }

    /* the superblock is the first block of many transactions: a good one is used, a bad one refused */
    make_image(128, 16);
    memcpy(raw(JOURNAL + 2), raw(0), BLOCK_SIZE);
    ((u32 *)raw(JOURNAL + 2))[S_FREE_BLOCKS] = 77;
    make_transaction(1, (const u32[]){0}, 1);
    r = mount(&root);
    if (r < 0) FAIL("a transaction with the superblock: mount returned %d", r);
    u64 n = free_blocks(root);
    efs3_unmount(root);
    if (n != 77) FAIL("the superblock was not read again after the replay (%lu free blocks)", n);
    static const struct {
        u32 field, value, data;
    } bad_super[] = {{S_JOURNAL, 0, data}, {S_JOURNAL_BLOCKS, 8, data}, {S_VERSION, 1, data}, {S_FIRST_DATA, 128, data},
                     {S_INODE_TABLE, 0xFFFFFFFFu, data}, {S_BLOCK_COUNT, DISK_BLOCKS + 1, data},
                     {S_JOURNAL, JOURNAL + 1, data + 1}};   /* the last one is sound, but the journal moved */
    for (u32 i = 0; i < ARRAY_SIZE(bad_super); i++) {
        make_image(128, 16);
        memcpy(raw(JOURNAL + 2), raw(0), BLOCK_SIZE);
        ((u32 *)raw(JOURNAL + 2))[S_FIRST_DATA] = bad_super[i].data;
        ((u32 *)raw(JOURNAL + 2))[bad_super[i].field] = bad_super[i].value;
        make_transaction(1, (const u32[]){0}, 1);
        r = mount(&root);
        if (r != -EINVAL) FAIL("a transaction with bad superblock %u: mount returned %d", i, r);
    }

    /* a journal bigger than a transaction can be: the descriptor lists 1020 blocks, all read and written;
       a count of 1021 goes past it, so it is no descriptor (its copies are not even looked at) */
    const u32 big = JOURNAL + 1100;
    for (u32 count = 1020; count <= 1021; count++) {
        make_image(1200, 1100);
        memset(raw(JOURNAL + 2 + 1019), 0x5A, BLOCK_SIZE);
        u32 targets[2] = {big + 5, big + 5};
        make_transaction(count, targets, 2);
        r = mount(&root);
        if (r < 0) FAIL("a transaction of %u blocks: mount returned %d", count, r);
        efs3_unmount(root);
        u64 copies_read = 0;
        for (u32 i = 0; i < 1000; i++) copies_read += reads_of[JOURNAL + 2 + i];
        if (count == 1020 && raw(big + 5)[0] != 0x5A) FAIL("a transaction of 1020 blocks was not written in place");
        if (count == 1021 && copies_read) FAIL("a transaction of 1021 blocks: %lu of its blocks were read", copies_read);
    }
    return true;
}

static bool test_directory_records(void) {
    const u32 data = JOURNAL + 16;
    static struct dir_entry e;
    struct vnode *root, *f;
    static char name[NAME_MAX + 1];
    memset(name, 'n', NAME_MAX);
    u64 cookie = 0;
    int r, n = 0;

    /* the longest name that exists fits its record exactly */
    make_image(128, 16);
    if (mount(&root) < 0) FAIL("mount");
    if (root->ops->create(root, name, NAME_MAX, VN_FILE, &attr, &f) < 0) FAIL("a name of 255 bytes");
    vnode_put(f);
    while ((r = root->ops->readdir(root, &cookie, &e)) == 1) n++;
    if (r || n != 3 || e.name_len != NAME_MAX || memcmp(e.name, name, NAME_MAX)) FAIL("readdir of a 255-byte name: %d, %d", r, n);
    efs3_unmount(root);

    /* a name longer than its record: at the block's end (the copy would leave the block) and in the middle */
    static const struct {
        u32 offset, rec_len, name_len;
    } bad[] = {{BLOCK_SIZE - 8, 8, 255}, {BLOCK_SIZE - 8, 8, 1}, {24, 8, 4}, {24, 12, 5}, {BLOCK_SIZE - 268, 260, 253}};
    for (u32 i = 0; i < ARRAY_SIZE(bad); i++) {
        make_image(128, 16);
        u32 *d = (u32 *)raw(data);
        d[4] = (bad[i].offset - 12) | 2 << 16 | 2 << 24;   /* ".." ends where the bad record starts */
        u32 *rec = (u32 *)(raw(data) + bad[i].offset);
        rec[0] = 1, rec[1] = bad[i].rec_len | bad[i].name_len << 16 | 1u << 24;
        u32 rest = BLOCK_SIZE - bad[i].offset - bad[i].rec_len;
        if (rest) ((u32 *)((u8 *)rec + bad[i].rec_len))[1] = rest;   /* a free record to the end */
        if (mount(&root) < 0) FAIL("mount");
        cookie = 0;
        for (n = 0; (r = root->ops->readdir(root, &cookie, &e)) == 1;) n++;
        efs3_unmount(root);
        if (r != -EIO || n != 2) FAIL("bad directory record %u: readdir returned %d after %d names", i, r, n);
    }
    return true;
}

#define BIGGEST ((12 + 1024 + 1024 * 1024ULL) * BLOCK_SIZE)

static bool test_sizes(void) {
    static u8 buf[BLOCK_SIZE];
    struct vnode *root, *f;
    struct vnode_stat st;
    make_image(128, 16);
    if (mount(&root) < 0 || root->ops->create(root, "f", 1, VN_FILE, &attr, &f) < 0) FAIL("no file");
    u64 empty = free_blocks(root);
    static const u64 too_big[] = {BIGGEST + 1, 1ULL << 40, 1ULL << 62, ~0ULL};
    for (u32 i = 0; i < ARRAY_SIZE(too_big); i++) {
        int r = f->ops->truncate(f, too_big[i]);
        i64 w = f->ops->write(f, too_big[i] - 1, "x", 1);
        if (r != -EFBIG || w != -EFBIG) FAIL("size %lu: truncate returned %d, write %ld", too_big[i], r, w);
    }
    if (f->ops->write(f, BIGGEST, buf, 0) != 0) FAIL("write of nothing at the biggest size");
    if (f->ops->truncate(f, BIGGEST) != 0 || f->ops->stat(f, &st) || st.size != BIGGEST) FAIL("truncate to the biggest size");
    i64 w = f->ops->write(f, BIGGEST - 10, "0123456789abcdef", 16);
    if (w != 10 || f->ops->read(f, BIGGEST - 10, buf, 16) != 10 || memcmp(buf, "0123456789", 10))
        FAIL("a write across the biggest size returned %ld", w);
    if (f->ops->truncate(f, 0) != 0 || free_blocks(root) != empty) FAIL("cutting the biggest file to nothing");
    vnode_put(f);
    efs3_unmount(root);

    /* a file a kernel before E7.9 left on the disk: cut, deleted, or deleted while open before a power cut */
    static const u64 on_disk[] = {BIGGEST + 1, 1ULL << 40, 1ULL << 62, 0x7FFFFFFFFFFFFFFFULL, ~0ULL};
    for (u32 i = 0; i < ARRAY_SIZE(on_disk); i++)
        for (int way = 0; way < 3; way++) {
            make_image(128, 16);
            if (mount(&root) < 0) FAIL("mount");
            empty = free_blocks(root);
            if (root->ops->create(root, "f", 1, VN_FILE, &attr, &f) < 0) FAIL("no file");
            if (f->ops->write(f, 0, "first", 5) != 5 || f->ops->write(f, 20 * BLOCK_SIZE, "x", 1) != 1 ||
                f->ops->write(f, 2000 * BLOCK_SIZE, "x", 1) != 1)   /* direct, indirect and double indirect */
                FAIL("write");
            u32 ino = (u32)f->ino;
            vnode_put(f);
            efs3_unmount(root);
            u32 *words = inode_words(ino);
            words[I_SIZE] = (u32)on_disk[i];
            words[I_SIZE + 1] = (u32)(on_disk[i] >> 32);
            if (way == 2) {   /* an orphan: no name and no links, but allocated */
                words[I_MODE_LINKS] &= 0xFFFF;
                u8 *dir = raw(JOURNAL + 16);
                *(u32 *)(dir + 12 + 12) = 0;
            }
            if (mount(&root) < 0) FAIL("mount");
            int r = 0;
            if (way < 2) {
                if (root->ops->lookup(root, "f", 1, &f) < 0 || f->ops->stat(f, &st) < 0) FAIL("size %lu: no file", on_disk[i]);
                if (st.size != BIGGEST) FAIL("size %lu on the disk: stat says %lu", on_disk[i], st.size);
                memset(buf, 'y', 8);
                if (f->ops->read(f, 0, buf, 8) != 8 || memcmp(buf, "first\0\0", 8)) FAIL("size %lu: read", on_disk[i]);
                if (way == 0) r = f->ops->truncate(f, 0);
                vnode_put(f);
                if (r == 0) r = root->ops->remove(root, "f", 1, false);
            }
            u64 left = free_blocks(root);
            efs3_unmount(root);
            if (r < 0 || left != empty || get_bit(1, ino))
                FAIL("size %lu on the disk, way %d: error %d, %lu free blocks (expected %lu), inode %s", on_disk[i], way, r,
                     left, empty, get_bit(1, ino) ? "in use" : "free");
        }
    return true;
}

static bool test_write_errors(void) {
    static u8 buf[BLOCK_SIZE];
    struct vnode *root, *f;
    const u32 data = JOURNAL + 16;
    make_image(128, 16);
    if (mount(&root) < 0 || root->ops->create(root, "f", 1, VN_FILE, &attr, &f) < 0) FAIL("no file");
    for (u64 fb = 0; fb < 14; fb++)   /* 12 direct blocks, then two under the indirect block */
        if (f->ops->write(f, fb * BLOCK_SIZE, buf, BLOCK_SIZE) != BLOCK_SIZE) FAIL("write");
    const u32 *in = inode_words((u32)f->ino);
    const u32 first = in[I_DIRECT], second = in[I_DIRECT + 1], indirect = in[I_INDIRECT];
    const u32 last = ((u32 *)raw(indirect))[1];
    i64 r;

    fail_write = first;
    if ((r = f->ops->write(f, 0, buf, BLOCK_SIZE)) != -EIO) FAIL("write of a block the disk refuses returned %ld", r);
    if ((r = f->ops->write(f, 10, buf, 10)) != -EIO) FAIL("write of part of a block the disk refuses returned %ld", r);
    fail_write = second;
    if ((r = f->ops->write(f, 0, buf, BLOCK_SIZE)) != BLOCK_SIZE) FAIL("write of a good block returned %ld", r);
    u8 *two = kmalloc(2 * BLOCK_SIZE);
    if (!two) FAIL("out of memory");
    memset(two, 'w', 2 * BLOCK_SIZE);
    r = f->ops->write(f, 0, two, 2 * BLOCK_SIZE);
    kfree(two);
    if (r != BLOCK_SIZE) FAIL("write of a good block and a bad one returned %ld", r);
    fail_write = NO_BLOCK;

    fail_read = last;
    block_forget(&ram, last);
    if ((r = f->ops->write(f, 13 * BLOCK_SIZE + 5, buf, 10)) != -EIO) FAIL("write of part of an unreadable block returned %ld", r);
    if ((r = f->ops->write(f, 13 * BLOCK_SIZE, buf, BLOCK_SIZE)) != BLOCK_SIZE)
        FAIL("write over the whole of an unreadable block returned %ld", r);
    fail_read = indirect;
    block_forget(&ram, indirect);
    if ((r = f->ops->write(f, 13 * BLOCK_SIZE, buf, BLOCK_SIZE)) != -EIO) FAIL("write under an unreadable table returned %ld", r);
    if ((r = f->ops->fallocate(f, 0, 12 * BLOCK_SIZE, 2 * BLOCK_SIZE)) != -EIO)
        FAIL("fallocate under an unreadable table returned %ld", r);
    fail_read = NO_BLOCK;

    /* a full disk is still ENOSPC, also right after a failed read */
    u64 fb = 14;
    while (f->ops->write(f, fb * BLOCK_SIZE, buf, BLOCK_SIZE) == BLOCK_SIZE) fb++;
    if (free_blocks(root)) FAIL("%lu blocks left", free_blocks(root));
    struct vnode *none;
    for (int call = 0; call < 2; call++) {
        fail_read = data;
        block_forget(&ram, data);
        if ((r = root->ops->lookup(root, "none", 4, &none)) != -EIO) FAIL("lookup in an unreadable directory returned %ld", r);
        fail_read = NO_BLOCK;
        r = call ? f->ops->fallocate(f, 0, fb * BLOCK_SIZE, 1) : f->ops->write(f, fb * BLOCK_SIZE, buf, 1);
        if (r != -ENOSPC) FAIL("%s on a full disk returned %ld", call ? "fallocate" : "write", r);
    }
    if ((r = f->ops->write(f, BIGGEST, buf, 1)) != -EFBIG) FAIL("write past the biggest size on a full disk returned %ld", r);
    vnode_put(f);
    efs3_unmount(root);
    return true;
}

bool efs3_selftest(void) {
    struct pmm_stats before, after;
    struct heap_stats heap_before, heap_after;
    u64 cache_before = block_cache_pages();
    pmm_get_stats(&before);
    heap_get_stats(&heap_before);
    if (!test_good_images() || !test_superblocks() || !test_journal() || !test_directory_records() || !test_sizes() ||
        !test_write_errors())
        return false;
    erase();
    pmm_get_stats(&after);
    heap_get_stats(&heap_after);
    i64 kept = (i64)(block_cache_pages() - cache_before) + (i64)heap_after.slab_pages - (i64)heap_before.slab_pages;
    i64 lost = (i64)before.free_pages - (i64)after.free_pages - kept;
    if (lost || heap_after.live_allocations != heap_before.live_allocations)
        FAIL("memory lost: %ld pages, %ld allocations", lost,
             (i64)heap_after.live_allocations - (i64)heap_before.live_allocations);
    console_set_color(COLOR_TEXT);
    kprintf("EFS3 self-test passed: size limits, bad superblocks, journals and directories, disk errors, no memory lost\n");
    return true;
}
