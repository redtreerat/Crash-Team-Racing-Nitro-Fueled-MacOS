/* Pluggable guest x86-64 CPU execution backend for SacredFire.
 *
 * On x86-64 hosts (Linux, Windows, or macOS Rosetta 2), guest PS4 code executes
 * directly on the host CPU with zero overhead.
 * On native Apple Silicon (arm64) hosts without Rosetta 2, guest PS4 code runs
 * through the Zydis-to-ARM64 JIT backend (jit_arm64.c) using MAP_JIT code pages
 * while libbbgpu, KosmicKrisp Vulkan 1.4, SDL3, audio, and all runtime shims
 * execute natively as arm64. */
#ifndef BB_GUEST_CPU_H
#define BB_GUEST_CPU_H

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

/* x86-64 general-purpose register indices (matching Intel/AMD encoding order). */
enum {
    GUEST_RAX = 0,
    GUEST_RCX = 1,
    GUEST_RDX = 2,
    GUEST_RBX = 3,
    GUEST_RSP = 4,
    GUEST_RBP = 5,
    GUEST_RSI = 6,
    GUEST_RDI = 7,
    GUEST_R8  = 8,
    GUEST_R9  = 9,
    GUEST_R10 = 10,
    GUEST_R11 = 11,
    GUEST_R12 = 12,
    GUEST_R13 = 13,
    GUEST_R14 = 14,
    GUEST_R15 = 15,
};

/* x86-64 RFLAGS bit masks. */
#define GUEST_RFLAG_CF (UINT64_C(1) << 0)
#define GUEST_RFLAG_PF (UINT64_C(1) << 2)
#define GUEST_RFLAG_AF (UINT64_C(1) << 4)
#define GUEST_RFLAG_ZF (UINT64_C(1) << 6)
#define GUEST_RFLAG_SF (UINT64_C(1) << 7)
#define GUEST_RFLAG_DF (UINT64_C(1) << 10)
#define GUEST_RFLAG_OF (UINT64_C(1) << 11)

/* Exit reasons returned by a compiled ARM64 basic block to the dispatcher. */
enum {
    GUEST_EXIT_NEXT        = 0, /* Continue executing at cpu->rip */
    GUEST_EXIT_RETURN      = 1, /* Guest returned to host sentinel */
    GUEST_EXIT_HLE_CALL    = 2, /* Guest transferred control to a registered HLE thunk */
    GUEST_EXIT_UNRESOLVED  = 3, /* Guest hit an unresolved PS4 import trap */
    GUEST_EXIT_TRAP        = 4, /* INT3 / UD2 / unsupported opcode */
};

/* x87 FPU stack register slot: stores IEEE-754 double value plus optional exact
 * 80-bit extended-precision bit pattern (for bit-exact tbyte copies & 64-bit fild). */
typedef struct GuestX87Slot {
    double   val;
    uint64_t raw_mant;
    uint16_t raw_se;
    uint8_t  raw_valid;
    uint8_t  _pad[5];
} GuestX87Slot;

/* Architectural state of a single guest x86-64 thread.
 * Field offsets are fixed and referenced directly by emitted ARM64 JIT code. */
typedef struct __attribute__((aligned(32))) GuestCpuState {
    uint64_t gpr[16];          /* offset 0x000..0x07F */
    uint64_t rip;              /* offset 0x080 */
    uint64_t rflags;           /* offset 0x088 */
    uint64_t fs_base;          /* offset 0x090 */
    uint64_t gs_base;          /* offset 0x098 */
    uint64_t exit_reason;      /* offset 0x0A0 */
    uint64_t exit_arg;         /* offset 0x0A8 */
    uint64_t return_sentinel;  /* offset 0x0B0 */
    uint32_t mxcsr;            /* offset 0x0B8 */
    uint16_t fcw;              /* offset 0x0BC */
    uint16_t fsw;              /* offset 0x0BE */
    uint8_t  ymm[16][32];      /* offset 0x0C0..0x2BF (XMM0..15 in low 16B) */
    uint64_t scratch[4];       /* offset 0x2C0..0x2DF */
    uintptr_t guest_stack_base;/* offset 0x2E0 */
    size_t    guest_stack_size;/* offset 0x2E8 */
    uint64_t  blocks_executed; /* offset 0x2F0 */
    uint64_t  hle_calls;       /* offset 0x2F8 */
    GuestX87Slot x87_st[8];    /* offset 0x300..0x3BF (x87 physical registers) */
    uint8_t      x87_top;      /* offset 0x3C0 (x87 TOP pointer 0..7) */
    uint8_t      _x87_pad;
    uint16_t     ftw;          /* offset 0x3C2 (x87 tag word) */
} GuestCpuState;

