/*
 * Copyright (c) 2026 José Francisco Nunes Marcondes
 *
 * This file is part of Cruzeiro OS,
 * developed under the Cruzeiro Open Computing Project (COCP).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

.section .data
.align 8

.global idt_descriptor
idt_descriptor:
	.word 0 	# limit preenchido pelo C
	.long 0		# base
