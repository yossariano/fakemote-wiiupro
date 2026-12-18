/*
 * DualShock 4 controllers connected over Bluetooth. See bt_ds4.h.
 *
 * The DS4 pages the Wii when its PS button is pressed. We take over its
 * connection at the HCI level, before the software stack sees it:
 *  - its Connection Request is answered by us (Accept_Connection_Request), and
 *    its Link Key Request with the all-zero key ds4pair gave it;
 *  - every HCI event and ACL packet that belongs to it is consumed here, so the
 *    software stack never learns about the connection;
 *  - over that connection we speak L2CAP ourselves: the DS4 opens SDP (or the
 *    HID channels), we open HID control and interrupt, and read its input
 *    reports from the interrupt channel;
 *  - the controller is then handed to the fake Wiimote layer as an EGC input
 *    device, like a DS4 connected over USB.
 *
 * Our own HCI commands never overlap a command of the software stack: we only
 * send one when the stack has none outstanding, and the stack's next command is
 * held back (by main.c) until ours completes.
 *
 * Packets are parsed byte by byte (no structs or bitfields), so this file
 * behaves the same on the big-endian Starlet and in a host test.
 */
#include <string.h>

#include "bt_ds4.h"
#include "dbglog.h"
#include "driver_api.h"
#include "input_device.h"
#include "sbc_enc.h"
#include "utils.h"

/* HCI event codes */
#define EV_CON_COMPL                    0x03
#define EV_CON_REQ                      0x04
#define EV_DISCON_COMPL                 0x05
#define EV_AUTH_COMPL                   0x06
#define EV_REMOTE_NAME_REQ_COMPL        0x07
#define EV_ENCRYPTION_CHANGE            0x08
#define EV_CHANGE_CON_LINK_KEY_COMPL    0x09
#define EV_MASTER_LINK_KEY_COMPL        0x0A
#define EV_READ_REMOTE_FEATURES_COMPL   0x0B
#define EV_READ_REMOTE_VER_INFO_COMPL   0x0C
#define EV_QOS_SETUP_COMPL              0x0D
#define EV_COMMAND_COMPL                0x0E
#define EV_COMMAND_STATUS               0x0F
#define EV_FLUSH_OCCUR                  0x11
#define EV_ROLE_CHANGE                  0x12
#define EV_NUM_COMPL_PKTS               0x13
#define EV_MODE_CHANGE                  0x14
#define EV_PIN_CODE_REQ                 0x16
#define EV_LINK_KEY_REQ                 0x17
#define EV_LINK_KEY_NOTIFICATION        0x18
#define EV_MAX_SLOT_CHANGE              0x1B
#define EV_READ_CLOCK_OFFSET_COMPL      0x1C
#define EV_CON_PKT_TYPE_CHANGED         0x1D
#define EV_QOS_VIOLATION                0x1E
#define EV_PAGE_SCAN_MODE_CHANGE        0x1F
#define EV_PAGE_SCAN_REP_MODE_CHANGE    0x20
#define EV_FLOW_SPECIFICATION_COMPL     0x21
#define EV_READ_REMOTE_EXT_FEATURES     0x23
#define EV_SCO_CON_COMPL                0x2C
#define EV_SCO_CON_CHANGED              0x2D
#define EV_SNIFF_SUBRATING              0x2E
#define EV_ENCRYPTION_KEY_REFRESH       0x30
#define EV_IO_CAPABILITY_REQ            0x31
#define EV_IO_CAPABILITY_RSP            0x32
#define EV_USER_CONFIRM_REQ             0x33
#define EV_USER_PASSKEY_REQ             0x34
#define EV_REMOTE_OOB_DATA_REQ          0x35
#define EV_SIMPLE_PAIRING_COMPL         0x36
#define EV_LINK_SUPERVISION_TO_CHANGED  0x38
#define EV_ENHANCED_FLUSH_COMPL         0x39
#define EV_USER_PASSKEY_NOTIFICATION    0x3B
#define EV_KEYPRESS_NOTIFICATION        0x3C
#define EV_REMOTE_HOST_FEATURES         0x3D

/* HCI commands we send */
#define OP_DISCONNECT           0x0406
#define OP_ACCEPT_CON           0x0409
#define OP_REJECT_CON           0x040A
#define OP_READ_CLOCK           0x1407
#define OP_LINK_KEY_REPLY       0x040B
#define OP_LINK_KEY_NEG_REPLY   0x040C
#define OP_PIN_CODE_NEG_REPLY   0x040E
#define OP_WRITE_LINK_POLICY    0x080D
/* Role switch and sniff mode allowed, as the stack sets a Wii Remote's link */
#define PRO_LINK_POLICY         0x0005
#define OP_CHANGE_CON_PACKET_TYPE 0x040F
#define OP_WRITE_LINK_SUPERVISION_TIMEOUT 0x0C37
/* If the console stops answering (its Bluetooth module is reset when the IOS
 * is reloaded, without telling anyone), the DS4 gives up after this long and
 * can reconnect. Its default is 20 s, during which it is stuck. 2 s, in slots. */
#define DS4_LINK_SUPERVISION_TIMEOUT 0x0C80
/* An accepted connection uses one-slot packets (17 bytes of DM1) until the
 * host asks for more, as the software stack does for a Wiimote's: an audio
 * report wouldn't fit in the link's time. DM1, DH1, DM3, DH3, DM5, DH5 (and
 * the EDR ones, whose bits are "don't use"), the stack's own value. */
#define DS4_PACKET_TYPES        0xCC18
#define PKT_MULTI_SLOT          0xCC00 /* DM3, DH3, DM5, DH5 */
#define HCI_MODE_SNIFF          0x02

#define HCI_LINK_ACL            0x01
#define HCI_ROLE_MASTER         0x00
#define HCI_ERR_LIMITED_RESOURCES 0x0D
#define HCI_ERR_REMOTE_USER_TERMINATED 0x13
#define HCI_ERR_REMOTE_LOW_RESOURCES   0x14

/* ACL packet boundary flags */
#define ACL_PB_CONTINUE         0x1
#define ACL_PB_START            0x2

/* L2CAP */
#define L2CAP_SIGNAL_CID        0x0001
#define L2CAP_CMD_REJECT        0x01
#define L2CAP_CONNECT_REQ       0x02
#define L2CAP_CONNECT_RSP       0x03
#define L2CAP_CONFIG_REQ        0x04
#define L2CAP_CONFIG_RSP        0x05
#define L2CAP_DISCONNECT_REQ    0x06
#define L2CAP_DISCONNECT_RSP    0x07
#define L2CAP_ECHO_REQ          0x08
#define L2CAP_ECHO_RSP          0x09
#define L2CAP_INFO_REQ          0x0A
#define L2CAP_INFO_RSP          0x0B
#define L2CAP_CONN_SUCCESS      0x0000
#define L2CAP_CONN_PENDING      0x0001
#define L2CAP_CONN_BAD_PSM      0x0002
#define L2CAP_CONN_NO_RESOURCES 0x0004
#define L2CAP_OPT_MTU           0x01
#define L2CAP_OUR_MTU           672

/* HID over L2CAP */
#define HIDP_GET_REPORT_FEATURE 0x43
#define HIDP_CONTROL_UNPLUG     0x15
#define HIDP_DATA_INPUT         0xA1
#define HIDP_DATA_OUTPUT        0xA2

/* Wii U Pro Controller: a Wii Remote's protocol, the buttons and sticks where
 * an extension's bytes are (Linux's hid-wiimote, Nintendont's BT.c) */
#define PRO_VID                 0x057e
#define PRO_PID                 0x0330
#define WM_OUT_LEDS             0x11 /* LEDs << 4 | rumble */
#define WM_OUT_MODE             0x12 /* continuous << 2 | rumble, report */
#define WM_OUT_READ             0x17
#define WM_IN_STATUS            0x20
#define WM_IN_READ_DATA         0x21
#define WM_IN_ACK               0x22
#define WM_IN_EXT21             0x3D /* 21 extension bytes, no core buttons */
#define PRO_STICK_CENTER        0x800
/* A stick pushed all the way is about this far from its centre */
#define PRO_STICK_RANGE         1100
/* The mode asked again this often until its first input report (and once more
 * after a status report or an acknowledgement, which a clone sends first) */
#define PRO_MODE_RETRY          100
/* A controller the console doesn't list has this long to say it's a Wii U Pro
 * Controller (its extension ID), then it's disconnected and left to the stack */
#define PRO_VERIFY_TIMEOUT      (3 * 200)
/* Its channels are its own to open, as a Wii Remote's; if it hasn't by then, we do */
#define PRO_OPEN_AFTER          (1 * 200)

/* DS4 */
#define DS4_VID                 0x054c
#define DS4_PID                 0x05c4
#define DS4_REPORT_FULL         0x11
/* 0x12 - 0x19 are 0x11 with more (microphone audio) after the same state */
#define DS4_REPORT_FULL_LAST    0x19
#define DS4_REPORT_BASIC        0x01
#define DS4_FEATURE_CALIBRATION 0x05 /* reading it switches the DS4 to full reports */
#define DS4_OUTPUT_LEN          78   /* report 0x11, CRC included */
#define DS4_TOUCHPAD_W          1920
#define DS4_TOUCHPAD_H          940
#define DS4_ACC_RES_PER_G       8192
/* Output report 0x11 */
#define DS4_HW_CONTROL          0xC0 /* HID, CRC32 */
#define DS4_AUDIO_ON            0xA0
#define DS4_AUDIO_LATCH         0x85 /* byte 25 of the 0x11, with the audio path on (DS4 Sound Link) */
#define DS4_FLAGS_MOTOR_LIGHT   0x03 /* motor and light bar fields valid */
#define DS4_FLAGS_VOLUME        0xF0 /* headphone L/R, microphone, speaker volumes valid */
/* A Wii Remote has one motor, stronger than the DS4's light one at 192 */
#define DS4_RUMBLE_LIGHT        0xFF /* right motor */
#define DS4_RUMBLE_HEAVY        0x60 /* left motor */
#define DS4_SPEAKER_VOLUME      0x4F /* the highest DS4 Sound Link documents */
/* Output report 0x12: SBC audio for the speaker. 6 header bytes (0x12 0x40 0xA0, the frame
 * counter, 0x02), 2 SBC frames (16 ms at 16 kHz), padding, CRC32. 147 bytes on the link
 * every 16 ms, 2 ACL packets: 9.2 KB/s, where the console's link carried 12.6 at most.
 * (The PS4 sends 0x14 with 2 frames of 32 kHz, 8 ms; PCs 0x17 with 4.) 0x14 with 4
 * frames (32 ms) stuttered on a DS4 v2, which seems to wait for so many reports once it
 * runs dry, and more with 5 (40 ms): 0x12 plays clean on both (v45) */
#define DS4_REPORT_AUDIO        0x12
#define DS4_AUDIO_LEN           142
#define DS4_AUDIO_FRAMES        2
#define SPK_BITPOOL             25
_Static_assert(6 + DS4_AUDIO_FRAMES * SBC_FRAME_LEN(SPK_BITPOOL) + 4 <= DS4_AUDIO_LEN, "the frames fit");
/* The SBC's rate (sbc_enc.c): 16 kHz, the lowest SBC has, half the data of the
 * 32 kHz PCs send (the console's link carries far less). Far above the Wii
 * Remote's. */
#define DS4_AUDIO_RATE          16000
#define DS4_AUDIO_TARGET_SPEAKER 0x02

/* Timings, in ticks of 5 ms */
#define ACCEPT_TIMEOUT          (5 * 200)  /* Connection Request to Connection Complete */
#define SETUP_TIMEOUT           (10 * 200) /* connection to working HID channels */
#define HCI_COMMAND_TIMEOUT     (2 * 200)
#define HOST_COMMAND_TIMEOUT    (1 * 200)
#define ACL_COMPLETION_TIMEOUT  (1 * 200)
#define MAX_ACL_IN_FLIGHT       8 /* an audio report's packets and a 0x11 */
/* Controller ACL buffers kept from the software stack for our packets: output
 * reports for each connection, and room for L2CAP signalling */
#define ACL_SIGNALLING_ROOM 1
/* Of the controller's buffers, always kept for a connected DS4's reports */
#define DS4_RESERVE 2
#define ACL_BUFFERS_WANTED  (BT_DS4_MAX_CONNECTIONS * MAX_ACL_IN_FLIGHT + ACL_SIGNALLING_ROOM)

#define RX_BUFFER_SIZE          128

/* The speaker's samples (at the fake Wiimote's rate) waiting to be resampled
 * and sent: 85 ms at the 6 kHz the stack streams at, against the link's stalls */
#define SPK_FIFO_SIZE   512 /* a power of 2 */
/* No more samples for this long: the sound is over, send what's left */
#define SPK_FLUSH_TICKS 8
/* The Wii mutes the speaker around each sound it plays: after a mute, what was
 * queued plays out, and the sound goes on as one if it's back this soon */
#define SPK_LINGER_TICKS 100
/* The log isn't saved while sound plays (a NAND write stalls the Bluetooth
 * traffic): it waits for this long without any */
#define SAVE_QUIET_TICKS (2 * 200)
/* The test tone: 6 kHz samples, a triangle of 6000 / 16 = 375 Hz. They're
 * timed by the dongle's clock (Read_Clock: 3200 a second), not by ticks: the
 * timer behind those runs late when the console is busy */
#define TONE_RATE 6000
#define CLOCK_HZ  3200
#define CLOCK_READ_TICKS 4
/* Reports whose samples are all within this are silence: not sent (games
 * stream silence between sounds, and the radio has better things to do) */
#define SPK_SILENCE     64
/* The samples' real rate is measured over this long from the first ones (the
 * rate register's may not be what the stack streams at): 100 ms */
#define SPK_MEASURE_TICKS 20
/* An audio report's packets not complete after this long: something is wrong
 * (the controller isn't sending them): audio stops on the connection, rather
 * than hold the buffers and messages everything else needs, until its packets
 * complete again or the speaker is switched on again */
#define AUDIO_STUCK_TICKS 100 /* (the dongle reports a lone packet done ~250 ms late) */
/* Messages left for HCI commands and output reports while audio is sent */
#define AUDIO_SPARE_MSGS  2
/* An audio report's L2CAP frame (header, HIDP byte, report) */
#define AUDIO_FRAME_LEN (4 + 1 + DS4_AUDIO_LEN)
/* Its ACL packets carry this much of it at most: a report in 2. Their USB
 * transfers (121 bytes) are two USB packets as an output report's (87 bytes)
 * are: larger ones (343 bytes) jammed the dongle's ACL OUT endpoint for good.
 * Each fits one 3-slot radio packet (DH3: 183 bytes). Copied into our messages
 * (OWN_MSG_DATA_SIZE) as those are. */
#define AUDIO_FRAG      117
_Static_assert(4 + AUDIO_FRAG < 128, "two USB packets of 64 bytes at most");
/* How fast the link carries audio depends on things we can't see (which radio
 * packets the controller picks, how often it serves the DS4's link): the
 * settings below are each tried for a second of sound the link didn't keep up
 * with, and the one that carried the most is kept (for all DS4s, until the IOS
 * is reloaded). On the console the link carried the same with the DS4's input
 * reports every 2, 4, 8 or 16 ms (it sends them every 8 ms or so whatever we
 * ask), about 150 ACL packets of 83 bytes a second with 5 in the controller at
 * a time, and half as many of 117 bytes. ACL packets of 83 bytes fit one radio
 * slot (3-DH1); 117 bytes take three. Tried: how many may wait in the
 * controller (within the buffers kept for us). */
