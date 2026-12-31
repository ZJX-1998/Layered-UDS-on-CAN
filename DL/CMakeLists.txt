cmake_minimum_required(VERSION 3.21)
project(UDS_Data_Link VERSION 2.0.0 LANGUAGES C)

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
set(DL_OUTPUT "${CMAKE_CURRENT_SOURCE_DIR}/export/${arch}/$<CONFIG>")

set(TP_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../TP/export" CACHE PATH "Path to can_iso_tp.h")
if(NOT EXISTS "${TP_INCLUDE_DIR}/can_iso_tp.h")
    message(FATAL_ERROR "Set TP_INCLUDE_DIR to the public ISO-TP export directory")
endif()

option(DL_BUILD_PEAK "Build PCAN adapter" ON)
option(DL_BUILD_VECTOR "Build Vector adapter" ON)
option(DL_BUILD_KVASER "Build Kvaser CANlib adapter" ON)
option(DL_BUILD_CONTROLCAN "Build ControlCAN adapter" ON)
option(DL_STAGE_VENDOR_DLLS "Stage the supplied vendor DLLs beside the adapters" OFF)
set(DL_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")
set(DL_COMMON
    "${DL_ROOT}/Common/dl_core.c"
    "${DL_ROOT}/Common/dl_platform.c"
    "${DL_ROOT}/Common/dl_timing.c")

#各设备 DLL 共享公共实现，但互不链接。厂商 DLL 在运行时加载。
function(dl_add_backend target)
    add_library(${target} SHARED ${DL_COMMON} ${ARGN})
    target_include_directories(${target} PUBLIC "${DL_ROOT}/export" "${TP_INCLUDE_DIR}"
        PRIVATE "${DL_ROOT}/Common" "${CMAKE_CURRENT_SOURCE_DIR}/source" "${CMAKE_CURRENT_SOURCE_DIR}/lib_Device")
    target_compile_definitions(${target} PRIVATE DL_BUILD_DLL _WIN32_WINNT=0x0602)
    if(MSVC)
        target_compile_options(${target} PRIVATE /utf-8 /W4)
    elseif(MINGW AND CMAKE_SIZEOF_VOID_P EQUAL 4)
        target_link_options(${target} PRIVATE -Wl,--add-stdcall-alias -static-libgcc)
    endif()
    set_target_properties(${target} PROPERTIES PREFIX ""
        RUNTIME_OUTPUT_DIRECTORY "${DL_OUTPUT}"
        ARCHIVE_OUTPUT_DIRECTORY "${DL_OUTPUT}")
endfunction()

set(DL_BACKENDS "")
foreach(backend Peak Vector ControlCAN Kvaser)
    string(TOUPPER "${backend}" key)
    if(DL_BUILD_${key})
        list(APPEND DL_BACKENDS "${backend}")
        if(WIN32)
            add_subdirectory("${backend}")
        endif()
    endif()
endforeach()

if(BUILD_TESTING)
    enable_testing()
    add_subdirectory(tests)
endif()
if(BUILD_EXAMPLES AND WIN32)
    add_subdirectory(examples)
endif()
