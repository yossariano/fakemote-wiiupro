/* The reload hook: a small piece of code each IOS hands on to the next.
 *
 * Three copies of it, one after another:
 *  - in the boot program (cafe2wii): c2w_entry, before its jump into the first
 *    IOS' image, which MCP left at 0x01000000
 *  - in that image, behind the program headers the loader puts at 0x138F0000:
 *    pool_entry, called for "make the memory pool", moves the hook out of the
 *    pool's way: into its last 4 KB, taken off the pool
 *  - there, at HOME: reload_entry, called by the kernel's only way into another
 *    IOS once the MMU is off (r6: its image, r5: its version). It puts the hook
 *    into that image: two words of the kernel's, and one program header.
 * It also carries ProMote (the static hooks build, behind the code): each time
 * the kernel starts OH1, read_hook puts ProMote into memory, makes OH1 call it,
 * and adds its thread to OH1's.
 * IOS 9 to 22 are another kind, all their modules in the one image: see give_old().
 * An image that isn't exactly as expected is left alone: the chain ends there.
 *
 * Code independent of its address; big-endian ARM926, Thumb for its size. */
typedef unsigned int u32;
typedef unsigned char u8;

#define POOL      0x138F0000u
#define POOL_SIZE 0x000C0000u
/* The pool's last 48 KB; the pool ends at 0x13970000, where ProMote begins */
#define HOME      0x139A4000u
#define OH1       0x138B0000u
#define OH1_PAGE  0x138B3000u /* the page with its two calls */
#define KERNEL    0xFFFF0000u
#define N_HIST    8

struct state {
    u32 magic;      /* "RLHK" */
    u32 count;      /* images given the hook, the first IOS' included */
    u32 pool_fn;    /* this kernel's own, that the two words were */
    u32 off_fn;
    u32 hist[N_HIST]; /* the version each was started with (the first: 0) */
    u32 read_fn, map_fn, mirror_fn; /* this kernel's */
    u32 seen;       /* times OH1 was started */
    u32 started;    /* times ProMote was, with it */
    u32 result;     /* the last time: 0, or the step that didn't work */
    u32 where;      /* the images ProMote was started in: a bit each, by count (from 1) */
    u32 failed;     /* the last time it wasn't: that image's count << 16 | the step */
};

extern struct state st;
/* Right behind it. The plugin fills in the first two (../src/c2w_patch.c) */
struct choice {
    u32 own[8];     /* the slots with a ProMote or fakemote of their own, a bit each: a
                     * d2x module at the same addresses, loaded later than OH1. Left to
                     * it (../src/slot_scan.c). (The first IOS' number isn't known: 0) */
    u32 not_nintendont; /* 1: ProMote stays out of Nintendont; 2: it's there for the GamePad only */
    u32 skip;       /* the image (by count) that is Nintendont's, if that's so; for 2: with ONLY_GAMEPAD */
};
#define CHOICE(s) ((struct choice *)((s) + 1))
#define ONLY_GAMEPAD 0x80000000u
extern u8 blob_start[], blob_end[], pool_entry[], reload_entry[], read_entry[];

/* Where a kernel has the two words: IOS 28..36 and 38; 37 and 41..55; 56..80
 * and the cIOSes (all the kernels of a Wii U's Wii mode from 28 on) */
struct layout { u32 pool_at, pool_fn, off_at, off_fn, read_at, read_fn, map_fn, mirror_fn; };
extern const struct layout layouts[3], old_layouts[2];

static void give_old(u32 *image, u32 *elf, u32 version, struct state *me);

/* The running IOS' number, for the PPC. A program that wants another IOS clears it, waits
 * for it, and then gives the IOS 0.4 seconds to be ready for requests (libogc; the Homebrew
 * Channel does before each app). Here that takes longer, and then the program goes on too
 * early. So the number is held back until the IOS is ready: ProMote writes it then
 * (../../source/main.c, tell_version()). The kernel writes none if it's given 0.
 * ES takes from it which IOS' modules to start, once: it gets the number in its code */
