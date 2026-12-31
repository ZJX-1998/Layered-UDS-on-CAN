/*
*********************************************************************************************************
*                                        pcan_api.c
* Description : PCAN-Basic runtime symbol resolution and mock binding.
*********************************************************************************************************
*/
#include "pcan_api.h"
#include <string.h>
struct pcan_api_t pcan; // PCAN-Basic native driver function table.
#if defined(DL_MOCK_DRIVER)
//Use the same PCAN API signatures in tests without loading a real device.
/*
*********************************************************************************************************
*                                        pcan_load
* Description : Initialize the PCAN API function table from linked mock functions or the vendor DLL.
* Parameters  : None.
* Return      : Zero on success; -1 on load or symbol lookup failure.
* Notes       : None.
*********************************************************************************************************
*/
int pcan_load(void)
{
	pcan = (struct pcan_api_t){
		CAN_Initialize, CAN_InitializeFD, CAN_Uninitialize,
		CAN_Read, CAN_ReadFD, CAN_Write, CAN_WriteFD,
		CAN_GetValue, CAN_SetValue, CAN_GetStatus, CAN_GetErrorText};
	return 0;
}
/*
*********************************************************************************************************
*                                        pcan_unload
* Description : Unload the PCAN module when applicable and clear its API table.
* Parameters  : None.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
void pcan_unload(void) { memset(&pcan, 0, sizeof(pcan)); }
#elif defined(_WIN32)
static HMODULE module; // Loaded vendor or adapter module handle.
/*
*********************************************************************************************************
*                                        pcan_load
* Description : Initialize the PCAN API function table from linked mock functions or the vendor DLL.
* Parameters  : None.
* Return      : Zero on success; -1 on load or symbol lookup failure.
* Notes       : None.
*********************************************************************************************************
*/
int pcan_load(void)
{
	if (module) return 0;
	//Use safe Windows DLL search paths; do not load from an arbitrary working directory.
	module = dl_load_driver(L"PCANBasic.dll");
	if (!module) return -1;
// Resolve vendor function name [I] and store its address in function-table field [O]. Local f is the obtained native procedure address.
#define LOAD(field, name) do { \
	FARPROC f = GetProcAddress(module, name); \
	if (!f) goto failed; \
	memcpy(&pcan.field, &f, sizeof(f)); \
} while (0)
	LOAD(initialize, "CAN_Initialize");
	LOAD(initialize_fd, "CAN_InitializeFD");
	LOAD(uninitialize, "CAN_Uninitialize");
	LOAD(read, "CAN_Read"); LOAD(read_fd, "CAN_ReadFD");
	LOAD(write, "CAN_Write"); LOAD(write_fd, "CAN_WriteFD");
	LOAD(get_value, "CAN_GetValue"); LOAD(set_value, "CAN_SetValue");
	LOAD(get_status, "CAN_GetStatus"); LOAD(error_text, "CAN_GetErrorText");
#undef LOAD
	return 0;
failed:
	pcan_unload(); return -1;
}
/*
*********************************************************************************************************
*                                        pcan_unload
* Description : Unload the PCAN module when applicable and clear its API table.
* Parameters  : None.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
void pcan_unload(void)
{
	if (module) FreeLibrary(module);
	module = NULL; memset(&pcan, 0, sizeof(pcan));
}
#else
#error PCAN DL production backend is Windows only
#endif
