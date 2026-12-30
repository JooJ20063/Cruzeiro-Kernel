// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdint.h>
#include <kernel/version.h>

/* Boot compatibility, not a signature. Shared with the host-side writer. */
#define INITRD_MANIFEST_PATH "initrd.manifest"
#define INITRD_MAGIC "CZK-INITRD/1\n"
#define INITRD_MANIFEST INITRD_MAGIC "arch=" CZK_ARCH "\nversion=" CZK_INITRD_VERSION "\n"

typedef int (*initrd_entry_fn)(const char *path, uint8_t directory,
                               uintptr_t data, uint32_t size);

/* Validate the entire immutable image before calling add for any payload.
 * Returns a static diagnostic on failure, NULL on success. */
const char *initrd_load(const uint8_t *image, uint32_t length, initrd_entry_fn add);
