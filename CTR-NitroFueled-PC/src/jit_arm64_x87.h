/* Complete x87 FPU instruction emulation for the native ARM64 JIT backend.
 *
 * Primarily exercised by PS4 linked libc.prx (strtod / strtold / printf / long double
 * helpers). Supports 32-bit float, 64-bit double, and 80-bit IEEE-754 extended
 * precision (tbyte) loads/stores with bit-exact 80-bit preservation across stack
 * copies and 64-bit integer loads (fild qword). */
#ifndef BB_JIT_ARM64_X87_H
#define BB_JIT_ARM64_X87_H

#include "guest_cpu.h"
#include <Zydis/Zydis.h>
#include <math.h>
#include <stdint.h>
#include <string.h>

static inline int x87_reg_idx(ZydisRegister reg) {
    if (reg >= ZYDIS_REGISTER_ST0 && reg <= ZYDIS_REGISTER_ST7) {
        return (int)(reg - ZYDIS_REGISTER_ST0);
    }
    return -1;
}

static inline GuestX87Slot *x87_slot(GuestCpuState *cpu, int i) {
    return &cpu->x87_st[(cpu->x87_top + (uint8_t)i) & 7u];
}

static inline void x87_sync_top_to_fsw(GuestCpuState *cpu) {
    cpu->fsw = (uint16_t)((cpu->fsw & ~0x3800u) | ((uint16_t)(cpu->x87_top & 7u) << 11));
}

static inline void x87_set_tag(GuestCpuState *cpu, uint8_t phys, uint16_t tag) {
    unsigned shift = (unsigned)(phys & 7u) * 2u;
    cpu->ftw = (uint16_t)((cpu->ftw & ~(uint16_t)(3u << shift)) | ((tag & 3u) << shift));
}

static inline uint16_t x87_classify_tag(double v) {
    if (v == 0.0) return 1u; /* Zero */
    if (!isfinite(v)) return 2u; /* Special (Inf / NaN) */
    return 0u; /* Valid */
}

static inline double x87_f80_to_f64(uint64_t mant, uint16_t se) {
    uint64_t sign = (uint64_t)(se >> 15) << 63;
    uint32_t exp  = se & 0x7FFFu;
    uint64_t bits = sign;

    if (exp == 0x7FFFu) {
        if ((mant & ~UINT64_C(0x8000000000000000)) == 0u) {
            bits = sign | UINT64_C(0x7FF0000000000000);
        } else {
            uint64_t frac = (mant >> 11) & UINT64_C(0x0007FFFFFFFFFFFF);
            bits = sign | UINT64_C(0x7FF8000000000000) | frac;
        }
    } else if (mant == 0u || exp == 0u) {
        bits = sign; /* ±0.0 (80-bit subnormals underflow double) */
    } else {
        int e = (int)exp - 16383;
        if ((mant & UINT64_C(0x8000000000000000)) == 0u) {
            int lz = __builtin_clzll(mant);
            mant <<= lz;
            e -= lz;
        }
        int de = e + 1023;
        if (de >= 0x7FF) {
            bits = sign | UINT64_C(0x7FF0000000000000);
        } else if (de <= 0) {
            if (de >= -52) {
                unsigned sh = (unsigned)(12 - de);
                if (sh == 64u) {
                    bits = sign | ((mant > UINT64_C(0x8000000000000000)) ? 1u : 0u);
                } else {
                    uint64_t q = mant >> sh;
                    uint64_t half = UINT64_C(1) << (sh - 1u);
                    uint64_t rem = mant & ((UINT64_C(1) << sh) - 1u);
                    if (rem > half || (rem == half && (q & 1u))) ++q;
                    bits = sign | q;
                }
            }
        } else {
            uint64_t frac = (mant >> 11) & UINT64_C(0x000FFFFFFFFFFFFF);
            uint64_t rem = mant & 0x7FFu;
            if (rem > 0x400u || (rem == 0x400u && (frac & 1u))) {
                ++frac;
                if (frac == (UINT64_C(1) << 52)) {
                    frac = 0;
                    ++de;
                }
            }
            if (de >= 0x7FF) {
                bits = sign | UINT64_C(0x7FF0000000000000);
            } else {
                bits = sign | ((uint64_t)de << 52) | frac;
            }
        }
    }
    double out;
    memcpy(&out, &bits, 8);
    return out;
}

static inline void x87_f64_to_f80(double d, uint64_t *out_mant, uint16_t *out_se) {
    uint64_t bits;
    memcpy(&bits, &d, 8);
    uint16_t sign = (uint16_t)((bits >> 48) & 0x8000u);
    uint32_t exp  = (uint32_t)((bits >> 52) & 0x7FFu);
    uint64_t frac = bits & UINT64_C(0x000FFFFFFFFFFFFF);

    if (exp == 0u) {
        if (frac == 0u) {
            *out_mant = 0u;
            *out_se = sign;
        } else {
            int lz = __builtin_clzll(frac);
            *out_mant = frac << lz;
            *out_se = (uint16_t)(sign | (uint16_t)(16383 - 1022 - (lz - 11)));
        }
    } else if (exp == 0x7FFu) {
        *out_se = (uint16_t)(sign | 0x7FFFu);
        *out_mant = UINT64_C(0x8000000000000000) | (frac << 11);
    } else {
        *out_se = (uint16_t)(sign | (uint16_t)(exp + (16383u - 1023u)));
        *out_mant = UINT64_C(0x8000000000000000) | (frac << 11);
    }
}

