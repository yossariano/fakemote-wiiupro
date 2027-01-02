/* ProMote as an Aroma plugin: brings the Wii U Pro Controller module into every IOS
 * Wii mode starts, with nothing installed in Wii mode.
 *
 * At the console's start it reads the two programs that start Wii mode (c2w.img: one for
 * plain Wii mode, one for Wii VC titles) from the console, puts the hook and the module
 * into copies of them on the system's RAM disk (c2w_patch.c, ../hook), and makes the
 * system use those copies (mcp_switch.h). It writes nothing to the console's storage; all
 * of it is gone at the next restart. */
#include "c2w_patch.h"
#include "message.h"
#include "start_screen.h"
#include "slot_menu.h"
#include "slot_scan.h"
#include <coreinit/dynload.h>
#include <coreinit/filesystem_fsa.h>
#include <coreinit/mcp.h>
#include <coreinit/time.h>
#include <coreinit/title.h>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <malloc.h>
#include <mocha/mocha.h>
#include <mocha/otp.h>
#include <wups.h>
#include <wups/config/WUPSConfigItemBoolean.h>
#include <wups/config/WUPSConfigItemMultipleValues.h>
#include <wups/config/WUPSConfigItemStub.h>
#include <wups/config_api.h>
#include <wups/storage.h>

WUPS_PLUGIN_NAME("ProMote");
WUPS_PLUGIN_DESCRIPTION("Wii U Pro Controller and GamePad in Wii mode");
WUPS_PLUGIN_VERSION("v0.7");
WUPS_PLUGIN_AUTHOR("yossariano, on fakemote by xerpi");
WUPS_PLUGIN_LICENSE("GPLv2");
WUPS_USE_WUT_DEVOPTAB();
WUPS_USE_STORAGE("promote");

/* Written if something didn't work, or if the file is there already (make an empty
 * one to see what happens) */
#define LOG_PATH "fs:/vol/external01/wiiu/promote.log"

/* All three mounted for this plugin alone, by device, at places of its own. (FSA's
 * rule: /vol/storage_... and /vol/sys/... are for global mounts only) */
#define RAM_DEV    "/dev/ramdisk01" /* the system's RAM disk, made anew at each start */
#define RAM_MOUNT  "/vol/promote_ram"
#define SLC_DEV    "/dev/slc01" /* the Wii U's system storage: only read */
#define SLC_MOUNT  "/vol/promote_slc"
#define CMPT_DEV   "/dev/slccmpt01" /* Wii mode's: only read */
#define CMPT_MOUNT "/vol/promote_cmpt"
/* By C2W_WII, C2W_WII_VC. (MCP's /vol/system_ram is the RAM disk's folder "sys") */
static const char *const stock_path[2] = { SLC_MOUNT "/sys/title/00050010/10004000/code/c2w.img",
                                           SLC_MOUNT "/sys/title/00050010/10004001/code/c2w.img" };
static const char *const ram_path[2] = { RAM_MOUNT "/sys/c2w.img", RAM_MOUNT "/sys/c2v.img" };
#define ROOM       0x100000 /* free on the RAM disk, at least */

static char log_text[3000];
static size_t log_len;

static void note(const char *fmt, ...)
{
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(log_text + log_len, sizeof(log_text) - log_len - 1, fmt, ap);
    va_end(ap);
    if (n > 0) {
        log_len += n;
        if (log_len > sizeof(log_text) - 2)
            log_len = sizeof(log_text) - 2;
        log_text[log_len++] = '\n';
        if (log_len > sizeof(log_text) - 2)
            log_len = sizeof(log_text) - 2; /* (full: the last lines are lost) */
        log_text[log_len] = 0;
    }
}

static void write_log(bool failed)
{
    FILE *f = fopen(LOG_PATH, "r");

    if (f)
        fclose(f);
    if ((f || failed) && (f = fopen(LOG_PATH, "w"))) {
        fwrite(log_text, 1, log_len, f);
        fclose(f);
    }
}

#include "mcp_switch.h"

