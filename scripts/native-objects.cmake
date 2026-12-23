# AMD64 code stays in its original modules; only concrete ABI adapters live in wow64.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(UC_WIN_NATIVE_ASSEMBLER_FLAGS)
if(CMAKE_ASM_MASM_COMPILER MATCHES "llvm-ml")
  set(UC_WIN_NATIVE_ASSEMBLER ${CMAKE_ASM_MASM_COMPILER})
  list(APPEND UC_WIN_NATIVE_ASSEMBLER_FLAGS --m64)
else()
  find_program(UC_WIN_NATIVE_ASSEMBLER NAMES ml64.exe
    HINTS "$ENV{VCToolsInstallDir}/bin/Hostx64/x64")
endif()
set(UC_WIN_NATIVE_SOURCES
  common/core.c common/pe.c common/trace.c loader/init.c
  runtime/context/context.c runtime/context/context_state.c runtime/context/context_veh.c
  runtime/thread.c runtime/time.c runtime/uc_context.c runtime/execute.c
  runtime/memory/region.c runtime/memory/cache.c runtime/memory/memory.c
  runtime/memory/uc_memory.c runtime/memory/access.c runtime/memory/atomic.c
  runtime/handler/thread.c runtime/handler/registry.c runtime/handler/volume.c
  runtime/handler/system.c runtime/handler/device.c runtime/handler/memory_hook.c
  runtime/handler/time.c runtime/handler/process.c
  runtime/handler/hardware/hardware.c runtime/handler/hardware/hardware_topology.c
  runtime/handler/hardware/hardware_query.c)
set(UC_WIN_NATIVE_SHARED
  __ImageBase common_shared_address_limit g_page_size g_allocation_granularity g_platform_wine
  trace_fault_file
  common_tls_module_index common_tls_slot_offset runtime_tls_block_offset
  runtime_tls_record_offset runtime_tls_context_offset runtime_record_uc_offset
  runtime_tls_view_offset runtime_tls_view_allocation_offset runtime_tls_view_root_offset runtime_tls_view_root_written_offset
  runtime_record_next_offset runtime_record_identity_offset thread_record_head thread_index_lock uc_win_cpu_layout runtime_uc_syscall_next_offset
  memory_reservations_address memory_reservation_lock_address memory_reservation_size
  memory_reservation_base_offset memory_reservation_size_offset memory_reservation_owner_offset memory_reservation_next_offset
  memory_mapping_size memory_mapping_base_offset memory_mapping_size_offset memory_mapping_protection_offset memory_mapping_next_offset
  g_time_state g_hardware_profile
  g_context_size g_context_flags g_context_xstate context_system_flags_offset context_system_eflags_offset context_host_cs context_host_ss context_guest_teb32_fields context_guest_teb64_fields
  context_host_offset context_system_pc_offset context_system_sp_offset context_system_cx_offset context_system_dx_offset
  context_host_pointer_offset context_guest_pointer_offset context_host_stack_base_offset
  context_host_stack_limit_offset context_host_stack_allocation_offset context_guest_stack_base_offset
  context_guest_stack_limit_offset context_guest_stack_allocation_offset
  context_guest_teb64_stack_base_offset context_guest_teb64_stack_limit_offset context_guest_teb64_stack_allocation_offset
  runtime_record_cache_offset runtime_record_size runtime_tls_host_stack_allocation_offset runtime_thread_entry_address
  region_current_table_address region_readers_address region_lock_address region_retired_address
  region_table_size region_table_count_offset region_table_next_offset region_table_blocks_offset region_block_size
  cache_lock_address cache_registrations_address cache_events_head_address cache_events_tail_address
  cache_event_size cache_event_next_offset cache_event_begin_offset cache_event_end_offset
  cache_event_readers_offset cache_event_all_offset cache_registration_next_offset cache_registration_pending_offset)
