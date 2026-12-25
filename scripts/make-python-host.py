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
DLL_CHARACTERISTICS = 4 + 20 + 70  # PE signature, COFF header, optional header field.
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


def elevated_manifests(source):
    module = kernel32.LoadLibraryExW(
        str(source), None, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE
    )
    if not module:
        raise ctypes.WinError(ctypes.get_last_error())
    languages = []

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


def clear_x86_nx_compat(executable):
    with executable.open("r+b") as image:
        image.seek(0x3C)
        pe_offset, = struct.unpack("<I", image.read(4))
        image.seek(pe_offset + 4)
        machine, = struct.unpack("<H", image.read(2))
        if machine == IMAGE_FILE_MACHINE_I386:
            offset = pe_offset + DLL_CHARACTERISTICS
            image.seek(offset)
            characteristics, = struct.unpack("<H", image.read(2))
            image.seek(offset)
            image.write(struct.pack("<H", characteristics & ~IMAGE_DLLCHARACTERISTICS_NX_COMPAT))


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
        clear_x86_nx_compat(staged)
        staged.replace(output)


if __name__ == "__main__":
    main()
