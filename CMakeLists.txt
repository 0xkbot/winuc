# 项目构建入口：Windows 原生后端（clang-cl + MASM + MSVC link），x64 与 x86 两套产物分别配置。
# 用法见 scripts/build.ps1。Unicorn 外部克隆与补丁见 scripts/fetch-unicorn.ps1。
cmake_minimum_required(VERSION 3.20)
project(winuc C)

set(UC_WIN_UNICORN_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/src/third_party/unicorn" CACHE PATH "Patched Unicorn source tree")

option(UC_WIN_COMMON_ONLY "只构建 L1 common 对象，不编排上层后端" OFF)
option(UC_WIN_RUNTIME_ONLY "构建现有 common、api、context 与 runtime 对象，不编排 loader/handler" OFF)
option(UC_WIN_API_CONTEXT_ONLY "构建 common、api 与 context 对象，保留其它模块的链接依赖" OFF)

if(CMAKE_SIZEOF_VOID_P EQUAL 8)
  set(UC_WIN_ARCH x64)
else()
  set(UC_WIN_ARCH x86)
endif()

# 二开代码统一的编译选项：GNU C11、闭集枚举检查、告警即错误。
set(UC_WIN_C_FLAGS
  /clang:-std=gnu11
  /clang:-masm=att
  /W4 -Wswitch-enum -Werror
  -Wno-unused-parameter
  /D_WIN32_WINNT=0x0A00 /DWIN32_LEAN_AND_MEAN /DUNICODE /D_UNICODE)

set(UC_WIN_BACKEND_SOURCES
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/common/core.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/common/pe.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/common/trace.c)

add_library(ucwin_backend OBJECT ${UC_WIN_BACKEND_SOURCES})
if(UC_WIN_ARCH STREQUAL "x86")
  target_compile_definitions(ucwin_backend PRIVATE WINUC_WOW64=1)
endif()
target_compile_options(ucwin_backend PRIVATE "$<$<COMPILE_LANGUAGE:C>:${UC_WIN_C_FLAGS}>")
target_include_directories(ucwin_backend PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
  ${CMAKE_CURRENT_BINARY_DIR})
target_include_directories(ucwin_backend SYSTEM PRIVATE ${UC_WIN_UNICORN_SOURCE_DIR}/include)
# 诊断格式化可在 VEH 中执行；禁止编译器把字节算法改写为 CRT 调用。
set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/src/backend/common/trace.c
  PROPERTIES COMPILE_OPTIONS "/GS-;/clang:-ffreestanding;/clang:-fno-builtin")

if(UC_WIN_COMMON_ONLY)
  return()
endif()

enable_language(ASM_MASM)
set(UC_WIN_API_CONTEXT_SOURCES
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/api/api.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/api/call.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/context/context.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/context/context_state.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/context/context_veh.c)
set(UC_WIN_CONTEXT_ASM ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/context/context_${UC_WIN_ARCH}.asm)
if(UC_WIN_ARCH STREQUAL "x86")
  set_source_files_properties(${UC_WIN_CONTEXT_ASM} PROPERTIES COMPILE_OPTIONS "/safeseh")
endif()
# LLVM's MASM frontend spells the same COFF SECREL relocation differently.
if(CMAKE_ASM_MASM_COMPILER MATCHES "llvm-ml")
  set_source_files_properties(${UC_WIN_CONTEXT_ASM} PROPERTIES COMPILE_DEFINITIONS "WINUC_LLVM_ML=1")
endif()
if(UC_WIN_API_CONTEXT_ONLY)
  target_sources(ucwin_backend PRIVATE ${UC_WIN_API_CONTEXT_SOURCES} ${UC_WIN_CONTEXT_ASM})
  return()
endif()
set(UC_WIN_EXECUTION_SOURCES
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/execute.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/thread.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/exception.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/time.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/memory/memory.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/memory/region.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/memory/uc_memory.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/memory/access.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/memory/atomic.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/memory/cache.c)
if(UC_WIN_RUNTIME_ONLY)
  target_sources(ucwin_backend PRIVATE ${UC_WIN_API_CONTEXT_SOURCES} ${UC_WIN_CONTEXT_ASM} ${UC_WIN_EXECUTION_SOURCES})
  target_include_directories(ucwin_backend SYSTEM PRIVATE
    ${UC_WIN_UNICORN_SOURCE_DIR}/msvc
    ${UC_WIN_UNICORN_SOURCE_DIR}/glib_compat
    ${UC_WIN_UNICORN_SOURCE_DIR}/qemu
    ${UC_WIN_UNICORN_SOURCE_DIR}/qemu/include
    ${UC_WIN_UNICORN_SOURCE_DIR}/qemu/tcg)
  return()
