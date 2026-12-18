#include "input_device.h"
#include "bt_ds4.h"
#include "dbglog.h"
#include "button_map.h"
#include "egc.h"
#include "fake_wiimote.h"
#include "types.h"
#include "utils.h"
#include "wiimote.h"

/* As many as can be connected: two USB devices (EGC's ogc backend) and the
 * Bluetooth DS4s. There are fewer fake Wiimotes: the others wait for one. */
#define MAX_INPUT_DEVS  (2 + BT_DS4_MAX_CONNECTIONS)
#define RECONNECT_DELAY 200 /* 1s @ 200Hz */
/* After PS, or the buttons mapped to 1 + 2, a controller without a fake
 * Wiimote is discoverable for this long, as a Wii Remote is after 1 + 2 */
#define SYNC_WINDOW  (20 * 200)
#define SYNC_BUTTONS (BIT(EGC_GAMEPAD_BUTTON_NORTH) | BIT(EGC_GAMEPAD_BUTTON_WEST))

/* Share + Options (any controller) saves the diagnostic log: the player LEDs
 * show the result (green: saved, red: not) for this long */
#define SAVE_COMBO       (BIT(EGC_GAMEPAD_BUTTON_BACK) | BIT(EGC_GAMEPAD_BUTTON_START))
#define SAVE_FEEDBACK    200 /* 1s @ 200Hz */
#define SAVE_LEDS_OK     0x4 /* the DS4 shows player 3's green */
#define SAVE_LEDS_FAILED 0x2 /* and player 2's red */

#define SONY_VID 0x054c

/* A controller without a motion sensor (the Wii U Pro Controller) shakes with
 * buttons instead: R or the right stick's click the fake Wiimote, the left
 * stick's click the Nunchuk. A shake lasts as long as the button is held,
 * SHAKE_MIN_TICKS at least: the accelerometer swings between +SHAKE_G and
 * -SHAKE_G on each axis, SHAKE_PERIOD ticks a cycle (8 Hz).
 * Its layouts are chosen with R and the D-pad: left a Wiimote held sideways,
 * right a Classic Controller, up a Nunchuk with a pointer that springs back
 * to the centre, down a Nunchuk with one that stays where it's left. R and the
 * right stick's click hide the pointer, or bring it back.
 * With a Nunchuk or none: A and B are the buttons of those names, ZR a second
 * B, Y is 1 and X is 2, L is C and ZL is Z. Sideways: the D-pad and the left
 * stick are the Wiimote's D-pad turned, A (with X) is 2 and B (with Y) 1, L is A,
 * and ZL (with ZR) B. */
/* Indices into ir_emu_modes[] */
#define IR_IDX_RELATIVE 1
#define IR_IDX_ABSOLUTE 2
#define STICK_AS_DPAD   16384
/* The layout chosen is shown on the LEDs for 1.5 s, with a short buzz: the
 * left two for sideways, the right two for the Classic Controller, the inner
 * two for the Nunchuk with the pointer that springs back, the outer two for
 * the one that stays */
#define LAYOUT_FEEDBACK 300
/* R held, the right stick tilts the fake Wiimote: flat at rest, on its side
 * or on end with the stick pushed all the way */
#define TILT_DEAD_ZONE  4096
#define LAYOUT_BUZZ     40
#define SHAKE_MIN_TICKS 60
#define SHAKE_PERIOD    24
#define SHAKE_AMPLITUDE (EGC_ACCELEROMETER_RES_PER_G * 7 / 2)

