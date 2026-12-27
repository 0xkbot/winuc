"""Create the elevated Windows Python executable used by WinUc."""

import argparse
import ctypes
from ctypes import wintypes
from pathlib import Path
import shutil
import struct
import tempfile
from xml.dom import minidom


MANIFEST = 24
PROCESS_MANIFEST = 1
LOAD_LIBRARY_AS_DATAFILE = 0x00000002
LOAD_LIBRARY_AS_IMAGE_RESOURCE = 0x00000020
IMAGE_FILE_MACHINE_I386 = 0x014C
IMAGE_DLLCHARACTERISTICS_NX_COMPAT = 0x0100
IMAGE_REL_BASED_ABSOLUTE = 0
IMAGE_REL_BASED_HIGHLOW = 3
X86_HOST_IMAGE_BASE = 0x20000000
COFF_HEADER_SIZE = 20
SECTION_HEADER_SIZE = 40
PE32_IMAGE_BASE_OFFSET = 28
DLL_CHARACTERISTICS_OFFSET = 70
PE32_BASE_RELOCATION_DIRECTORY_OFFSET = 96 + 5 * 8
BASE_RELOCATION_HEADER_SIZE = 8
TRUST_NAMESPACE = "urn:schemas-microsoft-com:asm.v3"

kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
language_callback = ctypes.WINFUNCTYPE(
    wintypes.BOOL, wintypes.HMODULE, ctypes.c_void_p, ctypes.c_void_p, wintypes.WORD, wintypes.LPARAM
)
kernel32.LoadLibraryExW.argtypes = (wintypes.LPCWSTR, wintypes.HANDLE, wintypes.DWORD)
kernel32.LoadLibraryExW.restype = wintypes.HMODULE
kernel32.EnumResourceLanguagesW.argtypes = (
    wintypes.HMODULE, ctypes.c_void_p, ctypes.c_void_p, language_callback, wintypes.LPARAM
)
kernel32.FindResourceExW.argtypes = (
    wintypes.HMODULE, ctypes.c_void_p, ctypes.c_void_p, wintypes.WORD
)
kernel32.FindResourceExW.restype = wintypes.HRSRC
kernel32.LoadResource.argtypes = (wintypes.HMODULE, wintypes.HRSRC)
kernel32.LoadResource.restype = wintypes.HGLOBAL
kernel32.SizeofResource.argtypes = (wintypes.HMODULE, wintypes.HRSRC)
kernel32.SizeofResource.restype = wintypes.DWORD
kernel32.LockResource.argtypes = (wintypes.HGLOBAL,)
kernel32.LockResource.restype = ctypes.c_void_p
kernel32.FreeLibrary.argtypes = (wintypes.HMODULE,)
kernel32.BeginUpdateResourceW.argtypes = (wintypes.LPCWSTR, wintypes.BOOL)
kernel32.BeginUpdateResourceW.restype = wintypes.HANDLE
kernel32.UpdateResourceW.argtypes = (
    wintypes.HANDLE, ctypes.c_void_p, ctypes.c_void_p, wintypes.WORD, ctypes.c_void_p, wintypes.DWORD
)
kernel32.EndUpdateResourceW.argtypes = (wintypes.HANDLE, wintypes.BOOL)


# 功能：读取各语言的进程清单并将执行级别设为 requireAdministrator。
# 参数 source：作为模板的 Windows Python 可执行文件路径。
# 返回：从 Windows 资源语言 ID 到 UTF-8 清单字节的映射。
def elevated_manifests(source):
    module = kernel32.LoadLibraryExW(
        str(source), None, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE
    )
    if not module:
        raise ctypes.WinError(ctypes.get_last_error())
    languages = []

    # 功能：收集当前进程清单的一个语言 ID，通知 Windows 继续枚举。
    # 参数 _module、_type、_name：Windows 传入的模块句柄、资源类型和资源 ID，本回调不使用。
    # 参数 language：当前进程清单的资源语言 ID。
    # 参数 _data：枚举调用传入的应用数据，本回调不使用。
    @language_callback
    def collect_language(_module, _type, _name, language, _data):
        languages.append(language)
        return True

    try:
        if not kernel32.EnumResourceLanguagesW(module, MANIFEST, PROCESS_MANIFEST, collect_language, 0):
            raise ctypes.WinError(ctypes.get_last_error())
        manifests = {}
        for language in languages:
            resource = kernel32.FindResourceExW(module, MANIFEST, PROCESS_MANIFEST, language)
            if not resource:
                raise ctypes.WinError(ctypes.get_last_error())
            data = kernel32.LoadResource(module, resource)
            if not data:
                raise ctypes.WinError(ctypes.get_last_error())
            raw = ctypes.string_at(kernel32.LockResource(data), kernel32.SizeofResource(module, resource))
            with minidom.parseString(raw) as manifest:
                level = manifest.getElementsByTagNameNS(TRUST_NAMESPACE, "requestedExecutionLevel")[0]
                level.setAttribute("level", "requireAdministrator")
                manifests[language] = manifest.toxml(encoding="utf-8")
        return manifests
    finally:
        kernel32.FreeLibrary(module)


