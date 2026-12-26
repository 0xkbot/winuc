#pragma once

#include <stdint.h>
#include <windows.h>

/** @brief 在 HOST 初始化阶段读取承载及原生处理器架构，以及本进程的 Windows 应用地址边界。 */
void system_init(void);

typedef struct system_application_bounds {
    uintptr_t minimum, maximum;
} system_application_bounds_t;

extern system_application_bounds_t system_application_bounds;

enum { SYSTEM_CLASS_BASIC_INFORMATION = 0x00 };

typedef struct system_basic_information {
    ULONG reserved, timer_resolution, page_size, physical_pages, lowest_page, highest_page, allocation_granularity;
    ULONG_PTR minimum_address, maximum_address;
    KAFFINITY active_mask;
    CCHAR processors;
} system_basic_information_t;
