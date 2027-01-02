#include <assert.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bt_ds4.h"
#include "dbglog.h"
#include "gamepad.h"
#include "slots.h"
#include "button_map.h"
#include "conf.h"
#include "egc.h"
#include "fake_wiimote_mgr.h"
#include "globals.h"
#include "hci.h"
#include "hci_state.h"
#include "injmessage.h"
#include "ipc.h"
#include "l2cap.h"
#include "mem.h"
#include "syscalls.h"
#include "tools.h"
#include "types.h"
#include "utils.h"

/* OH1 module hook information */
#if defined(FAKEMOTE_STATIC_HOOKS) && defined(FAKEMOTE_WIIU_ONLY)
/* In whichever IOS the game asked for: nothing of ours opens /dev/usb/hid there (a
 * game's own USB accessories; and it isn't the same in all of them) */
#define NO_USB_CONTROLLERS 1
#endif

#define OH1_IOS_ReceiveMessage_ADDR1 0x138b365c
#define OH1_IOS_ResourceReply_ADDR1  0x138b36f4
#define OH1_IOS_ReceiveMessage_ADDR2 0x138b366c
#define OH1_IOS_ResourceReply_ADDR2  0x138b3704
#define OH1_DEV_OH1_QUEUEID_ADDR     0x138b5004

#define USBV0_IOCTLV_CTRLMSG           0
#define USBV0_IOCTLV_BLKMSG            1
#define USBV0_IOCTLV_INTRMSG           2
#define USBV0_IOCTL_SUSPENDDEV         5
#define USBV0_IOCTL_RESUMEDEV          6
#define USBV0_IOCTLV_ISOMSG            9
#define USBV0_IOCTLV_LBLKMSG           10
#define USBV0_IOCTLV_GETDEVLIST        12
#define USBV0_IOCTL_GETRHDESCA         15
#define USBV0_IOCTLV_GETRHPORTSTATUS   20
#define USBV0_IOCTLV_SETRHPORTSTATUS   25
#define USBV0_IOCTL_DEVREMOVALHOOK     26
#define USBV0_IOCTLV_DEVINSERTHOOK     27
#define USBV0_IOCTLV_DEVICECLASSCHANGE 28
#define USBV0_IOCTL_RESET_DEVICE       29
#define USBV0_IOCTLV_DEVINSERTHOOKID   30
#define USBV0_IOCTL_CANCEL_INSERT_HOOK 31
#define USBV0_IOCTLV_UNKNOWN_32        32

/* Wii's BT USB dongle configuration */
#define EP_HCI_CTRL     0x00
#define EP_HCI_EVENT    0x81
#define EP_ACL_DATA_IN  0x82
#define EP_ACL_DATA_OUT 0x02

/* Private definitions */

/* The Real Wiimmote sends report every ~5ms (200 Hz). */
#define PERIODC_TIMER_PERIOD    5 * 1000
#define HAND_DOWN_MSG_DATA_SIZE 4096

/* Required by cios-lib... */
char *moduleName = "TST";

/* Queue ID created by OH1 that receives ipcmessages from /dev/usb/oh1 */
int orig_msg_queueid;
#ifdef FAKEMOTE_STATIC_HOOKS
/* The hook that started us puts a copy of its record here (wiiu-plugin/hook/hook.c);
 * told by fakemote_veneers. (Not in .bss' first use by us: it's written before) */
u32 hook_record[20] __attribute__((used));
/* Where OH1 keeps its queue's number: in a Wii VC title's IOS, another build of it,
 * the plugin puts another address here (wiiu-plugin/hook/vc.c). Not zero, so it's in
 * .data, which the image brings along */
u32 host_queue[2] __attribute__((used, section(".data"))) = { OH1_DEV_OH1_QUEUEID_ADDR };
#define HOST_QUEUE (*(volatile u32 *)&host_queue[0])
/* (And in IOS 9 to 22, one image too, hook.c's give_old() does: no GamePad in that) */
#define OLD_OH1_QUEUEID_ADDR 0x13485004
#define IN_WII_VC (HOST_QUEUE != OH1_DEV_OH1_QUEUEID_ADDR && HOST_QUEUE != OLD_OH1_QUEUEID_ADDR)

/* The second word, by either hook: this IOS is Nintendont's, which knows the Pro Controller
 * itself, rumble and all. Then the GamePad is all that's ours */
bool gamepad_alone(void)
{
    return *(volatile u32 *)&host_queue[1] != 0;
}
#endif

#ifdef FAKEMOTE_STATIC_HOOKS
/* Friivolution's build: set once init() is done, the hooks pass calls through
 * until then; OH1's queue is read by the first hooked call (see main()) */
static volatile bool static_ready;
static bool queue_known;
#endif

/* Periodic timer with large period to tick fakedevices to check their state */
static int periodic_timer_id;
static int periodic_timer_cookie;
#ifdef FAKEMOTE_STATIC_HOOKS
static int gamepad_timer_id = -1;
static int gamepad_timer_cookie;
#endif

/* SYSCONF, read and patched by main() before the OH1 hooks are installed. The
 * module's memory is fixed and nearly full: once main() is done with it, the
 * injected message heap (ensure_initalized(), from the hooks) and the data of
 * the hand down messages (only used from the hooks) use it. */
static u8 boot_buffer[CONF_SIZE] ATTRIBUTE_ALIGN(32);

/* The title the PPC runs, from ES (ES_GetTitleID), 0 if ES doesn't say. Asked when a
 * fake Wiimote connects: the game is identified by then (by the System Menu, or the
 * loader that launched it). */
u64 current_title_id(void)
{
    static u64 title ATTRIBUTE_ALIGN(32);
    static ioctlv vec ATTRIBUTE_ALIGN(32);
    s32 fd = os_open("/dev/es", 0), ret = fd;

    if (fd >= 0) {
        vec.data = &title;
        vec.len = sizeof(title);
        ret = os_ioctlv(fd, 0x20, 0, 1, &vec); /* ES_GetTitleID */
        os_close(fd);
    }
    if (ret < 0) {
        dbglog(DL_TITLE, 0xFF, ret, 0);
#ifdef FAKEMOTE_STATIC_HOOKS
        /* No title, and the IOS was booted with Nintendont's revision (its
         * common/include/IOSBase.h): GameCube games, under Nintendont */
        if ((os_kernel_get_version() & 0xFFFF) == NINTENDONT_IOS_REVISION) {
            dbglog(DL_TITLE, 0xFE, 0, 0);
            return NINTENDONT_TITLE;
        }
#endif
        return 0;
    }
    dbglog(DL_TITLE, title >> 32, title >> 16, title);
    return title;
}
#define usb_intr_hand_down_msg_data    (boot_buffer + INJMESSAGE_HEAP_SIZE)
#define usb_bulk_in_hand_down_msg_data (usb_intr_hand_down_msg_data + HAND_DOWN_MSG_DATA_SIZE)
static_assert(INJMESSAGE_HEAP_SIZE % 32 == 0 && HAND_DOWN_MSG_DATA_SIZE % 32 == 0,
              "hand down message data not aligned");
static_assert(sizeof(boot_buffer) >= INJMESSAGE_HEAP_SIZE + 2 * HAND_DOWN_MSG_DATA_SIZE,
              "boot buffer too small");

/* ipcmessages used when we return from IOS_ReceiveMessage hook to communicate with the USB BT
 * dongle */
static u8 usb_intr_hand_down_msg_ioctlv_0_data = EP_HCI_EVENT;
static u16 usb_intr_hand_down_msg_ioctlv_1_data;
static ioctlv usb_intr_hand_down_msg_ioctlvs[3] = {
    { &usb_intr_hand_down_msg_ioctlv_0_data, sizeof(usb_intr_hand_down_msg_ioctlv_0_data) },
    { &usb_intr_hand_down_msg_ioctlv_1_data, sizeof(usb_intr_hand_down_msg_ioctlv_1_data) },
    { usb_intr_hand_down_msg_data, HAND_DOWN_MSG_DATA_SIZE }
};
static ipcmessage usb_intr_hand_down_msg = {
    .command = IOS_IOCTLV,
    .result = IOS_OK,
    .fd = 0, /* Filled dynamically */
    .ioctlv = { .command = USBV0_IOCTLV_INTRMSG,
               .num_in = 2,
               .num_io = 1,
               .vector = usb_intr_hand_down_msg_ioctlvs }
};
static bool usb_intr_hand_down_msg_pending = false;

