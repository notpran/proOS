#ifndef PROOS_TEST_FRAMEWORK_H
#define PROOS_TEST_FRAMEWORK_H

#include <stdio.h>
#include <stdlib.h>

static int test_failures;
static int test_checks;

#define CHECK(cond)                                                       \
    do                                                                    \
    {                                                                     \
        ++test_checks;                                                    \
        if (!(cond))                                                      \
        {                                                                 \
            ++test_failures;                                              \
            fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                 \
    } while (0)

#define RUN_TEST(fn)                                                      \
    do                                                                    \
    {                                                                     \
        int before = test_failures;                                       \
        fn();                                                             \
        printf("[%s] %s\n", test_failures == before ? "PASS" : "FAIL", #fn); \
    } while (0)

#define TEST_SUMMARY()                                                    \
    (printf("%d checks, %d failures\n", test_checks, test_failures),      \
     test_failures == 0 ? 0 : 1)

#endif