_Static_assert(offsetof(GuestCpuState, gpr) == 0x000, "GuestCpuState.gpr offset mismatch");
_Static_assert(offsetof(GuestCpuState, rip) == 0x080, "GuestCpuState.rip offset mismatch");
_Static_assert(offsetof(GuestCpuState, rflags) == 0x088, "GuestCpuState.rflags offset mismatch");
_Static_assert(offsetof(GuestCpuState, fs_base) == 0x090, "GuestCpuState.fs_base offset mismatch");
_Static_assert(offsetof(GuestCpuState, gs_base) == 0x098, "GuestCpuState.gs_base offset mismatch");
_Static_assert(offsetof(GuestCpuState, exit_reason) == 0x0A0, "GuestCpuState.exit_reason offset mismatch");
_Static_assert(offsetof(GuestCpuState, exit_arg) == 0x0A8, "GuestCpuState.exit_arg offset mismatch");
_Static_assert(offsetof(GuestCpuState, return_sentinel) == 0x0B0, "GuestCpuState.return_sentinel offset mismatch");
_Static_assert(offsetof(GuestCpuState, mxcsr) == 0x0B8, "GuestCpuState.mxcsr offset mismatch");
_Static_assert(offsetof(GuestCpuState, ymm) == 0x0C0, "GuestCpuState.ymm offset mismatch");

/* Native C pre-hook callback invoked right before executing guest code at a hooked RIP. */
typedef void (*GuestPreHookFn)(GuestCpuState *cpu, void *user_data);

#if defined(__aarch64__) || defined(__arm64__)
#define BB_GUEST_CPU_JIT 1

/* Initialize the native ARM64 JIT backend (allocates MAP_JIT cache and thunk table). */
int guest_cpu_init(uintptr_t image_base, size_t image_size);
void guest_cpu_shutdown(void);

/* Bind the calling thread's guest TCB pointer (sets fs_base and gs_base). */
void guest_cpu_set_tcb(void *tcb);

/* Return the calling thread's GuestCpuState (allocates/initializes lazily). */
GuestCpuState *guest_cpu_current(void);

/* Register a native arm64 C function as a guest-callable SysV x86-64 HLE thunk.
 * Returns a low-40-bit guest stub address suitable for storing in PS4 GOT/reloc slots. */
uintptr_t guest_cpu_register_host_fn(void *host_fn, const char *name);

/* Register a native C pre-hook that runs right before guest execution enters `guest_rip`.
 * Must be registered before the target guest block is compiled. Returns 0 on success, -1 if full. */
int guest_cpu_add_pre_hook(uintptr_t guest_rip, GuestPreHookFn fn, void *user_data);

/* Register an unresolved PS4 import trap stub. */
uintptr_t guest_cpu_register_unresolved(uint32_t import_idx, const char *name,
                                        void (*handler)(uint32_t, uintptr_t));

/* Returns 1 if `addr` belongs to the guest HLE/unresolved thunk range. */
int guest_cpu_is_thunk(uintptr_t addr);

/* Returns 1 if `addr` is guest x86-64 image code or a JIT thunk (vs. a native arm64 host test callback). */
int guest_cpu_is_guest_code(uintptr_t addr);

/* Execute guest x86-64 code starting at `guest_rip` with SysV arguments (rdi, rsi, rdx, rcx).
 * If `stack_top != 0`, switches guest RSP to `stack_top` for this invocation; otherwise uses
 * the current thread's active guest RSP (supports re-entrant host->guest->host->guest calls).
 * Returns guest RAX upon return. */
uint64_t guest_cpu_call(uintptr_t guest_rip, uint64_t a0, uint64_t a1,
                        uint64_t a2, uint64_t a3, uintptr_t stack_top);

/* Print JIT statistics (compiled blocks, cache usage, HLE calls). */
void guest_cpu_report(FILE *out);

