/* Host test of the host-initiated connection of fake Wiimotes (HOME menu
 * "Reconnect", sync): source/fake_wiimote.c, fake_wiimote_mgr.c, hci_state.c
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
void bt_ds4_reset(void) {}
void bt_ds4_stand_aside(void) {}
static int stack_flushes;
void bt_ds4_platform_flush_stack_queues(void) { stack_flushes++; }

/* ---- input devices ---- */
struct input_device_t { int id; fake_wiimote_t *w; bool want_sync; int resumed; bool own; bdaddr_t addr; };
bool input_device_own_address(const input_device_t *d, bdaddr_t *b) { if (d->own) *b = d->addr; return d->own; }
static input_device_t devs[2] = { { .id = 0 }, { .id = 1 } };
static bool present[2];
input_device_t *input_device_get_gamepad(void) { return NULL; }
input_device_t *input_device_get_unassigned(void)
{
    for (int i = 0; i < 2; i++)
        if (present[i] && !devs[i].w)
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
void input_device_host_disconnected(input_device_t *d) { (void)d; }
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

int main(void)
{
    static u8 heap[INJMESSAGE_HEAP_SIZE];
    u8 sent[64], p[16];
    const u8 *e;

    injmessage_init_heap(heap);
    hci_state_reset();
    fake_wiimote_mgr_init();
    printf("the stack resets the controller\n");
    CHECK(cmd(HCI_CMD_RESET, NULL, 0, NULL) && stack_flushes == 1,
          "Reset goes down; what was queued for an earlier stack is dropped");
    p[0] = 0x02;
    cmd(HCI_CMD_WRITE_SCAN_ENABLE, p, 1, NULL);

    printf("which stack it is\n");
    static u8 name[248];
    memcpy(name, "Wii", 4);
    int evn = n_ev;
    CHECK(cmd(HCI_CMD_WRITE_LOCAL_NAME, name, sizeof(name), NULL) && n_ev == evn,
          "a named controller (Nintendo's stack): goes down, nothing injected");
    name[0] = 0;
    CHECK(cmd(HCI_CMD_WRITE_LOCAL_NAME, name, 1, NULL) && n_ev == evn,
          "an empty name (libogc's): the same (all buffers are the stack's either way)");
    ev_rd = n_ev;

    printf("a game's stack sends to a device of its own\n");
    {
        title_now = 0x0001000053463845ULL;
        memcpy(name, "Wii", 4);
        cmd(HCI_CMD_WRITE_LOCAL_NAME, name, sizeof(name), NULL);
        /* (the event, its handle made the stack's in place) */
        u8 ce[2 + sizeof(hci_con_compl_ep)] = { HCI_EVENT_CON_COMPL, sizeof(hci_con_compl_ep), 0 };
        wr16(ce + 3, 0x0042);
        memset(ce + 5, 0x77, 6);
        ce[11] = HCI_LINK_ACL;
        hci_state_handle_hci_event_from_controller(ce, sizeof(ce));
        u16 v = rd16(ce + 3);
        u8 pl[4] = { 0x02, 0x01, 0x04, 0x00 };
        int evn2 = n_ev;
        CHECK(v != 0x0042 && acl_out(v, 0x0001, pl, 4) && n_ev == evn2,
              "its data goes to the controller (handle 0x%x), nothing reported done early", v);
        u8 dc[2 + sizeof(hci_discon_compl_ep)] = { HCI_EVENT_DISCON_COMPL, sizeof(hci_discon_compl_ep), 0 };
        wr16(dc + 3, 0x0042);
        dc[5] = 0x13;
        save_requests = 0;
        hci_state_handle_hci_event_from_controller(dc, sizeof(dc));
        CHECK(save_requests == 1 && links_gone == 1, "the device gone: the log saved (kept), its packets forgotten");
        u8 rj[7] = { 0 };
        cmd(HCI_CMD_REJECT_CON, rj, sizeof(rj), NULL);
        CHECK(save_requests == 2, "a connection the stack turns away: the log saved (kept)");
        ev_rd = n_ev;
    }

    printf("the stack looks for devices\n");
    present[0] = true;
    u8 inq[5] = { 0x00, 0x8b, 0x9e, 0x30, 0x00 };
    CHECK(cmd(HCI_CMD_INQUIRY, inq, 5, NULL), "its inquiry goes to the controller (real Wii Remotes)");
    command_status(HCI_CMD_INQUIRY);
    int ev0 = n_ev;
    ticks(50);
    CHECK(!devs[0].w && count_events(HCI_EVENT_CON_REQ, ev0) == 0,
          "a controller that wasn't pressed doesn't connect by itself meanwhile");
    devs[0].want_sync = true; /* PS */
    ticks(2);
    CHECK(devs[0].w != NULL, "PS: it gets a fake Wiimote");
    e = next_event(HCI_EVENT_INQUIRY_RESULT);
    CHECK(e && e[2] == 1 && !memcmp(e + 3, &FAKE_WIIMOTE_BDADDR(0), 6) && e[9] == 1 &&
              e[12] == WIIMOTE_HCI_CLASS_0 && e[13] == WIIMOTE_HCI_CLASS_1 &&
              e[14] == WIIMOTE_HCI_CLASS_2 && rd16(e + 15) == 0x3818,
          "which the inquiry finds (as a Wii Remote)");
    ticks(10);
    CHECK(count_events(HCI_EVENT_INQUIRY_RESULT, ev0) == 1, "once per inquiry");
    CHECK(count_events(HCI_EVENT_CON_REQ, ev0) == 0, "and it doesn't page the stack");

    bdaddr_t bd = FAKE_WIIMOTE_BDADDR(0);
    u8 rnr[10] = { 0 };
    memcpy(rnr, &bd, 6);
    rnr[6] = 1;
    CHECK(!cmd(HCI_CMD_REMOTE_NAME_REQ, rnr, sizeof(rnr), NULL), "its name asked");
    next_event(HCI_EVENT_COMMAND_STATUS);
    e = next_event(HCI_EVENT_REMOTE_NAME_REQ_COMPL);
    CHECK(e && e[2] == 0 && !strcmp((const char *)e + 9, "Nintendo RVL-CNT-01"),
          "it's called Nintendo RVL-CNT-01 (%s)", e ? (const char *)e + 9 : "");
    p[0] = 0;
    controller_event(HCI_EVENT_INQUIRY_COMPL, p, 1);

    printf("the stack connects to it\n");
    hci_create_con_cp cc = { .bdaddr = bd, .pkt_type = htole16(0xcc18), .page_scan_rep_mode = 1 };
    CHECK(!cmd(HCI_CMD_CREATE_CON, &cc, sizeof(cc), NULL), "Create_Connection is the fake Wiimote's");
    e = next_event(HCI_EVENT_COMMAND_STATUS);
    CHECK(e && e[2] == 0 && rd16(e + 4) == HCI_CMD_CREATE_CON, "Command Status");
    e = next_event(HCI_EVENT_CON_COMPL);
    CHECK(e && e[2] == 0 && !memcmp(e + 5, &bd, 6) && e[11] == HCI_LINK_ACL, "Connection Complete");
    u16 handle = e ? rd16(e + 3) : 0;
    u8 h[3];
    wr16(h, handle);
    CHECK(!cmd(HCI_CMD_AUTH_REQ, h, 2, NULL) && next_event(HCI_EVENT_AUTH_COMPL),
          "authentication succeeds");
    h[2] = 1;
    CHECK(!cmd(HCI_CMD_SET_CON_ENCRYPTION, h, 3, NULL) &&
              (e = next_event(HCI_EVENT_ENCRYPTION_CHANGE)) && e[2] == 0 && rd16(e + 3) == handle &&
              e[5] == 1,
          "encryption on");
    hci_switch_role_cp sr = { .bdaddr = bd, .role = 0 };
    CHECK(!cmd(HCI_CMD_SWITCH_ROLE, &sr, sizeof(sr), NULL) && next_event(HCI_EVENT_ROLE_CHANGE),
          "role switch");
    int acl0 = n_acl;
    ticks(5);
    int opened_by_fake = 0;
    for (int i = acl0; i < n_acl; i++)
        opened_by_fake += acls[i % 512].d[8] == L2CAP_CONNECT_REQ;
    CHECK(opened_by_fake == 0, "the fake Wiimote waits for the stack to open the channels");

    printf("SDP\n");
    u16 res;
    u16 sdp = open_channel(handle, L2CAP_PSM_SDP, 0x0041, &res);
    CHECK(sdp != 0, "the stack opens SDP");
    u8 ss[] = { 0x02, 0x00, 0x01, 0x00, 0x08, 0x35, 0x03, 0x19, 0x11, 0x24, 0x00, 0x01, 0x00 };
    acl_out(handle, sdp, ss, sizeof(ss));
    e = next_data(0x0041);
    CHECK(e && rd16(e + 4) == 14 && e[8] == 0x03 && be16(e + 9) == 0x0001 && be16(e + 11) == 9 &&
              be16(e + 15) == 1 && e[17] == 0 && e[18] == 1 && e[19] == 0 && e[20] == 0 && e[21] == 0,
          "service search: one record, 0x00010000");
    u16 cont = 0, total = 0;
    int pieces = 0;
    for (; pieces < 6; pieces++) {
        u8 ar[] = { 0x04, 0x00, (u8)(2 + pieces), 0x00, 0x11, 0x00, 0x01, 0x00, 0x00, 0x00, 0xf0,
                    0x35, 0x05, 0x0a, 0x00, 0x00, 0xff, 0xff, 0x02, (u8)(cont >> 8), (u8)cont };
        u16 alen = cont ? sizeof(ar) : sizeof(ar) - 2;
        if (!cont)
            ar[18] = 0;
        acl_out(handle, sdp, ar, alen);
        e = next_data(0x0041);
        if (!e || e[8] != 0x05 || be16(e + 9) != 2 + pieces)
            break;
        u16 plen = rd16(e + 4), count = be16(e + 13);
        total += count;
        const u8 *c = e + 8 + 5 + 2 + count;
        if (c[0] == 0) {
            pieces++;
            break;
        }
        cont = be16(c + 1);
        if (cont != total || 8 + plen != 8 + 5 + 2 + count + 3)
            break;
    }
    CHECK(pieces == 4 && total == 0x76 * 3 + 0x6d, "the HID record, in 4 pieces (%d, %d bytes)", pieces,
          total);
    u8 dr[4];
    wr16(dr, sdp);
    wr16(dr + 2, 0x0041);
    sig(handle, L2CAP_DISCONNECT_REQ, dr, 4);
    CHECK(next_signal(L2CAP_DISCONNECT_RSP) != NULL, "SDP closed");

    printf("HID channels\n");
    u16 cntl = open_channel(handle, L2CAP_PSM_HID_CNTL, 0x0042, &res);
    CHECK(cntl != 0, "the stack opens HID control");
    u8 again[4];
    wr16(again, L2CAP_PSM_HID_CNTL);
    wr16(again + 2, 0x0050);
    sig(handle, L2CAP_CONNECT_REQ, again, 4);
    e = next_signal(L2CAP_CONNECT_RSP);
    CHECK(e && rd16(e + 8) == L2CAP_NO_RESOURCES && rd16(e + 4) == 0, "a second one is refused");
    wr16(again, 0x0017);
    sig(handle, L2CAP_CONNECT_REQ, again, 4);
    e = next_signal(L2CAP_CONNECT_RSP);
    CHECK(e && rd16(e + 8) == L2CAP_PSM_NOT_SUPPORTED, "another PSM isn't supported");
    CHECK(devs[0].resumed == 0, "not up yet");
    u16 intr = open_channel(handle, L2CAP_PSM_HID_INTR, 0x0043, &res);
    CHECK(intr != 0, "the stack opens HID interrupt");
    ticks(1);
    CHECK(devs[0].resumed == 1, "the fake Wiimote is up: the controller gets its input");
    fake_wiimote_t *w0 = devs[0].w;
    CHECK(w0 && fake_wiimote_is_connected(w0), "connected");

    printf("sniff mode (WPAD before streaming to the speaker)\n");
    {
        hci_sniff_mode_cp sm = { .con_handle = htole16(handle), .max_interval = htole16(0x10),
                                 .min_interval = htole16(0x10) };
        CHECK(!cmd(HCI_CMD_SNIFF_MODE, &sm, sizeof(sm), NULL) &&
                  (e = next_event(HCI_EVENT_MODE_CHANGE)) && e[2] == 0 && rd16(e + 3) == handle &&
                  e[5] == 2,
              "Sniff_Mode answered: sniff mode");
        hci_exit_sniff_mode_cp xs = { .con_handle = htole16(handle) };
        int ev0 = n_ev;
        CHECK(!cmd(HCI_CMD_EXIT_SNIFF_MODE, &xs, sizeof(xs), NULL), "Exit_Sniff_Mode is the fake Wiimote's (not to the controller)");
        e = next_event(HCI_EVENT_COMMAND_STATUS);
        CHECK(e && e[2] == 0 && rd16(e + 4) == HCI_CMD_EXIT_SNIFF_MODE, "Command Status, success");
        e = next_event(HCI_EVENT_MODE_CHANGE);
        CHECK(e && e[2] == 0 && rd16(e + 3) == handle && e[5] == 0 && count_events(HCI_EVENT_MODE_CHANGE, ev0) == 1,
              "Mode Change: active");
    }

    printf("a command for a handle with no real connection\n");
    {
        u8 hp[2];
        wr16(hp, 0x0999);
        CHECK(!cmd(HCI_CMD_READ_RSSI, hp, 2, NULL), "not sent to the controller");
        e = next_event(HCI_EVENT_COMMAND_STATUS);
        CHECK(e && e[2] == 0x02 && rd16(e + 4) == HCI_CMD_READ_RSSI,
              "refused: Command Status, Unknown Connection ID");
    }

    printf("speaker\n");
    {
        u8 r[23];
        struct wiimote_output_report_enable_feature_t f = { 0 };
        struct wiimote_output_report_write_data_t wr = { 0 };
        struct wiimote_output_report_read_data_t rd = { 0 };
#define OUT(id, data, len) (r[0] = 0xA2, r[1] = (id), memcpy(r + 2, (data), (len)), acl_out(handle, intr, r, 2 + (len)))
#define SPK_WRITE(addr, ...)                                                                       \
    do {                                                                                           \
        u8 v_[] = { __VA_ARGS__ };                                                                 \
        memset(&wr, 0, sizeof(wr));                                                                \
        wr.space = ADDRESS_SPACE_I2C_BUS;                                                          \
        wr.slave_address = SPEAKER_I2C_ADDR;                                                       \
        wr.address = (addr);                                                                       \
        wr.size = sizeof(v_);                                                                      \
        memcpy(wr.data, v_, sizeof(v_));                                                           \
        OUT(OUTPUT_REPORT_ID_WRITE_DATA, &wr, sizeof(wr));                                         \
    } while (0)
        acl_rd = n_acl;
        f.enable = 1;
        OUT(OUTPUT_REPORT_ID_SPEAKER_ENABLE, &f, 1);
        CHECK(spk_on && spk_calls == 1, "0x14: the speaker is on");
        f.enable = 1;
        OUT(OUTPUT_REPORT_ID_SPEAKER_MUTE, &f, 1);
        CHECK(!spk_on && spk_calls == 2, "0x19: muted, off");
        /* Wii Remote speaker setup, as WPAD does it */
        SPK_WRITE(0x09, 0x01);
        SPK_WRITE(0x01, 0x08);
        SPK_WRITE(0x01, 0x00, 0x00, 0xD0, 0x07, 0x40, 0x00, 0x00); /* ADPCM, 3000 Hz, volume 0x40 */
        SPK_WRITE(0x08, 0x01);
        e = next_data(0x0043);
        CHECK(e && e[9] == INPUT_REPORT_ID_ACK && e[12] == OUTPUT_REPORT_ID_WRITE_DATA && e[13] == 0,
              "register writes ACKed");
        /* A chip that isn't there: no answer from it, and so an error, as from a
         * Wii Remote without a MotionPlus (The Last Story hangs up on zeros) */
        rd.space = ADDRESS_SPACE_I2C_BUS;
        rd.slave_address = 0x53;
        rd.address = 0x00F0;
        rd.size = 16;
        acl_rd = n_acl;
        OUT(OUTPUT_REPORT_ID_READ_DATA, &rd, sizeof(rd));
        e = next_data(0x0043);
        CHECK(e && e[9] == INPUT_REPORT_ID_READ_DATA_REPLY && e[12] >> 4 == ERROR_CODE_NACK, "no MotionPlus: a read of it fails");
        memset(&wr, 0, sizeof(wr));
        wr.space = ADDRESS_SPACE_I2C_BUS;
        wr.slave_address = 0x53;
        wr.address = 0x00FE;
        wr.size = 1;
        acl_rd = n_acl;
        OUT(OUTPUT_REPORT_ID_WRITE_DATA, &wr, sizeof(wr));
        e = next_data(0x0043);
        CHECK(e && e[9] == INPUT_REPORT_ID_ACK && e[13] == ERROR_CODE_NACK, "and a write to it");
        acl_rd = n_acl;
        u8 sd[21] = { 20 << 3, 0x77, 0xF0 };
        OUT(OUTPUT_REPORT_ID_SPEAKER_DATA, sd, 21);
        CHECK(spk_n == 0, "no samples while muted");
        f.enable = 0;
        OUT(OUTPUT_REPORT_ID_SPEAKER_MUTE, &f, 1);
        CHECK(spk_on && spk_calls == 3, "unmuted: on again");
        OUT(OUTPUT_REPORT_ID_SPEAKER_DATA, sd, 21);
        /* 0x7: +127 * 15 / 8 = 238, step 304; 0x7: +570 = 808, step 729; 0xF: -1366 = -558,
         * step 1748; 0x0: +218 = -340. At volume 0x40: halved. */
        CHECK(spk_n == 40 && spk_rate == 3000, "20 ADPCM bytes: 40 samples at 3000 Hz (%d, %u)", spk_n,
              spk_rate);
        CHECK(spk_samples[0] == 119 && spk_samples[1] == 404 && spk_samples[2] == -279 &&
                  spk_samples[3] == -170,
              "decoded, high nibble first, at the volume (%d %d %d %d)", spk_samples[0],
              spk_samples[1], spk_samples[2], spk_samples[3]);
        u8 sd2[4] = { 2 << 3, 0x77, 0x77, 0x77 };
        spk_n = 0;
        OUT(OUTPUT_REPORT_ID_SPEAKER_DATA, sd2, 4);
        CHECK(spk_n == 4, "the length in the report counts (%d)", spk_n);
        SPK_WRITE(0x08, 0x01);
        OUT(OUTPUT_REPORT_ID_SPEAKER_DATA, sd, 21);
        CHECK(spk_samples[0] == 119, "playing again restarts the decoder");
        rd.space = ADDRESS_SPACE_I2C_BUS;
        rd.slave_address = SPEAKER_I2C_ADDR;
        rd.address = 0x01;
        rd.size = 7;
        acl_rd = n_acl;
        OUT(OUTPUT_REPORT_ID_READ_DATA, &rd, sizeof(rd));
        e = next_data(0x0043);
        CHECK(e && e[9] == INPUT_REPORT_ID_READ_DATA_REPLY &&
                  ((const struct wiimote_input_report_read_data_t *)(e + 10))->error == 0 &&
                  ((const struct wiimote_input_report_read_data_t *)(e + 10))->size_minus_one == 6 &&
                  !memcmp(e + 15, (u8[]){ 0x00, 0x00, 0xD0, 0x07, 0x40, 0x00, 0x00 }, 7),
              "the registers read back");
        acl_rd = n_acl;
        OUT(OUTPUT_REPORT_ID_STATUS, (u8[]){ 0 }, 1);
        e = next_data(0x0043);
        CHECK(e && e[9] == INPUT_REPORT_ID_STATUS &&
                  ((const struct wiimote_input_report_status_t *)(e + 10))->speaker,
              "the status report says the speaker is on");
        SPK_WRITE(0x02, 0x40); /* 8-bit PCM: 12 MHz / 2000 */
        u8 pcm[4] = { 3 << 3, 0x80, 0x7F, 0x01 };
        OUT(OUTPUT_REPORT_ID_SPEAKER_DATA, pcm, 4);
        CHECK(spk_n == 3 && spk_rate == 6000 && spk_samples[0] == -128 * 0x40 &&
                  spk_samples[1] == 127 * 0x40 && spk_samples[2] == 0x40,
              "8-bit PCM at 6000 Hz");
        acl_rd = n_acl;
        SPK_WRITE(0x0A, 0x01);
        e = next_data(0x0043);
        CHECK(e && e[9] == INPUT_REPORT_ID_ACK && e[13] == ERROR_CODE_NACK, "beyond its registers: NACK");
        f.enable = 0;
        OUT(OUTPUT_REPORT_ID_SPEAKER_ENABLE, &f, 1);
        CHECK(!spk_on && spk_calls == 4, "0x14 off: off");
        spk_n = 0;
        OUT(OUTPUT_REPORT_ID_SPEAKER_DATA, sd, 21);
        CHECK(spk_n == 0, "no samples while it's off");
    }

    printf("a fake Wiimote nobody connects to\n");
    controller_event(HCI_EVENT_COMMAND_STATUS, (u8[]){ 0, 1, 0x01, 0x04 }, 4);
    present[1] = true;
    devs[1].want_sync = true;
    ticks(2);
    CHECK(devs[1].w != NULL && next_event(HCI_EVENT_INQUIRY_RESULT), "found");
    ticks(20 * 200 + 5);
    CHECK(devs[1].w == NULL, "no longer discoverable after 20 s (not again without a press)");
    devs[1].want_sync = true;
    ticks(2);
    CHECK(devs[1].w != NULL, "pressed again: discoverable again");
    controller_event(HCI_EVENT_INQUIRY_COMPL, p, 1);

    printf("no inquiry: fake Wiimotes connect by themselves again\n");
    ev0 = n_ev;
    ticks(3 * 200 + 5);
    CHECK(devs[1].w != NULL && devs[1].w->baseband_state != BASEBAND_STATE_DISCOVERABLE &&
              next_event(HCI_EVENT_CON_REQ) != NULL,
          "3 s after the last inquiry: no longer discoverable, a connection request");
    CHECK(w0 && fake_wiimote_is_connected(w0), "the one connected meanwhile stays connected");
    bdaddr_t bd1 = FAKE_WIIMOTE_BDADDR(1);
    hci_create_con_cp cc1 = { .bdaddr = bd1 };
    CHECK(cmd(HCI_CMD_CREATE_CON, &cc1, sizeof(cc1), NULL),
          "a late Create_Connection goes to the controller (which can't find it)");

    printf("page scan kept on for the DS4s\n");
    listed = 1;
    p[0] = 0x01;
    cmd(HCI_CMD_WRITE_SCAN_ENABLE, p, 1, sent);
    CHECK(sent[3] == 0x03 && !hci_can_request_connection(),
          "the controller pages-scans; the stack's setting is still off");
    listed = 0;
    p[0] = 0x00;
    cmd(HCI_CMD_WRITE_SCAN_ENABLE, p, 1, sent);
    CHECK(sent[3] == 0x00, "not without DS4s");

    printf("%s: %d failure(s)\n", fails ? "FAILED" : "PASSED", fails);
    return fails != 0;
}
