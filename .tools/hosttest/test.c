/* Host test for source/bt_ds4.c: a simulated controller, DS4 and software stack. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

#include "bt_ds4.h"
#include "driver_api.h"
#include "input_device.h"
#include "utils.h"

/* Every tick counted: the dongle's clock (Read_Clock, 3200 a second) runs
 * from it, 16 a tick, unless clock_per_tick says otherwise */
static unsigned sim_ticks, clock_per_tick = 16, sim_clock;
static void tick(void) { sim_ticks++; sim_clock += clock_per_tick; bt_ds4_tick(); }
#define bt_ds4_tick tick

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

static u16 rd16_(const u8 *p) { return p[0] | p[1] << 8; }
#define rd16 rd16_
static void wr16(u8 *p, u16 v) { p[0] = v; p[1] = v >> 8; }

/* ---- fake Wiimote layer ---- */
static egc_input_device_t *dev;
static int added, removed;
static int no_room;
bool input_device_add(egc_input_device_t *d)
{
    if (no_room)
        return false;
    dev = d;
    added++;
    return true;
}
static int log_stuck, log_slow, log_saves, log_resumed;
static int log_rate = -1, log_rate_reg, log_dropped = -1, log_wins, log_kept = -1, log_cfg = -1;
static int log_fmt, log_st_b = -1, log_st_c;
void dbglog(u8 code, u8 a, u16 b, u16 c)
{
    (void)a;
    log_stuck += code == 43 && b != 0 && b != 0x400;
    log_resumed += code == 43 && b == 0x400;
    log_slow += code == 43 && b == 0;
    if (code == 49) { log_rate = b; log_rate_reg = c; }
    if (code == 44 && (b & 0xff) == 6) log_fmt = c;
    if (code == 54 && a == 3) { log_st_b = b; log_st_c = c; }
    if (code == 48) log_dropped = b;
    if (code == 50) {
        log_wins++;
        if (c == 0xFFFF) log_kept = a & 0x3f;
        else log_cfg = a & 0x3f;
        if (getenv("SHOW_WIN")) printf("  [win cfg %d kept %d: %u B/s, bound %d, inputs %d]\n",
                                       a & 0x3f, (a >> 6) & 1, b, (c >> 8) * 2, (c & 0xff) * 4);
    }
}
static int log_kept_saves;
int dbglog_save(bool keep) { log_kept_saves += keep; log_saves++; return 1; }
static u16 log_notes[8];
void dbglog_note(u8 idx, u16 val) { log_notes[idx] = val; }
void input_device_handle_removed(egc_input_device_t *d, void *u)
{
    (void)u;
    removed++;
    if (dev == d)
        dev = NULL;
}

/* ---- platform: what bt_ds4 sends ---- */
typedef struct { u8 d[160]; u16 len; const u8 *ref; } pkt_t;
static pkt_t hci_out[256], acl_out[1024];
static int n_hci, n_acl, acl_rd;
static int send_fail;
static int released;
int bt_ds4_platform_send_hci_command(const void *d, u16 len)
{
    if (send_fail) return -1;
    memcpy(hci_out[n_hci % 256].d, d, len);
    hci_out[n_hci % 256].len = len;
    n_hci++;
    return 0;
}
static int acl_len_max; /* the longest ACL packet sent, header included */
int bt_ds4_platform_send_acl(const void *d, u16 len)
{
    if (send_fail) return -1;
    if (len > acl_len_max) acl_len_max = len;
    memcpy(acl_out[n_acl % 1024].d, d, len);
    acl_out[n_acl % 1024].len = len;
    acl_out[n_acl % 1024].ref = NULL;
    n_acl++;
    return 0;
}
static int free_msgs = 8;
int bt_ds4_platform_free_msgs(void) { return free_msgs; }
void bt_ds4_platform_release_held_commands(void) { released++; }
static int held_dropped;
void bt_ds4_platform_drop_held_acl(u16 h) { held_dropped += h == 0x0050; }
static bool host_page_scan = true;
bool bt_ds4_platform_host_page_scan(void) { return host_page_scan; }
static pkt_t *last_hci(void) { return &hci_out[(n_hci - 1) % 256]; }

/* ---- controller events ---- */
static int event(u8 code, const u8 *params, u8 plen, u8 *out)
{
    static u8 buf[260];
    buf[0] = code; buf[1] = plen;
    memcpy(buf + 2, params, plen);
    int r = bt_ds4_filter_hci_event(buf, 2 + plen);
    if (out) memcpy(out, buf, 2 + plen);
    return r;
}
static int cmd_status(u16 op, u8 status)
{
    u8 p[4] = { status, 1, 0, 0 };
    wr16(p + 2, op);
    return event(0x0F, p, 4, NULL);
}
static int cmd_complete(u16 op)
{
    u8 p[4] = { 1, 0, 0, 0 };
    wr16(p + 1, op);
    return event(0x0E, p, 4, NULL);
}
static int con_req(const u8 *bd)
{
    u8 p[10];
    memcpy(p, bd, 6); p[6] = 0x08; p[7] = 0x05; p[8] = 0x00; p[9] = 1;
    return event(0x04, p, 10, NULL);
}
static int supervision_set, supervision_ok, pkt_type_set, pkt_type_ok, qos_set, qos_ok;
static u16 pkt_type_answer = 0xCC18; /* what the controller says it changed to */
static int pkt_type_answered; /* hci_out[] index up to which they were answered */
/* Answer the Change_Packet_Type commands sent: Command Status, then the event */
static void answer_pkt_type(void)
{
    for (; pkt_type_answered < n_hci; pkt_type_answered++) {
        const u8 *d = hci_out[pkt_type_answered % 256].d;
        if (rd16(d) == 0x0807) { /* QoS_Setup: granted as asked */
            u8 ev[21];
            qos_set++;
            qos_ok += d[2] == 20 && d[6] == 2 && rd16(d + 15) == 2500;
            ev[0] = 0;
            memcpy(ev + 1, d + 3, 2);
            memcpy(ev + 3, d + 5, 18);
            pkt_type_answered++;
            cmd_status(0x0807, 0);
            event(0x0D, ev, 21, NULL);
            pkt_type_answered--;
            continue;
        }
        if (rd16(d) != 0x040F)
            continue;
        pkt_type_set++;
        pkt_type_ok += d[2] == 4 && rd16(d + 5) == 0xCC18;
        u8 ev[5] = { 0 };
        memcpy(ev + 1, d + 3, 2);
        wr16(ev + 3, pkt_type_answer);
        pkt_type_answered++;
        cmd_status(0x040F, 0);
        event(0x1D, ev, 5, NULL);
        pkt_type_answered--;
    }
}
static int con_compl(const u8 *bd, u16 handle, u8 status)
{
    u8 p[11];
    p[0] = status; wr16(p + 1, handle); memcpy(p + 3, bd, 6); p[9] = 1; p[10] = 0;
    int h = n_hci;
    int r = event(0x03, p, 11, NULL);
    /* A DS4's connection gets a short link supervision timeout and multi-slot
     * packets: answer them */
    for (int i = h; i < n_hci; i++) {
        const u8 *d = hci_out[i % 256].d;
        if (rd16(d) == 0x0C37) {
            supervision_set++;
            supervision_ok += d[2] == 4 && rd16(d + 3) == handle && rd16(d + 5) == 0x0C80;
            pkt_type_answered = n_hci;
            cmd_complete(0x0C37);
            bt_ds4_tick();
            answer_pkt_type();
            bt_ds4_tick(); /* then QoS_Setup */
            answer_pkt_type();
        }
    }
    return r;
}
static int discon_compl(u16 handle)
{
    u8 p[4] = { 0, 0, 0, 0x13 };
    wr16(p + 1, handle);
    return event(0x05, p, 4, NULL);
}

/* ---- simulated DS4 (L2CAP peer) ---- */
static u16 ds4_handle;
typedef struct { u16 psm, mine, theirs; int open, closed, cfg_in, cfg_out; } dch_t;
static dch_t dch[32];
static int ndch;
static u8 ds4_ident = 0x80;
static int outputs, get_reports, refuse_psm;
static u8 last_output[80];
static int last_output_len;
static int rumble_on_outputs;
/* Audio reports (0x14), whole */
static u8 last_audio[470];
static int audio_reports, audio_bad, audio_frags_max, audio_cut, audio_cut_prev;
static u16 audio_counter_prev;
static bool audio_new_conn; /* a new connection's counter starts again */
static FILE *sbc_out;
static int audio_nf_prev = 4, audio_nf_last;
static u8 sbc_crc8(u8 crc, const u8 *p, int n)
{
    while (n--) {
        crc ^= *p++;
        for (int k = 0; k < 8; k++)
            crc = (crc & 0x80) ? (crc << 1) ^ 0x1D : crc << 1;
    }
    return crc;
}
/* L2CAP reassembly of the Wii's fragmented frames */
static u8 reasm[600];
static int reasm_len, reasm_total, reasm_frags;
static int delay_rsp_psm; /* hold back our answer to the Wii's request for this PSM */
static u8 delayed_rsp[16];
static int have_delayed;

