/* Native macOS USB/HID controller support (IOKit USB/HID -> SDL3 virtual gamepad + HID mappings).
 *
 * Bridges composite & raw USB Nintendo controllers that macOS IOHIDManager / Homebrew SDL3
 * (built without libusb) do not wake or expose natively:
 *   - Nintendo Switch 2 Pro Controller (0x057E:0x2069), Joy-Con 2 (0x057E:0x2066 L, 0x2067 R,
 *     auto-combined as 0x2068 L/R), and NSO Switch 2 GameCube Controller (0x057E:0x2073) over USB:
 *     wakes composite Interface 1 (vendor Bulk OUT) and reads Interface 0 HID reports via IOHIDManager.
 *   - Official Nintendo Wii U / Switch GameCube Controller Adapter (WUP-028, 0x057E:0x0337):
 *     initializes raw 4-port streaming (0x13), auto-calibrates analog sticks & analog L/R triggers
 *     with resting-pot baseline removal, exposes digital L/R clicks (MISC3/MISC4), and supports rumble.
 *   - Dynamic macOS SDL3 gamepad mappings for Mayflash GameCube PC-mode adapters
 *     (0x0079:0x1843/0x1844/0x1846), plus SDL3 HIDAPI hints (Switch Pro, Joy-Con L/R + Combine,
 *     Switch 2, GameCube, DualSense, DualShock 4, Xbox).
 */
#ifndef PAD_USB_MAC_H
#define PAD_USB_MAC_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum PadUsbProto {
    PAD_USB_PROTO_NONE = 0,
    PAD_USB_PROTO_SWITCH2 = 1,      /* Nintendo Switch 2 Pro / Joy-Con 2 / NSO GameCube USB */
    PAD_USB_PROTO_GAMECUBE_WUP = 2, /* Nintendo Wii U / Switch GameCube Adapter (WUP-028 0x057E:0x0337) */
} PadUsbProto;

/* Normalized virtual gamepad state (bit positions match SDL_GamepadButton 0..23). */
typedef struct PadUsbState {
    uint32_t buttons; /* Bit i == SDL_GamepadButton i (SOUTH=0 .. MISC4=23) */
    int16_t lx;       /* -32768..32767 (left..right) */
    int16_t ly;       /* -32768..32767 (up..down) */
    int16_t rx;       /* -32768..32767 (left..right) */
    int16_t ry;       /* -32768..32767 (up..down) */
    int16_t lt;       /* -32768 (released) .. 32767 (full pull) */
    int16_t rt;       /* -32768 (released) .. 32767 (full pull) */
} PadUsbState;

/* Auto-calibrating stick & analog trigger range (handles GameCube resting pot offsets & octagonal gates). */
typedef struct PadUsbAnalogCal {
    int initialized;
    int stick_min[4];
    int stick_center[4];
    int stick_max[4];
    int trig_rest[2];
    int trig_max[2];
} PadUsbAnalogCal;

/* Configure macOS SDL3 controller hints. Call before SDL_Init / SDL_InitSubSystem. */
void pad_usb_mac_configure_sdl_hints(void);

/* Start the IOKit USB/HID watchers. Call after SDL_InitSubSystem(SDL_INIT_GAMEPAD). */
void pad_usb_mac_init(void);

/* Apply pending USB/HID controller hot-plug/unplug, button/axis updates, Joy-Con 2 pairing, and dynamic mappings.
 * Call from the SDL main/window thread before SDL_PollEvent / SDL_PumpEvents. */
void pad_usb_mac_pump(void);

/* Stop IOKit watcher/reader threads, close USB/HID interfaces, and detach virtual gamepads. Call before SDL_Quit. */
void pad_usb_mac_shutdown(void);

/* --- Pure protocol & mapping helpers (also covered by unit tests in tests/test_pad.c) --- */

/* Parse a Nintendo Switch 2 USB HID input report (Report 0x05 common, 0x09 Pro 2, or 0x0A NSO GameCube).
 * pid: 0x2066 (Joy-Con 2 L), 0x2067 (Joy-Con 2 R), 0x2069 (Pro 2), 0x2073 (NSO GameCube).
 * single_sideways: non-zero to rotate a standalone Joy-Con 2 (0x2066/0x2067) for horizontal single-pad play.
 * Returns 1 if *state was updated, 0 if non-input report, -1 if malformed/too short. */
int pad_usb_parse_switch2_report(const uint8_t *pkt, size_t len, uint16_t pid,
                                 int single_sideways, PadUsbAnalogCal *cal, PadUsbState *state);

/* Combine an unrotated Joy-Con 2 Left state + Right state into a single dual-stick gamepad state. */
void pad_usb_combine_joycon2(const PadUsbState *left, const PadUsbState *right, PadUsbState *out);

/* Parse one 9-byte controller slot from a 37-byte WUP-028 GameCube USB Adapter (0x21) report.
 * Returns 1 if a GameCube/WaveBird controller is connected in this slot and *state was updated,
 * 0 if the slot is empty (no controller plugged in), -1 if invalid args. */
int pad_usb_parse_gamecube_wup028_slot(const uint8_t slot[9], PadUsbAnalogCal *cal, PadUsbState *state);

/* Build a 5-byte WUP-028 GameCube Adapter rumble command packet (0x11, r0, r1, r2, r3). Returns 5. */
size_t pad_usb_build_gamecube_wup028_rumble(const uint8_t slot_rumble[4], uint8_t out[5]);

/* Friendly display name for a USB controller by VID/PID/protocol. */
const char *pad_usb_friendly_name(uint16_t vid, uint16_t pid, PadUsbProto proto);

/* True when a USB VID/PID corresponds to a Switch 2 USB controller (Pro 2 / Joy-Con 2 / NSO GC). */
int pad_usb_is_switch2_usb_device(uint16_t vid, uint16_t pid);

/* True when a USB VID/PID or name corresponds to a GameCube USB HID adapter / controller. */
int pad_usb_is_gamecube_usb_device(uint16_t vid, uint16_t pid, const char *name);

/* Format an SDL3 gamepad mapping string for a Mayflash / DragonRise GameCube USB HID adapter on macOS.
 * Returns 1 on success, 0 if buffer too small or invalid inputs. */
int pad_usb_format_gamecube_hid_mapping(const char *guid_str, const char *name,
                                        int nbuttons, int naxes, char *out, size_t out_cap);

#ifdef __cplusplus
}
#endif

#endif /* PAD_USB_MAC_H */
