set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests/$<CONFIG>")
set(TEST_LIST
    test_iso_tp
    test_loopback
    test_multichannel
    test_boundaries
    test_public_api
    test_fuzz
    test_pc_scale)

# These two tests use POSIX threads.
if(NOT WIN32)
    list(APPEND TEST_LIST test_threads test_pc_worker)
endif()

foreach(TEST_NAME IN LISTS TEST_LIST)
    add_executable(${TEST_NAME} ${TEST_NAME}.c)
    if(TEST_NAME STREQUAL "test_pc_worker")
        target_sources(${TEST_NAME} PRIVATE ../examples/tp_pc_worker.c)
    endif()
    target_link_libraries(${TEST_NAME} PRIVATE ISO_TP)
    if(NOT TEST_NAME STREQUAL "test_public_api")
        target_include_directories(${TEST_NAME} PRIVATE ../can_iso_tp ../tp_lock)
    endif()
    # Keep assert() active in Release tests.
    if(MSVC)
        target_compile_options(${TEST_NAME} PRIVATE /UNDEBUG)
    else()
        target_compile_options(${TEST_NAME} PRIVATE -UNDEBUG)
    endif()
    if(TARGET ISO_TP_stage_tests)
        add_dependencies(${TEST_NAME} ISO_TP_stage_tests)
    endif()
    add_test(NAME ${TEST_NAME} COMMAND ${TEST_NAME})
    set_tests_properties(${TEST_NAME} PROPERTIES TIMEOUT 60)
endforeach()

add_executable(test_cpp_client test_cpp_client.cpp)
target_link_libraries(test_cpp_client PRIVATE ISO_TP)
if(TARGET ISO_TP_stage_tests)
    add_dependencies(test_cpp_client ISO_TP_stage_tests)
endif()
add_test(NAME test_cpp_client COMMAND test_cpp_client)
set_tests_properties(test_cpp_client PROPERTIES TIMEOUT 30)

if(WIN32)
    add_executable(test_dll_exports test_dll_exports.c)
    target_include_directories(test_dll_exports PRIVATE ../can_iso_tp)
    target_link_libraries(test_dll_exports PRIVATE ISO_TP)
    if(TARGET ISO_TP_stage_tests)
        add_dependencies(test_dll_exports ISO_TP_stage_tests)
    endif()
    add_test(NAME test_dll_exports COMMAND test_dll_exports "$<TARGET_FILE:ISO_TP>")
    set_tests_properties(test_dll_exports PROPERTIES TIMEOUT 30)
endif()

# Compile and exercise the native worker on Windows too, without POSIX test dependencies.
add_executable(test_tp_worker_smoke test_worker_smoke.c ../examples/tp_pc_worker.c)
target_link_libraries(test_tp_worker_smoke PRIVATE ISO_TP)
if(WIN32)
    target_compile_definitions(test_tp_worker_smoke PRIVATE _WIN32_WINNT=0x0600)
endif()
if(MSVC)
    target_compile_options(test_tp_worker_smoke PRIVATE /utf-8)
endif()
if(TARGET ISO_TP_stage_tests)
    add_dependencies(test_tp_worker_smoke ISO_TP_stage_tests)
endif()
add_test(NAME tp_worker_smoke COMMAND test_tp_worker_smoke)
set_tests_properties(tp_worker_smoke PROPERTIES TIMEOUT 30)
