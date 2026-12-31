/*
 * Copyright (c) 2026 José Francisco Nunes Marcondes
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

/*
 * CZK_x86 memory layout selected by mk/x86.mk's architecture include path.
 * Values match the existing non-PAE implementation; this is a separation
 * of the contract, not a change to addresses or capacity.
 */
#define ARCH_MM_PAGE_SIZE             0x00001000U
#define ARCH_MM_MAP_BATCH_SPAN        0x00400000U

/* Physical address limit (exclusive), not total usable RAM. */
#define ARCH_MM_PHYS_LIMIT            (512U * 1024U * 1024U)
#define ARCH_MM_LOW_RESERVED_END       0x00100000U
#define ARCH_MM_TABLE_FRAME_LIMIT      0x00C00000U
#define ARCH_MM_BOOTSTRAP_IDENTITY_END 0x01000000U

/* Virtual intervals: [start, end). */
#define ARCH_MM_KERNEL_HEAP_START     0x00C00000U
#define ARCH_MM_KERNEL_HEAP_END       0x01000000U
#define ARCH_MM_USER_MIN_ADDR         0x01000000U
#define ARCH_MM_USER_MAX_ADDR         0xFF800000U

/* Supervisor-only guarded kernel stacks, inside the reserved high PDE.
 * First two pages belong exclusively to the temporary physical window. */
#define ARCH_MM_KERNEL_STACK_START    0xFF802000U
#define ARCH_MM_KERNEL_STACK_SLOTS     128U
#define ARCH_MM_KERNEL_STACK_SIZE     ARCH_MM_PAGE_SIZE
