#include "dbglog.h"
#include <string.h>

#include "fake_wiimote_mgr.h"
#include "hci.h"
#include "hci_state.h"
#include "injmessage.h"
#include "syscalls.h"
#include "utils.h"
#include "wiimote.h"

static fake_wiimote_t fake_wiimotes[MAX_FAKE_WIIMOTES];

/* The stack looks for discoverable devices (HOME menu "Reconnect", sync):
 * while it does, and for a while after (it inquires again and again), fake
 * Wiimotes are found rather than connecting by themselves, which the stack
 * ignores then. */
#define INQUIRY_QUIET (3 * 200)
static bool inquiry_active;
static u16 inquiry_quiet_ticks = INQUIRY_QUIET;
/* Fake Wiimotes reported in this inquiry (bit per fake Wiimote) */
static u8 inquiry_reported;

void fake_wiimote_mgr_inquiry(bool active)
{
    if (active == inquiry_active)
        return;
    dbglog(DL_INQUIRY, active, 0, 0);
    inquiry_active = active;
    inquiry_quiet_ticks = 0;
    inquiry_reported = 0;
}

/* Homebrew (libogc) and Nintendo's stack read the console's list of paired controllers
 * once, when they start: started before this module put the fake Wiimotes there, they
 * refuse them (libogc the connection; Nintendo's its HID channel, once connected).
 * A Wii U Pro Controller's own address is on the list, so its fake Wiimote is
 * offered with that one next, and with the fake one again if that's refused too.
 * (The controller's real connection is never shown to the stack: bt_ds4.c) */
#define REFUSED_UNKNOWN 0x0E /* libogc's reason; Nintendo's stack has others */
static bool use_own_address;

/* The stack refused this fake Wiimote as it is: the other address next time */
void fake_wiimote_mgr_not_wanted(const fake_wiimote_t *wiimote)
{
    bdaddr_t own;

    if (wiimote->input_device && !wiimote->host_initiated &&
        input_device_own_address(wiimote->input_device, &own))
        use_own_address = fake_wiimote_mgr_is_fake(&wiimote->bdaddr);
}

bool fake_wiimote_mgr_is_fake(const bdaddr_t *bdaddr)
{
    for (int i = 0; i < MAX_FAKE_WIIMOTES; i++)
        if (bacmp(bdaddr, &FAKE_WIIMOTE_BDADDR(i)) == 0)
            return true;
    return false;
}

static fake_wiimote_t *active_with(const bdaddr_t *bdaddr)
{
    for (int i = 0; i < MAX_FAKE_WIIMOTES; i++)
        if (fake_wiimotes[i].active && bacmp(bdaddr, &fake_wiimotes[i].bdaddr) == 0)
            return &fake_wiimotes[i];
    return NULL;
}

void fake_wiimote_mgr_claim(const bdaddr_t *bdaddr)
{
    fake_wiimote_t *wiimote = active_with(bdaddr);

    if (wiimote)
        fake_wiimote_disconnect(wiimote);
}

static bool in_sync_mode(void)
{
    return inquiry_active || inquiry_quiet_ticks < INQUIRY_QUIET;
}

void fake_wiimote_mgr_init(void)
{
    for (int i = 0; i < MAX_FAKE_WIIMOTES; i++)
        fake_wiimote_init(&fake_wiimotes[i], &FAKE_WIIMOTE_BDADDR(i));
}

static inline void fake_wiimote_mgr_send_event_number_of_completed_packets(void)
{
    u16 con_handles[MAX_FAKE_WIIMOTES];
    u16 compl_pkts[MAX_FAKE_WIIMOTES];
    u32 total = 0;
    u8 num_con_handles = 0;

    for (int i = 0; i < MAX_FAKE_WIIMOTES; i++) {
        if (fake_wiimote_is_connected(&fake_wiimotes[i])) {
            con_handles[num_con_handles] = fake_wiimotes[i].hci_con_handle;
            compl_pkts[num_con_handles] = fake_wiimotes[i].num_completed_acl_data_packets;
            /* Accumulate completed packets count */
            total += fake_wiimotes[i].num_completed_acl_data_packets;
            num_con_handles++;
        }
    }

    /* No completed packets, no event. Counts reset only once the event is on its way
     * (if not, the stack's buffers for them would be lost to it for good: the next tick
     * tries again) */
    if (total == 0 || inject_hci_event_num_compl_pkts(num_con_handles, con_handles, compl_pkts) != IOS_OK)
        return;
    for (int i = 0; i < MAX_FAKE_WIIMOTES; i++) {
        if (fake_wiimote_is_connected(&fake_wiimotes[i]))
            fake_wiimotes[i].num_completed_acl_data_packets = 0;
    }
}

