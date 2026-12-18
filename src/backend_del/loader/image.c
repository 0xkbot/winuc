/* 样本映像装载；Windows 映射、导入、TLS 数据与线程通知保持 loader 契约。 */
#include "backend/memory/memory.h"
#include "loader.h"
#include "backend/runtime/runtime.h"
#include "backend/trace/trace.h"
#include <string.h>

static HMODULE image_module;
static wchar_t *image_path;
static HMODULE image_previous_main;
static gaddr_t image_tls_index_address;

gaddr_t loader_tls_index_address(void) { return image_tls_index_address; }

static HMODULE *image_peb_base(void)
{
#if defined(_WIN64)
    return (HMODULE *)((BYTE *)__readgsqword(0x60) + 0x10);
#else
    return (HMODULE *)((BYTE *)__readfsdword(0x30) + 0x08);
#endif
}

void loader_image_detach(void)
{
    if (image_previous_main != NULL)
        *image_peb_base() = image_previous_main;
}


static IMAGE_NT_HEADERS *image_nt(uintptr_t base)
{
    return (IMAGE_NT_HEADERS *)(base + (uintptr_t)((IMAGE_DOS_HEADER *)base)->e_lfanew);
}

static IMAGE_DATA_DIRECTORY *image_dir(uintptr_t base, int index)
{
    return &image_nt(base)->OptionalHeader.DataDirectory[index];
}

/* 以 VirtualProtect 取得写权限写入 size 字节后恢复原保护。 */
static void image_write(void *target, const void *value, size_t size)
{
    DWORD old = 0;
    if (!VirtualProtect(target, size, PAGE_READWRITE, &old))
        common_failure_fatal(&(common_failure_t){.operation = "VirtualProtect", .status = GetLastError()});
    memcpy(target, value, size);
    DWORD ignored = 0;
    if (!VirtualProtect(target, size, old, &ignored))
        common_failure_fatal(&(common_failure_t){.operation = "VirtualProtect", .status = GetLastError()});
}

/* 重定位目录的一项写入位置：映射映像为 base + rva；文件映像按节表换算文件偏移（rva 不在任何节的文件数据内时属头部）。 */
typedef struct reloc_target {
    BYTE *base;
    const IMAGE_NT_HEADERS *file_nt; /* NULL：base 为已映射映像 */
} reloc_target_t;

static BYTE *reloc_at(const reloc_target_t *target, DWORD rva)
{
    if (target->file_nt == NULL)
        return target->base + rva;
    const IMAGE_SECTION_HEADER *s = IMAGE_FIRST_SECTION(target->file_nt);
    for (WORD i = 0; i < target->file_nt->FileHeader.NumberOfSections; i++)
        if (rva >= s[i].VirtualAddress && rva - s[i].VirtualAddress < s[i].SizeOfRawData)
            return target->base + s[i].PointerToRawData + (rva - s[i].VirtualAddress);
    return target->base + rva;
}

/* 按重定位目录对整个映像加 delta：HIGHLOW / DIR64 加差值，其余类型（ABSOLUTE 填充项）跳过。
 * 映射映像经 image_write 写入，文件映像直接写缓冲。 */
static void reloc_apply(const reloc_target_t *target, const IMAGE_DATA_DIRECTORY *dir, uintptr_t delta)
{
    DWORD offset = 0;
    while (offset < dir->Size) {
        const IMAGE_BASE_RELOCATION *r = (const IMAGE_BASE_RELOCATION *)reloc_at(target, dir->VirtualAddress + offset);
        const WORD *items = (const WORD *)(r + 1);
        size_t count = (r->SizeOfBlock - sizeof(*r)) / sizeof(WORD);
        for (size_t i = 0; i < count; i++) {
            BYTE *at = reloc_at(target, r->VirtualAddress + (items[i] & 0xFFF));
            switch (items[i] >> 12) {
            case IMAGE_REL_BASED_HIGHLOW: {
                DWORD v = *(DWORD *)at + (DWORD)delta;
                if (target->file_nt == NULL)
                    image_write(at, &v, sizeof(v));
                else
                    memcpy(at, &v, sizeof(v));
                break;
            }
            case IMAGE_REL_BASED_DIR64: {
                ULONGLONG v = *(ULONGLONG *)at + (ULONGLONG)delta;
                if (target->file_nt == NULL)
                    image_write(at, &v, sizeof(v));
                else
                    memcpy(at, &v, sizeof(v));
                break;
            }
            }
        }
        offset += r->SizeOfBlock;
    }
}

