/* High-Performance Zydis-to-ARM64 Dynamic Recompiler (JIT) for running PS4 x86-64 code
 * natively on Apple Silicon (arm64) without Rosetta 2.
 *
 * Performance Architecture:
 *  - Persistent native execution frame (`jit_run_native` / `_jit_exit_to_c`): compiled blocks
 *    have ZERO per-block prologue/epilogue and chain directly with `B` / `BR`.
 *  - Hardware GPR Pinning: the 7 hottest SysV x86-64 GPRs (RAX, RCX, RDX, RSP, RBP, RSI, RDI)
 *    stay live in ARM64 callee-saved registers X20..X26 across chained blocks.
 *  - Direct Block Chaining & Self-Loop Back-Edges: direct JMP/Jcc/CALL chain via a single
 *    ARM64 `B` (for already-compiled targets / self-loops) or a lock-free atomic `JitLinkSlot`
 *    whose `B +4` placeholder is back-patched into a direct `B target` on first miss, so
 *    forward branches to blocks compiled later also cost one instruction.
 *  - Cross-Block Dead-Flags Analysis: edges into code that overwrites RFLAGS before reading it
 *    skip RFLAGS materialization entirely.
 *  - Inline Thread-Local Direct-Mapped Fast Cache (X28, 4096 entries): indirect jumps, `RET`,
 *    and `CALL reg` dispatch in 6 ARM64 instructions without returning to C or touching locks.
 *  - Lock-Free Global Hash Table (262,144 entries, atomic acquire/release publication): zero
 *    `pthread_rwlock` contention across threads on cache hits.
 *  - Block-Level Dead-Flags Liveness Analysis + Hardware NZCV Fusion + Inline RFLAGS:
 *    eliminates dead flag updates inside loops, fuses `CMP`/`TEST`/`ADD`/`SUB`/`DEC`/`AND`/
 *    `OR`/`XOR` directly with `Jcc`/`CMOVcc`/`SETcc`, and inlines 32/64-bit shifts & flags.
 *  - Native ARM64 Scalar FP & 128-bit NEON Codegen: lowers hot SSE/SSE2/VEX-128 moves,
 *    float/double scalar & packed math, bitwise ops, compares (`UCOMISS`/`UCOMISD`),
 *    conversions, and packed integer ops directly to hardware FP/NEON instructions.
 */
#if defined(__aarch64__) || defined(__arm64__)

#define _DARWIN_C_SOURCE 1
#include "guest_cpu.h"
#include "jit_arm64_emit.h"
#include "jit_arm64_ops.h"

#include <Zydis/Zydis.h>
#include <libkern/OSCacheControl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

/* ---- Constants & Thunk Address Range ---- */
#define JIT_CODE_CACHE_SIZE   (256u * 1024u * 1024u)
#define JIT_FAST_CACHE_BITS   12
#define JIT_FAST_CACHE_SIZE   (1u << JIT_FAST_CACHE_BITS)
#define JIT_FAST_CACHE_MASK   (JIT_FAST_CACHE_SIZE - 1u)
#define JIT_MAX_BLOCK_INSNS   128
#define JIT_MAX_LINKS         524288u
#define JIT_MAX_THUNKS        32768u
#define JIT_THUNK_STRIDE      16u
/* Low-40-bit (< 63 GiB) sentinel range for HLE thunks & return sentinel. */
#define JIT_THUNK_BASE        UINT64_C(0x00000007F0000000)
#define JIT_THUNK_END         (JIT_THUNK_BASE + (uint64_t)JIT_MAX_THUNKS * JIT_THUNK_STRIDE)
#define JIT_RETURN_SENTINEL   UINT64_C(0x00000007EFF00000)
#define JIT_DEFAULT_STACK_SZ  (4u * 1024u * 1024u)

typedef void (*JitBlockFn)(void);

typedef struct JitBlock {
    uint64_t   guest_rip;   /* published last with __ATOMIC_RELEASE */
    JitBlockFn code;
    uint32_t   guest_bytes;
    uint32_t   arm64_bytes;
    uint32_t   insn_count;
} JitBlock;

typedef struct JitFastEntry {
    uint64_t   guest_rip;
    JitBlockFn code;
} JitFastEntry;

_Static_assert(sizeof(JitFastEntry) == 16, "JitFastEntry must be 16 bytes for inline ARM64 shift");

typedef struct JitLinkSlot {
    JitBlockFn code;        /* accessed atomically by compiled blocks & dispatcher (MUST stay at offset 0) */
    uint64_t   target_rip;
    uint32_t  *patch_site;  /* `B +4` placeholder that becomes a direct `B target` once resolved */
    uint64_t   gen;         /* g_jit.cache_gen at emission; stale slots are never patched */
} JitLinkSlot;

typedef struct JitThunk {
    void *host_fn;
    void (*unresolved_handler)(uint32_t, uintptr_t);
    uint32_t import_idx;
    int is_unresolved;
    char name[96];
} JitThunk;

#define JIT_MAX_PRE_HOOKS 16

typedef struct JitPreHook {
    uintptr_t guest_rip;
    GuestPreHookFn fn;
    void *user_data;
} JitPreHook;

/* Global JIT engine state */
static struct {
    int initialized;
    uintptr_t image_base;
    size_t image_size;

    uint8_t *code_base;
    size_t   code_cap;
    size_t   code_used;

    JitSlowOp   *slow_ops;
    size_t       slow_cap;
    size_t       slow_used;

    JitLinkSlot *links;
    size_t       link_cap;
    size_t       link_used;

    JitBlock    *blocks;     /* Lock-free readable open-addressed table [block_table_size] */
    uint32_t     block_table_bits;
    uint32_t     block_table_size;
    uint32_t     block_table_mask;
    uint64_t     cache_gen;  /* Bumped on full cache flush */

    uint64_t     blocks_compiled;
    uint64_t     cache_hits;
    uint64_t     cache_misses;
    uint64_t     slow_op_count;
    uint64_t     total_hle_calls;
    uint64_t     direct_chains;
    uint64_t     backpatched_links;
    uint64_t     flag_syncs_elided;

    JitThunk    *thunks;
    uint32_t     thunk_count;

    JitPreHook   pre_hooks[JIT_MAX_PRE_HOOKS];
    uint32_t     pre_hook_count;

    ZydisDecoder decoder;
    pthread_mutex_t compile_lock;
    pthread_mutex_t thunk_lock;
} g_jit = {
    .compile_lock = PTHREAD_MUTEX_INITIALIZER,
    .thunk_lock   = PTHREAD_MUTEX_INITIALIZER,
};

typedef struct TlsFastCache {
    uint64_t gen;
    JitFastEntry entries[JIT_FAST_CACHE_SIZE];
} TlsFastCache;

static _Thread_local GuestCpuState *tls_cpu;
static _Thread_local TlsFastCache  *tls_fast;

/* ---- BB_JIT_STATS=1: how often translated code leaves its fast path, per guest instruction.
 * Every call into the interpreter fallback (jit_exec_slow_op), every call into a C helper and
 * every exit to the C dispatcher gets a counter that the emitted code bumps inline (4 ARM64
 * instructions, X16/X17, racy by design: these are statistics). A thread prints the busiest
 * sites every 10 s. Off (the default), nothing is emitted and nothing runs. ---- */
enum { JIT_STAT_SLOW = 0, JIT_STAT_HELPER = 1, JIT_STAT_EXIT = 2, JIT_STAT_KINDS = 3 };

typedef struct JitStatSite {
    uint64_t    count;     /* bumped by translated code */
    uint64_t    prev;      /* count at the last report */
    uint64_t    rip;       /* guest instruction */
    const char *helper;    /* helper name for JIT_STAT_HELPER */
    uint16_t    mnemonic;  /* ZydisMnemonic */
    uint8_t     kind;
    uint8_t     width;     /* operand width in bits */
} JitStatSite;

static struct {
    int          enabled;
    JitStatSite *sites;
    size_t       cap;
    size_t       used;     /* published with release stores; written under compile_lock */
    uint64_t     cur_rip;
    uint16_t     cur_mnemonic;
    uint8_t      cur_width;
} g_jstats;

static inline void jit_stats_context(uint64_t rip, const ZydisDecodedInstruction *in) {
    g_jstats.cur_rip = rip;
    g_jstats.cur_mnemonic = (uint16_t)in->mnemonic;
    g_jstats.cur_width = (uint8_t)in->operand_width;
}

/* Emits `++site->count` for the current instruction. Clobbers X16 and X17: call only where
 * neither holds a live value (right before a helper call, or once an exit has stored its
 * registers). */
static void emit_stat_count(Arm64Emitter *e, int kind, const char *helper) {
    if (!g_jstats.enabled) return;
    const size_t idx = g_jstats.used;
    if (idx >= g_jstats.cap) return;
    JitStatSite *site = &g_jstats.sites[idx];
    site->count = 0;
    site->prev = 0;
    site->rip = g_jstats.cur_rip;
    site->helper = helper;
    site->mnemonic = g_jstats.cur_mnemonic;
    site->kind = (uint8_t)kind;
    site->width = g_jstats.cur_width;
    __atomic_store_n(&g_jstats.used, idx + 1, __ATOMIC_RELEASE);
    a64_mov_imm64(e, A64_X17, (uint64_t)(uintptr_t)&site->count);
    a64_ldr_uimm(e, 8, A64_X16, A64_X17, 0);
    a64_add_imm(e, 1, A64_X16, A64_X16, 1);
    a64_str_uimm(e, 8, A64_X16, A64_X17, 0);
}

/* ---- Persistent Native Execution Trampoline ----
 * Enters compiled ARM64 blocks ONCE, loading pinned guest GPRs into X20..X26:
 *   X19 = GuestCpuState *cpu
 *   X20 = RAX, X21 = RCX, X22 = RDX, X23 = RSP, X24 = RBP, X25 = RSI, X26 = RDI
 *   X27 = &_jit_exit_to_c
 *   X28 = JitFastEntry *fast_cache
 * Any compiled block exits back to C by jumping (`BR X27`) to `_jit_exit_to_c`.
 */
extern void jit_run_native(GuestCpuState *cpu, JitBlockFn entry, JitFastEntry *fast_cache);
extern void jit_exit_to_c(void);

__asm__(
    ".text\n"
    ".align 4\n"
    ".globl _jit_run_native\n"
    ".globl _jit_exit_to_c\n"
    "_jit_run_native:\n"
    "  stp x29, x30, [sp, #-96]!\n"
    "  mov x29, sp\n"
    "  stp x19, x20, [sp, #16]\n"
    "  stp x21, x22, [sp, #32]\n"
    "  stp x23, x24, [sp, #48]\n"
    "  stp x25, x26, [sp, #64]\n"
    "  stp x27, x28, [sp, #80]\n"
    "  mov x19, x0\n"
    "  mov x28, x2\n"
    "  adr x27, L_jit_exit_to_c\n"
    "  ldp x20, x21, [x19, #0]\n"    /* RAX, RCX */
    "  ldr x22, [x19, #16]\n"        /* RDX */
    "  ldp x23, x24, [x19, #32]\n"   /* RSP, RBP */
    "  ldp x25, x26, [x19, #48]\n"   /* RSI, RDI */
    "  br  x1\n"
    ".align 4\n"
    "_jit_exit_to_c:\nL_jit_exit_to_c:\n"
    "  stp x20, x21, [x19, #0]\n"
    "  str x22, [x19, #16]\n"
    "  stp x23, x24, [x19, #32]\n"
    "  stp x25, x26, [x19, #48]\n"
    "  ldp x27, x28, [sp, #80]\n"
    "  ldp x25, x26, [sp, #64]\n"
    "  ldp x23, x24, [sp, #48]\n"
    "  ldp x21, x22, [sp, #32]\n"
    "  ldp x19, x20, [sp, #16]\n"
    "  ldp x29, x30, [sp], #96\n"
    "  ret\n"
);

/* ---- ARM64 Assembly Host HLE Bridge ---- */
extern void jit_call_host_trampoline(
    void *fn,
    const uint64_t int_args[8],
    const double fp_args[8],
    const uint64_t stack_args[8],
    uint64_t out_ret[2],
    double *out_fp);

__asm__(
    ".text\n"
    ".align 4\n"
    ".globl _jit_call_host_trampoline\n"
    "_jit_call_host_trampoline:\n"
    "  sub sp, sp, #112\n"
    "  stp x29, x30, [sp, #64]\n"
    "  add x29, sp, #64\n"
    "  stp x19, x20, [sp, #80]\n"
    "  str x21, [sp, #96]\n"
    "  mov x19, x0\n"
    "  mov x20, x4\n"
    "  mov x21, x5\n"
    "  ldp x9, x10, [x3, #0]\n"
    "  stp x9, x10, [sp, #0]\n"
    "  ldp x9, x10, [x3, #16]\n"
    "  stp x9, x10, [sp, #16]\n"
    "  ldp x9, x10, [x3, #32]\n"
    "  stp x9, x10, [sp, #32]\n"
    "  ldp x9, x10, [x3, #48]\n"
    "  stp x9, x10, [sp, #48]\n"
    "  ldp d0, d1, [x2, #0]\n"
    "  ldp d2, d3, [x2, #16]\n"
    "  ldp d4, d5, [x2, #32]\n"
    "  ldp d6, d7, [x2, #48]\n"
    "  mov x9, x1\n"
    "  ldp x0, x1, [x9, #0]\n"
    "  ldp x2, x3, [x9, #16]\n"
    "  ldp x4, x5, [x9, #32]\n"
    "  ldp x6, x7, [x9, #48]\n"
    "  blr x19\n"
    "  stp x0, x1, [x20, #0]\n"
    "  str d0, [x21]\n"
    "  ldr x21, [sp, #96]\n"
    "  ldp x19, x20, [sp, #80]\n"
    "  ldp x29, x30, [sp, #64]\n"
    "  add sp, sp, #112\n"
    "  ret\n"
);

/* ---- Thread-local GuestCpuState & Fast Cache Management ---- */
GuestCpuState *guest_cpu_current(void) {
    if (tls_cpu) return tls_cpu;
    GuestCpuState *c = NULL;
    if (posix_memalign((void **)&c, 64, sizeof(*c)) != 0 || !c) {
        fprintf(stderr, "JIT: failed to allocate GuestCpuState\n");
        exit(1);
    }
    memset(c, 0, sizeof(*c));
    c->rflags = 0x202u;
    c->mxcsr  = 0x1F80u;
    c->fcw    = 0x037Fu;
    c->ftw    = 0xFFFFu;
    c->return_sentinel = JIT_RETURN_SENTINEL;
    tls_cpu = c;
    return c;
}

static TlsFastCache *jit_tls_fast_cache(void) {
    uint64_t cur_gen = __atomic_load_n(&g_jit.cache_gen, __ATOMIC_ACQUIRE);
    if (!tls_fast) {
        void *p = NULL;
        if (posix_memalign(&p, 64, sizeof(TlsFastCache)) != 0 || !p) {
            fprintf(stderr, "JIT: failed to allocate TlsFastCache\n");
            exit(1);
        }
        memset(p, 0, sizeof(TlsFastCache));
        tls_fast = (TlsFastCache *)p;
        tls_fast->gen = cur_gen;
    } else if (tls_fast->gen != cur_gen) {
        memset(tls_fast->entries, 0, sizeof(tls_fast->entries));
        tls_fast->gen = cur_gen;
    }
    return tls_fast;
}

void guest_cpu_set_tcb(void *tcb) {
    GuestCpuState *c = guest_cpu_current();
    c->fs_base = (uint64_t)(uintptr_t)tcb;
    c->gs_base = (uint64_t)(uintptr_t)tcb;
}

/* ---- Initialization & Thunk Registration ---- */
/* ---- BB_JIT_STATS report thread ---- */
typedef struct { uint64_t delta; size_t idx; } JitStatRow;

static int jit_stat_row_cmp(const void *a, const void *b) {
    const uint64_t da = ((const JitStatRow *)a)->delta, db = ((const JitStatRow *)b)->delta;
    return da < db ? 1 : da > db ? -1 : 0;
}

static const char *jit_stat_kind_name(int kind) {
    return kind == JIT_STAT_SLOW ? "interp" : kind == JIT_STAT_HELPER ? "helper" : "exit";
}

static void jit_stats_report(double seconds) {
    const size_t used = __atomic_load_n(&g_jstats.used, __ATOMIC_ACQUIRE);
    JitStatRow *rows = (JitStatRow *)malloc((used ? used : 1) * sizeof(JitStatRow));
    if (!rows) return;
    /* per kind and per (kind, mnemonic) totals */
    enum { MNEMONICS = ZYDIS_MNEMONIC_MAX_VALUE + 1 };
    static uint64_t by_mnem[JIT_STAT_KINDS][MNEMONICS];
    memset(by_mnem, 0, sizeof(by_mnem));
    uint64_t by_kind[JIT_STAT_KINDS] = {0};
    size_t n = 0;
    for (size_t i = 0; i < used; ++i) {
        JitStatSite *site = &g_jstats.sites[i];
        const uint64_t now = __atomic_load_n(&site->count, __ATOMIC_RELAXED);
        const uint64_t delta = now - site->prev;
        site->prev = now;
        if (!delta) continue;
        by_kind[site->kind] += delta;
        if (site->mnemonic < MNEMONICS) by_mnem[site->kind][site->mnemonic] += delta;
        rows[n].delta = delta;
        rows[n].idx = i;
        ++n;
    }
    printf("JIT stats (%.0f s): interpreter %.0f/s, helpers %.0f/s, exits to dispatcher %.0f/s; "
           "%zu counted sites\n",
           seconds, by_kind[JIT_STAT_SLOW] / seconds, by_kind[JIT_STAT_HELPER] / seconds,
           by_kind[JIT_STAT_EXIT] / seconds, used);
    /* top instructions per kind */
    for (int kind = 0; kind < JIT_STAT_KINDS; ++kind) {
        JitStatRow top[12];
        size_t ntop = 0;
        for (size_t m = 0; m < MNEMONICS; ++m) {
            const uint64_t d = by_mnem[kind][m];
            if (!d) continue;
            size_t pos = ntop < 12 ? ntop++ : 12;
            if (pos == 12) {
                if (d <= top[11].delta) continue;
                pos = 11;
            }
            while (pos > 0 && top[pos - 1].delta < d) { top[pos] = top[pos - 1]; --pos; }
            top[pos].delta = d;
            top[pos].idx = m;
        }
        if (!ntop) continue;
        printf("  %s by instruction:", jit_stat_kind_name(kind));
        for (size_t t = 0; t < ntop; ++t) {
            printf(" %s %.0f/s%s", ZydisMnemonicGetString((ZydisMnemonic)top[t].idx),
                   top[t].delta / seconds, t + 1 < ntop ? "," : "");
        }
        printf("\n");
    }
    /* busiest sites */
    qsort(rows, n, sizeof(JitStatRow), jit_stat_row_cmp);
    const size_t show = n < 25 ? n : 25;
    for (size_t t = 0; t < show; ++t) {
        const JitStatSite *site = &g_jstats.sites[rows[t].idx];
        const uint64_t off = (g_jit.image_size && site->rip >= g_jit.image_base &&
                              site->rip < g_jit.image_base + g_jit.image_size)
                                 ? site->rip - g_jit.image_base : site->rip;
        printf("  site %-6s %8.0f/s  %s+%#llx  %s/%u%s%s\n", jit_stat_kind_name(site->kind),
               rows[t].delta / seconds, off == site->rip ? "abs" : "image",
               (unsigned long long)off, ZydisMnemonicGetString((ZydisMnemonic)site->mnemonic),
               (unsigned)site->width, site->helper ? " -> " : "", site->helper ? site->helper : "");
    }
    fflush(stdout);
    free(rows);
}

static void *jit_stats_thread(void *arg) {
    (void)arg;
    pthread_setname_np("bb:JitStats");
    for (;;) {
        sleep(10);
        jit_stats_report(10.0);
    }
    return NULL;
}

static void jit_stats_start(void) {
    const char *env = getenv("BB_JIT_STATS");
    if (!env || env[0] != '1') return;
    g_jstats.cap = (size_t)1 << 19;
    g_jstats.sites = (JitStatSite *)calloc(g_jstats.cap, sizeof(JitStatSite));
    if (!g_jstats.sites) return;
    g_jstats.enabled = 1;
    pthread_t th;
    if (pthread_create(&th, NULL, jit_stats_thread, NULL) == 0) pthread_detach(th);
    printf("ARM64 JIT: BB_JIT_STATS on (slow-path counters, report every 10 s)\n");
    fflush(stdout);
}

