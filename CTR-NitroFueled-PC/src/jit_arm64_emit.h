/* Self-contained AArch64 instruction encoder (Integer + Scalar FP + 128-bit NEON)
 * for the SacredFire Native Apple Silicon ARM64 JIT. */
#ifndef BB_JIT_ARM64_EMIT_H
#define BB_JIT_ARM64_EMIT_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>

typedef struct Arm64Emitter {
    uint8_t *buf;
    size_t   cap;
    size_t   pos;
    int      overflow;
} Arm64Emitter;

/* AArch64 general-purpose register aliases */
enum {
    A64_X0  = 0,  A64_X1  = 1,  A64_X2  = 2,  A64_X3  = 3,
    A64_X4  = 4,  A64_X5  = 5,  A64_X6  = 6,  A64_X7  = 7,
    A64_X8  = 8,  A64_X9  = 9,  A64_X10 = 10, A64_X11 = 11,
    A64_X12 = 12, A64_X13 = 13, A64_X14 = 14, A64_X15 = 15,
    A64_X16 = 16, A64_X17 = 17, A64_X18 = 18, A64_X19 = 19,
    A64_X20 = 20, A64_X21 = 21, A64_X22 = 22, A64_X23 = 23,
    A64_X24 = 24, A64_X25 = 25, A64_X26 = 26, A64_X27 = 27,
    A64_X28 = 28, A64_FP  = 29, A64_LR  = 30, A64_SP  = 31,
    A64_XZR = 31,
};

/* AArch64 condition codes */
enum {
    A64_CC_EQ = 0x0, A64_CC_NE = 0x1, A64_CC_CS = 0x2, A64_CC_CC = 0x3,
    A64_CC_MI = 0x4, A64_CC_PL = 0x5, A64_CC_VS = 0x6, A64_CC_VC = 0x7,
    A64_CC_HI = 0x8, A64_CC_LS = 0x9, A64_CC_GE = 0xA, A64_CC_LT = 0xB,
    A64_CC_GT = 0xC, A64_CC_LE = 0xD, A64_CC_AL = 0xE,
};

static inline void a64_emit(Arm64Emitter *e, uint32_t insn) {
    if (e->pos + 4 > e->cap) {
        e->overflow = 1;
        return;
    }
    memcpy(e->buf + e->pos, &insn, 4);
    e->pos += 4;
}

static inline size_t a64_tell(const Arm64Emitter *e) { return e->pos; }

static inline void a64_patch32(Arm64Emitter *e, size_t off, uint32_t insn) {
    if (off + 4 <= e->cap) memcpy(e->buf + off, &insn, 4);
}

/* ---- Move immediates & registers ---- */
static inline void a64_movz(Arm64Emitter *e, int is64, int rd, uint16_t imm16, int hw) {
    uint32_t sf = is64 ? (1u << 31) : 0u;
    a64_emit(e, sf | 0x52800000u | ((uint32_t)(hw & 3) << 21) | ((uint32_t)imm16 << 5) | (rd & 31));
}

static inline void a64_movk(Arm64Emitter *e, int is64, int rd, uint16_t imm16, int hw) {
    uint32_t sf = is64 ? (1u << 31) : 0u;
    a64_emit(e, sf | 0x72800000u | ((uint32_t)(hw & 3) << 21) | ((uint32_t)imm16 << 5) | (rd & 31));
}

static inline void a64_movn(Arm64Emitter *e, int is64, int rd, uint16_t imm16, int hw) {
    uint32_t sf = is64 ? (1u << 31) : 0u;
    a64_emit(e, sf | 0x12800000u | ((uint32_t)(hw & 3) << 21) | ((uint32_t)imm16 << 5) | (rd & 31));
}

static inline void a64_mov_imm64(Arm64Emitter *e, int rd, uint64_t val) {
    if (val == 0) {
        a64_movz(e, 1, rd, 0, 0);
        return;
    }
    if (~val <= 0xFFFFu) {
        a64_movn(e, 1, rd, (uint16_t)(~val), 0);
        return;
    }
    int first = 1;
    for (int hw = 0; hw < 4; ++hw) {
        uint16_t part = (uint16_t)((val >> (hw * 16)) & 0xFFFFu);
        if (part != 0) {
            if (first) {
                a64_movz(e, 1, rd, part, hw);
                first = 0;
            } else {
                a64_movk(e, 1, rd, part, hw);
            }
        }
    }
}

static inline void a64_mov_reg(Arm64Emitter *e, int is64, int rd, int rm) {
    if (is64 && rd == rm) return;
    uint32_t sf = is64 ? (1u << 31) : 0u;
    /* ORR rd, xzr, rm (for is64==0, clears upper 32 bits even if rd==rm!) */
    a64_emit(e, sf | 0x2A0003E0u | ((uint32_t)(rm & 31) << 16) | (rd & 31));
}

/* ---- Arithmetic & logical (register / shifted / immediate) ---- */
static inline void a64_add_reg(Arm64Emitter *e, int is64, int rd, int rn, int rm) {
    uint32_t sf = is64 ? (1u << 31) : 0u;
    a64_emit(e, sf | 0x0B000000u | ((uint32_t)(rm & 31) << 16) | ((uint32_t)(rn & 31) << 5) | (rd & 31));
}

static inline void a64_add_lsl(Arm64Emitter *e, int is64, int rd, int rn, int rm, int shift) {
    uint32_t sf = is64 ? (1u << 31) : 0u;
    a64_emit(e, sf | 0x0B000000u | ((uint32_t)(rm & 31) << 16) | ((uint32_t)(shift & 63) << 10) |
             ((uint32_t)(rn & 31) << 5) | (rd & 31));
}

static inline void a64_adds_reg(Arm64Emitter *e, int is64, int rd, int rn, int rm) {
    uint32_t sf = is64 ? (1u << 31) : 0u;
    a64_emit(e, sf | 0x2B000000u | ((uint32_t)(rm & 31) << 16) | ((uint32_t)(rn & 31) << 5) | (rd & 31));
}

