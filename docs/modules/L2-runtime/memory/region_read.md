# region_read.c：受管范围的无锁读侧

对应目标实现：[src/backend/runtime/memory/region_read.c](../../../../src/backend/runtime/memory/region_read.c)。本文件服务取指、NX与查询消费者；结果按值交付，借用结束后不保留表指针。

## 类型与接口

### 范围查询公共声明

```c
// 按值返回；先登记原子读者借用、再加载当前表，复制完结束借用；无锁、不等待、不分配，可在 VEH 调用。
bool region_lookup(gaddr_t p, region_info_t * __ptr64 out);
```

## 声明、实现与消费者

公共声明归 runtime.h，层内共享声明归 runtime_int.h。

## 读侧查询与借用接口

当前表、region_info_t及region_table_t完整定义集中在 [region.c](region.md#接口与块结构)；本文件只借用已发布不可变表，不持有第二份当前根。

```c
/* 登记读者并加载当前不可变表，返回本次借用；在同一调用帧与 release 配对。
 * 不跨 UC 执行、guest 回调或 HOST/GUEST 切换；VEH 查询不分配、不等待。
 * 普通 snapshot 在持有该表借用时于锁外分配数组并 memcpy，保证容量与内容来自同一张表。 */
static inline region_table_t * __ptr64 region_table_borrow(void);
/* 结束当前读者的一次借用，仅递减计数；不直接回收旧表、不等待写者，无失败返回。 */
static inline void region_table_release(void);
```

### 两种 ABI 的表访问

region 模块唯一持有根、表、计数、回收链、叶锁和版本；内部指针和地址统一为 64 位，表使用同一布局。读写均由当前执行环境中的普通调用完成，不因表在哪一种构建中定义而切换位数，不复制表或锁，也不转交 HOST 执行。

GUEST handler 可在真实调用帧中直接完成 region 发布及旧表回收；系统页面查询和撤 X 在锁外，叶锁内仅处理自有元数据。`region_lookup` 与 `region_table_borrow/release` 保留同一当前表的借用规则。跨位数读者使用同一固定宽度布局，写者使用唯一权威布局，均不因此切换线程上下文。