int guest_cpu_init(uintptr_t image_base, size_t image_size) {
    pthread_mutex_lock(&g_jit.compile_lock);
    if (g_jit.initialized) {
        if (image_base) {
            g_jit.image_base = image_base;
            g_jit.image_size = image_size;
        }
        pthread_mutex_unlock(&g_jit.compile_lock);
        return 0;
    }

    const char *low_env = getenv("BB_LOW_MEMORY");
    const int low_mem = (low_env && low_env[0] == '1');
    size_t code_mb = low_mem ? 128u : 256u;
    const char *cm = getenv("BB_JIT_CODE_MB");
    if (cm) {
        unsigned long parsed = strtoul(cm, NULL, 10);
        if (parsed >= 64u && parsed <= 512u) code_mb = (size_t)parsed;
    }
    const size_t code_bytes = code_mb * 1024u * 1024u;

    void *mem = mmap(NULL, code_bytes,
                     PROT_READ | PROT_WRITE | PROT_EXEC,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_JIT, -1, 0);
    if (mem == MAP_FAILED) {
        perror("JIT: mmap(MAP_JIT) failed");
        pthread_mutex_unlock(&g_jit.compile_lock);
        return -1;
    }

    g_jit.code_base = (uint8_t *)mem;
    g_jit.code_cap  = code_bytes;
    g_jit.code_used = 0;

    g_jit.slow_cap         = low_mem ? 65536u : 262144u;
    g_jit.link_cap         = low_mem ? 262144u : JIT_MAX_LINKS;
    g_jit.block_table_bits = low_mem ? 18u : 19u;
    g_jit.block_table_size = 1u << g_jit.block_table_bits;
    g_jit.block_table_mask = g_jit.block_table_size - 1u;

    g_jit.slow_ops  = (JitSlowOp *)calloc(g_jit.slow_cap, sizeof(JitSlowOp));
    g_jit.links     = (JitLinkSlot *)calloc(g_jit.link_cap, sizeof(JitLinkSlot));
    g_jit.blocks    = (JitBlock *)calloc(g_jit.block_table_size, sizeof(JitBlock));
    g_jit.thunks    = (JitThunk *)calloc(JIT_MAX_THUNKS, sizeof(JitThunk));
    if (!g_jit.slow_ops || !g_jit.links || !g_jit.blocks || !g_jit.thunks) {
        fprintf(stderr, "JIT: out of memory allocating tables\n");
        pthread_mutex_unlock(&g_jit.compile_lock);
        return -1;
    }

    ZydisDecoderInit(&g_jit.decoder, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
    jit_stats_start();
    g_jit.image_base  = image_base;
    g_jit.image_size  = image_size;
    g_jit.initialized = 1;
    __atomic_fetch_add(&g_jit.cache_gen, 1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_jit.compile_lock);
    return 0;
}

void guest_cpu_shutdown(void) {
    pthread_mutex_lock(&g_jit.compile_lock);
    if (g_jit.initialized) {
        if (g_jit.code_base) munmap(g_jit.code_base, g_jit.code_cap);
        free(g_jit.slow_ops);
        free(g_jit.links);
        free(g_jit.blocks);
        free(g_jit.thunks);
        g_jit.code_base = NULL;
        g_jit.slow_ops  = NULL;
        g_jit.links     = NULL;
        g_jit.blocks    = NULL;
        g_jit.thunks    = NULL;
        g_jit.initialized = 0;
        __atomic_fetch_add(&g_jit.cache_gen, 1, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&g_jit.compile_lock);
}

int guest_cpu_is_thunk(uintptr_t addr) {
    return addr >= JIT_THUNK_BASE && addr < JIT_THUNK_END;
}

int guest_cpu_is_guest_code(uintptr_t addr) {
    if (guest_cpu_is_thunk(addr)) return 1;
    if (g_jit.image_size != 0 && addr >= g_jit.image_base && addr < g_jit.image_base + g_jit.image_size)
        return 1;
    return 0;
}

uintptr_t guest_cpu_register_host_fn(void *host_fn, const char *name) {
    if (!g_jit.initialized) guest_cpu_init(0, 0);
    pthread_mutex_lock(&g_jit.thunk_lock);
    for (uint32_t i = 0; i < g_jit.thunk_count; ++i) {
        if (!g_jit.thunks[i].is_unresolved && g_jit.thunks[i].host_fn == host_fn) {
            pthread_mutex_unlock(&g_jit.thunk_lock);
            return (uintptr_t)(JIT_THUNK_BASE + (uint64_t)i * JIT_THUNK_STRIDE);
        }
    }
    if (g_jit.thunk_count >= JIT_MAX_THUNKS) {
        fprintf(stderr, "JIT: thunk table exhausted\n");
        exit(1);
    }
    uint32_t idx = g_jit.thunk_count++;
    g_jit.thunks[idx].host_fn = host_fn;
    g_jit.thunks[idx].is_unresolved = 0;
    snprintf(g_jit.thunks[idx].name, sizeof(g_jit.thunks[idx].name), "%s", name ? name : "host");
    pthread_mutex_unlock(&g_jit.thunk_lock);
    return (uintptr_t)(JIT_THUNK_BASE + (uint64_t)idx * JIT_THUNK_STRIDE);
}

uintptr_t guest_cpu_register_unresolved(uint32_t import_idx, const char *name,
                                        void (*handler)(uint32_t, uintptr_t)) {
    if (!g_jit.initialized) guest_cpu_init(0, 0);
    pthread_mutex_lock(&g_jit.thunk_lock);
    if (g_jit.thunk_count >= JIT_MAX_THUNKS) {
        fprintf(stderr, "JIT: thunk table exhausted\n");
        exit(1);
    }
    uint32_t idx = g_jit.thunk_count++;
    g_jit.thunks[idx].unresolved_handler = handler;
    g_jit.thunks[idx].import_idx = import_idx;
    g_jit.thunks[idx].is_unresolved = 1;
    snprintf(g_jit.thunks[idx].name, sizeof(g_jit.thunks[idx].name), "%s", name ? name : "unresolved");
    pthread_mutex_unlock(&g_jit.thunk_lock);
    return (uintptr_t)(JIT_THUNK_BASE + (uint64_t)idx * JIT_THUNK_STRIDE);
}

/* ---- Lock-Free Block Hash Lookup ---- */
static inline uint32_t jit_hash_rip(uint64_t rip) {
    return (uint32_t)((rip * UINT64_C(0x9E3779B97F4A7C15)) >> (64u - g_jit.block_table_bits));
}

static inline JitBlockFn jit_lookup_lockfree(uint64_t rip) {
    uint32_t h = jit_hash_rip(rip);
    for (uint32_t probe = 0; probe < 256; ++probe) {
        const JitBlock *slot = &g_jit.blocks[(h + probe) & g_jit.block_table_mask];
        uint64_t g_rip = __atomic_load_n(&slot->guest_rip, __ATOMIC_ACQUIRE);
        if (g_rip == rip) {
            return slot->code;
        }
        if (g_rip == 0) break;
    }
    return NULL;
}

/* ---- Pinned GPR & Register Codegen Helpers ---- */
static inline uint32_t gpr_off(int g) { return (uint32_t)(g * 8); }
static inline uint32_t xmm_off(int x) { return (uint32_t)(offsetof(GuestCpuState, ymm) + (size_t)x * 32u); }

static inline int gpr_pinned_reg(int gpr_idx) {
    switch (gpr_idx) {
    case GUEST_RAX: return A64_X20;
    case GUEST_RCX: return A64_X21;
    case GUEST_RDX: return A64_X22;
    case GUEST_RSP: return A64_X23;
    case GUEST_RBP: return A64_X24;
    case GUEST_RSI: return A64_X25;
    case GUEST_RDI: return A64_X26;
    default:        return -1;
    }
}

static inline void emit_sync_pinned_out(Arm64Emitter *e) {
    a64_stp_off(e, A64_X20, A64_X21, A64_X19, 0);
    a64_str_uimm(e, 8, A64_X22, A64_X19, 16);
    a64_stp_off(e, A64_X23, A64_X24, A64_X19, 32);
    a64_stp_off(e, A64_X25, A64_X26, A64_X19, 48);
}

static inline void emit_sync_pinned_in(Arm64Emitter *e) {
    a64_ldp_off(e, A64_X20, A64_X21, A64_X19, 0);
    a64_ldr_uimm(e, 8, A64_X22, A64_X19, 16);
    a64_ldp_off(e, A64_X23, A64_X24, A64_X19, 32);
    a64_ldp_off(e, A64_X25, A64_X26, A64_X19, 48);
}

/* Return pinned ARM64 reg if `reg` is a 64-bit pinned GPR, else load into `fallback` and return it. */
static inline int emit_get_reg64_readonly(Arm64Emitter *e, ZydisRegister reg, int fallback) {
    unsigned bits = 0; int hi8 = 0;
    int idx = zydis_reg_to_gpr(reg, &bits, &hi8);
    int p = gpr_pinned_reg(idx);
    if (bits == 64 && p >= 0) return p;
    if (p >= 0) {
        if (hi8) a64_ubfx(e, 1, fallback, p, 8, 8);
        else if (bits == 8) a64_ubfx(e, 1, fallback, p, 0, 8);
        else if (bits == 16) a64_ubfx(e, 1, fallback, p, 0, 16);
        else a64_mov_reg(e, 0, fallback, p);
        return fallback;
    }
    a64_ldr_uimm(e, 8, fallback, A64_X19, gpr_off(idx));
    if (hi8) a64_ubfx(e, 1, fallback, fallback, 8, 8);
    else if (bits == 8) a64_ubfx(e, 1, fallback, fallback, 0, 8);
    else if (bits == 16) a64_ubfx(e, 1, fallback, fallback, 0, 16);
    else if (bits == 32) a64_mov_reg(e, 0, fallback, fallback);
    return fallback;
}

static void emit_load_reg(Arm64Emitter *e, int rd, ZydisRegister reg) {
    unsigned bits = 0; int hi8 = 0;
    int idx = zydis_reg_to_gpr(reg, &bits, &hi8);
    int p = gpr_pinned_reg(idx);
    int src = (p >= 0) ? p : rd;
    if (p < 0) a64_ldr_uimm(e, 8, rd, A64_X19, gpr_off(idx));
    if (hi8) {
        a64_ubfx(e, 1, rd, src, 8, 8);
    } else if (bits == 8) {
        a64_ubfx(e, 1, rd, src, 0, 8);
    } else if (bits == 16) {
        a64_ubfx(e, 1, rd, src, 0, 16);
    } else if (bits == 32) {
        a64_mov_reg(e, 0, rd, src);
    } else {
        a64_mov_reg(e, 1, rd, src);
    }
}

static void emit_store_reg(Arm64Emitter *e, ZydisRegister reg, int rs, int tmp) {
    unsigned bits = 0; int hi8 = 0;
    int idx = zydis_reg_to_gpr(reg, &bits, &hi8);
    int p = gpr_pinned_reg(idx);
    if (p >= 0) {
        if (bits == 64) {
            a64_mov_reg(e, 1, p, rs);
        } else if (bits == 32) {
            a64_mov_reg(e, 0, p, rs); /* zero-extends 32 -> 64 */
        } else if (hi8) {
            a64_bfi(e, 1, p, rs, 8, 8);
        } else if (bits == 16) {
            a64_bfi(e, 1, p, rs, 0, 16);
        } else {
            a64_bfi(e, 1, p, rs, 0, 8);
        }
        return;
    }
    if (bits == 64) {
        a64_str_uimm(e, 8, rs, A64_X19, gpr_off(idx));
    } else if (bits == 32) {
        a64_mov_reg(e, 0, tmp, rs);
        a64_str_uimm(e, 8, tmp, A64_X19, gpr_off(idx));
    } else if (hi8) {
        a64_ldr_uimm(e, 8, tmp, A64_X19, gpr_off(idx));
        a64_bfi(e, 1, tmp, rs, 8, 8);
        a64_str_uimm(e, 8, tmp, A64_X19, gpr_off(idx));
    } else if (bits == 16) {
        a64_ldr_uimm(e, 8, tmp, A64_X19, gpr_off(idx));
        a64_bfi(e, 1, tmp, rs, 0, 16);
        a64_str_uimm(e, 8, tmp, A64_X19, gpr_off(idx));
    } else {
        a64_ldr_uimm(e, 8, tmp, A64_X19, gpr_off(idx));
        a64_bfi(e, 1, tmp, rs, 0, 8);
        a64_str_uimm(e, 8, tmp, A64_X19, gpr_off(idx));
    }
}

/* Compute effective address of memory operand `op` into `rd` (clobbers `tmp`). */
static void emit_ea(Arm64Emitter *e, int rd, int tmp, const ZydisDecodedOperand *op, uint64_t next_rip) {
    int has_base = 0;
    int base_reg = rd;
    if (op->mem.base == ZYDIS_REGISTER_RIP) {
        a64_mov_imm64(e, rd, next_rip);
        has_base = 1;
    } else if (op->mem.base == ZYDIS_REGISTER_EIP) {
        a64_mov_imm64(e, rd, (uint32_t)next_rip);
        has_base = 1;
    } else if (op->mem.base != ZYDIS_REGISTER_NONE) {
        base_reg = emit_get_reg64_readonly(e, op->mem.base, rd);
        has_base = 1;
    }

    if (op->mem.index != ZYDIS_REGISTER_NONE) {
        int idx_reg = emit_get_reg64_readonly(e, op->mem.index, tmp);
        int sh = (op->mem.scale == 2) ? 1 : (op->mem.scale == 4) ? 2 : (op->mem.scale == 8) ? 3 : 0;
        if (has_base) {
            if (sh > 0) a64_add_lsl(e, 1, rd, base_reg, idx_reg, sh);
            else        a64_add_reg(e, 1, rd, base_reg, idx_reg);
            base_reg = rd;
        } else {
            if (sh > 0) a64_lsl_imm(e, 1, rd, idx_reg, sh);
            else        a64_mov_reg(e, 1, rd, idx_reg);
            base_reg = rd;
            has_base = 1;
        }
    }

    if (op->mem.disp.has_displacement && op->mem.disp.value != 0) {
        int64_t disp = op->mem.disp.value;
        if (!has_base) {
            a64_mov_imm64(e, rd, (uint64_t)disp);
            base_reg = rd;
            has_base = 1;
        } else if (disp > 0 && disp < 4096) {
            a64_add_imm(e, 1, rd, base_reg, (uint32_t)disp);
            base_reg = rd;
        } else if (disp < 0 && -disp < 4096) {
            a64_sub_imm(e, 1, rd, base_reg, (uint32_t)(-disp));
            base_reg = rd;
        } else {
            a64_mov_imm64(e, tmp, (uint64_t)disp);
            a64_add_reg(e, 1, rd, base_reg, tmp);
            base_reg = rd;
        }
    }

    if (!has_base) {
        a64_movz(e, 1, rd, 0, 0);
        base_reg = rd;
    }

    if (op->mem.segment == ZYDIS_REGISTER_FS) {
        a64_ldr_uimm(e, 8, tmp, A64_X19, (uint32_t)offsetof(GuestCpuState, fs_base));
        a64_add_reg(e, 1, rd, base_reg, tmp);
    } else if (op->mem.segment == ZYDIS_REGISTER_GS) {
        a64_ldr_uimm(e, 8, tmp, A64_X19, (uint32_t)offsetof(GuestCpuState, gs_base));
        a64_add_reg(e, 1, rd, base_reg, tmp);
    } else if (base_reg != rd) {
        a64_mov_reg(e, 1, rd, base_reg);
    }
}

/* Fast integer memory load using ARM64 [base, #imm], LDUR [base, #simm9], or [base, idx, LSL #s]. */
static void emit_load_mem(Arm64Emitter *e, int rd, int tmp1, int tmp2,
                          const ZydisDecodedOperand *op, uint64_t next_rip) {
    const int sz = (int)(op->size / 8);
    const int no_seg = (op->mem.segment != ZYDIS_REGISTER_FS && op->mem.segment != ZYDIS_REGISTER_GS);
    const int64_t disp = op->mem.disp.has_displacement ? op->mem.disp.value : 0;

    if (no_seg && op->mem.base != ZYDIS_REGISTER_NONE &&
        op->mem.base != ZYDIS_REGISTER_RIP && op->mem.base != ZYDIS_REGISTER_EIP) {
        if (op->mem.index == ZYDIS_REGISTER_NONE) {
            if (disp >= 0 && (disp % sz) == 0 && (disp / sz) < 4096) {
                int b = emit_get_reg64_readonly(e, op->mem.base, tmp1);
                a64_ldr_uimm(e, sz, rd, b, (uint32_t)disp);
                return;
            }
            if (disp >= -256 && disp <= 255) {
                int b = emit_get_reg64_readonly(e, op->mem.base, tmp1);
                a64_ldur(e, sz, rd, b, (int32_t)disp);
                return;
            }
        } else if (disp == 0 && (op->mem.scale == 1 || (int)op->mem.scale == sz)) {
            int b = emit_get_reg64_readonly(e, op->mem.base, tmp1);
            int idx = emit_get_reg64_readonly(e, op->mem.index, tmp2);
            a64_ldr_reg(e, sz, rd, b, idx, (int)op->mem.scale == sz && sz > 1);
            return;
        }
    }
    emit_ea(e, tmp1, tmp2, op, next_rip);
    a64_ldr_uimm(e, sz, rd, tmp1, 0);
}

/* Fast integer memory store using ARM64 [base, #imm], STUR [base, #simm9], or [base, idx, LSL #s]. */
static void emit_store_mem(Arm64Emitter *e, const ZydisDecodedOperand *op, int rs,
                           int tmp1, int tmp2, uint64_t next_rip) {
    const int sz = (int)(op->size / 8);
    const int no_seg = (op->mem.segment != ZYDIS_REGISTER_FS && op->mem.segment != ZYDIS_REGISTER_GS);
    const int64_t disp = op->mem.disp.has_displacement ? op->mem.disp.value : 0;

    if (no_seg && op->mem.base != ZYDIS_REGISTER_NONE &&
        op->mem.base != ZYDIS_REGISTER_RIP && op->mem.base != ZYDIS_REGISTER_EIP) {
        if (op->mem.index == ZYDIS_REGISTER_NONE) {
            if (disp >= 0 && (disp % sz) == 0 && (disp / sz) < 4096) {
                int b = emit_get_reg64_readonly(e, op->mem.base, tmp1);
                a64_str_uimm(e, sz, rs, b, (uint32_t)disp);
                return;
            }
            if (disp >= -256 && disp <= 255) {
                int b = emit_get_reg64_readonly(e, op->mem.base, tmp1);
                a64_stur(e, sz, rs, b, (int32_t)disp);
                return;
            }
        } else if (disp == 0 && (op->mem.scale == 1 || (int)op->mem.scale == sz)) {
            int b = emit_get_reg64_readonly(e, op->mem.base, tmp1);
            int idx = emit_get_reg64_readonly(e, op->mem.index, tmp2);
            a64_str_reg(e, sz, rs, b, idx, (int)op->mem.scale == sz && sz > 1);
            return;
        }
    }
    emit_ea(e, tmp1, tmp2, op, next_rip);
    a64_str_uimm(e, sz, rs, tmp1, 0);
}

/* Load operand (reg / imm / mem) into `rd` (clobbers `tmp1`, `tmp2`). */
static void emit_load_op(Arm64Emitter *e, int rd, int tmp1, int tmp2,
                         const ZydisDecodedOperand *op, uint64_t next_rip) {
    if (op->type == ZYDIS_OPERAND_TYPE_REGISTER) {
        emit_load_reg(e, rd, op->reg.value);
    } else if (op->type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
        uint64_t v = op->imm.is_signed ? (uint64_t)op->imm.value.s : op->imm.value.u;
        a64_mov_imm64(e, rd, v);
    } else if (op->type == ZYDIS_OPERAND_TYPE_MEMORY) {
        emit_load_mem(e, rd, tmp1, tmp2, op, next_rip);
    }
}

/* Return pinned ARM64 reg if `op` is a 64-bit pinned GPR, else load into `fallback`. */
static int emit_get_op_readonly(Arm64Emitter *e, const ZydisDecodedOperand *op, int width_bits,
                                int fallback, int tmp1, int tmp2, uint64_t next_rip) {
    if (op->type == ZYDIS_OPERAND_TYPE_REGISTER && width_bits == 64) {
        unsigned bits = 0; int hi8 = 0;
        int idx = zydis_reg_to_gpr(op->reg.value, &bits, &hi8);
        int p = gpr_pinned_reg(idx);
        if (p >= 0 && bits == 64) return p;
    }
    emit_load_op(e, fallback, tmp1, tmp2, op, next_rip);
    return fallback;
}

static void emit_store_op(Arm64Emitter *e, const ZydisDecodedOperand *op, int rs,
                          int tmp1, int tmp2, uint64_t next_rip) {
    if (op->type == ZYDIS_OPERAND_TYPE_REGISTER) {
        emit_store_reg(e, op->reg.value, rs, tmp1);
    } else if (op->type == ZYDIS_OPERAND_TYPE_MEMORY) {
        emit_store_mem(e, op, rs, tmp1, tmp2, next_rip);
    }
}

/* ---- Inline ARM64 Condition Codes & RFLAGS Materialization ---- */

static int mnemonic_to_x86_cc(ZydisMnemonic m) {
    switch (m) {
    case ZYDIS_MNEMONIC_JO:  case ZYDIS_MNEMONIC_SETO:  case ZYDIS_MNEMONIC_CMOVO:  return 0x0;
    case ZYDIS_MNEMONIC_JNO: case ZYDIS_MNEMONIC_SETNO: case ZYDIS_MNEMONIC_CMOVNO: return 0x1;
    case ZYDIS_MNEMONIC_JB:  case ZYDIS_MNEMONIC_SETB:  case ZYDIS_MNEMONIC_CMOVB:  return 0x2;
    case ZYDIS_MNEMONIC_JNB: case ZYDIS_MNEMONIC_SETNB: case ZYDIS_MNEMONIC_CMOVNB: return 0x3;
    case ZYDIS_MNEMONIC_JZ:  case ZYDIS_MNEMONIC_SETZ:  case ZYDIS_MNEMONIC_CMOVZ:  return 0x4;
    case ZYDIS_MNEMONIC_JNZ: case ZYDIS_MNEMONIC_SETNZ: case ZYDIS_MNEMONIC_CMOVNZ: return 0x5;
    case ZYDIS_MNEMONIC_JBE: case ZYDIS_MNEMONIC_SETBE: case ZYDIS_MNEMONIC_CMOVBE: return 0x6;
    case ZYDIS_MNEMONIC_JNBE:case ZYDIS_MNEMONIC_SETNBE:case ZYDIS_MNEMONIC_CMOVNBE:return 0x7;
    case ZYDIS_MNEMONIC_JS:  case ZYDIS_MNEMONIC_SETS:  case ZYDIS_MNEMONIC_CMOVS:  return 0x8;
    case ZYDIS_MNEMONIC_JNS: case ZYDIS_MNEMONIC_SETNS: case ZYDIS_MNEMONIC_CMOVNS: return 0x9;
    case ZYDIS_MNEMONIC_JP:  case ZYDIS_MNEMONIC_SETP:  case ZYDIS_MNEMONIC_CMOVP:  return 0xA;
    case ZYDIS_MNEMONIC_JNP: case ZYDIS_MNEMONIC_SETNP: case ZYDIS_MNEMONIC_CMOVNP: return 0xB;
    case ZYDIS_MNEMONIC_JL:  case ZYDIS_MNEMONIC_SETL:  case ZYDIS_MNEMONIC_CMOVL:  return 0xC;
    case ZYDIS_MNEMONIC_JNL: case ZYDIS_MNEMONIC_SETNL: case ZYDIS_MNEMONIC_CMOVNL: return 0xD;
    case ZYDIS_MNEMONIC_JLE: case ZYDIS_MNEMONIC_SETLE: case ZYDIS_MNEMONIC_CMOVLE: return 0xE;
    case ZYDIS_MNEMONIC_JNLE:case ZYDIS_MNEMONIC_SETNLE:case ZYDIS_MNEMONIC_CMOVNLE:return 0xF;
    default: return -1;
    }
}

/* Map x86 cc (0..15) to native ARM64 cc after SUBS (kind=0), ADDS (kind=1), or ANDS/TST (kind=2).
 * Returns -1 if parity (P/NP) is needed (must fall back to cpu->rflags). */
static int x86_cc_to_a64_cc(int x86_cc, int kind) {
    if (x86_cc == 0xA || x86_cc == 0xB) return -1; /* PF/NPF not in ARM64 NZCV */
    if (kind == 0) { /* SUBS / CMP: ARM64 C = !x86_CF */
        static const int map[16] = {
            A64_CC_VS, A64_CC_VC, A64_CC_CC, A64_CC_CS,
            A64_CC_EQ, A64_CC_NE, A64_CC_LS, A64_CC_HI,
            A64_CC_MI, A64_CC_PL, -1,        -1,
            A64_CC_LT, A64_CC_GE, A64_CC_LE, A64_CC_GT
        };
        return map[x86_cc];
    }
    if (kind == 1) { /* ADDS: ARM64 C = x86_CF */
        if (x86_cc == 0x2) return A64_CC_CS; /* JB  (CF=1) */
        if (x86_cc == 0x3) return A64_CC_CC; /* JAE (CF=0) */
        if (x86_cc == 0x6 || x86_cc == 0x7) return -1; /* CF|ZF with non-inverted C */
        static const int map[16] = {
            A64_CC_VS, A64_CC_VC, A64_CC_CS, A64_CC_CC,
            A64_CC_EQ, A64_CC_NE, -1,        -1,
            A64_CC_MI, A64_CC_PL, -1,        -1,
            A64_CC_LT, A64_CC_GE, A64_CC_LE, A64_CC_GT
        };
        return map[x86_cc];
    }
    /* kind == 2: ANDS / TST / logic (CF=0, OF=0) */
    switch (x86_cc) {
    case 0x4: return A64_CC_EQ;
    case 0x5: return A64_CC_NE;
    case 0x8: return A64_CC_MI;
    case 0x9: return A64_CC_PL;
    case 0xC: return A64_CC_MI; /* L: SF^0 = SF */
    case 0xD: return A64_CC_PL; /* GE: !(SF^0) = !SF */
    case 0xE: return A64_CC_LE; /* LE: ZF|SF (V=0 so ARM LE = Z || N) */
    case 0xF: return A64_CC_GT; /* G: !ZF && !SF (V=0 so ARM GT = !Z && !N) */
    default:  return -1;
    }
}

/* Inline ARM64 RFLAGS materialization right after 32/64-bit SUBS (kind=0), ADDS (kind=1),
 * or ANDS (kind=2), using hardware NZCV + fast inline parity (ZERO C function calls!).
 * Inputs: `res_reg` holds the result (for PF), `a_reg` & `b_reg` optional for AF (pass -1 for logic).
 * Clobbers: `t1`, `t2`, `t3`. */
static void emit_materialize_rflags_inline(Arm64Emitter *e, int kind, int res_reg,
                                           int a_reg, int b_reg, int t1, int t2, int t3) {
    /* Read NZCV into t1: N=bit31, Z=bit30, C=bit29, V=bit28 */
    a64_emit(e, 0xD53B4200u | (uint32_t)(t1 & 31)); /* MRS t1, NZCV */

    /* Load existing rflags and clear CF(0)|PF(2)|AF(4)|ZF(6)|SF(7)|OF(11) = 0x8D5 */
    a64_ldr_uimm(e, 8, t2, A64_X19, (uint32_t)offsetof(GuestCpuState, rflags));
    a64_movz(e, 1, t3, 0x08D5u, 0);
    a64_bic_reg(e, 1, t2, t2, t3);

    /* SF (bit 7) <- N (bit 31) and ZF (bit 6) <- Z (bit 30): extract bits [31:30] -> shift left 6 */
    a64_ubfx(e, 1, t3, t1, 30, 2);
    a64_orr_lsl(e, 1, t2, t2, t3, 6);

    if (kind == 0 || kind == 1) {
        /* OF (bit 11) <- V (bit 28) */
        a64_ubfx(e, 1, t3, t1, 28, 1);
        a64_orr_lsl(e, 1, t2, t2, t3, 11);

        /* CF (bit 0) <- C (bit 29) for ADDS, or !C for SUBS */
        a64_ubfx(e, 1, t3, t1, 29, 1);
        if (kind == 0) {
            a64_movz(e, 1, t1, 1, 0);
            a64_eor_reg(e, 1, t3, t3, t1);
        }
        a64_orr_reg(e, 1, t2, t2, t3);

        /* AF (bit 4) <- ((a ^ b ^ res) & 0x10) */
        if (a_reg >= 0 && b_reg >= 0) {
            a64_eor_reg(e, 0, t3, a_reg, b_reg);
            a64_eor_reg(e, 0, t3, t3, res_reg);
            a64_ubfx(e, 1, t3, t3, 4, 1);
            a64_orr_lsl(e, 1, t2, t2, t3, 4);
        }
    }

    /* PF (bit 2): even parity of low 8 bits of res_reg */
    a64_eor_lsr(e, 0, t3, res_reg, res_reg, 4);
    a64_eor_lsr(e, 0, t3, t3, t3, 2);
    a64_eor_lsr(e, 0, t3, t3, t3, 1);
    a64_mvn_reg(e, 0, t3, t3);
    a64_ubfx(e, 1, t3, t3, 0, 1);
    a64_orr_lsl(e, 1, t2, t2, t3, 2);

    a64_str_uimm(e, 8, t2, A64_X19, (uint32_t)offsetof(GuestCpuState, rflags));
}

static void emit_eval_x86_cc(Arm64Emitter *e, int rd, int t1, int t2, int x86_cc) {
    a64_ldr_uimm(e, 8, t1, A64_X19, (uint32_t)offsetof(GuestCpuState, rflags));
    switch (x86_cc & 0xE) {
    case 0x0: a64_ubfx(e, 1, rd, t1, 11, 1); break;
    case 0x2: a64_ubfx(e, 1, rd, t1, 0, 1);  break;
    case 0x4: a64_ubfx(e, 1, rd, t1, 6, 1);  break;
    case 0x6:
        a64_ubfx(e, 1, rd, t1, 0, 1);
        a64_ubfx(e, 1, t2, t1, 6, 1);
        a64_orr_reg(e, 1, rd, rd, t2);
        break;
    case 0x8: a64_ubfx(e, 1, rd, t1, 7, 1);  break;
    case 0xA: a64_ubfx(e, 1, rd, t1, 2, 1);  break;
    case 0xC:
        a64_ubfx(e, 1, rd, t1, 7, 1);
        a64_ubfx(e, 1, t2, t1, 11, 1);
        a64_eor_reg(e, 1, rd, rd, t2);
        break;
    case 0xE:
        a64_ubfx(e, 1, rd, t1, 7, 1);
        a64_ubfx(e, 1, t2, t1, 11, 1);
        a64_eor_reg(e, 1, rd, rd, t2);
        a64_ubfx(e, 1, t2, t1, 6, 1);
        a64_orr_reg(e, 1, rd, rd, t2);
        break;
    default:
        a64_movz(e, 1, rd, 0, 0);
        break;
    }
    if (x86_cc & 1) {
        a64_movz(e, 1, t2, 1, 0);
        a64_eor_reg(e, 1, rd, rd, t2);
    }
}

/* ---- Block Exit & Direct / Indirect Chaining ---- */

/* Exit back to C dispatcher (`_jit_exit_to_c` via BR X27). */
static void emit_exit_to_c(Arm64Emitter *e, int rip_reg, int link_ptr_reg, uint64_t exit_reason) {
    a64_str_uimm(e, 8, rip_reg, A64_X19, (uint32_t)offsetof(GuestCpuState, rip));
    if (link_ptr_reg >= 0) {
        a64_str_uimm(e, 8, link_ptr_reg, A64_X19, (uint32_t)offsetof(GuestCpuState, exit_arg));
    } else {
        a64_str_uimm(e, 8, A64_XZR, A64_X19, (uint32_t)offsetof(GuestCpuState, exit_arg));
    }
    emit_stat_count(e, JIT_STAT_EXIT, NULL);
    a64_movz(e, 1, A64_X0, (uint16_t)exit_reason, 0);
    a64_str_uimm(e, 8, A64_X0, A64_X19, (uint32_t)offsetof(GuestCpuState, exit_reason));
    a64_br(e, A64_X27);
}

static void emit_exit_to_c_imm(Arm64Emitter *e, uint64_t next_rip, uint64_t exit_reason) {
    a64_mov_imm64(e, A64_X9, next_rip);
    emit_exit_to_c(e, A64_X9, -1, exit_reason);
}

/* Direct chain to compile-time-known `target_rip`.
 *  - Self-loop (`target_rip == start_rip`): single `B` back to block offset 0!
 *  - Already compiled target in MAP_JIT cache: single direct `B target_code`!
 *  - Not-yet-compiled target: atomic `JitLinkSlot` (patched on 1st miss -> 3-insn `BR` forever).
 *  - HLE thunk / return sentinel: exit cleanly to C.
 */
static void emit_direct_chain(Arm64Emitter *e, uint64_t start_rip, uint8_t *code_start,
                              uint64_t target_rip) {
    if (target_rip == start_rip) {
        int32_t rel = -(int32_t)a64_tell(e);
        a64_b(e, rel);
        return;
    }
    if (guest_cpu_is_thunk(target_rip) || target_rip == JIT_RETURN_SENTINEL) {
        emit_exit_to_c_imm(e, target_rip, GUEST_EXIT_NEXT);
        return;
    }
    JitBlockFn existing = jit_lookup_lockfree(target_rip);
    if (existing) {
        intptr_t cur_pc = (intptr_t)(code_start + a64_tell(e));
        intptr_t diff   = (intptr_t)existing - cur_pc;
        if (diff >= -(128 * 1024 * 1024) && diff < (128 * 1024 * 1024)) {
            a64_b(e, (int32_t)diff);
            g_jit.direct_chains++;
            return;
        }
    }
    if (g_jit.link_used < g_jit.link_cap) {
        JitLinkSlot *slot = &g_jit.links[g_jit.link_used++];
        slot->target_rip = target_rip;
        slot->code = existing;
        slot->gen = __atomic_load_n(&g_jit.cache_gen, __ATOMIC_RELAXED);
        /* Patchable placeholder: `B +4` (falls through to the slot sequence below). Once the
         * target is compiled, jit_resolve_link() rewrites it in place to a direct `B target`,
         * so this edge costs ONE instruction forever after. B -> B is one of the instruction
         * pairs the ARMv8 ARM allows to be modified while other cores may execute it. */
        slot->patch_site = existing ? NULL : (uint32_t *)(void *)(code_start + a64_tell(e));
        if (!existing) a64_b(e, 4);
        a64_mov_imm64(e, A64_X17, (uint64_t)(uintptr_t)slot);
        a64_ldr_uimm(e, 8, A64_X16, A64_X17, 0);
        size_t cbz_pos = a64_tell(e);
        a64_cbz(e, 1, A64_X16, 0); /* patched to miss_label */
        a64_br(e, A64_X16);
        size_t miss_pos = a64_tell(e);
        a64_patch32(e, cbz_pos, 0xB4000000u | ((((uint32_t)((miss_pos - cbz_pos) >> 2)) & 0x7FFFFu) << 5) | A64_X16);
        a64_mov_imm64(e, A64_X9, target_rip);
        emit_exit_to_c(e, A64_X9, A64_X17, GUEST_EXIT_NEXT);
        return;
    }
    emit_exit_to_c_imm(e, target_rip, GUEST_EXIT_NEXT);
}

/* Indirect dispatch (RET / JMP reg / CALL reg) with target RIP in `rip_reg` (must be X9):
 * Checks thread-local 4096-entry direct-mapped cache in X28 inline in 6 ARM64 instructions! */
static void emit_indirect_chain(Arm64Emitter *e, int rip_reg) {
    if (rip_reg != A64_X9) a64_mov_reg(e, 1, A64_X9, rip_reg);
    a64_eor_lsr(e, 1, A64_X10, A64_X9, A64_X9, 12);
    a64_and_mask_low(e, 1, A64_X10, A64_X10, JIT_FAST_CACHE_BITS);
    a64_add_lsl(e, 1, A64_X10, A64_X28, A64_X10, 4); /* * 16 bytes */
    a64_ldp_off(e, A64_X11, A64_X16, A64_X10, 0);
    a64_subs_reg(e, 1, A64_XZR, A64_X11, A64_X9);
    size_t bne_pos = a64_tell(e);
    a64_b_cond(e, A64_CC_NE, 0); /* patched below */
    a64_br(e, A64_X16);
    size_t miss_pos = a64_tell(e);
    a64_patch32(e, bne_pos, 0x54000000u | ((((uint32_t)((miss_pos - bne_pos) >> 2)) & 0x7FFFFu) << 5) | A64_CC_NE);
    emit_exit_to_c(e, A64_X9, -1, GUEST_EXIT_NEXT);
}

/* Emit a call to `jit_exec_slow_op(cpu, &g_jit.slow_ops[slot])` with pinned GPR sync. */
static int emit_slow_op_call(Arm64Emitter *e, const ZydisDecodedInstruction *in,
                             const ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT],
                             uint64_t rip, uint64_t next_rip) {
    if (g_jit.slow_used >= g_jit.slow_cap) return -1;
    JitSlowOp *slot = &g_jit.slow_ops[g_jit.slow_used++];
    slot->insn = *in;
    memcpy(slot->ops, ops, sizeof(slot->ops));
    slot->rip = rip;
    slot->next_rip = next_rip;
    g_jit.slow_op_count++;

    emit_sync_pinned_out(e);
    jit_stats_context(rip, in);
    emit_stat_count(e, JIT_STAT_SLOW, NULL);
    a64_mov_reg(e, 1, A64_X0, A64_X19);
    a64_mov_imm64(e, A64_X1, (uint64_t)(uintptr_t)slot);
    a64_call_abs(e, (uintptr_t)jit_exec_slow_op);
    emit_sync_pinned_in(e);

    size_t skip_trap = a64_tell(e);
    a64_cbz(e, 0, A64_X0, 0);
    emit_exit_to_c_imm(e, rip, GUEST_EXIT_TRAP);
    size_t after_trap = a64_tell(e);
    a64_patch32(e, skip_trap, 0x34000000u | ((((uint32_t)((after_trap - skip_trap) >> 2)) & 0x7FFFFu) << 5) | A64_X0);
    return 0;
}

/* ---- Native ARM64 Scalar FP & 128/256-bit NEON Lowering for Hot SSE / SSE2 / SSE4.1 / AVX ---- */

static inline int is_xmm_reg(const ZydisDecodedOperand *op, int *idx_out) {
    if (op->type != ZYDIS_OPERAND_TYPE_REGISTER) return 0;
    if (op->reg.value >= ZYDIS_REGISTER_XMM0 && op->reg.value <= ZYDIS_REGISTER_XMM15) {
        *idx_out = (int)(op->reg.value - ZYDIS_REGISTER_XMM0);
        return 1;
    }
    return 0;
}

static inline int is_vec_reg(const ZydisDecodedOperand *op, int *idx_out, int *is_ymm_out) {
    if (op->type != ZYDIS_OPERAND_TYPE_REGISTER) return 0;
    if (op->reg.value >= ZYDIS_REGISTER_XMM0 && op->reg.value <= ZYDIS_REGISTER_XMM15) {
        *idx_out = (int)(op->reg.value - ZYDIS_REGISTER_XMM0);
        if (is_ymm_out) *is_ymm_out = 0;
        return 1;
    }
    if (op->reg.value >= ZYDIS_REGISTER_YMM0 && op->reg.value <= ZYDIS_REGISTER_YMM15) {
        *idx_out = (int)(op->reg.value - ZYDIS_REGISTER_YMM0);
        if (is_ymm_out) *is_ymm_out = 1;
        return 1;
    }
    return 0;
}

static void emit_load_fp_mem(Arm64Emitter *e, int vt, int bytes, const ZydisDecodedOperand *op, uint64_t next_rip) {
    const int no_seg = (op->mem.segment != ZYDIS_REGISTER_FS && op->mem.segment != ZYDIS_REGISTER_GS);
    const int64_t disp = op->mem.disp.has_displacement ? op->mem.disp.value : 0;

    if (no_seg && op->mem.base != ZYDIS_REGISTER_NONE &&
        op->mem.base != ZYDIS_REGISTER_RIP && op->mem.base != ZYDIS_REGISTER_EIP) {
        if (op->mem.index == ZYDIS_REGISTER_NONE && disp >= 0 && (disp % bytes) == 0 && (disp / bytes) < 4096) {
            int b = emit_get_reg64_readonly(e, op->mem.base, A64_X10);
            if (bytes == 16) a64_ldr_q_uimm(e, vt, b, (uint32_t)disp);
            else if (bytes == 8) a64_ldr_d_uimm(e, vt, b, (uint32_t)disp);
            else a64_ldr_s_uimm(e, vt, b, (uint32_t)disp);
            return;
        }
        if (bytes == 16 && op->mem.index != ZYDIS_REGISTER_NONE && disp == 0 && op->mem.scale == 1) {
            int b = emit_get_reg64_readonly(e, op->mem.base, A64_X10);
            int idx = emit_get_reg64_readonly(e, op->mem.index, A64_X11);
            a64_ldr_q_reg(e, vt, b, idx);
            return;
        }
    }
    emit_ea(e, A64_X10, A64_X11, op, next_rip);
    if (bytes == 16) a64_ldr_q_uimm(e, vt, A64_X10, 0);
    else if (bytes == 8) a64_ldr_d_uimm(e, vt, A64_X10, 0);
    else a64_ldr_s_uimm(e, vt, A64_X10, 0);
}

static void emit_store_fp_mem(Arm64Emitter *e, int vt, int bytes, const ZydisDecodedOperand *op, uint64_t next_rip) {
    const int no_seg = (op->mem.segment != ZYDIS_REGISTER_FS && op->mem.segment != ZYDIS_REGISTER_GS);
    const int64_t disp = op->mem.disp.has_displacement ? op->mem.disp.value : 0;

    if (no_seg && op->mem.base != ZYDIS_REGISTER_NONE &&
        op->mem.base != ZYDIS_REGISTER_RIP && op->mem.base != ZYDIS_REGISTER_EIP) {
        if (op->mem.index == ZYDIS_REGISTER_NONE && disp >= 0 && (disp % bytes) == 0 && (disp / bytes) < 4096) {
            int b = emit_get_reg64_readonly(e, op->mem.base, A64_X10);
            if (bytes == 16) a64_str_q_uimm(e, vt, b, (uint32_t)disp);
            else if (bytes == 8) a64_str_d_uimm(e, vt, b, (uint32_t)disp);
            else a64_str_s_uimm(e, vt, b, (uint32_t)disp);
            return;
        }
        if (bytes == 16 && op->mem.index != ZYDIS_REGISTER_NONE && disp == 0 && op->mem.scale == 1) {
            int b = emit_get_reg64_readonly(e, op->mem.base, A64_X10);
            int idx = emit_get_reg64_readonly(e, op->mem.index, A64_X11);
            a64_str_q_reg(e, vt, b, idx);
            return;
        }
    }
    emit_ea(e, A64_X10, A64_X11, op, next_rip);
    if (bytes == 16) a64_str_q_uimm(e, vt, A64_X10, 0);
    else if (bytes == 8) a64_str_d_uimm(e, vt, A64_X10, 0);
    else a64_str_s_uimm(e, vt, A64_X10, 0);
}

static void emit_load_xmm_op(Arm64Emitter *e, int vt, int bytes, const ZydisDecodedOperand *op, uint64_t next_rip) {
    int xidx = 0;
    if (is_vec_reg(op, &xidx, NULL)) {
        if (bytes == 16) a64_ldr_q_uimm(e, vt, A64_X19, xmm_off(xidx));
        else if (bytes == 8) a64_ldr_d_uimm(e, vt, A64_X19, xmm_off(xidx));
        else a64_ldr_s_uimm(e, vt, A64_X19, xmm_off(xidx));
    } else {
        emit_load_fp_mem(e, vt, bytes, op, next_rip);
    }
}

static void emit_zero_ymm_upper(Arm64Emitter *e, int xidx) {
    const uint32_t off = xmm_off(xidx) + 16u;
    if (off <= 504u) {
        a64_stp_off(e, A64_XZR, A64_XZR, A64_X19, (int)off);
    } else {
        /* ARM64 STP signed imm7 max is +504 (0x1F8); YMM10..15 upper halves live at
         * 0x210..0x2B0 (+528..+688), which silently wrapped negative in STP and zeroed
         * memory before GuestCpuState on the host heap. */
        a64_str_uimm(e, 8, A64_XZR, A64_X19, off);
        a64_str_uimm(e, 8, A64_XZR, A64_X19, off + 8u);
    }
}

static void emit_load_vec_op(Arm64Emitter *e, int v_lo, int v_hi, int is256,
                             const ZydisDecodedOperand *op, uint64_t next_rip) {
    int idx = 0;
    if (is_vec_reg(op, &idx, NULL)) {
        a64_ldr_q_uimm(e, v_lo, A64_X19, xmm_off(idx));
        if (is256) a64_ldr_q_uimm(e, v_hi, A64_X19, xmm_off(idx) + 16u);
        return;
    }
    if (!is256) {
        emit_load_fp_mem(e, v_lo, 16, op, next_rip);
        return;
    }
    const int no_seg = (op->mem.segment != ZYDIS_REGISTER_FS && op->mem.segment != ZYDIS_REGISTER_GS);
    const int64_t disp = op->mem.disp.has_displacement ? op->mem.disp.value : 0;
    if (no_seg && op->mem.base != ZYDIS_REGISTER_NONE &&
        op->mem.base != ZYDIS_REGISTER_RIP && op->mem.base != ZYDIS_REGISTER_EIP &&
        op->mem.index == ZYDIS_REGISTER_NONE && disp >= 0 && (disp % 16) == 0 && ((disp + 16) / 16) < 4096) {
        int b = emit_get_reg64_readonly(e, op->mem.base, A64_X10);
        a64_ldr_q_uimm(e, v_lo, b, (uint32_t)disp);
        a64_ldr_q_uimm(e, v_hi, b, (uint32_t)(disp + 16));
        return;
    }
    emit_ea(e, A64_X10, A64_X11, op, next_rip);
    a64_ldr_q_uimm(e, v_lo, A64_X10, 0);
    a64_ldr_q_uimm(e, v_hi, A64_X10, 16);
}

static void emit_store_vec_mem(Arm64Emitter *e, int v_lo, int v_hi, int is256,
                               const ZydisDecodedOperand *op, uint64_t next_rip) {
    if (!is256) {
        emit_store_fp_mem(e, v_lo, 16, op, next_rip);
        return;
    }
    const int no_seg = (op->mem.segment != ZYDIS_REGISTER_FS && op->mem.segment != ZYDIS_REGISTER_GS);
    const int64_t disp = op->mem.disp.has_displacement ? op->mem.disp.value : 0;
    if (no_seg && op->mem.base != ZYDIS_REGISTER_NONE &&
        op->mem.base != ZYDIS_REGISTER_RIP && op->mem.base != ZYDIS_REGISTER_EIP &&
        op->mem.index == ZYDIS_REGISTER_NONE && disp >= 0 && (disp % 16) == 0 && ((disp + 16) / 16) < 4096) {
        int b = emit_get_reg64_readonly(e, op->mem.base, A64_X10);
        a64_str_q_uimm(e, v_lo, b, (uint32_t)disp);
        a64_str_q_uimm(e, v_hi, b, (uint32_t)(disp + 16));
        return;
    }
    emit_ea(e, A64_X10, A64_X11, op, next_rip);
    a64_str_q_uimm(e, v_lo, A64_X10, 0);
    a64_str_q_uimm(e, v_hi, A64_X10, 16);
}

static void emit_store_vec_dst(Arm64Emitter *e, int v_lo, int v_hi, int is256, int is_vex, int dst_idx) {
    a64_str_q_uimm(e, v_lo, A64_X19, xmm_off(dst_idx));
    if (is256) a64_str_q_uimm(e, v_hi, A64_X19, xmm_off(dst_idx) + 16u);
    else if (is_vex) emit_zero_ymm_upper(e, dst_idx);
}

/* Shuffle 4x32-bit lanes of `vs` into `vd` (requires `vd != vs`). */
static void emit_shuffle_4s_lane(Arm64Emitter *e, int vd, int vs, uint8_t imm) {
    if (imm == 0xE4u) { a64_vorr16b(e, vd, vs, vs); return; }
    if (imm == 0x00u || imm == 0x55u || imm == 0xAAu || imm == 0xFFu) {
        a64_vdup_elem(e, 2, vd, vs, imm & 3u);
        return;
    }
    if (imm == 0xA0u) { a64_vtrn1(e, 2, vd, vs, vs); return; }
    if (imm == 0xF5u) { a64_vtrn2(e, 2, vd, vs, vs); return; }
    if (imm == 0x4Eu) { a64_vext16b(e, vd, vs, vs, 8u); return; }
    if (imm == 0xB1u) { a64_vrev64(e, 2, vd, vs); return; }
    for (unsigned i = 0; i < 4u; ++i) {
        a64_vins_elem(e, 2, vd, i, vs, (imm >> (i * 2u)) & 3u);
    }
}

/* Immediate lane blend: picks `vb[i]` when bit i of `mask` is 1, else `va[i]`. Returns output vreg. */
static int emit_blend_lane(Arm64Emitter *e, int sc, unsigned lanes, int va, int vb, uint8_t mask) {
    unsigned pc = 0;
    for (unsigned i = 0; i < lanes; ++i) pc += (mask >> i) & 1u;
    if (pc == 0u) return va;
    if (pc == lanes) return vb;
    if (pc <= lanes / 2u) {
        for (unsigned i = 0; i < lanes; ++i) {
            if ((mask >> i) & 1u) a64_vins_elem(e, sc, va, i, vb, i);
        }
        return va;
    }
    for (unsigned i = 0; i < lanes; ++i) {
        if (!((mask >> i) & 1u)) a64_vins_elem(e, sc, vb, i, va, i);
    }
    return vb;
}

/* Exact x86 CMPPS/CMPPD/CMPSS/CMPSD predicate lowering (predicates 0..31 via `imm & 15`).
 * Requires `vd`, `vt1`, `vt2` distinct from `va` and `vb`. */
static void emit_cmpfp_lane(Arm64Emitter *e, int is_dbl, int vd, int va, int vb, int vt1, int vt2, uint8_t imm) {
    switch (imm & 15u) {
    case 0:  /* EQ_OQ */
        a64_vfcmeq(e, is_dbl, vd, va, vb);
        break;
    case 1:  /* LT_OS */
        a64_vfcmgt(e, is_dbl, vd, vb, va);
        break;
    case 2:  /* LE_OS */
        a64_vfcmge(e, is_dbl, vd, vb, va);
        break;
    case 3:  /* UNORD_Q */
        a64_vfcmeq(e, is_dbl, vt1, va, va);
        a64_vfcmeq(e, is_dbl, vt2, vb, vb);
        a64_vand16b(e, vd, vt1, vt2);
        a64_vnot16b(e, vd, vd);
        break;
    case 4:  /* NEQ_UQ */
        a64_vfcmeq(e, is_dbl, vd, va, vb);
        a64_vnot16b(e, vd, vd);
        break;
    case 5:  /* NLT_US */
        a64_vfcmgt(e, is_dbl, vd, vb, va);
        a64_vnot16b(e, vd, vd);
        break;
    case 6:  /* NLE_US */
        a64_vfcmge(e, is_dbl, vd, vb, va);
        a64_vnot16b(e, vd, vd);
        break;
    case 7:  /* ORD_Q */
        a64_vfcmeq(e, is_dbl, vt1, va, va);
        a64_vfcmeq(e, is_dbl, vt2, vb, vb);
        a64_vand16b(e, vd, vt1, vt2);
        break;
    case 8:  /* EQ_UQ */
        a64_vfcmeq(e, is_dbl, vt1, va, va);
        a64_vfcmeq(e, is_dbl, vt2, vb, vb);
        a64_vand16b(e, vt1, vt1, vt2);
        a64_vnot16b(e, vt1, vt1);
        a64_vfcmeq(e, is_dbl, vd, va, vb);
        a64_vorr16b(e, vd, vd, vt1);
        break;
    case 9:  /* NGE_US */
        a64_vfcmge(e, is_dbl, vd, va, vb);
        a64_vnot16b(e, vd, vd);
        break;
    case 10: /* NGT_US */
        a64_vfcmgt(e, is_dbl, vd, va, vb);
        a64_vnot16b(e, vd, vd);
        break;
    case 11: /* FALSE_OQ */
        a64_vmovi_zero(e, vd);
        break;
    case 12: /* NEQ_OQ */
        a64_vfcmeq(e, is_dbl, vt1, va, va);
        a64_vfcmeq(e, is_dbl, vt2, vb, vb);
        a64_vand16b(e, vt1, vt1, vt2);
        a64_vfcmeq(e, is_dbl, vt2, va, vb);
        a64_vbic16b(e, vd, vt1, vt2);
        break;
    case 13: /* GE_OS */
        a64_vfcmge(e, is_dbl, vd, va, vb);
        break;
    case 14: /* GT_OS */
        a64_vfcmgt(e, is_dbl, vd, va, vb);
        break;
    default: /* 15: TRUE_UQ */
        a64_vmovi_byte(e, vd, 0xFFu);
        break;
    }
}

/* Try to lower an SSE/SSE2/SSSE3/SSE4.1/AVX (128-bit XMM or 256-bit YMM) instruction
 * directly to native ARM64 FP/NEON. Returns 1 if handled inline, 0 for C fallback. */
static int try_emit_sse_inline(Arm64Emitter *e, const ZydisDecodedInstruction *in,
                               const ZydisDecodedOperand *ops, uint64_t next_rip) {
    const ZydisMnemonic m = in->mnemonic;
    const int is_vex = (in->encoding == ZYDIS_INSTRUCTION_ENCODING_VEX);

    int dst_x = -1, dst_ymm = 0, src1_x = -1, src1_ymm = 0, src2_x = -1;
    const int dst_is_v = is_vec_reg(&ops[0], &dst_x, &dst_ymm);
    const int dst_is_x = dst_is_v && !dst_ymm;
    const int is256 = (ops[0].size == 256) || (in->operand_count_visible >= 2 && ops[1].size == 256);

    switch (m) {
    /* ---- 128/256-bit Vector Moves ---- */
    case ZYDIS_MNEMONIC_MOVAPS: case ZYDIS_MNEMONIC_MOVUPS:
    case ZYDIS_MNEMONIC_MOVAPD: case ZYDIS_MNEMONIC_MOVUPD:
    case ZYDIS_MNEMONIC_MOVDQA: case ZYDIS_MNEMONIC_MOVDQU:
    case ZYDIS_MNEMONIC_MOVNTDQ: case ZYDIS_MNEMONIC_MOVNTPS:
    case ZYDIS_MNEMONIC_MOVNTPD: case ZYDIS_MNEMONIC_MOVNTDQA:
    case ZYDIS_MNEMONIC_LDDQU:
    case ZYDIS_MNEMONIC_VMOVAPS: case ZYDIS_MNEMONIC_VMOVUPS:
    case ZYDIS_MNEMONIC_VMOVAPD: case ZYDIS_MNEMONIC_VMOVUPD:
    case ZYDIS_MNEMONIC_VMOVDQA: case ZYDIS_MNEMONIC_VMOVDQU:
    case ZYDIS_MNEMONIC_VMOVNTDQ: case ZYDIS_MNEMONIC_VMOVNTPS:
    case ZYDIS_MNEMONIC_VMOVNTPD: case ZYDIS_MNEMONIC_VMOVNTDQA:
    case ZYDIS_MNEMONIC_VLDDQU:
        if (dst_is_v) {
            emit_load_vec_op(e, 0, 1, is256, &ops[1], next_rip);
            emit_store_vec_dst(e, 0, 1, is256, is_vex, dst_x);
            return 1;
        } else if (is_vec_reg(&ops[1], &src1_x, &src1_ymm)) {
            a64_ldr_q_uimm(e, 0, A64_X19, xmm_off(src1_x));
            if (is256) a64_ldr_q_uimm(e, 1, A64_X19, xmm_off(src1_x) + 16u);
            emit_store_vec_mem(e, 0, 1, is256, &ops[0], next_rip);
            return 1;
        }
        return 0;

    /* ---- Scalar Moves (MOVSS / MOVSD / VMOVSS / VMOVSD) ---- */
    case ZYDIS_MNEMONIC_MOVSS:
    case ZYDIS_MNEMONIC_MOVSD: {
        const int sz = (m == ZYDIS_MNEMONIC_MOVSD) ? 8 : 4;
        if (dst_is_x && is_xmm_reg(&ops[1], &src1_x)) {
            if (dst_x != src1_x) {
                if (sz == 8) { a64_ldr_d_uimm(e, 0, A64_X19, xmm_off(src1_x)); a64_str_d_uimm(e, 0, A64_X19, xmm_off(dst_x)); }
                else         { a64_ldr_s_uimm(e, 0, A64_X19, xmm_off(src1_x)); a64_str_s_uimm(e, 0, A64_X19, xmm_off(dst_x)); }
            }
            return 1;
        }
        if (dst_is_x && ops[1].type == ZYDIS_OPERAND_TYPE_MEMORY) {
            emit_load_fp_mem(e, 0, sz, &ops[1], next_rip);
            a64_str_q_uimm(e, 0, A64_X19, xmm_off(dst_x));
            return 1;
        }
        if (ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY && is_xmm_reg(&ops[1], &src1_x)) {
            if (sz == 8) a64_ldr_d_uimm(e, 0, A64_X19, xmm_off(src1_x));
            else         a64_ldr_s_uimm(e, 0, A64_X19, xmm_off(src1_x));
            emit_store_fp_mem(e, 0, sz, &ops[0], next_rip);
            return 1;
        }
        return 0;
    }

    case ZYDIS_MNEMONIC_VMOVSS:
    case ZYDIS_MNEMONIC_VMOVSD: {
        const int sz = (m == ZYDIS_MNEMONIC_VMOVSD) ? 8 : 4;
        if (in->operand_count_visible == 2 && dst_is_x && ops[1].type == ZYDIS_OPERAND_TYPE_MEMORY) {
            emit_load_fp_mem(e, 0, sz, &ops[1], next_rip);
            a64_str_q_uimm(e, 0, A64_X19, xmm_off(dst_x));
            emit_zero_ymm_upper(e, dst_x);
            return 1;
        }
        if (in->operand_count_visible == 2 && ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY && is_xmm_reg(&ops[1], &src1_x)) {
            if (sz == 8) a64_ldr_d_uimm(e, 0, A64_X19, xmm_off(src1_x));
            else         a64_ldr_s_uimm(e, 0, A64_X19, xmm_off(src1_x));
            emit_store_fp_mem(e, 0, sz, &ops[0], next_rip);
            return 1;
        }
        if (in->operand_count_visible == 3 && dst_is_x && is_xmm_reg(&ops[1], &src1_x) && is_xmm_reg(&ops[2], &src2_x)) {
            a64_ldr_q_uimm(e, 0, A64_X19, xmm_off(src1_x));
            if (sz == 8) { a64_ldr_d_uimm(e, 1, A64_X19, xmm_off(src2_x)); a64_vins_d0(e, 0, 1); }
            else         { a64_ldr_s_uimm(e, 1, A64_X19, xmm_off(src2_x)); a64_vins_s0(e, 0, 1); }
            a64_str_q_uimm(e, 0, A64_X19, xmm_off(dst_x));
            emit_zero_ymm_upper(e, dst_x);
            return 1;
        }
        return 0;
    }

    /* ---- MOVD / MOVQ / VMOVD / VMOVQ ---- */
    case ZYDIS_MNEMONIC_MOVD: case ZYDIS_MNEMONIC_MOVQ:
    case ZYDIS_MNEMONIC_VMOVD: case ZYDIS_MNEMONIC_VMOVQ: {
        const int is64 = (m == ZYDIS_MNEMONIC_MOVQ || m == ZYDIS_MNEMONIC_VMOVQ);
        if (dst_is_x) {
            if (is_xmm_reg(&ops[1], &src1_x)) {
                if (is64) a64_ldr_d_uimm(e, 0, A64_X19, xmm_off(src1_x));
                else      a64_ldr_s_uimm(e, 0, A64_X19, xmm_off(src1_x));
            } else {
                emit_load_op(e, A64_X9, A64_X10, A64_X11, &ops[1], next_rip);
                a64_fmov_gp_to_fp(e, is64, 0, A64_X9);
            }
            a64_str_q_uimm(e, 0, A64_X19, xmm_off(dst_x));
            if (is_vex) emit_zero_ymm_upper(e, dst_x);
            return 1;
        } else if (is_xmm_reg(&ops[1], &src1_x)) {
            a64_ldr_uimm(e, is64 ? 8 : 4, A64_X9, A64_X19, xmm_off(src1_x));
            emit_store_op(e, &ops[0], A64_X9, A64_X10, A64_X11, next_rip);
            return 1;
        }
        return 0;
    }

    /* ---- 128/256-bit Bitwise Ops (XOR/AND/OR/ANDN) ---- */
    case ZYDIS_MNEMONIC_XORPS: case ZYDIS_MNEMONIC_XORPD: case ZYDIS_MNEMONIC_PXOR:
    case ZYDIS_MNEMONIC_ANDPS: case ZYDIS_MNEMONIC_ANDPD: case ZYDIS_MNEMONIC_PAND:
    case ZYDIS_MNEMONIC_ORPS:  case ZYDIS_MNEMONIC_ORPD:  case ZYDIS_MNEMONIC_POR:
    case ZYDIS_MNEMONIC_ANDNPS: case ZYDIS_MNEMONIC_ANDNPD: case ZYDIS_MNEMONIC_PANDN:
    case ZYDIS_MNEMONIC_VXORPS: case ZYDIS_MNEMONIC_VXORPD: case ZYDIS_MNEMONIC_VPXOR:
    case ZYDIS_MNEMONIC_VANDPS: case ZYDIS_MNEMONIC_VANDPD: case ZYDIS_MNEMONIC_VPAND:
    case ZYDIS_MNEMONIC_VORPS:  case ZYDIS_MNEMONIC_VORPD:  case ZYDIS_MNEMONIC_VPOR:
    case ZYDIS_MNEMONIC_VANDNPS: case ZYDIS_MNEMONIC_VANDNPD: case ZYDIS_MNEMONIC_VPANDN: {
        if (!dst_is_v) return 0;
        const ZydisDecodedOperand *lhs = is_vex ? &ops[1] : &ops[0];
        const ZydisDecodedOperand *rhs = is_vex ? &ops[2] : &ops[1];
        const int is_xor = (m == ZYDIS_MNEMONIC_XORPS || m == ZYDIS_MNEMONIC_XORPD || m == ZYDIS_MNEMONIC_PXOR ||
                            m == ZYDIS_MNEMONIC_VXORPS || m == ZYDIS_MNEMONIC_VXORPD || m == ZYDIS_MNEMONIC_VPXOR);
        if (is_xor && is_vec_reg(lhs, &src1_x, NULL) && is_vec_reg(rhs, &src2_x, NULL) && src1_x == src2_x) {
            a64_vmovi_zero(e, 0);
            emit_store_vec_dst(e, 0, 0, is256, is_vex, dst_x);
            return 1;
        }
        emit_load_vec_op(e, 0, 1, is256, lhs, next_rip);
        emit_load_vec_op(e, 2, 3, is256, rhs, next_rip);
        if (is_xor) {
            a64_veor16b(e, 0, 0, 2);
            if (is256) a64_veor16b(e, 1, 1, 3);
        } else if (m == ZYDIS_MNEMONIC_ANDPS || m == ZYDIS_MNEMONIC_ANDPD || m == ZYDIS_MNEMONIC_PAND ||
                   m == ZYDIS_MNEMONIC_VANDPS || m == ZYDIS_MNEMONIC_VANDPD || m == ZYDIS_MNEMONIC_VPAND) {
            a64_vand16b(e, 0, 0, 2);
            if (is256) a64_vand16b(e, 1, 1, 3);
        } else if (m == ZYDIS_MNEMONIC_ORPS || m == ZYDIS_MNEMONIC_ORPD || m == ZYDIS_MNEMONIC_POR ||
                   m == ZYDIS_MNEMONIC_VORPS || m == ZYDIS_MNEMONIC_VORPD || m == ZYDIS_MNEMONIC_VPOR) {
            a64_vorr16b(e, 0, 0, 2);
            if (is256) a64_vorr16b(e, 1, 1, 3);
        } else {
            /* ANDN: ~lhs & rhs = BIC(rhs, lhs) */
            a64_vbic16b(e, 0, 2, 0);
            if (is256) a64_vbic16b(e, 1, 3, 1);
        }
        emit_store_vec_dst(e, 0, 1, is256, is_vex, dst_x);
        return 1;
    }

    /* ---- Scalar FP Arithmetic (ADD/SUB/MUL/DIV/SQRT/MIN/MAX SS & SD) ---- */
    case ZYDIS_MNEMONIC_ADDSS: case ZYDIS_MNEMONIC_SUBSS: case ZYDIS_MNEMONIC_MULSS:
    case ZYDIS_MNEMONIC_DIVSS: case ZYDIS_MNEMONIC_MINSS: case ZYDIS_MNEMONIC_MAXSS:
    case ZYDIS_MNEMONIC_ADDSD: case ZYDIS_MNEMONIC_SUBSD: case ZYDIS_MNEMONIC_MULSD:
    case ZYDIS_MNEMONIC_DIVSD: case ZYDIS_MNEMONIC_MINSD: case ZYDIS_MNEMONIC_MAXSD:
    case ZYDIS_MNEMONIC_VADDSS: case ZYDIS_MNEMONIC_VSUBSS: case ZYDIS_MNEMONIC_VMULSS:
    case ZYDIS_MNEMONIC_VDIVSS: case ZYDIS_MNEMONIC_VMINSS: case ZYDIS_MNEMONIC_VMAXSS:
    case ZYDIS_MNEMONIC_VADDSD: case ZYDIS_MNEMONIC_VSUBSD: case ZYDIS_MNEMONIC_VMULSD:
    case ZYDIS_MNEMONIC_VDIVSD: case ZYDIS_MNEMONIC_VMINSD: case ZYDIS_MNEMONIC_VMAXSD: {
        if (!dst_is_x) return 0;
        const int is_dbl = (m == ZYDIS_MNEMONIC_ADDSD || m == ZYDIS_MNEMONIC_SUBSD || m == ZYDIS_MNEMONIC_MULSD ||
                            m == ZYDIS_MNEMONIC_DIVSD || m == ZYDIS_MNEMONIC_MINSD || m == ZYDIS_MNEMONIC_MAXSD ||
                            m == ZYDIS_MNEMONIC_VADDSD || m == ZYDIS_MNEMONIC_VSUBSD || m == ZYDIS_MNEMONIC_VMULSD ||
                            m == ZYDIS_MNEMONIC_VDIVSD || m == ZYDIS_MNEMONIC_VMINSD || m == ZYDIS_MNEMONIC_VMAXSD);
        const int sz = is_dbl ? 8 : 4;
        const ZydisDecodedOperand *lhs = is_vex ? &ops[1] : &ops[0];
        const ZydisDecodedOperand *rhs = is_vex ? &ops[2] : &ops[1];
        if (is_vex) {
            emit_load_xmm_op(e, 2, 16, lhs, next_rip);
        }
        emit_load_xmm_op(e, 0, sz, lhs, next_rip);
        emit_load_xmm_op(e, 1, sz, rhs, next_rip);
        switch (m) {
        case ZYDIS_MNEMONIC_ADDSS: case ZYDIS_MNEMONIC_ADDSD:
        case ZYDIS_MNEMONIC_VADDSS: case ZYDIS_MNEMONIC_VADDSD: a64_fadd_s(e, is_dbl, 0, 0, 1); break;
        case ZYDIS_MNEMONIC_SUBSS: case ZYDIS_MNEMONIC_SUBSD:
        case ZYDIS_MNEMONIC_VSUBSS: case ZYDIS_MNEMONIC_VSUBSD: a64_fsub_s(e, is_dbl, 0, 0, 1); break;
        case ZYDIS_MNEMONIC_MULSS: case ZYDIS_MNEMONIC_MULSD:
        case ZYDIS_MNEMONIC_VMULSS: case ZYDIS_MNEMONIC_VMULSD: a64_fmul_s(e, is_dbl, 0, 0, 1); break;
        case ZYDIS_MNEMONIC_DIVSS: case ZYDIS_MNEMONIC_DIVSD:
        case ZYDIS_MNEMONIC_VDIVSS: case ZYDIS_MNEMONIC_VDIVSD: a64_fdiv_s(e, is_dbl, 0, 0, 1); break;
        case ZYDIS_MNEMONIC_MINSS: case ZYDIS_MNEMONIC_MINSD:
        case ZYDIS_MNEMONIC_VMINSS: case ZYDIS_MNEMONIC_VMINSD:
            a64_fcmp_s(e, is_dbl, 0, 1);
            a64_fcsel_s(e, is_dbl, 0, 0, 1, A64_CC_MI);
            break;
        default: /* MAX */
            a64_fcmp_s(e, is_dbl, 0, 1);
            a64_fcsel_s(e, is_dbl, 0, 0, 1, A64_CC_GT);
            break;
        }
        if (is_vex) {
            if (is_dbl) a64_vins_d0(e, 2, 0);
            else        a64_vins_s0(e, 2, 0);
            a64_str_q_uimm(e, 2, A64_X19, xmm_off(dst_x));
            emit_zero_ymm_upper(e, dst_x);
        } else {
            if (is_dbl) a64_str_d_uimm(e, 0, A64_X19, xmm_off(dst_x));
            else        a64_str_s_uimm(e, 0, A64_X19, xmm_off(dst_x));
        }
        return 1;
    }

    case ZYDIS_MNEMONIC_SQRTSS: case ZYDIS_MNEMONIC_SQRTSD:
    case ZYDIS_MNEMONIC_VSQRTSS: case ZYDIS_MNEMONIC_VSQRTSD: {
        if (!dst_is_x) return 0;
        const int is_dbl = (m == ZYDIS_MNEMONIC_SQRTSD || m == ZYDIS_MNEMONIC_VSQRTSD);
        if (is_vex) {
            emit_load_xmm_op(e, 2, 16, &ops[1], next_rip);
            emit_load_xmm_op(e, 0, is_dbl ? 8 : 4, &ops[2], next_rip);
            a64_fsqrt_s(e, is_dbl, 0, 0);
            if (is_dbl) a64_vins_d0(e, 2, 0);
            else        a64_vins_s0(e, 2, 0);
            a64_str_q_uimm(e, 2, A64_X19, xmm_off(dst_x));
            emit_zero_ymm_upper(e, dst_x);
        } else {
            emit_load_xmm_op(e, 0, is_dbl ? 8 : 4, &ops[1], next_rip);
            a64_fsqrt_s(e, is_dbl, 0, 0);
            if (is_dbl) a64_str_d_uimm(e, 0, A64_X19, xmm_off(dst_x));
            else        a64_str_s_uimm(e, 0, A64_X19, xmm_off(dst_x));
        }
        return 1;
    }

    /* ---- Packed 128/256-bit FP Arithmetic (ADD/SUB/MUL/DIV/SQRT/MIN/MAX/RCP/RSQRT PS & PD) ---- */
    case ZYDIS_MNEMONIC_ADDPS: case ZYDIS_MNEMONIC_SUBPS: case ZYDIS_MNEMONIC_MULPS:
    case ZYDIS_MNEMONIC_DIVPS: case ZYDIS_MNEMONIC_MINPS: case ZYDIS_MNEMONIC_MAXPS:
    case ZYDIS_MNEMONIC_ADDPD: case ZYDIS_MNEMONIC_SUBPD: case ZYDIS_MNEMONIC_MULPD:
    case ZYDIS_MNEMONIC_DIVPD: case ZYDIS_MNEMONIC_MINPD: case ZYDIS_MNEMONIC_MAXPD:
    case ZYDIS_MNEMONIC_VADDPS: case ZYDIS_MNEMONIC_VSUBPS: case ZYDIS_MNEMONIC_VMULPS:
    case ZYDIS_MNEMONIC_VDIVPS: case ZYDIS_MNEMONIC_VMINPS: case ZYDIS_MNEMONIC_VMAXPS:
    case ZYDIS_MNEMONIC_VADDPD: case ZYDIS_MNEMONIC_VSUBPD: case ZYDIS_MNEMONIC_VMULPD:
    case ZYDIS_MNEMONIC_VDIVPD: case ZYDIS_MNEMONIC_VMINPD: case ZYDIS_MNEMONIC_VMAXPD: {
        if (!dst_is_v) return 0;
        const int is_dbl = (m == ZYDIS_MNEMONIC_ADDPD || m == ZYDIS_MNEMONIC_SUBPD || m == ZYDIS_MNEMONIC_MULPD ||
                            m == ZYDIS_MNEMONIC_DIVPD || m == ZYDIS_MNEMONIC_MINPD || m == ZYDIS_MNEMONIC_MAXPD ||
                            m == ZYDIS_MNEMONIC_VADDPD || m == ZYDIS_MNEMONIC_VSUBPD || m == ZYDIS_MNEMONIC_VMULPD ||
                            m == ZYDIS_MNEMONIC_VDIVPD || m == ZYDIS_MNEMONIC_VMINPD || m == ZYDIS_MNEMONIC_VMAXPD);
        const ZydisDecodedOperand *lhs = is_vex ? &ops[1] : &ops[0];
        const ZydisDecodedOperand *rhs = is_vex ? &ops[2] : &ops[1];
        emit_load_vec_op(e, 0, 1, is256, lhs, next_rip);
        emit_load_vec_op(e, 2, 3, is256, rhs, next_rip);
        int out_lo = 0, out_hi = 1;
        switch (m) {
        case ZYDIS_MNEMONIC_ADDPS: case ZYDIS_MNEMONIC_ADDPD:
        case ZYDIS_MNEMONIC_VADDPS: case ZYDIS_MNEMONIC_VADDPD:
            a64_vfadd(e, is_dbl, 0, 0, 2);
            if (is256) a64_vfadd(e, is_dbl, 1, 1, 3);
            break;
        case ZYDIS_MNEMONIC_SUBPS: case ZYDIS_MNEMONIC_SUBPD:
        case ZYDIS_MNEMONIC_VSUBPS: case ZYDIS_MNEMONIC_VSUBPD:
            a64_vfsub(e, is_dbl, 0, 0, 2);
            if (is256) a64_vfsub(e, is_dbl, 1, 1, 3);
            break;
        case ZYDIS_MNEMONIC_MULPS: case ZYDIS_MNEMONIC_MULPD:
        case ZYDIS_MNEMONIC_VMULPS: case ZYDIS_MNEMONIC_VMULPD:
            a64_vfmul(e, is_dbl, 0, 0, 2);
            if (is256) a64_vfmul(e, is_dbl, 1, 1, 3);
            break;
        case ZYDIS_MNEMONIC_DIVPS: case ZYDIS_MNEMONIC_DIVPD:
        case ZYDIS_MNEMONIC_VDIVPS: case ZYDIS_MNEMONIC_VDIVPD:
            a64_vfdiv(e, is_dbl, 0, 0, 2);
            if (is256) a64_vfdiv(e, is_dbl, 1, 1, 3);
            break;
        case ZYDIS_MNEMONIC_MINPS: case ZYDIS_MNEMONIC_MINPD:
        case ZYDIS_MNEMONIC_VMINPS: case ZYDIS_MNEMONIC_VMINPD:
            a64_vfcmgt(e, is_dbl, 4, 2, 0); /* rhs > lhs => lhs < rhs */
            a64_vbsl16b(e, 4, 0, 2);
            if (is256) {
                a64_vfcmgt(e, is_dbl, 5, 3, 1);
                a64_vbsl16b(e, 5, 1, 3);
            }
            out_lo = 4; out_hi = 5;
            break;
        default: /* MAX */
            a64_vfcmgt(e, is_dbl, 4, 0, 2); /* lhs > rhs */
            a64_vbsl16b(e, 4, 0, 2);
            if (is256) {
                a64_vfcmgt(e, is_dbl, 5, 1, 3);
                a64_vbsl16b(e, 5, 1, 3);
            }
            out_lo = 4; out_hi = 5;
            break;
        }
        emit_store_vec_dst(e, out_lo, out_hi, is256, is_vex, dst_x);
        return 1;
    }

    case ZYDIS_MNEMONIC_SQRTPS: case ZYDIS_MNEMONIC_SQRTPD:
    case ZYDIS_MNEMONIC_VSQRTPS: case ZYDIS_MNEMONIC_VSQRTPD: {
        if (!dst_is_v) return 0;
        const int is_dbl = (m == ZYDIS_MNEMONIC_SQRTPD || m == ZYDIS_MNEMONIC_VSQRTPD);
        emit_load_vec_op(e, 0, 1, is256, &ops[1], next_rip);
        a64_vfsqrt(e, is_dbl, 0, 0);
        if (is256) a64_vfsqrt(e, is_dbl, 1, 1);
        emit_store_vec_dst(e, 0, 1, is256, is_vex, dst_x);
        return 1;
    }

    case ZYDIS_MNEMONIC_RCPPS: case ZYDIS_MNEMONIC_VRCPPS:
    case ZYDIS_MNEMONIC_RSQRTPS: case ZYDIS_MNEMONIC_VRSQRTPS: {
        if (!dst_is_v) return 0;
        const int is_rsqrt = (m == ZYDIS_MNEMONIC_RSQRTPS || m == ZYDIS_MNEMONIC_VRSQRTPS);
        emit_load_vec_op(e, 0, 1, is256, &ops[1], next_rip);
        a64_vfmov_one_4s(e, 2);
        if (is_rsqrt) {
            a64_vfsqrt(e, 0, 0, 0);
            if (is256) a64_vfsqrt(e, 0, 1, 1);
        }
        a64_vfdiv(e, 0, 0, 2, 0);
        if (is256) a64_vfdiv(e, 0, 1, 2, 1);
        emit_store_vec_dst(e, 0, 1, is256, is_vex, dst_x);
        return 1;
    }

    /* ---- Packed 128/256-bit Integer ADD / SUB / PCMPEQ ---- */
    case ZYDIS_MNEMONIC_PADDB: case ZYDIS_MNEMONIC_PADDW: case ZYDIS_MNEMONIC_PADDD: case ZYDIS_MNEMONIC_PADDQ:
    case ZYDIS_MNEMONIC_PSUBB: case ZYDIS_MNEMONIC_PSUBW: case ZYDIS_MNEMONIC_PSUBD: case ZYDIS_MNEMONIC_PSUBQ:
    case ZYDIS_MNEMONIC_PCMPEQB: case ZYDIS_MNEMONIC_PCMPEQW: case ZYDIS_MNEMONIC_PCMPEQD: case ZYDIS_MNEMONIC_PCMPEQQ:
    case ZYDIS_MNEMONIC_VPADDB: case ZYDIS_MNEMONIC_VPADDW: case ZYDIS_MNEMONIC_VPADDD: case ZYDIS_MNEMONIC_VPADDQ:
    case ZYDIS_MNEMONIC_VPSUBB: case ZYDIS_MNEMONIC_VPSUBW: case ZYDIS_MNEMONIC_VPSUBD: case ZYDIS_MNEMONIC_VPSUBQ:
    case ZYDIS_MNEMONIC_VPCMPEQB: case ZYDIS_MNEMONIC_VPCMPEQW: case ZYDIS_MNEMONIC_VPCMPEQD: case ZYDIS_MNEMONIC_VPCMPEQQ: {
        if (!dst_is_v) return 0;
        const ZydisDecodedOperand *lhs = is_vex ? &ops[1] : &ops[0];
        const ZydisDecodedOperand *rhs = is_vex ? &ops[2] : &ops[1];
        int sc = (m == ZYDIS_MNEMONIC_PADDB || m == ZYDIS_MNEMONIC_PSUBB || m == ZYDIS_MNEMONIC_PCMPEQB ||
                  m == ZYDIS_MNEMONIC_VPADDB || m == ZYDIS_MNEMONIC_VPSUBB || m == ZYDIS_MNEMONIC_VPCMPEQB) ? 0 :
                 (m == ZYDIS_MNEMONIC_PADDW || m == ZYDIS_MNEMONIC_PSUBW || m == ZYDIS_MNEMONIC_PCMPEQW ||
                  m == ZYDIS_MNEMONIC_VPADDW || m == ZYDIS_MNEMONIC_VPSUBW || m == ZYDIS_MNEMONIC_VPCMPEQW) ? 1 :
                 (m == ZYDIS_MNEMONIC_PADDD || m == ZYDIS_MNEMONIC_PSUBD || m == ZYDIS_MNEMONIC_PCMPEQD ||
                  m == ZYDIS_MNEMONIC_VPADDD || m == ZYDIS_MNEMONIC_VPSUBD || m == ZYDIS_MNEMONIC_VPCMPEQD) ? 2 : 3;
        int is_sub = (m == ZYDIS_MNEMONIC_PSUBB || m == ZYDIS_MNEMONIC_PSUBW || m == ZYDIS_MNEMONIC_PSUBD || m == ZYDIS_MNEMONIC_PSUBQ ||
                      m == ZYDIS_MNEMONIC_VPSUBB || m == ZYDIS_MNEMONIC_VPSUBW || m == ZYDIS_MNEMONIC_VPSUBD || m == ZYDIS_MNEMONIC_VPSUBQ);
        int is_eq  = (m == ZYDIS_MNEMONIC_PCMPEQB || m == ZYDIS_MNEMONIC_PCMPEQW || m == ZYDIS_MNEMONIC_PCMPEQD || m == ZYDIS_MNEMONIC_PCMPEQQ ||
                      m == ZYDIS_MNEMONIC_VPCMPEQB || m == ZYDIS_MNEMONIC_VPCMPEQW || m == ZYDIS_MNEMONIC_VPCMPEQD || m == ZYDIS_MNEMONIC_VPCMPEQQ);
        emit_load_vec_op(e, 0, 1, is256, lhs, next_rip);
        emit_load_vec_op(e, 2, 3, is256, rhs, next_rip);
        if (is_eq) {
            a64_vcmeq_int(e, sc, 0, 0, 2);
            if (is256) a64_vcmeq_int(e, sc, 1, 1, 3);
        } else if (is_sub) {
            a64_vsub_int(e, sc, 0, 0, 2);
            if (is256) a64_vsub_int(e, sc, 1, 1, 3);
        } else {
            a64_vadd_int(e, sc, 0, 0, 2);
            if (is256) a64_vadd_int(e, sc, 1, 1, 3);
        }
        emit_store_vec_dst(e, 0, 1, is256, is_vex, dst_x);
        return 1;
    }

    /* ---- Packed Integer Immediate Shifts (PSLL/PSRL/PSRA W/D/Q + VEX 128/256) ---- */
    case ZYDIS_MNEMONIC_PSLLW: case ZYDIS_MNEMONIC_VPSLLW:
    case ZYDIS_MNEMONIC_PSRLW: case ZYDIS_MNEMONIC_VPSRLW:
    case ZYDIS_MNEMONIC_PSRAW: case ZYDIS_MNEMONIC_VPSRAW:
    case ZYDIS_MNEMONIC_PSLLD: case ZYDIS_MNEMONIC_VPSLLD:
    case ZYDIS_MNEMONIC_PSRLD: case ZYDIS_MNEMONIC_VPSRLD:
    case ZYDIS_MNEMONIC_PSRAD: case ZYDIS_MNEMONIC_VPSRAD:
    case ZYDIS_MNEMONIC_PSLLQ: case ZYDIS_MNEMONIC_VPSLLQ:
    case ZYDIS_MNEMONIC_PSRLQ: case ZYDIS_MNEMONIC_VPSRLQ: {
        if (!dst_is_v) return 0;
        const ZydisDecodedOperand *op1 = is_vex ? &ops[1] : &ops[0];
        const ZydisDecodedOperand *op2 = is_vex ? &ops[2] : &ops[1];
        if (op2->type != ZYDIS_OPERAND_TYPE_IMMEDIATE) return 0;
        const int sc = (m == ZYDIS_MNEMONIC_PSLLW || m == ZYDIS_MNEMONIC_VPSLLW ||
                        m == ZYDIS_MNEMONIC_PSRLW || m == ZYDIS_MNEMONIC_VPSRLW ||
                        m == ZYDIS_MNEMONIC_PSRAW || m == ZYDIS_MNEMONIC_VPSRAW) ? 1 :
                       (m == ZYDIS_MNEMONIC_PSLLD || m == ZYDIS_MNEMONIC_VPSLLD ||
                        m == ZYDIS_MNEMONIC_PSRLD || m == ZYDIS_MNEMONIC_VPSRLD ||
                        m == ZYDIS_MNEMONIC_PSRAD || m == ZYDIS_MNEMONIC_VPSRAD) ? 2 : 3;
        const int is_sll = (m == ZYDIS_MNEMONIC_PSLLW || m == ZYDIS_MNEMONIC_VPSLLW ||
                            m == ZYDIS_MNEMONIC_PSLLD || m == ZYDIS_MNEMONIC_VPSLLD ||
                            m == ZYDIS_MNEMONIC_PSLLQ || m == ZYDIS_MNEMONIC_VPSLLQ);
        const int is_sra = (m == ZYDIS_MNEMONIC_PSRAW || m == ZYDIS_MNEMONIC_VPSRAW ||
                            m == ZYDIS_MNEMONIC_PSRAD || m == ZYDIS_MNEMONIC_VPSRAD);
        const uint64_t width = UINT64_C(8) << sc;
        const uint64_t cnt = op2->imm.value.u;
        emit_load_vec_op(e, 0, 1, is256, op1, next_rip);
        if (cnt != 0u) {
            if (is_sra) {
                int s = (cnt >= width) ? (int)(width - 1u) : (int)cnt;
                a64_vsshr_imm(e, sc, 0, 0, s);
                if (is256) a64_vsshr_imm(e, sc, 1, 1, s);
            } else if (cnt >= width) {
                a64_vmovi_zero(e, 0);
                if (is256) a64_vmovi_zero(e, 1);
            } else if (is_sll) {
                a64_vshl_imm(e, sc, 0, 0, (int)cnt);
                if (is256) a64_vshl_imm(e, sc, 1, 1, (int)cnt);
            } else {
                a64_vushr_imm(e, sc, 0, 0, (int)cnt);
                if (is256) a64_vushr_imm(e, sc, 1, 1, (int)cnt);
            }
        }
        emit_store_vec_dst(e, 0, 1, is256, is_vex, dst_x);
        return 1;
    }

    /* ---- Duplicate / Broadcast / Shuffle / Permute / Unpack / Insert / Extract ---- */
    case ZYDIS_MNEMONIC_MOVSLDUP: case ZYDIS_MNEMONIC_VMOVSLDUP:
    case ZYDIS_MNEMONIC_MOVSHDUP: case ZYDIS_MNEMONIC_VMOVSHDUP: {
        if (!dst_is_v) return 0;
        const int hi = (m == ZYDIS_MNEMONIC_MOVSHDUP || m == ZYDIS_MNEMONIC_VMOVSHDUP);
        emit_load_vec_op(e, 0, 1, is256, &ops[1], next_rip);
        if (hi) {
            a64_vtrn2(e, 2, 0, 0, 0);
            if (is256) a64_vtrn2(e, 2, 1, 1, 1);
        } else {
            a64_vtrn1(e, 2, 0, 0, 0);
            if (is256) a64_vtrn1(e, 2, 1, 1, 1);
        }
        emit_store_vec_dst(e, 0, 1, is256, is_vex, dst_x);
        return 1;
    }

    case ZYDIS_MNEMONIC_MOVDDUP: case ZYDIS_MNEMONIC_VMOVDDUP: {
        if (!dst_is_v) return 0;
        if (is256) {
            emit_load_vec_op(e, 0, 1, 1, &ops[1], next_rip);
            a64_vdup_elem(e, 3, 0, 0, 0);
            a64_vdup_elem(e, 3, 1, 1, 0);
        } else {
            /* 128-bit MOVDDUP reads only low 64 bits from reg or m64! */
            emit_load_xmm_op(e, 0, 8, &ops[1], next_rip);
            a64_vdup_elem(e, 3, 0, 0, 0);
        }
        emit_store_vec_dst(e, 0, 1, is256, is_vex, dst_x);
        return 1;
    }

    case ZYDIS_MNEMONIC_VBROADCASTSS: case ZYDIS_MNEMONIC_VBROADCASTSD:
    case ZYDIS_MNEMONIC_VBROADCASTF128:
    case ZYDIS_MNEMONIC_VPBROADCASTB: case ZYDIS_MNEMONIC_VPBROADCASTW:
    case ZYDIS_MNEMONIC_VPBROADCASTD: case ZYDIS_MNEMONIC_VPBROADCASTQ: {
        if (!dst_is_v) return 0;
        if (m == ZYDIS_MNEMONIC_VBROADCASTF128) {
            emit_load_fp_mem(e, 0, 16, &ops[1], next_rip);
            emit_store_vec_dst(e, 0, 0, 1, 1, dst_x);
            return 1;
        }
        if (m == ZYDIS_MNEMONIC_VBROADCASTSS || m == ZYDIS_MNEMONIC_VPBROADCASTD) {
            emit_load_xmm_op(e, 0, 4, &ops[1], next_rip);
            a64_vdup_elem(e, 2, 0, 0, 0);
        } else if (m == ZYDIS_MNEMONIC_VBROADCASTSD || m == ZYDIS_MNEMONIC_VPBROADCASTQ) {
            emit_load_xmm_op(e, 0, 8, &ops[1], next_rip);
            a64_vdup_elem(e, 3, 0, 0, 0);
        } else {
            const int sc = (m == ZYDIS_MNEMONIC_VPBROADCASTW) ? 1 : 0;
            const int es = (sc == 1) ? 2 : 1;
            if (is_vec_reg(&ops[1], &src1_x, NULL)) {
                a64_ldr_uimm(e, es, A64_X9, A64_X19, xmm_off(src1_x));
            } else {
                emit_load_mem(e, A64_X9, A64_X10, A64_X11, &ops[1], next_rip);
            }
            a64_vins_gp(e, sc, 0, 0, A64_X9);
            a64_vdup_elem(e, sc, 0, 0, 0);
        }
        emit_store_vec_dst(e, 0, 0, dst_ymm, 1, dst_x);
        return 1;
    }

    case ZYDIS_MNEMONIC_INSERTPS: case ZYDIS_MNEMONIC_VINSERTPS: {
        if (!dst_is_x) return 0;
        const ZydisDecodedOperand *op1 = is_vex ? &ops[1] : &ops[0];
        const ZydisDecodedOperand *op2 = is_vex ? &ops[2] : &ops[1];
        const uint8_t imm = (uint8_t)(is_vex ? ops[3].imm.value.u : ops[2].imm.value.u);
        const unsigned cs = (op2->type == ZYDIS_OPERAND_TYPE_MEMORY) ? 0u : ((imm >> 6) & 3u);
        const unsigned cd = (imm >> 4) & 3u;
        emit_load_xmm_op(e, 0, 16, op1, next_rip);
        if (is_vec_reg(op2, &src2_x, NULL)) {
            a64_ldr_s_uimm(e, 1, A64_X19, xmm_off(src2_x) + cs * 4u);
        } else {
            emit_load_fp_mem(e, 1, 4, op2, next_rip);
        }
        a64_vins_elem(e, 2, 0, cd, 1, 0);
        for (unsigned i = 0; i < 4u; ++i) {
            if ((imm >> i) & 1u) a64_vins_gp(e, 2, 0, i, A64_XZR);
        }
        a64_str_q_uimm(e, 0, A64_X19, xmm_off(dst_x));
        if (is_vex) emit_zero_ymm_upper(e, dst_x);
        return 1;
    }

    case ZYDIS_MNEMONIC_EXTRACTPS: case ZYDIS_MNEMONIC_VEXTRACTPS: {
        if (!is_xmm_reg(&ops[1], &src1_x)) return 0;
        const unsigned sel = (unsigned)(ops[2].imm.value.u & 3u);
        a64_ldr_uimm(e, 4, A64_X9, A64_X19, xmm_off(src1_x) + sel * 4u);
        emit_store_op(e, &ops[0], A64_X9, A64_X10, A64_X11, next_rip);
        return 1;
    }

    case ZYDIS_MNEMONIC_PINSRB: case ZYDIS_MNEMONIC_VPINSRB:
    case ZYDIS_MNEMONIC_PINSRW: case ZYDIS_MNEMONIC_VPINSRW:
    case ZYDIS_MNEMONIC_PINSRD: case ZYDIS_MNEMONIC_VPINSRD:
    case ZYDIS_MNEMONIC_PINSRQ: case ZYDIS_MNEMONIC_VPINSRQ: {
        if (!dst_is_x) return 0;
        const ZydisDecodedOperand *op1 = is_vex ? &ops[1] : &ops[0];
        const ZydisDecodedOperand *op2 = is_vex ? &ops[2] : &ops[1];
        const uint8_t imm = (uint8_t)(is_vex ? ops[3].imm.value.u : ops[2].imm.value.u);
        const int sc = (m == ZYDIS_MNEMONIC_PINSRB || m == ZYDIS_MNEMONIC_VPINSRB) ? 0 :
                       (m == ZYDIS_MNEMONIC_PINSRW || m == ZYDIS_MNEMONIC_VPINSRW) ? 1 :
                       (m == ZYDIS_MNEMONIC_PINSRD || m == ZYDIS_MNEMONIC_VPINSRD) ? 2 : 3;
        const unsigned idx = (unsigned)imm & ((16u >> sc) - 1u);
        emit_load_xmm_op(e, 0, 16, op1, next_rip);
        emit_load_op(e, A64_X9, A64_X10, A64_X11, op2, next_rip);
        a64_vins_gp(e, sc, 0, idx, A64_X9);
        a64_str_q_uimm(e, 0, A64_X19, xmm_off(dst_x));
        if (is_vex) emit_zero_ymm_upper(e, dst_x);
        return 1;
    }

    case ZYDIS_MNEMONIC_PEXTRB: case ZYDIS_MNEMONIC_VPEXTRB:
    case ZYDIS_MNEMONIC_PEXTRW: case ZYDIS_MNEMONIC_VPEXTRW:
    case ZYDIS_MNEMONIC_PEXTRD: case ZYDIS_MNEMONIC_VPEXTRD:
    case ZYDIS_MNEMONIC_PEXTRQ: case ZYDIS_MNEMONIC_VPEXTRQ: {
        if (!is_xmm_reg(&ops[1], &src1_x)) return 0;
        const int sc = (m == ZYDIS_MNEMONIC_PEXTRB || m == ZYDIS_MNEMONIC_VPEXTRB) ? 0 :
                       (m == ZYDIS_MNEMONIC_PEXTRW || m == ZYDIS_MNEMONIC_VPEXTRW) ? 1 :
                       (m == ZYDIS_MNEMONIC_PEXTRD || m == ZYDIS_MNEMONIC_VPEXTRD) ? 2 : 3;
        const unsigned es = 1u << sc;
        const unsigned idx = (unsigned)ops[2].imm.value.u & ((16u >> sc) - 1u);
        a64_ldr_uimm(e, (int)es, A64_X9, A64_X19, xmm_off(src1_x) + idx * es);
        emit_store_op(e, &ops[0], A64_X9, A64_X10, A64_X11, next_rip);
        return 1;
    }

    case ZYDIS_MNEMONIC_VINSERTF128: {
        if (!dst_is_v || !dst_ymm) return 0;
        const unsigned sel = (unsigned)(ops[3].imm.value.u & 1u);
        emit_load_vec_op(e, 0, 1, 1, &ops[1], next_rip);
        emit_load_xmm_op(e, 2, 16, &ops[2], next_rip);
        emit_store_vec_dst(e, sel == 0u ? 2 : 0, sel == 1u ? 2 : 1, 1, 1, dst_x);
        return 1;
    }

    case ZYDIS_MNEMONIC_VEXTRACTF128: {
        if (!is_vec_reg(&ops[1], &src1_x, &src1_ymm) || !src1_ymm) return 0;
        const unsigned sel = (unsigned)(ops[2].imm.value.u & 1u);
        a64_ldr_q_uimm(e, 0, A64_X19, xmm_off(src1_x) + sel * 16u);
        if (dst_is_x) {
            a64_str_q_uimm(e, 0, A64_X19, xmm_off(dst_x));
            emit_zero_ymm_upper(e, dst_x);
            return 1;
        } else if (ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY) {
            emit_store_fp_mem(e, 0, 16, &ops[0], next_rip);
            return 1;
        }
        return 0;
    }

    case ZYDIS_MNEMONIC_PSHUFD: case ZYDIS_MNEMONIC_VPSHUFD:
    case ZYDIS_MNEMONIC_VPERMILPS: {
        if (!dst_is_v || ops[2].type != ZYDIS_OPERAND_TYPE_IMMEDIATE) return 0;
        const uint8_t imm = (uint8_t)ops[2].imm.value.u;
        emit_load_vec_op(e, 0, 1, is256, &ops[1], next_rip);
        emit_shuffle_4s_lane(e, 4, 0, imm);
        if (is256) emit_shuffle_4s_lane(e, 5, 1, imm);
        emit_store_vec_dst(e, 4, 5, is256, is_vex, dst_x);
        return 1;
    }

    case ZYDIS_MNEMONIC_VPERMILPD: {
        if (!dst_is_v || ops[2].type != ZYDIS_OPERAND_TYPE_IMMEDIATE) return 0;
        const uint8_t imm = (uint8_t)ops[2].imm.value.u;
        emit_load_vec_op(e, 0, 1, is256, &ops[1], next_rip);
        a64_vins_elem(e, 3, 4, 0, 0, (imm >> 0) & 1u);
        a64_vins_elem(e, 3, 4, 1, 0, (imm >> 1) & 1u);
        if (is256) {
            a64_vins_elem(e, 3, 5, 0, 1, (imm >> 2) & 1u);
            a64_vins_elem(e, 3, 5, 1, 1, (imm >> 3) & 1u);
        }
        emit_store_vec_dst(e, 4, 5, is256, 1, dst_x);
        return 1;
    }

    case ZYDIS_MNEMONIC_SHUFPS: case ZYDIS_MNEMONIC_VSHUFPS: {
        if (!dst_is_v) return 0;
        const ZydisDecodedOperand *lhs = is_vex ? &ops[1] : &ops[0];
        const ZydisDecodedOperand *rhs = is_vex ? &ops[2] : &ops[1];
        const uint8_t imm = (uint8_t)(is_vex ? ops[3].imm.value.u : ops[2].imm.value.u);
        emit_load_vec_op(e, 0, 1, is256, lhs, next_rip);
        emit_load_vec_op(e, 2, 3, is256, rhs, next_rip);
        a64_vins_elem(e, 2, 4, 0, 0, (imm >> 0) & 3u);
        a64_vins_elem(e, 2, 4, 1, 0, (imm >> 2) & 3u);
        a64_vins_elem(e, 2, 4, 2, 2, (imm >> 4) & 3u);
        a64_vins_elem(e, 2, 4, 3, 2, (imm >> 6) & 3u);
        if (is256) {
            a64_vins_elem(e, 2, 5, 0, 1, (imm >> 0) & 3u);
            a64_vins_elem(e, 2, 5, 1, 1, (imm >> 2) & 3u);
            a64_vins_elem(e, 2, 5, 2, 3, (imm >> 4) & 3u);
            a64_vins_elem(e, 2, 5, 3, 3, (imm >> 6) & 3u);
        }
        emit_store_vec_dst(e, 4, 5, is256, is_vex, dst_x);
        return 1;
    }

    case ZYDIS_MNEMONIC_SHUFPD: case ZYDIS_MNEMONIC_VSHUFPD: {
        if (!dst_is_v) return 0;
        const ZydisDecodedOperand *lhs = is_vex ? &ops[1] : &ops[0];
        const ZydisDecodedOperand *rhs = is_vex ? &ops[2] : &ops[1];
        const uint8_t imm = (uint8_t)(is_vex ? ops[3].imm.value.u : ops[2].imm.value.u);
        emit_load_vec_op(e, 0, 1, is256, lhs, next_rip);
        emit_load_vec_op(e, 2, 3, is256, rhs, next_rip);
        a64_vins_elem(e, 3, 4, 0, 0, (imm >> 0) & 1u);
        a64_vins_elem(e, 3, 4, 1, 2, (imm >> 1) & 1u);
        if (is256) {
            a64_vins_elem(e, 3, 5, 0, 1, (imm >> 2) & 1u);
            a64_vins_elem(e, 3, 5, 1, 3, (imm >> 3) & 1u);
        }
        emit_store_vec_dst(e, 4, 5, is256, is_vex, dst_x);
        return 1;
    }

    case ZYDIS_MNEMONIC_UNPCKLPS: case ZYDIS_MNEMONIC_VUNPCKLPS:
    case ZYDIS_MNEMONIC_UNPCKHPS: case ZYDIS_MNEMONIC_VUNPCKHPS:
    case ZYDIS_MNEMONIC_PUNPCKLDQ: case ZYDIS_MNEMONIC_VPUNPCKLDQ:
    case ZYDIS_MNEMONIC_PUNPCKHDQ: case ZYDIS_MNEMONIC_VPUNPCKHDQ:
    case ZYDIS_MNEMONIC_PUNPCKLBW: case ZYDIS_MNEMONIC_VPUNPCKLBW:
    case ZYDIS_MNEMONIC_PUNPCKHBW: case ZYDIS_MNEMONIC_VPUNPCKHBW:
    case ZYDIS_MNEMONIC_PUNPCKLWD: case ZYDIS_MNEMONIC_VPUNPCKLWD:
    case ZYDIS_MNEMONIC_PUNPCKHWD: case ZYDIS_MNEMONIC_VPUNPCKHWD:
    case ZYDIS_MNEMONIC_PUNPCKLQDQ: case ZYDIS_MNEMONIC_VPUNPCKLQDQ:
    case ZYDIS_MNEMONIC_PUNPCKHQDQ: case ZYDIS_MNEMONIC_VPUNPCKHQDQ:
    case ZYDIS_MNEMONIC_UNPCKLPD: case ZYDIS_MNEMONIC_VUNPCKLPD:
    case ZYDIS_MNEMONIC_UNPCKHPD: case ZYDIS_MNEMONIC_VUNPCKHPD:
    case ZYDIS_MNEMONIC_MOVLHPS: case ZYDIS_MNEMONIC_VMOVLHPS:
    case ZYDIS_MNEMONIC_MOVHLPS: case ZYDIS_MNEMONIC_VMOVHLPS: {
        if (!dst_is_v) return 0;
        const ZydisDecodedOperand *lhs = is_vex ? &ops[1] : &ops[0];
        const ZydisDecodedOperand *rhs = is_vex ? &ops[2] : &ops[1];
        emit_load_vec_op(e, 0, 1, is256, lhs, next_rip);
        emit_load_vec_op(e, 2, 3, is256, rhs, next_rip);
        if (m == ZYDIS_MNEMONIC_MOVHLPS || m == ZYDIS_MNEMONIC_VMOVHLPS) {
            a64_vzip2(e, 3, 4, 2, 0);
            if (is256) a64_vzip2(e, 3, 5, 3, 1);
        } else {
            const int sc = (m == ZYDIS_MNEMONIC_PUNPCKLBW || m == ZYDIS_MNEMONIC_VPUNPCKLBW ||
                            m == ZYDIS_MNEMONIC_PUNPCKHBW || m == ZYDIS_MNEMONIC_VPUNPCKHBW) ? 0 :
                           (m == ZYDIS_MNEMONIC_PUNPCKLWD || m == ZYDIS_MNEMONIC_VPUNPCKLWD ||
                            m == ZYDIS_MNEMONIC_PUNPCKHWD || m == ZYDIS_MNEMONIC_VPUNPCKHWD) ? 1 :
                           (m == ZYDIS_MNEMONIC_UNPCKLPS || m == ZYDIS_MNEMONIC_VUNPCKLPS ||
                            m == ZYDIS_MNEMONIC_UNPCKHPS || m == ZYDIS_MNEMONIC_VUNPCKHPS ||
                            m == ZYDIS_MNEMONIC_PUNPCKLDQ || m == ZYDIS_MNEMONIC_VPUNPCKLDQ ||
                            m == ZYDIS_MNEMONIC_PUNPCKHDQ || m == ZYDIS_MNEMONIC_VPUNPCKHDQ) ? 2 : 3;
            const int hi = (m == ZYDIS_MNEMONIC_UNPCKHPS || m == ZYDIS_MNEMONIC_VUNPCKHPS ||
                            m == ZYDIS_MNEMONIC_PUNPCKHDQ || m == ZYDIS_MNEMONIC_VPUNPCKHDQ ||
                            m == ZYDIS_MNEMONIC_PUNPCKHBW || m == ZYDIS_MNEMONIC_VPUNPCKHBW ||
                            m == ZYDIS_MNEMONIC_PUNPCKHWD || m == ZYDIS_MNEMONIC_VPUNPCKHWD ||
                            m == ZYDIS_MNEMONIC_PUNPCKHQDQ || m == ZYDIS_MNEMONIC_VPUNPCKHQDQ ||
                            m == ZYDIS_MNEMONIC_UNPCKHPD || m == ZYDIS_MNEMONIC_VUNPCKHPD);
            if (hi) {
                a64_vzip2(e, sc, 4, 0, 2);
                if (is256) a64_vzip2(e, sc, 5, 1, 3);
            } else {
                a64_vzip1(e, sc, 4, 0, 2);
                if (is256) a64_vzip1(e, sc, 5, 1, 3);
            }
        }
        emit_store_vec_dst(e, 4, 5, is256, is_vex, dst_x);
        return 1;
    }

    case ZYDIS_MNEMONIC_PSHUFB: case ZYDIS_MNEMONIC_VPSHUFB: {
        if (!dst_is_v) return 0;
        const ZydisDecodedOperand *lhs = is_vex ? &ops[1] : &ops[0];
        const ZydisDecodedOperand *rhs = is_vex ? &ops[2] : &ops[1];
        emit_load_vec_op(e, 0, 1, is256, lhs, next_rip);
        emit_load_vec_op(e, 2, 3, is256, rhs, next_rip);
        /* Keep bit 7 (zero-out >= 16 for TBL) and low 4 bits (index 0..15). */
        a64_vmovi_byte(e, 6, 0x8Fu);
        a64_vand16b(e, 2, 2, 6);
        a64_vtbl1(e, 4, 0, 2);
        if (is256) {
            a64_vand16b(e, 3, 3, 6);
            a64_vtbl1(e, 5, 1, 3);
        }
        emit_store_vec_dst(e, 4, 5, is256, is_vex, dst_x);
        return 1;
    }

    /* ---- Blends (BLENDPS/PD/PBLENDW & BLENDVPS/VPD/PBLENDVB) ---- */
    case ZYDIS_MNEMONIC_BLENDPS: case ZYDIS_MNEMONIC_VBLENDPS:
    case ZYDIS_MNEMONIC_BLENDPD: case ZYDIS_MNEMONIC_VBLENDPD:
    case ZYDIS_MNEMONIC_PBLENDW: case ZYDIS_MNEMONIC_VPBLENDW: {
        if (!dst_is_v) return 0;
        const ZydisDecodedOperand *lhs = is_vex ? &ops[1] : &ops[0];
        const ZydisDecodedOperand *rhs = is_vex ? &ops[2] : &ops[1];
        const uint8_t imm = (uint8_t)(is_vex ? ops[3].imm.value.u : ops[2].imm.value.u);
        emit_load_vec_op(e, 0, 1, is256, lhs, next_rip);
        emit_load_vec_op(e, 2, 3, is256, rhs, next_rip);
        int out_lo, out_hi = 1;
        if (m == ZYDIS_MNEMONIC_PBLENDW || m == ZYDIS_MNEMONIC_VPBLENDW) {
            out_lo = emit_blend_lane(e, 1, 8u, 0, 2, imm);
            if (is256) out_hi = emit_blend_lane(e, 1, 8u, 1, 3, imm);
        } else if (m == ZYDIS_MNEMONIC_BLENDPD || m == ZYDIS_MNEMONIC_VBLENDPD) {
            out_lo = emit_blend_lane(e, 3, 2u, 0, 2, imm & 3u);
            if (is256) out_hi = emit_blend_lane(e, 3, 2u, 1, 3, (imm >> 2) & 3u);
        } else {
            out_lo = emit_blend_lane(e, 2, 4u, 0, 2, imm & 0xFu);
            if (is256) out_hi = emit_blend_lane(e, 2, 4u, 1, 3, (imm >> 4) & 0xFu);
        }
        emit_store_vec_dst(e, out_lo, out_hi, is256, is_vex, dst_x);
        return 1;
    }

    case ZYDIS_MNEMONIC_BLENDVPS: case ZYDIS_MNEMONIC_VBLENDVPS:
    case ZYDIS_MNEMONIC_BLENDVPD: case ZYDIS_MNEMONIC_VBLENDVPD:
    case ZYDIS_MNEMONIC_PBLENDVB: case ZYDIS_MNEMONIC_VPBLENDVB: {
        if (!dst_is_v) return 0;
        const ZydisDecodedOperand *lhs = is_vex ? &ops[1] : &ops[0];
        const ZydisDecodedOperand *rhs = is_vex ? &ops[2] : &ops[1];
        const int sc = (m == ZYDIS_MNEMONIC_BLENDVPS || m == ZYDIS_MNEMONIC_VBLENDVPS) ? 2 :
                       (m == ZYDIS_MNEMONIC_BLENDVPD || m == ZYDIS_MNEMONIC_VBLENDVPD) ? 3 : 0;
        const int sh = (sc == 2) ? 31 : (sc == 3) ? 63 : 7;
        emit_load_vec_op(e, 0, 1, is256, lhs, next_rip);
        emit_load_vec_op(e, 2, 3, is256, rhs, next_rip);
        if (is_vex) {
            emit_load_vec_op(e, 4, 5, is256, &ops[3], next_rip);
        } else {
            a64_ldr_q_uimm(e, 4, A64_X19, xmm_off(0)); /* implicit XMM0 mask */
        }
        a64_vsshr_imm(e, sc, 4, 4, sh);
        a64_vbsl16b(e, 4, 2, 0);
        if (is256) {
            a64_vsshr_imm(e, sc, 5, 5, sh);
            a64_vbsl16b(e, 5, 3, 1);
        }
        emit_store_vec_dst(e, 4, 5, is256, is_vex, dst_x);
        return 1;
    }

    /* ---- Dot Product (DPPS / VDPPS) ---- */
    case ZYDIS_MNEMONIC_DPPS: case ZYDIS_MNEMONIC_VDPPS: {
        if (!dst_is_v) return 0;
        const ZydisDecodedOperand *lhs = is_vex ? &ops[1] : &ops[0];
        const ZydisDecodedOperand *rhs = is_vex ? &ops[2] : &ops[1];
        const uint8_t imm = (uint8_t)(is_vex ? ops[3].imm.value.u : ops[2].imm.value.u);
        const unsigned smask = (imm >> 4) & 0xFu;
        const unsigned dmask = imm & 0xFu;
        if (smask == 0u || dmask == 0u) {
            a64_vmovi_zero(e, 4);
            emit_store_vec_dst(e, 4, 4, is256, is_vex, dst_x);
            return 1;
        }
        emit_load_vec_op(e, 0, 1, is256, lhs, next_rip);
        emit_load_vec_op(e, 2, 3, is256, rhs, next_rip);
        for (int l = 0; l < (is256 ? 2 : 1); ++l) {
            int va = l, vb = 2 + l, vd = 4 + l;
            a64_vfmul(e, 0, vd, va, vb);
            for (unsigned i = 0; i < 4u; ++i) {
                if (!((smask >> i) & 1u)) a64_vins_gp(e, 2, vd, i, A64_XZR);
            }
            a64_vfaddp_4s(e, vd, vd, vd);
            a64_vfaddp_4s(e, vd, vd, vd);
            for (unsigned i = 0; i < 4u; ++i) {
                if (!((dmask >> i) & 1u)) a64_vins_gp(e, 2, vd, i, A64_XZR);
            }
        }
        emit_store_vec_dst(e, 4, 5, is256, is_vex, dst_x);
        return 1;
    }

    /* ---- Packed & Scalar FP Compares (CMPPS / CMPPD / CMPSS / CMPSD + VEX) ---- */
    case ZYDIS_MNEMONIC_CMPPS: case ZYDIS_MNEMONIC_VCMPPS:
    case ZYDIS_MNEMONIC_CMPPD: case ZYDIS_MNEMONIC_VCMPPD: {
        if (!dst_is_v) return 0;
        const int is_dbl = (m == ZYDIS_MNEMONIC_CMPPD || m == ZYDIS_MNEMONIC_VCMPPD);
        const ZydisDecodedOperand *lhs = is_vex ? &ops[1] : &ops[0];
        const ZydisDecodedOperand *rhs = is_vex ? &ops[2] : &ops[1];
        const uint8_t imm = (uint8_t)(is_vex ? ops[3].imm.value.u : ops[2].imm.value.u);
        emit_load_vec_op(e, 0, 1, is256, lhs, next_rip);
        emit_load_vec_op(e, 2, 3, is256, rhs, next_rip);
        emit_cmpfp_lane(e, is_dbl, 4, 0, 2, 6, 7, imm);
        if (is256) emit_cmpfp_lane(e, is_dbl, 5, 1, 3, 6, 7, imm);
        emit_store_vec_dst(e, 4, 5, is256, is_vex, dst_x);
        return 1;
    }

    case ZYDIS_MNEMONIC_CMPSS: case ZYDIS_MNEMONIC_VCMPSS:
    case ZYDIS_MNEMONIC_CMPSD: case ZYDIS_MNEMONIC_VCMPSD: {
        if (!dst_is_x) return 0;
        const int is_dbl = (m == ZYDIS_MNEMONIC_CMPSD || m == ZYDIS_MNEMONIC_VCMPSD);
        const int sz = is_dbl ? 8 : 4;
        const ZydisDecodedOperand *lhs = is_vex ? &ops[1] : &ops[0];
        const ZydisDecodedOperand *rhs = is_vex ? &ops[2] : &ops[1];
        const uint8_t imm = (uint8_t)(is_vex ? ops[3].imm.value.u : ops[2].imm.value.u);
        emit_load_xmm_op(e, 0, is_vex ? 16 : sz, lhs, next_rip);
        emit_load_xmm_op(e, 2, sz, rhs, next_rip);
        emit_cmpfp_lane(e, is_dbl, 4, 0, 2, 6, 7, imm);
        if (is_vex) {
            if (is_dbl) a64_vins_d0(e, 0, 4);
            else        a64_vins_s0(e, 0, 4);
            a64_str_q_uimm(e, 0, A64_X19, xmm_off(dst_x));
            emit_zero_ymm_upper(e, dst_x);
        } else {
            if (is_dbl) a64_str_d_uimm(e, 4, A64_X19, xmm_off(dst_x));
            else        a64_str_s_uimm(e, 4, A64_X19, xmm_off(dst_x));
        }
        return 1;
    }

    /* ---- Scalar FP Compares (UCOMISS / COMISS / UCOMISD / COMISD) ---- */
    case ZYDIS_MNEMONIC_UCOMISS: case ZYDIS_MNEMONIC_COMISS:
    case ZYDIS_MNEMONIC_UCOMISD: case ZYDIS_MNEMONIC_COMISD:
    case ZYDIS_MNEMONIC_VUCOMISS: case ZYDIS_MNEMONIC_VCOMISS:
    case ZYDIS_MNEMONIC_VUCOMISD: case ZYDIS_MNEMONIC_VCOMISD: {
        const int is_dbl = (m == ZYDIS_MNEMONIC_UCOMISD || m == ZYDIS_MNEMONIC_COMISD ||
                            m == ZYDIS_MNEMONIC_VUCOMISD || m == ZYDIS_MNEMONIC_VCOMISD);
        const int sz = is_dbl ? 8 : 4;
        emit_load_xmm_op(e, 0, sz, &ops[0], next_rip);
        emit_load_xmm_op(e, 1, sz, &ops[1], next_rip);
        a64_fcmp_s(e, is_dbl, 0, 1);
        /* Map ARM64 FCMP NZCV -> exact x86 RFLAGS (ZF=EQ|VS, PF=VS, CF=CC|VS, AF=SF=OF=0) */
        a64_cset(e, 1, A64_X9,  A64_CC_EQ);
        a64_cset(e, 1, A64_X10, A64_CC_VS);
        a64_cset(e, 1, A64_X11, A64_CC_CC);
        a64_orr_reg(e, 1, A64_X9, A64_X9, A64_X10);  /* ZF */
        a64_orr_reg(e, 1, A64_X11, A64_X11, A64_X10); /* CF */
        a64_ldr_uimm(e, 8, A64_X12, A64_X19, (uint32_t)offsetof(GuestCpuState, rflags));
        a64_movz(e, 1, A64_X13, 0x08D5u, 0);
        a64_bic_reg(e, 1, A64_X12, A64_X12, A64_X13);
        a64_orr_reg(e, 1, A64_X12, A64_X12, A64_X11);
        a64_orr_lsl(e, 1, A64_X12, A64_X12, A64_X10, 2);
        a64_orr_lsl(e, 1, A64_X12, A64_X12, A64_X9,  6);
        a64_str_uimm(e, 8, A64_X12, A64_X19, (uint32_t)offsetof(GuestCpuState, rflags));
        return 1;
    }

    /* ---- Scalar FP <-> Int / Float <-> Double Conversions ---- */
    case ZYDIS_MNEMONIC_CVTSS2SD: case ZYDIS_MNEMONIC_CVTSD2SS:
    case ZYDIS_MNEMONIC_VCVTSS2SD: case ZYDIS_MNEMONIC_VCVTSD2SS: {
        if (!dst_is_x) return 0;
        const int to_dbl = (m == ZYDIS_MNEMONIC_CVTSS2SD || m == ZYDIS_MNEMONIC_VCVTSS2SD);
        const ZydisDecodedOperand *src_op = is_vex ? &ops[2] : &ops[1];
        if (is_vex) emit_load_xmm_op(e, 2, 16, &ops[1], next_rip);
        if (to_dbl) {
            emit_load_xmm_op(e, 0, 4, src_op, next_rip);
            a64_fcvt_s_to_d(e, 0, 0);
            if (is_vex) { a64_vins_d0(e, 2, 0); a64_str_q_uimm(e, 2, A64_X19, xmm_off(dst_x)); emit_zero_ymm_upper(e, dst_x); }
            else        { a64_str_d_uimm(e, 0, A64_X19, xmm_off(dst_x)); }
        } else {
            emit_load_xmm_op(e, 0, 8, src_op, next_rip);
            a64_fcvt_d_to_s(e, 0, 0);
            if (is_vex) { a64_vins_s0(e, 2, 0); a64_str_q_uimm(e, 2, A64_X19, xmm_off(dst_x)); emit_zero_ymm_upper(e, dst_x); }
            else        { a64_str_s_uimm(e, 0, A64_X19, xmm_off(dst_x)); }
        }
        return 1;
    }

    case ZYDIS_MNEMONIC_CVTSI2SS: case ZYDIS_MNEMONIC_CVTSI2SD:
    case ZYDIS_MNEMONIC_VCVTSI2SS: case ZYDIS_MNEMONIC_VCVTSI2SD: {
        if (!dst_is_x) return 0;
        const int is_dbl = (m == ZYDIS_MNEMONIC_CVTSI2SD || m == ZYDIS_MNEMONIC_VCVTSI2SD);
        const ZydisDecodedOperand *src_op = is_vex ? &ops[2] : &ops[1];
        if (is_vex) emit_load_xmm_op(e, 2, 16, &ops[1], next_rip);
        emit_load_op(e, A64_X9, A64_X10, A64_X11, src_op, next_rip);
        a64_scvtf(e, src_op->size == 64, is_dbl, 0, A64_X9);
        if (is_vex) {
            if (is_dbl) a64_vins_d0(e, 2, 0);
            else        a64_vins_s0(e, 2, 0);
            a64_str_q_uimm(e, 2, A64_X19, xmm_off(dst_x));
            emit_zero_ymm_upper(e, dst_x);
        } else {
            if (is_dbl) a64_str_d_uimm(e, 0, A64_X19, xmm_off(dst_x));
            else        a64_str_s_uimm(e, 0, A64_X19, xmm_off(dst_x));
        }
        return 1;
    }

    case ZYDIS_MNEMONIC_CVTTSS2SI: case ZYDIS_MNEMONIC_CVTTSD2SI:
    case ZYDIS_MNEMONIC_VCVTTSS2SI: case ZYDIS_MNEMONIC_VCVTTSD2SI: {
        const int is_dbl = (m == ZYDIS_MNEMONIC_CVTTSD2SI || m == ZYDIS_MNEMONIC_VCVTTSD2SI);
        emit_load_xmm_op(e, 0, is_dbl ? 8 : 4, &ops[1], next_rip);
        a64_fcvtzs(e, ops[0].size == 64, is_dbl, A64_X9, 0);
        emit_store_op(e, &ops[0], A64_X9, A64_X10, A64_X11, next_rip);
        return 1;
    }

    default:
        return 0;
    }
}

/* ---- Pre-Decoded Basic Block & Dead-Flags Liveness Analysis ---- */

typedef struct DecodedInsn {
    ZydisDecodedInstruction insn;
    ZydisDecodedOperand     ops[ZYDIS_MAX_OPERAND_COUNT];
    uint64_t                rip;
    uint64_t                next_rip;
    uint8_t                 flags_live_after;
} DecodedInsn;

static int insn_writes_all_arith_flags(const ZydisDecodedInstruction *in) {
    if (in->attributes & ZYDIS_ATTRIB_HAS_LOCK) return 0;
    switch (in->mnemonic) {
    case ZYDIS_MNEMONIC_ADD:  case ZYDIS_MNEMONIC_SUB: case ZYDIS_MNEMONIC_CMP:
    case ZYDIS_MNEMONIC_AND:  case ZYDIS_MNEMONIC_OR:  case ZYDIS_MNEMONIC_XOR:
    case ZYDIS_MNEMONIC_TEST: case ZYDIS_MNEMONIC_NEG:
        return 1;
    default:
        return 0;
    }
}

static int insn_reads_flags(const ZydisDecodedInstruction *in) {
    if (in->attributes & ZYDIS_ATTRIB_HAS_LOCK) return 1;
    if (mnemonic_to_x86_cc(in->mnemonic) >= 0) return 1;
    switch (in->mnemonic) {
    case ZYDIS_MNEMONIC_ADC: case ZYDIS_MNEMONIC_SBB:
    case ZYDIS_MNEMONIC_PUSHF: case ZYDIS_MNEMONIC_PUSHFD: case ZYDIS_MNEMONIC_PUSHFQ:
    case ZYDIS_MNEMONIC_LAHF: case ZYDIS_MNEMONIC_RCL: case ZYDIS_MNEMONIC_RCR:
    case ZYDIS_MNEMONIC_CLC: case ZYDIS_MNEMONIC_STC: case ZYDIS_MNEMONIC_CMC:
        return 1;
    /* Known flag-independent instructions: */
    case ZYDIS_MNEMONIC_NOP: case ZYDIS_MNEMONIC_PAUSE:
    case ZYDIS_MNEMONIC_LFENCE: case ZYDIS_MNEMONIC_SFENCE: case ZYDIS_MNEMONIC_MFENCE:
    case ZYDIS_MNEMONIC_CLD: case ZYDIS_MNEMONIC_STD:
    case ZYDIS_MNEMONIC_MOV: case ZYDIS_MNEMONIC_MOVZX: case ZYDIS_MNEMONIC_MOVSX: case ZYDIS_MNEMONIC_MOVSXD:
    case ZYDIS_MNEMONIC_LEA: case ZYDIS_MNEMONIC_PUSH: case ZYDIS_MNEMONIC_POP: case ZYDIS_MNEMONIC_LEAVE:
    case ZYDIS_MNEMONIC_CBW: case ZYDIS_MNEMONIC_CWDE: case ZYDIS_MNEMONIC_CDQE:
    case ZYDIS_MNEMONIC_CDQ: case ZYDIS_MNEMONIC_CQO:
    case ZYDIS_MNEMONIC_BSWAP: case ZYDIS_MNEMONIC_MOVBE:
    case ZYDIS_MNEMONIC_LZCNT: case ZYDIS_MNEMONIC_TZCNT: case ZYDIS_MNEMONIC_POPCNT:
    case ZYDIS_MNEMONIC_ANDN: case ZYDIS_MNEMONIC_BLSR: case ZYDIS_MNEMONIC_BLSI: case ZYDIS_MNEMONIC_BLSMSK:
    case ZYDIS_MNEMONIC_ADD: case ZYDIS_MNEMONIC_SUB: case ZYDIS_MNEMONIC_CMP:
    case ZYDIS_MNEMONIC_INC: case ZYDIS_MNEMONIC_DEC: case ZYDIS_MNEMONIC_NEG: case ZYDIS_MNEMONIC_NOT:
    case ZYDIS_MNEMONIC_AND: case ZYDIS_MNEMONIC_OR: case ZYDIS_MNEMONIC_XOR: case ZYDIS_MNEMONIC_TEST:
    case ZYDIS_MNEMONIC_SHL: case ZYDIS_MNEMONIC_SHR: case ZYDIS_MNEMONIC_SAR:
    case ZYDIS_MNEMONIC_ROL: case ZYDIS_MNEMONIC_ROR:
    case ZYDIS_MNEMONIC_IMUL:
    case ZYDIS_MNEMONIC_CPUID: case ZYDIS_MNEMONIC_RDTSC: case ZYDIS_MNEMONIC_RDTSCP: case ZYDIS_MNEMONIC_XGETBV:
    case ZYDIS_MNEMONIC_JMP: case ZYDIS_MNEMONIC_JRCXZ: case ZYDIS_MNEMONIC_JECXZ:
    case ZYDIS_MNEMONIC_CALL: case ZYDIS_MNEMONIC_RET:
    case ZYDIS_MNEMONIC_INT3: case ZYDIS_MNEMONIC_UD2: case ZYDIS_MNEMONIC_HLT:
    /* SSE/SSE2/SSSE3/SSE4/AVX ops never read integer RFLAGS: */
    case ZYDIS_MNEMONIC_MOVAPS: case ZYDIS_MNEMONIC_MOVUPS: case ZYDIS_MNEMONIC_MOVAPD: case ZYDIS_MNEMONIC_MOVUPD:
    case ZYDIS_MNEMONIC_MOVDQA: case ZYDIS_MNEMONIC_MOVDQU: case ZYDIS_MNEMONIC_MOVSS: case ZYDIS_MNEMONIC_MOVSD:
    case ZYDIS_MNEMONIC_MOVD: case ZYDIS_MNEMONIC_MOVQ:
    case ZYDIS_MNEMONIC_MOVNTDQ: case ZYDIS_MNEMONIC_MOVNTPS: case ZYDIS_MNEMONIC_MOVNTPD: case ZYDIS_MNEMONIC_MOVNTDQA:
    case ZYDIS_MNEMONIC_LDDQU:
    case ZYDIS_MNEMONIC_VMOVAPS: case ZYDIS_MNEMONIC_VMOVUPS: case ZYDIS_MNEMONIC_VMOVAPD: case ZYDIS_MNEMONIC_VMOVUPD:
    case ZYDIS_MNEMONIC_VMOVDQA: case ZYDIS_MNEMONIC_VMOVDQU: case ZYDIS_MNEMONIC_VMOVSS: case ZYDIS_MNEMONIC_VMOVSD:
    case ZYDIS_MNEMONIC_VMOVD: case ZYDIS_MNEMONIC_VMOVQ:
    case ZYDIS_MNEMONIC_VMOVNTDQ: case ZYDIS_MNEMONIC_VMOVNTPS: case ZYDIS_MNEMONIC_VMOVNTPD: case ZYDIS_MNEMONIC_VMOVNTDQA:
    case ZYDIS_MNEMONIC_VLDDQU:
    case ZYDIS_MNEMONIC_XORPS: case ZYDIS_MNEMONIC_XORPD: case ZYDIS_MNEMONIC_PXOR:
    case ZYDIS_MNEMONIC_ANDPS: case ZYDIS_MNEMONIC_ANDPD: case ZYDIS_MNEMONIC_PAND:
    case ZYDIS_MNEMONIC_ORPS:  case ZYDIS_MNEMONIC_ORPD:  case ZYDIS_MNEMONIC_POR:
    case ZYDIS_MNEMONIC_ANDNPS: case ZYDIS_MNEMONIC_ANDNPD: case ZYDIS_MNEMONIC_PANDN:
    case ZYDIS_MNEMONIC_VXORPS: case ZYDIS_MNEMONIC_VXORPD: case ZYDIS_MNEMONIC_VPXOR:
    case ZYDIS_MNEMONIC_VANDPS: case ZYDIS_MNEMONIC_VANDPD: case ZYDIS_MNEMONIC_VPAND:
    case ZYDIS_MNEMONIC_VORPS:  case ZYDIS_MNEMONIC_VORPD:  case ZYDIS_MNEMONIC_VPOR:
    case ZYDIS_MNEMONIC_VANDNPS: case ZYDIS_MNEMONIC_VANDNPD: case ZYDIS_MNEMONIC_VPANDN:
    case ZYDIS_MNEMONIC_ADDSS: case ZYDIS_MNEMONIC_SUBSS: case ZYDIS_MNEMONIC_MULSS: case ZYDIS_MNEMONIC_DIVSS:
    case ZYDIS_MNEMONIC_SQRTSS: case ZYDIS_MNEMONIC_MINSS: case ZYDIS_MNEMONIC_MAXSS:
    case ZYDIS_MNEMONIC_ADDSD: case ZYDIS_MNEMONIC_SUBSD: case ZYDIS_MNEMONIC_MULSD: case ZYDIS_MNEMONIC_DIVSD:
    case ZYDIS_MNEMONIC_SQRTSD: case ZYDIS_MNEMONIC_MINSD: case ZYDIS_MNEMONIC_MAXSD:
    case ZYDIS_MNEMONIC_VADDSS: case ZYDIS_MNEMONIC_VSUBSS: case ZYDIS_MNEMONIC_VMULSS: case ZYDIS_MNEMONIC_VDIVSS:
    case ZYDIS_MNEMONIC_VSQRTSS: case ZYDIS_MNEMONIC_VMINSS: case ZYDIS_MNEMONIC_VMAXSS:
    case ZYDIS_MNEMONIC_VADDSD: case ZYDIS_MNEMONIC_VSUBSD: case ZYDIS_MNEMONIC_VMULSD: case ZYDIS_MNEMONIC_VDIVSD:
    case ZYDIS_MNEMONIC_VSQRTSD: case ZYDIS_MNEMONIC_VMINSD: case ZYDIS_MNEMONIC_VMAXSD:
    case ZYDIS_MNEMONIC_ADDPS: case ZYDIS_MNEMONIC_SUBPS: case ZYDIS_MNEMONIC_MULPS: case ZYDIS_MNEMONIC_DIVPS:
    case ZYDIS_MNEMONIC_SQRTPS: case ZYDIS_MNEMONIC_MINPS: case ZYDIS_MNEMONIC_MAXPS:
    case ZYDIS_MNEMONIC_RCPPS: case ZYDIS_MNEMONIC_RSQRTPS:
    case ZYDIS_MNEMONIC_ADDPD: case ZYDIS_MNEMONIC_SUBPD: case ZYDIS_MNEMONIC_MULPD: case ZYDIS_MNEMONIC_DIVPD:
    case ZYDIS_MNEMONIC_SQRTPD: case ZYDIS_MNEMONIC_MINPD: case ZYDIS_MNEMONIC_MAXPD:
    case ZYDIS_MNEMONIC_VADDPS: case ZYDIS_MNEMONIC_VSUBPS: case ZYDIS_MNEMONIC_VMULPS: case ZYDIS_MNEMONIC_VDIVPS:
    case ZYDIS_MNEMONIC_VSQRTPS: case ZYDIS_MNEMONIC_VMINPS: case ZYDIS_MNEMONIC_VMAXPS:
    case ZYDIS_MNEMONIC_VRCPPS: case ZYDIS_MNEMONIC_VRSQRTPS:
    case ZYDIS_MNEMONIC_VADDPD: case ZYDIS_MNEMONIC_VSUBPD: case ZYDIS_MNEMONIC_VMULPD: case ZYDIS_MNEMONIC_VDIVPD:
    case ZYDIS_MNEMONIC_VSQRTPD: case ZYDIS_MNEMONIC_VMINPD: case ZYDIS_MNEMONIC_VMAXPD:
    case ZYDIS_MNEMONIC_UCOMISS: case ZYDIS_MNEMONIC_COMISS: case ZYDIS_MNEMONIC_UCOMISD: case ZYDIS_MNEMONIC_COMISD:
    case ZYDIS_MNEMONIC_VUCOMISS: case ZYDIS_MNEMONIC_VCOMISS: case ZYDIS_MNEMONIC_VUCOMISD: case ZYDIS_MNEMONIC_VCOMISD:
    case ZYDIS_MNEMONIC_CMPPS: case ZYDIS_MNEMONIC_VCMPPS: case ZYDIS_MNEMONIC_CMPPD: case ZYDIS_MNEMONIC_VCMPPD:
    case ZYDIS_MNEMONIC_CMPSS: case ZYDIS_MNEMONIC_VCMPSS: case ZYDIS_MNEMONIC_CMPSD: case ZYDIS_MNEMONIC_VCMPSD:
    case ZYDIS_MNEMONIC_CVTSS2SD: case ZYDIS_MNEMONIC_CVTSD2SS: case ZYDIS_MNEMONIC_CVTSI2SS:
    case ZYDIS_MNEMONIC_CVTSI2SD: case ZYDIS_MNEMONIC_CVTTSS2SI: case ZYDIS_MNEMONIC_CVTTSD2SI:
    case ZYDIS_MNEMONIC_VCVTSS2SD: case ZYDIS_MNEMONIC_VCVTSD2SS: case ZYDIS_MNEMONIC_VCVTSI2SS:
    case ZYDIS_MNEMONIC_VCVTSI2SD: case ZYDIS_MNEMONIC_VCVTTSS2SI: case ZYDIS_MNEMONIC_VCVTTSD2SI:
    case ZYDIS_MNEMONIC_PADDB: case ZYDIS_MNEMONIC_PADDW: case ZYDIS_MNEMONIC_PADDD: case ZYDIS_MNEMONIC_PADDQ:
    case ZYDIS_MNEMONIC_PSUBB: case ZYDIS_MNEMONIC_PSUBW: case ZYDIS_MNEMONIC_PSUBD: case ZYDIS_MNEMONIC_PSUBQ:
    case ZYDIS_MNEMONIC_PCMPEQB: case ZYDIS_MNEMONIC_PCMPEQW: case ZYDIS_MNEMONIC_PCMPEQD: case ZYDIS_MNEMONIC_PCMPEQQ:
    case ZYDIS_MNEMONIC_VPADDB: case ZYDIS_MNEMONIC_VPADDW: case ZYDIS_MNEMONIC_VPADDD: case ZYDIS_MNEMONIC_VPADDQ:
    case ZYDIS_MNEMONIC_VPSUBB: case ZYDIS_MNEMONIC_VPSUBW: case ZYDIS_MNEMONIC_VPSUBD: case ZYDIS_MNEMONIC_VPSUBQ:
    case ZYDIS_MNEMONIC_VPCMPEQB: case ZYDIS_MNEMONIC_VPCMPEQW: case ZYDIS_MNEMONIC_VPCMPEQD: case ZYDIS_MNEMONIC_VPCMPEQQ:
    case ZYDIS_MNEMONIC_PSLLW: case ZYDIS_MNEMONIC_VPSLLW: case ZYDIS_MNEMONIC_PSRLW: case ZYDIS_MNEMONIC_VPSRLW:
    case ZYDIS_MNEMONIC_PSRAW: case ZYDIS_MNEMONIC_VPSRAW: case ZYDIS_MNEMONIC_PSLLD: case ZYDIS_MNEMONIC_VPSLLD:
    case ZYDIS_MNEMONIC_PSRLD: case ZYDIS_MNEMONIC_VPSRLD: case ZYDIS_MNEMONIC_PSRAD: case ZYDIS_MNEMONIC_VPSRAD:
    case ZYDIS_MNEMONIC_PSLLQ: case ZYDIS_MNEMONIC_VPSLLQ: case ZYDIS_MNEMONIC_PSRLQ: case ZYDIS_MNEMONIC_VPSRLQ:
    case ZYDIS_MNEMONIC_MOVSLDUP: case ZYDIS_MNEMONIC_VMOVSLDUP:
    case ZYDIS_MNEMONIC_MOVSHDUP: case ZYDIS_MNEMONIC_VMOVSHDUP:
    case ZYDIS_MNEMONIC_MOVDDUP:  case ZYDIS_MNEMONIC_VMOVDDUP:
    case ZYDIS_MNEMONIC_VBROADCASTSS: case ZYDIS_MNEMONIC_VBROADCASTSD: case ZYDIS_MNEMONIC_VBROADCASTF128:
    case ZYDIS_MNEMONIC_VPBROADCASTB: case ZYDIS_MNEMONIC_VPBROADCASTW:
    case ZYDIS_MNEMONIC_VPBROADCASTD: case ZYDIS_MNEMONIC_VPBROADCASTQ:
    case ZYDIS_MNEMONIC_INSERTPS: case ZYDIS_MNEMONIC_VINSERTPS:
    case ZYDIS_MNEMONIC_EXTRACTPS: case ZYDIS_MNEMONIC_VEXTRACTPS:
    case ZYDIS_MNEMONIC_PINSRB: case ZYDIS_MNEMONIC_VPINSRB:
    case ZYDIS_MNEMONIC_PINSRW: case ZYDIS_MNEMONIC_VPINSRW:
    case ZYDIS_MNEMONIC_PINSRD: case ZYDIS_MNEMONIC_VPINSRD:
    case ZYDIS_MNEMONIC_PINSRQ: case ZYDIS_MNEMONIC_VPINSRQ:
    case ZYDIS_MNEMONIC_PEXTRB: case ZYDIS_MNEMONIC_VPEXTRB:
    case ZYDIS_MNEMONIC_PEXTRW: case ZYDIS_MNEMONIC_VPEXTRW:
    case ZYDIS_MNEMONIC_PEXTRD: case ZYDIS_MNEMONIC_VPEXTRD:
    case ZYDIS_MNEMONIC_PEXTRQ: case ZYDIS_MNEMONIC_VPEXTRQ:
    case ZYDIS_MNEMONIC_VINSERTF128: case ZYDIS_MNEMONIC_VEXTRACTF128:
    case ZYDIS_MNEMONIC_PSHUFD: case ZYDIS_MNEMONIC_VPSHUFD:
    case ZYDIS_MNEMONIC_VPERMILPS: case ZYDIS_MNEMONIC_VPERMILPD:
    case ZYDIS_MNEMONIC_SHUFPS: case ZYDIS_MNEMONIC_VSHUFPS:
    case ZYDIS_MNEMONIC_SHUFPD: case ZYDIS_MNEMONIC_VSHUFPD:
    case ZYDIS_MNEMONIC_UNPCKLPS: case ZYDIS_MNEMONIC_VUNPCKLPS:
    case ZYDIS_MNEMONIC_UNPCKHPS: case ZYDIS_MNEMONIC_VUNPCKHPS:
    case ZYDIS_MNEMONIC_PUNPCKLDQ: case ZYDIS_MNEMONIC_VPUNPCKLDQ:
    case ZYDIS_MNEMONIC_PUNPCKHDQ: case ZYDIS_MNEMONIC_VPUNPCKHDQ:
    case ZYDIS_MNEMONIC_PUNPCKLBW: case ZYDIS_MNEMONIC_VPUNPCKLBW:
    case ZYDIS_MNEMONIC_PUNPCKHBW: case ZYDIS_MNEMONIC_VPUNPCKHBW:
    case ZYDIS_MNEMONIC_PUNPCKLWD: case ZYDIS_MNEMONIC_VPUNPCKLWD:
    case ZYDIS_MNEMONIC_PUNPCKHWD: case ZYDIS_MNEMONIC_VPUNPCKHWD:
    case ZYDIS_MNEMONIC_PUNPCKLQDQ: case ZYDIS_MNEMONIC_VPUNPCKLQDQ:
    case ZYDIS_MNEMONIC_PUNPCKHQDQ: case ZYDIS_MNEMONIC_VPUNPCKHQDQ:
    case ZYDIS_MNEMONIC_UNPCKLPD: case ZYDIS_MNEMONIC_VUNPCKLPD:
    case ZYDIS_MNEMONIC_UNPCKHPD: case ZYDIS_MNEMONIC_VUNPCKHPD:
    case ZYDIS_MNEMONIC_MOVLHPS: case ZYDIS_MNEMONIC_VMOVLHPS:
    case ZYDIS_MNEMONIC_MOVHLPS: case ZYDIS_MNEMONIC_VMOVHLPS:
    case ZYDIS_MNEMONIC_PSHUFB: case ZYDIS_MNEMONIC_VPSHUFB:
    case ZYDIS_MNEMONIC_BLENDPS: case ZYDIS_MNEMONIC_VBLENDPS:
    case ZYDIS_MNEMONIC_BLENDPD: case ZYDIS_MNEMONIC_VBLENDPD:
    case ZYDIS_MNEMONIC_PBLENDW: case ZYDIS_MNEMONIC_VPBLENDW:
    case ZYDIS_MNEMONIC_BLENDVPS: case ZYDIS_MNEMONIC_VBLENDVPS:
    case ZYDIS_MNEMONIC_BLENDVPD: case ZYDIS_MNEMONIC_VBLENDVPD:
    case ZYDIS_MNEMONIC_PBLENDVB: case ZYDIS_MNEMONIC_VPBLENDVB:
    case ZYDIS_MNEMONIC_DPPS: case ZYDIS_MNEMONIC_VDPPS:
        return 0;
    default:
        return 1; /* Conservative for unknown slow_op */
    }
}

static int is_block_terminator(ZydisMnemonic m) {
    switch (m) {
    case ZYDIS_MNEMONIC_JMP: case ZYDIS_MNEMONIC_CALL: case ZYDIS_MNEMONIC_RET:
    case ZYDIS_MNEMONIC_JRCXZ: case ZYDIS_MNEMONIC_JECXZ:
    case ZYDIS_MNEMONIC_INT3: case ZYDIS_MNEMONIC_UD2: case ZYDIS_MNEMONIC_HLT:
    case ZYDIS_MNEMONIC_JO:  case ZYDIS_MNEMONIC_JNO:
    case ZYDIS_MNEMONIC_JB:  case ZYDIS_MNEMONIC_JNB:
    case ZYDIS_MNEMONIC_JZ:  case ZYDIS_MNEMONIC_JNZ:
    case ZYDIS_MNEMONIC_JBE: case ZYDIS_MNEMONIC_JNBE:
    case ZYDIS_MNEMONIC_JS:  case ZYDIS_MNEMONIC_JNS:
    case ZYDIS_MNEMONIC_JP:  case ZYDIS_MNEMONIC_JNP:
    case ZYDIS_MNEMONIC_JL:  case ZYDIS_MNEMONIC_JNL:
    case ZYDIS_MNEMONIC_JLE: case ZYDIS_MNEMONIC_JNLE:
        return 1;
    default:
        return 0;
    }
}

static int is_jcc_mnemonic(ZydisMnemonic m) {
    switch (m) {
    case ZYDIS_MNEMONIC_JO:  case ZYDIS_MNEMONIC_JNO:
    case ZYDIS_MNEMONIC_JB:  case ZYDIS_MNEMONIC_JNB:
    case ZYDIS_MNEMONIC_JZ:  case ZYDIS_MNEMONIC_JNZ:
    case ZYDIS_MNEMONIC_JBE: case ZYDIS_MNEMONIC_JNBE:
    case ZYDIS_MNEMONIC_JS:  case ZYDIS_MNEMONIC_JNS:
    case ZYDIS_MNEMONIC_JP:  case ZYDIS_MNEMONIC_JNP:
    case ZYDIS_MNEMONIC_JL:  case ZYDIS_MNEMONIC_JNL:
    case ZYDIS_MNEMONIC_JLE: case ZYDIS_MNEMONIC_JNLE:
        return 1;
    default:
        return 0;
    }
}

/* Cross-block dead-flags analysis: returns 0 only if the guest code starting at `rip` provably
 * overwrites every arithmetic flag (CF/PF/AF/ZF/SF/OF) before reading any of them, scanning at
 * most one basic block. In that case RFLAGS on any edge into `rip` is dead and the edge does not
 * need to materialize it. Anything unknown (thunks, out-of-image targets, decode failures, block
 * terminators, unrecognized instructions) is conservatively reported as live. */
#define JIT_FLAGS_LOOKAHEAD 16
static int jit_flags_live_at(uint64_t rip) {
    if (guest_cpu_is_thunk((uintptr_t)rip) || rip == JIT_RETURN_SENTINEL || rip == 0) return 1;
    uint64_t limit = UINT64_MAX;
    if (g_jit.image_size != 0) {
        if (rip < g_jit.image_base || rip >= g_jit.image_base + g_jit.image_size) return 1;
        limit = g_jit.image_base + g_jit.image_size;
    }
    ZydisDecodedInstruction insn;
    ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
    for (int i = 0; i < JIT_FLAGS_LOOKAHEAD && rip < limit; ++i) {
        const uint64_t avail = limit - rip;
        if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&g_jit.decoder, (const void *)(uintptr_t)rip,
                                                 avail < 15 ? (ZyanUSize)avail : 15, &insn, ops)))
            return 1;
        if (insn_reads_flags(&insn)) return 1;
        if (insn_writes_all_arith_flags(&insn)) return 0;
        if (is_block_terminator(insn.mnemonic)) return 1;
        rip += insn.length;
    }
    return 1;
}

