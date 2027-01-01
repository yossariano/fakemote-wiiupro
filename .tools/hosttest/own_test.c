/* Host test of a fake Wiimote with its controller's own address
 * (use_own_address): source/fake_wiimote.c, fake_wiimote_mgr.c, hci_state.c
 * and injmessage.c, with the software stack's side played here. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bt_ds4.h"
#include "fake_wiimote.h"
#include "fake_wiimote_mgr.h"
#include "hci.h"
#include "hci_state.h"
#include "injmessage.h"
#include "input_device.h"
#include "l2cap.h"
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
static u16 be16(const u8 *p) { return p[0] << 8 | p[1]; }
static void wr16(u8 *p, u16 v) { p[0] = v; p[1] = v >> 8; }

/* ---- IOS ---- */
s32 os_heap_create(void *ptr, s32 size) { (void)ptr; (void)size; return 1; }
void *os_heap_alloc(s32 heap, u32 size) { (void)heap; return malloc(size); }
void os_heap_free(s32 heap, void *ptr) { (void)heap; free(ptr); }
void __os_sync_after_write(void *ptr, s32 size) { (void)ptr; (void)size; }
void dbglog(u8 code, u8 a, u16 b, u16 c) { (void)code; (void)a; (void)b; (void)c; }

/* ---- what the stack receives ---- */
typedef struct { u8 d[300]; u16 len; } pkt_t;
static pkt_t events[512], acls[512];
static int n_ev, n_acl, ev_rd, acl_rd;
int inject_msg_to_usb_intr_ready_queue(void *m)
{
    injmessage *msg = m;
    memcpy(events[n_ev % 512].d, msg->data, msg->size);
    events[n_ev++ % 512].len = msg->size;
    injmessage_free(msg);
    return 0;
}
int inject_msg_to_usb_bulk_in_ready_queue(void *m)
{
    injmessage *msg = m;
    memcpy(acls[n_acl % 512].d, msg->data, msg->size);
    acls[n_acl++ % 512].len = msg->size;
    injmessage_free(msg);
    return 0;
}
/* The next event of this code the stack hasn't looked at, or NULL */
static const u8 *next_event(u8 code)
{
    while (ev_rd < n_ev) {
        const u8 *e = events[ev_rd++ % 512].d;
        if (e[0] == code)
            return e;
    }
    return NULL;
}
static int count_events(u8 code, int from)
{
    int n = 0;
    for (int i = from; i < n_ev; i++)
        n += events[i % 512].d[0] == code;
    return n;
}
/* The next L2CAP signalling command (code) to the stack, or NULL */
static const u8 *next_signal(u8 code)
{
    while (acl_rd < n_acl) {
        const u8 *a = acls[acl_rd++ % 512].d;
        if (rd16(a + 6) == L2CAP_SIGNAL_CID && a[8] == code)
            return a + 8;
    }
    return NULL;
}
static const u8 *next_data(u16 cid)
{
    while (acl_rd < n_acl) {
        const u8 *a = acls[acl_rd++ % 512].d;
        if (rd16(a + 6) == cid)
            return a;
    }
    return NULL;
}

/* ---- bt_ds4 ---- */
static int listed;
bool bt_ds4_hci_command_busy(void) { return false; }
bool bt_ds4_hold_reset(void) { return false; }
void bt_ds4_note_host_hci_command(u16 opcode) { (void)opcode; }
int bt_ds4_num_listed(void) { return listed; }
bool bt_ds4_wanted(void) { return listed > 0; }
int bt_ds4_reserve_acl_buffers(int n, int m) { (void)n; (void)m; return 0; }
static u64 title_now; /* what ES says runs (0: ES failed) */
static int links_gone;
void bt_ds4_stack_link_gone(u16 h) { links_gone += h == 0x0042; }
static int save_requests;
void bt_ds4_request_save(void) { save_requests++; }
u64 current_title_id(void) { return title_now; }
static int asides;
void bt_ds4_reset(void) {}
void bt_ds4_stand_aside(void) { asides++; }
static int stack_flushes;
void bt_ds4_platform_flush_stack_queues(void) { stack_flushes++; }

