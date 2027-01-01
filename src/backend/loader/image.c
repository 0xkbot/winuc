#include "qemu/osdep.h"
#include "uc_priv.h"
#include "image.h"
#include <wchar.h>
#include "backend/common/common.h"
#include "backend/common/trace.h"
#include "backend/runtime/api/module.h"
#include "backend/runtime/handler/process.h"
#include "backend/runtime/memory/memory.h"
#include "backend/runtime/thread.h"

gaddr_t runtime_image_module = 0;
const wchar_t * runtime_image_path = NULL;

/**
 * @brief 临时授予映像内存写权限，写入后沿当前帧恢复原保护。
 * @param target 要更新的映像地址。
 * @param value 本次复制借用的数据区。
 * @param size 写入长度，单位为字节。
 */
static void image_write(void * target, const void * value, uint64_t size)
{
    DWORD old = 0;
    if (!VirtualProtect(target, (SIZE_T)size, PAGE_READWRITE, &old))
        trace_failure_fatal("runtime_failure operation=VirtualProtect(image write) error=%u", (unsigned)GetLastError());
    __try {
        memcpy(target, value, (size_t)size);
    } __finally {
        DWORD ignored = 0;
        DWORD restore = old | ((old & 0xf0) ? PAGE_TARGETS_NO_UPDATE : 0);
        if (!VirtualProtect(target, (SIZE_T)size, restore, &ignored))
            trace_failure_fatal("runtime_failure operation=VirtualProtect(image restore) error=%u", (unsigned)GetLastError());
    }
}

/**
 * @brief 将重定位涉及的 RVA 转为已映射映像或文件视图中的地址。
 * @param base 映像或文件视图的实际基址。
 * @param file_nt 文件模式下供 RVA 换算使用的 PE 头，NULL 表示按已映射映像取址。
 * @param file_size 文件视图的总字节数，映像模式不使用。
 * @param rva 需要定位的映像相对地址。
 * @param size 该项需占用的字节数。
 * @return 借用到映像或视图解除映射的地址，文件视图不能覆盖请求区间时返回 NULL。
 */
static BYTE * reloc_at(gaddr_t base, const IMAGE_NT_HEADERS * file_nt, uint64_t file_size,
    uint64_t rva, size_t size)
{
    BYTE * bytes = (BYTE *)(uintptr_t)base;
    if (!file_nt) return bytes + rva;
    uint64_t offset = rva;
    uint64_t limit = file_nt->OptionalHeader.SizeOfHeaders;
    if (rva >= limit) {
        const IMAGE_SECTION_HEADER * sections = IMAGE_FIRST_SECTION(file_nt);
        WORD index = 0;
        for (; index < file_nt->FileHeader.NumberOfSections; ++index) {
            const IMAGE_SECTION_HEADER * section = &sections[index];
            limit = (uint64_t)section->VirtualAddress + section->SizeOfRawData;
            if (rva >= section->VirtualAddress && rva < limit) {
                offset = section->PointerToRawData + (rva - section->VirtualAddress);
                break;
            }
        }
        if (index == file_nt->FileHeader.NumberOfSections) return NULL;
    }
    return size <= limit - rva && offset <= file_size && size <= file_size - offset
        ? bytes + offset : NULL;
}

/**
 * @brief 应用基址重定位目录里的 HIGHLOW 和 DIR64 条目。
 * @param base 待改写的映像或文件视图基址。
 * @param file_nt 供 RVA 换算使用的 PE 文件头，NULL 表示操作已映射映像。
 * @param file_size 文件视图的总字节数，映像模式不使用。
 * @param dir 提供基址重定位表 RVA 和大小的目录项。
 * @param delta 待加到各条目原值上的基址差。
 * @return 重定位目录处理完成时为 true，文件视图无法处理对应记录或区间时为 false。
 */
static bool reloc_apply(gaddr_t base, const IMAGE_NT_HEADERS * file_nt, uint64_t file_size,
    const IMAGE_DATA_DIRECTORY * dir, uint64_t delta)
{
    for (DWORD offset = 0; offset < dir->Size;) {
        uint64_t rva = (uint64_t)dir->VirtualAddress + offset;
        const IMAGE_BASE_RELOCATION * block = (const IMAGE_BASE_RELOCATION *)reloc_at(
            base, file_nt, file_size, rva, sizeof(*block));
        if (file_nt && !block) return false;
        DWORD block_size = block->SizeOfBlock;
        DWORD page = block->VirtualAddress;
        if (file_nt && (block_size < sizeof(*block) || block_size > dir->Size - offset)) return false;
        DWORD count = (block_size - sizeof(*block)) / sizeof(WORD);
        const WORD * entries = (const WORD *)reloc_at(base, file_nt, file_size,
            rva + sizeof(*block), count * sizeof(*entries));
        if (file_nt && count && !entries) return false;
        for (DWORD i = 0; i < count; ++i) {
            unsigned type = entries[i] >> 12;
            if (type == IMAGE_REL_BASED_HIGHLOW || type == IMAGE_REL_BASED_DIR64) {
                size_t size = type == IMAGE_REL_BASED_HIGHLOW ? sizeof(DWORD) : sizeof(uint64_t);
                BYTE * target = reloc_at(base, file_nt, file_size,
                    (uint64_t)page + (entries[i] & 0xfff), size);
                if (file_nt && !target) return false;
                if (type == IMAGE_REL_BASED_HIGHLOW) {
                    DWORD value = 0;
                    memcpy(&value, target, sizeof(value));
                    value += (DWORD)delta;
                    if (file_nt) memcpy(target, &value, sizeof(value));
                    else image_write(target, &value, sizeof(value));
                } else {
                    uint64_t value = 0;
                    memcpy(&value, target, sizeof(value));
                    value += delta;
                    if (file_nt) memcpy(target, &value, sizeof(value));
                    else image_write(target, &value, sizeof(value));
                }
            }
        }
        offset += block_size;
    }
    return true;
}

