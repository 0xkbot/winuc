# context/context_carrier.c：线程环境与现场机制

对应目标源码：`src/backend/runtime/context/context_carrier.c`。公共声明归 runtime.h，runtime 内部共享声明归 runtime_int.h；完整类型与接口在本页随职责定义，文件私有声明随实际执行流程说明。

### PE32 内的原生代码承载

PE32 构建将自有原生 C 与汇编单独编译为 AMD64 COFF，再交给原 PE32 链接目标。构建转换只改变 COFF 容器的机器标记、外部 C 符号装饰、节名与对应重定位类型；机器指令和真实展开数据保持 AMD64 语义。原生代码通过 RIP 相对引用访问自身数据与入口，64 位系统入口地址由初始化交付，不在源文件中建立需要绝对 64 位重定位的静态指针。

`REL32` 与其带尾部字节数的变体映射为 I386 的 PC 相对重定位，尾部字节数合入原有加数；`ADDR32NB` 保持相对当前映像的 RVA，`ADDR32` 保持本 PE32 映像内的完整地址。构建转换不将 `ADDR64` 截断为 32 位。实际编译产物出现当前承载格式不能表达的重定位时，构建操作按未实现的重定位类型失败，不生成可被误用的对象。

AMD64 `.text` / `.xdata` / `.pdata` 分别并入 `.hgtext` / `.hgxda$M` / `.hgpda$M`。PE32 runtime 以 `.hgpda$A` 与 `.hgpda$Z` 的 DWORD 标记取得中间真实函数表，在执行任何原生入口前将其交给原生 `RtlAddFunctionTable`；基址为承载 PE32 模块的实际基址。

函数表与代码均随同一后端映像存活，不能只嵌入代码而丢掉展开数据。[Windows 函数表职责](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtladdfunctiontable)。

原生 C 编译显式启用完整展开表，并关闭函数分节；每个对象中的代码与函数表保持编译器的地址顺序。MASM 的 `.text$mn` 同样归入 `.hgtext`，与按同一对象顺序连接的 `.hgpda$M` 对应。

两种真实 ABI 的 VEH 登记与链首维护共用算法，各自持有 Windows 链句柄和叶锁。注册、链首维护和普通异常分派在当前所属端执行；实际 Add/Remove 失败释放叶锁后经后端诊断日志记录并终止。归属和同步规则见 [NX 交接](context_veh.md#nx-交接)。

实际调用返回及系统未处理异常通知只使用同一环境切换，见 [runtime](../execute.md#真实调用返回与异常)。
