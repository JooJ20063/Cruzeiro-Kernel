#pragma once
#include <kernel/panic.h>

#define KASSERT_STRINGIFY_IMPL(x) #x
#define KASSERT_STRINGIFY(x) KASSERT_STRINGIFY_IMPL(x)
#define KASSERT(expr) do { if (!(expr)) { kernel_panic("Assertion failed: " #expr " at " __FILE__ ":" KASSERT_STRINGIFY(__LINE__), 0); } } while (0)
