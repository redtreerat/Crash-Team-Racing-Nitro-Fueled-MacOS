/* Native macOS USB/HID controller bridge (IOKit USB + IOHIDManager -> SDL3 virtual gamepad + GameCube mappings).
 * Zero external runtime dependencies: links only macOS system IOKit & CoreFoundation + SDL3. */
#include "pad_usb_mac.h"

#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOCFPlugIn.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/hid/IOHIDManager.h>
#include <IOKit/usb/IOUSBLib.h>
#include <pthread.h>
#include <unistd.h>
#endif

/* --- Pure protocol & mapping helpers (compiled on all platforms for unit tests) --- */

#define USB_VID_MAYFLASH               0x0079
#define USB_VID_NINTENDO               0x057E

#define USB_PID_MAYFLASH_GC_1          0x1843
#define USB_PID_MAYFLASH_GC_2          0x1844
#define USB_PID_MAYFLASH_GC_3          0x1846
#define USB_PID_NINTENDO_GC_ADAPTER    0x0337
#define USB_PID_NINTENDO_JOYCON_L      0x2006
#define USB_PID_NINTENDO_JOYCON_R      0x2007
#define USB_PID_NINTENDO_SWITCH_PRO    0x2009
#define USB_PID_NINTENDO_JOYCON_GRIP   0x200E
#define USB_PID_NINTENDO_JOYCON2_L     0x2066
#define USB_PID_NINTENDO_JOYCON2_R     0x2067
#define USB_PID_NINTENDO_JOYCON2_PAIR  0x2068
#define USB_PID_NINTENDO_SWITCH2_PRO   0x2069
#define USB_PID_NINTENDO_NSO_GAMECUBE  0x2073

static int16_t clamp_s16(int v) {
    if (v < -32768) return -32768;
    if (v > 32767) return 32767;
    return (int16_t)v;
}

static int16_t scale_calibrated_stick(int raw, int *min_v, int center, int *max_v, int invert) {
    if (raw < *min_v) *min_v = raw;
    if (raw > *max_v) *max_v = raw;
    int delta = raw - center;
    if (invert) delta = -delta;
    int span = (delta >= 0) ? (invert ? (center - *min_v) : (*max_v - center))
                            : (invert ? (*max_v - center) : (center - *min_v));
    if (span < 16) span = 16;
    long long scaled = ((long long)delta * 32767LL) / (long long)span;
    if (scaled < -32768LL) scaled = -32768LL;
    if (scaled > 32767LL) scaled = 32767LL;
    return (int16_t)scaled;
}

static int16_t scale_calibrated_trigger(int raw, int *rest_v, int *max_v) {
    if (raw < *rest_v) *rest_v = raw;
    if (raw > *max_v) *max_v = raw;
    if (raw <= *rest_v) {
        return -32768;
    }
    int span = *max_v - *rest_v;
    if (span < 48) span = 48;
    long long scaled = (((long long)(raw - *rest_v) * 65535LL) / (long long)span) - 32768LL;
    if (scaled < -32768LL) scaled = -32768LL;
    if (scaled > 32767LL) scaled = 32767LL;
    return (int16_t)scaled;
}

int pad_usb_is_switch2_usb_device(uint16_t vid, uint16_t pid) {
    if (vid != USB_VID_NINTENDO) {
        return 0;
    }
    return pid == USB_PID_NINTENDO_JOYCON2_L ||
           pid == USB_PID_NINTENDO_JOYCON2_R ||
           pid == USB_PID_NINTENDO_JOYCON2_PAIR ||
           pid == USB_PID_NINTENDO_SWITCH2_PRO ||
           pid == USB_PID_NINTENDO_NSO_GAMECUBE;
}

const char *pad_usb_friendly_name(uint16_t vid, uint16_t pid, PadUsbProto proto) {
    if (vid == USB_VID_NINTENDO) {
        switch (pid) {
        case USB_PID_NINTENDO_SWITCH2_PRO:
            return "Nintendo Switch 2 Pro Controller (USB)";
        case USB_PID_NINTENDO_JOYCON2_L:
            return "Nintendo Joy-Con 2 (L) (USB)";
        case USB_PID_NINTENDO_JOYCON2_R:
            return "Nintendo Joy-Con 2 (R) (USB)";
        case USB_PID_NINTENDO_JOYCON2_PAIR:
            return "Nintendo Joy-Con 2 (L/R) (USB)";
        case USB_PID_NINTENDO_NSO_GAMECUBE:
            return "Nintendo Switch 2 GameCube Controller (USB)";
        case USB_PID_NINTENDO_GC_ADAPTER:
            return "Nintendo GameCube Controller (Adapter)";
        case USB_PID_NINTENDO_SWITCH_PRO:
            return "Nintendo Switch Pro Controller";
        case USB_PID_NINTENDO_JOYCON_L:
            return "Nintendo Joy-Con (L)";
        case USB_PID_NINTENDO_JOYCON_R:
            return "Nintendo Joy-Con (R)";
        case USB_PID_NINTENDO_JOYCON_GRIP:
            return "Nintendo Joy-Con (L/R)";
        default:
            break;
        }
    }
    if (proto == PAD_USB_PROTO_GAMECUBE_WUP) {
        return "Nintendo GameCube Controller (Adapter)";
    }
    if (proto == PAD_USB_PROTO_SWITCH2) {
        return "Nintendo Switch 2 Controller (USB)";
    }
    return "USB Controller";
}

static void unpack_switch_stick_12bit(const uint8_t p[3], int *out_x, int *out_y) {
    *out_x = (int)p[0] | (((int)p[1] & 0x0F) << 8);
    *out_y = ((int)p[1] >> 4) | ((int)p[2] << 4);
}

static void init_switch2_cal_if_needed(PadUsbAnalogCal *cal, const int raw_sticks[4],
                                       int has_analog_trig, int raw_lt, int raw_rt) {
    if (!cal || cal->initialized) {
        return;
    }
    cal->initialized = 1;
    for (int i = 0; i < 4; ++i) {
        int c = raw_sticks[i];
        if (c < 1600 || c > 2496) {
            c = 2048;
        }
        cal->stick_center[i] = c;
        cal->stick_min[i] = c - 1450;
        cal->stick_max[i] = c + 1450;
    }
    if (has_analog_trig) {
        cal->trig_rest[0] = (raw_lt >= 0 && raw_lt <= 80) ? raw_lt : 32;
        cal->trig_rest[1] = (raw_rt >= 0 && raw_rt <= 80) ? raw_rt : 32;
        cal->trig_max[0] = cal->trig_rest[0] + 190;
        cal->trig_max[1] = cal->trig_rest[1] + 190;
        if (cal->trig_max[0] > 255) cal->trig_max[0] = 255;
        if (cal->trig_max[1] > 255) cal->trig_max[1] = 255;
    } else {
        cal->trig_rest[0] = cal->trig_rest[1] = 0;
        cal->trig_max[0] = cal->trig_max[1] = 255;
    }
}

