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

/**
 * @brief 从已映射 PE 的实际可选头布局读取导出表视图。
 * @param image 已映射映像的基址。
 * @return 借用映像内各表的视图，table 为 NULL 表示没有导出目录。
 */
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

/**
 * @brief 读取导出名称表中指定项的字符串。
 * @param exports 导出表视图。
 * @param name_index 名称指针表的零基索引。
 * @return 映像中以 NUL 结尾的借用名称。
 */
static inline const char *pe_export_name(const pe_exports_t *exports, DWORD name_index)
{
    return (const char *)exports->image + exports->names[name_index];
}

/**
 * @brief 按导出目录范围识别转发项。
 * @param exports 提供导出目录位置和大小的视图。
 * @param rva 导出地址表中的 RVA。
 * @return RVA 位于导出目录内时为 true。
 */
static inline bool pe_export_is_forwarder(const pe_exports_t *exports, DWORD rva)
{
    return rva - exports->directory.VirtualAddress < exports->directory.Size;
}

/**
 * @brief 将直接导出项的 RVA 转为进程内地址。
 * @param exports 导出项所属的映像视图。
 * @param rva 导出地址表中的 RVA。
 * @return 借用到映像卸载的地址，空项或转发项返回 NULL。
 */
static inline const BYTE *pe_export_direct(const pe_exports_t *exports, DWORD rva)
{
    return rva && !pe_export_is_forwarder(exports, rva) ? exports->image + rva : NULL;
}

/**
 * @brief 按精确名称寻找直接导出，可在 AMD64 ntdll 绑定系统或 CRT 入口前调用。
 * @param image 借用的已映射 PE。
 * @param name 以 NUL 结尾的目标导出名，按字节区分大小写。
 * @return 借用到映像卸载的导出地址，无匹配的直接导出时返回 NULL。
 */
static inline const BYTE *pe_export_find_direct(const BYTE *image, const char *name)
{
    pe_exports_t exports = pe_exports_open(image);
    if (exports.table == NULL) return NULL;
    for (DWORD i = 0; i < exports.table->NumberOfNames; ++i) {
        const char *candidate = pe_export_name(&exports, i);
        const char *requested = name;
        while (*candidate == *requested) {
            if (*candidate == '\0')
                return pe_export_direct(&exports, exports.functions[exports.ordinals[i]]);
            ++candidate;
            ++requested;
        }
    }
    return NULL;
}

#endif
