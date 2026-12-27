#include <winsock2.h>
#include <ws2tcpip.h>
#include "qemu/osdep.h"
#include "uc_priv.h"
#include "../handler/system.h"
#include "backend/common/common.h"
#include "backend/common/trace.h"
#include "backend/runtime/api/api.h"
#include "backend/runtime/api/call.h"
#include "backend/runtime/api/signature.h"
#include "backend/runtime/context/state.h"
#include "backend/runtime/execute.h"
#include "backend/runtime/memory/access.h"
#include "backend/runtime/memory/region.h"
#if !defined(_WIN64)
#include "backend/runtime/wow64/api/api.h"
#endif
#include <math.h>
#include <stdio.h>
#include "syscall_entry.h"

/* 供实际返回时输出日志的一条调用观察记录。 */
typedef struct call_pending {
    char * name; /* 名称副本，也是本记录拥有的分配基址。 */
#if !defined(_WIN64)
    bool format_via_wow64; /* 为 true 时使用 AMD64 日志路径及签名地址。 */
    union {
        const api_signature_t * signature;
        gaddr_t wow64_signature_address;
    };
#else
    const api_signature_t * signature; /* 借用进程期生成签名，允许为 NULL。 */
#endif
    uint8_t * arguments; /* 借用 name 分配内保存的实参字节，可为 NULL。 */
    gaddr_t return_pc; /* 用于日志匹配的真实帧返回地址或 syscall 原续行。 */
    gaddr_t result_address; /* 实际 ABI 的隐藏返回缓冲区地址，其余情况为 0。 */
} call_pending_t;

typedef struct abi_source {
    const runtime_cpu_state_t *cpu;
    gaddr_t stack;
    bool syscall;
} abi_source_t;

/** @brief 将 x87 扩展浮点编码转换为日志使用的双精度值。
 * @param bytes 指向 10 字节扩展浮点值的小端编码。
 * @return 转换后的双精度值，包含无穷和 NaN。
 */
static double x87_to_double(const BYTE * bytes)
{
    uint64_t significand = 0;
    uint16_t exponent = 0;
    memcpy(&significand, bytes, 8);
    memcpy(&exponent, bytes + 8, 2);
    unsigned magnitude = exponent & 0x7fff;
    double value = 0;
    if (magnitude == 0x7fff) {
        value = (significand & UINT64_C(0x7fffffffffffffff)) ? NAN : INFINITY;
    } else {
        value = ldexp((double)significand, (int)(magnitude ? magnitude : 1) - 16383 - 63);
    }
    return (exponent & 0x8000) ? -value : value;
}

/** @brief 根据当前 ABI 的片段描述组装本次日志使用的逻辑值。
 * @param source 提供逻辑 CPU、原栈参数区及指令 ABI 标志。
 * @param location 生成签名提供的有效片段位置。
 * @param size 输出值的总字节数。
 * @param frame 容纳 size 字节的调用方缓冲区。
 */
static void value_fetch(const abi_source_t * source, const api_abi_location_t * location,
    uint64_t size, uint8_t * frame)
{
    memset(frame, 0, (size_t)size);
    for (unsigned i = 0; i < location->count; ++i) {
        const api_abi_piece_t * piece = &location->pieces[i];
        uint8_t * output = frame + piece->value_offset;
        switch (piece->space) {
        case API_ABI_GPR: {
            unsigned index = piece->index;
#if defined(_WIN64)
            if (source->syscall && index == 1) index = 10;
#endif
            const uint8_t *value = (const uint8_t *)&source->cpu->gpr[index];
            memcpy(output, value + piece->source_offset, (size_t)piece->size);
            break;
        }
        case API_ABI_VECTOR: {
            uint8_t value[32];
            memcpy(value, source->cpu->fx + 160 + piece->index * 16, 16);
            memcpy(value + 16, source->cpu->ymmh + piece->index * 16, 16);
            memcpy(output, value + piece->source_offset, (size_t)piece->size);
            break;
        }
        case API_ABI_X87: {
            double value = x87_to_double(source->cpu->fx + 32 + piece->index * 16);
            if (piece->size == 4) {
                float narrow = (float)value;
                memcpy(output, &narrow, 4);
            } else memcpy(output, &value, 8);
            break;
        }
        case API_ABI_STACK:
            memcpy(output, (const void *)(uintptr_t)(source->stack + piece->source_offset),
                (size_t)piece->size);
            break;
        }
    }
}