int pad_usb_parse_switch2_report(const uint8_t *pkt, size_t len, uint16_t pid,
                                 int single_sideways, PadUsbAnalogCal *cal, PadUsbState *state) {
    if (!pkt || !state || len < 12) {
        return -1;
    }

    const uint8_t report_id = pkt[0];
    const int is_nso_gc = (pid == USB_PID_NINTENDO_NSO_GAMECUBE);
    const int is_jc2_l = (pid == USB_PID_NINTENDO_JOYCON2_L);
    const int is_jc2_r = (pid == USB_PID_NINTENDO_JOYCON2_R);

    int raw_sticks[4] = {2048, 2048, 2048, 2048};
    int have_analog_trig = 0;
    int raw_lt = 0, raw_rt = 0;
    int btn_b = 0, btn_a = 0, btn_y = 0, btn_x = 0;
    int btn_up = 0, btn_down = 0, btn_left = 0, btn_right = 0;
    int btn_l = 0, btn_r = 0, btn_zl = 0, btn_zr = 0;
    int btn_plus = 0, btn_minus = 0, btn_ls = 0, btn_rs = 0;
    int btn_home = 0, btn_capture = 0, btn_c = 0;
    int btn_gl = 0, btn_gr = 0, btn_l_sl = 0, btn_l_sr = 0, btn_r_sl = 0, btn_r_sr = 0;

    if (report_id == 0x05) {
        if (len < 17) {
            return -1;
        }
        const uint8_t b0 = pkt[5];
        const uint8_t b1 = pkt[6];
        const uint8_t b2 = pkt[7];
        const uint8_t b3 = pkt[8];

        btn_y = (b0 & 0x01u) != 0;
        btn_x = (b0 & 0x02u) != 0;
        btn_b = (b0 & 0x04u) != 0;
        btn_a = (b0 & 0x08u) != 0;
        btn_r_sr = (b0 & 0x10u) != 0;
        btn_r_sl = (b0 & 0x20u) != 0;
        btn_r = (b0 & 0x40u) != 0;
        btn_zr = (b0 & 0x80u) != 0;

        btn_minus = (b1 & 0x01u) != 0;
        btn_plus = (b1 & 0x02u) != 0;
        btn_rs = (b1 & 0x04u) != 0;
        btn_ls = (b1 & 0x08u) != 0;
        btn_home = (b1 & 0x10u) != 0;
        btn_capture = (b1 & 0x20u) != 0;
        btn_c = (b1 & 0x40u) != 0;

        btn_down = (b2 & 0x01u) != 0;
        btn_up = (b2 & 0x02u) != 0;
        btn_right = (b2 & 0x04u) != 0;
        btn_left = (b2 & 0x08u) != 0;
        btn_l_sr = (b2 & 0x10u) != 0;
        btn_l_sl = (b2 & 0x20u) != 0;
        btn_l = (b2 & 0x40u) != 0;
        btn_zl = (b2 & 0x80u) != 0;

        btn_gr = (b3 & 0x01u) != 0;
        btn_gl = (b3 & 0x02u) != 0;

        unpack_switch_stick_12bit(pkt + 11, &raw_sticks[0], &raw_sticks[1]);
        unpack_switch_stick_12bit(pkt + 14, &raw_sticks[2], &raw_sticks[3]);

        if (is_nso_gc && len >= 63) {
            have_analog_trig = 1;
            raw_lt = pkt[61];
            raw_rt = pkt[62];
        }
    } else if (report_id == 0x09 || report_id == 0x0A || report_id == 0x07 || report_id == 0x08) {
        if (len < 12) {
            return -1;
        }
        const uint8_t d1 = pkt[3];
        const uint8_t d2 = pkt[4];
        const uint8_t d3 = pkt[5];

        btn_b = (d1 & 0x01u) != 0;
        btn_a = (d1 & 0x02u) != 0;
        btn_y = (d1 & 0x04u) != 0;
        btn_x = (d1 & 0x08u) != 0;
        btn_r = (d1 & 0x10u) != 0;
        btn_zr = (d1 & 0x20u) != 0;
        btn_plus = (d1 & 0x40u) != 0;
        btn_rs = (d1 & 0x80u) != 0;

        btn_down = (d2 & 0x01u) != 0;
        btn_right = (d2 & 0x02u) != 0;
        btn_left = (d2 & 0x04u) != 0;
        btn_up = (d2 & 0x08u) != 0;
        btn_l = (d2 & 0x10u) != 0;
        btn_zl = (d2 & 0x20u) != 0;
        btn_minus = (d2 & 0x40u) != 0;
        btn_ls = (d2 & 0x80u) != 0;

        btn_home = (d3 & 0x01u) != 0;
        btn_capture = (d3 & 0x02u) != 0;
        btn_gr = (d3 & 0x04u) != 0;
        btn_gl = (d3 & 0x08u) != 0;
        btn_c = (d3 & 0x10u) != 0;
        btn_r_sl = (d3 & 0x20u) != 0;
        btn_r_sr = (d3 & 0x40u) != 0;
        btn_l_sl = (d3 & 0x20u) != 0;
        btn_l_sr = (d3 & 0x40u) != 0;

        unpack_switch_stick_12bit(pkt + 6, &raw_sticks[0], &raw_sticks[1]);
        unpack_switch_stick_12bit(pkt + 9, &raw_sticks[2], &raw_sticks[3]);

        if ((is_nso_gc || report_id == 0x0A) && len >= 15) {
            have_analog_trig = 1;
            raw_lt = pkt[13];
            raw_rt = pkt[14];
        }
    } else {
        return 0;
    }

    PadUsbAnalogCal local_cal;
    if (!cal) {
        memset(&local_cal, 0, sizeof(local_cal));
        cal = &local_cal;
    }
    init_switch2_cal_if_needed(cal, raw_sticks, have_analog_trig, raw_lt, raw_rt);

    const int16_t lx = scale_calibrated_stick(raw_sticks[0], &cal->stick_min[0], cal->stick_center[0], &cal->stick_max[0], 0);
    const int16_t ly = scale_calibrated_stick(raw_sticks[1], &cal->stick_min[1], cal->stick_center[1], &cal->stick_max[1], 1);
    const int16_t rx = scale_calibrated_stick(raw_sticks[2], &cal->stick_min[2], cal->stick_center[2], &cal->stick_max[2], 0);
    const int16_t ry = scale_calibrated_stick(raw_sticks[3], &cal->stick_min[3], cal->stick_center[3], &cal->stick_max[3], 1);

    uint32_t buttons = 0;
    int16_t out_lx = lx, out_ly = ly, out_rx = rx, out_ry = ry;
    int16_t out_lt = -32768, out_rt = -32768;

    if (is_jc2_l && single_sideways) {
        out_lx = clamp_s16(-(int)ly);
        out_ly = lx;
        out_rx = 0;
        out_ry = 0;
        if (btn_left)    buttons |= (1u << SDL_GAMEPAD_BUTTON_SOUTH);
        if (btn_up)      buttons |= (1u << SDL_GAMEPAD_BUTTON_EAST);
        if (btn_down)    buttons |= (1u << SDL_GAMEPAD_BUTTON_WEST);
        if (btn_right)   buttons |= (1u << SDL_GAMEPAD_BUTTON_NORTH);
        if (btn_l_sl)    buttons |= (1u << SDL_GAMEPAD_BUTTON_LEFT_SHOULDER);
        if (btn_l_sr)    buttons |= (1u << SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER);
        if (btn_minus)   buttons |= (1u << SDL_GAMEPAD_BUTTON_START);
        if (btn_capture) buttons |= (1u << SDL_GAMEPAD_BUTTON_BACK);
        if (btn_ls)      buttons |= (1u << SDL_GAMEPAD_BUTTON_LEFT_STICK);
        if (btn_l)       out_lt = 32767;
        if (btn_zl)      out_rt = 32767;
    } else if (is_jc2_r && single_sideways) {
        out_lx = ry;
        out_ly = clamp_s16(-(int)rx);
        out_rx = 0;
        out_ry = 0;
        if (btn_a)    buttons |= (1u << SDL_GAMEPAD_BUTTON_SOUTH);
        if (btn_x)    buttons |= (1u << SDL_GAMEPAD_BUTTON_EAST);
        if (btn_b)    buttons |= (1u << SDL_GAMEPAD_BUTTON_WEST);
        if (btn_y)    buttons |= (1u << SDL_GAMEPAD_BUTTON_NORTH);
        if (btn_r_sl) buttons |= (1u << SDL_GAMEPAD_BUTTON_LEFT_SHOULDER);
        if (btn_r_sr) buttons |= (1u << SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER);
        if (btn_plus) buttons |= (1u << SDL_GAMEPAD_BUTTON_START);
        if (btn_home) buttons |= (1u << SDL_GAMEPAD_BUTTON_GUIDE);
        if (btn_c)    buttons |= (1u << SDL_GAMEPAD_BUTTON_MISC2);
        if (btn_rs)   buttons |= (1u << SDL_GAMEPAD_BUTTON_LEFT_STICK);
        if (btn_r)    out_lt = 32767;
        if (btn_zr)   out_rt = 32767;
    } else if (is_nso_gc) {
        if (btn_a)       buttons |= (1u << SDL_GAMEPAD_BUTTON_SOUTH);
        if (btn_x)       buttons |= (1u << SDL_GAMEPAD_BUTTON_EAST);
        if (btn_b)       buttons |= (1u << SDL_GAMEPAD_BUTTON_WEST);
        if (btn_y)       buttons |= (1u << SDL_GAMEPAD_BUTTON_NORTH);
        if (btn_plus)    buttons |= (1u << SDL_GAMEPAD_BUTTON_START);
        if (btn_minus)   buttons |= (1u << SDL_GAMEPAD_BUTTON_BACK);
        if (btn_home)    buttons |= (1u << SDL_GAMEPAD_BUTTON_GUIDE);
        if (btn_capture) buttons |= (1u << SDL_GAMEPAD_BUTTON_MISC1);
        if (btn_c)       buttons |= (1u << SDL_GAMEPAD_BUTTON_MISC2);
        if (btn_zl)      buttons |= (1u << SDL_GAMEPAD_BUTTON_LEFT_SHOULDER);
        if (btn_zr)      buttons |= (1u << SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER);
        if (btn_l)       buttons |= (1u << SDL_GAMEPAD_BUTTON_MISC3);
        if (btn_r)       buttons |= (1u << SDL_GAMEPAD_BUTTON_MISC4);
        if (btn_up)      buttons |= (1u << SDL_GAMEPAD_BUTTON_DPAD_UP);
        if (btn_down)    buttons |= (1u << SDL_GAMEPAD_BUTTON_DPAD_DOWN);
        if (btn_left)    buttons |= (1u << SDL_GAMEPAD_BUTTON_DPAD_LEFT);
        if (btn_right)   buttons |= (1u << SDL_GAMEPAD_BUTTON_DPAD_RIGHT);

        if (have_analog_trig) {
            out_lt = scale_calibrated_trigger(raw_lt, &cal->trig_rest[0], &cal->trig_max[0]);
            out_rt = scale_calibrated_trigger(raw_rt, &cal->trig_rest[1], &cal->trig_max[1]);
        }
        if (btn_l) out_lt = 32767;
        if (btn_r) out_rt = 32767;
    } else {
        if (btn_b)       buttons |= (1u << SDL_GAMEPAD_BUTTON_SOUTH);
        if (btn_a)       buttons |= (1u << SDL_GAMEPAD_BUTTON_EAST);
        if (btn_y)       buttons |= (1u << SDL_GAMEPAD_BUTTON_WEST);
        if (btn_x)       buttons |= (1u << SDL_GAMEPAD_BUTTON_NORTH);
        if (btn_minus)   buttons |= (1u << SDL_GAMEPAD_BUTTON_BACK);
        if (btn_home)    buttons |= (1u << SDL_GAMEPAD_BUTTON_GUIDE);
        if (btn_plus)    buttons |= (1u << SDL_GAMEPAD_BUTTON_START);
        if (btn_ls)      buttons |= (1u << SDL_GAMEPAD_BUTTON_LEFT_STICK);
        if (btn_rs)      buttons |= (1u << SDL_GAMEPAD_BUTTON_RIGHT_STICK);
        if (btn_l)       buttons |= (1u << SDL_GAMEPAD_BUTTON_LEFT_SHOULDER);
        if (btn_r)       buttons |= (1u << SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER);
        if (btn_up)      buttons |= (1u << SDL_GAMEPAD_BUTTON_DPAD_UP);
        if (btn_down)    buttons |= (1u << SDL_GAMEPAD_BUTTON_DPAD_DOWN);
        if (btn_left)    buttons |= (1u << SDL_GAMEPAD_BUTTON_DPAD_LEFT);
        if (btn_right)   buttons |= (1u << SDL_GAMEPAD_BUTTON_DPAD_RIGHT);
        if (btn_capture) buttons |= (1u << SDL_GAMEPAD_BUTTON_MISC1);
        if (btn_c)       buttons |= (1u << SDL_GAMEPAD_BUTTON_MISC2);
        if (btn_gr || btn_r_sr) buttons |= (1u << SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1);
        if (btn_gl || btn_l_sl) buttons |= (1u << SDL_GAMEPAD_BUTTON_LEFT_PADDLE1);
        if (btn_r_sl)    buttons |= (1u << SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2);
        if (btn_l_sr)    buttons |= (1u << SDL_GAMEPAD_BUTTON_LEFT_PADDLE2);
        out_lt = btn_zl ? 32767 : -32768;
        out_rt = btn_zr ? 32767 : -32768;
    }

    state->buttons = buttons;
    state->lx = out_lx;
    state->ly = out_ly;
    state->rx = out_rx;
    state->ry = out_ry;
    state->lt = out_lt;
    state->rt = out_rt;
    return 1;
}

