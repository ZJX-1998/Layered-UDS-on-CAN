dl_add_backend(DL_Vector source/DL_Vector.c source/vector_api.c)
if(DL_STAGE_VENDOR_DLLS)
    set(vendor "vxlapi.dll")
    if(arch STREQUAL "x64")
        set(vendor vxlapi64.dll)
    endif()
    if(arch STREQUAL "x86" OR arch STREQUAL "x64")
        add_custom_command(TARGET DL_Vector POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/lib_Device/${vendor}" "$<TARGET_FILE_DIR:DL_Vector>" VERBATIM)
    else()
        message(WARNING "Supply an architecture-matched Vector runtime for ${arch}")
    endif()
endif()
