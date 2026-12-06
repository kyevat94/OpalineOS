/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 The OpalineOS authors */
/*
 * ACPI tables (kernel/dev/acpi.c): what the rest of the kernel reads from them besides power
 * off, and the checks every table passes before it is used.
 *
 * The checks are pure functions over a byte buffer and its length, so the self-test
 * (kernel/arch/x86_64/irq_selftest.c) can feed them broken tables. A table that fails one is
 * ignored with a line in the serial log; it never stops the boot.
 */
#ifndef OPALINE_ACPI_H
#define OPALINE_ACPI_H

#include <opaline/types.h>

#define ACPI_HEADER_SIZE 36   /* the common header of every table but the RSDP */

/* ---- MADT ("APIC"): the interrupt controllers -------------------------- */

#define MADT_MAX_CPUS      64
#define MADT_MAX_IOAPICS   8
#define MADT_MAX_OVERRIDES 16

/* Interrupt source override flags (MPS INTI flags) */
#define MADT_POLARITY_MASK    0x3    /* 0 = as the bus says, 1 = active high, 3 = active low */
#define MADT_POLARITY_HIGH    0x1
#define MADT_POLARITY_LOW     0x3
#define MADT_TRIGGER_MASK     0xC    /* 0 = as the bus says, 1 << 2 = edge, 3 << 2 = level */
#define MADT_TRIGGER_EDGE     0x4
#define MADT_TRIGGER_LEVEL    0xC

struct madt_ioapic {
    u8 id;
    u32 address;    /* physical address of its registers */
    u32 gsi_base;   /* the global system interrupt of its first input */
};

/* "ISA IRQ `source` arrives on GSI `gsi`" (bus 0 = ISA) */
struct madt_override {
    u8 bus, source;
    u32 gsi;
    u16 flags;      /* MADT_POLARITY_* | MADT_TRIGGER_* */
};

struct madt_info {
    u32 lapic_address;                 /* physical, from the table header */
    u32 cpu_count;                     /* enabled (or online capable) local APICs */
    u8 cpu_apic_ids[MADT_MAX_CPUS];
    u32 ioapic_count;
    struct madt_ioapic ioapics[MADT_MAX_IOAPICS];
    u32 override_count;
    struct madt_override overrides[MADT_MAX_OVERRIDES];
};

/* The MADT read by acpi_init(), or NULL when there was none (or it failed its checks). */
const struct madt_info *acpi_madt(void);

/* ---- checks (pure: a buffer and the number of bytes it holds) ---------- */

/* RSDP: signature, checksum of the first 20 bytes and, from revision 2, the extended length
   (at least 36, at most `avail`) and checksum. */
bool acpi_rsdp_valid(const u8 *rsdp, u32 avail);

/* Maps and checks the table at `phys` with signature `sig`; NULL when it fails. */
typedef const u8 *(*acpi_table_lookup)(u64 phys, const char *sig);

/* Picks the root table of a valid RSDP: the XSDT (revision >= 2, non-zero address) if `lookup`
   accepts it, otherwise the RSDT. *entry_size is 8 for the XSDT, 4 for the RSDT. */
const u8 *acpi_pick_root(const u8 *rsdp, acpi_table_lookup lookup, u32 *entry_size);

/* A table with the common header: at least 36 bytes, its length within `avail`, a zero byte
   sum over that length, and signature `sig` (4 characters; NULL accepts any). */
bool acpi_table_valid(const u8 *table, u32 avail, const char *sig);

/* Parses a valid MADT (acpi_table_valid first): false when the table is too short for its
   fixed fields or an entry is shorter than 2 bytes, shorter than its type needs, or runs
   past the end of the table. */
bool acpi_parse_madt(const u8 *table, u32 len, struct madt_info *out);

/* What power off and restart need from the FADT. */
struct fadt_info {
    u16 pm1a_cnt, pm1b_cnt;
    u64 dsdt;                /* physical address of the DSDT (X_DSDT when present) */
    bool reset_supported;
    u8 reset_space;          /* 1 = I/O port */
    u64 reset_address;
    u8 reset_value;
};

/* Reads the FADT fields, each only when `len` covers it: false when the table is too short
   for the PM1 control blocks and the DSDT address (the first 72 bytes). */
bool acpi_parse_fadt(const u8 *fadt, u32 len, struct fadt_info *out);

/* Finds the \_S5 package in the AML of a DSDT (`len` bytes, after the header) and reads the
   two sleep type values; never reads past `len`. */
bool acpi_find_s5(const u8 *aml, u32 len, u16 *slp_typa, u16 *slp_typb);

#endif