/* ---- Basic Block Compiler (Must hold g_jit.compile_lock) ---- */
static JitBlock *jit_compile_block_locked(uint64_t start_rip) {
    /* 1. Pre-decode the entire basic block */
    DecodedInsn blk[JIT_MAX_BLOCK_INSNS];
    uint32_t count = 0;
    uint64_t rip = start_rip;
    int decode_failed = 0;

    while (count < JIT_MAX_BLOCK_INSNS) {
        if (count > 0 && g_jit.pre_hook_count > 0) {
            int hit_hook = 0;
            for (uint32_t hi = 0; hi < g_jit.pre_hook_count; ++hi) {
                if (g_jit.pre_hooks[hi].guest_rip == rip) { hit_hook = 1; break; }
            }
            if (hit_hook) break;
        }
        DecodedInsn *di = &blk[count];
        ZyanStatus st = ZydisDecoderDecodeFull(&g_jit.decoder, (const void *)(uintptr_t)rip, 15,
                                               &di->insn, di->ops);
        if (!ZYAN_SUCCESS(st)) {
            decode_failed = 1;
            break;
        }
        di->rip = rip;
        di->next_rip = rip + di->insn.length;
        di->flags_live_after = 1;
        rip = di->next_rip;
        ++count;
        if (is_block_terminator(di->insn.mnemonic)) break;
    }

    /* 2. Backward dead-flags liveness pass, seeded with the successor's flag liveness when the
     *    block leaves through a single statically known edge (fallthrough or direct JMP). */
    int live = 1; /* conservative at block exit */
    if (count > 0 && !decode_failed) {
        const DecodedInsn *last = &blk[count - 1];
        if (!is_block_terminator(last->insn.mnemonic)) {
            live = jit_flags_live_at(last->next_rip);
        } else if (last->insn.mnemonic == ZYDIS_MNEMONIC_JMP &&
                   last->ops[0].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
            live = jit_flags_live_at(last->next_rip + (uint64_t)last->ops[0].imm.value.s);
        }
    }
    for (int i = (int)count - 1; i >= 0; --i) {
        blk[i].flags_live_after = (uint8_t)live;
        if (insn_writes_all_arith_flags(&blk[i].insn)) {
            live = 0;
        }
        if (insn_reads_flags(&blk[i].insn)) {
            live = 1;
        }
    }
    /* Does the block overwrite all arith flags from entry before ever reading them?
     * If so, a self-loop back-edge doesn't need to materialize RFLAGS on the taken branch! */
    const int block_kills_flags_on_entry = (live == 0);

    /* 3. Reserve space in 128 MiB MAP_JIT cache */
    g_jit.code_used = (g_jit.code_used + 15u) & ~(size_t)15u;
    if (g_jit.code_used + 65536u > g_jit.code_cap ||
        g_jit.slow_used + 256u >= g_jit.slow_cap ||
        g_jit.link_used + 256u >= g_jit.link_cap) {
        memset(g_jit.blocks, 0, g_jit.block_table_size * sizeof(JitBlock));
        g_jit.code_used = 0;
        g_jit.slow_used = 0;
        g_jit.link_used = 0;
        __atomic_fetch_add(&g_jit.cache_gen, 1, __ATOMIC_RELEASE);
    }

    uint8_t *code_start = g_jit.code_base + g_jit.code_used;
    Arm64Emitter em = {
        .buf = code_start,
        .cap = g_jit.code_cap - g_jit.code_used,
        .pos = 0,
        .overflow = 0,
    };

    pthread_jit_write_protect_np(0);

    /* NO prologue! X19=cpu, X20..X26=pinned GPRs, X27=_jit_exit_to_c, X28=fast_cache */
    for (uint32_t hi = 0; hi < g_jit.pre_hook_count; ++hi) {
        if (g_jit.pre_hooks[hi].guest_rip == start_rip) {
            emit_sync_pinned_out(&em);
            a64_mov_reg(&em, 1, A64_X0, A64_X19);
            a64_mov_imm64(&em, A64_X1, (uint64_t)(uintptr_t)g_jit.pre_hooks[hi].user_data);
            a64_call_abs(&em, (uintptr_t)g_jit.pre_hooks[hi].fn);
            emit_sync_pinned_in(&em);
        }
    }

    int block_ended = 0;

    for (uint32_t bi = 0; bi < count; ++bi) {
        const ZydisDecodedInstruction *insn = &blk[bi].insn;
        const ZydisDecodedOperand *ops = blk[bi].ops;
        const uint64_t cur_rip = blk[bi].rip;
        const uint64_t next_rip = blk[bi].next_rip;
        const int flags_live = blk[bi].flags_live_after;
        if (g_jstats.enabled) jit_stats_context(cur_rip, insn);
        const int has_lock = (insn->attributes & ZYDIS_ATTRIB_HAS_LOCK) != 0;

        if (has_lock) {
            emit_slow_op_call(&em, insn, ops, cur_rip, next_rip);
            continue;
        }

        /* ---- Fast Fusion: 32/64-bit CMP / TEST / SUB / ADD / DEC / INC + Jcc ---- */
        if (bi + 1 < count && is_jcc_mnemonic(blk[bi + 1].insn.mnemonic)) {
            const ZydisMnemonic m = insn->mnemonic;
            const ZydisMnemonic jm = blk[bi + 1].insn.mnemonic;
            const int is_alu_cmp = (m == ZYDIS_MNEMONIC_CMP || m == ZYDIS_MNEMONIC_SUB ||
                                    m == ZYDIS_MNEMONIC_ADD || m == ZYDIS_MNEMONIC_TEST ||
                                    m == ZYDIS_MNEMONIC_AND || m == ZYDIS_MNEMONIC_OR ||
                                    m == ZYDIS_MNEMONIC_XOR || m == ZYDIS_MNEMONIC_DEC ||
                                    m == ZYDIS_MNEMONIC_INC);
            if (is_alu_cmp && (ops[0].size == 32 || ops[0].size == 64)) {
                const int is64 = (ops[0].size == 64);
                const int x86_cc = mnemonic_to_x86_cc(jm);
                int kind = -1;
                if (m == ZYDIS_MNEMONIC_CMP || m == ZYDIS_MNEMONIC_SUB) kind = 0;
                else if (m == ZYDIS_MNEMONIC_ADD) kind = 1;
                else if (m == ZYDIS_MNEMONIC_TEST || m == ZYDIS_MNEMONIC_AND ||
                         m == ZYDIS_MNEMONIC_OR || m == ZYDIS_MNEMONIC_XOR) kind = 2;
                else if (m == ZYDIS_MNEMONIC_DEC && (x86_cc == 0x4 || x86_cc == 0x5 ||
                         x86_cc == 0x8 || x86_cc == 0x9 || x86_cc == 0xC || x86_cc == 0xD ||
                         x86_cc == 0xE || x86_cc == 0xF)) kind = 0;
                else if (m == ZYDIS_MNEMONIC_INC && (x86_cc == 0x4 || x86_cc == 0x5 ||
                         x86_cc == 0x8 || x86_cc == 0x9 || x86_cc == 0xC || x86_cc == 0xD ||
                         x86_cc == 0xE || x86_cc == 0xF)) kind = 1;

                const int arm_cc = (kind >= 0) ? x86_cc_to_a64_cc(x86_cc, kind) : -1;
                const uint64_t j_next = blk[bi + 1].next_rip;
                const uint64_t taken  = j_next + (uint64_t)blk[bi + 1].ops[0].imm.value.s;

                if (arm_cc >= 0) {
                    /* Emit the ALU op setting hardware NZCV! */
                    int ra = -1, rb = -1, rres = A64_X9;
                    if (m == ZYDIS_MNEMONIC_DEC || m == ZYDIS_MNEMONIC_INC) {
                        ra = emit_get_op_readonly(&em, &ops[0], ops[0].size, A64_X12, A64_X10, A64_X11, next_rip);
                        int dst_p = (ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER)
                            ? gpr_pinned_reg(zydis_reg_to_gpr(ops[0].reg.value, &(unsigned){0}, &(int){0})) : -1;
                        int out_r = (dst_p >= 0) ? dst_p : A64_X9;
                        if (m == ZYDIS_MNEMONIC_DEC) a64_subs_imm(&em, is64, out_r, ra, 1);
                        else                         a64_adds_imm(&em, is64, out_r, ra, 1);
                        if (dst_p < 0) emit_store_op(&em, &ops[0], out_r, A64_X10, A64_X11, next_rip);
                        rres = out_r;
                    } else if ((m == ZYDIS_MNEMONIC_CMP || m == ZYDIS_MNEMONIC_SUB || m == ZYDIS_MNEMONIC_ADD) &&
                               ops[1].type == ZYDIS_OPERAND_TYPE_IMMEDIATE &&
                               ops[1].imm.is_signed && ops[1].imm.value.s >= 0 && ops[1].imm.value.s < 4096) {
                        ra = emit_get_op_readonly(&em, &ops[0], ops[0].size, A64_X12, A64_X10, A64_X11, next_rip);
                        uint32_t imm = (uint32_t)ops[1].imm.value.s;
                        if (m == ZYDIS_MNEMONIC_CMP) {
                            a64_subs_imm(&em, is64, A64_X9, ra, imm);
                            rres = A64_X9;
                        } else {
                            int dst_p = (ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER)
                                ? gpr_pinned_reg(zydis_reg_to_gpr(ops[0].reg.value, &(unsigned){0}, &(int){0})) : -1;
                            int out_r = (dst_p >= 0) ? dst_p : A64_X9;
                            if (m == ZYDIS_MNEMONIC_ADD) a64_adds_imm(&em, is64, out_r, ra, imm);
                            else                         a64_subs_imm(&em, is64, out_r, ra, imm);
                            if (dst_p < 0) emit_store_op(&em, &ops[0], out_r, A64_X10, A64_X11, next_rip);
                            rres = out_r;
                        }
                    } else {
                        ra = emit_get_op_readonly(&em, &ops[0], ops[0].size, A64_X12, A64_X10, A64_X11, next_rip);
                        rb = emit_get_op_readonly(&em, &ops[1], ops[0].size, A64_X13, A64_X10, A64_X11, next_rip);
                        if (m == ZYDIS_MNEMONIC_CMP) {
                            a64_subs_reg(&em, is64, A64_X9, ra, rb);
                            rres = A64_X9;
                        } else if (m == ZYDIS_MNEMONIC_TEST) {
                            a64_ands_reg(&em, is64, A64_X9, ra, rb);
                            rres = A64_X9;
                        } else {
                            int dst_p = (ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER)
                                ? gpr_pinned_reg(zydis_reg_to_gpr(ops[0].reg.value, &(unsigned){0}, &(int){0})) : -1;
                            int out_r = (dst_p >= 0) ? dst_p : A64_X9;
                            if (m == ZYDIS_MNEMONIC_ADD)      a64_adds_reg(&em, is64, out_r, ra, rb);
                            else if (m == ZYDIS_MNEMONIC_SUB) a64_subs_reg(&em, is64, out_r, ra, rb);
                            else if (m == ZYDIS_MNEMONIC_AND) a64_ands_reg(&em, is64, out_r, ra, rb);
                            else if (m == ZYDIS_MNEMONIC_OR)  { a64_orr_reg(&em, is64, out_r, ra, rb); a64_ands_reg(&em, is64, A64_XZR, out_r, out_r); }
                            else                              { a64_eor_reg(&em, is64, out_r, ra, rb); a64_ands_reg(&em, is64, A64_XZR, out_r, out_r); }
                            if (dst_p < 0) emit_store_op(&em, &ops[0], out_r, A64_X10, A64_X11, next_rip);
                            rres = out_r;
                        }
                    }

                    /* Each edge only materializes RFLAGS into cpu->rflags if the code it leads to
                     * can observe it (cross-block dead-flags analysis). In typical compiled code the
                     * successor starts with its own CMP/TEST/ALU op, so both edges skip ~17 insns
                     * plus a load/store of cpu->rflags. */
                    const int is_incdec = (m == ZYDIS_MNEMONIC_INC || m == ZYDIS_MNEMONIC_DEC);
                    const int next_live  = !is_incdec && jit_flags_live_at(j_next);
                    /* FASTEST CASE: Self-loop back-edge where loop body kills flags on entry!
                     * Emits ONE single hardware `B.<arm_cc> loop_start` with ZERO RFLAGS writes inside the loop! */
                    if (taken == start_rip && block_kills_flags_on_entry) {
                        int32_t rel = -(int32_t)a64_tell(&em);
                        a64_b_cond(&em, arm_cc, rel);
                        /* Fallthrough exit (runs ONCE after loop exits): materialize RFLAGS if needed & chain */
                        if (next_live) {
                            emit_materialize_rflags_inline(&em, kind, rres, -1, -1, A64_X14, A64_X15, A64_X16);
                        } else if (!is_incdec) {
                            g_jit.flag_syncs_elided++;
                        }
                        emit_direct_chain(&em, start_rip, code_start, j_next);
                    } else {
                        const int taken_live = !is_incdec && jit_flags_live_at(taken);
                        /* Non-self-loop fused branch: branch directly on hardware NZCV! */
                        size_t b_taken_pos = a64_tell(&em);
                        a64_b_cond(&em, arm_cc, 0);
                        /* Not-taken path: materialize RFLAGS (if observable) & chain to j_next */
                        if (next_live) {
                            emit_materialize_rflags_inline(&em, kind, rres, -1, -1, A64_X14, A64_X15, A64_X16);
                        } else if (!is_incdec) {
                            g_jit.flag_syncs_elided++;
                        }
                        emit_direct_chain(&em, start_rip, code_start, j_next);
                        /* Taken path */
                        size_t taken_pos = a64_tell(&em);
                        a64_patch32(&em, b_taken_pos, 0x54000000u | ((((uint32_t)((taken_pos - b_taken_pos) >> 2)) & 0x7FFFFu) << 5) | (uint32_t)arm_cc);
                        if (taken_live) {
                            emit_materialize_rflags_inline(&em, kind, rres, -1, -1, A64_X14, A64_X15, A64_X16);
                        } else if (!is_incdec) {
                            g_jit.flag_syncs_elided++;
                        }
                        emit_direct_chain(&em, start_rip, code_start, taken);
                    }
                    block_ended = 1;
                    ++bi; /* consumed Jcc */
                    break;
                }
            }
        }

        switch (insn->mnemonic) {
        case ZYDIS_MNEMONIC_NOP:
            break;
        case ZYDIS_MNEMONIC_PAUSE:
            a64_yield(&em);
            break;
        case ZYDIS_MNEMONIC_LFENCE:
        case ZYDIS_MNEMONIC_SFENCE:
        case ZYDIS_MNEMONIC_MFENCE:
            a64_dmb_ish(&em);
            break;
        case ZYDIS_MNEMONIC_CLD:
            a64_ldr_uimm(&em, 8, A64_X9, A64_X19, (uint32_t)offsetof(GuestCpuState, rflags));
            a64_mov_imm64(&em, A64_X10, GUEST_RFLAG_DF);
            a64_bic_reg(&em, 1, A64_X9, A64_X9, A64_X10);
            a64_str_uimm(&em, 8, A64_X9, A64_X19, (uint32_t)offsetof(GuestCpuState, rflags));
            break;
        case ZYDIS_MNEMONIC_STD:
            a64_ldr_uimm(&em, 8, A64_X9, A64_X19, (uint32_t)offsetof(GuestCpuState, rflags));
            a64_mov_imm64(&em, A64_X10, GUEST_RFLAG_DF);
            a64_orr_reg(&em, 1, A64_X9, A64_X9, A64_X10);
            a64_str_uimm(&em, 8, A64_X9, A64_X19, (uint32_t)offsetof(GuestCpuState, rflags));
            break;

        /* ---- Data movement ---- */
        case ZYDIS_MNEMONIC_MOV: {
            if (ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER) {
                unsigned dbits = 0; int dhi = 0;
                int didx = zydis_reg_to_gpr(ops[0].reg.value, &dbits, &dhi);
                int dp = gpr_pinned_reg(didx);
                if (dp >= 0 && (dbits == 64 || dbits == 32)) {
                    emit_load_op(&em, dp, A64_X10, A64_X11, &ops[1], next_rip);
                    if (dbits == 32 && ops[1].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
                        a64_mov_reg(&em, 0, dp, dp);
                    }
                    break;
                }
            }
            int rs = emit_get_op_readonly(&em, &ops[1], ops[1].size, A64_X9, A64_X10, A64_X11, next_rip);
            emit_store_op(&em, &ops[0], rs, A64_X10, A64_X11, next_rip);
            break;
        }

        case ZYDIS_MNEMONIC_MOVZX:
            emit_load_op(&em, A64_X9, A64_X10, A64_X11, &ops[1], next_rip);
            if (ops[1].size == 8) a64_ubfx(&em, 1, A64_X9, A64_X9, 0, 8);
            else if (ops[1].size == 16) a64_ubfx(&em, 1, A64_X9, A64_X9, 0, 16);
            emit_store_op(&em, &ops[0], A64_X9, A64_X10, A64_X11, next_rip);
            break;

        case ZYDIS_MNEMONIC_MOVSX:
        case ZYDIS_MNEMONIC_MOVSXD:
            emit_load_op(&em, A64_X9, A64_X10, A64_X11, &ops[1], next_rip);
            if (ops[1].size == 8) a64_sbfx(&em, 1, A64_X9, A64_X9, 0, 8);
            else if (ops[1].size == 16) a64_sbfx(&em, 1, A64_X9, A64_X9, 0, 16);
            else if (ops[1].size == 32) a64_sbfx(&em, 1, A64_X9, A64_X9, 0, 32);
            emit_store_op(&em, &ops[0], A64_X9, A64_X10, A64_X11, next_rip);
            break;

        case ZYDIS_MNEMONIC_LEA: {
            if (ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER &&
                ops[1].mem.index == ZYDIS_REGISTER_NONE) {
                unsigned dbits = 0; int dhi = 0;
                int didx = zydis_reg_to_gpr(ops[0].reg.value, &dbits, &dhi);
                int dp = gpr_pinned_reg(didx);
                if (dp >= 0 && dbits == 64) {
                    emit_ea(&em, dp, A64_X10, &ops[1], next_rip);
                    break;
                }
            }
            emit_ea(&em, A64_X9, A64_X10, &ops[1], next_rip);
            emit_store_op(&em, &ops[0], A64_X9, A64_X10, A64_X11, next_rip);
            break;
        }

        case ZYDIS_MNEMONIC_PUSH: {
            int rs = emit_get_op_readonly(&em, &ops[0], ops[0].size, A64_X9, A64_X10, A64_X11, next_rip);
            if (ops[0].type == ZYDIS_OPERAND_TYPE_IMMEDIATE && ops[0].size < 64) {
                a64_sbfx(&em, 1, A64_X9, rs, 0, ops[0].size);
                rs = A64_X9;
            } else if (rs == A64_X23) {
                a64_mov_reg(&em, 1, A64_X9, A64_X23);
                rs = A64_X9;
            }
            a64_sub_imm(&em, 1, A64_X23, A64_X23, 8);
            a64_str_uimm(&em, 8, rs, A64_X23, 0);
            break;
        }

        case ZYDIS_MNEMONIC_POP:
            a64_ldr_uimm(&em, 8, A64_X9, A64_X23, 0);
            a64_add_imm(&em, 1, A64_X23, A64_X23, 8);
            emit_store_op(&em, &ops[0], A64_X9, A64_X10, A64_X11, next_rip);
            break;

        case ZYDIS_MNEMONIC_LEAVE:
            a64_mov_reg(&em, 1, A64_X23, A64_X24);
            a64_ldr_uimm(&em, 8, A64_X24, A64_X23, 0);
            a64_add_imm(&em, 1, A64_X23, A64_X23, 8);
            break;

        case ZYDIS_MNEMONIC_CBW:
            a64_sbfx(&em, 1, A64_X9, A64_X20, 0, 8);
            a64_bfi(&em, 1, A64_X20, A64_X9, 0, 16);
            break;
        case ZYDIS_MNEMONIC_CWDE:
            a64_sbfx(&em, 0, A64_X20, A64_X20, 0, 16);
            break;
        case ZYDIS_MNEMONIC_CDQE:
            a64_sbfx(&em, 1, A64_X20, A64_X20, 0, 32);
            break;
        case ZYDIS_MNEMONIC_CDQ:
            a64_asr_imm(&em, 0, A64_X22, A64_X20, 31);
            break;
        case ZYDIS_MNEMONIC_CQO:
            a64_asr_imm(&em, 1, A64_X22, A64_X20, 63);
            break;

        /* ---- BSWAP / MOVBE / BMI1 / LZCNT / TZCNT / POPCNT ---- */
        case ZYDIS_MNEMONIC_BSWAP:
            emit_load_op(&em, A64_X9, A64_X10, A64_X11, &ops[0], next_rip);
            a64_rev(&em, ops[0].size == 64, A64_X9, A64_X9);
            emit_store_op(&em, &ops[0], A64_X9, A64_X10, A64_X11, next_rip);
            break;

        case ZYDIS_MNEMONIC_MOVBE:
            emit_load_op(&em, A64_X9, A64_X10, A64_X11, &ops[1], next_rip);
            if (ops[0].size == 16) a64_rev16(&em, 0, A64_X9, A64_X9);
            else a64_rev(&em, ops[0].size == 64, A64_X9, A64_X9);
            emit_store_op(&em, &ops[0], A64_X9, A64_X10, A64_X11, next_rip);
            break;

        case ZYDIS_MNEMONIC_LZCNT:
            emit_load_op(&em, A64_X9, A64_X10, A64_X11, &ops[1], next_rip);
            if (ops[0].size == 64) {
                a64_clz(&em, 1, A64_X9, A64_X9);
            } else if (ops[0].size == 32) {
                a64_clz(&em, 0, A64_X9, A64_X9);
            } else {
                a64_lsl_imm(&em, 0, A64_X9, A64_X9, 16);
                a64_clz(&em, 0, A64_X9, A64_X9);
                a64_movz(&em, 0, A64_X10, 16, 0);
                a64_subs_reg(&em, 0, A64_XZR, A64_X9, A64_X10);
                a64_csel(&em, 0, A64_X9, A64_X10, A64_X9, A64_CC_HI);
            }
            emit_store_op(&em, &ops[0], A64_X9, A64_X10, A64_X11, next_rip);
            break;

        case ZYDIS_MNEMONIC_TZCNT:
            emit_load_op(&em, A64_X9, A64_X10, A64_X11, &ops[1], next_rip);
            a64_rbit(&em, ops[0].size == 64, A64_X9, A64_X9);
            a64_clz(&em, ops[0].size == 64, A64_X9, A64_X9);
            emit_store_op(&em, &ops[0], A64_X9, A64_X10, A64_X11, next_rip);
            break;

        case ZYDIS_MNEMONIC_ANDN:
            emit_load_op(&em, A64_X9, A64_X10, A64_X11, &ops[1], next_rip);
            emit_load_op(&em, A64_X12, A64_X10, A64_X11, &ops[2], next_rip);
            a64_bic_reg(&em, ops[0].size == 64, A64_X9, A64_X12, A64_X9);
            emit_store_op(&em, &ops[0], A64_X9, A64_X10, A64_X11, next_rip);
            if (flags_live) {
                a64_ands_reg(&em, ops[0].size == 64, A64_XZR, A64_X9, A64_X9);
                emit_materialize_rflags_inline(&em, 2, A64_X9, -1, -1, A64_X10, A64_X11, A64_X12);
            }
            break;

        case ZYDIS_MNEMONIC_BLSR:
            emit_load_op(&em, A64_X9, A64_X10, A64_X11, &ops[1], next_rip);
            a64_sub_imm(&em, ops[0].size == 64, A64_X10, A64_X9, 1);
            a64_and_reg(&em, ops[0].size == 64, A64_X9, A64_X9, A64_X10);
            emit_store_op(&em, &ops[0], A64_X9, A64_X10, A64_X11, next_rip);
            if (flags_live) {
                a64_ands_reg(&em, ops[0].size == 64, A64_XZR, A64_X9, A64_X9);
                emit_materialize_rflags_inline(&em, 2, A64_X9, -1, -1, A64_X10, A64_X11, A64_X12);
            }
            break;

        case ZYDIS_MNEMONIC_BLSI:
            emit_load_op(&em, A64_X9, A64_X10, A64_X11, &ops[1], next_rip);
            a64_sub_reg(&em, ops[0].size == 64, A64_X10, A64_XZR, A64_X9);
            a64_and_reg(&em, ops[0].size == 64, A64_X9, A64_X9, A64_X10);
            emit_store_op(&em, &ops[0], A64_X9, A64_X10, A64_X11, next_rip);
            if (flags_live) {
                a64_ands_reg(&em, ops[0].size == 64, A64_XZR, A64_X9, A64_X9);
                emit_materialize_rflags_inline(&em, 2, A64_X9, -1, -1, A64_X10, A64_X11, A64_X12);
            }
            break;

        case ZYDIS_MNEMONIC_BLSMSK:
            emit_load_op(&em, A64_X9, A64_X10, A64_X11, &ops[1], next_rip);
            a64_sub_imm(&em, ops[0].size == 64, A64_X10, A64_X9, 1);
            a64_eor_reg(&em, ops[0].size == 64, A64_X9, A64_X9, A64_X10);
            emit_store_op(&em, &ops[0], A64_X9, A64_X10, A64_X11, next_rip);
            if (flags_live) {
                a64_ands_reg(&em, ops[0].size == 64, A64_XZR, A64_X9, A64_X9);
                emit_materialize_rflags_inline(&em, 2, A64_X9, -1, -1, A64_X10, A64_X11, A64_X12);
            }
            break;

        case ZYDIS_MNEMONIC_POPCNT:
            emit_load_op(&em, A64_X9, A64_X10, A64_X11, &ops[1], next_rip);
            if (ops[1].size == 16) a64_ubfx(&em, 1, A64_X9, A64_X9, 0, 16);
            else if (ops[1].size == 32) a64_mov_reg(&em, 0, A64_X9, A64_X9);
            a64_emit(&em, 0x9E670120u); /* fmov d0, x9 */
            a64_emit(&em, 0x0E205800u); /* cnt v0.8b, v0.8b */
            a64_emit(&em, 0x0E31B800u); /* addv b0, v0.8b */
            a64_emit(&em, 0x0E013C09u); /* umov w9, v0.b[0] */
            emit_store_op(&em, &ops[0], A64_X9, A64_X10, A64_X11, next_rip);
            if (flags_live) {
                a64_ands_reg(&em, ops[0].size == 64, A64_XZR, A64_X9, A64_X9);
                emit_materialize_rflags_inline(&em, 2, A64_X9, -1, -1, A64_X10, A64_X11, A64_X12);
            }
            break;

        /* ---- Core Integer ALU with Dead-Flags Elimination & Inline ARM64 Flags ---- */
        case ZYDIS_MNEMONIC_ADD:
        case ZYDIS_MNEMONIC_SUB:
        case ZYDIS_MNEMONIC_CMP: {
            const int is64 = (ops[0].size == 64);
            const int is_add = (insn->mnemonic == ZYDIS_MNEMONIC_ADD);
            const int is_cmp = (insn->mnemonic == ZYDIS_MNEMONIC_CMP);

            if (!flags_live && !is_cmp) {
                /* DEAD FLAGS: 1 single native ARM64 ADD/SUB instruction! */
                int ra = emit_get_op_readonly(&em, &ops[0], ops[0].size, A64_X12, A64_X10, A64_X11, next_rip);
                int dst_p = (ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER && (ops[0].size == 32 || ops[0].size == 64))
                    ? gpr_pinned_reg(zydis_reg_to_gpr(ops[0].reg.value, &(unsigned){0}, &(int){0})) : -1;
                int out_r = (dst_p >= 0) ? dst_p : A64_X9;
                if (ops[1].type == ZYDIS_OPERAND_TYPE_IMMEDIATE &&
                    ops[1].imm.is_signed && ops[1].imm.value.s >= 0 && ops[1].imm.value.s < 4096) {
                    if (is_add) a64_add_imm(&em, is64, out_r, ra, (uint32_t)ops[1].imm.value.s);
                    else        a64_sub_imm(&em, is64, out_r, ra, (uint32_t)ops[1].imm.value.s);
                } else {
                    int rb = emit_get_op_readonly(&em, &ops[1], ops[0].size, A64_X13, A64_X10, A64_X11, next_rip);
                    if (is_add) a64_add_reg(&em, is64, out_r, ra, rb);
                    else        a64_sub_reg(&em, is64, out_r, ra, rb);
                }
                if (dst_p < 0) emit_store_op(&em, &ops[0], out_r, A64_X10, A64_X11, next_rip);
                break;
            }

            if (ops[0].size == 32 || ops[0].size == 64) {
                /* LIVE FLAGS (32/64-bit): Inline ARM64 ADDS/SUBS + MRS NZCV (ZERO C calls!) */
                int ra = emit_get_op_readonly(&em, &ops[0], ops[0].size, A64_X12, A64_X10, A64_X11, next_rip);
                int rb = emit_get_op_readonly(&em, &ops[1], ops[0].size, A64_X13, A64_X10, A64_X11, next_rip);
                if (is_add) a64_adds_reg(&em, is64, A64_X9, ra, rb);
                else        a64_subs_reg(&em, is64, A64_X9, ra, rb);
                emit_materialize_rflags_inline(&em, is_add ? 1 : 0, A64_X9, ra, rb, A64_X14, A64_X15, A64_X16);
                if (!is_cmp) emit_store_op(&em, &ops[0], A64_X9, A64_X10, A64_X11, next_rip);
            } else {
                /* LIVE FLAGS (8/16-bit): shift both operands to the top of a 32-bit register so
                 * one ADDS/SUBS gives the x86 SF/ZF/CF/OF of the narrow operation, then the same
                 * inline materialization as 32/64-bit (AF and PF only need the low bits). The
                 * bits above the operand width (immediates are sign-extended) shift out. */
                const int sh = 32 - (int)ops[0].size;
                emit_load_op(&em, A64_X12, A64_X10, A64_X11, &ops[0], next_rip);
                emit_load_op(&em, A64_X13, A64_X10, A64_X11, &ops[1], next_rip);
                if (is_add) a64_add_reg(&em, 0, A64_X9, A64_X12, A64_X13);
                else        a64_sub_reg(&em, 0, A64_X9, A64_X12, A64_X13);
                a64_lsl_imm(&em, 0, A64_X14, A64_X12, sh);
                a64_lsl_imm(&em, 0, A64_X15, A64_X13, sh);
                if (is_add) a64_adds_reg(&em, 0, A64_XZR, A64_X14, A64_X15);
                else        a64_subs_reg(&em, 0, A64_XZR, A64_X14, A64_X15);
                emit_materialize_rflags_inline(&em, is_add ? 1 : 0, A64_X9, A64_X12, A64_X13,
                                               A64_X14, A64_X15, A64_X16);
                if (!is_cmp) emit_store_op(&em, &ops[0], A64_X9, A64_X10, A64_X11, next_rip);
            }
            break;
        }

        case ZYDIS_MNEMONIC_ADC:
        case ZYDIS_MNEMONIC_SBB: {
            emit_load_op(&em, A64_X1, A64_X10, A64_X11, &ops[0], next_rip);
            emit_load_op(&em, A64_X2, A64_X10, A64_X11, &ops[1], next_rip);
            a64_mov_reg(&em, 1, A64_X0, A64_X19);
            uint16_t arg3 = (uint16_t)(ops[0].size | ((insn->mnemonic == ZYDIS_MNEMONIC_SBB ? 1u : 0u) << 8));
            a64_movz(&em, 1, A64_X3, arg3, 0);
            emit_stat_count(&em, JIT_STAT_HELPER, "jit_helper_adc_sbb");
            a64_call_abs(&em, (uintptr_t)jit_helper_adc_sbb);
            emit_store_op(&em, &ops[0], A64_X0, A64_X10, A64_X11, next_rip);
            break;
        }

        case ZYDIS_MNEMONIC_INC:
        case ZYDIS_MNEMONIC_DEC: {
            const int is64 = (ops[0].size == 64);
            const int is_dec = (insn->mnemonic == ZYDIS_MNEMONIC_DEC);
            if (!flags_live) {
                int ra = emit_get_op_readonly(&em, &ops[0], ops[0].size, A64_X12, A64_X10, A64_X11, next_rip);
                int dst_p = (ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER && (ops[0].size == 32 || ops[0].size == 64))
                    ? gpr_pinned_reg(zydis_reg_to_gpr(ops[0].reg.value, &(unsigned){0}, &(int){0})) : -1;
                int out_r = (dst_p >= 0) ? dst_p : A64_X9;
                if (is_dec) a64_sub_imm(&em, is64, out_r, ra, 1);
                else        a64_add_imm(&em, is64, out_r, ra, 1);
                if (dst_p < 0) emit_store_op(&em, &ops[0], out_r, A64_X10, A64_X11, next_rip);
                break;
            }
            emit_load_op(&em, A64_X12, A64_X10, A64_X11, &ops[0], next_rip);
            if (is_dec) a64_sub_imm(&em, is64, A64_X9, A64_X12, 1);
            else        a64_add_imm(&em, is64, A64_X9, A64_X12, 1);
            emit_store_op(&em, &ops[0], A64_X9, A64_X10, A64_X11, next_rip);
            a64_mov_reg(&em, 1, A64_X0, A64_X19);
            a64_mov_reg(&em, 1, A64_X1, A64_X12);
            a64_movz(&em, 1, A64_X2, is_dec ? 1 : 0, 0);
            a64_movz(&em, 1, A64_X3, ops[0].size, 0);
            emit_stat_count(&em, JIT_STAT_HELPER, "jit_helper_flags_inc_dec");
            a64_call_abs(&em, (uintptr_t)jit_helper_flags_inc_dec);
            break;
        }

        case ZYDIS_MNEMONIC_NEG: {
            const int is64 = (ops[0].size == 64);
            emit_load_op(&em, A64_X12, A64_X10, A64_X11, &ops[0], next_rip);
            a64_subs_reg(&em, is64, A64_X9, A64_XZR, A64_X12);
            if (flags_live) {
                if (ops[0].size == 32 || ops[0].size == 64) {
                    emit_materialize_rflags_inline(&em, 0, A64_X9, A64_XZR, A64_X12, A64_X14, A64_X15, A64_X16);
                } else {
                    a64_mov_reg(&em, 1, A64_X0, A64_X19);
                    a64_movz(&em, 1, A64_X1, 0, 0);
                    a64_mov_reg(&em, 1, A64_X2, A64_X12);
                    a64_movz(&em, 1, A64_X3, ops[0].size, 0);
                    emit_stat_count(&em, JIT_STAT_HELPER, "jit_helper_flags_sub");
                    a64_call_abs(&em, (uintptr_t)jit_helper_flags_sub);
                }
            }
            emit_store_op(&em, &ops[0], A64_X9, A64_X10, A64_X11, next_rip);
            break;
        }

        case ZYDIS_MNEMONIC_NOT:
            emit_load_op(&em, A64_X9, A64_X10, A64_X11, &ops[0], next_rip);
            a64_mvn_reg(&em, ops[0].size == 64, A64_X9, A64_X9);
            emit_store_op(&em, &ops[0], A64_X9, A64_X10, A64_X11, next_rip);
            break;

        case ZYDIS_MNEMONIC_AND:
        case ZYDIS_MNEMONIC_OR:
        case ZYDIS_MNEMONIC_XOR:
        case ZYDIS_MNEMONIC_TEST: {
            const int is64 = (ops[0].size == 64);
            const int is_test = (insn->mnemonic == ZYDIS_MNEMONIC_TEST);

            /* Zero-idiom fast path: XOR reg, reg */
            if (insn->mnemonic == ZYDIS_MNEMONIC_XOR &&
                ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER &&
                ops[1].type == ZYDIS_OPERAND_TYPE_REGISTER &&
                ops[0].reg.value == ops[1].reg.value) {
                if (!flags_live) {
                    emit_store_reg(&em, ops[0].reg.value, A64_XZR, A64_X10);
                    break;
                }
                emit_store_reg(&em, ops[0].reg.value, A64_XZR, A64_X10);
                a64_ands_reg(&em, is64, A64_XZR, A64_XZR, A64_XZR);
                emit_materialize_rflags_inline(&em, 2, A64_XZR, -1, -1, A64_X14, A64_X15, A64_X16);
                break;
            }

            if (!flags_live && !is_test) {
                int ra = emit_get_op_readonly(&em, &ops[0], ops[0].size, A64_X12, A64_X10, A64_X11, next_rip);
                int rb = emit_get_op_readonly(&em, &ops[1], ops[0].size, A64_X13, A64_X10, A64_X11, next_rip);
                int dst_p = (ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER && (ops[0].size == 32 || ops[0].size == 64))
                    ? gpr_pinned_reg(zydis_reg_to_gpr(ops[0].reg.value, &(unsigned){0}, &(int){0})) : -1;
                int out_r = (dst_p >= 0) ? dst_p : A64_X9;
                if (insn->mnemonic == ZYDIS_MNEMONIC_AND)      a64_and_reg(&em, is64, out_r, ra, rb);
                else if (insn->mnemonic == ZYDIS_MNEMONIC_OR)  a64_orr_reg(&em, is64, out_r, ra, rb);
                else                                           a64_eor_reg(&em, is64, out_r, ra, rb);
                if (dst_p < 0) emit_store_op(&em, &ops[0], out_r, A64_X10, A64_X11, next_rip);
                break;
            }

            int ra = emit_get_op_readonly(&em, &ops[0], ops[0].size, A64_X12, A64_X10, A64_X11, next_rip);
            int rb = emit_get_op_readonly(&em, &ops[1], ops[0].size, A64_X13, A64_X10, A64_X11, next_rip);
            if (insn->mnemonic == ZYDIS_MNEMONIC_AND || is_test)
                a64_ands_reg(&em, is64, A64_X9, ra, rb);
            else if (insn->mnemonic == ZYDIS_MNEMONIC_OR) {
                a64_orr_reg(&em, is64, A64_X9, ra, rb);
                a64_ands_reg(&em, is64, A64_XZR, A64_X9, A64_X9);
            } else {
                a64_eor_reg(&em, is64, A64_X9, ra, rb);
                a64_ands_reg(&em, is64, A64_XZR, A64_X9, A64_X9);
            }
            if (!is_test) emit_store_op(&em, &ops[0], A64_X9, A64_X10, A64_X11, next_rip);
            if (ops[0].size == 32 || ops[0].size == 64) {
                emit_materialize_rflags_inline(&em, 2, A64_X9, -1, -1, A64_X14, A64_X15, A64_X16);
            } else {
                /* 8/16-bit: SF/ZF of the narrow result from the result shifted to the top of a
                 * 32-bit register (CF = OF = 0, as for x86 logic ops); PF from its low byte. */
                a64_lsl_imm(&em, 0, A64_X14, A64_X9, 32 - (int)ops[0].size);
                a64_ands_reg(&em, 0, A64_XZR, A64_X14, A64_X14);
                emit_materialize_rflags_inline(&em, 2, A64_X9, -1, -1, A64_X14, A64_X15, A64_X16);
            }
            break;
        }

        /* ---- Native Inline Shifts & Rotates when flags are dead! ---- */
        case ZYDIS_MNEMONIC_SHL:
        case ZYDIS_MNEMONIC_SHR:
        case ZYDIS_MNEMONIC_SAR:
        case ZYDIS_MNEMONIC_ROL:
        case ZYDIS_MNEMONIC_ROR: {
            const int is64 = (ops[0].size == 64);
            if (!flags_live && (ops[0].size == 32 || ops[0].size == 64) &&
                insn->mnemonic != ZYDIS_MNEMONIC_ROL) {
                int ra = emit_get_op_readonly(&em, &ops[0], ops[0].size, A64_X12, A64_X10, A64_X11, next_rip);
                int dst_p = (ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER)
                    ? gpr_pinned_reg(zydis_reg_to_gpr(ops[0].reg.value, &(unsigned){0}, &(int){0})) : -1;
                int out_r = (dst_p >= 0) ? dst_p : A64_X9;
                if (ops[1].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
                    int cnt = (int)(ops[1].imm.value.u & (is64 ? 63u : 31u));
                    if (insn->mnemonic == ZYDIS_MNEMONIC_SHL)      a64_lsl_imm(&em, is64, out_r, ra, cnt);
                    else if (insn->mnemonic == ZYDIS_MNEMONIC_SHR) a64_lsr_imm(&em, is64, out_r, ra, cnt);
                    else if (insn->mnemonic == ZYDIS_MNEMONIC_SAR) a64_asr_imm(&em, is64, out_r, ra, cnt);
                    else                                           a64_ror_imm(&em, is64, out_r, ra, cnt);
                } else {
                    emit_load_op(&em, A64_X13, A64_X10, A64_X11, &ops[1], next_rip);
                    if (insn->mnemonic == ZYDIS_MNEMONIC_SHL)      a64_lslv(&em, is64, out_r, ra, A64_X13);
                    else if (insn->mnemonic == ZYDIS_MNEMONIC_SHR) a64_lsrv(&em, is64, out_r, ra, A64_X13);
                    else if (insn->mnemonic == ZYDIS_MNEMONIC_SAR) a64_asrv(&em, is64, out_r, ra, A64_X13);
                    else                                           a64_rorv(&em, is64, out_r, ra, A64_X13);
                }
                if (dst_p < 0) emit_store_op(&em, &ops[0], out_r, A64_X10, A64_X11, next_rip);
                break;
            }
            uint16_t kind = (insn->mnemonic == ZYDIS_MNEMONIC_SHL) ? 0u :
                            (insn->mnemonic == ZYDIS_MNEMONIC_SHR) ? 1u :
                            (insn->mnemonic == ZYDIS_MNEMONIC_SAR) ? 2u :
                            (insn->mnemonic == ZYDIS_MNEMONIC_ROL) ? 3u : 4u;
            emit_load_op(&em, A64_X1, A64_X10, A64_X11, &ops[0], next_rip);
            emit_load_op(&em, A64_X2, A64_X10, A64_X11, &ops[1], next_rip);
            a64_mov_reg(&em, 1, A64_X0, A64_X19);
            a64_movz(&em, 1, A64_X3, (uint16_t)(ops[0].size | (kind << 8)), 0);
            emit_stat_count(&em, JIT_STAT_HELPER, "jit_helper_shift");
            a64_call_abs(&em, (uintptr_t)jit_helper_shift);
            emit_store_op(&em, &ops[0], A64_X0, A64_X10, A64_X11, next_rip);
            break;
        }

        case ZYDIS_MNEMONIC_IMUL:
            if (insn->operand_count_visible >= 2) {
                const ZydisDecodedOperand *lhs = (insn->operand_count_visible == 3) ? &ops[1] : &ops[0];
                const ZydisDecodedOperand *rhs = (insn->operand_count_visible == 3) ? &ops[2] : &ops[1];
                int ra = emit_get_op_readonly(&em, lhs, ops[0].size, A64_X12, A64_X10, A64_X11, next_rip);
                int rb = emit_get_op_readonly(&em, rhs, ops[0].size, A64_X13, A64_X10, A64_X11, next_rip);
                a64_mul(&em, ops[0].size == 64, A64_X9, ra, rb);
                emit_store_op(&em, &ops[0], A64_X9, A64_X10, A64_X11, next_rip);
            } else {
                emit_slow_op_call(&em, insn, ops, cur_rip, next_rip);
            }
            break;

        /* ---- CPUID / RDTSC / XGETBV ---- */
        case ZYDIS_MNEMONIC_CPUID:
            emit_sync_pinned_out(&em);
            a64_mov_reg(&em, 1, A64_X0, A64_X19);
            emit_stat_count(&em, JIT_STAT_HELPER, "jit_helper_cpuid");
            a64_call_abs(&em, (uintptr_t)jit_helper_cpuid);
            emit_sync_pinned_in(&em);
            break;
        case ZYDIS_MNEMONIC_RDTSC:
        case ZYDIS_MNEMONIC_RDTSCP:
            emit_sync_pinned_out(&em);
            a64_mov_reg(&em, 1, A64_X0, A64_X19);
            a64_movz(&em, 1, A64_X1, insn->mnemonic == ZYDIS_MNEMONIC_RDTSCP ? 1 : 0, 0);
            emit_stat_count(&em, JIT_STAT_HELPER, "jit_helper_rdtsc");
            a64_call_abs(&em, (uintptr_t)jit_helper_rdtsc);
            emit_sync_pinned_in(&em);
            break;
        case ZYDIS_MNEMONIC_XGETBV:
            emit_sync_pinned_out(&em);
            a64_mov_reg(&em, 1, A64_X0, A64_X19);
            emit_stat_count(&em, JIT_STAT_HELPER, "jit_helper_xgetbv");
            a64_call_abs(&em, (uintptr_t)jit_helper_xgetbv);
            emit_sync_pinned_in(&em);
            break;

        /* ---- SETcc / CMOVcc ---- */
        case ZYDIS_MNEMONIC_SETO:  case ZYDIS_MNEMONIC_SETNO:
        case ZYDIS_MNEMONIC_SETB:  case ZYDIS_MNEMONIC_SETNB:
        case ZYDIS_MNEMONIC_SETZ:  case ZYDIS_MNEMONIC_SETNZ:
        case ZYDIS_MNEMONIC_SETBE: case ZYDIS_MNEMONIC_SETNBE:
        case ZYDIS_MNEMONIC_SETS:  case ZYDIS_MNEMONIC_SETNS:
        case ZYDIS_MNEMONIC_SETP:  case ZYDIS_MNEMONIC_SETNP:
        case ZYDIS_MNEMONIC_SETL:  case ZYDIS_MNEMONIC_SETNL:
        case ZYDIS_MNEMONIC_SETLE: case ZYDIS_MNEMONIC_SETNLE: {
            int cc = mnemonic_to_x86_cc(insn->mnemonic);
            emit_eval_x86_cc(&em, A64_X9, A64_X10, A64_X11, cc);
            emit_store_op(&em, &ops[0], A64_X9, A64_X10, A64_X11, next_rip);
            break;
        }

        case ZYDIS_MNEMONIC_CMOVO:  case ZYDIS_MNEMONIC_CMOVNO:
        case ZYDIS_MNEMONIC_CMOVB:  case ZYDIS_MNEMONIC_CMOVNB:
        case ZYDIS_MNEMONIC_CMOVZ:  case ZYDIS_MNEMONIC_CMOVNZ:
        case ZYDIS_MNEMONIC_CMOVBE: case ZYDIS_MNEMONIC_CMOVNBE:
        case ZYDIS_MNEMONIC_CMOVS:  case ZYDIS_MNEMONIC_CMOVNS:
        case ZYDIS_MNEMONIC_CMOVP:  case ZYDIS_MNEMONIC_CMOVNP:
        case ZYDIS_MNEMONIC_CMOVL:  case ZYDIS_MNEMONIC_CMOVNL:
        case ZYDIS_MNEMONIC_CMOVLE: case ZYDIS_MNEMONIC_CMOVNLE: {
            int cc = mnemonic_to_x86_cc(insn->mnemonic);
            int r0 = emit_get_op_readonly(&em, &ops[0], ops[0].size, A64_X9,  A64_X10, A64_X11, next_rip);
            int r1 = emit_get_op_readonly(&em, &ops[1], ops[0].size, A64_X13, A64_X10, A64_X11, next_rip);
            emit_eval_x86_cc(&em, A64_X12, A64_X10, A64_X11, cc);
            a64_subs_reg(&em, 1, A64_XZR, A64_X12, A64_XZR);
            a64_csel(&em, ops[0].size == 64, A64_X9, r1, r0, A64_CC_NE);
            emit_store_op(&em, &ops[0], A64_X9, A64_X10, A64_X11, next_rip);
            break;
        }

        /* ---- Control Flow with Direct Chaining & Inline Fast Indirect Cache ---- */
        case ZYDIS_MNEMONIC_JMP:
            if (ops[0].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
                uint64_t target = next_rip + (uint64_t)ops[0].imm.value.s;
                emit_direct_chain(&em, start_rip, code_start, target);
            } else {
                emit_load_op(&em, A64_X9, A64_X10, A64_X11, &ops[0], next_rip);
                emit_indirect_chain(&em, A64_X9);
            }
            block_ended = 1;
            break;

        case ZYDIS_MNEMONIC_JO:  case ZYDIS_MNEMONIC_JNO:
        case ZYDIS_MNEMONIC_JB:  case ZYDIS_MNEMONIC_JNB:
        case ZYDIS_MNEMONIC_JZ:  case ZYDIS_MNEMONIC_JNZ:
        case ZYDIS_MNEMONIC_JBE: case ZYDIS_MNEMONIC_JNBE:
        case ZYDIS_MNEMONIC_JS:  case ZYDIS_MNEMONIC_JNS:
        case ZYDIS_MNEMONIC_JP:  case ZYDIS_MNEMONIC_JNP:
        case ZYDIS_MNEMONIC_JL:  case ZYDIS_MNEMONIC_JNL:
        case ZYDIS_MNEMONIC_JLE: case ZYDIS_MNEMONIC_JNLE: {
            int cc = mnemonic_to_x86_cc(insn->mnemonic);
            uint64_t taken = next_rip + (uint64_t)ops[0].imm.value.s;
            emit_eval_x86_cc(&em, A64_X12, A64_X10, A64_X11, cc);
            size_t cbnz_pos = a64_tell(&em);
            a64_cbnz(&em, 1, A64_X12, 0);
            emit_direct_chain(&em, start_rip, code_start, next_rip);
            size_t taken_pos = a64_tell(&em);
            a64_patch32(&em, cbnz_pos, 0xB5000000u | ((((uint32_t)((taken_pos - cbnz_pos) >> 2)) & 0x7FFFFu) << 5) | A64_X12);
            emit_direct_chain(&em, start_rip, code_start, taken);
            block_ended = 1;
            break;
        }

        case ZYDIS_MNEMONIC_JRCXZ:
        case ZYDIS_MNEMONIC_JECXZ: {
            uint64_t taken = next_rip + (uint64_t)ops[0].imm.value.s;
            size_t cbz_pos = a64_tell(&em);
            a64_cbz(&em, insn->mnemonic == ZYDIS_MNEMONIC_JRCXZ, A64_X21, 0);
            emit_direct_chain(&em, start_rip, code_start, next_rip);
            size_t taken_pos = a64_tell(&em);
            uint32_t op_base = (insn->mnemonic == ZYDIS_MNEMONIC_JRCXZ) ? 0xB4000000u : 0x34000000u;
            a64_patch32(&em, cbz_pos, op_base | ((((uint32_t)((taken_pos - cbz_pos) >> 2)) & 0x7FFFFu) << 5) | A64_X21);
            emit_direct_chain(&em, start_rip, code_start, taken);
            block_ended = 1;
            break;
        }

        case ZYDIS_MNEMONIC_CALL: {
            if (ops[0].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
                uint64_t target = next_rip + (uint64_t)ops[0].imm.value.s;
                a64_sub_imm(&em, 1, A64_X23, A64_X23, 8);
                a64_mov_imm64(&em, A64_X11, next_rip);
                a64_str_uimm(&em, 8, A64_X11, A64_X23, 0);
                emit_direct_chain(&em, start_rip, code_start, target);
            } else {
                emit_load_op(&em, A64_X9, A64_X10, A64_X11, &ops[0], next_rip);
                a64_sub_imm(&em, 1, A64_X23, A64_X23, 8);
                a64_mov_imm64(&em, A64_X11, next_rip);
                a64_str_uimm(&em, 8, A64_X11, A64_X23, 0);
                emit_indirect_chain(&em, A64_X9);
            }
            block_ended = 1;
            break;
        }

        case ZYDIS_MNEMONIC_RET: {
            a64_ldr_uimm(&em, 8, A64_X9, A64_X23, 0);
            uint32_t pop_bytes = 8u;
            if (insn->operand_count_visible >= 1 && ops[0].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
                pop_bytes += (uint32_t)ops[0].imm.value.u;
            }
            if (pop_bytes < 4096u) {
                a64_add_imm(&em, 1, A64_X23, A64_X23, pop_bytes);
            } else {
                a64_mov_imm64(&em, A64_X11, pop_bytes);
                a64_add_reg(&em, 1, A64_X23, A64_X23, A64_X11);
            }
            emit_indirect_chain(&em, A64_X9);
            block_ended = 1;
            break;
        }

        case ZYDIS_MNEMONIC_INT3:
        case ZYDIS_MNEMONIC_UD2:
        case ZYDIS_MNEMONIC_HLT:
            emit_exit_to_c_imm(&em, cur_rip, GUEST_EXIT_TRAP);
            block_ended = 1;
            break;

        default:
            /* Try native ARM64 FP/NEON lowering first; fall back to exact C helper */
            if (!try_emit_sse_inline(&em, insn, ops, next_rip)) {
                emit_slow_op_call(&em, insn, ops, cur_rip, next_rip);
            }
            break;
        }
    }

    if (decode_failed && !block_ended) {
        emit_exit_to_c_imm(&em, rip, GUEST_EXIT_TRAP);
    } else if (!block_ended) {
        emit_direct_chain(&em, start_rip, code_start, rip);
    }

    sys_icache_invalidate(code_start, em.pos);
    pthread_jit_write_protect_np(1);

    g_jit.code_used += em.pos;
    g_jit.blocks_compiled++;

    /* Publish block into global lock-free table with __ATOMIC_RELEASE */
    uint32_t h = jit_hash_rip(start_rip);
    JitBlockFn fn = (JitBlockFn)(uintptr_t)code_start;
    for (uint32_t probe = 0; probe < 256; ++probe) {
        JitBlock *slot = &g_jit.blocks[(h + probe) & g_jit.block_table_mask];
        if (slot->guest_rip == 0 || slot->guest_rip == start_rip) {
            slot->code        = fn;
            slot->guest_bytes = (uint32_t)(rip - start_rip);
            slot->arm64_bytes = (uint32_t)em.pos;
            slot->insn_count  = count;
            __atomic_store_n(&slot->guest_rip, start_rip, __ATOMIC_RELEASE);
            return slot;
        }
    }
    JitBlock *slot = &g_jit.blocks[h];
    slot->code        = fn;
    slot->guest_bytes = (uint32_t)(rip - start_rip);
    slot->arm64_bytes = (uint32_t)em.pos;
    slot->insn_count  = count;
    __atomic_store_n(&slot->guest_rip, start_rip, __ATOMIC_RELEASE);
    return slot;
}

