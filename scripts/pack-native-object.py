#!/usr/bin/env python3
"""Carry an AMD64 COFF compilation unit in the PE32 backend link."""
import argparse
import re
import struct


def carry(data, shared, aliases=None, host_aliases=None):
    host_aliases = host_aliases or {}
    aliases = aliases or {}
    result = bytearray(data)
    machine, sections, _, symbols, count, optional, _ = struct.unpack_from('<HHIIIHH', data)
    if machine != 0x8664:
        raise ValueError('native input is not an AMD64 COFF object')
    strings_at = symbols + count * 18
    strings_size, = struct.unpack_from('<I', data, strings_at)
    old_strings = data[strings_at:strings_at + strings_size]
    strings = bytearray(b'\0\0\0\0')
    # Renaming only external symbols preserves each compilation unit's private boundary.
    feature = False
    renamed = {}
    extra_data = bytearray()
    index = 0
    while index < count:
        at = symbols + index * 18
        zeroes, offset = struct.unpack_from('<II', data, at)
        raw = old_strings[offset:old_strings.index(b'\0', offset)] if zeroes == 0 else data[at:at + 8].rstrip(b'\0')
        storage, auxiliary = struct.unpack_from('<BB', data, at + 16)
        if raw == b'@feat.00':
            # This AMD64 carrier has no x86 SEH handlers. Bit 0 describes that
            # fact in its new i386 format; all other compiler feature bits survive.
            value, = struct.unpack_from('<I', result, at + 8)
            struct.pack_into('<I', result, at + 8, value | 1)
            feature = True
        name = raw
        if raw != b'@feat.00' and storage in (2, 105):  # external / weak external
            if raw.decode() in host_aliases:
                name = b'_' + host_aliases[raw.decode()].encode()
            elif raw.decode() in aliases:
                name = b'_winuc_amd64_' + aliases[raw.decode()].encode()
            else:
                name = b'_' + (raw if raw.decode() in shared else b'winuc_amd64_' + raw)
        renamed[raw] = name
        if len(name) <= 8:
            result[at:at + 8] = name.ljust(8, b'\0')
        else:
            struct.pack_into('<II', result, at, 0, len(strings))
            strings += name + b'\0'
        index += 1 + auxiliary
    # PE32 image addresses fit DIR32; ADDR64 retains its zero upper word.
    # REL32_n's additional displacement is carried in the in-place addend.
    for section in range(sections):
        at = 20 + optional + section * 40
        section_name = data[at:at + 8].rstrip(b'\0')
        if section_name.startswith(b'/'):
            offset = int(section_name[1:])
            section_name = old_strings[offset:old_strings.index(b'\0', offset)]
            result[at:at + 8] = (b'/' + str(len(strings)).encode()).ljust(8, b'\0')
            strings += section_name + b'\0'
        if section_name == b'.pdata':
            result[at:at + 8] = b'.w64p$M\0'
        raw_at, reloc_at = struct.unpack_from('<II', data, at + 20)
        if section_name == b'.drectve':
            size, = struct.unpack_from('<I', data, at + 16)
            directives = data[raw_at:raw_at + size]
            def directive_symbol(match):
                raw = match.group(2)
                target = renamed.get(raw, b'_winuc_amd64_' + raw)
                return match.group(1) + target
            directives = re.sub(rb'(/INCLUDE:)([^ \t\r\n]+)', directive_symbol, directives, flags=re.I)
            struct.pack_into('<II', result, at + 16, len(directives), symbols + len(extra_data))
            extra_data += directives

        reloc_count, = struct.unpack_from('<H', data, at + 32)
        flags, = struct.unpack_from('<I', data, at + 36)
        first = 0
        if flags & 0x01000000:
            reloc_count, = struct.unpack_from('<I', data, reloc_at)
            first = 1
        for r in range(first, reloc_count):
            entry = reloc_at + r * 10
            address, _, kind = struct.unpack_from('<IIH', data, entry)
            if kind == 0:
                mapped = 0
            elif kind == 1:  # ADDR64
                mapped = 6
            elif kind == 2:  # ADDR32
                mapped = 6
            elif kind == 3:  # ADDR32NB
                mapped = 7
            elif 4 <= kind <= 9:
                mapped = 0x14
                addend, = struct.unpack_from('<I', result, raw_at + address)
                struct.pack_into('<I', result, raw_at + address, (addend - (kind - 4)) & 0xffffffff)
            elif kind in (10, 11):  # SECTION / SECREL
                mapped = kind
            else:
                raise ValueError(f'unsupported AMD64 COFF relocation {kind:#x}')
            struct.pack_into('<H', result, entry + 8, mapped)
    struct.pack_into('<H', result, 0, 0x14c)
    struct.pack_into('<I', strings, 0, len(strings))
    extra_symbol = b''
    if not feature:
        struct.pack_into('<I', result, 12, count + 1)
        extra_symbol = struct.pack('<8sIhHBB', b'@feat.00', 1, -1, 0, 3, 0)
    struct.pack_into('<I', result, 8, symbols + len(extra_data))
    return result[:symbols] + extra_data + result[symbols:strings_at] + extra_symbol + strings


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('source')
    parser.add_argument('output')
    parser.add_argument('--shared', action='append', default=[])
    parser.add_argument('--native-alias', action='append', default=[])
    parser.add_argument('--host-alias', action='append', default=[])
    args = parser.parse_args()
    with open(args.source, 'rb') as source:
        result = carry(source.read(), set(args.shared), dict(item.split("=", 1) for item in args.native_alias), dict(item.split("=", 1) for item in args.host_alias))
    with open(args.output, 'wb') as output:
        output.write(result)


if __name__ == '__main__':
    main()
