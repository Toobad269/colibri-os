#!/usr/bin/env python3
"""Turn the linked ARM64 kernel (ELF) into a flat "Image" file: memory from
address 0 up to the symbol _end, exactly as it must lie in memory (zeros
for .bss included). The first bytes are the header boot.c wrote.

    python3 tools/elf_image.py kernel.elf kernel_2712.img"""
import struct
import sys


def main():
    elf = open(sys.argv[1], "rb").read()
    if elf[:4] != b"\x7fELF" or elf[4] != 2:
        sys.exit("not a 64-bit ELF file")
    phoff, shoff = struct.unpack_from("<QQ", elf, 0x20)
    phentsize, phnum, shentsize, shnum, shstrndx = struct.unpack_from("<HHHHH", elf, 0x36)
    end = None
    # _end from the symbol table
    for i in range(shnum):
        name, typ, flags, addr, off, size, link, info, align, entsize = struct.unpack_from("<IIQQQQIIQQ", elf, shoff + i * shentsize)
        if typ == 2:                                   # SHT_SYMTAB
            stroff = struct.unpack_from("<Q", elf, shoff + link * shentsize + 0x18)[0]
            for k in range(size // 24):
                st_name, st_info, st_other, st_shndx, st_value, st_size = struct.unpack_from("<IBBHQQ", elf, off + k * 24)
                n = elf[stroff + st_name:elf.index(b"\0", stroff + st_name)]
                if n == b"_end":
                    end = st_value
    if end is None:
        sys.exit("no _end symbol")
    image = bytearray(end)
    for i in range(phnum):
        typ, flags, off, vaddr, paddr, filesz, memsz, align = struct.unpack_from("<IIQQQQQQ", elf, phoff + i * phentsize)
        if typ == 1 and filesz:                        # PT_LOAD
            if vaddr + filesz > end:
                sys.exit("a segment lies behind _end")
            image[vaddr:vaddr + filesz] = elf[off:off + filesz]
    if image[56:60] != b"ARM\x64":
        sys.exit("the ARM64 Image header is missing")
    open(sys.argv[2], "wb").write(image)


if __name__ == "__main__":
    main()