/* The settings, kept on the SD card */
#define KEY_ENABLED    "enabled"
#define KEY_NINTENDONT_WAS "leave_nintendont" /* (up to v0.5: on or off) */
#define KEY_NINTENDONT "nintendont"
#define KEY_WII_VC     "wii_vc"
#define KEY_TOLD       "told_older" /* the slots the message was about (told_older()) */
static bool enabled = true, in_wii_vc = true;
/* What ProMote does in Nintendont, which knows the Pro Controller itself (../hook/hook.c). As stored */
enum { NIN_ALL, NIN_NOTHING, NIN_GAMEPAD };
static int32_t in_nintendont = NIN_GAMEPAD;
static bool settings_changed, file_settings_changed;

static bool file_ready[2];      /* our files are on the RAM disk, whole */
static const char *problem[2];  /* why not, for the settings menu */
static uint32_t own_slots[8];   /* those with a ProMote of their own */
static bool slots_known;
static uint32_t older[8];       /* those seen to: not the ones that couldn't be read */

/* A file, whole or its first `most` bytes. NULL: *size 0 if it isn't there, else 1 */
static uint8_t *read_file(FSAClientHandle fsa, const char *path, size_t most, size_t *size)
{
    FSAFileHandle f;
    FSAStat st;
    uint8_t *buf = nullptr;
    FSError r = FSAOpenFileEx(fsa, path, "r", (FSMode)0, FS_OPEN_FLAG_NONE, 0, &f);

    *size = r == FS_ERROR_NOT_FOUND ? 0 : 1;
    if (r != FS_ERROR_OK) {
        note("  %s: not opened (%d)", path, (int)r);
        return nullptr;
    }
    r = FSAGetStatFile(fsa, f, &st);
    if (r == FS_ERROR_OK && st.size && (most || st.size <= 0x100000)) {
        const size_t n = most && st.size > most ? most : st.size;

        buf = (uint8_t *)memalign(0x40, (n + 0x3f) & ~0x3f);
        if (buf && (r = FSAReadFile(fsa, buf, 1, n, f, 0)) != (FSError)n) {
            free(buf);
            buf = nullptr;
        }
        if (buf)
            *size = n;
    }
    if (!buf)
        note("  %s: not read (%d)", path, (int)r);
    FSACloseFile(fsa, f);
    return buf;
}

static uint8_t *read_slot_file(void *fsa, const char *path, size_t most, size_t *size)
{
    char whole[128];

    snprintf(whole, sizeof(whole), CMPT_MOUNT "%s", path);
    return read_file(*(FSAClientHandle *)fsa, whole, most, size);
}

/* Two ProMotes in one IOS would overwrite each other: which slots have one? Not known
 * for sure: that slot is left alone too, as if it had */
static void find_own_slots(FSAClientHandle fsa)
{
    const OSTime start = OSGetTime();
    FSADirectoryHandle dir;
    FSADirectoryEntry entry;
    FSError r;

    memset(own_slots, 0, sizeof(own_slots));
    memset(older, 0, sizeof(older));
    slots_known = false;
    r = FSAMount(fsa, CMPT_DEV, CMPT_MOUNT, FSA_MOUNT_FLAG_LOCAL_MOUNT, nullptr, 0);
    note("  " CMPT_DEV ": mount %d", (int)r);
    if (r == FS_ERROR_OK) {
        r = FSAOpenDir(fsa, CMPT_MOUNT "/title/00000001", &dir);
        if (r == FS_ERROR_OK) {
            while ((r = FSAReadDir(fsa, dir, &entry)) == FS_ERROR_OK) {
                char *end;
                const unsigned long slot = strtoul(entry.name, &end, 16);

                if (end != entry.name + 8 || *end || slot < 3 || slot > 255)
                    continue;
                const int own = slot_has_own((int)slot, read_slot_file, &fsa);
                if (own)
                    own_slots[slot >> 5] |= 1u << (slot & 31);
                if (own > 0)
                    older[slot >> 5] |= 1u << (slot & 31);
                if (own)
                    note("  slot %u: %s", (unsigned)slot, own > 0 ? "has its own" : "NOT READ");
            }
            slots_known = r == FS_ERROR_END_OF_DIR;
            FSACloseDir(fsa, dir);
        }
        note("  slots looked through: %d; unmount %d", (int)r,
             (int)FSAUnmount(fsa, CMPT_MOUNT, FSA_UNMOUNT_FLAG_NONE));
    }
    if (!slots_known) /* Where cIOSes are put: none of those */
        for (int slot = 200; slot < 256; slot++)
            own_slots[slot >> 5] |= 1u << (slot & 31);
    note("  took %u ms", (unsigned)OSTicksToMilliseconds(OSGetTime() - start));
}

