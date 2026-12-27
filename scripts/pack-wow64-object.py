"""Relocate an AMD64 COFF object through the PE32 image linker."""

import struct
import sys
from pathlib import Path


# 功能：转换 AMD64 COFF 的承载节、重定位项及外部符号，使 PE32 链接器可以链接该对象。
# 参数 source：输入的 AMD64 COFF 对象路径，也是命令行第一个位置参数。
# 参数 output：供 PE32 链接器使用的输出对象路径，也是命令行第二个位置参数。
def pack(source, output):
    data = bytearray(source.read_bytes())
    section_count, _, symbols, symbol_count = struct.unpack_from("<HIII", data, 2)
    strings = symbols + 18 * symbol_count
    strings_size, = struct.unpack_from("<I", data, strings)
    names = bytearray(data[strings + 4:strings + strings_size])

    struct.pack_into("<H", data, 0, 0x14C)  # IMAGE_FILE_MACHINE_I386
    sections = {
        b".text": b".w64text",
        b".text$mn": b".w64text",  # ml64's .code section.
        b".pdata": b".w64pd$M",
        b".xdata": b".w64xd",
    }
    # AMD64 static graph pointers refer to this PE32 image. The PE32 loader
    # relocates their low DWORD; the generated high DWORD stays zero.
    relocations = {0: 0, 1: 6, 2: 6, 3: 7, **dict.fromkeys(range(4, 10), 0x14)}
    for index in range(section_count):
        header = 20 + index * 40
        name = bytes(data[header:header + 8]).rstrip(b"\0")
        if name in sections:
            data[header:header + 8] = sections[name].ljust(8, b"\0")
        raw, relocs = struct.unpack_from("<II", data, header + 20)
        count, = struct.unpack_from("<H", data, header + 32)
        for offset in range(relocs, relocs + count * 10, 10):
            address, _, kind = struct.unpack_from("<IIH", data, offset)
            struct.pack_into("<H", data, offset + 8, relocations[kind])
            if 5 <= kind <= 9:  # AMD64 REL32_1 through REL32_5 carry a bias.
                addend, = struct.unpack_from("<I", data, raw + address)
                struct.pack_into("<I", data, raw + address, (addend - (kind - 4)) & 0xFFFFFFFF)

    private = {b"memcpy", b"memset", b"__C_specific_handler", b"__chkstk", b"_fltused"}
    index = 0
    while index < symbol_count:
        entry = symbols + 18 * index
        storage, auxiliary = data[entry + 16:entry + 18]
        if data[entry:entry + 8] == b"@feat.00":
            flags, = struct.unpack_from("<I", data, entry + 8)
            struct.pack_into("<I", data, entry + 8, flags | 1)  # No PE32 SEH handlers.
        if storage == 2:  # IMAGE_SYM_CLASS_EXTERNAL
            inline, name_offset = struct.unpack_from("<II", data, entry)
            if inline:
                name = bytes(data[entry:entry + 8]).rstrip(b"\0")
            else:
                start = strings + name_offset
                name = bytes(data[start:data.index(0, start)])
            struct.pack_into("<II", data, entry, 0, 4 + len(names))
            prefix = b"_wow64_native_" if name in private else b"_"
            names.extend(prefix + name + b"\0")
        index += 1 + auxiliary

    output.write_bytes(data[:strings] + struct.pack("<I", 4 + len(names)) + names)


if __name__ == "__main__":
    pack(Path(sys.argv[1]), Path(sys.argv[2]))
