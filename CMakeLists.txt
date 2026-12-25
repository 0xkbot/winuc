# 项目构建入口：Windows 原生后端（clang-cl + MASM + MSVC link），x64 与 x86 两套产物分别配置。
# 用法见 scripts/build.ps1。Unicorn 外部克隆与补丁见 scripts/fetch-unicorn.ps1。
cmake_minimum_required(VERSION 3.20)
project(winuc C)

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
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/common/trace.c)

add_library(ucwin_backend OBJECT ${UC_WIN_BACKEND_SOURCES})
target_compile_options(ucwin_backend PRIVATE "$<$<COMPILE_LANGUAGE:C>:${UC_WIN_C_FLAGS}>")
target_include_directories(ucwin_backend PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
  ${CMAKE_CURRENT_BINARY_DIR})
target_include_directories(ucwin_backend SYSTEM PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/third_party/unicorn/include)
# 诊断格式化可在 VEH 中执行；禁止编译器把字节算法改写为 CRT 调用。
set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/src/backend/common/trace.c
  PROPERTIES COMPILE_OPTIONS "/GS-;/clang:-ffreestanding;/clang:-fno-builtin")

if(UC_WIN_COMMON_ONLY)
  return()
endif()

if(UC_WIN_ARCH STREQUAL "x86")
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  set(UC_WIN_WOW64_DIR ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/wow64)
  set(UC_WIN_WOW64_OUT ${CMAKE_CURRENT_BINARY_DIR}/wow64)
  set(UC_WIN_WOW64_C_FLAGS "" CACHE STRING "Additional AMD64 compiler flags for the WoW64 objects")
  separate_arguments(UC_WIN_WOW64_C_FLAGS_LIST NATIVE_COMMAND "${UC_WIN_WOW64_C_FLAGS}")
  set(UC_WIN_WOW64_NATIVE_C_FLAGS ${UC_WIN_C_FLAGS} ${UC_WIN_WOW64_C_FLAGS_LIST}
    /O2 /GS- /Zl /DWINUC_WOW64_NATIVE
    /clang:-ffreestanding /clang:-fno-builtin /clang:-fno-addrsig
    /clang:-Xclang=-fexceptions /clang:-Xclang=-fasync-exceptions
    /I${CMAKE_CURRENT_SOURCE_DIR}/src /I${UC_WIN_WOW64_OUT}
    /imsvc${CMAKE_CURRENT_SOURCE_DIR}/src/third_party/unicorn/include)
endif()

enable_language(ASM_MASM)
set(UC_WIN_API_CONTEXT_SOURCES
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/api/api.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/api/call.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/context/context.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/context/context_state.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/context/context_veh.c)
set(UC_WIN_CONTEXT_DIR ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/context)
set(UC_WIN_CONTEXT_ASM ${UC_WIN_CONTEXT_DIR}/context_${UC_WIN_ARCH}.asm)
set(UC_WIN_CONTEXT_CAPTURE ${UC_WIN_CONTEXT_DIR}/context_capture_x64.inc)
if(UC_WIN_ARCH STREQUAL "x86")
  set_source_files_properties(${UC_WIN_CONTEXT_ASM} PROPERTIES COMPILE_OPTIONS "/safeseh")
else()
  set_source_files_properties(${UC_WIN_CONTEXT_ASM} PROPERTIES
    COMPILE_OPTIONS "/I${UC_WIN_CONTEXT_DIR}" OBJECT_DEPENDS "${UC_WIN_CONTEXT_CAPTURE}")
endif()
# LLVM's MASM frontend spells the same COFF SECREL relocation differently.
if(CMAKE_ASM_MASM_COMPILER MATCHES "llvm-ml")
  set_source_files_properties(${UC_WIN_CONTEXT_ASM} PROPERTIES COMPILE_DEFINITIONS "WINUC_LLVM_ML=1")
endif()
if(UC_WIN_API_CONTEXT_ONLY OR UC_WIN_RUNTIME_ONLY)
  target_include_directories(ucwin_backend SYSTEM PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/third_party/unicorn/msvc
    ${CMAKE_CURRENT_SOURCE_DIR}/src/third_party/unicorn/glib_compat
    ${CMAKE_CURRENT_SOURCE_DIR}/src/third_party/unicorn/qemu
    ${CMAKE_CURRENT_SOURCE_DIR}/src/third_party/unicorn/qemu/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src/third_party/unicorn/qemu/tcg)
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
  return()
