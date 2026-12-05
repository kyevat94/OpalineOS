/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 The OpalineOS authors */
/*
 * EFS3 file system driver. The on-disk format is documented in tools/efs3.py
 * (the Python implementation that creates the images).
 *
 * Every operation runs under one mutex per mounted file system. Inodes are not
 * kept in memory: they are read and written through the block cache, which is
 * write-through, so each operation is on disk when it returns.
 *
 * Journal (format version 2): each operation is one transaction. Its metadata
 * blocks (superblock, bitmaps, inodes, directories, indirect blocks, symbolic
 * links) are staged in memory while it runs; at the end they are written to the
 * journal with a commit block that carries a checksum, then to their own places,
 * then the transaction is marked done. File contents go straight to the disk
 * before the commit ("ordered" mode, as in ext4), so a file never points to
 * garbage. At mount, a committed transaction that was not marked done is written
 * again (replayed), so a power cut never leaves the file system inconsistent; the
 * contents of a write that was cut may be half new. Blocks freed by a transaction
 * are only freed in the bitmap when it commits, so the same transaction cannot
 * reuse them while committed metadata may still point to them. Version 1 images
 * (no journal) still mount, without that protection.
 *
 * Errors (E7.11): an operation that fails changes nothing. Its transaction is
 * dropped if the operation returns an error, if a metadata block could not be read,
 * or if it could not be staged whole. A disk error while committing leaves the
 * transaction either dropped (before its commit block) or in the journal, never
 * marked done, so the next mount writes it again; either way the file system then
 * takes no more changes until it is mounted again (ext4's errors=remount-ro). Block
 * numbers read from the disk are used only inside the data area.
 *
 * A file that is deleted while open keeps its data until the last reference
 * to it is dropped (as in POSIX).
 */
#include <opaline/block.h>
#include <opaline/console.h>
#include <opaline/errno.h>
#include <opaline/mm.h>
#include <opaline/panic.h>
#include <opaline/sched.h>
#include <opaline/spinlock.h>
#include <opaline/string.h>
#include <opaline/time.h>
#include <opaline/vfs.h>

#define INODE_SIZE 128
#define PTRS (BLOCK_SIZE / 4)
#define MAX_SIZE ((12 + PTRS + (u64)PTRS * PTRS) * BLOCK_SIZE)   /* the biggest file: what bmap maps */
#define FT_FILE 1
#define FT_DIR  2
#define FT_SYMLINK 3
#define FT_FIFO 5      /* a named pipe (S_IFIFO, no data) */
#define FT_SOCK 6      /* a socket's name (S_IFSOCK, no data) */

struct efs3_super {
    char magic[4];
    u32 version, block_size, block_count, inode_count, inode_bitmap, block_bitmap, block_bitmap_blocks;
    u32 inode_table, inode_table_blocks, first_data, root_inode, free_blocks, free_inodes, reserved;
    char label[32];
    u8 uuid[16];
    u32 journal_start, journal_blocks;   /* version 2 */
} PACKED;

/* Journal blocks (relative to journal_start): 0 header, 1 descriptor, 2.. copies, then the commit. */
struct jheader {
    char magic[4];               /* "EFJH" */
    u32 version;
    u64 seq;                     /* the next transaction's number: older ones are done */
} PACKED;
struct jdesc {
    char magic[4];               /* "EFJD" */
    u32 count;
    u64 seq;
    u32 blocks[];                /* where each copy belongs */
} PACKED;
struct jcommit {
    char magic[4];               /* "EFJC" */
    u32 count;
    u64 seq;
    u32 checksum;                /* FNV-1a of the descriptor's seq, count and block list, then of every copy */
} PACKED;

#define JOURNAL_MIN 8            /* blocks of the smallest journal */
#define JDESC_MAX ((BLOCK_SIZE - sizeof(struct jdesc)) / 4)   /* block numbers that fit the descriptor */

#define TX_MAX 200               /* metadata blocks one transaction may stage */

struct efs3_inode {
    u16 mode, links;
    u32 flags;
    u64 size, ctime, mtime;     /* nanoseconds since 1970 */
    u32 direct[12];
    u32 indirect, dindirect;
    u32 uid, gid;               /* owner (format 1.1: zero in older images = root) */
    u64 atime;
    u8 reserved[24];
} PACKED;
_Static_assert(sizeof(struct efs3_inode) == INODE_SIZE, "EFS3 inode size");

struct dirent_raw {
    u32 ino;
    u16 rec_len;
    u8 name_len;
    u8 type;
    char name[];
} PACKED;

struct efs3 {
    struct block_device *dev;
    struct efs3_super sb;
    struct mutex lock;
    struct vnode *cache;          /* vnodes of this file system, one per inode */
    u32 block_hint, inode_hint;
    /* journal */
    u32 jstart, jblocks;          /* 0: no journal (version 1) */
    u64 jseq;                     /* number of the next transaction */
    u64 jpage;                    /* scratch page for the descriptor, commit and header */
    u32 tx_count;
    u32 tx_block[TX_MAX];
    u64 tx_phys[TX_MAX];          /* the staged contents, one page each */
    u32 *tx_free;                 /* blocks to free in the bitmap when the transaction commits */
    u32 tx_free_count, tx_free_cap;
    int tx_error;                 /* the transaction could not be staged whole: it is dropped, not committed */
    struct efs3_super sb_done;    /* the superblock as the last commit left it */
    bool read_failed;             /* a bread() failed in this transaction (or since the lock was taken) */
    u32 doomed;                   /* an inode left without links, too big to free in the same transaction */
    int failed;                   /* -EIO after a disk error in a commit: no more changes until the next mount */
    bool told_bad;                /* a block number outside the data area was reported */
};

u32 efs3_free_list_max = ~0u;     /* test hook: growing the deferred-free list past this fails as if out of memory */

static const struct vnode_ops efs3_ops;

/* ---- transactions ------------------------------------------------------------ */

static u32 tx_capacity(struct efs3 *fs) { return fs->jblocks ? MIN((u32)TX_MAX, fs->jblocks - 3) : TX_MAX; }

/* A block as this transaction sees it: the staged copy, or the cache. */
static u8 *bread(struct efs3 *fs, u64 b) {
    for (u32 i = 0; i < fs->tx_count; i++)
        if (fs->tx_block[i] == b) return phys_to_virt(fs->tx_phys[i]);
    u8 *data = block_read(fs->dev, b);
    if (!data) fs->read_failed = true;
    return data;
}

/* Stages a metadata block (written at commit). */
static bool bwrite(struct efs3 *fs, u64 b, const void *data) {
    for (u32 i = 0; i < fs->tx_count; i++)
        if (fs->tx_block[i] == b) {
            if (phys_to_virt(fs->tx_phys[i]) != data) memcpy(phys_to_virt(fs->tx_phys[i]), data, BLOCK_SIZE);
            return true;
        }
    u64 phys = fs->tx_count < tx_capacity(fs) ? pmm_alloc_page() : 0;
    if (!phys) {   /* the operation fails; `data` may be the cache's copy, changed: drop it */
        if (!fs->tx_error) {
            fs->tx_error = fs->tx_count < tx_capacity(fs) ? -ENOMEM : -ENOSPC;
            kprintf("EFS3: an operation needed more than one transaction can hold (error %d): it failed\n", fs->tx_error);
        }
        block_forget(fs->dev, b);
        return false;
    }
    memcpy(phys_to_virt(phys), data, BLOCK_SIZE);
    fs->tx_block[fs->tx_count] = (u32)b;
    fs->tx_phys[fs->tx_count++] = phys;
    return true;
}

/* The running transaction cannot be committed whole: tx_end drops it and returns `err`. Returns `err`. */
static int tx_fail(struct efs3 *fs, int err) {
    if (!fs->tx_error) fs->tx_error = err;
    return err;
}

static u8 zero_block[BLOCK_SIZE] ALIGNED(16);

/* A block just allocated: zero on the disk (it was free, so nothing committed points to it). */
static bool zero_new_block(struct efs3 *fs, u32 b) {
    for (u32 i = 0; i < fs->tx_count; i++)
        if (fs->tx_block[i] == b) {
            memset(phys_to_virt(fs->tx_phys[i]), 0, BLOCK_SIZE);
            return true;
        }
    if (block_write(fs->dev, b, zero_block)) return true;
    tx_fail(fs, -EIO);   /* it keeps what it held: nothing may point to it */
    return false;
}

/* True if block `b` lies in the data area, where every block an inode or an indirect block points to must be. */
static bool block_ok(const struct efs3 *fs, u32 b) { return b >= fs->sb.first_data && b < fs->sb.block_count; }

static void tell_bad(struct efs3 *fs, u32 b) {
    if (!fs->told_bad) kprintf("EFS3: block number %u lies outside the data area: the disk is corrupt\n", b);
    fs->told_bad = true;
}

/* A block number read from the disk, to be read or written: one outside the data area (a corrupt or crafted
   disk) is never used, and counts as a block that cannot be read (EIO). 0 stays 0 (a hole). */
static u32 checked(struct efs3 *fs, u32 b) {
    if (!b || block_ok(fs, b)) return b;
    tell_bad(fs, b);
    fs->read_failed = true;
    return 0;
}

static u32 fnv1a(u32 h, const void *data, u64 len) {
    const u8 *p = data;
    for (u64 i = 0; i < len; i++) h = (h ^ p[i]) * 16777619u;
    return h;
}

/* The checksum of a transaction, its copies in memory (`phys`) or in the journal: false if one cannot be read. */
static bool journal_checksum(const struct jdesc *d, const u64 *phys, struct block_device *dev, u32 jstart, u32 *sum) {
    u32 h = fnv1a(2166136261u, &d->count, 4);
    h = fnv1a(h, &d->seq, 8);
    h = fnv1a(h, d->blocks, d->count * 4);
    for (u32 i = 0; i < d->count; i++) {
        const u8 *data = phys ? phys_to_virt(phys[i]) : block_read(dev, jstart + 2 + i);
        if (!data) return false;
        h = fnv1a(h, data, BLOCK_SIZE);
    }
    *sum = h;
    return true;
}

