/* Exact x86-64 architectural helpers invoked from compiled ARM64 JIT blocks for:
 *  - Exact RFLAGS computation (ADD/SUB/ADC/SBB/LOGIC/SHIFT/ROTATE/BIT)
 *  - Multi-precision MUL/IMUL/DIV/IDIV
 *  - LOCK atomic operations (using native ARM64 LSE/LDXR+STXR via C11 __atomic_*)
 *  - REP string instructions (MOVS/STOS/CMPS/SCAS)
 *  - CPUID / RDTSC / XGETBV
 *  - SSE / SSE2 / SSSE3 / SSE4.1 / SSE4.2 / AVX (128-bit & 256-bit) SIMD operations
 */
#ifndef BB_JIT_ARM64_OPS_H
#define BB_JIT_ARM64_OPS_H

#include "guest_cpu.h"
#include <Zydis/Zydis.h>
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#if defined(__aarch64__) || defined(__arm64__)
#include <arm_neon.h>
#endif

/* Parity lookup table (1 if low 8 bits have even number of 1-bits). */
static inline uint64_t x86_parity_flag(uint8_t v) {
    v ^= (uint8_t)(v >> 4);
    v ^= (uint8_t)(v >> 2);
    v ^= (uint8_t)(v >> 1);
    return (v & 1u) ? 0u : GUEST_RFLAG_PF;
}

static inline uint64_t x86_mask_bits(unsigned bits) {
    if (bits >= 64) return ~UINT64_C(0);
    return (UINT64_C(1) << bits) - 1u;
}

static inline uint64_t x86_sign_bit(unsigned bits) {
    return UINT64_C(1) << (bits - 1u);
}

static void jit_helper_flags_add(GuestCpuState *cpu, uint64_t a, uint64_t b, uint64_t bits) {
    const unsigned w = (unsigned)bits;
    const uint64_t mask = x86_mask_bits(w);
    const uint64_t sign = x86_sign_bit(w);
    const uint64_t ua = a & mask;
    const uint64_t ub = b & mask;
    const uint64_t res = (ua + ub) & mask;
    uint64_t f = cpu->rflags & ~(GUEST_RFLAG_CF | GUEST_RFLAG_PF | GUEST_RFLAG_AF | GUEST_RFLAG_ZF | GUEST_RFLAG_SF | GUEST_RFLAG_OF);
    if (res < ua) f |= GUEST_RFLAG_CF;
    if (((ua ^ ub ^ res) & 0x10u) != 0) f |= GUEST_RFLAG_AF;
    if (res == 0) f |= GUEST_RFLAG_ZF;
    if (res & sign) f |= GUEST_RFLAG_SF;
    if (((~(ua ^ ub)) & (ua ^ res) & sign) != 0) f |= GUEST_RFLAG_OF;
    f |= x86_parity_flag((uint8_t)res);
    cpu->rflags = f;
}

static void jit_helper_flags_sub(GuestCpuState *cpu, uint64_t a, uint64_t b, uint64_t bits) {
    const unsigned w = (unsigned)bits;
    const uint64_t mask = x86_mask_bits(w);
    const uint64_t sign = x86_sign_bit(w);
    const uint64_t ua = a & mask;
    const uint64_t ub = b & mask;
    const uint64_t res = (ua - ub) & mask;
    uint64_t f = cpu->rflags & ~(GUEST_RFLAG_CF | GUEST_RFLAG_PF | GUEST_RFLAG_AF | GUEST_RFLAG_ZF | GUEST_RFLAG_SF | GUEST_RFLAG_OF);
    if (ua < ub) f |= GUEST_RFLAG_CF;
    if (((ua ^ ub ^ res) & 0x10u) != 0) f |= GUEST_RFLAG_AF;
    if (res == 0) f |= GUEST_RFLAG_ZF;
    if (res & sign) f |= GUEST_RFLAG_SF;
    if (((ua ^ ub) & (ua ^ res) & sign) != 0) f |= GUEST_RFLAG_OF;
    f |= x86_parity_flag((uint8_t)res);
    cpu->rflags = f;
}

static void jit_helper_flags_inc_dec(GuestCpuState *cpu, uint64_t a, uint64_t is_dec, uint64_t bits) {
    const uint64_t saved_cf = cpu->rflags & GUEST_RFLAG_CF;
    if (is_dec) jit_helper_flags_sub(cpu, a, 1, bits);
    else jit_helper_flags_add(cpu, a, 1, bits);
    cpu->rflags = (cpu->rflags & ~GUEST_RFLAG_CF) | saved_cf;
}

static void jit_helper_flags_logic(GuestCpuState *cpu, uint64_t res, uint64_t bits) {
    const unsigned w = (unsigned)bits;
    const uint64_t mask = x86_mask_bits(w);
    const uint64_t sign = x86_sign_bit(w);
    const uint64_t r = res & mask;
    uint64_t f = cpu->rflags & ~(GUEST_RFLAG_CF | GUEST_RFLAG_PF | GUEST_RFLAG_AF | GUEST_RFLAG_ZF | GUEST_RFLAG_SF | GUEST_RFLAG_OF);
    if (r == 0) f |= GUEST_RFLAG_ZF;
    if (r & sign) f |= GUEST_RFLAG_SF;
    f |= x86_parity_flag((uint8_t)r);
    cpu->rflags = f;
}

/* Pack shift/rotate flags + return result: kind 0=SHL, 1=SHR, 2=SAR, 3=ROL, 4=ROR */
static uint64_t jit_helper_shift(GuestCpuState *cpu, uint64_t val, uint64_t count_raw, uint64_t bits_and_kind) {
    const unsigned w = (unsigned)(bits_and_kind & 0xFFu);
    const unsigned kind = (unsigned)((bits_and_kind >> 8) & 0xFFu);
    const uint64_t mask = x86_mask_bits(w);
    const uint64_t sign = x86_sign_bit(w);
    const unsigned cmask = (w == 64) ? 63u : 31u;
    unsigned cnt = (unsigned)count_raw & cmask;
    uint64_t u = val & mask;
    if (cnt == 0) return u;

    uint64_t f = cpu->rflags;
    uint64_t res = u;

    if (kind == 0) { /* SHL */
        uint64_t cf = (cnt <= w) ? ((u >> (w - cnt)) & 1u) : 0u;
        res = (cnt < w) ? ((u << cnt) & mask) : 0u;
        f &= ~(GUEST_RFLAG_CF | GUEST_RFLAG_PF | GUEST_RFLAG_ZF | GUEST_RFLAG_SF | GUEST_RFLAG_OF);
        if (cf) f |= GUEST_RFLAG_CF;
        if (cnt == 1 && (((res & sign) != 0) ^ (cf != 0))) f |= GUEST_RFLAG_OF;
        if (res == 0) f |= GUEST_RFLAG_ZF;
        if (res & sign) f |= GUEST_RFLAG_SF;
        f |= x86_parity_flag((uint8_t)res);
    } else if (kind == 1) { /* SHR */
        uint64_t cf = (cnt <= w) ? ((u >> (cnt - 1u)) & 1u) : 0u;
        res = (cnt < w) ? (u >> cnt) : 0u;
        f &= ~(GUEST_RFLAG_CF | GUEST_RFLAG_PF | GUEST_RFLAG_ZF | GUEST_RFLAG_SF | GUEST_RFLAG_OF);
        if (cf) f |= GUEST_RFLAG_CF;
        if (cnt == 1 && (u & sign)) f |= GUEST_RFLAG_OF;
        if (res == 0) f |= GUEST_RFLAG_ZF;
        if (res & sign) f |= GUEST_RFLAG_SF;
        f |= x86_parity_flag((uint8_t)res);
    } else if (kind == 2) { /* SAR */
        int64_t sv = (int64_t)(u << (64u - w)) >> (64u - w);
        uint64_t cf = (cnt < w) ? ((uint64_t)(sv >> (cnt - 1u)) & 1u) : ((sv < 0) ? 1u : 0u);
        res = ((cnt < w) ? (uint64_t)(sv >> cnt) : (sv < 0 ? ~UINT64_C(0) : 0u)) & mask;
        f &= ~(GUEST_RFLAG_CF | GUEST_RFLAG_PF | GUEST_RFLAG_ZF | GUEST_RFLAG_SF | GUEST_RFLAG_OF);
        if (cf) f |= GUEST_RFLAG_CF;
        if (res == 0) f |= GUEST_RFLAG_ZF;
        if (res & sign) f |= GUEST_RFLAG_SF;
        f |= x86_parity_flag((uint8_t)res);
    } else if (kind == 3) { /* ROL */
        unsigned rcnt = cnt % w;
        if (rcnt) res = ((u << rcnt) | (u >> (w - rcnt))) & mask;
        uint64_t cf = res & 1u;
        f &= ~(GUEST_RFLAG_CF | GUEST_RFLAG_OF);
        if (cf) f |= GUEST_RFLAG_CF;
        if (cnt == 1 && (((res & sign) != 0) ^ (cf != 0))) f |= GUEST_RFLAG_OF;
    } else { /* ROR */
        unsigned rcnt = cnt % w;
        if (rcnt) res = ((u >> rcnt) | (u << (w - rcnt))) & mask;
        uint64_t cf = (res & sign) ? 1u : 0u;
        f &= ~(GUEST_RFLAG_CF | GUEST_RFLAG_OF);
        if (cf) f |= GUEST_RFLAG_CF;
        if (cnt == 1 && ((((res >> (w - 1u)) ^ (res >> (w - 2u))) & 1u) != 0)) f |= GUEST_RFLAG_OF;
    }
    cpu->rflags = f;
    return res;
}

static uint64_t jit_helper_adc_sbb(GuestCpuState *cpu, uint64_t a, uint64_t b, uint64_t bits_and_is_sub) {
    const unsigned w = (unsigned)(bits_and_is_sub & 0xFFu);
    const int is_sub = (int)((bits_and_is_sub >> 8) & 1u);
    const uint64_t mask = x86_mask_bits(w);
    const uint64_t sign = x86_sign_bit(w);
    const uint64_t cin = (cpu->rflags & GUEST_RFLAG_CF) ? 1u : 0u;
    const uint64_t ua = a & mask;
    const uint64_t ub = b & mask;
    uint64_t res, cf, of;

    if (!is_sub) {
        __uint128_t sum = (__uint128_t)ua + (__uint128_t)ub + (__uint128_t)cin;
        res = (uint64_t)sum & mask;
        cf = (w == 64) ? (uint64_t)(sum >> 64) : (uint64_t)((sum >> w) & 1u);
        of = ((~(ua ^ ub)) & (ua ^ res) & sign) != 0;
    } else {
        __uint128_t sub = (__uint128_t)ub + (__uint128_t)cin;
        res = (ua - (uint64_t)sub) & mask;
        cf = ((__uint128_t)ua < sub) ? 1u : 0u;
        of = ((ua ^ ub) & (ua ^ res) & sign) != 0;
    }

    uint64_t f = cpu->rflags & ~(GUEST_RFLAG_CF | GUEST_RFLAG_PF | GUEST_RFLAG_AF | GUEST_RFLAG_ZF | GUEST_RFLAG_SF | GUEST_RFLAG_OF);
    if (cf) f |= GUEST_RFLAG_CF;
    if (((ua ^ ub ^ res) & 0x10u) != 0) f |= GUEST_RFLAG_AF;
    if (res == 0) f |= GUEST_RFLAG_ZF;
    if (res & sign) f |= GUEST_RFLAG_SF;
    if (of) f |= GUEST_RFLAG_OF;
    f |= x86_parity_flag((uint8_t)res);
    cpu->rflags = f;
    return res;
}

static void jit_helper_cpuid(GuestCpuState *cpu) {
    uint32_t leaf = (uint32_t)cpu->gpr[GUEST_RAX];
    uint32_t sub  = (uint32_t)cpu->gpr[GUEST_RCX];
    uint32_t a = 0, b = 0, c = 0, d = 0;
    switch (leaf) {
    case 0:
        a = 0x0D;
        /* "AuthenticAMD" */
        b = 0x68747541u; d = 0x69746E65u; c = 0x444D4163u;
        break;
    case 1:
        a = 0x00700F01u; /* Family 16h (Jaguar-like) */
        b = 0x00080800u; /* 8 logical processors, 64B cache line */
        /* SSE3, PCLMUL, SSSE3, SSE4.1, SSE4.2, MOVBE, POPCNT, AES, XSAVE, OSXSAVE, AVX, F16C */
        c = (1u << 0) | (1u << 1) | (1u << 9) | (1u << 19) | (1u << 20) |
            (1u << 22) | (1u << 23) | (1u << 25) | (1u << 26) | (1u << 27) |
            (1u << 28) | (1u << 29);
        /* FPU, TSC, MSR, CX8, CMOV, CLFSH, MMX, FXSR, SSE, SSE2 */
        d = (1u << 0) | (1u << 4) | (1u << 5) | (1u << 8) | (1u << 15) |
            (1u << 19) | (1u << 23) | (1u << 24) | (1u << 25) | (1u << 26);
        break;
    case 7:
        if (sub == 0) {
            b = (1u << 3); /* BMI1 */
        }
        break;
    case 0x80000000u:
        a = 0x80000008u;
        b = 0x68747541u; d = 0x69746E65u; c = 0x444D4163u;
        break;
    case 0x80000001u:
        c = (1u << 0) | (1u << 5) | (1u << 6); /* LAHF/SAHF, LZCNT, SSE4A */
        d = (1u << 29) | (1u << 27);           /* LM, RDTSCP */
        break;
    case 0x80000008u:
        a = 0x00003028u; /* 40-bit phys, 48-bit virt */
        break;
    default:
        break;
    }
    cpu->gpr[GUEST_RAX] = a;
    cpu->gpr[GUEST_RBX] = b;
    cpu->gpr[GUEST_RCX] = c;
    cpu->gpr[GUEST_RDX] = d;
}

static void jit_helper_rdtsc(GuestCpuState *cpu, uint64_t is_rdtscp) {
    uint64_t cnt;
    __asm__ __volatile__("mrs %0, cntvct_el0" : "=r"(cnt));
    cpu->gpr[GUEST_RAX] = cnt & 0xFFFFFFFFu;
    cpu->gpr[GUEST_RDX] = cnt >> 32;
    if (is_rdtscp) cpu->gpr[GUEST_RCX] = 0;
}

static void jit_helper_xgetbv(GuestCpuState *cpu) {
    /* Report X87 + SSE + AVX enabled (0x7). */
    cpu->gpr[GUEST_RAX] = 0x7u;
    cpu->gpr[GUEST_RDX] = 0;
}

/* ---- Zydis register/operand helpers for complex/SIMD op interpreter fallback ---- */
static int zydis_reg_to_gpr(ZydisRegister reg, unsigned *size_bits, int *is_high8) {
    *is_high8 = 0;
    if (reg >= ZYDIS_REGISTER_RAX && reg <= ZYDIS_REGISTER_R15) {
        static const int map[16] = {
            GUEST_RAX, GUEST_RCX, GUEST_RDX, GUEST_RBX, GUEST_RSP, GUEST_RBP, GUEST_RSI, GUEST_RDI,
            GUEST_R8,  GUEST_R9,  GUEST_R10, GUEST_R11, GUEST_R12, GUEST_R13, GUEST_R14, GUEST_R15
        };
        *size_bits = 64;
        return map[reg - ZYDIS_REGISTER_RAX];
    }
    if (reg >= ZYDIS_REGISTER_EAX && reg <= ZYDIS_REGISTER_R15D) {
        static const int map[16] = {
            GUEST_RAX, GUEST_RCX, GUEST_RDX, GUEST_RBX, GUEST_RSP, GUEST_RBP, GUEST_RSI, GUEST_RDI,
            GUEST_R8,  GUEST_R9,  GUEST_R10, GUEST_R11, GUEST_R12, GUEST_R13, GUEST_R14, GUEST_R15
        };
        *size_bits = 32;
        return map[reg - ZYDIS_REGISTER_EAX];
    }
    if (reg >= ZYDIS_REGISTER_AX && reg <= ZYDIS_REGISTER_R15W) {
        static const int map[16] = {
            GUEST_RAX, GUEST_RCX, GUEST_RDX, GUEST_RBX, GUEST_RSP, GUEST_RBP, GUEST_RSI, GUEST_RDI,
            GUEST_R8,  GUEST_R9,  GUEST_R10, GUEST_R11, GUEST_R12, GUEST_R13, GUEST_R14, GUEST_R15
        };
        *size_bits = 16;
        return map[reg - ZYDIS_REGISTER_AX];
    }
    if (reg >= ZYDIS_REGISTER_AL && reg <= ZYDIS_REGISTER_R15B) {
        *size_bits = 8;
        switch (reg) {
        case ZYDIS_REGISTER_AL:   return GUEST_RAX;
        case ZYDIS_REGISTER_CL:   return GUEST_RCX;
        case ZYDIS_REGISTER_DL:   return GUEST_RDX;
        case ZYDIS_REGISTER_BL:   return GUEST_RBX;
        case ZYDIS_REGISTER_AH:   *is_high8 = 1; return GUEST_RAX;
        case ZYDIS_REGISTER_CH:   *is_high8 = 1; return GUEST_RCX;
        case ZYDIS_REGISTER_DH:   *is_high8 = 1; return GUEST_RDX;
        case ZYDIS_REGISTER_BH:   *is_high8 = 1; return GUEST_RBX;
        case ZYDIS_REGISTER_SPL:  return GUEST_RSP;
        case ZYDIS_REGISTER_BPL:  return GUEST_RBP;
        case ZYDIS_REGISTER_SIL:  return GUEST_RSI;
        case ZYDIS_REGISTER_DIL:  return GUEST_RDI;
        case ZYDIS_REGISTER_R8B:  return GUEST_R8;
        case ZYDIS_REGISTER_R9B:  return GUEST_R9;
        case ZYDIS_REGISTER_R10B: return GUEST_R10;
        case ZYDIS_REGISTER_R11B: return GUEST_R11;
        case ZYDIS_REGISTER_R12B: return GUEST_R12;
        case ZYDIS_REGISTER_R13B: return GUEST_R13;
        case ZYDIS_REGISTER_R14B: return GUEST_R14;
        case ZYDIS_REGISTER_R15B: return GUEST_R15;
        default: return -1;
        }
    }
    return -1;
}

static int zydis_reg_to_xmm(ZydisRegister reg, unsigned *vec_bytes) {
    if (reg >= ZYDIS_REGISTER_XMM0 && reg <= ZYDIS_REGISTER_XMM15) {
        *vec_bytes = 16;
        return (int)(reg - ZYDIS_REGISTER_XMM0);
    }
    if (reg >= ZYDIS_REGISTER_YMM0 && reg <= ZYDIS_REGISTER_YMM15) {
        *vec_bytes = 32;
        return (int)(reg - ZYDIS_REGISTER_YMM0);
    }
    return -1;
}

static uint64_t cpu_read_gpr_reg(const GuestCpuState *cpu, ZydisRegister reg) {
    unsigned bits = 0; int hi8 = 0;
    int idx = zydis_reg_to_gpr(reg, &bits, &hi8);
    if (idx < 0) return 0;
    uint64_t v = cpu->gpr[idx];
    if (hi8) return (v >> 8) & 0xFFu;
    return v & x86_mask_bits(bits);
}

static void cpu_write_gpr_reg(GuestCpuState *cpu, ZydisRegister reg, uint64_t val) {
    unsigned bits = 0; int hi8 = 0;
    int idx = zydis_reg_to_gpr(reg, &bits, &hi8);
    if (idx < 0) return;
    if (hi8) {
        cpu->gpr[idx] = (cpu->gpr[idx] & ~UINT64_C(0xFF00)) | ((val & 0xFFu) << 8);
    } else if (bits == 64) {
        cpu->gpr[idx] = val;
    } else if (bits == 32) {
        cpu->gpr[idx] = (uint32_t)val; /* x86-64 zero-extends 32-bit writes to 64 bits */
    } else if (bits == 16) {
        cpu->gpr[idx] = (cpu->gpr[idx] & ~UINT64_C(0xFFFF)) | (val & 0xFFFFu);
    } else {
        cpu->gpr[idx] = (cpu->gpr[idx] & ~UINT64_C(0xFF)) | (val & 0xFFu);
    }
}

static uint64_t cpu_calc_ea(const GuestCpuState *cpu, const ZydisDecodedOperand *op, uint64_t next_rip) {
    uint64_t addr = 0;
    if (op->mem.base == ZYDIS_REGISTER_RIP) {
        addr = next_rip;
    } else if (op->mem.base == ZYDIS_REGISTER_EIP) {
        addr = (uint32_t)next_rip;
    } else if (op->mem.base != ZYDIS_REGISTER_NONE) {
        addr = cpu_read_gpr_reg(cpu, op->mem.base);
    }
    if (op->mem.index != ZYDIS_REGISTER_NONE) {
        addr += cpu_read_gpr_reg(cpu, op->mem.index) * (uint64_t)(op->mem.scale ? op->mem.scale : 1);
    }
    if (op->mem.disp.has_displacement) {
        addr += (uint64_t)op->mem.disp.value;
    }
    if (op->mem.segment == ZYDIS_REGISTER_FS) addr += cpu->fs_base;
    else if (op->mem.segment == ZYDIS_REGISTER_GS) addr += cpu->gs_base;
    return addr;
}

static uint64_t cpu_read_op_int(const GuestCpuState *cpu, const ZydisDecodedOperand *op, uint64_t next_rip) {
    if (op->type == ZYDIS_OPERAND_TYPE_REGISTER) return cpu_read_gpr_reg(cpu, op->reg.value);
    if (op->type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
        return op->imm.is_signed ? (uint64_t)op->imm.value.s : op->imm.value.u;
    }
    if (op->type == ZYDIS_OPERAND_TYPE_MEMORY) {
        uint64_t ea = cpu_calc_ea(cpu, op, next_rip);
        uint64_t v = 0;
        size_t sz = (size_t)(op->size / 8);
        if (sz > 8) sz = 8;
        memcpy(&v, (const void *)(uintptr_t)ea, sz);
        return v;
    }
    return 0;
}

static void cpu_write_op_int(GuestCpuState *cpu, const ZydisDecodedOperand *op, uint64_t next_rip, uint64_t val) {
    if (op->type == ZYDIS_OPERAND_TYPE_REGISTER) {
        cpu_write_gpr_reg(cpu, op->reg.value, val);
    } else if (op->type == ZYDIS_OPERAND_TYPE_MEMORY) {
        uint64_t ea = cpu_calc_ea(cpu, op, next_rip);
        size_t sz = (size_t)(op->size / 8);
        if (sz > 8) sz = 8;
        memcpy((void *)(uintptr_t)ea, &val, sz);
    }
}

static void cpu_read_op_vec(const GuestCpuState *cpu, const ZydisDecodedOperand *op, uint64_t next_rip, uint8_t out[32]) {
    memset(out, 0, 32);
    if (op->type == ZYDIS_OPERAND_TYPE_REGISTER) {
        unsigned vb = 0;
        int idx = zydis_reg_to_xmm(op->reg.value, &vb);
        if (idx >= 0) memcpy(out, cpu->ymm[idx], vb);
        else {
            uint64_t v = cpu_read_gpr_reg(cpu, op->reg.value);
            memcpy(out, &v, op->size / 8);
        }
    } else if (op->type == ZYDIS_OPERAND_TYPE_MEMORY) {
        uint64_t ea = cpu_calc_ea(cpu, op, next_rip);
        size_t sz = (size_t)(op->size / 8);
        if (sz > 32) sz = 32;
        memcpy(out, (const void *)(uintptr_t)ea, sz);
    }
}

static void cpu_write_op_vec(GuestCpuState *cpu, const ZydisDecodedOperand *op, uint64_t next_rip,
                             const uint8_t in[32], int vex_zero_upper) {
    if (op->type == ZYDIS_OPERAND_TYPE_REGISTER) {
        unsigned vb = 0;
        int idx = zydis_reg_to_xmm(op->reg.value, &vb);
        if (idx >= 0) {
            memcpy(cpu->ymm[idx], in, vb);
            if (vex_zero_upper && vb == 16) memset(cpu->ymm[idx] + 16, 0, 16);
        } else {
            uint64_t v = 0;
            memcpy(&v, in, op->size / 8);
            cpu_write_gpr_reg(cpu, op->reg.value, v);
        }
    } else if (op->type == ZYDIS_OPERAND_TYPE_MEMORY) {
        uint64_t ea = cpu_calc_ea(cpu, op, next_rip);
        size_t sz = (size_t)(op->size / 8);
        if (sz > 32) sz = 32;
        memcpy((void *)(uintptr_t)ea, in, sz);
    }
}

static inline void set_fp_compare_flags(GuestCpuState *cpu, double a, double b) {
    uint64_t f = cpu->rflags & ~(GUEST_RFLAG_CF | GUEST_RFLAG_PF | GUEST_RFLAG_AF | GUEST_RFLAG_ZF | GUEST_RFLAG_SF | GUEST_RFLAG_OF);
    if (isnan(a) || isnan(b)) {
        f |= GUEST_RFLAG_ZF | GUEST_RFLAG_PF | GUEST_RFLAG_CF;
    } else if (a == b) {
        f |= GUEST_RFLAG_ZF;
    } else if (a < b) {
        f |= GUEST_RFLAG_CF;
    }
    cpu->rflags = f;
}

static inline int fp_pred(double a, double b, uint8_t imm) {
    int unord = isnan(a) || isnan(b);
    switch (imm & 0x0Fu) {
    case 0:  return !unord && a == b; /* EQ_OQ */
    case 1:  return !unord && a < b;  /* LT_OS */
    case 2:  return !unord && a <= b; /* LE_OS */
    case 3:  return unord;            /* UNORD_Q */
    case 4:  return unord || a != b;  /* NEQ_UQ */
    case 5:  return unord || !(a < b);  /* NLT_US */
    case 6:  return unord || !(a <= b); /* NLE_US */
    case 7:  return !unord;           /* ORD_Q */
    case 8:  return unord || a == b;  /* EQ_UQ */
    case 9:  return unord || a < b;   /* NGE_US */
    case 10: return unord || a <= b;  /* NGT_US */
    case 11: return 0;                /* FALSE_OQ */
    case 12: return !unord && a != b; /* NEQ_OQ */
    case 13: return !unord && a >= b; /* GE_OS */
    case 14: return !unord && a > b;  /* GT_OS */
    case 15: return 1;                /* TRUE_UQ */
    default: return !unord && a == b;
    }
}