static const struct {
    u16 wiimote_button_map[EGC_GAMEPAD_BUTTON_COUNT];
    u8 nunchuk_button_map[EGC_GAMEPAD_BUTTON_COUNT];
    u8 nunchuk_analog_axis_map[EGC_GAMEPAD_AXIS_COUNT];
    u16 classic_button_map[EGC_GAMEPAD_BUTTON_COUNT];
    u8 classic_analog_axis_map[EGC_GAMEPAD_AXIS_COUNT];
} input_mappings = {
	.wiimote_button_map = {
		[EGC_GAMEPAD_BUTTON_NORTH] = WIIMOTE_BUTTON_ONE,
		[EGC_GAMEPAD_BUTTON_EAST] = WIIMOTE_BUTTON_B,
		[EGC_GAMEPAD_BUTTON_SOUTH] = WIIMOTE_BUTTON_A,
		[EGC_GAMEPAD_BUTTON_WEST] = WIIMOTE_BUTTON_TWO,
		[EGC_GAMEPAD_BUTTON_DPAD_UP] = WIIMOTE_BUTTON_UP,
		[EGC_GAMEPAD_BUTTON_DPAD_DOWN] = WIIMOTE_BUTTON_DOWN,
		[EGC_GAMEPAD_BUTTON_DPAD_LEFT] = WIIMOTE_BUTTON_LEFT,
		[EGC_GAMEPAD_BUTTON_DPAD_RIGHT] = WIIMOTE_BUTTON_RIGHT,
		[EGC_GAMEPAD_BUTTON_START] = WIIMOTE_BUTTON_PLUS,
		[EGC_GAMEPAD_BUTTON_BACK] = WIIMOTE_BUTTON_MINUS,
		[EGC_GAMEPAD_BUTTON_LEFT_STICK] = WIIMOTE_BUTTON_HOME,
		[EGC_GAMEPAD_BUTTON_GUIDE] = WIIMOTE_BUTTON_HOME,
		[EGC_GAMEPAD_BUTTON_TOUCHPAD] = WIIMOTE_BUTTON_A,
	},
	.nunchuk_button_map = {
		[EGC_GAMEPAD_BUTTON_LEFT_SHOULDER] = NUNCHUK_BUTTON_C,
		[EGC_GAMEPAD_BUTTON_RIGHT_SHOULDER] = NUNCHUK_BUTTON_Z,
	},
	.nunchuk_analog_axis_map = {
		[EGC_GAMEPAD_AXIS_LEFTX] = BM_NUNCHUK_ANALOG_AXIS_X,
		[EGC_GAMEPAD_AXIS_LEFTY] = BM_NUNCHUK_ANALOG_AXIS_Y,
	},
	.classic_button_map = {
		[EGC_GAMEPAD_BUTTON_NORTH] = CLASSIC_CTRL_BUTTON_X,
		[EGC_GAMEPAD_BUTTON_EAST] = CLASSIC_CTRL_BUTTON_A,
		[EGC_GAMEPAD_BUTTON_SOUTH] = CLASSIC_CTRL_BUTTON_B,
		[EGC_GAMEPAD_BUTTON_WEST] = CLASSIC_CTRL_BUTTON_Y,
		[EGC_GAMEPAD_BUTTON_DPAD_UP] = CLASSIC_CTRL_BUTTON_UP,
		[EGC_GAMEPAD_BUTTON_DPAD_DOWN] = CLASSIC_CTRL_BUTTON_DOWN,
		[EGC_GAMEPAD_BUTTON_DPAD_LEFT] = CLASSIC_CTRL_BUTTON_LEFT,
		[EGC_GAMEPAD_BUTTON_DPAD_RIGHT] = CLASSIC_CTRL_BUTTON_RIGHT,
		[EGC_GAMEPAD_BUTTON_START] = CLASSIC_CTRL_BUTTON_PLUS,
		[EGC_GAMEPAD_BUTTON_BACK] = CLASSIC_CTRL_BUTTON_MINUS,
		[EGC_GAMEPAD_BUTTON_RIGHT_PADDLE1] = CLASSIC_CTRL_BUTTON_ZR,
		[EGC_GAMEPAD_BUTTON_LEFT_PADDLE1] = CLASSIC_CTRL_BUTTON_ZL,
		[EGC_GAMEPAD_BUTTON_RIGHT_SHOULDER] = CLASSIC_CTRL_BUTTON_FULL_R,
		[EGC_GAMEPAD_BUTTON_LEFT_SHOULDER] = CLASSIC_CTRL_BUTTON_FULL_L,
		[EGC_GAMEPAD_BUTTON_LEFT_STICK] = CLASSIC_CTRL_BUTTON_HOME,
		[EGC_GAMEPAD_BUTTON_GUIDE] = CLASSIC_CTRL_BUTTON_HOME,
		[EGC_GAMEPAD_BUTTON_TOUCHPAD] = CLASSIC_CTRL_BUTTON_A,
	},
	.classic_analog_axis_map = {
		[EGC_GAMEPAD_AXIS_LEFTX] = BM_CLASSIC_ANALOG_AXIS_LEFT_X,
		[EGC_GAMEPAD_AXIS_LEFTY] = BM_CLASSIC_ANALOG_AXIS_LEFT_Y,
		[EGC_GAMEPAD_AXIS_RIGHTX] = BM_CLASSIC_ANALOG_AXIS_RIGHT_X,
		[EGC_GAMEPAD_AXIS_RIGHTY] = BM_CLASSIC_ANALOG_AXIS_RIGHT_Y,
	},
};

static const u8 ir_analog_axis_map[EGC_GAMEPAD_AXIS_COUNT] = {
    [EGC_GAMEPAD_AXIS_RIGHTX] = BM_IR_AXIS_X,
    [EGC_GAMEPAD_AXIS_RIGHTY] = BM_IR_AXIS_Y,
};

static const enum bm_ir_emulation_mode_e ir_emu_modes[] = {
    BM_IR_EMULATION_MODE_DIRECT,
    BM_IR_EMULATION_MODE_RELATIVE_ANALOG_AXIS,
    BM_IR_EMULATION_MODE_ABSOLUTE_ANALOG_AXIS,
};

static struct input_device_t {
    egc_input_device_t *device;
    /* NULL if no assigned fake Wiimote */
    fake_wiimote_t *assigned_wiimote;
    u32 reconnect_delay;
    u32 switch_mapping_combo;
    u32 switch_ir_emu_mode_combo;
    enum bm_ir_emulation_mode_e ir_emu_mode;
    struct bm_ir_emulation_state_t ir_emu_state;
    bool switch_mapping;
    bool switch_ir_emu_mode;
    u8 extension;
    u8 ir_emu_mode_idx;
    /* Roll from the accelerometer, to rotate the IR dots: smoothed gravity
     * along the Wiimote's X and Z axes, and the last usable sin/cos (Q12) */
    s32 roll_x, roll_z;
    s16 roll_sin, roll_cos;
    bool save_combo_held;
    /* Shake button: ticks left of the shake (while held: SHAKE_MIN_TICKS at
     * least), and where in its cycle */
    u16 shake_ticks, shake_phase;
    /* The same for the Nunchuk's */
    u16 nunchuk_shake_ticks;
    /* A Wiimote held sideways (no extension) */
    bool sideways;
    bool layout_combo_held;
    /* R + the right stick's click: no pointer (off the screen) */
    bool pointer_hidden, pointer_combo_held;
    /* Ticks left being discoverable (see SYNC_WINDOW) */
    u16 sync_ticks;
    u16 save_feedback_ticks;
    /* The title the extension was last chosen for (see default_extension()) */
    u64 ext_title;
} input_devices[MAX_INPUT_DEVS];

/* The extension cycle (L2 + R2 + L3 + R3): Nunchuk, none, Classic Controller */
static u8 next_extension(u8 ext)
{
    return ext == WIIMOTE_EXT_NUNCHUK ? WIIMOTE_EXT_NONE
           : ext == WIIMOTE_EXT_NONE  ? WIIMOTE_EXT_CLASSIC
                                      : WIIMOTE_EXT_NUNCHUK;
}

