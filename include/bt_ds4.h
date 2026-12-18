#ifndef BT_DS4_H
#define BT_DS4_H

/*
 * DualShock 4 controllers connected over Bluetooth.
 *
 * A DS4 paired with ds4pair (which sets its host address to the Wii's, gives it
 * an all-zero link key and lists it in /shared2/sys/ds4wiibt.dat) connects to
 * the Wii's own Bluetooth dongle when its PS button is pressed. fakemote hides
 * that connection from the software Bluetooth stack (the game, the System Menu
 * or homebrew): it accepts the connection, opens the HID channels and reads the
 * controller itself, and hands it to the fake Wiimote layer as an EGC input
 * device, exactly like a DS4 connected over USB.
 *
 * Everything here runs in the OH1 thread (the hooks in main.c and its periodic
 * timer), so no locking is needed.
 */

#include "egc.h"
#include "types.h"

/* How many listed controllers are read from ds4wiibt.dat */
#define BT_DS4_MAX_LISTED 16
/* How many can be connected at once (input_device.c has a slot for each, as
 * well as for the USB devices). A connection beyond that is rejected. */
#define BT_DS4_MAX_CONNECTIONS 2

#define BT_DS4_LIST_PATH "/shared2/sys/ds4wiibt.dat"

/*
 * Wii U Pro Controllers.
 *
 * One speaks a Wii Remote's protocol, but games don't know its kind and ignore
 * it. It connects as a Wii Remote does (it pages the console when a button is
 * pressed, then opens the HID channels itself), and is handled here like a DS4:
 * its connection is hidden from the software stack and it drives a fake
 * Wiimote. Those the console is paired with are in SYSCONF's BT.DINF with a
 * name ending in "-UC" (bt_ds4_add_pro()). One paired on the Wii U side only
 * isn't: a connection request from a peripheral that neither list knows
 * (bt_ds4_add_stack_device(): the stack's own) is taken on trial, and kept if
 * the device says it's a Wii U Pro Controller (its extension ID).
 */
#define BT_PRO_MAX_LISTED 8
#define BT_STACK_MAX_DEVS 20
/* After bt_ds4_init(). bdaddr: 6 bytes in HCI order (least significant first).
 * False if it wasn't added (the list is full, or has it) */
bool bt_ds4_add_pro(const u8 *bdaddr);
void bt_ds4_add_stack_device(const u8 *bdaddr);
/* How many paired Wii U Pro Controllers were added */
int bt_ds4_num_pro(void);
/* Whether Wii U Pro Controllers are taken at all (they are unless turned off) */
void bt_ds4_pro_enable(bool on);
/* Whether any controller of ours can connect: page scan is then kept on */
bool bt_ds4_wanted(void);

/* Reset all state, forget the list */
/* Start the audio settings' trials again (bt_ds4.c's audio_cfgs[]): for the
 * host tests; on the console the next IOS load does */
void bt_ds4_audio_trials_reset(void);
void bt_ds4_init(void);
/* Parse ds4wiibt.dat: [u32 BE count][6-byte MAC, MSB first]..., or a bare 6-byte MAC.
 * Returns the number of listed controllers, or < 0 if the data is not valid. */
int bt_ds4_load_list(const u8 *data, u32 size);
int bt_ds4_num_listed(void);

/* The software stack reset the controller (HCI_Reset): every connection is gone */
void bt_ds4_reset(void);

/* An HCI event from the controller, before the software stack sees it.
 * Returns the new length of the event: 0 if it must not be delivered at all
 * (it belonged to a DS4), otherwise len, or less if entries were removed. */
int bt_ds4_filter_hci_event(u8 *event, int len);

/* An ACL data packet from the controller. Returns true if it belonged to a DS4
 * and must not be delivered to the software stack. */
bool bt_ds4_filter_acl_in(const u8 *acl, int len);

/* The controller has num_acl_pkts ACL buffers of max_acl_size bytes
 * (Read_Buffer_Size), the stack told of them all. Returns the most our packets
 * use (0 if no DS4 is listed). */
int bt_ds4_reserve_acl_buffers(int num_acl_pkts, int max_acl_size);
/* The stack's packets to its own devices (handle: the controller's) share the
 * controller's buffers with ours. Whether one more fits now: if not, the platform
 * holds it back (bt_ds4_stack_acl_waiting(): how many it holds) and sends it on
 * later, in order, telling bt_ds4_stack_acl_sent() as each goes */
bool bt_ds4_stack_acl_room(void);
void bt_ds4_stack_acl_sent(u16 handle);
void bt_ds4_stack_acl_waiting(int n);
/* Forget what's in the controller (a reset; held back too long) */
void bt_ds4_stack_acl_forget(void);
/* A link of the stack's disconnected (handle: the controller's) */
void bt_ds4_stack_link_gone(u16 handle);
/* The log saved (and kept) once there's been no sound for a while */
void bt_ds4_request_save(void);

/* True while one of our own HCI commands is in flight: the software stack's next
 * command must be held back until bt_ds4_platform_release_held_commands() */
bool bt_ds4_hci_command_busy(void);
/* The software stack sent an HCI command to the controller */
void bt_ds4_note_host_hci_command(u16 opcode);

/* Periodic tick, 200 Hz */
void bt_ds4_tick(void);

/* The software stack wants to reset the controller (as libogc does before a
 * game is launched). A reset doesn't tell the DS4s, which would stay connected
 * across the IOS reload with nobody knowing them: disconnect them first, so
 * they turn off as Wiimotes do. True while the reset must be held. */
bool bt_ds4_hold_reset(void);
/* ACL data on a connection nobody in this IOS knows (one that survived an IOS
 * reload): disconnect it. True: swallow the data. */
bool bt_ds4_filter_stale_acl(u16 handle);
/* Whether a connection is one bt_ds4_filter_stale_acl() is disconnecting */
bool bt_ds4_is_stale_handle(u16 handle);
/* The software stack disconnected the fake Wiimote this DS4 drives: disconnect
 * the DS4 too, so it turns off as a Wiimote would */
void bt_ds4_disconnect_device(egc_input_device_t *device);
/* For input_device.c: resume a suspended Bluetooth DS4 */
int bt_ds4_resume(egc_input_device_t *device);
/* For input_device.c: the fake Wiimote's speaker is on (and not muted) or off */
void bt_ds4_speaker_enable(egc_input_device_t *device, bool on);
/* For input_device.c: the speaker's next samples, at rate Hz, for the DS4's
 * speaker (as 32 kHz SBC audio) */
void bt_ds4_speaker_data(egc_input_device_t *device, const s16 *samples, int n, u32 rate);

/* Provided by main.c (or the host test) */
int bt_ds4_platform_send_hci_command(const void *data, u16 len);
int bt_ds4_platform_send_acl(const void *data, u16 len);
/* How many more HCI commands or ACL packets can be sent before one completes */
int bt_ds4_platform_free_msgs(void);
void bt_ds4_platform_release_held_commands(void);
/* Whether the software stack has page scan on (it may be kept on for us) */
bool bt_ds4_platform_host_page_scan(void);
/* A software stack's HCI Reset: drop what was queued for the stack before it */
void bt_ds4_platform_flush_stack_queues(void);
/* The stack's packets held back for the handle's link (0xFFFF: all) thrown away, as sent */
void bt_ds4_platform_drop_held_acl(u16 handle);

#endif
