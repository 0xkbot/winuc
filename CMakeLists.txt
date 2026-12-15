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
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/memory/region_read.c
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
set(UC_WIN_SIGDB)
set(UC_WIN_LIBCLANG "${CMAKE_CURRENT_SOURCE_DIR}/build/llvm/bin/libclang.dll" CACHE FILEPATH "签名生成器使用的 libclang")
foreach(sigdb_arch x86 x64)
  set(sigdb_source ${CMAKE_CURRENT_BINARY_DIR}/sigdb_${sigdb_arch}.c)
  list(APPEND UC_WIN_SIGDB ${sigdb_source})
  add_custom_command(OUTPUT ${sigdb_source}
    COMMAND powershell -NoProfile -ExecutionPolicy Bypass -File ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gen-sigdb.ps1
            -Arch ${sigdb_arch} -Libclang ${UC_WIN_LIBCLANG}
            -Header ${CMAKE_CURRENT_SOURCE_DIR}/scripts/sigdb.h -Out ${sigdb_source}
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gen-sigdb.ps1 ${CMAKE_CURRENT_SOURCE_DIR}/scripts/sigdb.h
    VERBATIM)
endforeach()
add_custom_target(sigdb_generate DEPENDS ${UC_WIN_SIGDB})
set_source_files_properties(${UC_WIN_SIGDB} DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/src/third_party/unicorn PROPERTIES GENERATED TRUE)

