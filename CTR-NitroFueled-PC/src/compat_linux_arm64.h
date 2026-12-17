/* ARM64 Linux and Android: helpers for running the guest through the ARM64 translator
 * (jit_arm64.c). The PS4 game packs pointers into 40-bit fields, so host objects whose addresses
 * the guest sees (thread handles, mutexes, TLS blocks) come from a heap below 64 GiB. Android
 * kernels usually give a process 39 bits of address space (512 GiB), so every guest range used by
 * this port lies below 320 GiB (runtime_memory.c). */
#ifndef BB_COMPAT_LINUX_ARM64_H
#define BB_COMPAT_LINUX_ARM64_H
#if defined(__linux__) && defined(__aarch64__)
#define BB_LINUX_ARM64 1
#include <stddef.h>
#include <stdint.h>
#include <ucontext.h>
#ifdef __cplusplus
extern "C" {
#endif
void *compat_low_malloc(size_t size);
void *compat_low_calloc(size_t count, size_t size);
void *compat_low_aligned_alloc(size_t align, size_t size);
void compat_low_free(void *ptr);
/* 1 when the faulting access described by a signal context was a write (ESR_EL1.WnR). */
int compat_fault_is_write(const ucontext_t *uc);
#ifdef __ANDROID__
/* bionic has <execinfo.h> from API 33 only. */
int compat_backtrace(void **frames, int size);
#define backtrace compat_backtrace
#endif
#ifdef __cplusplus
}
#endif
#endif
#endif