/* Nintendo's file from this console, changed by c2w_patch(). NULL: see problem */
static uint8_t *changed_file(FSAClientHandle fsa, int which, size_t *size)
{
    WiiUConsoleOTP otp;
    uint8_t *img = nullptr;
    FSError r = FSAMount(fsa, SLC_DEV, SLC_MOUNT, FSA_MOUNT_FLAG_LOCAL_MOUNT, nullptr, 0);
    int p;

    note("  " SLC_DEV ": mount %d", (int)r);
    if (r == FS_ERROR_OK) {
        img = read_file(fsa, stock_path[which], 0, size);
        note("  unmount %d", (int)FSAUnmount(fsa, SLC_MOUNT, FSA_UNMOUNT_FLAG_NONE));
    }
    if (!img) {
        problem[which] = "the boot file wasn't read";
        return nullptr;
    }
    if (Mocha_ReadOTP(&otp) != MOCHA_RESULT_SUCCESS) {
        problem[which] = "no access to the console's key";
        free(img);
        return nullptr;
    }
    p = c2w_patch(which, img, *size, otp.wiiUBank.starbuckAncastKey, nullptr, own_slots, in_nintendont, slots_now());
    memset(&otp, 0, sizeof(otp));
    note("  %u bytes, patch: %d", (unsigned)*size, p);
    if (p != 0) {
        problem[which] = "another version of the boot file";
        free(img);
        return nullptr;
    }
    return img;
}

/* The changed file to the RAM disk, checked */
static bool make_file(FSAClientHandle fsa, int which)
{
    uint8_t *img = nullptr, *back = nullptr;
    size_t size = 0, size2 = 0;
    uint64_t room = 0;
    FSAFileHandle f;
    bool ok = false;
    FSError r = FSAMount(fsa, RAM_DEV, RAM_MOUNT, FSA_MOUNT_FLAG_LOCAL_MOUNT, nullptr, 0);

    note("  " RAM_DEV ": mount %d", (int)r);
    problem[which] = "no RAM disk";
    if (r != FS_ERROR_OK)
        return false;
    r = FSAGetFreeSpaceSize(fsa, RAM_MOUNT, &room);
    note("  its room: %u KB (%d)", (unsigned)(room / 1024), (int)r);
    if (r == FS_ERROR_OK && room >= ROOM && (img = changed_file(fsa, which, &size))) {
        problem[which] = "the RAM disk wasn't written";
        r = FSAOpenFileEx(fsa, ram_path[which], "w", (FSMode)0x666, FS_OPEN_FLAG_NONE, 0, &f);
        if (r == FS_ERROR_OK) {
            r = FSAWriteFile(fsa, img, 1, size, f, 0);
            FSACloseFile(fsa, f);
            back = read_file(fsa, ram_path[which], 0, &size2);
            ok = r == (FSError)size && back && size2 == size && memcmp(back, img, size) == 0;
        }
        note("  %s: written %d, read back %s", ram_path[which], (int)r, ok ? "the same" : "NOT the same");
    }
    free(back);
    free(img);
    note("  unmount %d", (int)FSAUnmount(fsa, RAM_MOUNT, FSA_UNMOUNT_FLAG_NONE));
    if (ok)
        problem[which] = nullptr;
    return ok;
}

/* The GamePad in plain Wii mode. When the console changes to Wii mode, its driver (IOS-PAD,
 * 0x11F49600) tells the GamePad's chip whether it's a controller: only for a Wii VC game
 * started with it, else never. Changed: always, and its screen as with the picture on it.
 * All four words, or none */