static void ds4_send(u16 cid, const u8 *pl, u16 plen)
{
    u8 buf[200];
    wr16(buf, ds4_handle | 0x2000);
    wr16(buf + 2, plen + 4);
    wr16(buf + 4, plen);
    wr16(buf + 6, cid);
    memcpy(buf + 8, pl, plen);
    bool r = bt_ds4_filter_acl_in(buf, plen + 8);
    if (!r) printf("  (DS4 packet not consumed!)\n");
}
static void ds4_sig(u8 code, u8 id, const u8 *d, u16 len)
{
    u8 b[64];
    b[0] = code; b[1] = id; wr16(b + 2, len);
    memcpy(b + 4, d, len);
    ds4_send(1, b, 4 + len);
}
static dch_t *dch_by_mine(u16 c)
{
    for (int i = 0; i < ndch; i++)
        if (dch[i].mine == c && !dch[i].closed) return &dch[i];
    return NULL;
}
static dch_t *ds4_open(u16 psm) /* the DS4 opens a channel */
{
    dch_t *c = &dch[ndch++];
    memset(c, 0, sizeof(*c));
    c->psm = psm; c->mine = 0x40 + ndch;
    u8 d[4]; wr16(d, psm); wr16(d + 2, c->mine);
    ds4_sig(0x02, ds4_ident++, d, 4);
    return c;
}
static void ds4_config(dch_t *c)
{
    u8 d[4]; wr16(d, c->theirs); wr16(d + 2, 0);
    ds4_sig(0x04, ds4_ident++, d, 4);
}
static int pump(void) /* process what the Wii sent; returns packets processed */
{
    int n = 0;
    while (acl_rd < n_acl) {
        pkt_t *k = &acl_out[acl_rd++ % 1024];
        n++;
        const u8 *pk = k->ref ? k->ref : k->d;
        u16 h = rd16(pk) & 0xfff, pb = rd16(pk) >> 12, dlen = rd16(pk + 2);
        if (h != ds4_handle) continue;
        if (dlen + 4 != k->len) { printf("  (ACL length %d in a packet of %d)\n", dlen, k->len); audio_bad++; }
        if (pb == 1) { /* continuation */
            if (!reasm_total || reasm_len + dlen > reasm_total) { printf("  (stray continuation)\n"); audio_bad++; continue; }
            memcpy(reasm + reasm_len, pk + 4, dlen); reasm_len += dlen; reasm_frags++;
            if (reasm_len < reasm_total) continue;
        } else {
            if (reasm_total) audio_cut++; /* (dropped, as a receiver does) */
            memcpy(reasm, pk + 4, dlen); reasm_len = dlen; reasm_frags = 1;
            reasm_total = rd16(pk + 4) + 4;
            if (reasm_len < reasm_total) continue;
        }
        reasm_total = 0;
        if (reasm_frags > audio_frags_max) audio_frags_max = reasm_frags;
        u16 plen = rd16(reasm), cid = rd16(reasm + 2);
        u8 *p = reasm + 4;
        if (cid != 1) {
            dch_t *c = dch_by_mine(cid);
            if (!c) { printf("  (data on unknown cid 0x%x)\n", cid); continue; }
            if (c->psm == 0x13 && p[0] == 0xA2 && p[1] >= 0x12 && p[1] <= 0x14) {
                audio_reports++;
                memcpy(last_audio, p, plen < sizeof(last_audio) ? plen : sizeof(last_audio));
                u32 crc = crc32(0, p, plen - 4);
                u16 counter = rd16(p + 4);
                int rlen = p[1] == 0x14 ? 270 : p[1] == 0x13 ? 206 : 142, end = 1 + rlen - 4;
                bool ok = plen == 1 + rlen && p[2] == 0x40 && p[3] == 0xA0 && p[6] == 0x02 &&
                          crc == (u32)(p[end] | p[end + 1] << 8 | p[end + 2] << 16 | (u32)p[end + 3] << 24) &&
                          (audio_reports == 1 || audio_new_conn || counter == (u16)(audio_counter_prev + audio_nf_prev) ||
                           /* (after a report cut short, the next one's counter skips it) */
                           (audio_cut != audio_cut_prev && !((u16)(counter - audio_counter_prev) % audio_nf_prev)));
                audio_cut_prev = audio_cut;
                audio_new_conn = false;
                /* SBC frames of bitpool 25, each's CRC: 4 in 0x14, 3 in 0x13, 2 in 0x12 */
                int nf = 0, off = 7;
                while (off + 13 <= end && p[off] == 0x9C) {
                    const u8 *f = p + off;
                    ok &= f[1] == 0x3F && f[2] == 25 && f[4] == 0xFE && off + 63 <= end &&
                          f[3] == sbc_crc8(sbc_crc8(0x0F, f + 1, 2), f + 4, 9);
                    if (sbc_out) fwrite(f, 1, 63, sbc_out);
                    off += 63;
                    nf++;
                }
                ok &= nf == p[1] - 0x10;
                audio_nf_last = nf;
                for (int i = off; i < end; i++) ok &= p[i] == 0;
                if (!ok) { printf("  (bad audio report %d)\n", audio_reports); audio_bad++; }
                audio_counter_prev = counter;
                audio_nf_prev = nf ? nf : 4;
            } else if (c->psm == 0x13 && p[0] == 0xA2) {
                outputs++; last_output_len = plen; memcpy(last_output, p, plen < 80 ? plen : 80);
                rumble_on_outputs += p[7] != 0;
                if (plen != 79 || crc32(0, p, 75) != (u32)(p[75] | p[76] << 8 | p[77] << 16 | (u32)p[78] << 24)) {
                    printf("  (bad output report CRC)\n"); audio_bad++;
                }
            } else if (c->psm == 0x11 && p[0] == 0x43) get_reports++;
            continue;
        }
        while (plen >= 4) {
            u8 code = p[0], id = p[1]; u16 l = rd16(p + 2); u8 *d = p + 4;
            switch (code) {
            case 0x02: { /* the Wii opens a channel */
                u16 psm = rd16(d), scid = rd16(d + 2);
                u8 r[8];
                if (psm == refuse_psm) {
                    wr16(r, 0); wr16(r + 2, scid); wr16(r + 4, 0x0003); wr16(r + 6, 0);
                    ds4_sig(0x03, id, r, 8);
                    break;
                }
                dch_t *c = &dch[ndch++];
                memset(c, 0, sizeof(*c));
                c->psm = psm; c->mine = 0x40 + ndch; c->theirs = scid;
                wr16(r, c->mine); wr16(r + 2, scid); wr16(r + 4, 0); wr16(r + 6, 0);
                if (psm == delay_rsp_psm) {
                    delayed_rsp[0] = id; memcpy(delayed_rsp + 1, r, 8); have_delayed = 1;
                    break;
                }
                ds4_sig(0x03, id, r, 8);
                ds4_config(c);
                break;
            }
            case 0x03: { /* answer to our request */
                u16 dcid = rd16(d), scid = rd16(d + 2), res = rd16(d + 4);
                dch_t *c = dch_by_mine(scid);
                if (c && res == 0) { c->theirs = dcid; ds4_config(c); }
                break;
            }
            case 0x04: { /* the Wii configures our channel */
                dch_t *c = dch_by_mine(rd16(d));
                u8 r[6];
                wr16(r, c ? c->theirs : 0); wr16(r + 2, 0); wr16(r + 4, 0);
                ds4_sig(0x05, id, r, 6);
                if (c) { c->cfg_in = 1; if (c->cfg_out) c->open = 1; }
                break;
            }
            case 0x05: { /* answer to our configuration */
                dch_t *c = dch_by_mine(rd16(d));
                if (c) { c->cfg_out = 1; if (c->cfg_in) c->open = 1; }
                break;
            }
            case 0x06: { /* the Wii closes a channel */
                dch_t *c = dch_by_mine(rd16(d));
                ds4_sig(0x07, id, d, 4);
                if (c) c->closed = 1;
                break;
            }
            }
            p += 4 + l; plen -= 4 + l;
        }
    }
    return n;
}
/* The controller reports completed packets for everything sent so far */
static int completed_unreported;
static int clk_seen;
static void run(void)
{
    /* Read_Clock answered */
    if (n_hci != clk_seen && rd16(last_hci()->d) == 0x1407) {
        u8 p[12] = { 1, 0x07, 0x14, 0, 0, 0, sim_clock, sim_clock >> 8, sim_clock >> 16, sim_clock >> 24 & 0x0F };
        clk_seen = n_hci;
        event(0x0E, p, 12, NULL);
    }
    for (int i = 0; i < 50; i++) {
        int n = pump();
        completed_unreported += n;
        if (completed_unreported) {
            u8 p[5] = { 1, 0, 0, 0, 0 };
            wr16(p + 1, ds4_handle); wr16(p + 3, completed_unreported);
            int r = event(0x13, p, 5, NULL);
            if (r != 0) printf("  (completed packets event for the DS4 not consumed)\n");
            completed_unreported = 0;
        }
        if (!n) break;
    }
}
/* Process one packet the Wii sent; its completion reported by run_completions() */
static int pump_one(void)
{
    int keep = n_acl;
    n_acl = acl_rd + 1;
    int n = pump();
    n_acl = keep;
    return n;
}
static void run_completions(void)
{
    if (completed_unreported) {
        u8 p[5] = { 1, 0, 0, 0, 0 };
        wr16(p + 1, ds4_handle); wr16(p + 3, completed_unreported);
        event(0x13, p, 5, NULL);
        completed_unreported = 0;
    }
}
static void reset_ds4_sim(void)
{
    ndch = 0; acl_rd = n_acl; outputs = get_reports = 0; refuse_psm = 0; delay_rsp_psm = 0;
    have_delayed = 0; completed_unreported = 0;
}
static int count_open(u16 psm)
{
    int n = 0;
    for (int i = 0; i < ndch; i++)
        if (dch[i].psm == psm && dch[i].open && !dch[i].closed) n++;
    return n;
}
static int input(const u8 *rep, int len) /* on the open interrupt channel */
{
    for (int i = ndch - 1; i >= 0; i--)
        if (dch[i].psm == 0x13 && dch[i].open && !dch[i].closed) {
            ds4_send(dch[i].theirs, rep, len);
            return 1;
        }
    printf("  (no interrupt channel)\n");
    return 0;
}
/* The speaker muted, and what was queued played out (SPK_LINGER_TICKS) */
#define SPK_OFF(dev)                                                                               \
    do {                                                                                           \
        bt_ds4_speaker_enable(dev, false);                                                         \
        for (int i_ = 0; i_ <= 100; i_++) { bt_ds4_tick(); run(); }                                \
    } while (0)