static u8 usb_bulk_in_hand_down_msg_ioctlv_0_data = EP_ACL_DATA_IN;
static u16 usb_bulk_in_hand_down_msg_ioctlv_1_data;
static ioctlv usb_bulk_in_hand_down_msg_ioctlvs[3] = {
    { &usb_bulk_in_hand_down_msg_ioctlv_0_data, sizeof(usb_bulk_in_hand_down_msg_ioctlv_0_data) },
    { &usb_bulk_in_hand_down_msg_ioctlv_1_data, sizeof(usb_bulk_in_hand_down_msg_ioctlv_1_data) },
    { usb_bulk_in_hand_down_msg_data, HAND_DOWN_MSG_DATA_SIZE }
};
static ipcmessage usb_bulk_in_hand_down_msg = {
    .command = IOS_IOCTLV,
    .result = IOS_OK,
    .fd = 0, /* Filled dynamically */
    .ioctlv = { .command = USBV0_IOCTLV_BLKMSG,
               .num_in = 2,
               .num_io = 1,
               .vector = usb_bulk_in_hand_down_msg_ioctlvs }
};
static bool usb_bulk_in_hand_down_msg_pending = false;

static void *ready_usb_intr_msg_queue_data[32]; /* (events copied for the stack too) */
static int ready_usb_intr_msg_queue_id;
static ipcmessage *pending_usb_intr_msg_queue_data[8];
static int pending_usb_intr_msg_queue_id;

static void *ready_usb_bulk_in_msg_queue_data[16];
static int ready_usb_bulk_in_msg_queue_id;
static ipcmessage *pending_usb_bulk_in_msg_queue_data[16];
static int pending_usb_bulk_in_msg_queue_id;

/* Bluetooth DS4 support (bt_ds4.c) */

/* ipcmessages we send to the BT dongle ourselves. OH1 handles them like the
 * software stack's (we post them to its queue) and replies to us. */
#define OWN_MSG_COUNT     8 /* an audio report's ACL packets take what they can, 2 left */
#define OWN_MSG_DATA_SIZE 128 /* an audio report's ACL packets: 4 + 117 bytes */
typedef struct {
    ipcmessage msg; /* first */
    ioctlv vector[7];
    u8 bmRequestType;
    u8 bRequest;
    u16 wValue;
    u16 wIndex;
    u16 wLength;
    u8 unknown;
    u8 bEndpoint;
    u16 blk_length;
    bool used;
    u8 data[OWN_MSG_DATA_SIZE] ATTRIBUTE_ALIGN(32);
} ATTRIBUTE_ALIGN(32) own_msg_t;
static own_msg_t own_msgs[OWN_MSG_COUNT];

/* fd of the software stack's /dev/usb/oh1/57e/305, for our own messages */
static int oh1_bt_fd = -1;

/* Software stack HCI commands held back while one of ours is in flight */
#define MAX_HELD_COMMANDS 4
static ipcmessage *held_commands[MAX_HELD_COMMANDS];
static int num_held_commands;
/* The stack's ACL packets to its own devices held back while the controller's buffers
 * are full (bt_ds4_stack_acl_room()): sent on in order. As many as the stack can have
 * unacknowledged (the controller's buffers) */
#define MAX_HELD_ACL 16
#define HELD_ACL_MAX_TICKS 100 /* held back longer: the count of what's in the controller forgotten */
static struct {
    ipcmessage *msg;
    u16 handle, len;
} held_acl_out[MAX_HELD_ACL];
static int num_held_acl;
static u16 held_acl_out_ticks;

/* ACL data on a connection handle nobody knows yet. Its Connection Complete
 * event comes first from the controller, but on another USB endpoint: it can be
 * read after the data (when the stack's event read wasn't pending). The data is
 * held (in the bulk in hand down message, so no other ACL read is handed down
 * meanwhile) until the handle is known, or for this long, after which it is a
 * connection from before this IOS (bt_ds4_filter_stale_acl()). */
#define UNKNOWN_ACL_WAIT 40 /* 200 ms */
static bool held_acl;
static u16 held_acl_len;
static u16 held_acl_ticks;

/* When we consume an HCI event or ACL packet the software stack's read is still
 * pending: these re-arm it */
static int rearm_intr_cookie;
static int rearm_bulk_in_cookie;
static bool rearm_intr_needed;
static bool rearm_bulk_in_needed;
/* Our HCI event read is handed down again as soon as it completes, whether the
 * software stack has a read waiting or not (what it reads is queued for it,
 * copied): the controller's events for the DS4s (its packets completed, which
 * pace the audio) don't wait for the stack. Not until the stack's first read
 * (configured: its fd and size), nor while the hand down message itself is
 * queued for the stack. The copies come from the small injected message heap,
 * which the fake Wiimotes need too: only a few wait at a time (a stack that
 * stopped reading, between two programs, say), then the hand down message
 * itself waits, and no more is read until the stack's next read.
 * ACL data reads stay paced by the stack's: the DS4s' input reports are read
 * at once anyway (the stack has a read waiting nearly all the time), and a
 * copy of every Wiimote report would fill that heap. */
#define MAX_INTR_COPIES 4
static bool intr_hand_down_configured;
static bool intr_hand_down_queued;
static u8 intr_copies; /* queued since the stack's last read */


/* Function prototypes */

static int ensure_initalized(void);
static void log_l2cap_signals(const u8 *acl, int len, u8 dir);

static int handle_bulk_intr_pending_message(ipcmessage *recv_msg, u16 size, ipcmessage **ret_msg,
                                            int ready_queue_id, int pending_queue_id,
                                            ipcmessage *hand_down_msg, bool *hand_down_msg_pending,
                                            bool *fwd_to_usb);
static int handle_bulk_intr_ready_message(void *ready_msg, int pending_queue_id,
                                          int ready_queue_id);

/* Message injection helpers */

int inject_msg_to_usb_intr_ready_queue(void *msg)
{
    return handle_bulk_intr_ready_message(msg, pending_usb_intr_msg_queue_id,
                                          ready_usb_intr_msg_queue_id);
}

int inject_msg_to_usb_bulk_in_ready_queue(void *msg)
{
    return handle_bulk_intr_ready_message(msg, pending_usb_bulk_in_msg_queue_id,
                                          ready_usb_bulk_in_msg_queue_id);
}

/* Bluetooth DS4: our own messages to the dongle */

static bool is_own_msg(const void *msg)
{
    const u8 *p = msg, *start = (const u8 *)own_msgs;
    return p >= start && p < start + sizeof(own_msgs) && ((p - start) % sizeof(own_msg_t)) == 0;
}

static own_msg_t *own_msg_alloc(u16 len)
{
    if (oh1_bt_fd < 0 || len > OWN_MSG_DATA_SIZE)
        return NULL;
    for (int i = 0; i < OWN_MSG_COUNT; i++) {
        if (!own_msgs[i].used) {
            memset(&own_msgs[i].msg, 0, sizeof(own_msgs[i].msg));
            own_msgs[i].used = true;
            own_msgs[i].msg.command = IOS_IOCTLV;
            own_msgs[i].msg.fd = oh1_bt_fd;
            own_msgs[i].msg.ioctlv.vector = own_msgs[i].vector;
            return &own_msgs[i];
        }
    }
    return NULL;
}

static int own_msg_post(own_msg_t *m, u16 len)
{
    os_sync_after_write(m->data, len);
    os_sync_after_write(m, offsetof(own_msg_t, data));
    if (os_message_queue_send(orig_msg_queueid, &m->msg, IOS_MESSAGE_NOBLOCK) != IOS_OK) {
        m->used = false;
        return -1;
    }
    return 0;
}

