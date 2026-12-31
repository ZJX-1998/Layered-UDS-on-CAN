dl_add_backend(DL_Peak source/DL_Peak.c source/pcan_api.c)
if(DL_STAGE_VENDOR_DLLS)
    set(vendor "PCANBasic.dll")
    if(arch STREQUAL "x86")
        add_custom_command(TARGET DL_Peak POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/lib_Device/${vendor}" "$<TARGET_FILE_DIR:DL_Peak>" VERBATIM)
    else()
        message(WARNING "Supply an architecture-matched Peak runtime for ${arch}")
    endif()
endif()
