/*
 * Copyright (c) 2026 José Francisco Nunes Marcondes
 *
 * This file is part of Cruzeiro OS,
 * developed under the Cruzeiro Open Computing Project (COCP).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <arch/x86/tss.h>
#include <arch/x86/idt.h>
#include <arch/x86/paging.h>
#include <kernel/assert.h>
#include <kernel/vmm.h>
#include <kernel/vga.h>
#include <stddef.h>

extern volatile uint64_t gdt_tss; // Aponta para a entrada da TSS dentro da GDT
static volatile tss_entry_t tss;
extern volatile uint64_t gdt_double_fault_tss;
extern void x86_double_fault_entry(void);
static volatile tss_entry_t double_fault_tss;
static uint8_t double_fault_stack[8192] __attribute__((aligned(4096)));
_Static_assert(sizeof(tss_entry_t) == 104U, "invalid 32-bit TSS size");
_Static_assert(offsetof(tss_entry_t, cr3) == 28U, "invalid TSS CR3 offset");
_Static_assert(offsetof(tss_entry_t, esp) == 56U, "invalid TSS ESP offset");
_Static_assert(offsetof(tss_entry_t, iomap_base) == 102U, "invalid IOPB offset");

/* Zeramento de memória auxiliar (substituto para memset no contexto do kernel) */
static void mem_zero(volatile void *ptr, uint32_t size) {
    volatile uint8_t *p = (volatile uint8_t *)ptr;

    for (uint32_t i = 0; i < size; i++) {
        p[i] = 0;
    }
}

/**
 * Constrói o descritor de segmento de 64 bits da TSS e o instala na GDT.
 * Empacota a base de 32 bits e o limite nos campos fragmentados do padrão de descritores da Intel.
 */
static uint64_t tss_descriptor(volatile tss_entry_t *entry) {
    uint32_t base = (uint32_t)(uintptr_t)entry;
    uint32_t limit = sizeof(*entry) - 1U;
    uint64_t desc = 0;

    desc |= (uint64_t)(limit & 0xFFFFU);                      // Limit 0..15
    desc |= (uint64_t)(base & 0xFFFFU) << 16;                 // Base 0..15
    desc |= (uint64_t)((base >> 16) & 0xFFU) << 32;           // Base 16..23

    /* 0x89 = P (Present=1), DPL=00 (Ring 0), Type=1001 (Available 32-bit TSS) */
    desc |= (uint64_t)0x89U << 40;

    desc |= (uint64_t)((limit >> 16) & 0x0FU) << 48;          // Limit 16..19
    desc |= (uint64_t)((base >> 24) & 0xFFU) << 56;           // Base 24..31

    return desc;
}

/* Lê o seletor da TSS carregado no registrador TR (Task Register) usando a instrução 'str' */
uint16_t tss_get_selector(void) {
    uint16_t selector;

    asm volatile (
        "str %0"
        : "=r"(selector)
    );

    return selector;
}

/**
 * Atualiza a pilha de Kernel (ESP0) usada pelo hardware durante interrupções/syscalls
 * quando a CPU realiza a transição de User Mode (Ring 3) para Kernel Mode (Ring 0).
 */
void tss_set_kernel_stack(uint32_t stack_top) {
    tss.esp0 = stack_top;
}

/**
 * Inicializa a TSS de software, configura os seletores do Kernel e
 * carrega o registrador TR da CPU (Task Register).
 */
