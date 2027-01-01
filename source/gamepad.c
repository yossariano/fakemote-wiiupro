#ifdef FAKEMOTE_STATIC_HOOKS
#include <string.h>

#include "bt_ds4.h"
#include "dbglog.h"
#include "driver_api.h"
#include "gamepad.h"
#include "input_device.h"
#include "slots.h"
#include "utils.h"

/* The Wii U GamePad. In a Wii VC title: the Wii U sends its input only to a title started with
 * the GamePad as its controller. The title's IOS then reads it over I2C (OH1, every 5 ms), and
 * leaves the bytes in its own memory, which is ours to read too (as FIX94's libwiidrc does from
 * the PPC). These lie at the same distance from OH1's queue in the known IOSes, r569, r570
 * and r590.
 * In plain Wii mode this module reads it (gamepad_bus.c), the same bytes.
 * The bytes: 0 and 1 a count, but 1's 0x80: shut down (OH1 does); 2, 3 buttons; 4 to 7 left X,
 * Y, right X, Y (0x80: the middle; up and right the larger); 8 the sticks' clicks, the battery */
#define BYTES(queue)     ((const volatile u8 *)((queue) - 0x1040))
/* Who hears of each read: a function's address. 0: OH1 doesn't read at all */
#define LISTENER(queue)  (*(void (*volatile *)(int))((queue) + 0x24))
/* Set when a controller is in use: OH1 turns the console off after a while without */
#define IN_USE(queue)    (*(volatile u8 *)((queue) + 0x252C))

#define STICK_RANGE   72
#define STICK_OFF_MAX 20 /* more off the middle at first: it's held */
#define STICK_MOVED   (32767 / 4)
/* A title that hangs up on it may do so each time: not back at once */
#define PAUSE_TICKS   (2 * 200)
/* No other count for that long (1 s): switched off or out of reach, and nothing's held */
#define SILENT_TICKS  200

static struct {
    bool taken, added, calibrated;
    s8 center[4];
    bool is_lent;
    u8 lent[6]; /* a paired Wii Remote's address */
    u16 pause; /* the title hung up on it: ticks till it may be back */
    egc_input_device_t pad;
} g;
static const egc_device_driver_t no_driver;

static void listener(int result)
{
    (void)result;
}

/* OH1's word for it: it plays the GamePad as a Classic Controller of its own, and keeps all
 * others out. Each known version's code has that word's address in a place of its own, which
 * tells them apart. NULL: another version, where nothing is ours to change */
static volatile u32 *connected(uintptr_t queue)
{
    static const struct { u16 before, word; } versions[] = {
        { 0x69BC, 0x2730 }, /* svn r569 */
        { 0x6A08, 0x272C }, /* r570 */
        { 0x5920, 0x272C }, /* r590 */
    };

    for (int i = 0; i < ARRAY_SIZE(versions); i++)
        if (*(const volatile u32 *)(queue - versions[i].before) == (u32)(queue + versions[i].word))
            return (volatile u32 *)(queue + versions[i].word);
    return NULL;
}

/* OH1 says so to itself in two words, right before it first waits for a message (this is
 * called there). Taken back, it goes on as if a Wii Remote had been chosen, but the GamePad
 * is live, and read */
void gamepad_take(uintptr_t queue)
{
    volatile u32 *word = connected(queue);

    /* (Nintendont doesn't know this word in r569, and counts the GamePad in: its own support) */
    if (gamepad_alone() && word == (volatile u32 *)(queue + 0x2730))
        return;
    if (word && *word && !slots.gamepad_off) {
        LISTENER(queue) = listener;
        *word = 0;
        g.taken = true;
    }
}