void pad_usb_combine_joycon2(const PadUsbState *left, const PadUsbState *right, PadUsbState *out) {
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->lt = -32768;
    out->rt = -32768;

    const uint32_t left_mask =
        (1u << SDL_GAMEPAD_BUTTON_BACK) |
        (1u << SDL_GAMEPAD_BUTTON_LEFT_STICK) |
        (1u << SDL_GAMEPAD_BUTTON_LEFT_SHOULDER) |
        (1u << SDL_GAMEPAD_BUTTON_DPAD_UP) |
        (1u << SDL_GAMEPAD_BUTTON_DPAD_DOWN) |
        (1u << SDL_GAMEPAD_BUTTON_DPAD_LEFT) |
        (1u << SDL_GAMEPAD_BUTTON_DPAD_RIGHT) |
        (1u << SDL_GAMEPAD_BUTTON_MISC1) |
        (1u << SDL_GAMEPAD_BUTTON_LEFT_PADDLE1) |
        (1u << SDL_GAMEPAD_BUTTON_LEFT_PADDLE2);

    const uint32_t right_mask =
        (1u << SDL_GAMEPAD_BUTTON_SOUTH) |
        (1u << SDL_GAMEPAD_BUTTON_EAST) |
        (1u << SDL_GAMEPAD_BUTTON_WEST) |
        (1u << SDL_GAMEPAD_BUTTON_NORTH) |
        (1u << SDL_GAMEPAD_BUTTON_GUIDE) |
        (1u << SDL_GAMEPAD_BUTTON_START) |
        (1u << SDL_GAMEPAD_BUTTON_RIGHT_STICK) |
        (1u << SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER) |
        (1u << SDL_GAMEPAD_BUTTON_MISC2) |
        (1u << SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1) |
        (1u << SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2);

    if (left) {
        out->buttons |= (left->buttons & left_mask);
        out->lx = left->lx;
        out->ly = left->ly;
        out->lt = left->lt;
    }
    if (right) {
        out->buttons |= (right->buttons & right_mask);
        out->rx = right->rx;
        out->ry = right->ry;
        out->rt = right->rt;
    }
}

int pad_usb_parse_gamecube_wup028_slot(const uint8_t slot[9], PadUsbAnalogCal *cal, PadUsbState *state) {
    if (!slot || !state) {
        return -1;
    }
    const uint8_t conn_type = (uint8_t)(slot[0] & 0x30u);
    if (conn_type == 0) {
        if (cal) {
            memset(cal, 0, sizeof(*cal));
        }
        return 0;
    }

    const int raw_sticks[4] = { (int)slot[3], (int)slot[4], (int)slot[5], (int)slot[6] };
    const int raw_lt = (int)slot[7];
    const int raw_rt = (int)slot[8];

    PadUsbAnalogCal local_cal;
    if (!cal) {
        memset(&local_cal, 0, sizeof(local_cal));
        cal = &local_cal;
    }
    if (!cal->initialized) {
        cal->initialized = 1;
        for (int i = 0; i < 4; ++i) {
            int c = raw_sticks[i];
            if (c < 96 || c > 160) {
                c = 128;
            }
            cal->stick_center[i] = c;
            cal->stick_min[i] = (c > 88) ? (c - 88) : 0;
            cal->stick_max[i] = (c + 88 <= 255) ? (c + 88) : 255;
        }
        cal->trig_rest[0] = (raw_lt <= 72) ? raw_lt : 32;
        cal->trig_rest[1] = (raw_rt <= 72) ? raw_rt : 32;
        cal->trig_max[0] = (cal->trig_rest[0] + 175 <= 255) ? (cal->trig_rest[0] + 175) : 255;
        cal->trig_max[1] = (cal->trig_rest[1] + 175 <= 255) ? (cal->trig_rest[1] + 175) : 255;
    }

    uint32_t buttons = 0;
    if (slot[1] & 0x01u) buttons |= (1u << SDL_GAMEPAD_BUTTON_SOUTH);
    if (slot[1] & 0x02u) buttons |= (1u << SDL_GAMEPAD_BUTTON_WEST);
    if (slot[1] & 0x04u) buttons |= (1u << SDL_GAMEPAD_BUTTON_EAST);
    if (slot[1] & 0x08u) buttons |= (1u << SDL_GAMEPAD_BUTTON_NORTH);
    if (slot[1] & 0x10u) buttons |= (1u << SDL_GAMEPAD_BUTTON_DPAD_LEFT);
    if (slot[1] & 0x20u) buttons |= (1u << SDL_GAMEPAD_BUTTON_DPAD_RIGHT);
    if (slot[1] & 0x40u) buttons |= (1u << SDL_GAMEPAD_BUTTON_DPAD_DOWN);
    if (slot[1] & 0x80u) buttons |= (1u << SDL_GAMEPAD_BUTTON_DPAD_UP);

    const int l_click = (slot[2] & 0x08u) != 0;
    const int r_click = (slot[2] & 0x04u) != 0;
    if (slot[2] & 0x01u) buttons |= (1u << SDL_GAMEPAD_BUTTON_START);
    if (slot[2] & 0x02u) buttons |= (1u << SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER);
    if (l_click)         buttons |= (1u << SDL_GAMEPAD_BUTTON_MISC3);
    if (r_click)         buttons |= (1u << SDL_GAMEPAD_BUTTON_MISC4);

    state->buttons = buttons;
    state->lx = scale_calibrated_stick(raw_sticks[0], &cal->stick_min[0], cal->stick_center[0], &cal->stick_max[0], 0);
    state->ly = scale_calibrated_stick(raw_sticks[1], &cal->stick_min[1], cal->stick_center[1], &cal->stick_max[1], 1);
    state->rx = scale_calibrated_stick(raw_sticks[2], &cal->stick_min[2], cal->stick_center[2], &cal->stick_max[2], 0);
    state->ry = scale_calibrated_stick(raw_sticks[3], &cal->stick_min[3], cal->stick_center[3], &cal->stick_max[3], 1);
    state->lt = l_click ? 32767 : scale_calibrated_trigger(raw_lt, &cal->trig_rest[0], &cal->trig_max[0]);
    state->rt = r_click ? 32767 : scale_calibrated_trigger(raw_rt, &cal->trig_rest[1], &cal->trig_max[1]);
    return 1;
}

size_t pad_usb_build_gamecube_wup028_rumble(const uint8_t slot_rumble[4], uint8_t out[5]) {
    out[0] = 0x11;
    out[1] = slot_rumble ? (slot_rumble[0] ? 1u : 0u) : 0u;
    out[2] = slot_rumble ? (slot_rumble[1] ? 1u : 0u) : 0u;
    out[3] = slot_rumble ? (slot_rumble[2] ? 1u : 0u) : 0u;
    out[4] = slot_rumble ? (slot_rumble[3] ? 1u : 0u) : 0u;
    return 5;
}

int pad_usb_is_gamecube_usb_device(uint16_t vid, uint16_t pid, const char *name) {
    if (vid == USB_VID_NINTENDO && (pid == USB_PID_NINTENDO_GC_ADAPTER || pid == USB_PID_NINTENDO_NSO_GAMECUBE)) {
        return 1;
    }
    if (vid == USB_VID_MAYFLASH && (pid == USB_PID_MAYFLASH_GC_1 || pid == USB_PID_MAYFLASH_GC_2 || pid == USB_PID_MAYFLASH_GC_3)) {
        return 1;
    }
    if (name && (SDL_strcasestr(name, "GameCube") || SDL_strcasestr(name, "Game Cube") ||
                 SDL_strcasestr(name, "WUP-028") || SDL_strcasestr(name, "GC/N64"))) {
        return 1;
    }
    return 0;
}

static void sanitize_sdl_name(const char *name, const char *fallback, char *out, size_t cap) {
    const char *src = (name && *name) ? name : fallback;
    size_t dst_i = 0;
    for (size_t i = 0; src[i] && dst_i + 1 < cap; ++i) {
        out[dst_i++] = (src[i] == ',') ? ' ' : src[i];
    }
    out[dst_i] = '\0';
}

int pad_usb_format_gamecube_hid_mapping(const char *guid_str, const char *name,
                                        int nbuttons, int naxes, char *out, size_t out_cap) {
    if (!guid_str || !*guid_str || !out || out_cap < 128) {
        return 0;
    }
    char clean_name[96];
    sanitize_sdl_name(name, "GameCube Controller (USB)", clean_name, sizeof(clean_name));

    const char *layout = (naxes >= 6)
        ? "a:b1,b:b0,x:b2,y:b3,start:b9,rightshoulder:b7,misc3:b4,misc4:b5,"
          "dpup:h0.1,dpdown:h0.4,dpleft:h0.8,dpright:h0.2,"
          "leftx:a0,lefty:a1,rightx:a5,righty:a2,lefttrigger:a3,righttrigger:a4,"
        : (nbuttons >= 12)
        ? "a:b1,b:b0,x:b2,y:b3,start:b9,leftshoulder:b4,rightshoulder:b5,"
          "lefttrigger:b6,righttrigger:b7,dpup:h0.1,dpdown:h0.4,dpleft:h0.8,dpright:h0.2,"
          "leftx:a0,lefty:a1,rightx:a2,righty:a3,"
        : "a:b1,b:b0,x:b2,y:b3,start:b9,rightshoulder:b7,lefttrigger:b4,righttrigger:b5,"
          "dpup:h0.1,dpdown:h0.4,dpleft:h0.8,dpright:h0.2,"
          "leftx:a0,lefty:a1,rightx:a2,righty:a3,";

    const int n = snprintf(out, out_cap, "%s,%s,%s", guid_str, clean_name, layout);
    return (n > 0 && (size_t)n < out_cap) ? 1 : 0;
}

/* --- macOS IOKit USB + IOHIDManager + SDL3 integration --- */

#ifdef __APPLE__

#define PAD_USB_MAX_DEVICES      4
#define PAD_USB_MAX_WUP_PORTS    4
#define PAD_USB_MAX_SW2_DEVS     8
#define PAD_USB_MAX_SEEN_HIDS    64
#define PAD_USB_VIRTUAL_NBUTTONS (SDL_GAMEPAD_BUTTON_MISC4 + 1)

typedef struct VirtualPadSlot {
    SDL_JoystickID sdl_id;
    SDL_Joystick *sdl_joy;
    PadUsbState pushed_state;
    int pushed_once;
} VirtualPadSlot;

static void virtual_pad_push(VirtualPadSlot *vp, const PadUsbState *snap, int dirty) {
    if (!vp || !vp->sdl_joy || (!dirty && vp->pushed_once)) {
        return;
    }
    for (int b = 0; b < PAD_USB_VIRTUAL_NBUTTONS; ++b) {
        const uint32_t mask = (1u << b);
        if (!vp->pushed_once || ((snap->buttons ^ vp->pushed_state.buttons) & mask)) {
            SDL_SetJoystickVirtualButton(vp->sdl_joy, b, (snap->buttons & mask) != 0);
        }
    }
    if (!vp->pushed_once || snap->lx != vp->pushed_state.lx) {
        SDL_SetJoystickVirtualAxis(vp->sdl_joy, SDL_GAMEPAD_AXIS_LEFTX, snap->lx);
    }
    if (!vp->pushed_once || snap->ly != vp->pushed_state.ly) {
        SDL_SetJoystickVirtualAxis(vp->sdl_joy, SDL_GAMEPAD_AXIS_LEFTY, snap->ly);
    }
    if (!vp->pushed_once || snap->rx != vp->pushed_state.rx) {
        SDL_SetJoystickVirtualAxis(vp->sdl_joy, SDL_GAMEPAD_AXIS_RIGHTX, snap->rx);
    }
    if (!vp->pushed_once || snap->ry != vp->pushed_state.ry) {
        SDL_SetJoystickVirtualAxis(vp->sdl_joy, SDL_GAMEPAD_AXIS_RIGHTY, snap->ry);
    }
    if (!vp->pushed_once || snap->lt != vp->pushed_state.lt) {
        SDL_SetJoystickVirtualAxis(vp->sdl_joy, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, snap->lt);
    }
    if (!vp->pushed_once || snap->rt != vp->pushed_state.rt) {
        SDL_SetJoystickVirtualAxis(vp->sdl_joy, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, snap->rt);
    }
    vp->pushed_state = *snap;
    vp->pushed_once = 1;
}

