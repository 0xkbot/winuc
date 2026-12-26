#ifndef WINUC_PROCESS_H
#define WINUC_PROCESS_H
#include "backend/common/common.h"

/** @brief 在样本执行前的 HOST 初始化阶段写入既定的 PEB 调试初值，供样本原生读取。 */
void process_init(void);
/* loader 发布的进程期样本身份与原文件完整路径；handler 只读借用原存储。 */
extern gaddr_t runtime_image_module;
extern const wchar_t * runtime_image_path;

#endif
