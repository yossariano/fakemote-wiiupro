/* Host test for the Wii U Pro Controller in source/bt_ds4.c: a simulated
 * controller (the Bluetooth module) and Pro Controller. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bt_ds4.h"
#include "driver_api.h"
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

static u16 rd16(const u8 *p) { return p[0] | p[1] << 8; }
static void wr16(u8 *p, u16 v) { p[0] = v; p[1] = v >> 8; }

/* ---- fake Wiimote layer ---- */
static egc_input_device_t *dev;
static int added, removed;
bool input_device_add(egc_input_device_t *d) { dev = d; added++; return true; }
void input_device_handle_removed(egc_input_device_t *d, void *u)
{
    (void)u;
    removed++;
    if (dev == d)
        dev = NULL;
}
static int log_pro[8];
void dbglog(u8 code, u8 a, u16 b, u16 c)
{
    (void)a; (void)c;
    if (code == 59 && (b & 0xff) < 8)
        log_pro[b & 0xff]++;
}
int dbglog_save(bool keep) { (void)keep; return 1; }
void dbglog_note(u8 idx, u16 val) { (void)idx; (void)val; }

/* ---- platform: what bt_ds4 sends ---- */
typedef struct { u8 d[160]; u16 len; } pkt_t;
static pkt_t hci_out[64], acl_out[256];
static int n_hci, n_acl;
int bt_ds4_platform_send_hci_command(const void *d, u16 len)
{
    memcpy(hci_out[n_hci % 64].d, d, len);
    hci_out[n_hci++ % 64].len = len;
    return 0;
}
int bt_ds4_platform_send_acl(const void *d, u16 len)
{
    memcpy(acl_out[n_acl % 256].d, d, len);
    acl_out[n_acl++ % 256].len = len;
    return 0;
}
int bt_ds4_platform_free_msgs(void) { return 8; }
void bt_ds4_platform_release_held_commands(void) {}
void bt_ds4_platform_drop_held_acl(u16 h) { (void)h; }
static bool host_page_scan = true;
bool bt_ds4_platform_host_page_scan(void) { return host_page_scan; }

/* ---- the Bluetooth module ---- */
static int answered; /* hci_out[] up to which commands were answered */
static int event(u8 code, const u8 *params, u8 plen)
{
    u8 buf[260];
    buf[0] = code; buf[1] = plen;
    memcpy(buf + 2, params, plen);
    return bt_ds4_filter_hci_event(buf, 2 + plen);
}
/* Every command sent so far is answered: Command Status for those with an
 * event to follow, Command Complete for the others. Returns how many had the
 * opcode. */
static int answer(u16 opcode)
{
    int n = 0;
    /* (The next one queued is sent on a tick) */
    for (; answered < n_hci; bt_ds4_tick())
    while (answered < n_hci) {
        u16 op = rd16(hci_out[answered++ % 64].d);
        n += op == opcode;
        if (op == 0x0409 || op == 0x0406) {
            u8 p[4] = { 0, 1, 0, 0 };
            wr16(p + 2, op);
            event(0x0F, p, 4);
        } else {
            u8 p[4] = { 1, 0, 0, 0 };
            wr16(p + 1, op);
            event(0x0E, p, 4);
        }
    }
    return n;
}
static int con_req(const u8 *bd, u8 major)
{
    u8 p[10];
    memcpy(p, bd, 6); p[6] = 0x08; p[7] = major; p[8] = 0x00; p[9] = 1;
    return event(0x04, p, 10);
}
static int con_complete(const u8 *bd, u16 handle)
{
    u8 p[11] = { 0 };
    wr16(p + 1, handle);
    memcpy(p + 3, bd, 6);
    p[9] = 1;
    return event(0x03, p, 11);
}
static int discon_complete(u16 handle)
{
    u8 p[4] = { 0, 0, 0, 0x16 };
    wr16(p + 1, handle);
    return event(0x05, p, 4);
}
/* The module sent everything it was given */
static void acl_done(u16 handle)
{
    static int done;
    if (n_acl > done) {
        u8 p[5] = { 1 };
        wr16(p + 1, handle);
        wr16(p + 3, n_acl - done);
        done = n_acl;
        event(0x13, p, 5);
    }
}