/* The extension a title starts with: a Classic Controller for Virtual Console titles
 * (00010001, the first letter the console's: Ocarina of Time takes nothing else) and
 * Nintendont, a Nunchuk otherwise */
static u8 default_extension(u64 title)
{
    static const char vc[] = "FJNLMPQECX";

    /* GameCube games: Nintendont maps the Classic Controller to the pad */
    if (title == NINTENDONT_TITLE)
        return WIIMOTE_EXT_CLASSIC;
    if ((title >> 32) == 0x00010001)
        for (const char *c = vc; *c; c++)
            if ((u8)(title >> 24) == *c)
                return WIIMOTE_EXT_CLASSIC;
    return WIIMOTE_EXT_NUNCHUK;
}

static bool is_usb_ds4(const egc_input_device_t *device)
{
    return device->connection == EGC_CONNECTION_USB && device->desc &&
           device->desc->vendor_id == SONY_VID &&
           (device->desc->product_id == 0x05c4 || device->desc->product_id == 0x09cc);
}

/* A DS4 plugged in while connected over Bluetooth (charging, say) is both a USB
 * and a Bluetooth device. We can't tell whether a USB DS4 is the same
 * controller as a Bluetooth one, so while any Bluetooth DS4 is connected the USB
 * DS4s are left alone: no fake Wiimote of their own, which would make one
 * controller two players. */
static bool bt_device_present(void)
{
    for (int i = 0; i < ARRAY_SIZE(input_devices); i++)
        if (input_devices[i].device && input_devices[i].device->connection == EGC_CONNECTION_BT)
            return true;
    return false;
}

static bool is_ignored(const input_device_t *input_device)
{
    return is_usb_ds4(input_device->device) && bt_device_present();
}

/* EGC accelerometer units (EGC_ACCELEROMETER_RES_PER_G per g, signed) to the
 * Wiimote's 10-bit unsigned values, using the calibration its EEPROM reports */
static u16 accel_egc_to_wiimote(s32 v)
{
    int w = ACCEL_ZERO_G + (int)v * (ACCEL_ONE_G - ACCEL_ZERO_G) / EGC_ACCELEROMETER_RES_PER_G;
    if (w < 0)
        return 0;
    if (w > 0x3FF)
        return 0x3FF;
    return w;
}

static u32 isqrt(u32 v)
{
    u32 r = 0, bit = 1u << 30;

    while (bit > v)
        bit >>= 2;
    while (bit) {
        if (v >= r + bit) {
            v -= r + bit;
            r = (r >> 1) + bit;
        } else {
            r >>= 1;
        }
        bit >>= 2;
    }
    return r;
}

/* Turn the IR dots as a real Wiimote's camera would see them when the
 * controller is rolled, so the pointer turns with the controller. Gravity
 * along the Wiimote's X axis (positive to its left) and Z axis (up out of its
 * face) gives the roll; rolled clockwise as seen from behind, the camera's
 * picture turns anticlockwise around its centre. */
static void rotate_ir_dots(input_device_t *input_device, s32 acc_x, s32 acc_z,
                           struct ir_dot_t ir_dots[static IR_MAX_DOTS])
{
    s32 r;

    /* Smooth out the accelerometer's noise */
    input_device->roll_x += (acc_x - input_device->roll_x) / 4;
    input_device->roll_z += (acc_z - input_device->roll_z) / 4;

    /* Pointing almost straight up or down there is no roll to measure: keep
     * the last one */
    r = isqrt((u32)(input_device->roll_x * input_device->roll_x) +
              (u32)(input_device->roll_z * input_device->roll_z));
    if (r >= EGC_ACCELEROMETER_RES_PER_G / 3) {
        input_device->roll_sin = input_device->roll_x * 4096 / r;
        input_device->roll_cos = input_device->roll_z * 4096 / r;
    }

    for (int i = 0; i < 2; i++) {
        s32 dx, dy, x, y;

        if (ir_dots[i].y >= 1023)
            continue;
        dx = (s32)ir_dots[i].x - IR_CENTER_X;
        dy = (s32)ir_dots[i].y - IR_CENTER_Y;
        x = IR_CENTER_X + (dx * input_device->roll_cos - dy * input_device->roll_sin) / 4096;
        y = IR_CENTER_Y + (dx * input_device->roll_sin + dy * input_device->roll_cos) / 4096;
        /* Out of the camera's view */
        if (x < 0 || x > 1023 || y < 0 || y > 767) {
            ir_dots[i].x = 1023;
            ir_dots[i].y = 1023;
        } else {
            ir_dots[i].x = x;
            ir_dots[i].y = y;
        }
    }
}

/* The accelerometer in the Wiimote's axes: X to its left, Y forward (to the
 * screen) and Z up out of its face. Returns false if the device's axes are not
 * known to be those (the roll is then not used for the pointer). */
static bool get_wiimote_accel(const input_device_t *input_device, s32 acc[3])
{
    const egc_input_device_t *device = input_device->device;
    const egc_accelerometer_t *a = &device->state.gamepad.accelerometer[0];

    if (is_usb_ds4(device)) {
        /* EGC's USB DS4 driver gives the DS4's own axes (X to its right, Y up
         * out of its face, Z towards the player) with X negated: the same
         * conversion as bt_ds4.c's */
        acc[0] = a->x;
        acc[1] = -a->z;
        acc[2] = a->y;
        return true;
    }
    acc[0] = a->x;
    acc[1] = a->y;
    acc[2] = a->z;
    /* bt_ds4.c gives Wiimote axes */
    return device->connection == EGC_CONNECTION_BT;
}

/* The fake Wiimote's accelerometer while it's shaken by a button, in EGC's
 * units and the Wiimote's axes: a triangle wave on each axis around rest (flat
 * on its back: 1 g up) */
