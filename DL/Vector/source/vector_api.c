/*
*********************************************************************************************************
*                                        vector_api.c
* Description : XL Driver runtime symbol resolution and mock binding.
*********************************************************************************************************
*/
#include "vector_api.h"
#include <string.h>
struct vector_api_t vector; // XL Driver native API function table.
#ifdef DL_MOCK_DRIVER
/*
*********************************************************************************************************
*                                        mock_vector_api
* Description : Populate an XL Driver API table with simulated driver entry points.
* Parameters  : api : [O] Destination for the mock native API function table.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
extern void mock_vector_api(struct vector_api_t*);
static int loaded; // Flag indicating successful mock driver initialization.
/*
*********************************************************************************************************
*                                        vector_load
* Description : Load and resolve the XL Driver API and open the driver.
* Parameters  : status : [O] Native driver status when a native operation reports it.
* Return      : Zero on success; -1 on load, lookup or driver-open failure.
* Notes       : None.
*********************************************************************************************************
*/
int vector_load(uint32_t* status)
{
	if (!loaded) {
		mock_vector_api(&vector);
		*status = (uint32_t)vector.open_driver();
		loaded = !*status;
	}
	return loaded ? 0 : -1;
}
/*
*********************************************************************************************************
*                                        vector_unload
* Description : Close the XL Driver and clear its API table only after successful closure.
* Parameters  : None.
* Return      : DL_OK on success; DL_DRIVER_ERROR if the driver cannot close.
* Notes       : None.
*********************************************************************************************************
*/
dl_status_t vector_unload(void)
{
	if (loaded && vector.close_driver() != XL_SUCCESS) return DL_DRIVER_ERROR;
	loaded = 0; memset(&vector, 0, sizeof(vector)); return DL_OK;
}
#elif defined(_WIN32)
static HMODULE module; // Loaded vendor or adapter module handle.
/*
*********************************************************************************************************
*                                        vector_load
* Description : Load and resolve the XL Driver API and open the driver.
* Parameters  : status : [O] Native driver status when a native operation reports it.
* Return      : Zero on success; -1 on load, lookup or driver-open failure.
* Notes       : None.
*********************************************************************************************************
*/
int vector_load(uint32_t* status)
{
	if (module) return 0;
#ifdef _WIN64
	module = dl_load_driver(L"vxlapi64.dll");
#else
	module = dl_load_driver(L"vxlapi.dll");
#endif
	if (!module) { *status = XL_ERR_HW_NOT_PRESENT; return -1; }
// Resolve vendor function name [I] and store its address in function-table field [O]. Local f is the obtained native procedure address.
#define LOAD(field, name) do { FARPROC f = GetProcAddress(module, name); \
	if (!f) { *status = XL_ERR_NOT_SUPPORTED; goto failed; } memcpy(&vector.field, &f, sizeof(f)); } while (0)
	LOAD(open_driver, "xlOpenDriver"); LOAD(close_driver, "xlCloseDriver");
	LOAD(get_config, "xlGetDriverConfig"); LOAD(open_port, "xlOpenPort"); LOAD(close_port, "xlClosePort");
	LOAD(set_classic, "xlCanSetChannelParams"); LOAD(set_fd, "xlCanFdSetConfiguration");
	LOAD(set_output, "xlCanSetChannelOutput"); LOAD(set_mode, "xlCanSetChannelMode");
	LOAD(notification, "xlSetNotification"); LOAD(flush_rx, "xlFlushReceiveQueue");
	LOAD(activate, "xlActivateChannel"); LOAD(deactivate, "xlDeactivateChannel");
	LOAD(transmit, "xlCanTransmit"); LOAD(transmit_fd, "xlCanTransmitEx");
	LOAD(receive, "xlReceive"); LOAD(receive_fd, "xlCanReceive"); LOAD(error_text, "xlGetErrorString");
#undef LOAD
	*status = (uint32_t)vector.open_driver();
	if (*status != XL_SUCCESS) goto failed;
	return 0;
failed:
	FreeLibrary(module); module = NULL; memset(&vector, 0, sizeof(vector)); return -1;
}
/*
*********************************************************************************************************
*                                        vector_unload
* Description : Close the XL Driver and clear its API table only after successful closure.
* Parameters  : None.
* Return      : DL_OK on success; DL_DRIVER_ERROR if the driver cannot close.
* Notes       : None.
*********************************************************************************************************
*/
dl_status_t vector_unload(void)
{
	if (module) {
		if (vector.close_driver() != XL_SUCCESS) return DL_DRIVER_ERROR;
		FreeLibrary(module); module = NULL; memset(&vector, 0, sizeof(vector));
	}
	return DL_OK;
}
#else
#error Vector production backend is Windows only
#endif