static inline void fake_wiimote_mgr_check_assign_input_devices(void)
{
    input_device_t *input_device;

    bool sync = in_sync_mode();

    /* Find if there's a fake Wiimote without an input device assigned */
    for (int i = 0; i < MAX_FAKE_WIIMOTES; i++) {
        if (fake_wiimotes[i].active)
            continue;

        /* While the stack looks for devices, only the controllers asked to
         * be found (PS, or 1 + 2) get one, as a discoverable Wii Remote */
        if (hci_state_stands_aside())
            /* (RiftWii's driver for GameCube games has the other controllers itself. It takes
             * any Wii Remote that asks to connect, known to it or not) */
            input_device = hci_can_request_connection() ? input_device_get_gamepad() : NULL;
        else if (sync)
            input_device = input_device_get_discoverable();
        else if (hci_can_request_connection())
            input_device = input_device_get_unassigned();
        else
            input_device = NULL;
        if (input_device) {
            bdaddr_t own;
            bacpy(&fake_wiimotes[i].bdaddr, &FAKE_WIIMOTE_BDADDR(i));
            if (!sync && use_own_address && input_device_own_address(input_device, &own) &&
                !active_with(&own)) { /* (the GamePad may have borrowed it) */
                bacpy(&fake_wiimotes[i].bdaddr, &own);
                dbglog(DL_FAKE_OWN, i, own.b[1] << 8 | own.b[0], 0);
            }
            input_device_assign_wiimote(input_device, &fake_wiimotes[i]);
            dbglog(DL_FAKE_ASSIGN, i, sync, 0);
            fake_wiimote_init_state(&fake_wiimotes[i], input_device);
            if (sync)
                fake_wiimotes[i].baseband_state = BASEBAND_STATE_DISCOVERABLE;
            fake_wiimotes[i].active = true;
        }
    }
}

/* Answer the inquiry for a discoverable fake Wiimote: the one waiting
 * longest first, one each tick, each once an inquiry */
static void report_discoverable(void)
{
    fake_wiimote_t *found = NULL;
    int index = 0;

    for (int i = 0; i < MAX_FAKE_WIIMOTES; i++) {
        fake_wiimote_t *w = &fake_wiimotes[i];
        if (w->active && w->baseband_state == BASEBAND_STATE_DISCOVERABLE &&
            !(inquiry_reported & BIT(i)) && (!found || w->setup_ticks > found->setup_ticks)) {
            found = w;
            index = i;
        }
    }
    if (found &&
        inject_hci_event_inquiry_result(&found->bdaddr, WIIMOTE_HCI_CLASS_0, WIIMOTE_HCI_CLASS_1,
                                        WIIMOTE_HCI_CLASS_2) == IOS_OK) {
        inquiry_reported |= BIT(index);
        dbglog(DL_FAKE_FOUND, index, 0, 0);
    }
}

void fake_wiimote_mgr_tick_devices(void)
{
    if (!inquiry_active && inquiry_quiet_ticks < INQUIRY_QUIET)
        inquiry_quiet_ticks++;

    /* The stack stopped looking: discoverable fake Wiimotes connect by
     * themselves again (as soon as the manager assigns them) */
    if (!in_sync_mode()) {
        for (int i = 0; i < MAX_FAKE_WIIMOTES; i++) {
            if (fake_wiimotes[i].active &&
                fake_wiimotes[i].baseband_state == BASEBAND_STATE_DISCOVERABLE)
                fake_wiimote_disconnect(&fake_wiimotes[i]);
        }
    }

    fake_wiimote_mgr_check_assign_input_devices();
    if (inquiry_active)
        report_discoverable();

    for (int i = 0; i < MAX_FAKE_WIIMOTES; i++) {
        if (fake_wiimotes[i].active)
            fake_wiimote_tick(&fake_wiimotes[i]);
    }

    /* This event has to be sent periodically */
    fake_wiimote_mgr_send_event_number_of_completed_packets();
}

