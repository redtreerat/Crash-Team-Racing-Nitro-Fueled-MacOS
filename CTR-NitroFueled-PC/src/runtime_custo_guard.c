/* Online peer customization bounds & roster guard (ARM64 JIT pre-hooks).
 *
 * Online peers running OCTR v0.9.8+ with the built-in content pack (Hatsune Miku
 * + Tacho's Grand Prix pack) can send wheel/paint/sticker indices beyond the base
 * PS4 1.21 customization tables, or custom driver/kart names not installed locally.
 *
 * Base CTR 1.21 validates outfits and stickers, but omits upper-bound checks when
 * indexing wheels (custoData+0x28) and paints/colorschemes (custoData+0x10), causing
 * an immediate out-of-bounds read -> SIGSEGV inside sprintf("generated/%s", ...) /
 * strlen when a peer joins a lobby wearing Grand Prix cosmetics.
 *
 * This module locates the exact functions and global singleton pointers in the loaded
 * eboot image by byte signature (edition- and firmware-independent across USA/EU 1.21)
 * and registers zero-overhead JIT pre-hooks that clamp out-of-bounds cosmetic indices
 * against the live igDataList counts and substitute unknown drivers/karts with the
 * first valid local roster entry. */
#include "runtime.h"
#include <stdio.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>

#if BB_GUEST_CPU_JIT

typedef struct CustoGuardState {
    uint8_t **custo_mgr_slot;  /* points to global g_customizationManager (e.g. image+0x2ad9c38) */
    uint8_t **sys_data_slot;   /* points to global g_systemData (e.g. image+0x2ad4b70) */
} CustoGuardState;

static CustoGuardState g_custo_guard;

