/*
*********************************************************************************************************
*                                        mock_pcan.h
* Description : Mock PCAN test control interface.
*********************************************************************************************************
*/
#ifndef MOCK_PCAN_H
// Include guard for this header.
#define MOCK_PCAN_H
#include "pcan_api.h"
#if defined(DL_MOCK_SHARED) && !defined(_WIN32)
// Mock helper symbol visibility annotation for shared-library tests.
#define MOCK_API __attribute__((visibility("default")))
#else
// Mock helper symbol visibility annotation for shared-library tests.
#define MOCK_API
#endif
/*
*********************************************************************************************************
*                                        mock_reset
* Description : Reset the simulated buses, driver state and test-control flags.
* Parameters  : None.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
MOCK_API void mock_reset(void);
/*
*********************************************************************************************************
*                                        mock_echo_mode
* Description : Enable or disable simulated PCAN Echo generation.
* Parameters  : enabled : [I] Nonzero to enable the simulated behavior.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
MOCK_API void mock_echo_mode(int enabled);
/*
*********************************************************************************************************
*                                        mock_echo_supported
* Description : Configure whether the mock PCAN backend accepts the Echo-enable parameter.
* Parameters  : enabled : [I] Nonzero to enable the simulated behavior.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
MOCK_API void mock_echo_supported(int enabled);
/*
*********************************************************************************************************
*                                        mock_write_status
* Description : Set the native result returned by subsequent simulated PCAN writes.
* Parameters  : status : [I] Native driver status or error code.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
MOCK_API void mock_write_status(TPCANStatus status);
/*
*********************************************************************************************************
*                                        mock_connect
* Description : Enable or disable forwarding between simulated physical buses.
* Parameters  : enabled : [I] Nonzero to enable the simulated behavior.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
MOCK_API void mock_connect(int enabled);
/*
*********************************************************************************************************
*                                        mock_push
* Description : Build a PCAN message and insert it into the selected mock receive queue.
* Parameters  : handle : [I] Native physical channel handle.
*               id : [I] CAN identifier to inject into the mock receive queue.
*               type : [I] Vendor device type, frame flags or addressing type.
*               dlc : [I] CAN data length code.
*               data : [I] Input CAN payload bytes.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
MOCK_API void mock_push(TPCANHandle handle, uint32_t id, uint8_t type, uint8_t dlc, const uint8_t* data);
/*
*********************************************************************************************************
*                                        mock_read_error
* Description : Set a native read error on a mock PCAN channel and wake its receiver.
* Parameters  : handle : [I] Native physical channel handle.
*               status : [I] Native driver status or error code.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
MOCK_API void mock_read_error(TPCANHandle handle, TPCANStatus status);
/*
*********************************************************************************************************
*                                        mock_write_count
* Description : Read the selected mock PCAN channel's accepted write count.
* Parameters  : handle : [I] Native physical channel handle.
* Return      : Number of recorded writes.
* Notes       : None.
*********************************************************************************************************
*/
MOCK_API uint32_t mock_write_count(TPCANHandle handle);
/*
*********************************************************************************************************
*                                        mock_initialized
* Description : Check the recorded initialization state of a mock PCAN channel.
* Parameters  : handle : [I] Native physical channel handle.
* Return      : Nonzero if initialized; zero otherwise.
* Notes       : None.
*********************************************************************************************************
*/
MOCK_API uint32_t mock_initialized(TPCANHandle handle);
#endif