set(UC_WIN_RUNTIME_SOURCES
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/execute.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/access.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/thread.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/context.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/context_native32.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/env_atomic.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/context_probe.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/exception.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/trace/trace_log.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/dispatch/api.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/dispatch/call.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/syscall.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/memory/memory_hook.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/handlers/native_policy.c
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
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/handlers/hardware/hardware_identity.c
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
  # AMD64 code shares the PE32 image. Keep the compiler's native unwind data;
  # the runtime registers the .hgpda$M range with native RtlAddFunctionTable.
  find_program(UC_WIN_ML64 NAMES ml64.exe
    HINTS "$ENV{VCToolsInstallDir}/bin/Hostx64/x64" REQUIRED)
  set(UC_WIN_NATIVE64_SHARED_C
    ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/memory/region_read.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/handlers/hardware/hardware_query.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/handlers/hardware/hardware_io.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/handlers/hardware/hardware_identity.c)
  set(UC_WIN_NATIVE64_C ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/common_native64.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/context_native64.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/memory/memory_native64.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/handlers/native_policy64.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/handlers/time_native64.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/dispatch/call_native64.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/trace/trace_native64.c
    ${UC_WIN_NATIVE64_SHARED_C})
  set(UC_WIN_NATIVE64_ASM ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/context_native_x64.asm
    ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/context_native_call_x64.asm
    ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/context_native_probe_x64.asm)
  set(UC_WIN_NATIVE64_OBJECTS)
  foreach(native_source IN LISTS UC_WIN_NATIVE64_C UC_WIN_NATIVE64_ASM)
    get_filename_component(native_name ${native_source} NAME_WE)
    set(native_raw ${CMAKE_CURRENT_BINARY_DIR}/${native_name}.amd64.obj)
    set(native_object ${CMAKE_CURRENT_BINARY_DIR}/${native_name}.native.obj)
    if(native_source IN_LIST UC_WIN_NATIVE64_C)
      set(native_exception_options)
      set(native_source_options)
      if(native_name STREQUAL "common_native64" OR native_name STREQUAL "native_policy64" OR native_source IN_LIST UC_WIN_NATIVE64_SHARED_C)
        set(native_exception_options /EHa)
      endif()
      if(native_source IN_LIST UC_WIN_NATIVE64_SHARED_C)
        set(native_source_options /DUC_WIN_NATIVE64)
      endif()
      add_custom_command(OUTPUT ${native_raw}
        COMMAND ${CMAKE_C_COMPILER} /nologo /c /O2 /Gy- /GS- /Zl
          /clang:--target=x86_64-pc-windows-msvc /clang:-ffreestanding /clang:-fno-builtin
          /clang:-funwind-tables /clang:-fasynchronous-unwind-tables
          ${native_exception_options}
          ${native_source_options}
          ${UC_WIN_C_FLAGS}
          /I${CMAKE_CURRENT_SOURCE_DIR}/src
          /I${CMAKE_CURRENT_SOURCE_DIR}/src/third_party/unicorn/include
          ${native_source} /Fo${native_raw}
        DEPENDS ${native_source}
          ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/common.h
          ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/common_int.h
          ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/memory/region.h
          ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/memory/region_int.h
          ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/context_native.h
          ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/context_amd64_int.h
          ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/runtime.h
          ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/memory/memory_int.h
          ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/handlers/native_policy_int.h
          ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/handlers/h_time.h
          ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/handlers/time_int.h
          ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/handlers/time_view_int.h
          ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/dispatch/call.h
          ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/dispatch/call_int.h
          ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/trace/trace.h
          ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/trace/trace_format_int.h
          ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/handlers/registry.h
          ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/handlers/device.h
          ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/handlers/thread.h
          ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/handlers/system.h
          ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/handlers/hardware/hardware_topology_int.h
          ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/handlers/hardware/hardware_data_int.h
          ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/handlers/hardware/hardware_native_int.h
          ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/handlers/hardware/hardware_text_int.h
          ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/handlers/native_thread_int.h
        VERBATIM)
    else()
      add_custom_command(OUTPUT ${native_raw}
        COMMAND ${UC_WIN_ML64} /nologo /c /Fo${native_raw} ${native_source}
        DEPENDS ${native_source}
        VERBATIM)
    endif()
    add_custom_command(OUTPUT ${native_object}
      COMMAND powershell -NoProfile -ExecutionPolicy Bypass -File
        ${CMAKE_CURRENT_SOURCE_DIR}/scripts/pack-native-object.ps1
        -InputObject ${native_raw} -OutputObject ${native_object}
      DEPENDS ${native_raw} ${CMAKE_CURRENT_SOURCE_DIR}/scripts/pack-native-object.ps1
      VERBATIM)
    list(APPEND UC_WIN_NATIVE64_OBJECTS ${native_object})
  endforeach()
  add_custom_target(ucwin_native64 DEPENDS ${UC_WIN_NATIVE64_OBJECTS})
  set_source_files_properties(${UC_WIN_NATIVE64_OBJECTS}
    DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/src/third_party/unicorn
    PROPERTIES GENERATED TRUE EXTERNAL_OBJECT TRUE)
  set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/context_x86.asm
    ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/common_native_x86.asm
    ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/loader/tls_x86.asm
    DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/src/third_party/unicorn PROPERTIES COMPILE_OPTIONS "/safeseh")
  list(APPEND UC_WIN_RUNTIME_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/context_x86.asm
    ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/common_native_x86.asm
    ${UC_WIN_NATIVE64_OBJECTS}
    ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/loader/tls_x86.asm)
endif()
target_include_directories(ucwin_backend PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/third_party/unicorn/include)
foreach(uc_target unicorn unicorn_static)
  target_sources(${uc_target} PRIVATE ${UC_WIN_RUNTIME_SOURCES})
  target_include_directories(${uc_target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
  # COM 部分：GUID 静态库；oleaut32 只在 WMI 已装载它之后使用（docs/handlers/hardware.md#专项方法绑定）。
  target_link_libraries(${uc_target} PRIVATE ucwin_backend ntdll synchronization wbemuuid dxguid uuid oleaut32 advapi32)
  add_dependencies(${uc_target} sigdb_generate)
  if(UC_WIN_ARCH STREQUAL "x86")
    add_dependencies(${uc_target} ucwin_native64)
  endif()
endforeach()
target_include_directories(x86_64-softmmu PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# unicorn.dll 延迟导入 oleaut32：不在装载时把它带入样本进程（首次使用时 WMI 已装载该模块）。
target_link_libraries(unicorn PRIVATE delayimp)
target_link_options(unicorn PRIVATE /DELAYLOAD:oleaut32.dll)
