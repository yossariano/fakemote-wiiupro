#include "dbglog.h"
#include "syscalls.h"
#include "utils.h"

/* As many as PairMyDS4 copies (1024 bytes, the header included) */
#define DBGLOG_ENTRIES 124
#define DBGLOG_MAGIC   0x4453344C /* "DS4L" */

static struct {
    u32 magic;
    u32 next;  /* total events logged: the oldest is at next % DBGLOG_ENTRIES once full */
    u32 now;   /* ticks (5 ms) when saved */
    u32 saves;
    u16 notes[8]; /* DLN_* */
    struct {
        u16 t; /* 20 ms units */
        u8 code;
        u8 a;
        u16 b;
        u16 c;
    } e[DBGLOG_ENTRIES];
} dlog ATTRIBUTE_ALIGN(32);

static u32 ticks;
/* An event the same as one of the last few isn't logged again (a retry loop
 * would fill the log): how many weren't, logged before the next new one */
#define DBGLOG_REPEAT_WINDOW 12
static u16 repeats;

static void put(u8 code, u8 a, u16 b, u16 c)
{
    int i = dlog.next % DBGLOG_ENTRIES;

    dlog.e[i].t = ticks / 4;
    dlog.e[i].code = code;
    dlog.e[i].a = a;
    dlog.e[i].b = b;
    dlog.e[i].c = c;
    dlog.next++;
}

void dbglog(u8 code, u8 a, u16 b, u16 c)
{
    if (code != DL_SAVED) {
        u32 n = dlog.next < DBGLOG_REPEAT_WINDOW ? dlog.next : DBGLOG_REPEAT_WINDOW;
        for (u32 k = 1; k <= n; k++) {
            int i = (dlog.next - k) % DBGLOG_ENTRIES;
            if (dlog.e[i].code == code && dlog.e[i].a == a && dlog.e[i].b == b &&
                dlog.e[i].c == c) {
                if (repeats < 0xFFFF)
                    repeats++;
                return;
            }
        }
    }
    if (repeats) {
        put(DL_REPEATS, 0, repeats, 0);
        repeats = 0;
    }
    put(code, a, b, c);
}

void dbglog_note(u8 idx, u16 val)
{
    if (idx < ARRAY_SIZE(dlog.notes))
        dlog.notes[idx] = val;
}

u32 dbglog_tick(void)
{
    return ++ticks;
}

void dbglog_create_file(void)
{
    /* ISFS CreateFile: owner, group, path, permissions (read+write for all) */
    static struct {
        u32 owner;
        u16 group;
        char path[64];
        u8 perm[3];
        u8 attributes;
        u8 pad[2];
    } attr ATTRIBUTE_ALIGN(32) = { .path = DBGLOG_PATH, .perm = { 3, 3, 3 } };
    int fd = os_open("/dev/fs", 0);

    if (fd < 0)
        return;
    os_ioctl(fd, 9, &attr, sizeof(attr), NULL, 0); /* fails harmlessly if it exists */
    os_close(fd);
}

/* A log worth keeping (the save combo's, a sound's, a crash's) is marked in its
 * saves count until PairMyDS4 copies it. Routine saves (a DS4 connecting, 20 s
 * in) don't overwrite one, unless this session wrote it: going back to the
 * loader to copy a game's log would otherwise lose it. */
#define DBGLOG_KEPT 0x80000000u
static bool kept_here;

#ifndef FAKEMOTE_WIIU_ONLY
static bool kept_log_waits(void)
{
    static u32 head[8] ATTRIBUTE_ALIGN(32);
    int fd = os_open(DBGLOG_PATH, IOS_OPEN_READ), n;

    if (fd < 0)
        return false;
    n = os_read(fd, head, sizeof(head));
    os_close(fd);
    return n >= 16 && head[0] == DBGLOG_MAGIC && (head[3] & DBGLOG_KEPT);
}
#endif

int dbglog_save(bool keep)
{
    int fd, ret;

    keep |= kept_here;
    /* (The Wii U build has no PairMyDS4 to copy a kept log and free the
     * file: a routine save takes its place) */
#ifndef FAKEMOTE_WIIU_ONLY
    if (!keep && kept_log_waits()) {
        dbglog(DL_SAVED, 1, 0, 0);
        return 0;
    }
#endif
    kept_here = keep;
    if (repeats) {
        put(DL_REPEATS, 0, repeats, 0);
        repeats = 0;
    }
    dlog.magic = DBGLOG_MAGIC;
    dlog.now = ticks;
    dlog.saves = ((dlog.saves & ~DBGLOG_KEPT) + 1) | (keep ? DBGLOG_KEPT : 0);
    os_sync_after_write(&dlog, sizeof(dlog));
    fd = os_open(DBGLOG_PATH, IOS_OPEN_WRITE);
    if (fd < 0)
        ret = fd;
    else {
        ret = os_write(fd, &dlog, sizeof(dlog));
        os_close(fd);
    }
    dbglog(DL_SAVED, 0, ret, 0);
    return ret;
}
