// SPDX-License-Identifier: Apache-2.0
#include <stdio.h>
#include <kernel/initrd.h>

int main(void)
{
    if (fputs(INITRD_MANIFEST, stdout) == EOF)
        return 1;
    return fclose(stdout) != 0;
}