static inline GuestX87Slot x87_make_f64(double v) {
    GuestX87Slot s;
    memset(&s, 0, sizeof(s));
    s.val = v;
    return s;
}

static inline GuestX87Slot x87_make_f80(uint64_t mant, uint16_t se) {
    GuestX87Slot s;
    memset(&s, 0, sizeof(s));
    s.val = x87_f80_to_f64(mant, se);
    s.raw_mant = mant;
    s.raw_se = se;
    s.raw_valid = 1u;
    return s;
}

static inline GuestX87Slot x87_make_i64(int64_t iv) {
    GuestX87Slot s;
    memset(&s, 0, sizeof(s));
    s.val = (double)iv;
    s.raw_valid = 1u;
    if (iv != 0) {
        uint16_t sign = (iv < 0) ? 0x8000u : 0u;
        uint64_t mag = (iv < 0) ? ((uint64_t)(-(iv + 1)) + 1u) : (uint64_t)iv;
        int lz = __builtin_clzll(mag);
        s.raw_mant = mag << lz;
        s.raw_se = (uint16_t)(sign | (uint16_t)(16383 + 63 - lz));
    }
    return s;
}

static inline void x87_push_slot(GuestCpuState *cpu, GuestX87Slot s) {
    cpu->x87_top = (uint8_t)((cpu->x87_top - 1u) & 7u);
    cpu->x87_st[cpu->x87_top] = s;
    x87_set_tag(cpu, cpu->x87_top, x87_classify_tag(s.val));
    x87_sync_top_to_fsw(cpu);
}

static inline void x87_push_f64(GuestCpuState *cpu, double v) {
    x87_push_slot(cpu, x87_make_f64(v));
}

static inline void x87_pop(GuestCpuState *cpu) {
    x87_set_tag(cpu, cpu->x87_top, 3u); /* Empty */
    cpu->x87_top = (uint8_t)((cpu->x87_top + 1u) & 7u);
    x87_sync_top_to_fsw(cpu);
}

static inline void x87_write_slot(GuestCpuState *cpu, int i, GuestX87Slot s) {
    uint8_t phys = (uint8_t)((cpu->x87_top + (uint8_t)i) & 7u);
    cpu->x87_st[phys] = s;
    x87_set_tag(cpu, phys, x87_classify_tag(s.val));
}

static inline void x87_write_f64(GuestCpuState *cpu, int i, double v) {
    x87_write_slot(cpu, i, x87_make_f64(v));
}

static inline double x87_round_val(double x, uint16_t fcw, int force_trunc) {
    uint8_t rc = force_trunc ? 3u : (uint8_t)((fcw >> 10) & 3u);
    return x86_round_f64(x, rc, 0u);
}

static inline int64_t x87_slot_to_i64(const GuestX87Slot *s, uint16_t fcw, int force_trunc) {
    if (s->raw_valid) {
        uint16_t sign = (s->raw_se >> 15) & 1u;
        uint32_t exp  = s->raw_se & 0x7FFFu;
        if (exp == 0x7FFFu) return INT64_MIN;
        if (s->raw_mant == 0u || exp == 0u) return 0;
        int e = (int)exp - 16383;
        if (e >= 63) {
            if (sign && e == 63 && s->raw_mant == UINT64_C(0x8000000000000000)) return INT64_MIN;
            return INT64_MIN;
        }
        if (e >= 53) {
            /* Exact integer in [2^53, 2^63): shift raw_mant right by (63 - e). */
            uint64_t mag = s->raw_mant >> (63 - e);
            return sign ? -(int64_t)mag : (int64_t)mag;
        }
    }
    if (!isfinite(s->val)) return INT64_MIN;
    double r = x87_round_val(s->val, fcw, force_trunc);
    if (r >= 9223372036854775808.0 || r < -9223372036854775808.0) return INT64_MIN;
    return (int64_t)r;
}

static inline void x87_store_mem_fp(const GuestCpuState *cpu, const ZydisDecodedOperand *op,
                                    uint64_t next, const GuestX87Slot *s) {
    uint64_t ea = cpu_calc_ea(cpu, op, next);
    if (op->size == 32) {
        float f = (float)s->val;
        memcpy((void *)(uintptr_t)ea, &f, 4);
    } else if (op->size == 64) {
        double d = s->val;
        memcpy((void *)(uintptr_t)ea, &d, 8);
    } else {
        uint64_t mant = 0;
        uint16_t se = 0;
        if (s->raw_valid) {
            mant = s->raw_mant;
            se = s->raw_se;
        } else {
            x87_f64_to_f80(s->val, &mant, &se);
        }
        uint8_t buf[10];
        memcpy(buf, &mant, 8);
        memcpy(buf + 8, &se, 2);
        memcpy((void *)(uintptr_t)ea, buf, 10);
    }
}

