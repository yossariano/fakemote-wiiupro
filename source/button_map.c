#include "button_map.h"
#include "egc.h"
#include "internals.h"

static bool s_sensor_bar_position_top = false;
/* The pointer's middle moved down (up, negative) by hand, in the camera's
 * units: for finding where a game's middle is (bm_ir_trim_y()) */
#define IR_TRIM_STEP 8
static s16 s_ir_trim_y;

static inline u8 s16_to_u8(s16 value)
{
    return 0x80 + (value >> 8);
}

void bm_map_wiimote(
    /* Inputs */
    int num_buttons, u32 buttons,
    /* Mapping tables */
    const u16 *wiimote_button_map,
    /* Outputs */
    u16 *wiimote_buttons)
{
    for (int i = 0; i < num_buttons; i++) {
        if (buttons & 1)
            *wiimote_buttons |= wiimote_button_map[i];
        buttons >>= 1;
    }
}

void bm_map_nunchuk(
    /* Inputs */
    int num_buttons, u32 buttons, int num_analog_axis, const s16 *analog_axis, u16 ax, u16 ay,
    u16 az,
    /* Mapping tables */
    const u8 *nunchuk_button_map, const u8 *nunchuk_analog_axis_map,
    /* Outputs */
    struct wiimote_extension_data_format_nunchuk_t *nunchuk)
{
    u8 nunchuk_buttons = 0;
    u8 nunchuk_analog_axis[BM_NUNCHUK_ANALOG_AXIS__NUM] = { 0 };

    for (int i = 0; i < num_buttons; i++) {
        if (buttons & 1)
            nunchuk_buttons |= nunchuk_button_map[i];
        buttons >>= 1;
    }

    for (int i = 0; i < num_analog_axis; i++) {
        if (nunchuk_analog_axis_map[i])
            nunchuk_analog_axis[nunchuk_analog_axis_map[i] - 1] = s16_to_u8(analog_axis[i]);
    }

    bm_nunchuk_format(nunchuk, nunchuk_buttons, nunchuk_analog_axis, ax, ay, az);
}

void bm_map_classic(
    /* Inputs */
    int num_buttons, u32 buttons, int num_analog_axis, const s16 *analog_axis,
    /* Mapping tables */
    const u16 *classic_button_map, const u8 *classic_analog_axis_map,
    /* Outputs */
    struct wiimote_extension_data_format_classic_t *classic)
{
    u16 classic_buttons = 0;
    u8 classic_analog_axis[BM_CLASSIC_ANALOG_AXIS__NUM] = { 0 };

    for (int i = 0; i < num_buttons; i++) {
        if (buttons & 1)
            classic_buttons |= classic_button_map[i];
        buttons >>= 1;
    }

    for (int i = 0; i < num_analog_axis; i++) {
        if (classic_analog_axis_map[i])
            classic_analog_axis[classic_analog_axis_map[i] - 1] = s16_to_u8(analog_axis[i]);
    }

    bm_classic_format(classic, classic_buttons, classic_analog_axis);
}

static inline void map_ir_dot(struct ir_dot_t ir_dots[static IR_MAX_DOTS],
                              const struct ir_dot_t *dot)
{
    s16 vert_offset = s_sensor_bar_position_top ? IR_VERTICAL_OFFSET : -IR_VERTICAL_OFFSET;

    ir_dots[0].x = (IR_DOT_CENTER_MIN_X + (IR_DOT_CENTER_MAX_X - dot->x)) - IR_HORIZONTAL_OFFSET;
    ir_dots[0].y = dot->y + vert_offset;
    ir_dots[1].x = (IR_DOT_CENTER_MIN_X + (IR_DOT_CENTER_MAX_X - dot->x)) + IR_HORIZONTAL_OFFSET;
    ir_dots[1].y = dot->y + vert_offset;
}

/* The touchpad's range (bm_map_ir_direct()): mirrored by map_ir_dot() about
 * the same centre as IR_DOT_CENTER_MIN_X..MAX_X (their sum is 1023) */
#define IR_DIRECT_MIN_X IR_HORIZONTAL_OFFSET
#define IR_DIRECT_MAX_X (1023 - IR_HORIZONTAL_OFFSET)
#define IR_DIRECT_MIN_Y IR_VERTICAL_OFFSET
#define IR_DIRECT_MAX_Y (767 - IR_VERTICAL_OFFSET)
_Static_assert(IR_DIRECT_MIN_X + IR_DIRECT_MAX_X == IR_DOT_CENTER_MIN_X + IR_DOT_CENTER_MAX_X,
               "the touchpad is mirrored about the camera's centre");

void bm_map_ir_direct(
    /* Inputs */
    s16 x, s16 y,
    /* Outputs */
    struct ir_dot_t ir_dots[static IR_MAX_DOTS])
{
    struct ir_dot_t dot;

