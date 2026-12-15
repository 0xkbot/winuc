/* common内部访存及固定故障行构造，分别编入宿主和内嵌AMD64代码。 */
#ifndef UC_WIN_COMMON_INT_H
#define UC_WIN_COMMON_INT_H

/* AMD64 ABI；初始化完成后，借用当前HOST真实帧，不进入GUEST、不改权/分配/取得锁。
 * 仅供PE32完整地址写入适配；false定义fault，保护两种TEB的四个错误值。 */
bool common_write_guest_native(gaddr_t address, gaddr_t source, uint64_t size, common_write_fault_t *fault);

static LONG common_write_filter(EXCEPTION_POINTERS *exception, common_write_fault_t *fault)
{
    const EXCEPTION_RECORD *record = exception->ExceptionRecord;
    if (record->ExceptionCode != EXCEPTION_ACCESS_VIOLATION &&
        record->ExceptionCode != EXCEPTION_IN_PAGE_ERROR &&
        record->ExceptionCode != STATUS_GUARD_PAGE_VIOLATION)
        return EXCEPTION_CONTINUE_SEARCH;
    fault->status = (NTSTATUS)record->ExceptionCode;
    fault->address = (gaddr_t)record->ExceptionInformation[1];
    return EXCEPTION_EXECUTE_HANDLER;
}

typedef struct common_fault_line {
    char text[512];
    size_t length;
} common_fault_line_t;

static void common_fault_text(common_fault_line_t *line, const char *text)
{
    for (size_t i = 0; text[i] != '\0' && i < 96; i++)
        line->text[line->length++] = text[i];
}

static void common_fault_hex(common_fault_line_t *line, uint64_t value)
{
    static const char digits[] = "0123456789abcdef";
    line->text[line->length++] = '0';
    line->text[line->length++] = 'x';
    for (int shift = 60; shift >= 0; shift -= 4)
        line->text[line->length++] = digits[(value >> shift) & 0xF];
}

static void common_fault_field(common_fault_line_t *line, const char *name, uint64_t value)
{
    common_fault_text(line, name);
    common_fault_hex(line, value);
}

static void common_failure_format(common_fault_line_t *line, const common_failure_t *failure)
{
    line->length = 0;
    common_fault_text(line, "runtime_failure operation=");
    common_fault_text(line, failure->operation);
    common_fault_field(line, " status=", (uint32_t)failure->status);
    if (failure->reason != NULL) {
        common_fault_text(line, " reason=");
        common_fault_text(line, failure->reason);
    }
    if (failure->present & COMMON_FAILURE_PC)
        common_fault_field(line, " pc=", failure->pc);
    if (failure->present & COMMON_FAILURE_SP)
        common_fault_field(line, " sp=", failure->sp);
    if (failure->present & COMMON_FAILURE_ADDRESS)
        common_fault_field(line, " address=", failure->address);
    if (failure->present & COMMON_FAILURE_SIZE)
        common_fault_field(line, " size=", failure->size);
    if (failure->present & COMMON_FAILURE_TRANSFERRED)
        common_fault_field(line, " transferred=", failure->transferred);
    line->text[line->length++] = '\n';
}

#endif
