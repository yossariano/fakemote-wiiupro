#ifndef INPUT_DEVICE_H
#define INPUT_DEVICE_H

#include <stdbool.h>

#include "bluetooth.h"
#include "types.h"

typedef struct fake_wiimote_t fake_wiimote_t;
typedef struct input_device_t input_device_t;
typedef struct egc_input_device_t egc_input_device_t;

typedef struct input_device_ops_t {
    int (*resume)(void *usrdata, fake_wiimote_t *wiimote);
    int (*suspend)(void *usrdata);
    int (*set_leds)(void *usrdata, int leds);
    int (*set_rumble)(void *usrdata, bool rumble_on);
    bool (*report_input)(void *usrdata);
} input_device_ops_t;

void input_devices_init(void);

/* The title the PPC runs (from ES; main.c), 0 if unknown */
u64 current_title_id(void);

/* Nintendont boots slot 200's IOS (fakemote's Friivolution build) with this
 * revision (Nintendont's common/include/IOSBase.h); current_title_id() then
 * says NINTENDONT_TITLE, which starts with a Classic Controller */
#define NINTENDONT_IOS_REVISION 0x4E44
#define NINTENDONT_TITLE        0x000100004E494E54ULL /* "NINT" */
void input_devices_tick(void);

/** Used by input devices **/

void input_device_handle_added(egc_input_device_t *device, void *userdata);
/* The same, for bt_ds4.c: false if there is no room for it (or no description) */
bool input_device_add(egc_input_device_t *device);
void input_device_handle_removed(egc_input_device_t *device, void *userdata);
void input_device_handle_updated(egc_input_device_t *device, void *userdata);

/** Used by fake Wiimotes and fake Wiimote manager **/

input_device_t *input_device_get_unassigned(void);
/* The same, but the GamePad only */
input_device_t *input_device_get_gamepad(void);
/* One without a fake Wiimote that asked to be found (PS, or 1 + 2), or NULL */
input_device_t *input_device_get_discoverable(void);
/* A Wii U Pro Controller on the console's list of paired controllers: its own
 * address. False for any other */
bool input_device_own_address(const input_device_t *input_device, bdaddr_t *bdaddr);

void input_device_assign_wiimote(input_device_t *input_device, fake_wiimote_t *wiimote);
void input_device_release_wiimote(input_device_t *input_device);

/* The software stack disconnected the fake Wiimote of this input device */
void input_device_host_disconnected(input_device_t *input_device);
int input_device_resume(input_device_t *input_device);
int input_device_suspend(input_device_t *input_device);
int input_device_set_leds(input_device_t *input_device, int leds);
int input_device_set_rumble(input_device_t *input_device, bool rumble_on);
/* The fake Wiimote's speaker, for the controllers that have one (the Bluetooth
 * DS4): on or off, and its samples at rate Hz */
void input_device_set_speaker(input_device_t *input_device, bool on);
void input_device_speaker_data(input_device_t *input_device, const s16 *samples, int n, u32 rate);
bool input_device_report_input(input_device_t *input_device);

#endif