/* ---- input devices ---- */
struct input_device_t { int id; fake_wiimote_t *w; bool want_sync; int resumed; bool own; bdaddr_t addr; };
bool input_device_own_address(const input_device_t *d, bdaddr_t *b) { if (d->own) *b = d->addr; return d->own; }
static input_device_t devs[2] = { { .id = 0 }, { .id = 1 } };
static bool present[2], is_gamepad[2];
input_device_t *input_device_get_unassigned(void)
{
    for (int i = 0; i < 2; i++)
        if (present[i] && !devs[i].w)
            return &devs[i];
    return NULL;
}
input_device_t *input_device_get_gamepad(void)
{
    for (int i = 0; i < 2; i++)
        if (present[i] && is_gamepad[i] && !devs[i].w)
            return &devs[i];
    return NULL;
}
input_device_t *input_device_get_discoverable(void)
{
    for (int i = 0; i < 2; i++)
        if (present[i] && !devs[i].w && devs[i].want_sync)
            return &devs[i];
    return NULL;
}
void input_device_assign_wiimote(input_device_t *d, fake_wiimote_t *w) { d->w = w; d->want_sync = false; }
void input_device_release_wiimote(input_device_t *d) { d->w = NULL; }
int input_device_resume(input_device_t *d) { d->resumed++; return 0; }
static int turned_off;
void input_device_host_disconnected(input_device_t *d) { (void)d; turned_off++; }
bool input_device_report_input(input_device_t *d) { (void)d; return false; }
int input_device_set_leds(input_device_t *d, int leds) { (void)d; (void)leds; return 0; }
int input_device_set_rumble(input_device_t *d, bool on) { (void)d; (void)on; return 0; }
static bool spk_on;
static int spk_calls, spk_n;
static s16 spk_samples[64];
static u32 spk_rate;
void input_device_set_speaker(input_device_t *d, bool on) { (void)d; spk_on = on; spk_calls++; }
void input_device_speaker_data(input_device_t *d, const s16 *s, int n, u32 rate)
{
    (void)d;
    memcpy(spk_samples, s, n * sizeof(*s));
    spk_n = n;
    spk_rate = rate;
}