/**
 * @brief 补充实际装载的 EXE 所需的重定位，并把实际基址写入 PE 头。
 * @param base Windows 交付的映像实际基址。
 * @return 本次是否为 EXE 应用了非零基址差。
 */
static bool image_relocate(gaddr_t base)
{
    BYTE * image = (BYTE *)(uintptr_t)base;
    IMAGE_NT_HEADERS * nt = (IMAGE_NT_HEADERS *)(image + ((IMAGE_DOS_HEADER *)image)->e_lfanew);
    uint64_t delta = base - nt->OptionalHeader.ImageBase;
    bool relocated = delta && !(nt->FileHeader.Characteristics & IMAGE_FILE_DLL);
    if (relocated) reloc_apply(base, NULL, 0, &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC], delta);
#if defined(_WIN64)
    ULONGLONG address = base;
#else
    DWORD address = (DWORD)base;
#endif
    image_write(&nt->OptionalHeader.ImageBase, &address, sizeof(address));
    return relocated;
}

/**
 * @brief 通过 Windows 装载实际依赖并将导入地址写入样本 IAT。
 * @details 依赖初始化可阻塞或回调，无后端锁、非 VEH。
 * @param base 要绑定导入的样本实际基址。
 * @param[out] deps 接收成功取得的模块引用，容量覆盖导入描述符数。
 * @param[in,out] count 已记录的引用数，每次取得模块即推进，失败时仍供调用方归还引用。
 * @param stop_requested 由本次构造持有，系统依赖调用实际返回后读取。
 * @return 全部绑定完成时为 UC_ERR_OK，实际失败或构造中断时为 UC_ERR_MAP。
 */
static uc_err image_bind(uintptr_t base, gaddr_t *deps, uint64_t *count, const bool *stop_requested)
{
    BYTE * image = (BYTE *)(uintptr_t)base;
    const IMAGE_NT_HEADERS * nt = (const IMAGE_NT_HEADERS *)(image + ((IMAGE_DOS_HEADER *)image)->e_lfanew);
    DWORD rva = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
    if (!rva) return UC_ERR_OK;
    const IMAGE_IMPORT_DESCRIPTOR * descriptor = (const IMAGE_IMPORT_DESCRIPTOR *)(image + rva);
    for (; descriptor->Name; ++descriptor) {
        HMODULE dependency = LoadLibraryA((const char *)image + descriptor->Name);
        if (!dependency) {
            trace_failure_record("runtime_failure operation=LoadLibraryA(import) error=%u", (unsigned)GetLastError());
            return UC_ERR_MAP;
        }
        deps[(*count)++] = (uintptr_t)dependency;
        if (*stop_requested) return UC_ERR_MAP;
        const IMAGE_THUNK_DATA * source = (const IMAGE_THUNK_DATA *)(image
            + (descriptor->OriginalFirstThunk ? descriptor->OriginalFirstThunk : descriptor->FirstThunk));
        IMAGE_THUNK_DATA * target = (IMAGE_THUNK_DATA *)(image + descriptor->FirstThunk);
        for (; source->u1.AddressOfData; ++source, ++target) {
            const char * name = IMAGE_SNAP_BY_ORDINAL(source->u1.Ordinal)
                ? (const char *)(uintptr_t)IMAGE_ORDINAL(source->u1.Ordinal)
                : (const char *)((const IMAGE_IMPORT_BY_NAME *)(image + source->u1.AddressOfData))->Name;
            FARPROC function = GetProcAddress(dependency, name);
            if (!function) {
                trace_failure_record("runtime_failure operation=GetProcAddress(import) error=%u", (unsigned)GetLastError());
                return UC_ERR_MAP;
            }
            if (*stop_requested) return UC_ERR_MAP;
            uintptr_t value = (uintptr_t)function;
            image_write(&target->u1.Function, &value, sizeof(value));
        }
    }
    return UC_ERR_OK;
}

/**
 * @brief 在装载收尾时按取得顺序的反向归还依赖引用。
 * @param deps 装载过程中已取得的模块引用数组。
 * @param count 本次归还的模块引用个数。
 * @return 固定为零，作为 GUEST 调用实际 ABI 的整数结果。
 */
