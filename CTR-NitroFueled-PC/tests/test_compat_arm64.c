/* compat_linux_arm64.c: the guest-visible heap stays in its address range, aligns and reuses
 * blocks; a fault is classified as a read or a write for the instructions compilers emit (GPU page
 * tracking depends on it: a read taken for a write would drop valid GPU data). */
#define _GNU_SOURCE
#include "compat_linux_arm64.h"
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

static sigjmp_buf back;
static volatile int seen;
static void on_fault(int sig, siginfo_t *info, void *context) {
    (void)sig; (void)info;
    seen = compat_fault_is_write(context);
    siglongjmp(back, 1);
}
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
#define FAULT(expect, text) do { \
    seen = -1; \
    if (!sigsetjmp(back, 1)) \
        __asm__ volatile("mov x9, %0\n" text "\n" :: "r"(page) : "x9", "x10", "x11", "v0", "v1", "memory"); \
    if (seen != (expect)) { fprintf(stderr, "FAIL %s: got %d, want %d\n", text, seen, expect); exit(1); } \
} while (0)

int main(void) {
    unsigned char *blocks[200];
    for (int i = 0; i < 200; ++i) {
        const size_t size = (size_t)1 << (i % 24);
        blocks[i] = compat_low_calloc(1, size);
        CHECK(blocks[i] && !((uintptr_t)blocks[i] & 63));
        CHECK((uintptr_t)blocks[i] >= 0x0c00000000u && (uintptr_t)blocks[i] + size <= 0x1000000000u);
        CHECK(!blocks[i][0] && !blocks[i][size - 1]);
        memset(blocks[i], i + 1, size);
    }
    for (int i = 0; i < 200; ++i) CHECK(blocks[i][0] == (unsigned char)(i + 1) && blocks[i][((size_t)1 << (i % 24)) - 1] == (unsigned char)(i + 1));
    for (int i = 0; i < 200; ++i) compat_low_free(blocks[i]);
    void *a = compat_low_malloc(100);
    compat_low_free(a);
    CHECK(compat_low_malloc(100) == a);
    compat_low_free(NULL);
    void *wide = compat_low_aligned_alloc(16384, 5000);
    CHECK(wide && !((uintptr_t)wide & 16383));
    CHECK(!compat_low_aligned_alloc(96, 64));
    CHECK(!compat_low_calloc(SIZE_MAX, 2));

    const size_t size = (size_t)sysconf(_SC_PAGESIZE);
    void *page = mmap(NULL, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(page != MAP_FAILED);
    struct sigaction action = {0};
    action.sa_sigaction = on_fault;
    action.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &action, NULL);
    FAULT(0, "ldr x10, [x9]");       FAULT(1, "str x10, [x9]");
    FAULT(0, "ldrb w10, [x9, #3]");  FAULT(1, "strb w10, [x9, #3]");
    FAULT(0, "ldrsw x10, [x9]");     FAULT(1, "strh w10, [x9], #2");
    FAULT(0, "ldp x10, x11, [x9]");  FAULT(1, "stp x10, x11, [x9]");
    FAULT(0, "ldp q0, q1, [x9]");    FAULT(1, "stp q0, q1, [x9]");
    FAULT(0, "ldr q0, [x9]");        FAULT(1, "str q0, [x9]");
    FAULT(0, "ldr d0, [x9]");        FAULT(1, "str d0, [x9]");
    FAULT(0, "ld1 {v0.16b}, [x9]");  FAULT(1, "st1 {v0.16b}, [x9]");
    FAULT(0, "ldar x10, [x9]");      FAULT(1, "stlr x10, [x9]");
    FAULT(0, "ldxr x10, [x9]");
    munmap(page, size);
    puts("PASS: ARM64 guest heap and fault classification");
    return 0;
}