/* ---- the Pro Controller ---- */
static bool l2cap_in(u16 handle, u16 cid, const u8 *data, u16 len)
{
    u8 buf[160];
    wr16(buf, handle | 0x2000);
    wr16(buf + 2, len + 4);
    wr16(buf + 4, len);
    wr16(buf + 6, cid);
    memcpy(buf + 8, data, len);
    return bt_ds4_filter_acl_in(buf, len + 8);
}
/* The last L2CAP signal of that code we sent, or NULL */
static const u8 *last_signal(u8 code)
{
    for (int i = n_acl - 1; i >= 0 && i > n_acl - 200; i--) {
        const u8 *d = acl_out[i % 256].d;
        if (rd16(d + 6) == 0x0001 && d[8] == code)
            return d + 8;
    }
    return NULL;
}
/* The controller opens a channel; returns our channel id for it (0: refused) */
static u16 open_channel(u16 handle, u16 psm, u16 scid)
{
    u8 req[8] = { 0x02, 0x21, 4, 0 }, cfg[8] = { 0x04, 0x22, 4, 0 }, rsp[10] = { 0x05, 0, 6, 0 };
    const u8 *s;
    u16 lcid;

    wr16(req + 4, psm);
    wr16(req + 6, scid);
    l2cap_in(handle, 1, req, 8);
    s = last_signal(0x03);
    if (!s || rd16(s + 6) != scid || rd16(s + 8) != 0)
        return 0;
    lcid = rd16(s + 4);
    /* Its configuration request, and its answer to ours */
    wr16(cfg + 4, lcid);
    wr16(cfg + 6, 0);
    l2cap_in(handle, 1, cfg, 8);
    s = last_signal(0x04);
    if (!s)
        return 0;
    rsp[1] = s[1];
    wr16(rsp + 4, lcid);
    wr16(rsp + 6, 0);
    wr16(rsp + 8, 0);
    l2cap_in(handle, 1, rsp, 10);
    acl_done(handle);
    return lcid;
}
/* The last output report we sent on the interrupt channel with that id */
static const u8 *last_report(u16 rcid, u8 id)
{
    for (int i = n_acl - 1; i >= 0 && i > n_acl - 200; i--) {
        const u8 *d = acl_out[i % 256].d;
        if (rd16(d + 6) == rcid && d[8] == 0xA2 && d[9] == id)
            return d + 10;
    }
    return NULL;
}
static int count_reports(u16 rcid, u8 id)
{
    int n = 0;
    for (int i = 0; i < n_acl && i < 256; i++) {
        const u8 *d = acl_out[i].d;
        n += rd16(d + 6) == rcid && d[8] == 0xA2 && d[9] == id;
    }
    return n;
}
/* Report 0x3D: sticks (12 bits each: LX, RX, LY, RY) and the buttons pressed
 * as bits of bytes 8, 9 and 10 (inverted here) */
static void input(u16 handle, u16 lcid, int lx, int rx, int ly, int ry, u8 b8, u8 b9, u8 b10)
{
    u8 r[2 + 21] = { 0xA1, 0x3D };
    wr16(r + 2, lx); wr16(r + 4, rx); wr16(r + 6, ly); wr16(r + 8, ry);
    r[10] = ~b8; r[11] = ~b9; r[12] = ~b10;
    l2cap_in(handle, lcid, r, sizeof(r));
}
static void read_reply(u16 handle, u16 lcid, u8 err, const u8 *id6)
{
    u8 r[2 + 21] = { 0xA1, 0x21, 0, 0, 0x50 | err, 0x00, 0xFA };
    memcpy(r + 7, id6, 6);
    l2cap_in(handle, lcid, r, sizeof(r));
}
static void ticks(int n) { while (n--) bt_ds4_tick(); }
#define BTN(x) (dev->state.gamepad.buttons & BIT(EGC_GAMEPAD_BUTTON_##x))
#define AXIS(x) dev->state.gamepad.axes[EGC_GAMEPAD_AXIS_##x]

