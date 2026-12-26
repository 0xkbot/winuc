#ifndef WINUC_WBEM_H
#define WINUC_WBEM_H

/**
 * @brief 初始化原生 WMI 服务方法和本地 COM 方法的地址登记，初始化结束后归还临时 COM 引用。
 * @note 由 api_init 在 HOST 初始化帧中调用，调用时无项目锁且不在 VEH 中。
 */
void wbem_init(void);
#endif