static void shake_accel(const input_device_t *input_device, bool shaking, s32 acc[3])
{
    s32 ph = input_device->shake_phase % SHAKE_PERIOD, half = SHAKE_PERIOD / 2;
    /* -half/2 .. +half/2, then back */
    s32 tri = (ph < half ? ph : SHAKE_PERIOD - ph) - half / 2;
    s32 v = shaking ? tri * SHAKE_AMPLITUDE / (half / 2) : 0;

    acc[0] = v;
    acc[1] = -v;
    acc[2] = EGC_ACCELEROMETER_RES_PER_G + v;
}

static inline bool has_button(egc_input_device_t *device, egc_gamepad_button_e button)
{
    return device->desc->available_buttons & BIT(button);
}

static input_device_t *input_device_from_egc(egc_input_device_t *device)
{
    for (int i = 0; i < ARRAY_SIZE(input_devices); i++)
        if (input_devices[i].device == device)
            return &input_devices[i];
    return NULL;
}

void input_devices_init(void)
{
    for (int i = 0; i < ARRAY_SIZE(input_devices); i++)
        input_devices[i].device = NULL;
}

bool input_device_add(egc_input_device_t *device)
{
    /* EGC's backend can run out of device descriptions */
    if (!device->desc) {
        dbglog(DL_INPUT_FULL, 1, device->connection, 0);
        return false;
    }

    /* Find a free input device slot */
    for (int i = 0; i < ARRAY_SIZE(input_devices); i++) {
        if (!input_devices[i].device) {
            input_devices[i].device = device;
            dbglog(DL_INPUT_ADD, i, device->connection, 0);
            /* No assigned fake Wiimote yet */
            input_devices[i].assigned_wiimote = NULL;
            input_devices[i].reconnect_delay = 0;
            /* A Bluetooth controller connects when its PS button is pressed:
             * that's a request to be found too */
            input_devices[i].sync_ticks = device->connection == EGC_CONNECTION_BT ? SYNC_WINDOW : 0;
            input_devices[i].extension = WIIMOTE_EXT_NUNCHUK;
            input_devices[i].ext_title = 0;
            /* An index into ir_emu_modes[]: start with the touchpad if there is one */
            input_devices[i].ir_emu_mode_idx = 0;
            if (device->desc->num_touch_points == 0)
                input_devices[i].ir_emu_mode_idx = 1;
            bm_ir_emulation_state_reset(&input_devices[i].ir_emu_state);
            /* Level until the accelerometer says otherwise */
            input_devices[i].roll_x = 0;
            input_devices[i].roll_z = EGC_ACCELEROMETER_RES_PER_G;
            input_devices[i].roll_sin = 0;
            input_devices[i].roll_cos = 4096;
            input_devices[i].save_combo_held = false;
            input_devices[i].save_feedback_ticks = 0;
            input_devices[i].shake_ticks = input_devices[i].shake_phase = 0;
            input_devices[i].nunchuk_shake_ticks = 0;
            input_devices[i].sideways = false;
            input_devices[i].layout_combo_held = false;
            input_devices[i].pointer_hidden = input_devices[i].pointer_combo_held = false;

            if (has_button(device, EGC_GAMEPAD_BUTTON_LEFT_STICK) &&
                has_button(device, EGC_GAMEPAD_BUTTON_RIGHT_STICK) &&
                has_button(device, EGC_GAMEPAD_BUTTON_LEFT_PADDLE1) &&
                has_button(device, EGC_GAMEPAD_BUTTON_RIGHT_PADDLE1)) {
                /* L2 + R2 + L3 + R3: hard to press by accident in a game */
                input_devices[i].switch_mapping_combo =
                    BIT(EGC_GAMEPAD_BUTTON_LEFT_STICK) | BIT(EGC_GAMEPAD_BUTTON_RIGHT_STICK) |
                    BIT(EGC_GAMEPAD_BUTTON_LEFT_PADDLE1) | BIT(EGC_GAMEPAD_BUTTON_RIGHT_PADDLE1);
            } else if (has_button(device, EGC_GAMEPAD_BUTTON_LEFT_STICK) &&
                       has_button(device, EGC_GAMEPAD_BUTTON_LEFT_SHOULDER)) {
                input_devices[i].switch_mapping_combo =
                    BIT(EGC_GAMEPAD_BUTTON_LEFT_STICK) | BIT(EGC_GAMEPAD_BUTTON_LEFT_SHOULDER);
            } else {
                /* TODO; figure out another combination */
                input_devices[i].switch_mapping_combo = 0;
            }

            if (has_button(device, EGC_GAMEPAD_BUTTON_RIGHT_STICK) &&
                has_button(device, EGC_GAMEPAD_BUTTON_RIGHT_SHOULDER)) {
                input_devices[i].switch_ir_emu_mode_combo =
                    BIT(EGC_GAMEPAD_BUTTON_RIGHT_STICK) | BIT(EGC_GAMEPAD_BUTTON_RIGHT_SHOULDER);
            } else {
                /* TODO; figure out another combination */
                input_devices[i].switch_ir_emu_mode_combo = 0;
            }
            /* (Its layouts are chosen with R and the D-pad instead) */
            if (device->desc->num_accelerometers == 0)
                input_devices[i].switch_mapping_combo =
                    input_devices[i].switch_ir_emu_mode_combo = 0;
            return true;
        }
    }

    dbglog(DL_INPUT_FULL, 0, device->connection, 0);
    return false;
}

void input_device_handle_added(egc_input_device_t *device, void *userdata)
{
    /* Nothing to undo for a USB device without a slot: it is just not used */
    input_device_add(device);
}

void input_device_handle_removed(egc_input_device_t *device, void *userdata)
{
    input_device_t *input_device = input_device_from_egc(device);
    if (!input_device)
        return;

    fake_wiimote_t *wiimote = input_device->assigned_wiimote;

    dbglog(DL_INPUT_REMOVE, input_device - input_devices, wiimote != NULL, 0);

    /* Check and disconnect if a fake wiimote is assigned to this input device */
    if (wiimote) {
        /* First unassign the input device so that disconnect() doesn't send USB requests */
        fake_wiimote_release_input_device(wiimote);
        fake_wiimote_disconnect(wiimote);
    }
    input_device->device = NULL;
}