/* DLL 已由系统重定位；分析装载的 EXE 才补充重定位。头部记录实际地址。 */
static bool image_relocate(uintptr_t base)
{
    IMAGE_NT_HEADERS *nt = image_nt(base);
    uintptr_t preferred = (uintptr_t)nt->OptionalHeader.ImageBase;
    if (preferred == base)
        return false;
    if ((nt->FileHeader.Characteristics & IMAGE_FILE_DLL) == 0) {
        IMAGE_DATA_DIRECTORY *dir = image_dir(base, IMAGE_DIRECTORY_ENTRY_BASERELOC);
        reloc_target_t target = {(BYTE *)base, NULL};
        reloc_apply(&target, dir, base - preferred);
    }
    image_write(&nt->OptionalHeader.ImageBase, &base, sizeof(nt->OptionalHeader.ImageBase));
    return true;
}

/* 导入绑定：逐描述符 LoadLibraryA 依赖并以 GetProcAddress 填写 IAT。取得的依赖按顺序写入 deps（容量为描述符数），
 * *count 为已取得数；失败时记录一次并返回 false，由调用方逆序释放。 */
static bool image_bind(uintptr_t base, HMODULE *deps, size_t *count)
{
    IMAGE_DATA_DIRECTORY *dir = image_dir(base, IMAGE_DIRECTORY_ENTRY_IMPORT);
    for (IMAGE_IMPORT_DESCRIPTOR *d = (IMAGE_IMPORT_DESCRIPTOR *)(base + dir->VirtualAddress); dir->Size != 0 && d->Name != 0;
         d++) {
        HMODULE module = LoadLibraryA((const char *)(base + d->Name));
        if (module == NULL) {
            common_failure_record(&(common_failure_t){.operation = "LoadLibraryA", .status = GetLastError()});
            return false;
        }
        deps[(*count)++] = module;
        IMAGE_THUNK_DATA *lookup =
            (IMAGE_THUNK_DATA *)(base + (d->OriginalFirstThunk != 0 ? d->OriginalFirstThunk : d->FirstThunk));
        IMAGE_THUNK_DATA *iat = (IMAGE_THUNK_DATA *)(base + d->FirstThunk);
        for (; lookup->u1.AddressOfData != 0; lookup++, iat++) {
            FARPROC fn = NULL;
            if (IMAGE_SNAP_BY_ORDINAL(lookup->u1.Ordinal))
                fn = GetProcAddress(module, (LPCSTR)(uintptr_t)IMAGE_ORDINAL(lookup->u1.Ordinal));
            else
                fn = GetProcAddress(module, ((IMAGE_IMPORT_BY_NAME *)(base + lookup->u1.AddressOfData))->Name);
            if (fn == NULL) {
                common_failure_record(&(common_failure_t){.operation = "GetProcAddress", .status = GetLastError()});
                return false;
            }
            ULONG_PTR value = (ULONG_PTR)fn;
            image_write(&iat->u1.Function, &value, sizeof(value));
        }
    }
    return true;
}

static size_t import_count(uintptr_t base)
{
    IMAGE_DATA_DIRECTORY *dir = image_dir(base, IMAGE_DIRECTORY_ENTRY_IMPORT);
    size_t n = 0;
    if (dir->Size != 0)
        for (IMAGE_IMPORT_DESCRIPTOR *d = (IMAGE_IMPORT_DESCRIPTOR *)(base + dir->VirtualAddress); d->Name != 0; d++)
            n++;
    return n;
}

static size_t put_decimal(wchar_t *out, DWORD value)
{
    wchar_t digits[10];
    size_t n = 0;
    do {
        digits[n++] = (wchar_t)(L'0' + value % 10);
        value /= 10;
    } while (value != 0);
    for (size_t i = 0; i < n; i++)
        out[i] = digits[n - 1 - i];
    return n;
}