static int full_report(u8 *r, u8 lx, u8 ly, u8 b4, u8 b5, u8 b6)
{
    memset(r, 0, 79);
    r[0] = 0xA1; r[1] = 0x11; r[2] = 0xC0;
    u8 *d = r + 4;
    d[0] = lx; d[1] = ly; d[2] = 0x80; d[3] = 0x80; d[4] = b4; d[5] = b5; d[6] = b6;
    wr16(d + 18, (u16)-8192); /* 1 g on X (DS4 axis) */
    wr16(d + 20, 8192); wr16(d + 22, 4096); /* 1 g up out of the face, 0.5 g to the player */
    d[34] = 0x80; d[38] = 0x80; /* no touches */
    return 79;
}
static void connect_sdp_first(const u8 *bd, u16 handle)
{
    reset_ds4_sim();
    ds4_handle = handle;
    audio_new_conn = true;
    con_req(bd);
    cmd_status(0x0409, 0);
    con_compl(bd, handle, 0);
    ds4_open(0x01);
    run();
    /* settled: its first full report, and 1.5 s (before that, no sound) */
    if (dev) {
        u8 rep[79];
        input(rep, full_report(rep, 0x80, 0x80, 0x08, 0, 0));
        for (int t = 0; t < 300; t++) { bt_ds4_tick(); run(); }
    }
}