static JitBlockFn jit_lookup_or_compile(uint64_t rip) {
    JitBlockFn fn = jit_lookup_lockfree(rip);
    if (fn) {
#ifdef JIT_STATS
        /* A shared atomic RMW on every dispatch makes this cache line bounce between the
         * cores running guest threads; count hits only in stats builds. */
        __atomic_fetch_add(&g_jit.cache_hits, 1, __ATOMIC_RELAXED);
#endif
        return fn;
    }

    pthread_mutex_lock(&g_jit.compile_lock);
    fn = jit_lookup_lockfree(rip);
    if (fn) {
        pthread_mutex_unlock(&g_jit.compile_lock);
        return fn;
    }
    g_jit.cache_misses++;
    JitBlock *compiled = jit_compile_block_locked(rip);
    fn = compiled->code;
    pthread_mutex_unlock(&g_jit.compile_lock);
    return fn;
}

/* Resolve a first-time direct-branch miss: publish the target in the link slot and, when the
 * target is within +-128 MiB, rewrite the site's `B +4` placeholder into a direct `B target`.
 * Runs once per link site. Stale slots (code cache flushed since emission, or slot reused for a
 * different target) are ignored, so we never write into code that has been recycled. */
static void jit_resolve_link(JitLinkSlot *slot, uint64_t target_rip, JitBlockFn block) {
    pthread_mutex_lock(&g_jit.compile_lock);
    if (slot->target_rip != target_rip ||
        slot->gen != __atomic_load_n(&g_jit.cache_gen, __ATOMIC_RELAXED)) {
        pthread_mutex_unlock(&g_jit.compile_lock);
        return;
    }
    __atomic_store_n(&slot->code, block, __ATOMIC_RELEASE);
    __atomic_fetch_add(&g_jit.direct_chains, 1, __ATOMIC_RELAXED);

    uint32_t *site = slot->patch_site;
    if (site) {
        slot->patch_site = NULL;
        const intptr_t diff = (intptr_t)(uintptr_t)block - (intptr_t)(uintptr_t)site;
        if (diff >= -(128 * 1024 * 1024) && diff < (128 * 1024 * 1024)) {
            const uint32_t insn = 0x14000000u | (((uint32_t)(diff >> 2)) & 0x03FFFFFFu);
            pthread_jit_write_protect_np(0);
            __atomic_store_n(site, insn, __ATOMIC_RELAXED); /* single aligned 32-bit write */
            pthread_jit_write_protect_np(1);
            sys_icache_invalidate(site, sizeof(*site));
            g_jit.backpatched_links++;
        }
    }
    pthread_mutex_unlock(&g_jit.compile_lock);
}