int bt_ds4_platform_send_hci_command(const void *data, u16 len)
{
    own_msg_t *m = own_msg_alloc(len);
    if (!m)
        return -1;
    /* Same as the software stack's: USBV0 control message to the HCI endpoint */
    m->bmRequestType = 0x20;
    m->bRequest = EP_HCI_CTRL;
    m->wValue = 0;
    m->wIndex = 0;
    m->wLength = htole16(len);
    m->unknown = 0;
    memcpy(m->data, data, len);
    m->vector[0] = (ioctlv){ &m->bmRequestType, sizeof(m->bmRequestType) };
    m->vector[1] = (ioctlv){ &m->bRequest, sizeof(m->bRequest) };
    m->vector[2] = (ioctlv){ &m->wValue, sizeof(m->wValue) };
    m->vector[3] = (ioctlv){ &m->wIndex, sizeof(m->wIndex) };
    m->vector[4] = (ioctlv){ &m->wLength, sizeof(m->wLength) };
    m->vector[5] = (ioctlv){ &m->unknown, sizeof(m->unknown) };
    m->vector[6] = (ioctlv){ m->data, len };
    m->msg.ioctlv.command = USBV0_IOCTLV_CTRLMSG;
    m->msg.ioctlv.num_in = 6;
    m->msg.ioctlv.num_io = 1;
    return own_msg_post(m, len);
}

/* USBV0 bulk message to the ACL OUT endpoint */
int bt_ds4_platform_send_acl(const void *data, u16 len)
{
    own_msg_t *m = own_msg_alloc(len);
    if (!m)
        return -1;
    memcpy(m->data, data, len);
    m->bEndpoint = EP_ACL_DATA_OUT;
    m->blk_length = len;
    m->vector[0] = (ioctlv){ &m->bEndpoint, sizeof(m->bEndpoint) };
    m->vector[1] = (ioctlv){ &m->blk_length, sizeof(m->blk_length) };
    m->vector[2] = (ioctlv){ m->data, len };
    m->msg.ioctlv.command = USBV0_IOCTLV_BLKMSG;
    m->msg.ioctlv.num_in = 2;
    m->msg.ioctlv.num_io = 1;
    return own_msg_post(m, len);
}

int bt_ds4_platform_free_msgs(void)
{
    int n = 0;
    for (int i = 0; i < OWN_MSG_COUNT; i++)
        n += !own_msgs[i].used;
    return oh1_bt_fd < 0 ? 0 : n;
}

/* Our HCI command completed: let the software stack's held commands through */
bool bt_ds4_platform_host_page_scan(void)
{
    return hci_can_request_connection();
}

void bt_ds4_platform_release_held_commands(void)
{
    while (num_held_commands > 0) {
        if (os_message_queue_send(orig_msg_queueid, held_commands[0], IOS_MESSAGE_NOBLOCK) !=
            IOS_OK)
            break; /* retried on the next tick */
        num_held_commands--;
        for (int i = 0; i < num_held_commands; i++)
            held_commands[i] = held_commands[i + 1];
    }
}

static bool hold_command(ipcmessage *msg)
{
    if (num_held_commands == MAX_HELD_COMMANDS)
        return false;
    held_commands[num_held_commands++] = msg;
    return true;
}

static ipcmessage *release_held_acl(void)
{
    ipcmessage *msg = held_acl_out[0].msg;
    bt_ds4_stack_acl_sent(held_acl_out[0].handle);
    num_held_acl--;
    for (int i = 0; i < num_held_acl; i++)
        held_acl_out[i] = held_acl_out[i + 1];
    bt_ds4_stack_acl_waiting(num_held_acl);
    held_acl_out_ticks = 0;
    return msg;
}

void bt_ds4_platform_drop_held_acl(u16 handle)
{
    int kept = 0;
    for (int i = 0; i < num_held_acl; i++) {
        if (handle == 0xFFFF || held_acl_out[i].handle == handle)
            os_message_queue_ack(held_acl_out[i].msg, held_acl_out[i].len);
        else
            held_acl_out[kept++] = held_acl_out[i];
    }
    num_held_acl = kept;
    bt_ds4_stack_acl_waiting(kept);
}

static void request_rearm(bool *needed, int *cookie)
{
    *needed = true;
    /* If the queue is full, the periodic timer does it */
    os_message_queue_send(orig_msg_queueid, cookie, IOS_MESSAGE_NOBLOCK);
}

/* Main IOCTLV handler */

static int handle_oh1_dev_ioctlv(ipcmessage *recv_msg, ipcmessage **ret_msg, u32 cmd,
                                 ioctlv *vector, u32 inlen, u32 iolen, bool *fwd_to_usb)
{
    int ret = 0;
    void *data;
    u16 wLength;
    u8 bEndpoint, bRequest;

    /* No cache invalidation here: the IOS kernel has done it for the PPC's requests, and one
     * from a program on this CPU (Nintendont's kernel, in GameCube games) may be in the cache
     * only: invalidated, it would be lost */
    UNUSED(inlen);
    UNUSED(iolen);

    switch (cmd) {
    case USBV0_IOCTLV_CTRLMSG: {
        bRequest = *(u8 *)vector[1].data;
        if (bRequest == EP_HCI_CTRL) {
            bool hold = false;
            oh1_bt_fd = recv_msg->fd;
            wLength = le16toh(*(u16 *)vector[4].data);
            data = vector[6].data;
            hci_state_handle_hci_cmd_from_host(data, wLength, fwd_to_usb, &hold);
            {
                u8 *cmd = data;
                u16 opcode = cmd[0] | cmd[1] << 8;
                if (opcode != 0xFC4C && opcode != 0x0C35)
                    dbglog(DL_HOST_CMD, hold | (*fwd_to_usb << 1), opcode, cmd[3] | cmd[4] << 8);
            }
            if (hold) {
                /* Sent again by bt_ds4_platform_release_held_commands() */
                if (!hold_command(recv_msg))
                    *fwd_to_usb = true; /* can't hold it: better late than never */
            } else if (!*fwd_to_usb) {
                /* If we don't have to hand it down, we can already ACK it */
                ret = os_message_queue_ack(recv_msg, wLength);
            }
        }
        break;
    }
    case USBV0_IOCTLV_BLKMSG: {
        bEndpoint = *(u8 *)vector[0].data;
        if (bEndpoint == EP_ACL_DATA_OUT || bEndpoint == EP_ACL_DATA_IN)
            oh1_bt_fd = recv_msg->fd;
        if (bEndpoint == EP_ACL_DATA_OUT) {
            /* This is the ACL datapath from CPU to device (Wiimote) */
            wLength = *(u16 *)vector[1].data;
            data = vector[2].data;
            log_l2cap_signals(data, wLength, 1);
            hci_state_handle_acl_data_out_request_from_host(data, wLength, fwd_to_usb);
            if (*fwd_to_usb) {
                /* To a device of the stack's: held back if the controller's buffers are
                 * full, or others are (they go first). Unacknowledged till it's sent */
                u8 *d = data;
                u16 handle = (d[0] | d[1] << 8) & 0x0fff;
                if ((num_held_acl || !bt_ds4_stack_acl_room()) && num_held_acl < MAX_HELD_ACL) {
                    held_acl_out[num_held_acl].msg = recv_msg;
                    held_acl_out[num_held_acl].handle = handle;
                    held_acl_out[num_held_acl++].len = wLength;
                    bt_ds4_stack_acl_waiting(num_held_acl);
                    *fwd_to_usb = false;
                    break;
                }
                bt_ds4_stack_acl_sent(handle);
            } else {
                /* If we don't have to hand it down, we can already ACK it */
                ret = os_message_queue_ack(recv_msg, wLength);
            }
        } else if (bEndpoint == EP_ACL_DATA_IN) {
            /* We are given an ACL buffer to fill */
            wLength = *(u16 *)vector[1].data;
            ret = handle_bulk_intr_pending_message(
                recv_msg, wLength, ret_msg, ready_usb_bulk_in_msg_queue_id,
                pending_usb_bulk_in_msg_queue_id, &usb_bulk_in_hand_down_msg,
                &usb_bulk_in_hand_down_msg_pending, fwd_to_usb);
        }
        break;
    }
    case USBV0_IOCTLV_INTRMSG: {
        bEndpoint = *(u8 *)vector[0].data;
        if (bEndpoint == EP_HCI_EVENT) {
            wLength = *(u16 *)vector[1].data;
            /* We are given a HCI buffer to fill */
            ret = handle_bulk_intr_pending_message(
                recv_msg, wLength, ret_msg, ready_usb_intr_msg_queue_id,
                pending_usb_intr_msg_queue_id, &usb_intr_hand_down_msg,
                &usb_intr_hand_down_msg_pending, fwd_to_usb);
        }
        break;
    }
    default:
        /* Unhandled/unknown ioctls are forwarded to the OH1 module */
        LOG_DEBUG("Unhandled IOCTL: 0x%" PRIx32 "\n", cmd);
        break;
    }

    return ret;
}