#define DS4_POLL_MS_AUDIO 8
static const struct {
    u8 flight, frag;
} audio_cfgs[] = { { 5, 83 }, { 7, 83 }, { 6, 83 }, { 4, 83 }, { 7, AUDIO_FRAG } };
#define AUDIO_CFGS ARRAY_SIZE(audio_cfgs)
static u8 audio_cfg;   /* the setting in use */
static u8 audio_trial; /* settings tried; AUDIO_CFGS once one is kept */
static u16 audio_score[AUDIO_CFGS]; /* bytes/s each carried */
/* A window of the link's statistics while sound plays (logged, and to score
 * the settings): 1 s. Link-bound: the samples piling up (more than a report's
 * waiting). A window that was for at least half of it scores. */
#define AUDIO_WINDOW      200
#define AUDIO_WINDOW_LOGS 12 /* windows logged each time the speaker goes on */
#define DEFAULT_ACL_MTU 339 /* the Wii's controller */

/* The DS4's speaker (the fake Wiimote's sound, SBC encoded) takes room the
 * module doesn't have beside the Wii U Pro Controller: built with
 * FAKEMOTE_DS4_SPEAKER or without (the speaker's entry points then do nothing,
 * and the compiler drops the rest) */
#ifdef FAKEMOTE_DS4_SPEAKER
#define HAVE_SPEAKER 1
#else
#define HAVE_SPEAKER 0
#endif

enum { CH_SDP, CH_CTRL, CH_INTR, NUM_CHANNELS };
static const u16 channel_psm[NUM_CHANNELS] = { 0x0001, 0x0011, 0x0013 };

enum {
    CH_CLOSED,
    CH_WAIT_CONNECT_RSP, /* we asked to open it */
    CH_CONFIG,           /* open, configuring */
    CH_OPEN,
    CH_WAIT_DISCONNECT_RSP,
};

typedef struct {
    u8 state;
    bool by_us;              /* we opened it */
    bool local_config_done;  /* the DS4 accepted our configuration */
    bool remote_config_done; /* we accepted the DS4's configuration */
    bool config_retried;
    u16 lcid;                /* our channel id */
    u16 rcid;                /* the DS4's */
} channel_t;

enum { CONN_FREE, CONN_ACCEPTING, CONN_CONNECTED };
enum { KIND_DS4, KIND_PRO };

typedef struct {
    egc_input_device_t device; /* first, for its alignment */
    u8 state;
    u8 kind;      /* KIND_DS4 or KIND_PRO */
    /* Wii U Pro Controller */
    bool pro_unverified; /* not in the console's list: taken on trial */
    bool pro_mode_dirty; /* the reporting mode is to be asked */
    bool pro_id_dirty;   /* the extension ID is to be read */
    bool pro_calibrated;
    u8 pro_leds;         /* the Wiimote's four, bits 0-3 */
    u16 pro_mode_ticks;  /* since the mode was last asked */
    s16 pro_center[4];   /* the sticks at rest: LX, RX, LY, RY */
    u8 bdaddr[6]; /* HCI (little-endian) order */
    u16 handle;
    u32 ticks;    /* since the Connection Request / Connection Complete */
    bool disconnecting;
    channel_t ch[NUM_CHANNELS];
    u16 abandoned_lcid; /* our request that lost a race with the DS4's own */
    bool hid_up;
    bool device_added;
    bool got_input;
    bool got_full; /* a full (0x11) report came: it takes output reports now */
    u16 full_ticks; /* since then, to RESEND_AFTER_FULL's last */
    u8 led[3];
    bool rumble_on;
    /* Rumble was turned on, and that isn't sent yet: a pulse shorter than an
     * output report's round trip is sent too, as a Wii Remote would feel it */
    bool rumble_pulse;
    bool output_dirty;
    /* Speaker */
    bool spk_on;    /* the sound pipeline is on: the speaker, or still playing out */
    bool spk_want;  /* the fake Wiimote's speaker is on and not muted */
    u8 spk_linger;  /* ticks left playing out after a mute (0: none) */
    bool tone;      /* the test tone plays (Share + touchpad click) */
    bool tone_held;
    u8 short_reports; /* short input reports in a row after full ones */
    u8 input_quiet;   /* ticks since its last input report */
    u8 tone_phase;
    bool spk_used;  /* it was on: the 0x11 reports carry the volumes */
    bool spk_primed; /* a sound has started: send as soon as a report is ready */
    u16 spk_frame;  /* SBC frames sent (the silent ones skipped don't count) */
    u16 spk_idle;   /* ticks since the last samples */
    u32 spk_rate;   /* the samples' rate: the register's, then the measured one */
    u32 spk_reg_rate; /* the rate register's */
    u32 spk_meas_start, spk_meas_samples; /* ticks, samples since the first ones */
    bool spk_measuring, spk_measured;
    u32 spk_step;   /* input samples per output sample, Q16 */
    u32 spk_phase;  /* between spk_fifo[spk_rd] and the next sample, Q16 */
    u16 spk_rd, spk_count;
    u8 spk_reports, spk_skipped; /* for the log, up to 255 */
    bool spk_logged;
    s16 spk_fifo[SPK_FIFO_SIZE];
    sbc_enc_t sbc;
    u8 acl_in_flight;
    /* The first audio report since the speaker went on: packets to complete
     * before it has (for the log), and ticks since it started */
    u8 audio_pending;
    u8 audio_wait_ticks;
    bool audio_done_logged;
    u16 spk_dropped;    /* samples lost (the FIFO full: the link slower than the audio) */
    u8 spk_max_gap;     /* the longest wait for a completed packet while it played */
    u16 audio_len, audio_pos; /* the audio report being sent: its bytes, those sent */
    /* This window's: ticks, packets completed, input reports, link-bound ticks,
     * sums of our free messages and packets in flight (each tick) */
    u16 win_ticks, win_done, win_inputs, win_bound, win_free, win_flight;
    u8 win_logs;
    bool audio_stuck;
    u16 pkt_type;       /* the link's packet types: 0 until the controller says */
    u8 link_mode;       /* active, hold, sniff, park */
    u32 acl_wait_ticks;
    u8 rx[RX_BUFFER_SIZE];
    u16 rx_len, rx_total;
} conn_t;

static u8 listed[BT_DS4_MAX_LISTED][6]; /* HCI order */
static int num_listed;
/* Wii U Pro Controllers: the console's paired ones (BT.DINF's whose name ends
 * in -UC), then those taken on trial (bt_ds4_filter_hci_event(), EV_CON_REQ) */
static u8 pro_listed[BT_PRO_MAX_LISTED][6];
static int num_pro, num_pro_paired;
/* The stack's own devices (Wii Remotes, the Balance Board), never taken */
static u8 stack_devs[BT_STACK_MAX_DEVS][6];
static int num_stack_devs;
/* Unlisted controllers that weren't Wii U Pro Controllers: the stack's next time */
#define MAX_DENIED 4
static u8 denied[MAX_DENIED][6];
static u8 num_denied, next_denied;
static bool pro_enabled = true;
/* The dongle's clock as last read for the test tone (clk_wait: ticks a read
 * has been out, 0 if none), the tone's samples due, the ticks counted in a
 * second of the clock */
static u32 clk_last, clk_sec, tone_frac;
static u16 tone_due, clk_ticks, ticks_min, ticks_max;
static u8 clk_wait;
static bool clk_have;

static conn_t conns[BT_DS4_MAX_CONNECTIONS];
static u16 next_lcid;
static u8 next_ident;

/* Connections from before this IOS was loaded (their controller still thinks
 * it's connected): we disconnect them, and swallow what they send meanwhile */
#define MAX_STALE_HANDLES 2
static u16 stale_handles[MAX_STALE_HANDLES];
static u8 next_stale;

/* Ticks a software stack's HCI_Reset has been held while our DS4s disconnect */
#define RESET_HOLD_TIMEOUT (1 * 200)
static u16 reset_hold_ticks;

/* Our HCI commands, sent one at a time */
#define CMD_QUEUE_SIZE 8
#define CMD_MAX_LEN    32
static struct {
    u16 len;
    u8 data[CMD_MAX_LEN];
} cmd_queue[CMD_QUEUE_SIZE];
static int cmd_head, cmd_count;
static u16 cmd_in_flight;     /* opcode, 0 if none */
static u32 cmd_in_flight_ticks;
static u16 host_cmd_in_flight; /* opcode of the software stack's command, 0 if none */
static u32 host_cmd_ticks;
static u16 cmd_timed_out; /* our command that timed out: its late reply is ours too */

/* Controller ACL buffers kept for us (bt_ds4_reserve_acl_buffers()), 0 if unknown */
static int acl_buffers;
static u8 save_wanted;   /* after SAVE_QUIET_TICKS without sound: SAVE_ROUTINE or SAVE_KEEP */
enum { SAVE_ROUTINE = 1, SAVE_KEEP };
static u16 save_quiet;   /* ticks without sound (or since a disconnection) */
static u16 acl_total;    /* the controller's ACL buffers (the stack is told of them all) */
static u16 stack_in_ctl, stack_waiting; /* the stack's packets: in the controller, held back */
/* The controller's largest ACL packet data */
static u16 acl_mtu = DEFAULT_ACL_MTU;

/* The audio report being sent (its L2CAP frame at audio_pkt + 4), copied into
 * our messages an ACL packet at a time (audio_continue()) */
static u8 audio_pkt[4 + AUDIO_FRAME_LEN];
static conn_t *audio_owner;
static u32 now_ticks; /* bt_ds4_tick()s */

/* The output (light bar, rumble, volumes) again this many ticks (5 ms) after
 * the first full report: a DS4 v2 (CUH-ZCT2) still drops the one sent with
 * that report, a v1 takes it */
static const u16 RESEND_AFTER_FULL[] = { 20, 100, 300 };
static s16 audio_pcm[SBC_FRAME_SAMPLES];

/* Same as the USB DS4 driver */
static const egc_device_description_t ds4_description = {
    .vendor_id = DS4_VID,
    .product_id = DS4_PID,
    .available_buttons =
        BIT(EGC_GAMEPAD_BUTTON_DPAD_UP) | BIT(EGC_GAMEPAD_BUTTON_DPAD_DOWN) |
        BIT(EGC_GAMEPAD_BUTTON_DPAD_LEFT) | BIT(EGC_GAMEPAD_BUTTON_DPAD_RIGHT) |
        BIT(EGC_GAMEPAD_BUTTON_NORTH) | BIT(EGC_GAMEPAD_BUTTON_EAST) |
        BIT(EGC_GAMEPAD_BUTTON_SOUTH) | BIT(EGC_GAMEPAD_BUTTON_WEST) |
        BIT(EGC_GAMEPAD_BUTTON_LEFT_SHOULDER) | BIT(EGC_GAMEPAD_BUTTON_RIGHT_SHOULDER) |
        BIT(EGC_GAMEPAD_BUTTON_LEFT_PADDLE1) | BIT(EGC_GAMEPAD_BUTTON_RIGHT_PADDLE1) |
        BIT(EGC_GAMEPAD_BUTTON_BACK) | BIT(EGC_GAMEPAD_BUTTON_START) |
        BIT(EGC_GAMEPAD_BUTTON_GUIDE) | BIT(EGC_GAMEPAD_BUTTON_LEFT_STICK) |
        BIT(EGC_GAMEPAD_BUTTON_RIGHT_STICK) | BIT(EGC_GAMEPAD_BUTTON_TOUCHPAD),
    .available_axes = BIT(EGC_GAMEPAD_AXIS_LEFTX) | BIT(EGC_GAMEPAD_AXIS_LEFTY) |
                      BIT(EGC_GAMEPAD_AXIS_RIGHTX) | BIT(EGC_GAMEPAD_AXIS_RIGHTY),
    .type = EGC_DEVICE_TYPE_GAMEPAD,
    .num_touch_points = 2,
    .num_leds = 4,
    .num_accelerometers = 1,
    .has_rumble = true,
};

static const egc_device_driver_t bt_ds4_driver;

/* ---- helpers ---- */

static inline u16 rd16(const u8 *p)
{
    return p[0] | (p[1] << 8);
}

static inline void wr16(u8 *p, u16 v)
{
    p[0] = v & 0xff;
    p[1] = v >> 8;
}

#if DEBUG
#define log_bdaddr(what, bdaddr)                                                                   \
    LOG_DEBUG("BT DS4 %02x:%02x:%02x:%02x:%02x:%02x: %s\n", (bdaddr)[5], (bdaddr)[4], (bdaddr)[3], \
              (bdaddr)[2], (bdaddr)[1], (bdaddr)[0], what)
#else
#define log_bdaddr(what, bdaddr) (void)(bdaddr)
#endif

static bool is_stale(u16 handle)
{
    for (int i = 0; i < MAX_STALE_HANDLES; i++)
        if (stale_handles[i] == handle + 1) /* 0: free */
            return true;
    return false;
}

static bool in_list(u8 (*list)[6], int n, const u8 *bdaddr)
{
    for (int i = 0; i < n; i++)
        if (memcmp(list[i], bdaddr, 6) == 0)
            return true;
    return false;
}

static bool is_pro(const u8 *bdaddr)
{
    return in_list(pro_listed, num_pro, bdaddr);
}

/* Ours: a listed DS4 or a Wii U Pro Controller */
static bool is_listed(const u8 *bdaddr)
{
    return in_list(listed, num_listed, bdaddr) || is_pro(bdaddr);
}

/* Whether any controller of ours can connect: page scan is kept on, and the
 * controller's ACL buffers are shared out */
static bool any_listed(void)
{
    return num_listed > 0 || num_pro > 0 || pro_enabled;
}

static void pro_forget(const u8 *bdaddr)
{
    /* (The paired ones stay) */
    for (int i = num_pro_paired; i < num_pro; i++) {
        if (memcmp(pro_listed[i], bdaddr, 6) == 0) {
            for (num_pro--; i < num_pro; i++)
                memcpy(pro_listed[i], pro_listed[i + 1], 6);
            return;
        }
    }
}

/* A connection request from a device neither we nor the stack list: a Wii U
 * Pro Controller paired on the Wii U side, as far as we can tell (cod: the
 * request's class of device, a peripheral's). Taken on trial. */
static bool pro_take_unlisted(const u8 *bdaddr, const u8 *cod)
{
    if (!pro_enabled || (cod[1] & 0x1f) != 0x05)
        return false;
    if (in_list(stack_devs, num_stack_devs, bdaddr) || in_list(denied, num_denied, bdaddr))
        return false;
    if (num_pro == BT_PRO_MAX_LISTED) {
        if (num_pro_paired == BT_PRO_MAX_LISTED)
            return false;
        /* The oldest trial one not connected makes room */
        for (int i = num_pro_paired; i < num_pro; i++) {
            bool used = false;
            for (int k = 0; k < BT_DS4_MAX_CONNECTIONS; k++)
                used |= conns[k].state != CONN_FREE && !memcmp(conns[k].bdaddr, pro_listed[i], 6);
            if (!used) {
                u8 old[6];
                memcpy(old, pro_listed[i], 6);
                pro_forget(old);
                break;
            }
        }
        if (num_pro == BT_PRO_MAX_LISTED)
            return false;
    }
    memcpy(pro_listed[num_pro++], bdaddr, 6);
    return true;
}