/* Is it in use? */
static bool update(const u8 *b)
{
    /* Bits 15 to 0 of bytes 2 and 3, then of byte 8 bits 7 and 6 */
    static const u8 buttons[18] = {
        EGC_GAMEPAD_BUTTON_EAST,          EGC_GAMEPAD_BUTTON_SOUTH,          /* A, B */
        EGC_GAMEPAD_BUTTON_NORTH,         EGC_GAMEPAD_BUTTON_WEST,           /* X, Y */
        EGC_GAMEPAD_BUTTON_DPAD_LEFT,     EGC_GAMEPAD_BUTTON_DPAD_RIGHT,
        EGC_GAMEPAD_BUTTON_DPAD_UP,       EGC_GAMEPAD_BUTTON_DPAD_DOWN,
        EGC_GAMEPAD_BUTTON_LEFT_PADDLE1,  EGC_GAMEPAD_BUTTON_RIGHT_PADDLE1,  /* ZL, ZR */
        EGC_GAMEPAD_BUTTON_LEFT_SHOULDER, EGC_GAMEPAD_BUTTON_RIGHT_SHOULDER, /* L, R */
        EGC_GAMEPAD_BUTTON_START,         EGC_GAMEPAD_BUTTON_BACK,           /* +, - */
        EGC_GAMEPAD_BUTTON_GUIDE,         0xFF,                              /* HOME, SYNC */
        EGC_GAMEPAD_BUTTON_LEFT_STICK,    EGC_GAMEPAD_BUTTON_RIGHT_STICK,
    };
    static const u8 axes[4] = { EGC_GAMEPAD_AXIS_LEFTX, EGC_GAMEPAD_AXIS_LEFTY,
                                EGC_GAMEPAD_AXIS_RIGHTX, EGC_GAMEPAD_AXIS_RIGHTY };
    const u32 bits = (u32)b[2] << 24 | (u32)b[3] << 16 | (b[8] & 0xC0) << 8;
    const u32 before = g.pad.state.gamepad.buttons;
    u32 now = 0;
    bool moved = false;

    for (int i = 0; i < ARRAY_SIZE(buttons); i++)
        if (buttons[i] != 0xFF && (bits & (0x80000000u >> i)))
            now |= BIT(buttons[i]);
    for (int i = 0; i < 4; i++) {
        int v = b[4 + i] - 0x80;

        if (!g.calibrated)
            g.center[i] = v < -STICK_OFF_MAX || v > STICK_OFF_MAX ? 0 : v;
        v = (v - g.center[i]) * 32767 / STICK_RANGE;
        v = v > 32767 ? 32767 : v < -32767 ? -32767 : v;
        moved |= v > STICK_MOVED || v < -STICK_MOVED;
        g.pad.state.gamepad.axes[axes[i]] = v;
    }
    g.calibrated = true;
    g.pad.state.gamepad.buttons = now;

    if (g.pause) {
        if (g.added)
            input_device_handle_removed(&g.pad, NULL);
        g.added = false;
        g.pause--;
    }
    /* A player from its first press on: who has the Pro Controller alone in hand is player 1 */
    if (!g.added && !g.pause && (now & ~before)) {
        g.pad.desc = &bt_ds4_pro_description;
        g.pad.connection = EGC_CONNECTION_BT; /* (as one: it's found when it asks) */
        g.pad.driver = &no_driver;
        g.pad.state.gamepad.touch_points[0].x = g.pad.state.gamepad.touch_points[1].x = -1;
        g.added = input_device_add(&g.pad);
        dbglog(DL_GAMEPAD, 0x21, g.added, g.is_lent);
    }
    return now || moved;
}

void gamepad_tick(uintptr_t queue)
{
    u8 b[9];

    for (int i = 0; i < ARRAY_SIZE(b); i++)
        b[i] = BYTES(queue)[i];
    /* (Till the first read the count is 0) */
    if (g.taken && (g.calibrated || b[0] || b[1]) && update(b))
        IN_USE(queue) = 1;
}

void gamepad_tick_wii(void)
{
    static u8 b[9], count;
    static u16 silent;
    static bool begun, live;

    if (slots.wii_gamepad_off)
        return;
    /* (A GamePad that isn't sent on answers too, always the same) */
    if (gamepad_bus_tick(b)) {
        if (begun && b[0] != count) {
            live = true;
            silent = 0;
        }
        begun = true;
        count = b[0];
    }
    if (live && ++silent > SILENT_TICKS) {
        live = false;
        memset(b + 2, 0, 2);
        b[8] = 0;
        for (int i = 0; i < 4; i++)
            b[4 + i] = 0x80 + g.center[i];
        update(b);
    }
    if (live)
        update(b);
}

/* A title that read the console's list of paired controllers before this module put the fake
 * Wiimotes there takes only those on it (fake_wiimote_mgr.c), and the GamePad has no address.
 * It borrows one: a paired Wii Remote's that hasn't been used, or else a paired Pro
 * Controller's that isn't connected */
void gamepad_lend(const u8 *bdaddr)
{
    memcpy(g.lent, bdaddr, 6);
    g.is_lent = true;
}

void gamepad_claim(const u8 *bdaddr)
{
    if (memcmp(g.lent, bdaddr, 6) == 0)
        g.is_lent = false;
}

bool gamepad_is(const egc_input_device_t *device)
{
    return device == &g.pad;
}

bool gamepad_address(const egc_input_device_t *device, u8 *bdaddr)
{
    if (!gamepad_is(device))
        return false;
    if (!g.is_lent)
        return bt_ds4_pro_unused(bdaddr);
    memcpy(bdaddr, g.lent, 6);
    return true;
}

void gamepad_hung_up(const egc_input_device_t *device)
{
    if (gamepad_is(device))
        g.pause = PAUSE_TICKS;
}
#endif
