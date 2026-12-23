#include "common.h"
#include <string.h>

bool pe_export_lookup(gaddr_t base, const char * name, gaddr_t * out)
{
    const unsigned char * image = (const unsigned char *)(uintptr_t)base;
    IMAGE_DOS_HEADER dos = {0};
    memcpy(&dos, image, sizeof(dos));
    const unsigned char * optional = image + dos.e_lfanew + sizeof(DWORD)
        + sizeof(IMAGE_FILE_HEADER);
    WORD magic = 0;
    memcpy(&magic, optional, sizeof(magic));
    size_t directory_offset = magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC
        ? offsetof(IMAGE_OPTIONAL_HEADER32, DataDirectory)
        : offsetof(IMAGE_OPTIONAL_HEADER64, DataDirectory);
    IMAGE_DATA_DIRECTORY directory = {0};
    memcpy(&directory, optional + directory_offset
        + IMAGE_DIRECTORY_ENTRY_EXPORT * sizeof(directory), sizeof(directory));
    if (directory.VirtualAddress == 0 || directory.Size == 0) {
        return false;
    }

    IMAGE_EXPORT_DIRECTORY exports = {0};
    memcpy(&exports, image + directory.VirtualAddress, sizeof(exports));
    for (DWORD i = 0; i < exports.NumberOfNames; ++i) {
        DWORD name_rva = 0;
        memcpy(&name_rva, image + exports.AddressOfNames + i * sizeof(DWORD),
            sizeof(name_rva));
        const char *export_name = (const char *)image + name_rva;
        const char *requested = name;
        while (*export_name && *export_name == *requested) {
            ++export_name; ++requested;
        }
        if (*export_name != *requested) {
            continue;
        }
        WORD ordinal = 0;
        memcpy(&ordinal, image + exports.AddressOfNameOrdinals + i * sizeof(WORD),
            sizeof(ordinal));
        DWORD rva = 0;
        memcpy(&rva, image + exports.AddressOfFunctions + ordinal * sizeof(DWORD),
            sizeof(rva));
        if (rva == 0 || ((uint64_t)rva >= directory.VirtualAddress
            && (uint64_t)rva < (uint64_t)directory.VirtualAddress + directory.Size)) {
            return false;
        }
        *out = base + rva;
        return true;
    }
    return false;
}
