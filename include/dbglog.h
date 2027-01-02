#ifndef DBGLOG_H
#define DBGLOG_H

#include "types.h"

/* A small ring of events, to diagnose Bluetooth DS4 and fake Wiimote problems
 * on the console. Holding Share + Options on any controller (USB or Bluetooth)
 * saves it to the NAND (a DS4's light bar flashes green, red if it failed), and
 * ds4pair copies it to the SD card. tools/dbglog.py decodes it. */
#ifdef FAKEMOTE_WIIU_ONLY
#define DBGLOG_PATH "/shared2/sys/promote.dbg" /* (promote.log is the plugin's, on the SD card) */
#else
#define DBGLOG_PATH "/shared2/sys/ds4wiibt.log" /* (the name PairMyDS4 looks for) */
#endif

enum {
    DL_HOST_CMD = 1,  /* a: 1 held, 2 handed down; b: opcode; c: first parameter bytes */
    DL_EVENT,         /* a: event code; b, c: see dbglog.py */
    DL_EVENT_DS4,     /* the same, swallowed as the Bluetooth DS4's */
    DL_INJECT,        /* event injected for the software stack: a: event code */
    DL_INJECT_FAIL,   /* an injected message lost: a: 0 out of memory, 1 the stack's queue
                       * full (dropped); b: size */
    DL_PAGE_SCAN,     /* a: Write_Scan_Enable value */
    DL_DS4_CMD,       /* our HCI command sent: b: opcode */
    DL_DS4_UP,        /* HID channels open, input device added: a: connection slot */
    DL_DS4_DOWN,      /* connection gone: a: slot, b: 1 if it had an input device, c: seconds connected */
    DL_DS4_SETUP_TO,  /* HID setup timed out: a: slot */
    DL_INPUT_ADD,     /* a: input device slot, b: connection (1 USB, 2 Bluetooth) */
    DL_INPUT_REMOVE,  /* a: input device slot, b: 1 if it had a fake Wiimote */
    DL_FAKE_ASSIGN,   /* a: fake Wiimote, b: 1 if discoverable (the stack looks for devices) */
    DL_FAKE_CONREQ,   /* connection request injected: a: fake Wiimote */
    DL_FAKE_ACCEPT,   /* a: fake Wiimote, b: virtual handle */
    DL_FAKE_REJECT,   /* a: fake Wiimote, b: reason */
    DL_FAKE_DISC,     /* a: fake Wiimote, b: baseband state */
    DL_FAKE_UP,       /* HID channels to the stack open: a: fake Wiimote */
    DL_FAKE_LEDS,     /* a: fake Wiimote, b: LEDs */
    DL_FAKE_TIMEOUT,  /* the stack didn't answer the connection request (b: 0) or connect
                       * to the discoverable fake Wiimote (b: 1): a: fake Wiimote */
    DL_SAVED,         /* the log was saved: b: result. a 1: a routine save not
                       * done: a log to keep waits for PairMyDS4 */
    DL_STALE,         /* data on a connection from before this IOS: b: handle */
    DL_RESET_HOLD,    /* the stack's reset held while the DS4s disconnect */
    DL_INPUT_FULL,    /* an input device not added: a: 0 no free slot, 1 no description;
                       * b: connection */
    DL_DS4_NO_SLOT,   /* a Bluetooth DS4 disconnected for want of an input slot: a: slot */
    DL_USB_IGNORED,   /* a USB DS4 gave up its fake Wiimote to a Bluetooth DS4: a: input slot */
    DL_FAKE_LINK_TO,  /* the stack never opened the fake Wiimote's HID channels: a: fake Wiimote */
    DL_ACL_DROPPED,   /* the stack's ACL data on a connection that is gone: b: handle */
    DL_FAKE_LATE_ANSWER, /* the stack accepted/rejected a fake Wiimote with no request
                          * outstanding (passed on): a: fake Wiimote, b: baseband state */
    DL_ACL_HELD,         /* ACL data on a handle not known yet, held for its Connection
                          * Complete: b: handle */
    DL_CMD_LATE,         /* a late reply to our timed-out HCI command, swallowed: b: opcode */
    DL_ACL_RESERVED,     /* controller ACL buffers: b: all (the stack told of them), c: the most ours use */
    DL_INQUIRY,          /* the stack's inquiry: a: 1 started, 0 ended */
    DL_FAKE_FOUND,       /* inquiry result for a discoverable fake Wiimote: a: fake Wiimote */
    DL_FAKE_HOST_CON,    /* the stack connected to a fake Wiimote: a: fake Wiimote, b: handle */
    DL_FAKE_L2CAP_IN,    /* the stack opened a channel: a: fake Wiimote, b: PSM, c: result */
    DL_FAKE_SDP,         /* SDP answered: a: fake Wiimote, b: request PDU, c: continuation */
    DL_PAGE_REJECT,      /* a connection request while the stack had page scan off, rejected */
    DL_ACL_SIZE,         /* the controller's ACL packets: b: largest data, c: number */
    DL_SPK,              /* a Bluetooth DS4's speaker: a: slot, b: 1 on, 0 off; c (off): audio
                          * reports sent, silent ones skipped << 8 (each up to 255) */
    DL_SPK_AUDIO,        /* its first audio report since on: a: slot, b: sample rate, c: 0
                          * sent, else why not: 1 ACL packets too small, 2 send failed */
    DL_FAKE_SPEAKER,     /* a fake Wiimote's speaker: a: fake Wiimote, b: 1 enabled | 2 muted,
                          * c: format << 8 | volume */
    DL_SPK_STUCK,        /* an audio report's packets didn't complete: audio stopped for the
                          * connection (the log is saved): a: slot, b: 0x100 | packets in
                          * flight (| 0x200: the report not all sent), c: free own messages.
                          * b 0: they complete too slowly for the audio (c: the last one's
                          * ticks), stopped too. b 0x400: they complete again, audio goes
                          * on (c: the stall's ticks) */
    DL_LINK,             /* a Bluetooth DS4's link: a: slot, b: what | status << 8:
                          * 1 packet types changed (c: types), 2 max slots (c),
                          * 3 mode changed (c: mode << 12 | interval in slots) */
    DL_HOST_CMD_NO_HANDLE, /* the stack's command for a connection handle with no real
                            * connection, refused: b: opcode, c: handle */
    DL_REPEATS,          /* b events not logged since the last new one: each the same as
                          * one of the 12 before it (a retry loop, say) */
    DL_SPK_DONE,         /* the first audio report since the speaker went on completed:
                          * a: slot, b: ticks (5 ms) after it was started */
    DL_SPK_STATS,        /* the speaker went off: a: slot, b: samples lost (the link too
                          * slow), c: the longest wait for a completed packet (ticks) */
    DL_SPK_RATE,         /* the samples' rate measured: a: slot, b: Hz, c: the register's */
    DL_SPK_WIN,          /* a second of a DS4's sound: a: slot << 7 | 1 << 6 if the setting
                          * is the one kept | setting (bt_ds4.c's audio_cfgs[]); b: bytes
                          * completed; c: link-bound ticks / 2 << 8 | input reports / 4.
                          * c 0xFFFF: the setting kept after the trials, b its bytes/s */
    DL_SPK_WIN2,         /* the same second (the first few): a: slot, b: our free messages,
                          * c: ACL packets in flight (averages, x10) */
    DL_STACK_SIG,        /* an L2CAP signal to (a bit 7 clear) or from the software stack:
                          * a: | handle; b: code << 8 | ident; c: its first 2 parameter
                          * bytes, 0xFFFF if it overruns its frame */
    DL_STACK_BIG,        /* more data than the stack's read takes, cut: b: size, c: room */
    DL_ACL_LIBOGC,       /* the controller named "": a 1: libogc's stack (homebrew), 0: a
                          * game's or channel's title runs, Nintendo's. a 3: a second of the
                          * stack's packets to its own devices: b: sent to the controller << 8
                          * | held back first, c: the most in the controller << 12 | held
                          * back at the second's end << 8 | completed by the controller */
    DL_TITLE,            /* the title ES says runs: a: its type's low byte (0xFF: ES
                          * failed, b: the error; 0xFE: none, Nintendont's IOS), b, c:
                          * its ID's low 32 bits */
    DL_PAIRS,            /* at boot, the Wii's paired controllers list: a: how many (fake
                          * Wiimotes included), b: fake Wiimotes that didn't fit (the
                          * list is full of real controllers), c: changed and saved */
    DL_ASSERT,           /* an assert failed: the Bluetooth thread stops. b: line, c: the
                          * first two letters of the source file's name */
    DL_VERSION,          /* at boot: a: fakemote's version (FAKEMOTE_VERSION) */
    DL_PRO,              /* a Wii U Pro Controller: a: slot, b: what (| more << 8):
                          * 0 at boot: paired ones in the console's list (c: the stack's
                          *   own devices listed),
                          * 1 a connection request from an unlisted peripheral taken on
                          *   trial (c: class of device, low 16 bits),
                          * 2 its first input report (c: button bytes 2 and 3),
                          * 3 its extension ID read (b >> 8: size and error; c: ID bytes
                          *   2 and 5, 0xA420 for a Wii U Pro Controller),
                          * 4 it wasn't one: disconnected, the stack's next time (c: ticks),
                          * 5 it asked for a link key (refused), 6 for a PIN (refused),
                          * 7 it didn't open its HID channels: opened by us,
                          * 8 its layout chosen (input_device.c): a: the LEDs shown for
                          *   it, c: the buttons down, EGC's bits,
                          * 9 a request left to the stack (a: why, bits: 1 the stack's in
                          *   the console's list, 2 seen connecting to it, 4 failed a
                          *   trial, 8 no room, 16 not a peripheral; c: its class),
                          * 10 the stack dropped a device at once: to be taken on trial
                          *   from now on (a: how many times, c: its address' end) */
    DL_HOOK,             /* started by the Wii U plugin: a: which word of its hook's record
                          * (wiiu-plugin/hook/hook.c, struct state), b, c: its halves */
    DL_FAKE_OWN,         /* a fake Wiimote takes its controller's own address (the stack
                          * refused the fake one): a: fake Wiimote, b: the address' end */
    DL_FAKE_CHN,         /* the stack's answer to a fake Wiimote's channel, not a plain yes:
                          * a: fake Wiimote, b: result (1: wait), c: status */
    DL_HID,              /* the first reports the stack sends a fake Wiimote: a: ID (| 0x80:
                          * on the control channel). Memory (0x16 write, 0x17 read): b:
                          * address, c: chip << 8 (0: EEPROM) | size. Others: b, c: its bytes */
    DL_HID_ERR,          /* answered with an error: a: ID, b: error, c: address */
    DL_FAKE_DROPPED,     /* the stack disconnects a fake Wiimote: a: fake Wiimote, b: reason,
                          * c: ticks since its channels opened, up to 255 */
    DL_GAMEPAD,          /* gamepad.c: a: 0x21, the GamePad became a player (b) with a lent address (c) */
};

/* Bumped with each build put on the card: the log says which one ran */
#define FAKEMOTE_VERSION 250

void dbglog(u8 code, u8 a, u16 b, u16 c);
/* Counts the periodic timer's 5 ms ticks; returns the count */
u32 dbglog_tick(void);
/* Facts kept in the log's header, never overwritten by later events */
enum {
    DLN_TICKS_MIN, /* the fewest ticks in a second of the dongle's clock (test tone) */
    DLN_TICKS_MAX, /* the most (200 when the timer is on time) */
    DLN_TRIAL_SCORE, /* the 5 audio settings' bytes/s while link-bound (0: untried) */
    DLN_TRIAL_KEPT = DLN_TRIAL_SCORE + 5, /* 0x100 | the setting kept once tried */
    DLN_COUNT
};
void dbglog_note(u8 idx, u16 val);
/* Called once by main() at start: creates the file if it doesn't exist */
void dbglog_create_file(void);
/* Saves the log to the NAND: returns the os_write() result. The write is
 * synchronous, from the OH1 hook (the Share + Options combo): Bluetooth traffic
 * stops for as long as it takes (tens of ms), which a game can notice. It's a
 * diagnostic: save when the problem is on screen, not during play. */
int dbglog_save(bool keep);

#endif
