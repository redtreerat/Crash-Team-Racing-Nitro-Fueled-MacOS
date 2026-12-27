/* Comprehensive native Apple Silicon (arm64) test & benchmark suite for the Zydis-to-ARM64 JIT backend.
 * Runs real x86-64 machine code sequences via MAP_JIT without Rosetta 2. */
#include "guest_cpu.h"
#include "jit_arm64_emit.h"
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <assert.h>

static int tests_run = 0;
static int tests_passed = 0;

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec * 1e-6;
}

#define CHECK_EQ(name, got, expected) do { \
    ++tests_run; \
    uint64_t _g = (uint64_t)(got); \
    uint64_t _e = (uint64_t)(expected); \
    if (_g != _e) { \
        fprintf(stderr, "FAIL [%s]: got 0x%llx (%lld), expected 0x%llx (%lld)\n", \
                (name), (unsigned long long)_g, (long long)_g, \
                (unsigned long long)_e, (long long)_e); \
        return 1; \
    } \
    ++tests_passed; \
    printf("PASS [%s]\n", (name)); \
} while (0)

/* ---- Test 1: Arithmetic, 32-bit zero-extension, flags, CMOVcc, SETcc ---- */
static int test_alu_and_flags(void) {
    /* uint64_t fn(uint64_t a, uint64_t b):
     *   mov rax, rdi          ; 48 89 f8
     *   add rax, rsi          ; 48 01 f0
     *   cmp rdi, rsi          ; 48 39 f7
     *   cmovg rax, rdi        ; 48 0f 4f c7  (if a > b signed, rax = a)
     *   ret                   ; c3
     */
    static const uint8_t code_cmov[] = {
        0x48, 0x89, 0xf8,
        0x48, 0x01, 0xf0,
        0x48, 0x39, 0xf7,
        0x48, 0x0f, 0x4f, 0xc7,
        0xc3,
    };
    CHECK_EQ("alu_cmov_not_taken", guest_cpu_call((uintptr_t)code_cmov, 10, 25, 0, 0, 0), 35);
    CHECK_EQ("alu_cmov_taken",     guest_cpu_call((uintptr_t)code_cmov, 42, 10, 0, 0, 0), 42);
    CHECK_EQ("alu_cmov_signed",    guest_cpu_call((uintptr_t)code_cmov, (uint64_t)-5, 3, 0, 0, 0), (uint64_t)-2);

    /* 32-bit op zero-extends upper 32 bits; 8-bit op preserves upper 56 bits:
     *   mov rax, rdi          ; 48 89 f8  (0x1122334455667788)
     *   mov eax, eax          ; 89 c0     -> 0x0000000055667788
     *   mov al, 0xaa          ; b0 aa     -> 0x00000000556677aa
     *   ret                   ; c3
     */
    static const uint8_t code_zext[] = {
        0x48, 0x89, 0xf8,
        0x89, 0xc0,
        0xb0, 0xaa,
        0xc3,
    };
    CHECK_EQ("alu_32bit_zext_8bit_preserve",
             guest_cpu_call((uintptr_t)code_zext, UINT64_C(0x1122334455667788), 0, 0, 0, 0),
             UINT64_C(0x00000000556677aa));

    /* Unsigned compare (JB / JBE / JA / JAE) + shifts (SHL/SHR/SAR/ROR):
     *   mov eax, edi          ; 89 f8
     *   shl eax, 3            ; c1 e0 03
     *   shr eax, 1            ; d1 e8
     *   cmp eax, esi          ; 39 f0
     *   setb dl               ; 0f 92 c2
     *   movzx rdx, dl         ; 48 0f b6 d2
     *   shl rdx, 32           ; 48 c1 e2 20
     *   or rax, rdx           ; 48 09 d0
     *   ret                   ; c3
     */
    static const uint8_t code_unsigned_shift[] = {
        0x89, 0xf8,
        0xc1, 0xe0, 0x03,
        0xd1, 0xe8,
        0x39, 0xf0,
        0x0f, 0x92, 0xc2,
        0x48, 0x0f, 0xb6, 0xd2,
        0x48, 0xc1, 0xe2, 0x20,
        0x48, 0x09, 0xd0,
        0xc3,
    };
    /* edi=10 -> shl 3 = 80 -> shr 1 = 40. esi=50 -> 40 < 50 (CF=1) */
    CHECK_EQ("unsigned_setb_true",
             guest_cpu_call((uintptr_t)code_unsigned_shift, 10, 50, 0, 0, 0),
             (UINT64_C(1) << 32) | 40);
    CHECK_EQ("unsigned_setb_false",
             guest_cpu_call((uintptr_t)code_unsigned_shift, 10, 30, 0, 0, 0),
             40);
    return 0;
}

/* ---- Test 2: Loops, stack frame, CALL/RET, SIB indexing, RIP-relative ---- */
static int test_loop_and_memory(void) {
    /* Iterative sum of uint32_t array: uint64_t sum(const uint32_t *arr, uint64_t n) */
    static const uint8_t code_sum[] = {
        0x31, 0xc0,             /* xor eax, eax */
        0x31, 0xc9,             /* xor ecx, ecx */
        0x48, 0x39, 0xf1,       /* loop: cmp rcx, rsi */
        0x7d, 0x0b,             /* jge done */
        0x8b, 0x14, 0x8f,       /* mov edx, [rdi+rcx*4] */
        0x48, 0x01, 0xd0,       /* add rax, rdx */
        0x48, 0xff, 0xc1,       /* inc rcx */
        0xeb, 0xf0,             /* jmp loop */
        0xc3,                   /* done: ret */
    };
    uint32_t arr[6] = {10, 20, 30, 40, 50, 60};
    CHECK_EQ("loop_sib_sum", guest_cpu_call((uintptr_t)code_sum, (uintptr_t)arr, 6, 0, 0, 0), 210);

    /* Recursive factorial with push/rbp/call/ret */
    static const uint8_t code_fact[] = {
        0x55,                         /* 0x00: push rbp */
        0x48, 0x89, 0xe5,             /* 0x01: mov rbp, rsp */
        0x48, 0x83, 0xff, 0x01,       /* 0x04: cmp rdi, 1 */
        0x7e, 0x10,                   /* 0x08: jle +16 -> 0x1a */
        0x57,                         /* 0x0a: push rdi */
        0x48, 0xff, 0xcf,             /* 0x0b: dec rdi */
        0xe8, 0xed, 0xff, 0xff, 0xff, /* 0x0e: call 0x00 */
        0x5f,                         /* 0x13: pop rdi */
        0x48, 0x0f, 0xaf, 0xc7,       /* 0x14: imul rax, rdi */
        0xc9,                         /* 0x18: leave */
        0xc3,                         /* 0x19: ret */
        0xb8, 0x01, 0x00, 0x00, 0x00, /* 0x1a: mov eax, 1 */
        0xc9,                         /* 0x1f: leave */
        0xc3,                         /* 0x20: ret */
    };
    CHECK_EQ("recursive_factorial_10", guest_cpu_call((uintptr_t)code_fact, 10, 0, 0, 0, 0), 3628800);

    /* RIP-relative data load */
    static const uint8_t code_rip[] = {
        0x48, 0x8b, 0x05, 0x01, 0x00, 0x00, 0x00, /* mov rax, [rip + 1] */
        0xc3,
        0xbe, 0xba, 0xfe, 0xca, 0xef, 0xbe, 0xad, 0xde,
    };
    CHECK_EQ("rip_relative_load", guest_cpu_call((uintptr_t)code_rip, 0, 0, 0, 0, 0), UINT64_C(0xdeadbeefcafebabe));
    return 0;
}

/* ---- Test 3: FS:/GS: TLS (PS4 TCB pattern) ---- */
static int test_tls_gs_fs(void) {
    uint64_t fake_tcb[4] = {0, UINT64_C(0x123456789abcdef0), UINT64_C(0x0000000000000042), 0};
    fake_tcb[0] = (uint64_t)(uintptr_t)fake_tcb;
    guest_cpu_set_tcb(fake_tcb);

    static const uint8_t code_tls[] = {
        0x65, 0x48, 0x8b, 0x04, 0x25, 0x00, 0x00, 0x00, 0x00,
        0x48, 0x8b, 0x50, 0x08,
        0x64, 0x48, 0x8b, 0x0c, 0x25, 0x10, 0x00, 0x00, 0x00,
        0x48, 0x01, 0xca,
        0x48, 0x89, 0xd0,
        0xc3,
    };
    CHECK_EQ("tls_gs_fs_tcb",
             guest_cpu_call((uintptr_t)code_tls, 0, 0, 0, 0, 0),
             UINT64_C(0x123456789abcdef0) + 0x42);
    return 0;
}

/* ---- Test 4: Jaguar ISA (BSWAP, MOVBE, LZCNT, TZCNT, POPCNT, BMI1, DIV) ---- */
static int test_jaguar_isa(void) {
    static const uint8_t code_movbe[] = {
        0x48, 0x0f, 0x38, 0xf0, 0x07,
        0xc3,
    };
    uint64_t be_val = UINT64_C(0x0102030405060708);
    CHECK_EQ("jaguar_movbe64",
             guest_cpu_call((uintptr_t)code_movbe, (uintptr_t)&be_val, 0, 0, 0, 0),
             UINT64_C(0x0807060504030201));

    static const uint8_t code_bits[] = {
        0xf3, 0x48, 0x0f, 0xb8, 0xc7,
        0xf3, 0x48, 0x0f, 0xbd, 0xcf,
        0xf3, 0x48, 0x0f, 0xbc, 0xd7,
        0x48, 0xc1, 0xe1, 0x10,
        0x48, 0xc1, 0xe2, 0x08,
        0x48, 0x09, 0xc8,
        0x48, 0x09, 0xd0,
        0xc3,
    };
    CHECK_EQ("jaguar_popcnt_lzcnt_tzcnt",
             guest_cpu_call((uintptr_t)code_bits, 0x00f00000u, 0, 0, 0, 0),
             ((uint64_t)40 << 16) | ((uint64_t)20 << 8) | 4);

    static const uint8_t code_andn[] = {
        0xc4, 0xe2, 0xc0, 0xf2, 0xc6,
        0xc3,
    };
    CHECK_EQ("jaguar_bmi1_andn",
             guest_cpu_call((uintptr_t)code_andn, 0x00ff00ffu, 0xffffffffu, 0, 0, 0),
             0xff00ff00u);

    static const uint8_t code_div[] = {
        0x48, 0x89, 0xf8,
        0x31, 0xd2,
        0x48, 0xf7, 0xf6,
        0x48, 0x69, 0xc0, 0xe8, 0x03, 0x00, 0x00,
        0x48, 0x01, 0xd0,
        0xc3,
    };
    CHECK_EQ("div64_quot_rem",
             guest_cpu_call((uintptr_t)code_div, 12345, 100, 0, 0, 0),
             123 * 1000 + 45);
    return 0;
}

/* ---- Test 5: LOCK CMPXCHG / LOCK XADD + REP MOVSB + CPUID ---- */
static int test_atomics_string_cpuid(void) {
    static const uint8_t code_cas[] = {
        0x89, 0xf0,
        0xf0, 0x0f, 0xb1, 0x17,
        0x0f, 0x94, 0xc1,
        0x48, 0x0f, 0xb6, 0xc9,
        0x48, 0xc1, 0xe1, 0x20,
        0x48, 0x09, 0xc8,
        0xc3,
    };
    uint32_t cell = 100;
    CHECK_EQ("lock_cmpxchg_ok",   guest_cpu_call((uintptr_t)code_cas, (uintptr_t)&cell, 100, 250, 0, 0), (UINT64_C(1) << 32) | 100);
    CHECK_EQ("lock_cmpxchg_mem",  cell, 250);
    CHECK_EQ("lock_cmpxchg_fail", guest_cpu_call((uintptr_t)code_cas, (uintptr_t)&cell, 100, 999, 0, 0), 250);
    CHECK_EQ("lock_cmpxchg_unchanged", cell, 250);

    static const uint8_t code_rep[] = {
        0x48, 0x89, 0xd1,
        0xfc,
        0xf3, 0xa4,
        0x48, 0x89, 0xc8,
        0xc3,
    };
    const char src[] = "CrashTeamRacingARM64";
    char dst[32] = {0};
    CHECK_EQ("rep_movsb_rcx_zero", guest_cpu_call((uintptr_t)code_rep, (uintptr_t)dst, (uintptr_t)src, strlen(src), 0, 0), 0);
    CHECK_EQ("rep_movsb_content",  strcmp(dst, src), 0);

    static const uint8_t code_cpuid[] = {
        0xb8, 0x01, 0x00, 0x00, 0x00,
        0x31, 0xc9,
        0x0f, 0xa2,
        0x89, 0xc8,
        0xc3,
    };
    uint64_t ecx = guest_cpu_call((uintptr_t)code_cpuid, 0, 0, 0, 0, 0);
    uint64_t need = (1u << 20) | (1u << 22) | (1u << 23) | (1u << 28) | (1u << 29);
    CHECK_EQ("cpuid_jaguar_features", ecx & need, need);
    return 0;
}

