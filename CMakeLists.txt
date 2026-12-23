cmake_minimum_required(VERSION 3.16)
if(POLICY CMP0091)
    cmake_policy(SET CMP0091 NEW)
endif()
project(SGC LANGUAGES C CXX)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(SGC_ROOT          "${CMAKE_CURRENT_SOURCE_DIR}")
set(SGC_INCLUDE_DIR   "${SGC_ROOT}/include")
set(SGC_RUNTIME_DIR   "${SGC_INCLUDE_DIR}/gallt/runtime")
set(SGC_RUNTIME_SOURCE "${SGC_RUNTIME_DIR}/gallt_runtime.c")
set(SGC_RUNTIME_FRAGMENTS
    "${SGC_RUNTIME_DIR}/grt_core.c"
    "${SGC_RUNTIME_DIR}/grt_string.c"
)
set(SGC_RUNTIME_OUTPUT_DIR "${SGC_ROOT}/runtime")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    ${SGC_RUNTIME_FRAGMENTS})

add_library(sgc_runtime_static STATIC "${SGC_RUNTIME_SOURCE}")
add_library(sgc_runtime_static_crt STATIC "${SGC_RUNTIME_SOURCE}")
add_library(sgc_runtime_dynamic SHARED "${SGC_RUNTIME_SOURCE}")

if(WIN32)
    set(SGC_RUNTIME_BASE_NAME "gallt_runtime_windows_x64")
    set(SGC_RUNTIME_IMPORT_NAME "gallt_runtime_import_windows_x64")
    target_sources(sgc_runtime_dynamic PRIVATE
        "${SGC_RUNTIME_DIR}/gallt_runtime_windows_x64.def")
else()
    set(SGC_RUNTIME_BASE_NAME "gallt_runtime_linux_x64")
    set(SGC_RUNTIME_IMPORT_NAME "${SGC_RUNTIME_BASE_NAME}")
endif()

set_target_properties(sgc_runtime_static PROPERTIES
    OUTPUT_NAME "${SGC_RUNTIME_BASE_NAME}"
    POSITION_INDEPENDENT_CODE ON)
set_target_properties(sgc_runtime_static_crt PROPERTIES
    OUTPUT_NAME "${SGC_RUNTIME_BASE_NAME}_static_crt"
    POSITION_INDEPENDENT_CODE ON)
set_target_properties(sgc_runtime_dynamic PROPERTIES
    OUTPUT_NAME "${SGC_RUNTIME_BASE_NAME}"
    ARCHIVE_OUTPUT_NAME "${SGC_RUNTIME_IMPORT_NAME}"
    POSITION_INDEPENDENT_CODE ON)

foreach(_runtime_target
        sgc_runtime_static sgc_runtime_static_crt sgc_runtime_dynamic)
    set_target_properties(${_runtime_target} PROPERTIES
        ARCHIVE_OUTPUT_DIRECTORY "${SGC_RUNTIME_OUTPUT_DIR}"
        LIBRARY_OUTPUT_DIRECTORY "${SGC_RUNTIME_OUTPUT_DIR}"
        RUNTIME_OUTPUT_DIRECTORY "${SGC_RUNTIME_OUTPUT_DIR}")
    foreach(_config Debug Release RelWithDebInfo MinSizeRel)
        string(TOUPPER "${_config}" _config_upper)
        set_target_properties(${_runtime_target} PROPERTIES
            ARCHIVE_OUTPUT_DIRECTORY_${_config_upper} "${SGC_RUNTIME_OUTPUT_DIR}"
            LIBRARY_OUTPUT_DIRECTORY_${_config_upper} "${SGC_RUNTIME_OUTPUT_DIR}"
            RUNTIME_OUTPUT_DIRECTORY_${_config_upper} "${SGC_RUNTIME_OUTPUT_DIR}")
    endforeach()
endforeach()

