/* Host test for source/input_device.c: input slots, the USB/Bluetooth DS4
 * policy, the accelerometer axes, the IR dots and the log save combo. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bt_ds4.h"
#include "button_map.h"
#include "egc.h"
#include "fake_wiimote.h"
#include "input_device.h"
#include "utils.h"

static int fails = 0;
#define CHECK(c, ...)                                                                              \
    do {                                                                                           \
        if (c)                                                                                     \
            printf("  ok   ");                                                                     \
        else {                                                                                     \
            printf("  FAIL ");                                                                     \
            fails++;                                                                               \
        }                                                                                          \
        printf(__VA_ARGS__);                                                                       \
        printf("\n");                                                                              \
    } while (0)

/* ---- stubs ---- */
#define LAYOUT_BUZZ_TICKS 40
static int log_saves, last_leds = -1, n_leds;
static u16 acc_x, acc_y, acc_z;
static struct ir_dot_t last_dots[IR_MAX_DOTS];

void dbglog(u8 code, u8 a, u16 b, u16 c) { (void)code; (void)a; (void)b; (void)c; }
int dbglog_save(bool keep) { (void)keep; log_saves++; return 800; }
int egc_input_device_suspend(egc_input_device_t *d) { d->suspended = true; return 0; }
int egc_input_device_resume(egc_input_device_t *d) { d->suspended = false; return 0; }
int egc_input_device_set_leds(egc_input_device_t *d, u32 leds) { (void)d; last_leds = leds; n_leds++; return 0; }
static int last_rumble;
int egc_input_device_set_rumble(egc_input_device_t *d, u32 i) { (void)d; last_rumble = i != 0; return 0; }
void bt_ds4_disconnect_device(egc_input_device_t *d) { (void)d; }
int bt_ds4_resume(egc_input_device_t *d) { d->suspended = false; return 0; }
void bt_ds4_speaker_enable(egc_input_device_t *d, bool on) { (void)d; (void)on; }
void bt_ds4_speaker_data(egc_input_device_t *d, const s16 *s, int n, u32 rate) { (void)d; (void)s; (void)n; (void)rate; }
void fake_wiimote_set_extension(fake_wiimote_t *w, enum wiimote_ext_e ext) { w->new_extension = ext; }
static u64 title_now;
u64 current_title_id(void) { return title_now; }
void fake_wiimote_report_input(fake_wiimote_t *w, u16 b) { w->buttons = b; }
void fake_wiimote_report_accelerometer(fake_wiimote_t *w, u16 x, u16 y, u16 z)
{
    (void)w; acc_x = x; acc_y = y; acc_z = z;
}
void fake_wiimote_report_ir_dots(fake_wiimote_t *w, struct ir_dot_t d[static IR_MAX_DOTS])
{
    (void)w; memcpy(last_dots, d, sizeof(last_dots));
}
static u8 last_ext[32];
void fake_wiimote_report_input_ext(fake_wiimote_t *w, u16 b, const void *e, u8 s)
{
    memset(last_ext, 0, sizeof(last_ext));
    memcpy(last_ext, e, s < sizeof(last_ext) ? s : sizeof(last_ext));
    w->buttons = b;
}
void fake_wiimote_release_input_device(fake_wiimote_t *w) { w->input_device = NULL; }
static int disconnects;
int fake_wiimote_disconnect(fake_wiimote_t *w)
{
    disconnects++;
    w->active = false;
    if (w->input_device)
        input_device_release_wiimote(w->input_device);
    w->input_device = NULL;
    return 0;
}

/* ---- devices ---- */
#define BUTTONS (BIT(EGC_GAMEPAD_BUTTON_LEFT_STICK) | BIT(EGC_GAMEPAD_BUTTON_LEFT_SHOULDER) | \
                 BIT(EGC_GAMEPAD_BUTTON_RIGHT_STICK) | BIT(EGC_GAMEPAD_BUTTON_RIGHT_SHOULDER) | \
                 BIT(EGC_GAMEPAD_BUTTON_BACK) | BIT(EGC_GAMEPAD_BUTTON_START))
static const egc_device_description_t ds4_desc = {
    .vendor_id = 0x054c, .product_id = 0x05c4, .available_buttons = BUTTONS,
    .num_touch_points = 2, .num_accelerometers = 1,
};
static const egc_device_description_t ds4_ps_desc = {
    .vendor_id = 0x054c, .product_id = 0x05c4,
    .available_buttons = BUTTONS | BIT(EGC_GAMEPAD_BUTTON_GUIDE),
    .num_touch_points = 2, .num_accelerometers = 1,
};
static const egc_device_description_t ds3_desc = {
    .vendor_id = 0x054c, .product_id = 0x0268, .available_buttons = BUTTONS,
    .num_touch_points = 0, .num_accelerometers = 1,
};

static void init_dev(egc_input_device_t *d, const egc_device_description_t *desc,
                     egc_connection_e c)
{
    memset(d, 0, sizeof(*d));
    d->desc = desc;
    d->connection = c;
    d->state.gamepad.touch_points[0].x = -1;
    d->state.gamepad.touch_points[1].x = -1;
}

static fake_wiimote_t fakes[2];

/* What the fake Wiimote manager does */
static input_device_t *assign(int fake)
{
    input_device_t *in = input_device_get_unassigned();
    if (!in)
        return NULL;
    memset(&fakes[fake], 0, sizeof(fakes[fake]));
    fakes[fake].active = true;
    fakes[fake].bdaddr.b[5] = 0xD0 + fake;
    fakes[fake].input_device = in;
    input_device_assign_wiimote(in, &fakes[fake]);
    input_device_resume(in);
    return in;
}

