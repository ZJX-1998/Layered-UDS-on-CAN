/*
*********************************************************************************************************
*                                        controlcan_api.h
* Description : ControlCAN runtime API table and ABI layout checks.
*********************************************************************************************************
*/
#ifndef DL_CONTROLCAN_API_H
// Include guard for this header.
#define DL_CONTROLCAN_API_H
#include "dl_backend.h"
#include "ControlCAN.h"
typedef char vci_frame_abi[(sizeof(VCI_CAN_OBJ)==24)?1:-1]; // Compile-time assertion that the vendor frame matches its expected binary layout.
typedef char vci_init_abi[(sizeof(VCI_INIT_CONFIG)==16)?1:-1]; // Compile-time assertion that the vendor initialization structure matches its expected binary layout.
// Runtime-resolved or mock ControlCAN driver function table.
struct controlcan_api_t {
	/*
	*********************************************************************************************************
	*                                        open
	* Description : Open a native ControlCAN device.
	* Parameters  : type : [I] Device type.
	*               index : [I] Device index.
	*               reserved : [I] Reserved value.
	* Return      : Native success status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	DWORD (__stdcall *open)(DWORD,DWORD,DWORD);
	/*
	*********************************************************************************************************
	*                                        close
	* Description : Close a native ControlCAN device.
	* Parameters  : type : [I] Device type.
	*               index : [I] Device index.
	* Return      : Native success status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	DWORD (__stdcall *close)(DWORD,DWORD);
	/*
	*********************************************************************************************************
	*                                        board_info
	* Description : Read the native ControlCAN board information.
	* Parameters  : type : [I] Device type.
	*               index : [I] Device index.
	*               info : [O] Board information.
	* Return      : Native success status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	DWORD (__stdcall *board_info)(DWORD,DWORD,PVCI_BOARD_INFO);
	/*
	*********************************************************************************************************
	*                                        init
	* Description : Initialize one ControlCAN CAN channel.
	* Parameters  : type : [I] Device type.
	*               index : [I] Device index.
	*               channel : [I] Channel index.
	*               config : [I] Native CAN configuration.
	* Return      : Native success status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	DWORD (__stdcall *init)(DWORD,DWORD,DWORD,PVCI_INIT_CONFIG);
	/*
	*********************************************************************************************************
	*                                        start
	* Description : Start one initialized ControlCAN channel.
	* Parameters  : type : [I] Device type.
	*               index : [I] Device index.
	*               channel : [I] Channel index.
	* Return      : Native success status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	DWORD (__stdcall *start)(DWORD,DWORD,DWORD);
	/*
	*********************************************************************************************************
	*                                        reset
	* Description : Reset one ControlCAN channel.
	* Parameters  : type : [I] Device type.
	*               index : [I] Device index.
	*               channel : [I] Channel index.
	* Return      : Native success status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	DWORD (__stdcall *reset)(DWORD,DWORD,DWORD);
	/*
	*********************************************************************************************************
	*                                        clear
	* Description : Clear the native channel receive queue.
	* Parameters  : type : [I] Device type.
	*               index : [I] Device index.
	*               channel : [I] Channel index.
	* Return      : Native success status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	DWORD (__stdcall *clear)(DWORD,DWORD,DWORD);
	/*
	*********************************************************************************************************
	*                                        error
	* Description : Read native channel error information.
	* Parameters  : type : [I] Device type.
	*               index : [I] Device index.
	*               channel : [I] Channel index.
	*               info : [O] Native error information.
	* Return      : Native success status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	DWORD (__stdcall *error)(DWORD,DWORD,DWORD,PVCI_ERR_INFO);
	/*
	*********************************************************************************************************
	*                                        transmit
	* Description : Submit a native ControlCAN frame array.
	* Parameters  : type : [I] Device type.
	*               index : [I] Device index.
	*               channel : [I] Channel index.
	*               frames : [I] Frame array.
	*               count : [I] Number of frames to submit.
	* Return      : Driver-reported submitted frame count.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	ULONG (__stdcall *transmit)(DWORD,DWORD,DWORD,PVCI_CAN_OBJ,ULONG);
	/*
	*********************************************************************************************************
	*                                        receive
	* Description : Read a native ControlCAN frame array.
	* Parameters  : type : [I] Device type.
	*               index : [I] Device index.
	*               channel : [I] Channel index.
	*               frames : [O] Received frame buffer.
	*               capacity : [I] Maximum frame count.
	*               wait : [I] Native wait interval in milliseconds.
	* Return      : Received frame count or native error sentinel.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	ULONG (__stdcall *receive)(DWORD,DWORD,DWORD,PVCI_CAN_OBJ,ULONG,INT);
};
extern struct controlcan_api_t vci; // ControlCAN native driver function table.
/*
*********************************************************************************************************
*                                        controlcan_load
* Description : Initialize the ControlCAN API table from mock functions or vendor DLL exports.
* Parameters  : None.
* Return      : Zero on success; -1 on load or symbol lookup failure.
* Notes       : None.
*********************************************************************************************************
*/
int controlcan_load(void);
/*
*********************************************************************************************************
*                                        controlcan_unload
* Description : Release the ControlCAN module when applicable and clear its API table.
* Parameters  : None.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
void controlcan_unload(void);
#endif
