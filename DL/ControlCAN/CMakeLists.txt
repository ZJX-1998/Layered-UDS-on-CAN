dl_add_backend(DL_ControlCAN source/DL_ControlCAN.c source/controlcan_api.c)
if(DL_STAGE_VENDOR_DLLS)
    set(vendor "ControlCAN.dll")
    if(arch STREQUAL "x86")
        add_custom_command(TARGET DL_ControlCAN POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/lib_Device/${vendor}" "$<TARGET_FILE_DIR:DL_ControlCAN>" VERBATIM)
        add_custom_command(TARGET DL_ControlCAN POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_directory
            "${CMAKE_CURRENT_SOURCE_DIR}/lib_Device/kerneldlls" "$<TARGET_FILE_DIR:DL_ControlCAN>/kerneldlls" VERBATIM)
    else()
        message(WARNING "Supply an architecture-matched ControlCAN runtime for ${arch}")
    endif()
endif()