/* Windows 的真实 TLS 通知；载体本身原生执行，原样本回调取指由 NX 接管。
 * LoadLibrary 时只让 Windows 建立静态 TLS；初始进程通知由脚本调用；后续通知沿 Windows 真实时序。 */
static void NTAPI image_tls_bridge(PVOID module, DWORD reason, PVOID reserved)
{
    (void)module;
    if (image_module == NULL || reason == DLL_PROCESS_ATTACH)
        return; /* initial notification is explicitly called by the script */
    IMAGE_DATA_DIRECTORY *directory = image_dir((uintptr_t)image_module, IMAGE_DIRECTORY_ENTRY_TLS);
    IMAGE_TLS_DIRECTORY *tls = (IMAGE_TLS_DIRECTORY *)((uintptr_t)image_module + directory->VirtualAddress);
    if (tls->AddressOfCallBacks == 0)
        return;
    for (size_t i = 0;; i++) {
        PIMAGE_TLS_CALLBACK callback = ((PIMAGE_TLS_CALLBACK *)(uintptr_t)tls->AddressOfCallBacks)[i];
        if (callback == NULL)
            break;
        callback(image_module, reason, reserved);
    }
}

/* 正常 DLL 装载拥有样本的静态 TLS；只构造 PE 模板描述，不读写线程 TLS/FLS 槽。
 * Windows 11 22631 x64/WoW64 实测：空 import descriptor 才使本载体登记 TLS；
 * 非零 DllMain 才推动线程回调。模板/index 为外部 VA，只重定位载体内部 callback array VA。
 * 取得的 DLL 引用与临时文件保留进程期；IO/装载实际失败记录一次，由 loader_image_init 回收样本与依赖。 */
static bool image_tls_register(uintptr_t base)
{
    IMAGE_DATA_DIRECTORY *directory = image_dir(base, IMAGE_DIRECTORY_ENTRY_TLS);
    if (directory->Size == 0)
        return true;
    enum { FILE_SIZE = 2048, TEXT_RAW = 512, DATA_RAW = 1024, RELOC_RAW = 1536,
           TEXT_RVA = 0x1000, DATA_RVA = 0x2000, RELOC_RVA = 0x3000, CALLBACK_OFFSET = 128, IMPORT_OFFSET = 384 };
    BYTE file[FILE_SIZE] = {0};
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)file;
    dos->e_magic = IMAGE_DOS_SIGNATURE;
    dos->e_lfanew = sizeof(*dos);
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(file + dos->e_lfanew);
    nt->Signature = IMAGE_NT_SIGNATURE;
#if defined(_WIN64)
    const ULONG_PTR preferred = UINT64_C(0x180000000);
    const WORD relocation_type = IMAGE_REL_BASED_DIR64;
    nt->FileHeader.Machine = IMAGE_FILE_MACHINE_AMD64;
    nt->OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR64_MAGIC;
    static const BYTE entry[] = {0xB8, 1, 0, 0, 0, 0xC3}; /* DllMain: return TRUE */
#else
    const ULONG_PTR preferred = 0x10000000;
    const WORD relocation_type = IMAGE_REL_BASED_HIGHLOW;
    nt->FileHeader.Machine = IMAGE_FILE_MACHINE_I386;
    nt->OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR32_MAGIC;
    static const BYTE entry[] = {0xB8, 1, 0, 0, 0, 0xC2, 12, 0}; /* BOOL WINAPI DllMain(HINSTANCE,DWORD,LPVOID) */