/** @brief 为待显示的函数指针定位已监控导出的名称。
 * @param address 函数指针的实际地址值。
 * @return 借用至所属模块卸载的名称，无已命名项为 NULL。
 */
static const char * function_name(gaddr_t address)
{
    api_export_t function = {0};
    return api_match_address(address, &function) ? function.name : NULL;
}

/** @brief 按 Windows ANSI 代码页将计数字节转换为 UTF-16。
 * @param text 待转换的字节字符串。
 * @param count 实际输入字节数。
 * @param length 接收产生的 UTF-16 代码单元数。
 * @return 调用方用 common_free 释放的计数缓冲区。
 */
static wchar_t * ansi_to_wide(const char * text, uint64_t count, uint64_t * length)
{
    int characters = MultiByteToWideChar(CP_ACP, 0, text, (int)count, NULL, 0);
    wchar_t * wide = common_alloc((uint64_t)characters * sizeof(*wide));
    MultiByteToWideChar(CP_ACP, 0, text, (int)count, wide, characters);
    *length = (uint64_t)characters;
    return wide;
}

/** @brief 查询当前格式化 ABI 可表示的应用地址所处系统区段。
 * @param address 待展开的指针地址。
 * @param info 查询成功时接收真实内存区段属性。
 * @return 地址属于应用地址范围且系统查询成功时为 true。
 */
static bool format_query_memory(gaddr_t address, MEMORY_BASIC_INFORMATION * info)
{
    if (address < system_application_bounds.minimum || address > system_application_bounds.maximum)
        return false;
    return VirtualQuery((const void *)(uintptr_t)address, info, sizeof(*info)) != 0;
}

#define CALL_FORMAT_ALLOC common_alloc
#define CALL_FORMAT_FREE common_free
#define CALL_FORMAT_STRLEN strlen
#define CALL_FORMAT_STRCMP strcmp
#define CALL_FORMAT_SNPRINTF snprintf
#include "call_format.h"
#undef CALL_FORMAT_SNPRINTF
#undef CALL_FORMAT_STRCMP
#undef CALL_FORMAT_STRLEN
#undef CALL_FORMAT_FREE
#undef CALL_FORMAT_ALLOC

/** @brief 将计数的 UTF-16 内容格式化为日志文本。
 * @param source UTF-16 输入首址。
 * @param count 要格式化的代码单元数。
 * @return 带引号的 UTF-8 文本，由调用方用 common_free 释放。
 */
char * call_format_wide(const wchar_t * source, uint64_t count)
{
    text_t text = {0};
    put_text(&text, (gaddr_t)(uintptr_t)source, 2, count);
    return text.data;
}

/** @brief 将已捕获的普通或系统调用观察加入本线程待返回栈。
 * @param state 持有数组并在需要时扩容的线程调用状态。
 * @param record 随值传入并将其名称和实参分配移交给调用栈。
 */
static void record_append(call_state_t * state, call_pending_t record)
{
    if (state->pending_count == state->pending_capacity) {
        uint64_t capacity = state->pending_capacity ? state->pending_capacity * 2 : 16;
        call_pending_t * pending = common_alloc(capacity * sizeof(*pending));
        if (state->pending_count) memcpy(pending, state->pending,
            (size_t)(state->pending_count * sizeof(*pending)));
        if (state->pending) common_free(state->pending);
        state->pending = pending;
        state->pending_capacity = capacity;
    }
    state->pending[state->pending_count++] = record;
}

/** @brief 捕获入口实参与返回观察边界，生成本构建的待返回项。
 * @param state 接收新条目的本线程日志栈。
 * @param function 本次真正匹配的导出或服务号函数项。
 * @param source 本次入口的寄存器和原参数区。
 * @param return_pc 仅供返回日志匹配的实际续行地址。
 */