/* Dump ARM64 JIT block & guest x86-64 register state on a fatal signal. */
void guest_cpu_dump_fault(uintptr_t arm64_pc, const uint64_t arm64_x[29], void *fault_addr);

static inline uint64_t guest_call_0(void *fn) {
    if (guest_cpu_is_guest_code((uintptr_t)fn))
        return guest_cpu_call((uintptr_t)fn, 0, 0, 0, 0, 0);
    return ((uint64_t (*)(void))(uintptr_t)fn)();
}
static inline uint64_t guest_call_1(void *fn, uint64_t a0) {
    if (guest_cpu_is_guest_code((uintptr_t)fn))
        return guest_cpu_call((uintptr_t)fn, a0, 0, 0, 0, 0);
    return ((uint64_t (*)(uint64_t))(uintptr_t)fn)(a0);
}
static inline uint64_t guest_call_2(void *fn, uint64_t a0, uint64_t a1) {
    if (guest_cpu_is_guest_code((uintptr_t)fn))
        return guest_cpu_call((uintptr_t)fn, a0, a1, 0, 0, 0);
    return ((uint64_t (*)(uint64_t, uint64_t))(uintptr_t)fn)(a0, a1);
}
static inline uint64_t guest_call_3(void *fn, uint64_t a0, uint64_t a1, uint64_t a2) {
    if (guest_cpu_is_guest_code((uintptr_t)fn))
        return guest_cpu_call((uintptr_t)fn, a0, a1, a2, 0, 0);
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))(uintptr_t)fn)(a0, a1, a2);
}
static inline uint64_t guest_call_4(void *fn, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3) {
    if (guest_cpu_is_guest_code((uintptr_t)fn))
        return guest_cpu_call((uintptr_t)fn, a0, a1, a2, a3, 0);
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))(uintptr_t)fn)(a0, a1, a2, a3);
}

#else /* x86-64 direct execution */
#define BB_GUEST_CPU_JIT 0

static inline int guest_cpu_init(uintptr_t image_base, size_t image_size) {
    (void)image_base; (void)image_size; return 0;
}
static inline void guest_cpu_shutdown(void) {}
static inline void guest_cpu_set_tcb(void *tcb) { (void)tcb; }
static inline GuestCpuState *guest_cpu_current(void) { return NULL; }
static inline uintptr_t guest_cpu_register_host_fn(void *host_fn, const char *name) {
    (void)name; return (uintptr_t)host_fn;
}
static inline int guest_cpu_add_pre_hook(uintptr_t guest_rip, GuestPreHookFn fn, void *user_data) {
    (void)guest_rip; (void)fn; (void)user_data; return -1;
}
static inline int guest_cpu_is_thunk(uintptr_t addr) { (void)addr; return 0; }
static inline int guest_cpu_is_guest_code(uintptr_t addr) { (void)addr; return 0; }
static inline void guest_cpu_report(FILE *out) { (void)out; }

static inline uint64_t guest_call_0(void *fn) {
    return ((uint64_t (__attribute__((sysv_abi)) *)(void))(uintptr_t)fn)();
}
static inline uint64_t guest_call_1(void *fn, uint64_t a0) {
    return ((uint64_t (__attribute__((sysv_abi)) *)(uint64_t))(uintptr_t)fn)(a0);
}
static inline uint64_t guest_call_2(void *fn, uint64_t a0, uint64_t a1) {
    return ((uint64_t (__attribute__((sysv_abi)) *)(uint64_t, uint64_t))(uintptr_t)fn)(a0, a1);
}
static inline uint64_t guest_call_3(void *fn, uint64_t a0, uint64_t a1, uint64_t a2) {
    return ((uint64_t (__attribute__((sysv_abi)) *)(uint64_t, uint64_t, uint64_t))(uintptr_t)fn)(a0, a1, a2);
}
static inline uint64_t guest_call_4(void *fn, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3) {
    return ((uint64_t (__attribute__((sysv_abi)) *)(uint64_t, uint64_t, uint64_t, uint64_t))(uintptr_t)fn)(a0, a1, a2, a3);
}

#endif /* __aarch64__ */

#ifdef __cplusplus
}
#endif

#endif /* BB_GUEST_CPU_H */