#define VERSION   (*(volatile u32 *)0x3140)
#define ES        0x20100000u

static __attribute__((noinline)) u32 hold_version(u32 *es, u32 len, u32 version)
{
    for (; len > 4; len -= 4, es++)
        if (es[1] == 0x02000E00 && (es[0] & 0xF800F800) == 0xF000F800) {
            es[0] = 0x200046C0 | (version & 0xFF0000); /* movs r0, its number */
            es[1] = 0x46C046C0;
            return 0;
        }
    return version;
}

/* It won't be ProMote that does */
static __attribute__((noinline)) void release_version(const struct state *s);

/* Nintendont starts an IOS58 of its own by the kernel's usual way: the console's,
 * with ES' ioctl 0x1F made to jump to 0x12FFFE00 (its loader/source/Patches.c,
 * ES_Ioctl_1F_Patch). It knows the Pro Controller itself, rumble and all */
static int is_nintendont(const u32 *at, u32 size, u32 version)
{
    if (version >> 16 != 58)
        return 0;
    for (; size >= 12; size -= 4, at++)
        if (at[0] == 0x49014788 && at[1] == 0x46C0E001 && at[2] == 0x12FFFE00)
            return 1;
    return 0;
}

/* A program's request to start this IOS can be there twice: the old IOS has it, and is doing it,
 * and the sign for a new request goes up again with the same one. (Seen on the console with the
 * Homebrew Channel, in the starts that ended in a black screen.) It's then answered with an error,
 * and the program isn't made for an answer to that: it goes by pointers it has long let go of.
 * - Still waiting: the new IOS would take it up. The sign is taken down, as the kernel does
 *   for each request, but without telling the program
 * - The old IOS has answered it, and the program hasn't looked yet (it keeps its interrupt off
 *   while it waits for the new one): that sign is taken down too. And should it see the answer all
 *   the same, it's to one without pointers */
static __attribute__((noinline)) void drop_second_launch(void)
{
    volatile u32 *r = (volatile u32 *)0x0D800000; /* HW_IPC: PPCMSG, PPCCTRL, ARMMSG, ARMCTRL */
    u32 at = r[0] & 0x3FFFFFE0;
    volatile u32 *request = (volatile u32 *)at;

    if (at < 0x10000000 || at >= 0x13400000 ||
        request[3] != 8 || request[4] != 2 || request[5]) /* ES' LaunchTitle */
        return;
    if ((r[3] & 4) && request[0] == 7)
        r[3] = (r[3] & 0x30) | 4;
    if ((r[1] & 4) && (r[2] & 0x3FFFFFE0) == at && request[2] == 7 && request[1] >> 31) {
        request[2] = 0;
        r[1] = (r[1] & 0x30) | 4;
    }
}