static void virtual_pad_detach(VirtualPadSlot *vp) {
    if (!vp) return;
    if (vp->sdl_joy) {
        SDL_CloseJoystick(vp->sdl_joy);
        vp->sdl_joy = NULL;
    }
    if (vp->sdl_id != 0) {
        SDL_DetachVirtualJoystick(vp->sdl_id);
        vp->sdl_id = 0;
    }
    vp->pushed_once = 0;
}

/* --- 1. Raw IOKit USB Interface device (WUP-028 GameCube Adapter) --- */

typedef struct PadUsbDevice {
    int in_use;
    uint64_t registry_id;
    uint16_t vid;
    uint16_t pid;
    PadUsbProto proto;
    char display_name[96];

    IOUSBInterfaceInterface300 **intf;
    uint8_t in_pipe;
    uint8_t out_pipe;
    uint16_t in_max_packet;

    pthread_t reader_thread;
    int reader_started;
    volatile int stop_requested;
    volatile int disconnected;

    pthread_mutex_t io_mutex;
    int can_write;

    pthread_mutex_t state_mutex;
    int gc_connected[PAD_USB_MAX_WUP_PORTS];
    PadUsbAnalogCal gc_cal[PAD_USB_MAX_WUP_PORTS];
    PadUsbState gc_state[PAD_USB_MAX_WUP_PORTS];
    int gc_dirty[PAD_USB_MAX_WUP_PORTS];
    uint8_t gc_rumble[PAD_USB_MAX_WUP_PORTS];
    VirtualPadSlot gc_vpad[PAD_USB_MAX_WUP_PORTS];
    char gc_names[PAD_USB_MAX_WUP_PORTS][64];
} PadUsbDevice;

typedef struct WupRumbleCtx {
    PadUsbDevice *dev;
    int port;
} WupRumbleCtx;

static WupRumbleCtx g_wup_rumble_ctx[PAD_USB_MAX_DEVICES][PAD_USB_MAX_WUP_PORTS];

/* --- 2. Switch 2 USB HID devices (woken via Interface 1 Bulk OUT, read via IOHIDManager) --- */

typedef struct Switch2HidDevice {
    int in_use;
    IOHIDDeviceRef hid_dev;
    uint16_t vid;
    uint16_t pid;
    char display_name[96];
    uint8_t report_buf[128];

    pthread_mutex_t state_mutex;
    PadUsbAnalogCal cal;
    PadUsbState raw_state;
    PadUsbState sideways_state;
    int dirty;
    int disconnected;
    int got_report;

    VirtualPadSlot vpad;
} Switch2HidDevice;

typedef struct JoyCon2PairSlot {
    int active;
    int left_idx;
    int right_idx;
    VirtualPadSlot vpad;
} JoyCon2PairSlot;

typedef struct WupHidFallback {
    int in_use;
    IOHIDDeviceRef hid_dev;
    uint8_t report_buf[64];
    pthread_mutex_t state_mutex;
    int gc_connected[PAD_USB_MAX_WUP_PORTS];
    PadUsbAnalogCal gc_cal[PAD_USB_MAX_WUP_PORTS];
    PadUsbState gc_state[PAD_USB_MAX_WUP_PORTS];
    int gc_dirty[PAD_USB_MAX_WUP_PORTS];
    uint8_t gc_rumble[PAD_USB_MAX_WUP_PORTS];
    VirtualPadSlot gc_vpad[PAD_USB_MAX_WUP_PORTS];
    char gc_names[PAD_USB_MAX_WUP_PORTS][64];
    int disconnected;
} WupHidFallback;

typedef struct WupHidRumbleCtx {
    int port;
} WupHidRumbleCtx;

static WupHidRumbleCtx g_wup_hid_rumble_ctx[PAD_USB_MAX_WUP_PORTS];

static pthread_mutex_t g_mgr_mutex = PTHREAD_MUTEX_INITIALIZER;
static PadUsbDevice g_devices[PAD_USB_MAX_DEVICES];
static Switch2HidDevice g_sw2_devs[PAD_USB_MAX_SW2_DEVS];
static JoyCon2PairSlot g_jc2_pair;
static WupHidFallback g_wup_hid;
static int g_initialized = 0;
static int g_watcher_started = 0;
static volatile int g_watcher_stop = 0;
static pthread_t g_watcher_thread;
static CFRunLoopRef g_watcher_runloop = NULL;
static IONotificationPortRef g_notify_port = NULL;
static io_iterator_t g_added_iter = 0;
static IOHIDManagerRef g_hid_mgr = NULL;

static SDL_JoystickID g_seen_hids[PAD_USB_MAX_SEEN_HIDS];
static int g_seen_hid_count = 0;

static void set_hint_if_unset(const char *env_name, const char *hint_name, const char *value) {
    if (!getenv(env_name)) {
        SDL_SetHint(hint_name, value);
    }
}

