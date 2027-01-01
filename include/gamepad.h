#ifndef GAMEPAD_H
#define GAMEPAD_H

#include <stdbool.h>
#include <stdint.h>
#include "egc.h"
#include "types.h"

/* The Wii U GamePad (gamepad.c). In a Wii VC title, queue: where
 * its OH1 keeps its queue's number */

#ifdef FAKEMOTE_STATIC_HOOKS
/* In Nintendont, where all others are its own (main.c) */
bool gamepad_alone(void);
/* Each time OH1 asks for a message */
void gamepad_take(uintptr_t queue);
/* Every tick (5 ms) */
void gamepad_tick(uintptr_t queue);

/* Every tick in plain Wii mode, where this module reads it itself */
void gamepad_tick_wii(void);
/* (gamepad_bus.c) Every tick then: true when a new state is there, 9 bytes */
bool gamepad_bus_tick(u8 *state);
/* It asks (of main.c) to have gamepad_bus_called() called in so many us */
void gamepad_bus_call(u32 us);
void gamepad_bus_called(void);

/* A paired Wii Remote's address (HCI order), for the GamePad to borrow */
void gamepad_lend(const u8 *bdaddr);
/* This one connects itself: not lent any more, if it was */
void gamepad_claim(const u8 *bdaddr);
/* An address the title knows, if this is the GamePad and there is one */
bool gamepad_address(const egc_input_device_t *device, u8 *bdaddr);
/* Whether this is the GamePad */
bool gamepad_is(const egc_input_device_t *device);
/* The title hung up, if this is the GamePad: it comes back with its next press */
void gamepad_hung_up(const egc_input_device_t *device);
#else
/* (A cIOS is never a Wii VC title's) */
#ifdef TEST_ALONE /* (.tools/hosttest) */
bool gamepad_alone(void);
#else
static inline bool gamepad_alone(void) { return false; }
#endif
static inline void gamepad_lend(const u8 *bdaddr) { (void)bdaddr; }
static inline void gamepad_claim(const u8 *bdaddr) { (void)bdaddr; }
static inline bool gamepad_address(const egc_input_device_t *device, u8 *bdaddr)
{
    (void)device;
    (void)bdaddr;
    return false;
}
static inline bool gamepad_is(const egc_input_device_t *device)
{
    (void)device;
    return false;
}
static inline void gamepad_hung_up(const egc_input_device_t *device) { (void)device; }
#endif

#endif