/* ---- Test 6: SSE / SSE2 / NEON-lowered floating point & packed vector ---- */
static int test_sse_avx(void) {
    static const uint8_t code_sse[] = {
        0xf3, 0x0f, 0x10, 0x07, /* movss xmm0, [rdi] */
        0xf3, 0x0f, 0x10, 0x0e, /* movss xmm1, [rsi] */
        0xf3, 0x0f, 0x58, 0xc1, /* addss xmm0, xmm1 */
        0xf3, 0x0f, 0x59, 0xc1, /* mulss xmm0, xmm1 */
        0xf3, 0x0f, 0x2c, 0xc0, /* cvttss2si eax, xmm0 */
        0xc3,
    };
    float a = 3.5f, b = 4.0f;
    CHECK_EQ("sse_addss_mulss_cvttss2si",
             guest_cpu_call((uintptr_t)code_sse, (uintptr_t)&a, (uintptr_t)&b, 0, 0, 0),
             30);

    /* Packed 128-bit float4: dst = (a + b) * b - a; also test ucomiss + jae
     *   movups xmm0, [rdi]    ; 0f 10 07
     *   movups xmm1, [rsi]    ; 0f 10 0e
     *   movaps xmm2, xmm0     ; 0f 28 d0
     *   addps  xmm0, xmm1     ; 0f 58 c1
     *   mulps  xmm0, xmm1     ; 0f 59 c1
     *   subps  xmm0, xmm2     ; 0f 5c c2
     *   movups [rdx], xmm0    ; 0f 11 02
     *   ucomiss xmm0, xmm1    ; 0f 2e c1
     *   seta al               ; 0f 97 c0
     *   movzx eax, al         ; 0f b6 c0
     *   ret                   ; c3
     */
    static const uint8_t code_vec4[] = {
        0x0f, 0x10, 0x07,
        0x0f, 0x10, 0x0e,
        0x0f, 0x28, 0xd0,
        0x0f, 0x58, 0xc1,
        0x0f, 0x59, 0xc1,
        0x0f, 0x5c, 0xc2,
        0x0f, 0x11, 0x02,
        0x0f, 0x2e, 0xc1,
        0x0f, 0x97, 0xc0,
        0x0f, 0xb6, 0xc0,
        0xc3,
    };
    float va[4] = {1.0f, 2.0f, 3.0f, 4.0f};
    float vb[4] = {2.0f, 3.0f, 4.0f, 5.0f};
    float vc[4] = {0};
    /* ((1+2)*2-1=5, (2+3)*3-2=13, (3+4)*4-3=25, (4+5)*5-4=41); vc[0]=5 > vb[0]=2 -> 1 */
    CHECK_EQ("sse_vec4_ucomiss_gt",
             guest_cpu_call((uintptr_t)code_vec4, (uintptr_t)va, (uintptr_t)vb, (uintptr_t)vc, 0, 0),
             1);
    CHECK_EQ("sse_vec4_lane0", (int)vc[0], 5);
    CHECK_EQ("sse_vec4_lane1", (int)vc[1], 13);
    CHECK_EQ("sse_vec4_lane2", (int)vc[2], 25);
    CHECK_EQ("sse_vec4_lane3", (int)vc[3], 41);
    return 0;
}

/* ---- Test 7: Host HLE Thunk Bridge (8 integer args incl. stack + FP args) & Re-entrancy ---- */
static uint64_t host_sum8(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3,
                          uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7) {
    return a0 * 1 + a1 * 2 + a2 * 3 + a3 * 4 + a4 * 5 + a5 * 6 + a6 * 7 + a7 * 8;
}

static uint64_t host_reentrant_bridge(uint64_t guest_cb, uint64_t val) {
    uint64_t r = guest_cpu_call((uintptr_t)guest_cb, val, 0, 0, 0, 0);
    return r + 100;
}

static int test_hle_and_reentrancy(void) {
    uintptr_t sum8_thunk = guest_cpu_register_host_fn((void *)host_sum8, "host_sum8");
    uintptr_t reen_thunk = guest_cpu_register_host_fn((void *)host_reentrant_bridge, "host_reentrant_bridge");

    uint8_t code_call8[64];
    size_t n = 0;
    const uint8_t p1[] = {
        0x55, 0x48, 0x89, 0xe5,
        0x6a, 0x08,
        0x6a, 0x07,
        0xbf, 0x01, 0x00, 0x00, 0x00,
        0xbe, 0x02, 0x00, 0x00, 0x00,
        0xba, 0x03, 0x00, 0x00, 0x00,
        0xb9, 0x04, 0x00, 0x00, 0x00,
        0x41, 0xb8, 0x05, 0x00, 0x00, 0x00,
        0x41, 0xb9, 0x06, 0x00, 0x00, 0x00,
        0x48, 0xb8,
    };
    memcpy(code_call8 + n, p1, sizeof(p1)); n += sizeof(p1);
    memcpy(code_call8 + n, &sum8_thunk, 8); n += 8;
    code_call8[n++] = 0xff; code_call8[n++] = 0xd0;
    code_call8[n++] = 0xc9;
    code_call8[n++] = 0xc3;

    CHECK_EQ("hle_thunk_8_args_incl_stack",
             guest_cpu_call((uintptr_t)code_call8, 0, 0, 0, 0, 0),
             204);

    static const uint8_t guest_b[] = {
        0x48, 0x8d, 0x44, 0x7f, 0x07,
        0xc3,
    };

    uint8_t guest_a[48];
    n = 0;
    const uint8_t a1[] = { 0x53, 0x48, 0xc7, 0xc3, 0xe8, 0x03, 0x00, 0x00, 0x48, 0xb8 };
    memcpy(guest_a + n, a1, sizeof(a1)); n += sizeof(a1);
    memcpy(guest_a + n, &reen_thunk, 8); n += 8;
    guest_a[n++] = 0xff; guest_a[n++] = 0xd0;
    guest_a[n++] = 0x48; guest_a[n++] = 0x01; guest_a[n++] = 0xd8;
    guest_a[n++] = 0x5b;
    guest_a[n++] = 0xc3;

    CHECK_EQ("reentrant_host_guest_host_guest",
             guest_cpu_call((uintptr_t)guest_a, (uintptr_t)guest_b, 10, 0, 0, 0),
             1137);
    return 0;
}