static inline void a64_sub_reg(Arm64Emitter *e, int is64, int rd, int rn, int rm) {
    uint32_t sf = is64 ? (1u << 31) : 0u;
    a64_emit(e, sf | 0x4B000000u | ((uint32_t)(rm & 31) << 16) | ((uint32_t)(rn & 31) << 5) | (rd & 31));
}

static inline void a64_subs_reg(Arm64Emitter *e, int is64, int rd, int rn, int rm) {
    uint32_t sf = is64 ? (1u << 31) : 0u;
    a64_emit(e, sf | 0x6B000000u | ((uint32_t)(rm & 31) << 16) | ((uint32_t)(rn & 31) << 5) | (rd & 31));
}

static inline void a64_add_imm(Arm64Emitter *e, int is64, int rd, int rn, uint32_t imm12) {
    uint32_t sf = is64 ? (1u << 31) : 0u;
    a64_emit(e, sf | 0x11000000u | ((imm12 & 0xFFFu) << 10) | ((uint32_t)(rn & 31) << 5) | (rd & 31));
}

static inline void a64_adds_imm(Arm64Emitter *e, int is64, int rd, int rn, uint32_t imm12) {
    uint32_t sf = is64 ? (1u << 31) : 0u;
    a64_emit(e, sf | 0x31000000u | ((imm12 & 0xFFFu) << 10) | ((uint32_t)(rn & 31) << 5) | (rd & 31));
}

static inline void a64_sub_imm(Arm64Emitter *e, int is64, int rd, int rn, uint32_t imm12) {
    uint32_t sf = is64 ? (1u << 31) : 0u;
    a64_emit(e, sf | 0x51000000u | ((imm12 & 0xFFFu) << 10) | ((uint32_t)(rn & 31) << 5) | (rd & 31));
}

static inline void a64_subs_imm(Arm64Emitter *e, int is64, int rd, int rn, uint32_t imm12) {
    uint32_t sf = is64 ? (1u << 31) : 0u;
    a64_emit(e, sf | 0x71000000u | ((imm12 & 0xFFFu) << 10) | ((uint32_t)(rn & 31) << 5) | (rd & 31));
}

static inline void a64_and_reg(Arm64Emitter *e, int is64, int rd, int rn, int rm) {
    uint32_t sf = is64 ? (1u << 31) : 0u;
    a64_emit(e, sf | 0x0A000000u | ((uint32_t)(rm & 31) << 16) | ((uint32_t)(rn & 31) << 5) | (rd & 31));
}

static inline void a64_ands_reg(Arm64Emitter *e, int is64, int rd, int rn, int rm) {
    uint32_t sf = is64 ? (1u << 31) : 0u;
    a64_emit(e, sf | 0x6A000000u | ((uint32_t)(rm & 31) << 16) | ((uint32_t)(rn & 31) << 5) | (rd & 31));
}

static inline void a64_orr_reg(Arm64Emitter *e, int is64, int rd, int rn, int rm) {
    uint32_t sf = is64 ? (1u << 31) : 0u;
    a64_emit(e, sf | 0x2A000000u | ((uint32_t)(rm & 31) << 16) | ((uint32_t)(rn & 31) << 5) | (rd & 31));
}

static inline void a64_orr_lsl(Arm64Emitter *e, int is64, int rd, int rn, int rm, int shift) {
    uint32_t sf = is64 ? (1u << 31) : 0u;
    a64_emit(e, sf | 0x2A000000u | ((uint32_t)(rm & 31) << 16) | ((uint32_t)(shift & 63) << 10) |
             ((uint32_t)(rn & 31) << 5) | (rd & 31));
}

static inline void a64_eor_reg(Arm64Emitter *e, int is64, int rd, int rn, int rm) {
    uint32_t sf = is64 ? (1u << 31) : 0u;
    a64_emit(e, sf | 0x4A000000u | ((uint32_t)(rm & 31) << 16) | ((uint32_t)(rn & 31) << 5) | (rd & 31));
}

static inline void a64_eor_lsr(Arm64Emitter *e, int is64, int rd, int rn, int rm, int shift) {
    uint32_t sf = is64 ? (1u << 31) : 0u;
    a64_emit(e, sf | 0x4A400000u | ((uint32_t)(rm & 31) << 16) | ((uint32_t)(shift & 63) << 10) |
             ((uint32_t)(rn & 31) << 5) | (rd & 31));
}

/* AND Xd, Xn, #((1<<bits)-1) for 1 <= bits <= 63 */
static inline void a64_and_mask_low(Arm64Emitter *e, int is64, int rd, int rn, int bits) {
    uint32_t sf = is64 ? (1u << 31) : 0u;
    uint32_t n  = is64 ? (1u << 22) : 0u;
    a64_emit(e, sf | 0x12000000u | n | ((uint32_t)(bits - 1) << 10) | ((uint32_t)(rn & 31) << 5) | (rd & 31));
}

static inline void a64_bic_reg(Arm64Emitter *e, int is64, int rd, int rn, int rm) {
    uint32_t sf = is64 ? (1u << 31) : 0u;
    a64_emit(e, sf | 0x0A200000u | ((uint32_t)(rm & 31) << 16) | ((uint32_t)(rn & 31) << 5) | (rd & 31));
}

static inline void a64_mvn_reg(Arm64Emitter *e, int is64, int rd, int rm) {
    uint32_t sf = is64 ? (1u << 31) : 0u;
    a64_emit(e, sf | 0x2A2003E0u | ((uint32_t)(rm & 31) << 16) | (rd & 31));
}

static inline void a64_mul(Arm64Emitter *e, int is64, int rd, int rn, int rm) {
    uint32_t sf = is64 ? (1u << 31) : 0u;
    a64_emit(e, sf | 0x1B007C00u | ((uint32_t)(rm & 31) << 16) | ((uint32_t)(rn & 31) << 5) | (rd & 31));
}