int main(void)
{
    /* (Wii U Pro Controllers have their own test: pro_test.c) */
    bt_ds4_pro_enable(false);
    const u8 mac1[6] = { 0x8C, 0x41, 0xF2, 0x7F, 0xB6, 0x12 }, mac2[6] = { 0xA4, 0xAE, 0x11, 0xDE, 0xB4, 0xCE };
    u8 bd1[6], bd2[6], other[6] = { 1, 2, 3, 4, 5, 6 };
    for (int i = 0; i < 6; i++) { bd1[i] = mac1[5 - i]; bd2[i] = mac2[5 - i]; }
    u8 list[16] = { 0, 0, 0, 2 };
    memcpy(list + 4, mac1, 6); memcpy(list + 10, mac2, 6);
    u8 buf[300];
    int r;

    printf("list\n");
    bt_ds4_init();
    CHECK(bt_ds4_load_list(mac1, 6) == 1, "legacy single-MAC file");
    u8 bad[10] = { 0xff, 0xff, 0xff, 0xff };
    CHECK(bt_ds4_load_list(bad, 10) < 0 && bt_ds4_num_listed() == 0, "invalid count rejected");
    CHECK(bt_ds4_load_list(list, 15) < 0, "truncated list rejected");
    CHECK(bt_ds4_load_list(list, 16) == 2, "two controllers listed");

    printf("other devices are untouched\n");
    r = con_req(other);
    CHECK(r == 12 && n_hci == 0, "connection request from a Wiimote passes through (%d)", r);
    r = con_compl(other, 0x0C, 0);
    CHECK(r == 13, "its connection complete passes through");
    u8 ms[3] = { 0x0C, 0x00, 5 };
    CHECK(event(0x1B, ms, 3, NULL) == 5, "its max slot change passes through");

    printf("connection\n");
    r = con_req(bd1);
    CHECK(r == 0, "DS4 connection request consumed");
    CHECK(n_hci == 1 && rd16(last_hci()->d) == 0x0409 && !memcmp(last_hci()->d + 3, bd1, 6) &&
              last_hci()->d[9] == 0x00, "accepted (Accept_Connection_Request, role master)");
    CHECK(bt_ds4_hci_command_busy(), "the software stack's commands wait meanwhile");
    r = cmd_status(0x0409, 0);
    CHECK(r == 0 && !bt_ds4_hci_command_busy() && released == 1, "its Command Status consumed, held commands released");
    u8 rc[8] = { 0 };
    memcpy(rc + 1, bd1, 6);
    CHECK(event(0x12, rc, 8, NULL) == 0, "role change consumed");
    CHECK(con_compl(bd1, 0x0B, 0) == 0, "connection complete consumed");
    CHECK(event(0x17, bd1, 6, NULL) == 0, "link key request consumed");
    u8 zero[16] = { 0 };
    CHECK(rd16(last_hci()->d) == 0x040B && last_hci()->d[2] == 22 && !memcmp(last_hci()->d + 3, bd1, 6) &&
              !memcmp(last_hci()->d + 9, zero, 16), "answered with the zero link key");
    CHECK(cmd_complete(0x040B) == 0, "its Command Complete consumed");
    CHECK(cmd_complete(0x0C03) == 6, "the software stack's Command Complete passes through");
    u8 ms2[3] = { 0x0B, 0x00, 5 };
    CHECK(event(0x1B, ms2, 3, NULL) == 0, "the DS4's max slot change consumed");
    u8 enc[4] = { 0, 0x0B, 0, 1 };
    CHECK(event(0x08, enc, 4, NULL) == 0, "the DS4's encryption change consumed");

    printf("HID setup (the DS4 opens SDP, we open control and interrupt)\n");
    reset_ds4_sim();
    ds4_handle = 0x0B;
    ds4_open(0x01);
    run();
    CHECK(count_open(0x01) == 1 && count_open(0x11) == 1 && count_open(0x13) == 1, "SDP, control and interrupt open");
    CHECK(added == 1 && dev && dev->connection == EGC_CONNECTION_BT, "input device added");
    CHECK(dev && dev->desc->num_touch_points == 2 && dev->desc->num_accelerometers == 1, "with touchpad and accelerometer");
    CHECK(get_reports == 1, "calibration requested (switches it to full reports)");
    CHECK(outputs == 1 && last_output_len == 79 && last_output[1] == 0x11 && last_output[2] == 0xC0,
          "output report sent on the interrupt channel");
    uLong crc = crc32(0, last_output, 75);
    u32 got = last_output[75] | last_output[76] << 8 | last_output[77] << 16 | (u32)last_output[78] << 24;
    CHECK(crc == got, "its CRC32 is right");
    CHECK(last_output[9] == 0 && last_output[10] == 0 && last_output[11] == 32, "player 1's blue light bar, the first DS4's");

    printf("completed packets\n");
    u8 nc[9] = { 2, 0x0B, 0, 3, 0, 0x0C, 0, 2, 0 };
    r = event(0x13, nc, 9, buf);
    CHECK(r == 7 && buf[1] == 5 && buf[2] == 1 && rd16(buf + 3) == 0x0C && rd16(buf + 5) == 2,
          "the DS4's entry removed, the Wiimote's kept");
    u8 nc2[9] = { 2, 0x0C, 0, 1, 0, 0x0D, 0, 1, 0 };
    CHECK(event(0x13, nc2, 9, NULL) == 11, "unchanged without DS4 entries");

    printf("input\n");
    u8 rep[80];
    int before_full = outputs;
    input(rep, full_report(rep, 0xFF, 0x00, 0x08 | 0x20 | 0x80, 0x01 | 0x20, 0x01));
    run();
    CHECK(outputs == before_full + 1 && last_output[11] == 32,
          "the first full report: the output report again, the light bar's blue in it (the DS4 dropped the early one)");
    u32 b = dev->state.gamepad.buttons;
    CHECK(b == (BIT(EGC_GAMEPAD_BUTTON_SOUTH) | BIT(EGC_GAMEPAD_BUTTON_NORTH) | BIT(EGC_GAMEPAD_BUTTON_LEFT_SHOULDER) |
                BIT(EGC_GAMEPAD_BUTTON_START) | BIT(EGC_GAMEPAD_BUTTON_GUIDE)),
          "cross, triangle, L1, OPTIONS, PS (0x%x)", b);
    CHECK(dev->state.gamepad.axes[EGC_GAMEPAD_AXIS_LEFTX] > 32000 && dev->state.gamepad.axes[EGC_GAMEPAD_AXIS_LEFTY] > 32000,
          "left stick right and up (%d, %d)", dev->state.gamepad.axes[0], dev->state.gamepad.axes[1]);
    CHECK(dev->state.gamepad.accelerometer[0].x == 4096 && dev->state.gamepad.accelerometer[0].y == -2048 &&
              dev->state.gamepad.accelerometer[0].z == 4096,
          "accelerometer in Wiimote axes (%d, %d, %d)", dev->state.gamepad.accelerometer[0].x,
          dev->state.gamepad.accelerometer[0].y, dev->state.gamepad.accelerometer[0].z);
    CHECK(dev->state.gamepad.touch_points[0].x == -1, "no touch");
    input(rep, full_report(rep, 0x80, 0x80, 0x08, 0x10 | 0x20, 0));
    run();
    CHECK(outputs == before_full + 1, "the next full reports don't send it again");
    {
        int at[3], n = 0, o = outputs;
        for (int t = 1; t <= 400; t++) {
            tick();
            if (t % 4 == 0) /* (it goes on reporting) */
                input(rep, full_report(rep, 0x80, 0x80, 0x08, 0x10 | 0x20, 0));
            run();
            if (outputs != o && n < 3)
                at[n++] = t;
            o = outputs;
        }
        CHECK(outputs == before_full + 4 && n == 3 && at[0] == 20 && at[1] == 100 && at[2] == 300 &&
                  last_output[11] == 32,
              "then again 0.1, 0.5 and 1.5 s later, blue each time (a DS4 v2 drops the first): %d, at %d %d %d",
              outputs - before_full, n > 0 ? at[0] : 0, n > 1 ? at[1] : 0, n > 2 ? at[2] : 0);
    }
    CHECK(dev->state.gamepad.buttons == (BIT(EGC_GAMEPAD_BUTTON_BACK) | BIT(EGC_GAMEPAD_BUTTON_START)),
          "Share + Options (the log save combo, input_device.c's)");
    full_report(rep, 0x80, 0x80, 0x08, 0, 0x02);
    rep[4 + 34] = 0x05; /* finger 1 touching at (960, 470) */
    rep[4 + 35] = 960 & 0xff; rep[4 + 36] = (960 >> 8) | ((470 & 0xf) << 4); rep[4 + 37] = 470 >> 4;
    input(rep, 79);
    CHECK(dev->state.gamepad.touch_points[0].x == 960 * 0x7fff / 1920 && dev->state.gamepad.touch_points[0].y == 470 * 0x7fff / 940,
          "touch at the centre (%d, %d)", dev->state.gamepad.touch_points[0].x, dev->state.gamepad.touch_points[0].y);
    CHECK(dev->state.gamepad.buttons == BIT(EGC_GAMEPAD_BUTTON_TOUCHPAD), "touchpad click");
    u8 basic[12] = { 0xA1, 0x01, 0x00, 0x80, 0x80, 0x80, 0x04, 0, 0, 0, 0, 0 };
    input(basic, 12);
    CHECK(dev->state.gamepad.buttons == BIT(EGC_GAMEPAD_BUTTON_DPAD_DOWN) && dev->state.gamepad.axes[0] < -32000,
          "basic 0x01 report (d-pad down, stick left)");
    /* the same report split over two ACL packets */
    full_report(rep, 0x80, 0x80, 0x08 | 0x40, 0, 0);
    {
        u16 cid = 0;
        for (int i = ndch - 1; i >= 0; i--) if (dch[i].psm == 0x13 && dch[i].open) { cid = dch[i].theirs; break; }
        u8 f[100];
        wr16(f, 0x0B | 0x2000); wr16(f + 2, 4 + 30); wr16(f + 4, 79); wr16(f + 6, cid); memcpy(f + 8, rep, 30);
        CHECK(bt_ds4_filter_acl_in(f, 8 + 30), "first fragment consumed");
        wr16(f, 0x0B | 0x1000); wr16(f + 2, 49); memcpy(f + 4, rep + 30, 49);
        CHECK(bt_ds4_filter_acl_in(f, 4 + 49) && dev->state.gamepad.buttons == BIT(EGC_GAMEPAD_BUTTON_EAST),
              "reassembled from two fragments (circle)");
    }
    u8 wm[12] = { 0x0C, 0x20, 8, 0, 4, 0, 0x41, 0, 0xA1, 0x30, 0, 0 };
    CHECK(!bt_ds4_filter_acl_in(wm, 12), "a Wiimote's data passes through");

    printf("LEDs and rumble\n");
    int o = outputs;
    dev->driver->set_leds(dev, 0x2);
    run();
    CHECK(outputs == o + 1 && last_output[9] == 32 && last_output[10] == 0 && last_output[11] == 0, "player 2: red");
    dev->driver->set_leds(dev, 0x9);
    run();
    CHECK(last_output[9] == 0 && last_output[10] == 0 && last_output[11] == 32, "LEDs 1 and 4: the first's colour, blue");
    dev->driver->set_leds(dev, 0x8);
    run();
    CHECK(last_output[9] == 32 && last_output[10] == 0 && last_output[11] == 32, "player 4: pink");
    dev->driver->set_rumble(dev, true);
    run();
    CHECK(last_output[7] == 0xFF && last_output[8] == 0x60, "rumble on: both motors");
    dev->driver->set_rumble(dev, false);
    run();
    CHECK(last_output[7] == 0, "rumble off");
    /* many updates without completions: no more than six packets in flight */
    int before = n_acl;
    for (int i = 0; i < 10; i++) dev->driver->set_rumble(dev, i & 1);
    CHECK(n_acl - before <= 8, "at most eight output reports in flight (%d)", n_acl - before);
    run();
    for (int i = 0; i < 3; i++) { bt_ds4_tick(); run(); }
    CHECK(last_output[7] == 0xFF, "the latest state is sent once packets complete");
    CHECK(bt_ds4_reserve_acl_buffers(8, 339) == 6 && bt_ds4_reserve_acl_buffers(10, 339) == 8 &&
          bt_ds4_reserve_acl_buffers(3, 339) == 1 && bt_ds4_reserve_acl_buffers(255, 339) == 17,
          "the most of the controller's ACL buffers the DS4s use: all but 2 (half at least), at most 17");
    bt_ds4_reserve_acl_buffers(3, 339); /* 1 kept: one packet of ours in flight at most */
    before = n_acl;
    for (int i = 0; i < 10; i++) dev->driver->set_rumble(dev, i & 1);
    CHECK(n_acl - before == 1, "no more in flight than the buffers kept (%d)", n_acl - before);
    run();
    for (int i = 0; i < 3; i++) { bt_ds4_tick(); run(); }
    CHECK(last_output[7] == 0xFF, "and the latest state still gets there");
    bt_ds4_reserve_acl_buffers(255, 339);

    /* the game's stack's own packets: they share the controller's buffers with ours */
    {
        CHECK(bt_ds4_reserve_acl_buffers(10, 339) == 8, "a Wii's 10 buffers: the stack told of all, the DS4s use 8 at most");
        run();
        for (int i = 0; i < 3; i++) { bt_ds4_tick(); run(); }
        int ok = 0;
        while (ok < 20 && bt_ds4_stack_acl_room()) { bt_ds4_stack_acl_sent(0x0050); ok++; }
        CHECK(ok == 8, "the stack's: all but the 2 kept for a connected DS4 (%d)", ok);
        before = n_acl;
        for (int i = 0; i < 6; i++) dev->driver->set_rumble(dev, i & 1);
        CHECK(n_acl - before == 2, "the DS4's output reports: its 2, then they wait (%d)", n_acl - before);
        u8 nc[5] = { 1, 0x50, 0x00, 3, 0 }, out[16];
        int r = event(0x13, nc, 5, out);
        CHECK(r == 7 && rd16(out + 3) == 0x50 && rd16(out + 5) == 3,
              "the controller reports 3 of the stack's done: they reach it (%d)", r > 0 ? rd16(out + 5) : -1);
        CHECK(bt_ds4_stack_acl_room(), "and it has room again");
        bt_ds4_stack_acl_waiting(1);
        before = n_acl;
        run(); /* the DS4's two done: its waiting report goes, the stack's held one counted */
        CHECK(n_acl - before == 1 && last_output[7] == 0xFF, "the DS4's latest state (rumble on) goes once its own are done (%d)", n_acl - before);
        bt_ds4_stack_acl_sent(0x0050);
        bt_ds4_stack_acl_waiting(0);
        bt_ds4_stack_link_gone(0x0050);
        int room = 0;
        while (room < 20 && bt_ds4_stack_acl_room()) { bt_ds4_stack_acl_sent(0x0051); room++; }
        CHECK(room >= 7 && held_dropped == 1,
              "the link gone: its packets out of the controller, those held back dropped, room again (%d)", room);
        bt_ds4_stack_acl_forget();
        CHECK(bt_ds4_stack_acl_room(), "forgotten: room");
        log_st_b = -1;
        for (int i = 0; i < 200; i++) bt_ds4_tick();
        CHECK(log_st_b >= 0 && (log_st_b >> 8) == 9 + room && (log_st_b & 0xff) == 1 && (log_st_c & 0xff) == 3 &&
                  (log_st_c >> 12) >= 8,
              "logged each second: sent, held back once, 3 completed, the most in the controller (0x%x 0x%x)",
              log_st_b, log_st_c);
        run();
        bt_ds4_reserve_acl_buffers(255, 339);
    }

    printf("rumble pulses\n");
    dev->driver->set_rumble(dev, false);
    run();
    /* fill what may be in flight, so the next changes wait */
    dev->driver->set_leds(dev, 0x1); dev->driver->set_leds(dev, 0x2); dev->driver->set_leds(dev, 0x4);
    rumble_on_outputs = 0;
    o = outputs;
    dev->driver->set_rumble(dev, true);
    dev->driver->set_rumble(dev, false); /* over before it could be sent */
    run();
    for (int i = 0; i < 3; i++) { bt_ds4_tick(); run(); }
    CHECK(rumble_on_outputs == 1 && last_output[7] == 0, "a short pulse is still sent, then off (%d on)", rumble_on_outputs);
    rumble_on_outputs = 0;
    dev->driver->set_rumble(dev, true);
    run();
    dev->driver->set_rumble(dev, true);
    run();
    CHECK(rumble_on_outputs == 1 && last_output[7] == 0xFF, "a steady on is sent once");
    dev->driver->set_rumble(dev, false);
    run();

    printf("speaker\n");
    o = outputs;
    bt_ds4_speaker_data(dev, (s16[4]){ 1, 2, 3, 4 }, 4, 3000);
    run();
    CHECK(audio_reports == 0 && outputs == o, "samples while it's off: ignored");
    bt_ds4_speaker_enable(dev, true);
    run();
    CHECK(outputs == o + 1 && last_output[2] == (0xC0 | 8) && last_output[3] == 0xA0 &&
          (last_output[4] & 0xF0) == 0xF0 && last_output[25] == 0x4F && last_output[26] == 0x85 && last_output[22] == 0 &&
          last_output[23] == 0 && last_output[7] == 0 && last_output[10] == 32,
          "on: the 0x11 arms the audio path, speaker volume set, LEDs kept");
    sbc_out = getenv("SBC_OUT") ? fopen(getenv("SBC_OUT"), "wb") : NULL;
    /* 1 s of a 440 Hz tone at 3 kHz, 40 samples (a report 0x18) every 13.3 ms */
    {
        int sent = 0, t;
        for (t = 0; t < 200; t++) {
            while (sent < (t + 1) * 3000 / 200 && sent < 3000) {
                s16 s[40];
                for (int i = 0; i < 40; i++)
                    s[i] = (s16)(12000 * __builtin_sin(2 * 3.14159265358979 * 440 * (sent + i) / 3000));
                bt_ds4_speaker_data(dev, s, 40, 3000);
                sent += 40;
                run();
            }
            bt_ds4_tick();
            run();
        }
        int during = audio_reports;
        for (int i = 0; i < 20; i++) { bt_ds4_tick(); run(); }
        CHECK(audio_bad == 0, "every audio report well formed (0x14, CRC, counter, SBC headers)");
        CHECK(log_rate >= 2850 && log_rate <= 3150 && log_rate_reg == 3000,
              "the samples' rate measured: the register's (%d Hz)", log_rate);
        CHECK(during >= 60 && during <= 64, "62.5 reports a second (16 ms each), as the samples come (%d)", during);
        CHECK(audio_reports >= 62 && audio_reports <= 66, "the rest flushed after the sound (%d)", audio_reports);
        CHECK(audio_frags_max == 2 && acl_len_max <= 4 + 83 && audio_cut == 0,
              "report 0x12 in two ACL packets of at most 83 bytes, one radio slot each (%d, %d)",
              audio_frags_max, acl_len_max);
    }
    /* the samples just in time: 96 at a time (32 ms at 3 kHz) */
    {
        int a0 = audio_reports, sent = 0;
        for (int t = 0; t < 200; t++) {
            while (sent < (t + 1) * 3000 / 200 && sent < 3000) {
                s16 s[96];
                for (int i = 0; i < 96; i++)
                    s[i] = (s16)(12000 * __builtin_sin(2 * 3.14159265358979 * 440 * (sent + i) / 3000));
                bt_ds4_speaker_data(dev, s, 96, 3000);
                sent += 96;
                run();
            }
            bt_ds4_tick();
            run();
        }
        for (int i = 0; i < 20; i++) { bt_ds4_tick(); run(); }
        int r = audio_reports - a0;
        CHECK(r >= 60 && r <= 65 && audio_bad == 0, "samples just in time: 62 reports (%d)", r);
    }
    /* a short sound, then the Wii streams silence: skipped */
    {
        for (int i = 0; i < 40; i++) { bt_ds4_tick(); run(); }
        int a0 = audio_reports, sent = 0;
        for (int t = 0; t < 200; t++) {
            while (sent < (t + 1) * 3000 / 200 && sent < 3000) {
                s16 s[40];
                for (int i = 0; i < 40; i++)
                    s[i] = sent < 600 ? (s16)(12000 * __builtin_sin(2 * 3.14159265358979 * 440 * (sent + i) / 3000)) : 0;
                bt_ds4_speaker_data(dev, s, 40, 3000);
                sent += 40;
                run();
            }
            bt_ds4_tick();
            run();
        }
        int r = audio_reports - a0;
        CHECK(r >= 12 && r <= 15 && audio_bad == 0, "200 ms of sound then silence: ~13 reports (%d)", r);
    }
    if (sbc_out) { fclose(sbc_out); sbc_out = NULL; }
    {
        int a = audio_reports;
        for (int i = 0; i < 40; i++) { bt_ds4_tick(); run(); }
        CHECK(audio_reports == a, "silence: nothing sent");
    }
    /* a controller with large ACL packets: one packet */
    bt_ds4_reserve_acl_buffers(255, 1021);
    audio_frags_max = 0;
    for (int i = 0; i < 10; i++) {
        s16 s[40];
        for (int k = 0; k < 40; k++) s[k] = (k & 1) ? 5000 : -5000;
        bt_ds4_speaker_data(dev, s, 40, 3000);
        bt_ds4_tick(); run();
    }
    CHECK(audio_frags_max == 2 && audio_bad == 0, "the same with a controller of larger ACL packets");
    /* silence: not sent */
    {
        for (int i = 0; i < 20; i++) { bt_ds4_tick(); run(); } /* the last sound's end */
        int a = audio_reports;
        for (int i = 0; i < 40; i++) {
            s16 s[40];
            for (int k = 0; k < 40; k++) s[k] = (k & 1) ? 20 : -20;
            bt_ds4_speaker_data(dev, s, 40, 3000);
            bt_ds4_tick(); run();
        }
        CHECK(audio_reports == a, "a stream of silence isn't sent (%d)", audio_reports - a);
        s16 s[40];
        for (int k = 0; k < 40; k++) s[k] = (k & 1) ? 5000 : -5000;
        for (int i = 0; i < 4; i++) { bt_ds4_speaker_data(dev, s, 40, 3000); bt_ds4_tick(); run(); }
        CHECK(audio_reports > a && audio_bad == 0, "the sound after it is (%d)", audio_reports - a);
        for (int i = 0; i < 20; i++) { bt_ds4_tick(); run(); }
    }
    /* small ACL packets */
    bt_ds4_reserve_acl_buffers(255, 64);
    {
        int a = audio_reports;
        audio_frags_max = 0;
        for (int i = 0; i < 20; i++) {
            s16 s[40];
            for (int k = 0; k < 40; k++) s[k] = (k & 1) ? 5000 : -5000;
            bt_ds4_speaker_data(dev, s, 40, 3000);
            bt_ds4_tick(); run();
        }
        CHECK(audio_reports > a && audio_frags_max == 3 && audio_bad == 0,
              "a controller of 64-byte ACL packets: in three (%d)", audio_frags_max);
        for (int i = 0; i < 20; i++) { bt_ds4_tick(); run(); }
    }
    bt_ds4_reserve_acl_buffers(255, 339);
    /* audio and output reports together, packets completing late */
    {
        int a = audio_reports;
        for (int i = 0; i < 40; i++) {
            s16 s[40];
            for (int k = 0; k < 40; k++) s[k] = (k & 1) ? 5000 : -5000;
            bt_ds4_speaker_data(dev, s, 40, 6000);
            dev->driver->set_rumble(dev, i & 1);
            completed_unreported += pump(); /* sent, completed later */
            bt_ds4_tick();
            if (i % 3 == 2) run();
        }
        run();
        CHECK(audio_reports > a && audio_bad == 0, "audio with rumble changes and late completions (%d)", audio_reports - a);
        dev->driver->set_rumble(dev, false);
        run();
    }
    /* few messages left: audio waits, commands and output reports keep theirs */
    {
        s16 s[40];
        for (int k = 0; k < 40; k++) s[k] = (k & 1) ? 5000 : -5000;
        for (int i = 0; i < 20; i++) { bt_ds4_tick(); run(); }
        int a = audio_reports;
        free_msgs = 2;
        for (int i = 0; i < 10; i++) { bt_ds4_speaker_data(dev, s, 40, 3000); bt_ds4_tick(); run(); }
        CHECK(audio_reports == a, "no audio while only the 2 messages kept for commands are free");
        free_msgs = 8;
        for (int i = 0; i < 10; i++) { bt_ds4_speaker_data(dev, s, 40, 3000); bt_ds4_tick(); run(); }
        CHECK(audio_reports > a, "then it goes again (%d, stuck %d slow %d)", audio_reports - a, log_stuck, log_slow);
    }
    o = outputs;
    SPK_OFF(dev);
    CHECK(outputs > o && last_output[2] == 0xC0 && last_output[3] == 0 &&
          (last_output[4] & 0xF0) == 0xF0 && last_output[25] == 0 && last_output[26] == 0,
          "off: volume 0, audio path off");
    /* the controller stops completing audio packets */
    bt_ds4_speaker_enable(dev, true);
    run();
    {
        s16 s[40];
        for (int k = 0; k < 40; k++) s[k] = (k & 1) ? 5000 : -5000;
        int a = audio_reports, saves0 = log_saves, st0 = log_stuck;
        for (int i = 0; i < 120; i++) {
            bt_ds4_speaker_data(dev, s, 40, 3000);
            bt_ds4_tick();
            if (i % 4 == 0) { /* (it goes on reporting) */
                u8 rp[79];
                input(rp, full_report(rp, 0x80, 0x80, 0x08, 0, 0));
            }
            pump(); /* sent, never completed */
        }
        CHECK(log_stuck == st0 + 1 && log_saves == saves0 && audio_reports <= a + 3,
              "audio packets not completing: audio stops after 500 ms, logged, not saved while sound plays (%d sent, stuck %d saves %d slow %d)",
              audio_reports - a, log_stuck, log_saves - saves0, log_slow);
        for (int i = 0; i < 200; i++) { bt_ds4_tick(); run(); }
        rumble_on_outputs = 0;
        dev->driver->set_rumble(dev, true);
        run();
        CHECK(rumble_on_outputs == 1, "rumble still works");
        dev->driver->set_rumble(dev, false);
        run();
        int b = audio_reports;
        for (int i = 0; i < 20; i++) { bt_ds4_speaker_data(dev, s, 40, 3000); bt_ds4_tick(); run(); }
        CHECK(audio_reports > b && log_resumed >= 1 && audio_bad == 0,
              "its packets complete again: audio goes on, logged (%d sent, resumed %d)", audio_reports - b, log_resumed);
    }
    {
        int a = audio_reports;
        dev->driver->disconnect(dev); /* suspend: the speaker stops */
        run();
        bt_ds4_speaker_data(dev, (s16[4]){ 1, 2, 3, 4 }, 4, 3000);
        for (int i = 0; i < 20; i++) { bt_ds4_tick(); run(); }
        CHECK(audio_reports == a && last_output[3] == 0 && last_output[25] == 0, "suspend turns the speaker off");
    }
    dev->driver->disconnect(dev);
    run();
    CHECK(last_output[9] == 0 && last_output[10] == 0 && last_output[11] == 0 && last_output[7] == 0, "suspend: light bar and rumble off");

    printf("disconnection\n");
    CHECK(discon_compl(0x0B) == 0 && removed == 1 && !dev, "disconnection complete consumed, input device removed");
    CHECK(discon_compl(0x0C) == 6, "a Wiimote's disconnection passes through");
    CHECK(!bt_ds4_filter_acl_in(ms2, 3) || 1, "(no crash on short packet)");

    printf("the DS4 opens control and interrupt itself\n");
    reset_ds4_sim();
    ds4_handle = 0x21;
    con_req(bd2); cmd_status(0x0409, 0); con_compl(bd2, 0x21, 0);
    dch_t *c = ds4_open(0x11); run();
    dch_t *i2 = ds4_open(0x13); run();
    CHECK(c->open && i2->open && count_open(0x11) == 1 && count_open(0x13) == 1, "both open, no extra channels");
    CHECK(added == 2 && dev, "input device added");
    {
        for (int t = 0; t < 400; t++) bt_ds4_tick();
        int k = log_kept_saves;
        for (int t = 0; t < 400; t++) bt_ds4_tick();
        int k1 = log_kept_saves;
        discon_compl(0x21);
        for (int t = 0; t < 600; t++) bt_ds4_tick();
        CHECK(k1 == k && log_kept_saves == k + 1, "gone 4 s after connecting: the log saved and kept (%d)",
              log_kept_saves - k);
    }

    printf("no free input device slot\n");
    reset_ds4_sim();
    ds4_handle = 0x25;
    con_req(bd2); cmd_status(0x0409, 0); con_compl(bd2, 0x25, 0);
    cmd_complete(0x0C37);
    no_room = 1;
    int removed0 = removed;
    {
        int a = added, h0 = n_hci;
        ds4_open(0x01); run();
        for (int t = 0; t < 5; t++) bt_ds4_tick();
        CHECK(added == a && !dev, "not added");
        CHECK(n_hci > h0 && rd16(last_hci()->d) == 0x0406 && rd16(last_hci()->d + 3) == 0x25 &&
                  last_hci()->d[5] == 0x14,
              "disconnected at once (low resources), not left lit and idle");
    }
    no_room = 0;
    cmd_status(0x0406, 0);
    CHECK(discon_compl(0x25) == 0 && removed == removed0, "its disconnection consumed, nothing to remove");

    printf("both sides open control at once\n");
    reset_ds4_sim();
    ds4_handle = 0x22;
    con_req(bd1); cmd_status(0x0409, 0); con_compl(bd1, 0x22, 0);
    delay_rsp_psm = 0x11;
    ds4_open(0x01); run();          /* we ask for control; the DS4 holds its answer */
    ds4_open(0x11); run();          /* and asks for control itself */
    ds4_open(0x13); run();
    if (have_delayed) {             /* now it accepts our request too */
        ds4_sig(0x03, delayed_rsp[0], delayed_rsp + 1, 8);
        run();
    }
    CHECK(count_open(0x11) == 1 && count_open(0x13) == 1 && dev, "one control channel left, working (%d)", count_open(0x11));
    {
        int ctrl_total = 0, ctrl_closed = 0;
        for (int i = 0; i < ndch; i++)
            if (dch[i].psm == 0x11) { ctrl_total++; ctrl_closed += dch[i].closed; }
        CHECK(have_delayed && ctrl_total == 2 && ctrl_closed == 1, "our request was accepted late and closed again (%d of %d closed)", ctrl_closed, ctrl_total);
    }
    discon_compl(0x22);

    printf("the DS4 refuses control\n");
    reset_ds4_sim();
    ds4_handle = 0x23;
    con_req(bd1); cmd_status(0x0409, 0); con_compl(bd1, 0x23, 0);
    refuse_psm = 0x11;
    ds4_open(0x01); run();
    CHECK(!dev, "no input device");
    int h = n_hci;
    for (int t = 0; t < 10 * 200 + 5; t++) bt_ds4_tick();
    CHECK(n_hci == h + 1 && rd16(last_hci()->d) == 0x0406 && rd16(last_hci()->d + 3) == 0x23,
          "disconnected after the 10 s setup timeout");
    cmd_status(0x0406, 0);
    CHECK(discon_compl(0x23) == 0, "its disconnection consumed");

    printf("command arbitration\n");
    bt_ds4_note_host_hci_command(0x0C1A);
    h = n_hci;
    con_req(bd1);
    CHECK(n_hci == h, "ours waits while the software stack's is outstanding");
    CHECK(cmd_complete(0x0C1A) == 6, "the software stack's completion passes through");
    bt_ds4_tick();
    CHECK(n_hci == h + 1 && rd16(last_hci()->d) == 0x0409, "then ours is sent");
    send_fail = 1;
    cmd_status(0x0409, 0);
    con_compl(bd1, 0x24, 0);
    event(0x17, bd1, 6, NULL);
    h = n_hci;
    bt_ds4_tick();
    CHECK(n_hci == h, "a failed send is kept");
    send_fail = 0;
    bt_ds4_tick();
    CHECK(n_hci == h + 1 && rd16(last_hci()->d) == 0x0C37, "and retried (the supervision timeout first)");
    cmd_complete(0x0C37);
    bt_ds4_tick(); /* the software stack's held commands go first */
    CHECK(n_hci == h + 2 && rd16(last_hci()->d) == 0x040F && last_hci()->d[2] == 4 &&
              rd16(last_hci()->d + 3) == 0x24 && rd16(last_hci()->d + 5) == 0xCC18,
          "then multi-slot packets for the link (Change_Packet_Type 0xCC18)");
    cmd_status(0x040F, 0);
    bt_ds4_tick();
    CHECK(n_hci == h + 3 && rd16(last_hci()->d) == 0x040B, "then the link key reply");
    int rel = released;
    for (int t = 0; t < 2 * 200 + 5; t++) bt_ds4_tick();
    CHECK(!bt_ds4_hci_command_busy() && released == rel + 1, "a command that never completes times out");
    CHECK(cmd_complete(0x040B) == 0, "its late completion is swallowed");
    CHECK(cmd_complete(0x040B) == 6, "only one");

    printf("connection slots\n");
    reset_ds4_sim();
    ds4_handle = 0x24;
    ds4_open(0x01); run();
    u8 bd3[6] = { 9, 9, 9, 9, 9, 9 };
    (void)bd3;
    /* both listed DS4s connected; a reconnect of DS4 1 replaces its old connection */
    int rem = removed;
    con_req(bd1);
    CHECK(removed == rem + 1, "a new request from a connected DS4 drops the stale connection");
    cmd_status(0x0409, 0);
    con_compl(bd1, 0x30, 0);

    CHECK(supervision_set > 0 && supervision_set == supervision_ok,
          "each DS4 connection gets a 2 s link supervision timeout (%d of %d right)", supervision_ok, supervision_set);

    printf("HCI reset\n");
    reset_ds4_sim();
    ds4_handle = 0x30;
    ds4_open(0x01); run();
    CHECK(dev != NULL, "connected");
    {
        int h = n_hci;
        bt_ds4_disconnect_device(dev);
        CHECK(n_hci == h + 1 && rd16(last_hci()->d) == 0x0406 && rd16(last_hci()->d + 3) == 0x30 &&
                  last_hci()->d[5] == 0x13,
              "the stack disconnecting its fake Wiimote disconnects the DS4");
        cmd_status(0x0406, 0);
        bt_ds4_disconnect_device(dev);
        bt_ds4_tick();
        CHECK(n_hci == h + 1, "only once");
    }
    bt_ds4_reset();
    CHECK(!dev, "reset removes the input device");
    CHECK(discon_compl(0x30) == 6, "its handle is forgotten");

    printf("reset before a game (the DS4s are disconnected first)\n");
    connect_sdp_first(bd1, 0x32);
    CHECK(dev != NULL, "connected");
    {
        int h = n_hci, rel = released, rem = removed;
        CHECK(bt_ds4_hold_reset(), "the stack's reset is held");
        CHECK(n_hci == h + 1 && rd16(last_hci()->d) == 0x0406 && rd16(last_hci()->d + 3) == 0x32,
              "the DS4 is disconnected first");
        CHECK(bt_ds4_hci_command_busy(), "the stack's commands wait");
        cmd_status(0x0406, 0);
        CHECK(bt_ds4_hci_command_busy(), "until the disconnection completes");
        CHECK(discon_compl(0x32) == 0, "its Disconnection Complete consumed");
        CHECK(!bt_ds4_hci_command_busy() && released > rel && removed == rem + 1 && !bt_ds4_hold_reset(),
              "then the reset goes through");
    }
    connect_sdp_first(bd1, 0x33);
    {
        int rem = removed;
        bt_ds4_hold_reset();
        cmd_status(0x0406, 0);
        for (int t = 0; t < 200 + 5; t++) bt_ds4_tick();
        CHECK(!bt_ds4_hci_command_busy() && removed == rem + 1 && !bt_ds4_hold_reset(),
              "or after 1 s if it never completes");
        discon_compl(0x33);
    }

    printf("a connection from before this IOS\n");
    {
        CHECK(!bt_ds4_is_stale_handle(0x77), "unknown until its data comes");
        int h = n_hci;
        CHECK(bt_ds4_filter_stale_acl(0x77), "its data is swallowed");
        CHECK(n_hci == h + 1 && rd16(last_hci()->d) == 0x0406 && rd16(last_hci()->d + 3) == 0x77,
              "and it is disconnected");
        cmd_status(0x0406, 0);
        bt_ds4_filter_stale_acl(0x77);
        bt_ds4_tick();
        CHECK(n_hci == h + 1, "once");
        CHECK(bt_ds4_is_stale_handle(0x77), "known as stale");
        u8 auth[3] = { 0, 0x77, 0 };
        CHECK(event(0x06, auth, 3, NULL) == 0, "its events are swallowed");
        CHECK(discon_compl(0x77) == 0, "and its Disconnection Complete");
        CHECK(event(0x06, auth, 3, NULL) == 5, "then it's forgotten");
    }

    printf("page scan kept on for the DS4s while the stack has it off\n");
    {
        u8 other[6] = { 0x55, 0x44, 0x33, 0x22, 0x11, 0x00 };
        u8 p[10];
        memcpy(p, other, 6); p[6] = 0x04; p[7] = 0x25; p[8] = 0x00; p[9] = 1;
        CHECK(event(0x04, p, 10, NULL) == 12, "another device's connection request: the stack's");
        host_page_scan = false;
        int h = n_hci;
        CHECK(event(0x04, p, 10, NULL) == 0, "with the stack's page scan off: swallowed");
        for (int t = 0; t < 2 * 200 + 5 && n_hci == h; t++) bt_ds4_tick();
        CHECK(n_hci == h + 1 && rd16(last_hci()->d) == 0x040A && !memcmp(last_hci()->d + 3, other, 6) &&
                  last_hci()->d[9] == 0x0D,
              "and rejected, as the stack wouldn't have seen it");
        cmd_status(0x040A, 0);
        con_req(bd2);
        bt_ds4_tick();
        CHECK(rd16(last_hci()->d) == 0x0409, "a DS4's is still accepted");
        host_page_scan = true;
        cmd_status(0x0409, 0);
        con_compl(bd2, 0x25, 0);
        for (int t = 0; t < 5; t++) bt_ds4_tick();
        discon_compl(0x25);
    }

    printf("a late reply the software stack is waiting for too\n");
    for (int t = 0; t < 2 * 200 + 5; t++) bt_ds4_tick();
    con_req(bd1); /* ours: accept */
    bt_ds4_tick();
    CHECK(rd16(last_hci()->d) == 0x0409, "ours sent");
    for (int t = 0; t < 2 * 200 + 5; t++) bt_ds4_tick();
    bt_ds4_note_host_hci_command(0x0409);
    CHECK(cmd_status(0x0409, 0) == 6, "goes to the stack");

    printf("samples streamed at twice the rate register's\n");
    {
        connect_sdp_first(bd1, 0x37);
        bt_ds4_reserve_acl_buffers(14, 339); /* 8 kept, the stack 6 */
        bt_ds4_speaker_enable(dev, true);
        run();
        log_rate = -1;
        int a = audio_reports, sent = 0;
        audio_new_conn = true;
        FILE *f = getenv("SBC_OUT2") ? fopen(getenv("SBC_OUT2"), "wb") : NULL;
        sbc_out = f;
        for (int t = 0; t < 200; t++) {
            while (sent < (t + 1) * 6000 / 200 && sent < 6000) {
                s16 s[40];
                for (int i = 0; i < 40; i++)
                    s[i] = (s16)(12000 * __builtin_sin(2 * 3.14159265358979 * 440 * (sent + i) / 6000));
                bt_ds4_speaker_data(dev, s, 40, 3000); /* the register says 3 kHz */
                sent += 40;
                run();
            }
            bt_ds4_tick();
            run();
        }
        for (int i = 0; i < 20; i++) { bt_ds4_tick(); run(); }
        if (f) { fclose(f); sbc_out = NULL; }
        CHECK(log_rate >= 5700 && log_rate <= 6300 && log_rate_reg == 3000,
              "measured at 6 kHz (%d Hz)", log_rate);
        CHECK(audio_reports - a >= 61 && audio_reports - a <= 70 && audio_bad == 0,
              "played at 6 kHz: 62 reports for its second, a few more for the first 100 ms (%d)", audio_reports - a);
        SPK_OFF(dev);
        CHECK(log_dropped >= 0 && log_dropped < 200, "hardly a sample lost (%d)", log_dropped);
        /* packets complete in rounds of 60 ms, all those in the controller
         * whatever their size: 7 at a time carry 117 a second, of the 125 report
         * 0x12's need (2 each, whatever their size): a little is lost. (0x14's 3
         * of 117 bytes kept up; the console's link completes faster) */
        bt_ds4_audio_trials_reset();
        bt_ds4_speaker_enable(dev, true);
        run();
        {
            int b = audio_reports;
            sent = 0;
            for (int t = 0; t < 8 * 200; t++) {
                if (t == 6 * 200) {
                    SPK_OFF(dev);
                    log_dropped = -1, b = audio_reports;
                    bt_ds4_speaker_enable(dev, true);
                }
                while (sent < (t + 1) * 6000 / 200) {
                    s16 s[40];
                    for (int i = 0; i < 40; i++)
                        s[i] = (s16)(12000 * __builtin_sin(2 * 3.14159265358979 * 440 * (sent + i) / 6000));
                    bt_ds4_speaker_data(dev, s, 40, 3000);
                    sent += 40;
                }
                bt_ds4_tick();
                completed_unreported += pump();
                if (t % 12 == 11) run();
            }
            for (int i = 0; i < 40; i++) { bt_ds4_tick(); run(); }
            SPK_OFF(dev);
            CHECK(log_dropped >= 0 && log_dropped < 12000 / 10 && audio_reports - b >= 115 &&
                      (log_cfg == 1 || log_cfg == 4),
                  "packets completing in rounds of 60 ms: 7 in the controller kept, under a tenth lost (%d lost, %d reports, setting %d)",
                  log_dropped, audio_reports - b, log_cfg);
        }
        /* a mute and on again: the rate measured is kept */
        bt_ds4_speaker_enable(dev, true);
        run();
        log_rate = -1;
        for (int i = 0; i < 40; i++) {
            s16 s[40] = { 0 };
            bt_ds4_speaker_data(dev, s, 40, 3000);
            bt_ds4_tick(); run();
        }
        CHECK(log_rate == -1, "kept after a mute, not measured again");
        bt_ds4_speaker_enable(dev, false);
        run();
        /* A link that completes, in rounds of 50 ms, what's in the controller
         * (a packet of more than 83 bytes, past one radio slot, counting
         * twice): the settings are tried, and the one that carries the most
         * kept */
        for (int phase = 0; phase < 2; phase++) {
            bt_ds4_audio_trials_reset();
            log_kept = -1;
            /* phase 1: rounds of 60 ms, no setting keeps up */
            int round = phase ? 12 : 10;
            log_cfg = -1;
            bt_ds4_speaker_enable(dev, true);
            run();
            sent = 0;
            for (int t = 0; t < 14 * 200; t++) {
                while (sent < (t + 1) * 6000 / 200) {
                    s16 s[40];
                    for (int i = 0; i < 40; i++)
                        s[i] = (s16)(12000 * __builtin_sin(2 * 3.14159265358979 * 440 * (sent + i) / 6000));
                    bt_ds4_speaker_data(dev, s, 40, 3000);
                    sent += 40;
                }
                if (t == 11 * 200) {
                    SPK_OFF(dev);
                    log_dropped = -1;
                    bt_ds4_speaker_enable(dev, true);
                }
                bt_ds4_tick();
                if (t % round == round - 1) {
                    int cap = n_acl - acl_rd;
                    while (acl_rd < n_acl) {
                        pkt_t *k = &acl_out[acl_rd % 1024];
                        int cost = k->len > 4 + 83 ? 2 : 1;
                        if (cap < cost) break;
                        cap -= cost;
                        completed_unreported += pump_one();
                    }
                    run_completions();
                }
            }
            SPK_OFF(dev);
            if (!phase) {
                CHECK(log_cfg == 1, "link-bound settings are tried till one keeps up: 7 in the "
                      "controller, 83-byte packets (%d)", log_cfg);
                CHECK(log_dropped == 0, "and with it no sample is lost (%d)", log_dropped);
            } else {
                CHECK(log_kept == 1 && log_notes[7] == 0x101,
                      "none keeps up: each tried, the one that carried the most kept (%d)", log_kept);
            }
        }
        /* The Wii mutes the speaker around each sound */
        {
            s16 s[40];
            for (int i = 0; i < 40; i++) s[i] = (s16)(12000 * __builtin_sin(0.4 * i));
            bt_ds4_speaker_enable(dev, true);
            run();
            for (int i = 0; i < 400; i++) { bt_ds4_speaker_data(dev, s, 30, 6000); bt_ds4_tick(); run(); }
            int sv = log_saves, o2 = outputs;
            log_dropped = -1;
            for (int i = 0; i < 8; i++) bt_ds4_speaker_data(dev, s, 40, 6000); /* queued */
            int a = audio_reports;
            bt_ds4_speaker_enable(dev, false);
            for (int i = 0; i < 4; i++) { bt_ds4_tick(); run(); }
            bt_ds4_speaker_enable(dev, true);
            for (int i = 0; i < 20; i++) { bt_ds4_tick(); run(); }
            CHECK(log_dropped == -1 && outputs == o2 && audio_reports > a,
                  "muted and back 20 ms later: one sound, the speaker not restarted, what was queued played");
            for (int i = 0; i < 8; i++) bt_ds4_speaker_data(dev, s, 40, 6000);
            a = audio_reports;
            bt_ds4_speaker_enable(dev, false);
            for (int i = 0; i < 50; i++) { bt_ds4_tick(); run(); }
            CHECK(audio_reports > a && log_dropped == -1, "muted: what was queued plays out (%d)", audio_reports - a);
            for (int i = 0; i < 60; i++) { bt_ds4_tick(); run(); }
            CHECK(log_dropped >= 0 && last_output[26] == 0, "then the speaker goes off");
            CHECK(log_saves == sv, "the log not saved straight away");
            for (int i = 0; i < 2 * 200; i++) bt_ds4_tick();
            CHECK(log_saves == sv + 1, "but after 2 s without sound");
        }
        /* Share + touchpad click: the test tone */
        {
            u8 rep[79];
            int a = audio_reports;
            input(rep, full_report(rep, 0x80, 0x80, 0x08, 0x10, 0x02));
            input(rep, full_report(rep, 0x80, 0x80, 0x08, 0x10, 0x02)); /* (held) */
            for (int i = 0; i < 200; i++) { bt_ds4_tick(); run(); }
            CHECK(audio_reports - a >= 25 && last_output[26] != 0,
                  "Share + touchpad click: a tone plays, no samples from the Wii (%d reports in 1 s)",
                  audio_reports - a);
            /* the timer late: 100 ticks a second */
            clock_per_tick = 32;
            for (int i = 0; i < 100; i++) { bt_ds4_tick(); run(); }
            a = audio_reports;
            for (int i = 0; i < 200; i++) { bt_ds4_tick(); run(); }
            clock_per_tick = 16;
            CHECK(audio_reports - a >= 122 && audio_reports - a <= 128 && log_notes[0] >= 96 && log_notes[0] <= 104 &&
                      log_notes[1] >= 196 && log_notes[1] <= 204,
                  "timed by the dongle's clock, not ticks: 2 s at 100 ticks a second, 62 reports a second "
                  "(%d), and the log says so (%d to %d ticks a second)",
                  audio_reports - a, log_notes[0], log_notes[1]);
            bt_ds4_speaker_enable(dev, false);
            for (int i = 0; i < 200; i++) { bt_ds4_tick(); run(); }
            CHECK(last_output[26] != 0, "the Wii muting doesn't stop it");
            input(rep, full_report(rep, 0x80, 0x80, 0x08, 0, 0));
            input(rep, full_report(rep, 0x80, 0x80, 0x08, 0x10, 0x02));
            run();
            a = audio_reports;
            for (int i = 0; i < 50; i++) { bt_ds4_tick(); run(); }
            CHECK(audio_reports == a && last_output[26] == 0, "pressed again: it stops");
            input(rep, full_report(rep, 0x80, 0x80, 0x08, 0, 0));
        }
        discon_compl(0x37);
    }

    printf("sound straight after connecting (Mario Galaxy's connection sound)\n");
    {
        s16 tone[40];
        for (int k = 0; k < 40; k++) tone[k] = (k & 1) ? 5000 : -5000;
        reset_ds4_sim();
        ds4_handle = 0x3A;
        audio_new_conn = true;
        con_req(bd1); cmd_status(0x0409, 0); con_compl(bd1, 0x3A, 0);
        ds4_open(0x01);
        run();
        CHECK(dev != NULL, "connected");
        bt_ds4_speaker_enable(dev, true);
        run();
        int a = audio_reports;
        for (int i = 0; i < 40; i++) { bt_ds4_speaker_data(dev, tone, 40, 3000); bt_ds4_tick(); run(); }
        CHECK(audio_reports == a, "no full report yet: no sound");
        u8 rep[79];
        input(rep, full_report(rep, 0x80, 0x80, 0x08, 0, 0));
        for (int i = 0; i < 290; i++) { bt_ds4_speaker_data(dev, tone, 40, 3000); bt_ds4_tick(); run(); }
        CHECK(audio_reports == a, "1.45 s after its first full report: still none, the samples dropped");
        for (int i = 0; i < 40; i++) { bt_ds4_speaker_data(dev, tone, 40, 3000); bt_ds4_tick(); run(); }
        CHECK(audio_reports > a && audio_reports - a <= 16 && log_dropped <= 0,
              "1.5 s after it: the sound plays, the samples from before not (%d reports)", audio_reports - a);
        /* a Wii Remote beside it, its sound filling the controller (14 buffers here) */
        int e = 0;
        while (e < 20 && bt_ds4_stack_acl_room()) { bt_ds4_stack_acl_sent(0x0050); e++; }
        CHECK(e >= 10, "while the DS4 plays sound, the stack's packets fill what's left (%d)", e);
        int a2 = audio_reports;
        for (int i = 0; i < 40; i++) { bt_ds4_speaker_data(dev, tone, 40, 3000); bt_ds4_tick(); run(); }
        CHECK(audio_reports > a2 && !bt_ds4_stack_acl_room(),
              "the DS4's sound goes on in the 2 kept for it, the controller full (%d reports)", audio_reports - a2);
        bt_ds4_stack_link_gone(0x0050);
        CHECK(bt_ds4_stack_acl_room(), "the stack's done: room for it again");
        SPK_OFF(dev);
        for (int i = 0; i < 40; i++) { bt_ds4_tick(); run(); }
        input(rep, full_report(rep, 0x80, 0x80, 0x08, 0, 0));
        run();
        int o = outputs;
        for (int i = 0; i < 99; i++) { bt_ds4_tick(); run(); }
        CHECK(outputs == o, "no input for 0.5 s less a tick: nothing sent");
        bt_ds4_tick(); run();
        CHECK(outputs == o + 1, "half a second: the output report again, to wake it");
        o = outputs;
        for (int i = 0; i < 200; i++) {
            bt_ds4_tick();
            if (i % 4 == 0) input(rep, full_report(rep, 0x80, 0x80, 0x08, 0, 0));
            run();
        }
        CHECK(outputs == o, "reporting again: no more (%d)", outputs - o);
        discon_compl(0x3A);
    }

    printf("speaker and the link\n");
    CHECK(pkt_type_set > 0 && pkt_type_ok == pkt_type_set,
          "every DS4 link asks for multi-slot packets (%d of %d)", pkt_type_ok, pkt_type_set);
    {
        s16 tone[40];
        for (int k = 0; k < 40; k++) tone[k] = (k & 1) ? 5000 : -5000;
        bt_ds4_reserve_acl_buffers(255, 339);

        /* one-slot packets only (the change refused) */
        pkt_type_answer = 0x0018;
        connect_sdp_first(bd1, 0x34);
        pkt_type_answer = 0xCC18;
        CHECK(dev != NULL, "connected");
        bt_ds4_speaker_enable(dev, true);
        run();
        int a = audio_reports;
        for (int i = 0; i < 20; i++) { bt_ds4_speaker_data(dev, tone, 40, 3000); bt_ds4_tick(); run(); }
        CHECK(audio_reports == a, "no audio over a link of one-slot packets");
        rumble_on_outputs = 0;
        dev->driver->set_rumble(dev, true);
        run();
        CHECK(rumble_on_outputs == 1, "rumble works");
        dev->driver->set_rumble(dev, false);
        run();
        discon_compl(0x34);

        /* sniff mode */
        connect_sdp_first(bd1, 0x35);
        bt_ds4_speaker_enable(dev, true);
        run();
        a = audio_reports;
        for (int i = 0; i < 10; i++) { bt_ds4_speaker_data(dev, tone, 40, 3000); bt_ds4_tick(); run(); }
        CHECK(audio_reports > a, "audio over a multi-slot link");
        u8 mc[6] = { 0, 0x35, 0, 2, 0x10, 0 };
        CHECK(event(0x14, mc, 6, NULL) == 0, "the DS4's mode change consumed");
        for (int i = 0; i < 20; i++) { bt_ds4_tick(); run(); }
        a = audio_reports;
        for (int i = 0; i < 20; i++) { bt_ds4_speaker_data(dev, tone, 40, 3000); bt_ds4_tick(); run(); }
        CHECK(audio_reports == a, "none while the link is in sniff mode");
        mc[3] = 0;
        event(0x14, mc, 6, NULL);
        for (int i = 0; i < 10; i++) { bt_ds4_speaker_data(dev, tone, 40, 3000); bt_ds4_tick(); run(); }
        CHECK(audio_reports > a && audio_bad == 0, "and again once it's active (%d, slow %d stuck %d bad %d)", audio_reports - a, log_slow, log_stuck, audio_bad);

        /* the HOME menu's Disconnect while a sound plays */
        {
            int h = n_hci;
            for (int i = 0; i < 3; i++) { bt_ds4_speaker_data(dev, tone, 40, 3000); bt_ds4_tick(); run(); }
            dev->driver->disconnect(dev);
            bt_ds4_disconnect_device(dev);
            for (int i = 0; i < 3; i++) { bt_ds4_tick(); run(); }
            CHECK(last_output[3] == 0 && last_output[9] == 0 && last_output[10] == 0 &&
                      last_output[11] == 0, "disconnected while a sound plays: light bar off, audio off");
            CHECK(n_hci == h + 1 && rd16(last_hci()->d) == 0x0406 && rd16(last_hci()->d + 3) == 0x35,
                  "and the DS4 disconnected (HCI Disconnect sent)");
            cmd_status(0x0406, 0);
            discon_compl(0x35);
            int sv = log_saves;
            for (int i = 0; i < 2 * 200; i++) bt_ds4_tick();
            CHECK(log_saves == sv + 1, "the log is saved 2 s later");
        }

        /* a link slower than the audio: packets complete 60 ms late */
        int stuck0 = log_stuck;
        connect_sdp_first(bd1, 0x36);
        bt_ds4_speaker_enable(dev, true);
        run();
        a = audio_reports;
        for (int i = 0; i < 200; i++) {
            bt_ds4_speaker_data(dev, tone, 40, 3000);
            bt_ds4_tick();
            completed_unreported += pump();
            if (i % 12 == 11) run();
            if (i == 100) dev->driver->set_rumble(dev, true);
        }
        run();
        CHECK(log_slow == 0 && log_stuck == stuck0 && audio_reports - a >= 8 && audio_bad == 0,
              "slow, not stuck: audio keeps going as the link allows (%d sent)", audio_reports - a);
        CHECK(last_output[7] == 0xFF, "and output reports still get through between reports");
        dev->driver->set_rumble(dev, false);
        run();
        discon_compl(0x36);
    }

    printf("garbage (ASan)\n");
    srand(1);
    connect_sdp_first(bd1, 0x31);
    for (int n = 0; n < 200000; n++) {
        int len = rand() % 80;
        for (int k = 0; k < len; k++) buf[k] = rand();
        if (rand() & 1) {
            if (len >= 2 && (rand() & 3) == 0) { buf[0] = 0x31 | ((rand() & 3) << 12 >> 8); buf[1] = 0; }
            bt_ds4_filter_acl_in(buf, len);
        } else {
            bt_ds4_filter_hci_event(buf, len);
        }
        if ((n & 1023) == 0) bt_ds4_tick();
    }
    CHECK(1, "200000 random packets, no crash");

    printf("%s: %d failure(s)\n", fails ? "FAILED" : "PASSED", fails);
    return fails != 0;
}
