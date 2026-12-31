/*
 * Copyright (c) 2026 José Francisco Nunes Marcondes
 *
 * This file is part of Cruzeiro OS,
 * developed under the Cruzeiro Open Computing Project (COCP).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdint.h>
#include <arch/mm_layout.h>

/* Common mapping permissions; the selected backend translates to hardware. */
#define VMM_PAGE_PRESENT  0x001U
#define VMM_PAGE_RW       0x002U
#define VMM_PAGE_USER     0x004U

/* The selected architecture supplies geometry and virtual boundaries. */
#define VMM_PAGE_SIZE      ARCH_MM_PAGE_SIZE
#define VMM_MAP_BATCH_SPAN ARCH_MM_MAP_BATCH_SPAN
#define VMM_USER_MIN_ADDR  ARCH_MM_USER_MIN_ADDR
#define VMM_USER_MAX_ADDR  ARCH_MM_USER_MAX_ADDR

/*
 * Opaque address-space handle. Only the selected VMM backend may construct
 * a handle or interpret its representation. Consumers may store, compare,
 * pass and test it against VMM_SPACE_NONE; never dereference it.
 */
typedef struct vmm_address_space *vmm_space_t;
#define VMM_SPACE_NONE ((vmm_space_t)0)

void vmm_init(void);
uint8_t vmm_is_enabled(void);
uintptr_t vmm_fault_address(void);
uint8_t vmm_wp_is_enabled(void);

vmm_space_t vmm_kernel_space(void);
vmm_space_t vmm_current_space(void);
/* VMM_SPACE_NONE selects the kernel space, as in the previous API. */
void vmm_switch_address_space(vmm_space_t space);
/* Diagnostic identity only; it is not a portable physical address. */
uintptr_t vmm_space_debug_id(vmm_space_t space);

/* Create a private space or return VMM_SPACE_NONE on failure. */
vmm_space_t vmm_create_address_space(void);
/* Destroy a registered private space; kernel, absent and invalid handles are ignored. */
void vmm_destroy_address_space(vmm_space_t space);
uint8_t vmm_space_is_private(vmm_space_t space);
uint32_t vmm_address_space_count(void);

/* Operações na janela de mapeamento físico temporário */
uint8_t vmm_temp_window_is_ready(void);
int vmm_copy_to_phys(
    uintptr_t phys_addr,
    const void *src,
    uint32_t len
);
int vmm_copy_from_phys(
    void *dst,
    uintptr_t phys_addr,
    uint32_t len
);
int vmm_copy_phys(
    uintptr_t dst_phys,
    uintptr_t src_phys,
    uint32_t len
);
int vmm_zero_phys(uintptr_t phys_addr, uint32_t len);

/* Clone a linked, user-accessible kernel template into an inactive new private space.
 * Atomic for the entire range: failure preserves destination mappings and
 * frees all new resources. Not a fork/COW API. */
int vmm_clone_user_range(
    vmm_space_t space,
    uintptr_t start,
    uintptr_t end,
    uint32_t flags
);

/* Private mapping transfers an exclusive ordinary frame on success only.
 * The caller remains responsible for the allocation on failure. No alias/COW. */
int vmm_map_user_page(
    vmm_space_t space,
    uintptr_t virt_addr,
    uintptr_t phys_addr,
    uint32_t flags
);
int vmm_set_user_page_flags(
    vmm_space_t space,
    uintptr_t virt_addr,
    uint32_t flags
);
uintptr_t vmm_translate_address_space(
    vmm_space_t space,
    uintptr_t virt_addr
);
int vmm_get_page_flags_address_space(
    vmm_space_t space,
    uintptr_t virt_addr,
    uint32_t *flags_out
);

/* Mapeamento, desmapeamento e tradução direta no espaço de endereçamento atual */
int vmm_map_page(uintptr_t virt_addr, uintptr_t phys_addr, uint32_t flags);
/* Atomically map a contiguous range within one page table. On failure no
 * mapping changes; data frames remain owned by the caller. The frame
 * array must remain valid, immutable and outside the range until return. */
int vmm_map_pages(uintptr_t virt_addr, const uint32_t *frames,
                  uint32_t page_count, uint32_t flags);
int vmm_unmap_page(uintptr_t virt_addr);
uint8_t vmm_is_mapped(uintptr_t virt_addr);
uintptr_t vmm_translate(uintptr_t virt_addr);
int vmm_get_page_flags(uintptr_t virt_addr, uint32_t *flags_out);

/* Diagnostico Ring 0: transacao global e rollback por OOM. */
int vmm_test_transaction(void);

/* Diagnostico Ring 0: ciclo de vida, OOM e limites de espaços de endereçamento. */
int vmm_test_lifecycle(void);

/* Diagnostico Ring 0: propriedade exclusiva e rollback de claim. */
int vmm_test_ownership(void);

/* Diagnostico Ring 0: clonagem atomica e rollback por OOM real. */
int vmm_test_clone(void);

/* Real active-address-space accesses after TLB invalidation and address-space switches. */
int vmm_test_tlb(void);

/* A dedicated supervisor stack with an absent guard below it.
 * Allocate/free are transactional on the current UP backend. */
#define VMM_KERNEL_STACK_SIZE ARCH_MM_KERNEL_STACK_SIZE
void *vmm_alloc_kernel_stack(void);
int vmm_free_kernel_stack(void *base);
uint8_t vmm_is_kernel_stack_guard(uintptr_t address);
int vmm_test_kernel_stacks(void);
