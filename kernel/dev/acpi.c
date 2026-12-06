/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 The OpalineOS authors */
/*
 * ACPI, only what is needed to power off and restart, and to find the interrupt controllers:
 *   RSDP -> XSDT (or RSDT) -> FADT ("FACP") -> PM1a/PM1b control ports, reset register, DSDT;
 *   the \_S5 package in the DSDT gives the "soft off" sleep type values;
 *   XSDT (or RSDT) -> MADT ("APIC") -> local APICs, I/O APICs and interrupt source overrides
 *   (used by kernel/arch/x86_64/ioapic.c).
 * Powering off = writing SLP_TYP | SLP_EN to the PM1 control port(s).
 *
 * The DSDT is AML bytecode; instead of a full interpreter this finds the
 * "_S5_" name and reads the package that follows, which is how every
 * small operating system does it. Machines that need the full interpreter
 * fall back to the emulator-specific ports, then to halting with a message.
 *
 * The tables come from the firmware and are not trusted: every one is checked before use
 * (its length, its checksum, every field read inside its length). One that fails is ignored
 * with a line in the serial log, and the kernel goes on without it; it never panics.
 * The checks are the pure functions of opaline/acpi.h, which the self-test feeds broken tables.
 */
#include <opaline/acpi.h>
#include <opaline/arch/cpu.h>
#include <opaline/block.h>
#include <opaline/console.h>
#include <opaline/mm.h>
#include <opaline/power.h>
#include <opaline/sched.h>
#include <opaline/serial.h>
#include <opaline/string.h>

/* The largest table mapped: far above any real DSDT, it only stops a garbage length from
   mapping gigabytes. */
#define ACPI_TABLE_MAX (4 * MiB)
#define PHYS_LIMIT     (1ULL << 52)   /* the architectural limit of physical addresses */

static struct {
    bool ready;            /* \_S5 found */
    u16 pm1a_cnt, pm1b_cnt;
    u16 slp_typa, slp_typb;
    bool reset_supported;
    u8 reset_space;        /* 1 = I/O port */
    u64 reset_address;
    u8 reset_value;
} acpi;

static struct madt_info madt;
static bool madt_found;

const struct madt_info *acpi_madt(void) { return madt_found ? &madt : NULL; }

/* ACPI tables are packed: read fields without assuming alignment */
static u16 rd16(const u8 *p) {
    u16 v;
    memcpy(&v, p, 2);
    return v;
}

static u32 rd32(const u8 *p) {
    u32 v;
    memcpy(&v, p, 4);
    return v;
}

static u64 rd64(const u8 *p) {
    u64 v;
    memcpy(&v, p, 8);
    return v;
}

/* ---- checks (pure) ------------------------------------------------------ */

static bool checksum_ok(const u8 *p, u32 len) {
    u8 sum = 0;
    for (u32 i = 0; i < len; i++) sum = (u8)(sum + p[i]);
    return sum == 0;
}

bool acpi_rsdp_valid(const u8 *rsdp, u32 avail) {
    if (!rsdp || avail < 20 || memcmp(rsdp, "RSD PTR ", 8) || !checksum_ok(rsdp, 20)) return false;
    if (rsdp[15] < 2) return true;                 /* ACPI 1.0: 20 bytes, RSDT only */
    if (avail < 36) return false;
    u32 len = rd32(rsdp + 20);                     /* ACPI 2.0+: the extended structure */
    return len >= 36 && len <= avail && checksum_ok(rsdp, len);
}

bool acpi_table_valid(const u8 *table, u32 avail, const char *sig) {
    if (!table || avail < ACPI_HEADER_SIZE) return false;
    u32 len = rd32(table + 4);
    if (len < ACPI_HEADER_SIZE || len > avail) return false;
    if (sig && memcmp(table, sig, 4)) return false;
    return checksum_ok(table, len);
}