/* Returns the version the kernel is to write */
u32 give_hook(u32 *image, u32 version, struct state *me, const struct layout *l, u32 size)
{
    u32 *elf, *ph, *pool = 0, *kern = 0, *es = 0, *to, end, len, i, n;
    struct state *next;
    int nintendont;

    if (image[0] != 0x10 || image[1] > 0x1000 || image[2] > 0xA00000 || (image[2] & 3))
        return version;
    elf = (u32 *)((u8 *)image + image[0] + image[1]);
    if (elf[0] != 0x7F454C46 || elf[7] != 0x34)
        return version;
    if (me->count) /* (not at boot) */
        drop_second_launch();
    n = elf[11] >> 16;
    if (n > 32) {
        give_old(image, elf, version, me);
        return version;
    }
    for (i = 0, ph = elf + 13; i < n; i++, ph += 8) {
        if (ph[0] != 1)
            continue;
        if (ph[2] == POOL)
            pool = ph;
        if (ph[2] == KERNEL)
            kern = ph;
        if (ph[2] == ES && !(ph[1] & 3))
            es = ph;
    }
    if (!pool || !kern || pool[3] != POOL || pool[5] != POOL_SIZE || pool[1] != 0x34 ||
        pool[4] > 0x800 || (pool[4] & 3) || kern[4] < 0x8000)
        return version;
    for (i = 0; ; i++, l++) {
        if (i == 3)
            return version;
        if (elf[(kern[1] + l->pool_at - KERNEL) / 4] == l->pool_fn &&
            elf[(kern[1] + l->off_at - KERNEL) / 4] == l->off_fn &&
            elf[(kern[1] + l->read_at - KERNEL) / 4] == l->read_fn)
            break;
    }

    nintendont = is_nintendont(elf, image[2] & ~3u, version);
    i = version >> 16;
    if (i && es && !nintendont && !VERSION && !(CHOICE(me)->own[i >> 5 & 7] >> (i & 31) & 1))
        n = hold_version(elf + es[1] / 4, es[4], version);
    else
        n = version;
    nintendont = nintendont && CHOICE(me)->not_nintendont;
    /* The headers and the hook, at the image's end: what's loaded at POOL */
    len = pool[4];
    end = (image[2] + 31) & ~31u;
    to = (u32 *)((u8 *)elf + end);
    elf[(kern[1] + l->pool_at - KERNEL) / 4] = POOL + len + (u32)(pool_entry - blob_start);
    elf[(kern[1] + l->off_at - KERNEL) / 4] = HOME + (u32)(reload_entry - blob_start);
    elf[(kern[1] + l->read_at - KERNEL) / 4] = HOME + (u32)(read_entry - blob_start);
    pool[1] = end;
    pool[4] = len + size;
    image[2] = end + len + size; /* (the loader clears that much of it, after) */
    for (i = 0; i < len / 4; i++)
        to[i] = elf[13 + i];
    next = (struct state *)(to + i);
    for (i = 0; i < size / 4; i++)
        ((u32 *)next)[i] = ((u32 *)me)[i];
    next->pool_fn = l->pool_fn;
    next->off_fn = l->off_fn;
    next->read_fn = l->read_fn;
    next->map_fn = l->map_fn;
    next->mirror_fn = l->mirror_fn;
    next->hist[next->count % N_HIST] = version;
    next->count++;
    CHOICE(next)->skip = !nintendont ? 0 : CHOICE(me)->not_nintendont == 2 ? next->count | ONLY_GAMEPAD : next->count;
    return n;
}

/* ProMote as mkpayload.py packs it */
struct payload {
    u32 text_at, text_len, data_at, data_len, data_mem;
    u32 recv, reply;    /* the jumps OH1 is to branch to */
    u32 record;         /* where it wants a copy of the state */
    u32 host;           /* its word for where OH1 has its queue (vc.c); behind it, 1: only the GamePad's */
    u32 note[10];       /* its thread, as IOS' own modules tell theirs */
    u32 body[];
};
/* The kernel's description of a mapping */
struct map { u32 phys, virt, size, domain, access, cached; };

__attribute__((target("arm"), noinline)) /* (Thumb has no mcr) */
static void clean(u32 at, u32 len)
{
    u32 end = at + len;

    for (at &= ~31u; at < end; at += 32)
        __asm__ volatile("mcr p15, 0, %0, c7, c10, 1" :: "r"(at));
    __asm__ volatile("mcr p15, 0, %0, c7, c10, 4\n mcr p15, 0, %0, c7, c5, 0" :: "r"(0));
}

static int map(struct state *s, u32 at, u32 len, u32 domain, u32 access)
{
    struct map m = { at, at, (len + 0xFFF) & ~0xFFFu, domain, access, 1 };

    return ((int (*)(struct map *))s->map_fn)(&m);
}

/* As the kernel does after loading a module: the same memory, uncached */
static int mirror(struct state *s, u32 at, u32 len, u32 domain, u32 access)
{
    struct map m = { at, at | 0x80000000u, (len + 0xFFF) & ~0xFFFu, domain, access, 0 };

    return ((int (*)(struct map *))s->mirror_fn)(&m);
}

