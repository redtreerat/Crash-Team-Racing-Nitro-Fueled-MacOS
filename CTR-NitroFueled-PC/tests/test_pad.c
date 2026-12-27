#define _GNU_SOURCE
#include <assert.h>
#include <string.h>
#include <unistd.h>
#include "../src/runtime_pad.c"
#include "../src/pad_usb_mac.h"

static int capture;
int bbgpu_overlay_captures_input(void) { return capture; }
int bbgpu_pad_rescan_take(void) { return 0; }
void runtime_services_user_change(int user, int login) { (void)user; (void)login; }
uintptr_t runtime_lookup(const RuntimeExport *table, size_t count, const char *name) {
    (void)table; (void)count; (void)name;
    return 0;
}

static void inject(const char *path, const char *tokens) {
    FILE *f=fopen(path,"w");
    assert(f);
    fputs(tokens,f);
    fclose(f);
    usleep(25000);
}

static void pack_switch_stick_12bit(int x, int y, uint8_t out[3]) {
    out[0] = (uint8_t)(x & 0xFF);
    out[1] = (uint8_t)(((x >> 8) & 0x0F) | ((y & 0x0F) << 4));
    out[2] = (uint8_t)((y >> 4) & 0xFF);
}

static void test_usb_controller_protocols(void) {
    char map_buf[512];

    /* 1. Nintendo Switch 2 Pro Controller (0x057E:0x2069) Report 0x05 parsing. */
    assert(pad_usb_is_switch2_usb_device(0x057E, 0x2069) == 1);
    assert(pad_usb_is_switch2_usb_device(0x057E, 0x2066) == 1);
    assert(pad_usb_is_switch2_usb_device(0x057E, 0x2067) == 1);
    assert(pad_usb_is_switch2_usb_device(0x057E, 0x2073) == 1);
    assert(strcmp(pad_usb_friendly_name(0x057E, 0x2069, PAD_USB_PROTO_SWITCH2),
                  "Nintendo Switch 2 Pro Controller (USB)") == 0);

    PadUsbAnalogCal sw2_cal;
    memset(&sw2_cal, 0, sizeof(sw2_cal));
    PadUsbState sw2;
    uint8_t sw2_r05[64];
    memset(sw2_r05, 0, sizeof(sw2_r05));
    sw2_r05[0] = 0x05;
    pack_switch_stick_12bit(2048, 2048, sw2_r05 + 11);
    pack_switch_stick_12bit(2048, 2048, sw2_r05 + 14);
    assert(pad_usb_parse_switch2_report(sw2_r05, sizeof(sw2_r05), 0x2069, 0, &sw2_cal, &sw2) == 1);
    assert(sw2.buttons == 0 && sw2.lx == 0 && sw2.ly == 0 && sw2.lt == -32768 && sw2.rt == -32768);

    sw2_r05[5] = (uint8_t)(0x04 | 0x40 | 0x80); /* B, R, ZR */
    sw2_r05[6] = (uint8_t)(0x02 | 0x40);        /* Plus, C */
    sw2_r05[7] = (uint8_t)(0x02 | 0x40);        /* Up, L */
    sw2_r05[8] = (uint8_t)(0x01 | 0x02);        /* GR, GL */
    pack_switch_stick_12bit(3550, 3550, sw2_r05 + 11);
    assert(pad_usb_parse_switch2_report(sw2_r05, sizeof(sw2_r05), 0x2069, 0, &sw2_cal, &sw2) == 1);
    assert((sw2.buttons & (1u << SDL_GAMEPAD_BUTTON_SOUTH)) != 0);
    assert((sw2.buttons & (1u << SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER)) != 0);
    assert((sw2.buttons & (1u << SDL_GAMEPAD_BUTTON_LEFT_SHOULDER)) != 0);
    assert((sw2.buttons & (1u << SDL_GAMEPAD_BUTTON_START)) != 0);
    assert((sw2.buttons & (1u << SDL_GAMEPAD_BUTTON_DPAD_UP)) != 0);
    assert((sw2.buttons & (1u << SDL_GAMEPAD_BUTTON_MISC2)) != 0);
    assert((sw2.buttons & (1u << SDL_GAMEPAD_BUTTON_LEFT_PADDLE1)) != 0);
    assert((sw2.buttons & (1u << SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1)) != 0);
    assert(sw2.lt == -32768 && sw2.rt == 32767);
    assert(sw2.lx > 30000 && sw2.ly < -30000);

    /* 2. Joy-Con 2 L (0x2066) + R (0x2067): standalone sideways & auto-combined L/R (0x2068). */
    PadUsbAnalogCal jc2l_cal = {0}, jc2r_cal = {0};
    PadUsbState jc2l_raw, jc2r_raw, jc2l_side, jc2_combined;
    uint8_t jc_l_pkt[24] = {0}, jc_r_pkt[24] = {0};
    jc_l_pkt[0] = 0x05;
    jc_r_pkt[0] = 0x05;
    pack_switch_stick_12bit(2048, 2048, jc_l_pkt + 11);
    pack_switch_stick_12bit(2048, 2048, jc_l_pkt + 14);
    pack_switch_stick_12bit(2048, 2048, jc_r_pkt + 11);
    pack_switch_stick_12bit(2048, 2048, jc_r_pkt + 14);
    assert(pad_usb_parse_switch2_report(jc_l_pkt, sizeof(jc_l_pkt), 0x2066, 0, &jc2l_cal, &jc2l_raw) == 1);
    assert(pad_usb_parse_switch2_report(jc_r_pkt, sizeof(jc_r_pkt), 0x2067, 0, &jc2r_cal, &jc2r_raw) == 1);

    jc_l_pkt[7] = (uint8_t)(0x08 | 0x20 | 0x40); /* Left, L-SL, L */
    pack_switch_stick_12bit(2048, 3550, jc_l_pkt + 11);
    assert(pad_usb_parse_switch2_report(jc_l_pkt, sizeof(jc_l_pkt), 0x2066, 0, &jc2l_cal, &jc2l_raw) == 1);
    assert(pad_usb_parse_switch2_report(jc_l_pkt, sizeof(jc_l_pkt), 0x2066, 1, &jc2l_cal, &jc2l_side) == 1);
    assert(jc2l_side.lx > 30000 && (jc2l_side.buttons & (1u << SDL_GAMEPAD_BUTTON_SOUTH)) != 0);
    assert((jc2l_side.buttons & (1u << SDL_GAMEPAD_BUTTON_LEFT_SHOULDER)) != 0);

    jc_r_pkt[5] = (uint8_t)(0x04 | 0x40 | 0x80);
    pack_switch_stick_12bit(3550, 2048, jc_r_pkt + 14);
    assert(pad_usb_parse_switch2_report(jc_r_pkt, sizeof(jc_r_pkt), 0x2067, 0, &jc2r_cal, &jc2r_raw) == 1);

    pad_usb_combine_joycon2(&jc2l_raw, &jc2r_raw, &jc2_combined);
    assert((jc2_combined.buttons & (1u << SDL_GAMEPAD_BUTTON_DPAD_LEFT)) != 0);
    assert((jc2_combined.buttons & (1u << SDL_GAMEPAD_BUTTON_LEFT_SHOULDER)) != 0);
    assert((jc2_combined.buttons & (1u << SDL_GAMEPAD_BUTTON_SOUTH)) != 0);
    assert((jc2_combined.buttons & (1u << SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER)) != 0);
    assert(jc2_combined.ly < -30000 && jc2_combined.rx > 30000 && jc2_combined.rt == 32767);

    /* 3. NSO Switch 2 GameCube Controller (0x057E:0x2073) Report 0x0A analog triggers & resting baseline. */
    PadUsbAnalogCal nsogc_cal = {0};
    PadUsbState nsogc;
    uint8_t nsogc_pkt[16] = {0};
    nsogc_pkt[0] = 0x0A;
    pack_switch_stick_12bit(2048, 2048, nsogc_pkt + 6);
    pack_switch_stick_12bit(2048, 2048, nsogc_pkt + 9);
    nsogc_pkt[13] = 32;
    nsogc_pkt[14] = 34;
    assert(pad_usb_parse_switch2_report(nsogc_pkt, sizeof(nsogc_pkt), 0x2073, 0, &nsogc_cal, &nsogc) == 1);
    assert(nsogc.lt == -32768 && nsogc.rt == -32768);

    nsogc_pkt[3] = (uint8_t)(0x02 | 0x10);
    nsogc_pkt[13] = 127;
    nsogc_pkt[14] = 230;
    assert(pad_usb_parse_switch2_report(nsogc_pkt, sizeof(nsogc_pkt), 0x2073, 0, &nsogc_cal, &nsogc) == 1);
    assert((nsogc.buttons & (1u << SDL_GAMEPAD_BUTTON_SOUTH)) != 0);
    assert((nsogc.buttons & (1u << SDL_GAMEPAD_BUTTON_MISC4)) != 0);
    assert(nsogc.lt > -2000 && nsogc.lt < 4000);
    assert(nsogc.rt == 32767);

    /* 4. Official WUP-028 GameCube USB Adapter (0x057E:0x0337) 4-port slots, calibration & rumble. */
    PadUsbAnalogCal wup_cal = {0};
    PadUsbState wup;
    const uint8_t empty_slot[9] = { 0x00, 0, 0, 128, 128, 128, 128, 30, 30 };
    assert(pad_usb_parse_gamecube_wup028_slot(empty_slot, &wup_cal, &wup) == 0);

    const uint8_t gc_neutral[9] = { 0x14, 0x00, 0x00, 129, 127, 128, 128, 34, 36 };
    assert(pad_usb_parse_gamecube_wup028_slot(gc_neutral, &wup_cal, &wup) == 1);
    assert(wup.buttons == 0 && wup.lx == 0 && wup.ly == 0 && wup.lt == -32768 && wup.rt == -32768);

    const uint8_t gc_active[9] = { 0x14, (uint8_t)(0x01 | 0x02), (uint8_t)(0x02 | 0x08), 129, 215, 128, 128, 215, 106 };
    assert(pad_usb_parse_gamecube_wup028_slot(gc_active, &wup_cal, &wup) == 1);
    assert((wup.buttons & (1u << SDL_GAMEPAD_BUTTON_SOUTH)) != 0);
    assert((wup.buttons & (1u << SDL_GAMEPAD_BUTTON_WEST)) != 0);
    assert((wup.buttons & (1u << SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER)) != 0);
    assert((wup.buttons & (1u << SDL_GAMEPAD_BUTTON_MISC3)) != 0);
    assert(wup.ly < -30000);
    assert(wup.lt == 32767);
    assert(wup.rt > -10000 && wup.rt < -3000);

    const uint8_t wup_r[4] = { 1, 0, 1, 0 };
    uint8_t wup_pkt[5];
    assert(pad_usb_build_gamecube_wup028_rumble(wup_r, wup_pkt) == 5);
    assert(wup_pkt[0] == 0x11 && wup_pkt[1] == 1 && wup_pkt[2] == 0 && wup_pkt[3] == 1 && wup_pkt[4] == 0);

    /* Mayflash GameCube USB HID identification & mapping generator. */
    assert(pad_usb_is_gamecube_usb_device(0x0079, 0x1843, "Mayflash GC") == 1);
    assert(pad_usb_format_gamecube_hid_mapping("03000000790000004318000000010000",
                                               "Mayflash GameCube Adapter", 12, 6, map_buf, sizeof(map_buf)) == 1);
    assert(strstr(map_buf, "lefttrigger:a3,righttrigger:a4") != NULL);
    assert(strstr(map_buf, "misc3:b4,misc4:b5") != NULL);
}

