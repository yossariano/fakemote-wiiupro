/* Its start: the state first, then the ways in (see hook.c) */
    .syntax unified
    .arm
    .section .head, "ax", %progbits
    .global st, own, blob_start, pool_entry, reload_entry, read_entry, c2w_entry, layouts
    .global reload_old_entry, load_entry, old_layouts
    .set HOME, 0x139A4000
blob_start:
st: .ascii "RLHK"
    .space 76
own:                        /* (right behind st: struct choice) */
    .space 40

/* Kernel: r0 the pool's memory, r1 its size. Also called for another, smaller
 * one: that goes through. MMU and caches are on here */
pool_entry:
    push {r0-r4, lr}
    adr r2, blob_start
    ldr r3, =0x138F0000
    cmp r0, r3
    bne 2f
    ldr r3, =HOME
    ldr r4, =(HOME + ALL_SIZE)
1:  ldr r0, [r2], #4
    str r0, [r3], #4
    cmp r3, r4
    blo 1b
    /* The code to memory: clean each line, drain, forget old instructions */
    ldr r3, =HOME
1:  mcr p15, 0, r3, c7, c10, 1
    add r3, r3, #32
    cmp r3, r4
    blo 1b
    mov r0, #0
    mcr p15, 0, r0, c7, c10, 4
    mcr p15, 0, r0, c7, c5, 0
    mov r1, #0x80000    /* (was 0xC0000) */
    str r1, [sp, #4]
2:  adr r2, blob_start
    ldr ip, [r2, #8]
    pop {r0-r4, lr}
    bx ip

/* Kernel: in place of "MMU off", which is done first; from HOME */
reload_entry:
    /* Nothing to the stack before that's done: the kernel has just cleaned the
     * data cache, and what's written now would stay in it once it's off. (r4 is
     * free: set anew right after, in all of these kernels) */
    mov r4, lr
    adr r2, blob_start
    ldr ip, [r2, #12]
    mov lr, pc
    bx ip
    mov r0, r6
    mov r1, r5
    bl give
    mov r5, r0              /* (for its write of the version, right after, and nothing else) */
    bx r4

/* The same in IOS 9 to 22 (r5: its image, r6: its version). That may have to be moved */
reload_old_entry:
    mov r4, lr
    adr r2, blob_start
    ldr ip, [r2, #12]
    mov lr, pc
    bx ip
    mov r0, r5
    blx gather_old
    mov r5, r0
    mov r1, r6
    bl give
    bx r4

/* Those kernels: in place of the read of the next IOS' file; from HOME */
load_entry:
    push {r4, lr}
    adr r3, blob_start
    blx load_old
    pop {r4, pc}

/* Kernel: in place of a read, r0 the file, r1 where to, r2 how much */
read_entry:
    push {r4, lr}
    adr r3, blob_start
    ldr ip, =BLOB_SIZE
    add ip, r3, ip
    push {r3, ip}           /* (the fifth argument on the stack) */
    str ip, [sp]
    blx read_hook
    add sp, sp, #8
    pop {r4, lr}
    bx lr

/* Boot program: called by the small piece in it (boot.S), which has checked
 * that all of this is as it should be */
c2w_entry:
    push {r0, r1, r3, ip, lr}
    mov r0, #0x01000000
    mov r1, #0
    bl give
    mov r2, #0x01000000
    pop {r0, r1, r3, ip, pc}

give:
    push {r4, lr}
    adr r2, blob_start
    adr r3, layouts
    ldr ip, =ALL_SIZE
    push {r3, ip}           /* (the fifth argument on the stack) */
    str ip, [sp]
    blx give_hook           /* (Thumb; "bl" gets a jump with a fixed address) */
    add sp, sp, #8
    pop {r4, pc}

    .balign 4
layouts:
    .word 0xffff0d60, 0xffff4441, 0xffff12e4, 0xffff2368, 0xffff178c, 0xffff3385, 0xffff4f71, 0xffff4efd
    .word 0xffff0d64, 0xffff4491, 0xffff12e8, 0xffff23c4, 0xffff179c, 0xffff33d1, 0xffff4fc1, 0xffff4f4d
    .word 0xffff0d80, 0xffff4661, 0xffff131c, 0xffff2584, 0xffff17e8, 0xffff35a1, 0xffff5199, 0xffff5125
/* IOS 9; 12 to 22. Here "read" is that of the next IOS' file; the last two aren't used */
old_layouts:
    .word 0xffff0d58, 0xffff3ef5, 0xffff12b0, 0xffff1f68, 0xffff13a4, 0xffff2e05, 0, 0
    .word 0xffff0d58, 0xffff3f1d, 0xffff12b0, 0xffff1f88, 0xffff13a4, 0xffff2e2d, 0, 0
    .ltorg
