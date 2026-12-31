/*
*********************************************************************************************************
*                                        pcan_api.h
* Description : PCAN-Basic runtime API table and mock-compatible vendor types.
*********************************************************************************************************
*/
#ifndef DL_PCAN_API_H
// Include guard for this header.
#define DL_PCAN_API_H
#include "dl_platform.h"
#ifndef _WIN32
//Mock builds only: preserve the vendor Windows ABI integer widths.
typedef uint16_t WORD; // 16-bit unsigned integer matching the vendor Windows WORD type.
typedef uint32_t DWORD; // 32-bit unsigned integer matching the vendor Windows DWORD type.
typedef uint8_t BYTE; // 8-bit unsigned integer matching the vendor Windows BYTE type.
typedef uint64_t UINT64; // 64-bit unsigned integer matching the Windows vendor timestamp type.
typedef char* LPSTR; // Pointer to writable character storage matching the Windows vendor string type.
// Remove the Windows calling convention annotation for non-Windows mock builds.
#define __stdcall
#endif
#include "PCANBasic.h"
// PCAN-Basic functions resolved at runtime or supplied by the simulated driver.
struct pcan_api_t {
	/*
	*********************************************************************************************************
	*                                        initialize
	* Description : Initialize a Classic CAN channel.
	* Parameters  : handle : [I] PCAN channel handle.
	*               baudrate : [I] Native BTR value.
	*               hardware : [I] Legacy hardware type.
	*               io_port : [I] Legacy I/O port.
	*               interrupt : [I] Legacy IRQ number.
	* Return      : PCAN status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	TPCANStatus (__stdcall *initialize)(TPCANHandle, TPCANBaudrate, TPCANType, DWORD, WORD);
	/*
	*********************************************************************************************************
	*                                        initialize_fd
	* Description : Initialize a CAN FD channel.
	* Parameters  : handle : [I] PCAN channel handle.
	*               bitrate : [I] CAN FD timing configuration string.
	* Return      : PCAN status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	TPCANStatus (__stdcall *initialize_fd)(TPCANHandle, TPCANBitrateFD);
	/*
	*********************************************************************************************************
	*                                        uninitialize
	* Description : Uninitialize a selected PCAN channel.
	* Parameters  : handle : [I] PCAN channel handle.
	* Return      : PCAN status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	TPCANStatus (__stdcall *uninitialize)(TPCANHandle);
	/*
	*********************************************************************************************************
	*                                        read
	* Description : Read one Classic CAN message and optional timestamp.
	* Parameters  : handle : [I] PCAN channel handle.
	*               message : [O] Received Classic CAN message.
	*               timestamp : [O] Optional receive timestamp.
	* Return      : PCAN status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	TPCANStatus (__stdcall *read)(TPCANHandle, TPCANMsg*, TPCANTimestamp*);
	/*
	*********************************************************************************************************
	*                                        read_fd
	* Description : Read one CAN FD message and optional timestamp.
	* Parameters  : handle : [I] PCAN channel handle.
	*               message : [O] Received CAN FD message.
	*               timestamp : [O] Optional receive timestamp.
	* Return      : PCAN status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	TPCANStatus (__stdcall *read_fd)(TPCANHandle, TPCANMsgFD*, TPCANTimestampFD*);
	/*
	*********************************************************************************************************
	*                                        write
	* Description : Submit a Classic CAN message to PCAN-Basic.
	* Parameters  : handle : [I] PCAN channel handle.
	*               message : [I] Message to submit.
	* Return      : PCAN status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	TPCANStatus (__stdcall *write)(TPCANHandle, TPCANMsg*);
	/*
	*********************************************************************************************************
	*                                        write_fd
	* Description : Submit a CAN FD message to PCAN-Basic.
	* Parameters  : handle : [I] PCAN channel handle.
	*               message : [I] Message to submit.
	* Return      : PCAN status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	TPCANStatus (__stdcall *write_fd)(TPCANHandle, TPCANMsgFD*);
	/*
	*********************************************************************************************************
	*                                        get_value
	* Description : Read a native PCAN parameter.
	* Parameters  : handle : [I] PCAN channel handle.
	*               parameter : [I] Native parameter identifier.
	*               value : [O] Parameter output buffer.
	*               size : [I] Buffer size in bytes.
	* Return      : PCAN status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	TPCANStatus (__stdcall *get_value)(TPCANHandle, TPCANParameter, void*, DWORD);
	/*
	*********************************************************************************************************
	*                                        set_value
	* Description : Set a native PCAN parameter.
	* Parameters  : handle : [I] PCAN channel handle.
	*               parameter : [I] Native parameter identifier.
	*               value : [I] Parameter data buffer.
	*               size : [I] Buffer size in bytes.
	* Return      : PCAN status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	TPCANStatus (__stdcall *set_value)(TPCANHandle, TPCANParameter, void*, DWORD);
	/*
	*********************************************************************************************************
	*                                        get_status
	* Description : Query the current native PCAN bus status.
	* Parameters  : handle : [I] PCAN channel handle.
	* Return      : PCAN status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	TPCANStatus (__stdcall *get_status)(TPCANHandle);
	/*
	*********************************************************************************************************
	*                                        error_text
	* Description : Translate a PCAN status to an error string.
	* Parameters  : status : [I] Native status code.
	*               language : [I] Requested language ID.
	*               text : [O] Vendor-sized destination buffer.
	* Return      : PCAN status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	TPCANStatus (__stdcall *error_text)(TPCANStatus, WORD, LPSTR);
};
extern struct pcan_api_t pcan; // PCAN-Basic native driver function table.
/*
*********************************************************************************************************
*                                        pcan_load
* Description : Initialize the PCAN API function table from linked mock functions or the vendor DLL.
* Parameters  : None.
* Return      : Zero on success; -1 on load or symbol lookup failure.
* Notes       : None.
*********************************************************************************************************
*/
int pcan_load(void);
/*
*********************************************************************************************************
*                                        pcan_unload
* Description : Unload the PCAN module when applicable and clear its API table.
* Parameters  : None.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
void pcan_unload(void);
#endif