static inline bool does_bdaddr_belong_to_fake_wiimote(const bdaddr_t *bdaddr, int *index)
{
    /* Check if the bdaddr belongs to a fake wiimote */
    for (int i = 0; i < MAX_FAKE_WIIMOTES; i++) {
        /* (A controller's own address is the fake Wiimote's while it's in use only) */
        if (bacmp(bdaddr, fake_wiimotes[i].active ? &fake_wiimotes[i].bdaddr
                                                  : &FAKE_WIIMOTE_BDADDR(i)) == 0) {
            if (index)
                *index = i;
            return true;
        }
    }

    return false;
}

static inline fake_wiimote_t *get_fake_wiimote_for_hci_con_handle(u16 hci_con_handle)
{
    /* Check if the HCI connection handle belongs to a fake wiimote */
    for (int i = 0; i < MAX_FAKE_WIIMOTES; i++) {
        if (fake_wiimote_is_connected(&fake_wiimotes[i]) &&
            (fake_wiimotes[i].hci_con_handle == hci_con_handle))
            return &fake_wiimotes[i];
    }

    return NULL;
}

static inline bool does_hci_con_handle_belong_to_fake_wiimote(u16 hci_con_handle)
{
    return get_fake_wiimote_for_hci_con_handle(hci_con_handle) != NULL;
}

/* The fake Wiimote of this bdaddr, if it has a connection request the stack
 * hasn't answered. An answer that comes too late (after the request timed out,
 * the fake Wiimote perhaps given to another input device since) is not ours:
 * it goes to the controller, which has no such request and says so. */
static fake_wiimote_t *fake_wiimote_waiting_for_answer(const bdaddr_t *bdaddr)
{
    int i;

    if (!does_bdaddr_belong_to_fake_wiimote(bdaddr, &i))
        return NULL;
    if (!fake_wiimotes[i].active || fake_wiimotes[i].baseband_state != BASEBAND_STATE_INACTIVE) {
        dbglog(DL_FAKE_LATE_ANSWER, i, fake_wiimotes[i].baseband_state, 0);
        return NULL;
    }
    return &fake_wiimotes[i];
}

static bool fake_wiimote_mgr_handle_hci_cmd_accept_con(const bdaddr_t *bdaddr, u8 role)
{
    fake_wiimote_t *wiimote = fake_wiimote_waiting_for_answer(bdaddr);

    if (!wiimote)
        return false;
    fake_wiimote_handle_hci_cmd_accept_con(wiimote, role);
    return true;
}

static bool fake_wiimote_mgr_handle_hci_cmd_reject_con(const bdaddr_t *bdaddr, u8 reason)
{
    fake_wiimote_t *wiimote = fake_wiimote_waiting_for_answer(bdaddr);

    if (!wiimote)
        return false;

    /* Connection rejected to our fake wiimote. As a controller does: Command
     * Status, then a Connection Complete with the reason as its status */
    LOG_DEBUG("Connection to fake Wiimote %d rejected!\n", (int)(wiimote - fake_wiimotes));
    dbglog(DL_FAKE_REJECT, wiimote - fake_wiimotes, reason, 0);
    inject_hci_event_command_status(HCI_CMD_REJECT_CON);
    inject_hci_event_con_compl(bdaddr, 0, reason);
    if (reason == REFUSED_UNKNOWN)
        fake_wiimote_mgr_not_wanted(wiimote);
    /* (Still in BASEBAND_STATE_INACTIVE: no Disconnection Complete) */
    fake_wiimote_disconnect(wiimote);
    return true;
}