/* The player LEDs the game set on its fake Wiimote; until it has, the fake
 * Wiimote's own number's (player 1 for fake Wiimote 0) */
static int player_leds(const fake_wiimote_t *wiimote)
{
    unsigned index = wiimote->bdaddr.b[5] - 0xD0u;

    if (wiimote->status.leds)
        return wiimote->status.leds;
    return index < 4 ? 1 << index : 0;
}

/* Share + Options saves the diagnostic log, on any controller and whether or
 * not it has a fake Wiimote */
static void check_save_combo(input_device_t *input_device)
{
    bool held = (input_device->device->state.gamepad.buttons & SAVE_COMBO) == SAVE_COMBO;

    if (held && !input_device->save_combo_held) {
        bool saved = dbglog_save(true) > 0;
        input_device_set_leds(input_device, saved ? SAVE_LEDS_OK : SAVE_LEDS_FAILED);
        input_device->save_feedback_ticks = SAVE_FEEDBACK;
    }
    input_device->save_combo_held = held;

    /* (A layout's buzz ends) */
    if (input_device->save_feedback_ticks == LAYOUT_FEEDBACK - LAYOUT_BUZZ)
        input_device_set_rumble(input_device, false);
    /* Then the player LEDs again */
    if (input_device->save_feedback_ticks && --input_device->save_feedback_ticks == 0 &&
        input_device->assigned_wiimote)
        input_device_set_leds(input_device, player_leds(input_device->assigned_wiimote));
}

void input_devices_tick(void)
{
    for (int i = 0; i < ARRAY_SIZE(input_devices); i++) {
        input_device_t *input_device = &input_devices[i];

        if (!input_device->device)
            continue;

        check_save_combo(input_device);

        input_device->shake_phase++;
        if (input_device->shake_ticks)
            input_device->shake_ticks--;
        if (input_device->nunchuk_shake_ticks)
            input_device->nunchuk_shake_ticks--;

        /* A Bluetooth DS4 connected: a USB DS4 gives up its fake Wiimote */
        if (input_device->assigned_wiimote && is_ignored(input_device)) {
            dbglog(DL_USB_IGNORED, i, 0, 0);
            fake_wiimote_disconnect(input_device->assigned_wiimote);
        }

        if (!input_device->assigned_wiimote) {
            u32 buttons = input_device->device->state.gamepad.buttons;
            if (input_device->reconnect_delay > 0)
                input_device->reconnect_delay--;
            if ((buttons & BIT(EGC_GAMEPAD_BUTTON_GUIDE)) ||
                (buttons & SYNC_BUTTONS) == SYNC_BUTTONS)
                input_device->sync_ticks = SYNC_WINDOW;
            else if (input_device->sync_ticks)
                input_device->sync_ticks--;
        }
    }
}

input_device_t *input_device_get_discoverable(void)
{
    input_device_t *found = NULL;

    /* The one that asked first */
    for (int i = 0; i < ARRAY_SIZE(input_devices); i++) {
        input_device_t *in = &input_devices[i];
        if (in->device && !in->assigned_wiimote && in->sync_ticks && !is_ignored(in) &&
            (!found || in->sync_ticks < found->sync_ticks))
            found = in;
    }

    return found;
}

input_device_t *input_device_get_unassigned(void)
{
    for (int i = 0; i < ARRAY_SIZE(input_devices); i++) {
        if (input_devices[i].device && !input_devices[i].assigned_wiimote &&
            input_devices[i].reconnect_delay == 0 && !is_ignored(&input_devices[i])) {
            return &input_devices[i];
        }
    }

    return NULL;
}

void input_device_assign_wiimote(input_device_t *input_device, fake_wiimote_t *wiimote)
{
    input_device->assigned_wiimote = wiimote;
    input_device->sync_ticks = 0;
}

void input_device_release_wiimote(input_device_t *input_device)
{
    input_device->assigned_wiimote = NULL;
    input_device->reconnect_delay = RECONNECT_DELAY;
    egc_input_device_suspend(input_device->device);
}

void input_device_host_disconnected(input_device_t *input_device)
{
    if (input_device->device->connection == EGC_CONNECTION_BT)
        bt_ds4_disconnect_device(input_device->device);
}

int input_device_resume(input_device_t *input_device)
{
    /* Connected with its extension already attached, as a Wiimote with one plugged in
     * would be: the title's default when the title has changed, else as last switched */
    u64 title = current_title_id();
    if (title && title != input_device->ext_title) {
        input_device->ext_title = title;
        input_device->extension = default_extension(title);
    }
    fake_wiimote_t *wiimote = input_device->assigned_wiimote;
    int ret;

    if (wiimote)
        fake_wiimote_set_extension(wiimote, input_device->extension);
    /* egc_input_device_resume() asks the USB backend for the device descriptor */
    if (input_device->device->connection == EGC_CONNECTION_BT)
        ret = bt_ds4_resume(input_device->device);
    else
        ret = egc_input_device_resume(input_device->device);
    if (wiimote)
        input_device_set_leds(input_device, player_leds(wiimote));
    return ret;
}

int input_device_suspend(input_device_t *input_device)
{
    return egc_input_device_suspend(input_device->device);
}

int input_device_set_leds(input_device_t *input_device, int leds)
{
    return egc_input_device_set_leds(input_device->device, leds);
}

int input_device_set_rumble(input_device_t *input_device, bool rumble_on)
{
    return egc_input_device_set_rumble(input_device->device,
                                       rumble_on ? EGC_RUMBLE_MAX : EGC_RUMBLE_OFF);
}

