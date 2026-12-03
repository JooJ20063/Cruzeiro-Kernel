/*
 * Copyright (c) 2026 José Francisco Nunes Marcondes
 *
 * This file is part of Cruzeiro OS,
 * developed under the Cruzeiro Open Computing Project (COCP).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <kernel/vfs.h>

/* Inicializa o sistema de arquivos virtual de dispositivos (DevFS) e seus nós (/dev) */
int devfs_init(void);

/* Retorna o nó de arquivo (fs_node_t) que representa o diretório raiz do DevFS */
fs_node_t *devfs_root(void);
