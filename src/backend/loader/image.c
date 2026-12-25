#include "qemu/osdep.h"
#include "uc_priv.h"
#include "loader.h"
#include <wchar.h>

gaddr_t runtime_image_module = 0;
const wchar_t * runtime_image_path = NULL;

static void image_write(void * target, const void * value, uint64_t size)
{
    DWORD old = 0;
    if (!VirtualProtect(target, (SIZE_T)size, PAGE_READWRITE, &old))
        common_failure_fatal("runtime_failure operation=VirtualProtect(image write) error=%u", (unsigned)GetLastError());
    __try {
        memcpy(target, value, (size_t)size);
    } __finally {
        DWORD ignored = 0;
        DWORD restore = old | ((old & 0xf0) ? PAGE_TARGETS_NO_UPDATE : 0);
        if (!VirtualProtect(target, (SIZE_T)size, restore, &ignored))
            common_failure_fatal("runtime_failure operation=VirtualProtect(image restore) error=%u", (unsigned)GetLastError());
    }
}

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

static uc_err image_bind(uintptr_t base, gaddr_t * deps, uint64_t * count)
{
    BYTE * image = (BYTE *)(uintptr_t)base;
    const IMAGE_NT_HEADERS * nt = (const IMAGE_NT_HEADERS *)(image + ((IMAGE_DOS_HEADER *)image)->e_lfanew);
    DWORD rva = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
    if (!rva) return UC_ERR_OK;
    const IMAGE_IMPORT_DESCRIPTOR * descriptor = (const IMAGE_IMPORT_DESCRIPTOR *)(image + rva);
    for (; descriptor->Name; ++descriptor) {
        HMODULE dependency = LoadLibraryA((const char *)image + descriptor->Name);
        if (!dependency) {
            common_failure_record("runtime_failure operation=LoadLibraryA(import) error=%u", (unsigned)GetLastError());
            return UC_ERR_MAP;
        }
        deps[(*count)++] = (uintptr_t)dependency;
        const IMAGE_THUNK_DATA * source = (const IMAGE_THUNK_DATA *)(image
            + (descriptor->OriginalFirstThunk ? descriptor->OriginalFirstThunk : descriptor->FirstThunk));
        IMAGE_THUNK_DATA * target = (IMAGE_THUNK_DATA *)(image + descriptor->FirstThunk);
        for (; source->u1.AddressOfData; ++source, ++target) {
            const char * name = IMAGE_SNAP_BY_ORDINAL(source->u1.Ordinal)
                ? (const char *)(uintptr_t)IMAGE_ORDINAL(source->u1.Ordinal)
                : (const char *)((const IMAGE_IMPORT_BY_NAME *)(image + source->u1.AddressOfData))->Name;
            FARPROC function = GetProcAddress(dependency, name);
            if (!function) {
                common_failure_record("runtime_failure operation=GetProcAddress(import) error=%u", (unsigned)GetLastError());
                return UC_ERR_MAP;
            }
            uintptr_t value = (uintptr_t)function;
            image_write(&target->u1.Function, &value, sizeof(value));
        }
    }
    return UC_ERR_OK;
}

static uintptr_t image_release_dependencies(gaddr_t *deps, size_t count)
{
    while (count) FreeLibrary((HMODULE)(uintptr_t)deps[--count]);
    return 0;
}

static const IMAGE_TLS_DIRECTORY * image_tls_directory(const BYTE * image, const IMAGE_NT_HEADERS * nt)
{
    DWORD rva = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_TLS].VirtualAddress;
    return rva ? (const IMAGE_TLS_DIRECTORY *)(image + rva) : NULL;
}

static uintptr_t image_tls_callbacks(const IMAGE_TLS_DIRECTORY * tls)
{
    return tls ? (uintptr_t)tls->AddressOfCallBacks : 0;
}

void loader_image_tls_notify(uintptr_t base, DWORD reason, PVOID reserved)
{
    const BYTE * image = (const BYTE *)base;
    const IMAGE_NT_HEADERS * nt = (const IMAGE_NT_HEADERS *)(image + ((const IMAGE_DOS_HEADER *)image)->e_lfanew);
    PIMAGE_TLS_CALLBACK * callbacks = (PIMAGE_TLS_CALLBACK *)image_tls_callbacks(image_tls_directory(image, nt));
    if (callbacks)
        for (size_t i = 0; callbacks[i]; ++i) callbacks[i]((PVOID)base, reason, reserved);
}

