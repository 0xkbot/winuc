#ifndef WINUC_DXGI_H
#define WINUC_DXGI_H

/**
 * @brief 按首个实际适配器的方法地址登记 DXGI 描述 handler。
 * @note 由 api_init 的 HOST 帧在 VEH 之外调用，调用点不持项目锁。临时 COM 引用在本帧释放。
 */
void dxgi_init(void);

#endif
