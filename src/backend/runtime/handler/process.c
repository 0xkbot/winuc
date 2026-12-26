#include "qemu/osdep.h"
#include "uc_priv.h"
#include "backend/runtime/handler/hardware/hardware.h"
#include <wchar.h>
#include <psapi.h>
#include "sigdb_exports.h"
#include "process_policy.h"
#include "backend/common/common.h"
#include "backend/common/trace.h"
#include "backend/runtime/api/registration.h"
#include "backend/runtime/handler/process.h"

/**
 * @brief 按 loader 登记的样本模块识别查询目标，为缺省模块读取当前 PEB 的主映像身份。
 * @param module 模块基址，0 使用由 loader 维护的 PEB 主映像身份。
 * @return 目标是已登记样本模块时为真。
 */
static bool sample_module(gaddr_t module)
{
    if (!module) {
        const BYTE *peb = (const BYTE *)NtCurrentTeb()->ProcessEnvironmentBlock;
        uintptr_t actual = 0;
#if defined(_WIN64)
        memcpy(&actual, peb + 0x10, sizeof(actual));
#else
        memcpy(&actual, peb + 0x08, sizeof(actual));
#endif
        module = actual;
    }
    return runtime_image_module != 0 && module == runtime_image_module;
}

/**
 * @brief 复制路径并终止字符串，按普通接口或 Ex 接口的契约返回截断结果。
 * @param[out] out 路径缓冲区。
 * @param unit 每个字符单元的字节数。
 * @param text 源路径文本。
 * @param len 源路径的字符单元数，不含终止符。
 * @param size 输出缓冲区的字符单元容量。
 * @param ex 为真时使用 Ex 接口的截断返回约定。
 * @return 完整时为路径长度，截断时按接口返回容量或实际复制的字符单元数，零容量返回 0。
 */
