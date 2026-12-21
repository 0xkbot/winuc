/* kernelbase 的 time 候选原型；SDK time.h 的内联包装不作为导出声明采集。
 * 旧 msvcrt 的字面 time 直接复用 _time32 / _time64 的实际签名。 */
#include <corecrt.h>
time_t __cdecl time(time_t *result);
