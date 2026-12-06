/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 The OpalineOS authors */
/*
 * I/O APIC: each one has a window of two registers, IOREGSEL (which register) and IOWIN (its
 * value), and one 64-bit redirection entry per input. An input is a global system interrupt
 * (GSI): the I/O APIC's GSI base plus the input number. ISA IRQ n is GSI n unless the MADT has
 * an interrupt source override for it (IRQ 0, the PIT, is GSI 2 on most machines).
 */
#include <opaline/acpi.h>
#include <opaline/arch/apic.h>
#include <opaline/arch/ioapic.h>
#include <opaline/console.h>
#include <opaline/mm.h>
#include <opaline/serial.h>
#include <opaline/spinlock.h>

#define IOREGSEL          0x00
#define IOWIN             0x10
#define IOAPIC_VERSION    0x01    /* bits 16-23: the number of inputs minus one */
#define IOAPIC_REDTBL(n)  (0x10 + 2 * (n))   /* low dword; the high dword follows */

/* redirection entry, low dword (fixed delivery and physical destination mode are 0) */
#define RTE_ACTIVE_LOW    (1u << 13)
#define RTE_LEVEL         (1u << 15)
#define RTE_MASKED        (1u << 16)

struct ioapic {
    volatile u32 *regs;
    u32 gsi_base;
    u32 inputs;
    spinlock_t lock;      /* IOREGSEL and IOWIN are used as a pair */
};

static struct ioapic ioapics[MADT_MAX_IOAPICS];
static u32 ioapic_count;
static u32 boot_cpu;      /* the destination of every interrupt: the boot CPU's LAPIC id */

/* The caller holds a->lock. */
static u32 ioapic_read(struct ioapic *a, u32 reg) {
    a->regs[IOREGSEL / 4] = reg;
    return a->regs[IOWIN / 4];
}

static void ioapic_write(struct ioapic *a, u32 reg, u32 value) {
    a->regs[IOREGSEL / 4] = reg;
    a->regs[IOWIN / 4] = value;
}

/* One serial line for an MADT I/O APIC that cannot be one. */
static void skip_ioapic(u32 id, u32 address, const char *why) {
    char line[120];
    int n = ksnprintf(line, sizeof line, "I/O APIC: id %u at %#x skipped (%s)\n", id, address, why);
    serial_write(line, (size_t)MIN(n, (int)sizeof line - 1));
}

bool ioapic_init(bool on_screen) {
    const struct madt_info *m = acpi_madt();
    boot_cpu = lapic_id();
    char line[160];
    int n = ksnprintf(line, sizeof line, "I/O APIC: none (no MADT entry); no device interrupts\n");
    for (u32 i = 0; m && i < m->ioapic_count; i++) {
        struct ioapic *a = &ioapics[ioapic_count];
        if (!m->ioapics[i].address) {
            skip_ioapic(m->ioapics[i].id, 0, "address 0");
            continue;
        }
        a->regs = vmm_map_mmio(m->ioapics[i].address, 0x20);
        a->gsi_base = m->ioapics[i].gsi_base;
        u64 f = spin_lock(&a->lock);
        u32 version = ioapic_read(a, IOAPIC_VERSION);
        if (version == 0xFFFFFFFF) {   /* nothing answers at that address */
            spin_unlock(&a->lock, f);
            skip_ioapic(m->ioapics[i].id, m->ioapics[i].address, "version register reads 0xFFFFFFFF");
            continue;
        }
        a->inputs = ((version >> 16) & 0xFF) + 1;
        for (u32 in = 0; in < a->inputs; in++) {
            ioapic_write(a, IOAPIC_REDTBL(in) + 1, 0);
            ioapic_write(a, IOAPIC_REDTBL(in), RTE_MASKED);
        }
        spin_unlock(&a->lock, f);
        if (ioapic_count == 0)
            n = ksnprintf(line, sizeof line, "I/O APIC: id %u at %#x, GSI %u-%u, all masked; %u in the MADT, "
                          "%u interrupt source overrides\n", m->ioapics[i].id, m->ioapics[i].address,
                          a->gsi_base, a->gsi_base + a->inputs - 1, m->ioapic_count, m->override_count);
        ioapic_count++;
    }
    if (on_screen)
        kprintf("%s", line);
    else
        serial_write(line, (size_t)MIN(n, (int)sizeof line - 1));
    return ioapic_count > 0;
}

/* The I/O APIC with input `gsi` (and the input in *input), or NULL. */
static struct ioapic *find_gsi(u32 gsi, u32 *input) {
    for (u32 i = 0; i < ioapic_count; i++) {
        struct ioapic *a = &ioapics[i];
        if (gsi >= a->gsi_base && gsi - a->gsi_base < a->inputs) {
            *input = gsi - a->gsi_base;
            return a;
        }
    }
    return NULL;
}

/* The GSI of ISA IRQ `irq` and the redirection entry bits for its polarity and trigger. */
static u32 isa_gsi(u8 irq, u32 *mode) {
    *mode = 0;   /* ISA: edge triggered, active high */
    const struct madt_info *m = acpi_madt();
    for (u32 i = 0; m && i < m->override_count; i++) {
        const struct madt_override *o = &m->overrides[i];
        if (o->bus != 0 || o->source != irq) continue;
        if ((o->flags & MADT_POLARITY_MASK) == MADT_POLARITY_LOW) *mode |= RTE_ACTIVE_LOW;
        if ((o->flags & MADT_TRIGGER_MASK) == MADT_TRIGGER_LEVEL) *mode |= RTE_LEVEL;
        return o->gsi;
    }
    return irq;
}

bool ioapic_route_isa(u8 isa_irq, u8 vector) {
    if (isa_irq >= 16) return false;
    u32 mode, input;
    struct ioapic *a = find_gsi(isa_gsi(isa_irq, &mode), &input);
    if (!a) return false;
    u64 f = spin_lock(&a->lock);
    /* the destination first: the entry is unmasked by the write of the low dword */
    ioapic_write(a, IOAPIC_REDTBL(input) + 1, boot_cpu << 24);
    ioapic_write(a, IOAPIC_REDTBL(input), mode | vector);
    spin_unlock(&a->lock, f);
    return true;
}

void ioapic_mask_isa(u8 isa_irq) {
    if (isa_irq >= 16) return;
    u32 mode, input;
    struct ioapic *a = find_gsi(isa_gsi(isa_irq, &mode), &input);
    if (!a) return;
    u64 f = spin_lock(&a->lock);
    ioapic_write(a, IOAPIC_REDTBL(input), ioapic_read(a, IOAPIC_REDTBL(input)) | RTE_MASKED);
    spin_unlock(&a->lock, f);
}
