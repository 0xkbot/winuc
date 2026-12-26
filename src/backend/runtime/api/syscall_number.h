#ifndef WINUC_SYSCALL_NUMBER_H
#define WINUC_SYSCALL_NUMBER_H
#include "backend/common/common.h"
#include <string.h>

/** @brief 从承载 ABI 的真实 NT 入口读取服务号。
 * @param target 当前进程中已按名称选定的 ntdll 导出地址。
 * @param number 成功时接收完整 32 位服务号，零号有效。
 * @return 识别并读出编号时为 true。
 * @note 由实际 ntdll 登记帧调用。HOST、非 VEH、无项目锁。
 */
static inline bool syscall_number(gaddr_t target, uint32_t *number)
{
    const BYTE *entry = (const BYTE *)(uintptr_t)target;
#if defined(_WIN64)
    /* Windows and the fixed Wine AMD64 stub load EAX after MOV R10, RCX. */
    if (entry[0] != 0x4c || entry[1] != 0x8b || entry[2] != 0xd1 || entry[3] != 0xb8)
        return false;
    size_t offset = 4;
#else
    /* Wine's PIC template obtains the dispatcher with CALL/POP before MOV EAX. */
    size_t offset = 0;
    if (entry[0] == 0xb8) offset = 1;
    else if (common_platform_wine && entry[0] == 0xe8 && entry[5] == 0x58
        && entry[6] == 0x8b && entry[7] == 0x90 && entry[12] == 0xb8)
        offset = 13;
    else return false;
#endif
    memcpy(number, entry + offset, sizeof(*number));
    return true;
}

#endif