/* L2CAP signals between the software stack and a device (dir 1: from the
 * stack), logged: what crashes a stack (libogc's, on a Command Reject it
 * didn't ask for) */
static void log_l2cap_signals(const u8 *acl, int len, u8 dir)
{
    int off = 8, end;

    /* A first fragment (or a whole packet) on the signalling channel */
    if (len < 12 || (acl[1] & 0x10) || (acl[6] | acl[7] << 8) != 1)
        return;
    end = 8 + (acl[4] | acl[5] << 8);
    for (int n = 0; n < 3 && off + 4 <= MIN2(len, end); n++) {
        u16 slen = acl[off + 2] | acl[off + 3] << 8;
        dbglog(DL_STACK_SIG, dir << 7 | (acl[0] & 0x7f), acl[off] << 8 | acl[off + 1],
               off + 4 + slen > end ? 0xFFFF : acl[off + 4] | acl[off + 5] << 8);
        off += 4 + slen;
    }
}

/* PendingQ / ReadyQ helpers */

static inline void copy_data_to_ipcmessage(ipcmessage *dst, const void *src, u16 len)
{
    void *dst_data = dst->ioctlv.vector[2].data;

    memcpy(dst_data, src, len);
    os_sync_after_write(dst_data, len);
}

static inline void configure_hand_down_msg(ipcmessage *msg, int fd, u16 wLength)
{
    assert(wLength <= HAND_DOWN_MSG_DATA_SIZE);

    *(u16 *)msg->ioctlv.vector[1].data = wLength;
    msg->ioctlv.vector[2].len = wLength;
    msg->fd = fd;

    os_sync_before_read(msg->ioctlv.vector[2].data, wLength);
}

static inline int copy_and_ack_ipcmessage(ipcmessage *pend_msg, void *ready_msg)
{
    int retval;
    void *ready_data;
    /* The stack's buffer: no more than that is copied */
    u32 room = pend_msg->ioctlv.vector[2].len;

    if (ready_msg == &usb_intr_hand_down_msg && intr_hand_down_queued) {
        /* (Its data delivered just below: it can go down again) */
        intr_hand_down_queued = false;
        request_rearm(&rearm_intr_needed, &rearm_intr_cookie);
    }
    if (is_message_injected(ready_msg)) {
        ready_data = ((injmessage *)ready_msg)->data;
        retval = ((injmessage *)ready_msg)->size;
        if ((u32)retval > room) {
            dbglog(DL_STACK_BIG, 0, retval, room);
            retval = room;
        }
        if (pend_msg->ioctlv.command == USBV0_IOCTLV_BLKMSG)
            log_l2cap_signals(ready_data, retval, 0);
        copy_data_to_ipcmessage(pend_msg, ready_data, retval);
        /* If it was a message we injected ourselves, we have to deallocate it */
        injmessage_free(ready_msg);
    } else {
        ready_data = ((ipcmessage *)ready_msg)->ioctlv.vector[2].data;
        retval = ((ipcmessage *)ready_msg)->result;
        /* If retval is positive, it contains the data size, an error otherwise */
        if (retval > 0) {
            if ((u32)retval > room) {
                dbglog(DL_STACK_BIG, 0, retval, room);
                retval = room;
            }
            if (pend_msg->ioctlv.command == USBV0_IOCTLV_BLKMSG)
                log_l2cap_signals(ready_data, retval, 0);
            copy_data_to_ipcmessage(pend_msg, ready_data, retval);
        }
    }

    /* Finally, we can ACK the message! */
    return os_message_queue_ack(pend_msg, retval);
}

static int handle_bulk_intr_pending_message(ipcmessage *pend_msg, u16 size, ipcmessage **ret_msg,
                                            int ready_queue_id, int pending_queue_id,
                                            ipcmessage *hand_down_msg, bool *hand_down_msg_pending,
                                            bool *fwd_to_usb)
{
    int ret;
    void *ready_msg;

    if (hand_down_msg == &usb_intr_hand_down_msg)
        intr_copies = 0;
    /* Fast-path: check if we already have a message ready to be delivered */
    ret = os_message_queue_receive(ready_queue_id, &ready_msg, IOS_MESSAGE_NOBLOCK);
    if (ret == IOS_OK) {
        ret = copy_and_ack_ipcmessage(pend_msg, ready_msg);
        /* We have already ACKed it, we don't have to hand it down to OH1 */
        *fwd_to_usb = false;
    } else {
        /* Push the received message to the PendingQ */
        ret = os_message_queue_send(pending_queue_id, pend_msg, IOS_MESSAGE_NOBLOCK);
        if ((ret == IOS_OK) && !*hand_down_msg_pending &&
            !(hand_down_msg == &usb_intr_hand_down_msg && intr_hand_down_queued)) {
            /* Hand down to OH1 a copy of the message for it to fill it from real USB data */
            configure_hand_down_msg(hand_down_msg, pend_msg->fd, size);
            if (hand_down_msg == &usb_intr_hand_down_msg)
                intr_hand_down_configured = true;
            *ret_msg = hand_down_msg;
            *hand_down_msg_pending = true;
        } else {
            /* We already have a hand down message to OH1 USB pending... */
            *fwd_to_usb = false;
        }
    }

    return ret;
}

static int handle_bulk_intr_ready_message(void *ready_msg, int pending_queue_id, int ready_queue_id)
{
    int ret;
    ipcmessage *pend_msg;

    /* Fast-path: check if we have a PendingQ message to fill */
    ret = os_message_queue_receive(pending_queue_id, &pend_msg, IOS_MESSAGE_NOBLOCK);
    if (ret == IOS_OK) {
        ret = copy_and_ack_ipcmessage(pend_msg, ready_msg);
    } else {
        /* Push message to ReadyQ. We store the return value/size to the "result" field */
        ret = os_message_queue_send(ready_queue_id, ready_msg, IOS_MESSAGE_NOBLOCK);
        /* ReadyQ full: the stack has stopped reading (an app not polling its
         * Wiimotes). Ours is dropped, and freed: kept, every report after that
         * leaked until the heap was gone, and then no event could be injected */
        if (ret != IOS_OK && is_message_injected(ready_msg)) {
            dbglog(DL_INJECT_FAIL, 1, ((injmessage *)ready_msg)->size, 0);
            injmessage_free(ready_msg);
        }
    }

    return ret;
}

/* We consumed what OH1 read for a pending software stack message: hand down
 * another read for it. Returns true if *ret_msg must be handed down to OH1. */
static bool rearm_read(bool *needed, ipcmessage *hand_down_msg, bool *hand_down_msg_pending,
                       int ready_queue_id, int pending_queue_id, ipcmessage **ret_msg)
{
    ipcmessage *pend_msg;
    bool fwd = true;
    u16 wLength;

    *needed = false;
    if (*hand_down_msg_pending)
        return false;
    if (os_message_queue_receive(pending_queue_id, (void *)&pend_msg, IOS_MESSAGE_NOBLOCK) !=
        IOS_OK) {
        /* No read of the stack's: ours anyway, for HCI events */
        if (hand_down_msg != &usb_intr_hand_down_msg || !intr_hand_down_configured ||
            intr_hand_down_queued)
            return false;
        configure_hand_down_msg(hand_down_msg, hand_down_msg->fd,
                                *(u16 *)hand_down_msg->ioctlv.vector[1].data);
        *ret_msg = hand_down_msg;
        *hand_down_msg_pending = true;
        return true;
    }
    wLength = *(u16 *)pend_msg->ioctlv.vector[1].data;
    *ret_msg = NULL;
    handle_bulk_intr_pending_message(pend_msg, wLength, ret_msg, ready_queue_id, pending_queue_id,
                                     hand_down_msg, hand_down_msg_pending, &fwd);
    return fwd && *ret_msg != NULL;
}