static void bitmap_clear(struct efs3 *fs, u32 first_block, u32 bit);
static bool write_super(struct efs3 *fs);

/* Drops a transaction that could not be staged whole, or that failed: nothing of it reaches the disk, and the
   cached copies its changes went through are dropped. */
static void tx_abort(struct efs3 *fs) {
    for (u32 i = 0; i < fs->tx_count; i++) {
        block_forget(fs->dev, fs->tx_block[i]);
        pmm_free_page(fs->tx_phys[i]);
    }
    fs->tx_count = 0;
    fs->tx_free_count = 0;   /* the committed metadata still uses those blocks */
    fs->sb = fs->sb_done;
    fs->tx_error = 0;
    fs->doomed = 0;
}

/* A disk error while committing (6.1): the file system takes no more changes until it is mounted again. `kept`:
   the commit block may be on the disk, so the next mount may write the transaction again; its staged blocks stay
   what this mount reads (bread finds them first), and it is never marked done. Otherwise it is dropped. */
static int tx_io_error(struct efs3 *fs, bool kept) {
    kprintf("EFS3: a disk error while committing a transaction: no more changes until the file system is mounted again\n");
    fs->failed = -EIO;
    if (kept) {   /* the cache may hold its changes, which the disk may never get: the staged copies serve reads */
        for (u32 i = 0; i < fs->tx_count; i++) block_forget(fs->dev, fs->tx_block[i]);
        fs->sb_done = fs->sb;
        fs->tx_error = 0;
        fs->doomed = 0;
    } else {
        tx_abort(fs);
    }
    return -EIO;
}

/* Writes the staged transaction: journal, commit, write in place, mark done. Every write and flush is checked. */
static int tx_commit(struct efs3 *fs) {
    if (!fs->tx_count) {
        fs->sb_done = fs->sb;
        return 0;
    }
    bool ok = true;
    if (fs->jblocks) {
        struct jdesc *d = phys_to_virt(fs->jpage);
        memset(d, 0, BLOCK_SIZE);
        memcpy(d->magic, "EFJD", 4);
        d->count = fs->tx_count;
        d->seq = fs->jseq;
        memcpy(d->blocks, fs->tx_block, fs->tx_count * 4);
        u32 sum;
        journal_checksum(d, fs->tx_phys, fs->dev, fs->jstart, &sum);   /* from memory: it cannot fail */
        for (u32 i = 0; ok && i < fs->tx_count; i++) ok = block_write_phys(fs->dev, fs->jstart + 2 + i, fs->tx_phys[i]);
        ok = ok && block_write_phys(fs->dev, fs->jstart + 1, fs->jpage) && block_flush(fs->dev);
        if (!ok) return tx_io_error(fs, false);   /* no commit block: it never happened */
        struct jcommit *c = phys_to_virt(fs->jpage);
        memset(c, 0, BLOCK_SIZE);
        memcpy(c->magic, "EFJC", 4);
        c->count = fs->tx_count;
        c->seq = fs->jseq;
        c->checksum = sum;
        if (!block_write_phys(fs->dev, fs->jstart + 2 + fs->tx_count, fs->jpage) || !block_flush(fs->dev))
            return tx_io_error(fs, true);   /* perhaps committed: not written in place, which only a commit allows */
        /* committed: from here on a power cut is repaired at the next mount */
    }
    for (u32 i = 0; ok && i < fs->tx_count; i++) ok = block_write(fs->dev, fs->tx_block[i], phys_to_virt(fs->tx_phys[i]));
    if (fs->jblocks) ok = ok && block_flush(fs->dev);
    if (!ok) return tx_io_error(fs, true);   /* not marked done: the next mount writes it again */
    if (fs->jblocks) {
        struct jheader *h = phys_to_virt(fs->jpage);
        memset(h, 0, BLOCK_SIZE);
        memcpy(h->magic, "EFJH", 4);
        h->version = 1;
        h->seq = fs->jseq + 1;   /* done */
        if (!block_write_phys(fs->dev, fs->jstart, fs->jpage) || !block_flush(fs->dev)) return tx_io_error(fs, true);
        fs->jseq++;
    }
    fs->sb_done = fs->sb;
    for (u32 i = 0; i < fs->tx_count; i++) pmm_free_page(fs->tx_phys[i]);
    fs->tx_count = 0;
    return 0;
}

/* Ends the transaction: commits it, or drops it if it failed or could not be staged whole (returns the error).
   A metadata read that failed fails it with EIO, whatever the operation made of it (an ENOSPC from an unreadable
   bitmap, say): what it staged may rest on what it could not see. */
static int tx_end(struct efs3 *fs) {
    if (fs->failed) {   /* nothing was staged: every change is refused before it starts */
        fs->tx_error = 0;
        fs->read_failed = false;
        return fs->failed;
    }
    if (fs->read_failed) fs->tx_error = -EIO;
    for (u32 i = 0; i < fs->tx_free_count && !fs->tx_error; i++) {   /* the deferred frees */
        bitmap_clear(fs, fs->sb.block_bitmap, fs->tx_free[i]);
        fs->sb.free_blocks++;
    }
    if (fs->tx_free_count) write_super(fs);
    if (fs->read_failed) fs->tx_error = -EIO;
    fs->tx_free_count = 0;
    if (fs->tx_free_cap > 256) {   /* grown by a big deletion: give its pages back instead of keeping them */
        kfree(fs->tx_free);
        fs->tx_free = NULL;
        fs->tx_free_cap = 0;
    }
    int e = fs->tx_error;
    if (e) tx_abort(fs);
    else e = tx_commit(fs);
    fs->read_failed = false;
    return e;
}

/* True if the superblock describes a file system that fits its device and whose areas (the superblock,
   the bitmaps, the inode table and the journal) are big enough, end before the data and do not overlap. */
static bool super_ok(const struct efs3_super *sb, const struct block_device *dev) {
    if (memcmp(sb->magic, "EFS3", 4) || (sb->version != 1 && sb->version != 2) || sb->block_size != BLOCK_SIZE)
        return false;
    if ((u64)sb->block_count * SECTORS_PER_BLOCK > dev->sector_count || sb->first_data >= sb->block_count) return false;
    if (!sb->root_inode || sb->root_inode >= sb->inode_count) return false;
    const u64 bits = BLOCK_SIZE * 8;
    const u64 ibitmap = ALIGN_UP((u64)sb->inode_count, bits) / bits;   /* the superblock does not give its length */
    const struct {
        u64 start, blocks, needed;
    } areas[] = {
        {0, 1, 1},
        {sb->inode_bitmap, ibitmap, ibitmap},
        {sb->block_bitmap, sb->block_bitmap_blocks, ALIGN_UP((u64)sb->block_count, bits) / bits},
        {sb->inode_table, sb->inode_table_blocks, ALIGN_UP((u64)sb->inode_count * INODE_SIZE, BLOCK_SIZE) / BLOCK_SIZE},
        {sb->journal_start, sb->journal_blocks, JOURNAL_MIN},
    };
    const u32 count = sb->version == 2 ? 5 : 4;   /* version 1 has no journal */
    for (u32 i = 0; i < count; i++) {
        if (areas[i].blocks < areas[i].needed || areas[i].start + areas[i].blocks > sb->first_data) return false;
        for (u32 j = 0; j < i; j++)
            if (areas[i].start < areas[j].start + areas[j].blocks && areas[j].start < areas[i].start + areas[i].blocks)
                return false;
    }
    return true;
}

/* True if a transaction found in the journal writes only inside the file system and not over the journal. */
static bool targets_ok(const struct jdesc *d, const struct efs3_super *sb) {
    for (u32 i = 0; i < d->count; i++)
        if (d->blocks[i] >= sb->block_count || d->blocks[i] - sb->journal_start < sb->journal_blocks) return false;
    return true;
}

/* Writes a committed transaction found in the journal again (at mount): its number goes to *replayed, or 0.
   -EINVAL, with nothing written, if it would write where no transaction of this driver writes; -EIO if a block of
   the journal cannot be read, or a write or flush fails (7.10): then it is not marked done, and the mount fails
   rather than let a new transaction overwrite it. */
static int journal_replay(struct block_device *dev, const struct efs3_super *sb, u64 *next_seq, u64 *replayed) {
    const u32 jstart = sb->journal_start, jblocks = sb->journal_blocks;
    *replayed = 0;
    struct jheader h;
    u8 *b = block_read(dev, jstart);
    if (!b) return -EIO;
    memcpy(&h, b, sizeof h);
    *next_seq = memcmp(h.magic, "EFJH", 4) ? 1 : h.seq;
    struct jdesc *d = kmalloc(BLOCK_SIZE);
    if (!d) return -ENOMEM;
    int r = 0;
    if (!(b = block_read(dev, jstart + 1))) r = -EIO;
    else memcpy(d, b, BLOCK_SIZE);
    if (r == 0 && !memcmp(d->magic, "EFJD", 4) && d->count && d->count <= MIN(jblocks - 3, JDESC_MAX) &&
        d->seq >= *next_seq) {
        struct jcommit c;
        u32 sum;
        if (!(b = block_read(dev, jstart + 2 + d->count))) r = -EIO;
        else memcpy(&c, b, sizeof c);
        if (r == 0 && !memcmp(c.magic, "EFJC", 4) && c.seq == d->seq && c.count == d->count) {
            if (!journal_checksum(d, NULL, dev, jstart, &sum)) r = -EIO;
            else if (c.checksum == sum && !targets_ok(d, sb)) r = -EINVAL;
            else if (c.checksum == sum) {
                for (u32 i = 0; r == 0 && i < d->count; i++) {
                    u8 *copy = block_read(dev, jstart + 2 + i);
                    if (!copy || !block_write(dev, d->blocks[i], copy)) r = -EIO;
                }
                if (r == 0 && !block_flush(dev)) r = -EIO;
                const u64 seq = d->seq;
                if (r == 0) {   /* done: a new header */
                    memset(d, 0, BLOCK_SIZE);
                    memcpy(h.magic, "EFJH", 4);
                    h.version = 1;
                    h.seq = seq + 1;
                    memcpy(d, &h, sizeof h);
                    if (!block_write(dev, jstart, d) || !block_flush(dev)) r = -EIO;
                }
                if (r == 0) {
                    *replayed = seq;
                    *next_seq = seq + 1;
                }
            }
        }
    }
    if (r == -EIO) kprintf("EFS3: a disk error while reading or replaying the journal\n");
    kfree(d);
    return r;
}

