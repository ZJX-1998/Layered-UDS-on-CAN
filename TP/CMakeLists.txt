cmake_minimum_required(VERSION 3.21)

project(ISO_TP VERSION 9.1.0 LANGUAGES C)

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
set(TP_OUTPUT "${CMAKE_CURRENT_SOURCE_DIR}/export/${arch}/$<CONFIG>")

option(ISO_TP_CLASSIC_ONLY "Build with Classic CAN only" OFF)
set(ISO_TP_MAX_CHANNELS 32 CACHE STRING "Maximum TP channels")
set(ISO_TP_MAX_EVENTS 512 CACHE STRING "Maximum queued events")
math(EXPR TP_PENDING_DEFAULT "3 * ${ISO_TP_MAX_CHANNELS} + ${ISO_TP_MAX_EVENTS}")
set(ISO_TP_MAX_PENDING_DL ${TP_PENDING_DEFAULT} CACHE STRING "Maximum pending DL confirmations")

add_library(ISO_TP SHARED
    can_iso_tp/can_iso_tp.c can_iso_tp/tp_abi.c can_iso_tp/tp_dl.c
    can_iso_tp/tp_frame.c can_iso_tp/tp_manager.c can_iso_tp/tp_rx.c
    can_iso_tp/tp_time.c can_iso_tp/tp_tx.c tp_lock/tp_lock.c)
target_include_directories(ISO_TP PUBLIC export PRIVATE can_iso_tp tp_lock)
target_compile_definitions(ISO_TP
    PRIVATE ISO_TP_BUILD_DLL
    PUBLIC ISO_TP_SHARED
           ISO_TP_MAX_CHANNELS=${ISO_TP_MAX_CHANNELS}
           ISO_TP_MAX_EVENTS=${ISO_TP_MAX_EVENTS}
           ISO_TP_MAX_PENDING_DL=${ISO_TP_MAX_PENDING_DL})
set_target_properties(ISO_TP PROPERTIES
    C_VISIBILITY_PRESET hidden
    WINDOWS_EXPORT_ALL_SYMBOLS OFF)

if(ISO_TP_CLASSIC_ONLY)
    target_compile_definitions(ISO_TP PUBLIC ISO_TP_CLASSIC_ONLY)
endif()

if(MSVC)
    target_compile_options(ISO_TP PRIVATE /utf-8)
elseif(NOT WIN32)
    find_package(Threads REQUIRED)
    target_link_libraries(ISO_TP PUBLIC Threads::Threads)
endif()
if(MINGW AND CMAKE_SIZEOF_VOID_P EQUAL 4)
    target_link_options(ISO_TP PRIVATE -Wl,--add-stdcall-alias -static-libgcc)
endif()

if(WIN32)
    set_target_properties(ISO_TP PROPERTIES PREFIX ""
        RUNTIME_OUTPUT_DIRECTORY "${TP_OUTPUT}"
        ARCHIVE_OUTPUT_DIRECTORY "${TP_OUTPUT}")
endif()

# Stage only the runtime needed by native test and example executables.
if(WIN32)
    foreach(kind tests examples)
        if((kind STREQUAL "tests" AND BUILD_TESTING) OR (kind STREQUAL "examples" AND BUILD_EXAMPLES))
            set(dest "${CMAKE_BINARY_DIR}/${kind}/$<CONFIG>")
            add_custom_target(ISO_TP_stage_${kind} ALL
                COMMAND "${CMAKE_COMMAND}" -E make_directory "${dest}"
                COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:ISO_TP>" "${dest}"
                DEPENDS ISO_TP VERBATIM)
        endif()
    endforeach()
endif()

if(BUILD_TESTING)
    enable_language(CXX)
    set(CMAKE_CXX_STANDARD 17)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    enable_testing()
    add_subdirectory(tests)
endif()
if(BUILD_EXAMPLES)
    add_subdirectory(examples)
endif()