static __attribute__((noinline)) void put_in_place(const struct payload *p)
{
    u32 i, *to = (u32 *)p->text_at;

    for (i = 0; i < p->text_len / 4; i++)
        to[i] = p->body[i];
    to = (u32 *)p->data_at;
    for (i = 0; i < p->data_mem / 4; i++)
        to[i] = i < p->data_len / 4 ? p->body[p->text_len / 4 + i] : 0;
}

/* ProMote's copy of the state, and where it has the hardware's registers (0: nowhere) */
static __attribute__((noinline)) void tell(const struct state *s, const struct payload *p, u32 registers)
{
    u32 i, *to = (u32 *)p->record;

    for (i = 0; i < sizeof(*s) / 4; i++)
        to[i] = ((const u32 *)s)[i];
    to[2] = registers;
}

static u32 start(struct state *s, const struct payload *p, u32 *note)
{
    volatile u32 *call;
    u32 i;
    struct map registers = { 0x0D800000, 0x139A3000, 0x1000, 15, 3, 0 };

    /* Which of the two OH1s (as main.c's Patch_OH1UsbModule). Its code is
     * readable to us only once it's mapped for all */
    if (map(s, OH1_PAGE, 0x1000, 15, 3))
        return 1;
    call = (volatile u32 *)0x138B365C;
    if (call[0] != 0x477846C0)
        call = (volatile u32 *)0x138B366C;
    if (call[0] != 0x477846C0 || call[1] >> 24 != 0xEA ||
        call[38] != 0x477846C0 || call[39] >> 24 != 0xEA) {
        map(s, OH1_PAGE, 0x1000, 15, 2);
        return 2;
    }
    if (map(s, p->text_at, p->text_len, 15, 3) || map(s, p->data_at, p->data_mem, 15, 3)) {
        map(s, OH1_PAGE, 0x1000, 15, 2);
        return 3;
    }
    put_in_place(p);
    ((u32 *)p->host)[1] = CHOICE(s)->skip == (s->count | ONLY_GAMEPAD);
    s->started++;
    s->where |= 1u << (s->count & 31);
    s->result = 0;
    /* The hardware's registers for ProMote's own reads of the GamePad (../../source/
     * gamepad_bus.c), at the last page of its memory: it uses none of it. Where they are,
     * or 0, is told in place of pool_fn, which it has no use for */
    tell(s, p, ((int (*)(struct map *))s->map_fn)(&registers) ? 0 : registers.virt);
    clean(p->text_at, p->text_len);
    clean(p->data_at, p->data_mem);
    if (map(s, p->text_at, p->text_len, 15, 2) || mirror(s, p->text_at, p->text_len, 15, 2) ||
        mirror(s, p->data_at, p->data_mem, 15, 3)) {
        s->started--;
        s->where &= ~(1u << (s->count & 31));
        map(s, OH1_PAGE, 0x1000, 15, 2);
        return 4;
    }
    /* From here on it's all in place: OH1's calls (ARM "b"), and the thread */
    call[1] = 0xEA000000 | (((p->recv - (u32)&call[1] - 8) >> 2) & 0xFFFFFF);
    call[39] = 0xEA000000 | (((p->reply - (u32)&call[39] - 8) >> 2) & 0xFFFFFF);
    clean((u32)call, 160);
    map(s, OH1_PAGE, 0x1000, 15, 2);
    for (i = 0; i < 10; i++)
        note[3 + 10 + i] = p->note[i];
    note[1] = 0x50;
    return 0;
}

static __attribute__((noinline)) void release_version(const struct state *s)
{
    if (!VERSION) {
        VERSION = s->hist[(s->count - 1) % N_HIST];
        clean(0x3140, 4);
    }
}

/* In place of the read of a module's thread list, the last thing the kernel
 * does before it starts the module: all of it is in memory by then */
