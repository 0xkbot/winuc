"""Read the AMD64 NX input layout from the compiler's COFF output."""

import struct
import sys
from pathlib import Path


def emit_layout(source, output):
    obj = source.read_bytes()
    section_count, = struct.unpack_from("<H", obj, 2)
    layout_section = next(offset for offset in range(20, 20 + section_count * 40, 40)
                          if obj[offset:offset + 8] == b".w64size")
    layout_offset, = struct.unpack_from("<I", obj, layout_section + 20)
    size, alignment = struct.unpack_from("<II", obj, layout_offset)
    output.write_text(f"#define WOW64_NX_INPUT_SIZE {size}\n"
                      f"#define WOW64_NX_INPUT_ALIGN {alignment}\n",
                      encoding="ascii")


if __name__ == "__main__":
    emit_layout(Path(sys.argv[1]), Path(sys.argv[2]))
