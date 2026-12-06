/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 The OpalineOS authors */
/*
 * Interrupt self-test (stage E8.1), run with "selftest" after the scheduler self-test:
 *   1. the ACPI checks (opaline/acpi.h) on synthetic tables, broken and whole;
 *   2. a real interrupt through the I/O APIC: PIT channel 0 in one-shot mode on ISA IRQ 0,
 *      which QEMU and VirtualBox override to GSI 2, so the override is applied or nothing comes;
 *   3. the CR0/CR4 bits cpu_enable_sse() set in kmain (checked without calling it).
 */
#include <opaline/acpi.h>
#include <opaline/arch/apic.h>
#include <opaline/arch/cpu.h>
#include <opaline/arch/idt.h>
#include <opaline/arch/ioapic.h>
#include <opaline/console.h>
#include <opaline/sched.h>
#include <opaline/spinlock.h>
#include <opaline/string.h>

#define FAIL(...)                          \
    do {                                   \
        console_set_color(COLOR_ERROR);    \
        kprintf("  FAILED: " __VA_ARGS__); \
        kprintf("\n");                     \
        return false;                      \
    } while (0)

/* ---- 1. ACPI checks ----------------------------------------------------- */

static void put16(u8 *p, u16 v) { memcpy(p, &v, 2); }
static void put32(u8 *p, u32 v) { memcpy(p, &v, 4); }

/* A table header with signature `sig` and length `len`, and the checksum over `len` bytes. */
static void seal(u8 *t, const char *sig, u32 len) {
    memcpy(t, sig, 4);
    put32(t + 4, len);
    t[8] = 1;   /* revision */
    t[9] = 0;
    u8 sum = 0;
    for (u32 i = 0; i < len; i++) sum = (u8)(sum + t[i]);
    t[9] = (u8)-sum;
}

#define MADT_LEN 74   /* header, LAPIC address and flags, a CPU, an I/O APIC, an override */
#define BUF_SIZE 160  /* room past every length tested, so a check that is missing reads real bytes */

/* A whole MADT in t[0..MADT_LEN) (t holds BUF_SIZE bytes): CPU APIC id 0, I/O APIC id 2 at 0xFEC00000 (GSI base 0),
   ISA IRQ 0 -> GSI 2, active high, edge triggered. */
static void build_madt(u8 *t) {
    memset(t, 0, BUF_SIZE);
    put32(t + 36, 0xFEE00000);
    put32(t + 40, 1);                                      /* PCAT_COMPAT */
    u8 *e = t + 44;
    e[0] = 0, e[1] = 8, e[2] = 0, e[3] = 0, put32(e + 4, 1);   /* processor local APIC, enabled */
    e += 8;
    e[0] = 1, e[1] = 12, e[2] = 2, put32(e + 4, 0xFEC00000), put32(e + 8, 0);
    e += 12;
    e[0] = 2, e[1] = 10, e[2] = 0, e[3] = 0, put32(e + 4, 2);
    put16(e + 8, MADT_POLARITY_HIGH | MADT_TRIGGER_EDGE);
    seal(t, "APIC", MADT_LEN);
}

/* An RSDP of `rev` in t (BUF_SIZE bytes): both checksums valid, extended length 36, the RSDT at `rsdt`
   and the XSDT at `xsdt`. */
static void build_rsdp(u8 *t, u8 rev, u32 rsdt, u64 xsdt) {
    memset(t, 0, BUF_SIZE);
    memcpy(t, "RSD PTR ", 8);
    t[15] = rev;
    put32(t + 16, rsdt);
    put32(t + 20, 36);
    memcpy(t + 24, &xsdt, 8);
    u8 sum = 0;
    for (u32 i = 0; i < 20; i++) sum = (u8)(sum + t[i]);
    t[8] = (u8)-sum;
    sum = 0;
    for (u32 i = 0; i < 36; i++) sum = (u8)(sum + t[i]);
    t[32] = (u8)-sum;
}

/* a lookup for acpi_pick_root: only the table at 0x2000 (the "RSDT") passes its checks */
static const u8 *fake_table;
static const u8 *fake_lookup(u64 phys, const char *sig) {
    (void)sig;
    return phys == 0x2000 ? fake_table : NULL;
}