static uintptr_t image_release_dependencies(gaddr_t *deps, size_t count)
{
    while (count) FreeLibrary((HMODULE)(uintptr_t)deps[--count]);
    return 0;
}

/**
 * @brief 按本构建的 PE 布局定位活动映像的静态 TLS 目录。
 * @param image 已映射 PE 的实际基址。
 * @param nt 同一映像的 NT 头。
 * @return 借用到映像卸载的目录地址，未声明 TLS 目录时为 NULL。
 */
static const IMAGE_TLS_DIRECTORY * image_tls_directory(const BYTE * image, const IMAGE_NT_HEADERS * nt)
{
    DWORD rva = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_TLS].VirtualAddress;
    return rva ? (const IMAGE_TLS_DIRECTORY *)(image + rva) : NULL;
}

/**
 * @brief 取出静态 TLS 目录记录的回调数组地址。
 * @param image 借用的已映射 PE。
 * @param nt 承载 ABI 的 PE 头。
 * @return 回调数组 VA，映像没有目录或回调数组时为零。
 */
static uintptr_t image_tls_callbacks(const BYTE *image, const IMAGE_NT_HEADERS *nt)
{
    const IMAGE_TLS_DIRECTORY *tls = image_tls_directory(image, nt);
    return tls ? (uintptr_t)tls->AddressOfCallBacks : 0;
}

/**
 * @brief 读取样本当前 TLS 目录中的回调数组并按顺序交付通知。
 * @param base 样本实际映像基址，作为模块参数传给各回调。
 * @param reason TLS 回调所接收的 Windows 通知原因。
 * @param reserved 随本次通知原样传给回调的保留参数。
 */
void loader_image_tls_notify(uintptr_t base, DWORD reason, PVOID reserved)
{
    const BYTE * image = (const BYTE *)base;
    const IMAGE_NT_HEADERS * nt = (const IMAGE_NT_HEADERS *)(image + ((const IMAGE_DOS_HEADER *)image)->e_lfanew);
    PIMAGE_TLS_CALLBACK * callbacks = (PIMAGE_TLS_CALLBACK *)image_tls_callbacks(image, nt);
    if (callbacks)
        for (size_t i = 0; callbacks[i]; ++i) callbacks[i]((PVOID)base, reason, reserved);
}

/**
 * @brief 在 Windows 的 TLS 载体通知帧中转交后续通知，初始 PROCESS_ATTACH 由 RUN 交付。
 * @param module Windows 交付的载体模块地址，转交时使用样本基址。
 * @param reason 系统通知原因。
 * @param reserved 原样转交样本回调的系统保留参数。
 */
static void NTAPI image_tls_bridge(PVOID module, DWORD reason, PVOID reserved)
{
    if (reason != DLL_PROCESS_ATTACH)
        loader_image_tls_notify((uintptr_t)runtime_image_module, reason, reserved);
}

/**
 * @brief 同步装载本 ABI 的 TLS 载体，让 Windows 维护样本模板对应的索引和线程块。
 * @details HOST 装载帧调用，无后端锁、非 VEH，文件 IO 和载体装载可阻塞。
 * @param sample 提供样本机器类型与可选头格式的 NT 头。
 * @param sample_tls 样本静态 TLS 目录及其中的模板和索引地址，NULL 表示无需登记。
 * @return 无需登记或载体装载成功时为 true，IO 或装载失败时为 false。
 */
