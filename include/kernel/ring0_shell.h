/*
 * Copyright (c) 2026 José Francisco Nunes Marcondes
 *
 * This file is part of Cruzeiro OS,
 * developed under the Cruzeiro Open Computing Project (COCP).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

/* Inicializa o shell de diagnósticos do kernel executado em Ring 0 */
void ring0_shell_init(void);

/* UP only: enqueue with interrupts masked, then drain from the idle
 * context with interrupts still masked. No command dispatch on a user IRQ. */
void ring0_shell_enqueue(char c);
void ring0_shell_drain(void);

/* Process a character on the bootstrap stack. */
void ring0_shell_on_key(char c);

/* Restaura a captura de comandos do shell após um retorno de foco de entrada (ex: saída do tty1 via F12/Ctrl+]) */
void ring0_shell_resume_input(void);