static DWORD put_name(void *out, uint64_t unit, const void *text, uint64_t len, DWORD size, bool ex)
{
    if (!size) {
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    uint64_t count = len < size ? len : size - 1;
    memcpy(out, text, (size_t)(count * unit));
    memset((BYTE *)out + count * unit, 0, (size_t)unit);
    if (len >= size) {
        if (!ex) {
            SetLastError(ERROR_INSUFFICIENT_BUFFER);
            return size;
        }
        return (DWORD)count;
    }
    return (DWORD)len;
}

/**
 * @brief 将 loader 保存的样本原路径写成 UTF-16 文本。
 * @param[out] name 接收按 UTF-16 编码的路径。
 * @param size 输出容量，以UTF-16 代码单元计。
 * @param ex 为真时使用 Ex 接口的截断返回约定。
 * @return 按接口契约计算的长度，以UTF-16 代码单元计。
 */
static DWORD put_name_w(LPWSTR name, DWORD size, bool ex)
{
    return put_name(name, sizeof(wchar_t), runtime_image_path, wcslen(runtime_image_path), size, ex);
}

/**
 * @brief 将 loader 保存的样本原路径写成 系统 ANSI 代码页 文本，字符转换的临时存储在本次调用内释放。
 * @param[out] name 接收按 系统 ANSI 代码页 编码的路径。
 * @param size 输出容量，以字节计。
 * @param ex 为真时使用 Ex 接口的截断返回约定。
 * @return 按接口契约计算的长度，以字节计。
 */
static DWORD put_name_a(LPSTR name, DWORD size, bool ex)
{
    int length = WideCharToMultiByte(CP_ACP, 0, runtime_image_path, -1, NULL, 0, NULL, NULL);
    if (!length)
        trace_failure_fatal("runtime_failure operation=WideCharToMultiByte(path length) error=%u",
                             (unsigned)GetLastError());
    char *text = common_alloc((uint64_t)length);
    if (!WideCharToMultiByte(CP_ACP, 0, runtime_image_path, -1, text, length, NULL, NULL))
        trace_failure_fatal("runtime_failure operation=WideCharToMultiByte(path) error=%u",
                             (unsigned)GetLastError());
    DWORD result = put_name(name, 1, text, (uint64_t)length - 1, size, ex);
    common_free(text);
    return result;
}

/** @brief 在样本执行前的 HOST 初始化阶段写入既定的 PEB 调试初值，供样本原生读取。 */
void process_init(void)
{
    BYTE *peb = (BYTE *)NtCurrentTeb()->ProcessEnvironmentBlock;
    peb[2] = 0;
    ULONG flags = 0;
#if defined(_WIN64)
    memcpy(&flags, peb + 0xbc, sizeof(flags));
    flags &= ~0x70u;
    memcpy(peb + 0xbc, &flags, sizeof(flags));
#else
    memcpy(&flags, peb + 0x68, sizeof(flags));
    flags &= ~0x70u;
    memcpy(peb + 0x68, &flags, sizeof(flags));
#endif
}
static DWORD WINAPI hook_kernel32_get_module_file_name_a(HMODULE module, LPSTR name, DWORD size);
static DWORD WINAPI hook_kernel32_k32_get_module_file_name_ex_a(HANDLE process, HMODULE module, LPSTR name,
                                                                DWORD size);
static DWORD WINAPI hook_kernel32_get_module_file_name_w(HMODULE module, LPWSTR name, DWORD size);
static DWORD WINAPI hook_kernel32_k32_get_module_file_name_ex_w(HANDLE process, HMODULE module, LPWSTR name,
                                                                DWORD size);
static DWORD WINAPI hook_kernelbase_get_module_file_name_a(HMODULE module, LPSTR name, DWORD size);
static DWORD WINAPI hook_kernelbase_k32_get_module_file_name_ex_a(HANDLE process, HMODULE module, LPSTR name,
                                                                  DWORD size);
static DWORD WINAPI hook_kernelbase_get_module_file_name_w(HMODULE module, LPWSTR name, DWORD size);
static DWORD WINAPI hook_kernelbase_k32_get_module_file_name_ex_w(HANDLE process, HMODULE module, LPWSTR name,
                                                                  DWORD size);
static DWORD WINAPI hook_psapi_get_module_file_name_ex_a(HANDLE process, HMODULE module, LPSTR name,
                                                         DWORD size);
static DWORD WINAPI hook_psapi_get_module_file_name_ex_w(HANDLE process, HMODULE module, LPWSTR name,
                                                         DWORD size);
static BOOL WINAPI hook_kernel32_is_debugger_present(void);
static BOOL WINAPI hook_kernel32_check_remote_debugger_present(HANDLE process, PBOOL present);
static BOOL WINAPI hook_kernel32_get_process_affinity_mask(HANDLE process, PDWORD_PTR process_mask,
                                                           PDWORD_PTR system_mask);
static BOOL WINAPI hook_kernelbase_is_debugger_present(void);
static BOOL WINAPI hook_kernelbase_check_remote_debugger_present(HANDLE process, PBOOL present);
static BOOL WINAPI hook_kernelbase_get_process_affinity_mask(HANDLE process, PDWORD_PTR process_mask,
                                                             PDWORD_PTR system_mask);

enum {
    PROCESS_GET_MODULE_FILE_NAME_A,
    PROCESS_GET_MODULE_FILE_NAME_EX_A,
    PROCESS_GET_MODULE_FILE_NAME_W,
    PROCESS_GET_MODULE_FILE_NAME_EX_W,
    PROCESS_IS_DEBUGGER_PRESENT,
    PROCESS_CHECK_REMOTE_DEBUGGER_PRESENT,
    PROCESS_GET_AFFINITY_MASK,
};

enum {
    PROCESS_PSAPI_GET_MODULE_FILE_NAME_EX_A,
    PROCESS_PSAPI_GET_MODULE_FILE_NAME_EX_W,
};

static api_export_define_t kernel32_exports[] = {
    [PROCESS_GET_MODULE_FILE_NAME_A] = API_EXPORT(GetModuleFileNameA, hook_kernel32_get_module_file_name_a),
    [PROCESS_GET_MODULE_FILE_NAME_EX_A] = API_EXPORT(K32GetModuleFileNameExA, hook_kernel32_k32_get_module_file_name_ex_a),
    [PROCESS_GET_MODULE_FILE_NAME_W] = API_EXPORT(GetModuleFileNameW, hook_kernel32_get_module_file_name_w),
    [PROCESS_GET_MODULE_FILE_NAME_EX_W] = API_EXPORT(K32GetModuleFileNameExW, hook_kernel32_k32_get_module_file_name_ex_w),
    [PROCESS_IS_DEBUGGER_PRESENT] = API_EXPORT(IsDebuggerPresent, hook_kernel32_is_debugger_present),
    [PROCESS_CHECK_REMOTE_DEBUGGER_PRESENT] = API_EXPORT(CheckRemoteDebuggerPresent, hook_kernel32_check_remote_debugger_present),
    [PROCESS_GET_AFFINITY_MASK] = API_EXPORT(GetProcessAffinityMask, hook_kernel32_get_process_affinity_mask),
};
API_EXPORT_MODULE(L"kernel32.dll", kernel32_exports);
static api_export_define_t kernelbase_exports[] = {
    [PROCESS_GET_MODULE_FILE_NAME_A] = API_EXPORT(GetModuleFileNameA, hook_kernelbase_get_module_file_name_a),
    [PROCESS_GET_MODULE_FILE_NAME_EX_A] = API_EXPORT(K32GetModuleFileNameExA, hook_kernelbase_k32_get_module_file_name_ex_a),
    [PROCESS_GET_MODULE_FILE_NAME_W] = API_EXPORT(GetModuleFileNameW, hook_kernelbase_get_module_file_name_w),
    [PROCESS_GET_MODULE_FILE_NAME_EX_W] = API_EXPORT(K32GetModuleFileNameExW, hook_kernelbase_k32_get_module_file_name_ex_w),
    [PROCESS_IS_DEBUGGER_PRESENT] = API_EXPORT(IsDebuggerPresent, hook_kernelbase_is_debugger_present),
    [PROCESS_CHECK_REMOTE_DEBUGGER_PRESENT] = API_EXPORT(CheckRemoteDebuggerPresent, hook_kernelbase_check_remote_debugger_present),
    [PROCESS_GET_AFFINITY_MASK] = API_EXPORT(GetProcessAffinityMask, hook_kernelbase_get_process_affinity_mask),
};
API_EXPORT_MODULE(L"kernelbase.dll", kernelbase_exports);
static api_export_define_t psapi_exports[] = {
    [PROCESS_PSAPI_GET_MODULE_FILE_NAME_EX_A] = API_EXPORT(GetModuleFileNameExA, hook_psapi_get_module_file_name_ex_a),
    [PROCESS_PSAPI_GET_MODULE_FILE_NAME_EX_W] = API_EXPORT(GetModuleFileNameExW, hook_psapi_get_module_file_name_ex_w),
};
API_EXPORT_MODULE(L"psapi.dll", psapi_exports);

/**
 * @brief kernel32 入口，为样本模块提供按 系统 ANSI 代码页 编码的原路径，其余模块使用原调用。
 * @param module 被查询的模块句柄，NULL 表示主模块。
 * @param[out] name 接收按 系统 ANSI 代码页 编码的路径。
 * @param size 输出容量，以字节计。
 * @return 原调用或重写路径的长度结果，以字节计。
 */
static DWORD WINAPI hook_kernel32_get_module_file_name_a(HMODULE module, LPSTR name, DWORD size)
{
    if (sample_module((uintptr_t)module)) {
        trace_log("GetModuleFileNameA 样本原路径");
        return put_name_a(name, size, false);
    }
    __typeof__(&GetModuleFileNameA) original =
        (__typeof__(&GetModuleFileNameA))kernel32_exports[PROCESS_GET_MODULE_FILE_NAME_A].function->target;
    return original(module, name, size);
}

/**
 * @brief kernel32 入口，仅为当前进程内的样本模块提供按 系统 ANSI 代码页 编码的原路径。
 * @param process 要查询的进程句柄。
 * @param module 被查询的模块句柄，NULL 表示主模块。
 * @param[out] name 接收按 系统 ANSI 代码页 编码的路径。
 * @param size 输出容量，以字节计。
 * @return 原 API 或替换后写入的路径长度，以字节计。
 */
static DWORD WINAPI hook_kernel32_k32_get_module_file_name_ex_a(HANDLE process, HMODULE module, LPSTR name,
                                                                DWORD size)
{
    if (NtCompareObjects(process, GetCurrentProcess()) == 0 && sample_module((uintptr_t)module)) {
        trace_log("K32GetModuleFileNameExA 样本原路径");
        return put_name_a(name, size, true);
    }
    __typeof__(&K32GetModuleFileNameExA) original =
        (__typeof__(&K32GetModuleFileNameExA))kernel32_exports[PROCESS_GET_MODULE_FILE_NAME_EX_A].function->target;
    return original(process, module, name, size);
}

/**
 * @brief kernel32 入口，为样本模块提供按 UTF-16 编码的原路径，其余模块使用原调用。
 * @param module 被查询的模块句柄，NULL 表示主模块。
 * @param[out] name 接收按 UTF-16 编码的路径。
 * @param size 输出容量，以UTF-16 代码单元计。
 * @return 原调用或重写路径的长度结果，以UTF-16 代码单元计。
 */
static DWORD WINAPI hook_kernel32_get_module_file_name_w(HMODULE module, LPWSTR name, DWORD size)
{
    if (sample_module((uintptr_t)module)) {
        trace_log("GetModuleFileNameW 样本原路径");
        return put_name_w(name, size, false);
    }
    __typeof__(&GetModuleFileNameW) original =
        (__typeof__(&GetModuleFileNameW))kernel32_exports[PROCESS_GET_MODULE_FILE_NAME_W].function->target;
    return original(module, name, size);
}

/**
 * @brief kernel32 入口，仅为当前进程内的样本模块提供按 UTF-16 编码的原路径。
 * @param process 要查询的进程句柄。
 * @param module 被查询的模块句柄，NULL 表示主模块。
 * @param[out] name 接收按 UTF-16 编码的路径。
 * @param size 输出容量，以UTF-16 代码单元计。
 * @return 原 API 或替换后写入的路径长度，以UTF-16 代码单元计。
 */
static DWORD WINAPI hook_kernel32_k32_get_module_file_name_ex_w(HANDLE process, HMODULE module, LPWSTR name,
                                                                DWORD size)
{
    if (NtCompareObjects(process, GetCurrentProcess()) == 0 && sample_module((uintptr_t)module)) {
        trace_log("K32GetModuleFileNameExW 样本原路径");
        return put_name_w(name, size, true);
    }
    __typeof__(&K32GetModuleFileNameExW) original =
        (__typeof__(&K32GetModuleFileNameExW))kernel32_exports[PROCESS_GET_MODULE_FILE_NAME_EX_W].function->target;
    return original(process, module, name, size);
}

/**
 * @brief kernelbase 入口，为样本模块提供按 系统 ANSI 代码页 编码的原路径，其余模块使用原调用。
 * @param module 被查询的模块句柄，NULL 表示主模块。
 * @param[out] name 接收按 系统 ANSI 代码页 编码的路径。
 * @param size 输出容量，以字节计。
 * @return 原调用或重写路径的长度结果，以字节计。
 */
static DWORD WINAPI hook_kernelbase_get_module_file_name_a(HMODULE module, LPSTR name, DWORD size)
{
    if (sample_module((uintptr_t)module)) {
        trace_log("GetModuleFileNameA 样本原路径");
        return put_name_a(name, size, false);
    }
    __typeof__(&GetModuleFileNameA) original =
        (__typeof__(&GetModuleFileNameA))kernelbase_exports[PROCESS_GET_MODULE_FILE_NAME_A].function->target;
    return original(module, name, size);
}

/**
 * @brief kernelbase 入口，仅为当前进程内的样本模块提供按 系统 ANSI 代码页 编码的原路径。
 * @param process 要查询的进程句柄。
 * @param module 被查询的模块句柄，NULL 表示主模块。
 * @param[out] name 接收按 系统 ANSI 代码页 编码的路径。
 * @param size 输出容量，以字节计。
 * @return 原 API 或替换后写入的路径长度，以字节计。
 */
static DWORD WINAPI hook_kernelbase_k32_get_module_file_name_ex_a(HANDLE process, HMODULE module, LPSTR name,
                                                                  DWORD size)
{
    if (NtCompareObjects(process, GetCurrentProcess()) == 0 && sample_module((uintptr_t)module)) {
        trace_log("K32GetModuleFileNameExA 样本原路径");
        return put_name_a(name, size, true);
    }
    __typeof__(&K32GetModuleFileNameExA) original =
        (__typeof__(&K32GetModuleFileNameExA))kernelbase_exports[PROCESS_GET_MODULE_FILE_NAME_EX_A].function->target;
    return original(process, module, name, size);
}

/**
 * @brief kernelbase 入口，为样本模块提供按 UTF-16 编码的原路径，其余模块使用原调用。
 * @param module 被查询的模块句柄，NULL 表示主模块。
 * @param[out] name 接收按 UTF-16 编码的路径。
 * @param size 输出容量，以UTF-16 代码单元计。
 * @return 原调用或重写路径的长度结果，以UTF-16 代码单元计。
 */
static DWORD WINAPI hook_kernelbase_get_module_file_name_w(HMODULE module, LPWSTR name, DWORD size)
{
    if (sample_module((uintptr_t)module)) {
        trace_log("GetModuleFileNameW 样本原路径");
        return put_name_w(name, size, false);
    }
    __typeof__(&GetModuleFileNameW) original =
        (__typeof__(&GetModuleFileNameW))kernelbase_exports[PROCESS_GET_MODULE_FILE_NAME_W].function->target;
    return original(module, name, size);
}

/**
 * @brief kernelbase 入口，仅为当前进程内的样本模块提供按 UTF-16 编码的原路径。
 * @param process 要查询的进程句柄。
 * @param module 被查询的模块句柄，NULL 表示主模块。
 * @param[out] name 接收按 UTF-16 编码的路径。
 * @param size 输出容量，以UTF-16 代码单元计。
 * @return 原 API 或替换后写入的路径长度，以UTF-16 代码单元计。
 */
static DWORD WINAPI hook_kernelbase_k32_get_module_file_name_ex_w(HANDLE process, HMODULE module, LPWSTR name,
                                                                  DWORD size)
{
    if (NtCompareObjects(process, GetCurrentProcess()) == 0 && sample_module((uintptr_t)module)) {
        trace_log("K32GetModuleFileNameExW 样本原路径");
        return put_name_w(name, size, true);
    }
    __typeof__(&K32GetModuleFileNameExW) original =
        (__typeof__(&K32GetModuleFileNameExW))kernelbase_exports[PROCESS_GET_MODULE_FILE_NAME_EX_W].function->target;
    return original(process, module, name, size);
}

/**
 * @brief psapi 入口，仅为当前进程内的样本模块提供按 系统 ANSI 代码页 编码的原路径。
 * @param process 要查询的进程句柄。
 * @param module 被查询的模块句柄，NULL 表示主模块。
 * @param[out] name 接收按 系统 ANSI 代码页 编码的路径。
 * @param size 输出容量，以字节计。
 * @return 原 API 或替换后写入的路径长度，以字节计。
 */
static DWORD WINAPI hook_psapi_get_module_file_name_ex_a(HANDLE process, HMODULE module, LPSTR name,
                                                         DWORD size)
{
    if (NtCompareObjects(process, GetCurrentProcess()) == 0 && sample_module((uintptr_t)module)) {
        trace_log("GetModuleFileNameExA 样本原路径");
        return put_name_a(name, size, true);
    }
    __typeof__(&GetModuleFileNameExA) original =
        (__typeof__(&GetModuleFileNameExA))psapi_exports[PROCESS_PSAPI_GET_MODULE_FILE_NAME_EX_A].function->target;
    return original(process, module, name, size);
}

/**
 * @brief psapi 入口，仅为当前进程内的样本模块提供按 UTF-16 编码的原路径。
 * @param process 要查询的进程句柄。
 * @param module 被查询的模块句柄，NULL 表示主模块。
 * @param[out] name 接收按 UTF-16 编码的路径。
 * @param size 输出容量，以UTF-16 代码单元计。
 * @return 原 API 或替换后写入的路径长度，以UTF-16 代码单元计。
 */
static DWORD WINAPI hook_psapi_get_module_file_name_ex_w(HANDLE process, HMODULE module, LPWSTR name,
                                                         DWORD size)
{
    if (NtCompareObjects(process, GetCurrentProcess()) == 0 && sample_module((uintptr_t)module)) {
        trace_log("GetModuleFileNameExW 样本原路径");
        return put_name_w(name, size, true);
    }
    __typeof__(&GetModuleFileNameExW) original =
        (__typeof__(&GetModuleFileNameExW))psapi_exports[PROCESS_PSAPI_GET_MODULE_FILE_NAME_EX_W].function->target;
    return original(process, module, name, size);
}

/**
 * @brief kernel32 入口，报告当前进程的配置调试状态。
 * @return FALSE，表示没有调试器。
 */
static BOOL WINAPI hook_kernel32_is_debugger_present(void)
{
    trace_log("IsDebuggerPresent 反调试改写");
    return FALSE;
}

/**
 * @brief kernel32 入口，对本进程报告配置调试状态，其他进程交原 API 查询。
 * @param process 要查询的进程句柄。
 * @param[out] present 接收调试器是否存在。
 * @return 本进程返回 TRUE，其他进程返回原 API 结果。
 */
static BOOL WINAPI hook_kernel32_check_remote_debugger_present(HANDLE process, PBOOL present)
{
    if (NtCompareObjects(process, GetCurrentProcess()) == 0) {
        *present = FALSE;
        trace_log("CheckRemoteDebuggerPresent 反调试改写");
        return TRUE;
    }
    __typeof__(&CheckRemoteDebuggerPresent) original =
        (__typeof__(&CheckRemoteDebuggerPresent))kernel32_exports[PROCESS_CHECK_REMOTE_DEBUGGER_PRESENT].function->target;
    return original(process, present);
}

/**
 * @brief kernel32 入口，调用真实 API，并在目标为当前进程时用处理器画像填充系统掩码。
 * @param process 要查询的进程句柄。
 * @param[out] process_mask 接收原 API 返回的进程亲和性掩码。
 * @param[out] system_mask 接收系统亲和性掩码，本进程使用画像。
 * @return 原 API 的 BOOL 结果。
 */
static BOOL WINAPI hook_kernel32_get_process_affinity_mask(HANDLE process, PDWORD_PTR process_mask,
                                                           PDWORD_PTR system_mask)
{
    __typeof__(&GetProcessAffinityMask) original =
        (__typeof__(&GetProcessAffinityMask))kernel32_exports[PROCESS_GET_AFFINITY_MASK].function->target;
    BOOL result = original(process, process_mask, system_mask);
    if (NtCompareObjects(process, GetCurrentProcess()) == 0) {
        *system_mask = (DWORD_PTR)hardware_processor_mask();
        trace_log("GetProcessAffinityMask 系统掩码画像");
    }
    return result;
}

/**
 * @brief kernelbase 入口，报告当前进程的配置调试状态。
 * @return FALSE，表示没有调试器。
 */
static BOOL WINAPI hook_kernelbase_is_debugger_present(void)
{
    trace_log("IsDebuggerPresent 反调试改写");
    return FALSE;
}

/**
 * @brief kernelbase 入口，对本进程报告配置调试状态，其他进程交原 API 查询。
 * @param process 要查询的进程句柄。
 * @param[out] present 接收调试器是否存在。
 * @return 本进程返回 TRUE，其他进程返回原 API 结果。
 */
static BOOL WINAPI hook_kernelbase_check_remote_debugger_present(HANDLE process, PBOOL present)
{
    if (NtCompareObjects(process, GetCurrentProcess()) == 0) {
        *present = FALSE;
        trace_log("CheckRemoteDebuggerPresent 反调试改写");
        return TRUE;
    }
    __typeof__(&CheckRemoteDebuggerPresent) original =
        (__typeof__(&CheckRemoteDebuggerPresent))kernelbase_exports[PROCESS_CHECK_REMOTE_DEBUGGER_PRESENT].function->target;
    return original(process, present);
}

/**
 * @brief kernelbase 入口，调用真实 API，并在目标为当前进程时用处理器画像填充系统掩码。
 * @param process 要查询的进程句柄。
 * @param[out] process_mask 接收原 API 返回的进程亲和性掩码。
 * @param[out] system_mask 接收系统亲和性掩码，本进程使用画像。
 * @return 原 API 的 BOOL 结果。
 */
static BOOL WINAPI hook_kernelbase_get_process_affinity_mask(HANDLE process, PDWORD_PTR process_mask,
                                                             PDWORD_PTR system_mask)
{
    __typeof__(&GetProcessAffinityMask) original =
        (__typeof__(&GetProcessAffinityMask))kernelbase_exports[PROCESS_GET_AFFINITY_MASK].function->target;
    BOOL result = original(process, process_mask, system_mask);
    if (NtCompareObjects(process, GetCurrentProcess()) == 0) {
        *system_mask = (DWORD_PTR)hardware_processor_mask();
        trace_log("GetProcessAffinityMask 系统掩码画像");
    }
    return result;
}