/* ---- HLE Thunk Dispatcher ---- */
static void jit_dispatch_thunk(GuestCpuState *cpu, uint64_t thunk_addr) {
    uint32_t idx = (uint32_t)((thunk_addr - JIT_THUNK_BASE) / JIT_THUNK_STRIDE);
    if (idx >= g_jit.thunk_count) {
        fprintf(stderr, "JIT: invalid thunk index %u at %#llx\n", idx, (unsigned long long)thunk_addr);
        _exit(20);
    }
    JitThunk *t = &g_jit.thunks[idx];
    if (t->is_unresolved) {
        if (t->unresolved_handler) {
            t->unresolved_handler(t->import_idx, (uintptr_t)cpu->gpr[GUEST_RDI]);
        }
        fprintf(stderr, "JIT: unresolved PS4 import #%u (%s)\n", t->import_idx, t->name);
        _exit(20);
    }

    uint64_t rsp = cpu->gpr[GUEST_RSP];
    uint64_t ret_rip = *(const uint64_t *)(uintptr_t)rsp;
    cpu->gpr[GUEST_RSP] = rsp + 8;

    uint64_t int_args[8] = {
        cpu->gpr[GUEST_RDI],
        cpu->gpr[GUEST_RSI],
        cpu->gpr[GUEST_RDX],
        cpu->gpr[GUEST_RCX],
        cpu->gpr[GUEST_R8],
        cpu->gpr[GUEST_R9],
        *(const uint64_t *)(uintptr_t)(rsp + 8),
        *(const uint64_t *)(uintptr_t)(rsp + 16),
    };
    uint64_t stack_args[8];
    memcpy(stack_args, (const void *)(uintptr_t)(rsp + 24), sizeof(stack_args));

    double fp_args[8];
    for (int i = 0; i < 8; ++i) memcpy(&fp_args[i], cpu->ymm[i], 8);

    uint64_t out_ret[2] = {0, 0};
    double out_fp = 0.0;

    cpu->hle_calls++;
    __atomic_fetch_add(&g_jit.total_hle_calls, 1, __ATOMIC_RELAXED);

    jit_call_host_trampoline(t->host_fn, int_args, fp_args, stack_args, out_ret, &out_fp);

    cpu->gpr[GUEST_RAX] = out_ret[0];
    cpu->gpr[GUEST_RDX] = out_ret[1];
    memcpy(cpu->ymm[0], &out_fp, 8);
    cpu->rip = ret_rip;
}