static inline void a64_lslv(Arm64Emitter *e, int is64, int rd, int rn, int rm) {
    uint32_t sf = is64 ? (1u << 31) : 0u;
    a64_emit(e, sf | 0x1AC02000u | ((uint32_t)(rm & 31) << 16) | ((uint32_t)(rn & 31) << 5) | (rd & 31));
}

static inline void a64_lsrv(Arm64Emitter *e, int is64, int rd, int rn, int rm) {
    uint32_t sf = is64 ? (1u << 31) : 0u;
    a64_emit(e, sf | 0x1AC02400u | ((uint32_t)(rm & 31) << 16) | ((uint32_t)(rn & 31) << 5) | (rd & 31));
}

static inline void a64_asrv(Arm64Emitter *e, int is64, int rd, int rn, int rm) {
    uint32_t sf = is64 ? (1u << 31) : 0u;
    a64_emit(e, sf | 0x1AC02800u | ((uint32_t)(rm & 31) << 16) | ((uint32_t)(rn & 31) << 5) | (rd & 31));
}

static inline void a64_rorv(Arm64Emitter *e, int is64, int rd, int rn, int rm) {
    uint32_t sf = is64 ? (1u << 31) : 0u;
    a64_emit(e, sf | 0x1AC02C00u | ((uint32_t)(rm & 31) << 16) | ((uint32_t)(rn & 31) << 5) | (rd & 31));
}

static inline void a64_lsl_imm(Arm64Emitter *e, int is64, int rd, int rn, int shift) {
    uint32_t sf = is64 ? (1u << 31) : 0u;
    uint32_t n  = is64 ? (1u << 22) : 0u;
    uint32_t width = is64 ? 64u : 32u;
    uint32_t s = (uint32_t)shift & (width - 1u);
    if (s == 0) { a64_mov_reg(e, is64, rd, rn); return; }
    uint32_t immr = (width - s) & (width - 1u);
    uint32_t imms = width - 1u - s;
    a64_emit(e, sf | 0x53000000u | n | (immr << 16) | (imms << 10) | ((uint32_t)(rn & 31) << 5) | (rd & 31));
}

static inline void a64_lsr_imm(Arm64Emitter *e, int is64, int rd, int rn, int shift) {
    uint32_t sf = is64 ? (1u << 31) : 0u;
    uint32_t n  = is64 ? (1u << 22) : 0u;
    uint32_t width = is64 ? 64u : 32u;
    uint32_t immr = (uint32_t)shift & (width - 1u);
    uint32_t imms = width - 1u;
    a64_emit(e, sf | 0x53000000u | n | (immr << 16) | (imms << 10) | ((uint32_t)(rn & 31) << 5) | (rd & 31));
}

static inline void a64_asr_imm(Arm64Emitter *e, int is64, int rd, int rn, int shift) {
    uint32_t sf = is64 ? (1u << 31) : 0u;
    uint32_t n  = is64 ? (1u << 22) : 0u;
    uint32_t width = is64 ? 64u : 32u;
    uint32_t immr = (uint32_t)shift & (width - 1u);
    uint32_t imms = width - 1u;
    a64_emit(e, sf | 0x13000000u | n | (immr << 16) | (imms << 10) | ((uint32_t)(rn & 31) << 5) | (rd & 31));
}

static inline void a64_ror_imm(Arm64Emitter *e, int is64, int rd, int rn, int rot) {
    uint32_t sf = is64 ? (1u << 31) : 0u;
    uint32_t n  = is64 ? (1u << 22) : 0u;
    uint32_t width = is64 ? 64u : 32u;
    uint32_t r = (uint32_t)rot & (width - 1u);
    if (r == 0) { a64_mov_reg(e, is64, rd, rn); return; }
    a64_emit(e, sf | 0x13800000u | n | ((uint32_t)(rn & 31) << 16) | (r << 10) | ((uint32_t)(rn & 31) << 5) | (rd & 31));
}

static inline void a64_ubfx(Arm64Emitter *e, int is64, int rd, int rn, int lsb, int width) {
    uint32_t sf = is64 ? (1u << 31) : 0u;
    uint32_t n  = is64 ? (1u << 22) : 0u;
    uint32_t immr = (uint32_t)lsb;
    uint32_t imms = (uint32_t)(lsb + width - 1);
    a64_emit(e, sf | 0x53000000u | n | (immr << 16) | (imms << 10) | ((uint32_t)(rn & 31) << 5) | (rd & 31));
}

static inline void a64_sbfx(Arm64Emitter *e, int is64, int rd, int rn, int lsb, int width) {
    uint32_t sf = is64 ? (1u << 31) : 0u;
    uint32_t n  = is64 ? (1u << 22) : 0u;
    uint32_t immr = (uint32_t)lsb;
    uint32_t imms = (uint32_t)(lsb + width - 1);
    a64_emit(e, sf | 0x13000000u | n | (immr << 16) | (imms << 10) | ((uint32_t)(rn & 31) << 5) | (rd & 31));
}

static inline void a64_bfi(Arm64Emitter *e, int is64, int rd, int rn, int lsb, int width) {
    uint32_t sf = is64 ? (1u << 31) : 0u;
    uint32_t n  = is64 ? (1u << 22) : 0u;
    uint32_t regw = is64 ? 64u : 32u;
    uint32_t immr = (regw - (uint32_t)lsb) & (regw - 1u);
    uint32_t imms = (uint32_t)(width - 1);
    a64_emit(e, sf | 0x33000000u | n | (immr << 16) | (imms << 10) | ((uint32_t)(rn & 31) << 5) | (rd & 31));
}

static inline void a64_clz(Arm64Emitter *e, int is64, int rd, int rn) {
    uint32_t sf = is64 ? (1u << 31) : 0u;
    a64_emit(e, sf | 0x5AC01000u | ((uint32_t)(rn & 31) << 5) | (rd & 31));
}

static inline void a64_rbit(Arm64Emitter *e, int is64, int rd, int rn) {
    uint32_t sf = is64 ? (1u << 31) : 0u;
    a64_emit(e, sf | 0x5AC00000u | ((uint32_t)(rn & 31) << 5) | (rd & 31));
}