/* ---- superblock, inodes, bitmaps ------------------------------------------ */

static bool write_super(struct efs3 *fs) {
    u8 *b = bread(fs, 0);
    if (!b) return false;
    memcpy(b, &fs->sb, sizeof fs->sb);
    return bwrite(fs, 0, b);
}

static bool inode_get(struct efs3 *fs, u32 ino, struct efs3_inode *out) {
    if (ino == 0 || ino >= fs->sb.inode_count) return false;
    u64 pos = (u64)ino * INODE_SIZE;
    u8 *b = bread(fs, fs->sb.inode_table + pos / BLOCK_SIZE);
    if (!b) return false;
    memcpy(out, b + pos % BLOCK_SIZE, INODE_SIZE);
    /* Kernels before E7.9 let a size grow past what bmap maps, and a disk may have such a file: the rest of
       it is a hole that nothing can fill, so here the file ends where the map does. */
    out->size = MIN(out->size, MAX_SIZE);
    return true;
}

static bool inode_put(struct efs3 *fs, u32 ino, const struct efs3_inode *in) {
    u64 pos = (u64)ino * INODE_SIZE;
    u64 block = fs->sb.inode_table + pos / BLOCK_SIZE;
    u8 *b = bread(fs, block);
    if (!b) return false;
    memcpy(b + pos % BLOCK_SIZE, in, INODE_SIZE);
    return bwrite(fs, block, b);
}

/* Finds a clear bit in a bitmap spread over consecutive blocks, sets it and returns it (0 = none). */
static u32 bitmap_alloc(struct efs3 *fs, u32 first_block, u32 nbits, u32 *hint) {
    const u32 bits_per_block = BLOCK_SIZE * 8;
    for (u32 k = 0; k < nbits; k += 8) {
        u32 bit = ((*hint + k) % nbits) & ~7u;
        u64 block = first_block + bit / bits_per_block;
        u8 *b = bread(fs, block);
        if (!b) return 0;
        u32 byte = (bit % bits_per_block) / 8;
        if (b[byte] == 0xFF) continue;
        u32 i = (u32)__builtin_ctz(~(u32)b[byte] & 0xFF);
        if (bit + i >= nbits) continue;
        b[byte] |= (u8)(1 << i);
        if (!bwrite(fs, block, b)) return 0;
        *hint = bit + i;
        return bit + i;
    }
    return 0;
}

static void bitmap_clear(struct efs3 *fs, u32 first_block, u32 bit) {
    u64 block = first_block + bit / (BLOCK_SIZE * 8);
    u8 *b = bread(fs, block);
    if (!b) return;
    b[(bit % (BLOCK_SIZE * 8)) / 8] &= (u8)~(1 << (bit % 8));
    bwrite(fs, block, b);
}

static u32 alloc_block(struct efs3 *fs) {
    if (!fs->sb.free_blocks) return 0;
    u32 b = bitmap_alloc(fs, fs->sb.block_bitmap, fs->sb.block_count, &fs->block_hint);
    if (!b) return 0;
    if (!block_ok(fs, b)) return checked(fs, b);   /* a corrupt bitmap hands out metadata: EIO, the change is dropped */
    fs->sb.free_blocks--;
    write_super(fs);
    return zero_new_block(fs, b) ? b : 0;
}

static void free_block(struct efs3 *fs, u32 b) {
    if (!b) return;
    if (!block_ok(fs, b)) {   /* a corrupt pointer: not a block of this file, so its bit is left alone */
        tell_bad(fs, b);
        return;
    }
    if (fs->tx_free_count == fs->tx_free_cap) {   /* freed in the bitmap when the transaction commits */
        u32 cap = fs->tx_free_cap ? fs->tx_free_cap * 2 : 256;
        u32 *n = cap <= efs3_free_list_max ? krealloc(fs->tx_free, cap * sizeof *n) : NULL;
        if (!n) {   /* no memory: the operation fails, as freeing it now would let this transaction reuse it (7.6) */
            tx_fail(fs, -ENOMEM);
            return;
        }
        fs->tx_free = n;
        fs->tx_free_cap = cap;
    }
    fs->tx_free[fs->tx_free_count++] = b;
}

static u32 alloc_inode(struct efs3 *fs) {
    if (!fs->sb.free_inodes) return 0;
    u32 n = bitmap_alloc(fs, fs->sb.inode_bitmap, fs->sb.inode_count, &fs->inode_hint);
    if (!n) return 0;
    fs->sb.free_inodes--;
    write_super(fs);
    return n;
}

static void free_inode(struct efs3 *fs, u32 n) {
    bitmap_clear(fs, fs->sb.inode_bitmap, n);
    fs->sb.free_inodes++;
    write_super(fs);
}

/* ---- block mapping ----------------------------------------------------------- */

/* Reads entry i of an indirect block; with `alloc`, allocates a block for an empty entry. */
static u32 indirect_entry(struct efs3 *fs, u32 table, u32 i, bool alloc) {
    u8 *b = bread(fs, table);
    if (!b) return 0;
    u32 v = ((u32 *)b)[i];
    if (v || !alloc) return checked(fs, v);
    v = alloc_block(fs);   /* invalidates b */
    if (!v) return 0;
    b = bread(fs, table);
    if (!b) return 0;
    ((u32 *)b)[i] = v;
    bwrite(fs, table, b);
    return v;
}

/* Disk block of file block `fb` (0 = hole, or a block that cannot be read: then read_failed is set). With `alloc`,
   fills holes; the caller saves the inode. */
static u32 bmap(struct efs3 *fs, struct efs3_inode *in, u64 fb, bool alloc) {
    if (fb < 12) {
        if (!in->direct[fb] && alloc) in->direct[fb] = alloc_block(fs);
        return checked(fs, in->direct[fb]);
    }
    fb -= 12;
    if (fb < PTRS) {
        if (!in->indirect && (!alloc || !(in->indirect = alloc_block(fs)))) return 0;
        if (!checked(fs, in->indirect)) return 0;
        return indirect_entry(fs, in->indirect, (u32)fb, alloc);
    }
    fb -= PTRS;
    if (fb >= (u64)PTRS * PTRS) return 0;
    if (!in->dindirect && (!alloc || !(in->dindirect = alloc_block(fs)))) return 0;
    if (!checked(fs, in->dindirect)) return 0;
    u32 inner = indirect_entry(fs, in->dindirect, (u32)(fb / PTRS), alloc);
    return inner ? indirect_entry(fs, inner, (u32)(fb % PTRS), alloc) : 0;
}

/* Frees every data block from file block `first` on (and indirect blocks that become unused). An indirect block
   outside the data area is not read (corrupt: its pointer is dropped); a read that fails fails the transaction. */
static void free_from(struct efs3 *fs, struct efs3_inode *in, u64 first) {
    for (u64 fb = first; fb < 12; fb++) {
        free_block(fs, in->direct[fb]);
        in->direct[fb] = 0;
    }
    if (in->indirect) {
        u64 start = first > 12 ? first - 12 : 0;
        for (u64 i = start; i < PTRS && block_ok(fs, in->indirect); i++) {
            u8 *b = bread(fs, in->indirect);
            if (!b) return;
            u32 v = ((u32 *)b)[i];
            if (!v) continue;
            if (start) {   /* the table stays: clear the entry */
                ((u32 *)b)[i] = 0;
                bwrite(fs, in->indirect, b);
            }
            free_block(fs, v);
        }
        if (start == 0) {
            free_block(fs, in->indirect);
            in->indirect = 0;
        }
    }
    if (in->dindirect) {
        u64 start = first > 12 + PTRS ? first - 12 - PTRS : 0;
        for (u64 j = start / PTRS; j < PTRS && block_ok(fs, in->dindirect); j++) {
            u8 *outer = bread(fs, in->dindirect);
            if (!outer) return;
            u32 inner = ((u32 *)outer)[j];
            if (!inner) continue;
            u64 from = j == start / PTRS ? start % PTRS : 0;
            for (u64 i = from; i < PTRS && block_ok(fs, inner); i++) {
                u8 *b = bread(fs, inner);
                if (!b) return;
                u32 v = ((u32 *)b)[i];
                if (!v) continue;
                if (from) {
                    ((u32 *)b)[i] = 0;
                    bwrite(fs, inner, b);
                }
                free_block(fs, v);
            }
            if (from == 0) {
                if (start) {   /* the outer table stays */
                    outer = bread(fs, in->dindirect);
                    if (outer) {
                        ((u32 *)outer)[j] = 0;
                        bwrite(fs, in->dindirect, outer);
                    }
                }
                free_block(fs, inner);
            }
        }
        if (start == 0) {
            free_block(fs, in->dindirect);
            in->dindirect = 0;
        }
    }
}

/*
 * Big truncations (and deletions) run in steps from the end of the file, one transaction each:
 * freeing a block stages the bitmap block of its 128 MiB group, so a fragmented file on a big disk
 * could otherwise need more blocks than one transaction holds. Each step leaves a smaller but
 * consistent file, so a power cut between steps only leaves the truncation unfinished.
 */
