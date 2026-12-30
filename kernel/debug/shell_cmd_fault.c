#include "shell_internal.h"
#include <kernel/klog.h>
#include <kernel/panic.h>
#ifdef __x86_64__
#include <arch/x86_64/regs.h>
#else
#include <arch/x86/regs.h>
#include <arch/x86/tss.h>
#endif
#include <stdint.h>

#include <kernel/vmm.h>

/* Comando: pfault — Provoca falhas de página deliberadas para validação do handler #PF */
void shell_cmd_pfault(const char *arg) {
    if (arg == 0 || *arg == 0){
        klog_warn("usage: pfault [null|readonly|text|invalid|stack|bootstack|overflow|bootoverflow]");
        return;
    }

    if (shell_str_eq(arg, "null")) {
        uintptr_t address = 0U;
        asm volatile ("movl %1, (%0)" : : "r"(address), "r"(0xDEADBEEFU) : "memory");
        kernel_panic("pfault: unexpected successful null write", 0);
    }

    if (shell_str_eq(arg, "readonly") || shell_str_eq(arg, "text")) {
        extern uint8_t _rodata_start, _text_start;
        /* Write the same byte: still a real write, without corrupting code
         * or constants if protection is broken. */
        volatile uint8_t *p = shell_str_eq(arg, "text")
            ? &_text_start : &_rodata_start;
        *p = *p;
        kernel_panic("pfault: unexpected successful write to read-only page", 0);
    }

    if (shell_str_eq(arg, "invalid")) {
        volatile uint32_t *p = (volatile uint32_t *)0xA000000U;
        *p = 0x12345678U;
        return;
    }

#ifndef __x86_64__
    if (shell_str_eq(arg, "overflow") || shell_str_eq(arg, "bootoverflow")) {
        extern uint8_t boot_stack_bottom;
        uintptr_t bottom = (uintptr_t)&boot_stack_bottom;
        if (tss_double_fault_check() != 0) {
            kernel_panic("invalid double-fault setup", 0);
        }
        if (shell_str_eq(arg, "overflow")) {
            void *stack = vmm_alloc_kernel_stack();
            if (!stack) {
                klog_warn("pfault: no stack available");
                return;
            }
            bottom = (uintptr_t)stack;
        }
        if (vmm_is_mapped(bottom - VMM_PAGE_SIZE) || !vmm_is_mapped(bottom)) {
            kernel_panic("invalid stack guard", 0);
        }
        x86_trigger_stack_overflow(bottom);
    }
    if (shell_str_eq(arg, "stack") || shell_str_eq(arg, "bootstack")) {
        extern uint8_t boot_stack_guard;
        uintptr_t guard = (uintptr_t)&boot_stack_guard;
        if (shell_str_eq(arg, "stack")) {
            void *stack = vmm_alloc_kernel_stack();
            if (stack == 0) {
                klog_warn("pfault: no stack available");
                return;
            }
            guard = (uintptr_t)stack - VMM_PAGE_SIZE;
        }
        /* Touch the guard from an intact stack so the CPU can push the
         * exception frame; overflow modes exercise the double-fault task gate. */
        asm volatile ("movl %1, (%0)" : : "r"(guard), "r"(0xDEADBEEFU) : "memory");
        kernel_panic("pfault: unexpected successful guard write", 0);
    }
#endif

    klog_warn("usage: pfault [null|readonly|text|invalid|stack|bootstack|overflow|bootoverflow]");
}

/* Comando: panic — Provoca parada de emergência do Kernel por diferentes causas */
void shell_cmd_panic(const char *arg) {
    if (arg == 0 || *arg == 0) {
        kernel_panic("panic command invoked", 0);
        return;
    }

    if (shell_str_eq(arg, "int3")) {
        asm volatile ("int3");
        return;
    }

    if (shell_str_eq(arg, "ud2")) {
        asm volatile ("ud2");
        return;
    }

    if (shell_str_eq(arg, "div0")) {
        klog_warn("div0: disabled - use 'panic ud2' or 'panic int3' instead");
        return;
    }

    if (shell_str_eq(arg, "null")) {
        volatile uint32_t *pnull = (volatile uint32_t *)0x0;
        *pnull = 0xDEADBEEFU;
        return;
    }

    if (shell_str_starts(arg, "int ")) {
        int ok;
        uint32_t int_no = shell_parse_u32(arg + 4, &ok);
        if (ok) {
            registers_t fake = {0};
            fake.int_no = int_no;
            fake.err = 0;
            kernel_panic("manual interrupt panic", &fake);
            return;
        }
    }

    klog_warn("panic usage: panic [int3|ud2|div0|null|int <n>]");
}
