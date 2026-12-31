dl_add_backend(DL_Kvaser source/DL_Kvaser.c source/kvaser_api.c)
# The Kvaser driver installer supplies canlib32.dll (both x86 and x64).
if(DL_STAGE_VENDOR_DLLS)
    message(STATUS "Kvaser: install the architecture-matched CANlib runtime; no SDK DLL is bundled")
endif()
