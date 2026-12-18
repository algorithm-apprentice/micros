OUTPUT_ARCH(riscv)
ENTRY(_start)

PHDRS
{
    text PT_LOAD FLAGS(5);
    rodata PT_LOAD FLAGS(4);
    writable PT_LOAD FLAGS(6);
}

SECTIONS
{
    . = 0xffffffff80000000;
    . = ALIGN(4096);
    __kernel_start = .;
    __kernel_text_start = .;

    .text : AT(0x80200000) ALIGN(16)
    {
        KEEP(*(.text.boot))
        *(.text .text.*)
    } :text

    . = ALIGN(4096);
    __kernel_text_end = .;
    __kernel_rodata_start = .;

    .rodata : AT(0x80200000 + (ADDR(.rodata) - __kernel_start)) ALIGN(16)
    {
        *(.rodata .rodata.*)
    } :rodata

    . = ALIGN(4096);
    __kernel_rodata_end = .;
    __kernel_writable_start = .;

    .data : AT(0x80200000 + (ADDR(.data) - __kernel_start)) ALIGN(16)
    {
        *(.data .data.*)
    } :writable

    .bss (NOLOAD) : AT(0x80200000 + (ADDR(.bss) - __kernel_start)) ALIGN(16)
    {
        __bss_start = .;
        *(.bss .bss.*)
        *(COMMON)
        . = ALIGN(8);
        __bss_end = .;
    } :writable

    .stack (NOLOAD) : AT(0x80200000 + (ADDR(.stack) - __kernel_start)) ALIGN(16)
    {
        KEEP(*(.stack))
    } :writable

    .thread_kernel_stacks (NOLOAD) : AT(0x80200000 + (ADDR(.thread_kernel_stacks) - __kernel_start)) ALIGN(4096)
    {
        __thread_kernel_stacks_start = .;
        KEEP(*(.thread_kernel_stacks))
        __thread_kernel_stacks_end = .;
    } :writable

    .trap_stacks (NOLOAD) : AT(0x80200000 + (ADDR(.trap_stacks) - __kernel_start)) ALIGN(16)
    {
        KEEP(*(.trap_stack))
        KEEP(*(.trap_emergency_stack))
    } :writable

    . = ALIGN(4096);
    __kernel_writable_end = .;
    __kernel_end = .;

    /DISCARD/ :
    {
        *(.comment)
        *(.eh_frame .eh_frame.*)
        *(.note .note.*)
    }
}