static inline GuestX87Slot x87_load_mem_fp(const GuestCpuState *cpu, const ZydisDecodedOperand *op, uint64_t next) {
    uint64_t ea = cpu_calc_ea(cpu, op, next);
    if (op->size == 32) {
        float f;
        memcpy(&f, (const void *)(uintptr_t)ea, 4);
        return x87_make_f64((double)f);
    }
    if (op->size == 64) {
        double d;
        memcpy(&d, (const void *)(uintptr_t)ea, 8);
        return x87_make_f64(d);
    }
    uint8_t buf[10];
    memcpy(buf, (const void *)(uintptr_t)ea, 10);
    uint64_t mant;
    uint16_t se;
    memcpy(&mant, buf, 8);
    memcpy(&se, buf + 8, 2);
    return x87_make_f80(mant, se);
}

static inline int64_t x87_load_mem_int(const GuestCpuState *cpu, const ZydisDecodedOperand *op, uint64_t next) {
    uint64_t ea = cpu_calc_ea(cpu, op, next);
    if (op->size == 16) {
        int16_t v; memcpy(&v, (const void *)(uintptr_t)ea, 2); return (int64_t)v;
    }
    if (op->size == 32) {
        int32_t v; memcpy(&v, (const void *)(uintptr_t)ea, 4); return (int64_t)v;
    }
    int64_t v; memcpy(&v, (const void *)(uintptr_t)ea, 8); return v;
}

static inline void x87_set_fsw_cmp(GuestCpuState *cpu, double a, double b) {
    /* C3=bit14, C2=bit10, C1=bit9, C0=bit8 */
    cpu->fsw &= (uint16_t)~0x4700u;
    if (isnan(a) || isnan(b)) {
        cpu->fsw |= 0x4500u; /* C3=1, C2=1, C0=1 */
    } else if (a < b) {
        cpu->fsw |= 0x0100u; /* C0=1 */
    } else if (a == b) {
        cpu->fsw |= 0x4000u; /* C3=1 */
    }
}

static inline void x87_set_rflags_cmp(GuestCpuState *cpu, double a, double b) {
    cpu->rflags &= ~(GUEST_RFLAG_ZF | GUEST_RFLAG_PF | GUEST_RFLAG_CF |
                     GUEST_RFLAG_OF | GUEST_RFLAG_SF | GUEST_RFLAG_AF);
    if (isnan(a) || isnan(b)) {
        cpu->rflags |= GUEST_RFLAG_ZF | GUEST_RFLAG_PF | GUEST_RFLAG_CF;
    } else if (a < b) {
        cpu->rflags |= GUEST_RFLAG_CF;
    } else if (a == b) {
        cpu->rflags |= GUEST_RFLAG_ZF;
    }
}