static bool tell_gamepad(bool on)
{
    static const struct { uint32_t at, stock, ours; } w[] = {
        { 0x11F49608, 0xE3560001, 0xE3A06001 }, /* cmp r6, #1 -> mov r6, #1 */
        { 0x11F4960C, 0x0A000004, 0xEA000004 }, /* beq -> b */
        { 0x11F49618, 0xE5D80003, 0xE3A00001 }, /* ldrb r0, [r8, #3] -> mov r0, #1 */
        { 0x11F49630, 0xE5CD7018, 0xE5CD6018 }, /* strb r7 (0) -> r6 (1) */
    };
    const int n = sizeof(w) / sizeof(w[0]);
    uint32_t v[n] = {};
    bool good = true;

    for (int i = 0; i < n; i++)
        if (Mocha_IOSUKernelRead32(w[i].at, &v[i]) != MOCHA_RESULT_SUCCESS || (v[i] != w[i].stock && v[i] != w[i].ours)) {
            note("  %08x: %08x", (unsigned)w[i].at, (unsigned)v[i]);
            return false;
        }
    for (int i = 0; i < n; i++)
        good &= v[i] == (on ? w[i].ours : w[i].stock) || write_word(w[i].at, on ? w[i].ours : w[i].stock);
    if (!good && on)
        for (int i = 0; i < n; i++)
            write_word(w[i].at, w[i].stock);
    return good;
}
static bool wii_gamepad_failed; /* for the settings menu */
/* Makes it as the settings say. make: the files (again) too; scan: and what goes in them.
 * log: write it down even if all went well (some SD cards take many seconds for that) */
static void apply(bool make, bool scan, bool log)
{
    const bool want[2] = { enabled, enabled && in_wii_vc };
    bool all_good = true;

    if (Mocha_InitLibrary() != MOCHA_RESULT_SUCCESS) {
        problem[0] = problem[1] = "Mocha isn't available";
        note("%s", problem[0]);
        write_log(true);
        return;
    }
    if (make) {
        FSAClientHandle fsa;
        bool good[2];

        /* (Nothing is to point to the files while they're written) */
        for (int i = 0; i < 2; i++) {
            file_ready[i] = false;
            problem[i] = "another system version, or another plugin changed the same place";
            good[i] = switch_to(i, false, false);
            note("Nintendo's boot file %d in use: %s", i, good[i] ? "yes" : "NOT KNOWN");
        }
        FSAInit();
        fsa = FSAAddClient(nullptr);
        if (fsa <= 0 || Mocha_UnlockFSClientEx(fsa) != MOCHA_RESULT_SUCCESS) {
            problem[0] = problem[1] = "no access to the storage";
            note("%s", problem[0]);
        } else {
            if (scan)
                find_own_slots(fsa);
            for (int i = 0; i < 2; i++)
                file_ready[i] = good[i] && make_file(fsa, i);
        }
        if (fsa > 0)
            FSADelClient(fsa);
    }
    note("Nintendont: %s", in_nintendont == NIN_NOTHING ? "left alone" : in_nintendont == NIN_GAMEPAD ? "the GamePad" : "all");
    for (int i = 0; i < 2; i++) {
        const bool good = switch_to(i, want[i] && file_ready[i], file_ready[i]);

        note("%s: %s, file: %s, switch: %s", i ? "Wii VC" : "Wii mode", want[i] ? "on" : "off",
             file_ready[i] ? "ready" : problem[i], good ? "done" : "FAILED");
        if (file_ready[i])
            problem[i] = good ? nullptr : "the system software wasn't changed";
        all_good = all_good && good && file_ready[i];
    }
    {
        const bool on = want[0] && file_ready[0] && !problem[0] && !slots_now()->wii_gamepad_off;
        const bool good = tell_gamepad(on);

        note("GamePad in Wii mode: %s, %s", on ? "on" : "off", good ? "done" : "FAILED");
        wii_gamepad_failed = on && !good;
        all_good = all_good && !wii_gamepad_failed;
    }
    Mocha_DeInitLibrary();
    if (log || !all_good)
        write_log(!all_good);
}

enum { NO_WII_VC, NOT_OURS, OURS };
/* Is this a Wii VC title, and does its IOS get
 * the GamePad's input from ProMote? Not a version that's unknown to it
 * (../../source/gamepad.c), nor an inject of Nintendont's if it's to be left alone: those have
 * its mark in their IOS (../hook/vc.c). And not one with r569: Nintendont would take the GamePad
 * for its player 1 there, in use or not */
