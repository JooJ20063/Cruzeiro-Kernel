/*
 * Copyright (c) 2026 José Francisco Nunes Marcondes
 *
 * This file is part of Cruzeiro OS,
 * developed under the Cruzeiro Open Computing Project (COCP).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef _STDINT_H
#define _STDINT_H

/* Tipos inteiros de tamanho fixo exato (ILP32 / LP64) */
typedef signed char     int8_t;
typedef unsigned char   uint8_t;

typedef signed short    int16_t;
typedef unsigned short  uint16_t;

typedef signed int      int32_t;
typedef unsigned int    uint32_t;

typedef signed long long      int64_t;
typedef unsigned long long    uint64_t;

/* Use the target ABI, not the architecture of the build host. */
typedef __UINTPTR_TYPE__ uintptr_t;
typedef __INTPTR_TYPE__  intptr_t;

#endif

/* Integer limits */
#ifndef UINT32_T
#define UINT32_T __UINT32_MAX__
#endif

#ifndef UINT32_MAX
#define UINT32_MAX __UINT32_MAX__
#endif

#ifndef UINT64_MAX
#define UINT64_MAX __UINT64_MAX__
#endif

#ifndef UINTPTR_MAX
#define UINTPTR_MAX __UINTPTR_MAX__
#endif