void input_device_set_speaker(input_device_t *input_device, bool on)
{
    if (input_device->device->connection == EGC_CONNECTION_BT)
        bt_ds4_speaker_enable(input_device->device, on);
}

void input_device_speaker_data(input_device_t *input_device, const s16 *samples, int n, u32 rate)
{
    if (input_device->device->connection == EGC_CONNECTION_BT)
        bt_ds4_speaker_data(input_device->device, samples, n, rate);
}

bool input_device_report_input(input_device_t *input_device)
{
    const egc_input_state_t *input = &input_device->device->state;
    fake_wiimote_t *wiimote = input_device->assigned_wiimote;
    u32 buttons = input->gamepad.buttons;
    u16 wiimote_buttons = 0;
    const bool plain = input_device->device->desc->num_accelerometers == 0;
    u16 nunchuk_acc[3] = { 0, 0, 0 };
    /* R held and the right stick moved: it tilts the fake Wiimote instead of
     * pointing with it (and R doesn't shake) */
    s16 tilt_x = 0, tilt_y = 0;
    bool tilting = false;
    union wiimote_extension_data_t extension_data;
    struct ir_dot_t ir_dots[IR_MAX_DOTS];
    enum bm_ir_emulation_mode_e ir_emu_mode;
    s32 acc[3];
    bool acc_in_wiimote_axes = false;
    /* A controller with a touchpad points with it alone, but with the Classic
     * Controller's layout (where R3 + R1 can still switch to the stick) */
    bool touch_only = input_device->device->desc->num_touch_points > 0 &&
                      input_device->extension != WIIMOTE_EXT_CLASSIC;

    /* (A controller without these combos has them as 0: no buttons at all
     * would match that) */
    if (input_device->switch_mapping_combo &&
        bm_check_switch_mapping(input->gamepad.buttons, &input_device->switch_mapping,
                                input_device->switch_mapping_combo)) {
        input_device->extension = next_extension(input_device->extension);
        fake_wiimote_set_extension(wiimote, input_device->extension);
        return false;
    } else if (!touch_only && input_device->switch_ir_emu_mode_combo &&
               bm_check_switch_mapping(input->gamepad.buttons, &input_device->switch_ir_emu_mode,
                                       input_device->switch_ir_emu_mode_combo)) {
        input_device->ir_emu_mode_idx =
            (input_device->ir_emu_mode_idx + 1) % ARRAY_SIZE(ir_emu_modes);
        /* Direct mode is only supported if we have a touchpad */
        if (ir_emu_modes[input_device->ir_emu_mode_idx] == BM_IR_EMULATION_MODE_DIRECT &&
            input_device->device->desc->num_touch_points == 0) {
            input_device->ir_emu_mode_idx =
                (input_device->ir_emu_mode_idx + 1) % ARRAY_SIZE(ir_emu_modes);
        }
        bm_ir_emulation_state_reset(&input_device->ir_emu_state);
    }

    /* The buttons of a combo held to switch modes aren't pressed for the game
     * (L3 would press HOME too, for as long as they're held) */
    if (input_device->switch_mapping_combo &&
        (buttons & input_device->switch_mapping_combo) == input_device->switch_mapping_combo)
        buttons &= ~input_device->switch_mapping_combo;
    if (!touch_only && input_device->switch_ir_emu_mode_combo &&
        (buttons & input_device->switch_ir_emu_mode_combo) ==
            input_device->switch_ir_emu_mode_combo)
        buttons &= ~input_device->switch_ir_emu_mode_combo;
    /* L3 is HOME only on controllers without a HOME (PS) button of their own */
    if (has_button(input_device->device, EGC_GAMEPAD_BUTTON_GUIDE) && !plain)
        buttons &= ~BIT(EGC_GAMEPAD_BUTTON_LEFT_STICK);

    /* A controller without a motion sensor (see SHAKE_MIN_TICKS above) */
    if (plain) {
        const u32 dpad = BIT(EGC_GAMEPAD_BUTTON_DPAD_UP) | BIT(EGC_GAMEPAD_BUTTON_DPAD_DOWN) |
                         BIT(EGC_GAMEPAD_BUTTON_DPAD_LEFT) | BIT(EGC_GAMEPAD_BUTTON_DPAD_RIGHT);
        const u32 a_b = BIT(EGC_GAMEPAD_BUTTON_SOUTH) | BIT(EGC_GAMEPAD_BUTTON_EAST);

        /* The left stick's click and the D-pad's up or down: the pointer's
         * middle a step up or down, a buzz each (for finding a game's) */
        if ((buttons & BIT(EGC_GAMEPAD_BUTTON_LEFT_STICK)) && (buttons & dpad) &&
            input_device->extension == WIIMOTE_EXT_NUNCHUK) {
            if (!input_device->layout_combo_held) {
                input_device->layout_combo_held = true;
                bm_ir_trim_y((buttons & BIT(EGC_GAMEPAD_BUTTON_DPAD_DOWN)) ? 1
                             : (buttons & BIT(EGC_GAMEPAD_BUTTON_DPAD_UP)) ? -1 : 0);
                input_device_set_rumble(input_device, true);
                input_device->save_feedback_ticks = LAYOUT_FEEDBACK;
            }
            buttons &= ~dpad;
        } else
        /* R and the D-pad: the layout. Or the right stick's click and the
         * D-pad: the only way out of the Classic Controller's, whose R and
         * D-pad are a game's to use together */
        if ((buttons & (BIT(EGC_GAMEPAD_BUTTON_RIGHT_STICK) |
                        (input_device->extension == WIIMOTE_EXT_CLASSIC
                             ? 0
                             : BIT(EGC_GAMEPAD_BUTTON_RIGHT_SHOULDER)))) &&
            (buttons & dpad)) {
            if (!input_device->layout_combo_held) {
                u8 ext = WIIMOTE_EXT_NUNCHUK, leds;

                input_device->layout_combo_held = true;
                input_device->sideways = false;
                /* (No pointer with the Classic Controller, unless asked for) */
                input_device->pointer_hidden = false;
                if (buttons & BIT(EGC_GAMEPAD_BUTTON_DPAD_LEFT)) {
                    ext = WIIMOTE_EXT_NONE;
                    input_device->sideways = true;
                    leds = 0x3;
                } else if (buttons & BIT(EGC_GAMEPAD_BUTTON_DPAD_RIGHT)) {
                    ext = WIIMOTE_EXT_CLASSIC;
                    input_device->pointer_hidden = true;
                    leds = 0xC;
                } else {
                    bool up = (buttons & BIT(EGC_GAMEPAD_BUTTON_DPAD_UP)) != 0;
                    input_device->ir_emu_mode_idx = up ? IR_IDX_ABSOLUTE : IR_IDX_RELATIVE;
                    bm_ir_emulation_state_reset(&input_device->ir_emu_state);
                    leds = up ? 0x6 : 0x9;
                }
                /* (In the log: which, and the buttons down then) */
                dbglog(DL_PRO, leds, 8, buttons);
                input_device_set_leds(input_device, leds);
                input_device_set_rumble(input_device, true);
                input_device->save_feedback_ticks = LAYOUT_FEEDBACK;
                if (ext != input_device->extension) {
                    input_device->extension = ext;
                    fake_wiimote_set_extension(wiimote, ext);
                    return false;
                }
            }
            buttons &= ~dpad;
        } else if (!(buttons & dpad)) {
            input_device->layout_combo_held = false;
        }

        /* R and the right stick's click: the pointer hidden, or back (a buzz) */
        {
            const u32 combo = BIT(EGC_GAMEPAD_BUTTON_RIGHT_SHOULDER) | BIT(EGC_GAMEPAD_BUTTON_RIGHT_STICK);
            bool held = (buttons & combo) == combo;
            if (held && !input_device->pointer_combo_held) {
                input_device->pointer_hidden = !input_device->pointer_hidden;
                input_device_set_rumble(input_device, true);
                input_device->save_feedback_ticks = LAYOUT_FEEDBACK;
            }
            input_device->pointer_combo_held = held;
        }

        if (input_device->extension != WIIMOTE_EXT_CLASSIC) {
            if (buttons & BIT(EGC_GAMEPAD_BUTTON_RIGHT_SHOULDER)) {
                tilt_x = input->gamepad.axes[EGC_GAMEPAD_AXIS_RIGHTX];
                tilt_y = input->gamepad.axes[EGC_GAMEPAD_AXIS_RIGHTY];
                tilting = tilt_x > TILT_DEAD_ZONE || tilt_x < -TILT_DEAD_ZONE ||
                          tilt_y > TILT_DEAD_ZONE || tilt_y < -TILT_DEAD_ZONE;
            }
            if (tilting)
                input_device->shake_ticks = 0;
            else if (buttons & (BIT(EGC_GAMEPAD_BUTTON_RIGHT_SHOULDER) | BIT(EGC_GAMEPAD_BUTTON_RIGHT_STICK)))
                input_device->shake_ticks = MAX2(input_device->shake_ticks, SHAKE_MIN_TICKS);
            if (buttons & BIT(EGC_GAMEPAD_BUTTON_LEFT_STICK))
                input_device->nunchuk_shake_ticks =
                    MAX2(input_device->nunchuk_shake_ticks, SHAKE_MIN_TICKS);
            if (buttons & BIT(EGC_GAMEPAD_BUTTON_RIGHT_PADDLE1))
                wiimote_buttons |= WIIMOTE_BUTTON_B;
            if (buttons & BIT(EGC_GAMEPAD_BUTTON_WEST))
                wiimote_buttons |= WIIMOTE_BUTTON_ONE;
            if (buttons & BIT(EGC_GAMEPAD_BUTTON_NORTH))
                wiimote_buttons |= WIIMOTE_BUTTON_TWO;
            buttons &= ~(BIT(EGC_GAMEPAD_BUTTON_RIGHT_SHOULDER) | BIT(EGC_GAMEPAD_BUTTON_RIGHT_STICK) |
                         BIT(EGC_GAMEPAD_BUTTON_LEFT_STICK) | BIT(EGC_GAMEPAD_BUTTON_WEST) |
                         BIT(EGC_GAMEPAD_BUTTON_NORTH));
            /* (The Nunchuk's Z is the table's R) */
            if (buttons & BIT(EGC_GAMEPAD_BUTTON_LEFT_PADDLE1))
                buttons |= BIT(EGC_GAMEPAD_BUTTON_RIGHT_SHOULDER);
            /* A and B by their names, not their places: this controller's A is
             * the one on the right */
            if ((buttons & a_b) && (buttons & a_b) != a_b)
                buttons ^= a_b;
            if (input_device->sideways) {
                u32 held = buttons & dpad;
                s16 x = input->gamepad.axes[EGC_GAMEPAD_AXIS_LEFTX];
                s16 y = input->gamepad.axes[EGC_GAMEPAD_AXIS_LEFTY];

                /* B is 1 and A is 2 (the table's EAST and SOUTH now), as they
                 * lie on a Wiimote held sideways: 2 the one further right. ZL
                 * the trigger */
                if (buttons & BIT(EGC_GAMEPAD_BUTTON_EAST))
                    wiimote_buttons |= WIIMOTE_BUTTON_ONE;
                if (buttons & BIT(EGC_GAMEPAD_BUTTON_SOUTH))
                    wiimote_buttons |= WIIMOTE_BUTTON_TWO;
                if (buttons & BIT(EGC_GAMEPAD_BUTTON_LEFT_PADDLE1))
                    wiimote_buttons |= WIIMOTE_BUTTON_B;
                if (buttons & BIT(EGC_GAMEPAD_BUTTON_LEFT_SHOULDER))
                    wiimote_buttons |= WIIMOTE_BUTTON_A;
                buttons &= ~(a_b | dpad);
                /* Its D-pad under the left thumb: up is the Wiimote's right */
                if ((held & BIT(EGC_GAMEPAD_BUTTON_DPAD_UP)) || y > STICK_AS_DPAD)
                    wiimote_buttons |= WIIMOTE_BUTTON_RIGHT;
                if ((held & BIT(EGC_GAMEPAD_BUTTON_DPAD_DOWN)) || y < -STICK_AS_DPAD)
                    wiimote_buttons |= WIIMOTE_BUTTON_LEFT;
                if ((held & BIT(EGC_GAMEPAD_BUTTON_DPAD_LEFT)) || x < -STICK_AS_DPAD)
                    wiimote_buttons |= WIIMOTE_BUTTON_UP;
                if ((held & BIT(EGC_GAMEPAD_BUTTON_DPAD_RIGHT)) || x > STICK_AS_DPAD)
                    wiimote_buttons |= WIIMOTE_BUTTON_DOWN;
            }
        } else {
            /* (Not HOME: it has one) */
            buttons &= ~BIT(EGC_GAMEPAD_BUTTON_LEFT_STICK);
        }
    }

    if (input_device->extension != WIIMOTE_EXT_CLASSIC) {
        u16 mapped = 0;
        bm_map_wiimote(EGC_GAMEPAD_BUTTON_COUNT, buttons, input_mappings.wiimote_button_map,
                       &mapped);
        wiimote_buttons |= mapped;
    }

    if (plain && input_device->extension != WIIMOTE_EXT_CLASSIC) {
        shake_accel(input_device, input_device->nunchuk_shake_ticks != 0, acc);
        for (int i = 0; i < 3; i++)
            nunchuk_acc[i] = accel_egc_to_wiimote(acc[i]);
        shake_accel(input_device, input_device->shake_ticks != 0, acc);
        if (tilting) {
            /* Gravity along the Wiimote's axes: the stick to the right rolls
             * it to the right, up lifts its nose; held sideways, the stick to
             * the right dips its right-hand end */
            s32 g = EGC_ACCELEROMETER_RES_PER_G;
            s32 a = tilt_x * g / 32768, b = tilt_y * g / 32768, rest, z = 0;
            if (input_device->sideways) {
                s32 t = a;
                a = b;
                b = t;
            }
            rest = g * g - a * a - b * b;
            while (rest > 0 && (z + 1) * (z + 1) <= rest)
                z++;
            acc[0] = a;
            acc[1] = b;
            acc[2] = z;
        }
        fake_wiimote_report_accelerometer(wiimote, accel_egc_to_wiimote(acc[0]),
                                          accel_egc_to_wiimote(acc[1]),
                                          accel_egc_to_wiimote(acc[2]));
    }

    if (input_device->device->desc->num_accelerometers > 0) {
        acc_in_wiimote_axes = get_wiimote_accel(input_device, acc);
        fake_wiimote_report_accelerometer(wiimote, accel_egc_to_wiimote(acc[0]),
                                          accel_egc_to_wiimote(acc[1]),
                                          accel_egc_to_wiimote(acc[2]));
    }

    ir_emu_mode = touch_only ? BM_IR_EMULATION_MODE_DIRECT
                             : ir_emu_modes[input_device->ir_emu_mode_idx];
    if (input_device->pointer_hidden)
        ir_emu_mode = BM_IR_EMULATION_MODE_NONE;
    if (ir_emu_mode == BM_IR_EMULATION_MODE_NONE) {
        bm_ir_dots_set_out_of_screen(ir_dots);
    } else {
        if (ir_emu_mode == BM_IR_EMULATION_MODE_DIRECT) {
            bm_map_ir_direct(input->gamepad.touch_points[0].x, input->gamepad.touch_points[0].y,
                             ir_dots);
        } else {
            /* (The pointer keeps still while the stick tilts) */
            static const s16 still[EGC_GAMEPAD_AXIS_COUNT];
            bm_map_ir_analog_axis(ir_emu_mode, &input_device->ir_emu_state, EGC_GAMEPAD_AXIS_COUNT,
                                  tilting ? still : input->gamepad.axes, ir_analog_axis_map,
                                  ir_dots);
        }
        /* Only if we know which way the axes point */
        if (acc_in_wiimote_axes)
            rotate_ir_dots(input_device, acc[0], acc[2], ir_dots);
    }

    fake_wiimote_report_ir_dots(wiimote, ir_dots);

    if (input_device->extension == WIIMOTE_EXT_NONE) {
        fake_wiimote_report_input(wiimote, wiimote_buttons);
    } else if (input_device->extension == WIIMOTE_EXT_NUNCHUK) {
        bm_map_nunchuk(EGC_GAMEPAD_BUTTON_COUNT, buttons, EGC_GAMEPAD_AXIS_COUNT,
                       input->gamepad.axes, nunchuk_acc[0], nunchuk_acc[1], nunchuk_acc[2],
                       input_mappings.nunchuk_button_map,
                       input_mappings.nunchuk_analog_axis_map, &extension_data.nunchuk);
        fake_wiimote_report_input_ext(wiimote, wiimote_buttons, &extension_data,
                                      sizeof(extension_data.nunchuk));
    } else if (input_device->extension == WIIMOTE_EXT_CLASSIC) {
        bm_map_classic(EGC_GAMEPAD_BUTTON_COUNT, buttons, EGC_GAMEPAD_AXIS_COUNT,
                       input->gamepad.axes, input_mappings.classic_button_map,
                       input_mappings.classic_analog_axis_map, &extension_data.classic);
        fake_wiimote_report_input_ext(wiimote, wiimote_buttons, &extension_data,
                                      sizeof(extension_data.classic));
    }
    return true;
}