static int title_takes_gamepad(void)
{
    static const uint8_t mark[12] = { 0x49, 0x01, 0x47, 0x88, 0x46, 0xC0, 0xE0, 0x01, 0x12, 0xFF, 0xFE, 0x00 };
    const size_t part = 0x20000, before = sizeof(mark) - 1;
    uint8_t *buf = (uint8_t *)memalign(0x40, 0x40 + part);
    FSAFileHandle f;
    FSAClientHandle fsa;
    FSError r = FS_ERROR_NOT_FOUND;
    MCPTitleListType title;
    char path[sizeof(title.path) + 16] = "";
    int32_t mcp = MCP_Open();
    bool nintendont = false, known = false, r569 = false, opened = false;

    memset(&title, 0, sizeof(title));
    if (mcp >= 0) {
        if (MCP_GetOwnTitleInfo(mcp, &title) >= 0)
            snprintf(path, sizeof(path), "%.*s/code/fw.img", (int)sizeof(title.path), title.path);
        MCP_Close(mcp);
    }
    FSAInit();
    fsa = FSAAddClient(nullptr);
    /* (The console's storage: not for everyone) */
    if (fsa > 0 && Mocha_InitLibrary() == MOCHA_RESULT_SUCCESS) {
        Mocha_UnlockFSClientEx(fsa);
        Mocha_DeInitLibrary();
    }
    if (buf && path[0] && fsa > 0 && (r = FSAOpenFileEx(fsa, path, "r", (FSMode)0, FS_OPEN_FLAG_NONE, 0, &f)) == FS_ERROR_OK) {
        opened = true;
        /* (Each part with the end of the one before it) */
        memset(buf, 0, 0x40);
        while ((r = FSAReadFile(fsa, buf + 0x40, 1, part, f, 0)) > 0) {
            const uint8_t *from = buf + 0x40 - before;

            nintendont |= memmem(from, before + r, mark, sizeof(mark)) != nullptr;
            for (const char *version : { "svn-r569", "svn-r570", "svn-r590" })
                known |= memmem(from, before + r, version, 8) != nullptr;
            r569 |= memmem(from, before + r, "svn-r569", 8) != nullptr;
            memmove(buf + 0x40 - before, buf + 0x40 + r - before, before);
        }
        FSACloseFile(fsa, f);
    }
    if (fsa > 0)
        FSADelClient(fsa);
    free(buf);
    return !opened ? NO_WII_VC : r == 0 && known && !(nintendont && (in_nintendont == NIN_NOTHING || (in_nintendont == NIN_GAMEPAD && r569))) ? OURS : NOT_OURS;
}

/* A Wii game on the Wii U Menu gets the GamePad's input only if it's started with the GamePad
 * as its controller, which not all of them offer. That choice is a setting of the console's
 * (wii_acct.ctrl.drc). The system software reads it twice: in the call below, by which the
 * game's launcher gets everything ready, and when the console changes to Wii mode. (With
 * ProMote there, other controllers work all the same) */
static void gamepad_on(void)
{
    enum { TV = 1, BOTH = 3 };
    OSDynLoad_Module cmpt = nullptr;
    int32_t (*set)(int32_t) = nullptr, (*get)(int32_t *) = nullptr;
    int32_t (*set_screen)(int32_t) = nullptr, (*get_screen)(int32_t *) = nullptr, (*check)(void) = nullptr;
    int32_t was = 0, screen = BOTH;

    const int title = title_takes_gamepad();

    /* (What's changed for plain Wii mode isn't for these: the choice below is theirs) */
    if (title != NO_WII_VC && Mocha_InitLibrary() == MOCHA_RESULT_SUCCESS) {
        tell_gamepad(false);
        Mocha_DeInitLibrary();
    }
    if (!enabled || !in_wii_vc || !file_ready[1] || problem[1] || slots_now()->gamepad_off || title != OURS ||
        OSDynLoad_Acquire("nn_cmpt", &cmpt) != OS_DYNLOAD_OK)
        return;
    OSDynLoad_FindExport(cmpt, OS_DYNLOAD_EXPORT_FUNC, "CMPTAcctSetDrcCtrlEnabled", (void **)&set);
    OSDynLoad_FindExport(cmpt, OS_DYNLOAD_EXPORT_FUNC, "CMPTAcctGetDrcCtrlEnabled", (void **)&get);
    OSDynLoad_FindExport(cmpt, OS_DYNLOAD_EXPORT_FUNC, "CMPTAcctSetScreenType", (void **)&set_screen);
    OSDynLoad_FindExport(cmpt, OS_DYNLOAD_EXPORT_FUNC, "CMPTAcctGetScreenType", (void **)&get_screen);
    OSDynLoad_FindExport(cmpt, OS_DYNLOAD_EXPORT_FUNC, "CMPTCheckScreenState", (void **)&check);
    if (set && get && set_screen && get_screen && check && (get(&was) != 0 || was == 0)) {
        set(1);
        /* The GamePad as a controller comes with the picture on it too. (On it alone, if that was
         * chosen, as other plugins let one: stays) */
        if (get_screen(&screen) == 0 && screen == TV) {
            set_screen(BOTH);
            if (check() < 0)
                set_screen(screen);
        }
    }
    OSDynLoad_Release(cmpt);
}

