#ifndef HCI_STATE_H
#define HCI_STATE_H

#include <stdbool.h>

/* The stack running knows the Pro Controller itself: nothing of ours in it but the GamePad */
bool hci_state_stands_aside(void);
void hci_state_reset(void);

/* Used by fake Wiimote manager */
u16 hci_con_handle_virt_alloc(void);
bool hci_can_request_connection(void);

/* Used by the main request-handling loop */

/* *hold is set if the command must wait (see bt_ds4_hci_command_busy()) */
void hci_state_handle_hci_cmd_from_host(void *data, u32 length, bool *fwd_to_usb, bool *hold);
void hci_state_handle_hci_event_from_controller(void *data, u32 length);
void hci_state_handle_acl_data_in_response_from_controller(void *data, u32 length);
void hci_state_handle_acl_data_out_request_from_host(void *data, u32 length, bool *fwd_to_usb);

/* Whether a physical connection handle is one the software stack knows */
bool hci_state_knows_phys_handle(u16 phys);

#endif