#endif
    nt->FileHeader.NumberOfSections = 3;
    nt->FileHeader.SizeOfOptionalHeader = sizeof(IMAGE_OPTIONAL_HEADER);
    nt->FileHeader.Characteristics = IMAGE_FILE_EXECUTABLE_IMAGE | IMAGE_FILE_DLL | IMAGE_FILE_LARGE_ADDRESS_AWARE;
    nt->OptionalHeader.ImageBase = preferred;
    nt->OptionalHeader.AddressOfEntryPoint = TEXT_RVA;
    nt->OptionalHeader.BaseOfCode = TEXT_RVA;
    nt->OptionalHeader.SizeOfCode = 512;
    nt->OptionalHeader.SizeOfInitializedData = 1024;
    nt->OptionalHeader.SectionAlignment = 4096;
    nt->OptionalHeader.FileAlignment = 512;
    nt->OptionalHeader.MajorOperatingSystemVersion = 6;
    nt->OptionalHeader.MajorSubsystemVersion = 6;
    nt->OptionalHeader.Subsystem = IMAGE_SUBSYSTEM_WINDOWS_CUI;
    nt->OptionalHeader.DllCharacteristics = IMAGE_DLLCHARACTERISTICS_DYNAMIC_BASE | IMAGE_DLLCHARACTERISTICS_NX_COMPAT;
    nt->OptionalHeader.SizeOfImage = 0x4000;
    nt->OptionalHeader.SizeOfHeaders = 512;
    nt->OptionalHeader.SizeOfStackReserve = 1 << 20;
    nt->OptionalHeader.SizeOfStackCommit = 4096;
    nt->OptionalHeader.SizeOfHeapReserve = 1 << 20;
    nt->OptionalHeader.SizeOfHeapCommit = 4096;
    nt->OptionalHeader.NumberOfRvaAndSizes = IMAGE_NUMBEROF_DIRECTORY_ENTRIES;
    nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_TLS] =
        (IMAGE_DATA_DIRECTORY){DATA_RVA, sizeof(IMAGE_TLS_DIRECTORY)};
    nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT] =
        (IMAGE_DATA_DIRECTORY){DATA_RVA + IMPORT_OFFSET, sizeof(IMAGE_IMPORT_DESCRIPTOR)};
    nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC] = (IMAGE_DATA_DIRECTORY){RELOC_RVA, 12};
    IMAGE_SECTION_HEADER *sections = IMAGE_FIRST_SECTION(nt);
    memcpy(sections[0].Name, ".text", 5);
    sections[0].Misc.VirtualSize = sizeof(entry);
    sections[0].VirtualAddress = TEXT_RVA;
    sections[0].SizeOfRawData = 512;
    sections[0].PointerToRawData = TEXT_RAW;
    sections[0].Characteristics = IMAGE_SCN_CNT_CODE | IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_EXECUTE;
    memcpy(sections[1].Name, ".data", 5);
    sections[1].Misc.VirtualSize = 512;
    sections[1].VirtualAddress = DATA_RVA;
    sections[1].SizeOfRawData = 512;
    sections[1].PointerToRawData = DATA_RAW;
    sections[1].Characteristics = IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_WRITE;
    memcpy(sections[2].Name, ".reloc", 6);
    sections[2].Misc.VirtualSize = 12;
    sections[2].VirtualAddress = RELOC_RVA;
    sections[2].SizeOfRawData = 512;
    sections[2].PointerToRawData = RELOC_RAW;
    sections[2].Characteristics = IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_DISCARDABLE;
    memcpy(file + TEXT_RAW, entry, sizeof(entry));
    IMAGE_TLS_DIRECTORY *tls = (IMAGE_TLS_DIRECTORY *)(file + DATA_RAW);
    *tls = *(IMAGE_TLS_DIRECTORY *)(base + directory->VirtualAddress);
    tls->AddressOfCallBacks = preferred + DATA_RVA + CALLBACK_OFFSET;
    PIMAGE_TLS_CALLBACK callback = image_tls_bridge;
    memcpy(file + DATA_RAW + CALLBACK_OFFSET, &callback, sizeof(callback));
    IMAGE_BASE_RELOCATION *block = (IMAGE_BASE_RELOCATION *)(file + RELOC_RAW);
    block->VirtualAddress = DATA_RVA;
    block->SizeOfBlock = 12;
    ((WORD *)(block + 1))[0] = (WORD)((relocation_type << 12) | FIELD_OFFSET(IMAGE_TLS_DIRECTORY, AddressOfCallBacks));

    wchar_t path[MAX_PATH + 32] = {0};
    DWORD length = GetTempPathW(MAX_PATH + 1, path);
    if (length == 0) {
        common_failure_record(&(common_failure_t){.operation = "GetTempPathW", .status = GetLastError()});
        return false;
    }
    memcpy(path + length, L"uc-tls-", 7 * sizeof(wchar_t));
    length += 7;
    length += (DWORD)put_decimal(path + length, GetCurrentProcessId());
    memcpy(path + length, L".dll", 5 * sizeof(wchar_t));
    HANDLE output = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (output == INVALID_HANDLE_VALUE) {
        common_failure_record(&(common_failure_t){.operation = "CreateFileW", .status = GetLastError()});
        return false;
    }
    DWORD written = 0;
    BOOL saved = WriteFile(output, file, sizeof(file), &written, NULL);
    DWORD write_error = GetLastError();
    CloseHandle(output);
    if (!saved) {
        common_failure_record(&(common_failure_t){.operation = "WriteFile", .status = write_error});
        return false;
    }
    if (LoadLibraryW(path) == NULL) {
        common_failure_record(&(common_failure_t){.operation = "LoadLibraryW", .status = GetLastError()});
        return false;
    }
    return true;
}