static bool image_tls_register(const IMAGE_NT_HEADERS * sample, const IMAGE_TLS_DIRECTORY * sample_tls)
{
    if (!sample_tls) return true;
    enum { FILE_SIZE = 2048, TEXT_RAW = 512, DATA_RAW = 1024, RELOC_RAW = 1536,
        TEXT_RVA = 0x1000, DATA_RVA = 0x2000, RELOC_RVA = 0x3000, CALLBACK_OFFSET = 128, IMPORT_OFFSET = 384 };
    BYTE file[FILE_SIZE] = {0};
    IMAGE_DOS_HEADER * dos = (IMAGE_DOS_HEADER *)file;
    dos->e_magic = IMAGE_DOS_SIGNATURE;
    dos->e_lfanew = 0x80;
    IMAGE_NT_HEADERS * nt = (IMAGE_NT_HEADERS *)(file + dos->e_lfanew);
    nt->Signature = IMAGE_NT_SIGNATURE;
    nt->FileHeader.Machine = sample->FileHeader.Machine;
    nt->FileHeader.NumberOfSections = 3;
    nt->FileHeader.SizeOfOptionalHeader = sizeof(nt->OptionalHeader);
    nt->FileHeader.Characteristics = IMAGE_FILE_EXECUTABLE_IMAGE | IMAGE_FILE_DLL
#if !defined(_WIN64)
        | IMAGE_FILE_32BIT_MACHINE
#endif
        ;
    nt->OptionalHeader.Magic = sample->OptionalHeader.Magic;
    nt->OptionalHeader.ImageBase = 0x10000000;
    nt->OptionalHeader.AddressOfEntryPoint = TEXT_RVA;
    nt->OptionalHeader.BaseOfCode = TEXT_RVA;
    nt->OptionalHeader.SizeOfCode = 512;
    nt->OptionalHeader.SizeOfInitializedData = 1024;
    nt->OptionalHeader.SectionAlignment = 0x1000;
    nt->OptionalHeader.FileAlignment = 512;
    nt->OptionalHeader.MajorOperatingSystemVersion = 6;
    nt->OptionalHeader.MajorSubsystemVersion = 6;
    nt->OptionalHeader.SizeOfImage = 0x4000;
    nt->OptionalHeader.SizeOfHeaders = 512;
    nt->OptionalHeader.Subsystem = IMAGE_SUBSYSTEM_WINDOWS_CUI;
    nt->OptionalHeader.DllCharacteristics = IMAGE_DLLCHARACTERISTICS_NX_COMPAT | IMAGE_DLLCHARACTERISTICS_DYNAMIC_BASE;
    nt->OptionalHeader.SizeOfStackReserve = 0x100000;
    nt->OptionalHeader.SizeOfStackCommit = 0x1000;
    nt->OptionalHeader.SizeOfHeapReserve = 0x100000;
    nt->OptionalHeader.SizeOfHeapCommit = 0x1000;
    nt->OptionalHeader.NumberOfRvaAndSizes = IMAGE_NUMBEROF_DIRECTORY_ENTRIES;
    nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_TLS] = (IMAGE_DATA_DIRECTORY){DATA_RVA, sizeof(IMAGE_TLS_DIRECTORY)};
    nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT] = (IMAGE_DATA_DIRECTORY){DATA_RVA + IMPORT_OFFSET, sizeof(IMAGE_IMPORT_DESCRIPTOR)};
    nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC] = (IMAGE_DATA_DIRECTORY){RELOC_RVA, 12};
    IMAGE_SECTION_HEADER * sections = IMAGE_FIRST_SECTION(nt);
    memcpy(sections[0].Name, ".text", 5);
    memcpy(sections[1].Name, ".data", 5);
    memcpy(sections[2].Name, ".reloc", 6);
    for (unsigned i = 0; i < 3; ++i) {
        sections[i].Misc.VirtualSize = 512;
        sections[i].VirtualAddress = TEXT_RVA + i * 0x1000;
        sections[i].SizeOfRawData = 512;
        sections[i].PointerToRawData = TEXT_RAW + i * 512;
    }
    sections[0].Characteristics = IMAGE_SCN_CNT_CODE | IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_READ;
    sections[1].Characteristics = IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_WRITE;
    sections[2].Characteristics = IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_DISCARDABLE;
#if defined(_WIN64)
    const BYTE entry[] = {0xb8, 1, 0, 0, 0, 0xc3};
#else
    const BYTE entry[] = {0xb8, 1, 0, 0, 0, 0xc2, 12, 0};
#endif
    memcpy(file + TEXT_RAW, entry, sizeof(entry));
    IMAGE_TLS_DIRECTORY * tls = (IMAGE_TLS_DIRECTORY *)(file + DATA_RAW);
    *tls = *sample_tls;
    tls->AddressOfCallBacks = nt->OptionalHeader.ImageBase + DATA_RVA + CALLBACK_OFFSET;
    uintptr_t callback = (uintptr_t)image_tls_bridge;
    memcpy(file + DATA_RAW + CALLBACK_OFFSET, &callback, sizeof(callback));
    IMAGE_BASE_RELOCATION * relocation = (IMAGE_BASE_RELOCATION *)(file + RELOC_RAW);
    relocation->VirtualAddress = DATA_RVA;
    relocation->SizeOfBlock = 12;
    WORD * entries = (WORD *)(relocation + 1);
#if defined(_WIN64)
    entries[0] = (IMAGE_REL_BASED_DIR64 << 12) | offsetof(IMAGE_TLS_DIRECTORY, AddressOfCallBacks);
#else
    entries[0] = (IMAGE_REL_BASED_HIGHLOW << 12) | offsetof(IMAGE_TLS_DIRECTORY, AddressOfCallBacks);