/* What our HCI event read got, for the software stack: to its read waiting, or
 * else a copy queued for its next. Either way ours goes down again at once
 * (rearm), unless too many copies wait already: then the message itself waits
 * for the stack's next read. */
static int deliver_intr_hand_down(int retval)
{
    ipcmessage *msg = &usb_intr_hand_down_msg;
    ipcmessage *pend_msg;
    void *copy;
    int ret;

    msg->result = retval;
    if (os_message_queue_receive(pending_usb_intr_msg_queue_id, (void *)&pend_msg,
                                 IOS_MESSAGE_NOBLOCK) == IOS_OK) {
        ret = copy_and_ack_ipcmessage(pend_msg, msg);
        request_rearm(&rearm_intr_needed, &rearm_intr_cookie);
        return ret;
    }
    if (retval <= 0) {
        /* An error (of a read of ours, the stack's fd closed, say): not the
         * stack's to see; its next read sets ours up again */
        intr_hand_down_configured = false;
        return IOS_OK;
    }
    if (intr_copies < MAX_INTR_COPIES &&
        (copy = injmessage_copy(msg->ioctlv.vector[2].data, retval)) != NULL) {
        ret = os_message_queue_send(ready_usb_intr_msg_queue_id, copy, IOS_MESSAGE_NOBLOCK);
        if (ret == IOS_OK) {
            intr_copies++;
            request_rearm(&rearm_intr_needed, &rearm_intr_cookie);
            return ret;
        }
        injmessage_free(copy);
    }
    intr_hand_down_queued = true;
    return os_message_queue_send(ready_usb_intr_msg_queue_id, msg, IOS_MESSAGE_NOBLOCK);
}

/* A software stack's HCI Reset: what was queued for it (for the stack before,
 * or the one before that) is stale. Real data and our injected messages alike
 * are dropped; the hand down messages, if queued, can go down again. */
static void flush_ready_queue(int queue_id)
{
    void *msg;

    while (os_message_queue_receive(queue_id, &msg, IOS_MESSAGE_NOBLOCK) == IOS_OK) {
        if (is_message_injected(msg))
            injmessage_free(msg);
        else if (msg == &usb_intr_hand_down_msg)
            intr_hand_down_queued = false;
    }
}

void bt_ds4_platform_flush_stack_queues(void)
{
    ensure_initalized();
    bt_ds4_platform_drop_held_acl(0xFFFF);
    flush_ready_queue(ready_usb_intr_msg_queue_id);
    flush_ready_queue(ready_usb_bulk_in_msg_queue_id);
    intr_copies = 0;
    request_rearm(&rearm_intr_needed, &rearm_intr_cookie);
    request_rearm(&rearm_bulk_in_needed, &rearm_bulk_in_cookie);
}

/* An ACL packet from the controller */
enum {
    ACL_DELIVER,
    ACL_SWALLOWED,
    ACL_WAIT
};
static int acl_in_disposition(const u8 *data, int len, bool give_up)
{
    u16 handle = (data[0] | data[1] << 8) & 0x0fff;

    /* A Bluetooth DS4's is ours */
    if (bt_ds4_filter_acl_in(data, len))
        return ACL_SWALLOWED;
    if (hci_state_knows_phys_handle(handle))
        return ACL_DELIVER;
    if (!give_up && !bt_ds4_is_stale_handle(handle)) {
        if (!held_acl)
            dbglog(DL_ACL_HELD, 0, handle, 0);
        return ACL_WAIT;
    }
    return bt_ds4_filter_stale_acl(handle) ? ACL_SWALLOWED : ACL_DELIVER;
}

/* See if the held ACL packet can go now (a Connection Complete was just seen),
 * or give up waiting */
static void retry_held_acl(bool give_up)
{
    int d;

    if (!held_acl)
        return;
    d = acl_in_disposition(usb_bulk_in_hand_down_msg_data, held_acl_len, give_up);
    if (d == ACL_WAIT)
        return;
    held_acl = false;
    usb_bulk_in_hand_down_msg_pending = false;
    if (d == ACL_DELIVER) {
        hci_state_handle_acl_data_in_response_from_controller(usb_bulk_in_hand_down_msg_data,
                                                              held_acl_len);
        usb_bulk_in_hand_down_msg.result = held_acl_len;
        handle_bulk_intr_ready_message(&usb_bulk_in_hand_down_msg, pending_usb_bulk_in_msg_queue_id,
                                       ready_usb_bulk_in_msg_queue_id);
    }
    /* Reads the stack posted meanwhile are waiting for a hand down */
    request_rearm(&rearm_bulk_in_needed, &rearm_bulk_in_cookie);
}

/* Hooked functions */

