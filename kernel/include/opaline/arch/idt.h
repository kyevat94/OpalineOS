/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 The OpalineOS authors */
/* Interrupt descriptor table and the register frame saved on every interrupt. */
#ifndef OPALINE_ARCH_IDT_H
#define OPALINE_ARCH_IDT_H

#include <opaline/types.h>

/* Layout pushed by kernel/arch/x86_64/isr.asm (lowest address first). */
struct interrupt_frame {
    u64 r15, r14, r13, r12, r11, r10, r9, r8;
    u64 rbp, rdi, rsi, rdx, rcx, rbx, rax;
    u64 vector, error;
    u64 rip, cs, rflags, rsp, ss;    /* pushed by the CPU */
};

/* Interrupt vectors used by the kernel. */
#define VECTOR_TIMER        0x20     /* LAPIC timer */
#define VECTOR_KEYBOARD     0x21     /* ISA IRQ 1, through the I/O APIC (opaline/arch/ioapic.h) */
#define VECTOR_MOUSE        0x2C     /* ISA IRQ 12, through the I/O APIC */
#define VECTOR_PIC_BASE     0x30     /* legacy PIC, remapped here and fully masked */
#define VECTOR_IRQ_TEST     0x50     /* the interrupt self-test (kernel/arch/x86_64/irq_selftest.c) */
#define VECTOR_SPURIOUS     0xFF     /* LAPIC spurious interrupt */

typedef void (*irq_handler)(struct interrupt_frame *f);

void idt_init(void);
/* The handler of a device interrupt sends the EOI itself (lapic_eoi()): interrupt_dispatch
   does not. */
void irq_set_handler(u8 vector, irq_handler handler);
void interrupt_dispatch(struct interrupt_frame *f);

#endif
