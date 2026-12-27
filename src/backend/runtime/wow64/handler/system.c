/**
 * @brief 以 AMD64 原型编译共享 NT 处理体和对应的 syscall 入口。
 * NtQuerySystemInformation 的指令入口交付系统信息类、输出缓冲及长度，其零参数原入口访问器借用实际 AMD64 ntdll 导出。
 * NtQuerySystemInformationEx 的指令入口交付系统信息类、输入缓冲、输出缓冲及各自长度，其零参数原入口访问器借用实际 AMD64 ntdll 导出。
 */
#include "backend/runtime/handler/system_policy.h"

/**
 * @brief 保留实际 AMD64 应用地址上下界并生成固定系统基础信息。
 * @param info 调用者的结果缓冲。
 * @param length 结果缓冲字节容量。
 * @param returned 可选的输出长度指针。
 * @return 系统失败状态或生成固定输出的 NTSTATUS。
 */
static NTSTATUS system_query_basic_information(PVOID info, ULONG length, PULONG returned)
{
    system_basic_information_t platform = {0};
    NTSTATUS result = hook_ntdll_nt_query_system_information_original()(
        (SYSTEM_INFORMATION_CLASS)SYSTEM_CLASS_BASIC_INFORMATION, &platform, sizeof(platform), NULL);
    if (!NT_SUCCESS(result))
        return result;
    return system_write_basic(platform.minimum_address, platform.maximum_address,
        info, length, returned);
}