static void record_call(call_state_t * state, const api_export_t * function,
    const abi_source_t * source, gaddr_t return_pc)
{
    const char * name = function->name;
    char ordinal_name[32] = {0};
    if (!name) {
        snprintf(ordinal_name, sizeof(ordinal_name), "#%u", (unsigned)function->ordinal);
        name = ordinal_name;
    }
    const api_signature_t * signature = function->signature;
    gaddr_t result_address = 0;
    if (signature && signature->ret.type && signature->ret.location->mode == API_ABI_INDIRECT) {
        uintptr_t pointer = 0;
        value_fetch(source, signature->ret.location, sizeof(pointer), (uint8_t *)&pointer);
        result_address = pointer;
    }
    uint8_t * arguments = NULL;
    char * copy = call_capture_data(name, source, signature, common_alloc, &arguments);
    record_append(state, (call_pending_t){
        .name = copy,
        .signature = signature,
        .arguments = arguments,
        .return_pc = return_pc,
        .result_address = result_address,
    });
}

/** @brief 记录已匹配的调用，并按当前入口登记选择已有干预。
 * @param state 本线程待返回日志栈。
 * @param cpu 提供本次入口寄存器，只有登记了 hook 才改写其目标 PC。
 * @param function 本次地址或服务号查询命中的函数项。
 * @param stack 当前 ABI 的原栈参数区起点。
 * @param syscall 参数寄存器是否按系统调用指令 ABI 解释。
 * @param return_pc 实际返回日志匹配使用的边界。
 */
static void call_prepare(call_state_t *state, runtime_cpu_state_t *cpu,
    const api_export_t * function, gaddr_t stack, bool syscall, gaddr_t return_pc)
{
    abi_source_t source = {cpu, stack, syscall};
    record_call(state, function, &source, return_pc);
    if (function->hook) cpu->pc = function->hook;
}

#if !defined(_WIN64)
/** @brief 在 PE32 承载下委托 AMD64 单元观察本次原生调用并选取入口。
 * @param state 接收 AMD64 观察项的同一待返回日志栈。
 * @param cpu 提供入口寄存器并接收所选 hook 的 GUEST 现场。
 * @param target 普通调用为真实地址，直接系统调用为实际服务号。
 * @param syscall 选择地址或服务号的解释方式。
 * @param return_pc 直接系统调用的原续行地址，普通调用由 AMD64 实际栈取得。
 */
static void call_prepare_wow64(call_state_t *state, runtime_cpu_state_t *cpu,
    gaddr_t target, bool syscall, gaddr_t return_pc)
{
    wow64_call_observation_t observation = {0};
    gaddr_t hook = wow64_call_amd64_api_capture(cpu, target, syscall, return_pc, &observation);
    if (observation.name) {
        record_append(state, (call_pending_t){
            .name = (char *)(uintptr_t)observation.name,
            .format_via_wow64 = true,
            .wow64_signature_address = observation.signature,
            .arguments = (uint8_t *)(uintptr_t)observation.arguments,
            .return_pc = observation.return_pc,
            .result_address = observation.result_address,
        });
    }
    if (hook) cpu->pc = hook;
}

#endif

/** @brief 从实际普通调用帧取得返回地址及栈参数位置，按目标查询观察项。
 * @param state 接收本次待返回日志的本线程状态。
 * @param uc 提供当前 GUEST 的逻辑 CPU 和模式。
 * @param cpu 包含实际原调用目标及 SP，命中干预时更新 PC。
 */
void call_prepare_ordinary(call_state_t *state, uc_engine *uc, runtime_cpu_state_t *cpu)
{
#if !defined(_WIN64)
    if (uc_win_guest_is_amd64(uc)) {
        call_prepare_wow64(state, cpu, cpu->pc, false, 0);
        return;
    }
#endif
    api_export_t function = {0};
    if (!api_match_address(cpu->pc, &function)) return;
    uintptr_t return_pc = 0;
    memcpy(&return_pc, (const void *)(uintptr_t)cpu->gpr[4], sizeof(return_pc));
#if defined(_WIN64)
    gaddr_t stack = cpu->gpr[4] + 0x28;
#else
    gaddr_t stack = cpu->gpr[4] + 4;
#endif
    call_prepare(state, cpu, &function, stack, false, return_pc);
}

