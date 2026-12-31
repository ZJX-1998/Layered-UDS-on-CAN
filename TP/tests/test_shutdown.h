/*
*********************************************************************************************************
*                                        test_shutdown.h
* Description: Shared controlled-shutdown helper for test fixtures.
*********************************************************************************************************
*/
#ifndef TEST_SHUTDOWN_H
// Include guard for this header.
#define TEST_SHUTDOWN_H
#include "can_iso_tp.h"

//All mock producers are stopped before calling this helper.
/*
*********************************************************************************************************
*                                        test_shutdown
* Description: Stop the test manager, establish mock DL quiescence and destroy it.
* Parameters : manager : [I/O] Manager instance for the CAN bus.
* Return     : TP_STATUS_OK on success; otherwise the first failure status.
* Notes      : All mock producers and driver callbacks must have stopped.
*********************************************************************************************************
*/
static inline tp_status_t test_shutdown(can_iso_tp_manager_t* manager)
{
	tp_manager_state_t state; // Manager lifecycle state under inspection.
	tp_status_t status = can_iso_tp_manager_request_stop(manager, TP_STOP_IMMEDIATE, 0); // API admission or operation status.
	if (status != TP_STATUS_OK)
		return status;
	status = can_iso_tp_manager_get_state(manager, &state);
	if (status != TP_STATUS_OK)
		return status;
	if (state != TP_MANAGER_STOPPED)
	{
		status = can_iso_tp_manager_process(manager);
		if (status != TP_STATUS_OK)
			return status;
	}
	//Fault injection can intentionally suppress confirmations; mock DL is now quiescent.
	status = can_iso_tp_manager_dl_quiesced(manager);
	return status == TP_STATUS_OK ? can_iso_tp_manager_destroy(manager) : status;
}
#endif