static conn_t *conn_by_bdaddr(const u8 *bdaddr)
{
    for (int i = 0; i < BT_DS4_MAX_CONNECTIONS; i++)
        if (conns[i].state != CONN_FREE && memcmp(conns[i].bdaddr, bdaddr, 6) == 0)
            return &conns[i];
    return NULL;
}

static conn_t *conn_by_handle(u16 handle)
{
    for (int i = 0; i < BT_DS4_MAX_CONNECTIONS; i++)
        if (conns[i].state == CONN_CONNECTED && conns[i].handle == handle)
            return &conns[i];
    return NULL;
}

static conn_t *conn_by_device(egc_input_device_t *device)
{
    for (int i = 0; i < BT_DS4_MAX_CONNECTIONS; i++)
        if (&conns[i].device == device)
            return &conns[i];
    return NULL;
}

static void conn_clear(conn_t *conn)
{
    memset(conn, 0, sizeof(*conn));
}

static conn_t *conn_alloc(const u8 *bdaddr)
{
    for (int i = 0; i < BT_DS4_MAX_CONNECTIONS; i++) {
        if (conns[i].state == CONN_FREE) {
            conn_clear(&conns[i]);
            memcpy(conns[i].bdaddr, bdaddr, 6);
            if (is_pro(bdaddr)) {
                conns[i].kind = KIND_PRO;
                conns[i].pro_unverified = !in_list(pro_listed, num_pro_paired, bdaddr);
            }
            return &conns[i];
        }
    }
    return NULL;
}

/* The connection is gone: tell the fake Wiimote layer and forget it */
static void conn_teardown(conn_t *conn)
{
    log_bdaddr("disconnected", conn->bdaddr);
    dbglog(DL_DS4_DOWN, conn - conns, conn->device_added, MIN2(conn->ticks / 200, 0xFFFF));
    /* Gone within 10 s of connecting: something went wrong (a game dropping a DS4 v2),
     * the log kept */
    if (conn->hid_up && conn->ticks < 10 * 200) {
        save_wanted = SAVE_KEEP;
        save_quiet = 0;
    }
    if (conn->device_added) {
        conn->device_added = false;
        input_device_handle_removed(&conn->device, NULL);
    }
    /* Taken on trial and never shown to be a Wii U Pro Controller: not ours */
    if (conn->kind == KIND_PRO && conn->pro_unverified)
        pro_forget(conn->bdaddr);
    conn_clear(conn);
}

/* ---- our HCI commands ---- */

static void try_send_hci_command(void)
{
    if (cmd_in_flight || host_cmd_in_flight || cmd_count == 0)
        return;
    if (bt_ds4_platform_send_hci_command(cmd_queue[cmd_head].data, cmd_queue[cmd_head].len) < 0)
        return; /* retried on the next tick */
    cmd_in_flight = rd16(cmd_queue[cmd_head].data);
    cmd_in_flight_ticks = 0;
    dbglog(DL_DS4_CMD, 0, cmd_in_flight, 0);
    cmd_head = (cmd_head + 1) % CMD_QUEUE_SIZE;
    cmd_count--;
}

static void queue_hci_command(u16 opcode, const void *params, u8 plen)
{
    if (cmd_count == CMD_QUEUE_SIZE || 3 + plen > CMD_MAX_LEN) {
        LOG_DEBUG("BT DS4: HCI command 0x%04x dropped\n", opcode);
        return;
    }
    int i = (cmd_head + cmd_count) % CMD_QUEUE_SIZE;
    wr16(cmd_queue[i].data, opcode);
    cmd_queue[i].data[2] = plen;
    memcpy(cmd_queue[i].data + 3, params, plen);
    cmd_queue[i].len = 3 + plen;
    cmd_count++;
    try_send_hci_command();
}

static void queue_disconnect(conn_t *conn, u8 reason)
{
    u8 p[3];
    wr16(p, conn->handle);
    p[2] = reason;
    conn->disconnecting = true;
    queue_hci_command(OP_DISCONNECT, p, sizeof(p));
}

static void queue_reject(const u8 *bdaddr, u8 reason)
{
    u8 p[7];
    memcpy(p, bdaddr, 6);
    p[6] = reason;
    queue_hci_command(OP_REJECT_CON, p, sizeof(p));
}

/* A Command Complete / Status for opcode: true if it answered our command */
static bool handle_command_done(u16 opcode)
{
    if (opcode != 0 && opcode == cmd_in_flight) {
        cmd_in_flight = 0;
        cmd_timed_out = 0;
        bt_ds4_platform_release_held_commands();
        return true;
    }
    /* The late reply to one of ours that timed out: the software stack never
     * sent it (unless it has one of the same in flight, which gets it) */
    if (opcode != 0 && opcode == cmd_timed_out) {
        cmd_timed_out = 0;
        if (opcode != host_cmd_in_flight) {
            dbglog(DL_CMD_LATE, 0, opcode, 0);
            return true;
        }
    }
    if (opcode != 0 && opcode == host_cmd_in_flight) {
        host_cmd_in_flight = 0;
        try_send_hci_command();
    }
    return false;
}

/* ---- L2CAP ---- */

static int send_l2cap(conn_t *conn, u16 cid, const u8 *data, u16 len)
{
    u8 buf[8 + 1 + DS4_OUTPUT_LEN];

    /* (Not between the ACL packets of an audio report) */
    if (len > sizeof(buf) - 8 || conn->audio_len)
        return -1;
    wr16(buf, conn->handle | (ACL_PB_START << 12));
    wr16(buf + 2, len + 4);
    wr16(buf + 4, len);
    wr16(buf + 6, cid);
    memcpy(buf + 8, data, len);
    if (bt_ds4_platform_send_acl(buf, len + 8) < 0)
        return -1;
    if (conn->acl_in_flight++ == 0)
        conn->acl_wait_ticks = 0;
    return 0;
}

static void send_signal(conn_t *conn, u8 code, u8 ident, const u8 *data, u16 len)
{
    u8 buf[4 + 16];

    if (len > sizeof(buf) - 4)
        return;
    buf[0] = code;
    buf[1] = ident;
    wr16(buf + 2, len);
    memcpy(buf + 4, data, len);
    send_l2cap(conn, L2CAP_SIGNAL_CID, buf, len + 4);
}

static u8 new_ident(void)
{
    if (++next_ident == 0)
        next_ident = 1;
    return next_ident;
}

static u16 new_lcid(void)
{
    if (next_lcid < 0x0040 || next_lcid == 0xffff)
        next_lcid = 0x0040;
    return next_lcid++;
}

static channel_t *channel_by_lcid(conn_t *conn, u16 lcid)
{
    for (int i = 0; i < NUM_CHANNELS; i++)
        if (conn->ch[i].state != CH_CLOSED && conn->ch[i].lcid == lcid)
            return &conn->ch[i];
    return NULL;
}

static void send_config_req(conn_t *conn, channel_t *ch, bool with_mtu)
{
    u8 p[8];
    wr16(p, ch->rcid);
    wr16(p + 2, 0); /* flags */
    p[4] = L2CAP_OPT_MTU;
    p[5] = 2;
    wr16(p + 6, L2CAP_OUR_MTU);
    send_signal(conn, L2CAP_CONFIG_REQ, new_ident(), p, with_mtu ? 8 : 4);
}

static void open_channel(conn_t *conn, int idx)
{
    channel_t *ch = &conn->ch[idx];
    u8 p[4];

    memset(ch, 0, sizeof(*ch));
    ch->state = CH_WAIT_CONNECT_RSP;
    ch->by_us = true;
    ch->lcid = new_lcid();
    wr16(p, channel_psm[idx]);
    wr16(p + 2, ch->lcid);
    send_signal(conn, L2CAP_CONNECT_REQ, new_ident(), p, sizeof(p));
}

static void close_channel(conn_t *conn, int idx)
{
    memset(&conn->ch[idx], 0, sizeof(conn->ch[idx]));
    /* Without both HID channels there is no controller */
    if (idx != CH_SDP && conn->hid_up) {
        conn->hid_up = false;
        if (conn->device_added) {
            conn->device_added = false;
            input_device_handle_removed(&conn->device, NULL);
        }
        log_bdaddr("HID channel closed", conn->bdaddr);
    }
}

static void hid_start(conn_t *conn);

static void check_channel_open(conn_t *conn, int idx)
{
    channel_t *ch = &conn->ch[idx];

    if (ch->state != CH_CONFIG || !ch->local_config_done || !ch->remote_config_done)
        return;
    ch->state = CH_OPEN;
    LOG_DEBUG("BT DS4: channel 0x%x open\n", channel_psm[idx]);

    /* The DS4 opens SDP and waits for us to open the HID channels. If it opens
     * HID control itself, it opens interrupt too. */
    if (idx == CH_SDP && conn->ch[CH_CTRL].state == CH_CLOSED)
        open_channel(conn, CH_CTRL);
    else if (idx == CH_CTRL && ch->by_us && conn->ch[CH_INTR].state == CH_CLOSED)
        open_channel(conn, CH_INTR);

    if (!conn->hid_up && conn->ch[CH_CTRL].state == CH_OPEN && conn->ch[CH_INTR].state == CH_OPEN)
        hid_start(conn);
}

static void handle_connect_req(conn_t *conn, u8 ident, const u8 *d, u16 len)
{
    u8 rsp[8];
    u16 psm, scid, result = L2CAP_CONN_SUCCESS;
    int idx = -1;
    channel_t *ch = NULL;

    if (len < 4)
        return;
    psm = rd16(d);
    scid = rd16(d + 2);
    for (int i = 0; i < NUM_CHANNELS; i++)
        if (channel_psm[i] == psm)
            idx = i;

    if (idx < 0) {
        result = L2CAP_CONN_BAD_PSM;
    } else {
        ch = &conn->ch[idx];
        if (ch->state == CH_WAIT_CONNECT_RSP) {
            /* Both sides opened it at once: keep the DS4's, drop ours when it's answered */
            conn->abandoned_lcid = ch->lcid;
        } else if (ch->state != CH_CLOSED) {
            result = L2CAP_CONN_NO_RESOURCES;
        }
    }

    if (result == L2CAP_CONN_SUCCESS) {
        memset(ch, 0, sizeof(*ch));
        ch->state = CH_CONFIG;
        ch->lcid = new_lcid();
        ch->rcid = scid;
    }
    wr16(rsp, result == L2CAP_CONN_SUCCESS ? ch->lcid : 0);
    wr16(rsp + 2, scid);
    wr16(rsp + 4, result);
    wr16(rsp + 6, 0);
    send_signal(conn, L2CAP_CONNECT_RSP, ident, rsp, sizeof(rsp));
    if (result == L2CAP_CONN_SUCCESS)
        send_config_req(conn, ch, true);
}

static void handle_connect_rsp(conn_t *conn, const u8 *d, u16 len)
{
    u16 dcid, scid, result;
    channel_t *ch;

    if (len < 8)
        return;
    dcid = rd16(d);
    scid = rd16(d + 2);
    result = rd16(d + 4);

    if (conn->abandoned_lcid && scid == conn->abandoned_lcid) {
        if (result == L2CAP_CONN_PENDING)
            return;
        conn->abandoned_lcid = 0;
        if (result == L2CAP_CONN_SUCCESS) {
            u8 p[4];
            wr16(p, dcid);
            wr16(p + 2, scid);
            send_signal(conn, L2CAP_DISCONNECT_REQ, new_ident(), p, sizeof(p));
        }
        return;
    }

    ch = channel_by_lcid(conn, scid);
    if (!ch || ch->state != CH_WAIT_CONNECT_RSP)
        return;
    if (result == L2CAP_CONN_PENDING)
        return;
    if (result != L2CAP_CONN_SUCCESS) {
        LOG_DEBUG("BT DS4: channel refused (0x%x)\n", result);
        close_channel(conn, ch - conn->ch);
        return;
    }
    ch->rcid = dcid;
    ch->state = CH_CONFIG;
    send_config_req(conn, ch, true);
}

static void handle_config_req(conn_t *conn, u8 ident, const u8 *d, u16 len)
{
    u8 rsp[6];
    channel_t *ch;
    u16 flags;

    if (len < 4)
        return;
    ch = channel_by_lcid(conn, rd16(d));
    flags = rd16(d + 2);
    if (!ch || (ch->state != CH_CONFIG && ch->state != CH_OPEN)) {
        /* Command reject: invalid CID */
        u8 rej[6];
        wr16(rej, 0x0002);
        wr16(rej + 2, rd16(d));
        wr16(rej + 4, 0);
        send_signal(conn, L2CAP_CMD_REJECT, ident, rej, sizeof(rej));
        return;
    }
    /* Accept whatever the DS4 asks for: its MTU is larger than any report */
    wr16(rsp, ch->rcid);
    wr16(rsp + 2, 0);
    wr16(rsp + 4, 0); /* success */
    send_signal(conn, L2CAP_CONFIG_RSP, ident, rsp, sizeof(rsp));
    if (!(flags & 1)) {
        ch->remote_config_done = true;
        check_channel_open(conn, ch - conn->ch);
    }
}

static void handle_config_rsp(conn_t *conn, const u8 *d, u16 len)
{
    channel_t *ch;
    u16 result;

    if (len < 6)
        return;
    ch = channel_by_lcid(conn, rd16(d));
    result = rd16(d + 4);
    if (!ch || ch->state != CH_CONFIG)
        return;
    if (result != 0) {
        /* Try once more without options, then give up on the channel */
        if (!ch->config_retried) {
            ch->config_retried = true;
            send_config_req(conn, ch, false);
        }
        return;
    }
    ch->local_config_done = true;
    check_channel_open(conn, ch - conn->ch);
}

static void handle_disconnect_req(conn_t *conn, u8 ident, const u8 *d, u16 len)
{
    channel_t *ch;

    if (len < 4)
        return;
    /* The response echoes the request */
    send_signal(conn, L2CAP_DISCONNECT_RSP, ident, d, 4);
    ch = channel_by_lcid(conn, rd16(d));
    if (ch)
        close_channel(conn, ch - conn->ch);
}

static void handle_disconnect_rsp(conn_t *conn, const u8 *d, u16 len)
{
    channel_t *ch;

    if (len < 4)
        return;
    ch = channel_by_lcid(conn, rd16(d + 2));
    if (ch && ch->state == CH_WAIT_DISCONNECT_RSP)
        close_channel(conn, ch - conn->ch);
}

static void handle_signal(conn_t *conn, const u8 *p, u16 len)
{
    while (len >= 4) {
        u8 code = p[0], ident = p[1];
        u16 clen = rd16(p + 2);
        const u8 *d = p + 4;

        if (clen > len - 4)
            break;
        switch (code) {
        case L2CAP_CONNECT_REQ:
            handle_connect_req(conn, ident, d, clen);
            break;
        case L2CAP_CONNECT_RSP:
            handle_connect_rsp(conn, d, clen);
            break;
        case L2CAP_CONFIG_REQ:
            handle_config_req(conn, ident, d, clen);
            break;
        case L2CAP_CONFIG_RSP:
            handle_config_rsp(conn, d, clen);
            break;
        case L2CAP_DISCONNECT_REQ:
            handle_disconnect_req(conn, ident, d, clen);
            break;
        case L2CAP_DISCONNECT_RSP:
            handle_disconnect_rsp(conn, d, clen);
            break;
        case L2CAP_ECHO_REQ:
            send_signal(conn, L2CAP_ECHO_RSP, ident, d, clen <= 16 ? clen : 0);
            break;
        case L2CAP_INFO_REQ: {
            u8 rsp[4];
            wr16(rsp, clen >= 2 ? rd16(d) : 0);
            wr16(rsp + 2, 0x0001); /* not supported */
            send_signal(conn, L2CAP_INFO_RSP, ident, rsp, sizeof(rsp));
            break;
        }
        case L2CAP_CMD_REJECT:
        case L2CAP_ECHO_RSP:
        case L2CAP_INFO_RSP:
            break;
        default: {
            u8 rej[2] = { 0, 0 }; /* command not understood */
            send_signal(conn, L2CAP_CMD_REJECT, ident, rej, sizeof(rej));
            break;
        }
        }
        p += 4 + clen;
        len -= 4 + clen;
    }
}