/* ---- the stack ---- */
static bool cmd(u16 opcode, const void *params, u8 plen, u8 *sent)
{
    u8 b[260];
    bool fwd = true, hold = false;
    wr16(b, opcode);
    b[2] = plen;
    if (plen)
        memcpy(b + 3, params, plen);
    hci_state_handle_hci_cmd_from_host(b, 3 + plen, &fwd, &hold);
    if (sent)
        memcpy(sent, b, 3 + plen);
    return fwd; /* handed down to the controller */
}
static void controller_event(u8 code, const void *params, u8 plen)
{
    u8 b[260];
    b[0] = code;
    b[1] = plen;
    memcpy(b + 2, params, plen);
    hci_state_handle_hci_event_from_controller(b, 2 + plen);
}
static void command_status(u16 opcode)
{
    u8 p[4] = { 0, 1 };
    wr16(p + 2, opcode);
    controller_event(HCI_EVENT_COMMAND_STATUS, p, 4);
}
static u8 ident = 1;
static bool acl_out(u16 handle, u16 cid, const u8 *payload, u16 len)
{
    u8 b[300];
    bool fwd = true;
    wr16(b, handle | 0x2000);
    wr16(b + 2, 4 + len);
    wr16(b + 4, len);
    wr16(b + 6, cid);
    memcpy(b + 8, payload, len);
    hci_state_handle_acl_data_out_request_from_host(b, 8 + len, &fwd);
    return fwd;
}
static void sig(u16 handle, u8 code, const u8 *d, u16 len)
{
    u8 b[64];
    b[0] = code;
    b[1] = ident++;
    wr16(b + 2, len);
    memcpy(b + 4, d, len);
    acl_out(handle, L2CAP_SIGNAL_CID, b, 4 + len);
}
static void ticks(int n)
{
    for (int i = 0; i < n; i++)
        fake_wiimote_mgr_tick_devices();
}
/* The stack opens a channel and configures it both ways: returns our CID */
static u16 open_channel(u16 handle, u16 psm, u16 scid, u16 *result)
{
    u8 d[8];
    wr16(d, psm);
    wr16(d + 2, scid);
    sig(handle, L2CAP_CONNECT_REQ, d, 4);
    const u8 *rsp = next_signal(L2CAP_CONNECT_RSP);
    if (!rsp)
        return 0;
    u16 dcid = rd16(rsp + 4);
    *result = rd16(rsp + 8);
    if (rd16(rsp + 6) != scid || *result != L2CAP_SUCCESS)
        return 0;
    /* Ours: the fake Wiimote's configuration request comes from the tick */
    ticks(1);
    const u8 *creq = next_signal(L2CAP_CONFIG_REQ);
    if (!creq || rd16(creq + 4) != scid)
        return 0;
    u8 cr[6];
    wr16(cr, dcid);
    wr16(cr + 2, 0);
    wr16(cr + 4, L2CAP_SUCCESS);
    u8 id = creq[1];
    u8 b[64] = { L2CAP_CONFIG_RSP, id, 6, 0 };
    memcpy(b + 4, cr, 6);
    acl_out(handle, L2CAP_SIGNAL_CID, b, 10);
    /* Theirs */
    u8 c[8];
    wr16(c, dcid);
    wr16(c + 2, 0);
    c[4] = L2CAP_OPT_MTU;
    c[5] = 2;
    wr16(c + 6, 185);
    sig(handle, L2CAP_CONFIG_REQ, c, 8);
    const u8 *crsp = next_signal(L2CAP_CONFIG_RSP);
    if (!crsp || rd16(crsp + 4) != scid || rd16(crsp + 8) != L2CAP_SUCCESS)
        return 0;
    return dcid;
}


static const bdaddr_t pro = { { 0xd9, 0x4d, 0xbb, 0xe8, 0xcd, 0x8c } };
static const bdaddr_t pro2 = { { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66 } };
/* The next connection request's address is this one */
static bool offered(const bdaddr_t *a)
{
    ticks(2);
    const u8 *e = next_event(HCI_EVENT_CON_REQ);
    return e && !memcmp(e + 2, a, 6) && !next_event(HCI_EVENT_CON_REQ);
}
static bool reject(const bdaddr_t *a, u8 reason)
{
    hci_reject_con_cp c = { .bdaddr = *a, .reason = reason };
    bool down = cmd(HCI_CMD_REJECT_CON, &c, sizeof(c), NULL);
    ev_rd = n_ev;
    return !down;
}
static u16 accept(const bdaddr_t *a)
{
    hci_accept_con_cp c = { .bdaddr = *a, .role = 0 };
    if (cmd(HCI_CMD_ACCEPT_CON, &c, sizeof(c), NULL))
        return 0xFFFF;
    const u8 *e = next_event(HCI_EVENT_CON_COMPL);
    return e && !e[2] && !memcmp(e + 5, a, 6) ? rd16(e + 3) : 0xFFFF;
}
static void reset(void)
{
    u8 p = 2;
    cmd(HCI_CMD_RESET, NULL, 0, NULL);
    cmd(HCI_CMD_WRITE_SCAN_ENABLE, &p, 1, NULL);
    ticks(3 * 200 + 5); /* (past the time after an inquiry) */
    ev_rd = n_ev;
}