/* ---- Benchmarks (--bench): Real game CPU hot workloads ---- */
static void run_benchmarks(void) {
    printf("\n=== ARM64 JIT Performance Benchmarks ===\n");

    /* Bench 1: Tight integer array sum loop (5,000,000 iters, self-looping JNE)
     *   xor eax, eax          ; 31 c0
     *   xor ecx, ecx          ; 31 c9
     * loop:                   ; offset 4
     *   mov edx, [rdi+rcx*4]  ; 8b 14 8f
     *   add rax, rdx          ; 48 01 d0
     *   inc rcx               ; 48 ff c1
     *   cmp rcx, rsi          ; 48 39 f1
     *   jl  loop              ; 7c f1  (offset 17, next=19, target=4 -> -15 = 0xf1)
     *   ret                   ; c3
     */
    static const uint8_t bench_loop[] = {
        0x31, 0xc0,
        0x31, 0xc9,
        0x8b, 0x14, 0x8f,
        0x48, 0x01, 0xd0,
        0x48, 0xff, 0xc1,
        0x48, 0x39, 0xf1,
        0x7c, 0xf2,
        0xc3,
    };
    const size_t N_INT = 5000000;
    uint32_t *iarr = (uint32_t *)malloc(N_INT * sizeof(uint32_t));
    uint64_t expected_sum = 0;
    for (size_t i = 0; i < N_INT; ++i) { iarr[i] = (uint32_t)(i & 255u); expected_sum += iarr[i]; }
    (void)guest_cpu_call((uintptr_t)bench_loop, (uintptr_t)iarr, 16, 0, 0, 0); /* warmup */
    double t0 = now_ms();
    uint64_t got_sum = guest_cpu_call((uintptr_t)bench_loop, (uintptr_t)iarr, N_INT, 0, 0, 0);
    double t1 = now_ms();
    printf("Bench 1 [int_loop 5M iters]:       %7.2f ms  (%.1f M iters/s) [%s]\n",
           t1 - t0, (double)N_INT / ((t1 - t0) * 1000.0), got_sum == expected_sum ? "OK" : "MISMATCH");
    free(iarr);

    /* Bench 2: Leaf CALL/RET storm (1,000,000 calls)
     * leaf (offset 0):
     *   lea rax, [rdi + rdi*2 + 1] ; 48 8d 44 7f 01
     *   ret                        ; c3
     * driver (offset 6):
     *   push rbx                   ; 53
     *   mov rbx, rdi               ; 48 89 fb  (count)
     *   xor eax, eax               ; 31 c0
     * loop (offset 12):
     *   mov rdi, rax               ; 48 89 c7
     *   call leaf                  ; e8 eb ff ff ff (next=20, target=0 -> -20 = 0xffffffec! wait: 12+3=15, call=15..19, next=20, 0-20=-20=0xffffffec)
     *   dec rbx                    ; 48 ff cb
     *   jnz loop                   ; 75 f2 (next=25, target=12 -> -13 = 0xf3! wait: 20+3=23, jnz=23..24, next=25, 12-25=-13=0xf3)
     *   pop rbx                    ; 5b
     *   ret                        ; c3
     */
    static const uint8_t bench_calls[] = {
        /* 0x00 */ 0x48, 0x8d, 0x44, 0x7f, 0x01,
        /* 0x05 */ 0xc3,
        /* 0x06 */ 0x53,
        /* 0x07 */ 0x48, 0x89, 0xfb,
        /* 0x0a */ 0x31, 0xc0,
        /* 0x0c */ 0x48, 0x89, 0xc7,
        /* 0x0f */ 0xe8, 0xec, 0xff, 0xff, 0xff,
        /* 0x14 */ 0x48, 0xff, 0xcb,
        /* 0x17 */ 0x75, 0xf3,
        /* 0x19 */ 0x5b,
        /* 0x1a */ 0xc3,
    };
    const uint64_t N_CALLS = 1000000;
    (void)guest_cpu_call((uintptr_t)(bench_calls + 6), 10, 0, 0, 0, 0); /* warmup */
    t0 = now_ms();
    uint64_t r_calls = guest_cpu_call((uintptr_t)(bench_calls + 6), N_CALLS, 0, 0, 0, 0);
    t1 = now_ms();
    printf("Bench 2 [call/ret 1M calls]:       %7.2f ms  (%.1f M calls/s) [res=%#llx]\n",
           t1 - t0, (double)N_CALLS / ((t1 - t0) * 1000.0), (unsigned long long)r_calls);

    /* Bench 3: 3D Vector Math (SSE packed float4: 500,000 vec4 transforms: out[i] = (a[i]*scale + bias) * a[i])
     *   rdi=vin, rsi=vout, rdx=params(scale[4], bias[4]), rcx=byte_count
     *   movups xmm2, [rdx]     ; 0f 10 12       (3)
     *   movups xmm3, [rdx+16]  ; 0f 10 5a 10    (4)
     *   xor eax, eax           ; 31 c0          (2)
     * loop (offset 9):
     *   movups xmm0, [rdi+rax] ; 0f 10 04 07    (4)
     *   movaps xmm1, xmm0      ; 0f 28 c8       (3)
     *   mulps  xmm0, xmm2      ; 0f 59 c2       (3)
     *   addps  xmm0, xmm3      ; 0f 58 c3       (3)
     *   mulps  xmm0, xmm1      ; 0f 59 c1       (3)
     *   movups [rsi+rax], xmm0 ; 0f 11 04 06    (4)
     *   add rax, 16            ; 48 83 c0 10    (4)
     *   cmp rax, rcx           ; 48 39 c8       (3)
     *   jb loop                ; 72 e3          (2) -> next=38, target=9 -> 9-38=-29=0xe3
     *   ret                    ; c3
     */
    static const uint8_t bench_vec4[] = {
        /* 0x00 */ 0x0f, 0x10, 0x12,
        /* 0x03 */ 0x0f, 0x10, 0x5a, 0x10,
        /* 0x07 */ 0x31, 0xc0,
        /* 0x09 */ 0x0f, 0x10, 0x04, 0x07,
        /* 0x0d */ 0x0f, 0x28, 0xc8,
        /* 0x10 */ 0x0f, 0x59, 0xc2,
        /* 0x13 */ 0x0f, 0x58, 0xc3,
        /* 0x16 */ 0x0f, 0x59, 0xc1,
        /* 0x19 */ 0x0f, 0x11, 0x04, 0x06,
        /* 0x1d */ 0x48, 0x83, 0xc0, 0x10,
        /* 0x21 */ 0x48, 0x39, 0xc8,
        /* 0x24 */ 0x72, 0xe3,
        /* 0x26 */ 0xc3,
    };
    const size_t N_VEC = 500000;
    float *vin  = (float *)malloc(N_VEC * 4 * sizeof(float));
    float *vout = (float *)malloc(N_VEC * 4 * sizeof(float));
    float vparams[8] = {1.5f, 2.0f, 0.5f, 3.0f, 0.25f, -0.5f, 1.0f, 2.0f};
    const float *vscale = vparams, *vbias = vparams + 4;
    for (size_t i = 0; i < N_VEC * 4; ++i) vin[i] = (float)(i & 15) * 0.25f;
    (void)guest_cpu_call((uintptr_t)bench_vec4, (uintptr_t)vin, (uintptr_t)vout,
                         (uintptr_t)vparams, 64, 0);
    t0 = now_ms();
    (void)guest_cpu_call((uintptr_t)bench_vec4, (uintptr_t)vin, (uintptr_t)vout,
                         (uintptr_t)vparams, N_VEC * 16, 0);
    t1 = now_ms();
    float ref0 = (vin[4] * vscale[0] + vbias[0]) * vin[4];
    printf("Bench 3 [sse_vec4 500K vec4s]:     %7.2f ms  (%.1f M vec4/s) [%s]\n",
           t1 - t0, (double)N_VEC / ((t1 - t0) * 1000.0), fabsf(vout[4] - ref0) < 1e-4f ? "OK" : "MISMATCH");
    free(vin);
    free(vout);

    /* Bench 4: Bitwise/shift hash mix loop (2,000,000 iters)
     *   mov rax, rdi          ; 48 89 f8
     *   mov rcx, rsi          ; 48 89 f1
     * loop (offset 6):
     *   mov rdx, rax          ; 48 89 c2
     *   shl rdx, 13           ; 48 c1 e2 0d
     *   xor rax, rdx          ; 48 31 d0
     *   mov rdx, rax          ; 48 89 c2
     *   shr rdx, 7            ; 48 c1 ea 07
     *   xor rax, rdx          ; 48 31 d0
     *   mov rdx, rax          ; 48 89 c2
     *   shl rdx, 17           ; 48 c1 e2 11
     *   xor rax, rdx          ; 48 31 d0
     *   dec rcx               ; 48 ff c9
     *   jnz loop              ; 75 dd (loop=6, next=41 -> 6-41 = -35 = 0xdd)
     *   ret                   ; c3
     */
    static const uint8_t bench_xorshift[] = {
        /* 0x00 */ 0x48, 0x89, 0xf8,
        /* 0x03 */ 0x48, 0x89, 0xf1,
        /* 0x06 */ 0x48, 0x89, 0xc2,
        /* 0x09 */ 0x48, 0xc1, 0xe2, 0x0d,
        /* 0x0d */ 0x48, 0x31, 0xd0,
        /* 0x10 */ 0x48, 0x89, 0xc2,
        /* 0x13 */ 0x48, 0xc1, 0xea, 0x07,
        /* 0x17 */ 0x48, 0x31, 0xd0,
        /* 0x1a */ 0x48, 0x89, 0xc2,
        /* 0x1d */ 0x48, 0xc1, 0xe2, 0x11,
        /* 0x21 */ 0x48, 0x31, 0xd0,
        /* 0x24 */ 0x48, 0xff, 0xc9,
        /* 0x27 */ 0x75, 0xdd,
        /* 0x29 */ 0xc3,
    };
    const uint64_t N_XOR = 2000000;
    uint64_t ref_x = 0x123456789abcdef0ULL;
    for (uint64_t i = 0; i < N_XOR; ++i) { ref_x ^= ref_x << 13; ref_x ^= ref_x >> 7; ref_x ^= ref_x << 17; }
    (void)guest_cpu_call((uintptr_t)bench_xorshift, 1, 10, 0, 0, 0);
    t0 = now_ms();
    uint64_t got_x = guest_cpu_call((uintptr_t)bench_xorshift, 0x123456789abcdef0ULL, N_XOR, 0, 0, 0);
    t1 = now_ms();
    printf("Bench 4 [xorshift64 2M iters]:     %7.2f ms  (%.1f M iters/s) [%s]\n",
           t1 - t0, (double)N_XOR / ((t1 - t0) * 1000.0), got_x == ref_x ? "OK" : "MISMATCH");

    /* Bench 5: Branchy multi-block loop (if/else diamond, 5,000,000 iters). Unlike benches 1-4
     * this spans four basic blocks joined by forward branches, like typical game logic:
     *   xor eax, eax                  ; 31 c0
     *   xor ecx, ecx                  ; 31 c9
     * loop (0x04):
     *   mov edx, [rdi+rcx*4]          ; 8b 14 8f
     *   cmp edx, 100                  ; 83 fa 64
     *   jb small                      ; 72 05
     *   add rax, rdx                  ; 48 01 d0
     *   jmp next                      ; eb 05
     * small (0x11):
     *   lea rax, [rax+rdx*2+1]        ; 48 8d 44 50 01
     * next (0x16):
     *   add rcx, 1                    ; 48 83 c1 01
     *   cmp rcx, rsi                  ; 48 39 f1
     *   jb loop                       ; 72 e5
     *   ret                           ; c3
     */
    static const uint8_t bench_branchy[] = {
        0x31, 0xc0, 0x31, 0xc9,
        0x8b, 0x14, 0x8f, 0x83, 0xfa, 0x64, 0x72, 0x05,
        0x48, 0x01, 0xd0, 0xeb, 0x05,
        0x48, 0x8d, 0x44, 0x50, 0x01,
        0x48, 0x83, 0xc1, 0x01, 0x48, 0x39, 0xf1, 0x72, 0xe5,
        0xc3,
    };
    const size_t N_BR = 5000000;
    uint32_t *barr = (uint32_t *)malloc(N_BR * sizeof(uint32_t));
    uint64_t expected_br = 0, lcg = 12345;
    for (size_t i = 0; i < N_BR; ++i) {
        lcg = lcg * 6364136223846793005ULL + 1442695040888963407ULL;
        barr[i] = (uint32_t)(lcg >> 56); /* 0..255: ~39% take the "small" path */
        expected_br += barr[i] >= 100 ? barr[i] : 2u * barr[i] + 1u;
    }
    (void)guest_cpu_call((uintptr_t)bench_branchy, (uintptr_t)barr, 64, 0, 0, 0); /* warmup */
    t0 = now_ms();
    uint64_t got_br = guest_cpu_call((uintptr_t)bench_branchy, (uintptr_t)barr, N_BR, 0, 0, 0);
    t1 = now_ms();
    printf("Bench 5 [branchy 5M iters]:        %7.2f ms  (%.1f M iters/s) [%s]\n",
           t1 - t0, (double)N_BR / ((t1 - t0) * 1000.0), got_br == expected_br ? "OK" : "MISMATCH");
    free(barr);
}