bool acpi_parse_madt(const u8 *table, u32 len, struct madt_info *out) {
    memset(out, 0, sizeof *out);
    if (len < ACPI_HEADER_SIZE + 8) return false;   /* local APIC address, flags */
    out->lapic_address = rd32(table + 36);
    for (u32 off = ACPI_HEADER_SIZE + 8; off < len;) {
        if (len - off < 2) return false;            /* a lone byte at the end */
        const u8 *e = table + off;
        u8 elen = e[1];
        /* a zero length would loop forever; a long one would read past the table */
        if (elen < 2 || elen > len - off) return false;
        switch (e[0]) {
        case 0:   /* processor local APIC: ACPI processor id, APIC id, flags */
            if (elen < 8) return false;
            if ((rd32(e + 4) & 3) && out->cpu_count < MADT_MAX_CPUS)   /* enabled or online capable */
                out->cpu_apic_ids[out->cpu_count++] = e[3];
            break;
        case 1:   /* I/O APIC: id, reserved, address, GSI base */
            if (elen < 12) return false;
            if (out->ioapic_count < MADT_MAX_IOAPICS)
                out->ioapics[out->ioapic_count++] = (struct madt_ioapic){e[2], rd32(e + 4), rd32(e + 8)};
            break;
        case 2:   /* interrupt source override: bus, source, GSI, flags */
            if (elen < 10) return false;
            if (out->override_count < MADT_MAX_OVERRIDES)
                out->overrides[out->override_count++] =
                    (struct madt_override){e[2], e[3], rd32(e + 4), rd16(e + 8)};
            break;
        default:  /* NMI sources, x2APIC entries, ...: not used */
            break;
        }
        off += elen;
    }
    return true;
}

bool acpi_parse_fadt(const u8 *fadt, u32 len, struct fadt_info *out) {
    memset(out, 0, sizeof *out);
    if (len < 72) return false;                     /* DSDT (40), PM1a (64) and PM1b (68) control blocks */
    out->dsdt = rd32(fadt + 40);
    out->pm1a_cnt = (u16)rd32(fadt + 64);
    out->pm1b_cnt = (u16)rd32(fadt + 68);
    if (len >= 129) {                               /* flags (112), RESET_REG (116), RESET_VALUE (128) */
        out->reset_supported = (rd32(fadt + 112) >> 10) & 1;   /* RESET_REG_SUP */
        out->reset_space = fadt[116];
        out->reset_address = rd64(fadt + 120);
        out->reset_value = fadt[128];
    }
    if (len >= 148 && rd64(fadt + 140)) out->dsdt = rd64(fadt + 140);   /* X_DSDT */
    return true;
}

/* Reads one AML integer at aml[*i]: ZeroOp, OneOp, BytePrefix n, WordPrefix n, or a plain byte.
   Advances *i; false when the integer does not fit in the `len` bytes. */
static bool aml_small_int(const u8 *aml, u32 len, u32 *i, u16 *out) {
    if (*i >= len) return false;
    u8 op = aml[(*i)++];
    if (op == 0x0A) {                         /* BytePrefix */
        if (*i >= len) return false;
        *out = aml[(*i)++];
    } else if (op == 0x0B) {                  /* WordPrefix */
        if (len - *i < 2) return false;
        *out = (u16)(aml[*i] | aml[*i + 1] << 8);
        *i += 2;
    } else {
        *out = op == 0x01 ? 1 : op;           /* OneOp / ZeroOp (0x00) / raw */
    }
    return true;
}

bool acpi_find_s5(const u8 *aml, u32 len, u16 *slp_typa, u16 *slp_typb) {
    for (u32 i = 0; i + 4 <= len; i++) {
        if (memcmp(aml + i, "_S5_", 4)) continue;
        /* NameOp (0x08), optionally followed by the root prefix '\', then "_S5_" */
        if (!(i >= 1 && aml[i - 1] == 0x08) && !(i >= 2 && aml[i - 2] == 0x08 && aml[i - 1] == '\\')) continue;
        u32 p = i + 4;
        if (p >= len || aml[p++] != 0x12) continue;      /* PackageOp */
        if (p >= len) continue;
        p += ((aml[p] >> 6) & 3) + 1;                     /* PkgLength: 1 to 4 bytes */
        p++;                                              /* NumElements */
        u16 a, b;
        if (!aml_small_int(aml, len, &p, &a) || !aml_small_int(aml, len, &p, &b)) continue;
        *slp_typa = a;
        *slp_typb = b;
        return true;
    }
    return false;
}