/* ---- HID ---- */

static u32 crc32_le(u32 crc, const u8 *buf, int len)
{
    crc = ~crc;
    while (len--) {
        crc ^= *buf++;
        for (int k = 0; k < 8; k++)
            crc = (crc >> 1) ^ (0xEDB88320 & -(crc & 1));
    }
    return ~crc;
}

/* Whether n more ACL packets can be sent on the connection: within our share of the
 * controller's buffers, leaving room for signalling; past DS4_RESERVE, within what the
 * stack's packets (in the controller and held back) leave free */
static bool acl_room(const conn_t *conn, int n)
{
    int total = 0, limit;

    if (conn->acl_in_flight + n >
        (conn->spk_on ? audio_cfgs[audio_cfg].flight : MAX_ACL_IN_FLIGHT))
        return false;
    if (!acl_buffers)
        return true;
    limit = acl_buffers > ACL_SIGNALLING_ROOM ? acl_buffers - ACL_SIGNALLING_ROOM : 1;
    for (int i = 0; i < BT_DS4_MAX_CONNECTIONS; i++)
        total += conns[i].acl_in_flight;
    /* (Within DS4_RESERVE the stack's held back ones don't count: those wait for us) */
    if (total + n + stack_in_ctl + (total + n > DS4_RESERVE ? stack_waiting : 0) > acl_total)
        return false;
    /* (With nothing in flight, what we kept is enough for an audio report) */
    return total ? total + n <= limit : n <= acl_buffers;
}

/* The report's CRC32 (over the HIDP byte too) in its last 4 bytes */
static void pro_send_output(conn_t *conn);

static void seal_report(u8 *buf, int len)
{
    u32 crc = crc32_le(0, buf, len - 4);
    for (int i = 0; i < 4; i++)
        buf[len - 4 + i] = crc >> (8 * i);
}

/* ---- Wii U Pro Controller ---- */

static const egc_device_description_t pro_description = {
    .vendor_id = PRO_VID,
    .product_id = PRO_PID,
    .available_buttons =
        BIT(EGC_GAMEPAD_BUTTON_DPAD_UP) | BIT(EGC_GAMEPAD_BUTTON_DPAD_DOWN) |
        BIT(EGC_GAMEPAD_BUTTON_DPAD_LEFT) | BIT(EGC_GAMEPAD_BUTTON_DPAD_RIGHT) |
        BIT(EGC_GAMEPAD_BUTTON_NORTH) | BIT(EGC_GAMEPAD_BUTTON_EAST) |
        BIT(EGC_GAMEPAD_BUTTON_SOUTH) | BIT(EGC_GAMEPAD_BUTTON_WEST) |
        BIT(EGC_GAMEPAD_BUTTON_LEFT_SHOULDER) | BIT(EGC_GAMEPAD_BUTTON_RIGHT_SHOULDER) |
        BIT(EGC_GAMEPAD_BUTTON_LEFT_PADDLE1) | BIT(EGC_GAMEPAD_BUTTON_RIGHT_PADDLE1) |
        BIT(EGC_GAMEPAD_BUTTON_BACK) | BIT(EGC_GAMEPAD_BUTTON_START) |
        BIT(EGC_GAMEPAD_BUTTON_GUIDE) | BIT(EGC_GAMEPAD_BUTTON_LEFT_STICK) |
        BIT(EGC_GAMEPAD_BUTTON_RIGHT_STICK),
    .available_axes = BIT(EGC_GAMEPAD_AXIS_LEFTX) | BIT(EGC_GAMEPAD_AXIS_LEFTY) |
                      BIT(EGC_GAMEPAD_AXIS_RIGHTX) | BIT(EGC_GAMEPAD_AXIS_RIGHTY),
    .type = EGC_DEVICE_TYPE_GAMEPAD,
    .num_touch_points = 0,
    .num_leds = 4,
    .num_accelerometers = 0,
    .has_rumble = true,
};

/* One Wii Remote output report on the interrupt channel. Each carries the
 * rumble motor's state in its first byte's bit 0. */
static bool pro_send_report(conn_t *conn, u8 id, const u8 *payload, int len)
{
    u8 buf[2 + 8];

    if (len > 8 || !acl_room(conn, 1))
        return false;
    buf[0] = HIDP_DATA_OUTPUT;
    buf[1] = id;
    memcpy(buf + 2, payload, len);
    if (conn->rumble_on || conn->rumble_pulse)
        buf[2] |= 0x01;
    return send_l2cap(conn, conn->ch[CH_INTR].rcid, buf, 2 + len) == 0;
}

/* What's to be sent, one report at a time: the LEDs and rumble, the reporting
 * mode, the read of the extension ID */
static void pro_send_output(conn_t *conn)
{
    if (!conn->hid_up)
        return;
    if (conn->output_dirty) {
        u8 leds = conn->pro_leds << 4;
        if (!pro_send_report(conn, WM_OUT_LEDS, &leds, 1))
            return;
        /* A pulse that's over: off again */
        conn->output_dirty = conn->rumble_pulse && !conn->rumble_on;
        conn->rumble_pulse = false;
    }
    if (conn->pro_mode_dirty) {
        /* Reports when something changes, as Nintendont asks for them */
        const u8 mode[2] = { 0x00, WM_IN_EXT21 };
        if (!pro_send_report(conn, WM_OUT_MODE, mode, sizeof(mode)))
            return;
        conn->pro_mode_dirty = false;
        conn->pro_mode_ticks = 0;
    }
    if (conn->pro_id_dirty) {
        /* The extension's ID: 6 bytes of register 0xA400FA */
        const u8 read[6] = { 0x04, 0xA4, 0x00, 0xFA, 0x00, 0x06 };
        if (!pro_send_report(conn, WM_OUT_READ, read, sizeof(read)))
            return;
        conn->pro_id_dirty = false;
    }
}

static s16 pro_axis(int v)
{
    v = v * 32767 / PRO_STICK_RANGE;
    return v > 32767 ? 32767 : v < -32767 ? -32767 : v;
}

/* e: the 21 extension bytes of report 0x3D (hid-wiimote's wiimod_pro_in_ext()) */
static void pro_parse_input(conn_t *conn, const u8 *e)
{
    egc_input_state_t *state = &conn->device.state;
    int raw[4];
    u32 b = 0;

    /* LX, RX, LY, RY: 12 bits each, up and right the larger */
    for (int i = 0; i < 4; i++)
        raw[i] = e[2 * i] | ((e[2 * i + 1] & 0x0f) << 8);
    if (!conn->pro_calibrated) {
        /* Where the sticks rest, from the first report (unless one is held then) */
        conn->pro_calibrated = true;
        for (int i = 0; i < 4; i++) {
            int off = raw[i] - PRO_STICK_CENTER;
            conn->pro_center[i] = (off > -500 && off < 500) ? raw[i] : PRO_STICK_CENTER;
        }
    }
    state->gamepad.axes[EGC_GAMEPAD_AXIS_LEFTX] = pro_axis(raw[0] - conn->pro_center[0]);
    state->gamepad.axes[EGC_GAMEPAD_AXIS_RIGHTX] = pro_axis(raw[1] - conn->pro_center[1]);
    state->gamepad.axes[EGC_GAMEPAD_AXIS_LEFTY] = pro_axis(raw[2] - conn->pro_center[2]);
    state->gamepad.axes[EGC_GAMEPAD_AXIS_RIGHTY] = pro_axis(raw[3] - conn->pro_center[3]);

    /* The buttons: 0 when pressed. By where they are (EGC's are an Xbox pad's
     * places): the Pro Controller's B is the one at the bottom */
    if (!(e[8] & 0x80))
        b |= BIT(EGC_GAMEPAD_BUTTON_DPAD_RIGHT);
    if (!(e[8] & 0x40))
        b |= BIT(EGC_GAMEPAD_BUTTON_DPAD_DOWN);
    if (!(e[8] & 0x20))
        b |= BIT(EGC_GAMEPAD_BUTTON_LEFT_SHOULDER); /* L */
    if (!(e[8] & 0x10))
        b |= BIT(EGC_GAMEPAD_BUTTON_BACK); /* - */
    if (!(e[8] & 0x08))
        b |= BIT(EGC_GAMEPAD_BUTTON_GUIDE); /* HOME */
    if (!(e[8] & 0x04))
        b |= BIT(EGC_GAMEPAD_BUTTON_START); /* + */
    if (!(e[8] & 0x02))
        b |= BIT(EGC_GAMEPAD_BUTTON_RIGHT_SHOULDER); /* R */
    if (!(e[9] & 0x80))
        b |= BIT(EGC_GAMEPAD_BUTTON_LEFT_PADDLE1); /* ZL */
    if (!(e[9] & 0x40))
        b |= BIT(EGC_GAMEPAD_BUTTON_SOUTH); /* B */
    if (!(e[9] & 0x20))
        b |= BIT(EGC_GAMEPAD_BUTTON_WEST); /* Y */
    if (!(e[9] & 0x10))
        b |= BIT(EGC_GAMEPAD_BUTTON_EAST); /* A */
    if (!(e[9] & 0x08))
        b |= BIT(EGC_GAMEPAD_BUTTON_NORTH); /* X */
    if (!(e[9] & 0x04))
        b |= BIT(EGC_GAMEPAD_BUTTON_RIGHT_PADDLE1); /* ZR */
    if (!(e[9] & 0x02))
        b |= BIT(EGC_GAMEPAD_BUTTON_DPAD_LEFT);
    if (!(e[9] & 0x01))
        b |= BIT(EGC_GAMEPAD_BUTTON_DPAD_UP);
    if (!(e[10] & 0x02))
        b |= BIT(EGC_GAMEPAD_BUTTON_LEFT_STICK);
    if (!(e[10] & 0x01))
        b |= BIT(EGC_GAMEPAD_BUTTON_RIGHT_STICK);
    state->gamepad.buttons = b;
}

static bool pro_add_device(conn_t *conn);
static void pro_deny(conn_t *conn);

static void pro_interrupt_data(conn_t *conn, const u8 *d, u16 len)
{
    /* The Wii U Pro Controller's extension ID */
    static const u8 pro_id[4] = { 0xA4, 0x20, 0x01, 0x20 };

    if (len < 2 || d[0] != HIDP_DATA_INPUT)
        return;
    switch (d[1]) {
    case WM_IN_EXT21:
        if (len < 2 + 21 || !conn->device_added)
            return;
        pro_parse_input(conn, d + 2);
        if (!conn->got_input) {
            conn->got_input = true;
            dbglog(DL_PRO, conn - conns, 2, d[12] << 8 | d[11]);
        }
        break;
    case WM_IN_READ_DATA:
        /* buttons (2), size - 1 << 4 | error, address (2), data (16) */
        if (len < 2 + 21 || !conn->pro_unverified)
            return;
        dbglog(DL_PRO, conn - conns, 3 | d[4] << 8, d[9] << 8 | d[12]);
        if ((d[4] & 0x0f) == 0 && memcmp(d + 2 + 5 + 2, pro_id, sizeof(pro_id)) == 0) {
            conn->pro_unverified = false;
            pro_add_device(conn);
        } else if ((d[4] & 0x0f) == 0) {
            /* Something else answered: a Wii Remote with an extension, say */
            pro_deny(conn);
        } else {
            /* (An error: a clone not ready yet. Asked again with the mode) */
        }
        break;
    case WM_IN_STATUS:
    case WM_IN_ACK:
        /* A status report resets the reporting mode of a Wii Remote; a clone
         * takes the mode only after its first acknowledgement */
        if (!conn->got_input && conn->pro_mode_ticks > 4) {
            conn->pro_mode_dirty = true;
            pro_send_output(conn);
        }
        break;
    }
}

/* Output report 0x11 on the interrupt channel, as Linux hid-playstation sends it */
static void try_send_output(conn_t *conn)
{
    u8 buf[1 + DS4_OUTPUT_LEN];
    u8 *rep = buf + 1;
    bool rumble = conn->rumble_on || conn->rumble_pulse;

    if (conn->kind == KIND_PRO) {
        pro_send_output(conn);
        return;
    }
    if (!conn->hid_up || !conn->output_dirty || !acl_room(conn, 1))
        return;
    memset(buf, 0, sizeof(buf));
    buf[0] = HIDP_DATA_OUTPUT;
    rep[0] = DS4_REPORT_FULL;
    rep[1] = DS4_HW_CONTROL;
    rep[3] = DS4_FLAGS_MOTOR_LIGHT;
    rep[6] = rumble ? DS4_RUMBLE_LIGHT : 0;
    rep[7] = rumble ? DS4_RUMBLE_HEAVY : 0;
    rep[8] = conn->led[0];
    rep[9] = conn->led[1];
    rep[10] = conn->led[2];
    if (conn->spk_used) {
        /* The speaker's volume (the headphones' and microphone's 0), and the
         * audio path on while it plays */
        rep[3] |= DS4_FLAGS_VOLUME;
        if (conn->spk_on) {
            rep[1] |= DS4_POLL_MS_AUDIO;
            rep[2] = DS4_AUDIO_ON;
            rep[24] = DS4_SPEAKER_VOLUME;
            rep[25] = DS4_AUDIO_LATCH;
        }
    }
    seal_report(buf, sizeof(buf));
    if (send_l2cap(conn, conn->ch[CH_INTR].rcid, buf, sizeof(buf)) == 0) {
        /* A pulse that's over: off again */
        conn->output_dirty = rumble && !conn->rumble_on;
        conn->rumble_pulse = false;
    }
}

/* ---- speaker ---- */

/* The next n samples at 16 kHz, linearly interpolated from the FIFO's (0 once
 * it's empty) */
static void spk_resample(conn_t *conn, s16 *out, int n)
{
    for (int i = 0; i < n; i++) {
        s32 a = 0, b = 0;
        if (conn->spk_count) {
            a = b = conn->spk_fifo[conn->spk_rd];
            if (conn->spk_count > 1)
                b = conn->spk_fifo[(conn->spk_rd + 1) & (SPK_FIFO_SIZE - 1)];
        }
        out[i] = a + (((b - a) * (s32)(conn->spk_phase >> 1)) >> 15);
        conn->spk_phase += conn->spk_step;
        while (conn->spk_phase >= 0x10000 && conn->spk_count) {
            conn->spk_phase -= 0x10000;
            conn->spk_rd = (conn->spk_rd + 1) & (SPK_FIFO_SIZE - 1);
            conn->spk_count--;
        }
        /* Out of samples: the next ones start a new sound */
        if (!conn->spk_count)
            conn->spk_phase = 0;
    }
}

/* Whether audio_pkt[] holds a report not all sent yet */
static bool audio_pkt_busy(void)
{
    return audio_owner && audio_owner->state == CONN_CONNECTED && audio_owner->audio_len;
}