static void jit_report_trap(const GuestCpuState *cpu) {
    ZydisDecodedInstruction insn;
    ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
    ZydisFormatter fmt;
    char text[128] = "<decode failed>";
    if (ZYAN_SUCCESS(ZydisDecoderDecodeFull(&g_jit.decoder, (const void *)(uintptr_t)cpu->rip, 15, &insn, ops))) {
        ZydisFormatterInit(&fmt, ZYDIS_FORMATTER_STYLE_INTEL);
        ZydisFormatterFormatInstruction(&fmt, &insn, ops, insn.operand_count_visible, text, sizeof(text), cpu->rip, NULL);
    }
    fprintf(stderr,
            "JIT TRAP at guest RIP=%#llx (image+%#llx): %s\n"
            "  rax=%016llx rbx=%016llx rcx=%016llx rdx=%016llx\n"
            "  rsi=%016llx rdi=%016llx rbp=%016llx rsp=%016llx\n"
            "  rflags=%016llx fs=%016llx gs=%016llx\n",
            (unsigned long long)cpu->rip,
            g_jit.image_base ? (unsigned long long)(cpu->rip - g_jit.image_base) : 0ULL,
            text,
            (unsigned long long)cpu->gpr[GUEST_RAX], (unsigned long long)cpu->gpr[GUEST_RBX],
            (unsigned long long)cpu->gpr[GUEST_RCX], (unsigned long long)cpu->gpr[GUEST_RDX],
            (unsigned long long)cpu->gpr[GUEST_RSI], (unsigned long long)cpu->gpr[GUEST_RDI],
            (unsigned long long)cpu->gpr[GUEST_RBP], (unsigned long long)cpu->gpr[GUEST_RSP],
            (unsigned long long)cpu->rflags,
            (unsigned long long)cpu->fs_base, (unsigned long long)cpu->gs_base);
    fflush(stderr);
}

