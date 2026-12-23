#include "native_imports.h"
.text
#define API_NATIVE_JUMP(name) .globl name; name: jmp *__imp_##name(%rip);
API_NATIVE_DIRECT_IMPORTS(API_NATIVE_JUMP)
#undef API_NATIVE_JUMP