/** @brief 消费当前指令退出，按实际模式选择已有 handler、原地址或生成入口。
 * @param state 与普通调用共用的待返回日志记录栈。
 * @param uc 提供指令种类、原续行和逻辑寄存器。
 * @param cpu 提供原系统调用编号与地址，接收所选 PC 和需要的 AMD64 RCX。
 */
void call_prepare_syscall(call_state_t *state, uc_engine *uc, runtime_cpu_state_t *cpu)
{
    gaddr_t pc = cpu->pc;
    gaddr_t next_pc = uc->win_exit.syscall.next_pc;
    uint32_t number = (uint32_t)cpu->gpr[0];
#if defined(_WIN64)
    bool amd64 = true;
    api_export_t function = {0};
    if (api_match_syscall(number, &function))
        call_prepare(state, cpu, &function, cpu->gpr[4] + 0x28, true, next_pc);
#else
    runtime_syscall_gate_t gate = uc->win_exit.syscall.gate;
    bool amd64 = gate == RUNTIME_GATE_SYSCALL;
    if (amd64) {
        call_prepare_wow64(state, cpu, number, true, next_pc);
    } else {
        gaddr_t stack = (uint32_t)(cpu->gpr[2] + (gate == RUNTIME_GATE_SYSENTER ? 8 : 0));
        api_export_t function = {0};
        if (api_match_syscall(number, &function))
            call_prepare(state, cpu, &function, stack, true, next_pc);
    }
#endif
    if (cpu->pc != pc) {
        /* SYSCALL supplies its continuation in RCX, separate from the R10 argument. */
        if (amd64) cpu->gpr[1] = next_pc;
        return;
    }
    region_info_t region = {0};
    if (!region_lookup(pc, &region) || !region.current_x || region.host_x) return;
    cpu->pc = syscall_entry_emit(pc, next_pc, amd64);
}

/** @brief 按入口保存的数据和实际返回现场产生一条调用日志。
 * @param record 已按真实返回 PC 匹配的待返回项。
 * @param cpu 已合入 Uc 的实际返回现场。
 */
static void call_log_complete(const call_pending_t *record, const runtime_cpu_state_t *cpu)
{
    char * line = NULL;
#if !defined(_WIN64)
    if (record->format_via_wow64) {
        if (record->wow64_signature_address) {
            line = wow64_call_amd64_api_format(cpu, record->wow64_signature_address,
                record->arguments, record->result_address);
        }
    } else
#endif
    if (record->signature) {
        abi_source_t source = {cpu, 0, false};
        line = format_call(record->signature, record->arguments, record->result_address, &source).data;
    }
    trace_log("%s", line ? line : record->name);
    if (line) common_free(line);
}

/** @brief 释放待返回记录拥有的名称和实参数据块。
 * @param record 提供自有分配基址的待返回项。
 */
static void record_release(call_pending_t * record)
{
    common_free(record->name);
}

/** @brief 从待返回栈逆序匹配实际 PC，打印命中记录并释放其上不再保留的项。
 * @param state 本线程待返回记录栈。
 * @param cpu 提供实际返回 PC 和返回寄存器。
 */
void call_return(call_state_t *state, const runtime_cpu_state_t *cpu)
{
    if (!state->pending_count) return;
    for (uint64_t i = state->pending_count; i != 0; --i) {
        call_pending_t * record = &state->pending[i - 1];
        if (record->return_pc != cpu->pc) continue;
        for (uint64_t j = state->pending_count; j > i; --j)
            record_release(&state->pending[j - 1]);
        state->pending_count = i - 1;
        call_log_complete(record, cpu);
        record_release(record);
        return;
    }
}

/** @brief 回收本线程待返回记录和数组，然后清零该调用状态。
 * @param state 要释放的调用日志状态。
 */
void call_close(call_state_t * state)
{
    for (uint64_t i = 0; i < state->pending_count; ++i)
        record_release(&state->pending[i]);
    if (state->pending) common_free(state->pending);
    *state = (call_state_t){0};
}