static bool fake_wiimote_mgr_handle_hci_cmd_disconnect(u16 hci_con_handle, u8 reason)
{
    int ret;
    fake_wiimote_t *wiimote;

    LOG_DEBUG("Handle HCI_CMD_DISCONNECT: con handle: 0x%x\n", hci_con_handle);

    wiimote = get_fake_wiimote_for_hci_con_handle(hci_con_handle);
    if (!wiimote)
        return false;

    ret = inject_hci_event_command_status(HCI_CMD_DISCONNECT);
    assert(ret == IOS_OK);

    /* Host wants disconnection to our fake wiimote. Disconnect */
    LOG_DEBUG("Host requested disconnection of fake Wiimote\n");
    dbglog(DL_FAKE_DROPPED, wiimote - fake_wiimotes, reason, wiimote->up_ticks);
    /* A real Wiimote turns off when the host disconnects it: so does a
     * Bluetooth controller (before a game is launched, say) */
    if (wiimote->acl_state == ACL_STATE_LINKING && !wiimote->host_initiated)
        /* (Before its channels were open: turned away. The controller stays on, and
         * tries the other address) */
        fake_wiimote_mgr_not_wanted(wiimote);
    else if (wiimote->input_device)
        input_device_host_disconnected(wiimote->input_device);
    fake_wiimote_disconnect(wiimote);

    return true;
}