if(MSVC OR (CMAKE_C_COMPILER_ID MATCHES "Clang"
            AND CMAKE_C_SIMULATE_ID STREQUAL "MSVC"))
    set_target_properties(sgc_runtime_static PROPERTIES
        MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
    set_target_properties(sgc_runtime_static_crt PROPERTIES
        MSVC_RUNTIME_LIBRARY "MultiThreaded")
    set_target_properties(sgc_runtime_dynamic PROPERTIES
        MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
endif()

set(SGC_SOURCES
    SGC.cpp
    include/gallt/codegen/codegen.cpp
    include/gallt/codegen/codegen_abi.cpp
    include/gallt/codegen/codegen_constant.cpp
    include/gallt/codegen/codegen_aggregate.cpp
    include/gallt/codegen/codegen_expression.cpp
    include/gallt/codegen/codegen_builtin.cpp
    include/gallt/codegen/codegen_lifetime.cpp
    include/gallt/codegen/codegen_variadic.cpp
    include/gallt/common/diagnostics.cpp
    include/gallt/common/token.cpp
    include/gallt/common/unicode_identifier.cpp
    include/gallt/driver/command_line.cpp
    include/gallt/driver/compiler.cpp
    include/gallt/driver/export_manifest.cpp
    include/gallt/lexer/lexer.cpp
    include/gallt/pal/platform_paths.cpp
    include/gallt/pal/platform_windows.cpp
    include/gallt/pal/platform_linux.cpp
    include/gallt/pal/entry_windows.cpp
    include/gallt/pal/entry_linux.cpp
    include/gallt/parser/ast.cpp
    include/gallt/parser/parser.cpp
    include/gallt/parser/parser_expression.cpp
    include/gallt/parser/parser_declaration.cpp
    include/gallt/parser/parser_generic.cpp
    include/gallt/parser/parser_statement.cpp
    include/gallt/semantic/generic_expander.cpp
    include/gallt/semantic/generic_expander_declaration.cpp
    include/gallt/semantic/generic_expander_pattern.cpp
    include/gallt/semantic/generic_expander_clone.cpp
    include/gallt/semantic/generic_expander_condition.cpp
    include/gallt/semantic/generic_expander_emit.cpp
    include/gallt/semantic/generic_expander_expression.cpp
    include/gallt/semantic/generic_expander_property.cpp
    include/gallt/semantic/generic_expander_pack.cpp
    include/gallt/semantic/generic_expander_constexpr.cpp
    include/gallt/semantic/condition_compiler.cpp
    include/gallt/semantic/constant_folding.cpp
    include/gallt/semantic/constexpr_function.cpp
    include/gallt/semantic/lifecycle.cpp
    include/gallt/semantic/lifecycle_rewrite.cpp
    include/gallt/semantic/namespace_lowering.cpp
    include/gallt/semantic/reflection.cpp
    include/gallt/semantic/type_checker.cpp
    include/gallt/semantic/type_checker_expression.cpp
    include/gallt/semantic/type_checker_overload.cpp
    include/gallt/semantic/type_checker_declaration.cpp
    include/gallt/semantic/type_checker_control.cpp
    include/gallt/semantic/type_checker_constexpr.cpp
    include/gallt/semantic/type_checker_layout.cpp
    include/gallt/semantic/type_checker_reflection.cpp
    include/gallt/semantic/type_checker_variadic.cpp
)

add_executable(sgc ${SGC_SOURCES})
target_include_directories(sgc PRIVATE "${SGC_INCLUDE_DIR}")

if(WIN32)
    set(_sgc_platform "windows")
elseif(UNIX AND NOT APPLE)
    set(_sgc_platform "linux")
elseif(APPLE)
    set(_sgc_platform "macos")
else()
    string(TOLOWER "${CMAKE_SYSTEM_NAME}" _sgc_platform)
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "^(Clang|AppleClang)$")
    set(_sgc_compiler "clang")
elseif(MSVC)
    set(_sgc_compiler "msvc")
elseif(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    set(_sgc_compiler "gcc")
else()
    string(TOLOWER "${CMAKE_CXX_COMPILER_ID}" _sgc_compiler)
endif()

set(SGC_OUTPUT_NAME "sgc_${_sgc_platform}_${_sgc_compiler}")
set_target_properties(sgc PROPERTIES OUTPUT_NAME "${SGC_OUTPUT_NAME}")
message(STATUS
    "sgc output name: ${SGC_OUTPUT_NAME} "
    "(compiler: ${CMAKE_CXX_COMPILER_ID}, simulate: ${CMAKE_CXX_SIMULATE_ID})")

add_custom_command(TARGET sgc POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E make_directory
        "$<TARGET_FILE_DIR:sgc>/runtime"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "$<TARGET_FILE:sgc_runtime_static>"
        "$<TARGET_FILE_DIR:sgc>/runtime/$<TARGET_FILE_NAME:sgc_runtime_static>"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "$<TARGET_FILE:sgc_runtime_static_crt>"
        "$<TARGET_FILE_DIR:sgc>/runtime/$<TARGET_FILE_NAME:sgc_runtime_static_crt>"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "$<TARGET_LINKER_FILE:sgc_runtime_dynamic>"
        "$<TARGET_FILE_DIR:sgc>/runtime/$<TARGET_LINKER_FILE_NAME:sgc_runtime_dynamic>"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "$<TARGET_FILE:sgc_runtime_dynamic>"
        "$<TARGET_FILE_DIR:sgc>/runtime/$<TARGET_FILE_NAME:sgc_runtime_dynamic>")

if(MSVC OR (CMAKE_CXX_COMPILER_ID MATCHES "Clang"
            AND CMAKE_CXX_SIMULATE_ID STREQUAL "MSVC"))
    target_compile_options(sgc PRIVATE /utf-8 /EHsc /FS)
    if(WIN32)
        target_link_options(sgc PRIVATE
            /STACK:536870912
            /ENTRY:wmainCRTStartup
            /SUBSYSTEM:CONSOLE
        )
    endif()
endif()

if(UNIX AND NOT APPLE)
    find_package(Threads REQUIRED)
    target_link_libraries(sgc PRIVATE dl Threads::Threads)
endif()
