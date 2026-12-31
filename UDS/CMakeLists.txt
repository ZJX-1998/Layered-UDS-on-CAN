cmake_minimum_required(VERSION 3.21)
project(UDS_Client VERSION 1.0.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
option(BUILD_TESTING "Build unit tests" OFF)
option(BUILD_EXAMPLES "Build native examples" OFF)
option(BUILD_INTEGRATION_TESTS "Build integration tests with an existing ISO_TP target" OFF)
if(BUILD_INTEGRATION_TESTS)
    set(BUILD_TESTING ON)
endif()

# Only production DLLs and import libraries belong in export.
if(CMAKE_SIZEOF_VOID_P EQUAL 4)
    set(arch x86)
elseif(CMAKE_GENERATOR_PLATFORM MATCHES "^[Aa][Rr][Mm]64" OR CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|ARM64)$")
    set(arch arm64)
else()
    set(arch x64)
endif()
set(UDS_OUTPUT "${CMAKE_CURRENT_SOURCE_DIR}/export/${arch}/$<CONFIG>")

set(TP_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../TP/export" CACHE PATH "Path to can_iso_tp.h")
if(NOT EXISTS "${TP_INCLUDE_DIR}/can_iso_tp.h")
    message(FATAL_ERROR "Set TP_INCLUDE_DIR to the public ISO-TP export directory")
endif()

find_package(Threads REQUIRED)
add_library(UDS SHARED
    uds/uds.c
    uds/uds_session.c
    uds/uds_abi.c
    uds/uds_pc.c
    port/uds_tp_adapter.c
    port/uds_exports.c)
target_include_directories(UDS PUBLIC export "${TP_INCLUDE_DIR}" PRIVATE uds port)
target_compile_definitions(UDS PRIVATE UDS_BUILD_DLL INTERFACE UDS_SHARED)
target_link_libraries(UDS PRIVATE Threads::Threads)
set_target_properties(UDS PROPERTIES C_VISIBILITY_PRESET hidden)
if(WIN32)
    target_compile_definitions(UDS PRIVATE _WIN32_WINNT=0x0600 WIN32_LEAN_AND_MEAN)
endif()
if(MSVC)
    target_compile_options(UDS PRIVATE /W4 /utf-8)
elseif(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(UDS PRIVATE -Wall -Wextra -Wpedantic)
endif()
if(MINGW AND CMAKE_SIZEOF_VOID_P EQUAL 4)
    target_link_options(UDS PRIVATE -Wl,--add-stdcall-alias -static-libgcc)
endif()

if(WIN32)
    set_target_properties(UDS PROPERTIES PREFIX ""
        RUNTIME_OUTPUT_DIRECTORY "${UDS_OUTPUT}"
        ARCHIVE_OUTPUT_DIRECTORY "${UDS_OUTPUT}")
endif()

# Stage only the runtime needed by native test and example executables.
if(WIN32)
    foreach(kind tests examples)
        if((kind STREQUAL "tests" AND BUILD_TESTING) OR (kind STREQUAL "examples" AND BUILD_EXAMPLES))
            set(dest "${CMAKE_BINARY_DIR}/${kind}/$<CONFIG>")
            add_custom_target(UDS_stage_${kind} ALL
                COMMAND "${CMAKE_COMMAND}" -E make_directory "${dest}"
                COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:UDS>" "${dest}"
                DEPENDS UDS VERBATIM)
        endif()
    endforeach()
endif()

if(BUILD_TESTING)
    enable_testing()
    add_subdirectory(tests)
endif()
if(BUILD_EXAMPLES)
    add_subdirectory(examples)
endif()