void tss_init(void) {
    mem_zero(&tss, sizeof(tss_entry_t));

    tss.ss0 = 0x10; // Segmento de Dados do Kernel na GDT (0x10 = Offset do Kernel Data)
    tss.esp0 = 0;   // Será preenchido dinamicamente na troca de tarefas (tss_set_kernel_stack)
    
    // Desativa a I/O Permission Bitmap apontando o deslocamento para fora dos limites da TSS
    tss.iomap_base = sizeof(tss_entry_t);

    gdt_tss = tss_descriptor(&tss);

    /* Fixed, preallocated supervisor stack; independent of PMM/heap and
     * the interrupted task. Initialized even before paging is enabled. */
    mem_zero(&double_fault_tss, sizeof(double_fault_tss));
    double_fault_tss.eip = (uint32_t)(uintptr_t)x86_double_fault_entry;
    double_fault_tss.eflags = 0x2U; /* IF=0, DF=0 */
    double_fault_tss.esp = (uint32_t)(uintptr_t)(double_fault_stack + sizeof(double_fault_stack));
    double_fault_tss.esp0 = double_fault_tss.esp;
    double_fault_tss.cs = 0x08U;
    double_fault_tss.ss = double_fault_tss.ds = double_fault_tss.es =
        double_fault_tss.fs = double_fault_tss.gs = double_fault_tss.ss0 = 0x10U;
    double_fault_tss.iomap_base = sizeof(double_fault_tss);
    gdt_double_fault_tss = tss_descriptor(&double_fault_tss);

    /* 
     * Carrega o registrador TR (Task Register) com o seletor 0x28 (offset do descritor da TSS na GDT).
     * A instrução LTR valida o descritor e marca a TSS como Busy.
     */
    asm volatile(
        "mov $0x28, %%ax\n"
        "ltr %%ax\n"
        :
        :
        : "ax", "memory"
    );
}


void tss_set_double_fault_root(uint32_t root)
{
    KASSERT(root != 0U && (root & X86_PAGING_FLAGS_MASK) == 0U);
    KASSERT(double_fault_tss.cr3 == 0U || double_fault_tss.cr3 == root);
    double_fault_tss.cr3 = root;
}

int tss_double_fault_check(void)
{
    if (!idt_double_fault_gate_ok() ||
        tss_get_selector() != X86_TSS_SELECTOR ||
        gdt_tss != (tss_descriptor(&tss) | ((uint64_t)2U << 40)) ||
        gdt_double_fault_tss != tss_descriptor(&double_fault_tss) ||
        double_fault_tss.cr3 != (uint32_t)vmm_space_debug_id(vmm_kernel_space()) ||
        double_fault_tss.esp != (uint32_t)(uintptr_t)(double_fault_stack + sizeof(double_fault_stack))) {
        return -1;
    }
    for (uintptr_t va = (uintptr_t)double_fault_stack;
         va < (uintptr_t)(double_fault_stack + sizeof(double_fault_stack)); va += VMM_PAGE_SIZE) {
        uint32_t flags;
        if (vmm_translate_address_space(vmm_kernel_space(), va) != va ||
            vmm_get_page_flags_address_space(vmm_kernel_space(), va, &flags) != 0 ||
            flags != (VMM_PAGE_PRESENT | VMM_PAGE_RW)) return -1;
    }
    return 0;
}

/* Entered by CPU task switch; ordinary TSS has the interrupted registers.
 * Never IRET (would task-return to a possibly broken stack). No allocations. */
void x86_double_fault_handler(uint32_t error) __attribute__((noreturn));
void x86_double_fault_handler(uint32_t error)
{
    uintptr_t esp_now;
    asm volatile ("mov %%esp, %0" : "=r"(esp_now));
    vga_set_color(0x0FU, 0x04U);
    vga_puts("\n*** DOUBLE FAULT ***\n");
    vga_puts("EMERGENCY STACK: ");
    vga_puts(esp_now >= (uintptr_t)double_fault_stack &&
             esp_now < (uintptr_t)(double_fault_stack + sizeof(double_fault_stack)) &&
             tss_get_selector() == X86_DOUBLE_FAULT_TSS_SELECTOR &&
             (double_fault_tss.prev_tss & 0xFFFFU) == X86_TSS_SELECTOR
             ? "OK\n" : "INVALID\n");
    vga_puts("error="); vga_puthex(error);
    vga_puts(" old EIP="); vga_puthex(tss.eip);
    vga_puts(" old ESP="); vga_puthex(tss.esp);
    vga_puts(" CR2="); vga_puthex((uint32_t)x86_paging_fault_address());
    vga_puts("\nFATAL: halted on independent TSS\n");
    for (;;) asm volatile ("cli; hlt");
}