# 功能：按资源语言更新目标文件的进程清单并提交资源修改。
# 参数 executable：写入清单的宿主可执行文件路径。
# 参数 manifests：从资源语言 ID 到待写入清单字节的映射。
def write_manifests(executable, manifests):
    update = kernel32.BeginUpdateResourceW(str(executable), False)
    if not update:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        for language, raw in manifests.items():
            if not kernel32.UpdateResourceW(update, MANIFEST, PROCESS_MANIFEST, language, raw, len(raw)):
                raise ctypes.WinError(ctypes.get_last_error())
    except BaseException:
        kernel32.EndUpdateResourceW(update, True)
        raise
    if not kernel32.EndUpdateResourceW(update, False):
        raise ctypes.WinError(ctypes.get_last_error())


# 功能：按 PE32 基址重定位表调整地址引用，并写入宿主的首选基址。
# 参数 image：就地修改的 PE32 文件字节缓冲区。
# 参数 optional_header、section_table：可选头和节表在文件中的字节偏移。
# 参数 section_count：节表包含的节数。
def rebase_x86_image(image, optional_header, section_table, section_count):
    base_offset = optional_header + PE32_IMAGE_BASE_OFFSET
    old_base, = struct.unpack_from("<I", image, base_offset)
    if old_base == X86_HOST_IMAGE_BASE:
        return

    directory = optional_header + PE32_BASE_RELOCATION_DIRECTORY_OFFSET
    relocation_rva, relocation_size = struct.unpack_from("<II", image, directory)
    if not relocation_size:
        raise ValueError("The x86 Python image has no base relocations.")

    sections = [
        struct.unpack_from("<III", image, section_table + index * SECTION_HEADER_SIZE + 12)
        for index in range(section_count)
    ]

    # 功能：将映射到节原始数据的 RVA 转换成文件偏移。
    # 参数 rva：相对映像基址的地址，以字节为单位。
    # 返回：该地址对应的文件字节偏移。
    def file_offset(rva):
        for section_rva, raw_size, raw_offset in sections:
            if section_rva <= rva < section_rva + raw_size:
                return raw_offset + (rva - section_rva)
        raise ValueError(f"PE RVA {rva:#x} has no file data.")

    delta = X86_HOST_IMAGE_BASE - old_base
    block = file_offset(relocation_rva)
    end = block + relocation_size
    while block < end:
        page_rva, block_size = struct.unpack_from("<II", image, block)
        count = (block_size - BASE_RELOCATION_HEADER_SIZE) // 2
        entries = struct.unpack_from(f"<{count}H", image, block + BASE_RELOCATION_HEADER_SIZE)
        for entry in entries:
            kind = entry >> 12
            if kind == IMAGE_REL_BASED_ABSOLUTE:
                continue
            if kind != IMAGE_REL_BASED_HIGHLOW:
                raise ValueError(f"Unsupported x86 Python base relocation type {kind}.")
            target = file_offset(page_rva + (entry & 0xFFF))
            address, = struct.unpack_from("<I", image, target)
            struct.pack_into("<I", image, target, (address + delta) & 0xFFFFFFFF)
        block += block_size

    struct.pack_into("<I", image, base_offset, X86_HOST_IMAGE_BASE)


# 功能：为 x86 宿主设置首选基址并清除 NX_COMPAT 标志。
# 参数 executable：待处理的 Windows Python 宿主可执行文件路径。
def configure_x86_image(executable):
    image = bytearray(executable.read_bytes())
    pe_offset, = struct.unpack_from("<I", image, 0x3C)
    coff_header = pe_offset + 4
    machine, section_count = struct.unpack_from("<HH", image, coff_header)
    if machine != IMAGE_FILE_MACHINE_I386:
        return

    optional_header = coff_header + COFF_HEADER_SIZE
    optional_size, = struct.unpack_from("<H", image, coff_header + 16)
    rebase_x86_image(image, optional_header, optional_header + optional_size, section_count)

    offset = optional_header + DLL_CHARACTERISTICS_OFFSET
    characteristics, = struct.unpack_from("<H", image, offset)
    struct.pack_into("<H", image, offset, characteristics & ~IMAGE_DLLCHARACTERISTICS_NX_COMPAT)
    executable.write_bytes(image)


# 功能：复制 Windows Python，写入提升清单，再按目标位数完成宿主配置。
# 命令行参数 python：作为模板的 Windows Python 可执行文件路径。
# 命令行参数 --output：宿主输出路径，默认在模板同目录写入 python-host.exe。
def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("python", type=Path)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    source = args.python.resolve()
    output = args.output or source.with_name("python-host.exe")
    manifests = elevated_manifests(source)
    with tempfile.TemporaryDirectory(dir=output.parent) as directory:
        staged = Path(directory) / output.name
        shutil.copyfile(source, staged)
        write_manifests(staged, manifests)
        configure_x86_image(staged)
        staged.replace(output)


if __name__ == "__main__":
    main()
