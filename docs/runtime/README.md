# runtime：执行与 Windows 交接

WinUc 封装 UC 并增加 Windows API 复用能力；Python 脚本通过 Uc 使用 UC 的执行及分析能力，见[项目定位](../README.md#项目定位)。底层通过原 `uc_open` / `uc_ctl` 接入 Windows 后端，不新增公开 C 函数；Python 方法的封装契约与当前实现见[Python 绑定](interfaces.md#python-绑定)。原子操作、取指与代码缓存的既有实现契约见下文 [emu](#emu)。

## 阅读导航

| 阅读目标 | 所属契约 |
|---|---|
| 构造、完整运行、Python 方法和 CPU/context | [接口](interfaces.md) |
| 原生交接、现场、NX、callback、返回和关闭 | [执行与续行](execution.md) |
| 线程身份、分析暂停、资源登记和回收 | [线程与实例状态](threads.md) |
| 真实地址访问、GUEST 探测和原子操作 | [访存](memory.md) |
| 翻译缓存、代码变更、指令能力和跳转缓冲区 | [翻译与执行缓存](translation.md) |

## emu

接管实例在同一个 Windows 真实地址空间中执行。Unicorn 拥有当前 CPU、用户 hook 和翻译缓存；region 拥有 guest 归属与执行权限；Windows 处理页面提交、读写保护及真实系统调用。

执行边界及事件结果见[执行与续行](execution.md)，真实访存见[访存](memory.md)，代码变化的消费见[翻译与执行缓存](translation.md)。普通 Uc 保持原 Unicorn 路径。