DECL_FUNCTION(int32_t, CMPTExPrepareLaunch, uint32_t kind, void *data, uint32_t size)
{
    gamepad_on();
    return real_CMPTExPrepareLaunch(kind, data, size);
}
WUPS_MUST_REPLACE_FOR_PROCESS(CMPTExPrepareLaunch, WUPS_LOADER_LIBRARY_NN_CMPT, CMPTExPrepareLaunch, WUPS_FP_TARGET_PROCESS_GAME);

/* "253", or "252, 253". False: none */
static bool older_slots(char *text, size_t size)
{
    size_t n = 0;

    for (int slot = 3; slot < 256; slot++)
        if (older[slot >> 5] >> (slot & 31) & 1 && n + 6 < size)
            n += snprintf(text + n, size - n, "%s%d", n ? ", " : "", slot);
    return n != 0;
}

/* A game on an IOS slot with a ProMote or fakemote of its own gets that one, which knows
 * nothing of the settings here. Said once, and again when the slots are others */
static void tell_older(void)
{
    char slots[48], line[200];
    int32_t told = 0, now = 0;

    if (!enabled || !older_slots(slots, sizeof(slots)))
        return;
    for (int i = 0; i < 8; i++)
        now = (int32_t)((uint32_t)now * 31 + older[i]);
    if (WUPSStorageAPI_GetInt(nullptr, KEY_TOLD, &told) == WUPS_STORAGE_ERROR_SUCCESS && told == now)
        return;
    snprintf(line, sizeof(line), "ProMote: IOS slot %s has an older ProMote or fakemote. Games on it won't use your settings: set them to IOS 249", slots);
    message(line, 15, false, true);
    WUPSStorageAPI_StoreInt(nullptr, KEY_TOLD, now);
    WUPSStorageAPI_SaveStorage(false);
}

static void enabled_changed(ConfigItemBoolean *, bool value)
{
    enabled = value;
    settings_changed = true;
    WUPSStorageAPI_StoreBool(nullptr, KEY_ENABLED, value);
}

static void nintendont_changed(ConfigItemMultipleValues *, uint32_t value)
{
    in_nintendont = (int32_t)value;
    settings_changed = file_settings_changed = true;
    WUPSStorageAPI_StoreInt(nullptr, KEY_NINTENDONT, in_nintendont);
}

static void wii_vc_changed(ConfigItemBoolean *, bool value)
{
    in_wii_vc = value;
    settings_changed = true;
    WUPSStorageAPI_StoreBool(nullptr, KEY_WII_VC, value);
}

/* (start_screen.cpp) The Wii Menu is about to start, with the picture on the TV only: then the
 * GamePad is off in Wii mode, as without ProMote. (With its buttons on, its picture is too) */
void start_screen_is(int type)
{
    if (Mocha_InitLibrary() != MOCHA_RESULT_SUCCESS)
        return;
    tell_gamepad(type != SCREEN_TV && enabled && file_ready[0] && !problem[0] && !slots_now()->wii_gamepad_off);
    Mocha_DeInitLibrary();
}

/* (start_screen.cpp) */
bool start_screen_wanted(void)
{
    return enabled && file_ready[0] && !problem[0] && !slots_now()->wii_gamepad_off;
}