/* Send what's left of the audio report at audio_pkt + 4, an ACL packet at a
 * time as controller buffers and our messages allow (two of those are kept for
 * HCI commands). Nothing else goes on the connection meanwhile. */
static void audio_continue(conn_t *conn)
{
    if (!HAVE_SPEAKER)
        return;
    u8 buf[4 + AUDIO_FRAG];
    u16 frag = MIN2(acl_mtu, audio_cfgs[audio_cfg].frag);

    while (conn->audio_pos < conn->audio_len) {
        u16 chunk = MIN2(frag, conn->audio_len - conn->audio_pos);
        if (!acl_room(conn, 1) || bt_ds4_platform_free_msgs() <= AUDIO_SPARE_MSGS)
            return; /* the rest after the next completed packets, or tick */
        wr16(buf, conn->handle | ((conn->audio_pos ? ACL_PB_CONTINUE : ACL_PB_START) << 12));
        wr16(buf + 2, chunk);
        memcpy(buf + 4, audio_pkt + 4 + conn->audio_pos, chunk);
        if (bt_ds4_platform_send_acl(buf, 4 + chunk) < 0)
            return;
        if (conn->acl_in_flight++ == 0)
            conn->acl_wait_ticks = 0;
        conn->audio_pos += chunk;
    }
    conn->audio_len = 0;
}

static void spk_log_first(conn_t *conn, u16 result)
{
    if (!conn->spk_logged) {
        conn->spk_logged = true;
        dbglog(DL_SPK_AUDIO, conn - conns, conn->spk_rate, result);
    }
}

/* Whether the next input samples (n of them) are all silence */
static bool spk_silent(const conn_t *conn, u32 n)
{
    for (u32 i = 0; i < n && i < conn->spk_count; i++) {
        s16 v = conn->spk_fifo[(conn->spk_rd + i) & (SPK_FIFO_SIZE - 1)];
        if (v > SPK_SILENCE || v < -SPK_SILENCE)
            return false;
    }
    return true;
}

/* Output report 0x17: the next 32 ms of sound, once there are enough samples
 * for it (or the sound is over) */
static void spk_try_send(conn_t *conn)
{
    if (!HAVE_SPEAKER)
        return;
    u8 *frame = audio_pkt + 4, *rep = frame + 5;
    const u8 frames = DS4_AUDIO_FRAMES;
    const u16 len = DS4_AUDIO_LEN, flen = SBC_FRAME_LEN(SPK_BITPOOL);
    u32 need;

    if (!conn->hid_up || conn->kind != KIND_DS4)
        return;
    if (conn->audio_len) {
        audio_continue(conn);
        return;
    }
    if (!conn->spk_on || conn->audio_stuck)
        return;
    /* No sound until the DS4 has settled, its output report sent again for the last time
     * (RESEND_AFTER_FULL): a DS4 v2 given sound half a second after connecting (Mario
     * Galaxy's connection sound) ended the connection itself (v48). Meanwhile the
     * samples are dropped */
    if (!conn->got_full || conn->full_ticks < RESEND_AFTER_FULL[ARRAY_SIZE(RESEND_AFTER_FULL) - 1]) {
        conn->spk_count = 0;
        return;
    }
    /* The link can't carry it: the samples are used up, nothing sent */
    bool link_ok = (conn->pkt_type & PKT_MULTI_SLOT) && conn->link_mode != HCI_MODE_SNIFF;
    need = ((conn->spk_phase + frames * SBC_FRAME_SAMPLES * conn->spk_step) >> 16) + 1;
    /* A sound starts with half a report more, against the Wii's jitter */
    if (!conn->spk_primed)
        need += need / 2;
    /* (A full FIFO goes too: at a high rate a report needs more than it holds) */
    if (conn->spk_count < need && conn->spk_count < SPK_FIFO_SIZE) {
        if (!conn->spk_count || conn->spk_idle <= SPK_FLUSH_TICKS)
            return;
    }
    /* Silence (or no way to send it): its samples are used up, nothing sent */
    if (!link_ok || spk_silent(conn, need)) {
        if (!link_ok)
            spk_log_first(conn, 3);
        else if (conn->spk_skipped < 255)
            conn->spk_skipped++;
        for (int i = 0; i < frames; i++)
            spk_resample(conn, audio_pcm, SBC_FRAME_SAMPLES);
        conn->spk_primed = conn->spk_count != 0;
        return;
    }
    /* An output report waiting goes first (none can between its packets) */
    if (conn->output_dirty)
        try_send_output(conn);
    /* (The next one goes while the last one's packets complete) */
    if (audio_pkt_busy() || !acl_room(conn, 1) ||
        bt_ds4_platform_free_msgs() <= AUDIO_SPARE_MSGS)
        return;

    wr16(frame, 1 + len);
    wr16(frame + 2, conn->ch[CH_INTR].rcid);
    frame[4] = HIDP_DATA_OUTPUT;
    rep[0] = DS4_REPORT_AUDIO;
    /* (0x40: 0xC8, as report 0x11's, silenced the DS4s and crashed a v2's link: v40) */
    rep[1] = 0x40;
    rep[2] = DS4_AUDIO_ON;
    wr16(rep + 3, conn->spk_frame);
    rep[5] = DS4_AUDIO_TARGET_SPEAKER;
    for (int i = 0; i < frames; i++) {
        spk_resample(conn, audio_pcm, SBC_FRAME_SAMPLES);
        sbc_enc_frame(&conn->sbc, audio_pcm, rep + 6 + i * flen, SPK_BITPOOL);
    }
    memset(rep + 6 + frames * flen, 0, len - 4 - 6 - frames * flen);
    seal_report(frame + 4, 1 + len);
    conn->spk_frame += frames;
    conn->spk_primed = conn->spk_count != 0;
    conn->audio_len = 4 + 1 + len;
    conn->audio_pos = 0;
    if (!conn->audio_done_logged && !conn->audio_pending) {
        u16 frag = MIN2(acl_mtu, audio_cfgs[audio_cfg].frag);
        conn->audio_pending = conn->acl_in_flight + (conn->audio_len + frag - 1) / frag;
        conn->audio_wait_ticks = 0;
    }
    audio_owner = conn;
    spk_log_first(conn, 0);
    if (conn->spk_reports < 255)
        conn->spk_reports++;
    audio_continue(conn);
}

/* A tick of sound playing: the link's statistics, and the settings tried */
static void audio_window(conn_t *conn)
{
    if (!HAVE_SPEAKER)
        return;
    u32 bytes;
    u16 bound;

    conn->win_bound += conn->spk_count > SPK_FIFO_SIZE / 2;
    conn->win_free += bt_ds4_platform_free_msgs();
    conn->win_flight += conn->acl_in_flight;
    if (++conn->win_ticks < AUDIO_WINDOW)
        return;
    bytes = MIN2((u32)conn->win_done * MIN2(acl_mtu, audio_cfgs[audio_cfg].frag), 0xFFFF);
    bound = conn->win_bound;
    /* (Not the silent seconds: the log is small) */
    if ((bytes || bound) && (conn->win_logs < AUDIO_WINDOW_LOGS || audio_trial < AUDIO_CFGS)) {
        if (conn->win_logs < 4)
            dbglog(DL_SPK_WIN2, conn - conns, conn->win_free / (AUDIO_WINDOW / 10),
                   conn->win_flight / (AUDIO_WINDOW / 10));
        conn->win_logs++;
        dbglog(DL_SPK_WIN, (conn - conns) << 7 | (audio_trial >= AUDIO_CFGS) << 6 | audio_cfg,
               bytes, (bound / 2) << 8 | MIN2(conn->win_inputs / 4, 255));
    }
    conn->win_ticks = conn->win_done = conn->win_inputs = 0;
    conn->win_bound = conn->win_free = conn->win_flight = 0;
    /* The link was the limit: score the setting, try the next or keep the best */
    if (audio_trial < AUDIO_CFGS && bound >= AUDIO_WINDOW / 2) {
        audio_score[audio_cfg] = bytes;
        dbglog_note(DLN_TRIAL_SCORE + audio_cfg, bytes);
        if (++audio_trial < AUDIO_CFGS) {
            audio_cfg = audio_trial;
        } else {
            for (u8 i = 0; i < AUDIO_CFGS; i++)
                if (audio_score[i] > audio_score[audio_cfg])
                    audio_cfg = i;
            dbglog(DL_SPK_WIN, (conn - conns) << 7 | 1 << 6 | audio_cfg, audio_score[audio_cfg],
                   0xFFFF);
            dbglog_note(DLN_TRIAL_KEPT, 0x100 | audio_cfg);
        }
        conn->output_dirty = true; /* (the poll interval) */
    }
}

/* The Wiimote's player LEDs as a light bar colour (red, green, blue), the USB
 * driver's: player 1 blue, 2 red, 3 green, 4 pink. The first LED lit picks it;
 * none lit, the light is off */
static void set_player_color(conn_t *conn, u32 leds)
{
    static const u8 colors[4][3] = { { 0, 0, 32 }, { 32, 0, 0 }, { 0, 32, 0 }, { 32, 0, 32 } };

    memset(conn->led, 0, sizeof(conn->led));
    for (int i = 0; i < 4; i++) {
        if (leds & (1u << i)) {
            memcpy(conn->led, colors[i], sizeof(conn->led));
            break;
        }
    }
    conn->output_dirty = true;
    try_send_output(conn);
}

static const egc_device_driver_t bt_pro_driver;

/* The Wii U Pro Controller is the fake Wiimote layer's from here */
static bool pro_add_device(conn_t *conn)
{
    egc_input_device_t *dev = &conn->device;

    memset(dev, 0, sizeof(*dev));
    dev->desc = &pro_description;
    dev->connection = EGC_CONNECTION_BT;
    dev->driver = &bt_pro_driver;
    dev->state.gamepad.touch_points[0].x = -1;
    dev->state.gamepad.touch_points[1].x = -1;
    conn->got_input = false;
    if (!input_device_add(dev)) {
        log_bdaddr("no free input device slot", conn->bdaddr);
        dbglog(DL_DS4_NO_SLOT, conn - conns, 0, 0);
        queue_disconnect(conn, HCI_ERR_REMOTE_LOW_RESOURCES);
        return false;
    }
    conn->device_added = true;
    return true;
}

/* Not a Wii U Pro Controller after all: disconnected, and the stack's the next
 * time it connects */
static void pro_deny(conn_t *conn)
{
    dbglog(DL_PRO, conn - conns, 4, conn->ticks);
    memcpy(denied[next_denied], conn->bdaddr, 6);
    next_denied = (next_denied + 1) % MAX_DENIED;
    if (num_denied < MAX_DENIED)
        num_denied++;
    if (!conn->disconnecting)
        queue_disconnect(conn, HCI_ERR_REMOTE_USER_TERMINATED);
}

static void pro_hid_start(conn_t *conn)
{
    conn->hid_up = true;
    log_bdaddr("Wii U Pro Controller connected", conn->bdaddr);
    dbglog(DL_DS4_UP, conn - conns, 1, conn->pro_unverified);
    save_wanted = MAX2(save_wanted, SAVE_ROUTINE);
    save_quiet = 0;

    /* All four LEDs until it's a player (the fake Wiimote sets its own then,
     * the game after that); the reporting mode; and for one on trial, its ID */
    conn->pro_leds = 0x0F;
    conn->output_dirty = true;
    conn->pro_mode_dirty = true;
    conn->pro_id_dirty = conn->pro_unverified;
    if (!conn->pro_unverified && !pro_add_device(conn))
        return;
    pro_send_output(conn);
}

static void hid_start(conn_t *conn)
{
    egc_input_device_t *dev = &conn->device;
    u8 get_calibration[2] = { HIDP_GET_REPORT_FEATURE, DS4_FEATURE_CALIBRATION };

    if (conn->kind == KIND_PRO) {
        pro_hid_start(conn);
        return;
    }
    conn->hid_up = true;
    log_bdaddr("connected", conn->bdaddr);
    dbglog(DL_DS4_UP, conn - conns, 0, 0);
    /* Saved again SAVE_QUIET_TICKS later: what the stack made of it, should the
     * software crash on it (fakemote runs on, but no combo reaches us then) */
    save_wanted = MAX2(save_wanted, SAVE_ROUTINE);
    save_quiet = 0;

    /* Reading the calibration switches the DS4 to full (0x11) reports; we
     * don't need the data itself */
    send_l2cap(conn, conn->ch[CH_CTRL].rcid, get_calibration, sizeof(get_calibration));

    /* Player 1's colour for the first DS4, 2's for the next: the fake Wiimote
     * sets its own when it's up (input_device_resume), the game after that */
    set_player_color(conn, 1u << (conn - conns));

    memset(dev, 0, sizeof(*dev));
    dev->desc = &ds4_description;
    dev->connection = EGC_CONNECTION_BT;
    dev->driver = &bt_ds4_driver;
    dev->state.gamepad.touch_points[0].x = -1;
    dev->state.gamepad.touch_points[1].x = -1;
    conn->got_input = conn->got_full = false;
    if (!input_device_add(dev)) {
        /* Rather than stay connected, lit and doing nothing: off, as a Wiimote
         * the console has no room for */
        log_bdaddr("no free input device slot", conn->bdaddr);
        dbglog(DL_DS4_NO_SLOT, conn - conns, 0, 0);
        queue_disconnect(conn, HCI_ERR_REMOTE_LOW_RESOURCES);
        return;
    }
    conn->device_added = true;
}

static void read_touch(const u8 *f, egc_point_t *point)
{
    if (f[0] & 0x80) { /* not touching */
        point->x = -1;
        point->y = 0;
        return;
    }
    u32 x = f[1] | ((f[2] & 0x0f) << 8);
    u32 y = (f[2] >> 4) | (f[3] << 4);
    x = x * EGC_GAMEPAD_TOUCH_RES / DS4_TOUCHPAD_W;
    y = y * EGC_GAMEPAD_TOUCH_RES / DS4_TOUCHPAD_H;
    point->x = x > EGC_GAMEPAD_TOUCH_RES ? EGC_GAMEPAD_TOUCH_RES : x;
    point->y = y > EGC_GAMEPAD_TOUCH_RES ? EGC_GAMEPAD_TOUCH_RES : y;
}

/* d points at the left stick X byte: the same layout as USB report 0x01 after its id */
static void spk_set(conn_t *conn, bool on);