endif()

# 原生 AMD64 构建也可独立运行双表算法用例。
if(UC_WIN_ARCH STREQUAL "x64")
  add_executable(test_wow64_region EXCLUDE_FROM_ALL
    tests/test_wow64_region.c
    src/backend/runtime/wow64/memory/region.c
    src/backend/runtime/memory/region.c)
  target_compile_options(test_wow64_region PRIVATE ${UC_WIN_C_FLAGS})
  target_include_directories(test_wow64_region PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
  target_include_directories(test_wow64_region SYSTEM PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/third_party/unicorn/include)
  target_link_libraries(test_wow64_region PRIVATE ucwin_backend)
endif()

# ---- Unicorn 2.1.4（外部克隆，已打补丁）与后端同一 unicorn 目标 ----
set(UNICORN_ARCH "x86" CACHE STRING "" FORCE)
set(UNICORN_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(UNICORN_INSTALL OFF CACHE BOOL "" FORCE)
set(UNICORN_LEGACY_STATIC_ARCHIVE OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS ON CACHE BOOL "" FORCE)
add_subdirectory(src/third_party/unicorn)
if(UC_WIN_ARCH STREQUAL "x86")
  add_executable(test_wow64_cache EXCLUDE_FROM_ALL tests/test_wow64_cache.c)
  target_compile_options(test_wow64_cache PRIVATE ${UC_WIN_C_FLAGS})
  target_include_directories(test_wow64_cache PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
  target_include_directories(test_wow64_cache SYSTEM PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/third_party/unicorn/msvc
    ${CMAKE_CURRENT_SOURCE_DIR}/src/third_party/unicorn/glib_compat
    ${CMAKE_CURRENT_SOURCE_DIR}/src/third_party/unicorn/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src/third_party/unicorn/qemu
    ${CMAKE_CURRENT_SOURCE_DIR}/src/third_party/unicorn/qemu/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src/third_party/unicorn/qemu/tcg)
  target_link_libraries(test_wow64_cache PRIVATE unicorn)
  set_target_properties(test_wow64_cache PROPERTIES RUNTIME_OUTPUT_DIRECTORY "$<TARGET_FILE_DIR:unicorn>")
endif()
# unicorn-common 也使用扩展后的 uc_priv.h，须能定位后端声明。
target_include_directories(unicorn-common PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# 后端直接编入 Unicorn：动态库 unicorn 与静态库 unicorn_static 都含 uc.c，二者同样加入后端。
# 两种承载 ABI 使用各自的全量签名图。PE32 的原生观察另使用 AMD64 NT 日志图。
# 契约见 docs/modules/L2-runtime/api.md#签名生成器。
# 生成规则所在目录与使用它的 Unicorn 目标不同：经 sigdb_generate 目标排序，并在 Unicorn 目录标记为生成文件。
file(GLOB UC_WIN_SIGDB_GROUPS CONFIGURE_DEPENDS
  ${CMAKE_CURRENT_SOURCE_DIR}/scripts/sigdb/*.c
  ${CMAKE_CURRENT_SOURCE_DIR}/scripts/sigdb/*.cpp)
set(UC_WIN_LIBCLANG "${CMAKE_CURRENT_SOURCE_DIR}/build/llvm/bin/libclang.dll" CACHE FILEPATH "签名生成器使用的 libclang")

function(uc_win_add_sigdb target arch output)
  get_filename_component(output_dir "${output}" DIRECTORY)
  set(exports "${output_dir}/sigdb_exports.h")
  add_custom_command(OUTPUT "${output}" "${exports}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${output_dir}"
    COMMAND powershell -NoProfile -ExecutionPolicy Bypass -File ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gen-sigdb.ps1
            -Arch ${arch} ${ARGN} -Libclang ${UC_WIN_LIBCLANG}
            -Groups ${CMAKE_CURRENT_SOURCE_DIR}/scripts/sigdb -Out "${output}"
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gen-sigdb.ps1
            ${CMAKE_CURRENT_SOURCE_DIR}/scripts/sigdb/generator.cs
            ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/handler/memory_api.h
            ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/handler/thread_api.h
            ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/handler/registry.h
            ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/handler/system.h
            ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/handler/time.h
            ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/handler/ui_api.h
            ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/handler/volume.h
            ${CMAKE_CURRENT_SOURCE_DIR}/scripts/sigdb ${UC_WIN_SIGDB_GROUPS}
    VERBATIM)
  add_custom_target(${target} DEPENDS "${output}" "${exports}")
endfunction()

set(UC_WIN_SIGDB ${CMAKE_CURRENT_BINARY_DIR}/sigdb_${UC_WIN_ARCH}.c)
uc_win_add_sigdb(sigdb_generate ${UC_WIN_ARCH} "${UC_WIN_SIGDB}")
if(UC_WIN_ARCH STREQUAL "x86")
  uc_win_add_sigdb(wow64_sigdb x64 "${CMAKE_CURRENT_BINARY_DIR}/wow64/sigdb.c" -Wow64NT)
endif()
set_source_files_properties(${UC_WIN_SIGDB} DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/src/third_party/unicorn PROPERTIES GENERATED TRUE)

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
set_source_files_properties(${UC_WIN_RUNTIME_SOURCES} DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/src/third_party/unicorn
  PROPERTIES COMPILE_OPTIONS "${UC_WIN_C_FLAGS};-Wno-unused-command-line-argument") # Unicorn 目标自带 /std:c11，由 gnu11 覆盖
# ContextFlags 的实际访问违例须落入线程 handler 的局部 SEH；C 编译显式启用异步异常语义。
set_property(SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/handler/thread.c
  DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/src/third_party/unicorn APPEND PROPERTY COMPILE_OPTIONS
  /clang:-Xclang=-fexceptions /clang:-Xclang=-fasync-exceptions)
set(UC_WIN_LOADER_ASM ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/loader/loader_${UC_WIN_ARCH}.asm)
list(APPEND UC_WIN_RUNTIME_SOURCES ${UC_WIN_CONTEXT_ASM} ${UC_WIN_LOADER_ASM})
if(UC_WIN_ARCH STREQUAL "x86")
  set_source_files_properties(${UC_WIN_CONTEXT_ASM} ${UC_WIN_LOADER_ASM}
    DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/src/third_party/unicorn PROPERTIES COMPILE_OPTIONS "/safeseh")
else()
  set_source_files_properties(${UC_WIN_CONTEXT_ASM}
    DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/src/third_party/unicorn PROPERTIES
    COMPILE_OPTIONS "/I${UC_WIN_CONTEXT_DIR}" OBJECT_DEPENDS "${UC_WIN_CONTEXT_CAPTURE}")
endif()
if(CMAKE_ASM_MASM_COMPILER MATCHES "llvm-ml")
  set_source_files_properties(${UC_WIN_CONTEXT_ASM}
    DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/src/third_party/unicorn PROPERTIES COMPILE_DEFINITIONS "WINUC_LLVM_ML=1")
endif()
if(UC_WIN_ARCH STREQUAL "x86")
  set(UC_WIN_WOW64_PACK ${CMAKE_CURRENT_SOURCE_DIR}/scripts/pack-wow64-object.py)
  set(UC_WIN_WOW64_HEADERS
    ${UC_WIN_WOW64_DIR}/runtime.h ${UC_WIN_WOW64_DIR}/native.h ${UC_WIN_WOW64_DIR}/memory/region.h
    ${UC_WIN_WOW64_DIR}/exception.h ${UC_WIN_WOW64_DIR}/api/api.h
    ${UC_WIN_WOW64_DIR}/handler/policy.h
    ${UC_WIN_WOW64_DIR}/../runtime.h
    ${UC_WIN_WOW64_DIR}/../memory/memory.h ${UC_WIN_WOW64_DIR}/../memory/region_table.h
    ${UC_WIN_WOW64_DIR}/../memory/memory_commit.h
    ${UC_WIN_WOW64_DIR}/../context/context.h ${UC_WIN_WOW64_DIR}/../context/context_teb.h
    ${UC_WIN_WOW64_DIR}/../context/context_amd64.h
    ${UC_WIN_WOW64_DIR}/../api/api.h ${UC_WIN_WOW64_DIR}/../api/call_format.h
    ${UC_WIN_WOW64_DIR}/../api/syscall_entry.h ${UC_WIN_WOW64_DIR}/../handler/hardware/hardware.h
    ${UC_WIN_WOW64_DIR}/../handler/memory_api.h ${UC_WIN_WOW64_DIR}/../handler/memory_query_view.h
    ${UC_WIN_WOW64_DIR}/../handler/thread_api.h ${UC_WIN_WOW64_DIR}/../handler/thread_context_amd64.h
    ${UC_WIN_WOW64_DIR}/../handler/registry.h ${UC_WIN_WOW64_DIR}/../handler/registry_policy.h
    ${UC_WIN_WOW64_DIR}/../handler/system.h ${UC_WIN_WOW64_DIR}/../handler/system_policy.h
    ${UC_WIN_WOW64_DIR}/../handler/time.h ${UC_WIN_WOW64_DIR}/../handler/time_policy.h
    ${UC_WIN_WOW64_DIR}/../handler/volume.h ${UC_WIN_WOW64_DIR}/../handler/volume_policy.h
    ${UC_WIN_WOW64_DIR}/../handler/process_policy.h ${UC_WIN_WOW64_DIR}/../handler/device_policy.h
    ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/common/common.h
    ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/common/pe_exports.h
    ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/common/trace_format.h
    ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/common/text_format.h)
  foreach(source ntdll.c common.c memory/memory.c memory/region.c context/context.c context/context_veh.c
      exception.c api/api.c handler/memory_hook.c handler/thread.c handler/process.c handler/registry.c
      handler/time.c handler/system.c handler/device.c handler/volume.c
      ../time.c ../handler/hardware/hardware_topology.c ../handler/hardware/hardware_device.c sigdb.c)
    string(REGEX REPLACE "^\\.\\./" "" object_name "${source}")
    set(native_source ${UC_WIN_WOW64_DIR}/${source})
    set(signature_header)
    if(source STREQUAL "sigdb.c")
      set(native_source ${UC_WIN_WOW64_OUT}/${source})
    elseif(source MATCHES "^(api|handler)/")
      set(signature_header ${UC_WIN_WOW64_OUT}/sigdb_exports.h)
    endif()
    set(native_object ${UC_WIN_WOW64_OUT}/${object_name}.amd64.obj)
    set(carried_object ${UC_WIN_WOW64_OUT}/${object_name}.obj)
    get_filename_component(object_dir "${native_object}" DIRECTORY)
    add_custom_command(OUTPUT ${carried_object}
      BYPRODUCTS ${native_object}
      COMMAND ${CMAKE_COMMAND} -E make_directory ${object_dir}
      COMMAND ${CMAKE_C_COMPILER} ${UC_WIN_WOW64_NATIVE_C_FLAGS} --target=x86_64-pc-windows-msvc
              /Fo${native_object} /c ${native_source}
      COMMAND ${Python3_EXECUTABLE} ${UC_WIN_WOW64_PACK} ${native_object} ${carried_object}
      DEPENDS ${native_source} ${signature_header} ${UC_WIN_WOW64_HEADERS} ${UC_WIN_WOW64_PACK}
      VERBATIM)
    list(APPEND UC_WIN_WOW64_OBJECTS ${carried_object})
  endforeach()
  if(CMAKE_ASM_MASM_COMPILER MATCHES "llvm-ml")
    set(wow64_masm64 ${CMAKE_ASM_MASM_COMPILER} --m64)
    set(wow64_masm_definitions /DWINUC_LLVM_ML=1)
  else()
    get_filename_component(masm_dir "${CMAKE_ASM_MASM_COMPILER}" DIRECTORY)
    find_program(UC_WIN_WOW64_MASM64 NAMES ml64 HINTS "${masm_dir}/../x64" REQUIRED)
    set(wow64_masm64 ${UC_WIN_WOW64_MASM64})
  endif()
  set(x64_abi_source ${UC_WIN_WOW64_DIR}/context/context_x64.asm)
  set(x64_native_object ${UC_WIN_WOW64_OUT}/context/context_x64.asm.amd64.obj)
  set(x64_abi_object ${UC_WIN_WOW64_OUT}/context/context_x64.asm.obj)
  add_custom_command(OUTPUT ${x64_abi_object}
    BYPRODUCTS ${x64_native_object}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${UC_WIN_WOW64_OUT}/context
    COMMAND ${wow64_masm64} ${wow64_masm_definitions} /nologo /I${UC_WIN_CONTEXT_DIR} /Fo${x64_native_object} /c ${x64_abi_source}
    COMMAND ${Python3_EXECUTABLE} ${UC_WIN_WOW64_PACK} ${x64_native_object} ${x64_abi_object}
    DEPENDS ${x64_abi_source} ${UC_WIN_CONTEXT_CAPTURE} ${UC_WIN_WOW64_PACK} VERBATIM)

  set(x86_abi_source ${UC_WIN_WOW64_DIR}/context/context_x86.asm)
  set(x86_abi_object ${UC_WIN_WOW64_OUT}/context/context_x86.asm.obj)
  add_custom_command(OUTPUT ${x86_abi_object}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${UC_WIN_WOW64_OUT}/context
    COMMAND ${CMAKE_ASM_MASM_COMPILER} ${wow64_masm_definitions}
            /nologo /safeseh /Fo${x86_abi_object} /c ${x86_abi_source}
    DEPENDS ${x86_abi_source} VERBATIM)
  list(APPEND UC_WIN_WOW64_OBJECTS ${x64_abi_object} ${x86_abi_object})
  add_custom_target(wow64_objects DEPENDS ${UC_WIN_WOW64_OBJECTS})
  add_dependencies(wow64_objects wow64_sigdb)
  set_source_files_properties(${UC_WIN_WOW64_OBJECTS} DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/src/third_party/unicorn
    PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)
endif()
if(CMAKE_HOST_WIN32)
  set(UC_WIN_HANDLE_LIB OneCore)
else()
  set(UC_WIN_HANDLE_LIB kernelbase)
endif()
foreach(uc_target unicorn unicorn_static)
  target_sources(${uc_target} PRIVATE ${UC_WIN_RUNTIME_SOURCES})
  target_include_directories(${uc_target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_BINARY_DIR})
  if(UC_WIN_ARCH STREQUAL "x86")
    target_sources(${uc_target} PRIVATE ${UC_WIN_WOW64_OBJECTS})
    target_include_directories(${uc_target} PRIVATE ${UC_WIN_WOW64_OUT})
    add_dependencies(${uc_target} wow64_objects)
  endif()
  target_include_directories(${uc_target} SYSTEM PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/third_party/unicorn/include)
  # COM / DXGI 主动初始化及 GUID；oleaut32 在 WMI 创建后使用（docs/handlers/hardware/hardware.md#专项方法绑定）。
  # UI 的窗口确认消息使用 user32；comctl32 原入口由实际导出绑定借用。
  target_link_libraries(${uc_target} PRIVATE ucwin_backend ntdll ${UC_WIN_HANDLE_LIB} synchronization wbemuuid dxgi dxguid uuid ole32 oleaut32 advapi32 user32)
  add_dependencies(${uc_target} sigdb_generate)
endforeach()
target_include_directories(x86_64-softmmu PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# unicorn.dll 延迟导入 oleaut32：不在装载时把它带入样本进程（首次使用时 WMI 已装载该模块）。
target_link_libraries(unicorn PRIVATE delayimp)
target_link_options(unicorn PRIVATE /DELAYLOAD:oleaut32.dll /OPT:NOREF)

# Reuse Unicorn's existing DLL entry; only the real thread-detach reason enters runtime cleanup.
set(UC_WIN_DLLMAIN ${CMAKE_CURRENT_SOURCE_DIR}/src/third_party/unicorn/msvc/unicorn/dllmain.cpp)
set_source_files_properties(${UC_WIN_DLLMAIN} DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/src/third_party/unicorn PROPERTIES LANGUAGE C)
target_sources(unicorn PRIVATE ${UC_WIN_DLLMAIN})