int read_hook(int fd, u32 *note, u32 len, struct state *s, const struct payload *p)
{
    int n = ((int (*)(int, u32 *, u32))s->read_fn)(fd, note, len), ours = 0;
    u32 ios;

    if (n != 0x34 || len != 0x34 || note[0] || note[1] != 0x28 || note[2] != 6 ||
        note[3] != 0xB || note[4] != 5 || note[5] != 9 || note[6] != OH1) {
        /* (OH1 is among the first three. HOME's pool_fn isn't used any more: it counts, from 1) */
        if (s->seen < s->count && (++s->pool_fn & 15) == 12)
            release_version(s);
        return n;
    }
    s->seen++;
    ios = s->hist[(s->count - 1) % N_HIST] >> 16;
    if (!(CHOICE(s)->own[ios >> 5 & 7] >> (ios & 31) & 1) && CHOICE(s)->skip != s->count) {
        s->result = start(s, p, note);
        ours = !s->result;
        if (s->result)
            s->failed = s->count << 16 | s->result;
    }
    if (!ours)
        release_version(s);
    clean((u32)s, sizeof(*s));
    return n;
}

/* IOS 9 to 22: the kernel and all modules in one image, OH1 too, and no modules loaded
 * later. So nothing to wait for: ProMote goes to its place here and now (MMU off, no IOS
 * running), and the image only gets its thread, before OH1's, and OH1's two calls. These
 * kernels have the memory of ProMote and HOME mapped, for all, and use it for one thing:
 * the next IOS' file is loaded to 0x13810000, see load_old().
 * The hardware's registers, for the GamePad, are mapped for all modules to read: the
 * kernel's own list of mappings is changed to let them write there too */
#define OLD_POOL  0x134C0000u
#define OLD_OH1   0x13480000u
#define OLD_QUEUE 0x13485004u
#define OLD_LOAD  0x13810000u
#define LOAD_ROOM 0x00160000u /* from there to ProMote */
#define REST      0x13A10000u /* what doesn't fit: behind all of ours, */
#define REST_ROOM 0x00080000u /* to the end of what's mapped */
#define REGISTERS 0x0D800000u /* mapped where they are */
#define NEW_LOAD  0x10100000u /* where the later kernels load it to */

struct ph { u32 type, off, va, pa, fsz, msz, flags, align; };
extern u8 reload_old_entry[], load_entry[], blob_size[];