static void parse_input(conn_t *conn, const u8 *d, bool full)
{
    egc_input_state_t *state = &conn->device.state;
    u32 b = 0;
    u8 hat = d[4] & 0x0f;

    if (hat == 0 || hat == 1 || hat == 7)
        b |= BIT(EGC_GAMEPAD_BUTTON_DPAD_UP);
    if (hat == 3 || hat == 4 || hat == 5)
        b |= BIT(EGC_GAMEPAD_BUTTON_DPAD_DOWN);
    if (hat == 5 || hat == 6 || hat == 7)
        b |= BIT(EGC_GAMEPAD_BUTTON_DPAD_LEFT);
    if (hat == 1 || hat == 2 || hat == 3)
        b |= BIT(EGC_GAMEPAD_BUTTON_DPAD_RIGHT);
    if (d[4] & 0x10)
        b |= BIT(EGC_GAMEPAD_BUTTON_WEST); /* square */
    if (d[4] & 0x20)
        b |= BIT(EGC_GAMEPAD_BUTTON_SOUTH); /* cross */
    if (d[4] & 0x40)
        b |= BIT(EGC_GAMEPAD_BUTTON_EAST); /* circle */
    if (d[4] & 0x80)
        b |= BIT(EGC_GAMEPAD_BUTTON_NORTH); /* triangle */
    if (d[5] & 0x01)
        b |= BIT(EGC_GAMEPAD_BUTTON_LEFT_SHOULDER); /* L1 */
    if (d[5] & 0x02)
        b |= BIT(EGC_GAMEPAD_BUTTON_RIGHT_SHOULDER); /* R1 */
    if (d[5] & 0x04)
        b |= BIT(EGC_GAMEPAD_BUTTON_LEFT_PADDLE1); /* L2, as the USB driver maps it */
    if (d[5] & 0x08)
        b |= BIT(EGC_GAMEPAD_BUTTON_RIGHT_PADDLE1); /* R2 */
    if (d[5] & 0x10)
        b |= BIT(EGC_GAMEPAD_BUTTON_BACK); /* SHARE */
    if (d[5] & 0x20)
        b |= BIT(EGC_GAMEPAD_BUTTON_START); /* OPTIONS */
    if (d[5] & 0x40)
        b |= BIT(EGC_GAMEPAD_BUTTON_LEFT_STICK); /* L3 */
    if (d[5] & 0x80)
        b |= BIT(EGC_GAMEPAD_BUTTON_RIGHT_STICK); /* R3 */
    if (d[6] & 0x01)
        b |= BIT(EGC_GAMEPAD_BUTTON_GUIDE); /* PS */
    if (d[6] & 0x02)
        b |= BIT(EGC_GAMEPAD_BUTTON_TOUCHPAD);

    /* (Share + Options, which saves the diagnostic log, is input_device.c's)
     * Share + touchpad click: the test tone on or off. Built only with BT_DS4_TEST_TONE
     * (the host tests have it): for testing the speaker, not for play */
#ifdef BT_DS4_TEST_TONE
    {
        bool held = (d[5] & 0x10) && (d[6] & 0x02);
        if (held && !conn->tone_held) {
            spk_set(conn, false);
            conn->tone = !conn->tone;
            spk_set(conn, conn->tone);
        }
        conn->tone_held = held;
    }
#endif
    state->gamepad.buttons = b;
    state->gamepad.axes[EGC_GAMEPAD_AXIS_LEFTX] = egc_u8_to_s16(d[0]);
    state->gamepad.axes[EGC_GAMEPAD_AXIS_LEFTY] = egc_u8_to_s16(255 - d[1]);
    state->gamepad.axes[EGC_GAMEPAD_AXIS_RIGHTX] = egc_u8_to_s16(d[2]);
    state->gamepad.axes[EGC_GAMEPAD_AXIS_RIGHTY] = egc_u8_to_s16(255 - d[3]);

    if (full) {
#define ACCEL(off) ((s16)rd16(d + (off)) * EGC_ACCELEROMETER_RES_PER_G / DS4_ACC_RES_PER_G)
        /* The DS4's axes are X to its right, Y up out of its face and Z
         * towards the player. Give them as a Wiimote's held the same way: X
         * to its left, Y forward (to the screen) and Z up out of its face. */
        state->gamepad.accelerometer[0].x = -ACCEL(18);
        state->gamepad.accelerometer[0].y = -ACCEL(22);
        state->gamepad.accelerometer[0].z = ACCEL(20);
#undef ACCEL
        read_touch(d + 34, &state->gamepad.touch_points[0]);
        read_touch(d + 38, &state->gamepad.touch_points[1]);
    } else {
        state->gamepad.touch_points[0].x = -1;
        state->gamepad.touch_points[1].x = -1;
    }
}

static void hid_interrupt_data(conn_t *conn, const u8 *d, u16 len)
{
    if (conn->kind == KIND_PRO) {
        pro_interrupt_data(conn, d, len);
        return;
    }
    if (!conn->device_added || len < 2 || d[0] != HIDP_DATA_INPUT)
        return;
    if (d[1] >= DS4_REPORT_FULL && d[1] <= DS4_REPORT_FULL_LAST && len >= 4 + 42) {
        parse_input(conn, d + 4, true);
        conn->short_reports = 0;
        /* The output reports sent before it switched to full reports are
         * dropped (the light bar stayed white, the player's colour lost): the
         * light bar, rumble and volumes again, now it takes them */
        if (!conn->got_full) {
            conn->got_full = true;
            conn->full_ticks = 0;
            conn->output_dirty = true;
            try_send_output(conn);
        }
    } else if (d[1] == DS4_REPORT_BASIC && len >= 2 + 9) {
        parse_input(conn, d + 2, false);
        /* Back to short reports after full ones, a run of them: no touchpad or motion in
         * them. The output report again (then every 128), which asks for full ones */
        if (conn->got_full && (++conn->short_reports & 127) == 8) {
            dbglog(DL_LINK, conn - conns, 5, conn->short_reports);
            conn->output_dirty = true;
            try_send_output(conn);
        }
    } else
        return;
    conn->input_quiet = 0;
    conn->win_inputs++;
    if (!conn->got_input) {
        conn->got_input = true;
        LOG_DEBUG("BT DS4: first input report 0x%02x\n", d[1]);
    }
}

static void hid_control_data(conn_t *conn, const u8 *d, u16 len)
{
    /* Virtual cable unplug: the DS4 is going away */
    if (len >= 1 && d[0] == HIDP_CONTROL_UNPLUG && !conn->disconnecting)
        queue_disconnect(conn, HCI_ERR_REMOTE_USER_TERMINATED);
}

static void l2cap_frame(conn_t *conn, const u8 *f, u16 len)
{
    u16 plen, cid;
    channel_t *ch;

    if (len < 4)
        return;
    plen = rd16(f);
    cid = rd16(f + 2);
    if (plen > len - 4)
        return;
    if (cid == L2CAP_SIGNAL_CID) {
        handle_signal(conn, f + 4, plen);
        return;
    }
    ch = channel_by_lcid(conn, cid);
    if (!ch || ch->state != CH_OPEN)
        return;
    if (ch == &conn->ch[CH_INTR])
        hid_interrupt_data(conn, f + 4, plen);
    else if (ch == &conn->ch[CH_CTRL])
        hid_control_data(conn, f + 4, plen);
    /* SDP: the DS4 doesn't need answers */
}

/* ---- EGC driver for the fake Wiimote layer ---- */

static int bt_ds4_set_leds(egc_input_device_t *device, u32 leds)
{
    conn_t *conn = conn_by_device(device);
    if (!conn)
        return -1;
    set_player_color(conn, leds);
    return 0;
}

static int bt_ds4_set_rumble(egc_input_device_t *device, bool rumble_on)
{
    conn_t *conn = conn_by_device(device);
    if (!conn)
        return -1;
    if (rumble_on == conn->rumble_on)
        return 0;
    conn->rumble_on = rumble_on;
    conn->rumble_pulse |= rumble_on;
    conn->output_dirty = true;
    try_send_output(conn);
    return 0;
}


static void spk_set(conn_t *conn, bool on)
{
    if (!HAVE_SPEAKER)
        return;
    if (on == conn->spk_on)
        return;
    dbglog(DL_SPK, conn - conns, on, conn->spk_skipped << 8 | conn->spk_reports);
    /* (A new sound gets a new chance after a stall) */
    if (on)
        conn->audio_stuck = false;
    if (on)
        dbglog(DL_ACL_SIZE, 1, acl_mtu, acl_buffers);
    else {
        dbglog(DL_SPK_STATS, conn - conns, conn->spk_dropped, conn->spk_max_gap);
        /* It played for real (a second at least): the log saved, for the
         * link's statistics, once the sound is over */
        if (conn->spk_reports >= 30)
            save_wanted = SAVE_KEEP;
    }
    conn->spk_dropped = 0;
    conn->spk_max_gap = 0;
    conn->win_ticks = conn->win_done = conn->win_inputs = 0;
    conn->win_bound = conn->win_free = conn->win_flight = 0;
    conn->win_logs = 0;
    conn->spk_reports = conn->spk_skipped = 0;
    conn->spk_logged = conn->audio_done_logged = false;
    conn->spk_measuring = false; /* (a measurement done is kept) */
    conn->spk_on = on;
    conn->spk_want = on;
    conn->spk_linger = 0;
    conn->spk_used |= on;
    conn->spk_count = conn->spk_rd = 0;
    conn->spk_phase = 0;
    conn->spk_primed = false;
    memset(&conn->sbc, 0, sizeof(conn->sbc));
    conn->output_dirty = true;
}

void bt_ds4_speaker_enable(egc_input_device_t *device, bool on)
{
    if (!HAVE_SPEAKER)
        return;
    conn_t *conn = conn_by_device(device);
    if (!conn || conn->tone || conn->kind != KIND_DS4)
        return;
    if (on) {
        /* (Back before the last sound played out: it goes on as one) */
        conn->spk_want = true;
        conn->spk_linger = 0;
        spk_set(conn, true);
    } else if (conn->spk_want) {
        conn->spk_want = false;
        conn->spk_linger = SPK_LINGER_TICKS;
    }
    try_send_output(conn);
}

static void spk_feed(conn_t *conn, const s16 *samples, int n, u32 rate);

void bt_ds4_speaker_data(egc_input_device_t *device, const s16 *samples, int n, u32 rate)
{
    if (!HAVE_SPEAKER)
        return;
    conn_t *conn = conn_by_device(device);

    if (conn && conn->spk_want && !conn->tone && rate)
        spk_feed(conn, samples, n, rate);
}

static void spk_feed(conn_t *conn, const s16 *samples, int n, u32 rate)
{
    if (!HAVE_SPEAKER)
        return;
    if (rate != conn->spk_reg_rate) {
        conn->spk_reg_rate = conn->spk_rate = rate;
        conn->spk_step = (MIN2(rate, DS4_AUDIO_RATE) << 16) / DS4_AUDIO_RATE;
        conn->spk_measuring = conn->spk_measured = false;
    }
    /* Measured: the samples after the first ones, over SPK_MEASURE_TICKS. Near
     * the register's rate or a power of 2 times it (as if the stack streamed at
     * twice what the register says): that, exactly. */
    if (!conn->spk_measured) {
        if (!conn->spk_measuring) {
            conn->spk_measuring = true;
            conn->spk_meas_start = now_ticks;
            conn->spk_meas_samples = 0;
        } else {
            u32 dt = now_ticks - conn->spk_meas_start;
            conn->spk_meas_samples += n;
            if (dt >= SPK_MEASURE_TICKS) {
                u32 est = conn->spk_meas_samples * 200 / dt, use = est;
                for (u32 m = rate / 2; m <= rate * 4; m *= 2)
                    if (est * 5 >= m * 4 && est * 5 <= m * 6)
                        use = m;
                conn->spk_measured = true;
                dbglog(DL_SPK_RATE, conn - conns, est, rate);
                if (use && use != conn->spk_rate) {
                    conn->spk_rate = use;
                    conn->spk_step = (MIN2(use, DS4_AUDIO_RATE) << 16) / DS4_AUDIO_RATE;
                }
            }
        }
    }
    /* (What doesn't fit is lost) */
    for (int i = 0; i < n; i++) {
        if (conn->spk_count == SPK_FIFO_SIZE) {
            if (conn->spk_dropped < 0xFFFF)
                conn->spk_dropped++;
            continue;
        }
        conn->spk_fifo[(conn->spk_rd + conn->spk_count++) & (SPK_FIFO_SIZE - 1)] = samples[i];
    }
    conn->spk_idle = 0;
    spk_try_send(conn);
}

/* Called when the fake Wiimote is released (egc_input_device_suspend) */
static int bt_ds4_suspend(egc_input_device_t *device)
{
    conn_t *conn = conn_by_device(device);
    if (!conn)
        return -1;
    conn->led[0] = conn->led[1] = conn->led[2] = 0;
    conn->rumble_on = conn->rumble_pulse = false;
    conn->tone = false;
    spk_set(conn, false);
    conn->output_dirty = true;
    try_send_output(conn);
    return 0;
}

static const egc_device_driver_t bt_ds4_driver = {
    .disconnect = bt_ds4_suspend,
    .set_leds = bt_ds4_set_leds,
    .set_rumble = bt_ds4_set_rumble,
};

static int bt_pro_set_leds(egc_input_device_t *device, u32 leds)
{
    conn_t *conn = conn_by_device(device);
    if (!conn)
        return -1;
    conn->pro_leds = leds & 0x0F;
    conn->output_dirty = true;
    pro_send_output(conn);
    return 0;
}

/* Called when the fake Wiimote is released: all four LEDs, connected and nobody's */
static int bt_pro_suspend(egc_input_device_t *device)
{
    conn_t *conn = conn_by_device(device);
    if (!conn)
        return -1;
    conn->pro_leds = 0x0F;
    conn->rumble_on = conn->rumble_pulse = false;
    conn->output_dirty = true;
    pro_send_output(conn);
    return 0;
}

static const egc_device_driver_t bt_pro_driver = {
    .disconnect = bt_pro_suspend,
    .set_leds = bt_pro_set_leds,
    .set_rumble = bt_ds4_set_rumble,
};

bool bt_ds4_hold_reset(void)
{
    bool any = false;

    for (int i = 0; i < BT_DS4_MAX_CONNECTIONS; i++) {
        if (conns[i].state != CONN_CONNECTED)
            continue;
        any = true;
        if (!conns[i].disconnecting)
            queue_disconnect(&conns[i], HCI_ERR_REMOTE_USER_TERMINATED);
    }
    if (!any) {
        reset_hold_ticks = 0;
        return false;
    }
    if (!reset_hold_ticks) {
        reset_hold_ticks = 1;
        dbglog(DL_RESET_HOLD, 0, 0, 0);
    }
    return true;
}

bool bt_ds4_is_stale_handle(u16 handle)
{
    return is_stale(handle);
}

bool bt_ds4_filter_stale_acl(u16 handle)
{
    if (!is_stale(handle)) {
        u8 p[3];
        stale_handles[next_stale] = handle + 1;
        next_stale = (next_stale + 1) % MAX_STALE_HANDLES;
        dbglog(DL_STALE, 0, handle, 0);
        wr16(p, handle);
        p[2] = HCI_ERR_REMOTE_USER_TERMINATED;
        queue_hci_command(OP_DISCONNECT, p, sizeof(p));
    }
    return true;
}

/* The log is saved SAVE_QUIET_TICKS after the software stack disconnects a DS4
 * (the HOME menu's Disconnect, say) and after a DS4 connects: a diagnostic of what
 * happened, without the Share + Options combo */

void bt_ds4_disconnect_device(egc_input_device_t *device)
{
    conn_t *conn = conn_by_device(device);
    if (conn && !conn->disconnecting) {
        queue_disconnect(conn, HCI_ERR_REMOTE_USER_TERMINATED);
        save_wanted = MAX2(save_wanted, SAVE_ROUTINE);
        save_quiet = 0;
    }
}

int bt_ds4_resume(egc_input_device_t *device)
{
    device->suspended = false;
    return 0;
}

/* ---- public API ---- */

void bt_ds4_audio_trials_reset(void)
{
    audio_cfg = audio_trial = 0;
    memset(audio_score, 0, sizeof(audio_score));
}

void bt_ds4_init(void)
{
    num_listed = 0;
    num_pro = num_pro_paired = num_stack_devs = 0;
    num_denied = next_denied = 0;
    memset(conns, 0, sizeof(conns));
    cmd_head = cmd_count = 0;
    cmd_in_flight = host_cmd_in_flight = 0;
}