/* 首选地址请求：文件副本交 Windows 装载，成功即接受实际 HMODULE。
 * 实际 IO / 系统调用失败记录一次并返回 NULL，调用方改用原文件让 Windows 选址。 */
static HMODULE load_preferred(const wchar_t *path, uintptr_t base, bool *relocated)
{
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        common_failure_record(&(common_failure_t){.operation = "CreateFileW", .status = GetLastError()});
        return NULL;
    }
    LARGE_INTEGER size = {0};
    if (!GetFileSizeEx(file, &size)) {
        common_failure_record(&(common_failure_t){.operation = "GetFileSizeEx", .status = GetLastError()});
        CloseHandle(file);
        return NULL;
    }
    BYTE *data = common_alloc((size_t)size.QuadPart);
    DWORD read = 0;
    if (!ReadFile(file, data, (DWORD)size.QuadPart, &read, NULL)) {
        common_failure_record(&(common_failure_t){.operation = "ReadFile", .status = GetLastError()});
        CloseHandle(file);
        common_free(data);
        return NULL;
    }
    CloseHandle(file);

    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(data + ((IMAGE_DOS_HEADER *)data)->e_lfanew);
    uintptr_t preferred = (uintptr_t)nt->OptionalHeader.ImageBase;
    if (preferred != base) {
        const IMAGE_DATA_DIRECTORY *dir = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];
        reloc_target_t target = {data, nt};
        reloc_apply(&target, dir, base - preferred);
    }
    nt->OptionalHeader.ImageBase = base;
    WORD characteristics = nt->OptionalHeader.DllCharacteristics;
    nt->OptionalHeader.DllCharacteristics &=
        (WORD) ~(IMAGE_DLLCHARACTERISTICS_DYNAMIC_BASE | IMAGE_DLLCHARACTERISTICS_FORCE_INTEGRITY);

    /* 副本路径：<GetTempPathW>uc-<pid>\<原文件名>。 */
    const wchar_t *name = path;
    for (const wchar_t *p = path; *p != 0; p++)
        if (*p == L'\\' || *p == L'/')
            name = p + 1;
    size_t name_length = wcslen(name);
    wchar_t *copy = common_alloc((MAX_PATH + 32 + name_length) * sizeof(wchar_t));
    DWORD n = GetTempPathW(MAX_PATH + 1, copy);
    if (n == 0) {
        common_failure_record(&(common_failure_t){.operation = "GetTempPathW", .status = GetLastError()});
        common_free(data);
        common_free(copy);
        return NULL;
    }
    memcpy(copy + n, L"uc-", 3 * sizeof(wchar_t));
    n += 3;
    n += (DWORD)put_decimal(copy + n, GetCurrentProcessId());
    copy[n] = 0;
    if (!CreateDirectoryW(copy, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) {
        common_failure_record(&(common_failure_t){.operation = "CreateDirectoryW", .status = GetLastError()});
        common_free(data);
        common_free(copy);
        return NULL;
    }
    copy[n++] = L'\\';
    memcpy(copy + n, name, (name_length + 1) * sizeof(wchar_t));

    HANDLE out = CreateFileW(copy, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (out == INVALID_HANDLE_VALUE) {
        common_failure_record(&(common_failure_t){.operation = "CreateFileW", .status = GetLastError()});
        common_free(data);
        common_free(copy);
        return NULL;
    }
    DWORD written = 0;
    BOOL ok = WriteFile(out, data, read, &written, NULL);
    DWORD write_error = GetLastError();
    CloseHandle(out);
    common_free(data);
    if (!ok) {
        common_failure_record(&(common_failure_t){.operation = "WriteFile", .status = write_error});
        common_free(copy);
        return NULL;
    }
    HMODULE module = LoadLibraryExW(copy, NULL, DONT_RESOLVE_DLL_REFERENCES);
    DWORD load_error = GetLastError();
    common_free(copy);
    if (module == NULL) {
        common_failure_record(&(common_failure_t){.operation = "LoadLibraryExW", .status = load_error});
        return NULL;
    }
    image_write(&image_nt((uintptr_t)module)->OptionalHeader.DllCharacteristics, &characteristics, sizeof(characteristics));
    *relocated = preferred != base;
    return module;
}

static uc_err image_pe_init(const wchar_t *path, uint64_t base, uc_win_info *info)
{
    bool relocated = false;
    HMODULE module = NULL;
    if (base != 0 && base <= UINTPTR_MAX)
        module = load_preferred(path, (uintptr_t)base, &relocated);
    if (module == NULL) {
        module = LoadLibraryExW(path, NULL, DONT_RESOLVE_DLL_REFERENCES);
        if (module == NULL) {
            common_failure_record(&(common_failure_t){.operation = "LoadLibraryExW", .status = GetLastError()});
            return UC_ERR_MAP;
        }
    }
    uintptr_t b = (uintptr_t)module;
    relocated |= image_relocate(b);
    IMAGE_NT_HEADERS *nt = image_nt(b);
    memory_mapping_t *mapping = memory_mapping_prepare(b, nt->OptionalHeader.SizeOfImage);
    HMODULE *deps = common_alloc((import_count(b) + 1) * sizeof(HMODULE));
    size_t count = 0;
    uc_err result = UC_ERR_MAP;
    __try {
        if (image_bind(b, deps, &count) && image_tls_register(b)) {
            size_t length = wcslen(path) + 1;
            image_path = common_alloc(length * sizeof(wchar_t));
            memcpy(image_path, path, length * sizeof(wchar_t));
            memory_mapping_publish(mapping);
            mapping = NULL;
            image_module = module;
            if ((nt->FileHeader.Characteristics & IMAGE_FILE_DLL) == 0) {
                image_previous_main = *image_peb_base();
                *image_peb_base() = module;
            }
            info->image_base = b;
            info->entry = nt->OptionalHeader.AddressOfEntryPoint ? b + nt->OptionalHeader.AddressOfEntryPoint : 0;
            IMAGE_DATA_DIRECTORY *directory = image_dir(b, IMAGE_DIRECTORY_ENTRY_TLS);
            if (directory->Size != 0)
                info->tls_callbacks = ((IMAGE_TLS_DIRECTORY *)(b + directory->VirtualAddress))->AddressOfCallBacks;
            image_tls_index_address = 0;
            if (directory->Size != 0 && !(nt->FileHeader.Characteristics & IMAGE_FILE_DLL))
                image_tls_index_address = ((IMAGE_TLS_DIRECTORY *)(b + directory->VirtualAddress))->AddressOfIndex;
            trace_log("样本装载：基址=0x%zx，入口=0x%zx，首选基址请求=%s，重定位=%s", (size_t)b, (size_t)info->entry,
                      base != 0 ? "是" : "否", relocated ? "是" : "否");
            result = UC_ERR_OK;
        }
    } __finally {
        __try {
            if (result != UC_ERR_OK) {
                __try {
                    while (count > 0)
                        FreeLibrary(deps[--count]);
                } __finally {
                    __try {
                        memory_mapping_discard(mapping);
                    } __finally {
                        FreeLibrary(module);
                    }
                }
            }
        } __finally {
            common_free(deps); /* 成功的依赖引用随样本保留至进程结束。 */
        }
    }
    return result;
}

/* The caller owns file. The allocation is immediately owned by memory's existing
 * reservation list, including when a later file read fails. */
static uc_err image_raw_init(struct runtime_instance *owner, HANDLE file, uint64_t base, uc_win_info *info)
{
    LARGE_INTEGER size = {0};
    if (!GetFileSizeEx(file, &size)) {
        common_failure_record(&(common_failure_t){.operation = "GetFileSizeEx", .status = GetLastError()});
        return UC_ERR_MAP;
    }
    LARGE_INTEGER start = {0};
    if (!SetFilePointerEx(file, start, NULL, FILE_BEGIN)) {
        common_failure_record(&(common_failure_t){.operation = "SetFilePointerEx", .status = GetLastError()});
        return UC_ERR_MAP;
    }
    gaddr_t address = base;
    uc_err error = memory_script_allocate(owner, &address, (uint64_t)size.QuadPart, UC_PROT_ALL);
    if (error != UC_ERR_OK)
        return error;
    BYTE buffer[0x10000] = {0};
    uint64_t offset = 0;
    while (offset < (uint64_t)size.QuadPart) {
        uint64_t remaining = (uint64_t)size.QuadPart - offset;
        DWORD part = remaining < sizeof(buffer) ? (DWORD)remaining : (DWORD)sizeof(buffer);
        DWORD read = 0;
        if (!ReadFile(file, buffer, part, &read, NULL)) {
            common_failure_record(&(common_failure_t){.operation = "ReadFile", .status = GetLastError()});
            return UC_ERR_MAP;
        }
        if (read == 0)
            break;
        common_copy_to_guest_required(address + offset, buffer, read);
        offset += read;
    }
    info->image_base = address;
    info->entry = address;
    info->tls_callbacks = 0;
    trace_log("原始二进制装载：基址=0x%llx，大小=0x%llx，入口=0x%llx",
        (unsigned long long)address, (unsigned long long)offset, (unsigned long long)address);
    return UC_ERR_OK;
}

uc_err loader_image_init(struct runtime_instance *owner, const wchar_t *path, uint64_t base,
                         uc_win_info *info, bool *pe)
{
    runtime_thread_open();
    DWORD capacity = MAX_PATH;
    wchar_t *full_path = common_alloc((size_t)capacity * sizeof(*full_path));
    for (;;) {
        DWORD length = GetFullPathNameW(path, capacity, full_path, NULL);
        if (length == 0) {
            common_failure_record(&(common_failure_t){.operation = "GetFullPathNameW", .status = GetLastError()});
            common_free(full_path);
            return UC_ERR_MAP;
        }
        if (length < capacity)
            break;
        common_free(full_path);
        capacity = length;
        full_path = common_alloc((size_t)capacity * sizeof(*full_path));
    }
    uc_err result = UC_ERR_MAP;
    __try {
        HANDLE file = CreateFileW(full_path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (file == INVALID_HANDLE_VALUE) {
            common_failure_record(&(common_failure_t){.operation = "CreateFileW", .status = GetLastError()});
            __leave;
        }
        WORD signature = 0;
        DWORD read = 0;
        if (!ReadFile(file, &signature, sizeof(signature), &read, NULL)) {
            common_failure_record(&(common_failure_t){.operation = "ReadFile", .status = GetLastError()});
            CloseHandle(file);
            __leave;
        }
        if (signature == IMAGE_DOS_SIGNATURE) {
            CloseHandle(file);
            result = image_pe_init(full_path, base, info);
            if (result == UC_ERR_OK)
                *pe = true;
        } else {
            __try {
                result = image_raw_init(owner, file, base, info);
                if (result == UC_ERR_OK)
                    *pe = false;
            } __finally {
                CloseHandle(file);
            }
        }
    } __finally {
        common_free(full_path);
    }
    return result;
}

HMODULE loader_module(void)
{
    return image_module;
}

const wchar_t *loader_path(void)
{
    return image_path;
}

