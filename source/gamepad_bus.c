/* The GamePad's state in plain Wii mode, where no one else reads it: from the Wii U's side by
 * the second I2C master, as a Wii VC's OH1 does (0x138B5C94 in svn r570). 0xF0 to device
 * 0x70, then 11 bytes back: 9 of state (see gamepad.c) and a CRC16. Its chip answers only when
 * the Wii U was told so before the change to Wii mode, and with the boot program changed to
 * leave the bus on (both by ../wiiu-plugin).
 * The question takes 0.5 ms, and the answer is to be fetched right after (5 ms later there was
 * none, it seems): a timer says when. Never waited for in a loop: this is OH1's
 * thread, which goes before the IOS's file system. The answer takes 3 ms and is looked for at
 * the next tick. A new state every other tick (10 ms). */
#ifdef FAKEMOTE_STATIC_HOOKS
#include <string.h>

#include "gamepad.h"
#include "utils.h"

/* The hardware's registers, where the plugin's hook has them mapped (../wiiu-plugin/hook/hook.c;
 * main.c sets it) */
u32 gamepad_bus_regs = 0x139A3000;
#define REG(o) (*(volatile u32 *)(gamepad_bus_regs + (o)))
#define CTRL   0x570
#define WRDATA 0x574
#define WREN   0x578
#define RDDATA 0x57C /* a byte, and in bits 16 to 23 how many there are, this one too */
#define INTSTS 0x584
#define WRITTEN    0x02
#define WAS_READ   0x01
#define BUS_ERRORS 0x1C
#define ALL        0x1F
/* 40 kHz, at 243 MHz. (Wii mode starts with another, whose bit 0, "on", is set too) */
#define CTRL_40K 0x0BDC9C01
#define STOP     0x100
#define DEVICE   0x70
#define STATE    0xF0
#define N        11
#define PATIENCE 4 /* ticks for the answer */
#define ASKED_US 700 /* the question's time, and some */
#define MORE_US  300

static enum { SET_UP, ASK, ASKED, READING } step;
static u8 waited;
static u8 rest; /* ticks till the next try, after one that took long */
#define REST 20
static void put(u32 v)
{
    REG(WRDATA) = v;
    REG(WREN) = 1;
}

static void failed(void)
{
    step = SET_UP;
    rest = REST;
}

static void ask(void)
{
    REG(INTSTS) = ALL;
    put(DEVICE << 1);
    put(STOP | STATE);
    waited = 0;
    step = ASKED;
    gamepad_bus_call(ASKED_US);
}

/* The question's out? Then the answer, please. False: not yet */
static bool fetch(void)
{
    u32 sts = REG(INTSTS);

    if (sts & BUS_ERRORS) {
        failed();
        return true;
    }
    if (!(sts & WRITTEN))
        return false;
    REG(INTSTS) = ALL;
    put(DEVICE << 1 | 1);
    for (int i = 0; i < N; i++)
        put(i == N - 1 ? STOP : 0);
    waited = 0;
    step = READING;
    return true;
}

/* The timer's. (One that comes late, after a tick did it, finds nothing to do) */
void gamepad_bus_called(void)
{
    if (step == ASKED && !fetch() && ++waited < PATIENCE)
        gamepad_bus_call(MORE_US);
}

static bool sum_good(const u8 *b)
{
    u32 crc = 0xFFFF;

    for (int i = 0; i < N - 2; i++) {
        crc ^= b[i];
        for (int k = 0; k < 8; k++)
            crc = crc & 1 ? crc >> 1 ^ 0x8408 : crc >> 1;
    }
    return b[N - 2] == (crc & 0xFF) && b[N - 1] == crc >> 8;
}

/* What came, all of it, whether it's as much as it should be or not */
static bool take(u8 *b)
{
    int n = 0;

    for (u32 v; n < 64 && (v = REG(RDDATA)) >> 16 & 0xFF; n++)
        if (n < N)
            b[n] = v;
    return n == N && sum_good(b);
}

bool gamepad_bus_tick(u8 *state)
{
    u8 b[N] = {};
    bool got = false;
    u32 sts;

    if (step == ASKED) {
        /* (Without the timer, if there's none) */
        if (!fetch() && ++waited >= 2 * PATIENCE)
            failed();
        return false;
    }
    if (step == READING) {
        sts = REG(INTSTS);
        if (!(sts & (BUS_ERRORS | WAS_READ))) {
            if (++waited >= PATIENCE)
                step = SET_UP;
            return false;
        }
        if (sts & BUS_ERRORS) {
            step = SET_UP;
            return false;
        }
        got = take(b);
        if (got)
            memcpy(state, b, N - 2);
        step = ASK;
    }
    if (rest) {
        rest--;
        return got;
    }
    if (step == SET_UP) {
        REG(CTRL) = CTRL_40K;
        REG(WREN) = 0;
        take(b); /* (left over) */
    }
    ask();
    return got;
}
#endif