static void test_gamecube_analog_trigger_drift(void) {
    assert(trigger_analog_scale(0, 12) == 0);
    assert(trigger_analog_scale(1536, 12) == 0);
    assert(trigger_analog_scale(32767, 12) == 255);
    const uint8_t mid = trigger_analog_scale(16384, 12);
    assert(mid > 115 && mid < 130);

    int held = 0;
    assert(trigger_schmitt_update(&held, 85, 0, 89) == 0);
    assert(trigger_schmitt_update(&held, 90, 0, 89) == 1);
    assert(trigger_schmitt_update(&held, 78, 0, 89) == 1);
    assert(trigger_schmitt_update(&held, 70, 0, 89) == 0);
    assert(trigger_schmitt_update(&held, 0, 1, 245) == 1);

    SDL_SetHint(SDL_HINT_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT, "0x057e/0x0337");
    assert(SDL_Init(SDL_INIT_GAMEPAD));

    SDL_VirtualJoystickDesc gc_desc;
    SDL_INIT_INTERFACE(&gc_desc);
    gc_desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    gc_desc.vendor_id = 0x057E;
    gc_desc.product_id = 0x0337;
    gc_desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    gc_desc.nbuttons = SDL_GAMEPAD_BUTTON_MISC4 + 1;
    gc_desc.button_mask = (1u << (SDL_GAMEPAD_BUTTON_MISC4 + 1)) - 1u;
    gc_desc.axis_mask = (1u << SDL_GAMEPAD_AXIS_COUNT) - 1u;
    gc_desc.name = "Nintendo GameCube Controller (Port 1)";

    SDL_JoystickID gc_id = SDL_AttachVirtualJoystick(&gc_desc);
    assert(gc_id != 0);
    SDL_Joystick *gc_joy = SDL_OpenJoystick(gc_id);
    assert(gc_joy != NULL);
    SDL_UpdateJoysticks();
    SDL_UpdateGamepads();

    SDL_Gamepad *gc_pad = SDL_OpenGamepad(gc_id);
    assert(gc_pad != NULL);
    assert(pad_is_gamecube_gamepad(gc_pad) == 1);

    bind_defaults();
    bindings_ready = 1;
    pad_trigger_threshold = -1;
    pad_trigger_deadzone = 12;
    pad_gc_drift_triggers = 1;

    PadCal gc_cal;
    cal_reset(&gc_cal);
    PadData d;

    SDL_SetJoystickVirtualAxis(gc_joy, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, -19660);
    SDL_SetJoystickVirtualAxis(gc_joy, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, -32768);
    SDL_UpdateJoysticks();
    SDL_UpdateGamepads();
    sample_host_from(&d, gc_pad, 0, &gc_cal);
    assert((d.buttons & (BTN_L1 | BTN_R1 | BTN_L2)) == 0 && d.l2 == 0);

    SDL_SetJoystickVirtualAxis(gc_joy, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, -3277);
    SDL_UpdateJoysticks();
    SDL_UpdateGamepads();
    sample_host_from(&d, gc_pad, 0, &gc_cal);
    assert((d.buttons & BTN_L1) != 0);
    assert((d.buttons & BTN_L2) == 0 && d.l2 == 0);

    SDL_SetJoystickVirtualAxis(gc_joy, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, -10485);
    SDL_UpdateJoysticks();
    SDL_UpdateGamepads();
    sample_host_from(&d, gc_pad, 0, &gc_cal);
    assert((d.buttons & BTN_L1) != 0);

    SDL_SetJoystickVirtualAxis(gc_joy, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, -22937);
    SDL_UpdateJoysticks();
    SDL_UpdateGamepads();
    sample_host_from(&d, gc_pad, 0, &gc_cal);
    assert((d.buttons & BTN_L1) == 0);

    SDL_SetJoystickVirtualButton(gc_joy, SDL_GAMEPAD_BUTTON_MISC4, true);
    SDL_SetJoystickVirtualButton(gc_joy, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, true);
    SDL_UpdateJoysticks();
    SDL_UpdateGamepads();
    sample_host_from(&d, gc_pad, 0, &gc_cal);
    assert((d.buttons & BTN_R1) != 0);
    assert((d.buttons & BTN_L2) != 0 && d.l2 == 255);

    SDL_CloseGamepad(gc_pad);
    SDL_CloseJoystick(gc_joy);
    assert(SDL_DetachVirtualJoystick(gc_id));
    SDL_Quit();
}