/* ---- reading the tables ------------------------------------------------- */

/* One line in the serial log (the screen stays as quiet as before). */
static void log_ignored(const char *what, const char *sig, u64 phys) {
    char name[5] = "????";
    for (int i = 0; sig && i < 4; i++) name[i] = sig[i] >= ' ' && sig[i] < 0x7F ? sig[i] : '?';
    char line[112];
    int n = ksnprintf(line, sizeof line, "ACPI: %s %s at %#lx failed its checks; ignored\n", what, name, phys);
    serial_write(line, (size_t)MIN(n, (int)sizeof line - 1));
}

/* Maps `len` bytes of firmware memory; NULL for an address or a length no table can have. */
static const u8 *map(u64 phys, u64 len) {
    if (!phys || !len || len > ACPI_TABLE_MAX || phys >= PHYS_LIMIT || len > PHYS_LIMIT - phys) return NULL;
    return vmm_map_mmio(phys, len);
}

/* Maps the whole table at `phys` and checks it; NULL (with a log line) when it fails. */
static const u8 *load_table(u64 phys, const char *sig) {
    const u8 *h = map(phys, ACPI_HEADER_SIZE);
    u32 len = h ? rd32(h + 4) : 0;
    const u8 *t = len >= ACPI_HEADER_SIZE ? map(phys, len) : NULL;
    if (!t || !acpi_table_valid(t, len, sig)) {
        log_ignored("table", sig, phys);
        return NULL;
    }
    return t;
}

/* The XSDT when the RSDP (valid) has one and it passes `lookup`, else the RSDT at rsdp+16; NULL when
   neither does. *entry_size is 8 (XSDT) or 4 (RSDT). */
const u8 *acpi_pick_root(const u8 *rsdp, acpi_table_lookup lookup, u32 *entry_size) {
    u64 xsdt_phys = rsdp[15] >= 2 ? rd64(rsdp + 24) : 0;
    if (xsdt_phys) {
        const u8 *t = lookup(xsdt_phys, "XSDT");
        if (t) {
            *entry_size = 8;
            return t;
        }
    }
    *entry_size = 4;
    return lookup(rd32(rsdp + 16), "RSDT");
}

static const u8 *root;       /* the XSDT (or RSDT), checked */
static u32 root_entry_size;  /* 8 (XSDT) or 4 (RSDT) */

static bool load_root(u64 rsdp_phys) {
    /* 36 bytes: the ACPI 2.0 structure (an ACPI 1.0 RSDP has 20, and firmware memory follows) */
    const u8 *rsdp = map(rsdp_phys, 36);
    u32 avail = 36;
    if (rsdp && rsdp[15] >= 2 && rd32(rsdp + 20) > avail) {
        avail = rd32(rsdp + 20);
        rsdp = map(rsdp_phys, avail);
    }
    if (!acpi_rsdp_valid(rsdp, avail)) {
        log_ignored("structure", "RSDP", rsdp_phys);
        return false;
    }
    root = acpi_pick_root(rsdp, load_table, &root_entry_size);
    return root != NULL;
}

/* The first table with signature `sig` that passes the checks (its address in *phys). */
static const u8 *find_table(const char *sig, u64 *phys) {
    u32 count = (rd32(root + 4) - ACPI_HEADER_SIZE) / root_entry_size;   /* length >= 36: checked */
    const u8 *entries = root + ACPI_HEADER_SIZE;
    for (u32 i = 0; i < count; i++) {
        *phys = root_entry_size == 8 ? rd64(entries + i * 8) : rd32(entries + i * 4);
        const u8 *h = map(*phys, ACPI_HEADER_SIZE);
        if (!h || memcmp(h, sig, 4)) continue;
        const u8 *t = load_table(*phys, sig);
        if (t) return t;
    }
    return NULL;
}