int bt_ds4_load_list(const u8 *data, u32 size)
{
    u32 count;
    const u8 *mac;

    num_listed = 0;
    if (size == 6) { /* ds4pair before the list: one MAC */
        count = 1;
        mac = data;
    } else {
        if (size < 4)
            return -1;
        count = ((u32)data[0] << 24) | ((u32)data[1] << 16) | ((u32)data[2] << 8) | data[3];
        mac = data + 4;
        if (count > BT_DS4_MAX_LISTED || 4 + 6 * count > size)
            return -1;
    }
    for (u32 i = 0; i < count; i++, mac += 6) {
        for (int j = 0; j < 6; j++)
            listed[i][j] = mac[5 - j];
        log_bdaddr("listed", listed[i]);
    }
    num_listed = count;
    return num_listed;
}

int bt_ds4_num_listed(void)
{
    return num_listed;
}

bool bt_ds4_wanted(void)
{
    return any_listed();
}

void bt_ds4_pro_enable(bool on)
{
    pro_enabled = on;
}

bool bt_ds4_add_pro(const u8 *bdaddr)
{
    if (num_pro_paired != num_pro || num_pro == BT_PRO_MAX_LISTED || is_pro(bdaddr))
        return false;
    memcpy(pro_listed[num_pro++], bdaddr, 6);
    num_pro_paired = num_pro;
    log_bdaddr("Wii U Pro Controller paired", bdaddr);
    return true;
}

void bt_ds4_add_stack_device(const u8 *bdaddr)
{
    if (num_stack_devs == BT_STACK_MAX_DEVS || in_list(stack_devs, num_stack_devs, bdaddr))
        return;
    memcpy(stack_devs[num_stack_devs++], bdaddr, 6);
}

int bt_ds4_num_pro(void)
{
    return num_pro_paired;
}

int bt_ds4_reserve_acl_buffers(int num_acl_pkts, int max_acl_size)
{
    acl_mtu = max_acl_size;
    bt_ds4_stack_acl_forget();
    dbglog(DL_ACL_SIZE, 0, max_acl_size, num_acl_pkts);
    /* The most the DS4s use (they share the controller's buffers with the stack's packets:
     * bt_ds4_stack_acl_room()): all but 2 (half at least); none without DS4s */
    acl_total = any_listed() ? num_acl_pkts : 0;
    acl_buffers = any_listed() ? MIN2(ACL_BUFFERS_WANTED, MAX2(num_acl_pkts / 2, num_acl_pkts - 2)) : 0;
    return acl_buffers;
}

void bt_ds4_request_save(void)
{
    save_wanted = SAVE_KEEP;
    save_quiet = 0;
}

/* The stack is told of all the controller's ACL buffers, as on a Wii without fakemote (it
 * shares them out between its links: told of 2, v34-v54, with a Wii Remote and a DS4 one
 * link's packets held up the other's, and the game dropped its player 2 when the HOME
 * menu's sound went to both). Ours use them too: the stack's packets to its own devices
 * that would overfill the controller are held back by the platform (main.c) and sent on
 * in order as buffers free up. A connected DS4 always has DS4_RESERVE of them for its
 * reports; past that, the stack's packets go first. */
#define INPUT_QUIET_TICKS 100
#define STACK_LINKS 6
static struct {
    u16 handle;
    u16 count; /* its packets in the controller */
} stack_links[STACK_LINKS];

/* The stack's traffic to its own devices, logged each second it has some: packets sent on,
 * held back first, completed by the controller; the most in the controller */
static u16 st_sent, st_held, st_done, st_ticks;
static u8 st_most;

static int ds4_in_flight(int *reserve)
{
    int total = 0;
    *reserve = 0;
    for (int i = 0; i < BT_DS4_MAX_CONNECTIONS; i++) {
        total += conns[i].acl_in_flight;
        if (conns[i].state != CONN_FREE)
            *reserve = DS4_RESERVE;
    }
    return total;
}

bool bt_ds4_stack_acl_room(void)
{
    int reserve, total = ds4_in_flight(&reserve);
    return !acl_total || stack_in_ctl + 1 + MAX2(total, reserve) <= acl_total;
}

void bt_ds4_stack_acl_waiting(int n)
{
    if (n > stack_waiting)
        st_held++;
    stack_waiting = n;
}

void bt_ds4_stack_acl_sent(u16 handle)
{
    int slot = -1;
    st_sent++;
    for (int i = 0; i < STACK_LINKS; i++) {
        if (stack_links[i].count && stack_links[i].handle == handle) {
            slot = i;
            break;
        }
        if (!stack_links[i].count && slot < 0)
            slot = i;
    }
    /* (No slot: not counted. The controller's report of it is ignored likewise) */
    if (slot < 0)
        return;
    stack_links[slot].handle = handle;
    stack_links[slot].count++;
    stack_in_ctl++;
    st_most = MAX2(st_most, stack_in_ctl);
}

/* count of the handle's packets out of the controller (done, or its link gone) */
static void stack_done(u16 handle, u16 count)
{
    for (int i = 0; i < STACK_LINKS; i++) {
        if (stack_links[i].count && stack_links[i].handle == handle) {
            u16 s = MIN2(count, stack_links[i].count);
            stack_links[i].count -= s;
            stack_in_ctl -= s;
            return;
        }
    }
}

/* A link of the stack's gone: the controller frees its packets without reporting them */
void bt_ds4_stack_link_gone(u16 handle)
{
    stack_done(handle, 0xFFFF);
    bt_ds4_platform_drop_held_acl(handle);
}

/* Nothing in the controller as far as we know (a reset; or the stack's held back too long:
 * a count gone wrong mustn't keep it from sending for good) */
void bt_ds4_stack_acl_forget(void)
{
    memset(stack_links, 0, sizeof(stack_links));
    stack_in_ctl = 0;
}

void bt_ds4_reset(void)
{
    bt_ds4_stack_acl_forget();
    for (int i = 0; i < BT_DS4_MAX_CONNECTIONS; i++)
        if (conns[i].state != CONN_FREE)
            conn_teardown(&conns[i]);
    cmd_head = cmd_count = 0;
    cmd_timed_out = 0;
    reset_hold_ticks = 0;
    for (int i = 0; i < MAX_STALE_HANDLES; i++)
        stale_handles[i] = 0;
    if (cmd_in_flight) {
        cmd_in_flight = 0;
        bt_ds4_platform_release_held_commands();
    }
}

bool bt_ds4_hci_command_busy(void)
{
    return cmd_in_flight != 0 || reset_hold_ticks != 0;
}

void bt_ds4_note_host_hci_command(u16 opcode)
{
    host_cmd_in_flight = opcode;
    host_cmd_ticks = 0;
}

static int filter_num_completed_packets(u8 *ev, int len)
{
    u8 *p = ev + 2;
    int n = p[0], kept = 0;

    if (ev[1] < 1 + 4 * n)
        return len;
    for (int i = 0; i < n; i++) {
        u8 *e = p + 1 + 4 * i;
        conn_t *conn = conn_by_handle(rd16(e) & 0x0fff);
        if (conn) {
            u16 done = rd16(e + 2);
            conn->win_done += done;
            conn->acl_in_flight = done >= conn->acl_in_flight ? 0 : conn->acl_in_flight - done;
            if (conn->audio_pending && done >= conn->audio_pending && !conn->audio_done_logged) {
                conn->audio_done_logged = true;
                dbglog(DL_SPK_DONE, conn - conns, conn->audio_wait_ticks, 0);
            }
            conn->audio_pending = done >= conn->audio_pending ? 0 : conn->audio_pending - done;
            /* The link moves again after a stall: audio goes on (c: the stall's ticks) */
            if (conn->audio_stuck && done) {
                conn->audio_stuck = false;
                dbglog(DL_SPK_STUCK, conn - conns, 0x400, conn->acl_wait_ticks);
            }
            conn->acl_wait_ticks = 0;
            try_send_output(conn);
            /* (Any connection's: audio_pkt[] may be free now) */
            for (int k = 0; k < BT_DS4_MAX_CONNECTIONS; k++)
                spk_try_send(&conns[k]);
        } else {
            /* The stack's: no longer in the controller (the platform sends on those held back) */
            u16 c = rd16(e + 2);
            stack_done(rd16(e) & 0x0fff, c);
            st_done += c;
            if (kept != i)
                memcpy(p + 1 + 4 * kept, e, 4); /* moves forwards: no overlap */
            kept++;
        }
    }
    if (kept == n)
        return len;
    if (kept == 0)
        return 0;
    p[0] = kept;
    ev[1] = 1 + 4 * kept;
    return 2 + ev[1];
}

/* Where an event says which device it is about */
enum { NOT_DEVICE, BDADDR_AT_0, BDADDR_AT_1, BDADDR_AT_3, HANDLE_AT_0, HANDLE_AT_1 };
static const u8 event_class[0x3E] = {
    [EV_LINK_KEY_NOTIFICATION] = BDADDR_AT_0,
    [EV_PAGE_SCAN_MODE_CHANGE] = BDADDR_AT_0,
    [EV_PAGE_SCAN_REP_MODE_CHANGE] = BDADDR_AT_0,
    [EV_IO_CAPABILITY_REQ] = BDADDR_AT_0,
    [EV_IO_CAPABILITY_RSP] = BDADDR_AT_0,
    [EV_USER_CONFIRM_REQ] = BDADDR_AT_0,
    [EV_USER_PASSKEY_REQ] = BDADDR_AT_0,
    [EV_REMOTE_OOB_DATA_REQ] = BDADDR_AT_0,
    [EV_USER_PASSKEY_NOTIFICATION] = BDADDR_AT_0,
    [EV_KEYPRESS_NOTIFICATION] = BDADDR_AT_0,
    [EV_REMOTE_HOST_FEATURES] = BDADDR_AT_0,
    /* status, bdaddr */
    [EV_ROLE_CHANGE] = BDADDR_AT_1,
    [EV_REMOTE_NAME_REQ_COMPL] = BDADDR_AT_1,
    [EV_SIMPLE_PAIRING_COMPL] = BDADDR_AT_1,
    /* status, handle, bdaddr */
    [EV_SCO_CON_COMPL] = BDADDR_AT_3,
    [EV_FLUSH_OCCUR] = HANDLE_AT_0,
    [EV_MAX_SLOT_CHANGE] = HANDLE_AT_0,
    [EV_QOS_VIOLATION] = HANDLE_AT_0,
    [EV_LINK_SUPERVISION_TO_CHANGED] = HANDLE_AT_0,
    [EV_ENHANCED_FLUSH_COMPL] = HANDLE_AT_0,
    /* status, handle */
    [EV_AUTH_COMPL] = HANDLE_AT_1,
    [EV_ENCRYPTION_CHANGE] = HANDLE_AT_1,
    [EV_CHANGE_CON_LINK_KEY_COMPL] = HANDLE_AT_1,
    [EV_MASTER_LINK_KEY_COMPL] = HANDLE_AT_1,
    [EV_READ_REMOTE_FEATURES_COMPL] = HANDLE_AT_1,
    [EV_READ_REMOTE_VER_INFO_COMPL] = HANDLE_AT_1,
    [EV_QOS_SETUP_COMPL] = HANDLE_AT_1,
    [EV_MODE_CHANGE] = HANDLE_AT_1,
    [EV_READ_CLOCK_OFFSET_COMPL] = HANDLE_AT_1,
    [EV_CON_PKT_TYPE_CHANGED] = HANDLE_AT_1,
    [EV_FLOW_SPECIFICATION_COMPL] = HANDLE_AT_1,
    [EV_READ_REMOTE_EXT_FEATURES] = HANDLE_AT_1,
    [EV_SCO_CON_CHANGED] = HANDLE_AT_1,
    [EV_SNIFF_SUBRATING] = HANDLE_AT_1,
    [EV_ENCRYPTION_KEY_REFRESH] = HANDLE_AT_1,
};

