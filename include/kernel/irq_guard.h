#pragma once

#include <stdint.h>

/* Save the local interrupt state and mask interrupts on the current CPU. */
uintptr_t irq_guard_enter(void);
void irq_guard_leave(uintptr_t state);