u32 efs3_step_blocks = 4096;   /* 16 MiB per step at most */

struct step {
    u32 groups[TX_MAX];          /* the bitmap blocks the step's frees touch */
    u32 ngroups, max_groups;
    u64 blocks;
};

/* Counts block `b` among those the step frees; false if it does not fit the step. */
static bool step_add(struct step *s, u32 b) {
    if (!b) return true;
    if (s->blocks >= efs3_step_blocks) return false;
    u32 g = b / (BLOCK_SIZE * 8), i = s->ngroups;
    while (i > 0 && s->groups[i - 1] != g) i--;
    if (!i) {
        if (s->ngroups == s->max_groups) return false;
        s->groups[s->ngroups++] = g;
    }
    s->blocks++;
    return true;
}

/* The file block from which freeing everything up to `end` (with the indirect blocks that empties)
   fits one transaction, going down from `end` but not below `first`. Every indirect block passed
   counts, freed or not. Returns `first` if all of it fits. */
static u64 step_start(struct efs3 *fs, const struct efs3_inode *in, u64 first, u64 end) {
    struct step s = {.max_groups = tx_capacity(fs) > 24 ? tx_capacity(fs) - 16 : 8};
    const u64 d0 = 12 + PTRS;   /* the first file block under the double indirect block */
    u64 fb = end;
    if (fb > MAX(first, d0) && in->dindirect) {
        if (!step_add(&s, in->dindirect)) return fb;
        while (fb > MAX(first, d0)) {
            u64 j = (fb - 1 - d0) / PTRS, base = d0 + j * PTRS, lo = MAX(first, base);
            u8 *outer = block_ok(fs, in->dindirect) ? bread(fs, in->dindirect) : NULL;   /* free_from reads no other */
            u32 inner = outer ? ((u32 *)outer)[j] : 0;
            if (inner) {
                if (!step_add(&s, inner)) return fb;
                u32 *t = block_ok(fs, inner) ? (u32 *)bread(fs, inner) : NULL;
                for (; t && fb > lo; fb--)
                    if (!step_add(&s, t[fb - 1 - base])) return fb;
            }
            fb = lo;
        }
    }
    fb = MIN(fb, MAX(first, d0));
    if (fb > MAX(first, 12) && in->indirect) {
        if (!step_add(&s, in->indirect)) return fb;
        u32 *t = block_ok(fs, in->indirect) ? (u32 *)bread(fs, in->indirect) : NULL;
        for (; t && fb > MAX(first, 12); fb--)
            if (!step_add(&s, t[fb - 1 - 12])) return fb;
    }
    for (fb = MIN(fb, MAX(first, 12)); fb > first; fb--)
        if (!step_add(&s, in->direct[fb - 1])) return fb;
    return first;
}

/* ---- file data ---------------------------------------------------------------- */

static i64 data_read(struct efs3 *fs, const struct efs3_inode *in, u64 off, u8 *buf, u64 len) {
    if (off >= in->size) return 0;
    len = MIN(len, in->size - off);
    struct efs3_inode copy = *in;
    for (u64 done = 0; done < len;) {
        u64 fb = (off + done) / BLOCK_SIZE, within = (off + done) % BLOCK_SIZE;
        u64 n = MIN(len - done, BLOCK_SIZE - within);
        u32 b = bmap(fs, &copy, fb, false);
        if (!b && fs->read_failed) return done ? (i64)done : -EIO;   /* an unreadable or corrupt table: no hole */
        if (!b) {
            memset(buf + done, 0, n);
        } else {
            u8 *data = bread(fs, b);
            if (!data) return done ? (i64)done : -EIO;
            memcpy(buf + done, data + within, n);
        }
        done += n;
    }
    return (i64)len;
}

/* Why bmap(..., true) gave no block (read_failed is cleared when a transaction starts): a read failed, or a block
   number is corrupt, or the disk is full. */
static int no_block(const struct efs3 *fs) { return fs->read_failed ? -EIO : -ENOSPC; }

/* Writes and updates in->size; the caller saves the inode. */
static i64 data_write(struct efs3 *fs, struct efs3_inode *in, u64 off, const u8 *buf, u64 len) {
    u64 done = 0;
    int err = -EIO;   /* the result if nothing is written */
    while (done < len) {
        u64 fb = (off + done) / BLOCK_SIZE, within = (off + done) % BLOCK_SIZE;
        u64 n = MIN(len - done, BLOCK_SIZE - within);
        u32 b = bmap(fs, in, fb, true);
        if (!b) {
            err = no_block(fs);
            break;
        }
        if (n == BLOCK_SIZE) {
            if (!block_write(fs->dev, b, buf + done)) break;
        } else {
            u8 *data = bread(fs, b);
            if (!data) break;
            memcpy(data + within, buf + done, n);
            if (!block_write(fs->dev, b, data)) break;
        }
        done += n;
        if (off + done > in->size) in->size = off + done;
    }
    if (done == 0 && len) return err;
    return (i64)done;
}

static void set_size(struct efs3 *fs, struct efs3_inode *in, u64 size) {
    if (size < in->size) {
        free_from(fs, in, ALIGN_UP(size, BLOCK_SIZE) / BLOCK_SIZE);
        if (size % BLOCK_SIZE) {   /* zero the rest of the last block, so growing later shows zeros: staged with */
            u32 b = bmap(fs, in, size / BLOCK_SIZE, false);   /* the new size, so a cut before the commit keeps the */
            u8 *data = b ? bread(fs, b) : NULL;                  /* old size with its bytes (7.5) */
            if (data) {
                memset(data + size % BLOCK_SIZE, 0, BLOCK_SIZE - size % BLOCK_SIZE);
                bwrite(fs, b, data);
            }
        }
    }
    in->size = size;
}

/* ---- directories -------------------------------------------------------------- */

/* True if the record at `off` lies inside its block, and its name inside the record. */
static bool record_ok(const struct dirent_raw *r, u32 off) {
    return r->rec_len >= 8 && r->rec_len % 4 == 0 && off + r->rec_len <= BLOCK_SIZE && 8u + r->name_len <= r->rec_len;
}

/* Calls `fn` for each record; stops when it returns true. Returns false on a corrupt directory. */
typedef bool (*record_fn)(struct dirent_raw *r, u32 block, u32 offset, void *ctx);

static bool dir_iterate(struct efs3 *fs, struct efs3_inode *dir, record_fn fn, void *ctx, bool *stopped) {
    *stopped = false;
    for (u64 fb = 0; fb < dir->size / BLOCK_SIZE; fb++) {
        u32 b = bmap(fs, dir, fb, false);
        u8 *data = b ? bread(fs, b) : NULL;
        if (!data) return false;
        for (u32 off = 0; off < BLOCK_SIZE;) {
            struct dirent_raw *r = (struct dirent_raw *)(data + off);
            if (!record_ok(r, off)) return false;
            if (fn(r, b, off, ctx)) {
                *stopped = true;
                return true;
            }
            data = bread(fs, b);   /* fn may have used the cache */
            if (!data) return false;
            off += ((struct dirent_raw *)(data + off))->rec_len;
        }
    }
    return true;
}

struct find_ctx {
    const char *name;
    u32 len;
    u32 ino, block, offset;
    u8 type;
};

static bool find_fn(struct dirent_raw *r, u32 block, u32 offset, void *p) {
    struct find_ctx *c = p;
    if (!r->ino || r->name_len != c->len || memcmp(r->name, c->name, c->len)) return false;
    c->ino = r->ino;
    c->type = r->type;
    c->block = block;
    c->offset = offset;
    return true;
}

/* 1 = found, 0 = not found, <0 = error */
static int dir_find(struct efs3 *fs, struct efs3_inode *dir, const char *name, u32 len, struct find_ctx *c) {
    c->name = name;
    c->len = len;
    bool stopped;
    if (!dir_iterate(fs, dir, find_fn, c, &stopped)) return -EIO;
    return stopped ? 1 : 0;
}

static u16 record_size(u32 name_len) { return (u16)((8 + name_len + 3) & ~3u); }

struct add_ctx {
    struct efs3 *fs;
    const char *name;
    u32 len, ino;
    u8 type;
};

static bool add_fn(struct dirent_raw *r, u32 block, u32 offset, void *p) {
    struct add_ctx *c = p;
    u16 need = record_size(c->len);
    u16 used = r->ino ? record_size(r->name_len) : 0;
    if (r->rec_len - used < need) return false;
    u8 *data = bread(c->fs, block);
    if (!data) return false;
    r = (struct dirent_raw *)(data + offset);
    struct dirent_raw *n = r;
    if (used) {   /* split this record: it keeps `used` bytes, the new one gets the rest */
        n = (struct dirent_raw *)((u8 *)r + used);
        n->rec_len = r->rec_len - used;
        r->rec_len = used;
    }
    n->ino = c->ino;
    n->name_len = (u8)c->len;
    n->type = c->type;
    memcpy(n->name, c->name, c->len);
    bwrite(c->fs, block, data);
    return true;
}

static int dir_add(struct efs3 *fs, u32 dir_ino, struct efs3_inode *dir, const char *name, u32 len, u32 ino, u8 type) {
    struct add_ctx c = {fs, name, len, ino, type};
    bool stopped;
    if (!dir_iterate(fs, dir, add_fn, &c, &stopped)) return -EIO;
    if (stopped) return 0;
    /* no room: append a block holding one record that covers it */
    u64 fb = dir->size / BLOCK_SIZE;
    u32 b = bmap(fs, dir, fb, true);
    if (!b) return -ENOSPC;
    u8 *data = bread(fs, b);
    if (!data) return -EIO;
    struct dirent_raw *r = (struct dirent_raw *)data;
    r->ino = ino;
    r->rec_len = BLOCK_SIZE;
    r->name_len = (u8)len;
    r->type = type;
    memcpy(r->name, name, len);
    bwrite(fs, b, data);
    dir->size += BLOCK_SIZE;
    return inode_put(fs, dir_ino, dir) ? 0 : -EIO;
}