static inline double x86_round_f64(double x, uint8_t imm, uint32_t mxcsr) {
    if (!isfinite(x)) return x;
    unsigned rc = (imm & 4u) ? ((mxcsr >> 13) & 3u) : (imm & 3u);
    double r = x;
    if (rc == 0u) {
        /* Round to nearest even */
        if (fabs(x) < 4503599627370496.0) {
            double fl = floor(x);
            double d = x - fl;
            if (d > 0.5 || (d == 0.5 && fmod(fl, 2.0) != 0.0)) r = fl + 1.0;
            else r = fl;
        }
    } else if (rc == 1u) {
        r = floor(x);
    } else if (rc == 2u) {
        r = ceil(x);
    } else {
        r = trunc(x);
    }
    return (r == 0.0) ? copysign(0.0, x) : r;
}

static inline int32_t x86_f32_to_i32(float f, int trunc_mode, uint32_t mxcsr) {
    if (!isfinite(f)) return INT32_MIN;
    double d = trunc_mode ? trunc((double)f) : x86_round_f64((double)f, 4u, mxcsr);
    if (d >= 2147483648.0 || d < -2147483648.0) return INT32_MIN;
    return (int32_t)d;
}

static inline int32_t x86_f64_to_i32(double d, int trunc_mode, uint32_t mxcsr) {
    if (!isfinite(d)) return INT32_MIN;
    double r = trunc_mode ? trunc(d) : x86_round_f64(d, 4u, mxcsr);
    if (r >= 2147483648.0 || r < -2147483648.0) return INT32_MIN;
    return (int32_t)r;
}

static inline float x86_f16_to_f32(uint16_t h) {
    uint32_t sign = (uint32_t)(h & 0x8000u) << 16;
    uint32_t exp  = (h >> 10) & 0x1Fu;
    uint32_t frac = h & 0x3FFu;
    uint32_t bits;
    if (exp == 0u) {
        if (frac == 0u) {
            bits = sign;
        } else {
            exp = 127u - 14u;
            while ((frac & 0x400u) == 0u) { frac <<= 1; --exp; }
            frac &= 0x3FFu;
            bits = sign | (exp << 23) | (frac << 13);
        }
    } else if (exp == 31u) {
        bits = sign | 0x7F800000u | (frac << 13);
        if (frac != 0u) bits |= 0x00400000u; /* quiet NaN */
    } else {
        bits = sign | ((exp + (127u - 15u)) << 23) | (frac << 13);
    }
    float out;
    memcpy(&out, &bits, 4);
    return out;
}

static inline uint16_t x86_f32_to_f16(float f, uint8_t imm, uint32_t mxcsr) {
    uint32_t bits;
    memcpy(&bits, &f, 4);
    uint16_t sign = (uint16_t)((bits >> 16) & 0x8000u);
    uint32_t exp  = (bits >> 23) & 0xFFu;
    uint32_t frac = bits & 0x7FFFFFu;
    unsigned rc = (imm & 4u) ? ((mxcsr >> 13) & 3u) : (imm & 3u);
    if (exp == 0xFFu) {
        if (frac != 0u) return (uint16_t)(sign | 0x7E00u | (uint16_t)(frac >> 13));
        return (uint16_t)(sign | 0x7C00u);
    }
    int32_t new_exp = (int32_t)exp - 127 + 15;
    if (new_exp >= 31) {
        if (rc == 3u || (rc == 1u && !sign) || (rc == 2u && sign)) return (uint16_t)(sign | 0x7BFFu);
        return (uint16_t)(sign | 0x7C00u);
    }
    if (new_exp <= 0) {
        if (new_exp < -10) return sign;
        uint32_t m = (frac | 0x800000u);
        unsigned shift = (unsigned)(14 - new_exp);
        uint32_t half = UINT32_C(1) << (shift - 1u);
        uint32_t rem = m & ((UINT32_C(1) << shift) - 1u);
        uint32_t q = m >> shift;
        if (rc == 0u) { if (rem > half || (rem == half && (q & 1u))) ++q; }
        else if (rc == 1u) { if (sign && rem) ++q; }
        else if (rc == 2u) { if (!sign && rem) ++q; }
        return (uint16_t)(sign | q);
    }
    uint32_t rem = frac & 0x1FFFu;
    uint32_t q = ((uint32_t)new_exp << 10) | (frac >> 13);
    if (rc == 0u) { if (rem > 0x1000u || (rem == 0x1000u && (q & 1u))) ++q; }
    else if (rc == 1u) { if (sign && rem) ++q; }
    else if (rc == 2u) { if (!sign && rem) ++q; }
    return (uint16_t)(sign | q);
}

static inline int8_t   sat_s8(int32_t v)  { return (v > 127) ? 127 : (v < -128) ? -128 : (int8_t)v; }
static inline uint8_t  sat_u8(int32_t v)  { return (v > 255) ? 255u : (v < 0) ? 0u : (uint8_t)v; }
static inline int16_t  sat_s16(int32_t v) { return (v > 32767) ? 32767 : (v < -32768) ? -32768 : (int16_t)v; }
static inline uint16_t sat_u16(int32_t v) { return (v > 65535) ? 65535u : (v < 0) ? 0u : (uint16_t)v; }

static inline int32_t pcmpstr_elem(const uint8_t buf[32], unsigned idx, int is_word, int is_signed) {
    if (is_word) {
        uint16_t w;
        memcpy(&w, buf + idx * 2u, 2);
        return is_signed ? (int32_t)(int16_t)w : (int32_t)w;
    }
    return is_signed ? (int32_t)(int8_t)buf[idx] : (int32_t)buf[idx];
}

static void jit_pcmpstr_exec(GuestCpuState *cpu, const ZydisDecodedInstruction *in,
                             const ZydisDecodedOperand *ops, uint64_t next,
                             int is_explicit, int is_mask, int is_vex) {
    uint8_t a[32], b[32];
    cpu_read_op_vec(cpu, &ops[0], next, a);
    cpu_read_op_vec(cpu, &ops[1], next, b);
    uint8_t imm = (uint8_t)ops[2].imm.value.u;
    const int is_word   = (imm & 1u) != 0;
    const int is_signed = (imm & 2u) != 0;
    const unsigned nelems = is_word ? 8u : 16u;
    const unsigned agg = (imm >> 2) & 3u;
    const unsigned pol = (imm >> 4) & 3u;

    unsigned len_a = nelems, len_b = nelems;
    if (is_explicit) {
        int64_t la = (in->operand_width == 64) ? (int64_t)cpu->gpr[GUEST_RAX] : (int64_t)(int32_t)cpu->gpr[GUEST_RAX];
        int64_t ld = (in->operand_width == 64) ? (int64_t)cpu->gpr[GUEST_RDX] : (int64_t)(int32_t)cpu->gpr[GUEST_RDX];
        uint64_t ula = (la < 0) ? ((uint64_t)(-(la + 1)) + 1u) : (uint64_t)la;
        uint64_t uld = (ld < 0) ? ((uint64_t)(-(ld + 1)) + 1u) : (uint64_t)ld;
        len_a = (ula > nelems) ? nelems : (unsigned)ula;
        len_b = (uld > nelems) ? nelems : (unsigned)uld;
    } else {
        for (unsigned j = 0; j < nelems; ++j) {
            if (pcmpstr_elem(a, j, is_word, is_signed) == 0) { len_a = j; break; }
        }
        for (unsigned i = 0; i < nelems; ++i) {
            if (pcmpstr_elem(b, i, is_word, is_signed) == 0) { len_b = i; break; }
        }
    }

    uint32_t res1 = 0;
    if (agg == 0u) { /* EQUAL_ANY */
        for (unsigned i = 0; i < len_b; ++i) {
            int32_t bv = pcmpstr_elem(b, i, is_word, is_signed);
            for (unsigned j = 0; j < len_a; ++j) {
                if (pcmpstr_elem(a, j, is_word, is_signed) == bv) { res1 |= (1u << i); break; }
            }
        }
    } else if (agg == 1u) { /* RANGES */
        for (unsigned i = 0; i < len_b; ++i) {
            int32_t bv = pcmpstr_elem(b, i, is_word, is_signed);
            for (unsigned j = 0; j + 1u < len_a; j += 2u) {
                int32_t lo = pcmpstr_elem(a, j, is_word, is_signed);
                int32_t hi = pcmpstr_elem(a, j + 1u, is_word, is_signed);
                if (bv >= lo && bv <= hi) { res1 |= (1u << i); break; }
            }
        }
    } else if (agg == 2u) { /* EQUAL_EACH */
        for (unsigned i = 0; i < nelems; ++i) {
            if (i < len_a && i < len_b) {
                if (pcmpstr_elem(a, i, is_word, is_signed) == pcmpstr_elem(b, i, is_word, is_signed))
                    res1 |= (1u << i);
            } else if (i >= len_a && i >= len_b) {
                res1 |= (1u << i);
            }
        }
    } else { /* EQUAL_ORDERED */
        for (unsigned i = 0; i < nelems; ++i) {
            int match = 1;
            for (unsigned k = 0; k < nelems - i; ++k) {
                if (k >= len_a) break;
                if (i + k >= len_b) { match = 0; break; }
                if (pcmpstr_elem(a, k, is_word, is_signed) != pcmpstr_elem(b, i + k, is_word, is_signed)) {
                    match = 0; break;
                }
            }
            if (match) res1 |= (1u << i);
        }
    }

    const uint32_t all_mask = (1u << nelems) - 1u;
    uint32_t res2;
    if (pol == 1u) {
        res2 = (~res1) & all_mask;
    } else if (pol == 3u) {
        uint32_t valid_b = (len_b >= nelems) ? all_mask : ((1u << len_b) - 1u);
        res2 = (res1 ^ valid_b) & all_mask;
    } else {
        res2 = res1 & all_mask;
    }

    uint64_t f = cpu->rflags & ~(GUEST_RFLAG_CF | GUEST_RFLAG_PF | GUEST_RFLAG_AF | GUEST_RFLAG_ZF | GUEST_RFLAG_SF | GUEST_RFLAG_OF);
    if (res2 != 0u) f |= GUEST_RFLAG_CF;
    if (len_b < nelems) f |= GUEST_RFLAG_ZF;
    if (len_a < nelems) f |= GUEST_RFLAG_SF;
    if (res2 & 1u) f |= GUEST_RFLAG_OF;
    cpu->rflags = f;

    if (!is_mask) {
        uint32_t idx = nelems;
        if (res2 != 0u) {
            idx = (imm & 0x40u) ? (uint32_t)(31 - __builtin_clz(res2)) : (uint32_t)__builtin_ctz(res2);
        }
        cpu->gpr[GUEST_RCX] = idx;
    } else {
        uint8_t out[32];
        memset(out, 0, sizeof(out));
        if ((imm & 0x40u) == 0u) {
            out[0] = (uint8_t)(res2 & 0xFFu);
            out[1] = (uint8_t)((res2 >> 8) & 0xFFu);
        } else {
            size_t es = is_word ? 2u : 1u;
            for (unsigned i = 0; i < nelems; ++i) {
                if ((res2 >> i) & 1u) memset(out + i * es, 0xFF, es);
            }
        }
        memcpy(cpu->ymm[0], out, is_vex ? 32u : 16u);
    }
}

/* Pre-decoded instruction descriptor owned by a compiled ARM64 basic block for complex/SIMD ops. */
typedef struct JitSlowOp {
    ZydisDecodedInstruction insn;
    ZydisDecodedOperand     ops[ZYDIS_MAX_OPERAND_COUNT];
    uint64_t                rip;
    uint64_t                next_rip;
} JitSlowOp;

/* Execute a single complex/atomic/string/SIMD instruction directly against GuestCpuState.
 * Returns 0 on success, non-zero if unsupported (triggers GUEST_EXIT_TRAP). */

/* Standard FIPS-197 AES forward S-box for (V)AESKEYGENASSIST. */
static const uint8_t x86_aes_sbox[256] = {
    0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
    0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
    0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
    0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
    0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
    0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
    0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
    0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
    0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
    0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
    0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
    0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
    0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
    0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
    0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
    0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16,
};

static inline uint32_t x86_aes_subword(uint32_t w) {
    return ((uint32_t)x86_aes_sbox[w & 0xFFu]) |
           ((uint32_t)x86_aes_sbox[(w >> 8) & 0xFFu] << 8) |
           ((uint32_t)x86_aes_sbox[(w >> 16) & 0xFFu] << 16) |
           ((uint32_t)x86_aes_sbox[(w >> 24) & 0xFFu] << 24);
}

#include "jit_arm64_x87.h"

