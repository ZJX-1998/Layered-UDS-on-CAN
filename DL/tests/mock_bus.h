/*
*********************************************************************************************************
*                                        mock_bus.h
* Description : Device-independent mock bus test control interface.
*********************************************************************************************************
*/
#ifndef MOCK_BUS_H
// Include guard for this header.
#define MOCK_BUS_H
#include "Data_Link.h"
/*
*********************************************************************************************************
*                                        mock_reset
* Description : Reset the simulated buses, driver state and test-control flags.
* Parameters  : None.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
void mock_reset(void);
/*
*********************************************************************************************************
*                                        mock_connect
* Description : Enable or disable forwarding between simulated physical buses.
* Parameters  : enabled : [I] Nonzero to enable the simulated behavior.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
void mock_connect(int enabled);
/*
*********************************************************************************************************
*                                        mock_set_echo
* Description : Control generation of simulated transmit-completion events; legacy ControlCAN does not
*               support Echo.
* Parameters  : enabled : [I] Nonzero to enable the simulated behavior.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
void mock_set_echo(int enabled);
/*
*********************************************************************************************************
*                                        mock_set_fault
* Description : Inject a receive or bus fault into the selected mock bus.
* Parameters  : bus : [I] Zero-based simulated physical bus index.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
void mock_set_fault(unsigned bus);
/*
*********************************************************************************************************
*                                        mock_set_busy
* Description : Configure a simulated driver submission failure or busy response.
* Parameters  : enabled : [I] Nonzero to enable the simulated behavior.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
void mock_set_busy(int enabled);
/*
*********************************************************************************************************
*                                        mock_inject
* Description : Inject a frame or simulated transmit-completion event on the selected mock bus.
* Parameters  : bus : [I] Zero-based simulated physical bus index.
*               frame : [I] CAN frame associated with the operation.
*               tx_done : [I] Nonzero for a simulated transmit completion; legacy backend ignores it.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
void mock_inject(unsigned bus, const struct tp_can_frame_t* frame, int tx_done);
/*
*********************************************************************************************************
*                                        mock_open_count
* Description : Report the mock's physical-device open counter, if tracked.
* Parameters  : None.
* Return      : Open operation count.
* Notes       : None.
*********************************************************************************************************
*/
unsigned mock_open_count(void);
/*
*********************************************************************************************************
*                                        mock_close_count
* Description : Report the mock's physical-device close counter, if tracked.
* Parameters  : None.
* Return      : Close operation count.
* Notes       : None.
*********************************************************************************************************
*/
unsigned mock_close_count(void);
#endif