set(UC_WIN_ABI_ENTRIES wow64_continue wow64_get_thread_context wow64_set_thread_context
  wow64_context_prepare wow64_common_bind wow64_trace_bind wow64_memory_bind wow64_ntdll_base wow64_x86_platform_native wow64_segment_write wow64_context_veh_register
  wow64_context_capture_native wow64_context_env_prepare wow64_context_env_open
  wow64_context_env_close wow64_context_init
  context_guest_export context_guest_import context_transfer context_thread_suspend context_thread_resume context_guest_save context_first_landing
  wow64_query_memory wow64_memory_read wow64_memory_write wow64_mem_access
  wow64_allocate_memory wow64_protect_memory wow64_free_memory wow64_flush_instruction_cache wow64_atomic_cmpxchg)
set(UC_WIN_PACK_ARGS)
foreach(symbol IN LISTS UC_WIN_NATIVE_SHARED)
  list(APPEND UC_WIN_PACK_ARGS --shared ${symbol})
endforeach()
file(GLOB_RECURSE UC_WIN_NATIVE_HEADERS CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/*.h)
set(UC_WIN_NATIVE_INCLUDES /I${CMAKE_CURRENT_SOURCE_DIR}/src /I${CMAKE_CURRENT_BINARY_DIR}
  /I${CMAKE_CURRENT_BINARY_DIR}/src/third_party/unicorn
  /I${CMAKE_CURRENT_BINARY_DIR}/src/third_party/unicorn/qemu
  /I${CMAKE_CURRENT_BINARY_DIR}/src/third_party/unicorn/x86_64-softmmu
  /imsvc${UC_WIN_UNICORN_SOURCE_DIR}/qemu/target/i386
  /imsvc${UC_WIN_UNICORN_SOURCE_DIR}/include /imsvc${UC_WIN_UNICORN_SOURCE_DIR}/msvc
  /imsvc${UC_WIN_UNICORN_SOURCE_DIR}/glib_compat /imsvc${UC_WIN_UNICORN_SOURCE_DIR}/qemu
  /imsvc${UC_WIN_UNICORN_SOURCE_DIR}/qemu/include /imsvc${UC_WIN_UNICORN_SOURCE_DIR}/qemu/tcg)
set(UC_WIN_ABI_PACK_ARGS ${UC_WIN_PACK_ARGS})
foreach(symbol IN LISTS UC_WIN_ABI_ENTRIES)
  list(APPEND UC_WIN_ABI_PACK_ARGS --shared ${symbol})
endforeach()
foreach(symbol context_guest_export context_guest_import context_transfer context_thread_suspend context_thread_resume context_guest_save context_first_landing)
  list(APPEND UC_WIN_ABI_PACK_ARGS --native-alias native_${symbol}=${symbol})
endforeach()
list(APPEND UC_WIN_ABI_PACK_ARGS
  --host-alias compat_runtime_cache_sync=runtime_cache_sync
  --host-alias compat_runtime_cache_invalidate=runtime_cache_invalidate
  --host-alias compat_uc_win_run_target=uc_win_run_target
  --host-alias compat_loader_image_initialize=loader_image_initialize
  --host-alias compat_loader_dll_start=loader_dll_start)
separate_arguments(UC_WIN_NATIVE_PLATFORM_FLAGS NATIVE_COMMAND "${CMAKE_C_FLAGS}")
list(FILTER UC_WIN_NATIVE_PLATFORM_FLAGS EXCLUDE REGEX "^(-m32|-m64|--target=.*|/clang:--target=.*)$")
set(UC_WIN_NATIVE_OBJECTS)
foreach(source IN LISTS UC_WIN_NATIVE_SOURCES)
  string(REPLACE "/" "_" stem ${source})
  set(raw ${CMAKE_CURRENT_BINARY_DIR}/native/${stem}.amd64.obj)
  set(carried ${CMAKE_CURRENT_BINARY_DIR}/native/${stem}.obj)
  set(native_source_options)
  if(source STREQUAL "runtime/uc_context.c")
    list(APPEND native_source_options /DNEED_CPU_H /FIx86_64.h
      /imsvc${UC_WIN_UNICORN_SOURCE_DIR}/msvc/x86_64-softmmu
      /imsvc${UC_WIN_UNICORN_SOURCE_DIR}/qemu/tcg/i386)
  endif()
  add_custom_command(OUTPUT ${carried}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_CURRENT_BINARY_DIR}/native
    COMMAND ${CMAKE_C_COMPILER} ${UC_WIN_NATIVE_PLATFORM_FLAGS} /c /O2 /Gy- /Zl /GS- /clang:--target=x86_64-pc-windows-msvc
      /U__i386__ /U_X86_ /D__CRT__NO_INLINE /D__NO_ISOCEXT=1 /DWINUC_WOW64_NATIVE=1 /DWINUC_UC_CONTEXT_NATIVE=1 /DWINUC_NATIVE_ABI=1 ${UC_WIN_C_FLAGS} ${UC_WIN_NATIVE_INCLUDES} ${native_source_options}
      /clang:-Xclang=-fexceptions /clang:-Xclang=-fasync-exceptions
      /Fo${raw} ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/${source}
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/scripts/pack-native-object.py
      ${raw} ${carried} ${UC_WIN_PACK_ARGS}
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/${source} ${UC_WIN_NATIVE_HEADERS}
      ${CMAKE_CURRENT_SOURCE_DIR}/scripts/pack-native-object.py
    VERBATIM)
  list(APPEND UC_WIN_NATIVE_OBJECTS ${carried})
endforeach()
set(abi_raw ${CMAKE_CURRENT_BINARY_DIR}/native/abi.amd64.obj)
set(abi_object ${CMAKE_CURRENT_BINARY_DIR}/native/abi.obj)
add_custom_command(OUTPUT ${abi_object}
  COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_CURRENT_BINARY_DIR}/native
  COMMAND ${CMAKE_C_COMPILER} /c /clang:--target=x86_64-pc-windows-msvc
    /Fo${abi_raw} ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/wow64/abi.S
  COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/scripts/pack-native-object.py
    ${abi_raw} ${abi_object} ${UC_WIN_ABI_PACK_ARGS}
  DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/wow64/abi.S
    ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/wow64/abi.inc
    ${CMAKE_CURRENT_SOURCE_DIR}/scripts/pack-native-object.py VERBATIM)
list(APPEND UC_WIN_NATIVE_OBJECTS ${abi_object})
set_source_files_properties(${UC_WIN_NATIVE_OBJECTS} PROPERTIES GENERATED TRUE EXTERNAL_OBJECT TRUE)

# Original native assembly and compiler dependencies are linked with their real unwind data.
set(native_context_raw ${CMAKE_CURRENT_BINARY_DIR}/native/context_x64.amd64.obj)
set(native_context_object ${CMAKE_CURRENT_BINARY_DIR}/native/context_x64.obj)
add_custom_command(OUTPUT ${native_context_object}
  COMMAND ${UC_WIN_NATIVE_ASSEMBLER} ${UC_WIN_NATIVE_ASSEMBLER_FLAGS} /nologo /c /DWINUC_WOW64_NATIVE=1 /DWINUC_LLVM_ML=1 /Fo${native_context_raw}
    ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/context/context_x64.asm
  COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/scripts/pack-native-object.py
    ${native_context_raw} ${native_context_object} ${UC_WIN_PACK_ARGS}
  DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/context/context_x64.asm
    ${CMAKE_CURRENT_SOURCE_DIR}/scripts/pack-native-object.py VERBATIM)
set(native_loader_raw ${CMAKE_CURRENT_BINARY_DIR}/native/loader_x64.amd64.obj)
set(native_loader_object ${CMAKE_CURRENT_BINARY_DIR}/native/loader_x64.obj)
add_custom_command(OUTPUT ${native_loader_object}
  COMMAND ${UC_WIN_NATIVE_ASSEMBLER} ${UC_WIN_NATIVE_ASSEMBLER_FLAGS} /nologo /c
    /DWINUC_WOW64_NATIVE=1 /Fo${native_loader_raw}
    ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/loader/loader_x64.asm
  COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/scripts/pack-native-object.py
    ${native_loader_raw} ${native_loader_object} ${UC_WIN_PACK_ARGS}
  DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/loader/loader_x64.asm
    ${CMAKE_CURRENT_SOURCE_DIR}/scripts/pack-native-object.py VERBATIM)
list(APPEND UC_WIN_NATIVE_OBJECTS ${native_loader_object})
set_source_files_properties(${native_loader_object} PROPERTIES GENERATED TRUE EXTERNAL_OBJECT TRUE)
set(compiler_raw ${CMAKE_CURRENT_BINARY_DIR}/native/compiler.amd64.obj)
set(compiler_object ${CMAKE_CURRENT_BINARY_DIR}/native/compiler.obj)
add_custom_command(OUTPUT ${compiler_object}
  COMMAND ${CMAKE_C_COMPILER} /c /clang:--target=x86_64-pc-windows-msvc
    /Fo${compiler_raw} ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/wow64/compiler.S
  COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/scripts/pack-native-object.py
    ${compiler_raw} ${compiler_object} ${UC_WIN_PACK_ARGS}
  DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/wow64/compiler.S
    ${CMAKE_CURRENT_SOURCE_DIR}/scripts/pack-native-object.py VERBATIM)
list(APPEND UC_WIN_NATIVE_OBJECTS ${native_context_object} ${compiler_object})
set_source_files_properties(${native_context_object} ${compiler_object}
  PROPERTIES GENERATED TRUE EXTERNAL_OBJECT TRUE)

set(native_imports_raw ${CMAKE_CURRENT_BINARY_DIR}/native/native_imports.amd64.obj)
set(native_imports_object ${CMAKE_CURRENT_BINARY_DIR}/native/native_imports.obj)
add_custom_command(OUTPUT ${native_imports_object}
  COMMAND ${CMAKE_C_COMPILER} /c /clang:--target=x86_64-pc-windows-msvc
    /Fo${native_imports_raw} ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/api/native_imports.S
  COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/scripts/pack-native-object.py
    ${native_imports_raw} ${native_imports_object} ${UC_WIN_PACK_ARGS}
  DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/api/native_imports.S
    ${CMAKE_CURRENT_SOURCE_DIR}/src/backend/runtime/api/native_imports.h
    ${CMAKE_CURRENT_SOURCE_DIR}/scripts/pack-native-object.py VERBATIM)
list(APPEND UC_WIN_NATIVE_OBJECTS ${native_imports_object})
set_source_files_properties(${native_imports_object} PROPERTIES GENERATED TRUE EXTERNAL_OBJECT TRUE)
add_custom_target(native_objects_generate DEPENDS ${UC_WIN_NATIVE_OBJECTS})
add_dependencies(native_objects_generate sigdb_generate)

# NT graph describes AMD64 target arguments while its links keep the PE32 owner ABI.
set(native_sigdir ${CMAKE_CURRENT_BINARY_DIR}/native-signatures)
set(native_sigdb ${native_sigdir}/sigdb_x64.c)
set(native_exports ${native_sigdir}/sigdb_exports.h)
set(native_metadata ${native_sigdir}/native_metadata.c)
add_custom_command(OUTPUT ${native_sigdb} ${native_exports}
  COMMAND ${CMAKE_COMMAND} -E make_directory ${native_sigdir}
  COMMAND powershell -NoProfile -ExecutionPolicy Bypass -File ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gen-sigdb.ps1
    -Arch x64 -NtOnly -Libclang ${UC_WIN_LIBCLANG}
    -Groups ${CMAKE_CURRENT_SOURCE_DIR}/scripts/sigdb -Out ${native_sigdb}
  DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gen-sigdb.ps1
    ${CMAKE_CURRENT_SOURCE_DIR}/scripts/sigdb/generator.cs ${UC_WIN_SIGDB_GROUPS}
  VERBATIM)
add_custom_command(OUTPUT ${native_metadata}
  COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gen-native-api.py
    --root ${CMAKE_CURRENT_SOURCE_DIR} --out ${native_metadata}
  DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gen-native-api.py ${UC_WIN_HANDLER_SOURCES}
  VERBATIM)
add_custom_target(native_metadata_generate DEPENDS ${native_sigdb} ${native_exports} ${native_metadata})
set_source_files_properties(${native_sigdb} ${native_metadata}
  DIRECTORY ${UC_WIN_UNICORN_SOURCE_DIR} PROPERTIES GENERATED TRUE
    COMPILE_OPTIONS "${UC_WIN_C_FLAGS};-Wno-unused-command-line-argument" COMPILE_DEFINITIONS "WINUC_WOW64=1"
    INCLUDE_DIRECTORIES ${native_sigdir})
list(APPEND UC_WIN_NATIVE_OBJECTS ${native_sigdb} ${native_metadata})