/* ---- Test 8: AVX / SSSE3 / SSE4.1 / SSE4.2 / F16C / BMI1 Extended Jaguar ISA ---- */
static int test_avx_sse4_bmi1(void) {
    /* 1. vpshufb xmm0, xmm0, xmm1 (reverses low 8 bytes, zeros high 8 bytes via bit 7) */
    static const uint8_t code_vpshufb[] = {
        0xc5, 0xfa, 0x6f, 0x07, 0xc5, 0xfa, 0x6f, 0x0e,
        0xc4, 0xe2, 0x79, 0x00, 0xc1, 0xc5, 0xfa, 0x7f, 0x02, 0xc3
    };
    uint8_t src_b[16] = {10,11,12,13,14,15,16,17, 18,19,20,21,22,23,24,25};
    uint8_t shuf[16]  = {7,6,5,4,3,2,1,0, 0x80,0x81,0xFF,0x80, 15,14,13,12};
    uint8_t dst_b[16] = {0};
    guest_cpu_call((uintptr_t)code_vpshufb, (uintptr_t)src_b, (uintptr_t)shuf, (uintptr_t)dst_b, 0, 0);
    CHECK_EQ("vpshufb_b0",  dst_b[0],  17);
    CHECK_EQ("vpshufb_b7",  dst_b[7],  10);
    CHECK_EQ("vpshufb_zero", dst_b[8] | dst_b[9] | dst_b[10] | dst_b[11], 0);
    CHECK_EQ("vpshufb_b12", dst_b[12], 25);

    /* 2. vpermilps (reverse lanes) + vdpps (full 4-lane dot product -> lane 0) */
    static const uint8_t code_vpermilps_vdpps[] = {
        0xc5, 0xf8, 0x10, 0x07, 0xc5, 0xf8, 0x10, 0x0e,
        0xc4, 0xe3, 0x79, 0x04, 0xc0, 0x1b,
        0xc4, 0xe3, 0x79, 0x40, 0xc1, 0xf1,
        0xc5, 0xfa, 0x2c, 0xc0, 0xc3
    };
    float fa[4] = {1.0f, 2.0f, 3.0f, 4.0f};
    float fb[4] = {10.0f, 20.0f, 30.0f, 40.0f};
    /* reversed fa = {4,3,2,1}; dot with {10,20,30,40} = 40+60+60+40 = 200 */
    CHECK_EQ("vpermilps_vdpps",
             guest_cpu_call((uintptr_t)code_vpermilps_vdpps, (uintptr_t)fa, (uintptr_t)fb, 0, 0, 0),
             200);

    /* 3. vblendps + vinsertps + vextractps */
    static const uint8_t code_vblend_vinsert_vextract[] = {
        0xc5, 0xf8, 0x10, 0x07, 0xc5, 0xf8, 0x10, 0x0e,
        0xc4, 0xe3, 0x79, 0x0c, 0xd1, 0x0a,
        0xc4, 0xe3, 0x69, 0x21, 0xd1, 0x20,
        0xc4, 0xe3, 0x79, 0x17, 0x12, 0x02,
        0xc4, 0xe3, 0x79, 0x17, 0xd0, 0x03, 0xc3
    };
    float ext2 = 0.0f;
    uint32_t ext3_bits = (uint32_t)guest_cpu_call((uintptr_t)code_vblend_vinsert_vextract,
                                                  (uintptr_t)fa, (uintptr_t)fb, (uintptr_t)&ext2, 0, 0);
    float ext3 = 0.0f; memcpy(&ext3, &ext3_bits, 4);
    /* vblendps(0x0a) -> {1, 20, 3, 40}; vinsertps(0x20: src0->dst2) -> {1, 20, 10, 40} */
    CHECK_EQ("vinsertps_extract_lane2", (int)ext2, 10);
    CHECK_EQ("vblendps_extract_lane3",  (int)ext3, 40);

    /* 4. BMI1 bextr eax, edi, esi */
    static const uint8_t code_bextr[] = { 0xc4, 0xe2, 0x48, 0xf7, 0xc7, 0xc3 };
    /* Extract 8 bits starting at bit 12 from 0xABCDE123 -> 0xDE */
    CHECK_EQ("bmi1_bextr",
             guest_cpu_call((uintptr_t)code_bextr, 0xABCDE123ULL, (8u << 8) | 12u, 0, 0, 0),
             0xDE);

    /* 5. vpslldq + vpsrldq + vpsrad + vpmovzxbd + vpaddd */
    static const uint8_t code_shifts_pack_ext[] = {
        0xc5, 0xfa, 0x6f, 0x07, 0xc5, 0xf1, 0x73, 0xf8, 0x04,
        0xc5, 0xf1, 0x73, 0xd9, 0x04, 0xc5, 0xf1, 0x72, 0xe1, 0x01,
        0xc4, 0xe2, 0x79, 0x31, 0x16, 0xc5, 0xf1, 0xfe, 0xca,
        0xc5, 0xfa, 0x7f, 0x0a, 0xc3
    };
    int32_t in_d[4]  = {-10, 20, -30, 999};
    uint8_t add_u[4] = {1, 2, 3, 4};
    int32_t out_d[4] = {0};
    guest_cpu_call((uintptr_t)code_shifts_pack_ext, (uintptr_t)in_d, (uintptr_t)add_u, (uintptr_t)out_d, 0, 0);
    /* lldq 4 then rldq 4 zeroes lane 3 -> {-10, 20, -30, 0}; sar 1 -> {-5, 10, -15, 0}; + {1,2,3,4} = {-4, 12, -12, 4} */
    CHECK_EQ("avx_shift_ext_d0", out_d[0], -4);
    CHECK_EQ("avx_shift_ext_d1", out_d[1], 12);
    CHECK_EQ("avx_shift_ext_d2", out_d[2], -12);
    CHECK_EQ("avx_shift_ext_d3", out_d[3], 4);

    /* 6. 256-bit YMM vinsertf128 + vextractf128 + vptest */
    static const uint8_t code_ymm_insert_extract_ptest[] = {
        0xc5, 0xfa, 0x6f, 0x07, 0xc5, 0xfa, 0x6f, 0x0e,
        0xc4, 0xe3, 0x7d, 0x18, 0xc1, 0x01,
        0xc4, 0xe3, 0x7d, 0x19, 0xc2, 0x01,
        0xc4, 0xe2, 0x79, 0x17, 0xd1,
        0x0f, 0x92, 0xc0, 0x0f, 0xb6, 0xc0, 0xc5, 0xf8, 0x77, 0xc3
    };
    CHECK_EQ("ymm_insert_extract_vptest_cf",
             guest_cpu_call((uintptr_t)code_ymm_insert_extract_ptest, (uintptr_t)src_b, (uintptr_t)shuf, 0, 0, 0),
             1);

    /* 7. SSE4.2/AVX vpcmpistri strlen (imm=0x08 EQUAL_EACH against zero XMM0 -> index of NUL!) */
    static const uint8_t code_vpcmpistri_strlen[] = {
        0xc5, 0xf9, 0xef, 0xc0, 0xc4, 0xe3, 0x79, 0x63, 0x07, 0x08, 0x89, 0xc8, 0xc3
    };
    const char str16[16] = "CTR_ARM64";
    CHECK_EQ("vpcmpistri_strlen",
             guest_cpu_call((uintptr_t)code_vpcmpistri_strlen, (uintptr_t)str16, 0, 0, 0, 0),
             9);

    /* 8. vpalignr + vpinsrd + vpextrd */
    static const uint8_t code_vpalignr_vpinsrd_vpextrd[] = {
        0xc5, 0xfa, 0x6f, 0x07, 0xc5, 0xfa, 0x6f, 0x0e,
        0xc4, 0xe3, 0x79, 0x0f, 0xd1, 0x04,
        0xc4, 0xe3, 0x69, 0x22, 0xd2, 0x01,
        0xc4, 0xe3, 0x79, 0x16, 0xd0, 0x01, 0xc3
    };
    CHECK_EQ("vpalignr_vpinsrd_vpextrd",
             guest_cpu_call((uintptr_t)code_vpalignr_vpinsrd_vpextrd, (uintptr_t)in_d, (uintptr_t)out_d, 0x12345678, 0, 0),
             0x12345678);

    /* 9. vcvtdq2ps + vroundps + F16C vcvtps2ph + vcvtph2ps + vcvttps2dq */
    static const uint8_t code_vround_vcvt_f16c[] = {
        0xc5, 0xf8, 0x5b, 0x07, 0xc4, 0xe3, 0x79, 0x08, 0xc0, 0x01,
        0xc4, 0xe3, 0x79, 0x1d, 0xc1, 0x00, 0xc4, 0xe2, 0x79, 0x13, 0xd1,
        0xc5, 0xfa, 0x5b, 0xd2, 0xc5, 0xfa, 0x7f, 0x16, 0xc3
    };
    int32_t f16_in[4]  = {1, -2, 16, 100};
    int32_t f16_out[4] = {0};
    guest_cpu_call((uintptr_t)code_vround_vcvt_f16c, (uintptr_t)f16_in, (uintptr_t)f16_out, 0, 0, 0);
    CHECK_EQ("f16c_roundtrip_0", f16_out[0], 1);
    CHECK_EQ("f16c_roundtrip_1", f16_out[1], -2);
    CHECK_EQ("f16c_roundtrip_2", f16_out[2], 16);
    CHECK_EQ("f16c_roundtrip_3", f16_out[3], 100);

    return 0;
}