static inline void a64_rev(Arm64Emitter *e, int is64, int rd, int rn) {
    uint32_t sf = is64 ? (1u << 31) : 0u;
    uint32_t op = is64 ? 0x5AC00C00u : 0x5AC00800u;
    a64_emit(e, sf | op | ((uint32_t)(rn & 31) << 5) | (rd & 31));
}

static inline void a64_rev16(Arm64Emitter *e, int is64, int rd, int rn) {
    uint32_t sf = is64 ? (1u << 31) : 0u;
    a64_emit(e, sf | 0x5AC00400u | ((uint32_t)(rn & 31) << 5) | (rd & 31));
}

static inline void a64_csel(Arm64Emitter *e, int is64, int rd, int rn, int rm, int cc) {
    uint32_t sf = is64 ? (1u << 31) : 0u;
    a64_emit(e, sf | 0x1A800000u | ((uint32_t)(rm & 31) << 16) | ((uint32_t)(cc & 15) << 12) |
             ((uint32_t)(rn & 31) << 5) | (rd & 31));
}

static inline void a64_cset(Arm64Emitter *e, int is64, int rd, int cc) {
    uint32_t sf = is64 ? (1u << 31) : 0u;
    a64_emit(e, sf | 0x1A9F07E0u | ((uint32_t)((cc ^ 1) & 15) << 12) | (rd & 31));
}

/* ---- Integer Loads & Stores ---- */
static inline void a64_ldr_uimm(Arm64Emitter *e, int size_bytes, int rt, int rn, uint32_t byte_off) {
    if (size_bytes == 8) {
        if ((byte_off & 7u) != 0 || (byte_off >> 3) > 0xFFFu) { e->overflow = 1; return; }
        a64_emit(e, 0xF9400000u | ((byte_off >> 3) << 10) | ((uint32_t)(rn & 31) << 5) | (rt & 31));
    } else if (size_bytes == 4) {
        if ((byte_off & 3u) != 0 || (byte_off >> 2) > 0xFFFu) { e->overflow = 1; return; }
        a64_emit(e, 0xB9400000u | ((byte_off >> 2) << 10) | ((uint32_t)(rn & 31) << 5) | (rt & 31));
    } else if (size_bytes == 2) {
        if ((byte_off & 1u) != 0 || (byte_off >> 1) > 0xFFFu) { e->overflow = 1; return; }
        a64_emit(e, 0x79400000u | ((byte_off >> 1) << 10) | ((uint32_t)(rn & 31) << 5) | (rt & 31));
    } else {
        if (byte_off > 0xFFFu) { e->overflow = 1; return; }
        a64_emit(e, 0x39400000u | (byte_off << 10) | ((uint32_t)(rn & 31) << 5) | (rt & 31));
    }
}

static inline void a64_str_uimm(Arm64Emitter *e, int size_bytes, int rt, int rn, uint32_t byte_off) {
    if (size_bytes == 8) {
        if ((byte_off & 7u) != 0 || (byte_off >> 3) > 0xFFFu) { e->overflow = 1; return; }
        a64_emit(e, 0xF9000000u | ((byte_off >> 3) << 10) | ((uint32_t)(rn & 31) << 5) | (rt & 31));
    } else if (size_bytes == 4) {
        if ((byte_off & 3u) != 0 || (byte_off >> 2) > 0xFFFu) { e->overflow = 1; return; }
        a64_emit(e, 0xB9000000u | ((byte_off >> 2) << 10) | ((uint32_t)(rn & 31) << 5) | (rt & 31));
    } else if (size_bytes == 2) {
        if ((byte_off & 1u) != 0 || (byte_off >> 1) > 0xFFFu) { e->overflow = 1; return; }
        a64_emit(e, 0x79000000u | ((byte_off >> 1) << 10) | ((uint32_t)(rn & 31) << 5) | (rt & 31));
    } else {
        if (byte_off > 0xFFFu) { e->overflow = 1; return; }
        a64_emit(e, 0x39000000u | (byte_off << 10) | ((uint32_t)(rn & 31) << 5) | (rt & 31));
    }
}

/* Signed unscaled offset LDUR/STUR [-256, 255] */
static inline void a64_ldur(Arm64Emitter *e, int size_bytes, int rt, int rn, int32_t simm9) {
    if (simm9 < -256 || simm9 > 255) { e->overflow = 1; return; }
    uint32_t base = (size_bytes == 8) ? 0xF8400000u :
                    (size_bytes == 4) ? 0xB8400000u :
                    (size_bytes == 2) ? 0x78400000u : 0x38400000u;
    a64_emit(e, base | (((uint32_t)simm9 & 0x1FFu) << 12) | ((uint32_t)(rn & 31) << 5) | (rt & 31));
}

static inline void a64_stur(Arm64Emitter *e, int size_bytes, int rt, int rn, int32_t simm9) {
    if (simm9 < -256 || simm9 > 255) { e->overflow = 1; return; }
    uint32_t base = (size_bytes == 8) ? 0xF8000000u :
                    (size_bytes == 4) ? 0xB8000000u :
                    (size_bytes == 2) ? 0x78000000u : 0x38000000u;
    a64_emit(e, base | (((uint32_t)simm9 & 0x1FFu) << 12) | ((uint32_t)(rn & 31) << 5) | (rt & 31));
}

/* Register-offset load/store: [rn, rm, LSL #(scaled ? log2(size_bytes) : 0)] */
static inline void a64_ldr_reg(Arm64Emitter *e, int size_bytes, int rt, int rn, int rm, int scaled) {
    uint32_t base = (size_bytes == 8) ? 0xF8606800u :
                    (size_bytes == 4) ? 0xB8606800u :
                    (size_bytes == 2) ? 0x78606800u : 0x38606800u;
    uint32_t s = (scaled && size_bytes > 1) ? (1u << 12) : 0u;
    a64_emit(e, base | ((uint32_t)(rm & 31) << 16) | s | ((uint32_t)(rn & 31) << 5) | (rt & 31));
}

