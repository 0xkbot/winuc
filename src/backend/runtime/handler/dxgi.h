#ifndef WINUC_DXGI_H
#define WINUC_DXGI_H

/* api_init 的 HOST 初始化帧，无项目锁、非 VEH；临时 COM 引用在本帧释放。 */
void dxgi_init(void);

#endif