void pad_usb_mac_configure_sdl_hints(void) {
    /* Enable SDL3 direct HIDAPI drivers on macOS for PlayStation, Nintendo (Switch Pro,
     * Joy-Con L/R with auto-combine, Switch 2, GameCube), and Xbox controllers. */
    set_hint_if_unset("SDL_JOYSTICK_HIDAPI_PS4", SDL_HINT_JOYSTICK_HIDAPI_PS4, "1");
    set_hint_if_unset("SDL_JOYSTICK_HIDAPI_PS5", SDL_HINT_JOYSTICK_HIDAPI_PS5, "1");
    set_hint_if_unset("SDL_JOYSTICK_HIDAPI_SWITCH", SDL_HINT_JOYSTICK_HIDAPI_SWITCH, "1");
    set_hint_if_unset("SDL_JOYSTICK_HIDAPI_SWITCH_PLAYER_LED", SDL_HINT_JOYSTICK_HIDAPI_SWITCH_PLAYER_LED, "1");
    set_hint_if_unset("SDL_JOYSTICK_HIDAPI_SWITCH_HOME_LED", SDL_HINT_JOYSTICK_HIDAPI_SWITCH_HOME_LED, "1");
    set_hint_if_unset("SDL_JOYSTICK_HIDAPI_JOY_CONS", SDL_HINT_JOYSTICK_HIDAPI_JOY_CONS, "1");
    set_hint_if_unset("SDL_JOYSTICK_HIDAPI_COMBINE_JOY_CONS", SDL_HINT_JOYSTICK_HIDAPI_COMBINE_JOY_CONS, "1");
    set_hint_if_unset("SDL_JOYSTICK_HIDAPI_SWITCH2", SDL_HINT_JOYSTICK_HIDAPI_SWITCH2, "1");
    set_hint_if_unset("SDL_JOYSTICK_HIDAPI_GAMECUBE", SDL_HINT_JOYSTICK_HIDAPI_GAMECUBE, "1");
    set_hint_if_unset("SDL_JOYSTICK_HIDAPI_GAMECUBE_RUMBLE_BRAKE", SDL_HINT_JOYSTICK_HIDAPI_GAMECUBE_RUMBLE_BRAKE, "1");
    set_hint_if_unset("SDL_JOYSTICK_HIDAPI_XBOX", SDL_HINT_JOYSTICK_HIDAPI_XBOX, "1");
    set_hint_if_unset("SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS", SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
}

static int read_cf_int_prop(io_service_t service, CFStringRef key, int search_parents, int *out_val) {
    CFTypeRef prop = search_parents
        ? IORegistryEntrySearchCFProperty(service, kIOServicePlane, key, kCFAllocatorDefault,
                                          kIORegistryIterateRecursively | kIORegistryIterateParents)
        : IORegistryEntryCreateCFProperty(service, key, kCFAllocatorDefault, 0);
    if (!prop) {
        return 0;
    }
    int ok = 0;
    if (CFGetTypeID(prop) == CFNumberGetTypeID()) {
        int val = 0;
        if (CFNumberGetValue((CFNumberRef)prop, kCFNumberIntType, &val)) {
            *out_val = val;
            ok = 1;
        }
    }
    CFRelease(prop);
    return ok;
}

static int read_hid_int_prop(IOHIDDeviceRef dev, CFStringRef key, int *out_val) {
    CFTypeRef prop = IOHIDDeviceGetProperty(dev, key);
    if (!prop || CFGetTypeID(prop) != CFNumberGetTypeID()) {
        return 0;
    }
    int val = 0;
    if (!CFNumberGetValue((CFNumberRef)prop, kCFNumberIntType, &val)) {
        return 0;
    }
    *out_val = val;
    return 1;
}

static int usb_write_locked(PadUsbDevice *dev, const uint8_t *data, uint32_t len) {
    if (!dev->can_write || !dev->intf || !dev->out_pipe) {
        return 0;
    }
    IOReturn kr = (*dev->intf)->WritePipeTO(dev->intf, dev->out_pipe, (void *)data, len, 50, 100);
    return (kr == kIOReturnSuccess) ? 1 : 0;
}

/* Wake Nintendo Switch 2 composite USB controller via Interface 1 (vendor Bulk OUT). */
static void wake_switch2_vendor_interface(io_service_t service, uint16_t pid) {
    IOCFPlugInInterface **plugin = NULL;
    SInt32 score = 0;
    if (IOCreatePlugInInterfaceForService(service, kIOUSBInterfaceUserClientTypeID,
                                           kIOCFPlugInInterfaceID, &plugin, &score) != kIOReturnSuccess ||
        !plugin) {
        return;
    }

    IOUSBInterfaceInterface300 **intf = NULL;
    HRESULT hr = (*plugin)->QueryInterface(plugin, CFUUIDGetUUIDBytes(kIOUSBInterfaceInterfaceID300),
                                           (LPVOID *)&intf);
    (*plugin)->Release(plugin);
    if (hr != S_OK || !intf) {
        return;
    }

    if ((*intf)->USBInterfaceOpen(intf) != kIOReturnSuccess) {
        (*intf)->Release(intf);
        return;
    }

    UInt8 num_endpoints = 0;
    uint8_t bulk_out = 0;
    if ((*intf)->GetNumEndpoints(intf, &num_endpoints) == kIOReturnSuccess) {
        for (UInt8 pipe = 1; pipe <= num_endpoints; ++pipe) {
            UInt8 dir = 0, num = 0, xfer = 0, interval = 0;
            UInt16 max_pkt = 0;
            if ((*intf)->GetPipeProperties(intf, pipe, &dir, &num, &xfer, &max_pkt, &interval) != kIOReturnSuccess) {
                continue;
            }
            if (xfer == kUSBBulk && dir == kUSBOut) {
                bulk_out = pipe;
                break;
            }
        }
    }

    if (bulk_out != 0) {
        uint8_t cmd_wake[16] = {
            0x03, 0x91, 0x00, 0x0D, 0x00, 0x08, 0x00, 0x00,
            0x01, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF
        };
        uint8_t cmd_report_05[12] = {
            0x03, 0x91, 0x00, 0x0A, 0x00, 0x04, 0x00, 0x00,
            0x05, 0x00, 0x00, 0x00
        };
        uint8_t cmd_led[16] = {
            0x09, 0x91, 0x00, 0x07, 0x00, 0x08, 0x00, 0x00,
            0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
        };

        (void)(*intf)->WritePipeTO(intf, bulk_out, cmd_wake, sizeof(cmd_wake), 100, 200);
        usleep(10000);
        (void)(*intf)->WritePipeTO(intf, bulk_out, cmd_report_05, sizeof(cmd_report_05), 100, 200);
        usleep(5000);
        (void)(*intf)->WritePipeTO(intf, bulk_out, cmd_led, sizeof(cmd_led), 100, 200);

        fprintf(stderr, "pad_usb_mac: woke Switch 2 USB controller [PID=0x%04x] via vendor Interface 1\n", pid);
    }

    (*intf)->USBInterfaceClose(intf);
    (*intf)->Release(intf);
}

static void *usb_reader_main(void *arg) {
    PadUsbDevice *dev = (PadUsbDevice *)arg;
    pthread_setname_np("bb:usb_pad");

    const uint8_t init_cmd[1] = { 0x13 };
    pthread_mutex_lock(&dev->io_mutex);
    (void)usb_write_locked(dev, init_cmd, sizeof(init_cmd));
    pthread_mutex_unlock(&dev->io_mutex);

    uint8_t buf[128];
    const uint32_t read_cap = (dev->in_max_packet > 0 && dev->in_max_packet <= sizeof(buf))
        ? (uint32_t)dev->in_max_packet
        : 64u;

    while (!dev->stop_requested) {
        UInt32 got = read_cap;
        IOReturn kr = (*dev->intf)->ReadPipeTO(dev->intf, dev->in_pipe, buf, &got, 50, 100);
        if (kr == kIOUSBTransactionTimeout) {
            continue;
        }
        if (kr != kIOReturnSuccess) {
            if (kr == kIOReturnAborted && dev->stop_requested) {
                break;
            }
            if (kr == kIOReturnNotResponding || kr == kIOReturnNoDevice ||
                kr == kIOUSBTransactionReturned || kr == kIOReturnAborted) {
                break;
            }
            usleep(5000);
            continue;
        }
        if (got >= 37 && buf[0] == 0x21) {
            pthread_mutex_lock(&dev->state_mutex);
            for (int p = 0; p < PAD_USB_MAX_WUP_PORTS; ++p) {
                const int rc = pad_usb_parse_gamecube_wup028_slot(buf + 1 + p * 9, &dev->gc_cal[p], &dev->gc_state[p]);
                if (rc == 1) {
                    dev->gc_connected[p] = 1;
                    dev->gc_dirty[p] = 1;
                } else if (rc == 0) {
                    dev->gc_connected[p] = 0;
                }
            }
            pthread_mutex_unlock(&dev->state_mutex);
        }
    }

    pthread_mutex_lock(&dev->io_mutex);
    dev->can_write = 0;
    if (dev->intf) {
        (*dev->intf)->USBInterfaceClose(dev->intf);
        (*dev->intf)->Release(dev->intf);
        dev->intf = NULL;
    }
    pthread_mutex_unlock(&dev->io_mutex);

    pthread_mutex_lock(&dev->state_mutex);
    dev->disconnected = 1;
    pthread_mutex_unlock(&dev->state_mutex);
    return NULL;
}

static bool SDLCALL pad_usb_wup_rumble_cb(void *userdata, Uint16 low_freq, Uint16 high_freq) {
    WupRumbleCtx *ctx = (WupRumbleCtx *)userdata;
    if (!ctx || !ctx->dev || ctx->port < 0 || ctx->port >= PAD_USB_MAX_WUP_PORTS) {
        return false;
    }
    PadUsbDevice *dev = ctx->dev;
    const uint8_t on = (low_freq > 0x1000u || high_freq > 0x1000u) ? 1u : 0u;
    int ok = 0;
    pthread_mutex_lock(&dev->io_mutex);
    dev->gc_rumble[ctx->port] = on;
    if (dev->can_write && dev->intf && dev->out_pipe) {
        uint8_t pkt[5];
        pad_usb_build_gamecube_wup028_rumble(dev->gc_rumble, pkt);
        ok = usb_write_locked(dev, pkt, sizeof(pkt));
    }
    pthread_mutex_unlock(&dev->io_mutex);
    return ok ? true : false;
}

static bool SDLCALL pad_usb_wup_hid_rumble_cb(void *userdata, Uint16 low_freq, Uint16 high_freq) {
    WupHidRumbleCtx *ctx = (WupHidRumbleCtx *)userdata;
    if (!ctx || ctx->port < 0 || ctx->port >= PAD_USB_MAX_WUP_PORTS) {
        return false;
    }
    const uint8_t on = (low_freq > 0x1000u || high_freq > 0x1000u) ? 1u : 0u;
    uint8_t pkt[5];
    IOHIDDeviceRef hid = NULL;
    pthread_mutex_lock(&g_wup_hid.state_mutex);
    if (g_wup_hid.in_use && !g_wup_hid.disconnected && g_wup_hid.hid_dev) {
        g_wup_hid.gc_rumble[ctx->port] = on;
        pad_usb_build_gamecube_wup028_rumble(g_wup_hid.gc_rumble, pkt);
        hid = g_wup_hid.hid_dev;
        CFRetain(hid);
    }
    pthread_mutex_unlock(&g_wup_hid.state_mutex);
    if (!hid) {
        return false;
    }
    IOReturn kr = IOHIDDeviceSetReport(hid, kIOHIDReportTypeOutput, pkt[0], pkt, sizeof(pkt));
    CFRelease(hid);
    return kr == kIOReturnSuccess;
}

static void try_claim_usb_interface(io_service_t service) {
    int iface_class = 0, iface_num = 0;
    if (!read_cf_int_prop(service, CFSTR("bInterfaceClass"), 0, &iface_class)) {
        return;
    }
    (void)read_cf_int_prop(service, CFSTR("bInterfaceNumber"), 0, &iface_num);

    int vid_i = 0, pid_i = 0;
    (void)read_cf_int_prop(service, CFSTR("idVendor"), 1, &vid_i);
    (void)read_cf_int_prop(service, CFSTR("idProduct"), 1, &pid_i);
    const uint16_t pre_vid = (uint16_t)vid_i;
    const uint16_t pre_pid = (uint16_t)pid_i;

    /* Switch 2 composite USB controllers: wake vendor Interface 1 (0xFF), while Interface 0 is read via IOHIDManager. */
    if (iface_class == 0xFF && iface_num == 1 && pad_usb_is_switch2_usb_device(pre_vid, pre_pid)) {
        wake_switch2_vendor_interface(service, pre_pid);
        return;
    }

    if (!(pre_vid == USB_VID_NINTENDO && pre_pid == USB_PID_NINTENDO_GC_ADAPTER && iface_num == 0)) {
        return;
    }

    uint64_t reg_id = 0;
    if (IORegistryEntryGetRegistryEntryID(service, &reg_id) != KERN_SUCCESS || reg_id == 0) {
        return;
    }

    pthread_mutex_lock(&g_mgr_mutex);
    for (int i = 0; i < PAD_USB_MAX_DEVICES; ++i) {
        if (g_devices[i].in_use && g_devices[i].registry_id == reg_id) {
            pthread_mutex_unlock(&g_mgr_mutex);
            return;
        }
    }
    pthread_mutex_unlock(&g_mgr_mutex);

    IOCFPlugInInterface **plugin = NULL;
    SInt32 score = 0;
    if (IOCreatePlugInInterfaceForService(service, kIOUSBInterfaceUserClientTypeID,
                                           kIOCFPlugInInterfaceID, &plugin, &score) != kIOReturnSuccess ||
        !plugin) {
        return;
    }

    IOUSBInterfaceInterface300 **intf = NULL;
    HRESULT hr = (*plugin)->QueryInterface(plugin, CFUUIDGetUUIDBytes(kIOUSBInterfaceInterfaceID300),
                                           (LPVOID *)&intf);
    (*plugin)->Release(plugin);
    if (hr != S_OK || !intf) {
        return;
    }

    if ((*intf)->USBInterfaceOpen(intf) != kIOReturnSuccess) {
        (*intf)->Release(intf);
        return;
    }

    UInt16 vid = 0, pid = 0;
    (*intf)->GetDeviceVendor(intf, &vid);
    (*intf)->GetDeviceProduct(intf, &pid);

    UInt8 num_endpoints = 0;
    if ((*intf)->GetNumEndpoints(intf, &num_endpoints) != kIOReturnSuccess || num_endpoints == 0) {
        (*intf)->USBInterfaceClose(intf);
        (*intf)->Release(intf);
        return;
    }

    uint8_t in_pipe = 0, out_pipe = 0;
    uint16_t in_max_packet = 64;
    for (UInt8 pipe = 1; pipe <= num_endpoints; ++pipe) {
        UInt8 dir = 0, num = 0, xfer = 0, interval = 0;
        UInt16 max_pkt = 0;
        if ((*intf)->GetPipeProperties(intf, pipe, &dir, &num, &xfer, &max_pkt, &interval) != kIOReturnSuccess) {
            continue;
        }
        if (xfer != kUSBInterrupt) {
            continue;
        }
        if (dir == kUSBIn && in_pipe == 0) {
            in_pipe = pipe;
            in_max_packet = max_pkt ? max_pkt : 64;
        } else if (dir == kUSBOut && out_pipe == 0) {
            out_pipe = pipe;
        }
    }

    if (in_pipe == 0) {
        (*intf)->USBInterfaceClose(intf);
        (*intf)->Release(intf);
        return;
    }

    pthread_mutex_lock(&g_mgr_mutex);
    int slot = -1;
    for (int i = 0; i < PAD_USB_MAX_DEVICES; ++i) {
        if (!g_devices[i].in_use) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        pthread_mutex_unlock(&g_mgr_mutex);
        (*intf)->USBInterfaceClose(intf);
        (*intf)->Release(intf);
        return;
    }

    PadUsbDevice *dev = &g_devices[slot];
    memset(dev, 0, sizeof(*dev));
    dev->in_use = 1;
    dev->registry_id = reg_id;
    dev->vid = vid;
    dev->pid = pid;
    dev->proto = PAD_USB_PROTO_GAMECUBE_WUP;
    dev->intf = intf;
    dev->in_pipe = in_pipe;
    dev->out_pipe = out_pipe;
    dev->in_max_packet = in_max_packet;
    dev->can_write = (out_pipe != 0);
    for (int p = 0; p < PAD_USB_MAX_WUP_PORTS; ++p) {
        dev->gc_state[p].lt = -32768;
        dev->gc_state[p].rt = -32768;
        snprintf(dev->gc_names[p], sizeof(dev->gc_names[p]), "Nintendo GameCube Controller (Port %d)", p + 1);
        g_wup_rumble_ctx[slot][p].dev = dev;
        g_wup_rumble_ctx[slot][p].port = p;
    }
    pthread_mutex_init(&dev->io_mutex, NULL);
    pthread_mutex_init(&dev->state_mutex, NULL);
    snprintf(dev->display_name, sizeof(dev->display_name), "%s",
             pad_usb_friendly_name(vid, pid, PAD_USB_PROTO_GAMECUBE_WUP));

    if (pthread_create(&dev->reader_thread, NULL, usb_reader_main, dev) == 0) {
        dev->reader_started = 1;
        fprintf(stderr, "pad_usb_mac: claimed %s [VID=0x%04x PID=0x%04x proto=GameCube-WUP028 in=%u out=%u]\n",
                dev->display_name, vid, pid, in_pipe, out_pipe);
    } else {
        dev->in_use = 0;
        pthread_mutex_destroy(&dev->io_mutex);
        pthread_mutex_destroy(&dev->state_mutex);
        pthread_mutex_unlock(&g_mgr_mutex);
        (*intf)->USBInterfaceClose(intf);
        (*intf)->Release(intf);
        return;
    }
    pthread_mutex_unlock(&g_mgr_mutex);
}

/* --- IOHIDManager callbacks for Switch 2 USB HID & WUP-028 HID fallback --- */

static void on_sw2_hid_report(void *context, IOReturn result, void *sender,
                              IOHIDReportType type, uint32_t report_id,
                              uint8_t *report, CFIndex report_len) {
    (void)sender;
    (void)type;
    if (result != kIOReturnSuccess || !context || !report || report_len <= 0) {
        return;
    }
    Switch2HidDevice *dev = (Switch2HidDevice *)context;
    uint8_t tmp[129];
    const uint8_t *pkt = report;
    size_t len = (size_t)report_len;
    if (report_id != 0 && report[0] != (uint8_t)report_id && len + 1 <= sizeof(tmp)) {
        tmp[0] = (uint8_t)report_id;
        memcpy(tmp + 1, report, len);
        pkt = tmp;
        len += 1;
    }

    pthread_mutex_lock(&dev->state_mutex);
    PadUsbAnalogCal cal_copy = dev->cal;
    if (pad_usb_parse_switch2_report(pkt, len, dev->pid, 0, &dev->cal, &dev->raw_state) == 1) {
        if (dev->pid == USB_PID_NINTENDO_JOYCON2_L || dev->pid == USB_PID_NINTENDO_JOYCON2_R) {
            (void)pad_usb_parse_switch2_report(pkt, len, dev->pid, 1, &cal_copy, &dev->sideways_state);
        } else {
            dev->sideways_state = dev->raw_state;
        }
        dev->got_report = 1;
        dev->dirty = 1;
    }
    pthread_mutex_unlock(&dev->state_mutex);
}

static void on_wup_hid_report(void *context, IOReturn result, void *sender,
                              IOHIDReportType type, uint32_t report_id,
                              uint8_t *report, CFIndex report_len) {
    (void)context;
    (void)sender;
    (void)type;
    if (result != kIOReturnSuccess || !report || report_len < 36) {
        return;
    }
    uint8_t tmp[64];
    const uint8_t *pkt = report;
    size_t len = (size_t)report_len;
    if (report_id == 0x21 && report[0] != 0x21 && len + 1 <= sizeof(tmp)) {
        tmp[0] = 0x21;
        memcpy(tmp + 1, report, len);
        pkt = tmp;
        len += 1;
    }
    if (len < 37 || pkt[0] != 0x21) {
        return;
    }
    pthread_mutex_lock(&g_wup_hid.state_mutex);
    for (int p = 0; p < PAD_USB_MAX_WUP_PORTS; ++p) {
        const int rc = pad_usb_parse_gamecube_wup028_slot(pkt + 1 + p * 9, &g_wup_hid.gc_cal[p], &g_wup_hid.gc_state[p]);
        if (rc == 1) {
            g_wup_hid.gc_connected[p] = 1;
            g_wup_hid.gc_dirty[p] = 1;
        } else if (rc == 0) {
            g_wup_hid.gc_connected[p] = 0;
        }
    }
    pthread_mutex_unlock(&g_wup_hid.state_mutex);
}

static int wup028_already_claimed_by_usb(void) {
    int claimed = 0;
    pthread_mutex_lock(&g_mgr_mutex);
    for (int i = 0; i < PAD_USB_MAX_DEVICES; ++i) {
        if (g_devices[i].in_use && g_devices[i].proto == PAD_USB_PROTO_GAMECUBE_WUP && !g_devices[i].disconnected) {
            claimed = 1;
            break;
        }
    }
    pthread_mutex_unlock(&g_mgr_mutex);
    return claimed;
}

static void on_hid_device_matched(void *context, IOReturn result, void *sender, IOHIDDeviceRef device) {
    (void)context;
    (void)sender;
    if (result != kIOReturnSuccess || !device) {
        return;
    }
    int vid_i = 0, pid_i = 0;
    if (!read_hid_int_prop(device, CFSTR(kIOHIDVendorIDKey), &vid_i) ||
        !read_hid_int_prop(device, CFSTR(kIOHIDProductIDKey), &pid_i)) {
        return;
    }
    const uint16_t vid = (uint16_t)vid_i;
    const uint16_t pid = (uint16_t)pid_i;

    if (vid == USB_VID_NINTENDO && pid == USB_PID_NINTENDO_GC_ADAPTER) {
        if (wup028_already_claimed_by_usb()) {
            return;
        }
        pthread_mutex_lock(&g_wup_hid.state_mutex);
        if (g_wup_hid.in_use) {
            pthread_mutex_unlock(&g_wup_hid.state_mutex);
            return;
        }
        if (IOHIDDeviceOpen(device, kIOHIDOptionsTypeNone) != kIOReturnSuccess) {
            pthread_mutex_unlock(&g_wup_hid.state_mutex);
            return;
        }
        g_wup_hid.in_use = 1;
        g_wup_hid.disconnected = 0;
        g_wup_hid.hid_dev = device;
        CFRetain(device);
        for (int p = 0; p < PAD_USB_MAX_WUP_PORTS; ++p) {
            g_wup_hid.gc_connected[p] = 0;
            g_wup_hid.gc_dirty[p] = 0;
            memset(&g_wup_hid.gc_cal[p], 0, sizeof(g_wup_hid.gc_cal[p]));
            memset(&g_wup_hid.gc_state[p], 0, sizeof(g_wup_hid.gc_state[p]));
            g_wup_hid.gc_state[p].lt = -32768;
            g_wup_hid.gc_state[p].rt = -32768;
            snprintf(g_wup_hid.gc_names[p], sizeof(g_wup_hid.gc_names[p]), "Nintendo GameCube Controller (Port %d)", p + 1);
            g_wup_hid_rumble_ctx[p].port = p;
        }
        pthread_mutex_unlock(&g_wup_hid.state_mutex);

        IOHIDDeviceRegisterInputReportCallback(device, g_wup_hid.report_buf, sizeof(g_wup_hid.report_buf),
                                               on_wup_hid_report, NULL);
        const uint8_t init_cmd[1] = { 0x13 };
        (void)IOHIDDeviceSetReport(device, kIOHIDReportTypeOutput, 0x13, init_cmd, sizeof(init_cmd));
        fprintf(stderr, "pad_usb_mac: attached Nintendo GameCube Adapter WUP-028 via IOHIDManager\n");
        return;
    }

    if (!pad_usb_is_switch2_usb_device(vid, pid)) {
        return;
    }

    pthread_mutex_lock(&g_mgr_mutex);
    int slot = -1;
    for (int i = 0; i < PAD_USB_MAX_SW2_DEVS; ++i) {
        if (g_sw2_devs[i].in_use && g_sw2_devs[i].hid_dev == device) {
            pthread_mutex_unlock(&g_mgr_mutex);
            return;
        }
        if (!g_sw2_devs[i].in_use && slot < 0) {
            slot = i;
        }
    }
    if (slot < 0) {
        pthread_mutex_unlock(&g_mgr_mutex);
        return;
    }
    if (IOHIDDeviceOpen(device, kIOHIDOptionsTypeNone) != kIOReturnSuccess) {
        pthread_mutex_unlock(&g_mgr_mutex);
        return;
    }

    Switch2HidDevice *dev = &g_sw2_devs[slot];
    memset(dev, 0, sizeof(*dev));
    dev->in_use = 1;
    dev->hid_dev = device;
    CFRetain(device);
    dev->vid = vid;
    dev->pid = pid;
    dev->raw_state.lt = -32768;
    dev->raw_state.rt = -32768;
    dev->sideways_state.lt = -32768;
    dev->sideways_state.rt = -32768;
    snprintf(dev->display_name, sizeof(dev->display_name), "%s", pad_usb_friendly_name(vid, pid, PAD_USB_PROTO_SWITCH2));
    pthread_mutex_init(&dev->state_mutex, NULL);
    pthread_mutex_unlock(&g_mgr_mutex);

    IOHIDDeviceRegisterInputReportCallback(device, dev->report_buf, sizeof(dev->report_buf),
                                           on_sw2_hid_report, dev);
    fprintf(stderr, "pad_usb_mac: attached %s via IOHIDManager [VID=0x%04x PID=0x%04x]\n",
            dev->display_name, vid, pid);
}

static void on_hid_device_removed(void *context, IOReturn result, void *sender, IOHIDDeviceRef device) {
    (void)context;
    (void)result;
    (void)sender;
    if (!device) return;

    pthread_mutex_lock(&g_wup_hid.state_mutex);
    if (g_wup_hid.in_use && g_wup_hid.hid_dev == device) {
        g_wup_hid.disconnected = 1;
    }
    pthread_mutex_unlock(&g_wup_hid.state_mutex);

    pthread_mutex_lock(&g_mgr_mutex);
    for (int i = 0; i < PAD_USB_MAX_SW2_DEVS; ++i) {
        if (g_sw2_devs[i].in_use && g_sw2_devs[i].hid_dev == device) {
            pthread_mutex_lock(&g_sw2_devs[i].state_mutex);
            g_sw2_devs[i].disconnected = 1;
            pthread_mutex_unlock(&g_sw2_devs[i].state_mutex);
        }
    }
    pthread_mutex_unlock(&g_mgr_mutex);
}

static CFDictionaryRef make_hid_match_dict(uint16_t vid, uint16_t pid) {
    CFMutableDictionaryRef dict = CFDictionaryCreateMutable(kCFAllocatorDefault, 2,
                                                            &kCFTypeDictionaryKeyCallBacks,
                                                            &kCFTypeDictionaryValueCallBacks);
    if (!dict) return NULL;
    int v = vid, p = pid;
    CFNumberRef vn = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &v);
    CFNumberRef pn = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &p);
    if (vn) { CFDictionarySetValue(dict, CFSTR(kIOHIDVendorIDKey), vn); CFRelease(vn); }
    if (pn) { CFDictionarySetValue(dict, CFSTR(kIOHIDProductIDKey), pn); CFRelease(pn); }
    return dict;
}

