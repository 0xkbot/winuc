/* WMI 模块外部初始化入口；内部对象与 HOOK 声明归 wbem_int.h。 */
#ifndef UC_WIN_WBEM_H
#define UC_WIN_WBEM_H

/* guest 前主动创建 Locator / Services，取得固定方法地址；释放临时接口后登记。
 * 无项目锁、非 VEH；本次 COM 初始化成功时配对 CoUninitialize，实际失败沿 common。 */
void wbem_init(void);

#endif