struct remove_ctx {
    struct efs3 *fs;
    const char *name;
    u32 len;
    u32 prev_block, prev_offset;
    bool have_prev;
};

static bool remove_fn(struct dirent_raw *r, u32 block, u32 offset, void *p) {
    struct remove_ctx *c = p;
    if (offset == 0) c->have_prev = false;
    if (!r->ino || r->name_len != c->len || memcmp(r->name, c->name, c->len)) {
        c->have_prev = true;
        c->prev_block = block;
        c->prev_offset = offset;
        return false;
    }
    u8 *data = bread(c->fs, block);
    if (!data) return true;
    r = (struct dirent_raw *)(data + offset);
    if (c->have_prev && c->prev_block == block)   /* merge into the previous record */
        ((struct dirent_raw *)(data + c->prev_offset))->rec_len += r->rec_len;
    r->ino = 0;   /* a merged header stays behind as slack: it must not look alive */
    bwrite(c->fs, block, data);
    return true;
}

static int dir_remove(struct efs3 *fs, struct efs3_inode *dir, const char *name, u32 len) {
    struct remove_ctx c = {fs, name, len, 0, 0, false};
    bool stopped;
    if (!dir_iterate(fs, dir, remove_fn, &c, &stopped)) return -EIO;
    return stopped ? 0 : -ENOENT;
}

static bool nonempty_fn(struct dirent_raw *r, u32 block, u32 offset, void *p) {
    (void)block, (void)offset, (void)p;
    if (!r->ino) return false;
    bool dot = (r->name_len == 1 && r->name[0] == '.') || (r->name_len == 2 && r->name[0] == '.' && r->name[1] == '.');
    return !dot;
}

static int dir_is_empty(struct efs3 *fs, struct efs3_inode *dir) {
    bool stopped;
    if (!dir_iterate(fs, dir, nonempty_fn, NULL, &stopped)) return -EIO;
    return stopped ? 0 : 1;
}

/* ---- vnodes -------------------------------------------------------------------- */

static struct vnode *get_vnode(struct efs3 *fs, u32 ino) {
    for (struct vnode *v = fs->cache; v; v = v->cache_next)
        if (v->ino == ino) {
            vnode_ref(v);
            return v;
        }
    struct efs3_inode in;
    if (!inode_get(fs, ino, &in)) return NULL;
    struct vnode *v = kcalloc(1, sizeof *v);
    if (!v) return NULL;
    u16 t = in.mode & S_IFMT;
    v->type = t == S_IFDIR ? VN_DIR : t == S_IFLNK ? VN_SYMLINK : t == S_IFIFO ? VN_FIFO : t == S_IFSOCK ? VN_SOCKET : VN_FILE;
    v->refs = 1;
    v->ino = ino;
    v->ops = &efs3_ops;
    v->fs = fs;
    v->cache_next = fs->cache;
    fs->cache = v;
    return v;
}

static bool is_open(struct efs3 *fs, u32 ino) {
    for (struct vnode *v = fs->cache; v; v = v->cache_next)
        if (v->ino == ino && __atomic_load_n(&v->refs, __ATOMIC_ACQUIRE) > 0) return true;
    return false;
}

static void destroy_inode(struct efs3 *fs, u32 ino, struct efs3_inode *in) {
    free_from(fs, in, 0);
    memset(in, 0, sizeof *in);
    inode_put(fs, ino, in);
    free_inode(fs, ino);
}

static int destroy_committed(struct efs3 *fs, u32 ino);

/* Takes the file system's lock; a transaction starts with no failed read. For a change, returns the error that
   refuses it: after a disk error in a commit nothing changes until the next mount. */
static int fs_lock(struct efs3 *fs, bool change) {
    mutex_lock(&fs->lock);
    fs->read_failed = false;
    return change ? fs->failed : 0;
}

/*
 * Drops a reference. The drop to zero happens only under fs->lock, in the same critical section
 * that takes the vnode out of the cache: get_vnode (also under the lock) therefore never finds a
 * vnode with no references, the vnode is freed exactly once, and is_open() sees every vnode still
 * in the cache as open. Other drops need no lock: they never reach zero.
 */