static bool acpi_checks(void) {
    static u8 t[BUF_SIZE];
    u32 es;

    /* RSDP: signature, both checksums, the extended length */
    build_rsdp(t, 2, 0x2000, 0x1000);
    if (!acpi_rsdp_valid(t, 36)) FAIL("ACPI: the synthetic RSDP was rejected");
    t[0] = 'X';
    if (acpi_rsdp_valid(t, 36)) FAIL("ACPI: an RSDP with a bad signature was accepted");
    build_rsdp(t, 2, 0x2000, 0x1000);
    t[10] ^= 0x5A;   /* the OEM id: inside the first 20 bytes */
    if (acpi_rsdp_valid(t, 36)) FAIL("ACPI: an RSDP with a bad 20-byte checksum was accepted");
    build_rsdp(t, 1, 0x2000, 0);
    t[10] ^= 0x5A;   /* revision 1: only the 20-byte checksum (the extended one is not looked at) */
    if (acpi_rsdp_valid(t, 36)) FAIL("ACPI: a revision 1 RSDP with a bad 20-byte checksum was accepted");
    build_rsdp(t, 2, 0x2000, 0x1000);
    t[30] ^= 0x5A;   /* the XSDT address: only the extended checksum covers it */
    if (acpi_rsdp_valid(t, 36)) FAIL("ACPI: an RSDP with a bad extended checksum was accepted");
    build_rsdp(t, 1, 0x2000, 0);
    t[30] ^= 0x5A;   /* revision 1 has no extended part */
    if (!acpi_rsdp_valid(t, 36)) FAIL("ACPI: a revision 1 RSDP was judged by its extended checksum");
    build_rsdp(t, 2, 0x2000, 0x1000);
    put32(t + 20, 35);   /* length below 36 (checksum redone) */
    t[32] = 0;
    {
        u8 sum = 0;
        for (u32 i = 0; i < 35; i++) sum = (u8)(sum + t[i]);
        t[32] = (u8)-sum;
    }
    if (acpi_rsdp_valid(t, 36)) FAIL("ACPI: an RSDP with extended length 35 (< 36) was accepted");
    build_rsdp(t, 2, 0x2000, 0x1000);
    put32(t + 20, 40);   /* length above what is available */
    {
        u8 sum = 0;
        t[32] = 0;
        for (u32 i = 0; i < 40; i++) sum = (u8)(sum + t[i]);
        t[32] = (u8)-sum;
    }
    if (acpi_rsdp_valid(t, 36)) FAIL("ACPI: an RSDP with extended length 40 in 36 bytes was accepted");
    if (!acpi_rsdp_valid(t, 40)) FAIL("ACPI: an RSDP with extended length 40 in 40 bytes was rejected");

    /* root choice: a bad XSDT falls back to the RSDT; no usable table gives NULL */
    static u8 rsdt[ACPI_HEADER_SIZE];
    fake_table = rsdt;
    build_rsdp(t, 2, 0x2000, 0x1000);
    if (acpi_pick_root(t, fake_lookup, &es) != rsdt || es != 4) FAIL("ACPI: a bad XSDT did not fall back to the RSDT");
    fake_table = NULL;
    if (acpi_pick_root(t, fake_lookup, &es)) FAIL("ACPI: a root was chosen with neither table usable");
    fake_table = rsdt;
    build_rsdp(t, 2, 0x2000, 0x2000);
    if (acpi_pick_root(t, fake_lookup, &es) != rsdt || es != 8) FAIL("ACPI: a good XSDT was not preferred");
    build_rsdp(t, 1, 0x2000, 0x2000);
    if (acpi_pick_root(t, fake_lookup, &es) != rsdt || es != 4) FAIL("ACPI: an ACPI 1.0 RSDP did not use the RSDT");

    /* the common header: length and checksum */
    memset(t, 0, sizeof t);
    seal(t, "TEST", 20);   /* 20 bytes, summing to zero */
    if (acpi_table_valid(t, sizeof t, "TEST")) FAIL("ACPI: a table of length 20 (< 36) was accepted");
    seal(t, "TEST", 100);
    if (acpi_table_valid(t, 64, "TEST")) FAIL("ACPI: a table of length 100 in 64 bytes was accepted");
    seal(t, "TEST", 48);
    if (!acpi_table_valid(t, sizeof t, "TEST")) FAIL("ACPI: a valid 48-byte table was rejected");
    t[40] ^= 0x5A;
    if (acpi_table_valid(t, sizeof t, "TEST")) FAIL("ACPI: a table with a bad checksum was accepted");

    /* MADT: a whole one, then entries that do not fit */
    struct madt_info m;
    build_madt(t);
    if (!acpi_table_valid(t, sizeof t, "APIC") || !acpi_parse_madt(t, MADT_LEN, &m))
        FAIL("ACPI: the synthetic MADT was rejected");
    if (m.lapic_address != 0xFEE00000 || m.cpu_count != 1 || m.cpu_apic_ids[0] != 0 || m.ioapic_count != 1 ||
        m.ioapics[0].id != 2 || m.ioapics[0].address != 0xFEC00000 || m.ioapics[0].gsi_base != 0 ||
        m.override_count != 1 || m.overrides[0].bus != 0 || m.overrides[0].source != 0 ||
        m.overrides[0].gsi != 2 || m.overrides[0].flags != (MADT_POLARITY_HIGH | MADT_TRIGGER_EDGE))
        FAIL("ACPI: the synthetic MADT was misread (%u CPUs, %u I/O APICs at %#x, %u overrides, IRQ 0 -> GSI %u)",
             m.cpu_count, m.ioapic_count, m.ioapics[0].address, m.override_count, m.overrides[0].gsi);
    /* before the zero length: without the entry length check that one loops forever */
    build_madt(t);
    t[64 + 1] = 12;   /* the override (10 bytes, the last entry) claims 12 */
    if (acpi_parse_madt(t, MADT_LEN, &m)) FAIL("ACPI: a MADT entry running past the table was accepted");
    build_madt(t);
    t[MADT_LEN] = 0x7F, t[MADT_LEN + 1] = 0;   /* an unknown entry of length 0 */
    if (acpi_parse_madt(t, MADT_LEN + 2, &m)) FAIL("ACPI: a MADT entry of length 0 was accepted");

    /* FADT: every field only inside the table */
    struct fadt_info f;
    memset(t, 0, sizeof t);
    put32(t + 64, 0x604);
    put32(t + 112, 1u << 10);   /* RESET_REG_SUP */
    if (acpi_parse_fadt(t, 71, &f)) FAIL("ACPI: a FADT of 71 bytes (< 72) was accepted");
    if (!acpi_parse_fadt(t, 72, &f) || f.pm1a_cnt != 0x604) FAIL("ACPI: a FADT of 72 bytes was misread");
    if (!acpi_parse_fadt(t, 128, &f) || f.reset_supported)
        FAIL("ACPI: the reset register was read from a FADT of 128 bytes (it needs 129)");

    /* \_S5: Name(_S5_, Package(2) {5, 7}); every shorter length must fail without reading the rest */
    static const u8 aml[] = {0x08, '_', 'S', '5', '_', 0x12, 0x06, 0x02, 0x0A, 0x05, 0x0A, 0x07};
    u16 a = 0, b = 0;
    for (u32 len = 0; len < sizeof aml; len++)
        if (acpi_find_s5(aml, len, &a, &b))
            FAIL("ACPI: \\_S5 read from AML cut to %u of %u bytes (values %u, %u)", len, (u32)sizeof aml, a, b);
    if (!acpi_find_s5(aml, sizeof aml, &a, &b) || a != 5 || b != 7) FAIL("ACPI: \\_S5 package misread");
    return true;
}