/* ---- Main Re-entrant Execution Entry Point ---- */
uint64_t guest_cpu_call(uintptr_t guest_rip, uint64_t a0, uint64_t a1,
                        uint64_t a2, uint64_t a3, uintptr_t stack_top) {
    if (!g_jit.initialized) guest_cpu_init(0, 0);
    GuestCpuState *cpu = guest_cpu_current();
    TlsFastCache *fc = jit_tls_fast_cache();

    const uint64_t saved_rip    = cpu->rip;
    const uint64_t saved_rsp    = cpu->gpr[GUEST_RSP];
    const uint64_t saved_rbp    = cpu->gpr[GUEST_RBP];
    const uint64_t saved_rbx    = cpu->gpr[GUEST_RBX];
    const uint64_t saved_r12    = cpu->gpr[GUEST_R12];
    const uint64_t saved_r13    = cpu->gpr[GUEST_R13];
    const uint64_t saved_r14    = cpu->gpr[GUEST_R14];
    const uint64_t saved_r15    = cpu->gpr[GUEST_R15];
    const uint64_t saved_rflags = cpu->rflags;

    if (stack_top != 0) {
        cpu->gpr[GUEST_RSP] = (uint64_t)(stack_top & ~UINT64_C(15));
    } else if (cpu->gpr[GUEST_RSP] == 0) {
        if (!cpu->guest_stack_base) {
            void *stk = mmap(NULL, JIT_DEFAULT_STACK_SZ, PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (stk == MAP_FAILED) {
                fprintf(stderr, "JIT: failed to allocate fallback guest stack\n");
                exit(1);
            }
            cpu->guest_stack_base = (uintptr_t)stk;
            cpu->guest_stack_size = JIT_DEFAULT_STACK_SZ;
        }
        cpu->gpr[GUEST_RSP] = (uint64_t)((cpu->guest_stack_base + cpu->guest_stack_size - 256) & ~UINT64_C(15));
    } else {
        cpu->gpr[GUEST_RSP] = (cpu->gpr[GUEST_RSP] - 128u) & ~UINT64_C(15);
    }

    cpu->gpr[GUEST_RSP] -= 8;
    *(uint64_t *)(uintptr_t)cpu->gpr[GUEST_RSP] = JIT_RETURN_SENTINEL;

    cpu->gpr[GUEST_RDI] = a0;
    cpu->gpr[GUEST_RSI] = a1;
    cpu->gpr[GUEST_RDX] = a2;
    cpu->gpr[GUEST_RCX] = a3;
    cpu->rip = (uint64_t)guest_rip;
    cpu->exit_reason = GUEST_EXIT_NEXT;
    cpu->exit_arg = 0;

    for (;;) {
        const uint64_t next = cpu->rip;
        if (next == JIT_RETURN_SENTINEL) {
            break;
        }
        if (guest_cpu_is_thunk((uintptr_t)next)) {
            jit_dispatch_thunk(cpu, next);
            continue;
        }
        JitBlockFn block = jit_lookup_or_compile(next);

        /* Patch direct-chaining link slot if we exited from a first-time direct branch miss */
        if (cpu->exit_arg != 0) {
            jit_resolve_link((JitLinkSlot *)(uintptr_t)cpu->exit_arg, next, block);
            cpu->exit_arg = 0;
        }

        /* Populate thread-local direct-mapped fast cache (for indirect RET/JMP/CALL) */
        fc = jit_tls_fast_cache();
        uint32_t fidx = (uint32_t)((next ^ (next >> 12)) & JIT_FAST_CACHE_MASK);
        fc->entries[fidx].guest_rip = next;
        fc->entries[fidx].code      = block;

        cpu->blocks_executed++;
        jit_run_native(cpu, block, fc->entries);

        if (cpu->exit_reason == GUEST_EXIT_TRAP) {
            jit_report_trap(cpu);
            _exit(132);
        }
    }

    const uint64_t retval = cpu->gpr[GUEST_RAX];

    cpu->rip            = saved_rip;
    cpu->gpr[GUEST_RSP] = saved_rsp;
    cpu->gpr[GUEST_RBP] = saved_rbp;
    cpu->gpr[GUEST_RBX] = saved_rbx;
    cpu->gpr[GUEST_R12] = saved_r12;
    cpu->gpr[GUEST_R13] = saved_r13;
    cpu->gpr[GUEST_R14] = saved_r14;
    cpu->gpr[GUEST_R15] = saved_r15;
    cpu->rflags         = saved_rflags;
    return retval;
}

void guest_cpu_dump_fault(uintptr_t arm64_pc, const uint64_t arm64_x[29], void *fault_addr) {
    if (!g_jit.initialized) return;
    GuestCpuState *cpu = tls_cpu;
    const JitBlock *found = NULL;
    if (g_jit.code_base && arm64_pc >= (uintptr_t)g_jit.code_base &&
        arm64_pc < (uintptr_t)(g_jit.code_base + g_jit.code_cap)) {
        for (uint32_t i = 0; i < g_jit.block_table_size; ++i) {
            const JitBlock *b = &g_jit.blocks[i];
            if (!b->guest_rip || !b->code) continue;
            uintptr_t s_pc = (uintptr_t)b->code;
            if (arm64_pc >= s_pc && arm64_pc < s_pc + b->arm64_bytes) {
                found = b;
                break;
            }
        }
    }
    fprintf(stderr, "=== ARM64 JIT FAULT DIAGNOSTICS (fault_addr=%p, arm64_pc=%#lx) ===\n",
            fault_addr, (unsigned long)arm64_pc);
    if (found) {
        uint32_t op = *(const uint32_t *)arm64_pc;
        fprintf(stderr, "  JIT block guest RIP=%#llx (image+%#llx), arm64_off=+%#lx/%#x, insns=%u, arm64_op=%08x\n",
                (unsigned long long)found->guest_rip,
                g_jit.image_base ? (unsigned long long)(found->guest_rip - g_jit.image_base) : 0ULL,
                (unsigned long)(arm64_pc - (uintptr_t)found->code),
                found->arm64_bytes, found->insn_count, op);
        ZydisFormatter fmt;
        ZydisFormatterInit(&fmt, ZYDIS_FORMATTER_STYLE_INTEL);
        uint64_t grip = found->guest_rip;
        for (uint32_t k = 0; k < found->insn_count && k < 64; ++k) {
            ZydisDecodedInstruction insn;
            ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
            if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&g_jit.decoder, (const void *)(uintptr_t)grip, 15, &insn, ops))) break;
            char text[128];
            ZydisFormatterFormatInstruction(&fmt, &insn, ops, insn.operand_count_visible, text, sizeof(text), grip, NULL);
            fprintf(stderr, "    +%#llx: %s\n",
                    g_jit.image_base ? (unsigned long long)(grip - g_jit.image_base) : (unsigned long long)grip,
                    text);
            grip += insn.length;
        }
    } else if (cpu) {
        fprintf(stderr, "  Outside JIT code cache; cpu->rip=%#llx (image+%#llx)\n",
                (unsigned long long)cpu->rip,
                g_jit.image_base ? (unsigned long long)(cpu->rip - g_jit.image_base) : 0ULL);
    }
    if (cpu && arm64_x) {
        int in_jit = (found != NULL);
        uint64_t rax = in_jit ? arm64_x[20] : cpu->gpr[GUEST_RAX];
        uint64_t rcx = in_jit ? arm64_x[21] : cpu->gpr[GUEST_RCX];
        uint64_t rdx = in_jit ? arm64_x[22] : cpu->gpr[GUEST_RDX];
        uint64_t rsp = in_jit ? arm64_x[23] : cpu->gpr[GUEST_RSP];
        uint64_t rbp = in_jit ? arm64_x[24] : cpu->gpr[GUEST_RBP];
        uint64_t rsi = in_jit ? arm64_x[25] : cpu->gpr[GUEST_RSI];
        uint64_t rdi = in_jit ? arm64_x[26] : cpu->gpr[GUEST_RDI];
        fprintf(stderr,
                "  rax=%016llx rbx=%016llx rcx=%016llx rdx=%016llx\n"
                "  rsi=%016llx rdi=%016llx rbp=%016llx rsp=%016llx\n"
                "  r8 =%016llx r9 =%016llx r10=%016llx r11=%016llx\n"
                "  r12=%016llx r13=%016llx r14=%016llx r15=%016llx\n"
                "  x9 =%016llx x10=%016llx x11=%016llx x12=%016llx x13=%016llx\n"
                "  rflags=%016llx fs=%016llx gs=%016llx\n",
                (unsigned long long)rax, (unsigned long long)cpu->gpr[GUEST_RBX],
                (unsigned long long)rcx, (unsigned long long)rdx,
                (unsigned long long)rsi, (unsigned long long)rdi,
                (unsigned long long)rbp, (unsigned long long)rsp,
                (unsigned long long)cpu->gpr[GUEST_R8],  (unsigned long long)cpu->gpr[GUEST_R9],
                (unsigned long long)cpu->gpr[GUEST_R10], (unsigned long long)cpu->gpr[GUEST_R11],
                (unsigned long long)cpu->gpr[GUEST_R12], (unsigned long long)cpu->gpr[GUEST_R13],
                (unsigned long long)cpu->gpr[GUEST_R14], (unsigned long long)cpu->gpr[GUEST_R15],
                (unsigned long long)arm64_x[9],  (unsigned long long)arm64_x[10],
                (unsigned long long)arm64_x[11], (unsigned long long)arm64_x[12],
                (unsigned long long)arm64_x[13],
                (unsigned long long)cpu->rflags,
                (unsigned long long)cpu->fs_base, (unsigned long long)cpu->gs_base);
    }
    fflush(stderr);
}