static int test_regressions_and_x87(void) {
    /* 1. LEA with unpinned base (r15) + pinned index aliasing destination (rax):
     *    mov r15, rdi; mov rax, rsi; lea rax, [r15 + rax*1 - 8]; ret */
    static const uint8_t code_lea_sib[] = {
        0x49, 0x89, 0xff, 0x48, 0x89, 0xf0, 0x49, 0x8d, 0x44, 0x07, 0xf8, 0xc3
    };
    CHECK_EQ("lea_unpinned_base_aliased_index",
             guest_cpu_call((uintptr_t)code_lea_sib, 0x8c0001c038ULL, 0x200ULL, 0, 0, 0),
             0x8c0001c230ULL);

    /* 2. PUSH RSP stores original pre-decrement RSP:
     *    mov rax, rsp; push rsp; pop rcx; sub rax, rcx; ret -> 0 */
    static const uint8_t code_push_rsp[] = {
        0x48, 0x89, 0xe0, 0x54, 0x59, 0x48, 0x29, 0xc8, 0xc3
    };
    CHECK_EQ("push_rsp_pre_decrement",
             guest_cpu_call((uintptr_t)code_push_rsp, 0, 0, 0, 0, 0),
             0);

    /* 3. x87 FPU 32-bit fld -> 80-bit fstp tbyte -> fld tbyte -> fld1 -> faddp -> fistp qword */
    static const uint8_t code_x87_tbyte[] = {
        0xd9, 0x07, 0xdb, 0x3e, 0xdb, 0x2e, 0xd9, 0xe8, 0xde, 0xc1, 0xdf, 0x3a, 0x48, 0x8b, 0x02, 0xc3
    };
    float f_in = 1000000000.0f;
    uint8_t tbyte_buf[16] = {0};
    int64_t i64_out = 0;
    CHECK_EQ("x87_fld_tbyte_faddp_fistp",
             guest_cpu_call((uintptr_t)code_x87_tbyte, (uintptr_t)&f_in, (uintptr_t)tbyte_buf, (uintptr_t)&i64_out, 0, 0),
             1000000001ULL);

    /* 4. x87 FPU 64-bit integer exact roundtrip through 80-bit tbyte (>53 bits precision!) */
    static const uint8_t code_x87_i64[] = {
        0xdf, 0x2f, 0xdb, 0x3e, 0xdb, 0x2e, 0xdf, 0x3a, 0x48, 0x8b, 0x02, 0xc3
    };
    int64_t big_in = 0x123456789ABCDEF1LL;
    int64_t big_out = 0;
    CHECK_EQ("x87_i64_tbyte_exact_roundtrip",
             guest_cpu_call((uintptr_t)code_x87_i64, (uintptr_t)&big_in, (uintptr_t)tbyte_buf, (uintptr_t)&big_out, 0, 0),
             (uint64_t)big_in);

    /* 5. x87 FPU fcomip sets RFLAGS CF/ZF/PF: fld [rdi]; fld [rsi]; fcomip st0, st1; fstp st0; setb al */
    static const uint8_t code_x87_fcomi[] = {
        0xdd, 0x07, 0xdd, 0x06, 0xdf, 0xf1, 0xdd, 0xd8, 0x0f, 0x92, 0xc0, 0x0f, 0xb6, 0xc0, 0xc3
    };
    double da = 10.5, db = 3.25;
    CHECK_EQ("x87_fcomip_less_true",
             guest_cpu_call((uintptr_t)code_x87_fcomi, (uintptr_t)&da, (uintptr_t)&db, 0, 0, 0),
             1);
    CHECK_EQ("x87_fcomip_less_false",
             guest_cpu_call((uintptr_t)code_x87_fcomi, (uintptr_t)&db, (uintptr_t)&da, 0, 0, 0),
             0);


    /* 6. FIPS-197 AES-128 full 10-round encrypt + decrypt (vaeskeygenassist, vaesimc, vaesenc/last, vaesdec/last) */
    static const uint8_t code_aes128[] = {
        0xc5, 0xfa, 0x6f, 0x07, 0xc5, 0x7a, 0x6f, 0x06, 0xc5, 0x39, 0xef, 0xc0, 0xc5, 0xfa, 0x7f, 0x44, 0x24, 0xf0,
        0xc4, 0xe3, 0x79, 0xdf, 0xc8, 0x01, 0xc5, 0xf9, 0x70, 0xc9, 0xff, 0xc5, 0xe9, 0x73, 0xf8, 0x04, 0xc5, 0xf9, 0xef, 0xc2, 0xc5, 0xe9, 0x73, 0xf8, 0x04, 0xc5, 0xf9, 0xef, 0xc2, 0xc5, 0xe9, 0x73, 0xf8, 0x04, 0xc5, 0xf9, 0xef, 0xc2, 0xc5, 0xf9, 0xef, 0xc1, 0xc5, 0xfa, 0x7f, 0x44, 0x24, 0xe0, 0xc4, 0x62, 0x39, 0xdc, 0xc0,
        0xc4, 0xe3, 0x79, 0xdf, 0xc8, 0x02, 0xc5, 0xf9, 0x70, 0xc9, 0xff, 0xc5, 0xe9, 0x73, 0xf8, 0x04, 0xc5, 0xf9, 0xef, 0xc2, 0xc5, 0xe9, 0x73, 0xf8, 0x04, 0xc5, 0xf9, 0xef, 0xc2, 0xc5, 0xe9, 0x73, 0xf8, 0x04, 0xc5, 0xf9, 0xef, 0xc2, 0xc5, 0xf9, 0xef, 0xc1, 0xc5, 0xfa, 0x7f, 0x44, 0x24, 0xd0, 0xc4, 0x62, 0x39, 0xdc, 0xc0,
        0xc4, 0xe3, 0x79, 0xdf, 0xc8, 0x04, 0xc5, 0xf9, 0x70, 0xc9, 0xff, 0xc5, 0xe9, 0x73, 0xf8, 0x04, 0xc5, 0xf9, 0xef, 0xc2, 0xc5, 0xe9, 0x73, 0xf8, 0x04, 0xc5, 0xf9, 0xef, 0xc2, 0xc5, 0xe9, 0x73, 0xf8, 0x04, 0xc5, 0xf9, 0xef, 0xc2, 0xc5, 0xf9, 0xef, 0xc1, 0xc5, 0xfa, 0x7f, 0x44, 0x24, 0xc0, 0xc4, 0x62, 0x39, 0xdc, 0xc0,
        0xc4, 0xe3, 0x79, 0xdf, 0xc8, 0x08, 0xc5, 0xf9, 0x70, 0xc9, 0xff, 0xc5, 0xe9, 0x73, 0xf8, 0x04, 0xc5, 0xf9, 0xef, 0xc2, 0xc5, 0xe9, 0x73, 0xf8, 0x04, 0xc5, 0xf9, 0xef, 0xc2, 0xc5, 0xe9, 0x73, 0xf8, 0x04, 0xc5, 0xf9, 0xef, 0xc2, 0xc5, 0xf9, 0xef, 0xc1, 0xc5, 0xfa, 0x7f, 0x44, 0x24, 0xb0, 0xc4, 0x62, 0x39, 0xdc, 0xc0,
        0xc4, 0xe3, 0x79, 0xdf, 0xc8, 0x10, 0xc5, 0xf9, 0x70, 0xc9, 0xff, 0xc5, 0xe9, 0x73, 0xf8, 0x04, 0xc5, 0xf9, 0xef, 0xc2, 0xc5, 0xe9, 0x73, 0xf8, 0x04, 0xc5, 0xf9, 0xef, 0xc2, 0xc5, 0xe9, 0x73, 0xf8, 0x04, 0xc5, 0xf9, 0xef, 0xc2, 0xc5, 0xf9, 0xef, 0xc1, 0xc5, 0xfa, 0x7f, 0x44, 0x24, 0xa0, 0xc4, 0x62, 0x39, 0xdc, 0xc0,
        0xc4, 0xe3, 0x79, 0xdf, 0xc8, 0x20, 0xc5, 0xf9, 0x70, 0xc9, 0xff, 0xc5, 0xe9, 0x73, 0xf8, 0x04, 0xc5, 0xf9, 0xef, 0xc2, 0xc5, 0xe9, 0x73, 0xf8, 0x04, 0xc5, 0xf9, 0xef, 0xc2, 0xc5, 0xe9, 0x73, 0xf8, 0x04, 0xc5, 0xf9, 0xef, 0xc2, 0xc5, 0xf9, 0xef, 0xc1, 0xc5, 0xfa, 0x7f, 0x44, 0x24, 0x90, 0xc4, 0x62, 0x39, 0xdc, 0xc0,
        0xc4, 0xe3, 0x79, 0xdf, 0xc8, 0x40, 0xc5, 0xf9, 0x70, 0xc9, 0xff, 0xc5, 0xe9, 0x73, 0xf8, 0x04, 0xc5, 0xf9, 0xef, 0xc2, 0xc5, 0xe9, 0x73, 0xf8, 0x04, 0xc5, 0xf9, 0xef, 0xc2, 0xc5, 0xe9, 0x73, 0xf8, 0x04, 0xc5, 0xf9, 0xef, 0xc2, 0xc5, 0xf9, 0xef, 0xc1, 0xc5, 0xfa, 0x7f, 0x44, 0x24, 0x80, 0xc4, 0x62, 0x39, 0xdc, 0xc0,
        0xc4, 0xe3, 0x79, 0xdf, 0xc8, 0x80, 0xc5, 0xf9, 0x70, 0xc9, 0xff, 0xc5, 0xe9, 0x73, 0xf8, 0x04, 0xc5, 0xf9, 0xef, 0xc2, 0xc5, 0xe9, 0x73, 0xf8, 0x04, 0xc5, 0xf9, 0xef, 0xc2, 0xc5, 0xe9, 0x73, 0xf8, 0x04, 0xc5, 0xf9, 0xef, 0xc2, 0xc5, 0xf9, 0xef, 0xc1, 0xc5, 0xfa, 0x7f, 0x84, 0x24, 0x70, 0xff, 0xff, 0xff, 0xc4, 0x62, 0x39, 0xdc, 0xc0,
        0xc4, 0xe3, 0x79, 0xdf, 0xc8, 0x1b, 0xc5, 0xf9, 0x70, 0xc9, 0xff, 0xc5, 0xe9, 0x73, 0xf8, 0x04, 0xc5, 0xf9, 0xef, 0xc2, 0xc5, 0xe9, 0x73, 0xf8, 0x04, 0xc5, 0xf9, 0xef, 0xc2, 0xc5, 0xe9, 0x73, 0xf8, 0x04, 0xc5, 0xf9, 0xef, 0xc2, 0xc5, 0xf9, 0xef, 0xc1, 0xc5, 0xfa, 0x7f, 0x84, 0x24, 0x60, 0xff, 0xff, 0xff, 0xc4, 0x62, 0x39, 0xdc, 0xc0,
        0xc4, 0xe3, 0x79, 0xdf, 0xc8, 0x36, 0xc5, 0xf9, 0x70, 0xc9, 0xff, 0xc5, 0xe9, 0x73, 0xf8, 0x04, 0xc5, 0xf9, 0xef, 0xc2, 0xc5, 0xe9, 0x73, 0xf8, 0x04, 0xc5, 0xf9, 0xef, 0xc2, 0xc5, 0xe9, 0x73, 0xf8, 0x04, 0xc5, 0xf9, 0xef, 0xc2, 0xc5, 0xf9, 0xef, 0xc1, 0xc5, 0xfa, 0x7f, 0x84, 0x24, 0x50, 0xff, 0xff, 0xff, 0xc4, 0x62, 0x39, 0xdd, 0xc0,
        0xc5, 0x7a, 0x7f, 0x02, 0xc5, 0x39, 0xef, 0xc0,
        0xc5, 0xfa, 0x6f, 0x8c, 0x24, 0x60, 0xff, 0xff, 0xff, 0xc4, 0xe2, 0x79, 0xdb, 0xc9, 0xc4, 0x62, 0x39, 0xde, 0xc1,
        0xc5, 0xfa, 0x6f, 0x8c, 0x24, 0x70, 0xff, 0xff, 0xff, 0xc4, 0xe2, 0x79, 0xdb, 0xc9, 0xc4, 0x62, 0x39, 0xde, 0xc1,
        0xc5, 0xfa, 0x6f, 0x4c, 0x24, 0x80, 0xc4, 0xe2, 0x79, 0xdb, 0xc9, 0xc4, 0x62, 0x39, 0xde, 0xc1,
        0xc5, 0xfa, 0x6f, 0x4c, 0x24, 0x90, 0xc4, 0xe2, 0x79, 0xdb, 0xc9, 0xc4, 0x62, 0x39, 0xde, 0xc1,
        0xc5, 0xfa, 0x6f, 0x4c, 0x24, 0xa0, 0xc4, 0xe2, 0x79, 0xdb, 0xc9, 0xc4, 0x62, 0x39, 0xde, 0xc1,
        0xc5, 0xfa, 0x6f, 0x4c, 0x24, 0xb0, 0xc4, 0xe2, 0x79, 0xdb, 0xc9, 0xc4, 0x62, 0x39, 0xde, 0xc1,
        0xc5, 0xfa, 0x6f, 0x4c, 0x24, 0xc0, 0xc4, 0xe2, 0x79, 0xdb, 0xc9, 0xc4, 0x62, 0x39, 0xde, 0xc1,
        0xc5, 0xfa, 0x6f, 0x4c, 0x24, 0xd0, 0xc4, 0xe2, 0x79, 0xdb, 0xc9, 0xc4, 0x62, 0x39, 0xde, 0xc1,
        0xc5, 0xfa, 0x6f, 0x4c, 0x24, 0xe0, 0xc4, 0xe2, 0x79, 0xdb, 0xc9, 0xc4, 0x62, 0x39, 0xde, 0xc1,
        0xc5, 0xfa, 0x6f, 0x4c, 0x24, 0xf0, 0xc4, 0x62, 0x39, 0xdf, 0xc1, 0xc5, 0x7a, 0x7f, 0x01, 0xc3
    };
    static const uint8_t aes_key[16] = {0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0a,0x0b,0x0c,0x0d,0x0e,0x0f};
    static const uint8_t aes_pt[16]  = {0x00,0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88,0x99,0xaa,0xbb,0xcc,0xdd,0xee,0xff};
    static const uint8_t aes_exp[16] = {0x69,0xc4,0xe0,0xd8,0x6a,0x7b,0x04,0x30,0xd8,0xcd,0xb7,0x80,0x70,0xb4,0xc5,0x5a};
    uint8_t aes_ct[16] = {0}, aes_dec[16] = {0};
    guest_cpu_call((uintptr_t)code_aes128, (uintptr_t)aes_key, (uintptr_t)aes_pt, (uintptr_t)aes_ct, (uintptr_t)aes_dec, 0);
    CHECK_EQ("fips197_aes128_encrypt", memcmp(aes_ct, aes_exp, 16), 0);
    CHECK_EQ("fips197_aes128_decrypt", memcmp(aes_dec, aes_pt, 16), 0);

    /* 7. VPCLMULQDQ carry-less multiply (0x03 * 0x05 = 0x0f in GF(2)[x]: (x+1)*(x^2+1) = x^3+x^2+x+1 = 0x0f) */
    static const uint8_t code_pclmul[] = {
        0xc5, 0xfa, 0x6f, 0x07, 0xc5, 0xfa, 0x6f, 0x0e, 0xc4, 0xe3, 0x79, 0x44, 0xd1, 0x11, 0xc5, 0xfa, 0x7f, 0x12, 0xc3
    };
    uint64_t pm_a[2] = {0, 0x8000000000000003ULL}, pm_b[2] = {0, 0x8000000000000005ULL}, pm_out[2] = {0, 0};
    guest_cpu_call((uintptr_t)code_pclmul, (uintptr_t)pm_a, (uintptr_t)pm_b, (uintptr_t)pm_out, 0, 0);
    CHECK_EQ("vpclmulqdq_lo", pm_out[0], 0x000000000000000FULL);
    CHECK_EQ("vpclmulqdq_hi", pm_out[1], 0x4000000000000003ULL);

    return 0;
}


/* ---- Test 10: Cross-block RFLAGS liveness & direct-branch back-patching ----
 * Fused CMP+Jcc edges and fallthrough/JMP exits only materialize RFLAGS when the successor can
 * read it; these sequences pin down both the "successor reads flags" and "successor kills flags"
 * cases, and re-run each one so the second pass goes through back-patched direct branches. */
static int test_cross_block_flags(void) {
    static const uint8_t code[] = {
        /* t1 (0x00): cmp rdi,rsi ; je t1eq ; setb al ; movzx eax,al ; ret
         * t1eq (0x0c): setb al ; movzx eax,al ; add eax,2 ; ret  => CF must survive both fused edges */
        /* 0x00 */ 0x48, 0x39, 0xf7,
        /* 0x03 */ 0x74, 0x07,
        /* 0x05 */ 0x0f, 0x92, 0xc0,
        /* 0x08 */ 0x0f, 0xb6, 0xc0,
        /* 0x0b */ 0xc3,
        /* 0x0c */ 0x0f, 0x92, 0xc0,
        /* 0x0f */ 0x0f, 0xb6, 0xc0,
        /* 0x12 */ 0x83, 0xc0, 0x02,
        /* 0x15 */ 0xc3,
        /* t2 (0x16): mov rax,rdi ; add rax,rsi ; jmp t2b
         * t2b (0x1e): mov edx,0 ; adc rdx,0 ; shl rdx,32 ; or rax,rdx ; ret  => CF live across JMP */
        /* 0x16 */ 0x48, 0x89, 0xf8,
        /* 0x19 */ 0x48, 0x01, 0xf0,
        /* 0x1c */ 0xeb, 0x00,
        /* 0x1e */ 0xba, 0x00, 0x00, 0x00, 0x00,
        /* 0x23 */ 0x48, 0x83, 0xd2, 0x00,
        /* 0x27 */ 0x48, 0xc1, 0xe2, 0x20,
        /* 0x2b */ 0x48, 0x09, 0xd0,
        /* 0x2e */ 0xc3,
        /* t3 (0x2f): xor eax,eax ; cmp rdi,rsi ; jae t3b ; mov eax,1
         * t3b (0x3b): cmp rdi,5 ; sete cl ; movzx ecx,cl ; shl ecx,4 ; or eax,ecx ; ret
         * => both successors overwrite flags first (elided materialization) */
        /* 0x2f */ 0x31, 0xc0,
        /* 0x31 */ 0x48, 0x39, 0xf7,
        /* 0x34 */ 0x73, 0x05,
        /* 0x36 */ 0xb8, 0x01, 0x00, 0x00, 0x00,
        /* 0x3b */ 0x48, 0x83, 0xff, 0x05,
        /* 0x3f */ 0x0f, 0x94, 0xc1,
        /* 0x42 */ 0x0f, 0xb6, 0xc9,
        /* 0x45 */ 0xc1, 0xe1, 0x04,
        /* 0x48 */ 0x09, 0xc8,
        /* 0x4a */ 0xc3,
    };
    for (int pass = 0; pass < 2; ++pass) {
        CHECK_EQ("xflags_je_fallthrough_reads_cf_lt", guest_cpu_call((uintptr_t)code, 1, 2, 0, 0, 0), 1);
        CHECK_EQ("xflags_je_fallthrough_reads_cf_gt", guest_cpu_call((uintptr_t)code, 3, 2, 0, 0, 0), 0);
        CHECK_EQ("xflags_je_taken_reads_cf",          guest_cpu_call((uintptr_t)code, 7, 7, 0, 0, 0), 2);
        CHECK_EQ("xflags_jmp_adc_carry",   guest_cpu_call((uintptr_t)(code + 0x16), UINT64_MAX, 2, 0, 0, 0),
                 UINT64_C(0x0000000100000001));
        CHECK_EQ("xflags_jmp_adc_nocarry", guest_cpu_call((uintptr_t)(code + 0x16), 40, 2, 0, 0, 0), 42);
        CHECK_EQ("xflags_killed_lt_eq5",   guest_cpu_call((uintptr_t)(code + 0x2f), 5, 9, 0, 0, 0), 0x11);
        CHECK_EQ("xflags_killed_ge_ne5",   guest_cpu_call((uintptr_t)(code + 0x2f), 9, 5, 0, 0, 0), 0x00);
        CHECK_EQ("xflags_killed_ge_eq5",   guest_cpu_call((uintptr_t)(code + 0x2f), 5, 5, 0, 0, 0), 0x10);
    }
    return 0;
}