__attribute__((used)) static int OH1_IOS_ReceiveMessage_hook(int queueid, ipcmessage **ret_msg,
                                                             u32 flags)
{
    int ret;
    uintptr_t recv_data;
    ipcmessage *recv_msg;
    bool fwd_to_usb;
#ifdef FAKEMOTE_STATIC_HOOKS

    if (IN_WII_VC)
        gamepad_take(HOST_QUEUE);
    if (!static_ready) {
        return os_message_queue_receive(queueid, (void *)ret_msg, flags);
    }
    /* (We run in OH1's thread here: its data is ours to read) */
    if (!queue_known) {
        orig_msg_queueid = *(volatile int *)HOST_QUEUE;
        queue_known = true;
    }
#endif

    /* We don't care about other queues... */
    if (queueid != orig_msg_queueid)
        return os_message_queue_receive(queueid, (void *)ret_msg, flags);

    ensure_initalized();

    while (1) {
        /* The stack's packets held back go on, in order, as the controller's buffers free up */
        if (num_held_acl && bt_ds4_stack_acl_room()) {
            *ret_msg = release_held_acl();
            ret = IOS_OK;
            break;
        }
        ret = os_message_queue_receive(queueid, &recv_data, flags);
        if (ret != IOS_OK) {
            LOG_DEBUG("Message queue recv err: %d\n", ret);
            break;
        } else if (recv_data == 0xcafef00d) {
            *ret_msg = (ipcmessage *)0xcafef00d;
            break;
#ifdef FAKEMOTE_STATIC_HOOKS
        } else if (IN_WII_VC && (recv_data - 1 <= 0x34 || recv_data == 0xaaaaaaaa)) {
            /* The Wii VC's own, for the GamePad: numbers, not messages. OH1's to handle */
            *ret_msg = (ipcmessage *)recv_data;
            break;
        } else if (recv_data == (uintptr_t)&gamepad_timer_cookie) {
            gamepad_bus_called();
            fwd_to_usb = false;
#endif
        } else if (recv_data == (uintptr_t)&periodic_timer_cookie) {
            /* 20 s in, once: save the log in a game or channel, where a failure
             * may leave no DS4 to save it (it saves when one connects). Not in
             * the Homebrew Channel's apps (WiiFlow, PairMyDS4, title LULZ):
             * those run right after a failing game and would overwrite its log */
            u32 now = dbglog_tick();
#ifdef FAKEMOTE_STATIC_HOOKS
#endif
#ifdef FAKEMOTE_STATIC_HOOKS
            /* Which IOS this is, and how the plugin's hook got here: for the
             * log, should it be asked for */
            if (now == 3 * 200 && hook_record[0] == 0x524C484B /* "RLHK" */) {
                const u8 words[] = { 1, 4 + ((hook_record[1] - 1) & 7), 16, 19 };

                for (int i = 0; i < 4; i++)
                    dbglog(DL_HOOK, words[i], hook_record[words[i]] >> 16, hook_record[words[i]]);
            }
#endif
            /* (And a minute in: what a controller connected since did.)
             * FAKEMOTE_QUIET_LOG, for a build given to others: the log is
             * written when asked for only (- and +), not at every start */
#ifdef FAKEMOTE_QUIET_LOG
            (void)now;
            if (0) {
#else
            if (now == 20 * 1000 / 5 || now == 60 * 1000 / 5) {
#endif
                u64 title = current_title_id();
                if (title != 0x000100014C554C5AULL)
                    dbglog_save(false);
            }
#ifndef NO_USB_CONTROLLERS
            egc_handle_events();
#endif
            input_devices_tick();
#ifdef FAKEMOTE_STATIC_HOOKS
            if (IN_WII_VC)
                gamepad_tick(HOST_QUEUE);
            /* (2: where the hook has the registers for it, if it does) */
            else if (hook_record[0] == 0x524C484B && hook_record[2]) {
                gamepad_bus_regs = hook_record[2];
                gamepad_tick_wii();
            }
#endif
            bt_ds4_tick();
            if (num_held_acl && ++held_acl_out_ticks > HELD_ACL_MAX_TICKS) {
                held_acl_out_ticks = 0;
                bt_ds4_stack_acl_forget();
            }
            fake_wiimote_mgr_tick_devices();
            if (held_acl && ++held_acl_ticks > UNKNOWN_ACL_WAIT)
                retry_held_acl(true);
            fwd_to_usb = false;
            /* Retry what couldn't be queued earlier */
            if (num_held_commands > 0 && !bt_ds4_hci_command_busy())
                bt_ds4_platform_release_held_commands();
            if (rearm_intr_needed)
                fwd_to_usb = rearm_read(&rearm_intr_needed, &usb_intr_hand_down_msg,
                                        &usb_intr_hand_down_msg_pending,
                                        ready_usb_intr_msg_queue_id,
                                        pending_usb_intr_msg_queue_id, ret_msg);
            else if (rearm_bulk_in_needed)
                fwd_to_usb = rearm_read(&rearm_bulk_in_needed, &usb_bulk_in_hand_down_msg,
                                        &usb_bulk_in_hand_down_msg_pending,
                                        ready_usb_bulk_in_msg_queue_id,
                                        pending_usb_bulk_in_msg_queue_id, ret_msg);
        } else if (recv_data == (uintptr_t)&rearm_intr_cookie) {
            fwd_to_usb = rearm_read(&rearm_intr_needed, &usb_intr_hand_down_msg,
                                    &usb_intr_hand_down_msg_pending, ready_usb_intr_msg_queue_id,
                                    pending_usb_intr_msg_queue_id, ret_msg);
        } else if (recv_data == (uintptr_t)&rearm_bulk_in_cookie) {
            fwd_to_usb = rearm_read(&rearm_bulk_in_needed, &usb_bulk_in_hand_down_msg,
                                    &usb_bulk_in_hand_down_msg_pending,
                                    ready_usb_bulk_in_msg_queue_id,
                                    pending_usb_bulk_in_msg_queue_id, ret_msg);
        } else if (is_own_msg((void *)recv_data)) {
            /* One of ours (Bluetooth DS4): straight to the dongle */
            *ret_msg = (ipcmessage *)recv_data;
            fwd_to_usb = true;
        } else {
            recv_msg = (ipcmessage *)recv_data;
            *ret_msg = NULL;
            /* Default to forward message to OH1 */
            fwd_to_usb = true;

            if (recv_msg->command == IOS_IOCTLV) {
                ioctlv *vector = recv_msg->ioctlv.vector;
                u32 inlen = recv_msg->ioctlv.num_in;
                u32 iolen = recv_msg->ioctlv.num_io;
                u32 cmd = recv_msg->ioctlv.command;
                ret = handle_oh1_dev_ioctlv(recv_msg, ret_msg, cmd, vector, inlen, iolen,
                                            &fwd_to_usb);
            }
        }

        /* Break the loop and return from the hook if we want
         * to deliver the message to the BT USB dongle */
        if (fwd_to_usb) {
            /* Just send the original message we received if we don't
             * want to hand down an injected message to OH1 */
            if (*ret_msg == NULL)
                *ret_msg = (ipcmessage *)recv_data;
            break;
        }
    }

    return ret;
}

__attribute__((used)) static int OH1_IOS_ResourceReply_hook(ipcmessage *ready_msg, int retval)
{
    int ret;
    ioctlv *vector;
    void *data = NULL;

#ifdef FAKEMOTE_STATIC_HOOKS
    /* (Ours only ever go down once the receive hook has run) */
    if (!static_ready || !queue_known)
        return os_message_queue_ack(ready_msg, retval);
#endif

    if (ready_msg == &usb_intr_hand_down_msg) {
        usb_intr_hand_down_msg_pending = 0;
        ensure_initalized();
        assert(ready_msg->command == IOS_IOCTLV);
        assert(ready_msg->ioctlv.command == USBV0_IOCTLV_INTRMSG);
        /* Let the HCI tracker know about this HCI event response coming from OH1 */
        if (retval > 0) {
            vector = ready_msg->ioctlv.vector;
            data = vector[2].data;
            u8 *ev = data;
            u8 code = ev[0];
            u16 b, c;
            /* Command Complete/Status: opcode and status; others: the first bytes */
            if (code == 0x0E) {
                b = ev[3] | ev[4] << 8;
                c = ev[5];
            } else if (code == 0x0F) {
                b = ev[4] | ev[5] << 8;
                c = ev[2];
            } else {
                b = ev[2] | ev[3] << 8;
                c = ev[4] | ev[5] << 8;
            }
            /* Events of a Bluetooth DS4 are ours alone */
            retval = bt_ds4_filter_hci_event(data, retval);
            /* Not the periodic or firmware patch traffic */
            if (code != 0x13 && b != 0xFC4C)
                dbglog(retval == 0 ? DL_EVENT_DS4 : DL_EVENT, code, b, c);
            if (retval == 0) {
                request_rearm(&rearm_intr_needed, &rearm_intr_cookie);
                /* (A DS4's Connection Complete, perhaps) */
                retry_held_acl(false);
                return IOS_OK;
            }
            hci_state_handle_hci_event_from_controller(data, retval);
            retry_held_acl(false);
        }
        return deliver_intr_hand_down(retval);
    } else if (ready_msg == &usb_bulk_in_hand_down_msg) {
        usb_bulk_in_hand_down_msg_pending = 0;
        ensure_initalized();
        vector = ready_msg->ioctlv.vector;
        assert(ready_msg->command == IOS_IOCTLV);
        assert(ready_msg->ioctlv.command == USBV0_IOCTLV_BLKMSG);
        /* Let the HCI tracker know about this HCI ACL IN response coming from OH1 */
        if (retval > 0) {
            vector = ready_msg->ioctlv.vector;
            data = vector[2].data;
            switch (acl_in_disposition(data, retval, false)) {
            case ACL_SWALLOWED:
                request_rearm(&rearm_bulk_in_needed, &rearm_bulk_in_cookie);
                return IOS_OK;
            case ACL_WAIT:
                /* The buffer is in use until retry_held_acl() */
                held_acl = true;
                held_acl_len = retval;
                held_acl_ticks = 0;
                usb_bulk_in_hand_down_msg_pending = true;
                return IOS_OK;
            }
            hci_state_handle_acl_data_in_response_from_controller(data, retval);
        }
        ready_msg->result = retval;
        ret = handle_bulk_intr_ready_message(ready_msg, pending_usb_bulk_in_msg_queue_id,
                                             ready_usb_bulk_in_msg_queue_id);
        return ret;
    } else if (is_own_msg(ready_msg)) {
        /* One of our messages to the dongle is done: it isn't the PPC's to ACK */
        ((own_msg_t *)ready_msg)->used = false;
        return IOS_OK;
    }

    return os_message_queue_ack(ready_msg, retval);
}

static int ensure_initalized(void)
{
    static int initialized = 0;
    int ret;

    if (!initialized) {
        /* Message queues can only be used on the process they were created in */
        ret = os_message_queue_create(ready_usb_intr_msg_queue_data,
                                      ARRAY_SIZE(ready_usb_intr_msg_queue_data));
        if (ret < 0)
            return ret;
        ready_usb_intr_msg_queue_id = ret;

        ret = os_message_queue_create(pending_usb_intr_msg_queue_data,
                                      ARRAY_SIZE(pending_usb_intr_msg_queue_data));
        if (ret < 0)
            return ret;
        pending_usb_intr_msg_queue_id = ret;

        ret = os_message_queue_create(ready_usb_bulk_in_msg_queue_data,
                                      ARRAY_SIZE(ready_usb_bulk_in_msg_queue_data));
        if (ret < 0)
            return ret;
        ready_usb_bulk_in_msg_queue_id = ret;

        ret = os_message_queue_create(pending_usb_bulk_in_msg_queue_data,
                                      ARRAY_SIZE(pending_usb_bulk_in_msg_queue_data));
        if (ret < 0)
            return ret;
        pending_usb_bulk_in_msg_queue_id = ret;

        periodic_timer_id = os_create_timer(PERIODC_TIMER_PERIOD, PERIODC_TIMER_PERIOD,
                                            orig_msg_queueid, (u32)&periodic_timer_cookie);
        if (ret < 0)
            return ret;

        /* Initialize global state */
        injmessage_init_heap(boot_buffer);
        hci_state_reset();
        input_devices_init();
        fake_wiimote_mgr_init();
#ifndef NO_USB_CONTROLLERS
        egc_initialize(input_device_handle_added, input_device_handle_removed, NULL);
#endif

        initialized = 1;
    }

    return 0;
}

#ifdef FAKEMOTE_STATIC_HOOKS
/* Friivolution's build (FAKEMOTE-friiv.app), for the IOS Friivolution builds
 * its own from: a clean IOS58 with this module added and OH1 patched in the
 * WAD itself (tools/friiv_ios.py). There's no d2x mload to patch OH1 for us at
 * run time, and mload breaks Friivolution's module loading. Each of OH1's two
 * syscall wrappers is `bx pc; nop; b <syscall>`: the WAD's OH1 branches to
 * these instead (one ARM word each, in place before OH1 ever runs). They jump
 * on to the hooks, which pass every call through until init() is done.
 * "FKMV" after them lets tools/friiv_ios.py find them. */
asm(".pushsection .veneers, \"ax\", %progbits\n"
    ".arm\n"
    ".align 2\n"
    ".global fakemote_veneers\n"
    "fakemote_veneers:\n"
    "    ldr pc, [pc, #-4]\n"
    "    .word OH1_IOS_ReceiveMessage_hook\n"
    "    ldr pc, [pc, #-4]\n"
    "    .word OH1_IOS_ResourceReply_hook\n"
    "    .ascii \"FKMV\"\n"
    "    .word 3\n"
    "    .word hook_record\n"
    "    .word host_queue\n"
    ".popsection\n");


/* Once, by way of OH1's queue. (With no timer to be had, the next tick does it) */
void gamepad_bus_call(u32 us)
{
    if (gamepad_timer_id < 0)
        gamepad_timer_id = os_create_timer(us, 0, orig_msg_queueid, (u32)&gamepad_timer_cookie);
    else {
        /* (One that went off is still to be stopped: the kernel refuses it else) */
        os_stop_timer(gamepad_timer_id);
        os_restart_timer(gamepad_timer_id, us, 0);
    }
}

/* Sleeps (our own queue: cios-lib's timer needs its heap) */
static void sleep_us(u32 us)
{
    static u32 queue_data[1] ATTRIBUTE_ALIGN(32);
    static int queue = -1;
    u32 msg;
    int timer;

    if (queue < 0)
        queue = os_message_queue_create(queue_data, 1);
    timer = os_create_timer(us, 0, queue, 0x5EE9);
    if (timer < 0)
        return;
    os_message_queue_receive(queue, &msg, 0);
    os_destroy_timer(timer);
}
#else
static s32 Patch_OH1UsbModule(void)
{
    u32 addr_recv;
    u32 addr_reply;

    /* Check version */
    u32 bytes = *(u16 *)OH1_IOS_ReceiveMessage_ADDR1;
    if (bytes == 0x4778) {
        addr_recv = OH1_IOS_ReceiveMessage_ADDR1;
        addr_reply = OH1_IOS_ResourceReply_ADDR1;
    } else if (bytes == 0xbd00) {
        addr_recv = OH1_IOS_ReceiveMessage_ADDR2;
        addr_reply = OH1_IOS_ResourceReply_ADDR2;
    } else {
        return IOS_ENOENT;
    }

    /* Get original /dev/usb/oh1 queueid */
    orig_msg_queueid = *(int *)OH1_DEV_OH1_QUEUEID_ADDR;

    /* Patch IOS_ReceiveMessage syscall wrapper to jump to our function */
    DCWrite32(addr_recv, 0x4B004718);
    DCWrite32(addr_recv + 4, (u32)OH1_IOS_ReceiveMessage_hook);

    /* Patch IOS_ResourceReply syscall wrapper to jump to our function */
    DCWrite32(addr_reply, 0x4B004718);
    DCWrite32(addr_reply + 4, (u32)OH1_IOS_ResourceReply_hook);

    return 0;
}
#endif

static int read_conf(u8 conf_buffer[static 0x4000])
{
    int fd, ret;

    fd = os_open("/shared2/sys/SYSCONF", IOS_OPEN_READ);
    if (fd < 0)
        return fd;

    ret = os_read(fd, conf_buffer, 0x4000);

    os_close(fd);

    return ret;
}

static int write_conf(u8 conf_buffer[static 0x4000])
{
    int fd, ret;

    fd = os_open("/shared2/sys/SYSCONF", IOS_OPEN_WRITE);
    if (fd < 0)
        return fd;

    ret = os_write(fd, conf_buffer, 0x4000);

    os_close(fd);

    return ret;
}

/* The Wii Menu takes the Wii U's list of paired controllers over at each start: without the
 * fake Wiimotes there it drops them, though they're in SYSCONF, and refuses the GamePad */
static void patch_wiiu_conf(void)
{
    static u8 buf[CONF_WIIU_SIZE + 24] ATTRIBUTE_ALIGN(32);
    const bdaddr_t fakes[2] = { FAKE_WIIMOTE_BDADDR(0), FAKE_WIIMOTE_BDADDR(1) };
    int fd = os_open("/shared2/sys/compat/conf.bin", IOS_OPEN_RW), ret;

    if (fd >= 0) {
        ret = os_read(fd, buf, sizeof(buf));
        if (conf_wiiu_place_fakes(buf, ret, fakes, 2)) {
            os_seek(fd, 0, 0);
            os_write(fd, buf, CONF_WIIU_SIZE);
        }
        os_close(fd);
    }
}

/* BT.DINF, for patch_conf_bt_dinf() and read_bt_pro_list() (one at a time) */
static struct conf_pads_setting conf_pads;

static int patch_conf_bt_dinf(u8 conf_buffer[static CONF_SIZE])
{
    const bdaddr_t fakes[2] = { FAKE_WIIMOTE_BDADDR(0), FAKE_WIIMOTE_BDADDR(1) };
    int ret, missing, changed;

    /* Get paired Wiimote configuration */
    ret = conf_get(conf_buffer, "BT.DINF", &conf_pads, sizeof(conf_pads));
    LOG_DEBUG("conf_get(): %d\n", ret);
    if (ret != sizeof(conf_pads))
        return IOS_EINVAL;

    /* Games only take Wiimotes the Wii is paired with: the two fake ones get a
     * free place each. Real controllers are never displaced (this used to take
     * the last two places, whoever had them) */
    missing = conf_pads_place_fakes(&conf_pads, fakes, 2, &changed);
    dbglog(DL_PAIRS, conf_pads.num_registered, missing, changed);
    if (!changed)
        return 0;

    /* Write new paired Wiimote configuration back to the buffer */
    conf_set(conf_buffer, "BT.DINF", &conf_pads, sizeof(conf_pads));

    /* Write updated SYSCONF back */
    ret = write_conf(conf_buffer);
    if (ret != CONF_SIZE)
        return IOS_EINVAL;

    return 0;
}

static void read_bt_ds4_list(void)
{
    static u8 buf[4 + 6 * BT_DS4_MAX_LISTED + 32] ATTRIBUTE_ALIGN(32);
    int fd, ret;

    bt_ds4_init();
    fd = os_open(BT_DS4_LIST_PATH, IOS_OPEN_READ);
    if (fd < 0)
        return;
    ret = os_read(fd, buf, sizeof(buf));
    os_close(fd);
    if (ret > 0)
        bt_ds4_load_list(buf, ret);
}

/* The console's paired controllers (SYSCONF's BT.DINF): the Wii U Pro
 * Controllers among them are ours, the others the software stack's */
static void read_bt_pro_list(const u8 *conf_buffer)
{
    int num, stack = 0;

    if (conf_get((u8 *)conf_buffer, "BT.DINF", &conf_pads, sizeof(conf_pads)) != sizeof(conf_pads))
        return;
    num = MIN2(conf_pads.num_registered, CONF_PAD_MAX_REGISTERED);
    for (int i = 0; i < num + CONF_PAD_MAX_ACTIVE + 1; i++) {
        const struct conf_pad_device *dev = i < num ? &conf_pads.registered[i]
                                            : i < num + CONF_PAD_MAX_ACTIVE
                                                ? &conf_pads.active[i - num]
                                                : &conf_pads.balance_board;
        static const u8 none[6];
        bdaddr_t bdaddr;
        bool pro = false;

        if (memcmp(&dev->bdaddr, none, 6) == 0)
            continue;
        /* (Stored most significant byte first) */
        baswap(&bdaddr, (bdaddr_t *)&dev->bdaddr);
        /* "Nintendo RVL-CNT-01-UC", as Nintendont tells them */
        for (int k = 0; k + 3 <= (int)sizeof(dev->name) && dev->name[k]; k++)
            pro |= dev->name[k] == '-' && dev->name[k + 1] == 'U' && dev->name[k + 2] == 'C';
        /* (The active ones have no names: a Wii U Pro Controller may be one
         * of them, and nothing here says so) */
        if (!dev->name[0])
            continue;
        if (pro && i < num)
            bt_ds4_add_pro(bdaddr.b);
        else if (!pro) {
            bt_ds4_add_stack_device(bdaddr.b);
            if (i < num && !fake_wiimote_mgr_is_fake(&bdaddr) &&
                memcmp(dev->name, "Nintendo RVL-CNT-01", 19) == 0)
                gamepad_lend(bdaddr.b);
            stack++;
        }
    }
    dbglog(DL_PRO, bt_ds4_num_pro(), 0, stack);
}

#ifdef FAKEMOTE_STATIC_HOOKS
/* The hook holds back the running IOS' number, which a program that started this IOS waits
 * for, until the IOS takes requests (wiiu-plugin/hook/hook.c, hold_version()). That's now:
 * the kernel has set the sign for it, which a program gives 0.4 seconds only. If it was
 * there from the start it's left from a request to the last IOS: then it's by the clock.
 * A thread of its own, which asks nothing of the other modules: without the number the
 * program waits forever, so nothing init() waits for may keep it back */
#define VERSION_STEP 2    /* ms */
#define VERSION_LATE 1000 /* ms: this console's IOSes need about 0.65 s in all */
#define VERSION_WORD ((volatile u32 *)0x3140)
static void tell_version(void)
{
    static u32 queue_data[1] ATTRIBUTE_ALIGN(32);
    const volatile u32 *registers = (const volatile u32 *)hook_record[2];
    bool stale = registers && registers[3] & 8; /* HW_IPC_ARMCTRL: Y2 */
    int queue = os_message_queue_create(queue_data, 1);
    int timer = queue < 0 ? -1 : os_create_timer(VERSION_STEP * 1000, VERSION_STEP * 1000, queue, 0x5EEA);
    u32 msg;

    for (int i = 0; timer >= 0 && i < VERSION_LATE / VERSION_STEP; i++) {
        if (registers && !stale && registers[3] & 8)
            break;
        if (os_message_queue_receive(queue, &msg, 0))
            break;
    }
    os_sync_before_read((void *)VERSION_WORD, 4);
    if (!*VERSION_WORD) {
        *VERSION_WORD = hook_record[4 + ((hook_record[1] - 1) & 7)];
        os_sync_after_write((void *)VERSION_WORD, 4);
    }
    if (timer >= 0)
        os_destroy_timer(timer);
}

__attribute__((target("arm"))) static int version_thread(void *arg)
{
    (void)arg;
    tell_version();
    return 0;
}

static void start_version_thread(void)
{
    static u32 stack[0x400 / 4] ATTRIBUTE_ALIGN(32);
    int id;

    if (hook_record[0] != 0x524C484B /* "RLHK" */)
        return;
    os_sync_before_read((void *)VERSION_WORD, 4);
    if (*VERSION_WORD)
        return; /* not held back */
    id = os_thread_create(version_thread, NULL, stack + sizeof(stack) / 4, sizeof(stack), 0x48,
                          1 /* gone when done */);
    if (id < 0 || os_thread_continue(id) < 0)
        tell_version();
}
#endif

static int init(void)
{
    u8 *conf_buffer = boot_buffer;
    int ret;

#ifndef FAKEMOTE_STATIC_HOOKS
    /* Print info */
    svc_write("$IOSVersion: FAKEMOTE:  " __DATE__ " " __TIME__
              " 64M " TOSTRING(FAKEMOTE_MAJOR) "." TOSTRING(FAKEMOTE_MINOR) "." TOSTRING(
                  FAKEMOTE_PATCH) "-" TOSTRING(FAKEMOTE_HASH) " $\n");
#endif

    /* Read SYSCONF */
    ret = read_conf(conf_buffer);
#ifdef FAKEMOTE_STATIC_HOOKS
    /* Loaded at boot of a stock IOS58, whose FS may refuse us until
     * Friivolution opens up the NAND, moments later: tried again for a while */
    for (int tries = 0; ret != CONF_SIZE && tries < 600; tries++) {
        sleep_us(50 * 1000);
        ret = read_conf(conf_buffer);
    }
#endif
    if (ret != CONF_SIZE)
        return IOS_EINVAL;
    patch_wiiu_conf();

    /* Read IR sensor bar position */
    u8 sensor_bar_position_top;
    ret =
        conf_get(conf_buffer, "BT.BAR", &sensor_bar_position_top, sizeof(sensor_bar_position_top));
    if (ret != sizeof(sensor_bar_position_top))
        return IOS_EINVAL;
    bm_set_sensor_bar_position_top(sensor_bar_position_top);

    /* Bluetooth DS4s paired with ds4pair */
    read_bt_ds4_list();

    dbglog_create_file();
#ifdef FAKEMOTE_STATIC_HOOKS
    dbglog(DL_VERSION, FAKEMOTE_VERSION, 1, 0);
#else
    dbglog(DL_VERSION, FAKEMOTE_VERSION, 0, 0);
#endif
    /* Wii U Pro Controllers the console is paired with */
    read_bt_pro_list(conf_buffer);

    /* Patch SYSCONF's BT.DINF */
    ret = patch_conf_bt_dinf(conf_buffer);
    if (ret < 0)
        return ret;

#ifdef FAKEMOTE_STATIC_HOOKS
    /* The hooks are in OH1 already (the WAD): they take over from here */
    static_ready = true;
    return 0;
#else
    /* System patchers */
    patcher patchers[] = {
        { Patch_OH1UsbModule, 0 },
    };

    /* Initialize plugin with patchers */
    ret = IOS_InitSystem(patchers, sizeof(patchers));
    LOG_DEBUG("IOS_InitSystem(): %d\n", ret);

    return ret;
#endif
}

int main(void)
{
#ifdef FAKEMOTE_STATIC_HOOKS
    start_version_thread();
#endif
    return init();
}

void NORETURN __assert_func(const char *file, int line, const char *func, const char *failedexpr)
{
    /* This thread is the stack's Bluetooth: it stops here. Say where, in the log */
    const char *base = file;
    for (const char *c = file; *c; c++)
        if (*c == '/')
            base = c + 1;
    dbglog(DL_ASSERT, 0, line, (u8)base[0] << 8 | (u8)(base[0] ? base[1] : 0));
    dbglog_save(true);
#ifndef FAKEMOTE_STATIC_HOOKS
    svc_write("assertion failed: ");
    svc_write(failedexpr);
    svc_write("\n");
#endif

    while (1)
        os_thread_yield();
}