int main(void)
{
    static const u8 pro[6] = { 1, 2, 3, 4, 5, 6 }, wiimote[6] = { 9, 9, 9, 9, 9, 9 };
    static const u8 unlisted[6] = { 7, 7, 7, 7, 7, 7 }, other[6] = { 8, 8, 8, 8, 8, 8 };
    static const u8 pro_id[6] = { 0, 0, 0xA4, 0x20, 0x01, 0x20 };
    static const u8 nunchuk_id[6] = { 0, 0, 0xA4, 0x20, 0x00, 0x00 };
    u16 ctrl, intr;
    const u8 *r;

    printf("A paired Wii U Pro Controller\n");
    bt_ds4_init();
    bt_ds4_add_stack_device(wiimote);
    CHECK(bt_ds4_add_pro(pro) && bt_ds4_num_pro() == 1, "listed");
    CHECK(bt_ds4_wanted(), "page scan wanted");
    CHECK(con_req(wiimote, 0x25) == 12, "a Wii Remote's connection request is the stack's");
    CHECK(con_req(pro, 0x05) == 0, "the Pro Controller's is swallowed");
    CHECK(answer(0x0409) == 1 && hci_out[0].d[9] == 0, "accepted, as master");
    CHECK(con_complete(pro, 0x0B) == 0, "its Connection Complete swallowed");
    CHECK(answer(0x080D) == 1, "link policy written");
    ctrl = open_channel(0x0B, 0x11, 0x60);
    CHECK(ctrl && !dev, "it opened HID control");
    intr = open_channel(0x0B, 0x13, 0x61);
    CHECK(intr && dev && added == 1, "and HID interrupt: an input device");
    CHECK(dev && dev->desc->num_accelerometers == 0 && dev->desc->product_id == 0x0330,
          "described as a Wii U Pro Controller");
    r = last_report(0x61, 0x11);
    CHECK(r && r[0] == 0xF0, "all four LEDs lit");
    r = last_report(0x61, 0x12);
    CHECK(r && r[0] == 0x00 && r[1] == 0x3D, "reporting mode 0x3D asked");
    CHECK(count_reports(0x61, 0x17) == 0, "no ID read for a paired one");
    acl_done(0x0B);

    {
        int before = count_reports(0x61, 0x12);
        ticks(100);
        acl_done(0x0B);
        CHECK(count_reports(0x61, 0x12) == before + 1, "the mode asked again without input");
    }
    input(0x0B, intr, 0x800, 0x810, 0x7F0, 0x800, 0, 0, 0);
    CHECK(dev && !dev->state.gamepad.buttons, "first report: nothing pressed");
    CHECK(AXIS(LEFTX) == 0 && AXIS(RIGHTX) == 0 && AXIS(LEFTY) == 0, "the sticks' rest is their centre");
    {
        int before = count_reports(0x61, 0x12);
        ticks(300);
        CHECK(count_reports(0x61, 0x12) == before, "the mode not asked again after input");
    }
    input(0x0B, intr, 0x800 + 1100, 0x810, 0x7F0 - 550, 0x800 + 2000, 0, 0, 0);
    CHECK(AXIS(LEFTX) == 32767, "left stick right: %d", AXIS(LEFTX));
    CHECK(AXIS(LEFTY) < -16000 && AXIS(LEFTY) > -16800, "left stick half down: %d", AXIS(LEFTY));
    CHECK(AXIS(RIGHTY) == 32767 && AXIS(RIGHTX) == 0, "right stick up, clamped");
    input(0x0B, intr, 0x800, 0x810, 0x7F0, 0x800, 0, 0x40, 0);
    CHECK(dev->state.gamepad.buttons == BIT(EGC_GAMEPAD_BUTTON_SOUTH), "B is the bottom button");
    input(0x0B, intr, 0x800, 0x810, 0x7F0, 0x800, 0, 0x10 | 0x08 | 0x20, 0);
    CHECK(BTN(EAST) && BTN(NORTH) && BTN(WEST) && !BTN(SOUTH), "A right, X top, Y left");
    input(0x0B, intr, 0x800, 0x810, 0x7F0, 0x800, 0x20 | 0x02, 0x80 | 0x04, 0);
    CHECK(BTN(LEFT_SHOULDER) && BTN(RIGHT_SHOULDER) && BTN(LEFT_PADDLE1) && BTN(RIGHT_PADDLE1),
          "L, R, ZL, ZR");
    input(0x0B, intr, 0x800, 0x810, 0x7F0, 0x800, 0x10 | 0x08 | 0x04, 0, 0x03);
    CHECK(BTN(BACK) && BTN(GUIDE) && BTN(START) && BTN(LEFT_STICK) && BTN(RIGHT_STICK),
          "-, HOME, +, the sticks' clicks");
    input(0x0B, intr, 0x800, 0x810, 0x7F0, 0x800, 0x80 | 0x40, 0x02 | 0x01, 0);
    CHECK(BTN(DPAD_RIGHT) && BTN(DPAD_DOWN) && BTN(DPAD_LEFT) && BTN(DPAD_UP), "the D-pad");

    dev->driver->set_leds(dev, 0x1);
    r = last_report(0x61, 0x11);
    CHECK(r && r[0] == 0x10, "player 1's LED");
    acl_done(0x0B);
    dev->driver->set_rumble(dev, true);
    r = last_report(0x61, 0x11);
    CHECK(r && r[0] == 0x11, "rumble on, the LED kept");
    acl_done(0x0B);
    dev->driver->set_rumble(dev, false);
    r = last_report(0x61, 0x11);
    CHECK(r && r[0] == 0x10, "rumble off");
    acl_done(0x0B);
    bt_ds4_speaker_enable(dev, true);
    {
        s16 pcm[40] = { 1000 };
        int before = n_acl;
        bt_ds4_speaker_data(dev, pcm, 40, 6000);
        ticks(50);
        CHECK(n_acl == before, "no sound sent to a controller without a speaker");
    }
    dev->driver->disconnect(dev);
    r = last_report(0x61, 0x11);
    CHECK(r && r[0] == 0xF0, "released by its fake Wiimote: all four LEDs");
    acl_done(0x0B);

    {
        u8 p[6];
        memcpy(p, pro, 6);
        CHECK(event(0x17, p, 6) == 0 && answer(0x040C) == 1, "a link key request refused");
    }
    CHECK(discon_complete(0x0B) == 0 && removed == 1 && !dev, "disconnected: the input device gone");

    printf("A Wii U Pro Controller the console doesn't list\n");
    CHECK(con_req(unlisted, 0x05) == 0, "an unlisted peripheral's request is taken");
    CHECK(answer(0x0409) == 1, "accepted");
    con_complete(unlisted, 0x0C);
    answer(0);
    ctrl = open_channel(0x0C, 0x11, 0x70);
    intr = open_channel(0x0C, 0x13, 0x71);
    CHECK(ctrl && intr && !dev, "channels open, no input device yet");
    r = last_report(0x71, 0x17);
    CHECK(r && r[0] == 0x04 && r[1] == 0xA4 && r[3] == 0xFA && r[5] == 6, "its extension ID read");
    input(0x0C, intr, 0x800, 0x800, 0x800, 0x800, 0, 0x40, 0);
    CHECK(!dev, "its input ignored until then");
    read_reply(0x0C, intr, 7, pro_id);
    CHECK(!dev, "a read error: not yet");
    acl_done(0x0C);
    ticks(100);
    acl_done(0x0C);
    CHECK(count_reports(0x71, 0x17) >= 2, "the ID read again");
    read_reply(0x0C, intr, 0, pro_id);
    CHECK(dev && added == 2, "it says it's a Wii U Pro Controller: an input device");
    input(0x0C, intr, 0x800, 0x800, 0x800, 0x800, 0, 0x40, 0);
    CHECK(dev && BTN(SOUTH), "its input read");
    ticks(1000);
    CHECK(dev && answer(0x0406) == 0, "kept past the trial's time");
    discon_complete(0x0C);
    CHECK(!dev && con_req(unlisted, 0x05) == 0, "taken again the next time");
    answer(0);
    con_complete(unlisted, 0x0C);
    answer(0);
    discon_complete(0x0C);

    printf("Something else the console doesn't list\n");
    CHECK(con_req(other, 0x01) == 12, "not a peripheral: the stack's");
    CHECK(con_req(other, 0x05) == 0, "a peripheral: taken on trial");
    answer(0);
    con_complete(other, 0x0D);
    answer(0);
    ctrl = open_channel(0x0D, 0x11, 0x80);
    intr = open_channel(0x0D, 0x13, 0x81);
    read_reply(0x0D, intr, 0, nunchuk_id);
    CHECK(!dev && answer(0x0406) == 1, "not a Pro Controller: disconnected");
    discon_complete(0x0D);
    CHECK(con_req(other, 0x05) == 12, "its next request is the stack's");
    CHECK(log_pro[4] == 1, "logged");

    static const u8 silent[6] = { 6, 6, 6, 6, 6, 6 };
    CHECK(con_req(silent, 0x05) == 0, "another, that never answers");
    answer(0);
    con_complete(silent, 0x0E);
    answer(0);
    ctrl = open_channel(0x0E, 0x11, 0x90);
    intr = open_channel(0x0E, 0x13, 0x91);
    ticks(3 * 200 + 2);
    CHECK(answer(0x0406) == 1, "disconnected after 3 s");
    discon_complete(0x0E);
    CHECK(con_req(silent, 0x05) == 12, "its next request is the stack's");

    host_page_scan = false;
    CHECK(con_req(wiimote, 0x25) == 0 && answer(0x040A) == 1,
          "the stack's page scan off: a Wii Remote's request rejected for it");
    host_page_scan = true;

    {
        /* A device the stack connects itself (one it just paired) is never taken */
        static const u8 fresh[6] = { 5, 5, 5, 5, 5, 5 };
        CHECK(con_complete(fresh, 0x20) == 13, "the stack's own connection passes");
        CHECK(con_req(fresh, 0x05) == 12, "and its later requests");
    }

    printf("A Pro Controller that leaves its channels to us\n");
    CHECK(con_req(pro, 0x05) == 0, "request");
    answer(0);
    con_complete(pro, 0x0F);
    answer(0);
    ticks(200);
    r = last_signal(0x02);
    CHECK(r && rd16(r + 4) == 0x11, "HID control opened by us after a second");

    printf("%s\n", fails ? "FAILED" : "all passed");
    return fails != 0;
}