static inline void a64_str_reg(Arm64Emitter *e, int size_bytes, int rt, int rn, int rm, int scaled) {
    uint32_t base = (size_bytes == 8) ? 0xF8206800u :
                    (size_bytes == 4) ? 0xB8206800u :
                    (size_bytes == 2) ? 0x78206800u : 0x38206800u;
    uint32_t s = (scaled && size_bytes > 1) ? (1u << 12) : 0u;
    a64_emit(e, base | ((uint32_t)(rm & 31) << 16) | s | ((uint32_t)(rn & 31) << 5) | (rt & 31));
}

/* Pair loads/stores (signed 7-bit scaled-by-8 immediate: [-512, +504]) */
static inline void a64_ldp_off(Arm64Emitter *e, int rt1, int rt2, int rn, int imm_bytes) {
    if (imm_bytes < -512 || imm_bytes > 504 || (imm_bytes % 8) != 0) { e->overflow = 1; return; }
    uint32_t imm7 = ((uint32_t)(imm_bytes / 8)) & 0x7Fu;
    a64_emit(e, 0xA9400000u | (imm7 << 15) | ((uint32_t)(rt2 & 31) << 10) | ((uint32_t)(rn & 31) << 5) | (rt1 & 31));
}

static inline void a64_stp_off(Arm64Emitter *e, int rt1, int rt2, int rn, int imm_bytes) {
    if (imm_bytes < -512 || imm_bytes > 504 || (imm_bytes % 8) != 0) { e->overflow = 1; return; }
    uint32_t imm7 = ((uint32_t)(imm_bytes / 8)) & 0x7Fu;
    a64_emit(e, 0xA9000000u | (imm7 << 15) | ((uint32_t)(rt2 & 31) << 10) | ((uint32_t)(rn & 31) << 5) | (rt1 & 31));
}

static inline void a64_stp_pre(Arm64Emitter *e, int rt1, int rt2, int rn, int imm_bytes) {
    if (imm_bytes < -512 || imm_bytes > 504 || (imm_bytes % 8) != 0) { e->overflow = 1; return; }
    uint32_t imm7 = ((uint32_t)(imm_bytes / 8)) & 0x7Fu;
    a64_emit(e, 0xA9800000u | (imm7 << 15) | ((uint32_t)(rt2 & 31) << 10) | ((uint32_t)(rn & 31) << 5) | (rt1 & 31));
}

static inline void a64_ldp_post(Arm64Emitter *e, int rt1, int rt2, int rn, int imm_bytes) {
    if (imm_bytes < -512 || imm_bytes > 504 || (imm_bytes % 8) != 0) { e->overflow = 1; return; }
    uint32_t imm7 = ((uint32_t)(imm_bytes / 8)) & 0x7Fu;
    a64_emit(e, 0xA8C00000u | (imm7 << 15) | ((uint32_t)(rt2 & 31) << 10) | ((uint32_t)(rn & 31) << 5) | (rt1 & 31));
}

/* ---- Scalar FP & 128-bit NEON Loads & Stores ---- */
static inline void a64_ldr_s_uimm(Arm64Emitter *e, int vt, int rn, uint32_t byte_off) {
    if ((byte_off & 3u) != 0 || (byte_off >> 2) > 0xFFFu) { e->overflow = 1; return; }
    a64_emit(e, 0xBD400000u | ((byte_off >> 2) << 10) | ((uint32_t)(rn & 31) << 5) | (vt & 31));
}
static inline void a64_str_s_uimm(Arm64Emitter *e, int vt, int rn, uint32_t byte_off) {
    if ((byte_off & 3u) != 0 || (byte_off >> 2) > 0xFFFu) { e->overflow = 1; return; }
    a64_emit(e, 0xBD000000u | ((byte_off >> 2) << 10) | ((uint32_t)(rn & 31) << 5) | (vt & 31));
}
static inline void a64_ldr_d_uimm(Arm64Emitter *e, int vt, int rn, uint32_t byte_off) {
    if ((byte_off & 7u) != 0 || (byte_off >> 3) > 0xFFFu) { e->overflow = 1; return; }
    a64_emit(e, 0xFD400000u | ((byte_off >> 3) << 10) | ((uint32_t)(rn & 31) << 5) | (vt & 31));
}
static inline void a64_str_d_uimm(Arm64Emitter *e, int vt, int rn, uint32_t byte_off) {
    if ((byte_off & 7u) != 0 || (byte_off >> 3) > 0xFFFu) { e->overflow = 1; return; }
    a64_emit(e, 0xFD000000u | ((byte_off >> 3) << 10) | ((uint32_t)(rn & 31) << 5) | (vt & 31));
}
static inline void a64_ldr_q_uimm(Arm64Emitter *e, int vt, int rn, uint32_t byte_off) {
    if ((byte_off & 15u) != 0 || (byte_off >> 4) > 0xFFFu) { e->overflow = 1; return; }
    a64_emit(e, 0x3DC00000u | ((byte_off >> 4) << 10) | ((uint32_t)(rn & 31) << 5) | (vt & 31));
}
static inline void a64_str_q_uimm(Arm64Emitter *e, int vt, int rn, uint32_t byte_off) {
    if ((byte_off & 15u) != 0 || (byte_off >> 4) > 0xFFFu) { e->overflow = 1; return; }
    a64_emit(e, 0x3D800000u | ((byte_off >> 4) << 10) | ((uint32_t)(rn & 31) << 5) | (vt & 31));
}
static inline void a64_ldr_q_reg(Arm64Emitter *e, int vt, int rn, int rm) {
    a64_emit(e, 0x3CE06800u | ((uint32_t)(rm & 31) << 16) | ((uint32_t)(rn & 31) << 5) | (vt & 31));
}
static inline void a64_str_q_reg(Arm64Emitter *e, int vt, int rn, int rm) {
    a64_emit(e, 0x3CA06800u | ((uint32_t)(rm & 31) << 16) | ((uint32_t)(rn & 31) << 5) | (vt & 31));
}