bool fake_wiimote_mgr_handle_hci_cmd_from_host(const hci_cmd_hdr_t *hdr)
{
    void *payload = (void *)((u8 *)hdr + sizeof(hci_cmd_hdr_t));
    u16 opcode = le16toh(hdr->opcode);
    u16 con_handle;
    int ret;
    bool handled = false;

    switch (opcode) {
    case HCI_CMD_DISCONNECT: {
        hci_discon_cp *cp = payload;
        handled = fake_wiimote_mgr_handle_hci_cmd_disconnect(le16toh(cp->con_handle), cp->reason);
        break;
    }
    case HCI_CMD_ACCEPT_CON: {
        hci_accept_con_cp *cp = payload;
        handled = fake_wiimote_mgr_handle_hci_cmd_accept_con(&cp->bdaddr, cp->role);
        break;
    }
    case HCI_CMD_REJECT_CON: {
        hci_reject_con_cp *cp = payload;
        handled = fake_wiimote_mgr_handle_hci_cmd_reject_con(&cp->bdaddr, cp->reason);
        break;
    }
    case HCI_CMD_CREATE_CON: {
        hci_create_con_cp *cp = payload;
        int i;
        /* The stack connects to a fake Wiimote it found. One that isn't
         * discoverable goes to the controller, which can't find it. */
        if (does_bdaddr_belong_to_fake_wiimote(&cp->bdaddr, &i) && fake_wiimotes[i].active &&
            fake_wiimotes[i].baseband_state == BASEBAND_STATE_DISCOVERABLE) {
            fake_wiimote_handle_hci_cmd_create_con(&fake_wiimotes[i]);
            handled = true;
        }
        break;
    }
    case HCI_CMD_SWITCH_ROLE: {
        hci_switch_role_cp *cp = payload;
        int i;
        if (does_bdaddr_belong_to_fake_wiimote(&cp->bdaddr, &i) &&
            fake_wiimote_is_connected(&fake_wiimotes[i])) {
            inject_hci_event_command_status(HCI_CMD_SWITCH_ROLE);
            inject_hci_event_role_change(&cp->bdaddr, cp->role);
            handled = true;
        }
        break;
    }
    case HCI_CMD_SET_CON_ENCRYPTION: {
        hci_set_con_encryption_cp *cp = payload;
        con_handle = le16toh(cp->con_handle);
        if (does_hci_con_handle_belong_to_fake_wiimote(con_handle)) {
            inject_hci_event_command_status(HCI_CMD_SET_CON_ENCRYPTION);
            inject_hci_event_encryption_change(con_handle, cp->encryption_enable);
            handled = true;
        }
        break;
    }
    case HCI_CMD_CHANGE_CON_PACKET_TYPE: {
        hci_change_con_pkt_type_cp *cp = payload;
        con_handle = le16toh(cp->con_handle);
        if (does_hci_con_handle_belong_to_fake_wiimote(con_handle)) {
            u16 pkt_type = le16toh(cp->pkt_type);
            ret = inject_hci_event_command_status(HCI_CMD_CHANGE_CON_PACKET_TYPE);
            assert(ret == IOS_OK);
            ret = inject_hci_event_con_pkt_type_changed(con_handle, pkt_type);
            assert(ret == IOS_OK);
            handled = true;
        }
        break;
    }
    case HCI_CMD_AUTH_REQ: {
        hci_auth_req_cp *cp = payload;
        con_handle = le16toh(cp->con_handle);
        if (does_hci_con_handle_belong_to_fake_wiimote(con_handle)) {
            ret = inject_hci_event_command_status(HCI_CMD_AUTH_REQ);
            assert(ret == IOS_OK);
            ret = inject_hci_event_auth_compl(0, con_handle);
            assert(ret == IOS_OK);
            handled = true;
        }
        break;
    }
    case HCI_CMD_REMOTE_NAME_REQ: {
        hci_remote_name_req_cp *cp = payload;
        if (does_bdaddr_belong_to_fake_wiimote(&cp->bdaddr, NULL)) {
            /* A Wii Remote's name: the stack keeps only devices called so
             * when it looks for them */
            ret = inject_hci_event_command_status(HCI_CMD_REMOTE_NAME_REQ);
            assert(ret == IOS_OK);
            ret = inject_hci_event_remote_name_req_compl(0, &cp->bdaddr, "Nintendo RVL-CNT-01");
            assert(ret == IOS_OK);
            handled = true;
        }
        break;
    }
    case HCI_CMD_READ_REMOTE_FEATURES: {
        hci_read_remote_features_cp *cp = payload;
        con_handle = le16toh(cp->con_handle);
        if (does_hci_con_handle_belong_to_fake_wiimote(con_handle)) {
            ret = inject_hci_event_command_status(HCI_CMD_READ_REMOTE_FEATURES);
            assert(ret == IOS_OK);
            ret = inject_hci_event_read_remote_features_compl(con_handle, WIIMOTE_REMOTE_FEATURES);
            assert(ret == IOS_OK);
            handled = true;
        }
        break;
    }
    case HCI_CMD_READ_REMOTE_VER_INFO: {
        hci_read_remote_ver_info_cp *cp = payload;
        con_handle = le16toh(cp->con_handle);
        if (does_hci_con_handle_belong_to_fake_wiimote(con_handle)) {
            ret = inject_hci_event_command_status(HCI_CMD_READ_REMOTE_VER_INFO);
            assert(ret == IOS_OK);
            ret = inject_hci_event_read_remote_ver_info_compl(
                con_handle, WIIMOTE_LMP_VERSION, WIIMOTE_MANUFACTURER_ID, WIIMOTE_LMP_SUBVERSION);
            assert(ret == IOS_OK);
            handled = true;
        }
        break;
    }
    case HCI_CMD_READ_CLOCK_OFFSET: {
        hci_read_clock_offset_cp *cp = payload;
        con_handle = le16toh(cp->con_handle);
        if (does_hci_con_handle_belong_to_fake_wiimote(con_handle)) {
            ret = inject_hci_event_command_status(HCI_CMD_READ_CLOCK_OFFSET);
            assert(ret == IOS_OK);
            ret = inject_hci_event_read_clock_offset_compl(con_handle, 0x3818);
            assert(ret == IOS_OK);
            handled = true;
        }
        break;
    }
    case HCI_CMD_SNIFF_MODE: {
        hci_sniff_mode_cp *cp = payload;
        con_handle = le16toh(cp->con_handle);
        if (does_hci_con_handle_belong_to_fake_wiimote(con_handle)) {
            ret = inject_hci_event_command_status(HCI_CMD_SNIFF_MODE);
            assert(ret == IOS_OK);
            /* (The interval as it came, little-endian: it was sent byte-swapped) */
            ret = inject_hci_event_mode_change(con_handle, 0x02 /* sniff mode */,
                                               le16toh(cp->max_interval));
            assert(ret == IOS_OK);
            handled = true;
        }
        break;
    }
    case HCI_CMD_EXIT_SNIFF_MODE: {
        /* WPAD takes a Wiimote out of sniff mode before it streams to its
         * speaker, and retries until it's done: without this, the command went
         * to the controller (with no connection handle to translate), which
         * refused it, and no sound was ever streamed */
        hci_exit_sniff_mode_cp *cp = payload;
        con_handle = le16toh(cp->con_handle);
        if (does_hci_con_handle_belong_to_fake_wiimote(con_handle)) {
            ret = inject_hci_event_command_status(HCI_CMD_EXIT_SNIFF_MODE);
            assert(ret == IOS_OK);
            ret = inject_hci_event_mode_change(con_handle, 0x00 /* active mode */, 0);
            assert(ret == IOS_OK);
            handled = true;
        }
        break;
    }
    case HCI_CMD_RESET:
        fake_wiimote_mgr_inquiry(false);
        use_own_address = false; /* (another stack, perhaps) */
        for (int i = 0; i < MAX_FAKE_WIIMOTES; i++) {
            if (fake_wiimotes[i].active) {
                /* Unassign the currently assigned input device (if any) */
                if (fake_wiimotes[i].input_device)
                    input_device_release_wiimote(fake_wiimotes[i].input_device);
                fake_wiimotes[i].active = false;
            }
        }
        break;
    case HCI_CMD_READ_STORED_LINK_KEY: {
        hci_read_stored_link_key_cp *cp = payload;
        int own_i;
        if (hci_state_stands_aside())
            break;
        if (cp->read_all) {
            static bdaddr_t bdaddrs[MAX_FAKE_WIIMOTES];
            static u8 keys[MAX_FAKE_WIIMOTES][HCI_KEY_SIZE];

            for (int i = 0; i < MAX_FAKE_WIIMOTES; i++) {
                bacpy(&bdaddrs[i], &FAKE_WIIMOTE_BDADDR(i));
                /* We just return 0s as the link key for our Fake Wiimote */
                memset(keys[i], 0, sizeof(keys[i]));
            }

            inject_hci_event_return_link_keys(MAX_FAKE_WIIMOTES, bdaddrs, keys);
        } else {
            /* (For a controller's own address, the real one's key: the controller's to say) */
            if (does_bdaddr_belong_to_fake_wiimote(&cp->bdaddr, &own_i) &&
                bacmp(&cp->bdaddr, &FAKE_WIIMOTE_BDADDR(own_i)) == 0) {
                /* TODO: Return made-up link key for that particular bdaddr */
                assert(0);
                handled = true;
            }
        }
        break;
    }
    case HCI_CMD_HOST_NUM_COMPL_PKTS:
        /* TODO: Is this command ever sent actually? */
        break;
    /* Both answered as a controller does: Command Complete, the status and the handle.
     * (Write_Link_Policy_Settings had a Command Status, which a controller never sends
     * for it: the stack's command was never complete) */
    case HCI_CMD_WRITE_LINK_POLICY_SETTINGS:
    case HCI_CMD_WRITE_LINK_SUPERVISION_TIMEOUT: {
        hci_write_link_supervision_timeout_cp *cp = payload;
        con_handle = le16toh(cp->con_handle);
        if (does_hci_con_handle_belong_to_fake_wiimote(con_handle)) {
            hci_write_link_supervision_timeout_rp reply;
            reply.status = 0;
            reply.con_handle = cp->con_handle;
            ret = inject_hci_event_command_compl(opcode, &reply, sizeof(reply));
            assert(ret == IOS_OK);
            handled = true;
        }
        break;
    }
    }

    return handled;
}

bool fake_wiimote_mgr_handle_acl_data_out_request_from_host(u16 hci_con_handle,
                                                            const hci_acldata_hdr_t *acl)
{
    fake_wiimote_t *wiimote;

    wiimote = get_fake_wiimote_for_hci_con_handle(hci_con_handle);
    if (!wiimote)
        return false;

    fake_wiimote_handle_acl_data_out_request_from_host(wiimote, acl);

    return true;
}
