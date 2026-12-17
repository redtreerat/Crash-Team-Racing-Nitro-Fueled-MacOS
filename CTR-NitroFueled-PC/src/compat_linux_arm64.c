/* ARM64 Linux and Android implementations of compat_linux_arm64.h. */
#define _GNU_SOURCE
#include "compat_linux_arm64.h"
#ifdef BB_LINUX_ARM64
#include <pthread.h>
#include <string.h>
#include <sys/mman.h>
#ifdef __ANDROID__
#include <unwind.h>
#endif
#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif

/* ---- Guest-visible heap in [48, 64) GiB; runtime_low_map owns [32, 48) GiB ---- */
#define HEAP_MIN UINT64_C(0x0c00000000)
#define HEAP_MAX UINT64_C(0x1000000000)
#define CHUNK_SIZE (UINT64_C(16) << 20)
#define HOST_PAGE UINT64_C(16384) /* both 4 KiB and 16 KiB kernels */
#define MAGIC UINT64_C(0x5ac7ed40b170c0de)
#define FREED UINT64_C(0x5ac7ed40deadb10c)
#define CLASSES 9
typedef struct Block {
    uint64_t magic;
    size_t capacity;
    int class_idx;           /* index in class_sizes, -1 large in a chunk, -2 its own mapping */
    struct Block *next_free;
    uint64_t base, bytes;    /* class -2: the mapping */
    uint64_t pad[2];
} Block;
_Static_assert(sizeof(Block) == 64, "the header keeps payloads 64-byte aligned");
static const size_t class_sizes[CLASSES] = {64, 128, 256, 512, 1024, 4096, 16384, 65536, 262144};
static pthread_mutex_t heap_lock = PTHREAD_MUTEX_INITIALIZER;
static Block *free_lists[CLASSES];
static unsigned char *chunk;
static size_t chunk_used;
static uint64_t cursor = HEAP_MIN;

static size_t align_up(size_t v, size_t a) { return (v + a - 1) & ~(a - 1); }
/* Kernels before 4.17 take MAP_FIXED_NOREPLACE as a hint: the address is checked. */
static void *map_region(size_t bytes) {
    while (cursor + bytes <= HEAP_MAX) {
        void *want = (void *)(uintptr_t)cursor;
        cursor += bytes + HOST_PAGE; /* unmapped guard between regions */
        void *p = mmap(want, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
        if (p == want) return p;
        if (p != MAP_FAILED) munmap(p, bytes);
    }
    return NULL;
}
void *compat_low_aligned_alloc(size_t align, size_t size) {
    if (align < 64) align = 64;
    if ((align & (align - 1)) || size > HEAP_MAX - HEAP_MIN) return NULL;
    if (!size) size = 64;
    int cls = -1;
    if (align == 64)
        for (int i = 0; i < CLASSES; ++i) if (size <= class_sizes[i]) { cls = i; size = class_sizes[i]; break; }
    size = align_up(size, 64);
    pthread_mutex_lock(&heap_lock);
    Block *b = NULL;
    if (cls >= 0 && free_lists[cls]) {
        b = free_lists[cls];
        free_lists[cls] = b->next_free;
    } else if (align == 64 && sizeof(Block) + size <= CHUNK_SIZE / 2) {
        const size_t need = sizeof(Block) + size;
        if (!chunk || chunk_used + need > CHUNK_SIZE) { chunk = map_region(CHUNK_SIZE); chunk_used = 0; }
        if (chunk) { b = (Block *)(void *)(chunk + chunk_used); chunk_used += need; }
    } else {
        const size_t prefix = align_up(sizeof(Block), align);
        const size_t total = align_up(prefix + size, HOST_PAGE);
        unsigned char *raw = align <= HOST_PAGE ? map_region(total) : NULL;
        if (raw) {
            b = (Block *)(void *)(raw + prefix - sizeof(Block));
            b->base = (uint64_t)(uintptr_t)raw; b->bytes = total;
            cls = -2;
        }
    }
    if (b) { b->magic = MAGIC; b->capacity = size; b->class_idx = cls; b->next_free = NULL; }
    pthread_mutex_unlock(&heap_lock);
    return b ? (void *)(b + 1) : NULL;
}
void *compat_low_malloc(size_t size) { return compat_low_aligned_alloc(64, size); }
void *compat_low_calloc(size_t count, size_t size) {
    size_t bytes;
    if (__builtin_mul_overflow(count, size, &bytes)) return NULL;
    void *p = compat_low_malloc(bytes);
    if (p) memset(p, 0, bytes);
    return p;
}
void compat_low_free(void *ptr) {
    if (!ptr) return;
    Block *b = (Block *)ptr - 1;
    pthread_mutex_lock(&heap_lock);
    if (b->magic == MAGIC) { /* anything else is not ours, or already free: left alone */
        b->magic = FREED;
        if (b->class_idx >= 0) { b->next_free = free_lists[b->class_idx]; free_lists[b->class_idx] = b; }
        else if (b->class_idx == -2) munmap((void *)(uintptr_t)b->base, b->bytes);
    }
    pthread_mutex_unlock(&heap_lock);
}

/* The kernel appends records to the machine context: {u32 magic, u32 size, ...}. */
int compat_fault_is_write(const ucontext_t *uc) {
    const unsigned char *at = (const unsigned char *)&uc->uc_mcontext + offsetof(mcontext_t, __reserved);
    const unsigned char *end = at + sizeof(uc->uc_mcontext.__reserved);
    while (at + 16 <= end) {
        uint32_t head[2];
        memcpy(head, at, sizeof(head));
        if (!head[0] || head[1] < 16) break;
        if (head[0] == 0x45535201u) { /* ESR_MAGIC */
            uint64_t esr;
            memcpy(&esr, at + 8, 8);
            return (int)(esr >> 6) & 1; /* WnR */
        }
        at += head[1];
    }
    /* No record (some emulators): decode the store bit of the faulting load/store. */
    uint32_t insn;
    memcpy(&insn, (const void *)(uintptr_t)uc->uc_mcontext.pc, 4);
    if ((insn & 0x0a000000u) != 0x08000000u) return 1;                  /* not a load/store (DC ZVA) */
    if ((insn & 0x3a000000u) == 0x28000000u) return !((insn >> 22) & 1); /* pairs */
    if ((insn & 0x3f000000u) == 0x08000000u) return !((insn >> 22) & 1); /* exclusive, ordered */
    if ((insn & 0xbe000000u) == 0x0c000000u) return !((insn >> 22) & 1); /* SIMD structures */
    if ((insn & 0x3a000000u) == 0x38000000u) {                           /* single register */
        if ((insn & 0x3b200c00u) == 0x38200000u) return 1;               /* atomic read-modify-write */
        const unsigned opc = (insn >> 22) & 3;
        return (insn & (1u << 26)) ? !(opc & 1) : opc == 0;
    }
    return 0; /* literal loads */
}

#ifdef __ANDROID__
typedef struct { void **frames; int count, size; } Trace;
static _Unwind_Reason_Code trace_frame(struct _Unwind_Context *context, void *arg) {
    Trace *t = arg;
    const uintptr_t pc = _Unwind_GetIP(context);
    if (pc && t->count < t->size) t->frames[t->count++] = (void *)pc;
    return t->count < t->size ? _URC_NO_REASON : _URC_END_OF_STACK;
}
int compat_backtrace(void **frames, int size) {
    Trace t = {frames, 0, size};
    _Unwind_Backtrace(trace_frame, &t);
    return t.count;
}
#endif
#endif