/* ---- Scalar FP ALU / Compare / Convert ---- */
static inline void a64_fadd_s(Arm64Emitter *e, int is_dbl, int vd, int vn, int vm) {
    a64_emit(e, 0x1E202800u | ((uint32_t)(is_dbl ? 1 : 0) << 22) | ((uint32_t)(vm & 31) << 16) | ((uint32_t)(vn & 31) << 5) | (vd & 31));
}
static inline void a64_fsub_s(Arm64Emitter *e, int is_dbl, int vd, int vn, int vm) {
    a64_emit(e, 0x1E203800u | ((uint32_t)(is_dbl ? 1 : 0) << 22) | ((uint32_t)(vm & 31) << 16) | ((uint32_t)(vn & 31) << 5) | (vd & 31));
}
static inline void a64_fmul_s(Arm64Emitter *e, int is_dbl, int vd, int vn, int vm) {
    a64_emit(e, 0x1E200800u | ((uint32_t)(is_dbl ? 1 : 0) << 22) | ((uint32_t)(vm & 31) << 16) | ((uint32_t)(vn & 31) << 5) | (vd & 31));
}
static inline void a64_fdiv_s(Arm64Emitter *e, int is_dbl, int vd, int vn, int vm) {
    a64_emit(e, 0x1E201800u | ((uint32_t)(is_dbl ? 1 : 0) << 22) | ((uint32_t)(vm & 31) << 16) | ((uint32_t)(vn & 31) << 5) | (vd & 31));
}
static inline void a64_fsqrt_s(Arm64Emitter *e, int is_dbl, int vd, int vn) {
    a64_emit(e, 0x1E21C000u | ((uint32_t)(is_dbl ? 1 : 0) << 22) | ((uint32_t)(vn & 31) << 5) | (vd & 31));
}
static inline void a64_fcmp_s(Arm64Emitter *e, int is_dbl, int vn, int vm) {
    a64_emit(e, 0x1E202000u | ((uint32_t)(is_dbl ? 1 : 0) << 22) | ((uint32_t)(vm & 31) << 16) | ((uint32_t)(vn & 31) << 5));
}
static inline void a64_fcsel_s(Arm64Emitter *e, int is_dbl, int vd, int vn, int vm, int cc) {
    a64_emit(e, 0x1E200C00u | ((uint32_t)(is_dbl ? 1 : 0) << 22) | ((uint32_t)(vm & 31) << 16) |
             ((uint32_t)(cc & 15) << 12) | ((uint32_t)(vn & 31) << 5) | (vd & 31));
}
static inline void a64_fmov_gp_to_fp(Arm64Emitter *e, int is64, int vd, int rn) {
    a64_emit(e, (is64 ? 0x9E670000u : 0x1E270000u) | ((uint32_t)(rn & 31) << 5) | (vd & 31));
}
static inline void a64_fmov_fp_to_gp(Arm64Emitter *e, int is64, int rd, int vn) {
    a64_emit(e, (is64 ? 0x9E660000u : 0x1E260000u) | ((uint32_t)(vn & 31) << 5) | (rd & 31));
}
static inline void a64_fcvt_s_to_d(Arm64Emitter *e, int vd, int vn) {
    a64_emit(e, 0x1E22C000u | ((uint32_t)(vn & 31) << 5) | (vd & 31));
}
static inline void a64_fcvt_d_to_s(Arm64Emitter *e, int vd, int vn) {
    a64_emit(e, 0x1E624000u | ((uint32_t)(vn & 31) << 5) | (vd & 31));
}
static inline void a64_scvtf(Arm64Emitter *e, int int64, int is_dbl, int vd, int rn) {
    a64_emit(e, (int64 ? (1u << 31) : 0u) | 0x1E220000u | ((uint32_t)(is_dbl ? 1 : 0) << 22) |
             ((uint32_t)(rn & 31) << 5) | (vd & 31));
}
static inline void a64_fcvtzs(Arm64Emitter *e, int int64, int is_dbl, int rd, int vn) {
    a64_emit(e, (int64 ? (1u << 31) : 0u) | 0x1E380000u | ((uint32_t)(is_dbl ? 1 : 0) << 22) |
             ((uint32_t)(vn & 31) << 5) | (rd & 31));
}

