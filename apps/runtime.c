#include "sdk/proos.h"

void pmd_start(void)
{
    pmd_exit(main());
    for (;;)
        __asm__ __volatile__("cli\n\thlt");
}
