#ifndef WINUC_EXECUTE_H
#define WINUC_EXECUTE_H
#include "exception.h"

/**
 * @brief Uc 的初始现场来源，仅用于本次接入与初始化。
 */
typedef enum runtime_guest_start {
    RUNTIME_GUEST_START_DEFAULT, /* 使用公开实例的启动栈与 CPU 初态。 */
    RUNTIME_GUEST_START_NX,      /* 从 Windows 交付的 GUEST 现场继续。 */
} runtime_guest_start_t;

/**
 * @brief 在所属线程 HOST 续行内同步推进同一 Uc，并处理内层原生调用、系统门和样本异常。
 * 原 UC 执行核心消费本轮退出结果，在途 GUEST 帧继续存活。
 * @param uc 本线程唯一且已初始化的 Uc，借用到本轮执行结束。
 */
void runtime_execute(uc_engine * uc);
/**
 * @brief 结束接管实例，撤销 Uc 和缓存登记并释放实例自有资源。
 * 由所属线程 HOST 在 Windows 和其它线程结束使用该实例资源后调用，返回后进入原 UC 销毁。
 * 日志、配对、静态 TLS 视图和首次 NX 的 HOST 栈随线程保留。
 * @param uc 待关闭的 Uc，由调用方持有至原 UC 销毁。
 */
void runtime_close(uc_engine * uc);

/**
 * @brief 在 HOST 普通帧查询 GUEST 实际逻辑模式，CPU 尚未建立时使用创建模式。
 * @param uc 本次查询借用的 Uc。
 * @return GUEST 使用 AMD64 模式为 true。
 */
bool uc_win_guest_is_amd64(uc_engine * uc);
/**
 * @brief 在当前 HOST/GUEST 帧只读查询 Uc 型号数据，供画像调用点消费。
 * @param uc 提供原始处理器型号的既有 Uc。
 * @param leaf CPUID 主叶号。
 * @param sub CPUID 子叶号。
 * @param[out] regs 四项输出，依次为 EAX、EBX、ECX、EDX。
 */
void uc_win_cpuid(uc_engine * uc, unsigned leaf, unsigned sub, unsigned * regs);

typedef enum runtime_syscall_gate {
    RUNTIME_GATE_SYSCALL, /* AMD64 SYSCALL 指令退出。 */
    RUNTIME_GATE_SYSENTER, /* x86 SYSENTER 指令退出，原参数区按 EDX 解释。 */
    RUNTIME_GATE_INT2E, /* x86 INT 2E 指令退出；与其它中断的 UC 路由分离。 */
} runtime_syscall_gate_t;

/* WinUc 交给 HOST 的退出事件类别。 */
typedef enum runtime_exit_kind {
    RUNTIME_EXIT_NONE,         /* 无后端退出事件。 */
    RUNTIME_EXIT_SYSCALL,      /* 仿真遇到直接系统调用指令。 */
    RUNTIME_EXIT_CPU_FAULT,    /* 仿真 CPU 异常或软件中断。 */
    RUNTIME_EXIT_MEMORY_FAULT, /* UC hook 未消费的取指或访存故障。 */
    RUNTIME_EXIT_UNHANDLED,    /* Windows 未处理异常回调送达的通知。 */
} runtime_exit_kind_t;

/* 同一 Uc 内交付本次退出事件的数据。 */
typedef struct runtime_exit_input {
    runtime_exit_kind_t kind; /* 选择有效载荷，HOST 取走事件时置 NONE。 */
    union {
        struct {
            runtime_syscall_gate_t gate; /* 原指令类别，决定调用 ABI。 */
            gaddr_t next_pc; /* 原指令后的 GUEST PC，供日志匹配与 handler 续行。 */
        } syscall; /* SYSCALL 的调用准备输入。 */
        runtime_exception_facts_t cpu_fault; /* CPU_FAULT 的架构事实，供转换为 Windows 记录。 */
        EXCEPTION_RECORD64 memory_fault; /* MEMORY_FAULT 待投递，UNHANDLED 供 HOST 报告。 */
    };
} runtime_exit_input_t;

/**
 * @brief 查询 Uc 已有 PageDesc 是否持有目标页的翻译块。
 * @param uc 持有待查询翻译缓存的 Uc。
 * @param page 与目标页对齐的 GUEST 虚拟地址。
 * @return 该页已有翻译块为 true。
 */
bool uc_win_page_has_code(struct uc_struct * uc, uint64_t page);
/**
 * @brief 在所属 HOST 的内存 hook 返回后处理本次退出或翻译缓存变更，无项目锁。
 * @param uc 执行该内存 hook 的 Uc。
 * @param jit_return 用于定位调用者翻译块的 JIT 返回地址。
 * @param flush_count 进入 hook 前记录的 TB 全清计数。
 * @param counted 当前指令是否已计入指令限额。
 */
void uc_win_hook_return(uc_engine * uc, uintptr_t jit_return, unsigned flush_count, bool counted);
/**
 * @brief 在已完成访存的回调返回后消费失效，请求当前指令完成结果后退出；不回退计数。
 * @param uc 本线程 HOST 正在执行的实例，无项目锁。
 * @param jit_return 定位调用者翻译块的 JIT 返回地址。
 * @param flush_count 回调前的整体清刷代次，匹配时才定位旧 TB。
 */
void uc_win_hook_return_after(uc_engine * uc, uintptr_t jit_return, unsigned flush_count);
struct TranslationBlock;
/**
 * @brief 在所属 HOST 的 CODE/BLOCK hook 返回后处理本次退出或翻译缓存变更，无项目锁。
 * @param uc 执行该代码 hook 的 Uc。
 * @param tb 生成点借用的翻译块，仅在全清计数仍匹配时读取。
 * @param flush_count 进入 hook 前记录的 TB 全清计数。
 * @param counted 当前指令是否已计入指令限额。
 */
void uc_win_hook_return_tb(uc_engine * uc, struct TranslationBlock * tb,
                           unsigned flush_count, bool counted);

#endif