static void drain_usb_iterator(io_iterator_t iter) {
    io_service_t service = 0;
    while ((service = IOIteratorNext(iter)) != 0) {
        try_claim_usb_interface(service);
        IOObjectRelease(service);
    }
}

static void on_usb_interfaces_added(void *refcon, io_iterator_t iter) {
    (void)refcon;
    drain_usb_iterator(iter);
}

static void *usb_watcher_main(void *arg) {
    (void)arg;
    pthread_setname_np("bb:usb_watch");

    CFRunLoopRef rl = CFRunLoopGetCurrent();
    pthread_mutex_lock(&g_mgr_mutex);
    if (g_watcher_stop) {
        pthread_mutex_unlock(&g_mgr_mutex);
        return NULL;
    }
    g_watcher_runloop = rl;
    if (g_notify_port) {
        CFRunLoopSourceRef src = IONotificationPortGetRunLoopSource(g_notify_port);
        if (src) {
            CFRunLoopAddSource(rl, src, kCFRunLoopDefaultMode);
        }
    }

    g_hid_mgr = IOHIDManagerCreate(kCFAllocatorDefault, kIOHIDOptionsTypeNone);
    if (g_hid_mgr) {
        const uint16_t match_pids[] = {
            USB_PID_NINTENDO_JOYCON2_L,
            USB_PID_NINTENDO_JOYCON2_R,
            USB_PID_NINTENDO_SWITCH2_PRO,
            USB_PID_NINTENDO_NSO_GAMECUBE,
            USB_PID_NINTENDO_GC_ADAPTER,
        };
        CFMutableArrayRef arr = CFArrayCreateMutable(kCFAllocatorDefault, 5, &kCFTypeArrayCallBacks);
        if (arr) {
            for (size_t i = 0; i < sizeof(match_pids) / sizeof(match_pids[0]); ++i) {
                CFDictionaryRef d = make_hid_match_dict(USB_VID_NINTENDO, match_pids[i]);
                if (d) { CFArrayAppendValue(arr, d); CFRelease(d); }
            }
            IOHIDManagerSetDeviceMatchingMultiple(g_hid_mgr, arr);
            CFRelease(arr);
        }
        IOHIDManagerRegisterDeviceMatchingCallback(g_hid_mgr, on_hid_device_matched, NULL);
        IOHIDManagerRegisterDeviceRemovalCallback(g_hid_mgr, on_hid_device_removed, NULL);
        IOHIDManagerScheduleWithRunLoop(g_hid_mgr, rl, kCFRunLoopDefaultMode);
        IOHIDManagerOpen(g_hid_mgr, kIOHIDOptionsTypeNone);
    }
    pthread_mutex_unlock(&g_mgr_mutex);

    while (!g_watcher_stop) {
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.1, false);
    }

    pthread_mutex_lock(&g_mgr_mutex);
    if (g_hid_mgr) {
        IOHIDManagerUnscheduleFromRunLoop(g_hid_mgr, rl, kCFRunLoopDefaultMode);
        IOHIDManagerClose(g_hid_mgr, kIOHIDOptionsTypeNone);
        CFRelease(g_hid_mgr);
        g_hid_mgr = NULL;
    }
    g_watcher_runloop = NULL;
    pthread_mutex_unlock(&g_mgr_mutex);
    return NULL;
}