void acpi_init(u64 rsdp_phys) {
    if (!rsdp_phys) {
        kprintf("ACPI: no RSDP from the firmware; power off will use fallbacks\n");
        return;
    }
    if (!load_root(rsdp_phys)) {
        kprintf("ACPI: no valid root table; power off will use fallbacks\n");
        return;
    }

    u64 phys;
    const u8 *m = find_table("APIC", &phys);
    if (m) {
        madt_found = acpi_parse_madt(m, rd32(m + 4), &madt);
        if (!madt_found) log_ignored("table", "APIC", phys);
    }

    struct fadt_info f;
    const u8 *fadt = find_table("FACP", &phys);
    if (fadt && !acpi_parse_fadt(fadt, rd32(fadt + 4), &f)) {
        log_ignored("table", "FACP", phys);
        fadt = NULL;
    }
    if (!fadt) {
        kprintf("ACPI: no FADT; power off will use fallbacks\n");
        return;
    }
    acpi.pm1a_cnt = f.pm1a_cnt;
    acpi.pm1b_cnt = f.pm1b_cnt;
    acpi.reset_supported = f.reset_supported;
    acpi.reset_space = f.reset_space;
    acpi.reset_address = f.reset_address;
    acpi.reset_value = f.reset_value;
    const u8 *dsdt = f.dsdt ? load_table(f.dsdt, "DSDT") : NULL;
    if (dsdt)   /* the AML follows the header, inside the checked length */
        acpi.ready = acpi_find_s5(dsdt + ACPI_HEADER_SIZE, rd32(dsdt + 4) - ACPI_HEADER_SIZE,
                                  &acpi.slp_typa, &acpi.slp_typb);
    if (acpi.ready)
        kprintf("ACPI: power off via PM1a control port %#x (S5 sleep type %u)\n", acpi.pm1a_cnt, acpi.slp_typa);
    else
        kprintf("ACPI: \\_S5 not found; power off will use fallbacks\n");
}

static void flush_disks(void) {
    struct block_device *disk = block_first_disk();
    if (disk) block_flush(disk);
}

void system_poweroff(void) {
    console_set_color(COLOR_SECONDARY);
    kprintf("\nShutting down...\n");
    flush_disks();
    cpu_cli();
    if (acpi.ready && acpi.pm1a_cnt) {
        outw(acpi.pm1a_cnt, (u16)(acpi.slp_typa << 10 | 1 << 13));
        if (acpi.pm1b_cnt) outw(acpi.pm1b_cnt, (u16)(acpi.slp_typb << 10 | 1 << 13));
    }
    /* fallbacks: QEMU (q35 and i440fx), Bochs, VirtualBox */
    outw(0x604, 0x2000);
    outw(0xB004, 0x2000);
    outw(0x4004, 0x3400);
    kprintf("It is now safe to turn off the computer.\n");
    cpu_halt_forever();
}

void system_reboot(void) {
    console_set_color(COLOR_SECONDARY);
    kprintf("\nRestarting...\n");
    flush_disks();
    cpu_cli();
    if (acpi.reset_supported && acpi.reset_space == 1) outb((u16)acpi.reset_address, acpi.reset_value);
    for (int i = 0; i < 100000 && (inb(0x64) & 0x02); i++) {}
    outb(0x64, 0xFE);   /* keyboard controller: pulse the reset line */
    /* last resort: a triple fault (no valid IDT, then an exception) */
    struct {
        u16 limit;
        u64 base;
    } PACKED empty = {0, 0};
    __asm__ volatile("lidt %0\n\tint3" : : "m"(empty));
    cpu_halt_forever();
}
