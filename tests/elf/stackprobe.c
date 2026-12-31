/*
 * Copyright (c) 2026 José Francisco Nunes Marcondes
 * SPDX-License-Identifier: Apache-2.0
 */
#include <czk/syscall.h>

/* Deliberately x86-specific acceptance fixture for the current ELF layout.
 * First write to the bottom mapped stack page; then write into the guard.
 * Exit 99 is an unexpected survival; real #PF must terminate with -14. */
static volatile unsigned int marker = 0x12345678U;

int main(int argc, char **argv, char **envp)
{
    (void)argc;
    (void)argv;
    (void)envp;
    volatile unsigned int *bottom = (volatile unsigned int *)0xFF7FC000U;
    *bottom = marker;
    if (*bottom != marker) return 98;
    marker = 0xCAFEBABEU;
    if (marker != 0xCAFEBABEU) return 96;

    static const char message[] = "stackprobe: bottom RW OK; touching guard\n";
    int result;
    asm volatile ("int $0x80" : "=a"(result)
        : "a"(SYS_WRITE), "b"(1), "c"(message), "d"(sizeof(message) - 1U)
        : "memory");
    if (result != (int)(sizeof(message) - 1U)) return 97;

    asm volatile ("movl %1, (%0)" :
        : "r"(0xFF7FBFFCU), "r"(0xDEADBEEFU) : "memory");
    return 99;
}
