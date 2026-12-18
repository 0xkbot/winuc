/* 本次跨进程写入请求的归档资源；见 docs/handlers/memory/memory.md#跨进程写入归档。 */
#include "memory_int.h"
#include "backend/trace/trace.h"
#include "backend/dispatch/call.h"

#include "backend/runtime/context/context_native.h"

typedef struct memory_archive_arguments {
    uint64_t process;
    gaddr_t address, buffer;
    uint64_t size;
    uint32_t success;
} memory_archive_arguments_t;

#if !defined(UC_WIN_NATIVE64)
#include <stdio.h>
#include <wchar.h>

#if defined(_WIN64)
typedef UNICODE_STRING archive_image_name_t;
#else
/* The user-mode SDK exposes only its own ABI's UNICODE_STRING. This query
 * returns the actual AMD64 layout; Buffer points into our low HOST allocation. */
typedef struct archive_image_name {
    USHORT Length, MaximumLength;
    _Alignas(8) uint64_t Buffer;
} archive_image_name_t;
#endif

static void archive_write(uint64_t process, gaddr_t address, gaddr_t buffer,
    uint64_t size, bool success)
{
    /* Query through the actual AMD64 ntdll so the original handle stays complete.
     * The output uses the system's AMD64 UNICODE_STRING layout in both HOSTs. */
    enum { NAME_BYTES = 0x10000, WRITE_CHUNK = 0x10000 };
    archive_image_name_t *name = common_alloc(sizeof(*name) + NAME_BYTES);
    gaddr_t query = 0;
    if (!pe_export_lookup(common_ntdll(true), "NtQueryInformationProcess", &query))
        common_failure_fatal(&(common_failure_t){.operation = "native_export", .status = 0,
            .reason = "NtQueryInformationProcess"});
#if defined(_WIN64)
    typedef NTSTATUS (NTAPI *query_t)(HANDLE, PROCESSINFOCLASS, void *, ULONG, ULONG *);
    NTSTATUS status = ((query_t)(uintptr_t)query)((HANDLE)(uintptr_t)process,
        (PROCESSINFOCLASS)27, name, sizeof(*name) + NAME_BYTES, NULL);
#else
    const uint64_t arguments[] = {process, 27, (uintptr_t)name, sizeof(*name) + NAME_BYTES, 0};
    NTSTATUS status = (NTSTATUS)common_native_call64(query, arguments, 5);
#endif
    if (status < 0)
        common_failure_fatal(&(common_failure_t){.operation = "NtQueryInformationProcess", .status = (uint32_t)status,
            .reason = "write_archive_image"});
#if defined(_WIN64)
    const wchar_t *text = name->Buffer;
#else
    const wchar_t *text = (const wchar_t *)(uintptr_t)name->Buffer;
#endif
    size_t first = 0, count = name->Length / sizeof(wchar_t);
    for (size_t i = 0; i < count; i++)
        if (text[i] == L'\\' || text[i] == L'/')
            first = i + 1;
    count -= first;
    size_t capacity = count + 64;
    wchar_t *path = common_alloc(capacity * sizeof(wchar_t));
    swprintf(path, capacity, L"dumps\\%.*ls_0x%llx_0x%llx_%ls.bin", (int)count, text + first,
        (unsigned long long)address, (unsigned long long)size, success ? L"True" : L"False");
    common_free(name);
    if (!CreateDirectoryW(L"dumps", NULL) && GetLastError() != ERROR_ALREADY_EXISTS)
        common_failure_fatal(&(common_failure_t){.operation = "CreateDirectoryW", .status = GetLastError(),
            .reason = "write_archive"});
    HANDLE file = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE)
        common_failure_fatal(&(common_failure_t){.operation = "CreateFileW", .status = GetLastError(),
            .reason = "write_archive"});
#if !defined(_WIN64)
    BYTE *copy = NULL;
#endif
    for (uint64_t offset = 0; offset < size;) {
        DWORD part = size - offset > WRITE_CHUNK ? WRITE_CHUNK : (DWORD)(size - offset);
        const void *bytes = (const void *)(uintptr_t)(buffer + offset);
#if !defined(_WIN64)
        if (buffer + offset + part - 1 > UINTPTR_MAX) {
            if (copy == NULL)
                copy = common_alloc(WRITE_CHUNK);
            common_copy_from_guest_required(copy, buffer + offset, part);
            bytes = copy;
        }
#endif
        DWORD written = 0;
        if (!WriteFile(file, bytes, part, &written, NULL))
            common_failure_fatal(&(common_failure_t){.operation = "WriteFile", .status = GetLastError(),
                .reason = "write_archive", .present = COMMON_FAILURE_ADDRESS | COMMON_FAILURE_SIZE | COMMON_FAILURE_TRANSFERRED,
                .address = buffer + offset, .size = part, .transferred = written});
        if (written == 0)
            common_failure_fatal(&(common_failure_t){.operation = "WriteFile", .status = ERROR_WRITE_FAULT,
                .reason = "write_archive", .present = COMMON_FAILURE_ADDRESS | COMMON_FAILURE_SIZE | COMMON_FAILURE_TRANSFERRED,
                .address = buffer + offset, .size = part, .transferred = 0});
        offset += written;
    }
    if (!CloseHandle(file))
        common_failure_fatal(&(common_failure_t){.operation = "CloseHandle", .status = GetLastError(),
            .reason = "write_archive"});
#if !defined(_WIN64)
    if (copy != NULL)
        common_free(copy);
#endif
    char *formatted = call_format_wide(path, wcslen(path));
    trace_log("跨进程写入归档：文件=%s", formatted);
    common_free(formatted);
    common_free(path);
}
#endif

#if defined(UC_WIN_NATIVE64)
extern void memory_archive_write_owner(uint64_t arguments);
#else
void memory_archive_write_owner(uint64_t arguments)
{
    memory_archive_arguments_t local = {0};
    common_copy_from_guest_required(&local, arguments, sizeof(local));
    archive_write(local.process, local.address, local.buffer, local.size, local.success != 0);
}
#endif

void memory_archive_write(uint64_t process, gaddr_t address, gaddr_t buffer,
    uint64_t size, bool success)
{
    memory_archive_arguments_t arguments = {process, address, buffer, size, success};
    context_call_host((uintptr_t)memory_archive_write_owner, (uintptr_t)&arguments);
}