/* ---- Test 11: Native ARM64 NEON lowering for 256-bit AVX & FMOD hot SIMD ops ---- */
static int test_avx_fmod_neon_inline(void) {
    /* 1. 256-bit AVX: vmovups, vmovshdup, vmovsldup, vaddps, vpermilps, vblendps, vdpps, vrcpps */
    static const uint8_t code_fmod_avx256[] = {
        0xc5, 0xfc, 0x10, 0x07, 0xc5, 0xfc, 0x10, 0x0e, 0xc5, 0xfe, 0x16, 0xd0, 0xc5, 0xfe, 0x12, 0xd9,
        0xc5, 0xec, 0x58, 0xd3, 0xc5, 0xfc, 0x11, 0x12, 0xc4, 0xe3, 0x7d, 0x04, 0xe0, 0x39, 0xc4, 0xe3,
        0x5d, 0x0c, 0xe1, 0xa5, 0xc5, 0xfc, 0x11, 0x62, 0x20, 0xc4, 0xe3, 0x7d, 0x40, 0xe9, 0x75, 0xc5,
        0xfc, 0x11, 0x6a, 0x40, 0xc5, 0xfc, 0x53, 0xf0, 0xc5, 0xfc, 0x11, 0x72, 0x60, 0xc3
    };
    const float a[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    const float b[8] = { 10, 20, 30, 40, 50, 60, 70, 80 };
    float out[32] = {0};
    guest_cpu_call((uintptr_t)code_fmod_avx256, (uintptr_t)a, (uintptr_t)b, (uintptr_t)out, 0, 0);
    /* vmovshdup(a) + vmovsldup(b) */
    const float exp_dup[8] = { 12, 12, 34, 34, 56, 56, 78, 78 };
    for (int i = 0; i < 8; ++i) CHECK_EQ("avx256_dup_add", (int)out[i], (int)exp_dup[i]);
    /* vpermilps(a, 0x39) blended with b via 0xA5 */
    const float exp_blend[8] = { 10, 3, 30, 1, 6, 60, 8, 80 };
    for (int i = 0; i < 8; ++i) CHECK_EQ("avx256_permil_blend", (int)out[8 + i], (int)exp_blend[i]);
    /* vdpps(a, b, 0x75): lo=140 at lanes 0,2; hi=1100 at lanes 4,6 */
    const float exp_dp[8] = { 140, 0, 140, 0, 1100, 0, 1100, 0 };
    for (int i = 0; i < 8; ++i) CHECK_EQ("avx256_dpps", (int)out[16 + i], (int)exp_dp[i]);
    /* vrcpps(a): lane 0=1.0, lane 1=0.5, lane 3=0.25, lane 7=0.125 */
    CHECK_EQ("avx256_rcpps_0", (int)(out[24] * 1000.0f), 1000);
    CHECK_EQ("avx256_rcpps_1", (int)(out[25] * 1000.0f), 500);
    CHECK_EQ("avx256_rcpps_3", (int)(out[27] * 1000.0f), 250);
    CHECK_EQ("avx256_rcpps_7", (int)(out[31] * 1000.0f), 125);

    /* 2. vinsertps (reg + mem + zmask), vextractps, vpinsrb/w/q, vpextrb/w/q, movddup m64, vbroadcastss, vextractf128 */
    static const uint8_t code_insert_pinsr[] = {
        0x0f, 0x10, 0x07, 0x0f, 0x10, 0x4f, 0x10, 0xc4, 0xe3, 0x79, 0x21, 0xd1, 0x94, 0xc4, 0xe3, 0x69,
        0x21, 0x57, 0x1c, 0x30, 0xc5, 0xf8, 0x11, 0x16, 0xc4, 0xe3, 0x79, 0x17, 0xd0, 0x01, 0x89, 0x46,
        0x10, 0xb8, 0xab, 0x00, 0x00, 0x00, 0xc4, 0xe3, 0x69, 0x20, 0xd8, 0x05, 0xc4, 0xe3, 0x79, 0x14,
        0xd9, 0x05, 0x89, 0x4e, 0x14, 0xb8, 0xef, 0xbe, 0x00, 0x00, 0xc5, 0xe1, 0xc4, 0xd8, 0x06, 0xc5,
        0xf9, 0xc5, 0xcb, 0x06, 0x89, 0x4e, 0x18, 0x48, 0xb8, 0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22,
        0x11, 0xc4, 0xe3, 0xe1, 0x22, 0xd8, 0x01, 0xc4, 0xe3, 0xf9, 0x16, 0xd9, 0x01, 0x48, 0x89, 0x4e,
        0x20, 0xf2, 0x0f, 0x12, 0x27, 0x0f, 0x11, 0x66, 0x30, 0xc4, 0xe2, 0x7d, 0x18, 0x6f, 0x0c, 0xc4,
        0xe3, 0x7d, 0x19, 0x6e, 0x40, 0x01, 0xc3
    };
    const float in2[8] = { 1.0f, 2.0f, 3.0f, 4.0f, 10.0f, 20.0f, 30.0f, 40.0f };
    uint8_t out2[96] = {0};
    guest_cpu_call((uintptr_t)code_insert_pinsr, (uintptr_t)in2, (uintptr_t)out2, 0, 0, 0);
    float f2[4]; memcpy(f2, out2, 16);
    CHECK_EQ("vinsertps_l0", (int)f2[0], 1);
    CHECK_EQ("vinsertps_l1", (int)f2[1], 30);
    CHECK_EQ("vinsertps_l2_zero", (int)f2[2], 0);
    CHECK_EQ("vinsertps_l3_mem", (int)f2[3], 40);
    uint32_t ext_bits = 0, pb = 0, pw = 0; uint64_t pq = 0;
    memcpy(&ext_bits, out2 + 16, 4);
    memcpy(&pb, out2 + 20, 4);
    memcpy(&pw, out2 + 24, 4);
    memcpy(&pq, out2 + 32, 8);
    float ext_f = 0; memcpy(&ext_f, &ext_bits, 4);
    CHECK_EQ("vextractps_l1", (int)ext_f, 30);
    CHECK_EQ("vpinsrb_vpextrb", pb, 0xABu);
    CHECK_EQ("vpinsrw_vpextrw", pw, 0xBEEFu);
    CHECK_EQ("vpinsrq_vpextrq", pq, UINT64_C(0x1122334455667788));
    float ddup[4]; memcpy(ddup, out2 + 48, 16);
    CHECK_EQ("movddup_m64_l2", (int)ddup[2], 1);
    CHECK_EQ("movddup_m64_l3", (int)ddup[3], 2);
    float bcast[4]; memcpy(bcast, out2 + 64, 16);
    CHECK_EQ("vbroadcastss_hi_l0", (int)bcast[0], 4);
    CHECK_EQ("vbroadcastss_hi_l3", (int)bcast[3], 4);

    /* 3. blendvps (implicit xmm0), unpcklps, movhlps, pshufb (0x13/0x81), psrad (4 & 40), vcmpps (with NaN) */
    static const uint8_t code_blend_cmp_shift[] = {
        0x0f, 0x10, 0x07, 0x0f, 0x10, 0x4f, 0x10, 0x0f, 0x10, 0x57, 0x20, 0x66, 0x0f, 0x38, 0x14, 0xca,
        0x0f, 0x11, 0x0e, 0x0f, 0x10, 0x5f, 0x10, 0x0f, 0x10, 0x67, 0x20, 0x0f, 0x14, 0xdc, 0x0f, 0x11,
        0x5e, 0x10, 0x0f, 0x10, 0x5f, 0x10, 0x0f, 0x12, 0xdc, 0x0f, 0x11, 0x5e, 0x20, 0xf3, 0x0f, 0x6f,
        0x6f, 0x30, 0xf3, 0x0f, 0x6f, 0x77, 0x40, 0x66, 0x0f, 0x38, 0x00, 0xee, 0xf3, 0x0f, 0x7f, 0x6e,
        0x30, 0xf3, 0x0f, 0x6f, 0x7f, 0x50, 0x66, 0x0f, 0x72, 0xe7, 0x04, 0xf3, 0x0f, 0x7f, 0x7e, 0x40,
        0xf3, 0x0f, 0x6f, 0x7f, 0x50, 0x66, 0x0f, 0x72, 0xe7, 0x28, 0xf3, 0x0f, 0x7f, 0x7e, 0x50, 0xc5,
        0xf8, 0x10, 0x4f, 0x60, 0xc5, 0xf8, 0x10, 0x57, 0x70, 0xc5, 0xf0, 0xc2, 0xda, 0x01, 0xc5, 0xf8,
        0x11, 0x5e, 0x60, 0xc5, 0xf0, 0xc2, 0xda, 0x05, 0xc5, 0xf8, 0x11, 0x5e, 0x70, 0xc5, 0xf0, 0xc2,
        0xda, 0x03, 0xc5, 0xf8, 0x11, 0x9e, 0x80, 0x00, 0x00, 0x00, 0xc5, 0xf0, 0xc2, 0xda, 0x0c, 0xc5,
        0xf8, 0x11, 0x9e, 0x90, 0x00, 0x00, 0x00, 0xc3
    };
    uint8_t in3[128] = {0}, out3[160] = {0};
    const float mask3[4] = { -1.0f, 1.0f, -0.0f, 2.0f };
    const float va3[4] = { 1.0f, 2.0f, 3.0f, 4.0f };
    const float vb3[4] = { 10.0f, 20.0f, 30.0f, 40.0f };
    memcpy(in3 + 0, mask3, 16);
    memcpy(in3 + 16, va3, 16);
    memcpy(in3 + 32, vb3, 16);
    for (int i = 0; i < 16; ++i) in3[48 + i] = (uint8_t)(0x10 + i);
    const uint8_t ctrl3[16] = { 0x13, 0x81, 0x7F, 0x00, 0x80, 0x25, 0x01, 0xFF, 0, 1, 2, 3, 4, 5, 6, 7 };
    memcpy(in3 + 64, ctrl3, 16);
    const int32_t s3[4] = { -16, 32, -1, 0x7FFFFFFF };
    memcpy(in3 + 80, s3, 16);
    const float ca3[4] = { 1.0f, 2.0f, 0.0f / 0.0f, 4.0f };
    const float cb3[4] = { 2.0f, 2.0f, 1.0f, 3.0f };
    memcpy(in3 + 96, ca3, 16);
    memcpy(in3 + 112, cb3, 16);
    guest_cpu_call((uintptr_t)code_blend_cmp_shift, (uintptr_t)in3, (uintptr_t)out3, 0, 0, 0);
    float r_bv[4], r_ul[4], r_hl[4];
    memcpy(r_bv, out3 + 0, 16);
    memcpy(r_ul, out3 + 16, 16);
    memcpy(r_hl, out3 + 32, 16);
    CHECK_EQ("blendvps_l0", (int)r_bv[0], 10);
    CHECK_EQ("blendvps_l1", (int)r_bv[1], 2);
    CHECK_EQ("blendvps_l2_negzero", (int)r_bv[2], 30);
    CHECK_EQ("blendvps_l3", (int)r_bv[3], 4);
    CHECK_EQ("unpcklps_l1", (int)r_ul[1], 10);
    CHECK_EQ("unpcklps_l3", (int)r_ul[3], 20);
    CHECK_EQ("movhlps_l0", (int)r_hl[0], 30);
    CHECK_EQ("movhlps_l2", (int)r_hl[2], 3);
    CHECK_EQ("pshufb_hi_bits_masked", out3[48 + 0], 0x13u);
    CHECK_EQ("pshufb_bit7_zero",      out3[48 + 1], 0x00u);
    CHECK_EQ("pshufb_0x7f_idx15",     out3[48 + 2], 0x1Fu);
    int32_t r_s4[4], r_s40[4];
    memcpy(r_s4, out3 + 64, 16);
    memcpy(r_s40, out3 + 80, 16);
    CHECK_EQ("psrad4_neg", r_s4[0], -1);
    CHECK_EQ("psrad4_pos", r_s4[1], 2);
    CHECK_EQ("psrad40_neg", r_s40[0], -1);
    CHECK_EQ("psrad40_pos", r_s40[1], 0);
    uint32_t c_lt[4], c_nlt[4], c_un[4], c_neqo[4];
    memcpy(c_lt,   out3 + 96,  16);
    memcpy(c_nlt,  out3 + 112, 16);
    memcpy(c_un,   out3 + 128, 16);
    memcpy(c_neqo, out3 + 144, 16);
    CHECK_EQ("vcmpps_lt_0", c_lt[0], 0xFFFFFFFFu);
    CHECK_EQ("vcmpps_lt_nan", c_lt[2], 0u);
    CHECK_EQ("vcmpps_nlt_nan", c_nlt[2], 0xFFFFFFFFu);
    CHECK_EQ("vcmpps_unord_nan", c_un[2], 0xFFFFFFFFu);
    CHECK_EQ("vcmpps_unord_ord", c_un[0], 0u);
    CHECK_EQ("vcmpps_neq_oq_nan", c_neqo[2], 0u);
    CHECK_EQ("vcmpps_neq_oq_gt",  c_neqo[3], 0xFFFFFFFFu);
    return 0;
}

static void test_pre_hook_clamp_cb(GuestCpuState *cpu, void *user_data) {
    int *calls = (int *)user_data;
    (*calls)++;
    int32_t *slot = (int32_t *)(uintptr_t)cpu->gpr[GUEST_RDI];
    if (*slot >= 100) *slot = 0;
    cpu->gpr[GUEST_RSI] = cpu->gpr[GUEST_RSI] + 7;
}

static int test_pre_hooks(void) {
    /* Guest function: mov eax, [rdi]; add rax, rsi; ret */
    static const uint8_t fn_code[] = {
        0x8b, 0x07,             /* mov eax, [rdi] */
        0x48, 0x01, 0xf0,       /* add rax, rsi */
        0xc3                    /* ret */
    };
    /* Fallthrough wrapper: nop; nop; mov eax, [rdi]; add rax, rsi; ret
     * Hook installed at offset +2 to verify block boundary splitting! */
    static const uint8_t fallthrough_code[] = {
        0x90, 0x90,             /* nop; nop */
        0x8b, 0x07,             /* mov eax, [rdi]  <-- hooked RIP */
        0x48, 0x01, 0xf0,       /* add rax, rsi */
        0xc3                    /* ret */
    };

    int calls1 = 0, calls2 = 0;
    CHECK_EQ("pre_hook_register_1",
             guest_cpu_add_pre_hook((uintptr_t)fn_code, test_pre_hook_clamp_cb, &calls1), 0);
    CHECK_EQ("pre_hook_register_2",
             guest_cpu_add_pre_hook((uintptr_t)(fallthrough_code + 2), test_pre_hook_clamp_cb, &calls2), 0);

    int32_t val = 184; /* out-of-bounds, should clamp to 0 */
    CHECK_EQ("pre_hook_clamps_mem_and_gpr",
             guest_cpu_call((uintptr_t)fn_code, (uintptr_t)&val, 10, 0, 0, 0), 17);
    CHECK_EQ("pre_hook_mem_clamped", val, 0);
    CHECK_EQ("pre_hook_calls1", calls1, 1);

    int32_t val_ok = 42; /* in-bounds, stays 42 */
    CHECK_EQ("pre_hook_preserves_in_bounds",
             guest_cpu_call((uintptr_t)fn_code, (uintptr_t)&val_ok, 10, 0, 0, 0), 59);
    CHECK_EQ("pre_hook_calls1_second", calls1, 2);

    int32_t val_ft = 129; /* fallthrough into hooked instruction at +2 */
    CHECK_EQ("pre_hook_fallthrough_split",
             guest_cpu_call((uintptr_t)fallthrough_code, (uintptr_t)&val_ft, 3, 0, 0, 0), 10);
    CHECK_EQ("pre_hook_fallthrough_clamped", val_ft, 0);
    CHECK_EQ("pre_hook_calls2", calls2, 1);

    return 0;
}

/* ---- Test 13: YMM10..15 upper-128-bit zeroing & ARM64 STP/LDUR immediate bounds ----
 * Regression test for signed 7-bit STP immediate overflow in emit_zero_ymm_upper():
 * YMM10..15 upper halves sit at GuestCpuState+0x210..0x2B0 (+528..+688), exceeding
 * ARM64 STP's [+504] max and previously wrapping negative to clobber host heap memory
 * before GuestCpuState while leaving YMM10..15[16..31] unzeroed. */
static int test_ymm_high_zeroing_and_emit_bounds(void) {
    /* 1. Verify emitter rejects out-of-range STP/LDP/STUR/LDUR offsets via e->overflow. */
    uint8_t scratch[64];
    Arm64Emitter e = { .buf = scratch, .cap = sizeof(scratch), .pos = 0, .overflow = 0 };
    a64_stp_off(&e, A64_XZR, A64_XZR, A64_X19, 504);
    CHECK_EQ("emit_stp_max_valid", e.overflow, 0);
    a64_stp_off(&e, A64_XZR, A64_XZR, A64_X19, -512);
    CHECK_EQ("emit_stp_min_valid", e.overflow, 0);
    a64_stp_off(&e, A64_XZR, A64_XZR, A64_X19, 528); /* YMM10 upper offset 0x210 */
    CHECK_EQ("emit_stp_528_rejected", e.overflow, 1);

    e.pos = 0; e.overflow = 0;
    a64_stp_off(&e, A64_XZR, A64_XZR, A64_X19, -520);
    CHECK_EQ("emit_stp_neg520_rejected", e.overflow, 1);

    e.pos = 0; e.overflow = 0;
    a64_stp_off(&e, A64_XZR, A64_XZR, A64_X19, 12); /* unaligned */
    CHECK_EQ("emit_stp_unaligned_rejected", e.overflow, 1);

    e.pos = 0; e.overflow = 0;
    a64_stur(&e, 8, A64_XZR, A64_X19, 256);
    CHECK_EQ("emit_stur_256_rejected", e.overflow, 1);

    /* 2. Execute 256-bit loads into YMM10..15, then 128-bit VEX loads into XMM10..15,
     *    then store full 256-bit YMM10..15 out and inspect both output and GuestCpuState. */
    static const uint8_t code_ymm_hi[] = {
        /* vmovdqu ymm10..15, [rdi] (fill all 32 bytes of each YMM10..15 with 0xA5) */
        0xc5, 0x7e, 0x6f, 0x17,
        0xc5, 0x7e, 0x6f, 0x1f,
        0xc5, 0x7e, 0x6f, 0x27,
        0xc5, 0x7e, 0x6f, 0x2f,
        0xc5, 0x7e, 0x6f, 0x37,
        0xc5, 0x7e, 0x6f, 0x3f,
        /* vmovdqu xmm10..15, [rsi] (must load low 16B and ZERO upper 16B of YMM10..15!) */
        0xc5, 0x7a, 0x6f, 0x16,
        0xc5, 0x7a, 0x6f, 0x1e,
        0xc5, 0x7a, 0x6f, 0x26,
        0xc5, 0x7a, 0x6f, 0x2e,
        0xc5, 0x7a, 0x6f, 0x36,
        0xc5, 0x7a, 0x6f, 0x3e,
        /* vmovdqu [rdx + 0x00..0x60], ymm10..13; vmovdqu [rcx + 0x00..0x20], ymm14..15 */
        0xc5, 0x7e, 0x7f, 0x52, 0x00,
        0xc5, 0x7e, 0x7f, 0x5a, 0x20,
        0xc5, 0x7e, 0x7f, 0x62, 0x40,
        0xc5, 0x7e, 0x7f, 0x6a, 0x60,
        0xc5, 0x7e, 0x7f, 0x71, 0x00,
        0xc5, 0x7e, 0x7f, 0x79, 0x20,
        0xc3,
    };
    uint8_t fill256[32], lo128[16], out_ymms[6][32];
    memset(fill256, 0xA5, sizeof(fill256));
    for (int i = 0; i < 16; ++i) lo128[i] = (uint8_t)(0x10 + i);
    memset(out_ymms, 0xCC, sizeof(out_ymms));

    guest_cpu_call((uintptr_t)code_ymm_hi, (uintptr_t)fill256, (uintptr_t)lo128,
                   (uintptr_t)out_ymms[0], (uintptr_t)out_ymms[4], 0);

    static const uint8_t zeros16[16] = {0};
    GuestCpuState *cpu = guest_cpu_current();
    for (int r = 0; r < 6; ++r) {
        char label_lo[48], label_hi[48], label_cpu[48];
        snprintf(label_lo, sizeof(label_lo), "ymm%d_lo128_loaded", 10 + r);
        snprintf(label_hi, sizeof(label_hi), "ymm%d_hi128_zeroed_out", 10 + r);
        snprintf(label_cpu, sizeof(label_cpu), "ymm%d_hi128_zeroed_cpu", 10 + r);
        CHECK_EQ(label_lo, memcmp(out_ymms[r], lo128, 16), 0);
        CHECK_EQ(label_hi, memcmp(out_ymms[r] + 16, zeros16, 16), 0);
        CHECK_EQ(label_cpu, memcmp(cpu->ymm[10 + r] + 16, zeros16, 16), 0);
    }
    return 0;
}

/* ---- Test 14: 8/16-bit ALU flags computed inline (shifted ADDS/SUBS/ANDS) ----
 * Each op runs as: mov rax,rdi ; <op> ; pushfq ; pop rdx ; shl rdx,32 ; or rax,rdx ; ret
 * and is checked against an independent C model of the x86 result and CF/PF/AF/ZF/SF/OF. */
enum { NF_ADD, NF_SUB, NF_CMP, NF_AND, NF_OR, NF_XOR, NF_TEST };

static uint64_t narrow_flags_model(int op, unsigned w, uint64_t a, uint64_t b, uint64_t *res_out) {
    const uint64_t mask = (w == 8) ? 0xFFu : 0xFFFFu;
    const uint64_t sign = (w == 8) ? 0x80u : 0x8000u;
    a &= mask;
    b &= mask;
    uint64_t r, f = 0;
    if (op == NF_ADD) {
        r = (a + b) & mask;
        if (a + b > mask) f |= 0x1;
        if (((a ^ r) & (b ^ r) & sign) != 0) f |= 0x800;
        if (((a ^ b ^ r) & 0x10) != 0) f |= 0x10;
    } else if (op == NF_SUB || op == NF_CMP) {
        r = (a - b) & mask;
        if (a < b) f |= 0x1;
        if (((a ^ b) & (a ^ r) & sign) != 0) f |= 0x800;
        if (((a ^ b ^ r) & 0x10) != 0) f |= 0x10;
    } else if (op == NF_AND || op == NF_TEST) {
        r = a & b;
    } else if (op == NF_OR) {
        r = a | b;
    } else {
        r = a ^ b;
    }
    if (r == 0) f |= 0x40;
    if (r & sign) f |= 0x80;
    unsigned bits = (unsigned)(r & 0xFF), ones = 0;
    while (bits) { ones += bits & 1u; bits >>= 1; }
    if ((ones & 1u) == 0) f |= 0x4;
    *res_out = (op == NF_CMP || op == NF_TEST) ? a : r;
    return f;
}

/* Runs `code` for (a, b) and compares its low result bits and flags with the model. For an
 * immediate form, `b` is the immediate (the code ignores RSI). */
static int narrow_flags_case(const uint8_t *code, int op, unsigned w, uint64_t a, uint64_t b,
                             const char *name, int *mismatches) {
    uint64_t want_res;
    const uint64_t want_f = narrow_flags_model(op, w, a, b, &want_res);
    const uint64_t got = guest_cpu_call((uintptr_t)code, a, b, 0, 0, 0);
    const uint64_t mask = (w == 8) ? 0xFFu : 0xFFFFu;
    const uint64_t got_res = got & mask;
    const uint64_t got_f = (got >> 32) & 0x8D5u;
    if (got_res != want_res || got_f != want_f) {
        if (*mismatches < 4) {
            fprintf(stderr, "MISMATCH [%s] a=%#llx b=%#llx: result %#llx flags %#llx, "
                            "expected %#llx flags %#llx\n", name, (unsigned long long)a,
                    (unsigned long long)b, (unsigned long long)got_res,
                    (unsigned long long)got_f, (unsigned long long)want_res,
                    (unsigned long long)want_f);
        }
        ++*mismatches;
    }
    return 0;
}

static int test_narrow_inline_flags(void) {
#define NF_TAIL 0x9c, 0x5a, 0x48, 0xc1, 0xe2, 0x20, 0x48, 0x09, 0xd0, 0xc3
    /* reg, reg forms: <op> al, sil (REX) / <op> ax, si */
    static const uint8_t add8[]  = {0x48, 0x89, 0xf8, 0x40, 0x00, 0xf0, NF_TAIL};
    static const uint8_t sub8[]  = {0x48, 0x89, 0xf8, 0x40, 0x28, 0xf0, NF_TAIL};
    static const uint8_t cmp8[]  = {0x48, 0x89, 0xf8, 0x40, 0x38, 0xf0, NF_TAIL};
    static const uint8_t and8[]  = {0x48, 0x89, 0xf8, 0x40, 0x20, 0xf0, NF_TAIL};
    static const uint8_t or8[]   = {0x48, 0x89, 0xf8, 0x40, 0x08, 0xf0, NF_TAIL};
    static const uint8_t xor8[]  = {0x48, 0x89, 0xf8, 0x40, 0x30, 0xf0, NF_TAIL};
    static const uint8_t test8[] = {0x48, 0x89, 0xf8, 0x40, 0x84, 0xf0, NF_TAIL};
    static const uint8_t add16[]  = {0x48, 0x89, 0xf8, 0x66, 0x01, 0xf0, NF_TAIL};
    static const uint8_t sub16[]  = {0x48, 0x89, 0xf8, 0x66, 0x29, 0xf0, NF_TAIL};
    static const uint8_t cmp16[]  = {0x48, 0x89, 0xf8, 0x66, 0x39, 0xf0, NF_TAIL};
    static const uint8_t and16[]  = {0x48, 0x89, 0xf8, 0x66, 0x21, 0xf0, NF_TAIL};
    static const uint8_t or16[]   = {0x48, 0x89, 0xf8, 0x66, 0x09, 0xf0, NF_TAIL};
    static const uint8_t xor16[]  = {0x48, 0x89, 0xf8, 0x66, 0x31, 0xf0, NF_TAIL};
    static const uint8_t test16[] = {0x48, 0x89, 0xf8, 0x66, 0x85, 0xf0, NF_TAIL};
    /* immediate forms: cmp al,0x80 ; cmp ax,0x8000 ; cmp ax,-1 (imm8 sign-extended) ;
     * test al,0x81 ; sub al,0x7f */
    static const uint8_t cmp8_i80[]   = {0x48, 0x89, 0xf8, 0x3c, 0x80, NF_TAIL};
    static const uint8_t cmp16_i8000[] = {0x48, 0x89, 0xf8, 0x66, 0x3d, 0x00, 0x80, NF_TAIL};
    static const uint8_t cmp16_im1[]  = {0x48, 0x89, 0xf8, 0x66, 0x83, 0xf8, 0xff, NF_TAIL};
    static const uint8_t test8_i81[]  = {0x48, 0x89, 0xf8, 0xa8, 0x81, NF_TAIL};
    static const uint8_t sub8_i7f[]   = {0x48, 0x89, 0xf8, 0x2c, 0x7f, NF_TAIL};
#undef NF_TAIL
    static const struct { const uint8_t *code; int op; const char *name; } ops8[] = {
        {add8, NF_ADD, "add8"}, {sub8, NF_SUB, "sub8"}, {cmp8, NF_CMP, "cmp8"},
        {and8, NF_AND, "and8"}, {or8, NF_OR, "or8"}, {xor8, NF_XOR, "xor8"},
        {test8, NF_TEST, "test8"},
    };
    static const struct { const uint8_t *code; int op; const char *name; } ops16[] = {
        {add16, NF_ADD, "add16"}, {sub16, NF_SUB, "sub16"}, {cmp16, NF_CMP, "cmp16"},
        {and16, NF_AND, "and16"}, {or16, NF_OR, "or16"}, {xor16, NF_XOR, "xor16"},
        {test16, NF_TEST, "test16"},
    };
    char label[64];
    for (size_t i = 0; i < sizeof(ops8) / sizeof(ops8[0]); ++i) {
        int bad = 0;
        for (uint64_t a = 0; a < 256; ++a)
            for (uint64_t b = 0; b < 256; ++b)
                narrow_flags_case(ops8[i].code, ops8[i].op, 8, a, b, ops8[i].name, &bad);
        snprintf(label, sizeof(label), "narrow_flags_%s_exhaustive", ops8[i].name);
        CHECK_EQ(label, bad, 0);
    }
    static const uint64_t edges[] = {0, 1, 2, 0xF, 0x10, 0x7F, 0x80, 0x81, 0xFF, 0x100,
                                     0x7FFF, 0x8000, 0x8001, 0xFFFE, 0xFFFF};
    uint64_t seed = UINT64_C(0x9E3779B97F4A7C15);
    for (size_t i = 0; i < sizeof(ops16) / sizeof(ops16[0]); ++i) {
        int bad = 0;
        for (size_t x = 0; x < sizeof(edges) / sizeof(edges[0]); ++x)
            for (size_t y = 0; y < sizeof(edges) / sizeof(edges[0]); ++y)
                narrow_flags_case(ops16[i].code, ops16[i].op, 16, edges[x], edges[y],
                                  ops16[i].name, &bad);
        for (int n = 0; n < 20000; ++n) {
            seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17;
            narrow_flags_case(ops16[i].code, ops16[i].op, 16, seed & 0xFFFF, (seed >> 16) & 0xFFFF,
                              ops16[i].name, &bad);
        }
        snprintf(label, sizeof(label), "narrow_flags_%s_edges_random", ops16[i].name);
        CHECK_EQ(label, bad, 0);
    }
    {
        int bad = 0;
        for (uint64_t a = 0; a < 256; ++a) {
            narrow_flags_case(cmp8_i80, NF_CMP, 8, a, 0x80, "cmp8_imm80", &bad);
            narrow_flags_case(test8_i81, NF_TEST, 8, a, 0x81, "test8_imm81", &bad);
            narrow_flags_case(sub8_i7f, NF_SUB, 8, a, 0x7F, "sub8_imm7f", &bad);
        }
        for (size_t x = 0; x < sizeof(edges) / sizeof(edges[0]); ++x) {
            narrow_flags_case(cmp16_i8000, NF_CMP, 16, edges[x], 0x8000, "cmp16_imm8000", &bad);
            narrow_flags_case(cmp16_im1, NF_CMP, 16, edges[x], 0xFFFF, "cmp16_imm_minus1", &bad);
        }
        for (int n = 0; n < 20000; ++n) {
            seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17;
            narrow_flags_case(cmp16_i8000, NF_CMP, 16, seed & 0xFFFF, 0x8000, "cmp16_imm8000", &bad);
            narrow_flags_case(cmp16_im1, NF_CMP, 16, seed & 0xFFFF, 0xFFFF, "cmp16_imm_minus1", &bad);
        }
        CHECK_EQ("narrow_flags_immediate_forms", bad, 0);
    }
    {
        /* Memory and high-byte operands: cmp byte [rdi], sil ; test byte [rdi], 0x81 ;
         * cmp ah, dl (AH = a). Each returns the operand byte in AL and the flags in bits 32+. */
#define NF_TAIL2 0x9c, 0x5a, 0x48, 0xc1, 0xe2, 0x20, 0x48, 0x09, 0xd0, 0xc3
        static const uint8_t cmp8_mem[]  = {0x0f, 0xb6, 0x07, 0x40, 0x38, 0x37, NF_TAIL2};
        static const uint8_t test8_mem[] = {0x0f, 0xb6, 0x07, 0xf6, 0x07, 0x81, NF_TAIL2};
        /* mov eax, edi ; shl eax, 8 ; cmp ah, dl ; pushfq ; pop rdx ; shr eax, 8 ;
         * shl rdx, 32 ; or rax, rdx ; ret  (the flags are saved before SHR changes them) */
        static const uint8_t cmp8_ah[]   = {0x89, 0xf8, 0xc1, 0xe0, 0x08, 0x38, 0xd4,
                                            0x9c, 0x5a, 0xc1, 0xe8, 0x08,
                                            0x48, 0xc1, 0xe2, 0x20, 0x48, 0x09, 0xd0, 0xc3};
#undef NF_TAIL2
        int bad = 0;
        static volatile uint8_t cell;
        for (uint64_t a = 0; a < 256; ++a) {
            for (uint64_t b = 0; b < 256; ++b) {
                uint64_t want_res;
                uint64_t want_f = narrow_flags_model(NF_CMP, 8, a, b, &want_res);
                cell = (uint8_t)a;
                uint64_t got = guest_cpu_call((uintptr_t)cmp8_mem, (uint64_t)(uintptr_t)&cell, b, 0, 0, 0);
                if ((got & 0xFF) != want_res || ((got >> 32) & 0x8D5u) != want_f) ++bad;
                got = guest_cpu_call((uintptr_t)cmp8_ah, a, 0, b, 0, 0);
                if ((got & 0xFF) != want_res || ((got >> 32) & 0x8D5u) != want_f) ++bad;
            }
            uint64_t want_res;
            uint64_t want_f = narrow_flags_model(NF_TEST, 8, a, 0x81, &want_res);
            cell = (uint8_t)a;
            uint64_t got = guest_cpu_call((uintptr_t)test8_mem, (uint64_t)(uintptr_t)&cell, 0, 0, 0, 0);
            if ((got & 0xFF) != want_res || ((got >> 32) & 0x8D5u) != want_f) ++bad;
        }
        CHECK_EQ("narrow_flags_memory_and_high_byte_forms", bad, 0);
    }
    return 0;
}

int main(int argc, char **argv) {
    if (guest_cpu_init(0, 0) != 0) {
        fprintf(stderr, "guest_cpu_init failed\n");
        return 1;
    }
    if (test_alu_and_flags()) return 1;
    if (test_loop_and_memory()) return 1;
    if (test_tls_gs_fs()) return 1;
    if (test_jaguar_isa()) return 1;
    if (test_atomics_string_cpuid()) return 1;
    if (test_sse_avx()) return 1;
    if (test_hle_and_reentrancy()) return 1;
    if (test_avx_sse4_bmi1()) return 1;
    if (test_regressions_and_x87()) return 1;
    if (test_cross_block_flags()) return 1;
    if (test_avx_fmod_neon_inline()) return 1;
    if (test_pre_hooks()) return 1;
    if (test_ymm_high_zeroing_and_emit_bounds()) return 1;
    if (test_narrow_inline_flags()) return 1;

    if (argc > 1 && strcmp(argv[1], "--bench") == 0) {
        run_benchmarks();
    }

    guest_cpu_report(stdout);
    printf("ALL %d/%d ARM64 JIT TESTS PASSED!\n", tests_passed, tests_run);
    guest_cpu_shutdown();
    return 0;
}