int main(void)
{
    static u8 heap[INJMESSAGE_HEAP_SIZE];
    const bdaddr_t f0 = FAKE_WIIMOTE_BDADDR(0), f1 = FAKE_WIIMOTE_BDADDR(1);
    u16 h;
    u8 d[2];

    injmessage_init_heap(heap);
    hci_state_reset();
    fake_wiimote_mgr_init();
    reset();
    devs[0].own = devs[1].own = true;
    devs[0].addr = pro;
    devs[1].addr = pro2;

    printf("a stack that doesn't know the fake Wiimotes (libogc's)\n");
    present[0] = true;
    CHECK(offered(&f0), "the fake address first");
    CHECK(reject(&f0, 0x0E) && offered(&pro), "refused: the Pro Controller's own address");
    h = accept(&pro);
    CHECK(h != 0xFFFF && devs[0].w && fake_wiimote_is_connected(devs[0].w) && devs[0].w->index == 0, "accepted: connected, still number 0");
    acl_rd = n_acl;
    ticks(3);
    CHECK(next_signal(L2CAP_CONNECT_REQ) != NULL, "it opens its channels");
    hci_remote_name_req_cp rn = { .bdaddr = pro };
    ev_rd = n_ev;
    const u8 *e;
    CHECK(!cmd(HCI_CMD_REMOTE_NAME_REQ, &rn, sizeof(rn), NULL) && (e = next_event(HCI_EVENT_REMOTE_NAME_REQ_COMPL)) &&
          !strcmp((const char *)e + 9, "Nintendo RVL-CNT-01"), "its name is a Wii Remote's");
    hci_switch_role_cp sr = { .bdaddr = pro };
    CHECK(!cmd(HCI_CMD_SWITCH_ROLE, &sr, sizeof(sr), NULL), "a role switch isn't the real controller's");
    hci_read_stored_link_key_cp lk = { .bdaddr = pro, .read_all = 0 };
    CHECK(cmd(HCI_CMD_READ_STORED_LINK_KEY, &lk, sizeof(lk), NULL), "its stored key: the dongle is asked (no assert)");

    printf("a second Pro Controller\n");
    present[1] = true;
    CHECK(offered(&pro2), "its own address at once");
    CHECK(accept(&pro2) != 0xFFFF && devs[1].w->index == 1 && fake_wiimote_is_connected(devs[0].w), "both connected");

    printf("disconnected by the stack\n");
    present[0] = false;
    devs[0].w->acl_state = ACL_STATE_INACTIVE; /* (in use: its channels open) */
    turned_off = 0;
    hci_discon_cp dc = { .con_handle = htole16(h), .reason = 0x13 };
    CHECK(!cmd(HCI_CMD_DISCONNECT, &dc, sizeof(dc), NULL) && !devs[0].w && turned_off == 1, "released, the real controller off");
    CHECK(cmd(HCI_CMD_SWITCH_ROLE, &sr, sizeof(sr), NULL), "its address isn't a fake Wiimote's any more");
    ev_rd = n_ev;
    present[0] = true;
    CHECK(offered(&pro) && accept(&pro) != 0xFFFF, "back: its own address at once");

    printf("the fake Wiimotes change places\n");
    present[0] = present[1] = false;
    fake_wiimote_disconnect(devs[0].w);
    fake_wiimote_disconnect(devs[1].w);
    ev_rd = n_ev;
    present[1] = true;
    CHECK(offered(&pro2) && accept(&pro2) != 0xFFFF && devs[1].w->index == 0, "the second one in number 0's place");
    present[0] = true;
    CHECK(offered(&pro) && accept(&pro) != 0xFFFF && devs[0].w->index == 1, "the first in number 1's: no mix-up");

    printf("another stack\n");
    reset();
    /* (both offered again in reset()'s ticks) */
    CHECK(devs[0].w && devs[1].w && !memcmp(&devs[0].w->bdaddr, &f0, 6) && !memcmp(&devs[1].w->bdaddr, &f1, 6), "fake addresses again after a Reset");
    present[1] = false;
    fake_wiimote_disconnect(devs[1].w);
    CHECK(reject(&f0, 0x0F) && offered(&f0), "refused for another reason (a game's stack): still the fake one");
    CHECK(reject(&f0, 0x0D) && offered(&f0), "and for want of room");
    CHECK(reject(&f0, 0x0E) && offered(&pro) && reject(&pro, 0x0E) && offered(&f0) && reject(&f0, 0x0E) && offered(&pro),
          "both refused: in turns");

    printf("a controller without an address on the list\n");
    reset();
    devs[0].own = false;
    ev_rd = 0;
    CHECK(reject(&f0, 0x0E) && offered(&f0) && reject(&f0, 0x0E) && offered(&f0), "the fake address each time");

    printf("while the stack looks for devices\n");
    devs[0].own = true;
    CHECK(reject(&f0, 0x0E), "refused once more");
    command_status(HCI_CMD_INQUIRY);
    devs[0].want_sync = true;
    ticks(2);
    e = next_event(HCI_EVENT_INQUIRY_RESULT);
    CHECK(e && !memcmp(e + 3, &f0, 6), "found under the fake address");
    controller_event(HCI_EVENT_INQUIRY_COMPL, d, 1);

    printf("Nintendo's stack: connects, then refuses the channel\n");
    reset();
    CHECK(devs[0].w && !memcmp(&devs[0].w->bdaddr, &f0, 6), "the fake address first");
    for (int round = 0; round < 2; round++) {
        const bdaddr_t *a = round ? &pro : &f0;
        if (round)
            CHECK(offered(&pro), "the Pro Controller's own address next");
        h = accept(a);
        acl_rd = n_acl;
        ticks(2);
        const u8 *rq = next_signal(L2CAP_CONNECT_REQ);
        CHECK(h != 0xFFFF && rq && rd16(rq + 4) == L2CAP_PSM_HID_CNTL, "connected, it asks for HID control");
        u8 r[8];
        wr16(r, 0x0041); wr16(r + 2, rq ? rd16(rq + 6) : 0); wr16(r + 4, 1); wr16(r + 6, 1);
        sig(h, L2CAP_CONNECT_RSP, r, 8);
        CHECK(devs[0].w && fake_wiimote_is_connected(devs[0].w), "told to wait: it does");
        u8 hh[2];
        wr16(hh, h);
        ev_rd = n_ev;
        CHECK(!cmd(HCI_CMD_AUTH_REQ, hh, 2, NULL) && next_event(HCI_EVENT_AUTH_COMPL), "authenticated meanwhile");
        wr16(r + 4, round ? 0 : 3); wr16(r + 6, 0);
        acl_rd = n_acl;
        sig(h, L2CAP_CONNECT_RSP, r, 8);
        ticks(1);
        if (!round) {
            ev_rd = n_ev - 1 > 0 ? n_ev - 1 : 0;
            CHECK(!devs[0].w || !fake_wiimote_is_connected(devs[0].w), "refused: it hangs up");
            if (devs[0].w) {    /* (offered again in that tick) */
                CHECK(!memcmp(&devs[0].w->bdaddr, &pro, 6), "and comes back as");
                ev_rd = 0;
                for (int i = 0; i < n_ev; i++) if (events[i % 512].d[0] == HCI_EVENT_CON_REQ) ev_rd = i;
            }
        } else
            CHECK(next_signal(L2CAP_CONFIG_REQ) != NULL && fake_wiimote_is_connected(devs[0].w), "let in: it goes on to configure the channel");
    }

    printf("Nintendo's stack: connects, then disconnects before the channels are open\n");
    reset();
    h = accept(&f0);
    ticks(2);
    turned_off = 0;
    dc.con_handle = htole16(h);
    CHECK(h != 0xFFFF && !cmd(HCI_CMD_DISCONNECT, &dc, sizeof(dc), NULL) && !devs[0].w && !turned_off, "hung up on: the real controller stays on");
    ev_rd = n_ev;
    CHECK(offered(&pro), "its own address next");
    printf("the GamePad with a paired Wii Remote's address\n");
    reset();
    present[1] = false;
    if (devs[1].w)
        fake_wiimote_disconnect(devs[1].w);
    CHECK(fake_wiimote_mgr_is_fake(&f0) && fake_wiimote_mgr_is_fake(&f1) && !fake_wiimote_mgr_is_fake(&pro), "which addresses are made up");
    CHECK(reject(&f0, 0x0E) && offered(&pro) && accept(&pro) != 0xFFFF, "one is in");
    devs[1].own = true;
    devs[1].addr = pro; /* the same one, borrowed by the other */
    present[1] = true;
    CHECK(offered(&f1), "an address in use isn't offered twice");
    fake_wiimote_disconnect(devs[1].w);
    present[1] = false;
    {
        hci_con_req_ep rq = { .bdaddr = pro2, .link_type = 1 };
        controller_event(HCI_EVENT_CON_REQ, &rq, sizeof(rq));
        CHECK(devs[0].w, "another real controller connects: nothing changes");
        rq.bdaddr = pro;
        present[0] = false;
        controller_event(HCI_EVENT_CON_REQ, &rq, sizeof(rq));
        CHECK(!devs[0].w, "the real one with that address: the borrower hangs up");
    }
    printf("RiftWii's driver for GameCube games\n");
    {
        hci_read_stored_link_key_cp all = { .read_all = 1 };
        hci_write_scan_enable_cp scan = { .scan_enable = 2 };
        cmd(HCI_CMD_RESET, NULL, 0, NULL);
        cmd(HCI_CMD_READ_BUFFER_SIZE, NULL, 0, NULL);
        ev_rd = n_ev;
        CHECK(cmd(HCI_CMD_READ_STORED_LINK_KEY, &all, sizeof(all), NULL) && next_event(HCI_EVENT_RETURN_LINK_KEYS) && !asides, "another stack: our keys are in the list");
        cmd(HCI_CMD_RESET, NULL, 0, NULL);
        ev_rd = n_ev;
        CHECK(cmd(HCI_CMD_READ_STORED_LINK_KEY, &all, sizeof(all), NULL) && !next_event(HCI_EVENT_RETURN_LINK_KEYS) && asides == 1, "keys right after the reset: only the real ones");
        cmd(HCI_CMD_WRITE_SCAN_ENABLE, &scan, 1, NULL);
        present[0] = present[1] = true;
        ev_rd = n_ev;
        ticks(3000);
        CHECK(!next_event(HCI_EVENT_CON_REQ) && !devs[0].w && !devs[1].w, "no fake Wii Remote connects");
        is_gamepad[1] = true;
        ev_rd = n_ev;
        ticks(5);
        CHECK(next_event(HCI_EVENT_CON_REQ) && !next_event(HCI_EVENT_CON_REQ) && devs[1].w && !devs[0].w, "but the GamePad's");
        CHECK(accept(&devs[1].w->bdaddr) != 0xFFFF && fake_wiimote_is_connected(devs[1].w), "it's let in");
        is_gamepad[1] = false;
        cmd(HCI_CMD_RESET, NULL, 0, NULL);
        cmd(HCI_CMD_READ_BUFFER_SIZE, NULL, 0, NULL);
        cmd(HCI_CMD_WRITE_SCAN_ENABLE, &scan, 1, NULL);
        ev_rd = n_ev;
        ticks(3000);
        CHECK(next_event(HCI_EVENT_CON_REQ) != NULL && asides == 1, "another stack after it: they do again");
    }
    (void)d; (void)controller_event; (void)be16; (void)next_data; (void)count_events; (void)open_channel;
    printf("%s: %d failure(s)\n", fails ? "FAILED" : "PASSED", fails);
    return fails != 0;
}
