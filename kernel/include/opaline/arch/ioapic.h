/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 The OpalineOS authors */
/*
 * I/O APIC (kernel/arch/x86_64/ioapic.c): routes device interrupts (the ISA IRQs of the
 * keyboard, the mouse, the PIT) to a vector on the boot CPU. The I/O APICs and the interrupt
 * source overrides come from the ACPI MADT (opaline/acpi.h).
 *
 * Using a device interrupt:
 *   irq_set_handler(VECTOR_KEYBOARD, handler);   (opaline/arch/idt.h)
 *   ioapic_route_isa(1, VECTOR_KEYBOARD);
 * interrupt_dispatch calls the handler and sends no EOI: the handler acknowledges the
 * interrupt itself by calling lapic_eoi() (opaline/arch/apic.h) once it has read the device.
 */
#ifndef OPALINE_ARCH_IOAPIC_H
#define OPALINE_ARCH_IOAPIC_H

#include <opaline/types.h>

/* Maps every I/O APIC of the MADT and masks all their inputs (interrupts off). Writes one
   line describing them: on the screen too when `on_screen` (the self-test boot), otherwise
   to the serial log only. False when there is no I/O APIC (no MADT, or none in it). */
bool ioapic_init(bool on_screen);

/* Sends ISA IRQ `isa_irq` (0-15) to `vector` on the boot CPU and unmasks it. The MADT's
   interrupt source override for that IRQ gives its GSI, polarity and trigger mode; without
   one it is GSI `isa_irq`, edge triggered, active high. False when no I/O APIC has that GSI. */
bool ioapic_route_isa(u8 isa_irq, u8 vector);

/* Masks ISA IRQ `isa_irq` again (its GSI found as in ioapic_route_isa). */
void ioapic_mask_isa(u8 isa_irq);

/* Interrupt self-test (kernel/arch/x86_64/irq_selftest.c): the ACPI checks on broken tables,
   a PIT interrupt through the I/O APIC, and cpu_enable_sse(). */
bool irq_selftest(void);

#endif