static void check_dynamic_hid_mappings(void) {
    int count = 0;
    SDL_JoystickID *ids = SDL_GetJoysticks(&count);
    if (!ids) {
        return;
    }
    for (int i = 0; i < count; ++i) {
        const SDL_JoystickID id = ids[i];
        int already_seen = 0;
        for (int s = 0; s < g_seen_hid_count; ++s) {
            if (g_seen_hids[s] == id) {
                already_seen = 1;
                break;
            }
        }
        if (already_seen) {
            continue;
        }
        if (g_seen_hid_count < PAD_USB_MAX_SEEN_HIDS) {
            g_seen_hids[g_seen_hid_count++] = id;
        }
        if (SDL_IsJoystickVirtual(id) || SDL_IsGamepad(id)) {
            continue;
        }
        const Uint16 vid = SDL_GetJoystickVendorForID(id);
        const Uint16 pid = SDL_GetJoystickProductForID(id);
        const char *name = SDL_GetJoystickNameForID(id);
        if (!pad_usb_is_gamecube_usb_device(vid, pid, name)) {
            continue;
        }

        SDL_Joystick *joy = SDL_OpenJoystick(id);
        if (!joy) {
            continue;
        }
        const int nbuttons = SDL_GetNumJoystickButtons(joy);
        const int naxes = SDL_GetNumJoystickAxes(joy);
        SDL_CloseJoystick(joy);

        char guid_str[33];
        SDL_GUIDToString(SDL_GetJoystickGUIDForID(id), guid_str, sizeof(guid_str));
        char mapping[512];
        if (pad_usb_format_gamecube_hid_mapping(guid_str, name, nbuttons, naxes, mapping, sizeof(mapping))) {
            if (SDL_AddGamepadMapping(mapping) >= 0) {
                fprintf(stderr, "pad_usb_mac: added GameCube USB mapping for %s (%s, %d buttons, %d axes)\n",
                        name ? name : "GameCube", guid_str, nbuttons, naxes);
            }
        }
    }
    SDL_free(ids);
}

static void attach_virtual_pad(VirtualPadSlot *vp, uint16_t vid, uint16_t pid, const char *name,
                               void *userdata,
                               bool (SDLCALL *rumble_cb)(void *, Uint16, Uint16)) {
    if (!vp || vp->sdl_id != 0) {
        return;
    }
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.vendor_id = vid;
    desc.product_id = pid;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons = PAD_USB_VIRTUAL_NBUTTONS;
    desc.button_mask = (1u << PAD_USB_VIRTUAL_NBUTTONS) - 1u;
    desc.axis_mask = (1u << SDL_GAMEPAD_AXIS_COUNT) - 1u;
    desc.name = name;
    desc.userdata = userdata;
    desc.Rumble = rumble_cb;

    vp->sdl_id = SDL_AttachVirtualJoystick(&desc);
    if (vp->sdl_id != 0) {
        vp->sdl_joy = SDL_OpenJoystick(vp->sdl_id);
        vp->pushed_once = 0;
    }
}

void pad_usb_mac_init(void) {
    pthread_mutex_lock(&g_mgr_mutex);
    if (g_initialized) {
        pthread_mutex_unlock(&g_mgr_mutex);
        return;
    }
    g_initialized = 1;
    g_watcher_stop = 0;
    g_seen_hid_count = 0;
    memset(&g_jc2_pair, 0, sizeof(g_jc2_pair));
    g_jc2_pair.left_idx = -1;
    g_jc2_pair.right_idx = -1;
    memset(&g_wup_hid, 0, sizeof(g_wup_hid));
    pthread_mutex_init(&g_wup_hid.state_mutex, NULL);
    pthread_mutex_unlock(&g_mgr_mutex);

    g_notify_port = IONotificationPortCreate(kIOMainPortDefault);
    if (!g_notify_port) {
        return;
    }

    CFMutableDictionaryRef match = IOServiceMatching(kIOUSBInterfaceClassName);
    if (!match) {
        IONotificationPortDestroy(g_notify_port);
        g_notify_port = NULL;
        return;
    }

    kern_return_t kr = IOServiceAddMatchingNotification(
        g_notify_port, kIOFirstMatchNotification, match,
        on_usb_interfaces_added, NULL, &g_added_iter);
    if (kr != KERN_SUCCESS) {
        IONotificationPortDestroy(g_notify_port);
        g_notify_port = NULL;
        return;
    }

    drain_usb_iterator(g_added_iter);

    if (pthread_create(&g_watcher_thread, NULL, usb_watcher_main, NULL) == 0) {
        g_watcher_started = 1;
    }
}

