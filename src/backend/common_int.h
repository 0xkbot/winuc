/* Fixed failure-line construction, compiled in the host and native AMD64 code. */
#ifndef UC_WIN_COMMON_INT_H
#define UC_WIN_COMMON_INT_H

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
