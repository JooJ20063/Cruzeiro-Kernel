/*
 * Copyright (c) 2026 José Francisco Nunes Marcondes
 * SPDX-License-Identifier: Apache-2.0
 */
#include <arch/x86/protection.h>
#include <kernel/vmm.h>
#include <kernel/pmm.h>
#include <kernel/assert.h>
#include <kernel/irq_guard.h>

extern uint8_t _text_start, _text_end;
extern uint8_t _rodata_start, _rodata_end;
extern uint8_t _user_text_start, _user_text_end;
extern uint8_t _user_data_start, _user_data_end;
extern uint8_t _data_start, _data_end;
extern uint8_t _bss_start, _bss_end;
extern uint8_t boot_stack_guard, boot_stack_bottom, stack_top;

/* Harmless dedicated supervisor-only target for real Ring 3 fault tests. */
volatile uint32_t x86_protection_probe = 0xC0DEC0DEU;

typedef struct {
    uint8_t *start;
    uint8_t *end;
    uint32_t flags;
} boot_section_t;

static const boot_section_t sections[] = {
    { &_text_start, &_text_end, 0U },
    { &_rodata_start, &_rodata_end, 0U },
    { &_user_text_start, &_user_text_end, VMM_PAGE_USER },
    { &_user_data_start, &_user_data_end, VMM_PAGE_USER | VMM_PAGE_RW },
    { &_data_start, &_data_end, VMM_PAGE_RW },
    { &_bss_start, &_bss_end, VMM_PAGE_RW }
};

#define SECTION_COUNT (sizeof(sections) / sizeof(sections[0]))

static uintptr_t section_page_end(const boot_section_t *section)
{
    uintptr_t start = (uintptr_t)section->start;
    uintptr_t end = (uintptr_t)section->end;
    KASSERT((start & (VMM_PAGE_SIZE - 1U)) == 0U);
    KASSERT(end >= start && end <= ARCH_MM_KERNEL_HEAP_START);
    return (end + VMM_PAGE_SIZE - 1U) & ~(uintptr_t)(VMM_PAGE_SIZE - 1U);
}

uint8_t x86_is_boot_stack_guard(uintptr_t address)
{
    return address >= (uintptr_t)&boot_stack_guard &&
           address < (uintptr_t)&boot_stack_bottom;
}

static void verify_sections(vmm_space_t space, uint8_t borrowed)
{
    uint32_t flags = 0U;
    KASSERT(vmm_get_page_flags_address_space(space, 0U, &flags) != 0);
    KASSERT(vmm_translate_address_space(space, 0U) == 0U);
    for (uint32_t i = 0; i < SECTION_COUNT; ++i) {
        const boot_section_t *section = &sections[i];
        uintptr_t end = section_page_end(section);
        uint32_t expected = VMM_PAGE_PRESENT | section->flags;
        if (borrowed) expected &= ~VMM_PAGE_USER;

        for (uintptr_t va = (uintptr_t)section->start; va < end;
             va += VMM_PAGE_SIZE) {
            if (x86_is_boot_stack_guard(va)) {
                KASSERT(vmm_get_page_flags_address_space(space, va, &flags) != 0);
                KASSERT(vmm_translate_address_space(space, va) == 0U);
                continue;
            }
            KASSERT(vmm_translate_address_space(space, va) == va);
            int result = vmm_get_page_flags_address_space(space, va, &flags);
            KASSERT(result == 0 && flags == expected);
        }
    }
    KASSERT(x86_protection_probe == 0xC0DEC0DEU);
}

void x86_protect_boot_sections(void)
{
    KASSERT(vmm_current_space() == vmm_kernel_space());
    KASSERT(vmm_is_enabled() && vmm_wp_is_enabled());
    KASSERT(vmm_temp_window_is_ready());
    KASSERT(vmm_address_space_count() == 0U);

    for (uint32_t i = 0; i < SECTION_COUNT; ++i) {
        const boot_section_t *section = &sections[i];
        uintptr_t end = section_page_end(section);
        if (i + 1U < SECTION_COUNT) {
            KASSERT(end <= (uintptr_t)sections[i + 1U].start);
        }
        for (uintptr_t va = (uintptr_t)section->start; va < end;
             va += VMM_PAGE_SIZE) {
            int result = vmm_map_page(va, va, section->flags);
            KASSERT(result == 0);
        }
    }
    const uintptr_t guard = (uintptr_t)&boot_stack_guard;
    KASSERT(guard >= (uintptr_t)&_bss_start &&
            (guard & (VMM_PAGE_SIZE - 1U)) == 0U &&
            (uintptr_t)&boot_stack_bottom == guard + VMM_PAGE_SIZE &&
            (uintptr_t)&stack_top == (uintptr_t)&boot_stack_bottom + 16384U &&
            (uintptr_t)&stack_top <= (uintptr_t)&_bss_end);
    int result = vmm_unmap_page(guard);
    KASSERT(result == 0);
    verify_sections(vmm_kernel_space(), 0U);
}

int x86_test_boot_protection(void)
{
    const uintptr_t irq = irq_guard_enter();
    if (vmm_current_space() != vmm_kernel_space() ||
        vmm_address_space_count() != 0U) {
        irq_guard_leave(irq);
        return -1;
    }
    KASSERT(vmm_is_enabled() && vmm_wp_is_enabled());
    verify_sections(vmm_kernel_space(), 0U);
    x86_protection_probe = 0x12345678U;
    KASSERT(x86_protection_probe == 0x12345678U);
    x86_protection_probe = 0xC0DEC0DEU;

    const uint32_t initial = pmm_free_frame_count();
    /* Neither the null guard nor its effective flags may be changed. */
    int result = vmm_map_page(0U, (uintptr_t)&_text_start, VMM_PAGE_RW);
    KASSERT(result != 0);
    KASSERT(pmm_free_frame_count() == initial);

    vmm_space_t space = vmm_create_address_space();
    if (space == VMM_SPACE_NONE) {
        KASSERT(pmm_free_frame_count() == initial);
        irq_guard_leave(irq);
        return -1;
    }
    verify_sections(space, 1U);
    vmm_switch_address_space(space);
    KASSERT(vmm_current_space() == space && vmm_wp_is_enabled());
    verify_sections(space, 1U);
    vmm_switch_address_space(vmm_kernel_space());
    vmm_destroy_address_space(space);
    KASSERT(pmm_free_frame_count() == initial);
    KASSERT(vmm_address_space_count() == 0U);

    irq_guard_leave(irq);
    return 0;
}
