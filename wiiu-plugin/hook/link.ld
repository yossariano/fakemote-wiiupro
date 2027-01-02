OUTPUT_FORMAT("elf32-bigarm")
OUTPUT_ARCH(arm)
SECTIONS {
    . = 0x139A4000;
    .all : { *(.head) *(.text*) *(.rodata*) . = ALIGN(4); blob_end = .; }
    .pay : { *(.payload) . = ALIGN(32); all_end = .; }
    BLOB_SIZE = blob_end - blob_start;
    blob_size = ABSOLUTE(BLOB_SIZE);
    ALL_SIZE = all_end - blob_start;
    /* (the page before is where start() maps the registers) */
    ASSERT(ALL_SIZE <= 0xC000, "too big for its place")
    .no : { *(.data*) *(.bss*) *(.got*) }
    ASSERT(SIZEOF(.no) == 0, "no data of its own")
}
