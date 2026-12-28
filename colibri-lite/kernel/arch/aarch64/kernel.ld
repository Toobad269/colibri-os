/* Colibri Lite -- how the ARM64 kernel is laid out. Linked for address 0;
   boot.c moves every address to where the firmware really put us (the
   list .rela.dyn). The whole image, zeros included, is in the file: the
   Pi firmware puts the initramfs right behind the file ("followkernel"). */
ENTRY(_start)
SECTIONS
{
    . = 0;
    _start_image = .;
    _text_start = .;                       /* the code: nls.c checks it never changes */
    .head.text : { KEEP(*(.head.text)) }
    .text : { *(.text .text.*) }
    _text_end = .;
    . = ALIGN(4096);
    .rodata : { *(.rodata .rodata.*) }
    .data.rel.ro : { *(.data.rel.ro .data.rel.ro.*) }
    .got : { *(.got .got.*) }
    .data : { *(.data .data.*) }
    . = ALIGN(8);
    .rela.dyn : { __rela_start = .; *(.rela.dyn) *(.rela.*) __rela_end = .; }
    .dynamic : { *(.dynamic) }
    .dynsym : { *(.dynsym) }
    .dynstr : { *(.dynstr) }
    .hash : { *(.hash) }
    .gnu.hash : { *(.gnu.hash) }
    . = ALIGN(4096);
    .bss : { *(.bss .bss.*) *(COMMON) }
    . = ALIGN(4096);
    _end = .;
    _image_size = _end - _start_image;
    /DISCARD/ : { *(.comment) *(.note*) *(.interp) *(.eh_frame*) }
}
