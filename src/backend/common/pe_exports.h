#ifndef WINUC_PE_EXPORTS_H
#define WINUC_PE_EXPORTS_H

#include "common.h"

/* The mapped image owns all pointers. table == NULL means no export directory. */
typedef struct pe_exports {
    const BYTE *image;
    IMAGE_DATA_DIRECTORY directory;
    const IMAGE_EXPORT_DIRECTORY *table;
    const DWORD *functions;
    const DWORD *names;
    const WORD *ordinals;
} pe_exports_t;

static inline pe_exports_t pe_exports_open(const BYTE *image)
{
    const IMAGE_DOS_HEADER *dos = (const void *)image;
    const BYTE *optional = image + dos->e_lfanew + sizeof(DWORD) + sizeof(IMAGE_FILE_HEADER);
    WORD magic = 0;
    __builtin_memcpy(&magic, optional, sizeof(magic));
    size_t offset = magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC
        ? offsetof(IMAGE_OPTIONAL_HEADER32, DataDirectory)
        : offsetof(IMAGE_OPTIONAL_HEADER64, DataDirectory);
    pe_exports_t exports = {.image = image};
    __builtin_memcpy(&exports.directory,
        optional + offset + IMAGE_DIRECTORY_ENTRY_EXPORT * sizeof(exports.directory),
        sizeof(exports.directory));
    if (exports.directory.VirtualAddress == 0) return exports;

    const IMAGE_EXPORT_DIRECTORY *table = (const void *)(image + exports.directory.VirtualAddress);
    exports.table = table;
    exports.functions = (const void *)(image + table->AddressOfFunctions);
    exports.names = (const void *)(image + table->AddressOfNames);
    exports.ordinals = (const void *)(image + table->AddressOfNameOrdinals);
    return exports;
}

static inline const char *pe_export_name(const pe_exports_t *exports, DWORD name_index)
{
    return (const char *)exports->image + exports->names[name_index];
}

static inline bool pe_export_is_forwarder(const pe_exports_t *exports, DWORD rva)
{
    return rva - exports->directory.VirtualAddress < exports->directory.Size;
}

static inline const BYTE *pe_export_direct(const pe_exports_t *exports, DWORD rva)
{
    return rva && !pe_export_is_forwarder(exports, rva) ? exports->image + rva : NULL;
}

/* Used before AMD64 ntdll binds any callable system or CRT entry. */
static inline const BYTE *pe_export_find_direct(const pe_exports_t *exports, const char *name)
{
    if (exports->table == NULL) return NULL;
    for (DWORD i = 0; i < exports->table->NumberOfNames; ++i) {
        const char *candidate = pe_export_name(exports, i);
        const char *requested = name;
        while (*candidate == *requested) {
            if (*candidate == '\0')
                return pe_export_direct(exports, exports->functions[exports->ordinals[i]]);
            ++candidate;
            ++requested;
        }
    }
    return NULL;
}

#endif