static WUPSConfigAPICallbackStatus menu_opened(WUPSConfigCategoryHandle root)
{
    char line[160];

    WUPSConfigAPICreateCategoryOptionsV1 general_page = { .name = "General" };
    WUPSConfigCategoryHandle general;

    slots_menu_opened();
    /* (The menu shows pages first, whatever comes before them. A page is to be filled
     * before it's added: its handle is no good after that) */
    if (WUPSConfigAPI_Category_Create(general_page, &general) == WUPSCONFIG_API_RESULT_SUCCESS) {
        WUPSConfigItemBoolean_AddToCategoryEx(general, KEY_ENABLED, "Pro Controller in Wii mode", true, enabled,
                                              enabled_changed, "on", "off");
        WUPSConfigItemBoolean_AddToCategoryEx(general, KEY_WII_VC, "In Wii games on the Wii U Menu", true, in_wii_vc,
                                              wii_vc_changed, "on", "off");
        static ConfigItemMultipleValuesPair ways[] = {
            { NIN_GAMEPAD, "Nintendont + GamePad" },
            { NIN_NOTHING, "Nintendont's own support" },
            { NIN_ALL, "ProMote" },
        };
        int now = 0;

        while (now < 2 && (int32_t)ways[now].value != in_nintendont)
            now++;
        WUPSConfigItemMultipleValues_AddToCategory(general, KEY_NINTENDONT, "In Nintendont", 0, now, ways, 3,
                                                   nintendont_changed);
        slots_add_gamepad_to_menu(general);
        slots_add_default_to_menu(general);
        if (WUPSConfigAPI_Category_AddCategory(root, general) != WUPSCONFIG_API_RESULT_SUCCESS)
            WUPSConfigAPI_Category_Destroy(general);
    }
    slots_add_to_menu(root);
    for (int i = 0; i < 2; i++)
        if (problem[i]) {
            snprintf(line, sizeof(line), "%s NOT WORKING: %s", i ? "Wii U Menu games:" : "Wii mode:", problem[i]);
            WUPSConfigItemStub_AddToCategory(root, line);
        }
    if (wii_gamepad_failed)
        WUPSConfigItemStub_AddToCategory(root, "GamePad in Wii mode NOT WORKING: another system version");
    if (!slots_known) {
        WUPSConfigItemStub_AddToCategory(root, "Slots 200-255 left alone: they couldn't be checked");
    } else {
        char slots[48];

        if (older_slots(slots, sizeof(slots))) {
            snprintf(line, sizeof(line), "Older ProMote or fakemote in IOS slot %s:", slots);
            WUPSConfigItemStub_AddToCategory(root, line);
            WUPSConfigItemStub_AddToCategory(root, "  games on it don't use these settings (use IOS 249)");
        }
    }
    return WUPSCONFIG_API_CALLBACK_RESULT_SUCCESS;
}

/* (After the callbacks of what was changed) */
static void menu_closed()
{
    if (slots_menu_closed())
        settings_changed = file_settings_changed = true;
    if (!settings_changed)
        return;
    WUPSStorageAPI_SaveStorage(false);
    apply(file_settings_changed, false, false);
    settings_changed = file_settings_changed = false;
}

INITIALIZE_PLUGIN()
{
    WUPSConfigAPIOptionsV1 options = { .name = "ProMote" };

    if (WUPSStorageAPI_GetBool(nullptr, KEY_ENABLED, &enabled) != WUPS_STORAGE_ERROR_SUCCESS)
        enabled = true;
    if (WUPSStorageAPI_GetInt(nullptr, KEY_NINTENDONT, &in_nintendont) != WUPS_STORAGE_ERROR_SUCCESS ||
        in_nintendont < NIN_ALL || in_nintendont > NIN_GAMEPAD) {
        bool leave = true;

        /* (Set to ProMote before: stays so) */
        in_nintendont = WUPSStorageAPI_GetBool(nullptr, KEY_NINTENDONT_WAS, &leave) == WUPS_STORAGE_ERROR_SUCCESS &&
                        !leave ? NIN_ALL : NIN_GAMEPAD;
    }
    if (WUPSStorageAPI_GetBool(nullptr, KEY_WII_VC, &in_wii_vc) != WUPS_STORAGE_ERROR_SUCCESS)
        in_wii_vc = true;
    slots_load();
    WUPSConfigAPI_Init(options, menu_opened, menu_closed);
    message_init();
    apply(true, true, true);
    if (enabled && problem[0]) {
        char line[160];

        snprintf(line, sizeof(line), "ProMote isn't working: %s", problem[0]);
        message(line, 10, true, true);
    }
    tell_older();
}