static int32_t read_le32(const uint8_t *p) {
    int32_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static size_t find_unique_sig(const uint8_t *buf, size_t len,
                              const int16_t *pat, size_t pat_len) {
    if (!buf || pat_len == 0 || len < pat_len) return (size_t)-1;
    const uint8_t first = (uint8_t)pat[0];
    size_t found = (size_t)-1;
    size_t pos = 0;
    const size_t limit = len - pat_len;
    while (pos <= limit) {
        const uint8_t *hit = (const uint8_t *)memchr(buf + pos, first, limit - pos + 1);
        if (!hit) break;
        size_t off = (size_t)(hit - buf);
        int ok = 1;
        for (size_t i = 1; i < pat_len; ++i) {
            if (pat[i] >= 0 && buf[off + i] != (uint8_t)pat[i]) {
                ok = 0;
                break;
            }
        }
        if (ok) {
            if (found != (size_t)-1) return (size_t)-1; /* ambiguous */
            found = off;
        }
        pos = off + 1;
    }
    return found;
}

static int32_t list_count_at(uint8_t *custo_data, size_t list_offset) {
    if (!custo_data) return 0;
    uint8_t *list = *(uint8_t **)(custo_data + list_offset);
    if (!list) return 0;
    int32_t count = *(int32_t *)(list + 0xc);
    return (count > 0 && count < 65536) ? count : 0;
}

static uint8_t *get_custo_data(const CustoGuardState *st) {
    if (!st || !st->custo_mgr_slot) return NULL;
    uint8_t *mgr = *st->custo_mgr_slot;
    if (!mgr) return NULL;
    return *(uint8_t **)(mgr + 0x110);
}

/* Validate a peer igString name against g_systemData->list_offset (0x18=drivers, 0x20=karts).
 * If unknown, replaces *slot with the first valid entry's igString (incrementing its atomic
 * refcount at -8) and returns 1. Returns 0 if already valid or roster not yet ready. */
static int sanitize_roster_name(const CustoGuardState *st, size_t list_offset,
                                const char **slot, const char *kind, int player_idx) {
    if (!st || !st->sys_data_slot || !slot) return 0;
    const char *want = *slot;
    if (!want || want[0] == '\0') return 0;

    uint8_t *sys_data = *st->sys_data_slot;
    if (!sys_data) return 0;
    uint8_t *list = *(uint8_t **)(sys_data + list_offset);
    if (!list) return 0;

    int32_t count = *(int32_t *)(list + 0xc);
    uint8_t **items = *(uint8_t ***)(list + 0x20);
    if (!items || count <= 0 || count > 1024) return 0;

    const char *fallback = NULL;
    for (int32_t i = 0; i < count; ++i) {
        uint8_t *entry = items[i];
        if (!entry) continue;
        uint8_t *obj = *(uint8_t **)(entry + 0x10);
        if (!obj) continue;
        const char *name = *(const char **)(obj + 0x58);
        if (!name || name[0] == '\0') continue;
        if (!fallback) fallback = name;
        if (strcmp(name, want) == 0) return 0; /* known locally */
    }

    if (!fallback) return 0;
    /* Retain fallback igString (atomic refcount lives at -8 bytes, matching eboot 0xdf6656/0xdf667a). */
    __atomic_fetch_add((uint32_t *)((uintptr_t)fallback - 8), 1u, __ATOMIC_ACQ_REL);
    *slot = fallback;
    fprintf(stderr, "Online custo guard: peer %d unknown %s '%s' -> '%s'\n",
            player_idx, kind, want, fallback);
    return 1;
}

static void hook_receive_peer_custo(GuestCpuState *cpu, void *user_data) {
    const CustoGuardState *st = (const CustoGuardState *)user_data;
    uint8_t *pkt = (uint8_t *)(uintptr_t)cpu->gpr[GUEST_RSI];
    if (!pkt) return;
    if (*(uint32_t *)(pkt + 0x20) < 8u) return;

    int32_t player_idx = *(int32_t *)(pkt + 0xb0);
    uint8_t *custo_data = get_custo_data(st);
    if (custo_data) {
        int32_t wheel_count   = list_count_at(custo_data, 0x28);
        int32_t paint_count   = list_count_at(custo_data, 0x10);
        int32_t sticker_count = list_count_at(custo_data, 0x20);

        int32_t *wheel   = (int32_t *)(pkt + 0x74);
        int32_t *paint   = (int32_t *)(pkt + 0x78);
        int32_t *decal   = (int32_t *)(pkt + 0x7c);
        int32_t *sticker = (int32_t *)(pkt + 0x80);

        if (wheel_count > 0 && (*wheel < 0 || *wheel >= wheel_count)) {
            fprintf(stderr, "Online custo guard: peer %d wheel %d >= %d -> 0\n",
                    player_idx, *wheel, wheel_count);
            *wheel = 0;
        }
        if (paint_count > 0 && (*paint < 0 || *paint >= paint_count)) {
            fprintf(stderr, "Online custo guard: peer %d paint %d >= %d -> 0\n",
                    player_idx, *paint, paint_count);
            *paint = 0;
        }
        if (*decal < -1) {
            *decal = -1;
        }
        if (sticker_count > 0 && (*sticker < 0 || *sticker >= sticker_count)) {
            fprintf(stderr, "Online custo guard: peer %d sticker %d >= %d -> 0\n",
                    player_idx, *sticker, sticker_count);
            *sticker = 0;
        }
    }

    sanitize_roster_name(st, 0x18, (const char **)(pkt + 0x88), "driver", player_idx);
    if (sanitize_roster_name(st, 0x20, (const char **)(pkt + 0x98), "kart", player_idx)) {
        /* Decal index belonged to the unknown kart; clear it so default kart uses no decal. */
        *(int32_t *)(pkt + 0x7c) = -1;
    }
}

/* Belt-and-suspenders guard on loadPlayerWheels(custoMgr, playerIdx, slot, ...):
 * prevents unchecked wheels->data[idx] dereference even from non-lobby callers. */
static void hook_load_player_wheels(GuestCpuState *cpu, void *user_data) {
    const CustoGuardState *st = (const CustoGuardState *)user_data;
    uint8_t *custo_mgr = (uint8_t *)(uintptr_t)cpu->gpr[GUEST_RDI];
    uint32_t player_idx = (uint32_t)cpu->gpr[GUEST_RSI];
    uint32_t slot = (uint32_t)cpu->gpr[GUEST_RDX];
    if (!custo_mgr || player_idx >= 8u || slot != 0u) return;

    int32_t wheel_count = list_count_at(get_custo_data(st), 0x28);
    if (wheel_count <= 0) return;

    int32_t *wheel = (int32_t *)(custo_mgr + (size_t)player_idx * 0x88u + 0x10u);
    if (*wheel != -1 && (*wheel < 0 || *wheel >= wheel_count)) {
        fprintf(stderr, "Online custo guard: clamped player %u wheel %d >= %d -> 0\n",
                player_idx, *wheel, wheel_count);
        *wheel = 0;
    }
}

/* Belt-and-suspenders guard on applyPlayerPaint(custoMgr, playerIdx):
 * prevents unchecked paints->data[idx] dereference even from non-lobby callers. */
static void hook_apply_player_paint(GuestCpuState *cpu, void *user_data) {
    const CustoGuardState *st = (const CustoGuardState *)user_data;
    uint8_t *custo_mgr = (uint8_t *)(uintptr_t)cpu->gpr[GUEST_RDI];
    uint32_t player_idx = (uint32_t)cpu->gpr[GUEST_RSI];
    if (!custo_mgr || player_idx >= 8u) return;

    int32_t paint_count = list_count_at(get_custo_data(st), 0x10);
    if (paint_count <= 0) return;

    int32_t *paint = (int32_t *)(custo_mgr + (size_t)player_idx * 0x88u + 0x30u);
    if (*paint < 0 || *paint >= paint_count) {
        fprintf(stderr, "Online custo guard: clamped player %u paint %d >= %d -> 0\n",
                player_idx, *paint, paint_count);
        *paint = 0;
    }
}

void runtime_install_custo_guard(uint8_t *image, size_t size) {
    if (!image || size < 0x1000000u) return;
    /* Executable code resides in the first ~28 MiB of the eboot image. */
    size_t scan_len = size < 0x1c00000u ? size : 0x1c00000u;

    /* 1. receivePeerCustoUpdate (USA 1.21 6.72+: 0xec03c0) */
    static const int16_t sig_recv[] = {
        0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
        0x53, 0x48, 0x83, 0xec, 0x68, 0x48, 0x8b, 0x05, -1, -1, -1, -1,
        0x48, 0x89, 0x7d, 0x98, 0x49, 0x89, 0xf7, 0x4d, 0x85, 0xff,
        0x48, 0x8b, 0x00, 0x48, 0x89, 0x45, 0xd0, 0x0f, 0x84, -1, -1, -1, -1,
        0x41, 0x83, 0x7f, 0x20, 0x08
    };
    /* 2. loadPlayerWheels (USA 1.21 6.72+: 0xf63880); +0x35 is `call getCustoMgr` */
    static const int16_t sig_wheels[] = {
        0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
        0x53, 0x48, 0x81, 0xec, 0xb8, 0x00, 0x00, 0x00,
        0x48, 0x8b, 0x05, -1, -1, -1, -1, 0x89, 0xd3, 0x41, 0x89, 0xce,
        0x41, 0x89, 0xf4, 0x49, 0x89, 0xff, 0x85, 0xdb, 0x48, 0x8b, 0x00,
        0x48, 0x89, 0x45, 0xd0, 0x0f, 0x85, -1, -1, -1, -1,
        0xe8, -1, -1, -1, -1, 0x48, 0x8b, 0x80, 0x10, 0x01, 0x00, 0x00,
        0x48, 0x8b, 0x40, 0x28
    };
    /* 3. applyPlayerPaint body (USA 1.21 6.72+: 0xfd0c3a, function entry at -0x3a) */
    static const int16_t sig_paint[] = {
        0x49, 0x63, 0xc7, 0x48, 0x69, 0xc0, 0x88, 0x00, 0x00, 0x00,
        0x4d, 0x63, 0x74, 0x06, 0x30, 0xe8, -1, -1, -1, -1,
        0x48, 0x8b, 0x80, 0x10, 0x01, 0x00, 0x00,
        0x48, 0x8b, 0x40, 0x10, 0x48, 0x8b, 0x40, 0x20, 0x4a, 0x8b, 0x34, 0xf0
    };
    /* 4. getDefaultOutfit global load (USA 1.21 6.72+: 0xfec62c); +10 is disp32 to g_systemData */
    static const int16_t sig_sysdata[] = {
        0x48, 0xc7, 0x03, 0x00, 0x00, 0x00, 0x00,
        0x48, 0x8b, 0x05, -1, -1, -1, -1,
        0x48, 0x8b, 0x78, 0x18, 0xe8, -1, -1, -1, -1, 0x48, 0x85, 0xc0, 0x75, 0x12
    };

    size_t off_recv    = find_unique_sig(image, scan_len, sig_recv, sizeof(sig_recv)/sizeof(sig_recv[0]));
    size_t off_wheels  = find_unique_sig(image, scan_len, sig_wheels, sizeof(sig_wheels)/sizeof(sig_wheels[0]));
    size_t off_paint_b = find_unique_sig(image, scan_len, sig_paint, sizeof(sig_paint)/sizeof(sig_paint[0]));
    size_t off_sysdata = find_unique_sig(image, scan_len, sig_sysdata, sizeof(sig_sysdata)/sizeof(sig_sysdata[0]));

    memset(&g_custo_guard, 0, sizeof(g_custo_guard));

    /* Resolve g_customizationManager from `call getCustoMgr` at off_wheels+0x35. */
    if (off_wheels != (size_t)-1) {
        size_t call_off = off_wheels + 0x35u;
        int64_t get_fn = (int64_t)call_off + 5 + read_le32(image + call_off + 1);
        if (get_fn >= 0 && (size_t)get_fn + 7 <= scan_len &&
            image[get_fn] == 0x48 && image[get_fn + 1] == 0x8b && image[get_fn + 2] == 0x05) {
            int64_t slot_off = get_fn + 7 + read_le32(image + get_fn + 3);
            if (slot_off >= 0 && (size_t)slot_off + 8 <= size) {
                g_custo_guard.custo_mgr_slot = (uint8_t **)(image + slot_off);
            }
        }
    }

    /* Resolve g_systemData from `movq disp(%rip), %rax` at off_sysdata+7. */
    if (off_sysdata != (size_t)-1) {
        int64_t slot_off = (int64_t)off_sysdata + 14 + read_le32(image + off_sysdata + 10);
        if (slot_off >= 0 && (size_t)slot_off + 8 <= size) {
            g_custo_guard.sys_data_slot = (uint8_t **)(image + slot_off);
        }
    }

    size_t off_paint = (size_t)-1;
    if (off_paint_b != (size_t)-1 && off_paint_b >= 0x3au) {
        size_t cand = off_paint_b - 0x3au;
        if (image[cand] == 0x55 && image[cand + 1] == 0x48 &&
            image[cand + 2] == 0x89 && image[cand + 3] == 0xe5) {
            off_paint = cand;
        }
    }

    if (!g_custo_guard.custo_mgr_slot) {
        fprintf(stderr, "Online custo guard: customization manager signature not matched; skipping\n");
        return;
    }

    int installed = 0;
    if (off_recv != (size_t)-1 &&
        guest_cpu_add_pre_hook((uintptr_t)(image + off_recv), hook_receive_peer_custo, &g_custo_guard) == 0) {
        ++installed;
    }
    if (off_wheels != (size_t)-1 &&
        guest_cpu_add_pre_hook((uintptr_t)(image + off_wheels), hook_load_player_wheels, &g_custo_guard) == 0) {
        ++installed;
    }
    if (off_paint != (size_t)-1 &&
        guest_cpu_add_pre_hook((uintptr_t)(image + off_paint), hook_apply_player_paint, &g_custo_guard) == 0) {
        ++installed;
    }

    printf("Online custo guard: installed %d hooks (recv=0x%zx, wheels=0x%zx, paint=0x%zx)\n",
           installed,
           off_recv == (size_t)-1 ? 0 : off_recv,
           off_wheels == (size_t)-1 ? 0 : off_wheels,
           off_paint == (size_t)-1 ? 0 : off_paint);
}

#else

void runtime_install_custo_guard(uint8_t *image, size_t size) {
    (void)image;
    (void)size;
}

#endif