/* ---- 128-bit Packed NEON Vector Operations ---- */
static inline void a64_vfadd(Arm64Emitter *e, int is_dbl, int vd, int vn, int vm) {
    a64_emit(e, (is_dbl ? 0x4E60D400u : 0x4E20D400u) | ((uint32_t)(vm & 31) << 16) | ((uint32_t)(vn & 31) << 5) | (vd & 31));
}
static inline void a64_vfsub(Arm64Emitter *e, int is_dbl, int vd, int vn, int vm) {
    a64_emit(e, (is_dbl ? 0x4EE0D400u : 0x4EA0D400u) | ((uint32_t)(vm & 31) << 16) | ((uint32_t)(vn & 31) << 5) | (vd & 31));
}
static inline void a64_vfmul(Arm64Emitter *e, int is_dbl, int vd, int vn, int vm) {
    a64_emit(e, (is_dbl ? 0x6E60DC00u : 0x6E20DC00u) | ((uint32_t)(vm & 31) << 16) | ((uint32_t)(vn & 31) << 5) | (vd & 31));
}
static inline void a64_vfdiv(Arm64Emitter *e, int is_dbl, int vd, int vn, int vm) {
    a64_emit(e, (is_dbl ? 0x6E60FC00u : 0x6E20FC00u) | ((uint32_t)(vm & 31) << 16) | ((uint32_t)(vn & 31) << 5) | (vd & 31));
}
static inline void a64_vfsqrt(Arm64Emitter *e, int is_dbl, int vd, int vn) {
    a64_emit(e, (is_dbl ? 0x6EE1F800u : 0x6EA1F800u) | ((uint32_t)(vn & 31) << 5) | (vd & 31));
}
static inline void a64_vfcmgt(Arm64Emitter *e, int is_dbl, int vd, int vn, int vm) {
    a64_emit(e, (is_dbl ? 0x6EE0E400u : 0x6EA0E400u) | ((uint32_t)(vm & 31) << 16) | ((uint32_t)(vn & 31) << 5) | (vd & 31));
}
static inline void a64_vfcmeq(Arm64Emitter *e, int is_dbl, int vd, int vn, int vm) {
    a64_emit(e, (is_dbl ? 0x4E60E400u : 0x4E20E400u) | ((uint32_t)(vm & 31) << 16) | ((uint32_t)(vn & 31) << 5) | (vd & 31));
}
static inline void a64_vfcmge(Arm64Emitter *e, int is_dbl, int vd, int vn, int vm) {
    a64_emit(e, (is_dbl ? 0x6E60E400u : 0x6E20E400u) | ((uint32_t)(vm & 31) << 16) | ((uint32_t)(vn & 31) << 5) | (vd & 31));
}
static inline void a64_vfaddp_4s(Arm64Emitter *e, int vd, int vn, int vm) {
    a64_emit(e, 0x6E20D400u | ((uint32_t)(vm & 31) << 16) | ((uint32_t)(vn & 31) << 5) | (vd & 31));
}
static inline void a64_vfmov_one_4s(Arm64Emitter *e, int vd) {
    a64_emit(e, 0x4F03F600u | (uint32_t)(vd & 31));
}
static inline void a64_vand16b(Arm64Emitter *e, int vd, int vn, int vm) {
    a64_emit(e, 0x4E201C00u | ((uint32_t)(vm & 31) << 16) | ((uint32_t)(vn & 31) << 5) | (vd & 31));
}
static inline void a64_vbic16b(Arm64Emitter *e, int vd, int vn, int vm) {
    a64_emit(e, 0x4E601C00u | ((uint32_t)(vm & 31) << 16) | ((uint32_t)(vn & 31) << 5) | (vd & 31));
}
static inline void a64_vorr16b(Arm64Emitter *e, int vd, int vn, int vm) {
    a64_emit(e, 0x4EA01C00u | ((uint32_t)(vm & 31) << 16) | ((uint32_t)(vn & 31) << 5) | (vd & 31));
}
static inline void a64_veor16b(Arm64Emitter *e, int vd, int vn, int vm) {
    a64_emit(e, 0x6E201C00u | ((uint32_t)(vm & 31) << 16) | ((uint32_t)(vn & 31) << 5) | (vd & 31));
}
static inline void a64_vbsl16b(Arm64Emitter *e, int vd, int vn, int vm) {
    a64_emit(e, 0x6E601C00u | ((uint32_t)(vm & 31) << 16) | ((uint32_t)(vn & 31) << 5) | (vd & 31));
}
static inline void a64_vnot16b(Arm64Emitter *e, int vd, int vn) {
    a64_emit(e, 0x6E205800u | ((uint32_t)(vn & 31) << 5) | (vd & 31));
}
static inline void a64_vmovi_byte(Arm64Emitter *e, int vd, uint8_t imm8) {
    uint32_t abc   = ((uint32_t)imm8 >> 5) & 7u;
    uint32_t defgh = (uint32_t)imm8 & 0x1Fu;
    a64_emit(e, 0x4F00E400u | (abc << 16) | (defgh << 5) | (uint32_t)(vd & 31));
}
static inline void a64_vmovi_zero(Arm64Emitter *e, int vd) {
    a64_emit(e, 0x4F00E400u | (vd & 31));
}
static inline void a64_vadd_int(Arm64Emitter *e, int size_code, int vd, int vn, int vm) {
    a64_emit(e, 0x4E208400u | ((uint32_t)(size_code & 3) << 22) | ((uint32_t)(vm & 31) << 16) | ((uint32_t)(vn & 31) << 5) | (vd & 31));
}
static inline void a64_vsub_int(Arm64Emitter *e, int size_code, int vd, int vn, int vm) {
    a64_emit(e, 0x6E208400u | ((uint32_t)(size_code & 3) << 22) | ((uint32_t)(vm & 31) << 16) | ((uint32_t)(vn & 31) << 5) | (vd & 31));
}
static inline void a64_vcmeq_int(Arm64Emitter *e, int size_code, int vd, int vn, int vm) {
    a64_emit(e, 0x6E208C00u | ((uint32_t)(size_code & 3) << 22) | ((uint32_t)(vm & 31) << 16) | ((uint32_t)(vn & 31) << 5) | (vd & 31));
}
static inline void a64_vtrn1(Arm64Emitter *e, int size_code, int vd, int vn, int vm) {
    a64_emit(e, 0x4E002800u | ((uint32_t)(size_code & 3) << 22) | ((uint32_t)(vm & 31) << 16) | ((uint32_t)(vn & 31) << 5) | (vd & 31));
}
static inline void a64_vtrn2(Arm64Emitter *e, int size_code, int vd, int vn, int vm) {
    a64_emit(e, 0x4E006800u | ((uint32_t)(size_code & 3) << 22) | ((uint32_t)(vm & 31) << 16) | ((uint32_t)(vn & 31) << 5) | (vd & 31));
}
static inline void a64_vzip1(Arm64Emitter *e, int size_code, int vd, int vn, int vm) {
    a64_emit(e, 0x4E003800u | ((uint32_t)(size_code & 3) << 22) | ((uint32_t)(vm & 31) << 16) | ((uint32_t)(vn & 31) << 5) | (vd & 31));
}
static inline void a64_vzip2(Arm64Emitter *e, int size_code, int vd, int vn, int vm) {
    a64_emit(e, 0x4E007800u | ((uint32_t)(size_code & 3) << 22) | ((uint32_t)(vm & 31) << 16) | ((uint32_t)(vn & 31) << 5) | (vd & 31));
}
static inline void a64_vins_elem(Arm64Emitter *e, int size_code, int vd, unsigned dst_idx, int vn, unsigned src_idx) {
    uint32_t imm5 = ((dst_idx << (size_code + 1)) | (1u << size_code)) & 0x1Fu;
    uint32_t imm4 = (src_idx << size_code) & 0xFu;
    a64_emit(e, 0x6E000400u | (imm5 << 16) | (imm4 << 11) | ((uint32_t)(vn & 31) << 5) | (uint32_t)(vd & 31));
}
static inline void a64_vins_gp(Arm64Emitter *e, int size_code, int vd, unsigned dst_idx, int rn) {
    uint32_t imm5 = ((dst_idx << (size_code + 1)) | (1u << size_code)) & 0x1Fu;
    a64_emit(e, 0x4E001C00u | (imm5 << 16) | ((uint32_t)(rn & 31) << 5) | (uint32_t)(vd & 31));
}
static inline void a64_vdup_elem(Arm64Emitter *e, int size_code, int vd, int vn, unsigned src_idx) {
    uint32_t imm5 = ((src_idx << (size_code + 1)) | (1u << size_code)) & 0x1Fu;
    a64_emit(e, 0x4E000400u | (imm5 << 16) | ((uint32_t)(vn & 31) << 5) | (uint32_t)(vd & 31));
}
static inline void a64_vext16b(Arm64Emitter *e, int vd, int vn, int vm, unsigned byte_idx) {
    a64_emit(e, 0x6E000000u | ((uint32_t)(vm & 31) << 16) | ((byte_idx & 0xFu) << 11) | ((uint32_t)(vn & 31) << 5) | (uint32_t)(vd & 31));
}
static inline void a64_vrev64(Arm64Emitter *e, int size_code, int vd, int vn) {
    a64_emit(e, 0x4E200800u | ((uint32_t)(size_code & 3) << 22) | ((uint32_t)(vn & 31) << 5) | (uint32_t)(vd & 31));
}
static inline void a64_vtbl1(Arm64Emitter *e, int vd, int vn, int vm) {
    a64_emit(e, 0x4E000000u | ((uint32_t)(vm & 31) << 16) | ((uint32_t)(vn & 31) << 5) | (uint32_t)(vd & 31));
}
static inline void a64_vshl_imm(Arm64Emitter *e, int size_code, int vd, int vn, int shift) {
    uint32_t width = 8u << (size_code & 3);
    uint32_t immhb = (width + (uint32_t)shift) & 0x7Fu;
    a64_emit(e, 0x4F005400u | (immhb << 16) | ((uint32_t)(vn & 31) << 5) | (uint32_t)(vd & 31));
}
static inline void a64_vushr_imm(Arm64Emitter *e, int size_code, int vd, int vn, int shift) {
    uint32_t width = 8u << (size_code & 3);
    uint32_t immhb = (2u * width - (uint32_t)shift) & 0x7Fu;
    a64_emit(e, 0x6F000400u | (immhb << 16) | ((uint32_t)(vn & 31) << 5) | (uint32_t)(vd & 31));
}
static inline void a64_vsshr_imm(Arm64Emitter *e, int size_code, int vd, int vn, int shift) {
    uint32_t width = 8u << (size_code & 3);
    uint32_t immhb = (2u * width - (uint32_t)shift) & 0x7Fu;
    a64_emit(e, 0x4F000400u | (immhb << 16) | ((uint32_t)(vn & 31) << 5) | (uint32_t)(vd & 31));
}
static inline void a64_vins_s0(Arm64Emitter *e, int vd, int vn) {
    a64_emit(e, 0x6E040400u | ((uint32_t)(vn & 31) << 5) | (vd & 31));
}
static inline void a64_vins_d0(Arm64Emitter *e, int vd, int vn) {
    a64_emit(e, 0x6E080400u | ((uint32_t)(vn & 31) << 5) | (vd & 31));
}