#endif
    DWORD capacity = GetTempPathW(0, NULL);
    if (!capacity) {
        trace_failure_record("runtime_failure operation=GetTempPathW(TLS) error=%u", (unsigned)GetLastError());
        return false;
    }
    capacity += 64;
    wchar_t * path = common_alloc((uint64_t)capacity * sizeof(wchar_t));
    HANDLE output = INVALID_HANDLE_VALUE;
    bool result = false;
    __try {
        DWORD length = GetTempPathW(capacity, path);
        if (!length) {
            trace_failure_record("runtime_failure operation=GetTempPathW(TLS) error=%u", (unsigned)GetLastError());
            __leave;
        }
        _snwprintf(path + length, capacity - length, L"uc-tls-%lu.dll", GetCurrentProcessId());
        output = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (output == INVALID_HANDLE_VALUE) {
            trace_failure_record("runtime_failure operation=CreateFileW(TLS) error=%u", (unsigned)GetLastError());
            __leave;
        }
        DWORD written = 0;
        if (!WriteFile(output, file, sizeof(file), &written, NULL)) {
            trace_failure_record("runtime_failure operation=WriteFile(TLS) error=%u", (unsigned)GetLastError());
            __leave;
        }
        if (written != sizeof(file)) {
            trace_failure_record("runtime_failure operation=WriteFile(TLS) bytes=%u", (unsigned)written);
            __leave;
        }
        CloseHandle(output);
        output = INVALID_HANDLE_VALUE;
        if (!LoadLibraryW(path)) {
            trace_failure_record("runtime_failure operation=LoadLibraryW(TLS) error=%u", (unsigned)GetLastError());
            __leave;
        }
        result = true;
    } __finally {
        if (output != INVALID_HANDLE_VALUE) CloseHandle(output);
        common_free(path);
    }
    return result;
}

/**
 * @brief 按请求的首选地址转换模块文件的副本，并让 Windows 装载副本。
 * @param path 样本路径，其文件名用于命名副本。
 * @param original 借用的原映像，用于定位实际源文件和 PE 布局。
 * @param base 请求的首选 VA。
 * @param[out] relocated 成功时记录文件副本是否应用了非零基址差。
 * @return 副本的实际映像地址，失败返回零，原映像仍由调用方持有。
 */
