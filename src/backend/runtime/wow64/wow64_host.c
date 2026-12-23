#include "wow64.h"
#include "wow64_region.h"

void wow64_ntdll_init(void);

void wow64_init(void)
{
    wow64_ntdll_init();
    wow64_region_init();
}

__declspec(noreturn) void wow64_failure(const char * operation, NTSTATUS status)
{
    common_failure_fatal("runtime_failure operation=%s status=0x%08x", operation, (unsigned)status);
}
