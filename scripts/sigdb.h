/* 签名生成器的输入（docs/trace/signatures.md#签名生成器）：扩充 API 覆盖只改此文件。
 * winsock2.h 须先于 windows.h，否则 windows.h 引入的 winsock.h 与之冲突。 */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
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

/* SDK未公开的线程创建入口；形状与本次同原型handler一致。 */
struct _PS_ATTRIBUTE_LIST;
NTSYSAPI NTSTATUS NTAPI NtCreateThreadEx(PHANDLE ThreadHandle, ACCESS_MASK DesiredAccess,
    POBJECT_ATTRIBUTES ObjectAttributes, HANDLE ProcessHandle, NTSTATUS (NTAPI *StartRoutine)(PVOID),
    PVOID Argument, ULONG CreateFlags, SIZE_T ZeroBits, SIZE_T StackSize, SIZE_T MaximumStackSize,
    struct _PS_ATTRIBUTE_LIST *AttributeList);

/* SDK 未公开的 NT 写入；同原型归档 handler 保留原完成量指针。 */
NTSYSAPI NTSTATUS NTAPI NtWriteVirtualMemory(HANDLE ProcessHandle, PVOID BaseAddress,
    PVOID Buffer, SIZE_T NumberOfBytesToWrite, PSIZE_T NumberOfBytesWritten);
