/* 系统加密入口适配；契约见 docs/handlers/crypto/crypto.md#系统加密。 */
#ifndef UC_WIN_CRYPTO_H
#define UC_WIN_CRYPTO_H

#include "backend/dispatch/api.h"

typedef struct crypto_ustring {
    DWORD length;
    DWORD maximum_length;
    BYTE *buffer;
} crypto_ustring_t;

/* 当前承载线程、样本环境、真实调用帧、无项目锁、非 VEH。
 * b、data、key及缓冲仅本次借用，不转移所有权，不复制数据。
 * 返回系统实际NTSTATUS；保留其输出、部分写入、错误值与原生异常。
 * Wine内部模块/入口解析实际失败沿common致命通道记录并终止。 */
NTSTATUS crypto_system_function033(const api_binding_t *b, crypto_ustring_t *data,
                                  const crypto_ustring_t *key);

#endif