static inline int jit_helper_x87(GuestCpuState *cpu,
                                 const ZydisDecodedInstruction *in,
                                 const ZydisDecodedOperand *ops,
                                 uint64_t next) {
    switch (in->mnemonic) {
    /* ---- Loads & Constants ---- */
    case ZYDIS_MNEMONIC_FLD: {
        GuestX87Slot s;
        if (ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY) {
            s = x87_load_mem_fp(cpu, &ops[0], next);
        } else {
            int idx = x87_reg_idx(ops[0].reg.value);
            s = *x87_slot(cpu, idx >= 0 ? idx : 0);
        }
        x87_push_slot(cpu, s);
        return 0;
    }
    case ZYDIS_MNEMONIC_FILD: {
        int64_t iv = x87_load_mem_int(cpu, &ops[0], next);
        x87_push_slot(cpu, x87_make_i64(iv));
        return 0;
    }
    case ZYDIS_MNEMONIC_FLDZ:   x87_push_f64(cpu, 0.0); return 0;
    case ZYDIS_MNEMONIC_FLD1:   x87_push_f64(cpu, 1.0); return 0;
    case ZYDIS_MNEMONIC_FLDPI:  x87_push_f64(cpu, 3.14159265358979323846); return 0;
    case ZYDIS_MNEMONIC_FLDL2T: x87_push_f64(cpu, 3.32192809488736234787); return 0;
    case ZYDIS_MNEMONIC_FLDL2E: x87_push_f64(cpu, 1.44269504088896340736); return 0;
    case ZYDIS_MNEMONIC_FLDLG2: x87_push_f64(cpu, 0.30102999566398119521); return 0;
    case ZYDIS_MNEMONIC_FLDLN2: x87_push_f64(cpu, 0.69314718055994530942); return 0;

    /* ---- Stores ---- */
    case ZYDIS_MNEMONIC_FST:
    case ZYDIS_MNEMONIC_FSTP:
    case ZYDIS_MNEMONIC_FSTPNCE: {
        GuestX87Slot top_val = *x87_slot(cpu, 0);
        if (ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY) {
            x87_store_mem_fp(cpu, &ops[0], next, &top_val);
        } else {
            int idx = x87_reg_idx(ops[0].reg.value);
            if (idx >= 0) x87_write_slot(cpu, idx, top_val);
        }
        if (in->mnemonic != ZYDIS_MNEMONIC_FST) x87_pop(cpu);
        return 0;
    }
    case ZYDIS_MNEMONIC_FIST:
    case ZYDIS_MNEMONIC_FISTP:
    case ZYDIS_MNEMONIC_FISTTP: {
        int force_trunc = (in->mnemonic == ZYDIS_MNEMONIC_FISTTP);
        uint64_t ea = cpu_calc_ea(cpu, &ops[0], next);
        const GuestX87Slot *s = x87_slot(cpu, 0);
        if (ops[0].size == 16) {
            double r = isfinite(s->val) ? x87_round_val(s->val, cpu->fcw, force_trunc) : 1e30;
            int16_t iv = (r >= 32768.0 || r < -32768.0) ? INT16_MIN : (int16_t)r;
            memcpy((void *)(uintptr_t)ea, &iv, 2);
        } else if (ops[0].size == 32) {
            double r = isfinite(s->val) ? x87_round_val(s->val, cpu->fcw, force_trunc) : 1e30;
            int32_t iv = (r >= 2147483648.0 || r < -2147483648.0) ? INT32_MIN : (int32_t)r;
            memcpy((void *)(uintptr_t)ea, &iv, 4);
        } else {
            int64_t iv = x87_slot_to_i64(s, cpu->fcw, force_trunc);
            memcpy((void *)(uintptr_t)ea, &iv, 8);
        }
        if (in->mnemonic != ZYDIS_MNEMONIC_FIST) x87_pop(cpu);
        return 0;
    }

    /* ---- Binary FP & Int Arithmetic ---- */
    case ZYDIS_MNEMONIC_FADD:  case ZYDIS_MNEMONIC_FADDP:  case ZYDIS_MNEMONIC_FIADD:
    case ZYDIS_MNEMONIC_FSUB:  case ZYDIS_MNEMONIC_FSUBP:  case ZYDIS_MNEMONIC_FISUB:
    case ZYDIS_MNEMONIC_FSUBR: case ZYDIS_MNEMONIC_FSUBRP: case ZYDIS_MNEMONIC_FISUBR:
    case ZYDIS_MNEMONIC_FMUL:  case ZYDIS_MNEMONIC_FMULP:  case ZYDIS_MNEMONIC_FIMUL:
    case ZYDIS_MNEMONIC_FDIV:  case ZYDIS_MNEMONIC_FDIVP:  case ZYDIS_MNEMONIC_FIDIV:
    case ZYDIS_MNEMONIC_FDIVR: case ZYDIS_MNEMONIC_FDIVRP: case ZYDIS_MNEMONIC_FIDIVR: {
        int pop_after = (in->mnemonic == ZYDIS_MNEMONIC_FADDP  || in->mnemonic == ZYDIS_MNEMONIC_FSUBP ||
                         in->mnemonic == ZYDIS_MNEMONIC_FSUBRP || in->mnemonic == ZYDIS_MNEMONIC_FMULP ||
                         in->mnemonic == ZYDIS_MNEMONIC_FDIVP  || in->mnemonic == ZYDIS_MNEMONIC_FDIVRP);
        int is_int = (in->mnemonic == ZYDIS_MNEMONIC_FIADD  || in->mnemonic == ZYDIS_MNEMONIC_FISUB ||
                      in->mnemonic == ZYDIS_MNEMONIC_FISUBR || in->mnemonic == ZYDIS_MNEMONIC_FIMUL ||
                      in->mnemonic == ZYDIS_MNEMONIC_FIDIV  || in->mnemonic == ZYDIS_MNEMONIC_FIDIVR);
        int dst_i = 0;
        double a, b;
        if (in->operand_count_visible >= 1 && ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY) {
            dst_i = 0;
            a = x87_slot(cpu, 0)->val;
            b = is_int ? (double)x87_load_mem_int(cpu, &ops[0], next)
                       : x87_load_mem_fp(cpu, &ops[0], next).val;
        } else if (in->operand_count_visible >= 2) {
            dst_i = x87_reg_idx(ops[0].reg.value);
            int src_i = x87_reg_idx(ops[1].reg.value);
            if (dst_i < 0) dst_i = 0;
            if (src_i < 0) src_i = 0;
            a = x87_slot(cpu, dst_i)->val;
            b = x87_slot(cpu, src_i)->val;
        } else if (in->operand_count_visible == 1 && ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER) {
            dst_i = x87_reg_idx(ops[0].reg.value);
            if (dst_i < 0) dst_i = 1;
            a = x87_slot(cpu, dst_i)->val;
            b = x87_slot(cpu, 0)->val;
        } else {
            dst_i = 1;
            a = x87_slot(cpu, 1)->val;
            b = x87_slot(cpu, 0)->val;
        }
        double r;
        switch (in->mnemonic) {
        case ZYDIS_MNEMONIC_FADD: case ZYDIS_MNEMONIC_FADDP: case ZYDIS_MNEMONIC_FIADD:
            r = a + b; break;
        case ZYDIS_MNEMONIC_FSUB: case ZYDIS_MNEMONIC_FSUBP: case ZYDIS_MNEMONIC_FISUB:
            r = a - b; break;
        case ZYDIS_MNEMONIC_FSUBR: case ZYDIS_MNEMONIC_FSUBRP: case ZYDIS_MNEMONIC_FISUBR:
            r = b - a; break;
        case ZYDIS_MNEMONIC_FMUL: case ZYDIS_MNEMONIC_FMULP: case ZYDIS_MNEMONIC_FIMUL:
            r = a * b; break;
        case ZYDIS_MNEMONIC_FDIV: case ZYDIS_MNEMONIC_FDIVP: case ZYDIS_MNEMONIC_FIDIV:
            r = a / b; break;
        default:
            r = b / a; break;
        }
        x87_write_f64(cpu, dst_i, r);
        if (pop_after) x87_pop(cpu);
        return 0;
    }

    /* ---- Unary & Transcendental ---- */
    case ZYDIS_MNEMONIC_FABS: {
        GuestX87Slot s = *x87_slot(cpu, 0);
        s.val = fabs(s.val);
        if (s.raw_valid) s.raw_se &= 0x7FFFu;
        x87_write_slot(cpu, 0, s);
        return 0;
    }
    case ZYDIS_MNEMONIC_FCHS: {
        GuestX87Slot s = *x87_slot(cpu, 0);
        s.val = -s.val;
        if (s.raw_valid) s.raw_se ^= 0x8000u;
        x87_write_slot(cpu, 0, s);
        return 0;
    }
    case ZYDIS_MNEMONIC_FSQRT:
        x87_write_f64(cpu, 0, sqrt(x87_slot(cpu, 0)->val));
        return 0;
    case ZYDIS_MNEMONIC_FRNDINT:
        x87_write_f64(cpu, 0, x87_round_val(x87_slot(cpu, 0)->val, cpu->fcw, 0));
        return 0;
    case ZYDIS_MNEMONIC_FSIN:
        cpu->fsw &= (uint16_t)~0x0400u;
        x87_write_f64(cpu, 0, sin(x87_slot(cpu, 0)->val));
        return 0;
    case ZYDIS_MNEMONIC_FCOS:
        cpu->fsw &= (uint16_t)~0x0400u;
        x87_write_f64(cpu, 0, cos(x87_slot(cpu, 0)->val));
        return 0;
    case ZYDIS_MNEMONIC_FSINCOS: {
        double x = x87_slot(cpu, 0)->val;
        cpu->fsw &= (uint16_t)~0x0400u;
        x87_write_f64(cpu, 0, sin(x));
        x87_push_f64(cpu, cos(x));
        return 0;
    }
    case ZYDIS_MNEMONIC_FPTAN: {
        double x = x87_slot(cpu, 0)->val;
        cpu->fsw &= (uint16_t)~0x0400u;
        x87_write_f64(cpu, 0, tan(x));
        x87_push_f64(cpu, 1.0);
        return 0;
    }
    case ZYDIS_MNEMONIC_FPATAN: {
        double x = x87_slot(cpu, 0)->val;
        double y = x87_slot(cpu, 1)->val;
        x87_write_f64(cpu, 1, atan2(y, x));
        x87_pop(cpu);
        return 0;
    }
    case ZYDIS_MNEMONIC_F2XM1:
        x87_write_f64(cpu, 0, exp2(x87_slot(cpu, 0)->val) - 1.0);
        return 0;
    case ZYDIS_MNEMONIC_FYL2X: {
        double x = x87_slot(cpu, 0)->val;
        double y = x87_slot(cpu, 1)->val;
        x87_write_f64(cpu, 1, y * log2(x));
        x87_pop(cpu);
        return 0;
    }
    case ZYDIS_MNEMONIC_FYL2XP1: {
        double x = x87_slot(cpu, 0)->val;
        double y = x87_slot(cpu, 1)->val;
        x87_write_f64(cpu, 1, y * log2(x + 1.0));
        x87_pop(cpu);
        return 0;
    }
    case ZYDIS_MNEMONIC_FSCALE: {
        double x = x87_slot(cpu, 0)->val;
        double s = trunc(x87_slot(cpu, 1)->val);
        int exp_i = (s > 32768.0) ? 32768 : (s < -32768.0) ? -32768 : (int)s;
        x87_write_f64(cpu, 0, ldexp(x, exp_i));
        return 0;
    }
    case ZYDIS_MNEMONIC_FPREM:
    case ZYDIS_MNEMONIC_FPREM1: {
        double a = x87_slot(cpu, 0)->val;
        double b = x87_slot(cpu, 1)->val;
        double r = (in->mnemonic == ZYDIS_MNEMONIC_FPREM) ? fmod(a, b) : remainder(a, b);
        cpu->fsw &= (uint16_t)~0x4700u; /* C2=0 (complete) */
        x87_write_f64(cpu, 0, r);
        return 0;
    }
    case ZYDIS_MNEMONIC_FXTRACT: {
        double x = x87_slot(cpu, 0)->val;
        if (x == 0.0) {
            x87_write_f64(cpu, 0, -INFINITY);
            x87_push_f64(cpu, x);
        } else if (!isfinite(x)) {
            x87_write_f64(cpu, 0, isnan(x) ? x : INFINITY);
            x87_push_f64(cpu, x);
        } else {
            int e = 0;
            double m = frexp(x, &e); /* m in [0.5, 1.0), x = m * 2^e = (2m) * 2^(e-1) */
            x87_write_f64(cpu, 0, (double)(e - 1));
            x87_push_f64(cpu, m * 2.0);
        }
        return 0;
    }

    /* ---- Comparisons & Conditional Moves ---- */
    case ZYDIS_MNEMONIC_FCOM:   case ZYDIS_MNEMONIC_FCOMP:  case ZYDIS_MNEMONIC_FCOMPP:
    case ZYDIS_MNEMONIC_FUCOM:  case ZYDIS_MNEMONIC_FUCOMP: case ZYDIS_MNEMONIC_FUCOMPP:
    case ZYDIS_MNEMONIC_FICOM:  case ZYDIS_MNEMONIC_FICOMP:
    case ZYDIS_MNEMONIC_FCOMI:  case ZYDIS_MNEMONIC_FCOMIP:
    case ZYDIS_MNEMONIC_FUCOMI: case ZYDIS_MNEMONIC_FUCOMIP: {
        int is_int = (in->mnemonic == ZYDIS_MNEMONIC_FICOM || in->mnemonic == ZYDIS_MNEMONIC_FICOMP);
        int is_rflags = (in->mnemonic == ZYDIS_MNEMONIC_FCOMI  || in->mnemonic == ZYDIS_MNEMONIC_FCOMIP ||
                         in->mnemonic == ZYDIS_MNEMONIC_FUCOMI || in->mnemonic == ZYDIS_MNEMONIC_FUCOMIP);
        int pops = 0;
        if (in->mnemonic == ZYDIS_MNEMONIC_FCOMPP || in->mnemonic == ZYDIS_MNEMONIC_FUCOMPP) pops = 2;
        else if (in->mnemonic == ZYDIS_MNEMONIC_FCOMP  || in->mnemonic == ZYDIS_MNEMONIC_FUCOMP ||
                 in->mnemonic == ZYDIS_MNEMONIC_FICOMP || in->mnemonic == ZYDIS_MNEMONIC_FCOMIP ||
                 in->mnemonic == ZYDIS_MNEMONIC_FUCOMIP) pops = 1;
        double a = x87_slot(cpu, 0)->val;
        double b;
        if (in->operand_count_visible >= 1 && ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY) {
            b = is_int ? (double)x87_load_mem_int(cpu, &ops[0], next)
                       : x87_load_mem_fp(cpu, &ops[0], next).val;
        } else if (in->operand_count_visible >= 2) {
            int idx = x87_reg_idx(ops[1].reg.value);
            b = x87_slot(cpu, idx >= 0 ? idx : 1)->val;
        } else if (in->operand_count_visible == 1 && ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER) {
            int idx = x87_reg_idx(ops[0].reg.value);
            b = x87_slot(cpu, idx >= 0 ? idx : 1)->val;
        } else {
            b = x87_slot(cpu, 1)->val;
        }
        if (is_rflags) x87_set_rflags_cmp(cpu, a, b);
        else x87_set_fsw_cmp(cpu, a, b);
        for (int p = 0; p < pops; ++p) x87_pop(cpu);
        return 0;
    }
    case ZYDIS_MNEMONIC_FTST:
        x87_set_fsw_cmp(cpu, x87_slot(cpu, 0)->val, 0.0);
        return 0;
    case ZYDIS_MNEMONIC_FXAM: {
        double v = x87_slot(cpu, 0)->val;
        cpu->fsw &= (uint16_t)~0x4700u;
        if (signbit(v)) cpu->fsw |= 0x0200u; /* C1 = sign */
        uint16_t tag = (cpu->ftw >> ((unsigned)(cpu->x87_top & 7u) * 2u)) & 3u;
        if (tag == 3u) {
            cpu->fsw |= 0x4100u; /* Empty: C3=1, C0=1 */
        } else if (isnan(v)) {
            cpu->fsw |= 0x0100u; /* NaN: C0=1 */
        } else if (isinf(v)) {
            cpu->fsw |= 0x0500u; /* Inf: C2=1, C0=1 */
        } else if (v == 0.0) {
            cpu->fsw |= 0x4000u; /* Zero: C3=1 */
        } else if (fpclassify(v) == FP_SUBNORMAL) {
            cpu->fsw |= 0x4400u; /* Denormal: C3=1, C2=1 */
        } else {
            cpu->fsw |= 0x0400u; /* Normal: C2=1 */
        }
        return 0;
    }
    case ZYDIS_MNEMONIC_FCMOVB:  case ZYDIS_MNEMONIC_FCMOVE:
    case ZYDIS_MNEMONIC_FCMOVBE: case ZYDIS_MNEMONIC_FCMOVU:
    case ZYDIS_MNEMONIC_FCMOVNB: case ZYDIS_MNEMONIC_FCMOVNE:
    case ZYDIS_MNEMONIC_FCMOVNBE: case ZYDIS_MNEMONIC_FCMOVNU: {
        uint64_t f = cpu->rflags;
        int cond = 0;
        switch (in->mnemonic) {
        case ZYDIS_MNEMONIC_FCMOVB:   cond = (f & GUEST_RFLAG_CF) != 0; break;
        case ZYDIS_MNEMONIC_FCMOVE:   cond = (f & GUEST_RFLAG_ZF) != 0; break;
        case ZYDIS_MNEMONIC_FCMOVBE:  cond = ((f & GUEST_RFLAG_CF) != 0) || ((f & GUEST_RFLAG_ZF) != 0); break;
        case ZYDIS_MNEMONIC_FCMOVU:   cond = (f & GUEST_RFLAG_PF) != 0; break;
        case ZYDIS_MNEMONIC_FCMOVNB:  cond = (f & GUEST_RFLAG_CF) == 0; break;
        case ZYDIS_MNEMONIC_FCMOVNE:  cond = (f & GUEST_RFLAG_ZF) == 0; break;
        case ZYDIS_MNEMONIC_FCMOVNBE: cond = ((f & GUEST_RFLAG_CF) == 0) && ((f & GUEST_RFLAG_ZF) == 0); break;
        default:                      cond = (f & GUEST_RFLAG_PF) == 0; break;
        }
        if (cond) {
            int src_i = (in->operand_count_visible >= 2) ? x87_reg_idx(ops[1].reg.value) : 1;
            if (src_i >= 0) x87_write_slot(cpu, 0, *x87_slot(cpu, src_i));
        }
        return 0;
    }

    /* ---- Stack & Control ---- */
    case ZYDIS_MNEMONIC_FXCH: {
        int idx = 1;
        if (in->operand_count_visible >= 1 && ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER) {
            int r = x87_reg_idx(ops[0].reg.value);
            if (r >= 0) idx = r;
        }
        GuestX87Slot tmp = *x87_slot(cpu, 0);
        *x87_slot(cpu, 0) = *x87_slot(cpu, idx);
        *x87_slot(cpu, idx) = tmp;
        uint8_t p0 = cpu->x87_top & 7u;
        uint8_t pi = (uint8_t)((cpu->x87_top + (uint8_t)idx) & 7u);
        uint16_t t0 = (cpu->ftw >> (p0 * 2u)) & 3u;
        uint16_t ti = (cpu->ftw >> (pi * 2u)) & 3u;
        x87_set_tag(cpu, p0, ti);
        x87_set_tag(cpu, pi, t0);
        return 0;
    }
    case ZYDIS_MNEMONIC_FFREE:
    case ZYDIS_MNEMONIC_FFREEP: {
        int idx = (in->operand_count_visible >= 1) ? x87_reg_idx(ops[0].reg.value) : 0;
        if (idx < 0) idx = 0;
        x87_set_tag(cpu, (uint8_t)((cpu->x87_top + (uint8_t)idx) & 7u), 3u);
        if (in->mnemonic == ZYDIS_MNEMONIC_FFREEP) x87_pop(cpu);
        return 0;
    }
    case ZYDIS_MNEMONIC_FINCSTP:
        cpu->x87_top = (uint8_t)((cpu->x87_top + 1u) & 7u);
        x87_sync_top_to_fsw(cpu);
        return 0;
    case ZYDIS_MNEMONIC_FDECSTP:
        cpu->x87_top = (uint8_t)((cpu->x87_top - 1u) & 7u);
        x87_sync_top_to_fsw(cpu);
        return 0;
    case ZYDIS_MNEMONIC_FNOP:
    case ZYDIS_MNEMONIC_FWAIT:
    case ZYDIS_MNEMONIC_FDISI8087_NOP:
    case ZYDIS_MNEMONIC_FENI8087_NOP:
    case ZYDIS_MNEMONIC_FSETPM287_NOP:
        return 0;
    case ZYDIS_MNEMONIC_FNCLEX:
        cpu->fsw &= (uint16_t)~0x80FFu;
        return 0;
    case ZYDIS_MNEMONIC_FNINIT:
        cpu->fcw = 0x037Fu;
        cpu->fsw = 0u;
        cpu->ftw = 0xFFFFu;
        cpu->x87_top = 0u;
        return 0;
    case ZYDIS_MNEMONIC_FLDCW:
        cpu->fcw = (uint16_t)cpu_read_op_int(cpu, &ops[0], next);
        return 0;
    case ZYDIS_MNEMONIC_FNSTCW:
        cpu_write_op_int(cpu, &ops[0], next, cpu->fcw);
        return 0;
    case ZYDIS_MNEMONIC_FNSTSW:
        x87_sync_top_to_fsw(cpu);
        cpu_write_op_int(cpu, &ops[0], next, cpu->fsw);
        return 0;

    /* ---- Packed BCD (FBLD / FBSTP) ---- */
    case ZYDIS_MNEMONIC_FBLD: {
        uint64_t ea = cpu_calc_ea(cpu, &ops[0], next);
        uint8_t bcd[10];
        memcpy(bcd, (const void *)(uintptr_t)ea, 10);
        int64_t val = 0;
        for (int i = 8; i >= 0; --i) {
            val = val * 100 + ((bcd[i] >> 4) & 0xFu) * 10 + (bcd[i] & 0xFu);
        }
        if (bcd[9] & 0x80u) val = -val;
        x87_push_slot(cpu, x87_make_i64(val));
        return 0;
    }
    case ZYDIS_MNEMONIC_FBSTP: {
        uint64_t ea = cpu_calc_ea(cpu, &ops[0], next);
        int64_t iv = x87_slot_to_i64(x87_slot(cpu, 0), cpu->fcw, 0);
        uint8_t bcd[10];
        memset(bcd, 0, sizeof(bcd));
        uint64_t mag;
        if (iv < 0) {
            bcd[9] = 0x80u;
            mag = (uint64_t)(-(iv + 1)) + 1u;
        } else {
            mag = (uint64_t)iv;
        }
        for (int i = 0; i < 9; ++i) {
            uint8_t lo = (uint8_t)(mag % 10u); mag /= 10u;
            uint8_t hi = (uint8_t)(mag % 10u); mag /= 10u;
            bcd[i] = (uint8_t)((hi << 4) | lo);
        }
        memcpy((void *)(uintptr_t)ea, bcd, 10);
        x87_pop(cpu);
        return 0;
    }

    /* ---- Environment / State Save & Restore ---- */
    case ZYDIS_MNEMONIC_FNSTENV:
    case ZYDIS_MNEMONIC_FNSAVE: {
        uint64_t ea = cpu_calc_ea(cpu, &ops[0], next);
        uint8_t env[28];
        memset(env, 0, sizeof(env));
        x87_sync_top_to_fsw(cpu);
        uint32_t fcw32 = cpu->fcw, fsw32 = cpu->fsw, ftw32 = cpu->ftw;
        memcpy(env + 0, &fcw32, 4);
        memcpy(env + 4, &fsw32, 4);
        memcpy(env + 8, &ftw32, 4);
        memcpy((void *)(uintptr_t)ea, env, 28);
        if (in->mnemonic == ZYDIS_MNEMONIC_FNSAVE) {
            for (int i = 0; i < 8; ++i) {
                const GuestX87Slot *s = x87_slot(cpu, i);
                uint64_t mant = 0; uint16_t se = 0;
                if (s->raw_valid) { mant = s->raw_mant; se = s->raw_se; }
                else { x87_f64_to_f80(s->val, &mant, &se); }
                uint8_t b[10];
                memcpy(b, &mant, 8); memcpy(b + 8, &se, 2);
                memcpy((void *)(uintptr_t)(ea + 28u + (uint64_t)i * 10u), b, 10);
            }
            cpu->fcw = 0x037Fu; cpu->fsw = 0u; cpu->ftw = 0xFFFFu; cpu->x87_top = 0u;
        }
        return 0;
    }
    case ZYDIS_MNEMONIC_FLDENV:
    case ZYDIS_MNEMONIC_FRSTOR: {
        uint64_t ea = cpu_calc_ea(cpu, &ops[0], next);
        uint8_t env[28];
        memcpy(env, (const void *)(uintptr_t)ea, 28);
        uint16_t fcw16, fsw16, ftw16;
        memcpy(&fcw16, env + 0, 2);
        memcpy(&fsw16, env + 4, 2);
        memcpy(&ftw16, env + 8, 2);
        cpu->fcw = fcw16;
        cpu->fsw = fsw16;
        cpu->ftw = ftw16;
        cpu->x87_top = (uint8_t)((fsw16 >> 11) & 7u);
        if (in->mnemonic == ZYDIS_MNEMONIC_FRSTOR) {
            for (int i = 0; i < 8; ++i) {
                uint8_t b[10];
                memcpy(b, (const void *)(uintptr_t)(ea + 28u + (uint64_t)i * 10u), 10);
                uint64_t mant; uint16_t se;
                memcpy(&mant, b, 8); memcpy(&se, b + 8, 2);
                *x87_slot(cpu, i) = x87_make_f80(mant, se);
            }
        }
        return 0;
    }

    default:
        return -1;
    }
}

#endif /* BB_JIT_ARM64_X87_H */
