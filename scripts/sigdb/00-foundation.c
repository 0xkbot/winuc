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
#include "../../src/backend/runtime/handler/system_api.h"
#include "../../src/backend/runtime/handler/thread_api.h"
#include "../../src/backend/runtime/handler/time.h"
#include "../../src/backend/runtime/handler/ui_api.h"
#include "../../src/backend/runtime/handler/volume.h"

struct _PS_ATTRIBUTE_LIST;
/**
 * @brief 在目标进程按给定入口创建线程。签名采集使用与当前调用路径一致的原型。
 * @param[out] ThreadHandle 接收新线程的句柄。
 * @param DesiredAccess 请求授予新线程句柄的访问权限。
 * @param ObjectAttributes 可选的线程对象属性。
 * @param ProcessHandle 新线程所属的进程句柄。
 * @param StartRoutine 新线程的起始例程。
 * @param Argument 传给起始例程的参数。
 * @param CreateFlags 控制线程创建行为的标志。
 * @param ZeroBits 限制新线程栈基址高位的设置。
 * @param StackSize 请求的初始栈提交大小，单位为字节。
 * @param MaximumStackSize 请求的栈保留大小，单位为字节。
 * @param AttributeList 可选的原生线程创建属性列表。
 * @return Windows 交付的线程创建状态。
 */
NTSYSAPI NTSTATUS NTAPI NtCreateThreadEx(PHANDLE ThreadHandle, ACCESS_MASK DesiredAccess,
    POBJECT_ATTRIBUTES ObjectAttributes, HANDLE ProcessHandle, NTSTATUS (NTAPI *StartRoutine)(PVOID),
    PVOID Argument, ULONG CreateFlags, SIZE_T ZeroBits, SIZE_T StackSize, SIZE_T MaximumStackSize,
    struct _PS_ATTRIBUTE_LIST *AttributeList);