    if (x < 0) {
        bm_ir_dots_set_out_of_screen(ir_dots);
        return;
    }

    /* No margins: the whole touchpad covers as much of the camera's view as
     * the two dots allow, both still in view (the pair's centre at least
     * IR_HORIZONTAL_OFFSET from the sides, and IR_VERTICAL_OFFSET from the top
     * and bottom, as map_ir_dot() moves them that much up or down for the
     * sensor bar's position). The touchpad's centre stays the camera's. */
    dot.x =
        IR_DIRECT_MIN_X + ((int)x * (IR_DIRECT_MAX_X - IR_DIRECT_MIN_X)) / EGC_GAMEPAD_TOUCH_RES;
    dot.y =
        IR_DIRECT_MIN_Y + ((int)y * (IR_DIRECT_MAX_Y - IR_DIRECT_MIN_Y)) / EGC_GAMEPAD_TOUCH_RES;
    map_ir_dot(ir_dots, &dot);
}

/* For the analog axis IR modes: axes are -32768..32767 */
#define IR_ANALOG_DEAD_ZONE 4096
#define IR_RELATIVE_DIVISOR 4096
/* The screen's half width and height about its middle, in the camera's units,
 * and where its middle is: the camera's own, whatever the sensor bar's place
 * (IR_VERTICAL_OFFSET isn't applied). Measured on a console in Metroid Prime
 * Trilogy with bm_ir_trim_y(): the view at rest with the dots' middle at 387,
 * and four fifths of the screen's height reached with a half height of 214. */
#define IR_ANALOG_HALF_X   ((IR_DOT_CENTER_MAX_X - IR_DOT_CENTER_MIN_X) / 2)
#define IR_ANALOG_HALF_Y   268
#define IR_ANALOG_MIDDLE_Y 387

void bm_map_ir_analog_axis(
    /* Inputs */
    enum bm_ir_emulation_mode_e mode, struct bm_ir_emulation_state_t *state, int num_analog_axis,
    const s16 *analog_axis, const u8 *ir_analog_axis_map,
    /* Outputs */
    struct ir_dot_t ir_dots[static IR_MAX_DOTS])
{

    for (int i = 0; i < num_analog_axis; i++) {
        if (ir_analog_axis_map[i]) {
            int val = analog_axis[i];
            bool x = ir_analog_axis_map[i] == BM_IR_AXIS_X;

            /* Ignore a resting stick that doesn't quite centre */
            if (val > -IR_ANALOG_DEAD_ZONE && val < IR_ANALOG_DEAD_ZONE)
                val = 0;

            if (mode == BM_IR_EMULATION_MODE_RELATIVE_ANALOG_AXIS) {
                /* Pushed fully, about half a second to cross the screen */
                /* (position is unsigned: don't let it wrap below 0) */
                int pos = state->position[ir_analog_axis_map[i] - 1] + val / IR_RELATIVE_DIVISOR;
                state->position[ir_analog_axis_map[i] - 1] = pos < 0 ? 0 : pos;
            } else if (mode == BM_IR_EMULATION_MODE_ABSOLUTE_ANALOG_AXIS) {
                /* The stick's range covers the screen */
                int half = x ? IR_ANALOG_HALF_X : IR_ANALOG_HALF_Y;
                u16 center = x ? IR_CENTER_X : IR_CENTER_Y;
                state->position[ir_analog_axis_map[i] - 1] = center + val * half / 32768;
            }
        }
    }

    /* The pointer's range is the screen's and no more (it would be lost past
     * the edge) */
    for (int i = 0; i < 2; i++) {
        int half = i ? IR_ANALOG_HALF_Y : IR_ANALOG_HALF_X;
        int center = i ? IR_CENTER_Y : IR_CENTER_X;
        if (state->position[i] < center - half)
            state->position[i] = center - half;
        else if (state->position[i] > center + half)
            state->position[i] = center + half;
    }

    /* (Not map_ir_dot(): see IR_ANALOG_MIDDLE_Y) */
    {
        int x = IR_DOT_CENTER_MIN_X + IR_DOT_CENTER_MAX_X - state->position[BM_IR_AXIS_X - 1];
        int y = IR_ANALOG_MIDDLE_Y + IR_CENTER_Y - state->position[BM_IR_AXIS_Y - 1] + s_ir_trim_y;
        ir_dots[0].x = x - IR_HORIZONTAL_OFFSET;
        ir_dots[1].x = x + IR_HORIZONTAL_OFFSET;
        ir_dots[0].y = ir_dots[1].y = y < 0 ? 0 : y > 767 ? 767 : y;
    }
}

void bm_ir_trim_y(int steps)
{
    s_ir_trim_y += steps * IR_TRIM_STEP;
}

void bm_set_sensor_bar_position_top(bool on_top)
{
    s_sensor_bar_position_top = on_top;
}