static void NTAPI image_tls_bridge(PVOID module, DWORD reason, PVOID reserved)
{
    if (reason != DLL_PROCESS_ATTACH)
        loader_image_tls_notify((uintptr_t)runtime_image_module, reason, reserved);
}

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
        common_failure_record("runtime_failure operation=GetTempPathW(TLS) error=%u", (unsigned)GetLastError());
        return false;
    }
    capacity += 64;
    wchar_t * path = common_alloc((uint64_t)capacity * sizeof(wchar_t));
    HANDLE output = INVALID_HANDLE_VALUE;
    bool result = false;
    __try {
        DWORD length = GetTempPathW(capacity, path);
        if (!length) {
            common_failure_record("runtime_failure operation=GetTempPathW(TLS) error=%u", (unsigned)GetLastError());
            __leave;
        }
        _snwprintf(path + length, capacity - length, L"uc-tls-%lu.dll", GetCurrentProcessId());
        output = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (output == INVALID_HANDLE_VALUE) {
            common_failure_record("runtime_failure operation=CreateFileW(TLS) error=%u", (unsigned)GetLastError());
            __leave;
        }
        DWORD written = 0;
        if (!WriteFile(output, file, sizeof(file), &written, NULL)) {
            common_failure_record("runtime_failure operation=WriteFile(TLS) error=%u", (unsigned)GetLastError());
            __leave;
        }
        if (written != sizeof(file)) {
            common_failure_record("runtime_failure operation=WriteFile(TLS) bytes=%u", (unsigned)written);
            __leave;
        }
        CloseHandle(output);
        output = INVALID_HANDLE_VALUE;
        if (!LoadLibraryW(path)) {
            common_failure_record("runtime_failure operation=LoadLibraryW(TLS) error=%u", (unsigned)GetLastError());
            __leave;
        }
        result = true;
    } __finally {
        if (output != INVALID_HANDLE_VALUE) CloseHandle(output);
        common_free(path);
    }
    return result;
}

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
                common_failure_record("runtime_failure operation=GetModuleFileNameW(preferred source) error=%u", (unsigned)GetLastError());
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
            common_failure_record("runtime_failure operation=CreateFileW(preferred source) error=%u", (unsigned)GetLastError());
            __leave;
        }
        LARGE_INTEGER size = {0};
        if (!GetFileSizeEx(file, &size)) {
            common_failure_record("runtime_failure operation=GetFileSizeEx(preferred) error=%u", (unsigned)GetLastError());
            __leave;
        }
        mapping = CreateFileMappingW(file, NULL, PAGE_WRITECOPY, 0, 0, NULL);
        if (!mapping) {
            common_failure_record("runtime_failure operation=CreateFileMappingW(preferred) error=%u", (unsigned)GetLastError());
            __leave;
        }
        bytes = MapViewOfFile(mapping, FILE_MAP_COPY, 0, 0, 0);
        if (!bytes) {
            common_failure_record("runtime_failure operation=MapViewOfFile(preferred) error=%u", (unsigned)GetLastError());
            __leave;
        }
        const BYTE * image = (const BYTE *)original;
        LONG nt_offset = ((const IMAGE_DOS_HEADER *)image)->e_lfanew;
        const IMAGE_NT_HEADERS * layout = (const IMAGE_NT_HEADERS *)(image + nt_offset);
        IMAGE_NT_HEADERS * nt = (IMAGE_NT_HEADERS *)(bytes + nt_offset);
        uint64_t delta = base - nt->OptionalHeader.ImageBase;
        if (delta && !reloc_apply((uintptr_t)bytes, layout, (uint64_t)size.QuadPart,
            &layout->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC], delta)) {
            common_failure_record("runtime_failure operation=reloc_apply(preferred) base=0x%llx",
                (unsigned long long)base);
            __leave;
        }
        nt->OptionalHeader.ImageBase = (uintptr_t)base;
        nt->OptionalHeader.DllCharacteristics &= ~(IMAGE_DLLCHARACTERISTICS_DYNAMIC_BASE | IMAGE_DLLCHARACTERISTICS_FORCE_INTEGRITY);
        capacity = GetTempPathW(0, NULL);
        if (!capacity) {
            common_failure_record("runtime_failure operation=GetTempPathW(preferred) error=%u", (unsigned)GetLastError());
            __leave;
        }
        const wchar_t * filename = wcsrchr(path, L'\\');
        filename = filename ? filename + 1 : path;
        capacity += (DWORD)wcslen(filename) + 64;
        temporary = common_alloc((uint64_t)capacity * sizeof(wchar_t));
        DWORD length = GetTempPathW(capacity, temporary);
        if (!length) {
            common_failure_record("runtime_failure operation=GetTempPathW(preferred) error=%u", (unsigned)GetLastError());
            __leave;
        }
        _snwprintf(temporary + length, capacity - length, L"uc-%lu", GetCurrentProcessId());
        if (!CreateDirectoryW(temporary, NULL)) {
            DWORD error = GetLastError();
            if (error != ERROR_ALREADY_EXISTS) {
                common_failure_record("runtime_failure operation=CreateDirectoryW(preferred) error=%u", (unsigned)error);
                __leave;
            }
        }
        length = (DWORD)wcslen(temporary);
        _snwprintf(temporary + length, capacity - length, L"\\%ls", filename);
        output = CreateFileW(temporary, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (output == INVALID_HANDLE_VALUE) {
            common_failure_record("runtime_failure operation=CreateFileW(preferred) error=%u", (unsigned)GetLastError());
            __leave;
        }
        for (uint64_t offset = 0; offset < (uint64_t)size.QuadPart;) {
            DWORD length_out = (DWORD)(((uint64_t)size.QuadPart - offset > UINT32_MAX) ? UINT32_MAX : (uint64_t)size.QuadPart - offset);
            DWORD written = 0;
            if (!WriteFile(output, bytes + (size_t)offset, length_out, &written, NULL)) {
                common_failure_record("runtime_failure operation=WriteFile(preferred) error=%u", (unsigned)GetLastError());
                __leave;
            }
            if (!written) {
                common_failure_record("runtime_failure operation=WriteFile(preferred) bytes=0");
                __leave;
            }
            offset += written;
        }
        CloseHandle(output);
        output = INVALID_HANDLE_VALUE;
        HMODULE module = LoadLibraryExW(temporary, NULL, DONT_RESOLVE_DLL_REFERENCES);
        if (!module) {
            common_failure_record("runtime_failure operation=LoadLibraryExW(preferred) error=%u", (unsigned)GetLastError());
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

static uc_err image_pe_init(uc_engine *owner, const wchar_t * path, uint64_t base, bool monitor_imports)
{
    bool relocated = false, published = false;
    gaddr_t module = 0;
    gaddr_t * deps = NULL;
    uint64_t count = 0;
    memory_mapping_t * mapping = NULL;
    uc_err error = UC_ERR_MAP;
    __try {
        module = (uintptr_t)LoadLibraryExW(path, NULL, DONT_RESOLVE_DLL_REFERENCES);
        if (!module) {
            common_failure_record("runtime_failure operation=LoadLibraryExW(image) error=%u", (unsigned)GetLastError());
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
        if (monitor_imports && capacity) {
            const uint64_t arguments[] = {module, (uintptr_t)deps, (uintptr_t)&count};
            uintptr_t result = 0;
            bind_error = loader_call_guest(owner, (uintptr_t)image_bind, arguments, 3, &result);
            if (bind_error == UC_ERR_OK) bind_error = (uc_err)result;
        } else {
            bind_error = image_bind((uintptr_t)module, deps, &count);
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
                const uint64_t arguments[] = {(uintptr_t)deps, count};
                uintptr_t released = 0;
                loader_call_guest(owner, (uintptr_t)image_release_dependencies, arguments, 2, &released);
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

static void image_pe_attach(uc_engine * owner, uc_win_info * info)
{
    gaddr_t module = runtime_image_module;
    const BYTE * image = (const BYTE *)(uintptr_t)module;
    const IMAGE_NT_HEADERS * nt = (const IMAGE_NT_HEADERS *)(image + ((const IMAGE_DOS_HEADER *)image)->e_lfanew);
    info->image_base = module;
    info->entry = nt->OptionalHeader.AddressOfEntryPoint ? module + nt->OptionalHeader.AddressOfEntryPoint : 0;
    info->tls_callbacks = image_tls_callbacks(image_tls_directory(image, nt));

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

static uc_err image_raw_init(uc_engine * owner, HANDLE file, uint64_t base, uc_win_info * info)
{
    LARGE_INTEGER size = {0}, zero = {0};
    if (!GetFileSizeEx(file, &size)) {
        common_failure_record("runtime_failure operation=GetFileSizeEx(raw) error=%u", (unsigned)GetLastError());
        return UC_ERR_MAP;
    }
    if (!SetFilePointerEx(file, zero, NULL, FILE_BEGIN)) {
        common_failure_record("runtime_failure operation=SetFilePointerEx(raw) error=%u", (unsigned)GetLastError());
        return UC_ERR_MAP;
    }
    uint64_t length = (uint64_t)size.QuadPart;
#if !defined(_WIN64)
    uint64_t reserved = (length + g_allocation_granularity - 1)
        & ~(uint64_t)(g_allocation_granularity - 1);
    if (memory_range_exceeds_pe32(base, reserved)) base = 0;
#endif
    uc_err error = memory_script_allocate(owner, &base, length, UC_PROT_ALL);
    if (error != UC_ERR_OK) return error;
    BYTE buffer[65536] = {0};
    for (uint64_t offset = 0; offset < length;) {
        DWORD requested = (DWORD)(length - offset > sizeof(buffer) ? sizeof(buffer) : length - offset);
        DWORD read = 0;
        if (!ReadFile(file, buffer, requested, &read, NULL)) {
            common_failure_record("runtime_failure operation=ReadFile(raw) error=%u", (unsigned)GetLastError());
            return UC_ERR_MAP;
        }
        if (!read) {
            common_failure_record("runtime_failure operation=ReadFile(raw) error=%u", ERROR_HANDLE_EOF);
            return UC_ERR_MAP;
        }
        runtime_memory_write(base + offset, buffer, read);
        offset += read;
    }
    info->image_base = base;
    info->entry = base;
    info->tls_callbacks = 0;
    return UC_ERR_OK;
}

uc_err loader_image_init(uc_engine * owner, const wchar_t * path, uint64_t base, uc_win_info * info,
    bool monitor_imports)
{
    wchar_t * full_path = NULL;
    HANDLE file = INVALID_HANDLE_VALUE;
    uc_err error = UC_ERR_MAP;
    __try {
        DWORD capacity = GetFullPathNameW(path, 0, NULL, NULL);
        if (!capacity) {
            common_failure_record("runtime_failure operation=GetFullPathNameW error=%u", (unsigned)GetLastError());
            __leave;
        }
        while (true) {
            full_path = common_alloc((uint64_t)capacity * sizeof(wchar_t));
            DWORD length = GetFullPathNameW(path, capacity, full_path, NULL);
            if (!length) {
                common_failure_record("runtime_failure operation=GetFullPathNameW error=%u", (unsigned)GetLastError());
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
            common_failure_record("runtime_failure operation=CreateFileW(image) error=%u", (unsigned)GetLastError());
            __leave;
        }
        WORD magic = 0;
        DWORD read = 0;
        if (!ReadFile(file, &magic, sizeof(magic), &read, NULL)) {
            common_failure_record("runtime_failure operation=ReadFile(MZ) error=%u", (unsigned)GetLastError());
            __leave;
        }
        if (read == sizeof(magic) && magic == IMAGE_DOS_SIGNATURE) {
            error = image_pe_init(owner, full_path, base, monitor_imports);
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

void loader_image_detach(uc_engine * owner)
{
    if (owner->win_image_identity_slot) {
        *owner->win_image_identity_slot = owner->win_image_identity_original;
        owner->win_image_identity_slot = NULL;
        owner->win_image_identity_original = 0;
    }
}