endif()

# ---- Unicorn 2.1.4（外部克隆，已打补丁）与后端同一 unicorn 目标 ----
set(UNICORN_ARCH "x86" CACHE STRING "" FORCE)
set(UNICORN_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(UNICORN_INSTALL OFF CACHE BOOL "" FORCE)
set(UNICORN_LEGACY_STATIC_ARCHIVE OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS ON CACHE BOOL "" FORCE)
add_subdirectory(${UC_WIN_UNICORN_SOURCE_DIR} src/third_party/unicorn)
# unicorn-common 也使用扩展后的 uc_priv.h，须能定位后端声明。
target_include_directories(unicorn-common PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# 后端直接编入 Unicorn：动态库 unicorn 与静态库 unicorn_static 都含 uc.c，二者同样加入后端。
# 普通签名保留承载 ABI 全范围；WoW64另编PE32持有的AMD64 NT目标图。
# 契约见 docs/modules/L2-runtime/api.md#签名生成器。
# 生成规则所在目录与使用它的 Unicorn 目标不同：经 sigdb_generate 目标排序，并在 Unicorn 目录标记为生成文件。
file(GLOB UC_WIN_SIGDB_GROUPS CONFIGURE_DEPENDS
  ${CMAKE_CURRENT_SOURCE_DIR}/scripts/sigdb/*.c
  ${CMAKE_CURRENT_SOURCE_DIR}/scripts/sigdb/*.cpp)
set(UC_WIN_SIGDB ${CMAKE_CURRENT_BINARY_DIR}/sigdb_${UC_WIN_ARCH}.c)
set(UC_WIN_LIBCLANG "${CMAKE_CURRENT_SOURCE_DIR}/build/llvm/bin/libclang.dll" CACHE FILEPATH "签名生成器使用的 libclang")
set(UC_WIN_SIGDB_EXPORTS ${CMAKE_CURRENT_BINARY_DIR}/sigdb_exports.h)
add_custom_command(OUTPUT ${UC_WIN_SIGDB} ${UC_WIN_SIGDB_EXPORTS}
  COMMAND powershell -NoProfile -ExecutionPolicy Bypass -File ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gen-sigdb.ps1
          -Arch ${UC_WIN_ARCH} -Libclang ${UC_WIN_LIBCLANG}
          -Groups ${CMAKE_CURRENT_SOURCE_DIR}/scripts/sigdb -Out ${UC_WIN_SIGDB}
  DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gen-sigdb.ps1
          ${CMAKE_CURRENT_SOURCE_DIR}/scripts/sigdb/generator.cs
          ${CMAKE_CURRENT_SOURCE_DIR}/scripts/sigdb ${UC_WIN_SIGDB_GROUPS}
  VERBATIM)
add_custom_target(sigdb_generate DEPENDS ${UC_WIN_SIGDB} ${UC_WIN_SIGDB_EXPORTS})
set_source_files_properties(${UC_WIN_SIGDB} DIRECTORY ${UC_WIN_UNICORN_SOURCE_DIR} PROPERTIES GENERATED TRUE)

file(GLOB_RECURSE UC_WIN_HANDLER_SOURCES CONFIGURE_DEPENDS
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/handler/*.c)
set(UC_WIN_RUNTIME_SOURCES
  ${UC_WIN_EXECUTION_SOURCES}
  ${UC_WIN_API_CONTEXT_SOURCES}
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/loader/image.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/loader/init.c
  ${UC_WIN_HANDLER_SOURCES}
  ${UC_WIN_SIGDB})
# 源文件属性按目录生效：后端源由 Unicorn 子目录的目标编译，属性须设在该目录。
set_source_files_properties(${UC_WIN_RUNTIME_SOURCES} DIRECTORY ${UC_WIN_UNICORN_SOURCE_DIR}
  PROPERTIES COMPILE_OPTIONS "${UC_WIN_C_FLAGS};-Wno-unused-command-line-argument") # Unicorn 目标自带 /std:c11，由 gnu11 覆盖
# ContextFlags 的实际访问违例须落入线程 handler 的局部 SEH；C 编译显式启用异步异常语义。
set_property(SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/handler/thread.c
  DIRECTORY ${UC_WIN_UNICORN_SOURCE_DIR} APPEND PROPERTY COMPILE_OPTIONS
  /clang:-Xclang=-fexceptions /clang:-Xclang=-fasync-exceptions)
set(UC_WIN_LOADER_ASM ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/loader/loader_${UC_WIN_ARCH}.asm)
list(APPEND UC_WIN_RUNTIME_SOURCES ${UC_WIN_CONTEXT_ASM} ${UC_WIN_LOADER_ASM})
if(UC_WIN_ARCH STREQUAL "x86")
  set_source_files_properties(${UC_WIN_CONTEXT_ASM} ${UC_WIN_LOADER_ASM}
    DIRECTORY ${UC_WIN_UNICORN_SOURCE_DIR} PROPERTIES COMPILE_OPTIONS "/safeseh")
endif()
if(CMAKE_ASM_MASM_COMPILER MATCHES "llvm-ml")
  set_source_files_properties(${UC_WIN_CONTEXT_ASM}
    DIRECTORY ${UC_WIN_UNICORN_SOURCE_DIR} PROPERTIES COMPILE_DEFINITIONS "WINUC_LLVM_ML=1")
endif()
if(UC_WIN_ARCH STREQUAL "x86")
  include(${CMAKE_CURRENT_SOURCE_DIR}/scripts/native-objects.cmake)
  list(APPEND UC_WIN_RUNTIME_SOURCES ${UC_WIN_NATIVE_OBJECTS})
endif()
foreach(uc_target unicorn unicorn_static)
  target_sources(${uc_target} PRIVATE ${UC_WIN_RUNTIME_SOURCES})
  target_include_directories(${uc_target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_BINARY_DIR})
  target_include_directories(${uc_target} SYSTEM PRIVATE ${UC_WIN_UNICORN_SOURCE_DIR}/include)
  # COM / DXGI 主动初始化及 GUID；oleaut32 在 WMI 创建后使用（docs/handlers/hardware/hardware.md#专项方法绑定）。
  # UI 的窗口确认消息使用 user32；comctl32 原入口由实际导出绑定借用。
  target_link_libraries(${uc_target} PRIVATE ucwin_backend ntdll kernelbase synchronization wbemuuid dxgi dxguid uuid ole32 oleaut32 advapi32 user32)
  add_dependencies(${uc_target} sigdb_generate)
  if(UC_WIN_ARCH STREQUAL "x86")
    target_compile_definitions(${uc_target} PRIVATE WINUC_WOW64=1)
    add_dependencies(${uc_target} native_metadata_generate native_objects_generate)
  endif()
endforeach()
target_include_directories(x86_64-softmmu PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
if(UC_WIN_ARCH STREQUAL "x86")
  target_compile_definitions(x86_64-softmmu PRIVATE WINUC_WOW64=1)
  target_compile_definitions(unicorn-common PRIVATE WINUC_WOW64=1)
endif()
# unicorn.dll 延迟导入 oleaut32：不在装载时把它带入样本进程（首次使用时 WMI 已装载该模块）。
target_link_libraries(unicorn PRIVATE delayimp)
target_link_options(unicorn PRIVATE /DELAYLOAD:oleaut32.dll /OPT:NOREF)

# Reuse Unicorn's existing DLL entry; only the real thread-detach reason enters runtime cleanup.
set(UC_WIN_DLLMAIN ${UC_WIN_UNICORN_SOURCE_DIR}/msvc/unicorn/dllmain.cpp)
set_source_files_properties(${UC_WIN_DLLMAIN} DIRECTORY ${UC_WIN_UNICORN_SOURCE_DIR} PROPERTIES LANGUAGE C)
target_sources(unicorn PRIVATE ${UC_WIN_DLLMAIN})
