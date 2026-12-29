/* Host tests for kernel/memory.c. Built with ASan/UBSan by `make test`. */
#include "test_framework.h"
#include "memory.h"

#include <sys/mman.h>

#define TEST_HEAP_START ((void *)0x00400000)
#define TEST_HEAP_SIZE (4u * 1024u * 1024u)

static void map_test_heap(void)
{
    void *p = mmap(TEST_HEAP_START, TEST_HEAP_SIZE,
                   PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED,
                   -1, 0);
    if (p != TEST_HEAP_START)
    {
        perror("mmap test heap");
        exit(2);
    }
}

static void test_init_stats(void)
{
    memory_init();
    CHECK(memory_heap_base() == (uintptr_t)TEST_HEAP_START);
    CHECK(memory_heap_limit() == (uintptr_t)TEST_HEAP_START + TEST_HEAP_SIZE);
    CHECK(memory_total_bytes() == TEST_HEAP_SIZE);
    CHECK(memory_used_bytes() == 0);
    CHECK(memory_free_bytes() == TEST_HEAP_SIZE);
}

static void test_alloc_free_basic(void)
{
    memory_init();
    unsigned char *a = kalloc(100);
    unsigned char *b = kalloc(200);
    CHECK(a != NULL && b != NULL);
    CHECK(((uintptr_t)a % 16u) == 0);
    CHECK(((uintptr_t)b % 16u) == 0);
    CHECK(b >= a + 100);
    for (int i = 0; i < 100; ++i)
        a[i] = (unsigned char)i;
    for (int i = 0; i < 100; ++i)
        CHECK(a[i] == (unsigned char)i);
    kfree(a);
    kfree(b);
    CHECK(memory_used_bytes() == 0);
    /* All blocks coalesce into one free block; one 16-byte header remains. */
    CHECK(memory_free_bytes() == TEST_HEAP_SIZE - 16);
}

static void test_zero_alloc(void)
{
    memory_init();
    unsigned char *p = kalloc_zero(64);
    CHECK(p != NULL);
    for (int i = 0; i < 64; ++i)
        CHECK(p[i] == 0);
    kfree(p);
}

static void test_reuse_and_coalesce(void)
{
    memory_init();
    void *a = kalloc(256);
    void *b = kalloc(256);
    void *c = kalloc(256);
    CHECK(a && b && c);
    size_t after_allocs = memory_used_bytes();
    CHECK(after_allocs > 0);
    kfree(b);
    /* The middle hole is large enough for a 128-byte block. */
    void *d = kalloc(128);
    CHECK(d == b);
    CHECK(memory_used_bytes() == after_allocs - 128);
    kfree(d);
    kfree(a);
    kfree(c);
    CHECK(memory_used_bytes() == 0);
    CHECK(memory_free_bytes() == TEST_HEAP_SIZE - 16);
}

static void test_double_free_is_ignored(void)
{
    memory_init();
    void *a = kalloc(64);
    void *b = kalloc(64);
    CHECK(a && b);
    kfree(a);
    size_t free_after_first = memory_free_bytes();
    kfree(a);
    kfree(a);
    CHECK(memory_free_bytes() == free_after_first);
    /* The free list must stay valid: allocate and free again. */
    void *c = kalloc(64);
    void *d = kalloc(64);
    CHECK(c != NULL && d != NULL);
    kfree(c);
    kfree(d);
    kfree(b);
    CHECK(memory_used_bytes() == 0);
    CHECK(memory_free_bytes() == TEST_HEAP_SIZE - 16);
}

static void test_aligned_alloc(void)
{
    memory_init();
    for (size_t align = 16; align <= 1024; align *= 2)
    {
        void *p = kalloc_aligned(33, align);
        CHECK(p != NULL);
        CHECK(((uintptr_t)p % align) == 0);
        kfree_aligned(p);
    }
    CHECK(kalloc_aligned(16, 3) == NULL);
    CHECK(kalloc_aligned(16, 0) == NULL);
    CHECK(memory_used_bytes() == 0);
    CHECK(memory_free_bytes() == TEST_HEAP_SIZE - 16);
}

static void test_oom_and_edge_cases(void)
{
    memory_init();
    CHECK(kalloc(0) == NULL);
    CHECK(kalloc((size_t)-1) == NULL);
    kfree(NULL);
    kfree((void *)0x1234); /* bogus pointer must not crash */
    CHECK(memory_used_bytes() == 0);

    enum { COUNT = 20000 };
    void *ptrs[COUNT];
    int n = 0;
    for (; n < COUNT; ++n)
    {
        ptrs[n] = kalloc(512);
        if (!ptrs[n])
            break;
    }
    CHECK(n > 0 && n < COUNT);
    CHECK(kalloc(512) == NULL);
    for (int i = 0; i < n; ++i)
        kfree(ptrs[i]);
    CHECK(memory_used_bytes() == 0);
    CHECK(memory_free_bytes() == TEST_HEAP_SIZE - 16);
    /* A big allocation works again after everything is freed. */
    void *big = kalloc(TEST_HEAP_SIZE / 2);
    CHECK(big != NULL);
    kfree(big);
}

int main(void)
{
    map_test_heap();
    RUN_TEST(test_init_stats);
    RUN_TEST(test_alloc_free_basic);
    RUN_TEST(test_zero_alloc);
    RUN_TEST(test_reuse_and_coalesce);
    RUN_TEST(test_double_free_is_ignored);
    RUN_TEST(test_aligned_alloc);
    RUN_TEST(test_oom_and_edge_cases);
    return TEST_SUMMARY();
}
