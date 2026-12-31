/*
*********************************************************************************************************
*                                        controlcan_api.c
* Description : ControlCAN runtime symbol resolution and mock binding.
*********************************************************************************************************
*/
#include "controlcan_api.h"
#include <string.h>
struct controlcan_api_t vci; // ControlCAN native driver function table.
#if defined(DL_MOCK_DRIVER)
/*
*********************************************************************************************************
*                                        mock_controlcan_api
* Description : Populate a ControlCAN API table with simulated driver entry points.
* Parameters  : api : [O] Destination for the mock native API function table.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
extern void mock_controlcan_api(struct controlcan_api_t*);
/*
*********************************************************************************************************
*                                        controlcan_load
* Description : Initialize the ControlCAN API table from mock functions or vendor DLL exports.
* Parameters  : None.
* Return      : Zero on success; -1 on load or symbol lookup failure.
* Notes       : None.
*********************************************************************************************************
*/
int controlcan_load(void) { if (!vci.open) mock_controlcan_api(&vci); return 0; }
/*
*********************************************************************************************************
*                                        controlcan_unload
* Description : Release the ControlCAN module when applicable and clear its API table.
* Parameters  : None.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
void controlcan_unload(void) { memset(&vci, 0, sizeof(vci)); }
#elif defined(_WIN32)
static HMODULE module; // Loaded vendor or adapter module handle.
/*
*********************************************************************************************************
*                                        controlcan_load
* Description : Initialize the ControlCAN API table from mock functions or vendor DLL exports.
* Parameters  : None.
* Return      : Zero on success; -1 on load or symbol lookup failure.
* Notes       : None.
*********************************************************************************************************
*/
int controlcan_load(void)
{
	if (module) return 0;
	module = dl_load_driver(L"ControlCAN.dll");
	if (!module) return -1;
// Resolve vendor function name [I], falling back to its stdcall decoration using bytes [I], and store the address in field [O]. Local f holds the native procedure address.
#define LOAD(field, name, bytes) do { FARPROC f = GetProcAddress(module, name); \
	if (!f) f = GetProcAddress(module, "_" name "@" #bytes); \
	if (!f) goto failed; memcpy(&vci.field, &f, sizeof(f)); } while (0)
	LOAD(open, "VCI_OpenDevice", 12); LOAD(close, "VCI_CloseDevice", 8);
	LOAD(board_info, "VCI_ReadBoardInfo", 12); LOAD(init, "VCI_InitCAN", 16);
	LOAD(start, "VCI_StartCAN", 12); LOAD(reset, "VCI_ResetCAN", 12);
	LOAD(clear, "VCI_ClearBuffer", 12); LOAD(error, "VCI_ReadErrInfo", 16);
	LOAD(transmit, "VCI_Transmit", 20); LOAD(receive, "VCI_Receive", 24);
#undef LOAD
	return 0;
failed:
	controlcan_unload(); return -1;
}
/*
*********************************************************************************************************
*                                        controlcan_unload
* Description : Release the ControlCAN module when applicable and clear its API table.
* Parameters  : None.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
void controlcan_unload(void)
{
	if (module) FreeLibrary(module);
	module = NULL; memset(&vci, 0, sizeof(vci));
}
#else
#error ControlCAN production backend is Windows only
#endif