/* ---- Control Flow & Barriers ---- */
static inline void a64_b(Arm64Emitter *e, int32_t byte_rel) {
    a64_emit(e, 0x14000000u | (((uint32_t)(byte_rel >> 2)) & 0x03FFFFFFu));
}

static inline void a64_b_cond(Arm64Emitter *e, int cc, int32_t byte_rel) {
    a64_emit(e, 0x54000000u | ((((uint32_t)(byte_rel >> 2)) & 0x7FFFFu) << 5) | (cc & 15));
}

static inline void a64_cbz(Arm64Emitter *e, int is64, int rt, int32_t byte_rel) {
    uint32_t sf = is64 ? (1u << 31) : 0u;
    a64_emit(e, sf | 0x34000000u | ((((uint32_t)(byte_rel >> 2)) & 0x7FFFFu) << 5) | (rt & 31));
}

static inline void a64_cbnz(Arm64Emitter *e, int is64, int rt, int32_t byte_rel) {
    uint32_t sf = is64 ? (1u << 31) : 0u;
    a64_emit(e, sf | 0x35000000u | ((((uint32_t)(byte_rel >> 2)) & 0x7FFFFu) << 5) | (rt & 31));
}

static inline void a64_blr(Arm64Emitter *e, int rn) {
    a64_emit(e, 0xD63F0000u | ((uint32_t)(rn & 31) << 5));
}

static inline void a64_br(Arm64Emitter *e, int rn) {
    a64_emit(e, 0xD61F0000u | ((uint32_t)(rn & 31) << 5));
}

static inline void a64_ret(Arm64Emitter *e) {
    a64_emit(e, 0xD65F03C0u);
}

static inline void a64_nop(Arm64Emitter *e) {
    a64_emit(e, 0xD503201Fu);
}

static inline void a64_dmb_ish(Arm64Emitter *e) {
    a64_emit(e, 0xD5033BBFu);
}

static inline void a64_yield(Arm64Emitter *e) {
    a64_emit(e, 0xD503203Fu);
}

/* Load a 64-bit address into X16 and BLR X16 (safe for calling any C helper). */
static inline void a64_call_abs(Arm64Emitter *e, uintptr_t fn_addr) {
    a64_mov_imm64(e, A64_X16, (uint64_t)fn_addr);
    a64_blr(e, A64_X16);
}

#endif /* BB_JIT_ARM64_EMIT_H */
