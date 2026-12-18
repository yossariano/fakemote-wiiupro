#!/usr/bin/env python3
"""Decode fakemote's diagnostic log (sd:/ds4wiibt.log, copied there by ds4pair).

Usage: tools/dbglog.py [path to ds4wiibt.log]
"""
import struct, sys

N = 96 # entries, older logs; newer ones: from the file's size
HCI_EVENTS = {0x03: "Connection_Complete", 0x04: "Connection_Request", 0x05: "Disconnection_Complete",
              0x06: "Authentication_Complete", 0x08: "Encryption_Change", 0x0E: "Command_Complete",
              0x0F: "Command_Status", 0x12: "Role_Change", 0x14: "Mode_Change", 0x15: "Return_Link_Keys",
              0x16: "PIN_Code_Request", 0x17: "Link_Key_Request", 0x18: "Link_Key_Notification",
              0x1B: "Max_Slots_Change", 0x1D: "Packet_Type_Changed", 0xFF: "Vendor"}
OPCODES = {0x0401: "Inquiry", 0x0402: "Inquiry_Cancel", 0x0405: "Create_Connection", 0x0406: "Disconnect",
           0x0409: "Accept_Connection", 0x040A: "Reject_Connection", 0x040B: "Link_Key_Reply",
           0x040C: "Link_Key_Negative_Reply", 0x040D: "PIN_Code_Reply", 0x040E: "PIN_Code_Negative_Reply",
           0x040F: "Change_Packet_Type", 0x0411: "Authentication_Requested", 0x0413: "Set_Encryption",
           0x0419: "Remote_Name_Request", 0x041B: "Read_Remote_Features", 0x041D: "Read_Remote_Version",
           0x041F: "Read_Clock_Offset", 0x0803: "Sniff_Mode", 0x0804: "Exit_Sniff_Mode",
           0x080D: "Write_Link_Policy", 0x0C01: "Set_Event_Mask", 0x0C03: "Reset", 0x0C05: "Set_Event_Filter",
           0x0C0D: "Read_Stored_Link_Key", 0x0C11: "Write_Stored_Link_Key", 0x0C12: "Delete_Stored_Link_Key",
           0x0C13: "Write_Local_Name", 0x0C16: "Write_Connection_Accept_Timeout", 0x0C18: "Write_Page_Timeout",
           0x0C1A: "Write_Scan_Enable", 0x0C24: "Write_Class_Of_Device", 0x0C37: "Write_Link_Supervision_Timeout",
           0x0C43: "Write_Inquiry_Scan_Type", 0x0C45: "Write_Inquiry_Mode", 0x0C47: "Write_Page_Scan_Type",
           0x1001: "Read_Local_Version", 0x1005: "Read_Buffer_Size", 0x1009: "Read_BD_ADDR",
           0xFC4F: "Vendor_FC4F"}

def op(o):
    return f"{OPCODES.get(o, 'opcode')} 0x{o:04X}"