int bt_ds4_filter_hci_event(u8 *ev, int len)
{
    u8 code, plen;
    const u8 *p;
    conn_t *conn;
    u16 h;

    if (len < 2)
        return len;
    code = ev[0];
    plen = ev[1];
    p = ev + 2;
    if (2 + plen > len)
        return len;

    switch (code) {
    case EV_COMMAND_COMPL:
        /* ncmd, opcode, status, handle, clock, accuracy */
        if (plen >= 12 && rd16(p + 1) == OP_READ_CLOCK && cmd_in_flight == OP_READ_CLOCK && !p[3]) {
            u32 c = (rd16(p + 6) | rd16(p + 8) << 16) & 0x0FFFFFFF;
            u32 d = (c - clk_last) & 0x0FFFFFFF;
            if (clk_have && d < CLOCK_HZ) {
                tone_frac += d * TONE_RATE;
                tone_due += tone_frac / CLOCK_HZ;
                tone_frac %= CLOCK_HZ;
                clk_sec += d;
                if (clk_sec >= CLOCK_HZ) {
                    /* (ticks are 200 a second when on time) */
                    if (!ticks_min || clk_ticks < ticks_min)
                        dbglog_note(DLN_TICKS_MIN, ticks_min = clk_ticks);
                    if (clk_ticks > ticks_max)
                        dbglog_note(DLN_TICKS_MAX, ticks_max = clk_ticks);
                    clk_sec -= CLOCK_HZ;
                    clk_ticks = 0;
                }
            }
            clk_have = true;
            clk_last = c;
            clk_wait = 0;
        }
        if (plen >= 3 && handle_command_done(rd16(p + 1)))
            return 0;
        return len;
    case EV_COMMAND_STATUS:
        if (plen >= 4 && handle_command_done(rd16(p + 2))) {
            if (p[0] != 0)
                LOG_DEBUG("BT DS4: HCI command 0x%04x failed: 0x%02x\n", rd16(p + 2), p[0]);
            return 0;
        }
        return len;

    case EV_CON_REQ: /* bdaddr, class of device, link type */
        if (plen < 10)
            return len;
        if (!is_listed(p) && p[9] == HCI_LINK_ACL && pro_take_unlisted(p, p + 6))
            dbglog(DL_PRO, 0, 1, p[7] << 8 | p[6]);
        if (!is_listed(p)) {
            /* Page scan is kept on for the DS4s (hci_state.c): the stack has
             * it off, and wouldn't see this request on a real controller */
            if (any_listed() && !bt_ds4_platform_host_page_scan()) {
                dbglog(DL_PAGE_REJECT, 0, 0, 0);
                queue_reject(p, HCI_ERR_LIMITED_RESOURCES);
                return 0;
            }
            return len;
        }
        if (p[9] != HCI_LINK_ACL) {
            queue_reject(p, HCI_ERR_LIMITED_RESOURCES);
            return 0;
        }
        conn = conn_by_bdaddr(p);
        if (conn) /* a connection we thought was still there */
            conn_teardown(conn);
        conn = conn_alloc(p);
        if (!conn) {
            log_bdaddr("no free connection slot", p);
            queue_reject(p, HCI_ERR_LIMITED_RESOURCES);
            pro_forget(p); /* (one on trial) */
            return 0;
        }
        log_bdaddr("connection request", p);
        conn->state = CONN_ACCEPTING;
        {
            u8 cp[7];
            memcpy(cp, p, 6);
            cp[6] = HCI_ROLE_MASTER;
            queue_hci_command(OP_ACCEPT_CON, cp, sizeof(cp));
        }
        return 0;

    case EV_CON_COMPL: /* status, handle, bdaddr, link type, encryption */
        /* A device the stack connected (one it just paired, say) is the stack's
         * from now on */
        if (plen >= 10 && !is_listed(p + 3) && p[0] == 0)
            bt_ds4_add_stack_device(p + 3);
        if (plen < 10 || !is_listed(p + 3))
            return len;
        conn = conn_by_bdaddr(p + 3);
        if (p[0] != 0) {
            log_bdaddr("connection failed", p + 3);
            if (conn && conn->state == CONN_ACCEPTING) {
                if (conn->kind == KIND_PRO && conn->pro_unverified)
                    pro_forget(conn->bdaddr);
                conn_clear(conn);
            }
            return 0;
        }
        if (p[9] != HCI_LINK_ACL)
            return 0;
        if (conn && conn->state == CONN_CONNECTED)
            conn_teardown(conn);
        if (!conn || conn->state == CONN_FREE)
            conn = conn_alloc(p + 3); /* accepted by the controller itself */
        if (!conn) {
            /* All slots taken (only possible if the controller accepted it by
             * itself): let the software stack see it rather than lose track of
             * a connection handle. It will drop it, not knowing the device. */
            log_bdaddr("no free connection slot", p + 3);
            return len;
        }
        conn->state = CONN_CONNECTED;
        conn->handle = rd16(p + 1) & 0x0fff;
        conn->ticks = 0;
        log_bdaddr("baseband connected", conn->bdaddr);
        {
            u8 cp[4];
            wr16(cp, conn->handle);
            wr16(cp + 2, DS4_LINK_SUPERVISION_TIMEOUT);
            queue_hci_command(OP_WRITE_LINK_SUPERVISION_TIMEOUT, cp, sizeof(cp));
            if (conn->kind == KIND_PRO) {
                /* It asks for sniff mode itself, as a Wii Remote does */
                wr16(cp + 2, PRO_LINK_POLICY);
                queue_hci_command(OP_WRITE_LINK_POLICY, cp, sizeof(cp));
            } else {
                wr16(cp + 2, DS4_PACKET_TYPES);
                queue_hci_command(OP_CHANGE_CON_PACKET_TYPE, cp, sizeof(cp));
            }
        }
        return 0;

    case EV_CON_PKT_TYPE_CHANGED: /* status, handle, packet types */
        if (plen < 5 || !(conn = conn_by_handle(rd16(p + 1) & 0x0fff)))
            break;
        if (p[0] == 0)
            conn->pkt_type = rd16(p + 3);
        dbglog(DL_LINK, conn - conns, 1 | p[0] << 8, rd16(p + 3));
        return 0;
    case EV_MAX_SLOT_CHANGE: /* handle, max slots */
        if (plen < 3 || !(conn = conn_by_handle(rd16(p) & 0x0fff)))
            break;
        dbglog(DL_LINK, conn - conns, 2, p[2]);
        return 0;
    case EV_MODE_CHANGE: /* status, handle, mode, interval */
        if (plen < 6 || !(conn = conn_by_handle(rd16(p + 1) & 0x0fff)))
            break;
        if (p[0] == 0)
            conn->link_mode = p[3];
        dbglog(DL_LINK, conn - conns, 3 | p[0] << 8, p[3] << 12 | (rd16(p + 4) & 0xfff));
        return 0;

    case EV_DISCON_COMPL: /* status, handle, reason */
        if (plen < 4)
            return len;
        h = rd16(p + 1) & 0x0fff;
        if (is_stale(h)) {
            for (int i = 0; i < MAX_STALE_HANDLES; i++)
                if (stale_handles[i] == h + 1)
                    stale_handles[i] = 0;
            return 0;
        }
        conn = conn_by_handle(h);
        if (!conn)
            return len;
        if (p[0] == 0) {
            conn_teardown(conn);
            /* A software stack's reset waits for the last one */
            if (reset_hold_ticks) {
                bool left = false;
                for (int i = 0; i < BT_DS4_MAX_CONNECTIONS; i++)
                    left |= conns[i].state == CONN_CONNECTED;
                if (!left) {
                    reset_hold_ticks = 0;
                    bt_ds4_platform_release_held_commands();
                }
            }
        }
        return 0;

    case EV_NUM_COMPL_PKTS:
        if (plen < 1)
            return len;
        return filter_num_completed_packets(ev, len);

    case EV_LINK_KEY_REQ:
        if (plen < 6 || !is_listed(p))
            return len;
        if (is_pro(p)) {
            /* A Wii Remote's link isn't authenticated when it reconnects, and
             * we never ask: should it, there's no key to give */
            dbglog(DL_PRO, 0, 5, 0);
            queue_hci_command(OP_LINK_KEY_NEG_REPLY, p, 6);
            return 0;
        }
        {
            u8 cp[6 + 16];
            memcpy(cp, p, 6);
            memset(cp + 6, 0, 16); /* the key ds4pair gave it */
            queue_hci_command(OP_LINK_KEY_REPLY, cp, sizeof(cp));
        }
        return 0;
    case EV_PIN_CODE_REQ:
        if (plen < 6 || !is_listed(p))
            return len;
        if (is_pro(p))
            dbglog(DL_PRO, 0, 6, 0);
        queue_hci_command(OP_PIN_CODE_NEG_REPLY, p, 6);
        return 0;

    default:
        break;
    }

    /* The other events that can belong to a DS4: find its bdaddr or handle */
    if (code < sizeof(event_class)) {
        switch (event_class[code]) {
        case BDADDR_AT_0:
            return (plen >= 6 && is_listed(p)) ? 0 : len;
        case BDADDR_AT_1:
            return (plen >= 7 && is_listed(p + 1)) ? 0 : len;
        case BDADDR_AT_3:
            return (plen >= 9 && is_listed(p + 3)) ? 0 : len;
        case HANDLE_AT_0:
            h = rd16(p) & 0x0fff;
            return (plen >= 2 && (conn_by_handle(h) || is_stale(h))) ? 0 : len;
        case HANDLE_AT_1:
            h = rd16(p + 1) & 0x0fff;
            return (plen >= 3 && (conn_by_handle(h) || is_stale(h))) ? 0 : len;
        }
    }

    return len;
}

bool bt_ds4_filter_acl_in(const u8 *acl, int len)
{
    conn_t *conn;
    u16 hf, dlen;
    const u8 *d;

    if (len < 4)
        return false;
    hf = rd16(acl);
    conn = conn_by_handle(hf & 0x0fff);
    if (!conn)
        return false;
    dlen = rd16(acl + 2);
    if (dlen > len - 4)
        dlen = len - 4;
    d = acl + 4;

    if (((hf >> 12) & 3) == ACL_PB_CONTINUE) {
        if (conn->rx_total && conn->rx_len + dlen <= conn->rx_total) {
            memcpy(conn->rx + conn->rx_len, d, dlen);
            conn->rx_len += dlen;
            if (conn->rx_len == conn->rx_total) {
                conn->rx_total = 0;
                l2cap_frame(conn, conn->rx, conn->rx_len);
            }
        } else {
            conn->rx_total = 0;
        }
        return true;
    }

    conn->rx_total = 0;
    if (dlen < 4)
        return true;
    u16 total = rd16(d) + 4;
    if (total <= dlen)
        l2cap_frame(conn, d, total);
    else if (total <= RX_BUFFER_SIZE) {
        memcpy(conn->rx, d, dlen);
        conn->rx_len = dlen;
        conn->rx_total = total;
    }
    return true;
}

void bt_ds4_tick(void)
{
    now_ticks++;
    if (++st_ticks >= AUDIO_WINDOW) {
        if (st_sent || st_done)
            dbglog(DL_ACL_LIBOGC, 3, MIN2(st_sent, 255) << 8 | MIN2(st_held, 255),
                   MIN2(st_most, 15) << 12 | MIN2(stack_waiting, 15) << 8 | MIN2(st_done, 255));
        st_sent = st_held = st_done = st_ticks = 0;
        st_most = 0;
    }
    save_quiet = save_quiet < SAVE_QUIET_TICKS ? save_quiet + 1 : save_quiet;
    for (int i = 0; i < BT_DS4_MAX_CONNECTIONS; i++)
        if (conns[i].spk_on)
            save_quiet = 0;
    if (save_wanted && save_quiet >= SAVE_QUIET_TICKS) {
        /* (FAKEMOTE_QUIET_LOG: not the routine ones, a controller connecting) */
#ifdef FAKEMOTE_QUIET_LOG
        if (save_wanted == SAVE_KEEP)
#endif
            dbglog_save(save_wanted == SAVE_KEEP);
        save_wanted = 0;
    }
    if (cmd_in_flight && ++cmd_in_flight_ticks > HCI_COMMAND_TIMEOUT) {
        LOG_DEBUG("BT DS4: HCI command 0x%04x timed out\n", cmd_in_flight);
        cmd_timed_out = cmd_in_flight;
        cmd_in_flight = 0;
        bt_ds4_platform_release_held_commands();
    }
    /* The DS4s didn't confirm their disconnection: let the reset through anyway */
    if (reset_hold_ticks && ++reset_hold_ticks > RESET_HOLD_TIMEOUT) {
        for (int i = 0; i < BT_DS4_MAX_CONNECTIONS; i++)
            if (conns[i].state != CONN_FREE)
                conn_teardown(&conns[i]);
        reset_hold_ticks = 0;
        bt_ds4_platform_release_held_commands();
    }
    if (host_cmd_in_flight && ++host_cmd_ticks > HOST_COMMAND_TIMEOUT)
        host_cmd_in_flight = 0;
    try_send_hci_command();
    /* The test tone's clock */
    {
        bool tones = false;
        for (int i = 0; i < BT_DS4_MAX_CONNECTIONS; i++)
            tones |= conns[i].tone;
        if (!tones) {
            clk_have = false;
            clk_wait = 0;
            tone_due = clk_ticks = clk_sec = 0;
        } else {
            clk_ticks++;
            if (clk_wait ? ++clk_wait > 100 : !(now_ticks % CLOCK_READ_TICKS)) {
                static const u8 cp[3] = { 0, 0, 0 }; /* (handle), the local clock */
                clk_wait = 1;
                queue_hci_command(OP_READ_CLOCK, cp, sizeof(cp));
            }
        }
    }

    for (int i = 0; i < BT_DS4_MAX_CONNECTIONS; i++) {
        conn_t *conn = &conns[i];
        if (conn->state == CONN_FREE)
            continue;
        conn->ticks++;
        if (conn->state == CONN_ACCEPTING) {
            if (conn->ticks > ACCEPT_TIMEOUT) {
                if (conn->kind == KIND_PRO && conn->pro_unverified)
                    pro_forget(conn->bdaddr);
                conn_clear(conn);
            }
            continue;
        }
        if (conn->kind == KIND_PRO && !conn->disconnecting) {
            /* Its channels, if it left them to us */
            if (!conn->hid_up && conn->ticks == PRO_OPEN_AFTER &&
                conn->ch[CH_CTRL].state == CH_CLOSED && conn->ch[CH_INTR].state == CH_CLOSED) {
                dbglog(DL_PRO, i, 7, 0);
                open_channel(conn, CH_CTRL);
            }
            if (conn->hid_up && !conn->got_input && ++conn->pro_mode_ticks >= PRO_MODE_RETRY) {
                conn->pro_mode_dirty = true;
                conn->pro_id_dirty = conn->pro_unverified;
                conn->pro_mode_ticks = 0;
            }
            /* On trial, and it never said what it is */
            if (conn->hid_up && conn->pro_unverified && conn->ticks > PRO_VERIFY_TIMEOUT)
                pro_deny(conn);
        }
        if (!conn->hid_up && !conn->disconnecting && conn->ticks > SETUP_TIMEOUT) {
            log_bdaddr("HID setup timed out", conn->bdaddr);
            dbglog(DL_DS4_SETUP_TO, conn - conns, 0, 0);
            if (conn->kind == KIND_PRO && conn->pro_unverified)
                pro_deny(conn);
            else
                queue_disconnect(conn, HCI_ERR_REMOTE_USER_TERMINATED);
        }
        /* Don't stall forever if a completion was lost */
        if (conn->audio_pending && conn->audio_wait_ticks < 255)
            conn->audio_wait_ticks++;
        if (conn->spk_on && conn->acl_wait_ticks > conn->spk_max_gap)
            conn->spk_max_gap = MIN2(conn->acl_wait_ticks, 255);
        /* No packet completed for this long while audio goes: stuck */
        if ((conn->spk_on || conn->audio_len) && conn->acl_in_flight && !conn->audio_stuck &&
            conn->acl_wait_ticks > AUDIO_STUCK_TICKS) {
            static bool saved;
            conn->audio_stuck = true;
            /* The rest of a report not all sent is dropped (the DS4 drops the
             * part it got when the next packet starts a new frame) */
            conn->audio_len = 0;
            log_bdaddr("audio stuck", conn->bdaddr);
            dbglog(DL_SPK_STUCK, i, 0x100 | conn->acl_in_flight | (conn->audio_pos ? 0x200 : 0),
                   bt_ds4_platform_free_msgs());
            if (!saved) {
                saved = true;
                save_wanted = SAVE_KEEP;
            }
        }
        if (conn->acl_in_flight && ++conn->acl_wait_ticks > ACL_COMPLETION_TIMEOUT)
            conn->acl_in_flight = conn->audio_pending = 0;
        /* No input for half a second (it sends 60 to 250 a second): the output report again,
         * every half second, to wake it. (Not while the resends after its first full report
         * still come, nor while the link's stuck: it hears nothing then either) */
        if (conn->full_ticks >= RESEND_AFTER_FULL[ARRAY_SIZE(RESEND_AFTER_FULL) - 1] &&
            !conn->acl_in_flight && ++conn->input_quiet >= INPUT_QUIET_TICKS) {
            conn->input_quiet = 0;
            conn->output_dirty = true;
        }
        if (conn->spk_linger && --conn->spk_linger == 0)
            spk_set(conn, false);
        if (conn->tone) {
            /* (its rate known: not measured, in ticks) */
            s16 s[64];
            conn->spk_reg_rate = conn->spk_rate = TONE_RATE;
            conn->spk_step = (TONE_RATE << 16) / DS4_AUDIO_RATE;
            conn->spk_measured = true;
            for (u32 n = MIN2(tone_due, SPK_FIFO_SIZE); n;) {
                u32 m = MIN2(n, ARRAY_SIZE(s));
                for (u32 k = 0; k < m; k++) {
                    u8 ph = conn->tone_phase++ & 15;
                    s[k] = (ph < 8 ? ph : 16 - ph) * 2000 - 8000;
                }
                spk_feed(conn, s, m, TONE_RATE);
                n -= m;
            }
        }
        if (conn->spk_on)
            audio_window(conn);
        if (conn->got_full && conn->full_ticks < RESEND_AFTER_FULL[ARRAY_SIZE(RESEND_AFTER_FULL) - 1]) {
            conn->full_ticks++;
            for (unsigned k = 0; k < ARRAY_SIZE(RESEND_AFTER_FULL); k++)
                if (conn->full_ticks == RESEND_AFTER_FULL[k])
                    conn->output_dirty = true;
        }
        spk_try_send(conn); /* (the rest of an audio report first) */
        try_send_output(conn);
        if (conn->spk_on && conn->spk_idle <= SPK_FLUSH_TICKS)
            conn->spk_idle++;
    }
    tone_due = 0;
}
