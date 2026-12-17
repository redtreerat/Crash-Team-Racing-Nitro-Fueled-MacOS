// SPDX-License-Identifier: GPL-2.0-or-later
// ARM64 Linux and Android: x86 names the renderer's diagnostics and spin waits use.
// Force-included into the GPU library (CMakeLists.txt).
#pragma once
#if defined(__linux__) && defined(__aarch64__)
#ifdef __cplusplus
#include <exception> // Boost 1.83's asio uses it without including it (libc++ 21)
#endif
#include <stdint.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <unistd.h>
static inline uint64_t __rdtsc(void) {
    uint64_t cnt;
    __asm__ __volatile__("mrs %0, cntvct_el0" : "=r"(cnt));
    return cnt;
}
static inline void __builtin_ia32_pause(void) { __asm__ __volatile__("yield"); }
#ifdef __ANDROID__
/* bionic has these from API 33 only (src/compat_linux_arm64.c). */
#include <dlfcn.h>
#include <stdio.h>
#ifdef __cplusplus
extern "C"
#endif
int compat_backtrace(void** frames, int size);
#define backtrace compat_backtrace
static inline void compat_backtrace_symbols_fd(void* const* frames, int depth, int fd) {
    for (int i = 0; i < depth; ++i) {
        Dl_info info;
        const int found = dladdr(frames[i], &info) && info.dli_fname;
        dprintf(fd, "%s(%s) [%p]\n", found ? info.dli_fname : "?",
                found && info.dli_sname ? info.dli_sname : "?", frames[i]);
    }
}
#define backtrace_symbols_fd compat_backtrace_symbols_fd
#endif
#endif