static void efs3_put(struct vnode *v) {
    struct efs3 *fs = v->fs;
    int n = __atomic_load_n(&v->refs, __ATOMIC_ACQUIRE);
    while (n > 1)
        if (__atomic_compare_exchange_n(&v->refs, &n, n - 1, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
    fs_lock(fs, false);
    if (__atomic_sub_fetch(&v->refs, 1, __ATOMIC_ACQ_REL) > 0) {   /* referenced again meanwhile */
        mutex_unlock(&fs->lock);
        return;
    }
    for (struct vnode **p = &fs->cache; *p; p = &(*p)->cache_next)
        if (*p == v) {
            *p = v->cache_next;
            break;
        }
    struct efs3_inode in;
    if (inode_get(fs, (u32)v->ino, &in) && in.links == 0) destroy_committed(fs, (u32)v->ino);   /* deleted while open */
    mutex_unlock(&fs->lock);
    kfree(v);
}

/* ---- operations ---------------------------------------------------------------- */

/* Change times: `mtime` for content changes (write, truncate, directory entries). */
static void stamp(struct efs3_inode *in, bool mtime) {
    u64 now = time_realtime_ns();
    in->ctime = now;
    if (mtime) in->mtime = now;
}

static void touch_dir(struct efs3 *fs, u32 ino) {
    struct efs3_inode d;
    if (!inode_get(fs, ino, &d)) return;
    stamp(&d, true);
    inode_put(fs, ino, &d);
}

/* Truncates inode `ino` towards `size` in steps of one committed transaction each, until the rest
   fits one transaction: the caller's. Called with the lock held, outside a transaction. */
static int shrink(struct efs3 *fs, u32 ino, u64 size) {
    u64 first = ALIGN_UP(size, BLOCK_SIZE) / BLOCK_SIZE;
    for (;;) {
        struct efs3_inode in;
        if (!inode_get(fs, ino, &in)) return -EIO;
        u64 end = ALIGN_UP(in.size, BLOCK_SIZE) / BLOCK_SIZE;
        if (end <= first) return 0;
        u64 cut = step_start(fs, &in, first, end);
        if (cut <= first) return 0;
        if (cut >= end) cut = end - 1;   /* not even one block fits: try, and fail if it does not */
        free_from(fs, &in, cut);
        in.size = cut * BLOCK_SIZE;
        stamp(&in, true);
        if (!inode_put(fs, ino, &in) && !fs->tx_error) fs->tx_error = -EIO;
        int r = tx_end(fs);
        if (r < 0) return r;
    }
}

/* True if freeing all of the inode's blocks fits one transaction. */
static bool fits_one_step(struct efs3 *fs, const struct efs3_inode *in) {
    return step_start(fs, in, 0, ALIGN_UP(in->size, BLOCK_SIZE) / BLOCK_SIZE) == 0;
}

/* Frees an inode that has no links left and is not open, in as many transactions as its blocks
   need: meanwhile it is an orphan (no links, still allocated), which the next mount frees if the
   power goes off. Called with the lock held, outside a transaction. */
static int destroy_committed(struct efs3 *fs, u32 ino) {
    if (fs->failed) return fs->failed;   /* it stays an orphan, which the next mount frees */
    fs->read_failed = false;             /* a new transaction */
    int r = shrink(fs, ino, 0);
    struct efs3_inode in;
    if (r == 0 && !inode_get(fs, ino, &in)) r = -EIO;
    if (r == 0) destroy_inode(fs, ino, &in);
    if (r < 0) tx_fail(fs, r);
    int e = tx_end(fs);
    return r < 0 ? r : e;
}

/* Ends the transaction of an unlink or rename, then frees the inode it left without links if that
   was too big to free inside it. */
static int end_and_reap(struct efs3 *fs, int r) {
    if (r < 0) tx_fail(fs, r);   /* a failed operation changes nothing (7.2) */
    int e = tx_end(fs);
    u32 doomed = fs->doomed;
    fs->doomed = 0;
    if (doomed) destroy_committed(fs, doomed);
    return e < 0 ? e : r;
}

#define LOCKED(fs, expr)              \
    ({                                \
        fs_lock(fs, false);           \
        __typeof__(expr) _r = (expr); \
        mutex_unlock(&(fs)->lock);    \
        _r;                           \
    })

/* An operation that changes the file system: one transaction. One that fails changes nothing (7.2, 7.3). */
#define TX(fs, expr)                            \
    ({                                          \
        int _f = fs_lock(fs, true);             \
        __typeof__(expr) _r = _f ? _f : (expr); \
        if (!_f) {                              \
            if (_r < 0) tx_fail(fs, (int)_r);   \
            int _e = tx_end(fs);                \
            if (_e < 0) _r = _e;                \
        }                                       \
        mutex_unlock(&(fs)->lock);              \
        _r;                                     \
    })

static u8 file_type(u16 mode) {
    u16 t = mode & S_IFMT;
    return t == S_IFDIR ? FT_DIR : t == S_IFLNK ? FT_SYMLINK : t == S_IFIFO ? FT_FIFO : t == S_IFSOCK ? FT_SOCK : FT_FILE;
}

static i64 do_read(struct efs3 *fs, struct vnode *v, u64 off, void *buf, u64 len) {
    struct efs3_inode in;
    if (!inode_get(fs, (u32)v->ino, &in)) return -EIO;
    return data_read(fs, &in, off, buf, len);
}

/*
 * The caller's buffer may be the program's memory, which is never touched under fs->lock (E7.14): a fault there
 * may read a file of this file system (a mapping put at that address meanwhile), and take fs->lock again, and it
 * takes mm->lock, which comes before fs->lock. Data goes through a kernel buffer, a piece at a time, each piece
 * one locked step; out of memory, a small one on the stack.
 */
#define BOUNCE_MAX (256 * KiB)   /* one write transaction: its metadata fits the journal */

struct bounce {
    u8 small[512];
    u8 *heap;
    u8 *buf;
    u64 size;
};

static void bounce_get(struct bounce *b, u64 len) {
    b->size = MIN(len, (u64)BOUNCE_MAX);
    b->heap = b->size > sizeof b->small ? kmalloc(b->size) : NULL;
    if (!b->heap) b->size = MIN(b->size, sizeof b->small);
    b->buf = b->heap ? b->heap : b->small;
}

/* A fault on the program's memory in a copy ends the process (SIGSEGV), and the copy goes on with zeros
   (kernel_user_fault maps a zero page): what it copied must not be used. */
static bool copy_faulted(void) {
    __asm__ volatile("" ::: "memory");   /* the copy, and a fault in it, before the look at exiting */
    struct process *p = thread_current()->process;
    return p && p->exiting;
}

static i64 efs3_read(struct vnode *v, u64 off, void *buf, u64 len) {
    struct efs3 *fs = v->fs;
    if (v->type == VN_DIR) return -EISDIR;
    struct bounce b;
    bounce_get(&b, len);
    i64 done = 0, r = 0;
    while ((u64)done < len) {
        u64 n = MIN(len - (u64)done, b.size);
        r = LOCKED(fs, do_read(fs, v, off + (u64)done, b.buf, n));
        if (r <= 0) break;
        memcpy((u8 *)buf + done, b.buf, (u64)r);   /* no lock held: a fault here may read a file */
        done += r;
        if ((u64)r < n) break;
    }
    kfree(b.heap);
    return done ? done : r;
}

static i64 do_write(struct efs3 *fs, struct vnode *v, u64 off, const void *buf, u64 len) {
    struct efs3_inode in;
    if (!inode_get(fs, (u32)v->ino, &in)) return -EIO;
    i64 r = data_write(fs, &in, off, buf, len);
    if (r > 0) stamp(&in, true);
    if (!inode_put(fs, (u32)v->ino, &in)) return -EIO;
    return r;
}

static i64 efs3_write(struct vnode *v, u64 off, const void *buf, u64 len) {
    struct efs3 *fs = v->fs;
    if (v->type == VN_DIR) return -EISDIR;
    if (len && off >= MAX_SIZE) return -EFBIG;   /* a write that crosses it ends there (bmap), as on Linux */
    /* big writes in pieces of 256 KiB, one transaction each, so the metadata of one fits the journal; each piece
       is copied from the caller's buffer before the lock (see efs3_read) */
    struct bounce b;
    bounce_get(&b, len);
    u64 done = 0;
    i64 r = 0;
    while (done < len) {
        u64 n = MIN(len - done, b.size);
        memcpy(b.buf, (const u8 *)buf + done, n);
        if (copy_faulted()) {   /* zeros, not the program's data: nothing of it is written */
            r = -EFAULT;
            break;
        }
        r = TX(fs, do_write(fs, v, off + done, b.buf, n));
        if (r < 0) break;
        done += (u64)r;
        if ((u64)r < n) break;
    }
    kfree(b.heap);
    return done ? (i64)done : r;
}

static int do_truncate(struct efs3 *fs, struct vnode *v, u64 size) {
    struct efs3_inode in;
    if (!inode_get(fs, (u32)v->ino, &in)) return -EIO;
    set_size(fs, &in, size);
    stamp(&in, true);
    return inode_put(fs, (u32)v->ino, &in) ? 0 : -EIO;
}

static int efs3_truncate(struct vnode *v, u64 size) {
    struct efs3 *fs = v->fs;
    if (v->type == VN_DIR) return -EISDIR;
    if (size > MAX_SIZE) return -EFBIG;
    int r = fs_lock(fs, true);
    if (r == 0) r = shrink(fs, (u32)v->ino, size);   /* a big cut: every step but the last */
    if (r == 0) r = do_truncate(fs, v, size);
    if (r < 0) tx_fail(fs, r);
    int e = tx_end(fs);
    mutex_unlock(&fs->lock);
    return r < 0 ? r : e;
}

/*
 * fallocate(): gives [off, off + len) zeroed blocks (holes filled; alloc_block zeroes them); `grow`
 * (mode 0) makes the file at least off + len long. One piece of the range, in one transaction. If
 * the disk fills up, that piece fails whole (the pieces before it stay).
 */
static int do_fallocate(struct efs3 *fs, struct vnode *v, u64 off, u64 len, bool grow) {
    struct efs3_inode in;
    if (!inode_get(fs, (u32)v->ino, &in)) return -EIO;
    u64 first = off / BLOCK_SIZE, end = ALIGN_UP(off + len, BLOCK_SIZE) / BLOCK_SIZE, fb = first;
    while (fb < end && bmap(fs, &in, fb, true)) fb++;
    u64 covered = fb == end ? off + len : fb > first ? fb * BLOCK_SIZE : 0;
    if (grow && covered > in.size) {
        in.size = covered;
        stamp(&in, true);
    }
    if (!inode_put(fs, (u32)v->ino, &in)) return -EIO;
    return fb == end ? 0 : no_block(fs);
}

/* FALLOC_FL_KEEP_SIZE only inside the file: blocks past its end would be outside what truncation and
   fsck look at, so a range reaching past it is -EOPNOTSUPP. Pieces of 256 KiB, as for write. */
static int efs3_fallocate(struct vnode *v, int mode, u64 off, u64 len) {
    struct efs3 *fs = v->fs;
    if (v->type != VN_FILE) return -ENODEV;
    if (off + len > MAX_SIZE) return -EFBIG;
    bool keep = mode & FALLOC_FL_KEEP_SIZE;
    if (keep) {
        struct efs3_inode in;
        if (!LOCKED(fs, inode_get(fs, (u32)v->ino, &in))) return -EIO;
        if (off + len > in.size) return -EOPNOTSUPP;
    }
    for (u64 done = 0; done < len;) {
        u64 n = MIN(len - done, 256 * KiB);
        int r = TX(fs, do_fallocate(fs, v, off + done, n, !keep));
        if (r < 0) return r;
        done += n;
    }
    return 0;
}

static int do_lookup(struct efs3 *fs, struct vnode *dir, const char *name, u32 len, struct vnode **out) {
    struct efs3_inode d;
    if (!inode_get(fs, (u32)dir->ino, &d)) return -EIO;
    struct find_ctx c;
    int r = dir_find(fs, &d, name, len, &c);
    if (r <= 0) return r ? r : -ENOENT;
    *out = get_vnode(fs, c.ino);
    return *out ? 0 : -EIO;
}

static int efs3_lookup(struct vnode *dir, const char *name, u32 len, struct vnode **out) {
    struct efs3 *fs = dir->fs;
    return LOCKED(fs, do_lookup(fs, dir, name, len, out));
}

static int do_create(struct efs3 *fs, struct vnode *dir, const char *name, u32 len, int type,
                     const struct vnode_attr *attr, struct vnode **out) {
    struct efs3_inode d;
    if (!inode_get(fs, (u32)dir->ino, &d)) return -EIO;
    if (d.links == 0) return -ENOENT;   /* the directory was deleted */
    struct find_ctx c;
    int r = dir_find(fs, &d, name, len, &c);
    if (r < 0) return r;
    if (r > 0) return -EEXIST;

    /* From here on a failure drops the transaction whole (TX), so nothing staged needs undoing; tx_end turns
       an ENOSPC that followed a failed read into EIO. */
    u32 ino = alloc_inode(fs);
    if (!ino) return -ENOSPC;
    struct efs3_inode in;
    memset(&in, 0, sizeof in);
    in.uid = attr->uid;
    in.gid = attr->gid;
    in.atime = in.mtime = in.ctime = time_realtime_ns();
    if (type == VN_DIR) {
        in.mode = (u16)(S_IFDIR | (attr->mode & 07777));
        in.links = 2;
        u32 b = bmap(fs, &in, 0, true);
        u8 *data = b ? bread(fs, b) : NULL;
        if (!data) return -ENOSPC;
        struct dirent_raw *dot = (struct dirent_raw *)data;
        *dot = (struct dirent_raw){(u32)ino, 12, 1, FT_DIR};
        dot->name[0] = '.';
        struct dirent_raw *dotdot = (struct dirent_raw *)(data + 12);
        *dotdot = (struct dirent_raw){(u32)dir->ino, BLOCK_SIZE - 12, 2, FT_DIR};
        dotdot->name[0] = dotdot->name[1] = '.';
        bwrite(fs, b, data);
        in.size = BLOCK_SIZE;
    } else {
        /* a regular file, or a named pipe or socket (an inode with no data) */
        u16 kind = type == VN_FIFO ? S_IFIFO : type == VN_SOCKET ? S_IFSOCK : S_IFREG;
        in.mode = (u16)(kind | (attr->mode & 07777));
        in.links = 1;
    }
    if (!inode_put(fs, ino, &in)) return -EIO;
    if (!inode_get(fs, (u32)dir->ino, &d)) return -EIO;   /* re-read: allocation touched the cache */
    r = dir_add(fs, (u32)dir->ino, &d, name, len, ino, file_type(in.mode));
    if (r < 0) return r;
    if (!inode_get(fs, (u32)dir->ino, &d)) return -EIO;
    if (type == VN_DIR) d.links++;
    stamp(&d, true);
    inode_put(fs, (u32)dir->ino, &d);
    if (fs->tx_error) return fs->tx_error;   /* the transaction will be dropped: no vnode for it */
    if (fs->read_failed) return -EIO;
    *out = get_vnode(fs, ino);
    return *out ? 0 : -EIO;
}

static int efs3_create(struct vnode *dir, const char *name, u32 len, int type, const struct vnode_attr *attr,
                       struct vnode **out) {
    struct efs3 *fs = dir->fs;
    *out = NULL;
    int r = TX(fs, do_create(fs, dir, name, len, type, attr, out));
    if (r < 0 && *out) {   /* made, but a disk error at the commit failed the call: the caller gets no vnode */
        vnode_put(*out);
        *out = NULL;
    }
    return r;
}

/* Drops one link of `ino`; frees it once unused (now, or when the last open file closes). */
static void unlink_inode(struct efs3 *fs, u32 ino, struct efs3_inode *in, bool is_dir) {
    in->links = is_dir ? 0 : in->links - 1;
    stamp(in, false);
    inode_put(fs, ino, in);
    if (in->links == 0 && !is_open(fs, ino)) {
        if (fits_one_step(fs, in)) destroy_inode(fs, ino, in);
        else fs->doomed = ino;   /* in steps, once this transaction has committed */
    }
}

static int do_remove(struct efs3 *fs, struct vnode *dir, const char *name, u32 len, bool is_dir) {
    struct efs3_inode d, t;
    if (!inode_get(fs, (u32)dir->ino, &d)) return -EIO;
    struct find_ctx c;
    int r = dir_find(fs, &d, name, len, &c);
    if (r <= 0) return r ? r : -ENOENT;
    if (!inode_get(fs, c.ino, &t)) return -EIO;
    bool target_dir = (t.mode & S_IFMT) == S_IFDIR;
    if (is_dir && !target_dir) return -ENOTDIR;
    if (!is_dir && target_dir) return -EISDIR;
    if (target_dir) {
        r = dir_is_empty(fs, &t);
        if (r <= 0) return r ? r : -ENOTEMPTY;
    }
    r = dir_remove(fs, &d, name, len);
    if (r < 0) return r;
    unlink_inode(fs, c.ino, &t, target_dir);
    if (!inode_get(fs, (u32)dir->ino, &d)) return -EIO;
    if (target_dir) d.links--;
    stamp(&d, true);
    inode_put(fs, (u32)dir->ino, &d);
    return 0;
}

static int efs3_remove(struct vnode *dir, const char *name, u32 len, bool is_dir) {
    struct efs3 *fs = dir->fs;
    int r = fs_lock(fs, true);
    if (r == 0) r = end_and_reap(fs, do_remove(fs, dir, name, len, is_dir));
    mutex_unlock(&fs->lock);
    return r;
}

/* True if directory `ino` is `ancestor` or lies inside it (follows ".." up to the root). */
static bool inside(struct efs3 *fs, u32 ino, u32 ancestor) {
    for (int depth = 0; depth < 256; depth++) {
        if (ino == ancestor) return true;
        if (ino == fs->sb.root_inode) return false;
        struct efs3_inode d;
        struct find_ctx c;
        if (!inode_get(fs, ino, &d) || dir_find(fs, &d, "..", 2, &c) <= 0) return false;
        ino = c.ino;
    }
    return true;   /* too deep or a loop: refuse */
}

static int do_rename(struct efs3 *fs, struct vnode *od, const char *on, u32 ol, struct vnode *nd, const char *nn, u32 nl) {
    struct efs3_inode odir, ndir, src;
    if (!inode_get(fs, (u32)od->ino, &odir) || !inode_get(fs, (u32)nd->ino, &ndir)) return -EIO;
    struct find_ctx s, t;
    int r = dir_find(fs, &odir, on, ol, &s);
    if (r <= 0) return r ? r : -ENOENT;
    if (!inode_get(fs, s.ino, &src)) return -EIO;
    bool src_dir = (src.mode & S_IFMT) == S_IFDIR;
    if (src_dir && inside(fs, (u32)nd->ino, s.ino)) return -EINVAL;   /* into itself */

    r = dir_find(fs, &ndir, nn, nl, &t);
    if (r < 0) return r;
    if (r > 0) {
        if (t.ino == s.ino) return 0;
        struct efs3_inode target;
        if (!inode_get(fs, t.ino, &target)) return -EIO;
        bool target_dir = (target.mode & S_IFMT) == S_IFDIR;
        if (src_dir != target_dir) return target_dir ? -EISDIR : -ENOTDIR;
        if (target_dir) {   /* a directory may replace an empty one (as in Linux) */
            r = dir_is_empty(fs, &target);
            if (r <= 0) return r ? r : -ENOTEMPTY;
        }
        r = dir_remove(fs, &ndir, nn, nl);   /* replace the existing file or empty directory */
        if (r < 0) return r;
        unlink_inode(fs, t.ino, &target, target_dir);
        if (!inode_get(fs, (u32)nd->ino, &ndir)) return -EIO;
        if (target_dir) {   /* its ".." no longer counts for the new parent */
            ndir.links--;
            if (!inode_put(fs, (u32)nd->ino, &ndir)) return -EIO;
        }
    }
    r = dir_add(fs, (u32)nd->ino, &ndir, nn, nl, s.ino, file_type(src.mode));
    if (r < 0) return r;
    if (!inode_get(fs, (u32)od->ino, &odir)) return -EIO;
    r = dir_remove(fs, &odir, on, ol);
    if (r < 0) return r;
    if (src_dir && od->ino != nd->ino) {   /* ".." now points to the new parent */
        if (!inode_get(fs, s.ino, &src)) return -EIO;
        r = dir_remove(fs, &src, "..", 2);   /* only a read error or a corrupt record fails these (7.11) */
        if (r < 0) return r;
        if (!inode_get(fs, s.ino, &src)) return -EIO;
        r = dir_add(fs, s.ino, &src, "..", 2, (u32)nd->ino, FT_DIR);
        if (r < 0) return r;
        if (!inode_get(fs, (u32)od->ino, &odir)) return -EIO;
        odir.links--;
        inode_put(fs, (u32)od->ino, &odir);
        if (!inode_get(fs, (u32)nd->ino, &ndir)) return -EIO;
        ndir.links++;
        inode_put(fs, (u32)nd->ino, &ndir);
    }
    touch_dir(fs, (u32)od->ino);
    if (nd->ino != od->ino) touch_dir(fs, (u32)nd->ino);
    if (inode_get(fs, s.ino, &src)) {
        stamp(&src, false);
        inode_put(fs, s.ino, &src);
    }
    return 0;
}

static int efs3_rename(struct vnode *od, const char *on, u32 ol, struct vnode *nd, const char *nn, u32 nl) {
    struct efs3 *fs = od->fs;
    if (nd->fs != fs) return -EXDEV;
    int r = fs_lock(fs, true);
    if (r == 0) r = end_and_reap(fs, do_rename(fs, od, on, ol, nd, nn, nl));
    mutex_unlock(&fs->lock);
    return r;
}

struct readdir_ctx {
    u64 skip_until;        /* byte position (block * 4096 + offset) to resume from */
    u64 pos;
    struct dir_entry *out;
    u64 next;
};

static int do_readdir(struct efs3 *fs, struct vnode *dir, u64 *cookie, struct dir_entry *out) {
    struct efs3_inode d;
    if (!inode_get(fs, (u32)dir->ino, &d)) return -EIO;
    u64 pos = *cookie;
    bool resync = true;
    while (pos < d.size) {
        u64 fb = pos / BLOCK_SIZE;
        u32 off = (u32)(pos % BLOCK_SIZE);
        u32 b = bmap(fs, &d, fb, false);
        u8 *data = b ? bread(fs, b) : NULL;
        if (!data) return -EIO;
        if (resync) {   /* the cookie may point into a record that absorbed a removed one: */
            u32 at = 0;   /* start at the first record boundary from it on */
            while (at < off) {
                u16 len = ((struct dirent_raw *)(data + at))->rec_len;
                if (len < 8 || len % 4 || at + len > BLOCK_SIZE) return -EIO;
                at += len;
            }
            resync = false;
            pos += at - off;
            if (at == BLOCK_SIZE) continue;
            off = at;
        }
        struct dirent_raw *r = (struct dirent_raw *)(data + off);
        if (!record_ok(r, off)) return -EIO;
        pos += r->rec_len;
        if (!r->ino) continue;
        out->ino = r->ino;
        out->type = r->type == FT_DIR ? VN_DIR : r->type == FT_SYMLINK ? VN_SYMLINK : r->type == FT_FIFO ? VN_FIFO
                  : r->type == FT_SOCK ? VN_SOCKET : VN_FILE;
        out->name_len = r->name_len;
        memcpy(out->name, r->name, r->name_len);
        out->name[r->name_len] = 0;
        *cookie = pos;
        return 1;
    }
    *cookie = pos;
    return 0;
}

/* A symbolic link: an inode of type S_IFLNK whose one data block holds the target path. */
static int do_symlink(struct efs3 *fs, struct vnode *dir, const char *name, u32 len, const char *target,
                      const struct vnode_attr *attr) {
    u64 tlen = strlen(target);
    if (!tlen || tlen >= BLOCK_SIZE) return -ENAMETOOLONG;
    struct efs3_inode d;
    if (!inode_get(fs, (u32)dir->ino, &d)) return -EIO;
    if (d.links == 0) return -ENOENT;
    struct find_ctx c;
    int r = dir_find(fs, &d, name, len, &c);
    if (r < 0) return r;
    if (r > 0) return -EEXIST;
    u32 ino = alloc_inode(fs);   /* from here on a failure drops the transaction whole (TX) */
    if (!ino) return -ENOSPC;
    struct efs3_inode in;
    memset(&in, 0, sizeof in);
    in.mode = (u16)(S_IFLNK | 0777);
    in.links = 1;
    in.uid = attr->uid;
    in.gid = attr->gid;
    in.atime = in.mtime = in.ctime = time_realtime_ns();
    in.size = tlen;
    u32 b = alloc_block(fs);   /* zeroed */
    if (!b) return -ENOSPC;
    in.direct[0] = b;
    u8 *data = bread(fs, b);
    if (!data) return -EIO;
    memcpy(data, target, tlen);
    bwrite(fs, b, data);   /* with the transaction: the link and its target appear together */
    if (!inode_put(fs, ino, &in)) return -EIO;
    if (!inode_get(fs, (u32)dir->ino, &d)) return -EIO;
    r = dir_add(fs, (u32)dir->ino, &d, name, len, ino, FT_SYMLINK);
    if (r < 0) return r;
    touch_dir(fs, (u32)dir->ino);
    return 0;
}

static int efs3_symlink(struct vnode *dir, const char *name, u32 len, const char *target, const struct vnode_attr *attr) {
    struct efs3 *fs = dir->fs;
    return TX(fs, do_symlink(fs, dir, name, len, target, attr));
}

static int do_readlink(struct efs3 *fs, struct vnode *v, char *buf, u32 size) {
    struct efs3_inode in;
    if (!inode_get(fs, (u32)v->ino, &in)) return -EIO;
    if ((in.mode & S_IFMT) != S_IFLNK) return -EINVAL;
    u32 b = checked(fs, in.direct[0]);
    u8 *data = b ? bread(fs, b) : NULL;
    if (!data) return -EIO;
    u32 n = (u32)MIN(in.size, (u64)size);
    memcpy(buf, data, n);
    return (int)n;
}

static int efs3_readlink(struct vnode *v, char *buf, u32 size) {
    struct efs3 *fs = v->fs;
    return LOCKED(fs, do_readlink(fs, v, buf, size));
}

/* A hard link: one more directory entry for an existing inode. */
static int do_link(struct efs3 *fs, struct vnode *dir, const char *name, u32 len, struct vnode *target) {
    struct efs3_inode d, t;
    if (!inode_get(fs, (u32)dir->ino, &d) || !inode_get(fs, (u32)target->ino, &t)) return -EIO;
    if (d.links == 0 || t.links == 0) return -ENOENT;
    if ((t.mode & S_IFMT) == S_IFDIR) return -EPERM;
    if (t.links == 0xFFFF) return -EMLINK;
    struct find_ctx c;
    int r = dir_find(fs, &d, name, len, &c);
    if (r < 0) return r;
    if (r > 0) return -EEXIST;
    r = dir_add(fs, (u32)dir->ino, &d, name, len, (u32)target->ino, file_type(t.mode));
    if (r < 0) return r;
    if (!inode_get(fs, (u32)target->ino, &t)) return -EIO;
    t.links++;
    stamp(&t, false);
    inode_put(fs, (u32)target->ino, &t);
    touch_dir(fs, (u32)dir->ino);
    return 0;
}

static int efs3_link(struct vnode *dir, const char *name, u32 len, struct vnode *target) {
    struct efs3 *fs = dir->fs;
    if (target->fs != fs) return -EXDEV;
    return TX(fs, do_link(fs, dir, name, len, target));
}

static int efs3_readdir(struct vnode *dir, u64 *cookie, struct dir_entry *out) {
    struct efs3 *fs = dir->fs;
    return LOCKED(fs, do_readdir(fs, dir, cookie, out));
}

static int do_stat(struct efs3 *fs, struct vnode *v, struct vnode_stat *st) {
    struct efs3_inode in;
    if (!inode_get(fs, (u32)v->ino, &in)) return -EIO;
    st->ino = v->ino;
    st->mode = in.mode;
    st->links = in.links;
    st->size = in.size;
    st->blocks = ALIGN_UP(in.size, BLOCK_SIZE) / 512;
    st->dev = 1;
    st->rdev = 0;
    st->uid = in.uid;
    st->gid = in.gid;
    st->atime = in.atime;
    st->mtime = in.mtime;
    st->ctime = in.ctime;
    return 0;
}

static int do_setattr(struct efs3 *fs, struct vnode *v, const struct vnode_attr *a) {
    struct efs3_inode in;
    if (!inode_get(fs, (u32)v->ino, &in)) return -EIO;
    if (a->mask & ATTR_MODE) in.mode = (u16)((in.mode & S_IFMT) | (a->mode & 07777));
    if (a->mask & ATTR_UID) in.uid = a->uid;
    if (a->mask & ATTR_GID) in.gid = a->gid;
    if (a->mask & ATTR_ATIME) in.atime = a->atime;
    if (a->mask & ATTR_MTIME) in.mtime = a->mtime;
    stamp(&in, false);
    return inode_put(fs, (u32)v->ino, &in) ? 0 : -EIO;
}

static int efs3_setattr(struct vnode *v, const struct vnode_attr *a) {
    struct efs3 *fs = v->fs;
    return TX(fs, do_setattr(fs, v, a));
}

static int efs3_stat(struct vnode *v, struct vnode_stat *st) {
    struct efs3 *fs = v->fs;
    return LOCKED(fs, do_stat(fs, v, st));
}

static int efs3_sync(struct vnode *v) {
    struct efs3 *fs = v->fs;
    return LOCKED(fs, fs->failed ? fs->failed : block_flush(fs->dev) ? 0 : -EIO);   /* every transaction is already on the disk */
}

/* f_type of EFS3: "EFS3" in ASCII (0x45 0x46 0x53 0x33), like Linux's magic numbers (EXT4 is
   0xEF53); no Linux file system uses it. Inode 0 is never used, so it is not counted as a file. */
#define EFS3_STATFS_MAGIC 0x45465333

static int efs3_statfs(struct vnode *v, struct vnode_statfs *out) {
    struct efs3 *fs = v->fs;
    *out = (struct vnode_statfs){
        .type = EFS3_STATFS_MAGIC, .bsize = BLOCK_SIZE, .blocks = fs->sb.block_count,
        .bfree = fs->sb.free_blocks, .bavail = fs->sb.free_blocks,   /* no blocks reserved for root */
        .files = fs->sb.inode_count - 1, .ffree = fs->sb.free_inodes, .namelen = NAME_MAX};
    return 0;
}

static const struct vnode_ops efs3_ops = {
    .statfs = efs3_statfs,
    .read = efs3_read,
    .write = efs3_write,
    .truncate = efs3_truncate,
    .fallocate = efs3_fallocate,
    .lookup = efs3_lookup,
    .create = efs3_create,
    .remove = efs3_remove,
    .rename = efs3_rename,
    .readdir = efs3_readdir,
    .stat = efs3_stat,
    .setattr = efs3_setattr,
    .symlink = efs3_symlink,
    .readlink = efs3_readlink,
    .link = efs3_link,
    .sync = efs3_sync,
    .put = efs3_put,
};

/* Frees a file system that has no vnode left. */
static void efs3_free(struct efs3 *fs) {
    for (u32 i = 0; i < fs->tx_count; i++) pmm_free_page(fs->tx_phys[i]);   /* one kept by a failed commit */
    if (fs->jpage) pmm_free_page(fs->jpage);
    kfree(fs->tx_free);
    kfree(fs);
}

int efs3_mount(struct block_device *dev, struct vnode **root) {
    u8 *b = block_read(dev, 0);
    if (!b) return -EIO;
    struct efs3 *fs = kcalloc(1, sizeof *fs);
    if (!fs) return -ENOMEM;
    memcpy(&fs->sb, b, sizeof fs->sb);
    if (!super_ok(&fs->sb, dev)) {
        efs3_free(fs);
        return -EINVAL;
    }
    fs->dev = dev;
    if (fs->sb.version == 2) {
        if (!(fs->jpage = pmm_alloc_page())) {
            efs3_free(fs);
            return -ENOMEM;
        }
        fs->jstart = fs->sb.journal_start;
        fs->jblocks = fs->sb.journal_blocks;
        u64 replayed;
        int r = journal_replay(dev, &fs->sb, &fs->jseq, &replayed);
        if (replayed) {
            kprintf("EFS3: journal replayed (transaction %lu): the file system was not unmounted cleanly\n", replayed);
            b = block_read(dev, 0);   /* the superblock may have changed, but not where the journal is */
            if (b) memcpy(&fs->sb, b, sizeof fs->sb);
            if (!super_ok(&fs->sb, dev) || fs->sb.version != 2 || fs->sb.journal_start != fs->jstart ||
                fs->sb.journal_blocks != fs->jblocks)
                r = -EINVAL;
        }
        if (r < 0) {
            efs3_free(fs);
            return r;
        }
    } else {
        kprintf("EFS3: version 1 file system: no journal\n");
    }
    fs->sb_done = fs->sb;
    fs->block_hint = fs->sb.first_data;
    fs->inode_hint = 1;
    fs_lock(fs, false);
    /* inodes deleted while open when the power went off: free them now */
    u32 orphans = 0;
    for (u32 ino = 1; ino < fs->sb.inode_count; ino++) {
        u8 *bm = bread(fs, fs->sb.inode_bitmap + ino / (BLOCK_SIZE * 8));
        if (!bm || !(bm[(ino % (BLOCK_SIZE * 8)) / 8] & (1 << (ino % 8)))) continue;
        struct efs3_inode in;
        if (ino != fs->sb.root_inode && inode_get(fs, ino, &in) && in.links == 0 && destroy_committed(fs, ino) == 0)
            orphans++;
    }
    if (orphans) kprintf("EFS3: %u orphaned inode(s) freed\n", orphans);
    *root = get_vnode(fs, fs->sb.root_inode);
    mutex_unlock(&fs->lock);
    if (!*root) {
        efs3_free(fs);
        return -EIO;
    }
    return 0;
}

void efs3_unmount(struct vnode *root) {
    struct efs3 *fs = root->fs;
    vnode_put(root);
    efs3_free(fs);
}

void efs3_info(struct vnode *root, u64 *total, u64 *free_blocks, char *label, u32 label_size) {
    struct efs3 *fs = root->fs;
    *total = fs->sb.block_count;
    *free_blocks = fs->sb.free_blocks;
    u32 n = 0;
    while (n < 32 && n + 1 < label_size && fs->sb.label[n]) {
        label[n] = fs->sb.label[n];
        n++;
    }
    label[n] = 0;
}
