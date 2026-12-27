/* kernelbase 的 time 候选原型；SDK time.h 的内联包装不作为导出声明采集。
 * 旧 msvcrt 的字面 time 直接复用 _time32 / _time64 的实际签名。 */
#include <corecrt.h>

/**
 * @brief 为 kernelbase 的 time 导出采集使用当前目标 time_t 宽度的签名。
 * @param[out] result 可选的时间值接收地址。
 * @return 从 Unix 纪元起算的秒数，取值失败时为 (time_t)-1。
 */
time_t __cdecl time(time_t *result);