static void ticks(int n)
{
    for (int i = 0; i < n; i++)
        input_devices_tick();
}

int main(void)
{
    egc_input_device_t usb, usb2, bt, bt2, extra, nodesc;
    input_device_t *in;

    input_devices_init();

    printf("input slots\n");
    init_dev(&usb, &ds4_desc, EGC_CONNECTION_USB);
    init_dev(&usb2, &ds3_desc, EGC_CONNECTION_USB);
    init_dev(&bt, &ds4_desc, EGC_CONNECTION_BT);
    init_dev(&bt2, &ds4_desc, EGC_CONNECTION_BT);
    init_dev(&extra, &ds4_desc, EGC_CONNECTION_BT);
    init_dev(&nodesc, NULL, EGC_CONNECTION_USB);
    CHECK(!input_device_add(&nodesc), "a device without a description is refused (no crash)");
    CHECK(input_device_add(&usb) && input_device_add(&usb2) && input_device_add(&bt) &&
              input_device_add(&bt2),
          "two USB and two Bluetooth devices fit");
    CHECK(!input_device_add(&extra), "a fifth is refused, and says so");
    input_device_handle_removed(&usb2, NULL);
    input_device_handle_removed(&bt, NULL);
    input_device_handle_removed(&bt2, NULL);

    printf("USB DS4, then the same controller over Bluetooth\n");
    in = assign(0);
    CHECK(last_leds == 0x1, "fake Wiimote 0 up: player 1's LED (0x%x)", last_leds);
    CHECK(in && fakes[0].input_device == in, "the USB DS4 gets a fake Wiimote");
    CHECK(fakes[0].new_extension == WIIMOTE_EXT_NUNCHUK, "with its Nunchuk");
    input_device_add(&bt);
    ticks(1);
    CHECK(disconnects == 1 && !fakes[0].active && usb.suspended,
          "a Bluetooth DS4 connects: the USB DS4 gives up its fake Wiimote");
    ticks(300);
    in = assign(0);
    CHECK(in && fakes[0].input_device == in && in != NULL, "the Bluetooth DS4 gets one");
    CHECK(!input_device_get_unassigned(), "the USB DS4 waits, even with a fake Wiimote free");
    ticks(300);
    CHECK(disconnects == 1, "and the Bluetooth DS4 keeps its fake Wiimote");
    input_device_handle_removed(&bt, NULL);
    CHECK(disconnects == 2, "the Bluetooth DS4 goes away: its fake Wiimote too");
    ticks(1);
    in = assign(1);
    CHECK(in && !usb.suspended, "the USB DS4 is used again");

    printf("other USB controllers aren't affected\n");
    input_device_add(&usb2);
    input_device_add(&bt);
    ticks(300);
    in = input_device_get_unassigned();
    CHECK(in && fakes[1].input_device != in, "a USB DS3 still gets a fake Wiimote alongside a Bluetooth DS4");
    CHECK(disconnects == 3 && !fakes[1].active, "(the USB DS4 gave its up again)");
    input_device_handle_removed(&bt, NULL);
    input_device_handle_removed(&usb2, NULL);
    ticks(300);

    printf("accelerometer axes\n");
    in = assign(1);
    CHECK(in != NULL, "the USB DS4 reassigned");
    /* Lying flat: EGC's USB DS4 driver gives +1 g on the DS4's Y (up out of its face) */
    usb.state.gamepad.accelerometer[0].x = 0;
    usb.state.gamepad.accelerometer[0].y = 4096;
    usb.state.gamepad.accelerometer[0].z = 0;
    input_device_report_input(in);
    CHECK(acc_x == ACCEL_ZERO_G && acc_y == ACCEL_ZERO_G && acc_z == ACCEL_ONE_G,
          "USB DS4 flat: +1 g on the Wiimote's Z (%u %u %u)", acc_x, acc_y, acc_z);
    /* Pitched 45 degrees: the pointer must not turn */
    usb.state.gamepad.touch_points[0].x = 0x4000;
    usb.state.gamepad.touch_points[0].y = 0x4000;
    usb.state.gamepad.accelerometer[0].y = 2896;
    usb.state.gamepad.accelerometer[0].z = -2896;
    struct ir_dot_t level[IR_MAX_DOTS];
    bm_map_ir_direct(0x4000, 0x4000, level);
    for (int i = 0; i < 30; i++)
        input_device_report_input(in);
    CHECK(last_dots[0].x == level[0].x && last_dots[0].y == level[0].y &&
              last_dots[1].x == level[1].x && last_dots[1].y == level[1].y,
          "USB DS4 pitched: pointer not rotated ((%u,%u) vs (%u,%u))", last_dots[0].x, last_dots[0].y,
          level[0].x, level[0].y);
    /* Rolled 90 degrees to the right: X toward the ground */
    usb.state.gamepad.accelerometer[0].x = -4096;
    usb.state.gamepad.accelerometer[0].y = 0;
    usb.state.gamepad.accelerometer[0].z = 0;
    for (int i = 0; i < 30; i++)
        input_device_report_input(in);
    CHECK(abs(last_dots[0].x - last_dots[1].x) <= 1 && abs(last_dots[0].y - last_dots[1].y) > 100,
          "USB DS4 rolled 90 degrees: the dots turn upright");

    printf("IR dots off the screen\n");
    usb.state.gamepad.touch_points[0].x = -1;
    usb.state.gamepad.accelerometer[0].x = 0;
    usb.state.gamepad.accelerometer[0].y = 4096;
    input_device_report_input(in);
    CHECK(last_dots[0].x == 1023 && last_dots[0].y == 1023 && last_dots[1].x == 1023 &&
              last_dots[1].y == 1023,
          "no touch: dots all ones, as a real Wiimote reports them");

    printf("pointer: the touchpad only (but in the Classic layout)\n");
    {
        u32 rr = BIT(EGC_GAMEPAD_BUTTON_RIGHT_STICK) | BIT(EGC_GAMEPAD_BUTTON_RIGHT_SHOULDER);
        usb.state.gamepad.buttons = rr;
        input_device_report_input(in);
        usb.state.gamepad.buttons = 0;
        input_device_report_input(in);
        usb.state.gamepad.touch_points[0].x = EGC_GAMEPAD_TOUCH_RES / 4;
        usb.state.gamepad.touch_points[0].y = EGC_GAMEPAD_TOUCH_RES / 2;
        usb.state.gamepad.axes[EGC_GAMEPAD_AXIS_RIGHTX] = 32767;
        input_device_report_input(in);
        CHECK(last_dots[0].x < 1023 && last_dots[0].y < 1023,
              "after R3 + R1, a touch still points (%d,%d)", last_dots[0].x, last_dots[0].y);
        usb.state.gamepad.buttons = rr;
        input_device_report_input(in);
        CHECK(fakes[1].buttons != 0 || memcmp(last_ext, (u8[32]){0}, 32) != 0,
              "and R3 + R1 reach the game as buttons");
        usb.state.gamepad.buttons = 0;
        usb.state.gamepad.axes[EGC_GAMEPAD_AXIS_RIGHTX] = 0;
        usb.state.gamepad.touch_points[0].x = -1;
        input_device_report_input(in);
    }

    printf("touchpad: no margins\n");
    {
        struct ir_dot_t d[IR_MAX_DOTS];
        int lo_x = 1023, hi_x = 0, lo_y = 1023, hi_y = 0;
        for (int corner = 0; corner < 4; corner++) {
            bm_map_ir_direct(corner & 1 ? EGC_GAMEPAD_TOUCH_RES : 0,
                             corner & 2 ? EGC_GAMEPAD_TOUCH_RES : 0, d);
            for (int i = 0; i < 2; i++) {
                lo_x = d[i].x < lo_x ? d[i].x : lo_x;
                hi_x = d[i].x > hi_x ? d[i].x : hi_x;
                lo_y = d[i].y < lo_y ? d[i].y : lo_y;
                hi_y = d[i].y > hi_y ? d[i].y : hi_y;
            }
        }
        CHECK(lo_x == 0 && hi_x == 1023, "the touchpad's sides: the dots reach the camera's (%d..%d)",
              lo_x, hi_x);
        CHECK((lo_y == 0 || hi_y == 767) && lo_y >= 0 && hi_y <= 767,
              "top and bottom: the camera's edge on the sensor bar's side (%d..%d)", lo_y, hi_y);
        bm_map_ir_direct(EGC_GAMEPAD_TOUCH_RES / 2, EGC_GAMEPAD_TOUCH_RES / 2, d);
        CHECK(abs((d[0].x + d[1].x) / 2 - 511) <= 1 && d[1].x - d[0].x == 2 * IR_HORIZONTAL_OFFSET,
              "the centre still the centre (%d,%d %d,%d)", d[0].x, d[0].y, d[1].x, d[1].y);
    }

    printf("log save combo\n");
    fakes[1].status.leds = 0x1;
    n_leds = 0;
    usb.state.gamepad.buttons = BIT(EGC_GAMEPAD_BUTTON_BACK) | BIT(EGC_GAMEPAD_BUTTON_START);
    ticks(1);
    CHECK(log_saves == 1 && last_leds == 0x4, "Share + Options on a USB DS4 saves it (green)");
    ticks(10);
    CHECK(log_saves == 1, "once per press");
    usb.state.gamepad.buttons = 0;
    ticks(200);
    CHECK(last_leds == 0x1, "then the player LEDs are back (0x%x)", last_leds);
    usb.state.gamepad.buttons = BIT(EGC_GAMEPAD_BUTTON_BACK) | BIT(EGC_GAMEPAD_BUTTON_START);
    ticks(1);
    CHECK(log_saves == 2, "and again on the next press");

    printf("HOME\n");
    usb.state.gamepad.buttons = 0;
    ticks(300);
    usb.state.gamepad.buttons = BIT(EGC_GAMEPAD_BUTTON_LEFT_STICK);
    input_device_report_input(in);
    CHECK(fakes[1].buttons & WIIMOTE_BUTTON_HOME, "L3 is HOME on a controller without one");
    usb.desc = &ds4_ps_desc;
    input_device_report_input(in);
    CHECK(!(fakes[1].buttons & WIIMOTE_BUTTON_HOME), "not on one with a PS button");
    usb.state.gamepad.buttons = BIT(EGC_GAMEPAD_BUTTON_GUIDE);
    input_device_report_input(in);
    CHECK(fakes[1].buttons & WIIMOTE_BUTTON_HOME, "which is HOME");
    usb.desc = &ds4_desc;
    {
        u8 combo_ext[32], idle_ext[32];
        u16 combo_core;
        usb.state.gamepad.buttons = BIT(EGC_GAMEPAD_BUTTON_LEFT_STICK) | BIT(EGC_GAMEPAD_BUTTON_LEFT_SHOULDER);
        CHECK(!input_device_report_input(in), "L3 + L1 switches the extension (no L2/R2 on this one)");
        usb.state.gamepad.buttons = 0;
        input_device_report_input(in);
        usb.state.gamepad.buttons = BIT(EGC_GAMEPAD_BUTTON_LEFT_STICK) | BIT(EGC_GAMEPAD_BUTTON_LEFT_SHOULDER);
        input_device_report_input(in); /* none, then Classic Controller */
        CHECK(fakes[1].new_extension == WIIMOTE_EXT_CLASSIC, "twice: Classic Controller");
        input_device_report_input(in); /* still held */
        combo_core = fakes[1].buttons;
        memcpy(combo_ext, last_ext, 32);
        usb.state.gamepad.buttons = 0;
        input_device_report_input(in);
        memcpy(idle_ext, last_ext, 32);
        CHECK(combo_core == 0 && !memcmp(combo_ext, idle_ext, 32),
              "and, held, presses nothing (core 0x%x)", combo_core);
        usb.state.gamepad.buttons = BIT(EGC_GAMEPAD_BUTTON_RIGHT_STICK) | BIT(EGC_GAMEPAD_BUTTON_RIGHT_SHOULDER);
        input_device_report_input(in);
        CHECK(fakes[1].buttons == 0 && !memcmp(last_ext, idle_ext, 32), "nor does the IR mode combo");
        usb.state.gamepad.buttons = BIT(EGC_GAMEPAD_BUTTON_RIGHT_SHOULDER);
        input_device_report_input(in);
        CHECK(memcmp(last_ext, idle_ext, 32) != 0, "R1 alone is pressed");
    }

    printf("asking to be found (HOME menu Reconnect)\n");
    {
        input_device_add(&usb2);
        ticks(1);
        input_device_t *d = input_device_get_unassigned();
        CHECK(d && !input_device_get_discoverable(), "not without a press");
        usb2.state.gamepad.buttons = BIT(EGC_GAMEPAD_BUTTON_GUIDE);
        ticks(1);
        usb2.state.gamepad.buttons = 0;
        CHECK(input_device_get_discoverable() == d, "PS");
        ticks(20 * 200 + 1);
        CHECK(!input_device_get_discoverable(), "for 20 s");
        usb2.state.gamepad.buttons = BIT(EGC_GAMEPAD_BUTTON_NORTH);
        ticks(1);
        CHECK(!input_device_get_discoverable(), "not 1 alone");
        usb2.state.gamepad.buttons = BIT(EGC_GAMEPAD_BUTTON_NORTH) | BIT(EGC_GAMEPAD_BUTTON_WEST);
        ticks(1);
        usb2.state.gamepad.buttons = 0;
        CHECK(input_device_get_discoverable() == d, "1 + 2 (triangle + square)");
        ticks(100);
        init_dev(&bt2, &ds4_desc, EGC_CONNECTION_BT);
        input_device_add(&bt2);
        CHECK(input_device_get_discoverable() == d, "the one that asked first, first");
        fake_wiimote_t f = { 0 };
        input_device_assign_wiimote(d, &f);
        input_device_t *b = input_device_get_discoverable();
        CHECK(b && b != d, "a Bluetooth DS4 woken by PS asks too");
        input_device_release_wiimote(d);
        CHECK(input_device_get_discoverable() == b, "given a fake Wiimote, it no longer asks");
        input_device_handle_removed(&bt2, NULL);
        input_device_handle_removed(&usb2, NULL);
    }

    printf("extensions: L2 + R2 + L3 + R3, and the title's default\n");
    {
        static const egc_device_description_t full_desc = {
            .vendor_id = 0x054c, .product_id = 0x05c4,
            .available_buttons = BUTTONS | BIT(EGC_GAMEPAD_BUTTON_GUIDE) |
                                 BIT(EGC_GAMEPAD_BUTTON_LEFT_PADDLE1) | BIT(EGC_GAMEPAD_BUTTON_RIGHT_PADDLE1) |
                                 BIT(EGC_GAMEPAD_BUTTON_SOUTH),
            .num_touch_points = 2, .num_accelerometers = 1,
        };
        const u32 combo = BIT(EGC_GAMEPAD_BUTTON_LEFT_STICK) | BIT(EGC_GAMEPAD_BUTTON_RIGHT_STICK) |
                          BIT(EGC_GAMEPAD_BUTTON_LEFT_PADDLE1) | BIT(EGC_GAMEPAD_BUTTON_RIGHT_PADDLE1);
        egc_input_device_t pad;
        init_dev(&pad, &full_desc, EGC_CONNECTION_BT);
        input_device_handle_removed(&usb, NULL);
        input_device_add(&pad);
        title_now = 0x0001000052534245ull; /* a disc game */
        input_device_t *p = assign(1);
        CHECK(p && fakes[1].new_extension == WIIMOTE_EXT_NUNCHUK, "a game: Nunchuk");
        pad.state.gamepad.buttons = BIT(EGC_GAMEPAD_BUTTON_LEFT_STICK) | BIT(EGC_GAMEPAD_BUTTON_LEFT_SHOULDER);
        input_device_report_input(p);
        CHECK(fakes[1].new_extension == WIIMOTE_EXT_NUNCHUK, "L1 + L3 no longer switches");
        pad.state.gamepad.buttons = combo;
        CHECK(!input_device_report_input(p) && fakes[1].new_extension == WIIMOTE_EXT_NONE,
              "the combo: none");
        input_device_report_input(p);
        CHECK(fakes[1].new_extension == WIIMOTE_EXT_NONE, "once per press");
        pad.state.gamepad.buttons = BIT(EGC_GAMEPAD_BUTTON_SOUTH);
        input_device_report_input(p);
        CHECK(fakes[1].buttons != 0, "with none, the Wii Remote's buttons still work (0x%x)",
              fakes[1].buttons);
        pad.state.gamepad.buttons = combo;
        input_device_report_input(p);
        CHECK(fakes[1].new_extension == WIIMOTE_EXT_CLASSIC, "again: Classic Controller");
        pad.state.gamepad.buttons = 0;
        input_device_report_input(p);
        pad.state.gamepad.buttons = combo;
        input_device_report_input(p);
        CHECK(fakes[1].new_extension == WIIMOTE_EXT_NUNCHUK, "and back to the Nunchuk");
        pad.state.gamepad.buttons = 0;
        input_device_report_input(p);
        pad.state.gamepad.buttons = combo;
        input_device_report_input(p);
        pad.state.gamepad.buttons = 0;
        input_device_resume(p);
        CHECK(fakes[1].new_extension == WIIMOTE_EXT_NONE, "the same title reconnecting keeps the choice");
        title_now = 0x000100014e414345ull; /* NACE: Ocarina of Time, N64 VC */
        input_device_resume(p);
        CHECK(fakes[1].new_extension == WIIMOTE_EXT_CLASSIC, "a VC title: Classic Controller");
        title_now = 0x0001000157525545ull; /* WRUE: WiiWare */
        input_device_resume(p);
        CHECK(fakes[1].new_extension == WIIMOTE_EXT_NUNCHUK, "WiiWare: Nunchuk");
        title_now = 0;
        pad.state.gamepad.buttons = 0;
        input_device_report_input(p);
        pad.state.gamepad.buttons = combo;
        input_device_report_input(p);
        input_device_resume(p);
        CHECK(fakes[1].new_extension == WIIMOTE_EXT_NONE, "ES not saying keeps what there is");
        title_now = NINTENDONT_TITLE;
        input_device_resume(p);
        CHECK(fakes[1].new_extension == WIIMOTE_EXT_CLASSIC, "Nintendont (GameCube): Classic Controller");
        input_device_handle_removed(&pad, NULL);
    }

    printf("a controller without a motion sensor (Wii U Pro Controller)\n");
    {
        static const egc_device_description_t pro_desc = {
            .vendor_id = 0x057e, .product_id = 0x0330,
            .available_buttons = BUTTONS | BIT(EGC_GAMEPAD_BUTTON_GUIDE) |
                                 BIT(EGC_GAMEPAD_BUTTON_LEFT_PADDLE1) |
                                 BIT(EGC_GAMEPAD_BUTTON_RIGHT_PADDLE1),
            .num_touch_points = 0, .num_accelerometers = 0,
        };
        egc_input_device_t pad;
        input_device_t *p;
        const struct wiimote_extension_data_format_nunchuk_t *n = (const void *)last_ext;
        int lo = 1023, hi = 0, zlo = 1023, zhi = 0, nlo = 255, nhi = 0;
#define PRESS(b) do { pad.state.gamepad.buttons = (b); input_device_report_input(p); } while (0)
#define LAYOUT(b) PRESS(b)

        input_devices_init();
        title_now = 0;
        init_dev(&pad, &pro_desc, EGC_CONNECTION_BT);
        input_device_add(&pad);
        p = assign(0);
        CHECK(p != NULL, "assigned");
        input_device_resume(p);
        for (int i = 0; i < 5; i++)
            input_device_report_input(p);
        CHECK(fakes[0].new_extension == WIIMOTE_EXT_NUNCHUK, "it starts with the Nunchuk, and keeps it");
        {
            /* and with the pointer that stays: pushed, then let go */
            int x0;
            pad.state.gamepad.axes[EGC_GAMEPAD_AXIS_RIGHTX] = 32767;
            for (int i = 0; i < 10; i++)
                input_device_report_input(p);
            x0 = last_dots[0].x;
            pad.state.gamepad.axes[EGC_GAMEPAD_AXIS_RIGHTX] = 0;
            input_device_report_input(p);
            CHECK(last_dots[0].x == x0, "and with the pointer that stays where it's left");
            pad.state.gamepad.axes[EGC_GAMEPAD_AXIS_RIGHTX] = -32768;
            for (int i = 0; i < 10; i++)
                input_device_report_input(p);
            pad.state.gamepad.axes[EGC_GAMEPAD_AXIS_RIGHTX] = 0;
        }
        input_device_report_input(p);
        CHECK(acc_x == ACCEL_ZERO_G && acc_y == ACCEL_ZERO_G && acc_z == ACCEL_ONE_G,
              "at rest: flat, 1 g up (%d %d %d)", acc_x, acc_y, acc_z);
        CHECK(n->ax == ACCEL_ZERO_G >> 2 && n->az == ACCEL_ONE_G >> 2, "the Nunchuk too (%d %d)", n->ax, n->az);
        PRESS(BIT(EGC_GAMEPAD_BUTTON_SOUTH));
        CHECK(fakes[0].buttons == WIIMOTE_BUTTON_B, "B (bottom) is the Wii Remote's B");
        PRESS(BIT(EGC_GAMEPAD_BUTTON_EAST));
        CHECK(fakes[0].buttons == WIIMOTE_BUTTON_A, "A (right) is the Wii Remote's A");
        PRESS(BIT(EGC_GAMEPAD_BUTTON_EAST) | BIT(EGC_GAMEPAD_BUTTON_SOUTH));
        CHECK(fakes[0].buttons == (WIIMOTE_BUTTON_A | WIIMOTE_BUTTON_B), "both: both");
        PRESS(BIT(EGC_GAMEPAD_BUTTON_WEST));
        CHECK(fakes[0].buttons == WIIMOTE_BUTTON_ONE, "Y is 1");
        PRESS(BIT(EGC_GAMEPAD_BUTTON_NORTH));
        CHECK(fakes[0].buttons == WIIMOTE_BUTTON_TWO, "X is 2");
        PRESS(BIT(EGC_GAMEPAD_BUTTON_RIGHT_PADDLE1));
        CHECK(fakes[0].buttons == WIIMOTE_BUTTON_B, "ZR is the Wii Remote's B");
        PRESS(BIT(EGC_GAMEPAD_BUTTON_LEFT_SHOULDER));
        CHECK(n->bt.z && !n->bt.c, "L is the Nunchuk's C"); /* (0: pressed) */
        PRESS(BIT(EGC_GAMEPAD_BUTTON_LEFT_PADDLE1));
        CHECK(!n->bt.z && n->bt.c, "ZL is the Nunchuk's Z");
        CHECK(acc_x == ACCEL_ZERO_G && n->ax == ACCEL_ZERO_G >> 2, "none of those shakes anything");

        /* The right stick's click: a tap shakes the Wiimote for SHAKE_MIN_TICKS */
        PRESS(BIT(EGC_GAMEPAD_BUTTON_RIGHT_STICK));
        CHECK(fakes[0].buttons == 0 && n->bt.z && n->bt.c, "the right stick's click isn't a button");
        pad.state.gamepad.buttons = 0;
        for (int i = 0; i < 59; i++) {
            ticks(1);
            input_device_report_input(p);
            lo = acc_x < lo ? acc_x : lo; hi = acc_x > hi ? acc_x : hi;
            zlo = acc_z < zlo ? acc_z : zlo; zhi = acc_z > zhi ? acc_z : zhi;
            nlo = n->ax < nlo ? n->ax : nlo; nhi = n->ax > nhi ? n->ax : nhi;
        }
        CHECK(hi - ACCEL_ZERO_G > 300 && ACCEL_ZERO_G - lo > 300, "a tap of it shakes the Wiimote: X %d..%d", lo, hi);
        CHECK(zhi < 1023 && zlo > 0, "within the accelerometer's range: Z %d..%d", zlo, zhi);
        CHECK(nlo == nhi, "and not the Nunchuk");
        ticks(2);
        input_device_report_input(p);
        CHECK(acc_x == ACCEL_ZERO_G && acc_z == ACCEL_ONE_G, "then at rest again");
        /* R: for as long as it's held, and not the Nunchuk's Z any more */
        pad.state.gamepad.buttons = BIT(EGC_GAMEPAD_BUTTON_RIGHT_SHOULDER);
        lo = 1023; hi = 0;
        for (int i = 0; i < 400; i++) {
            ticks(1);
            input_device_report_input(p);
            if (i > 300) { lo = acc_x < lo ? acc_x : lo; hi = acc_x > hi ? acc_x : hi; }
        }
        CHECK(hi - lo > 600, "R held shakes for as long");
        CHECK(n->bt.z && n->bt.c && fakes[0].buttons == 0, "and is no button");
        pad.state.gamepad.buttons = 0;
        ticks(100);
        /* The left stick's click: the Nunchuk */
        pad.state.gamepad.buttons = BIT(EGC_GAMEPAD_BUTTON_LEFT_STICK);
        lo = 1023; hi = 0; nlo = 255; nhi = 0;
        for (int i = 0; i < 100; i++) {
            ticks(1);
            input_device_report_input(p);
            lo = acc_x < lo ? acc_x : lo; hi = acc_x > hi ? acc_x : hi;
            nlo = n->ax < nlo ? n->ax : nlo; nhi = n->ax > nhi ? n->ax : nhi;
        }
        CHECK(nhi - nlo > 150 && lo == hi, "the left stick's click shakes the Nunchuk alone: %d..%d", nlo, nhi);
        CHECK(fakes[0].buttons == 0, "and isn't HOME");
        pad.state.gamepad.buttons = 0;
        ticks(100);

        /* R + the D-pad: the layouts */
        last_leds = -1;
        LAYOUT(BIT(EGC_GAMEPAD_BUTTON_RIGHT_SHOULDER) | BIT(EGC_GAMEPAD_BUTTON_DPAD_UP));
        CHECK(fakes[0].new_extension == WIIMOTE_EXT_NUNCHUK && fakes[0].buttons == 0,
              "R + up keeps the Nunchuk, and the D-pad isn't pressed");
        CHECK(last_leds == 0x6 && last_rumble, "shown on the inner two LEDs, with a buzz");
        ticks(LAYOUT_BUZZ_TICKS + 1);
        CHECK(!last_rumble, "a short one");
        ticks(300);
        CHECK(last_leds == 0x1, "then the player's LED again (0x%x)", last_leds);
        pad.state.gamepad.buttons = 0;
        pad.state.gamepad.axes[EGC_GAMEPAD_AXIS_RIGHTX] = 32767;
        input_device_report_input(p);
        {
            int x_far = last_dots[0].x;
            pad.state.gamepad.axes[EGC_GAMEPAD_AXIS_RIGHTX] = 0;
            input_device_report_input(p);
            CHECK(last_dots[0].x != x_far, "its pointer springs back to the centre (%d, %d)", x_far, last_dots[0].x);
            CHECK(x_far < 140 && abs(last_dots[1].x - 64 - 512) <= 1 && last_dots[0].y == 387,
                  "from the screen's edge to its middle, the camera's (%d, %d %d)", x_far,
                  last_dots[1].x, last_dots[0].y);
            pad.state.gamepad.axes[EGC_GAMEPAD_AXIS_RIGHTY] = 32767;
            input_device_report_input(p);
            CHECK(abs(last_dots[0].y - 119) <= 1, "up: the top of the screen (%d)", last_dots[0].y);
            pad.state.gamepad.axes[EGC_GAMEPAD_AXIS_RIGHTY] = -32768;
            input_device_report_input(p);
            CHECK(abs(last_dots[0].y - 655) <= 1, "down: as far below the middle (%d)", last_dots[0].y);
            pad.state.gamepad.axes[EGC_GAMEPAD_AXIS_RIGHTY] = 0;
        }
        LAYOUT(BIT(EGC_GAMEPAD_BUTTON_RIGHT_SHOULDER) | BIT(EGC_GAMEPAD_BUTTON_DPAD_DOWN));
        CHECK(last_leds == 0x9, "R + down: the outer two LEDs");
        pad.state.gamepad.buttons = 0;
        pad.state.gamepad.axes[EGC_GAMEPAD_AXIS_RIGHTX] = 32767;
        for (int i = 0; i < 30; i++)
            input_device_report_input(p);
        {
            int x_far = last_dots[0].x;
            pad.state.gamepad.axes[EGC_GAMEPAD_AXIS_RIGHTX] = 0;
            input_device_report_input(p);
            CHECK(last_dots[0].x == x_far, "its pointer stays where it's left");
        }
        PRESS(BIT(EGC_GAMEPAD_BUTTON_DPAD_DOWN));
        CHECK(fakes[0].buttons == WIIMOTE_BUTTON_DOWN, "the D-pad alone is the D-pad");
        PRESS(0);

        /* The left stick's click + the D-pad: the pointer's middle, by hand */
        LAYOUT(BIT(EGC_GAMEPAD_BUTTON_RIGHT_SHOULDER) | BIT(EGC_GAMEPAD_BUTTON_DPAD_UP));
        PRESS(0);
        {
            int y0 = last_dots[0].y;
            for (int i = 0; i < 3; i++) {
                PRESS(BIT(EGC_GAMEPAD_BUTTON_LEFT_STICK) | BIT(EGC_GAMEPAD_BUTTON_DPAD_DOWN));
                CHECK(fakes[0].buttons == 0, "(the D-pad not pressed)");
                PRESS(BIT(EGC_GAMEPAD_BUTTON_LEFT_STICK));
            }
            PRESS(0);
            CHECK(last_dots[0].y == y0 + 24, "three steps down: 24 lower (%d, %d)", y0, last_dots[0].y);
            PRESS(BIT(EGC_GAMEPAD_BUTTON_LEFT_STICK) | BIT(EGC_GAMEPAD_BUTTON_DPAD_UP));
            PRESS(0);
            CHECK(last_dots[0].y == y0 + 16, "one up");
            bm_ir_trim_y(-2);
        }
        LAYOUT(BIT(EGC_GAMEPAD_BUTTON_RIGHT_SHOULDER) | BIT(EGC_GAMEPAD_BUTTON_DPAD_DOWN));
        PRESS(0);
        ticks(400);

        /* R + the right stick's click: no pointer */
        PRESS(BIT(EGC_GAMEPAD_BUTTON_RIGHT_SHOULDER) | BIT(EGC_GAMEPAD_BUTTON_RIGHT_STICK));
        CHECK(last_dots[0].x == 1023 && last_dots[0].y == 1023, "R + the right stick's click hides the pointer");
        PRESS(BIT(EGC_GAMEPAD_BUTTON_RIGHT_SHOULDER));
        CHECK(last_dots[0].x == 1023, "and it stays hidden with one let go");
        PRESS(0);
        PRESS(BIT(EGC_GAMEPAD_BUTTON_RIGHT_SHOULDER) | BIT(EGC_GAMEPAD_BUTTON_RIGHT_STICK));
        CHECK(last_dots[0].x != 1023, "again: it's back");
        PRESS(0);
        ticks(400);

        /* R held and the right stick: tilt, no shake, the pointer still */
        ticks(400);
        PRESS(0);
        {
            int px = last_dots[0].x;
            pad.state.gamepad.axes[EGC_GAMEPAD_AXIS_RIGHTX] = 32767;
            PRESS(BIT(EGC_GAMEPAD_BUTTON_RIGHT_SHOULDER));
            ticks(3);
            input_device_report_input(p);
            CHECK(acc_x > ACCEL_ZERO_G + 90 && abs(acc_z - ACCEL_ZERO_G) < 6,
                  "R + the stick to the right: on its side (%d %d %d)", acc_x, acc_y, acc_z);
            CHECK(last_dots[0].x == px, "and the pointer keeps still");
            pad.state.gamepad.axes[EGC_GAMEPAD_AXIS_RIGHTX] = 16384;
            input_device_report_input(p);
            ticks(7);
            input_device_report_input(p);
            CHECK(acc_x > ACCEL_ZERO_G + 40 && acc_z > ACCEL_ZERO_G + 80 && acc_y == ACCEL_ZERO_G,
                  "half way: steady, no shake (%d %d %d)", acc_x, acc_y, acc_z);
            pad.state.gamepad.axes[EGC_GAMEPAD_AXIS_RIGHTX] = 0;
            pad.state.gamepad.axes[EGC_GAMEPAD_AXIS_RIGHTY] = 32767;
            input_device_report_input(p);
            CHECK(acc_y > ACCEL_ZERO_G + 90, "up: on end (%d)", acc_y);
            pad.state.gamepad.axes[EGC_GAMEPAD_AXIS_RIGHTY] = 0;
            PRESS(0);
            ticks(400);
            input_device_report_input(p);
            CHECK(acc_x == ACCEL_ZERO_G && acc_z == ACCEL_ONE_G, "let go: flat again");
        }

        /* Sideways */
        LAYOUT(BIT(EGC_GAMEPAD_BUTTON_RIGHT_SHOULDER) | BIT(EGC_GAMEPAD_BUTTON_DPAD_LEFT));
        CHECK(fakes[0].new_extension == WIIMOTE_EXT_NONE && last_leds == 0x3, "R + left: no extension, the left two LEDs");
        PRESS(0);
        PRESS(BIT(EGC_GAMEPAD_BUTTON_DPAD_UP));
        CHECK(fakes[0].buttons == WIIMOTE_BUTTON_RIGHT, "sideways: up is the Wiimote's right");
        PRESS(BIT(EGC_GAMEPAD_BUTTON_DPAD_LEFT));
        CHECK(fakes[0].buttons == WIIMOTE_BUTTON_UP, "left is its up");
        pad.state.gamepad.buttons = 0;
        pad.state.gamepad.axes[EGC_GAMEPAD_AXIS_LEFTX] = 30000;
        input_device_report_input(p);
        CHECK(fakes[0].buttons == WIIMOTE_BUTTON_DOWN, "the left stick to the right is its down");
        pad.state.gamepad.axes[EGC_GAMEPAD_AXIS_LEFTX] = 0;
        PRESS(BIT(EGC_GAMEPAD_BUTTON_SOUTH));
        CHECK(fakes[0].buttons == WIIMOTE_BUTTON_ONE, "B is 1");
        PRESS(BIT(EGC_GAMEPAD_BUTTON_WEST));
        CHECK(fakes[0].buttons == WIIMOTE_BUTTON_ONE, "Y is 1");
        PRESS(BIT(EGC_GAMEPAD_BUTTON_EAST));
        CHECK(fakes[0].buttons == WIIMOTE_BUTTON_TWO, "A is 2");
        PRESS(BIT(EGC_GAMEPAD_BUTTON_EAST) | BIT(EGC_GAMEPAD_BUTTON_SOUTH));
        CHECK(fakes[0].buttons == (WIIMOTE_BUTTON_ONE | WIIMOTE_BUTTON_TWO), "A and B: 1 and 2");
        PRESS(BIT(EGC_GAMEPAD_BUTTON_NORTH));
        CHECK(fakes[0].buttons == WIIMOTE_BUTTON_TWO, "X is 2 too");
        PRESS(BIT(EGC_GAMEPAD_BUTTON_LEFT_SHOULDER));
        CHECK(fakes[0].buttons == WIIMOTE_BUTTON_A, "L is A");
        PRESS(BIT(EGC_GAMEPAD_BUTTON_LEFT_PADDLE1));
        CHECK(fakes[0].buttons == WIIMOTE_BUTTON_B, "ZL is B");
        PRESS(BIT(EGC_GAMEPAD_BUTTON_RIGHT_PADDLE1));
        CHECK(fakes[0].buttons == WIIMOTE_BUTTON_B, "ZR too");
        PRESS(0);

        /* The Classic Controller: no shake, the buttons its own */
        LAYOUT(BIT(EGC_GAMEPAD_BUTTON_RIGHT_SHOULDER) | BIT(EGC_GAMEPAD_BUTTON_DPAD_RIGHT));
        CHECK(fakes[0].new_extension == WIIMOTE_EXT_CLASSIC && last_leds == 0xC, "R + right: the Classic Controller, the right two LEDs");
        PRESS(0);
        ticks(100);
        pad.state.gamepad.buttons = BIT(EGC_GAMEPAD_BUTTON_RIGHT_STICK);
        acc_x = 1;
        input_device_report_input(p);
        ticks(5);
        input_device_report_input(p);
        CHECK(acc_x == 1, "no shake with the Classic Controller");
        PRESS(0);
        CHECK(last_dots[0].x == 1023 && last_dots[0].y == 1023, "and no pointer");
        {
            u8 idle[32];
            memcpy(idle, last_ext, 32);
            PRESS(BIT(EGC_GAMEPAD_BUTTON_LEFT_STICK));
            CHECK(fakes[0].buttons == 0 && !memcmp(idle, last_ext, 32),
                  "the left stick's click isn't HOME there, nor anything");
            PRESS(BIT(EGC_GAMEPAD_BUTTON_GUIDE));
            CHECK(memcmp(idle, last_ext, 32) != 0, "HOME still is");
            PRESS(0);
        }
        {
            u8 r_only[32];
            PRESS(BIT(EGC_GAMEPAD_BUTTON_RIGHT_SHOULDER));
            memcpy(r_only, last_ext, 32);
            LAYOUT(BIT(EGC_GAMEPAD_BUTTON_RIGHT_SHOULDER) | BIT(EGC_GAMEPAD_BUTTON_DPAD_DOWN));
            CHECK(fakes[0].new_extension == WIIMOTE_EXT_CLASSIC && memcmp(r_only, last_ext, 32) != 0,
                  "R + the D-pad there: the game's, both pressed, no change of layout");
            PRESS(0);
        }
        LAYOUT(BIT(EGC_GAMEPAD_BUTTON_RIGHT_STICK) | BIT(EGC_GAMEPAD_BUTTON_DPAD_DOWN));
        CHECK(fakes[0].new_extension == WIIMOTE_EXT_NUNCHUK, "the right stick's click + down: back to the Nunchuk");
        PRESS(0);
        LAYOUT(BIT(EGC_GAMEPAD_BUTTON_RIGHT_STICK) | BIT(EGC_GAMEPAD_BUTTON_DPAD_RIGHT));
        CHECK(fakes[0].new_extension == WIIMOTE_EXT_CLASSIC, "and it chooses a layout from any");
        PRESS(0);
        LAYOUT(BIT(EGC_GAMEPAD_BUTTON_RIGHT_STICK) | BIT(EGC_GAMEPAD_BUTTON_DPAD_DOWN));
        PRESS(0);
        input_device_handle_removed(&pad, NULL);
#undef PRESS
#undef LAYOUT
    }

    printf("%s: %d failure(s)\n", fails ? "FAILED" : "PASSED", fails);
    return fails != 0;
}