/* ---- 2. an interrupt through the I/O APIC ------------------------------- */

#define PIT_HZ         1193182
#define PIT_CH0_DATA   0x40
#define PIT_COMMAND    0x43

static volatile u32 pit_interrupts;

static void pit_interrupt(struct interrupt_frame *f) {
    (void)f;
    pit_interrupts++;
    lapic_eoi();
}

/* PIT channel 0 in mode 0 (one-shot) on ISA IRQ 0: one rising edge, ~10 ms after the count is
   written. Channel 2 was only used to calibrate the LAPIC timer, which keeps running. */
static bool pit_through_ioapic(u64 *waited_ms) {
    const u32 count = PIT_HZ / 100;
    pit_interrupts = 0;
    irq_set_handler(VECTOR_IRQ_TEST, pit_interrupt);
    /* the command first: it drives the output low and stops the count the firmware may have
       left running, so the only edge after the unmask is ours */
    outb(PIT_COMMAND, 0x30);   /* channel 0, low then high byte, mode 0, binary */
    if (!ioapic_route_isa(0, VECTOR_IRQ_TEST)) {
        irq_set_handler(VECTOR_IRQ_TEST, NULL);
        FAIL("interrupts: no I/O APIC input for ISA IRQ 0");
    }
    u64 start = time_ms();
    outb(PIT_CH0_DATA, count & 0xFF);
    outb(PIT_CH0_DATA, (u8)(count >> 8));
    while (!pit_interrupts && time_ms() - start < 100) cpu_hlt();   /* the LAPIC timer wakes it too */
    *waited_ms = time_ms() - start;
    ioapic_mask_isa(0);
    irq_set_handler(VECTOR_IRQ_TEST, NULL);
    if (pit_interrupts != 1)
        FAIL("interrupts: %u PIT interrupts through the I/O APIC in %lu ms (expected 1)", pit_interrupts, *waited_ms);
    return true;
}

/* ---- 3. SSE enabled by the kernel --------------------------------------- */

static bool sse_enabled_by_kernel(void) {
    /* the state kmain left: cpu_enable_sse() is not called here, so dropping that call from kmain fails this */
    u64 cr0 = read_cr0(), cr4 = read_cr4();
    if ((cr4 & (CR4_OSFXSR | CR4_OSXMMEXCPT)) != (CR4_OSFXSR | CR4_OSXMMEXCPT) || (cr0 & (CR0_EM | CR0_TS)) ||
        (cr0 & (CR0_MP | CR0_NE)) != (CR0_MP | CR0_NE))
        FAIL("cpu_enable_sse: CR0=%#lx CR4=%#lx", cr0, cr4);
    return true;
}

bool irq_selftest(void) {
    u64 waited;
    if (!acpi_checks() || !pit_through_ioapic(&waited) || !sse_enabled_by_kernel()) return false;
    kprintf("Interrupt self-test passed: ACPI checks, PIT IRQ 0 through the I/O APIC after %lu ms, SSE on\n",
            waited);
    return true;
}
