#include "sdk/proos.h"

int main(void)
{
    static const char message[] = "hello world! from pmd :)\n";
    pmd_write(message, sizeof(message) - 1u);
    return 0;
}
