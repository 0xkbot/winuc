/* 基础 Windows/NT 与既有固定方法签名。 */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <commctrl.h>
#include <mmsystem.h>
#include <winternl.h>
#include <process.h>
#include <tlhelp32.h>
#include <psapi.h>
#include <wininet.h>
#include <winhttp.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wincrypt.h>
#include <bcrypt.h>
#include <iphlpapi.h>

#include <d3d11.h>
#include <dxgi1_6.h>
/* COM 方法使用 SDK 槽名，避免 GDI 的 GetObject A/W 宏改写方法名。 */
#undef GetObject
#include <wbemcli.h>

#include <setupapi.h>
#include <winioctl.h>
#include "../../src/backend/runtime/handler/memory_api.h"
#include "../../src/backend/runtime/handler/registry.h"
#include "../../src/backend/runtime/handler/system.h"
#include "../../src/backend/runtime/handler/thread_api.h"
#include "../../src/backend/runtime/handler/time.h"
#include "../../src/backend/runtime/handler/ui_api.h"
#include "../../src/backend/runtime/handler/volume.h"

/* SDK未公开的线程创建入口；形状与本次同原型handler一致。 */
struct _PS_ATTRIBUTE_LIST;
NTSYSAPI NTSTATUS NTAPI NtCreateThreadEx(PHANDLE ThreadHandle, ACCESS_MASK DesiredAccess,
    POBJECT_ATTRIBUTES ObjectAttributes, HANDLE ProcessHandle, NTSTATUS (NTAPI *StartRoutine)(PVOID),
    PVOID Argument, ULONG CreateFlags, SIZE_T ZeroBits, SIZE_T StackSize, SIZE_T MaximumStackSize,
    struct _PS_ATTRIBUTE_LIST *AttributeList);