static int jit_exec_slow_op(GuestCpuState *cpu, const JitSlowOp *s) {
    const ZydisDecodedInstruction *in = &s->insn;
    const ZydisDecodedOperand *ops = s->ops;
    const uint64_t next = s->next_rip;
    const int is_vex = (in->encoding == ZYDIS_INSTRUCTION_ENCODING_VEX);
    const int has_lock = (in->attributes & ZYDIS_ATTRIB_HAS_LOCK) != 0;

    switch (in->mnemonic) {
    /* ---- Multi-precision MUL / IMUL / DIV / IDIV ---- */
    case ZYDIS_MNEMONIC_MUL: {
        unsigned w = ops[0].size;
        uint64_t src = cpu_read_op_int(cpu, &ops[0], next) & x86_mask_bits(w);
        uint64_t rax = cpu->gpr[GUEST_RAX] & x86_mask_bits(w);
        int of = 0;
        if (w == 8) {
            uint16_t r = (uint16_t)(rax * src);
            cpu->gpr[GUEST_RAX] = (cpu->gpr[GUEST_RAX] & ~UINT64_C(0xFFFF)) | r;
            of = (r >> 8) != 0;
        } else if (w == 16) {
            uint32_t r = (uint32_t)(rax * src);
            cpu->gpr[GUEST_RAX] = (cpu->gpr[GUEST_RAX] & ~UINT64_C(0xFFFF)) | (r & 0xFFFFu);
            cpu->gpr[GUEST_RDX] = (cpu->gpr[GUEST_RDX] & ~UINT64_C(0xFFFF)) | (r >> 16);
            of = (r >> 16) != 0;
        } else if (w == 32) {
            uint64_t r = rax * src;
            cpu->gpr[GUEST_RAX] = (uint32_t)r;
            cpu->gpr[GUEST_RDX] = (uint32_t)(r >> 32);
            of = (r >> 32) != 0;
        } else {
            __uint128_t r = (__uint128_t)rax * (__uint128_t)src;
            cpu->gpr[GUEST_RAX] = (uint64_t)r;
            cpu->gpr[GUEST_RDX] = (uint64_t)(r >> 64);
            of = (r >> 64) != 0;
        }
        cpu->rflags &= ~(GUEST_RFLAG_CF | GUEST_RFLAG_OF);
        if (of) cpu->rflags |= (GUEST_RFLAG_CF | GUEST_RFLAG_OF);
        return 0;
    }
    case ZYDIS_MNEMONIC_IMUL: {
        if (in->operand_count_visible == 1) {
            unsigned w = ops[0].size;
            int64_t src = (int64_t)(cpu_read_op_int(cpu, &ops[0], next) << (64u - w)) >> (64u - w);
            int64_t rax = (int64_t)(cpu->gpr[GUEST_RAX] << (64u - w)) >> (64u - w);
            int of = 0;
            if (w == 8) {
                int16_t r = (int16_t)(rax * src);
                cpu->gpr[GUEST_RAX] = (cpu->gpr[GUEST_RAX] & ~UINT64_C(0xFFFF)) | (uint16_t)r;
                of = (r != (int16_t)(int8_t)r);
            } else if (w == 16) {
                int32_t r = (int32_t)(rax * src);
                cpu->gpr[GUEST_RAX] = (cpu->gpr[GUEST_RAX] & ~UINT64_C(0xFFFF)) | ((uint32_t)r & 0xFFFFu);
                cpu->gpr[GUEST_RDX] = (cpu->gpr[GUEST_RDX] & ~UINT64_C(0xFFFF)) | (((uint32_t)r >> 16) & 0xFFFFu);
                of = (r != (int32_t)(int16_t)r);
            } else if (w == 32) {
                int64_t r = rax * src;
                cpu->gpr[GUEST_RAX] = (uint32_t)(uint64_t)r;
                cpu->gpr[GUEST_RDX] = (uint32_t)((uint64_t)r >> 32);
                of = (r != (int64_t)(int32_t)r);
            } else {
                __int128 r = (__int128)rax * (__int128)src;
                cpu->gpr[GUEST_RAX] = (uint64_t)r;
                cpu->gpr[GUEST_RDX] = (uint64_t)((__uint128_t)r >> 64);
                of = (r != (__int128)(int64_t)r);
            }
            cpu->rflags &= ~(GUEST_RFLAG_CF | GUEST_RFLAG_OF);
            if (of) cpu->rflags |= (GUEST_RFLAG_CF | GUEST_RFLAG_OF);
            return 0;
        }
        return -1;
    }
    case ZYDIS_MNEMONIC_DIV: {
        unsigned w = ops[0].size;
        uint64_t d = cpu_read_op_int(cpu, &ops[0], next) & x86_mask_bits(w);
        if (d == 0) return -1;
        if (w == 8) {
            uint16_t n = (uint16_t)cpu->gpr[GUEST_RAX];
            uint8_t q = (uint8_t)(n / d), r = (uint8_t)(n % d);
            cpu->gpr[GUEST_RAX] = (cpu->gpr[GUEST_RAX] & ~UINT64_C(0xFFFF)) | q | ((uint16_t)r << 8);
        } else if (w == 16) {
            uint32_t n = ((uint32_t)(cpu->gpr[GUEST_RDX] & 0xFFFFu) << 16) | (uint32_t)(cpu->gpr[GUEST_RAX] & 0xFFFFu);
            cpu->gpr[GUEST_RAX] = (cpu->gpr[GUEST_RAX] & ~UINT64_C(0xFFFF)) | ((n / (uint32_t)d) & 0xFFFFu);
            cpu->gpr[GUEST_RDX] = (cpu->gpr[GUEST_RDX] & ~UINT64_C(0xFFFF)) | ((n % (uint32_t)d) & 0xFFFFu);
        } else if (w == 32) {
            uint64_t n = ((cpu->gpr[GUEST_RDX] & 0xFFFFFFFFu) << 32) | (cpu->gpr[GUEST_RAX] & 0xFFFFFFFFu);
            cpu->gpr[GUEST_RAX] = (uint32_t)(n / d);
            cpu->gpr[GUEST_RDX] = (uint32_t)(n % d);
        } else {
            __uint128_t n = ((__uint128_t)cpu->gpr[GUEST_RDX] << 64) | cpu->gpr[GUEST_RAX];
            cpu->gpr[GUEST_RAX] = (uint64_t)(n / d);
            cpu->gpr[GUEST_RDX] = (uint64_t)(n % d);
        }
        return 0;
    }
    case ZYDIS_MNEMONIC_IDIV: {
        unsigned w = ops[0].size;
        int64_t d = (int64_t)(cpu_read_op_int(cpu, &ops[0], next) << (64u - w)) >> (64u - w);
        if (d == 0) return -1;
        if (w == 8) {
            int16_t n = (int16_t)cpu->gpr[GUEST_RAX];
            uint8_t q = (uint8_t)(int8_t)(n / d), r = (uint8_t)(int8_t)(n % d);
            cpu->gpr[GUEST_RAX] = (cpu->gpr[GUEST_RAX] & ~UINT64_C(0xFFFF)) | q | ((uint16_t)r << 8);
        } else if (w == 16) {
            int32_t n = (int32_t)(((uint32_t)(cpu->gpr[GUEST_RDX] & 0xFFFFu) << 16) | (uint32_t)(cpu->gpr[GUEST_RAX] & 0xFFFFu));
            cpu->gpr[GUEST_RAX] = (cpu->gpr[GUEST_RAX] & ~UINT64_C(0xFFFF)) | ((uint16_t)(int16_t)(n / (int32_t)d));
            cpu->gpr[GUEST_RDX] = (cpu->gpr[GUEST_RDX] & ~UINT64_C(0xFFFF)) | ((uint16_t)(int16_t)(n % (int32_t)d));
        } else if (w == 32) {
            int64_t n = (int64_t)(((cpu->gpr[GUEST_RDX] & 0xFFFFFFFFu) << 32) | (cpu->gpr[GUEST_RAX] & 0xFFFFFFFFu));
            cpu->gpr[GUEST_RAX] = (uint32_t)(int32_t)(n / d);
            cpu->gpr[GUEST_RDX] = (uint32_t)(int32_t)(n % d);
        } else {
            __int128 n = ((__int128)(int64_t)cpu->gpr[GUEST_RDX] << 64) | (__uint128_t)cpu->gpr[GUEST_RAX];
            cpu->gpr[GUEST_RAX] = (uint64_t)(int64_t)(n / d);
            cpu->gpr[GUEST_RDX] = (uint64_t)(int64_t)(n % d);
        }
        return 0;
    }

    /* ---- Double shifts & bit tests/scans ---- */
    case ZYDIS_MNEMONIC_SHLD:
    case ZYDIS_MNEMONIC_SHRD: {
        unsigned w = ops[0].size;
        unsigned cnt = (unsigned)cpu_read_op_int(cpu, &ops[2], next) & (w == 64 ? 63u : 31u);
        if (cnt == 0) return 0;
        uint64_t dst = cpu_read_op_int(cpu, &ops[0], next) & x86_mask_bits(w);
        uint64_t src = cpu_read_op_int(cpu, &ops[1], next) & x86_mask_bits(w);
        uint64_t res = 0, cf = 0;
        if (in->mnemonic == ZYDIS_MNEMONIC_SHLD) {
            cf = (cnt <= w) ? ((dst >> (w - cnt)) & 1u) : 0u;
            res = ((dst << cnt) | (src >> (w - cnt))) & x86_mask_bits(w);
        } else {
            cf = (cnt <= w) ? ((dst >> (cnt - 1u)) & 1u) : 0u;
            res = ((dst >> cnt) | (src << (w - cnt))) & x86_mask_bits(w);
        }
        cpu_write_op_int(cpu, &ops[0], next, res);
        jit_helper_flags_logic(cpu, res, w);
        if (cf) cpu->rflags |= GUEST_RFLAG_CF;
        return 0;
    }
    case ZYDIS_MNEMONIC_BT:
    case ZYDIS_MNEMONIC_BTS:
    case ZYDIS_MNEMONIC_BTR:
    case ZYDIS_MNEMONIC_BTC: {
        unsigned w = ops[0].size;
        int64_t bit_idx = (ops[1].type == ZYDIS_OPERAND_TYPE_IMMEDIATE)
            ? (int64_t)(ops[1].imm.value.u & (w - 1u))
            : ((int64_t)(cpu_read_op_int(cpu, &ops[1], next) << (64u - w)) >> (64u - w));
        uint64_t bit = (uint64_t)bit_idx & (w - 1u);
        uint64_t bitmask = UINT64_C(1) << bit;
        uint64_t oldv = 0;
        if (ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY) {
            int64_t word_off = (ops[1].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) ? 0 : (bit_idx >> (w == 64 ? 6 : w == 32 ? 5 : 4));
            uint64_t ea = cpu_calc_ea(cpu, &ops[0], next) + (uint64_t)(word_off * (int64_t)(w / 8));
            if (has_lock && in->mnemonic != ZYDIS_MNEMONIC_BT) {
                if (w == 64) {
                    if (in->mnemonic == ZYDIS_MNEMONIC_BTS) oldv = __atomic_fetch_or((uint64_t *)(uintptr_t)ea, bitmask, __ATOMIC_SEQ_CST);
                    else if (in->mnemonic == ZYDIS_MNEMONIC_BTR) oldv = __atomic_fetch_and((uint64_t *)(uintptr_t)ea, ~bitmask, __ATOMIC_SEQ_CST);
                    else oldv = __atomic_fetch_xor((uint64_t *)(uintptr_t)ea, bitmask, __ATOMIC_SEQ_CST);
                } else {
                    if (in->mnemonic == ZYDIS_MNEMONIC_BTS) oldv = __atomic_fetch_or((uint32_t *)(uintptr_t)ea, (uint32_t)bitmask, __ATOMIC_SEQ_CST);
                    else if (in->mnemonic == ZYDIS_MNEMONIC_BTR) oldv = __atomic_fetch_and((uint32_t *)(uintptr_t)ea, ~(uint32_t)bitmask, __ATOMIC_SEQ_CST);
                    else oldv = __atomic_fetch_xor((uint32_t *)(uintptr_t)ea, (uint32_t)bitmask, __ATOMIC_SEQ_CST);
                }
            } else {
                memcpy(&oldv, (const void *)(uintptr_t)ea, w / 8);
                uint64_t newv = oldv;
                if (in->mnemonic == ZYDIS_MNEMONIC_BTS) newv |= bitmask;
                else if (in->mnemonic == ZYDIS_MNEMONIC_BTR) newv &= ~bitmask;
                else if (in->mnemonic == ZYDIS_MNEMONIC_BTC) newv ^= bitmask;
                if (in->mnemonic != ZYDIS_MNEMONIC_BT) memcpy((void *)(uintptr_t)ea, &newv, w / 8);
            }
        } else {
            oldv = cpu_read_op_int(cpu, &ops[0], next);
            uint64_t newv = oldv;
            if (in->mnemonic == ZYDIS_MNEMONIC_BTS) newv |= bitmask;
            else if (in->mnemonic == ZYDIS_MNEMONIC_BTR) newv &= ~bitmask;
            else if (in->mnemonic == ZYDIS_MNEMONIC_BTC) newv ^= bitmask;
            if (in->mnemonic != ZYDIS_MNEMONIC_BT) cpu_write_op_int(cpu, &ops[0], next, newv);
        }
        cpu->rflags &= ~GUEST_RFLAG_CF;
        if (oldv & bitmask) cpu->rflags |= GUEST_RFLAG_CF;
        return 0;
    }
    case ZYDIS_MNEMONIC_BSF:
    case ZYDIS_MNEMONIC_BSR: {
        unsigned w = ops[0].size;
        uint64_t v = cpu_read_op_int(cpu, &ops[1], next) & x86_mask_bits(w);
        if (v == 0) {
            cpu->rflags |= GUEST_RFLAG_ZF;
        } else {
            cpu->rflags &= ~GUEST_RFLAG_ZF;
            uint64_t idx = (in->mnemonic == ZYDIS_MNEMONIC_BSF)
                ? (uint64_t)__builtin_ctzll(v)
                : (uint64_t)(63 - __builtin_clzll(v));
            cpu_write_op_int(cpu, &ops[0], next, idx);
        }
        return 0;
    }

    /* ---- Atomics (LOCK CMPXCHG / CMPXCHG16B / XADD / XCHG / LOCK ALU) ---- */
    case ZYDIS_MNEMONIC_XCHG: {
        unsigned w = ops[0].size;
        if (ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY || ops[1].type == ZYDIS_OPERAND_TYPE_MEMORY) {
            const ZydisDecodedOperand *mop = (ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY) ? &ops[0] : &ops[1];
            const ZydisDecodedOperand *rop = (ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY) ? &ops[1] : &ops[0];
            uint64_t ea = cpu_calc_ea(cpu, mop, next);
            uint64_t nv = cpu_read_op_int(cpu, rop, next), ov = 0;
            if (w == 64) ov = __atomic_exchange_n((uint64_t *)(uintptr_t)ea, nv, __ATOMIC_SEQ_CST);
            else if (w == 32) ov = __atomic_exchange_n((uint32_t *)(uintptr_t)ea, (uint32_t)nv, __ATOMIC_SEQ_CST);
            else if (w == 16) ov = __atomic_exchange_n((uint16_t *)(uintptr_t)ea, (uint16_t)nv, __ATOMIC_SEQ_CST);
            else ov = __atomic_exchange_n((uint8_t *)(uintptr_t)ea, (uint8_t)nv, __ATOMIC_SEQ_CST);
            cpu_write_op_int(cpu, rop, next, ov);
        } else {
            uint64_t a = cpu_read_op_int(cpu, &ops[0], next);
            uint64_t b = cpu_read_op_int(cpu, &ops[1], next);
            cpu_write_op_int(cpu, &ops[0], next, b);
            cpu_write_op_int(cpu, &ops[1], next, a);
        }
        return 0;
    }
    case ZYDIS_MNEMONIC_CMPXCHG: {
        unsigned w = ops[0].size;
        uint64_t mask = x86_mask_bits(w);
        uint64_t expected = cpu->gpr[GUEST_RAX] & mask;
        uint64_t desired  = cpu_read_op_int(cpu, &ops[1], next) & mask;
        uint64_t observed = expected;
        int ok = 0;
        if (ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY) {
            uint64_t ea = cpu_calc_ea(cpu, &ops[0], next);
            if (w == 64) {
                uint64_t e = expected;
                ok = __atomic_compare_exchange_n((uint64_t *)(uintptr_t)ea, &e, desired, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
                observed = e;
            } else if (w == 32) {
                uint32_t e = (uint32_t)expected;
                ok = __atomic_compare_exchange_n((uint32_t *)(uintptr_t)ea, &e, (uint32_t)desired, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
                observed = e;
            } else if (w == 16) {
                uint16_t e = (uint16_t)expected;
                ok = __atomic_compare_exchange_n((uint16_t *)(uintptr_t)ea, &e, (uint16_t)desired, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
                observed = e;
            } else {
                uint8_t e = (uint8_t)expected;
                ok = __atomic_compare_exchange_n((uint8_t *)(uintptr_t)ea, &e, (uint8_t)desired, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
                observed = e;
            }
        } else {
            observed = cpu_read_op_int(cpu, &ops[0], next) & mask;
            if (observed == expected) { ok = 1; cpu_write_op_int(cpu, &ops[0], next, desired); }
        }
        jit_helper_flags_sub(cpu, expected, observed, w);
        if (!ok) {
            if (w == 64) cpu->gpr[GUEST_RAX] = observed;
            else if (w == 32) cpu->gpr[GUEST_RAX] = (uint32_t)observed;
            else cpu->gpr[GUEST_RAX] = (cpu->gpr[GUEST_RAX] & ~mask) | observed;
        }
        return 0;
    }
    case ZYDIS_MNEMONIC_CMPXCHG16B: {
        uint64_t ea = cpu_calc_ea(cpu, &ops[0], next);
        __uint128_t exp = ((__uint128_t)cpu->gpr[GUEST_RDX] << 64) | cpu->gpr[GUEST_RAX];
        __uint128_t des = ((__uint128_t)cpu->gpr[GUEST_RCX] << 64) | cpu->gpr[GUEST_RBX];
        int ok = __atomic_compare_exchange_n((__uint128_t *)(uintptr_t)ea, &exp, des, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
        if (ok) {
            cpu->rflags |= GUEST_RFLAG_ZF;
        } else {
            cpu->rflags &= ~GUEST_RFLAG_ZF;
            cpu->gpr[GUEST_RAX] = (uint64_t)exp;
            cpu->gpr[GUEST_RDX] = (uint64_t)(exp >> 64);
        }
        return 0;
    }
    case ZYDIS_MNEMONIC_XADD: {
        unsigned w = ops[0].size;
        uint64_t src = cpu_read_op_int(cpu, &ops[1], next);
        uint64_t oldv = 0;
        if (ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY) {
            uint64_t ea = cpu_calc_ea(cpu, &ops[0], next);
            if (w == 64) oldv = __atomic_fetch_add((uint64_t *)(uintptr_t)ea, src, __ATOMIC_SEQ_CST);
            else if (w == 32) oldv = __atomic_fetch_add((uint32_t *)(uintptr_t)ea, (uint32_t)src, __ATOMIC_SEQ_CST);
            else if (w == 16) oldv = __atomic_fetch_add((uint16_t *)(uintptr_t)ea, (uint16_t)src, __ATOMIC_SEQ_CST);
            else oldv = __atomic_fetch_add((uint8_t *)(uintptr_t)ea, (uint8_t)src, __ATOMIC_SEQ_CST);
        } else {
            oldv = cpu_read_op_int(cpu, &ops[0], next);
            cpu_write_op_int(cpu, &ops[0], next, oldv + src);
        }
        cpu_write_op_int(cpu, &ops[1], next, oldv);
        jit_helper_flags_add(cpu, oldv, src, w);
        return 0;
    }
    case ZYDIS_MNEMONIC_ADD:
    case ZYDIS_MNEMONIC_SUB:
    case ZYDIS_MNEMONIC_AND:
    case ZYDIS_MNEMONIC_OR:
    case ZYDIS_MNEMONIC_XOR:
    case ZYDIS_MNEMONIC_INC:
    case ZYDIS_MNEMONIC_DEC: {
        /* LOCK-prefixed memory ALU operations */
        unsigned w = ops[0].size;
        uint64_t ea = cpu_calc_ea(cpu, &ops[0], next);
        uint64_t rhs = (in->mnemonic == ZYDIS_MNEMONIC_INC || in->mnemonic == ZYDIS_MNEMONIC_DEC)
            ? 1u : cpu_read_op_int(cpu, &ops[1], next);
        uint64_t oldv = 0, newv = 0;
        if (in->mnemonic == ZYDIS_MNEMONIC_ADD || in->mnemonic == ZYDIS_MNEMONIC_INC) {
            if (w == 64) oldv = __atomic_fetch_add((uint64_t *)(uintptr_t)ea, rhs, __ATOMIC_SEQ_CST);
            else if (w == 32) oldv = __atomic_fetch_add((uint32_t *)(uintptr_t)ea, (uint32_t)rhs, __ATOMIC_SEQ_CST);
            else if (w == 16) oldv = __atomic_fetch_add((uint16_t *)(uintptr_t)ea, (uint16_t)rhs, __ATOMIC_SEQ_CST);
            else oldv = __atomic_fetch_add((uint8_t *)(uintptr_t)ea, (uint8_t)rhs, __ATOMIC_SEQ_CST);
            if (in->mnemonic == ZYDIS_MNEMONIC_INC) jit_helper_flags_inc_dec(cpu, oldv, 0, w);
            else jit_helper_flags_add(cpu, oldv, rhs, w);
        } else if (in->mnemonic == ZYDIS_MNEMONIC_SUB || in->mnemonic == ZYDIS_MNEMONIC_DEC) {
            if (w == 64) oldv = __atomic_fetch_sub((uint64_t *)(uintptr_t)ea, rhs, __ATOMIC_SEQ_CST);
            else if (w == 32) oldv = __atomic_fetch_sub((uint32_t *)(uintptr_t)ea, (uint32_t)rhs, __ATOMIC_SEQ_CST);
            else if (w == 16) oldv = __atomic_fetch_sub((uint16_t *)(uintptr_t)ea, (uint16_t)rhs, __ATOMIC_SEQ_CST);
            else oldv = __atomic_fetch_sub((uint8_t *)(uintptr_t)ea, (uint8_t)rhs, __ATOMIC_SEQ_CST);
            if (in->mnemonic == ZYDIS_MNEMONIC_DEC) jit_helper_flags_inc_dec(cpu, oldv, 1, w);
            else jit_helper_flags_sub(cpu, oldv, rhs, w);
        } else if (in->mnemonic == ZYDIS_MNEMONIC_AND) {
            if (w == 64) oldv = __atomic_fetch_and((uint64_t *)(uintptr_t)ea, rhs, __ATOMIC_SEQ_CST);
            else if (w == 32) oldv = __atomic_fetch_and((uint32_t *)(uintptr_t)ea, (uint32_t)rhs, __ATOMIC_SEQ_CST);
            else if (w == 16) oldv = __atomic_fetch_and((uint16_t *)(uintptr_t)ea, (uint16_t)rhs, __ATOMIC_SEQ_CST);
            else oldv = __atomic_fetch_and((uint8_t *)(uintptr_t)ea, (uint8_t)rhs, __ATOMIC_SEQ_CST);
            newv = oldv & rhs;
            jit_helper_flags_logic(cpu, newv, w);
        } else if (in->mnemonic == ZYDIS_MNEMONIC_OR) {
            if (w == 64) oldv = __atomic_fetch_or((uint64_t *)(uintptr_t)ea, rhs, __ATOMIC_SEQ_CST);
            else if (w == 32) oldv = __atomic_fetch_or((uint32_t *)(uintptr_t)ea, (uint32_t)rhs, __ATOMIC_SEQ_CST);
            else if (w == 16) oldv = __atomic_fetch_or((uint16_t *)(uintptr_t)ea, (uint16_t)rhs, __ATOMIC_SEQ_CST);
            else oldv = __atomic_fetch_or((uint8_t *)(uintptr_t)ea, (uint8_t)rhs, __ATOMIC_SEQ_CST);
            newv = oldv | rhs;
            jit_helper_flags_logic(cpu, newv, w);
        } else {
            if (w == 64) oldv = __atomic_fetch_xor((uint64_t *)(uintptr_t)ea, rhs, __ATOMIC_SEQ_CST);
            else if (w == 32) oldv = __atomic_fetch_xor((uint32_t *)(uintptr_t)ea, (uint32_t)rhs, __ATOMIC_SEQ_CST);
            else if (w == 16) oldv = __atomic_fetch_xor((uint16_t *)(uintptr_t)ea, (uint16_t)rhs, __ATOMIC_SEQ_CST);
            else oldv = __atomic_fetch_xor((uint8_t *)(uintptr_t)ea, (uint8_t)rhs, __ATOMIC_SEQ_CST);
            newv = oldv ^ rhs;
            jit_helper_flags_logic(cpu, newv, w);
        }
        return 0;
    }

    /* ---- String operations (MOVS / STOS / CMPS / SCAS) ---- */
    case ZYDIS_MNEMONIC_MOVSB:
    case ZYDIS_MNEMONIC_MOVSW:
    case ZYDIS_MNEMONIC_MOVSD:
    case ZYDIS_MNEMONIC_MOVSQ: {
        if (in->mnemonic == ZYDIS_MNEMONIC_MOVSD && in->operand_count_visible >= 2 &&
            (ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER || ops[1].type == ZYDIS_OPERAND_TYPE_REGISTER)) {
            goto simd_ops;
        }
        size_t sz = (in->mnemonic == ZYDIS_MNEMONIC_MOVSB) ? 1 :
                    (in->mnemonic == ZYDIS_MNEMONIC_MOVSW) ? 2 :
                    (in->mnemonic == ZYDIS_MNEMONIC_MOVSD) ? 4 : 8;
        int rep = (in->attributes & (ZYDIS_ATTRIB_HAS_REP | ZYDIS_ATTRIB_HAS_REPE)) != 0;
        int64_t step = (cpu->rflags & GUEST_RFLAG_DF) ? -(int64_t)sz : (int64_t)sz;
        uint64_t cnt = rep ? cpu->gpr[GUEST_RCX] : 1u;
        if (step > 0 && cnt > 0) {
            memmove((void *)(uintptr_t)cpu->gpr[GUEST_RDI], (const void *)(uintptr_t)cpu->gpr[GUEST_RSI], (size_t)(cnt * sz));
            cpu->gpr[GUEST_RSI] += cnt * sz;
            cpu->gpr[GUEST_RDI] += cnt * sz;
            if (rep) cpu->gpr[GUEST_RCX] = 0;
        } else {
            while (cnt--) {
                memcpy((void *)(uintptr_t)cpu->gpr[GUEST_RDI], (const void *)(uintptr_t)cpu->gpr[GUEST_RSI], sz);
                cpu->gpr[GUEST_RSI] = (uint64_t)((int64_t)cpu->gpr[GUEST_RSI] + step);
                cpu->gpr[GUEST_RDI] = (uint64_t)((int64_t)cpu->gpr[GUEST_RDI] + step);
            }
            if (rep) cpu->gpr[GUEST_RCX] = 0;
        }
        return 0;
    }
    case ZYDIS_MNEMONIC_STOSB:
    case ZYDIS_MNEMONIC_STOSW:
    case ZYDIS_MNEMONIC_STOSD:
    case ZYDIS_MNEMONIC_STOSQ: {
        size_t sz = (in->mnemonic == ZYDIS_MNEMONIC_STOSB) ? 1 :
                    (in->mnemonic == ZYDIS_MNEMONIC_STOSW) ? 2 :
                    (in->mnemonic == ZYDIS_MNEMONIC_STOSD) ? 4 : 8;
        int rep = (in->attributes & (ZYDIS_ATTRIB_HAS_REP | ZYDIS_ATTRIB_HAS_REPE)) != 0;
        int64_t step = (cpu->rflags & GUEST_RFLAG_DF) ? -(int64_t)sz : (int64_t)sz;
        uint64_t cnt = rep ? cpu->gpr[GUEST_RCX] : 1u;
        if (sz == 1 && step > 0 && cnt > 0) {
            memset((void *)(uintptr_t)cpu->gpr[GUEST_RDI], (int)(cpu->gpr[GUEST_RAX] & 0xFFu), (size_t)cnt);
            cpu->gpr[GUEST_RDI] += cnt;
            if (rep) cpu->gpr[GUEST_RCX] = 0;
        } else {
            uint64_t v = cpu->gpr[GUEST_RAX];
            while (cnt--) {
                memcpy((void *)(uintptr_t)cpu->gpr[GUEST_RDI], &v, sz);
                cpu->gpr[GUEST_RDI] = (uint64_t)((int64_t)cpu->gpr[GUEST_RDI] + step);
            }
            if (rep) cpu->gpr[GUEST_RCX] = 0;
        }
        return 0;
    }
    case ZYDIS_MNEMONIC_LODSB:
    case ZYDIS_MNEMONIC_LODSW:
    case ZYDIS_MNEMONIC_LODSD:
    case ZYDIS_MNEMONIC_LODSQ: {
        size_t sz = (in->mnemonic == ZYDIS_MNEMONIC_LODSB) ? 1 :
                    (in->mnemonic == ZYDIS_MNEMONIC_LODSW) ? 2 :
                    (in->mnemonic == ZYDIS_MNEMONIC_LODSD) ? 4 : 8;
        int rep = (in->attributes & (ZYDIS_ATTRIB_HAS_REP | ZYDIS_ATTRIB_HAS_REPE)) != 0;
        int64_t step = (cpu->rflags & GUEST_RFLAG_DF) ? -(int64_t)sz : (int64_t)sz;
        uint64_t cnt = rep ? cpu->gpr[GUEST_RCX] : 1u;
        while (cnt > 0) {
            uint64_t v = 0;
            memcpy(&v, (const void *)(uintptr_t)cpu->gpr[GUEST_RSI], sz);
            if (sz == 8) cpu->gpr[GUEST_RAX] = v;
            else if (sz == 4) cpu->gpr[GUEST_RAX] = (uint32_t)v;
            else if (sz == 2) cpu->gpr[GUEST_RAX] = (cpu->gpr[GUEST_RAX] & ~UINT64_C(0xFFFF)) | (v & 0xFFFFu);
            else cpu->gpr[GUEST_RAX] = (cpu->gpr[GUEST_RAX] & ~UINT64_C(0xFF)) | (v & 0xFFu);
            cpu->gpr[GUEST_RSI] = (uint64_t)((int64_t)cpu->gpr[GUEST_RSI] + step);
            --cnt;
        }
        if (rep) cpu->gpr[GUEST_RCX] = 0;
        return 0;
    }
    case ZYDIS_MNEMONIC_CMPSB:
    case ZYDIS_MNEMONIC_CMPSW:
    case ZYDIS_MNEMONIC_CMPSD:
    case ZYDIS_MNEMONIC_CMPSQ:
    case ZYDIS_MNEMONIC_SCASB:
    case ZYDIS_MNEMONIC_SCASW:
    case ZYDIS_MNEMONIC_SCASD:
    case ZYDIS_MNEMONIC_SCASQ: {
        if (in->mnemonic == ZYDIS_MNEMONIC_CMPSD && in->operand_count_visible >= 3) {
            goto simd_ops;
        }
        int is_scas = (in->mnemonic == ZYDIS_MNEMONIC_SCASB || in->mnemonic == ZYDIS_MNEMONIC_SCASW ||
                       in->mnemonic == ZYDIS_MNEMONIC_SCASD || in->mnemonic == ZYDIS_MNEMONIC_SCASQ);
        size_t sz = (in->mnemonic == ZYDIS_MNEMONIC_CMPSB || in->mnemonic == ZYDIS_MNEMONIC_SCASB) ? 1 :
                    (in->mnemonic == ZYDIS_MNEMONIC_CMPSW || in->mnemonic == ZYDIS_MNEMONIC_SCASW) ? 2 :
                    (in->mnemonic == ZYDIS_MNEMONIC_CMPSD || in->mnemonic == ZYDIS_MNEMONIC_SCASD) ? 4 : 8;
        int repe = (in->attributes & ZYDIS_ATTRIB_HAS_REPE) != 0;
        int repne = (in->attributes & ZYDIS_ATTRIB_HAS_REPNE) != 0;
        int has_rep = repe || repne;
        int64_t step = (cpu->rflags & GUEST_RFLAG_DF) ? -(int64_t)sz : (int64_t)sz;
        uint64_t cnt = has_rep ? cpu->gpr[GUEST_RCX] : 1u;
        while (cnt > 0) {
            uint64_t a = 0, b = 0;
            if (is_scas) a = cpu->gpr[GUEST_RAX];
            else memcpy(&a, (const void *)(uintptr_t)cpu->gpr[GUEST_RSI], sz);
            memcpy(&b, (const void *)(uintptr_t)cpu->gpr[GUEST_RDI], sz);
            jit_helper_flags_sub(cpu, a, b, (uint64_t)(sz * 8u));
            if (!is_scas) cpu->gpr[GUEST_RSI] = (uint64_t)((int64_t)cpu->gpr[GUEST_RSI] + step);
            cpu->gpr[GUEST_RDI] = (uint64_t)((int64_t)cpu->gpr[GUEST_RDI] + step);
            --cnt;
            if (repe && !(cpu->rflags & GUEST_RFLAG_ZF)) break;
            if (repne && (cpu->rflags & GUEST_RFLAG_ZF)) break;
        }
        if (has_rep) cpu->gpr[GUEST_RCX] = cnt;
        return 0;
    }

    /* ---- BMI1 BEXTR / SSE4.2 CRC32 / Flags / Rotate-Carry / Misc Scalar ---- */
    case ZYDIS_MNEMONIC_BEXTR: {
        unsigned w = ops[0].size;
        uint64_t mask = x86_mask_bits(w);
        uint64_t src  = cpu_read_op_int(cpu, &ops[1], next) & mask;
        uint64_t ctrl = cpu_read_op_int(cpu, &ops[2], next);
        unsigned start = (unsigned)(ctrl & 0xFFu);
        unsigned len   = (unsigned)((ctrl >> 8) & 0xFFu);
        uint64_t res = 0;
        if (len > 0u && start < w) {
            uint64_t shifted = src >> start;
            res = (len >= w) ? shifted : (shifted & ((UINT64_C(1) << len) - 1u));
        }
        cpu_write_op_int(cpu, &ops[0], next, res);
        uint64_t f = cpu->rflags & ~(GUEST_RFLAG_CF | GUEST_RFLAG_PF | GUEST_RFLAG_AF | GUEST_RFLAG_ZF | GUEST_RFLAG_SF | GUEST_RFLAG_OF);
        if (res == 0u) f |= GUEST_RFLAG_ZF;
        cpu->rflags = f;
        return 0;
    }
    case ZYDIS_MNEMONIC_CRC32: {
        uint32_t crc = (uint32_t)cpu_read_op_int(cpu, &ops[0], next);
        uint64_t v = cpu_read_op_int(cpu, &ops[1], next);
        unsigned nbytes = ops[1].size / 8u;
        for (unsigned i = 0; i < nbytes; ++i) {
            crc ^= (uint32_t)((v >> (i * 8u)) & 0xFFu);
            for (unsigned b = 0; b < 8u; ++b) {
                crc = (crc & 1u) ? ((crc >> 1) ^ 0x82F63B78u) : (crc >> 1);
            }
        }
        cpu_write_op_int(cpu, &ops[0], next, (uint64_t)crc);
        return 0;
    }
    case ZYDIS_MNEMONIC_CLC:
        cpu->rflags &= ~GUEST_RFLAG_CF;
        return 0;
    case ZYDIS_MNEMONIC_STC:
        cpu->rflags |= GUEST_RFLAG_CF;
        return 0;
    case ZYDIS_MNEMONIC_CMC:
        cpu->rflags ^= GUEST_RFLAG_CF;
        return 0;
    case ZYDIS_MNEMONIC_LAHF: {
        uint64_t ah = (cpu->rflags & 0xD5u) | 0x02u;
        cpu->gpr[GUEST_RAX] = (cpu->gpr[GUEST_RAX] & ~UINT64_C(0xFF00)) | (ah << 8);
        return 0;
    }
    case ZYDIS_MNEMONIC_SAHF: {
        uint64_t ah = (cpu->gpr[GUEST_RAX] >> 8) & 0xD5u;
        cpu->rflags = (cpu->rflags & ~UINT64_C(0xD5)) | ah;
        return 0;
    }
    case ZYDIS_MNEMONIC_PUSHF:
    case ZYDIS_MNEMONIC_PUSHFD:
    case ZYDIS_MNEMONIC_PUSHFQ: {
        size_t sz = (in->mnemonic == ZYDIS_MNEMONIC_PUSHF) ? 2u : 8u;
        uint64_t fl = (cpu->rflags & 0x00240FD5u) | 0x202u;
        cpu->gpr[GUEST_RSP] -= sz;
        memcpy((void *)(uintptr_t)cpu->gpr[GUEST_RSP], &fl, sz);
        return 0;
    }
    case ZYDIS_MNEMONIC_POPF:
    case ZYDIS_MNEMONIC_POPFD:
    case ZYDIS_MNEMONIC_POPFQ: {
        size_t sz = (in->mnemonic == ZYDIS_MNEMONIC_POPF) ? 2u : 8u;
        uint64_t fl = 0;
        memcpy(&fl, (const void *)(uintptr_t)cpu->gpr[GUEST_RSP], sz);
        cpu->gpr[GUEST_RSP] += sz;
        uint64_t mask = (sz == 2u) ? 0x0FD5u : 0x00240FD5u;
        cpu->rflags = (cpu->rflags & ~mask) | (fl & mask) | 0x02u;
        return 0;
    }
    case ZYDIS_MNEMONIC_CWD: {
        uint16_t dx = ((int16_t)(uint16_t)cpu->gpr[GUEST_RAX] < 0) ? 0xFFFFu : 0u;
        cpu->gpr[GUEST_RDX] = (cpu->gpr[GUEST_RDX] & ~UINT64_C(0xFFFF)) | dx;
        return 0;
    }
    case ZYDIS_MNEMONIC_RCL:
    case ZYDIS_MNEMONIC_RCR: {
        unsigned w = ops[0].size;
        uint64_t mask = x86_mask_bits(w);
        uint64_t sign = x86_sign_bit(w);
        unsigned cmask = (w == 64) ? 63u : 31u;
        unsigned cnt = (unsigned)cpu_read_op_int(cpu, &ops[1], next) & cmask;
        if (w == 8) cnt %= 9u;
        else if (w == 16) cnt %= 17u;
        if (cnt == 0u) return 0;
        uint64_t u = cpu_read_op_int(cpu, &ops[0], next) & mask;
        uint64_t cf = (cpu->rflags & GUEST_RFLAG_CF) ? 1u : 0u;
        if (in->mnemonic == ZYDIS_MNEMONIC_RCL) {
            for (unsigned i = 0; i < cnt; ++i) {
                uint64_t ncf = (u >> (w - 1u)) & 1u;
                u = ((u << 1) | cf) & mask;
                cf = ncf;
            }
            cpu_write_op_int(cpu, &ops[0], next, u);
            cpu->rflags &= ~(GUEST_RFLAG_CF | GUEST_RFLAG_OF);
            if (cf) cpu->rflags |= GUEST_RFLAG_CF;
            if (cnt == 1u && ((((u & sign) != 0) ^ (cf != 0)))) cpu->rflags |= GUEST_RFLAG_OF;
        } else {
            for (unsigned i = 0; i < cnt; ++i) {
                uint64_t ncf = u & 1u;
                u = ((u >> 1) | (cf << (w - 1u))) & mask;
                cf = ncf;
            }
            cpu_write_op_int(cpu, &ops[0], next, u);
            cpu->rflags &= ~(GUEST_RFLAG_CF | GUEST_RFLAG_OF);
            if (cf) cpu->rflags |= GUEST_RFLAG_CF;
            if (cnt == 1u && ((((u >> (w - 1u)) ^ (u >> (w - 2u))) & 1u) != 0)) cpu->rflags |= GUEST_RFLAG_OF;
        }
        return 0;
    }
    case ZYDIS_MNEMONIC_XLAT: {
        uint64_t ea = cpu->gpr[GUEST_RBX] + (cpu->gpr[GUEST_RAX] & 0xFFu);
        uint8_t b = *(const uint8_t *)(uintptr_t)ea;
        cpu->gpr[GUEST_RAX] = (cpu->gpr[GUEST_RAX] & ~UINT64_C(0xFF)) | b;
        return 0;
    }
    case ZYDIS_MNEMONIC_FXSAVE: {
        uint8_t *dst = (uint8_t *)(uintptr_t)cpu_calc_ea(cpu, &ops[0], next);
        memset(dst, 0, 512);
        memcpy(dst + 0, &cpu->fcw, 2);
        memcpy(dst + 2, &cpu->fsw, 2);
        memcpy(dst + 24, &cpu->mxcsr, 4);
        for (int i = 0; i < 16; ++i) memcpy(dst + 160 + i * 16, cpu->ymm[i], 16);
        return 0;
    }
    case ZYDIS_MNEMONIC_FXRSTOR: {
        const uint8_t *src_p = (const uint8_t *)(uintptr_t)cpu_calc_ea(cpu, &ops[0], next);
        memcpy(&cpu->fcw, src_p + 0, 2);
        memcpy(&cpu->fsw, src_p + 2, 2);
        memcpy(&cpu->mxcsr, src_p + 24, 4);
        for (int i = 0; i < 16; ++i) memcpy(cpu->ymm[i], src_p + 160 + i * 16, 16);
        return 0;
    }

    /* ---- MXCSR & AVX state ---- */
    case ZYDIS_MNEMONIC_LDMXCSR:
    case ZYDIS_MNEMONIC_VLDMXCSR:
        cpu->mxcsr = (uint32_t)cpu_read_op_int(cpu, &ops[0], next);
        return 0;
    case ZYDIS_MNEMONIC_STMXCSR:
    case ZYDIS_MNEMONIC_VSTMXCSR:
        cpu_write_op_int(cpu, &ops[0], next, cpu->mxcsr);
        return 0;
    case ZYDIS_MNEMONIC_VZEROUPPER:
        for (int i = 0; i < 16; ++i) memset(cpu->ymm[i] + 16, 0, 16);
        return 0;
    case ZYDIS_MNEMONIC_VZEROALL:
        memset(cpu->ymm, 0, sizeof(cpu->ymm));
        return 0;
    case ZYDIS_MNEMONIC_PREFETCHT0:
    case ZYDIS_MNEMONIC_PREFETCHT1:
    case ZYDIS_MNEMONIC_PREFETCHT2:
    case ZYDIS_MNEMONIC_PREFETCHNTA:
    case ZYDIS_MNEMONIC_PREFETCH:
    case ZYDIS_MNEMONIC_PREFETCHW:
    case ZYDIS_MNEMONIC_EMMS:
    case ZYDIS_MNEMONIC_CLFLUSH:
    case ZYDIS_MNEMONIC_FNINIT:
    case ZYDIS_MNEMONIC_FLDCW:
    case ZYDIS_MNEMONIC_FNSTCW:
        if (in->mnemonic == ZYDIS_MNEMONIC_FLDCW) cpu->fcw = (uint16_t)cpu_read_op_int(cpu, &ops[0], next);
        else if (in->mnemonic == ZYDIS_MNEMONIC_FNSTCW) cpu_write_op_int(cpu, &ops[0], next, cpu->fcw);
        return 0;

    default:
        break;
    }

simd_ops:
    /* ---- SSE / SSE2 / SSSE3 / SSE4.1 / SSE4.2 / AVX ---- */
    switch (in->mnemonic) {
    case ZYDIS_MNEMONIC_MOVAPS: case ZYDIS_MNEMONIC_VMOVAPS:
    case ZYDIS_MNEMONIC_MOVUPS: case ZYDIS_MNEMONIC_VMOVUPS:
    case ZYDIS_MNEMONIC_MOVAPD: case ZYDIS_MNEMONIC_VMOVAPD:
    case ZYDIS_MNEMONIC_MOVUPD: case ZYDIS_MNEMONIC_VMOVUPD:
    case ZYDIS_MNEMONIC_MOVDQA: case ZYDIS_MNEMONIC_VMOVDQA:
    case ZYDIS_MNEMONIC_MOVDQU: case ZYDIS_MNEMONIC_VMOVDQU:
    case ZYDIS_MNEMONIC_MOVNTDQ: case ZYDIS_MNEMONIC_VMOVNTDQ:
    case ZYDIS_MNEMONIC_MOVNTPS: case ZYDIS_MNEMONIC_VMOVNTPS:
    case ZYDIS_MNEMONIC_MOVNTPD: case ZYDIS_MNEMONIC_VMOVNTPD:
    case ZYDIS_MNEMONIC_MOVNTDQA: case ZYDIS_MNEMONIC_VMOVNTDQA:
    case ZYDIS_MNEMONIC_LDDQU:  case ZYDIS_MNEMONIC_VLDDQU: {
        uint8_t v[32];
        cpu_read_op_vec(cpu, &ops[1], next, v);
        cpu_write_op_vec(cpu, &ops[0], next, v, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_MOVD: case ZYDIS_MNEMONIC_VMOVD:
    case ZYDIS_MNEMONIC_MOVQ: case ZYDIS_MNEMONIC_VMOVQ: {
        uint8_t v[32];
        memset(v, 0, sizeof(v));
        size_t sz = (in->mnemonic == ZYDIS_MNEMONIC_MOVD || in->mnemonic == ZYDIS_MNEMONIC_VMOVD) ? 4 : 8;
        if (ops[1].type == ZYDIS_OPERAND_TYPE_REGISTER) {
            unsigned vb = 0; int xi = zydis_reg_to_xmm(ops[1].reg.value, &vb);
            if (xi >= 0) memcpy(v, cpu->ymm[xi], sz);
            else { uint64_t g = cpu_read_gpr_reg(cpu, ops[1].reg.value); memcpy(v, &g, sz); }
        } else {
            uint64_t ea = cpu_calc_ea(cpu, &ops[1], next);
            memcpy(v, (const void *)(uintptr_t)ea, sz);
        }
        if (ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER) {
            unsigned vb = 0; int xi = zydis_reg_to_xmm(ops[0].reg.value, &vb);
            if (xi >= 0) {
                memset(cpu->ymm[xi], 0, 32);
                memcpy(cpu->ymm[xi], v, sz);
            } else {
                uint64_t g = 0; memcpy(&g, v, sz);
                cpu_write_gpr_reg(cpu, ops[0].reg.value, g);
            }
        } else {
            uint64_t ea = cpu_calc_ea(cpu, &ops[0], next);
            memcpy((void *)(uintptr_t)ea, v, sz);
        }
        return 0;
    }
    case ZYDIS_MNEMONIC_MOVSS: case ZYDIS_MNEMONIC_VMOVSS:
    case ZYDIS_MNEMONIC_MOVSD: case ZYDIS_MNEMONIC_VMOVSD: {
        const size_t sz = (in->mnemonic == ZYDIS_MNEMONIC_MOVSS || in->mnemonic == ZYDIS_MNEMONIC_VMOVSS) ? 4 : 8;
        if (is_vex && in->operand_count_visible == 3) {
            uint8_t a[32], b[32];
            cpu_read_op_vec(cpu, &ops[1], next, a);
            cpu_read_op_vec(cpu, &ops[2], next, b);
            memcpy(a, b, sz);
            cpu_write_op_vec(cpu, &ops[0], next, a, 1);
            return 0;
        }
        if (ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY) {
            uint8_t s0[32];
            cpu_read_op_vec(cpu, &ops[1], next, s0);
            uint64_t ea = cpu_calc_ea(cpu, &ops[0], next);
            memcpy((void *)(uintptr_t)ea, s0, sz);
        } else {
            uint8_t d0[32], s0[32];
            if (ops[1].type == ZYDIS_OPERAND_TYPE_MEMORY) {
                memset(d0, 0, sizeof(d0));
                uint64_t ea = cpu_calc_ea(cpu, &ops[1], next);
                memcpy(d0, (const void *)(uintptr_t)ea, sz);
            } else {
                cpu_read_op_vec(cpu, &ops[0], next, d0);
                cpu_read_op_vec(cpu, &ops[1], next, s0);
                memcpy(d0, s0, sz);
            }
            cpu_write_op_vec(cpu, &ops[0], next, d0, is_vex);
        }
        return 0;
    }
    case ZYDIS_MNEMONIC_PXOR:  case ZYDIS_MNEMONIC_VPXOR:
    case ZYDIS_MNEMONIC_XORPS: case ZYDIS_MNEMONIC_VXORPS:
    case ZYDIS_MNEMONIC_XORPD: case ZYDIS_MNEMONIC_VXORPD:
    case ZYDIS_MNEMONIC_POR:   case ZYDIS_MNEMONIC_VPOR:
    case ZYDIS_MNEMONIC_ORPS:  case ZYDIS_MNEMONIC_VORPS:
    case ZYDIS_MNEMONIC_ORPD:  case ZYDIS_MNEMONIC_VORPD:
    case ZYDIS_MNEMONIC_PAND:  case ZYDIS_MNEMONIC_VPAND:
    case ZYDIS_MNEMONIC_ANDPS: case ZYDIS_MNEMONIC_VANDPS:
    case ZYDIS_MNEMONIC_ANDPD: case ZYDIS_MNEMONIC_VANDPD:
    case ZYDIS_MNEMONIC_PANDN: case ZYDIS_MNEMONIC_VPANDN:
    case ZYDIS_MNEMONIC_ANDNPS: case ZYDIS_MNEMONIC_VANDNPS:
    case ZYDIS_MNEMONIC_ANDNPD: case ZYDIS_MNEMONIC_VANDNPD: {
        uint8_t a[32], b[32], r[32];
        const ZydisDecodedOperand *op1 = is_vex ? &ops[1] : &ops[0];
        const ZydisDecodedOperand *op2 = is_vex ? &ops[2] : &ops[1];
        cpu_read_op_vec(cpu, op1, next, a);
        cpu_read_op_vec(cpu, op2, next, b);
        size_t n = (ops[0].size == 256) ? 32 : 16;
        memset(r, 0, 32);
        for (size_t i = 0; i < n; ++i) {
            switch (in->mnemonic) {
            case ZYDIS_MNEMONIC_PXOR: case ZYDIS_MNEMONIC_VPXOR:
            case ZYDIS_MNEMONIC_XORPS: case ZYDIS_MNEMONIC_VXORPS:
            case ZYDIS_MNEMONIC_XORPD: case ZYDIS_MNEMONIC_VXORPD:
                r[i] = a[i] ^ b[i]; break;
            case ZYDIS_MNEMONIC_POR: case ZYDIS_MNEMONIC_VPOR:
            case ZYDIS_MNEMONIC_ORPS: case ZYDIS_MNEMONIC_VORPS:
            case ZYDIS_MNEMONIC_ORPD: case ZYDIS_MNEMONIC_VORPD:
                r[i] = a[i] | b[i]; break;
            case ZYDIS_MNEMONIC_PAND: case ZYDIS_MNEMONIC_VPAND:
            case ZYDIS_MNEMONIC_ANDPS: case ZYDIS_MNEMONIC_VANDPS:
            case ZYDIS_MNEMONIC_ANDPD: case ZYDIS_MNEMONIC_VANDPD:
                r[i] = a[i] & b[i]; break;
            default:
                r[i] = (uint8_t)(~a[i]) & b[i]; break;
            }
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }
    /* Scalar & packed f32/f64 arithmetic */
    case ZYDIS_MNEMONIC_ADDSS: case ZYDIS_MNEMONIC_VADDSS:
    case ZYDIS_MNEMONIC_SUBSS: case ZYDIS_MNEMONIC_VSUBSS:
    case ZYDIS_MNEMONIC_MULSS: case ZYDIS_MNEMONIC_VMULSS:
    case ZYDIS_MNEMONIC_DIVSS: case ZYDIS_MNEMONIC_VDIVSS:
    case ZYDIS_MNEMONIC_MINSS: case ZYDIS_MNEMONIC_VMINSS:
    case ZYDIS_MNEMONIC_MAXSS: case ZYDIS_MNEMONIC_VMAXSS:
    case ZYDIS_MNEMONIC_SQRTSS: case ZYDIS_MNEMONIC_VSQRTSS:
    case ZYDIS_MNEMONIC_RCPSS: case ZYDIS_MNEMONIC_VRCPSS:
    case ZYDIS_MNEMONIC_RSQRTSS: case ZYDIS_MNEMONIC_VRSQRTSS: {
        uint8_t a[32], b[32];
        const ZydisDecodedOperand *op1 = is_vex ? &ops[1] : &ops[0];
        const ZydisDecodedOperand *op2 = is_vex ? &ops[2] : &ops[1];
        cpu_read_op_vec(cpu, op1, next, a);
        cpu_read_op_vec(cpu, op2, next, b);
        float fa, fb, fr = 0.0f;
        memcpy(&fa, a, 4); memcpy(&fb, b, 4);
        switch (in->mnemonic) {
        case ZYDIS_MNEMONIC_ADDSS: case ZYDIS_MNEMONIC_VADDSS: fr = fa + fb; break;
        case ZYDIS_MNEMONIC_SUBSS: case ZYDIS_MNEMONIC_VSUBSS: fr = fa - fb; break;
        case ZYDIS_MNEMONIC_MULSS: case ZYDIS_MNEMONIC_VMULSS: fr = fa * fb; break;
        case ZYDIS_MNEMONIC_DIVSS: case ZYDIS_MNEMONIC_VDIVSS: fr = fa / fb; break;
        case ZYDIS_MNEMONIC_MINSS: case ZYDIS_MNEMONIC_VMINSS: fr = (fa < fb) ? fa : fb; break;
        case ZYDIS_MNEMONIC_MAXSS: case ZYDIS_MNEMONIC_VMAXSS: fr = (fa > fb) ? fa : fb; break;
        case ZYDIS_MNEMONIC_SQRTSS: case ZYDIS_MNEMONIC_VSQRTSS: fr = sqrtf(fb); break;
        case ZYDIS_MNEMONIC_RCPSS: case ZYDIS_MNEMONIC_VRCPSS: fr = 1.0f / fb; break;
        case ZYDIS_MNEMONIC_RSQRTSS: case ZYDIS_MNEMONIC_VRSQRTSS: fr = 1.0f / sqrtf(fb); break;
        default: break;
        }
        memcpy(a, &fr, 4);
        cpu_write_op_vec(cpu, &ops[0], next, a, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_ADDSD: case ZYDIS_MNEMONIC_VADDSD:
    case ZYDIS_MNEMONIC_SUBSD: case ZYDIS_MNEMONIC_VSUBSD:
    case ZYDIS_MNEMONIC_MULSD: case ZYDIS_MNEMONIC_VMULSD:
    case ZYDIS_MNEMONIC_DIVSD: case ZYDIS_MNEMONIC_VDIVSD:
    case ZYDIS_MNEMONIC_MINSD: case ZYDIS_MNEMONIC_VMINSD:
    case ZYDIS_MNEMONIC_MAXSD: case ZYDIS_MNEMONIC_VMAXSD:
    case ZYDIS_MNEMONIC_SQRTSD: case ZYDIS_MNEMONIC_VSQRTSD: {
        uint8_t a[32], b[32];
        const ZydisDecodedOperand *op1 = is_vex ? &ops[1] : &ops[0];
        const ZydisDecodedOperand *op2 = is_vex ? &ops[2] : &ops[1];
        cpu_read_op_vec(cpu, op1, next, a);
        cpu_read_op_vec(cpu, op2, next, b);
        double da, db, dr = 0.0;
        memcpy(&da, a, 8); memcpy(&db, b, 8);
        switch (in->mnemonic) {
        case ZYDIS_MNEMONIC_ADDSD: case ZYDIS_MNEMONIC_VADDSD: dr = da + db; break;
        case ZYDIS_MNEMONIC_SUBSD: case ZYDIS_MNEMONIC_VSUBSD: dr = da - db; break;
        case ZYDIS_MNEMONIC_MULSD: case ZYDIS_MNEMONIC_VMULSD: dr = da * db; break;
        case ZYDIS_MNEMONIC_DIVSD: case ZYDIS_MNEMONIC_VDIVSD: dr = da / db; break;
        case ZYDIS_MNEMONIC_MINSD: case ZYDIS_MNEMONIC_VMINSD: dr = (da < db) ? da : db; break;
        case ZYDIS_MNEMONIC_MAXSD: case ZYDIS_MNEMONIC_VMAXSD: dr = (da > db) ? da : db; break;
        case ZYDIS_MNEMONIC_SQRTSD: case ZYDIS_MNEMONIC_VSQRTSD: dr = sqrt(db); break;
        default: break;
        }
        memcpy(a, &dr, 8);
        cpu_write_op_vec(cpu, &ops[0], next, a, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_ADDPS: case ZYDIS_MNEMONIC_VADDPS:
    case ZYDIS_MNEMONIC_SUBPS: case ZYDIS_MNEMONIC_VSUBPS:
    case ZYDIS_MNEMONIC_MULPS: case ZYDIS_MNEMONIC_VMULPS:
    case ZYDIS_MNEMONIC_DIVPS: case ZYDIS_MNEMONIC_VDIVPS:
    case ZYDIS_MNEMONIC_MINPS: case ZYDIS_MNEMONIC_VMINPS:
    case ZYDIS_MNEMONIC_MAXPS: case ZYDIS_MNEMONIC_VMAXPS:
    case ZYDIS_MNEMONIC_SQRTPS: case ZYDIS_MNEMONIC_VSQRTPS:
    case ZYDIS_MNEMONIC_RCPPS: case ZYDIS_MNEMONIC_VRCPPS:
    case ZYDIS_MNEMONIC_RSQRTPS: case ZYDIS_MNEMONIC_VRSQRTPS: {
        int unary = (in->mnemonic == ZYDIS_MNEMONIC_SQRTPS || in->mnemonic == ZYDIS_MNEMONIC_VSQRTPS ||
                     in->mnemonic == ZYDIS_MNEMONIC_RCPPS  || in->mnemonic == ZYDIS_MNEMONIC_VRCPPS ||
                     in->mnemonic == ZYDIS_MNEMONIC_RSQRTPS || in->mnemonic == ZYDIS_MNEMONIC_VRSQRTPS);
        uint8_t a[32], b[32], r[32];
        memset(r, 0, 32);
        if (unary) {
            cpu_read_op_vec(cpu, &ops[1], next, b);
        } else {
            cpu_read_op_vec(cpu, is_vex ? &ops[1] : &ops[0], next, a);
            cpu_read_op_vec(cpu, is_vex ? &ops[2] : &ops[1], next, b);
        }
        size_t lanes = (ops[0].size == 256) ? 8 : 4;
        for (size_t i = 0; i < lanes; ++i) {
            float fa = 0, fb = 0, fr = 0;
            if (!unary) memcpy(&fa, a + i * 4, 4);
            memcpy(&fb, b + i * 4, 4);
            switch (in->mnemonic) {
            case ZYDIS_MNEMONIC_ADDPS: case ZYDIS_MNEMONIC_VADDPS: fr = fa + fb; break;
            case ZYDIS_MNEMONIC_SUBPS: case ZYDIS_MNEMONIC_VSUBPS: fr = fa - fb; break;
            case ZYDIS_MNEMONIC_MULPS: case ZYDIS_MNEMONIC_VMULPS: fr = fa * fb; break;
            case ZYDIS_MNEMONIC_DIVPS: case ZYDIS_MNEMONIC_VDIVPS: fr = fa / fb; break;
            case ZYDIS_MNEMONIC_MINPS: case ZYDIS_MNEMONIC_VMINPS: fr = (fa < fb) ? fa : fb; break;
            case ZYDIS_MNEMONIC_MAXPS: case ZYDIS_MNEMONIC_VMAXPS: fr = (fa > fb) ? fa : fb; break;
            case ZYDIS_MNEMONIC_SQRTPS: case ZYDIS_MNEMONIC_VSQRTPS: fr = sqrtf(fb); break;
            case ZYDIS_MNEMONIC_RCPPS: case ZYDIS_MNEMONIC_VRCPPS: fr = 1.0f / fb; break;
            case ZYDIS_MNEMONIC_RSQRTPS: case ZYDIS_MNEMONIC_VRSQRTPS: fr = 1.0f / sqrtf(fb); break;
            default: break;
            }
            memcpy(r + i * 4, &fr, 4);
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_ADDPD: case ZYDIS_MNEMONIC_VADDPD:
    case ZYDIS_MNEMONIC_SUBPD: case ZYDIS_MNEMONIC_VSUBPD:
    case ZYDIS_MNEMONIC_MULPD: case ZYDIS_MNEMONIC_VMULPD:
    case ZYDIS_MNEMONIC_DIVPD: case ZYDIS_MNEMONIC_VDIVPD:
    case ZYDIS_MNEMONIC_MINPD: case ZYDIS_MNEMONIC_VMINPD:
    case ZYDIS_MNEMONIC_MAXPD: case ZYDIS_MNEMONIC_VMAXPD:
    case ZYDIS_MNEMONIC_SQRTPD: case ZYDIS_MNEMONIC_VSQRTPD: {
        int unary = (in->mnemonic == ZYDIS_MNEMONIC_SQRTPD || in->mnemonic == ZYDIS_MNEMONIC_VSQRTPD);
        uint8_t a[32], b[32], r[32];
        memset(r, 0, 32);
        if (unary) {
            cpu_read_op_vec(cpu, &ops[1], next, b);
        } else {
            cpu_read_op_vec(cpu, is_vex ? &ops[1] : &ops[0], next, a);
            cpu_read_op_vec(cpu, is_vex ? &ops[2] : &ops[1], next, b);
        }
        size_t lanes = (ops[0].size == 256) ? 4 : 2;
        for (size_t i = 0; i < lanes; ++i) {
            double da = 0, db = 0, dr = 0;
            if (!unary) memcpy(&da, a + i * 8, 8);
            memcpy(&db, b + i * 8, 8);
            switch (in->mnemonic) {
            case ZYDIS_MNEMONIC_ADDPD: case ZYDIS_MNEMONIC_VADDPD: dr = da + db; break;
            case ZYDIS_MNEMONIC_SUBPD: case ZYDIS_MNEMONIC_VSUBPD: dr = da - db; break;
            case ZYDIS_MNEMONIC_MULPD: case ZYDIS_MNEMONIC_VMULPD: dr = da * db; break;
            case ZYDIS_MNEMONIC_DIVPD: case ZYDIS_MNEMONIC_VDIVPD: dr = da / db; break;
            case ZYDIS_MNEMONIC_MINPD: case ZYDIS_MNEMONIC_VMINPD: dr = (da < db) ? da : db; break;
            case ZYDIS_MNEMONIC_MAXPD: case ZYDIS_MNEMONIC_VMAXPD: dr = (da > db) ? da : db; break;
            case ZYDIS_MNEMONIC_SQRTPD: case ZYDIS_MNEMONIC_VSQRTPD: dr = sqrt(db); break;
            default: break;
            }
            memcpy(r + i * 8, &dr, 8);
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_UCOMISS: case ZYDIS_MNEMONIC_VUCOMISS:
    case ZYDIS_MNEMONIC_COMISS:  case ZYDIS_MNEMONIC_VCOMISS: {
        uint8_t a[32], b[32];
        cpu_read_op_vec(cpu, &ops[0], next, a);
        cpu_read_op_vec(cpu, &ops[1], next, b);
        float fa, fb; memcpy(&fa, a, 4); memcpy(&fb, b, 4);
        set_fp_compare_flags(cpu, (double)fa, (double)fb);
        return 0;
    }
    case ZYDIS_MNEMONIC_UCOMISD: case ZYDIS_MNEMONIC_VUCOMISD:
    case ZYDIS_MNEMONIC_COMISD:  case ZYDIS_MNEMONIC_VCOMISD: {
        uint8_t a[32], b[32];
        cpu_read_op_vec(cpu, &ops[0], next, a);
        cpu_read_op_vec(cpu, &ops[1], next, b);
        double da, db; memcpy(&da, a, 8); memcpy(&db, b, 8);
        set_fp_compare_flags(cpu, da, db);
        return 0;
    }
    case ZYDIS_MNEMONIC_CMPSS: case ZYDIS_MNEMONIC_VCMPSS:
    case ZYDIS_MNEMONIC_CMPPS: case ZYDIS_MNEMONIC_VCMPPS: {
        uint8_t a[32], b[32];
        const ZydisDecodedOperand *op1 = is_vex ? &ops[1] : &ops[0];
        const ZydisDecodedOperand *op2 = is_vex ? &ops[2] : &ops[1];
        const ZydisDecodedOperand *op3 = is_vex ? &ops[3] : &ops[2];
        cpu_read_op_vec(cpu, op1, next, a);
        cpu_read_op_vec(cpu, op2, next, b);
        uint8_t imm = (uint8_t)op3->imm.value.u;
        size_t lanes = (in->mnemonic == ZYDIS_MNEMONIC_CMPSS || in->mnemonic == ZYDIS_MNEMONIC_VCMPSS) ? 1
                     : ((ops[0].size == 256) ? 8 : 4);
        for (size_t i = 0; i < lanes; ++i) {
            float fa, fb; memcpy(&fa, a + i * 4, 4); memcpy(&fb, b + i * 4, 4);
            uint32_t m = fp_pred((double)fa, (double)fb, imm) ? 0xFFFFFFFFu : 0u;
            memcpy(a + i * 4, &m, 4);
        }
        cpu_write_op_vec(cpu, &ops[0], next, a, is_vex);
        return 0;
    }
    /* Scalar conversions */
    case ZYDIS_MNEMONIC_CVTSI2SS: case ZYDIS_MNEMONIC_VCVTSI2SS: {
        uint8_t d[32];
        const ZydisDecodedOperand *src_op = is_vex ? &ops[2] : &ops[1];
        cpu_read_op_vec(cpu, is_vex ? &ops[1] : &ops[0], next, d);
        int64_t iv = (src_op->size == 64) ? (int64_t)cpu_read_op_int(cpu, src_op, next)
                                          : (int64_t)(int32_t)cpu_read_op_int(cpu, src_op, next);
        float f = (float)iv;
        memcpy(d, &f, 4);
        cpu_write_op_vec(cpu, &ops[0], next, d, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_CVTSI2SD: case ZYDIS_MNEMONIC_VCVTSI2SD: {
        uint8_t d[32];
        const ZydisDecodedOperand *src_op = is_vex ? &ops[2] : &ops[1];
        cpu_read_op_vec(cpu, is_vex ? &ops[1] : &ops[0], next, d);
        int64_t iv = (src_op->size == 64) ? (int64_t)cpu_read_op_int(cpu, src_op, next)
                                          : (int64_t)(int32_t)cpu_read_op_int(cpu, src_op, next);
        double dv = (double)iv;
        memcpy(d, &dv, 8);
        cpu_write_op_vec(cpu, &ops[0], next, d, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_CVTTSS2SI: case ZYDIS_MNEMONIC_VCVTTSS2SI:
    case ZYDIS_MNEMONIC_CVTSS2SI:  case ZYDIS_MNEMONIC_VCVTSS2SI: {
        uint8_t s0[32];
        cpu_read_op_vec(cpu, &ops[1], next, s0);
        float f; memcpy(&f, s0, 4);
        int64_t iv = (in->mnemonic == ZYDIS_MNEMONIC_CVTTSS2SI || in->mnemonic == ZYDIS_MNEMONIC_VCVTTSS2SI)
            ? (int64_t)f : (int64_t)lrintf(f);
        cpu_write_op_int(cpu, &ops[0], next, (uint64_t)iv);
        return 0;
    }
    case ZYDIS_MNEMONIC_CVTTSD2SI: case ZYDIS_MNEMONIC_VCVTTSD2SI:
    case ZYDIS_MNEMONIC_CVTSD2SI:  case ZYDIS_MNEMONIC_VCVTSD2SI: {
        uint8_t s0[32];
        cpu_read_op_vec(cpu, &ops[1], next, s0);
        double dv; memcpy(&dv, s0, 8);
        int64_t iv = (in->mnemonic == ZYDIS_MNEMONIC_CVTTSD2SI || in->mnemonic == ZYDIS_MNEMONIC_VCVTTSD2SI)
            ? (int64_t)dv : (int64_t)llrint(dv);
        cpu_write_op_int(cpu, &ops[0], next, (uint64_t)iv);
        return 0;
    }
    case ZYDIS_MNEMONIC_CVTSS2SD: case ZYDIS_MNEMONIC_VCVTSS2SD: {
        uint8_t d[32], s0[32];
        cpu_read_op_vec(cpu, is_vex ? &ops[1] : &ops[0], next, d);
        cpu_read_op_vec(cpu, is_vex ? &ops[2] : &ops[1], next, s0);
        float f; memcpy(&f, s0, 4);
        double dv = (double)f;
        memcpy(d, &dv, 8);
        cpu_write_op_vec(cpu, &ops[0], next, d, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_CVTSD2SS: case ZYDIS_MNEMONIC_VCVTSD2SS: {
        uint8_t d[32], s0[32];
        cpu_read_op_vec(cpu, is_vex ? &ops[1] : &ops[0], next, d);
        cpu_read_op_vec(cpu, is_vex ? &ops[2] : &ops[1], next, s0);
        double dv; memcpy(&dv, s0, 8);
        float f = (float)dv;
        memcpy(d, &f, 4);
        cpu_write_op_vec(cpu, &ops[0], next, d, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_PMOVMSKB: case ZYDIS_MNEMONIC_VPMOVMSKB: {
        uint8_t s0[32];
        cpu_read_op_vec(cpu, &ops[1], next, s0);
        size_t n = (ops[1].size == 256) ? 32 : 16;
        uint32_t m = 0;
        for (size_t i = 0; i < n; ++i) if (s0[i] & 0x80u) m |= (1u << i);
        cpu_write_op_int(cpu, &ops[0], next, m);
        return 0;
    }
    case ZYDIS_MNEMONIC_MOVMSKPS: case ZYDIS_MNEMONIC_VMOVMSKPS: {
        uint8_t s0[32];
        cpu_read_op_vec(cpu, &ops[1], next, s0);
        size_t n = (ops[1].size == 256) ? 8 : 4;
        uint32_t m = 0;
        for (size_t i = 0; i < n; ++i) if (s0[i * 4 + 3] & 0x80u) m |= (1u << i);
        cpu_write_op_int(cpu, &ops[0], next, m);
        return 0;
    }
    case ZYDIS_MNEMONIC_PCMPEQB: case ZYDIS_MNEMONIC_VPCMPEQB:
    case ZYDIS_MNEMONIC_PCMPEQD: case ZYDIS_MNEMONIC_VPCMPEQD:
    case ZYDIS_MNEMONIC_PCMPEQW: case ZYDIS_MNEMONIC_VPCMPEQW:
    case ZYDIS_MNEMONIC_PCMPEQQ: case ZYDIS_MNEMONIC_VPCMPEQQ:
    case ZYDIS_MNEMONIC_PADDB:   case ZYDIS_MNEMONIC_VPADDB:
    case ZYDIS_MNEMONIC_PADDW:   case ZYDIS_MNEMONIC_VPADDW:
    case ZYDIS_MNEMONIC_PADDD:   case ZYDIS_MNEMONIC_VPADDD:
    case ZYDIS_MNEMONIC_PADDQ:   case ZYDIS_MNEMONIC_VPADDQ:
    case ZYDIS_MNEMONIC_PSUBB:   case ZYDIS_MNEMONIC_VPSUBB:
    case ZYDIS_MNEMONIC_PSUBW:   case ZYDIS_MNEMONIC_VPSUBW:
    case ZYDIS_MNEMONIC_PSUBD:   case ZYDIS_MNEMONIC_VPSUBD:
    case ZYDIS_MNEMONIC_PSUBQ:   case ZYDIS_MNEMONIC_VPSUBQ: {
        uint8_t a[32], b[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, is_vex ? &ops[1] : &ops[0], next, a);
        cpu_read_op_vec(cpu, is_vex ? &ops[2] : &ops[1], next, b);
        size_t bytes = (ops[0].size == 256) ? 32 : 16;
        if (in->mnemonic == ZYDIS_MNEMONIC_PCMPEQB || in->mnemonic == ZYDIS_MNEMONIC_VPCMPEQB) {
            for (size_t i = 0; i < bytes; ++i) r[i] = (a[i] == b[i]) ? 0xFFu : 0u;
        } else if (in->mnemonic == ZYDIS_MNEMONIC_PCMPEQD || in->mnemonic == ZYDIS_MNEMONIC_VPCMPEQD) {
            for (size_t i = 0; i < bytes; i += 4) {
                uint32_t x, y; memcpy(&x, a + i, 4); memcpy(&y, b + i, 4);
                uint32_t v = (x == y) ? 0xFFFFFFFFu : 0u;
                memcpy(r + i, &v, 4);
            }
        } else if (in->mnemonic == ZYDIS_MNEMONIC_PCMPEQW || in->mnemonic == ZYDIS_MNEMONIC_VPCMPEQW) {
            for (size_t i = 0; i < bytes; i += 2) {
                uint16_t x, y; memcpy(&x, a + i, 2); memcpy(&y, b + i, 2);
                uint16_t v = (x == y) ? 0xFFFFu : 0u;
                memcpy(r + i, &v, 2);
            }
        } else if (in->mnemonic == ZYDIS_MNEMONIC_PCMPEQQ || in->mnemonic == ZYDIS_MNEMONIC_VPCMPEQQ) {
            for (size_t i = 0; i < bytes; i += 8) {
                uint64_t x, y; memcpy(&x, a + i, 8); memcpy(&y, b + i, 8);
                uint64_t v = (x == y) ? ~UINT64_C(0) : 0u;
                memcpy(r + i, &v, 8);
            }
        } else if (in->mnemonic == ZYDIS_MNEMONIC_PADDW || in->mnemonic == ZYDIS_MNEMONIC_VPADDW ||
                   in->mnemonic == ZYDIS_MNEMONIC_PSUBW || in->mnemonic == ZYDIS_MNEMONIC_VPSUBW) {
            int sub = (in->mnemonic == ZYDIS_MNEMONIC_PSUBW || in->mnemonic == ZYDIS_MNEMONIC_VPSUBW);
            for (size_t i = 0; i < bytes; i += 2) {
                uint16_t x, y; memcpy(&x, a + i, 2); memcpy(&y, b + i, 2);
                uint16_t v = sub ? (uint16_t)(x - y) : (uint16_t)(x + y);
                memcpy(r + i, &v, 2);
            }
        } else if (in->mnemonic == ZYDIS_MNEMONIC_PADDB || in->mnemonic == ZYDIS_MNEMONIC_VPADDB) {
            for (size_t i = 0; i < bytes; ++i) r[i] = (uint8_t)(a[i] + b[i]);
        } else if (in->mnemonic == ZYDIS_MNEMONIC_PSUBB || in->mnemonic == ZYDIS_MNEMONIC_VPSUBB) {
            for (size_t i = 0; i < bytes; ++i) r[i] = (uint8_t)(a[i] - b[i]);
        } else if (in->mnemonic == ZYDIS_MNEMONIC_PADDD || in->mnemonic == ZYDIS_MNEMONIC_VPADDD ||
                   in->mnemonic == ZYDIS_MNEMONIC_PSUBD || in->mnemonic == ZYDIS_MNEMONIC_VPSUBD) {
            int sub = (in->mnemonic == ZYDIS_MNEMONIC_PSUBD || in->mnemonic == ZYDIS_MNEMONIC_VPSUBD);
            for (size_t i = 0; i < bytes; i += 4) {
                uint32_t x, y; memcpy(&x, a + i, 4); memcpy(&y, b + i, 4);
                uint32_t v = sub ? (x - y) : (x + y);
                memcpy(r + i, &v, 4);
            }
        } else {
            int sub = (in->mnemonic == ZYDIS_MNEMONIC_PSUBQ || in->mnemonic == ZYDIS_MNEMONIC_VPSUBQ);
            for (size_t i = 0; i < bytes; i += 8) {
                uint64_t x, y; memcpy(&x, a + i, 8); memcpy(&y, b + i, 8);
                uint64_t v = sub ? (x - y) : (x + y);
                memcpy(r + i, &v, 8);
            }
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_PSHUFD: case ZYDIS_MNEMONIC_VPSHUFD: {
        uint8_t s0[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, &ops[1], next, s0);
        uint8_t imm = (uint8_t)ops[2].imm.value.u;
        size_t lanes128 = (ops[0].size == 256) ? 2 : 1;
        for (size_t l = 0; l < lanes128; ++l) {
            for (size_t i = 0; i < 4; ++i) {
                unsigned sel = (imm >> (i * 2)) & 3u;
                memcpy(r + l * 16 + i * 4, s0 + l * 16 + sel * 4, 4);
            }
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_SHUFPS: case ZYDIS_MNEMONIC_VSHUFPS: {
        uint8_t a[32], b[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, is_vex ? &ops[1] : &ops[0], next, a);
        cpu_read_op_vec(cpu, is_vex ? &ops[2] : &ops[1], next, b);
        uint8_t imm = (uint8_t)(is_vex ? ops[3].imm.value.u : ops[2].imm.value.u);
        size_t lanes128 = (ops[0].size == 256) ? 2 : 1;
        for (size_t l = 0; l < lanes128; ++l) {
            memcpy(r + l * 16 + 0,  a + l * 16 + ((imm >> 0) & 3u) * 4, 4);
            memcpy(r + l * 16 + 4,  a + l * 16 + ((imm >> 2) & 3u) * 4, 4);
            memcpy(r + l * 16 + 8,  b + l * 16 + ((imm >> 4) & 3u) * 4, 4);
            memcpy(r + l * 16 + 12, b + l * 16 + ((imm >> 6) & 3u) * 4, 4);
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_UNPCKLPS: case ZYDIS_MNEMONIC_VUNPCKLPS:
    case ZYDIS_MNEMONIC_UNPCKHPS: case ZYDIS_MNEMONIC_VUNPCKHPS:
    case ZYDIS_MNEMONIC_PUNPCKLDQ: case ZYDIS_MNEMONIC_VPUNPCKLDQ:
    case ZYDIS_MNEMONIC_PUNPCKHDQ: case ZYDIS_MNEMONIC_VPUNPCKHDQ: {
        uint8_t a[32], b[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, is_vex ? &ops[1] : &ops[0], next, a);
        cpu_read_op_vec(cpu, is_vex ? &ops[2] : &ops[1], next, b);
        int hi = (in->mnemonic == ZYDIS_MNEMONIC_UNPCKHPS || in->mnemonic == ZYDIS_MNEMONIC_VUNPCKHPS ||
                  in->mnemonic == ZYDIS_MNEMONIC_PUNPCKHDQ || in->mnemonic == ZYDIS_MNEMONIC_VPUNPCKHDQ);
        size_t base = hi ? 8 : 0;
        size_t lanes128 = (ops[0].size == 256) ? 2 : 1;
        for (size_t l = 0; l < lanes128; ++l) {
            memcpy(r + l * 16 + 0,  a + l * 16 + base + 0, 4);
            memcpy(r + l * 16 + 4,  b + l * 16 + base + 0, 4);
            memcpy(r + l * 16 + 8,  a + l * 16 + base + 4, 4);
            memcpy(r + l * 16 + 12, b + l * 16 + base + 4, 4);
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_PUNPCKLQDQ: case ZYDIS_MNEMONIC_VPUNPCKLQDQ:
    case ZYDIS_MNEMONIC_PUNPCKHQDQ: case ZYDIS_MNEMONIC_VPUNPCKHQDQ:
    case ZYDIS_MNEMONIC_UNPCKLPD: case ZYDIS_MNEMONIC_VUNPCKLPD:
    case ZYDIS_MNEMONIC_UNPCKHPD: case ZYDIS_MNEMONIC_VUNPCKHPD:
    case ZYDIS_MNEMONIC_MOVLHPS: case ZYDIS_MNEMONIC_VMOVLHPS:
    case ZYDIS_MNEMONIC_MOVHLPS: case ZYDIS_MNEMONIC_VMOVHLPS: {
        uint8_t a[32], b[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, is_vex ? &ops[1] : &ops[0], next, a);
        cpu_read_op_vec(cpu, is_vex ? &ops[2] : &ops[1], next, b);
        size_t lanes128 = (ops[0].size == 256) ? 2 : 1;
        for (size_t l = 0; l < lanes128; ++l) {
            if (in->mnemonic == ZYDIS_MNEMONIC_MOVHLPS || in->mnemonic == ZYDIS_MNEMONIC_VMOVHLPS) {
                memcpy(r + l * 16 + 0, b + l * 16 + 8, 8);
                memcpy(r + l * 16 + 8, a + l * 16 + 8, 8);
            } else if (in->mnemonic == ZYDIS_MNEMONIC_PUNPCKHQDQ || in->mnemonic == ZYDIS_MNEMONIC_VPUNPCKHQDQ ||
                       in->mnemonic == ZYDIS_MNEMONIC_UNPCKHPD || in->mnemonic == ZYDIS_MNEMONIC_VUNPCKHPD) {
                memcpy(r + l * 16 + 0, a + l * 16 + 8, 8);
                memcpy(r + l * 16 + 8, b + l * 16 + 8, 8);
            } else {
                memcpy(r + l * 16 + 0, a + l * 16 + 0, 8);
                memcpy(r + l * 16 + 8, b + l * 16 + 0, 8);
            }
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_VBROADCASTSS: {
        uint8_t s0[32], r[32];
        cpu_read_op_vec(cpu, &ops[1], next, s0);
        size_t lanes = (ops[0].size == 256) ? 8 : 4;
        memset(r, 0, 32);
        for (size_t i = 0; i < lanes; ++i) memcpy(r + i * 4, s0, 4);
        cpu_write_op_vec(cpu, &ops[0], next, r, 1);
        return 0;
    }
    case ZYDIS_MNEMONIC_VBROADCASTSD: {
        uint8_t s0[32], r[32];
        cpu_read_op_vec(cpu, &ops[1], next, s0);
        size_t lanes = (ops[0].size == 256) ? 4 : 2;
        memset(r, 0, 32);
        for (size_t i = 0; i < lanes; ++i) memcpy(r + i * 8, s0, 8);
        cpu_write_op_vec(cpu, &ops[0], next, r, 1);
        return 0;
    }
    case ZYDIS_MNEMONIC_VBROADCASTF128: {
        uint8_t s0[32], r[32];
        cpu_read_op_vec(cpu, &ops[1], next, s0);
        memcpy(r + 0, s0, 16);
        memcpy(r + 16, s0, 16);
        cpu_write_op_vec(cpu, &ops[0], next, r, 1);
        return 0;
    }
    case ZYDIS_MNEMONIC_VPBROADCASTB: case ZYDIS_MNEMONIC_VPBROADCASTW:
    case ZYDIS_MNEMONIC_VPBROADCASTD: case ZYDIS_MNEMONIC_VPBROADCASTQ: {
        uint8_t s0[32], r[32];
        cpu_read_op_vec(cpu, &ops[1], next, s0);
        size_t es = (in->mnemonic == ZYDIS_MNEMONIC_VPBROADCASTB) ? 1 :
                    (in->mnemonic == ZYDIS_MNEMONIC_VPBROADCASTW) ? 2 :
                    (in->mnemonic == ZYDIS_MNEMONIC_VPBROADCASTD) ? 4 : 8;
        size_t bytes = (ops[0].size == 256) ? 32 : 16;
        memset(r, 0, 32);
        for (size_t i = 0; i < bytes; i += es) memcpy(r + i, s0, es);
        cpu_write_op_vec(cpu, &ops[0], next, r, 1);
        return 0;
    }

    /* ---- Permute / Shuffle / Unpack / Align / Insert / Extract / Duplicate ---- */
    case ZYDIS_MNEMONIC_PSHUFB: case ZYDIS_MNEMONIC_VPSHUFB: {
        uint8_t a[32], b[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, is_vex ? &ops[1] : &ops[0], next, a);
        cpu_read_op_vec(cpu, is_vex ? &ops[2] : &ops[1], next, b);
        size_t lanes128 = (ops[0].size == 256) ? 2 : 1;
        for (size_t l = 0; l < lanes128; ++l) {
            for (size_t i = 0; i < 16; ++i) {
                uint8_t ctrl = b[l * 16 + i];
                r[l * 16 + i] = (ctrl & 0x80u) ? 0u : a[l * 16 + (ctrl & 0x0Fu)];
            }
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_VPERMILPS: {
        uint8_t a[32], b[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, &ops[1], next, a);
        size_t lanes128 = (ops[0].size == 256) ? 2 : 1;
        if (ops[2].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
            uint8_t imm = (uint8_t)ops[2].imm.value.u;
            for (size_t l = 0; l < lanes128; ++l) {
                for (size_t i = 0; i < 4; ++i) {
                    unsigned sel = (imm >> (i * 2)) & 3u;
                    memcpy(r + l * 16 + i * 4, a + l * 16 + sel * 4, 4);
                }
            }
        } else {
            cpu_read_op_vec(cpu, &ops[2], next, b);
            for (size_t l = 0; l < lanes128; ++l) {
                for (size_t i = 0; i < 4; ++i) {
                    uint32_t c; memcpy(&c, b + l * 16 + i * 4, 4);
                    unsigned sel = c & 3u;
                    memcpy(r + l * 16 + i * 4, a + l * 16 + sel * 4, 4);
                }
            }
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, 1);
        return 0;
    }
    case ZYDIS_MNEMONIC_VPERMILPD: {
        uint8_t a[32], b[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, &ops[1], next, a);
        size_t lanes128 = (ops[0].size == 256) ? 2 : 1;
        if (ops[2].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
            uint8_t imm = (uint8_t)ops[2].imm.value.u;
            for (size_t l = 0; l < lanes128; ++l) {
                for (size_t i = 0; i < 2; ++i) {
                    unsigned sel = (imm >> (l * 2 + i)) & 1u;
                    memcpy(r + l * 16 + i * 8, a + l * 16 + sel * 8, 8);
                }
            }
        } else {
            cpu_read_op_vec(cpu, &ops[2], next, b);
            for (size_t l = 0; l < lanes128; ++l) {
                for (size_t i = 0; i < 2; ++i) {
                    uint64_t c; memcpy(&c, b + l * 16 + i * 8, 8);
                    unsigned sel = (unsigned)((c >> 1) & 1u);
                    memcpy(r + l * 16 + i * 8, a + l * 16 + sel * 8, 8);
                }
            }
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, 1);
        return 0;
    }
    case ZYDIS_MNEMONIC_PSHUFLW: case ZYDIS_MNEMONIC_VPSHUFLW:
    case ZYDIS_MNEMONIC_PSHUFHW: case ZYDIS_MNEMONIC_VPSHUFHW: {
        uint8_t s0[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, &ops[1], next, s0);
        uint8_t imm = (uint8_t)ops[2].imm.value.u;
        int is_hi = (in->mnemonic == ZYDIS_MNEMONIC_PSHUFHW || in->mnemonic == ZYDIS_MNEMONIC_VPSHUFHW);
        size_t lanes128 = (ops[0].size == 256) ? 2 : 1;
        for (size_t l = 0; l < lanes128; ++l) {
            memcpy(r + l * 16, s0 + l * 16, 16);
            size_t base = l * 16 + (is_hi ? 8 : 0);
            for (size_t i = 0; i < 4; ++i) {
                unsigned sel = (imm >> (i * 2)) & 3u;
                memcpy(r + base + i * 2, s0 + base + sel * 2, 2);
            }
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_SHUFPD: case ZYDIS_MNEMONIC_VSHUFPD: {
        uint8_t a[32], b[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, is_vex ? &ops[1] : &ops[0], next, a);
        cpu_read_op_vec(cpu, is_vex ? &ops[2] : &ops[1], next, b);
        uint8_t imm = (uint8_t)(is_vex ? ops[3].imm.value.u : ops[2].imm.value.u);
        size_t lanes128 = (ops[0].size == 256) ? 2 : 1;
        for (size_t l = 0; l < lanes128; ++l) {
            unsigned s0_i = (imm >> (l * 2 + 0)) & 1u;
            unsigned s1_i = (imm >> (l * 2 + 1)) & 1u;
            memcpy(r + l * 16 + 0, a + l * 16 + s0_i * 8, 8);
            memcpy(r + l * 16 + 8, b + l * 16 + s1_i * 8, 8);
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_MOVSHDUP: case ZYDIS_MNEMONIC_VMOVSHDUP:
    case ZYDIS_MNEMONIC_MOVSLDUP: case ZYDIS_MNEMONIC_VMOVSLDUP: {
        uint8_t s0[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, &ops[1], next, s0);
        int hi = (in->mnemonic == ZYDIS_MNEMONIC_MOVSHDUP || in->mnemonic == ZYDIS_MNEMONIC_VMOVSHDUP);
        size_t lanes = (ops[0].size == 256) ? 8 : 4;
        for (size_t i = 0; i < lanes; i += 2) {
            size_t src_i = hi ? (i + 1) : i;
            memcpy(r + i * 4,       s0 + src_i * 4, 4);
            memcpy(r + (i + 1) * 4, s0 + src_i * 4, 4);
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_MOVDDUP: case ZYDIS_MNEMONIC_VMOVDDUP: {
        uint8_t s0[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, &ops[1], next, s0);
        size_t lanes128 = (ops[0].size == 256) ? 2 : 1;
        for (size_t l = 0; l < lanes128; ++l) {
            memcpy(r + l * 16 + 0, s0 + l * 16, 8);
            memcpy(r + l * 16 + 8, s0 + l * 16, 8);
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_MOVLPS: case ZYDIS_MNEMONIC_VMOVLPS:
    case ZYDIS_MNEMONIC_MOVLPD: case ZYDIS_MNEMONIC_VMOVLPD:
    case ZYDIS_MNEMONIC_MOVHPS: case ZYDIS_MNEMONIC_VMOVHPS:
    case ZYDIS_MNEMONIC_MOVHPD: case ZYDIS_MNEMONIC_VMOVHPD: {
        int is_hi = (in->mnemonic == ZYDIS_MNEMONIC_MOVHPS || in->mnemonic == ZYDIS_MNEMONIC_VMOVHPS ||
                     in->mnemonic == ZYDIS_MNEMONIC_MOVHPD || in->mnemonic == ZYDIS_MNEMONIC_VMOVHPD);
        if (ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY) {
            uint8_t s0[32];
            cpu_read_op_vec(cpu, &ops[1], next, s0);
            uint64_t ea = cpu_calc_ea(cpu, &ops[0], next);
            memcpy((void *)(uintptr_t)ea, s0 + (is_hi ? 8 : 0), 8);
        } else {
            uint8_t d[32], m[32];
            cpu_read_op_vec(cpu, is_vex ? &ops[1] : &ops[0], next, d);
            cpu_read_op_vec(cpu, is_vex ? &ops[2] : &ops[1], next, m);
            memcpy(d + (is_hi ? 8 : 0), m, 8);
            cpu_write_op_vec(cpu, &ops[0], next, d, is_vex);
        }
        return 0;
    }
    case ZYDIS_MNEMONIC_MOVMSKPD: case ZYDIS_MNEMONIC_VMOVMSKPD: {
        uint8_t s0[32];
        cpu_read_op_vec(cpu, &ops[1], next, s0);
        size_t n = (ops[1].size == 256) ? 4 : 2;
        uint32_t m = 0;
        for (size_t i = 0; i < n; ++i) if (s0[i * 8 + 7] & 0x80u) m |= (1u << i);
        cpu_write_op_int(cpu, &ops[0], next, m);
        return 0;
    }
    case ZYDIS_MNEMONIC_VMASKMOVPS: case ZYDIS_MNEMONIC_VMASKMOVPD: {
        size_t es = (in->mnemonic == ZYDIS_MNEMONIC_VMASKMOVPD) ? 8 : 4;
        if (ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY) {
            uint8_t mask[32], src[32];
            cpu_read_op_vec(cpu, &ops[1], next, mask);
            cpu_read_op_vec(cpu, &ops[2], next, src);
            uint64_t ea = cpu_calc_ea(cpu, &ops[0], next);
            size_t lanes = (ops[1].size / 8u) / es;
            for (size_t i = 0; i < lanes; ++i) {
                if (mask[i * es + es - 1u] & 0x80u)
                    memcpy((uint8_t *)(uintptr_t)ea + i * es, src + i * es, es);
            }
        } else {
            uint8_t mask[32], r[32];
            memset(r, 0, 32);
            cpu_read_op_vec(cpu, &ops[1], next, mask);
            uint64_t ea = cpu_calc_ea(cpu, &ops[2], next);
            size_t lanes = (ops[0].size / 8u) / es;
            for (size_t i = 0; i < lanes; ++i) {
                if (mask[i * es + es - 1u] & 0x80u)
                    memcpy(r + i * es, (const uint8_t *)(uintptr_t)ea + i * es, es);
            }
            cpu_write_op_vec(cpu, &ops[0], next, r, 1);
        }
        return 0;
    }
    case ZYDIS_MNEMONIC_VINSERTF128: {
        uint8_t a[32], b[32];
        cpu_read_op_vec(cpu, &ops[1], next, a);
        cpu_read_op_vec(cpu, &ops[2], next, b);
        unsigned sel = (unsigned)(ops[3].imm.value.u & 1u);
        memcpy(a + sel * 16u, b, 16);
        cpu_write_op_vec(cpu, &ops[0], next, a, 1);
        return 0;
    }
    case ZYDIS_MNEMONIC_VEXTRACTF128: {
        uint8_t s0[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, &ops[1], next, s0);
        unsigned sel = (unsigned)(ops[2].imm.value.u & 1u);
        memcpy(r, s0 + sel * 16u, 16);
        cpu_write_op_vec(cpu, &ops[0], next, r, 1);
        return 0;
    }
    case ZYDIS_MNEMONIC_VPERM2F128: {
        uint8_t a[32], b[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, &ops[1], next, a);
        cpu_read_op_vec(cpu, &ops[2], next, b);
        uint8_t imm = (uint8_t)ops[3].imm.value.u;
        for (size_t h = 0; h < 2; ++h) {
            uint8_t ctrl = (uint8_t)((imm >> (h * 4)) & 0xFu);
            if (ctrl & 8u) {
                memset(r + h * 16, 0, 16);
            } else {
                const uint8_t *src = ((ctrl & 2u) ? b : a) + ((ctrl & 1u) ? 16 : 0);
                memcpy(r + h * 16, src, 16);
            }
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, 1);
        return 0;
    }
    case ZYDIS_MNEMONIC_INSERTPS: case ZYDIS_MNEMONIC_VINSERTPS: {
        uint8_t a[32], b[32];
        const ZydisDecodedOperand *op1 = is_vex ? &ops[1] : &ops[0];
        const ZydisDecodedOperand *op2 = is_vex ? &ops[2] : &ops[1];
        uint8_t imm = (uint8_t)(is_vex ? ops[3].imm.value.u : ops[2].imm.value.u);
        cpu_read_op_vec(cpu, op1, next, a);
        cpu_read_op_vec(cpu, op2, next, b);
        unsigned cs = (op2->type == ZYDIS_OPERAND_TYPE_MEMORY) ? 0u : ((imm >> 6) & 3u);
        unsigned cd = (imm >> 4) & 3u;
        memcpy(a + cd * 4u, b + cs * 4u, 4);
        for (unsigned i = 0; i < 4u; ++i) {
            if ((imm >> i) & 1u) memset(a + i * 4u, 0, 4);
        }
        cpu_write_op_vec(cpu, &ops[0], next, a, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_EXTRACTPS: case ZYDIS_MNEMONIC_VEXTRACTPS: {
        uint8_t s0[32];
        cpu_read_op_vec(cpu, &ops[1], next, s0);
        unsigned sel = (unsigned)(ops[2].imm.value.u & 3u);
        uint32_t v = 0;
        memcpy(&v, s0 + sel * 4u, 4);
        cpu_write_op_int(cpu, &ops[0], next, (uint64_t)v);
        return 0;
    }
    case ZYDIS_MNEMONIC_PINSRB: case ZYDIS_MNEMONIC_VPINSRB:
    case ZYDIS_MNEMONIC_PINSRW: case ZYDIS_MNEMONIC_VPINSRW:
    case ZYDIS_MNEMONIC_PINSRD: case ZYDIS_MNEMONIC_VPINSRD:
    case ZYDIS_MNEMONIC_PINSRQ: case ZYDIS_MNEMONIC_VPINSRQ: {
        uint8_t a[32];
        const ZydisDecodedOperand *op1 = is_vex ? &ops[1] : &ops[0];
        const ZydisDecodedOperand *op2 = is_vex ? &ops[2] : &ops[1];
        uint8_t imm = (uint8_t)(is_vex ? ops[3].imm.value.u : ops[2].imm.value.u);
        size_t es = (in->mnemonic == ZYDIS_MNEMONIC_PINSRB || in->mnemonic == ZYDIS_MNEMONIC_VPINSRB) ? 1 :
                    (in->mnemonic == ZYDIS_MNEMONIC_PINSRW || in->mnemonic == ZYDIS_MNEMONIC_VPINSRW) ? 2 :
                    (in->mnemonic == ZYDIS_MNEMONIC_PINSRD || in->mnemonic == ZYDIS_MNEMONIC_VPINSRD) ? 4 : 8;
        cpu_read_op_vec(cpu, op1, next, a);
        uint64_t v = cpu_read_op_int(cpu, op2, next);
        size_t idx = (size_t)imm & ((16u / es) - 1u);
        memcpy(a + idx * es, &v, es);
        cpu_write_op_vec(cpu, &ops[0], next, a, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_PEXTRB: case ZYDIS_MNEMONIC_VPEXTRB:
    case ZYDIS_MNEMONIC_PEXTRW: case ZYDIS_MNEMONIC_VPEXTRW:
    case ZYDIS_MNEMONIC_PEXTRD: case ZYDIS_MNEMONIC_VPEXTRD:
    case ZYDIS_MNEMONIC_PEXTRQ: case ZYDIS_MNEMONIC_VPEXTRQ: {
        uint8_t s0[32];
        size_t es = (in->mnemonic == ZYDIS_MNEMONIC_PEXTRB || in->mnemonic == ZYDIS_MNEMONIC_VPEXTRB) ? 1 :
                    (in->mnemonic == ZYDIS_MNEMONIC_PEXTRW || in->mnemonic == ZYDIS_MNEMONIC_VPEXTRW) ? 2 :
                    (in->mnemonic == ZYDIS_MNEMONIC_PEXTRD || in->mnemonic == ZYDIS_MNEMONIC_VPEXTRD) ? 4 : 8;
        cpu_read_op_vec(cpu, &ops[1], next, s0);
        size_t idx = (size_t)ops[2].imm.value.u & ((16u / es) - 1u);
        uint64_t v = 0;
        memcpy(&v, s0 + idx * es, es);
        cpu_write_op_int(cpu, &ops[0], next, v);
        return 0;
    }
    case ZYDIS_MNEMONIC_PUNPCKLBW: case ZYDIS_MNEMONIC_VPUNPCKLBW:
    case ZYDIS_MNEMONIC_PUNPCKHBW: case ZYDIS_MNEMONIC_VPUNPCKHBW:
    case ZYDIS_MNEMONIC_PUNPCKLWD: case ZYDIS_MNEMONIC_VPUNPCKLWD:
    case ZYDIS_MNEMONIC_PUNPCKHWD: case ZYDIS_MNEMONIC_VPUNPCKHWD: {
        uint8_t a[32], b[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, is_vex ? &ops[1] : &ops[0], next, a);
        cpu_read_op_vec(cpu, is_vex ? &ops[2] : &ops[1], next, b);
        int is_w = (in->mnemonic == ZYDIS_MNEMONIC_PUNPCKLWD || in->mnemonic == ZYDIS_MNEMONIC_VPUNPCKLWD ||
                    in->mnemonic == ZYDIS_MNEMONIC_PUNPCKHWD || in->mnemonic == ZYDIS_MNEMONIC_VPUNPCKHWD);
        int is_hi = (in->mnemonic == ZYDIS_MNEMONIC_PUNPCKHBW || in->mnemonic == ZYDIS_MNEMONIC_VPUNPCKHBW ||
                     in->mnemonic == ZYDIS_MNEMONIC_PUNPCKHWD || in->mnemonic == ZYDIS_MNEMONIC_VPUNPCKHWD);
        size_t es = is_w ? 2 : 1;
        size_t base = is_hi ? 8 : 0;
        size_t pairs = 8u / es;
        size_t lanes128 = (ops[0].size == 256) ? 2 : 1;
        for (size_t l = 0; l < lanes128; ++l) {
            for (size_t i = 0; i < pairs; ++i) {
                memcpy(r + l * 16 + (i * 2) * es,     a + l * 16 + base + i * es, es);
                memcpy(r + l * 16 + (i * 2 + 1) * es, b + l * 16 + base + i * es, es);
            }
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_PALIGNR: case ZYDIS_MNEMONIC_VPALIGNR: {
        uint8_t a[32], b[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, is_vex ? &ops[1] : &ops[0], next, a);
        cpu_read_op_vec(cpu, is_vex ? &ops[2] : &ops[1], next, b);
        unsigned imm = (unsigned)(is_vex ? ops[3].imm.value.u : ops[2].imm.value.u);
        size_t lanes128 = (ops[0].size == 256) ? 2 : 1;
        for (size_t l = 0; l < lanes128; ++l) {
            uint8_t cat[32];
            memcpy(cat + 0,  b + l * 16, 16);
            memcpy(cat + 16, a + l * 16, 16);
            for (size_t i = 0; i < 16; ++i) {
                size_t k = i + imm;
                r[l * 16 + i] = (k < 32u) ? cat[k] : 0u;
            }
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }

    /* ---- Blends ---- */
    case ZYDIS_MNEMONIC_BLENDPS: case ZYDIS_MNEMONIC_VBLENDPS:
    case ZYDIS_MNEMONIC_BLENDPD: case ZYDIS_MNEMONIC_VBLENDPD:
    case ZYDIS_MNEMONIC_PBLENDW: case ZYDIS_MNEMONIC_VPBLENDW: {
        uint8_t a[32], b[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, is_vex ? &ops[1] : &ops[0], next, a);
        cpu_read_op_vec(cpu, is_vex ? &ops[2] : &ops[1], next, b);
        uint8_t imm = (uint8_t)(is_vex ? ops[3].imm.value.u : ops[2].imm.value.u);
        if (in->mnemonic == ZYDIS_MNEMONIC_PBLENDW || in->mnemonic == ZYDIS_MNEMONIC_VPBLENDW) {
            size_t lanes128 = (ops[0].size == 256) ? 2 : 1;
            for (size_t l = 0; l < lanes128; ++l) {
                for (size_t i = 0; i < 8; ++i) {
                    const uint8_t *src = ((imm >> i) & 1u) ? b : a;
                    memcpy(r + l * 16 + i * 2, src + l * 16 + i * 2, 2);
                }
            }
        } else {
            size_t es = (in->mnemonic == ZYDIS_MNEMONIC_BLENDPD || in->mnemonic == ZYDIS_MNEMONIC_VBLENDPD) ? 8 : 4;
            size_t lanes = (ops[0].size / 8u) / es;
            for (size_t i = 0; i < lanes; ++i) {
                const uint8_t *src = ((imm >> i) & 1u) ? b : a;
                memcpy(r + i * es, src + i * es, es);
            }
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_BLENDVPS: case ZYDIS_MNEMONIC_VBLENDVPS:
    case ZYDIS_MNEMONIC_BLENDVPD: case ZYDIS_MNEMONIC_VBLENDVPD:
    case ZYDIS_MNEMONIC_PBLENDVB: case ZYDIS_MNEMONIC_VPBLENDVB: {
        uint8_t a[32], b[32], m[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, is_vex ? &ops[1] : &ops[0], next, a);
        cpu_read_op_vec(cpu, is_vex ? &ops[2] : &ops[1], next, b);
        if (is_vex) cpu_read_op_vec(cpu, &ops[3], next, m);
        else memcpy(m, cpu->ymm[0], 16);
        size_t es = (in->mnemonic == ZYDIS_MNEMONIC_BLENDVPS || in->mnemonic == ZYDIS_MNEMONIC_VBLENDVPS) ? 4 :
                    (in->mnemonic == ZYDIS_MNEMONIC_BLENDVPD || in->mnemonic == ZYDIS_MNEMONIC_VBLENDVPD) ? 8 : 1;
        size_t lanes = (ops[0].size / 8u) / es;
        for (size_t i = 0; i < lanes; ++i) {
            const uint8_t *src = (m[i * es + es - 1u] & 0x80u) ? b : a;
            memcpy(r + i * es, src + i * es, es);
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }

    /* ---- Dot Product / Horizontal / AddSub / Round / CMPPD / CMPSD / PTEST / VTEST ---- */
    case ZYDIS_MNEMONIC_DPPS: case ZYDIS_MNEMONIC_VDPPS: {
        uint8_t a[32], b[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, is_vex ? &ops[1] : &ops[0], next, a);
        cpu_read_op_vec(cpu, is_vex ? &ops[2] : &ops[1], next, b);
        uint8_t imm = (uint8_t)(is_vex ? ops[3].imm.value.u : ops[2].imm.value.u);
        size_t lanes128 = (ops[0].size == 256) ? 2 : 1;
        for (size_t l = 0; l < lanes128; ++l) {
            float sum = 0.0f;
            for (size_t i = 0; i < 4; ++i) {
                if ((imm >> (4 + i)) & 1u) {
                    float fa, fb;
                    memcpy(&fa, a + l * 16 + i * 4, 4);
                    memcpy(&fb, b + l * 16 + i * 4, 4);
                    sum += fa * fb;
                }
            }
            for (size_t i = 0; i < 4; ++i) {
                float out = ((imm >> i) & 1u) ? sum : 0.0f;
                memcpy(r + l * 16 + i * 4, &out, 4);
            }
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_DPPD: case ZYDIS_MNEMONIC_VDPPD: {
        uint8_t a[32], b[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, is_vex ? &ops[1] : &ops[0], next, a);
        cpu_read_op_vec(cpu, is_vex ? &ops[2] : &ops[1], next, b);
        uint8_t imm = (uint8_t)(is_vex ? ops[3].imm.value.u : ops[2].imm.value.u);
        double sum = 0.0;
        for (size_t i = 0; i < 2; ++i) {
            if ((imm >> (4 + i)) & 1u) {
                double da, db;
                memcpy(&da, a + i * 8, 8);
                memcpy(&db, b + i * 8, 8);
                sum += da * db;
            }
        }
        for (size_t i = 0; i < 2; ++i) {
            double out = ((imm >> i) & 1u) ? sum : 0.0;
            memcpy(r + i * 8, &out, 8);
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_HADDPS: case ZYDIS_MNEMONIC_VHADDPS:
    case ZYDIS_MNEMONIC_HSUBPS: case ZYDIS_MNEMONIC_VHSUBPS: {
        uint8_t a[32], b[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, is_vex ? &ops[1] : &ops[0], next, a);
        cpu_read_op_vec(cpu, is_vex ? &ops[2] : &ops[1], next, b);
        int sub = (in->mnemonic == ZYDIS_MNEMONIC_HSUBPS || in->mnemonic == ZYDIS_MNEMONIC_VHSUBPS);
        size_t lanes128 = (ops[0].size == 256) ? 2 : 1;
        for (size_t l = 0; l < lanes128; ++l) {
            float fa[4], fb[4], fr[4];
            memcpy(fa, a + l * 16, 16); memcpy(fb, b + l * 16, 16);
            fr[0] = sub ? (fa[0] - fa[1]) : (fa[0] + fa[1]);
            fr[1] = sub ? (fa[2] - fa[3]) : (fa[2] + fa[3]);
            fr[2] = sub ? (fb[0] - fb[1]) : (fb[0] + fb[1]);
            fr[3] = sub ? (fb[2] - fb[3]) : (fb[2] + fb[3]);
            memcpy(r + l * 16, fr, 16);
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_HADDPD: case ZYDIS_MNEMONIC_VHADDPD:
    case ZYDIS_MNEMONIC_HSUBPD: case ZYDIS_MNEMONIC_VHSUBPD: {
        uint8_t a[32], b[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, is_vex ? &ops[1] : &ops[0], next, a);
        cpu_read_op_vec(cpu, is_vex ? &ops[2] : &ops[1], next, b);
        int sub = (in->mnemonic == ZYDIS_MNEMONIC_HSUBPD || in->mnemonic == ZYDIS_MNEMONIC_VHSUBPD);
        size_t lanes128 = (ops[0].size == 256) ? 2 : 1;
        for (size_t l = 0; l < lanes128; ++l) {
            double da[2], db[2], dr[2];
            memcpy(da, a + l * 16, 16); memcpy(db, b + l * 16, 16);
            dr[0] = sub ? (da[0] - da[1]) : (da[0] + da[1]);
            dr[1] = sub ? (db[0] - db[1]) : (db[0] + db[1]);
            memcpy(r + l * 16, dr, 16);
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_ADDSUBPS: case ZYDIS_MNEMONIC_VADDSUBPS: {
        uint8_t a[32], b[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, is_vex ? &ops[1] : &ops[0], next, a);
        cpu_read_op_vec(cpu, is_vex ? &ops[2] : &ops[1], next, b);
        size_t lanes = (ops[0].size == 256) ? 8 : 4;
        for (size_t i = 0; i < lanes; ++i) {
            float fa, fb; memcpy(&fa, a + i * 4, 4); memcpy(&fb, b + i * 4, 4);
            float fr = (i & 1u) ? (fa + fb) : (fa - fb);
            memcpy(r + i * 4, &fr, 4);
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_ADDSUBPD: case ZYDIS_MNEMONIC_VADDSUBPD: {
        uint8_t a[32], b[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, is_vex ? &ops[1] : &ops[0], next, a);
        cpu_read_op_vec(cpu, is_vex ? &ops[2] : &ops[1], next, b);
        size_t lanes = (ops[0].size == 256) ? 4 : 2;
        for (size_t i = 0; i < lanes; ++i) {
            double da, db; memcpy(&da, a + i * 8, 8); memcpy(&db, b + i * 8, 8);
            double dr = (i & 1u) ? (da + db) : (da - db);
            memcpy(r + i * 8, &dr, 8);
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_PHADDW:  case ZYDIS_MNEMONIC_VPHADDW:
    case ZYDIS_MNEMONIC_PHSUBW:  case ZYDIS_MNEMONIC_VPHSUBW:
    case ZYDIS_MNEMONIC_PHADDSW: case ZYDIS_MNEMONIC_VPHADDSW:
    case ZYDIS_MNEMONIC_PHSUBSW: case ZYDIS_MNEMONIC_VPHSUBSW: {
        uint8_t a[32], b[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, is_vex ? &ops[1] : &ops[0], next, a);
        cpu_read_op_vec(cpu, is_vex ? &ops[2] : &ops[1], next, b);
        int sub = (in->mnemonic == ZYDIS_MNEMONIC_PHSUBW || in->mnemonic == ZYDIS_MNEMONIC_VPHSUBW ||
                   in->mnemonic == ZYDIS_MNEMONIC_PHSUBSW || in->mnemonic == ZYDIS_MNEMONIC_VPHSUBSW);
        int sat = (in->mnemonic == ZYDIS_MNEMONIC_PHADDSW || in->mnemonic == ZYDIS_MNEMONIC_VPHADDSW ||
                   in->mnemonic == ZYDIS_MNEMONIC_PHSUBSW || in->mnemonic == ZYDIS_MNEMONIC_VPHSUBSW);
        size_t lanes128 = (ops[0].size == 256) ? 2 : 1;
        for (size_t l = 0; l < lanes128; ++l) {
            int16_t wa[8], wb[8], wr[8];
            memcpy(wa, a + l * 16, 16); memcpy(wb, b + l * 16, 16);
            for (size_t i = 0; i < 4; ++i) {
                int32_t va = sub ? ((int32_t)wa[2*i] - (int32_t)wa[2*i+1]) : ((int32_t)wa[2*i] + (int32_t)wa[2*i+1]);
                int32_t vb = sub ? ((int32_t)wb[2*i] - (int32_t)wb[2*i+1]) : ((int32_t)wb[2*i] + (int32_t)wb[2*i+1]);
                wr[i]     = sat ? sat_s16(va) : (int16_t)va;
                wr[i + 4] = sat ? sat_s16(vb) : (int16_t)vb;
            }
            memcpy(r + l * 16, wr, 16);
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_PHADDD: case ZYDIS_MNEMONIC_VPHADDD:
    case ZYDIS_MNEMONIC_PHSUBD: case ZYDIS_MNEMONIC_VPHSUBD: {
        uint8_t a[32], b[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, is_vex ? &ops[1] : &ops[0], next, a);
        cpu_read_op_vec(cpu, is_vex ? &ops[2] : &ops[1], next, b);
        int sub = (in->mnemonic == ZYDIS_MNEMONIC_PHSUBD || in->mnemonic == ZYDIS_MNEMONIC_VPHSUBD);
        size_t lanes128 = (ops[0].size == 256) ? 2 : 1;
        for (size_t l = 0; l < lanes128; ++l) {
            uint32_t da[4], db[4], dr[4];
            memcpy(da, a + l * 16, 16); memcpy(db, b + l * 16, 16);
            dr[0] = sub ? (da[0] - da[1]) : (da[0] + da[1]);
            dr[1] = sub ? (da[2] - da[3]) : (da[2] + da[3]);
            dr[2] = sub ? (db[0] - db[1]) : (db[0] + db[1]);
            dr[3] = sub ? (db[2] - db[3]) : (db[2] + db[3]);
            memcpy(r + l * 16, dr, 16);
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_ROUNDSS: case ZYDIS_MNEMONIC_VROUNDSS: {
        uint8_t d[32], s0[32];
        cpu_read_op_vec(cpu, is_vex ? &ops[1] : &ops[0], next, d);
        cpu_read_op_vec(cpu, is_vex ? &ops[2] : &ops[1], next, s0);
        uint8_t imm = (uint8_t)(is_vex ? ops[3].imm.value.u : ops[2].imm.value.u);
        float f; memcpy(&f, s0, 4);
        float fr = (float)x86_round_f64((double)f, imm, cpu->mxcsr);
        memcpy(d, &fr, 4);
        cpu_write_op_vec(cpu, &ops[0], next, d, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_ROUNDSD: case ZYDIS_MNEMONIC_VROUNDSD: {
        uint8_t d[32], s0[32];
        cpu_read_op_vec(cpu, is_vex ? &ops[1] : &ops[0], next, d);
        cpu_read_op_vec(cpu, is_vex ? &ops[2] : &ops[1], next, s0);
        uint8_t imm = (uint8_t)(is_vex ? ops[3].imm.value.u : ops[2].imm.value.u);
        double dv; memcpy(&dv, s0, 8);
        double dr = x86_round_f64(dv, imm, cpu->mxcsr);
        memcpy(d, &dr, 8);
        cpu_write_op_vec(cpu, &ops[0], next, d, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_ROUNDPS: case ZYDIS_MNEMONIC_VROUNDPS: {
        uint8_t s0[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, &ops[1], next, s0);
        uint8_t imm = (uint8_t)ops[2].imm.value.u;
        size_t lanes = (ops[0].size == 256) ? 8 : 4;
        for (size_t i = 0; i < lanes; ++i) {
            float f; memcpy(&f, s0 + i * 4, 4);
            float fr = (float)x86_round_f64((double)f, imm, cpu->mxcsr);
            memcpy(r + i * 4, &fr, 4);
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_ROUNDPD: case ZYDIS_MNEMONIC_VROUNDPD: {
        uint8_t s0[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, &ops[1], next, s0);
        uint8_t imm = (uint8_t)ops[2].imm.value.u;
        size_t lanes = (ops[0].size == 256) ? 4 : 2;
        for (size_t i = 0; i < lanes; ++i) {
            double dv; memcpy(&dv, s0 + i * 8, 8);
            double dr = x86_round_f64(dv, imm, cpu->mxcsr);
            memcpy(r + i * 8, &dr, 8);
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_CMPSD: case ZYDIS_MNEMONIC_VCMPSD:
    case ZYDIS_MNEMONIC_CMPPD: case ZYDIS_MNEMONIC_VCMPPD: {
        uint8_t a[32], b[32];
        const ZydisDecodedOperand *op1 = is_vex ? &ops[1] : &ops[0];
        const ZydisDecodedOperand *op2 = is_vex ? &ops[2] : &ops[1];
        const ZydisDecodedOperand *op3 = is_vex ? &ops[3] : &ops[2];
        cpu_read_op_vec(cpu, op1, next, a);
        cpu_read_op_vec(cpu, op2, next, b);
        uint8_t imm = (uint8_t)op3->imm.value.u;
        size_t lanes = (in->mnemonic == ZYDIS_MNEMONIC_CMPSD || in->mnemonic == ZYDIS_MNEMONIC_VCMPSD) ? 1
                     : ((ops[0].size == 256) ? 4 : 2);
        for (size_t i = 0; i < lanes; ++i) {
            double da, db; memcpy(&da, a + i * 8, 8); memcpy(&db, b + i * 8, 8);
            uint64_t m = fp_pred(da, db, imm) ? ~UINT64_C(0) : 0u;
            memcpy(a + i * 8, &m, 8);
        }
        cpu_write_op_vec(cpu, &ops[0], next, a, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_PTEST: case ZYDIS_MNEMONIC_VPTEST: {
        uint8_t a[32], b[32];
        cpu_read_op_vec(cpu, &ops[0], next, a);
        cpu_read_op_vec(cpu, &ops[1], next, b);
        size_t bytes = (ops[0].size == 256) ? 32 : 16;
        uint8_t and_acc = 0, andn_acc = 0;
        for (size_t i = 0; i < bytes; ++i) {
            and_acc  |= (uint8_t)(a[i] & b[i]);
            andn_acc |= (uint8_t)((uint8_t)(~a[i]) & b[i]);
        }
        uint64_t f = cpu->rflags & ~(GUEST_RFLAG_CF | GUEST_RFLAG_PF | GUEST_RFLAG_AF | GUEST_RFLAG_ZF | GUEST_RFLAG_SF | GUEST_RFLAG_OF);
        if (and_acc == 0u)  f |= GUEST_RFLAG_ZF;
        if (andn_acc == 0u) f |= GUEST_RFLAG_CF;
        cpu->rflags = f;
        return 0;
    }
    case ZYDIS_MNEMONIC_VTESTPS: case ZYDIS_MNEMONIC_VTESTPD: {
        uint8_t a[32], b[32];
        cpu_read_op_vec(cpu, &ops[0], next, a);
        cpu_read_op_vec(cpu, &ops[1], next, b);
        size_t es = (in->mnemonic == ZYDIS_MNEMONIC_VTESTPD) ? 8 : 4;
        size_t lanes = (ops[0].size / 8u) / es;
        uint8_t and_acc = 0, andn_acc = 0;
        for (size_t i = 0; i < lanes; ++i) {
            uint8_t sa = a[i * es + es - 1u] & 0x80u;
            uint8_t sb = b[i * es + es - 1u] & 0x80u;
            and_acc  |= (uint8_t)(sa & sb);
            andn_acc |= (uint8_t)((~sa) & sb);
        }
        uint64_t f = cpu->rflags & ~(GUEST_RFLAG_CF | GUEST_RFLAG_PF | GUEST_RFLAG_AF | GUEST_RFLAG_ZF | GUEST_RFLAG_SF | GUEST_RFLAG_OF);
        if (and_acc == 0u)  f |= GUEST_RFLAG_ZF;
        if (andn_acc == 0u) f |= GUEST_RFLAG_CF;
        cpu->rflags = f;
        return 0;
    }

    /* ---- SSE4.2 / AVX String Compare (PCMP*STR*) ---- */
    case ZYDIS_MNEMONIC_PCMPESTRI: case ZYDIS_MNEMONIC_VPCMPESTRI:
        jit_pcmpstr_exec(cpu, in, ops, next, 1, 0, is_vex);
        return 0;
    case ZYDIS_MNEMONIC_PCMPISTRI: case ZYDIS_MNEMONIC_VPCMPISTRI:
        jit_pcmpstr_exec(cpu, in, ops, next, 0, 0, is_vex);
        return 0;
    case ZYDIS_MNEMONIC_PCMPESTRM: case ZYDIS_MNEMONIC_VPCMPESTRM:
        jit_pcmpstr_exec(cpu, in, ops, next, 1, 1, is_vex);
        return 0;
    case ZYDIS_MNEMONIC_PCMPISTRM: case ZYDIS_MNEMONIC_VPCMPISTRM:
        jit_pcmpstr_exec(cpu, in, ops, next, 0, 1, is_vex);
        return 0;

    /* ---- Packed Integer Shifts ---- */
    case ZYDIS_MNEMONIC_PSLLW: case ZYDIS_MNEMONIC_VPSLLW:
    case ZYDIS_MNEMONIC_PSRLW: case ZYDIS_MNEMONIC_VPSRLW:
    case ZYDIS_MNEMONIC_PSRAW: case ZYDIS_MNEMONIC_VPSRAW:
    case ZYDIS_MNEMONIC_PSLLD: case ZYDIS_MNEMONIC_VPSLLD:
    case ZYDIS_MNEMONIC_PSRLD: case ZYDIS_MNEMONIC_VPSRLD:
    case ZYDIS_MNEMONIC_PSRAD: case ZYDIS_MNEMONIC_VPSRAD:
    case ZYDIS_MNEMONIC_PSLLQ: case ZYDIS_MNEMONIC_VPSLLQ:
    case ZYDIS_MNEMONIC_PSRLQ: case ZYDIS_MNEMONIC_VPSRLQ: {
        uint8_t a[32], r[32];
        memset(r, 0, 32);
        const ZydisDecodedOperand *op1 = is_vex ? &ops[1] : &ops[0];
        const ZydisDecodedOperand *op2 = is_vex ? &ops[2] : &ops[1];
        cpu_read_op_vec(cpu, op1, next, a);
        uint64_t cnt = 0;
        if (op2->type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
            cnt = op2->imm.value.u;
        } else {
            uint8_t cb[32];
            cpu_read_op_vec(cpu, op2, next, cb);
            memcpy(&cnt, cb, 8);
        }
        size_t bytes = (ops[0].size == 256) ? 32 : 16;
        if (in->mnemonic == ZYDIS_MNEMONIC_PSLLW || in->mnemonic == ZYDIS_MNEMONIC_VPSLLW ||
            in->mnemonic == ZYDIS_MNEMONIC_PSRLW || in->mnemonic == ZYDIS_MNEMONIC_VPSRLW ||
            in->mnemonic == ZYDIS_MNEMONIC_PSRAW || in->mnemonic == ZYDIS_MNEMONIC_VPSRAW) {
            for (size_t i = 0; i < bytes; i += 2) {
                uint16_t x; memcpy(&x, a + i, 2);
                uint16_t v;
                if (in->mnemonic == ZYDIS_MNEMONIC_PSLLW || in->mnemonic == ZYDIS_MNEMONIC_VPSLLW)
                    v = (cnt >= 16u) ? 0u : (uint16_t)(x << cnt);
                else if (in->mnemonic == ZYDIS_MNEMONIC_PSRLW || in->mnemonic == ZYDIS_MNEMONIC_VPSRLW)
                    v = (cnt >= 16u) ? 0u : (uint16_t)(x >> cnt);
                else
                    v = (uint16_t)((int16_t)x >> ((cnt >= 16u) ? 15u : (unsigned)cnt));
                memcpy(r + i, &v, 2);
            }
        } else if (in->mnemonic == ZYDIS_MNEMONIC_PSLLD || in->mnemonic == ZYDIS_MNEMONIC_VPSLLD ||
                   in->mnemonic == ZYDIS_MNEMONIC_PSRLD || in->mnemonic == ZYDIS_MNEMONIC_VPSRLD ||
                   in->mnemonic == ZYDIS_MNEMONIC_PSRAD || in->mnemonic == ZYDIS_MNEMONIC_VPSRAD) {
            for (size_t i = 0; i < bytes; i += 4) {
                uint32_t x; memcpy(&x, a + i, 4);
                uint32_t v;
                if (in->mnemonic == ZYDIS_MNEMONIC_PSLLD || in->mnemonic == ZYDIS_MNEMONIC_VPSLLD)
                    v = (cnt >= 32u) ? 0u : (x << cnt);
                else if (in->mnemonic == ZYDIS_MNEMONIC_PSRLD || in->mnemonic == ZYDIS_MNEMONIC_VPSRLD)
                    v = (cnt >= 32u) ? 0u : (x >> cnt);
                else
                    v = (uint32_t)((int32_t)x >> ((cnt >= 32u) ? 31u : (unsigned)cnt));
                memcpy(r + i, &v, 4);
            }
        } else {
            int is_left = (in->mnemonic == ZYDIS_MNEMONIC_PSLLQ || in->mnemonic == ZYDIS_MNEMONIC_VPSLLQ);
            for (size_t i = 0; i < bytes; i += 8) {
                uint64_t x; memcpy(&x, a + i, 8);
                uint64_t v = (cnt >= 64u) ? 0u : (is_left ? (x << cnt) : (x >> cnt));
                memcpy(r + i, &v, 8);
            }
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_VPSLLVD: case ZYDIS_MNEMONIC_VPSRLVD: case ZYDIS_MNEMONIC_VPSRAVD: {
        uint8_t a[32], b[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, &ops[1], next, a);
        cpu_read_op_vec(cpu, &ops[2], next, b);
        size_t bytes = (ops[0].size == 256) ? 32 : 16;
        for (size_t i = 0; i < bytes; i += 4) {
            uint32_t x, c; memcpy(&x, a + i, 4); memcpy(&c, b + i, 4);
            uint32_t v;
            if (in->mnemonic == ZYDIS_MNEMONIC_VPSLLVD) v = (c >= 32u) ? 0u : (x << c);
            else if (in->mnemonic == ZYDIS_MNEMONIC_VPSRLVD) v = (c >= 32u) ? 0u : (x >> c);
            else v = (uint32_t)((int32_t)x >> ((c >= 32u) ? 31u : c));
            memcpy(r + i, &v, 4);
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, 1);
        return 0;
    }
    case ZYDIS_MNEMONIC_VPSLLVQ: case ZYDIS_MNEMONIC_VPSRLVQ: {
        uint8_t a[32], b[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, &ops[1], next, a);
        cpu_read_op_vec(cpu, &ops[2], next, b);
        size_t bytes = (ops[0].size == 256) ? 32 : 16;
        int is_left = (in->mnemonic == ZYDIS_MNEMONIC_VPSLLVQ);
        for (size_t i = 0; i < bytes; i += 8) {
            uint64_t x, c; memcpy(&x, a + i, 8); memcpy(&c, b + i, 8);
            uint64_t v = (c >= 64u) ? 0u : (is_left ? (x << c) : (x >> c));
            memcpy(r + i, &v, 8);
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, 1);
        return 0;
    }
    case ZYDIS_MNEMONIC_PSLLDQ: case ZYDIS_MNEMONIC_VPSLLDQ:
    case ZYDIS_MNEMONIC_PSRLDQ: case ZYDIS_MNEMONIC_VPSRLDQ: {
        uint8_t a[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, is_vex ? &ops[1] : &ops[0], next, a);
        unsigned cnt = (unsigned)(is_vex ? ops[2].imm.value.u : ops[1].imm.value.u);
        int is_left = (in->mnemonic == ZYDIS_MNEMONIC_PSLLDQ || in->mnemonic == ZYDIS_MNEMONIC_VPSLLDQ);
        size_t lanes128 = (ops[0].size == 256) ? 2 : 1;
        if (cnt < 16u) {
            for (size_t l = 0; l < lanes128; ++l) {
                if (is_left) memcpy(r + l * 16 + cnt, a + l * 16, 16u - cnt);
                else         memcpy(r + l * 16,       a + l * 16 + cnt, 16u - cnt);
            }
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }

    /* ---- Packed Integer Compare GT / Min / Max / Saturating Add & Sub ---- */
    case ZYDIS_MNEMONIC_PCMPGTB: case ZYDIS_MNEMONIC_VPCMPGTB:
    case ZYDIS_MNEMONIC_PCMPGTW: case ZYDIS_MNEMONIC_VPCMPGTW:
    case ZYDIS_MNEMONIC_PCMPGTD: case ZYDIS_MNEMONIC_VPCMPGTD:
    case ZYDIS_MNEMONIC_PCMPGTQ: case ZYDIS_MNEMONIC_VPCMPGTQ: {
        uint8_t a[32], b[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, is_vex ? &ops[1] : &ops[0], next, a);
        cpu_read_op_vec(cpu, is_vex ? &ops[2] : &ops[1], next, b);
        size_t bytes = (ops[0].size == 256) ? 32 : 16;
        if (in->mnemonic == ZYDIS_MNEMONIC_PCMPGTB || in->mnemonic == ZYDIS_MNEMONIC_VPCMPGTB) {
            for (size_t i = 0; i < bytes; ++i) r[i] = ((int8_t)a[i] > (int8_t)b[i]) ? 0xFFu : 0u;
        } else if (in->mnemonic == ZYDIS_MNEMONIC_PCMPGTW || in->mnemonic == ZYDIS_MNEMONIC_VPCMPGTW) {
            for (size_t i = 0; i < bytes; i += 2) {
                int16_t x, y; memcpy(&x, a + i, 2); memcpy(&y, b + i, 2);
                uint16_t v = (x > y) ? 0xFFFFu : 0u;
                memcpy(r + i, &v, 2);
            }
        } else if (in->mnemonic == ZYDIS_MNEMONIC_PCMPGTD || in->mnemonic == ZYDIS_MNEMONIC_VPCMPGTD) {
            for (size_t i = 0; i < bytes; i += 4) {
                int32_t x, y; memcpy(&x, a + i, 4); memcpy(&y, b + i, 4);
                uint32_t v = (x > y) ? 0xFFFFFFFFu : 0u;
                memcpy(r + i, &v, 4);
            }
        } else {
            for (size_t i = 0; i < bytes; i += 8) {
                int64_t x, y; memcpy(&x, a + i, 8); memcpy(&y, b + i, 8);
                uint64_t v = (x > y) ? ~UINT64_C(0) : 0u;
                memcpy(r + i, &v, 8);
            }
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_PMINSB: case ZYDIS_MNEMONIC_VPMINSB:
    case ZYDIS_MNEMONIC_PMAXSB: case ZYDIS_MNEMONIC_VPMAXSB:
    case ZYDIS_MNEMONIC_PMINUB: case ZYDIS_MNEMONIC_VPMINUB:
    case ZYDIS_MNEMONIC_PMAXUB: case ZYDIS_MNEMONIC_VPMAXUB:
    case ZYDIS_MNEMONIC_PMINSW: case ZYDIS_MNEMONIC_VPMINSW:
    case ZYDIS_MNEMONIC_PMAXSW: case ZYDIS_MNEMONIC_VPMAXSW:
    case ZYDIS_MNEMONIC_PMINUW: case ZYDIS_MNEMONIC_VPMINUW:
    case ZYDIS_MNEMONIC_PMAXUW: case ZYDIS_MNEMONIC_VPMAXUW:
    case ZYDIS_MNEMONIC_PMINSD: case ZYDIS_MNEMONIC_VPMINSD:
    case ZYDIS_MNEMONIC_PMAXSD: case ZYDIS_MNEMONIC_VPMAXSD:
    case ZYDIS_MNEMONIC_PMINUD: case ZYDIS_MNEMONIC_VPMINUD:
    case ZYDIS_MNEMONIC_PMAXUD: case ZYDIS_MNEMONIC_VPMAXUD: {
        uint8_t a[32], b[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, is_vex ? &ops[1] : &ops[0], next, a);
        cpu_read_op_vec(cpu, is_vex ? &ops[2] : &ops[1], next, b);
        size_t bytes = (ops[0].size == 256) ? 32 : 16;
        switch (in->mnemonic) {
        case ZYDIS_MNEMONIC_PMINSB: case ZYDIS_MNEMONIC_VPMINSB:
            for (size_t i = 0; i < bytes; ++i) r[i] = ((int8_t)a[i] < (int8_t)b[i]) ? a[i] : b[i]; break;
        case ZYDIS_MNEMONIC_PMAXSB: case ZYDIS_MNEMONIC_VPMAXSB:
            for (size_t i = 0; i < bytes; ++i) r[i] = ((int8_t)a[i] > (int8_t)b[i]) ? a[i] : b[i]; break;
        case ZYDIS_MNEMONIC_PMINUB: case ZYDIS_MNEMONIC_VPMINUB:
            for (size_t i = 0; i < bytes; ++i) r[i] = (a[i] < b[i]) ? a[i] : b[i]; break;
        case ZYDIS_MNEMONIC_PMAXUB: case ZYDIS_MNEMONIC_VPMAXUB:
            for (size_t i = 0; i < bytes; ++i) r[i] = (a[i] > b[i]) ? a[i] : b[i]; break;
        case ZYDIS_MNEMONIC_PMINSW: case ZYDIS_MNEMONIC_VPMINSW:
            for (size_t i = 0; i < bytes; i += 2) { int16_t x, y; memcpy(&x, a+i, 2); memcpy(&y, b+i, 2); int16_t v = x < y ? x : y; memcpy(r+i, &v, 2); } break;
        case ZYDIS_MNEMONIC_PMAXSW: case ZYDIS_MNEMONIC_VPMAXSW:
            for (size_t i = 0; i < bytes; i += 2) { int16_t x, y; memcpy(&x, a+i, 2); memcpy(&y, b+i, 2); int16_t v = x > y ? x : y; memcpy(r+i, &v, 2); } break;
        case ZYDIS_MNEMONIC_PMINUW: case ZYDIS_MNEMONIC_VPMINUW:
            for (size_t i = 0; i < bytes; i += 2) { uint16_t x, y; memcpy(&x, a+i, 2); memcpy(&y, b+i, 2); uint16_t v = x < y ? x : y; memcpy(r+i, &v, 2); } break;
        case ZYDIS_MNEMONIC_PMAXUW: case ZYDIS_MNEMONIC_VPMAXUW:
            for (size_t i = 0; i < bytes; i += 2) { uint16_t x, y; memcpy(&x, a+i, 2); memcpy(&y, b+i, 2); uint16_t v = x > y ? x : y; memcpy(r+i, &v, 2); } break;
        case ZYDIS_MNEMONIC_PMINSD: case ZYDIS_MNEMONIC_VPMINSD:
            for (size_t i = 0; i < bytes; i += 4) { int32_t x, y; memcpy(&x, a+i, 4); memcpy(&y, b+i, 4); int32_t v = x < y ? x : y; memcpy(r+i, &v, 4); } break;
        case ZYDIS_MNEMONIC_PMAXSD: case ZYDIS_MNEMONIC_VPMAXSD:
            for (size_t i = 0; i < bytes; i += 4) { int32_t x, y; memcpy(&x, a+i, 4); memcpy(&y, b+i, 4); int32_t v = x > y ? x : y; memcpy(r+i, &v, 4); } break;
        case ZYDIS_MNEMONIC_PMINUD: case ZYDIS_MNEMONIC_VPMINUD:
            for (size_t i = 0; i < bytes; i += 4) { uint32_t x, y; memcpy(&x, a+i, 4); memcpy(&y, b+i, 4); uint32_t v = x < y ? x : y; memcpy(r+i, &v, 4); } break;
        default:
            for (size_t i = 0; i < bytes; i += 4) { uint32_t x, y; memcpy(&x, a+i, 4); memcpy(&y, b+i, 4); uint32_t v = x > y ? x : y; memcpy(r+i, &v, 4); } break;
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_PADDSB:  case ZYDIS_MNEMONIC_VPADDSB:
    case ZYDIS_MNEMONIC_PADDUSB: case ZYDIS_MNEMONIC_VPADDUSB:
    case ZYDIS_MNEMONIC_PADDSW:  case ZYDIS_MNEMONIC_VPADDSW:
    case ZYDIS_MNEMONIC_PADDUSW: case ZYDIS_MNEMONIC_VPADDUSW:
    case ZYDIS_MNEMONIC_PSUBSB:  case ZYDIS_MNEMONIC_VPSUBSB:
    case ZYDIS_MNEMONIC_PSUBUSB: case ZYDIS_MNEMONIC_VPSUBUSB:
    case ZYDIS_MNEMONIC_PSUBSW:  case ZYDIS_MNEMONIC_VPSUBSW:
    case ZYDIS_MNEMONIC_PSUBUSW: case ZYDIS_MNEMONIC_VPSUBUSW: {
        uint8_t a[32], b[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, is_vex ? &ops[1] : &ops[0], next, a);
        cpu_read_op_vec(cpu, is_vex ? &ops[2] : &ops[1], next, b);
        size_t bytes = (ops[0].size == 256) ? 32 : 16;
        switch (in->mnemonic) {
        case ZYDIS_MNEMONIC_PADDSB: case ZYDIS_MNEMONIC_VPADDSB:
            for (size_t i = 0; i < bytes; ++i) r[i] = (uint8_t)sat_s8((int32_t)(int8_t)a[i] + (int32_t)(int8_t)b[i]); break;
        case ZYDIS_MNEMONIC_PSUBSB: case ZYDIS_MNEMONIC_VPSUBSB:
            for (size_t i = 0; i < bytes; ++i) r[i] = (uint8_t)sat_s8((int32_t)(int8_t)a[i] - (int32_t)(int8_t)b[i]); break;
        case ZYDIS_MNEMONIC_PADDUSB: case ZYDIS_MNEMONIC_VPADDUSB:
            for (size_t i = 0; i < bytes; ++i) r[i] = sat_u8((int32_t)a[i] + (int32_t)b[i]); break;
        case ZYDIS_MNEMONIC_PSUBUSB: case ZYDIS_MNEMONIC_VPSUBUSB:
            for (size_t i = 0; i < bytes; ++i) r[i] = sat_u8((int32_t)a[i] - (int32_t)b[i]); break;
        case ZYDIS_MNEMONIC_PADDSW: case ZYDIS_MNEMONIC_VPADDSW:
            for (size_t i = 0; i < bytes; i += 2) { int16_t x, y; memcpy(&x, a+i, 2); memcpy(&y, b+i, 2); int16_t v = sat_s16((int32_t)x + (int32_t)y); memcpy(r+i, &v, 2); } break;
        case ZYDIS_MNEMONIC_PSUBSW: case ZYDIS_MNEMONIC_VPSUBSW:
            for (size_t i = 0; i < bytes; i += 2) { int16_t x, y; memcpy(&x, a+i, 2); memcpy(&y, b+i, 2); int16_t v = sat_s16((int32_t)x - (int32_t)y); memcpy(r+i, &v, 2); } break;
        case ZYDIS_MNEMONIC_PADDUSW: case ZYDIS_MNEMONIC_VPADDUSW:
            for (size_t i = 0; i < bytes; i += 2) { uint16_t x, y; memcpy(&x, a+i, 2); memcpy(&y, b+i, 2); uint16_t v = sat_u16((int32_t)x + (int32_t)y); memcpy(r+i, &v, 2); } break;
        default:
            for (size_t i = 0; i < bytes; i += 2) { uint16_t x, y; memcpy(&x, a+i, 2); memcpy(&y, b+i, 2); uint16_t v = sat_u16((int32_t)x - (int32_t)y); memcpy(r+i, &v, 2); } break;
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }

    /* ---- Zero/Sign Extend (PMOVZX* / PMOVSX*) ---- */
    case ZYDIS_MNEMONIC_PMOVZXBW: case ZYDIS_MNEMONIC_VPMOVZXBW:
    case ZYDIS_MNEMONIC_PMOVZXBD: case ZYDIS_MNEMONIC_VPMOVZXBD:
    case ZYDIS_MNEMONIC_PMOVZXBQ: case ZYDIS_MNEMONIC_VPMOVZXBQ:
    case ZYDIS_MNEMONIC_PMOVZXWD: case ZYDIS_MNEMONIC_VPMOVZXWD:
    case ZYDIS_MNEMONIC_PMOVZXWQ: case ZYDIS_MNEMONIC_VPMOVZXWQ:
    case ZYDIS_MNEMONIC_PMOVZXDQ: case ZYDIS_MNEMONIC_VPMOVZXDQ:
    case ZYDIS_MNEMONIC_PMOVSXBW: case ZYDIS_MNEMONIC_VPMOVSXBW:
    case ZYDIS_MNEMONIC_PMOVSXBD: case ZYDIS_MNEMONIC_VPMOVSXBD:
    case ZYDIS_MNEMONIC_PMOVSXBQ: case ZYDIS_MNEMONIC_VPMOVSXBQ:
    case ZYDIS_MNEMONIC_PMOVSXWD: case ZYDIS_MNEMONIC_VPMOVSXWD:
    case ZYDIS_MNEMONIC_PMOVSXWQ: case ZYDIS_MNEMONIC_VPMOVSXWQ:
    case ZYDIS_MNEMONIC_PMOVSXDQ: case ZYDIS_MNEMONIC_VPMOVSXDQ: {
        uint8_t s0[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, &ops[1], next, s0);
        size_t out_bytes = (ops[0].size == 256) ? 32 : 16;
        int is_sx = (in->mnemonic == ZYDIS_MNEMONIC_PMOVSXBW || in->mnemonic == ZYDIS_MNEMONIC_VPMOVSXBW ||
                     in->mnemonic == ZYDIS_MNEMONIC_PMOVSXBD || in->mnemonic == ZYDIS_MNEMONIC_VPMOVSXBD ||
                     in->mnemonic == ZYDIS_MNEMONIC_PMOVSXBQ || in->mnemonic == ZYDIS_MNEMONIC_VPMOVSXBQ ||
                     in->mnemonic == ZYDIS_MNEMONIC_PMOVSXWD || in->mnemonic == ZYDIS_MNEMONIC_VPMOVSXWD ||
                     in->mnemonic == ZYDIS_MNEMONIC_PMOVSXWQ || in->mnemonic == ZYDIS_MNEMONIC_VPMOVSXWQ ||
                     in->mnemonic == ZYDIS_MNEMONIC_PMOVSXDQ || in->mnemonic == ZYDIS_MNEMONIC_VPMOVSXDQ);
        size_t src_es = 1, dst_es = 2;
        switch (in->mnemonic) {
        case ZYDIS_MNEMONIC_PMOVZXBW: case ZYDIS_MNEMONIC_VPMOVZXBW:
        case ZYDIS_MNEMONIC_PMOVSXBW: case ZYDIS_MNEMONIC_VPMOVSXBW: src_es = 1; dst_es = 2; break;
        case ZYDIS_MNEMONIC_PMOVZXBD: case ZYDIS_MNEMONIC_VPMOVZXBD:
        case ZYDIS_MNEMONIC_PMOVSXBD: case ZYDIS_MNEMONIC_VPMOVSXBD: src_es = 1; dst_es = 4; break;
        case ZYDIS_MNEMONIC_PMOVZXBQ: case ZYDIS_MNEMONIC_VPMOVZXBQ:
        case ZYDIS_MNEMONIC_PMOVSXBQ: case ZYDIS_MNEMONIC_VPMOVSXBQ: src_es = 1; dst_es = 8; break;
        case ZYDIS_MNEMONIC_PMOVZXWD: case ZYDIS_MNEMONIC_VPMOVZXWD:
        case ZYDIS_MNEMONIC_PMOVSXWD: case ZYDIS_MNEMONIC_VPMOVSXWD: src_es = 2; dst_es = 4; break;
        case ZYDIS_MNEMONIC_PMOVZXWQ: case ZYDIS_MNEMONIC_VPMOVZXWQ:
        case ZYDIS_MNEMONIC_PMOVSXWQ: case ZYDIS_MNEMONIC_VPMOVSXWQ: src_es = 2; dst_es = 8; break;
        default: src_es = 4; dst_es = 8; break;
        }
        size_t cnt = out_bytes / dst_es;
        for (size_t i = 0; i < cnt; ++i) {
            uint64_t v = 0;
            if (src_es == 1) {
                v = is_sx ? (uint64_t)(int64_t)(int8_t)s0[i] : (uint64_t)s0[i];
            } else if (src_es == 2) {
                uint16_t w; memcpy(&w, s0 + i * 2, 2);
                v = is_sx ? (uint64_t)(int64_t)(int16_t)w : (uint64_t)w;
            } else {
                uint32_t d; memcpy(&d, s0 + i * 4, 4);
                v = is_sx ? (uint64_t)(int64_t)(int32_t)d : (uint64_t)d;
            }
            memcpy(r + i * dst_es, &v, dst_es);
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }

    /* ---- Pack with Saturation ---- */
    case ZYDIS_MNEMONIC_PACKSSWB: case ZYDIS_MNEMONIC_VPACKSSWB:
    case ZYDIS_MNEMONIC_PACKUSWB: case ZYDIS_MNEMONIC_VPACKUSWB:
    case ZYDIS_MNEMONIC_PACKSSDW: case ZYDIS_MNEMONIC_VPACKSSDW:
    case ZYDIS_MNEMONIC_PACKUSDW: case ZYDIS_MNEMONIC_VPACKUSDW: {
        uint8_t a[32], b[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, is_vex ? &ops[1] : &ops[0], next, a);
        cpu_read_op_vec(cpu, is_vex ? &ops[2] : &ops[1], next, b);
        size_t lanes128 = (ops[0].size == 256) ? 2 : 1;
        for (size_t l = 0; l < lanes128; ++l) {
            if (in->mnemonic == ZYDIS_MNEMONIC_PACKSSWB || in->mnemonic == ZYDIS_MNEMONIC_VPACKSSWB) {
                for (size_t i = 0; i < 8; ++i) {
                    int16_t x, y; memcpy(&x, a + l * 16 + i * 2, 2); memcpy(&y, b + l * 16 + i * 2, 2);
                    r[l * 16 + i]     = (uint8_t)sat_s8(x);
                    r[l * 16 + 8 + i] = (uint8_t)sat_s8(y);
                }
            } else if (in->mnemonic == ZYDIS_MNEMONIC_PACKUSWB || in->mnemonic == ZYDIS_MNEMONIC_VPACKUSWB) {
                for (size_t i = 0; i < 8; ++i) {
                    int16_t x, y; memcpy(&x, a + l * 16 + i * 2, 2); memcpy(&y, b + l * 16 + i * 2, 2);
                    r[l * 16 + i]     = sat_u8(x);
                    r[l * 16 + 8 + i] = sat_u8(y);
                }
            } else if (in->mnemonic == ZYDIS_MNEMONIC_PACKSSDW || in->mnemonic == ZYDIS_MNEMONIC_VPACKSSDW) {
                for (size_t i = 0; i < 4; ++i) {
                    int32_t x, y; memcpy(&x, a + l * 16 + i * 4, 4); memcpy(&y, b + l * 16 + i * 4, 4);
                    int16_t vx = sat_s16(x), vy = sat_s16(y);
                    memcpy(r + l * 16 + i * 2,     &vx, 2);
                    memcpy(r + l * 16 + 8 + i * 2, &vy, 2);
                }
            } else {
                for (size_t i = 0; i < 4; ++i) {
                    int32_t x, y; memcpy(&x, a + l * 16 + i * 4, 4); memcpy(&y, b + l * 16 + i * 4, 4);
                    uint16_t vx = sat_u16(x), vy = sat_u16(y);
                    memcpy(r + l * 16 + i * 2,     &vx, 2);
                    memcpy(r + l * 16 + 8 + i * 2, &vy, 2);
                }
            }
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }

    /* ---- Packed Integer Multiply / MADD ---- */
    case ZYDIS_MNEMONIC_PMULLW:   case ZYDIS_MNEMONIC_VPMULLW:
    case ZYDIS_MNEMONIC_PMULHW:   case ZYDIS_MNEMONIC_VPMULHW:
    case ZYDIS_MNEMONIC_PMULHUW:  case ZYDIS_MNEMONIC_VPMULHUW:
    case ZYDIS_MNEMONIC_PMULHRSW: case ZYDIS_MNEMONIC_VPMULHRSW:
    case ZYDIS_MNEMONIC_PMULLD:   case ZYDIS_MNEMONIC_VPMULLD:
    case ZYDIS_MNEMONIC_PMULUDQ:  case ZYDIS_MNEMONIC_VPMULUDQ:
    case ZYDIS_MNEMONIC_PMULDQ:   case ZYDIS_MNEMONIC_VPMULDQ:
    case ZYDIS_MNEMONIC_PMADDWD:  case ZYDIS_MNEMONIC_VPMADDWD:
    case ZYDIS_MNEMONIC_PMADDUBSW: case ZYDIS_MNEMONIC_VPMADDUBSW: {
        uint8_t a[32], b[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, is_vex ? &ops[1] : &ops[0], next, a);
        cpu_read_op_vec(cpu, is_vex ? &ops[2] : &ops[1], next, b);
        size_t bytes = (ops[0].size == 256) ? 32 : 16;
        switch (in->mnemonic) {
        case ZYDIS_MNEMONIC_PMULLW: case ZYDIS_MNEMONIC_VPMULLW:
            for (size_t i = 0; i < bytes; i += 2) { uint16_t x, y; memcpy(&x, a+i, 2); memcpy(&y, b+i, 2); uint16_t v = (uint16_t)(x * y); memcpy(r+i, &v, 2); } break;
        case ZYDIS_MNEMONIC_PMULHW: case ZYDIS_MNEMONIC_VPMULHW:
            for (size_t i = 0; i < bytes; i += 2) { int16_t x, y; memcpy(&x, a+i, 2); memcpy(&y, b+i, 2); int16_t v = (int16_t)(((int32_t)x * (int32_t)y) >> 16); memcpy(r+i, &v, 2); } break;
        case ZYDIS_MNEMONIC_PMULHUW: case ZYDIS_MNEMONIC_VPMULHUW:
            for (size_t i = 0; i < bytes; i += 2) { uint16_t x, y; memcpy(&x, a+i, 2); memcpy(&y, b+i, 2); uint16_t v = (uint16_t)(((uint32_t)x * (uint32_t)y) >> 16); memcpy(r+i, &v, 2); } break;
        case ZYDIS_MNEMONIC_PMULHRSW: case ZYDIS_MNEMONIC_VPMULHRSW:
            for (size_t i = 0; i < bytes; i += 2) { int16_t x, y; memcpy(&x, a+i, 2); memcpy(&y, b+i, 2); int16_t v = (int16_t)((((int32_t)x * (int32_t)y) + 0x4000) >> 15); memcpy(r+i, &v, 2); } break;
        case ZYDIS_MNEMONIC_PMULLD: case ZYDIS_MNEMONIC_VPMULLD:
            for (size_t i = 0; i < bytes; i += 4) { uint32_t x, y; memcpy(&x, a+i, 4); memcpy(&y, b+i, 4); uint32_t v = x * y; memcpy(r+i, &v, 4); } break;
        case ZYDIS_MNEMONIC_PMULUDQ: case ZYDIS_MNEMONIC_VPMULUDQ:
            for (size_t i = 0; i < bytes; i += 8) { uint32_t x, y; memcpy(&x, a+i, 4); memcpy(&y, b+i, 4); uint64_t v = (uint64_t)x * (uint64_t)y; memcpy(r+i, &v, 8); } break;
        case ZYDIS_MNEMONIC_PMULDQ: case ZYDIS_MNEMONIC_VPMULDQ:
            for (size_t i = 0; i < bytes; i += 8) { int32_t x, y; memcpy(&x, a+i, 4); memcpy(&y, b+i, 4); int64_t v = (int64_t)x * (int64_t)y; memcpy(r+i, &v, 8); } break;
        case ZYDIS_MNEMONIC_PMADDWD: case ZYDIS_MNEMONIC_VPMADDWD:
            for (size_t i = 0; i < bytes; i += 4) {
                int16_t x0, x1, y0, y1;
                memcpy(&x0, a+i, 2); memcpy(&x1, a+i+2, 2);
                memcpy(&y0, b+i, 2); memcpy(&y1, b+i+2, 2);
                int32_t v = (int32_t)x0 * (int32_t)y0 + (int32_t)x1 * (int32_t)y1;
                memcpy(r+i, &v, 4);
            } break;
        default: /* PMADDUBSW */
            for (size_t i = 0; i < bytes; i += 2) {
                int32_t v = (int32_t)a[i] * (int32_t)(int8_t)b[i] + (int32_t)a[i+1] * (int32_t)(int8_t)b[i+1];
                int16_t s = sat_s16(v);
                memcpy(r+i, &s, 2);
            } break;
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }

    /* ---- Packed Average / SAD / Abs / Sign / PHMINPOSUW ---- */
    case ZYDIS_MNEMONIC_PAVGB: case ZYDIS_MNEMONIC_VPAVGB:
    case ZYDIS_MNEMONIC_PAVGW: case ZYDIS_MNEMONIC_VPAVGW: {
        uint8_t a[32], b[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, is_vex ? &ops[1] : &ops[0], next, a);
        cpu_read_op_vec(cpu, is_vex ? &ops[2] : &ops[1], next, b);
        size_t bytes = (ops[0].size == 256) ? 32 : 16;
        if (in->mnemonic == ZYDIS_MNEMONIC_PAVGB || in->mnemonic == ZYDIS_MNEMONIC_VPAVGB) {
            for (size_t i = 0; i < bytes; ++i) r[i] = (uint8_t)(((uint32_t)a[i] + (uint32_t)b[i] + 1u) >> 1);
        } else {
            for (size_t i = 0; i < bytes; i += 2) {
                uint16_t x, y; memcpy(&x, a+i, 2); memcpy(&y, b+i, 2);
                uint16_t v = (uint16_t)(((uint32_t)x + (uint32_t)y + 1u) >> 1);
                memcpy(r+i, &v, 2);
            }
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_PSADBW: case ZYDIS_MNEMONIC_VPSADBW: {
        uint8_t a[32], b[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, is_vex ? &ops[1] : &ops[0], next, a);
        cpu_read_op_vec(cpu, is_vex ? &ops[2] : &ops[1], next, b);
        size_t qwords = (ops[0].size == 256) ? 4 : 2;
        for (size_t q = 0; q < qwords; ++q) {
            uint16_t sum = 0;
            for (size_t i = 0; i < 8; ++i) {
                int d = (int)a[q * 8 + i] - (int)b[q * 8 + i];
                sum = (uint16_t)(sum + (uint16_t)(d < 0 ? -d : d));
            }
            memcpy(r + q * 8, &sum, 2);
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_PABSB: case ZYDIS_MNEMONIC_VPABSB:
    case ZYDIS_MNEMONIC_PABSW: case ZYDIS_MNEMONIC_VPABSW:
    case ZYDIS_MNEMONIC_PABSD: case ZYDIS_MNEMONIC_VPABSD: {
        uint8_t s0[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, &ops[1], next, s0);
        size_t bytes = (ops[0].size == 256) ? 32 : 16;
        if (in->mnemonic == ZYDIS_MNEMONIC_PABSB || in->mnemonic == ZYDIS_MNEMONIC_VPABSB) {
            for (size_t i = 0; i < bytes; ++i) { int8_t x = (int8_t)s0[i]; r[i] = (x < 0) ? (uint8_t)(-(int)x) : (uint8_t)x; }
        } else if (in->mnemonic == ZYDIS_MNEMONIC_PABSW || in->mnemonic == ZYDIS_MNEMONIC_VPABSW) {
            for (size_t i = 0; i < bytes; i += 2) { int16_t x; memcpy(&x, s0+i, 2); uint16_t v = (x < 0) ? (uint16_t)(-(int32_t)x) : (uint16_t)x; memcpy(r+i, &v, 2); }
        } else {
            for (size_t i = 0; i < bytes; i += 4) { int32_t x; memcpy(&x, s0+i, 4); uint32_t v = (x < 0) ? (uint32_t)(-(int64_t)x) : (uint32_t)x; memcpy(r+i, &v, 4); }
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_PSIGNB: case ZYDIS_MNEMONIC_VPSIGNB:
    case ZYDIS_MNEMONIC_PSIGNW: case ZYDIS_MNEMONIC_VPSIGNW:
    case ZYDIS_MNEMONIC_PSIGND: case ZYDIS_MNEMONIC_VPSIGND: {
        uint8_t a[32], b[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, is_vex ? &ops[1] : &ops[0], next, a);
        cpu_read_op_vec(cpu, is_vex ? &ops[2] : &ops[1], next, b);
        size_t bytes = (ops[0].size == 256) ? 32 : 16;
        if (in->mnemonic == ZYDIS_MNEMONIC_PSIGNB || in->mnemonic == ZYDIS_MNEMONIC_VPSIGNB) {
            for (size_t i = 0; i < bytes; ++i) {
                int8_t x = (int8_t)a[i], y = (int8_t)b[i];
                r[i] = (y < 0) ? (uint8_t)(-(int)x) : (y == 0 ? 0u : (uint8_t)x);
            }
        } else if (in->mnemonic == ZYDIS_MNEMONIC_PSIGNW || in->mnemonic == ZYDIS_MNEMONIC_VPSIGNW) {
            for (size_t i = 0; i < bytes; i += 2) {
                int16_t x, y; memcpy(&x, a+i, 2); memcpy(&y, b+i, 2);
                uint16_t v = (y < 0) ? (uint16_t)(-(int32_t)x) : (y == 0 ? 0u : (uint16_t)x);
                memcpy(r+i, &v, 2);
            }
        } else {
            for (size_t i = 0; i < bytes; i += 4) {
                int32_t x, y; memcpy(&x, a+i, 4); memcpy(&y, b+i, 4);
                uint32_t v = (y < 0) ? (uint32_t)(-(int64_t)x) : (y == 0 ? 0u : (uint32_t)x);
                memcpy(r+i, &v, 4);
            }
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_PHMINPOSUW: case ZYDIS_MNEMONIC_VPHMINPOSUW: {
        uint8_t s0[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, &ops[1], next, s0);
        uint16_t minv = 0xFFFFu, mini = 0u;
        for (uint16_t i = 0; i < 8u; ++i) {
            uint16_t x; memcpy(&x, s0 + i * 2u, 2);
            if (i == 0u || x < minv) { minv = x; mini = i; }
        }
        memcpy(r + 0, &minv, 2);
        memcpy(r + 2, &mini, 2);
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }

    /* ---- Packed FP <-> Int / FP <-> FP / F16C Conversions ---- */
    case ZYDIS_MNEMONIC_CVTDQ2PS: case ZYDIS_MNEMONIC_VCVTDQ2PS: {
        uint8_t s0[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, &ops[1], next, s0);
        size_t lanes = (ops[0].size == 256) ? 8 : 4;
        for (size_t i = 0; i < lanes; ++i) {
            int32_t iv; memcpy(&iv, s0 + i * 4, 4);
            float f = (float)iv;
            memcpy(r + i * 4, &f, 4);
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_CVTTPS2DQ: case ZYDIS_MNEMONIC_VCVTTPS2DQ:
    case ZYDIS_MNEMONIC_CVTPS2DQ:  case ZYDIS_MNEMONIC_VCVTPS2DQ: {
        uint8_t s0[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, &ops[1], next, s0);
        int trunc_m = (in->mnemonic == ZYDIS_MNEMONIC_CVTTPS2DQ || in->mnemonic == ZYDIS_MNEMONIC_VCVTTPS2DQ);
        size_t lanes = (ops[0].size == 256) ? 8 : 4;
        for (size_t i = 0; i < lanes; ++i) {
            float f; memcpy(&f, s0 + i * 4, 4);
            int32_t iv = x86_f32_to_i32(f, trunc_m, cpu->mxcsr);
            memcpy(r + i * 4, &iv, 4);
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_CVTPS2PD: case ZYDIS_MNEMONIC_VCVTPS2PD: {
        uint8_t s0[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, &ops[1], next, s0);
        size_t lanes = (ops[0].size == 256) ? 4 : 2;
        for (size_t i = 0; i < lanes; ++i) {
            float f; memcpy(&f, s0 + i * 4, 4);
            double d = (double)f;
            memcpy(r + i * 8, &d, 8);
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_CVTPD2PS: case ZYDIS_MNEMONIC_VCVTPD2PS: {
        uint8_t s0[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, &ops[1], next, s0);
        size_t lanes = (ops[1].size == 256) ? 4 : 2;
        for (size_t i = 0; i < lanes; ++i) {
            double d; memcpy(&d, s0 + i * 8, 8);
            float f = (float)d;
            memcpy(r + i * 4, &f, 4);
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_CVTDQ2PD: case ZYDIS_MNEMONIC_VCVTDQ2PD: {
        uint8_t s0[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, &ops[1], next, s0);
        size_t lanes = (ops[0].size == 256) ? 4 : 2;
        for (size_t i = 0; i < lanes; ++i) {
            int32_t iv; memcpy(&iv, s0 + i * 4, 4);
            double d = (double)iv;
            memcpy(r + i * 8, &d, 8);
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_CVTTPD2DQ: case ZYDIS_MNEMONIC_VCVTTPD2DQ:
    case ZYDIS_MNEMONIC_CVTPD2DQ:  case ZYDIS_MNEMONIC_VCVTPD2DQ: {
        uint8_t s0[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, &ops[1], next, s0);
        int trunc_m = (in->mnemonic == ZYDIS_MNEMONIC_CVTTPD2DQ || in->mnemonic == ZYDIS_MNEMONIC_VCVTTPD2DQ);
        size_t lanes = (ops[1].size == 256) ? 4 : 2;
        for (size_t i = 0; i < lanes; ++i) {
            double d; memcpy(&d, s0 + i * 8, 8);
            int32_t iv = x86_f64_to_i32(d, trunc_m, cpu->mxcsr);
            memcpy(r + i * 4, &iv, 4);
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_VCVTPH2PS: {
        uint8_t s0[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, &ops[1], next, s0);
        size_t lanes = (ops[0].size == 256) ? 8 : 4;
        for (size_t i = 0; i < lanes; ++i) {
            uint16_t h; memcpy(&h, s0 + i * 2, 2);
            float f = x86_f16_to_f32(h);
            memcpy(r + i * 4, &f, 4);
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, 1);
        return 0;
    }
    case ZYDIS_MNEMONIC_VCVTPS2PH: {
        uint8_t s0[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, &ops[1], next, s0);
        uint8_t imm = (uint8_t)ops[2].imm.value.u;
        size_t lanes = (ops[1].size == 256) ? 8 : 4;
        for (size_t i = 0; i < lanes; ++i) {
            float f; memcpy(&f, s0 + i * 4, 4);
            uint16_t h = x86_f32_to_f16(f, imm, cpu->mxcsr);
            memcpy(r + i * 2, &h, 2);
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, 1);
        return 0;
    }

    /* ---- AMD SSE4A INSERTQ / EXTRQ ---- */
    case ZYDIS_MNEMONIC_EXTRQ: {
        uint8_t a[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, &ops[0], next, a);
        uint64_t val = 0; memcpy(&val, a, 8);
        unsigned len, idx;
        if (in->operand_count_visible == 3) {
            len = (unsigned)(ops[1].imm.value.u & 0x3Fu);
            idx = (unsigned)(ops[2].imm.value.u & 0x3Fu);
        } else {
            uint8_t b[32]; cpu_read_op_vec(cpu, &ops[1], next, b);
            len = b[0] & 0x3Fu;
            idx = b[1] & 0x3Fu;
        }
        if (len == 0u) len = 64u;
        uint64_t res = (idx < 64u) ? ((val >> idx) & x86_mask_bits(len)) : 0u;
        memcpy(r, &res, 8);
        memcpy(r + 8, a + 8, 8);
        cpu_write_op_vec(cpu, &ops[0], next, r, 0);
        return 0;
    }
    case ZYDIS_MNEMONIC_INSERTQ: {
        uint8_t a[32], b[32];
        cpu_read_op_vec(cpu, &ops[0], next, a);
        cpu_read_op_vec(cpu, &ops[1], next, b);
        uint64_t dst = 0, src = 0;
        memcpy(&dst, a, 8); memcpy(&src, b, 8);
        unsigned len, idx;
        if (in->operand_count_visible == 4) {
            len = (unsigned)(ops[2].imm.value.u & 0x3Fu);
            idx = (unsigned)(ops[3].imm.value.u & 0x3Fu);
        } else {
            len = b[8] & 0x3Fu;
            idx = b[9] & 0x3Fu;
        }
        if (len == 0u) len = 64u;
        if (idx < 64u) {
            uint64_t m = x86_mask_bits(len);
            dst = (dst & ~(m << idx)) | ((src & m) << idx);
        }
        memcpy(a, &dst, 8);
        cpu_write_op_vec(cpu, &ops[0], next, a, 0);
        return 0;
    }

    /* ---- AES-NI / AVX-AES (native Apple Silicon ARMv8 Crypto) & PCLMULQDQ ---- */
    case ZYDIS_MNEMONIC_AESENC:     case ZYDIS_MNEMONIC_VAESENC:
    case ZYDIS_MNEMONIC_AESENCLAST: case ZYDIS_MNEMONIC_VAESENCLAST:
    case ZYDIS_MNEMONIC_AESDEC:     case ZYDIS_MNEMONIC_VAESDEC:
    case ZYDIS_MNEMONIC_AESDECLAST: case ZYDIS_MNEMONIC_VAESDECLAST: {
        uint8_t a[32], b[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, is_vex ? &ops[1] : &ops[0], next, a);
        cpu_read_op_vec(cpu, is_vex ? &ops[2] : &ops[1], next, b);
        size_t lanes = (ops[0].size == 256) ? 2 : 1;
        uint8x16_t zero = vdupq_n_u8(0);
        for (size_t i = 0; i < lanes; ++i) {
            uint8x16_t st = vld1q_u8(a + i * 16);
            uint8x16_t rk = vld1q_u8(b + i * 16);
            uint8x16_t res;
            if (in->mnemonic == ZYDIS_MNEMONIC_AESENC || in->mnemonic == ZYDIS_MNEMONIC_VAESENC) {
                res = veorq_u8(vaesmcq_u8(vaeseq_u8(st, zero)), rk);
            } else if (in->mnemonic == ZYDIS_MNEMONIC_AESENCLAST || in->mnemonic == ZYDIS_MNEMONIC_VAESENCLAST) {
                res = veorq_u8(vaeseq_u8(st, zero), rk);
            } else if (in->mnemonic == ZYDIS_MNEMONIC_AESDEC || in->mnemonic == ZYDIS_MNEMONIC_VAESDEC) {
                res = veorq_u8(vaesimcq_u8(vaesdq_u8(st, zero)), rk);
            } else {
                res = veorq_u8(vaesdq_u8(st, zero), rk);
            }
            vst1q_u8(r + i * 16, res);
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_AESIMC: case ZYDIS_MNEMONIC_VAESIMC: {
        uint8_t s0[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, &ops[1], next, s0);
        uint8x16_t res = vaesimcq_u8(vld1q_u8(s0));
        vst1q_u8(r, res);
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_AESKEYGENASSIST: case ZYDIS_MNEMONIC_VAESKEYGENASSIST: {
        uint8_t s0[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, &ops[1], next, s0);
        uint32_t rcon = (uint32_t)(ops[2].imm.value.u & 0xFFu);
        uint32_t x1, x3;
        memcpy(&x1, s0 + 4, 4);
        memcpy(&x3, s0 + 12, 4);
        uint32_t s1 = x86_aes_subword(x1);
        uint32_t s3 = x86_aes_subword(x3);
        uint32_t out0 = s1;
        uint32_t out1 = ((s1 >> 8) | (s1 << 24)) ^ rcon;
        uint32_t out2 = s3;
        uint32_t out3 = ((s3 >> 8) | (s3 << 24)) ^ rcon;
        memcpy(r + 0,  &out0, 4);
        memcpy(r + 4,  &out1, 4);
        memcpy(r + 8,  &out2, 4);
        memcpy(r + 12, &out3, 4);
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }
    case ZYDIS_MNEMONIC_PCLMULQDQ: case ZYDIS_MNEMONIC_VPCLMULQDQ: {
        uint8_t a[32], b[32], r[32];
        memset(r, 0, 32);
        cpu_read_op_vec(cpu, is_vex ? &ops[1] : &ops[0], next, a);
        cpu_read_op_vec(cpu, is_vex ? &ops[2] : &ops[1], next, b);
        uint8_t imm = (uint8_t)(is_vex ? ops[3].imm.value.u : ops[2].imm.value.u);
        size_t lanes = (ops[0].size == 256) ? 2 : 1;
        for (size_t i = 0; i < lanes; ++i) {
            uint64_t x, y;
            memcpy(&x, a + i * 16 + ((imm & 0x01u) ? 8 : 0), 8);
            memcpy(&y, b + i * 16 + ((imm & 0x10u) ? 8 : 0), 8);
            poly128_t prod = vmull_p64((poly64_t)x, (poly64_t)y);
            memcpy(r + i * 16, &prod, 16);
        }
        cpu_write_op_vec(cpu, &ops[0], next, r, is_vex);
        return 0;
    }

    default:
        if (jit_helper_x87(cpu, in, ops, next) == 0) return 0;
        break;
    }

    return -1;
}

#endif /* BB_JIT_ARM64_OPS_H */
