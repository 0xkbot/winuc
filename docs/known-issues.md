# 已知问题（不修复）

| 问题描述 | 样本 hash（MD5） |
|---|---|
| 样本通过静态依赖 DLL 在进程启动时改写启动 CONTEXT，将 EXE 入口重定向到 DLL 指定的代码。以该 EXE 为 Uc 执行对象时，WinUc 使用 LoadLibrary 动态初始化依赖，DllMain 第三参数为 NULL，未提供启动 CONTEXT，也未消费其入口改写，无法按样本原有启动链进入重定向目标。 | `be745f0aea15a96ed232accb6e346932` |