int guest_cpu_add_pre_hook(uintptr_t guest_rip, GuestPreHookFn fn, void *user_data) {
    if (!guest_rip || !fn) return -1;
    pthread_mutex_lock(&g_jit.compile_lock);
    if (g_jit.pre_hook_count >= JIT_MAX_PRE_HOOKS) {
        pthread_mutex_unlock(&g_jit.compile_lock);
        return -1;
    }
    JitPreHook *h = &g_jit.pre_hooks[g_jit.pre_hook_count++];
    h->guest_rip = guest_rip;
    h->fn = fn;
    h->user_data = user_data;
    pthread_mutex_unlock(&g_jit.compile_lock);
    return 0;
}

void guest_cpu_report(FILE *out) {
    if (!out) out = stdout;
    fprintf(out,
            "ARM64 JIT: compiled=%llu blocks (%zu KiB / %zu KiB cache), chains=%llu (backpatched=%llu), "
            "flag_syncs_elided=%llu, hits=%llu, misses=%llu, slow_ops=%llu, hle_calls=%llu\n",
            (unsigned long long)g_jit.blocks_compiled,
            g_jit.code_used / 1024u, g_jit.code_cap / 1024u,
            (unsigned long long)g_jit.direct_chains,
            (unsigned long long)g_jit.backpatched_links,
            (unsigned long long)g_jit.flag_syncs_elided,
            (unsigned long long)g_jit.cache_hits,
            (unsigned long long)g_jit.cache_misses,
            (unsigned long long)g_jit.slow_op_count,
            (unsigned long long)g_jit.total_hle_calls);
}

#endif /* __aarch64__ || __arm64__ */