static gaddr_t load_preferred(const wchar_t * path, HMODULE original, gaddr_t base, bool * relocated)
{
#if !defined(_WIN64)
    if (base > UINT32_MAX) return 0;
#endif
    HANDLE file = INVALID_HANDLE_VALUE, mapping = NULL, output = INVALID_HANDLE_VALUE;
    BYTE * bytes = NULL;
    wchar_t * source = NULL;
    wchar_t * temporary = NULL;
    gaddr_t result = 0;
    __try {
        DWORD capacity = MAX_PATH;
        for (;;) {
            source = common_alloc((uint64_t)capacity * sizeof(wchar_t));
            DWORD length = GetModuleFileNameW(original, source, capacity);
            if (!length) {
                trace_failure_record("runtime_failure operation=GetModuleFileNameW(preferred source) error=%u", (unsigned)GetLastError());
                __leave;
            }
            if (length < capacity) break;
            common_free(source);
            source = NULL;
            capacity *= 2;
        }
        file = CreateFileW(source, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
            NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (file == INVALID_HANDLE_VALUE) {
            trace_failure_record("runtime_failure operation=CreateFileW(preferred source) error=%u", (unsigned)GetLastError());
            __leave;
        }
        LARGE_INTEGER size = {0};
        if (!GetFileSizeEx(file, &size)) {
            trace_failure_record("runtime_failure operation=GetFileSizeEx(preferred) error=%u", (unsigned)GetLastError());
            __leave;
        }
        mapping = CreateFileMappingW(file, NULL, PAGE_WRITECOPY, 0, 0, NULL);
        if (!mapping) {
            trace_failure_record("runtime_failure operation=CreateFileMappingW(preferred) error=%u", (unsigned)GetLastError());
            __leave;
        }
        bytes = MapViewOfFile(mapping, FILE_MAP_COPY, 0, 0, 0);
        if (!bytes) {
            trace_failure_record("runtime_failure operation=MapViewOfFile(preferred) error=%u", (unsigned)GetLastError());
            __leave;
        }
        const BYTE * image = (const BYTE *)original;
        LONG nt_offset = ((const IMAGE_DOS_HEADER *)image)->e_lfanew;
        const IMAGE_NT_HEADERS * layout = (const IMAGE_NT_HEADERS *)(image + nt_offset);
        IMAGE_NT_HEADERS * nt = (IMAGE_NT_HEADERS *)(bytes + nt_offset);
        uint64_t delta = base - nt->OptionalHeader.ImageBase;
        if (delta && !reloc_apply((uintptr_t)bytes, layout, (uint64_t)size.QuadPart,
            &layout->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC], delta)) {
            trace_failure_record("runtime_failure operation=reloc_apply(preferred) base=0x%llx",
                (unsigned long long)base);
            __leave;
        }
        nt->OptionalHeader.ImageBase = (uintptr_t)base;
        nt->OptionalHeader.DllCharacteristics &= ~(IMAGE_DLLCHARACTERISTICS_DYNAMIC_BASE | IMAGE_DLLCHARACTERISTICS_FORCE_INTEGRITY);
        capacity = GetTempPathW(0, NULL);
        if (!capacity) {
            trace_failure_record("runtime_failure operation=GetTempPathW(preferred) error=%u", (unsigned)GetLastError());
            __leave;
        }
        const wchar_t * filename = wcsrchr(path, L'\\');
        filename = filename ? filename + 1 : path;
        capacity += (DWORD)wcslen(filename) + 64;
        temporary = common_alloc((uint64_t)capacity * sizeof(wchar_t));
        DWORD length = GetTempPathW(capacity, temporary);
        if (!length) {
            trace_failure_record("runtime_failure operation=GetTempPathW(preferred) error=%u", (unsigned)GetLastError());
            __leave;
        }
        _snwprintf(temporary + length, capacity - length, L"uc-%lu", GetCurrentProcessId());
        if (!CreateDirectoryW(temporary, NULL)) {
            DWORD error = GetLastError();
            if (error != ERROR_ALREADY_EXISTS) {
                trace_failure_record("runtime_failure operation=CreateDirectoryW(preferred) error=%u", (unsigned)error);
                __leave;
            }
        }
        length = (DWORD)wcslen(temporary);
        _snwprintf(temporary + length, capacity - length, L"\\%ls", filename);
        output = CreateFileW(temporary, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (output == INVALID_HANDLE_VALUE) {
            trace_failure_record("runtime_failure operation=CreateFileW(preferred) error=%u", (unsigned)GetLastError());
            __leave;
        }
        for (uint64_t offset = 0; offset < (uint64_t)size.QuadPart;) {
            DWORD length_out = (DWORD)(((uint64_t)size.QuadPart - offset > UINT32_MAX) ? UINT32_MAX : (uint64_t)size.QuadPart - offset);
            DWORD written = 0;
            if (!WriteFile(output, bytes + (size_t)offset, length_out, &written, NULL)) {
                trace_failure_record("runtime_failure operation=WriteFile(preferred) error=%u", (unsigned)GetLastError());
                __leave;
            }
            if (!written) {
                trace_failure_record("runtime_failure operation=WriteFile(preferred) bytes=0");
                __leave;
            }
            offset += written;
        }
        CloseHandle(output);
        output = INVALID_HANDLE_VALUE;
        HMODULE module = LoadLibraryExW(temporary, NULL, DONT_RESOLVE_DLL_REFERENCES);
        if (!module) {
            trace_failure_record("runtime_failure operation=LoadLibraryExW(preferred) error=%u", (unsigned)GetLastError());
            __leave;
        }
        result = (uintptr_t)module;
        *relocated = delta != 0;
    } __finally {
        if (output != INVALID_HANDLE_VALUE) CloseHandle(output);
        if (bytes) UnmapViewOfFile(bytes);
        if (mapping) CloseHandle(mapping);
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
        if (source) common_free(source);
        if (temporary) common_free(temporary);
    }
    return result;
}

/**
 * @brief 同步装载或复用 PE 映像，新映像在导入绑定和 TLS 登记完成后发布。
 * @param owner 用于执行受监控导入绑定与依赖收尾的实例。
 * @param path 样本文件的绝对路径。
 * @param base 首选装载 VA，零沿系统装载结果。
 * @return UC_ERR_OK 或装载、绑定返回的 uc_err。
 */
static uc_err image_pe_init(uc_engine *owner, const wchar_t *path, uint64_t base)
{
    bool relocated = false, published = false;
    bool monitor_imports = false;
    bool stop_requested = false;
    gaddr_t module = 0;
    gaddr_t * deps = NULL;
    uint64_t count = 0;
    memory_mapping_t * mapping = NULL;
    uc_err error = UC_ERR_MAP;
    __try {
        module = (uintptr_t)LoadLibraryExW(path, NULL, DONT_RESOLVE_DLL_REFERENCES);
        if (!module) {
            trace_failure_record("runtime_failure operation=LoadLibraryExW(image) error=%u", (unsigned)GetLastError());
            __leave;
        }
        if (base && base != module && module != runtime_image_module) {
            gaddr_t original = module;
            const BYTE * image = (const BYTE *)(uintptr_t)original;
            const IMAGE_NT_HEADERS * layout = (const IMAGE_NT_HEADERS *)(image + ((const IMAGE_DOS_HEADER *)image)->e_lfanew);
            WORD characteristics = layout->OptionalHeader.DllCharacteristics;
            gaddr_t preferred = load_preferred(path, (HMODULE)(uintptr_t)original, base, &relocated);
            if (preferred) {
                module = preferred;
                FreeLibrary((HMODULE)(uintptr_t)original);
                if (module != original && module != runtime_image_module) {
                    BYTE * selected = (BYTE *)(uintptr_t)module;
                    IMAGE_NT_HEADERS * nt = (IMAGE_NT_HEADERS *)(selected + ((IMAGE_DOS_HEADER *)selected)->e_lfanew);
                    image_write(&nt->OptionalHeader.DllCharacteristics, &characteristics, sizeof(characteristics));
                } else {
                    relocated = false;
                }
            }
        }
        if (module == runtime_image_module) {
            error = UC_ERR_OK;
            __leave;
        }
        relocated = image_relocate(module) || relocated;
        BYTE * image = (BYTE *)(uintptr_t)module;
        const IMAGE_NT_HEADERS * nt = (const IMAGE_NT_HEADERS *)(image + ((IMAGE_DOS_HEADER *)image)->e_lfanew);
        const IMAGE_TLS_DIRECTORY * tls = image_tls_directory(image, nt);
        mapping = memory_mapping_prepare(module, nt->OptionalHeader.SizeOfImage);
        DWORD imports = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
        uint64_t capacity = 0;
        if (imports) {
            const IMAGE_IMPORT_DESCRIPTOR * descriptors = (const IMAGE_IMPORT_DESCRIPTOR *)(image + imports);
            while (descriptors[capacity].Name) ++capacity;
        }
        deps = common_alloc(capacity * sizeof(*deps));
        uc_err bind_error = UC_ERR_OK;
        monitor_imports = capacity && api_monitor_modules_enabled();
        if (monitor_imports) {
            const uintptr_t arguments[] = {(uintptr_t)module, (uintptr_t)deps, (uintptr_t)&count,
                (uintptr_t)&stop_requested};
            uintptr_t result = 0;
            bind_error = loader_call_guest(owner, (uintptr_t)image_bind, arguments, 4, &stop_requested, &result);
            if (bind_error == UC_ERR_OK) bind_error = (uc_err)result;
        } else {
            bind_error = image_bind((uintptr_t)module, deps, &count, &stop_requested);
        }
        if (bind_error != UC_ERR_OK) {
            error = bind_error;
            __leave;
        }
        if (!image_tls_register(nt, tls)) __leave;
        size_t length = wcslen(path) + 1;
        wchar_t * original = common_alloc((uint64_t)length * sizeof(wchar_t));
        memcpy(original, path, length * sizeof(wchar_t));
        memory_mapping_publish(mapping);
        mapping = NULL;
        if (!(nt->FileHeader.Characteristics & IMAGE_FILE_DLL) && tls)
            runtime_main_tls_index_address = tls->AddressOfIndex;
        runtime_image_module = module;
        runtime_image_path = original;
        published = true;
        gaddr_t entry = nt->OptionalHeader.AddressOfEntryPoint ? module + nt->OptionalHeader.AddressOfEntryPoint : 0;
        trace_log("映像装载：基址=0x%llx，入口=0x%llx，重定位=%s",
            (unsigned long long)module, (unsigned long long)entry, relocated ? "是" : "否");
        error = UC_ERR_OK;
    } __finally {
        if (!published) {
            if (monitor_imports && count) {
                const uintptr_t arguments[] = {(uintptr_t)deps, (uintptr_t)count};
                loader_call_guest(owner, (uintptr_t)image_release_dependencies, arguments, 2, &stop_requested, NULL);
            } else {
                image_release_dependencies(deps, (size_t)count);
            }
            if (mapping) memory_mapping_discard(mapping);
            if (module) FreeLibrary((HMODULE)(uintptr_t)module);
        }
        if (deps) common_free(deps);
    }
    return error;
}

/**
 * @brief 将已发布 PE 的装载结果交付本实例，主 EXE 同时取得 PEB 身份恢复责任。
 * @param owner 接受映像类型及主模块身份状态的实例。
 * @param[out] info 接收映像实际基址、入口 VA 和 TLS 回调数组地址。
 */
static void image_pe_attach(uc_engine * owner, uc_win_info * info)
{
    gaddr_t module = runtime_image_module;
    const BYTE * image = (const BYTE *)(uintptr_t)module;
    const IMAGE_NT_HEADERS * nt = (const IMAGE_NT_HEADERS *)(image + ((const IMAGE_DOS_HEADER *)image)->e_lfanew);
    info->image_base = module;
    info->entry = nt->OptionalHeader.AddressOfEntryPoint ? module + nt->OptionalHeader.AddressOfEntryPoint : 0;
    info->tls_callbacks = image_tls_callbacks(image, nt);

    bool dll = (nt->FileHeader.Characteristics & IMAGE_FILE_DLL) != 0;
    owner->win_image_kind = dll ? UC_WIN_IMAGE_PE_DLL : UC_WIN_IMAGE_PE_EXE;
    if (!dll) {
        BYTE * peb = (BYTE *)NtCurrentTeb()->ProcessEnvironmentBlock;
#if defined(_WIN64)
        uintptr_t * slot = (uintptr_t *)(peb + 0x10);
#else
        uintptr_t * slot = (uintptr_t *)(peb + 0x08);
#endif
        owner->win_image_identity_slot = slot;
        owner->win_image_identity_original = *slot;
        *slot = (uintptr_t)module;
    }
}

/**
 * @brief 在实例自有的受管内存中装载原始二进制并以实际基址作为入口。
 * @param owner 取得目标内存分配的实例。
 * @param file 外层 HOST 装载帧保持打开的输入文件，读取前将文件位置移回开头。
 * @param base 首选装载 VA，零沿默认分配。
 * @param[out] info 成功时接收实际基址、入口和空 TLS 回调地址。
 * @return UC_ERR_OK 或内存分配返回的 uc_err，文件 IO 失败返回 UC_ERR_MAP。
 */
static uc_err image_raw_init(uc_engine * owner, HANDLE file, uint64_t base, uc_win_info * info)
{
    LARGE_INTEGER size = {0}, zero = {0};
    if (!GetFileSizeEx(file, &size)) {
        trace_failure_record("runtime_failure operation=GetFileSizeEx(raw) error=%u", (unsigned)GetLastError());
        return UC_ERR_MAP;
    }
    if (!SetFilePointerEx(file, zero, NULL, FILE_BEGIN)) {
        trace_failure_record("runtime_failure operation=SetFilePointerEx(raw) error=%u", (unsigned)GetLastError());
        return UC_ERR_MAP;
    }
    uint64_t length = (uint64_t)size.QuadPart;
#if !defined(_WIN64)
    uint64_t reserved = (length + common_allocation_granularity - 1)
        & ~(uint64_t)(common_allocation_granularity - 1);
    if (memory_range_exceeds_pe32(base, reserved)) base = 0;
#endif
    uc_err error = memory_script_allocate(owner, &base, length, UC_PROT_ALL);
    if (error != UC_ERR_OK) return error;
    for (uint64_t offset = 0; offset < length;) {
        DWORD requested = (DWORD)MIN(length - offset, 65536u);
        DWORD read = 0;
        if (!ReadFile(file, (void *)(uintptr_t)(base + offset), requested, &read, NULL)) {
            trace_failure_record("runtime_failure operation=ReadFile(raw) error=%u", (unsigned)GetLastError());
            return UC_ERR_MAP;
        }
        if (!read) {
            trace_failure_record("runtime_failure operation=ReadFile(raw) error=%u", ERROR_HANDLE_EOF);
            return UC_ERR_MAP;
        }
        offset += read;
    }
    info->image_base = base;
    info->entry = base;
    info->tls_callbacks = 0;
    return UC_ERR_OK;
}

/**
 * @brief 解析实际文件路径，复用已发布的 PE，或按文件开头的 MZ 标记选择装载路径。
 * @param owner 接受映像装载结果并取得实例资源的 Uc。
 * @param path 调用方提供的宽字符样本路径。
 * @param base 首选装载 VA，零沿默认分配。
 * @param[out] info 装载成功后接收实际基址、入口及 TLS 回调数组地址。
 * @return UC_ERR_OK 或文件、装载及实例分配路径返回的 uc_err。
 */
uc_err loader_image_init(uc_engine *owner, const wchar_t *path, uint64_t base, uc_win_info *info)
{
    wchar_t * full_path = NULL;
    HANDLE file = INVALID_HANDLE_VALUE;
    uc_err error = UC_ERR_MAP;
    __try {
        DWORD capacity = GetFullPathNameW(path, 0, NULL, NULL);
        if (!capacity) {
            trace_failure_record("runtime_failure operation=GetFullPathNameW error=%u", (unsigned)GetLastError());
            __leave;
        }
        while (true) {
            full_path = common_alloc((uint64_t)capacity * sizeof(wchar_t));
            DWORD length = GetFullPathNameW(path, capacity, full_path, NULL);
            if (!length) {
                trace_failure_record("runtime_failure operation=GetFullPathNameW error=%u", (unsigned)GetLastError());
                __leave;
            }
            if (length < capacity) break;
            common_free(full_path);
            full_path = NULL;
            capacity = length;
        }
        if (runtime_image_path && CompareStringOrdinal(full_path, -1, runtime_image_path, -1, TRUE) == CSTR_EQUAL) {
            image_pe_attach(owner, info);
            error = UC_ERR_OK;
            __leave;
        }
        file = CreateFileW(full_path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (file == INVALID_HANDLE_VALUE) {
            trace_failure_record("runtime_failure operation=CreateFileW(image) error=%u", (unsigned)GetLastError());
            __leave;
        }
        WORD magic = 0;
        DWORD read = 0;
        if (!ReadFile(file, &magic, sizeof(magic), &read, NULL)) {
            trace_failure_record("runtime_failure operation=ReadFile(MZ) error=%u", (unsigned)GetLastError());
            __leave;
        }
        if (read == sizeof(magic) && magic == IMAGE_DOS_SIGNATURE) {
            error = image_pe_init(owner, full_path, base);
            if (error == UC_ERR_OK) image_pe_attach(owner, info);
        } else {
            error = image_raw_init(owner, file, base, info);
            if (error == UC_ERR_OK) owner->win_image_kind = UC_WIN_IMAGE_RAW;
        }
    } __finally {
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
        if (full_path) common_free(full_path);
    }
    return error;
}

/**
 * @brief 将主模块的原地址写回 PEB 并清除本 Uc 的恢复责任。
 * @param owner 持有原 PEB 主模块地址和对应槽位的 Uc，空槽表示未取得该项责任。
 */
void loader_image_detach(uc_engine * owner)
{
    if (owner->win_image_identity_slot) {
        *owner->win_image_identity_slot = owner->win_image_identity_original;
        owner->win_image_identity_slot = NULL;
        owner->win_image_identity_original = 0;
    }
}
