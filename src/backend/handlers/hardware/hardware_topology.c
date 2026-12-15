/* One topology generator, compiled against the actual output ABI. */
#include "hardware.h"
#include "hardware_int.h"
#include "backend/common_abi_int.h"
#define CACHE_COUNT (sizeof(g_hardware_profile.caches) / sizeof(g_hardware_profile.caches[0]))
KAFFINITY hardware_processor_mask(void) { return ((KAFFINITY)1 << hardware_logical_processors()) - 1; }
#include "hardware_topology_int.h"