int main(void) {
    char path[]="/tmp/bbport-pad-test-XXXXXX";
    int fd=mkstemp(path);
    assert(fd>=0);
    close(fd);
    setenv("BB_PAD_FILE",path,1);
    char config[]="/tmp/bbport-pad-config-XXXXXX";
    int config_fd=mkstemp(config);
    assert(config_fd>=0);
    const char controls[]="upscaler=fsr3\npad.cross=b\npad.circle=a\npad.r2=rightshoulder\n"
                          "pad.r1=righttrigger\nkey.cross=X, Space\npad.bogus=a\n";
    assert(write(config_fd,controls,sizeof(controls)-1)==(ssize_t)(sizeof(controls)-1));
    close(config_fd);
    setenv("BB_CONFIG",config,1);
    setenv("SDL_VIDEODRIVER","dummy",1);
    SDL_SetHint(SDL_HINT_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT,"0x1d50/0x6189");
    assert(SDL_Init(SDL_INIT_VIDEO|SDL_INIT_GAMEPAD));
    assert(pad_init()==0 && pad_open(1,0,0,NULL)==1);
    PadData data;
    inject(path,"cross l3 touchpad_left");
    assert(pad_read_state(1,&data)==0);
    assert((data.buttons & (BTN_CROSS|BTN_L3|BTN_TOUCHPAD))==(BTN_CROSS|BTN_L3|BTN_TOUCHPAD));
    assert(data.touch_count==1 && data.touches[0].x==480 && data.touches[0].y==471 && data.touches[0].id==1);
    inject(path,"touchpad_right");
    assert(pad_read_state(1,&data)==0 && data.touch_count==1 && data.touches[0].x==1440);
    inject(path,"");
    assert(pad_read_state(1,&data)==0 && data.buttons==0 && data.touch_count==0);

    SDL_VirtualJoystickTouchpadDesc touch={.nfingers=2};
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type=SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.naxes=SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons=SDL_GAMEPAD_BUTTON_COUNT;
    desc.button_mask=(1u<<SDL_GAMEPAD_BUTTON_COUNT)-1;
    desc.axis_mask=(1u<<SDL_GAMEPAD_AXIS_COUNT)-1;
    desc.name="bbport test controller";
    desc.vendor_id=0x1d50;
    desc.product_id=0x6189;
    desc.ntouchpads=1;
    desc.touchpads=&touch;
    SDL_JoystickID id=SDL_AttachVirtualJoystick(&desc);
    assert(id!=0);
    SDL_Joystick *joystick=SDL_OpenJoystick(id);
    assert(joystick);
    assert(SDL_SetJoystickVirtualTouchpad(joystick,0,0,true,0.75f,0.5f,1.0f));
    assert(SDL_SetJoystickVirtualTouchpad(joystick,0,1,true,0.25f,1.0f,1.0f));
    assert(SDL_SetJoystickVirtualButton(joystick,SDL_GAMEPAD_BUTTON_TOUCHPAD,true));
    SDL_UpdateJoysticks();
    SDL_UpdateGamepads();
    assert(pad_read_state(1,&data)==0);
    assert(gamepad && data.touch_count==2 && (data.buttons & BTN_TOUCHPAD));
    assert(data.touches[0].x==1439 && data.touches[0].y==471 && data.touches[0].id==2);
    assert(data.touches[1].x==480 && data.touches[1].y==942 && data.touches[1].id==3);
    capture=1;
    assert(pad_read_state(1,&data)==0 && data.touch_count==0 && data.buttons==0);
    capture=0;
    assert(SDL_SetJoystickVirtualTouchpad(joystick,0,0,false,0,0,0));
    assert(SDL_SetJoystickVirtualTouchpad(joystick,0,1,false,0,0,0));
    SDL_UpdateJoysticks();
    SDL_UpdateGamepads();
    assert(pad_read_state(1,&data)==0 && data.touch_count==1 && data.touches[0].x==480);
    assert(SDL_SetJoystickVirtualButton(joystick,SDL_GAMEPAD_BUTTON_TOUCHPAD,false));
    assert(SDL_SetJoystickVirtualButton(joystick,SDL_GAMEPAD_BUTTON_EAST,true));
    assert(SDL_SetJoystickVirtualButton(joystick,SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER,true));
    assert(SDL_SetJoystickVirtualAxis(joystick,SDL_GAMEPAD_AXIS_RIGHT_TRIGGER,32767));
    SDL_UpdateJoysticks();
    SDL_UpdateGamepads();
    assert(pad_read_state(1,&data)==0);
    assert(data.buttons==(BTN_CROSS|BTN_R2|BTN_R1) && data.r2==255);
    assert(bindings[IN_CROSS].key_count==2 && bindings[IN_CROSS].keys[0]==SDL_SCANCODE_X &&
           bindings[IN_CROSS].keys[1]==SDL_SCANCODE_SPACE);
    {
        const uint8_t zero_vib[2]={0,0};
        const uint8_t active_vib[2]={128,64};
        assert(pad_vibration(1,zero_vib)==0);
        assert(!rumble_thread_started);
        assert(pad_vibration(1,active_vib)==0);
        assert(pad_vibration(1,active_vib)==0);
        assert(pad_vibration(1,zero_vib)==0);
        assert(pad_close(1)==0);
        assert(!rumble_thread_started);
    }
    SDL_CloseJoystick(joystick);
    if (gamepad) close_gamepad_safe(gamepad,0);
    gamepad=NULL;
    assert(SDL_DetachVirtualJoystick(id));
    SDL_Quit();
    unlink(path);
    unlink(config);
    {
        PadCal c; cal_reset(&c);
        assert(c.have_center==0 && cal_enabled==1 && pad_deadzone==5 && pad_deadzone_outer==127);
        int16_t zero[4]={0,0,0,0};
        for (int i=0;i<PAD_CAL_QUIET_SAMPLES+1;++i) cal_sample(&c,zero);
        assert(!c.have_center);
        c.since-=PAD_CAL_TIMEOUT_US+1;
        for (int i=0;i<PAD_CAL_QUIET_SAMPLES;++i) cal_sample(&c,zero);
        assert(c.have_center && c.center[0]==0 && c.base[0]==0);
        assert(stick_axis(&c,0,0)==128 && stick_axis(&c,0,32767)==255 && stick_axis(&c,0,-32768)==0);
        assert(stick_axis(&c,0,600)==128);
        assert(stick_axis(&c,0,16384)>128+50 && stick_axis(&c,0,16384)<128+70);
        PadCal clone; cal_reset(&clone);
        int16_t biased[4]={16380,16380,16380,16380};
        for (int i=0;i<PAD_CAL_QUIET_SAMPLES;++i) cal_sample(&clone,biased);
        assert(clone.have_center && clone.center[0]==16380 && clone.base[0]==16380);
        assert(stick_axis(&clone,0,16380)==128 && stick_axis(&clone,0,32760)==255 && stick_axis(&clone,0,0)==0);
    }
    test_usb_controller_protocols();
    test_gamecube_analog_trigger_drift();
    puts("PASS: pad ABI, debug camera chord, left/right clicks, SDL touch coordinates, overlay capture, controls, stick calibration, Switch 2/Joy-Con 2/GameCube WUP-028, GameCube analog trigger drift hysteresis");
}
