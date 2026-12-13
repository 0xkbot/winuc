# 项目构建入口：Windows 原生后端（clang-cl + MASM + MSVC link），x64 与 x86 两套产物分别配置。
# 用法见 scripts/build.ps1。Unicorn 外部克隆与补丁见 scripts/fetch-unicorn.ps1。
cmake_minimum_required(VERSION 3.20)
project(winuc C ASM_MASM)

if(CMAKE_SIZEOF_VOID_P EQUAL 8)
  set(UC_WIN_ARCH x64)
else()
  set(UC_WIN_ARCH x86)
endif()

# 二开代码统一的编译选项：GNU C11、闭集枚举检查、告警即错误。
set(UC_WIN_C_FLAGS
  /clang:-std=gnu11
  /W4 -Wswitch-enum -Werror
  -Wno-unused-parameter
  /D_WIN32_WINNT=0x0A00 /DWIN32_LEAN_AND_MEAN /DUNICODE /D_UNICODE)

set(UC_WIN_BACKEND_SOURCES
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/common.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/trace/trace.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/memory/region.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/memory/memory.c)

add_library(ucwin_backend OBJECT ${UC_WIN_BACKEND_SOURCES})
target_compile_options(ucwin_backend PRIVATE ${UC_WIN_C_FLAGS})
# 保留实际 C 拷贝调用，让 x64 / WoW64 的实际访存异常沿 Windows 调用帧进入局部 SEH。
set_property(SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/common.c APPEND PROPERTY
  COMPILE_OPTIONS /clang:-fno-builtin-memcpy)
target_include_directories(ucwin_backend PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)

# ---- Unicorn 2.1.4（外部克隆，已打补丁）与后端同一 unicorn 目标 ----
set(UNICORN_ARCH "x86" CACHE STRING "" FORCE)
set(UNICORN_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(UNICORN_INSTALL OFF CACHE BOOL "" FORCE)
set(UNICORN_LEGACY_STATIC_ARCHIVE OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS ON CACHE BOOL "" FORCE)
# 不增量链接：汇编导出的指令标号（陷阱桩、探测访问指令）须是真实地址，增量链接把它们改指 ILT 跳板。
add_link_options(/INCREMENTAL:NO)
add_subdirectory(src/third_party/unicorn)
# 后端直接编入 Unicorn：动态库 unicorn 与静态库 unicorn_static 都含 uc.c，二者同样加入后端。
# 日志签名表（docs/trace.md#签名生成器）：构建期以所选 LLVM 的 libclang 按目标位数生成，不入库。
# 生成规则所在目录与使用它的 Unicorn 目标不同：经 sigdb_generate 目标排序，并在 Unicorn 目录标记为生成文件。
set(UC_WIN_SIGDB ${CMAKE_CURRENT_BINARY_DIR}/sigdb_${UC_WIN_ARCH}.c)
set(UC_WIN_LIBCLANG "${CMAKE_CURRENT_SOURCE_DIR}/build/llvm/bin/libclang.dll" CACHE FILEPATH "签名生成器使用的 libclang")
add_custom_command(OUTPUT ${UC_WIN_SIGDB}
  COMMAND powershell -NoProfile -ExecutionPolicy Bypass -File ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gen-sigdb.ps1
          -Arch ${UC_WIN_ARCH} -Libclang ${UC_WIN_LIBCLANG}
          -Header ${CMAKE_CURRENT_SOURCE_DIR}/scripts/sigdb.h -Out ${UC_WIN_SIGDB}
  DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gen-sigdb.ps1 ${CMAKE_CURRENT_SOURCE_DIR}/scripts/sigdb.h
  VERBATIM)
add_custom_target(sigdb_generate DEPENDS ${UC_WIN_SIGDB})
set_source_files_properties(${UC_WIN_SIGDB} DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/src/third_party/unicorn PROPERTIES GENERATED TRUE)

set(UC_WIN_RUNTIME_SOURCES
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/execute.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/access.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/thread.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/context.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/env_atomic.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/trace/trace_log.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/dispatch/api.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/dispatch/call.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/syscall.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/memory/memory_hook.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/handlers/thread.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/loader/image.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/handlers/process.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/handlers/registry.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/handlers/device.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/handlers/volume.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/handlers/system.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/handlers/display.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/handlers/d3d11.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/handlers/hardware/wbem_binding.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/handlers/hardware/dxgi_binding.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/handlers/hardware/hardware_query.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/handlers/hardware/hardware_io.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/handlers/hardware/hardware.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/handlers/hardware/wbem_query.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/handlers/hardware/wbem_text.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/handlers/hardware/wbem_view.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/handlers/hardware/wbem_enum.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/handlers/hardware/wbem.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/handlers/hardware/dxgi.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/handlers/time.c
  ${UC_WIN_SIGDB})
# 源文件属性按目录生效：后端源由 Unicorn 子目录的目标编译，属性须设在该目录。
set_source_files_properties(${UC_WIN_RUNTIME_SOURCES} DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/src/third_party/unicorn
  PROPERTIES COMPILE_OPTIONS "${UC_WIN_C_FLAGS};-Wno-unused-command-line-argument") # Unicorn 目标自带 /std:c11，由 gnu11 覆盖
set_property(SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/execute.c
  DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/src/third_party/unicorn
  APPEND PROPERTY COMPILE_OPTIONS /clang:-fno-builtin-memcmp)
set_property(SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/handlers/thread.c
  DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/src/third_party/unicorn
  APPEND PROPERTY COMPILE_OPTIONS /clang:-fno-builtin-memcpy)
if(UC_WIN_ARCH STREQUAL "x64")
  list(APPEND UC_WIN_RUNTIME_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/context_x64.asm
    ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/loader/tls_x64.asm)
else()
  set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/context_x86.asm
    ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/loader/tls_x86.asm
    DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/src/third_party/unicorn PROPERTIES COMPILE_OPTIONS "/safeseh")
  list(APPEND UC_WIN_RUNTIME_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/context_x86.asm
    ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/loader/tls_x86.asm)
endif()
target_include_directories(ucwin_backend PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/third_party/unicorn/include)
foreach(uc_target unicorn unicorn_static)
  target_sources(${uc_target} PRIVATE ${UC_WIN_RUNTIME_SOURCES})
  target_include_directories(${uc_target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
  # COM 部分：GUID 静态库；oleaut32 只在 WMI 已装载它之后使用（docs/handlers/hardware.md#专项方法绑定）。
  target_link_libraries(${uc_target} PRIVATE ucwin_backend ntdll synchronization wbemuuid dxguid uuid oleaut32 psapi)
  add_dependencies(${uc_target} sigdb_generate)
endforeach()
target_include_directories(x86_64-softmmu PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# unicorn.dll 延迟导入 oleaut32：不在装载时把它带入样本进程（首次使用时 WMI 已装载该模块）。
target_link_libraries(unicorn PRIVATE delayimp)
target_link_options(unicorn PRIVATE /DELAYLOAD:oleaut32.dll)