def describe(code, a, b, c):
    if code == 1:
        how = {0: "fake Wiimote's (answered by fakemote)", 1: "HELD", 2: "to the dongle", 3: "held+down?"}[a & 3]
        return f"stack command  {op(b)}  [{how}]  params {c & 0xff:02x} {c >> 8:02x}"
    if code in (2, 3):
        who = "DS4's, swallowed" if code == 3 else "to the stack"
        name = HCI_EVENTS.get(a, "event")
        if a == 0x0E:
            return f"dongle event   {name} for {op(b)} status 0x{c:02X}  [{who}]"
        if a == 0x0F:
            return f"dongle event   {name} for {op(b)} status 0x{c:02X}  [{who}]"
        return f"dongle event   {name} 0x{a:02X}  bytes {b & 0xff:02x} {b >> 8:02x} {c & 0xff:02x} {c >> 8:02x}  [{who}]"
    if code == 4:
        return f"injected       {HCI_EVENTS.get(a, 'event')} 0x{a:02X} for the stack"
    if code == 5:
        if a == 1:
            return f"inject dropped the stack's queue is full: {b} bytes dropped (an app not reading)"
        return f"INJECT FAILED  out of memory ({b} bytes)"
    if code == 6:
        return f"page scan      Write_Scan_Enable {a} ({'page scan on' if a & 2 else 'page scan OFF'})"
    if code == 7:
        return f"DS4 command    {op(b)}"
    if code == 8:
        return f"DS4 up         slot {a} (HID channels open, input device added)"
    if code == 9:
        return f"DS4 down       slot {a} (had input device: {b}), connected {c} s" + (" (soon after connecting: log kept)" if c < 10 else "")
    if code == 10:
        return f"DS4 TIMEOUT    slot {a} HID setup"
    if code == 11:
        return f"input added    slot {a} ({ {1: 'USB', 2: 'Bluetooth'}.get(b, f'connection {b}') })"
    if code == 12:
        return f"input removed  slot {a} (had fake Wiimote: {b})"
    if code == 13:
        return f"fake assigned  fake Wiimote {a}" + (" (discoverable: the stack is looking for devices)" if b else "")
    if code == 14:
        return f"fake con req   fake Wiimote {a} offered to the stack"
    if code == 15:
        return f"fake accepted  fake Wiimote {a} (handle 0x{b:03X})"
    if code == 16:
        return f"fake REJECTED  fake Wiimote {a} (reason 0x{b:02X})"
    if code == 17:
        return f"fake disconn   fake Wiimote {a} (baseband state {b})"
    if code == 18:
        return f"fake up        fake Wiimote {a} (HID channels to the stack open)"
    if code == 19:
        return f"fake LEDs      fake Wiimote {a} LEDs 0x{b:X}"
    if code == 20:
        if b:
            return f"fake TIMEOUT   fake Wiimote {a}: discoverable, but the stack never connected to it"
        return f"fake TIMEOUT   fake Wiimote {a}: the stack never answered the connection request"
    if code == 21:
        if a == 1:
            return "log not saved  (a routine save: the log to keep waits for PairMyDS4)"
        return f"log saved      result {b}"
    if code == 22:
        return f"STALE link     handle 0x{b:03X} from before this IOS: disconnecting it"
    if code == 23:
        return f"reset held     until the DS4s are disconnected"
    if code == 24:
        why = "no description from EGC" if a else "no free slot"
        return f"INPUT NOT ADDED {why} ({ {1: 'USB', 2: 'Bluetooth'}.get(b, f'connection {b}') })"
    if code == 25:
        return f"DS4 REJECTED   slot {a}: no free input slot, disconnecting it"
    if code == 26:
        return f"USB DS4 idle   input slot {a} gave up its fake Wiimote (a Bluetooth DS4 is connected)"
    if code == 27:
        return f"fake TIMEOUT   fake Wiimote {a}: accepted, but the stack never opened its HID channels"
    if code == 28:
        return f"ACL dropped    stack's data for handle 0x{b:03X}, a connection that is gone"
    if code == 29:
        state = {0: "inactive", 1: "connection request not sent yet", 2: "connected", 3: "discoverable"}.get(b, b)
        return f"LATE ANSWER    to fake Wiimote {a} ({state}): passed to the dongle"
    if code == 30:
        return f"ACL held       data for handle 0x{b:03X} before its Connection Complete"
    if code == 31:
        return f"late reply     to our timed-out {op(b)}, swallowed"
    if code == 32:
        return f"ACL buffers    the controller has {b}, the stack told of them all; the DS4s use {c} at most"
    if code == 33:
        return f"inquiry        {'STARTED: the stack is looking for devices' if a else 'ended'}"
    if code == 34:
        return f"fake found     fake Wiimote {a} reported to the stack's inquiry"
    if code == 35:
        return f"fake host con  the stack connected to fake Wiimote {a} (handle 0x{b:03X})"
    if code == 36:
        psm = {1: "SDP", 0x11: "HID control", 0x13: "HID interrupt"}.get(b, f"PSM 0x{b:X}")
        res = {0: "accepted", 2: "PSM not supported", 4: "refused: already open"}.get(c, f"result {c}")
        return f"fake channel   the stack opened {psm} on fake Wiimote {a}: {res}"
    if code == 37:
        what = {2: "service search", 4: f"attributes from 0x{c:X}"}.get(b, f"PDU {b}")
        return f"fake SDP       fake Wiimote {a}: {what}"
    if code == 38:
        return f"page rejected  a connection request while the stack had page scan off"
    if code == 39:
        if a == 1:
            return f"ACL buffers    speaker on: ACL packets of {b} bytes, {c} buffers kept for the DS4s"
        return f"ACL size       the controller's ACL packets: {b} bytes, {c} of them"
    if code == 40:
        if b:
            return f"DS4 speaker    slot {a} ON"
        return f"DS4 speaker    slot {a} off ({c & 0xff} audio reports sent, {c >> 8} silent ones skipped)"
    if code == 41:
        why = {0: "sent", 1: "NOT SENT: ACL packets too small", 2: "SEND FAILED",
               3: "NOT SENT: the link has no multi-slot packets, or is in sniff mode"}.get(c, f"result {c}")
        return f"DS4 audio      slot {a}: first report at {b} Hz: {why}"
    if code == 42:
        fmt = {0x00: "ADPCM", 0x40: "PCM"}.get(c >> 8, f"format 0x{c >> 8:02X}")
        return (f"fake speaker   fake Wiimote {a}: {'enabled' if b & 1 else 'disabled'}"
                f"{', muted' if b & 2 else ''} ({fmt}, volume 0x{c & 0xff:02X})")
    if code == 43:
        if b == 0x400:
            return f"audio resumed  slot {a}: its packets complete again, after {c * 5} ms stalled"
        if b == 0:
            return (f"AUDIO TOO SLOW slot {a}: reports keep completing late ({c * 5} ms):"
                    f" no more audio on this connection")
        part = ", the report not all sent" if b & 0x200 else ""
        return (f"AUDIO STUCK    slot {a}: its packets never completed ({b & 0xff} in flight{part},"
                f" {c} free messages): audio stopped until they complete")
    if code == 44:
        what, status = b & 0xff, b >> 8
        st = f" FAILED 0x{status:02X}" if status else ""
        if what == 1:
            return f"DS4 link       slot {a}: packet types 0x{c:04X}{st}"
        if what == 2:
            return f"DS4 link       slot {a}: max slots {c}"
        if what == 5:
            return f"DS4 reports    slot {a}: SHORT input reports after full ones (no touchpad, no motion): full ones asked for again"
        if what == 6:
            return f"DS4 audio      slot {a}: audio format changed (v40-v45 tests): 0x{c:04X}"
        if what == 4:
            lat = "over 65 ms" if c == 0xFFFF else f"{c} us"
            return f"DS4 link       slot {a}: QoS set up{st}, latency {lat}"
        mode = {0: "active", 1: "hold", 2: "SNIFF", 3: "park"}.get(c >> 12, c >> 12)
        return f"DS4 link       slot {a}: {mode} mode, interval {(c & 0xfff) * 0.625:.1f} ms{st}"
    if code in (50, 51):
        if code == 51:
            return (f"DS4 audio      slot {a}: averages over that second: {b / 10:.1f} free messages,"
                    f" {c / 10:.1f} ACL packets in flight")
        slot, kept, cfg = a >> 7, (a >> 6) & 1, a & 0x3f
        poll, frag = cfgs[cfg] if cfg < len(cfgs) else ("?", "?")
        name = f"setting {cfg} (up to {poll} in the controller, ACL packets of {frag} bytes)"
        if c == 0xFFFF:
            return f"DS4 audio      slot {slot}: trials done: KEEPING {name}, {b} bytes/s"
        return (f"DS4 audio      slot {slot}: 1 s: {b} bytes/s completed, link-bound {c >> 8}%"
                f" of it, {(c & 0xff) * 4} input reports; {name}{' (kept)' if kept else ''}")
    if code == 49:
        return f"DS4 audio      slot {a}: samples arrive at {b} Hz (the rate register says {c} Hz)"
    if code == 48:
        return f"DS4 audio      slot {a}: {b} samples lost (link too slow), longest wait for a packet {c * 5} ms"
    if code == 47:
        return f"DS4 audio      slot {a}: first report completed, {b * 5} ms after it was started"
    if code == 52:
        sig = {1: "COMMAND REJECT", 2: "Connection_Request", 3: "Connection_Response",
               4: "Configure_Request", 5: "Configure_Response", 6: "Disconnection_Request",
               7: "Disconnection_Response", 8: "Echo_Request", 9: "Echo_Response",
               10: "Information_Request", 11: "Information_Response"}.get(b >> 8, f"code 0x{b >> 8:02X}")
        way = "stack ->" if a & 0x80 else "-> stack"
        par = "OVERRUNS ITS FRAME" if c == 0xFFFF else f"first parameter 0x{c:04X}"
        return f"L2CAP signal   {way} handle 0x{a & 0x7F:03X}: {sig}, ident {b & 0xFF}, {par}"
    if code == 53:
        return f"TOO BIG        {b} bytes for the stack's read of {c}: cut"
    if code == 55:
        if a == 0xFE:
            return "title          none, on Nintendont's IOS: GameCube games (Classic Controller)"
        if a == 0xFF:
            return f"title          ES didn't say which title runs (error {b - 0x10000 if b & 0x8000 else b})"
        name = bytes([b >> 8, b & 0xFF, c >> 8, c & 0xFF]).decode("ascii", "replace")
        return f"title          the title running is 0001{a:04X}-{name}"
    if code == 59:
        if (b & 0xFF) == 8:
            which = {0x3: "sideways Wii Remote", 0xC: "Classic Controller", 0x6: "Nunchuk, pointer springs back", 0x9: "Nunchuk, pointer stays"}.get(a, f"LEDs 0x{a:x}")
            return f"Pro Controller layout chosen: {which} (buttons down: 0x{c:04x})"
        what = b & 0xFF
        if what == 0:
            return f"Pro Controller {a} Wii U Pro Controller(s) in the console's paired list, {c} other device(s)"
        if what == 1:
            return f"Pro Controller connection request from an unlisted peripheral (class 0x{c:04X}): taken on trial"
        if what == 2:
            return f"Pro Controller {a}: first input report (button bytes 0x{c:04X})"
        if what == 3:
            ok = "a Wii U Pro Controller" if c == 0xA420 and not (b >> 8) & 15 else "NOT a Wii U Pro Controller"
            return f"Pro Controller {a}: extension ID read (status 0x{b >> 8:02X}, ID bytes 0x{c:04X}): {ok}"
        if what == 4:
            return f"Pro Controller {a}: not one after {c * 5} ms: disconnected, the stack's next time"
        if what == 5:
            return "Pro Controller asked for a LINK KEY: refused"
        if what == 6:
            return "Pro Controller asked for a PIN: refused"
        if what == 7:
            return f"Pro Controller {a}: didn't open its HID channels, opened by fakemote"
    if code == 60:
        v = b << 16 | c
        if a < 2:
            where = (0x138B2964, 0x138B2564)[a]
            return f"GamePad probe  at 0x{where:08X}: 0x{v:08X}" + ("  <- the pointer to its state" if v == 0x138BB004 else "")
        return f"GamePad probe  state bytes {4 * (a - 2):2}..{4 * (a - 2) + 3}: {v:08x}"
    if code == 58:
        return f"fakemote v{a} started" + (" (Friivolution's build: hooks patched into the IOS)" if b == 1 else "")
    if code == 57:
        return f"ASSERT FAILED  line {b} of {chr(c >> 8)}{chr(c & 0xFF)}*.c: Bluetooth stops here"
    if code == 56:
        full = f"; {b} fake Wiimote(s) LEFT OUT: the list is full of real controllers" if b else ""
        return f"pairings       {a} controllers paired with the Wii{', updated' if c else ''}{full}"
    if code == 54:
        if a == 3:
            return (f"stack ACL      1 s: {b >> 8} packets to its own devices, {b & 0xff} of them held back first"
                    f" (the controller full), {c & 0xff} completed by the dongle; at most {c >> 12} in the"
                    f" controller, {(c >> 8) & 15} held back at the end")
        if a == 1:
            return "libogc stack   homebrew's stack names the controller \"\""
        return "stack          names the controller: Nintendo's"
    if code == 46:
        return f"  ...          {b} repeats of the events above (not logged)"
    if code == 45:
        return f"NO CONNECTION  stack command {op(b)} for handle 0x{c:03X}: refused (Unknown Connection ID)"
    return f"code {code} a={a} b=0x{b:04X} c=0x{c:04X}"

