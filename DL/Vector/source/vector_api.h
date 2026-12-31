/*
*********************************************************************************************************
*                                        vector_api.h
* Description : XL Driver runtime API table and ABI layout checks.
*********************************************************************************************************
*/
#ifndef DL_VECTOR_API_H
// Include guard for this header.
#define DL_VECTOR_API_H
#include "dl_backend.h"
// Request dynamic XL Driver function pointer declarations in the SDK.
#define DYNAMIC_XLDRIVER_DLL
// Suppress SDK external variables that would require native XL import linkage.
#define DO_NOT_DEFINE_EXTERN_DECLARATION
#include "vxlapi.h"
typedef char vector_event_abi[(sizeof(XLevent)==48)?1:-1]; // Compile-time assertion for the native XL Classic CAN event size.
typedef char vector_fd_event_abi[(sizeof(XLcanRxEvent)==128)?1:-1]; // Compile-time assertion for the native XL CAN FD receive-event size.
// XL Driver API function table used by the Vector adapter.
struct vector_api_t {
	/*
	*********************************************************************************************************
	*                                        open_driver
	* Description : Initialize the native XL Driver interface.
	* Parameters  : None.
	* Return      : XL status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	XLOPENDRIVER open_driver;
	/*
	*********************************************************************************************************
	*                                        close_driver
	* Description : Close the native XL Driver interface.
	* Parameters  : None.
	* Return      : XL status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	XLCLOSEDRIVER close_driver;
	/*
	*********************************************************************************************************
	*                                        get_config
	* Description : Read the native XL Driver channel configuration.
	* Parameters  : config : [O] XL driver configuration.
	* Return      : XL status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	XLGETDRIVERCONFIG get_config;
	/*
	*********************************************************************************************************
	*                                        open_port
	* Description : Open an XL port and negotiate initialization access.
	* Parameters  : port : [O] Opened port handle.
	*               name : [I] Application name.
	*               mask : [I] Requested channel mask.
	*               permission : [I/O] Requested and granted initialization access.
	*               queue : [I] Receive queue capacity.
	*               version : [I] XL interface version.
	*               type : [I] Bus type.
	* Return      : XL status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	XLOPENPORT open_port;
	/*
	*********************************************************************************************************
	*                                        close_port
	* Description : Close an XL port.
	* Parameters  : port : [I] Native port handle.
	* Return      : XL status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	XLCLOSEPORT close_port;
	/*
	*********************************************************************************************************
	*                                        set_classic
	* Description : Configure XL Classic CAN bit timing.
	* Parameters  : port : [I] Native port handle.
	*               mask : [I] Channel access mask.
	*               config : [I] Classic CAN timing parameters.
	* Return      : XL status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	XLCANSETCHANNELPARAMS set_classic;
	/*
	*********************************************************************************************************
	*                                        set_fd
	* Description : Configure XL CAN FD bit timing and options.
	* Parameters  : port : [I] Native port handle.
	*               mask : [I] Channel access mask.
	*               config : [I] CAN FD timing parameters.
	* Return      : XL status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	XLCANFDSETCONFIGURATION set_fd;
	/*
	*********************************************************************************************************
	*                                        set_output
	* Description : Set the XL channel output mode.
	* Parameters  : port : [I] Native port handle.
	*               mask : [I] Channel access mask.
	*               mode : [I] Native output mode.
	* Return      : XL status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	XLCANSETCHANNELOUTPUT set_output;
	/*
	*********************************************************************************************************
	*                                        set_mode
	* Description : Configure transmit-completion and transmit-request notifications.
	* Parameters  : port : [I] Native port handle.
	*               mask : [I] Channel access mask.
	*               tx : [I] TX-completion notification flag.
	*               request : [I] TX-request notification flag.
	* Return      : XL status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	XLCANSETCHANNELMODE set_mode;
	/*
	*********************************************************************************************************
	*                                        notification
	* Description : Obtain an XL notification handle for queued events.
	* Parameters  : port : [I] Native port handle.
	*               event : [O] Receive notification handle.
	*               level : [I] Queue notification threshold.
	* Return      : XL status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	XLSETNOTIFICATION notification;
	/*
	*********************************************************************************************************
	*                                        flush_rx
	* Description : Flush the XL port receive queue.
	* Parameters  : port : [I] Native port handle.
	* Return      : XL status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	XLFLUSHRECEIVEQUEUE flush_rx;
	/*
	*********************************************************************************************************
	*                                        activate
	* Description : Activate a configured XL channel.
	* Parameters  : port : [I] Native port handle.
	*               mask : [I] Channel access mask.
	*               type : [I] Bus type.
	*               flags : [I] Activation flag bits.
	* Return      : XL status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	XLACTIVATECHANNEL activate;
	/*
	*********************************************************************************************************
	*                                        deactivate
	* Description : Deactivate a selected XL channel.
	* Parameters  : port : [I] Native port handle.
	*               mask : [I] Channel access mask.
	* Return      : XL status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	XLDEACTIVATECHANNEL deactivate;
	/*
	*********************************************************************************************************
	*                                        transmit
	* Description : Submit one or more XL Classic CAN transmit events.
	* Parameters  : port : [I] Native port handle.
	*               mask : [I] Channel access mask.
	*               count : [I/O] Requested and submitted event count.
	*               events : [I] Native transmit event array.
	* Return      : XL status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	XLCANTRANSMIT transmit;
	/*
	*********************************************************************************************************
	*                                        transmit_fd
	* Description : Submit one or more XL CAN FD transmit events.
	* Parameters  : port : [I] Native port handle.
	*               mask : [I] Channel access mask.
	*               count : [I] Requested event count.
	*               sent : [O] Accepted event count.
	*               events : [I] Native FD transmit event array.
	* Return      : XL status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	XLCANTRANSMITEX transmit_fd;
	/*
	*********************************************************************************************************
	*                                        receive
	* Description : Read XL Classic CAN receive events.
	* Parameters  : port : [I] Native port handle.
	*               count : [I/O] Available and received event count.
	*               events : [O] Native event array.
	* Return      : XL status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	XLRECEIVE receive;
	/*
	*********************************************************************************************************
	*                                        receive_fd
	* Description : Read one XL CAN FD receive event.
	* Parameters  : port : [I] Native port handle.
	*               event : [O] Native FD receive event.
	* Return      : XL status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	XLCANRECEIVE receive_fd;
	/*
	*********************************************************************************************************
	*                                        error_text
	* Description : Obtain a printable XL status description.
	* Parameters  : status : [I] XL status code.
	* Return      : Pointer to vendor-owned description.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	XLGETERRORSTRING error_text;
};
extern struct vector_api_t vector; // XL Driver native API function table.
/*
*********************************************************************************************************
*                                        vector_load
* Description : Load and resolve the XL Driver API and open the driver.
* Parameters  : status : [O] Native driver status when a native operation reports it.
* Return      : Zero on success; -1 on load, lookup or driver-open failure.
* Notes       : None.
*********************************************************************************************************
*/
int vector_load(uint32_t* status);
/*
*********************************************************************************************************
*                                        vector_unload
* Description : Close the XL Driver and clear its API table only after successful closure.
* Parameters  : None.
* Return      : DL_OK on success; DL_DRIVER_ERROR if the driver cannot close.
* Notes       : None.
*********************************************************************************************************
*/
dl_status_t vector_unload(void);
#endif