static void pump_switch2_devices(void) {
    for (int i = 0; i < PAD_USB_MAX_SW2_DEVS; ++i) {
        Switch2HidDevice *dev = &g_sw2_devs[i];
        pthread_mutex_lock(&g_mgr_mutex);
        const int in_use = dev->in_use;
        pthread_mutex_unlock(&g_mgr_mutex);
        if (!in_use) continue;

        pthread_mutex_lock(&dev->state_mutex);
        const int disc = dev->disconnected;
        pthread_mutex_unlock(&dev->state_mutex);

        if (disc) {
            if (g_jc2_pair.active && (g_jc2_pair.left_idx == i || g_jc2_pair.right_idx == i)) {
                virtual_pad_detach(&g_jc2_pair.vpad);
                g_jc2_pair.active = 0;
                g_jc2_pair.left_idx = -1;
                g_jc2_pair.right_idx = -1;
            }
            virtual_pad_detach(&dev->vpad);
            if (dev->hid_dev) {
                IOHIDDeviceClose(dev->hid_dev, kIOHIDOptionsTypeNone);
                CFRelease(dev->hid_dev);
                dev->hid_dev = NULL;
            }
            fprintf(stderr, "pad_usb_mac: disconnected %s\n", dev->display_name);
            pthread_mutex_lock(&g_mgr_mutex);
            pthread_mutex_destroy(&dev->state_mutex);
            memset(dev, 0, sizeof(*dev));
            pthread_mutex_unlock(&g_mgr_mutex);
        }
    }

    int jc2_l = -1, jc2_r = -1;
    for (int i = 0; i < PAD_USB_MAX_SW2_DEVS; ++i) {
        Switch2HidDevice *dev = &g_sw2_devs[i];
        if (!dev->in_use) continue;
        if (dev->pid == USB_PID_NINTENDO_JOYCON2_L && jc2_l < 0) jc2_l = i;
        if (dev->pid == USB_PID_NINTENDO_JOYCON2_R && jc2_r < 0) jc2_r = i;
    }

    if (jc2_l >= 0 && jc2_r >= 0) {
        virtual_pad_detach(&g_sw2_devs[jc2_l].vpad);
        virtual_pad_detach(&g_sw2_devs[jc2_r].vpad);

        if (!g_jc2_pair.active) {
            g_jc2_pair.active = 1;
            g_jc2_pair.left_idx = jc2_l;
            g_jc2_pair.right_idx = jc2_r;
            attach_virtual_pad(&g_jc2_pair.vpad, USB_VID_NINTENDO, USB_PID_NINTENDO_JOYCON2_PAIR,
                               "Nintendo Joy-Con 2 (L/R) (USB)", NULL, NULL);
        }

        PadUsbState l_snap, r_snap, combined;
        int dirty = 0;
        pthread_mutex_lock(&g_sw2_devs[jc2_l].state_mutex);
        l_snap = g_sw2_devs[jc2_l].raw_state;
        dirty |= g_sw2_devs[jc2_l].dirty;
        g_sw2_devs[jc2_l].dirty = 0;
        pthread_mutex_unlock(&g_sw2_devs[jc2_l].state_mutex);

        pthread_mutex_lock(&g_sw2_devs[jc2_r].state_mutex);
        r_snap = g_sw2_devs[jc2_r].raw_state;
        dirty |= g_sw2_devs[jc2_r].dirty;
        g_sw2_devs[jc2_r].dirty = 0;
        pthread_mutex_unlock(&g_sw2_devs[jc2_r].state_mutex);

        pad_usb_combine_joycon2(&l_snap, &r_snap, &combined);
        virtual_pad_push(&g_jc2_pair.vpad, &combined, dirty);
    } else if (g_jc2_pair.active) {
        virtual_pad_detach(&g_jc2_pair.vpad);
        g_jc2_pair.active = 0;
        g_jc2_pair.left_idx = -1;
        g_jc2_pair.right_idx = -1;
    }

    for (int i = 0; i < PAD_USB_MAX_SW2_DEVS; ++i) {
        Switch2HidDevice *dev = &g_sw2_devs[i];
        if (!dev->in_use) continue;
        if (g_jc2_pair.active && (i == g_jc2_pair.left_idx || i == g_jc2_pair.right_idx)) {
            continue;
        }
        pthread_mutex_lock(&dev->state_mutex);
        const int dirty = dev->dirty;
        const PadUsbState snap = (dev->pid == USB_PID_NINTENDO_JOYCON2_L || dev->pid == USB_PID_NINTENDO_JOYCON2_R)
            ? dev->sideways_state
            : dev->raw_state;
        dev->dirty = 0;
        pthread_mutex_unlock(&dev->state_mutex);

        attach_virtual_pad(&dev->vpad, dev->vid, dev->pid, dev->display_name, dev, NULL);
        virtual_pad_push(&dev->vpad, &snap, dirty);
    }
}

static void pump_wup_hid_fallback(void) {
    pthread_mutex_lock(&g_wup_hid.state_mutex);
    const int in_use = g_wup_hid.in_use;
    const int disc = g_wup_hid.disconnected;
    int conn[PAD_USB_MAX_WUP_PORTS];
    int dirty[PAD_USB_MAX_WUP_PORTS];
    PadUsbState snap[PAD_USB_MAX_WUP_PORTS];
    if (in_use) {
        for (int p = 0; p < PAD_USB_MAX_WUP_PORTS; ++p) {
            conn[p] = g_wup_hid.gc_connected[p];
            dirty[p] = g_wup_hid.gc_dirty[p];
            snap[p] = g_wup_hid.gc_state[p];
            g_wup_hid.gc_dirty[p] = 0;
        }
    }
    pthread_mutex_unlock(&g_wup_hid.state_mutex);

    if (!in_use) return;

    if (disc) {
        for (int p = 0; p < PAD_USB_MAX_WUP_PORTS; ++p) {
            virtual_pad_detach(&g_wup_hid.gc_vpad[p]);
        }
        pthread_mutex_lock(&g_wup_hid.state_mutex);
        if (g_wup_hid.hid_dev) {
            IOHIDDeviceClose(g_wup_hid.hid_dev, kIOHIDOptionsTypeNone);
            CFRelease(g_wup_hid.hid_dev);
            g_wup_hid.hid_dev = NULL;
        }
        g_wup_hid.in_use = 0;
        g_wup_hid.disconnected = 0;
        pthread_mutex_unlock(&g_wup_hid.state_mutex);
        return;
    }

    for (int p = 0; p < PAD_USB_MAX_WUP_PORTS; ++p) {
        if (conn[p]) {
            attach_virtual_pad(&g_wup_hid.gc_vpad[p], USB_VID_NINTENDO, USB_PID_NINTENDO_GC_ADAPTER,
                               g_wup_hid.gc_names[p], &g_wup_hid_rumble_ctx[p],
                               pad_usb_wup_hid_rumble_cb);
            virtual_pad_push(&g_wup_hid.gc_vpad[p], &snap[p], dirty[p]);
        } else if (g_wup_hid.gc_vpad[p].sdl_id != 0) {
            virtual_pad_detach(&g_wup_hid.gc_vpad[p]);
        }
    }
}

void pad_usb_mac_pump(void) {
    if (!g_initialized) {
        return;
    }

    for (int i = 0; i < PAD_USB_MAX_DEVICES; ++i) {
        PadUsbDevice *dev = &g_devices[i];

        pthread_mutex_lock(&g_mgr_mutex);
        const int in_use = dev->in_use;
        pthread_mutex_unlock(&g_mgr_mutex);
        if (!in_use) {
            continue;
        }

        pthread_mutex_lock(&dev->state_mutex);
        const int disconnected = dev->disconnected;
        int conn[PAD_USB_MAX_WUP_PORTS];
        int dirty[PAD_USB_MAX_WUP_PORTS];
        PadUsbState snap[PAD_USB_MAX_WUP_PORTS];
        for (int p = 0; p < PAD_USB_MAX_WUP_PORTS; ++p) {
            conn[p] = dev->gc_connected[p];
            dirty[p] = dev->gc_dirty[p];
            snap[p] = dev->gc_state[p];
            dev->gc_dirty[p] = 0;
        }
        pthread_mutex_unlock(&dev->state_mutex);

        if (disconnected) {
            for (int p = 0; p < PAD_USB_MAX_WUP_PORTS; ++p) {
                virtual_pad_detach(&dev->gc_vpad[p]);
            }
            if (dev->reader_started) {
                pthread_join(dev->reader_thread, NULL);
                dev->reader_started = 0;
            }
            fprintf(stderr, "pad_usb_mac: disconnected %s\n", dev->display_name);
            pthread_mutex_lock(&g_mgr_mutex);
            pthread_mutex_destroy(&dev->io_mutex);
            pthread_mutex_destroy(&dev->state_mutex);
            memset(dev, 0, sizeof(*dev));
            pthread_mutex_unlock(&g_mgr_mutex);
            continue;
        }

        for (int p = 0; p < PAD_USB_MAX_WUP_PORTS; ++p) {
            if (conn[p]) {
                attach_virtual_pad(&dev->gc_vpad[p], dev->vid, dev->pid, dev->gc_names[p],
                                   &g_wup_rumble_ctx[i][p], pad_usb_wup_rumble_cb);
                virtual_pad_push(&dev->gc_vpad[p], &snap[p], dirty[p]);
            } else if (dev->gc_vpad[p].sdl_id != 0) {
                virtual_pad_detach(&dev->gc_vpad[p]);
            }
        }
    }

    pump_switch2_devices();
    pump_wup_hid_fallback();
    check_dynamic_hid_mappings();
}

void pad_usb_mac_shutdown(void) {
    pthread_mutex_lock(&g_mgr_mutex);
    if (!g_initialized) {
        pthread_mutex_unlock(&g_mgr_mutex);
        return;
    }
    g_initialized = 0;
    g_watcher_stop = 1;
    CFRunLoopRef rl = g_watcher_runloop;
    pthread_mutex_unlock(&g_mgr_mutex);

    if (rl) {
        CFRunLoopStop(rl);
    }
    if (g_watcher_started) {
        pthread_join(g_watcher_thread, NULL);
        g_watcher_started = 0;
    }
    if (g_added_iter) {
        IOObjectRelease(g_added_iter);
        g_added_iter = 0;
    }
    if (g_notify_port) {
        IONotificationPortDestroy(g_notify_port);
        g_notify_port = NULL;
    }

    virtual_pad_detach(&g_jc2_pair.vpad);
    memset(&g_jc2_pair, 0, sizeof(g_jc2_pair));
    g_jc2_pair.left_idx = -1;
    g_jc2_pair.right_idx = -1;

    for (int i = 0; i < PAD_USB_MAX_SW2_DEVS; ++i) {
        Switch2HidDevice *dev = &g_sw2_devs[i];
        if (!dev->in_use) continue;
        virtual_pad_detach(&dev->vpad);
        if (dev->hid_dev) {
            IOHIDDeviceClose(dev->hid_dev, kIOHIDOptionsTypeNone);
            CFRelease(dev->hid_dev);
            dev->hid_dev = NULL;
        }
        pthread_mutex_destroy(&dev->state_mutex);
        memset(dev, 0, sizeof(*dev));
    }

    for (int p = 0; p < PAD_USB_MAX_WUP_PORTS; ++p) {
        virtual_pad_detach(&g_wup_hid.gc_vpad[p]);
    }
    if (g_wup_hid.hid_dev) {
        IOHIDDeviceClose(g_wup_hid.hid_dev, kIOHIDOptionsTypeNone);
        CFRelease(g_wup_hid.hid_dev);
        g_wup_hid.hid_dev = NULL;
    }
    pthread_mutex_destroy(&g_wup_hid.state_mutex);
    memset(&g_wup_hid, 0, sizeof(g_wup_hid));

    for (int i = 0; i < PAD_USB_MAX_DEVICES; ++i) {
        PadUsbDevice *dev = &g_devices[i];
        if (!dev->in_use) {
            continue;
        }
        dev->stop_requested = 1;

        pthread_mutex_lock(&dev->io_mutex);
        dev->can_write = 0;
        if (dev->intf && dev->in_pipe) {
            (*dev->intf)->AbortPipe(dev->intf, dev->in_pipe);
        }
        pthread_mutex_unlock(&dev->io_mutex);

        if (dev->reader_started) {
            pthread_join(dev->reader_thread, NULL);
            dev->reader_started = 0;
        }
        for (int p = 0; p < PAD_USB_MAX_WUP_PORTS; ++p) {
            virtual_pad_detach(&dev->gc_vpad[p]);
        }
        pthread_mutex_destroy(&dev->io_mutex);
        pthread_mutex_destroy(&dev->state_mutex);
        memset(dev, 0, sizeof(*dev));
    }
    g_seen_hid_count = 0;
}

#else /* !__APPLE__ */

void pad_usb_mac_configure_sdl_hints(void) {}
void pad_usb_mac_init(void) {}
void pad_usb_mac_pump(void) {}
void pad_usb_mac_shutdown(void) {}

#endif /* __APPLE__ */