# bt_ds4.c's audio_cfgs[]: (ACL packets in the controller at most, ACL packet bytes)
cfgs = [(5, 83), (7, 83), (6, 83), (4, 83), (7, 117)]

data = open(sys.argv[1] if len(sys.argv) > 1 else "/Volumes/WII/ds4wiibt.log", "rb").read()
magic, nxt, now, saves = struct.unpack(">4sIII", data[:16])
N = (len(data) - 32) // 8
assert magic == b"DS4L", magic
kept = " (marked to keep: a combo save, a sound or a crash)" if saves & 0x80000000 else ""
print(f"{nxt} events logged, saved {saves & 0x7FFFFFFF} time(s), at {now * 5 / 1000:.2f} s{kept}")
# Facts kept in the header (DLN_* in dbglog.h); zero in logs from before them
notes = struct.unpack(">8H", data[16:32])
if notes[0]:
    print(f"timer ticks in a second of the dongle's clock (test tone): {notes[0]} to {notes[1]} (200 if on time)")
if any(notes[2:8]):
    for i, (poll, frag) in enumerate(cfgs):
        sc = f"{notes[2 + i]} bytes/s" if notes[2 + i] else "not tried"
        print(f"  audio setting {i} (up to {poll} in the controller, ACL packets of {frag} bytes): {sc}")
    print(f"  kept: setting {notes[7] & 0xFF}" if notes[7] else "  trials not finished")
first = max(0, nxt - N)
# Times are 16-bit, in 20 ms units: they wrap every 21.8 minutes. Count back
# from when the log was saved (now, 32-bit, 5 ms ticks).
now_t = now // 4
for k in range(first, nxt):
    t, code, a, b, c = struct.unpack(">HBBHH", data[32 + (k % N) * 8: 32 + (k % N) * 8 + 8])
    t = now_t - ((now_t - t) & 0xFFFF)
    print(f"{t * 0.02:9.2f} s  {describe(code, a, b, c)}")
