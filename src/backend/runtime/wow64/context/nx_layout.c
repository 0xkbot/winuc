#include "nx.h"

/* The PE32 TLS declaration uses these AMD64 compile-time values. */
__attribute__((section(".w64size"), used))
const DWORD wow64_nx_layout[] = {sizeof(wow64_nx_input_t), _Alignof(wow64_nx_input_t)};