static void give_old(u32 *image, u32 *elf, u32 version, struct state *me)
{
    const struct payload *p = (const struct payload *)((u8 *)me + (u32)blob_size);
    const struct layout *l = old_layouts;
    struct ph *ph = (struct ph *)(elf + 13), *oh1 = 0;
    u32 n = elf[11] >> 16, m, i, at, end, *kern = 0, *note, *call, *to, *regs = 0;

    /* (The first IOS is never one of these: HOME is in place) */
    if (n > 64 || (u32)me != HOME)
        return;
    for (i = 3; i < n; i++) {
        if (ph[i].pa < HOME + 0xC000 && ph[i].pa + ph[i].msz > p->text_at)
            return;
        if (ph[i].va == KERNEL && ph[i].fsz >= 0x7000 && !(ph[i].off & 3))
            kern = elf + ph[i].off / 4;
        if (ph[i].va >= KERNEL && !(ph[i].off & 3)) /* (the list is in another part than the code) */
            for (to = elf + ph[i].off / 4, end = ph[i].fsz / 4; end >= 6; to++, end--)
                if (to[0] == REGISTERS && to[1] == REGISTERS && to[2] == 0xD0000 && to[3] == 15 && to[4] == 2 && !to[5])
                    regs = to;
        if (ph[i].va == OLD_OH1 && ph[i].fsz >= 0x3590 && !(ph[i].off & 3))
            oh1 = &ph[i];
    }
    if (!kern || !oh1 || ph[0].type != 6 || ph[1].type != 4 || ph[2].type != 1 || ph[2].va != OLD_POOL ||
        ph[2].off != 0x34 || ph[2].msz != 0xC0000 || ph[1].off != 0x34 + 32 * n || ph[2].fsz != 32 * n + ph[1].fsz)
        return;
#define WORD(at) kern[((at) - KERNEL) / 4]
    for (i = 0; ; i++, l++) {
        if (i == 2)
            return;
        if (WORD(l->pool_at) == l->pool_fn && WORD(l->off_at) == l->off_fn && WORD(l->read_at) == l->read_fn &&
            WORD(l->read_at + 4) == OLD_LOAD)
            break;
    }
    note = elf + ph[1].off / 4;
    for (m = 0; m < 64 && 12 + 40 * m < ph[1].fsz; m++) /* (no division here) */
        ;
    if (note[0] || note[1] != 40 * m || ph[1].fsz != 12 + 40 * m || note[2] != 6)
        return;
    for (i = at = 0; i < m; i++)
        at += note[3 + 10 * i + 3] == OLD_OH1;
    call = elf + (oh1->off + 0x34F0) / 4;
    if (at != 1 || call[0] != 0x477846C0 || call[1] >> 24 != 0xEA || call[38] != 0x477846C0 ||
        call[39] >> 24 != 0xEA || elf[(oh1->off + 0x237C) / 4] != OLD_QUEUE)
        return;

    /* From here on it's done. The headers and the list of threads, at the image's end */
    end = (image[2] + 31) & ~31u;
    ph[0].off = ph[2].off = end;
    ph[1].off = end + 32 * n;
    ph[1].msz = ph[1].fsz += 40;
    ph[2].fsz += 40;
    image[2] = end + ph[2].fsz; /* (the loader clears that much of it, after) */
    to = elf + end / 4;
    for (i = 0; i < 8 * n + 3; i++) /* (the list is right behind the headers) */
        *to++ = elf[13 + i];
    to[-2] += 40;
    for (note += 3; m; m--, note += 10) {
        if (note[3] == OLD_OH1)
            for (i = 0; i < 10; i++)
                *to++ = p->note[i];
        for (i = 0; i < 10; i++)
            *to++ = note[i];
    }
    WORD(l->off_at) = HOME + (u32)(reload_old_entry - blob_start);
    WORD(l->read_at) = HOME + (u32)(load_entry - blob_start);
    if (regs)
        regs[4] = 3;
    call[1] = 0xEA000000 | (((p->recv - (OLD_OH1 + 0x34F4) - 8) >> 2) & 0xFFFFFF);
    call[39] = 0xEA000000 | (((p->reply - (OLD_OH1 + 0x358C) - 8) >> 2) & 0xFFFFFF);
    put_in_place(p);
    ((u32 *)p->host)[0] = OLD_QUEUE;
    me->pool_fn = l->pool_fn;
    me->off_fn = l->off_fn;
    me->read_fn = l->read_fn;
    me->hist[me->count % N_HIST] = version;
    me->count++;
    me->seen++;
    me->started++;
    me->where |= 1u << (me->count & 31);
    me->result = 0;
    CHOICE(me)->skip = 0;
    tell(me, p, regs ? REGISTERS : 0); /* (as start() tells it) */
}

/* In place of these kernels' read of the next IOS' file. One of the same kind is so big
 * that it would go over ProMote and the hook, both still running: its end is put
 * elsewhere until they aren't */
int load_old(int fd, u8 *to, u32 len, struct state *s)
{
    int (*read)(int, u8 *, u32) = (int (*)(int, u8 *, u32))s->read_fn;
    int n, rest;

    if (len <= LOAD_ROOM)
        return read(fd, to, len);
    if (len > LOAD_ROOM + REST_ROOM)
        return -4;
    n = read(fd, to, LOAD_ROOM);
    if (n != (int)LOAD_ROOM)
        return n;
    rest = read(fd, (u8 *)REST, len - LOAD_ROOM);
    return rest < 0 ? rest : n + rest;
}

/* MMU off, nothing runs any more: such a file in one piece, where the later kernels have
 * it. The image to start */
u32 *gather_old(u32 *image)
{
    u32 *to = (u32 *)NEW_LOAD, *from = image, i, size = image[0] + image[1] + image[2];

    if ((u32)image != OLD_LOAD || size <= LOAD_ROOM || size > LOAD_ROOM + REST_ROOM)
        return image;
    for (i = 0; i < (size + 3) / 4; i++) {
        if (i == LOAD_ROOM / 4)
            from = (u32 *)REST - i;
        to[i] = from[i];
    }
    return to;
}
