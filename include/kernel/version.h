/*
 * Copyright (c) 2026 José Francisco Nunes Marcondes
 *
 * This file is part of Cruzeiro OS,
 * developed under the Cruzeiro Open Computing Project (COCP).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef KERNEL_VERSION_H
#define KERNEL_VERSION_H

#define CZK_NAME "Cruzeiro Kernel"
#define CZK_SHORT_NAME "CZK"
#if defined(__riscv) && __riscv_xlen == 64
#define CZK_ARCH "riscv64"
#elif defined(__aarch64__)
#define CZK_ARCH "aarch64"
#else
#define CZK_ARCH "x86"
#endif
#define CZK_VERSION "0.1.1-1"
/* Pin this separately if the userspace release diverges. */
#define CZK_INITRD_VERSION CZK_VERSION
#define LICENSE "Apache-2.0"

#endif
