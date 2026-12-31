/*
*********************************************************************************************************
*                                             uds_exports.c
* Description: Publish undecorated aliases for the Win32 stdcall entry points.
*********************************************************************************************************
*/
/* Stable undecorated aliases for MSVC Win32 GetProcAddress. */
#include "uds.h"
#if defined(_MSC_VER) && defined(_M_IX86)
#pragma comment(linker, "/EXPORT:uds_get_abi_info=_uds_get_abi_info@8")
#pragma comment(linker, "/EXPORT:uds_get_abi_layout=_uds_get_abi_layout@12")
#pragma comment(linker, "/EXPORT:uds_manager_init_defaults=_uds_manager_init_defaults@4")
#pragma comment(linker, "/EXPORT:uds_client_init_defaults=_uds_client_init_defaults@4")
#pragma comment(linker, "/EXPORT:uds_manager_create=_uds_manager_create@8")
#pragma comment(linker, "/EXPORT:uds_client_create=_uds_client_create@12")
#pragma comment(linker, "/EXPORT:uds_manager_start=_uds_manager_start@4")
#pragma comment(linker, "/EXPORT:uds_manager_stop=_uds_manager_stop@4")
#pragma comment(linker, "/EXPORT:uds_manager_destroy=_uds_manager_destroy@4")
#pragma comment(linker, "/EXPORT:uds_manager_process=_uds_manager_process@4")
#pragma comment(linker, "/EXPORT:uds_manager_next_deadline_us=_uds_manager_next_deadline_us@4")
#pragma comment(linker, "/EXPORT:uds_manager_wake=_uds_manager_wake@4")
#pragma comment(linker, "/EXPORT:uds_manager_clock_us=_uds_manager_clock_us@4")
#pragma comment(linker, "/EXPORT:uds_client_set_timing=_uds_client_set_timing@8")
#pragma comment(linker, "/EXPORT:uds_client_get_timing=_uds_client_get_timing@8")
#pragma comment(linker, "/EXPORT:uds_client_set_keep_alive=_uds_client_set_keep_alive@8")
#pragma comment(linker, "/EXPORT:uds_client_set_session=_uds_client_set_session@8")
#pragma comment(linker, "/EXPORT:uds_client_get_status=_uds_client_get_status@8")
#pragma comment(linker, "/EXPORT:uds_client_recover=_uds_client_recover@4")
#pragma comment(linker, "/EXPORT:uds_client_request_async=_uds_client_request_async@20")
#pragma comment(linker, "/EXPORT:uds_client_wait=_uds_client_wait@8")
#pragma comment(linker, "/EXPORT:uds_client_get_result=_uds_client_get_result@16")
#pragma comment(linker, "/EXPORT:uds_client_request=_uds_client_request@28")
#pragma comment(linker, "/EXPORT:uds_client_cancel=_uds_client_cancel@4")
#pragma comment(linker, "/EXPORT:uds_T_Data_confirm=_uds_T_Data_confirm@24")
#pragma comment(linker, "/EXPORT:uds_T_DataSOM_indication=_uds_T_DataSOM_indication@16")
#pragma comment(linker, "/EXPORT:uds_T_Data_indication=_uds_T_Data_indication@24")
#pragma comment(linker, "/EXPORT:uds_get_error_string=_uds_get_error_string@4")
#pragma comment(linker, "/EXPORT:uds_tp_adapter_create=_uds_tp_adapter_create@8")
#pragma comment(linker, "/EXPORT:uds_tp_adapter_get_transport=_uds_tp_adapter_get_transport@8")
#pragma comment(linker, "/EXPORT:uds_tp_adapter_attach=_uds_tp_adapter_attach@12")
#pragma comment(linker, "/EXPORT:uds_tp_adapter_bind=_uds_tp_adapter_bind@20")
#pragma comment(linker, "/EXPORT:uds_tp_adapter_destroy=_uds_tp_adapter_destroy@4")
#pragma comment(linker, "/EXPORT:uds_tp_wake_worker=_uds_tp_wake_worker@4")
#pragma comment(linker, "/EXPORT:uds_tp_N_USData_confirm=_uds_tp_N_USData_confirm@20")
#pragma comment(linker, "/EXPORT:uds_tp_N_USData_indication=_uds_tp_N_USData_indication@16")
#pragma comment(linker, "/EXPORT:uds_tp_N_USData_FF_indication=_uds_tp_N_USData_FF_indication@8")
#endif
