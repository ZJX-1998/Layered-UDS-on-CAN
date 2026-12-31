/*
*********************************************************************************************************
*                                            uds_tp_adapter.h
* Description: Public bridge between generic UDS endpoints and ISO-TP V9.1 logical channels.
*********************************************************************************************************
*/
#ifndef UDS_TP_ADAPTER_H
// Guard the optional V9.1 adapter interface.
#define UDS_TP_ADAPTER_H
#include "uds.h"
#include "can_iso_tp.h"
#ifdef __cplusplus
extern "C" {
#endif

#define UDS_TP_MAX_BINDINGS 256u // Global native callback routing slots.

typedef struct uds_tp_adapter_t uds_tp_adapter_t; // Opaque ISO-TP binding context.
/*
*********************************************************************************************************
*                                             uds_tp_abi_fn
* Description: Query the loaded TP module for ABI dimensions.
* Parameters : info : [O] ABI revision, dimensions and limits from the TP module.
*              info_size : [I] Destination capacity in bytes.
* Return     : TP_STATUS_OK on success or the TP parameter error.
* Notes      : None.
*********************************************************************************************************
*/
typedef tp_status_t (TP_CALL *uds_tp_abi_fn)(struct tp_abi_info_t*,size_t);

/*
*********************************************************************************************************
*                                           uds_tp_request_fn
* Description: Submit a complete N-SDU on the selected TP lane.
* Parameters : link : [I] Opaque TP link selecting a logical channel.
*              addressing_type : [I] TP_PHYSICAL or TP_FUNCTIONAL.
*              payload : [I] Borrowed transmit payload, immutable through confirmation.
*              size : [I] Payload length in bytes.
* Return     : TP_STATUS_OK for admission or a TP rejection code.
* Notes      : Accepted TX data must remain immutable through N_USData_confirm.
*********************************************************************************************************
*/
typedef tp_status_t (TP_CALL *uds_tp_request_fn)(can_iso_tp_link_t*,tp_addressing_type_t,const uint8_t*,uint32_t);

/*
*********************************************************************************************************
*                                           uds_tp_abort_tx_fn
* Description: Queue cancellation of one TP transmit lane.
* Parameters : link : [I] Opaque TP link selecting a logical channel.
*              addressing_type : [I] TP_PHYSICAL or TP_FUNCTIONAL.
* Return     : TP status of the cancellation request.
* Notes      : None.
*********************************************************************************************************
*/
typedef tp_status_t (TP_CALL *uds_tp_abort_tx_fn)(can_iso_tp_link_t*,tp_addressing_type_t);

/*
*********************************************************************************************************
*                                           uds_tp_abort_rx_fn
* Description: Queue cancellation of an active physical TP receive operation.
* Parameters : link : [I] Opaque TP link selecting a logical channel.
* Return     : TP status of the cancellation request.
* Notes      : None.
*********************************************************************************************************
*/
typedef tp_status_t (TP_CALL *uds_tp_abort_rx_fn)(can_iso_tp_link_t*);

/*
*********************************************************************************************************
*                                           uds_tp_process_fn
* Description: Run one TP manager pass from its scheduling owner.
* Parameters : manager : [I/O] TP manager whose queues and timers are processed.
* Return     : TP status of the processing pass.
* Notes      : None.
*********************************************************************************************************
*/
typedef tp_status_t (TP_CALL *uds_tp_process_fn)(can_iso_tp_manager_t*);

/*
*********************************************************************************************************
*                                           uds_tp_deadline_fn
* Description: Query the next absolute TP deadline.
* Parameters : manager : [I] TP manager for the selected bus.
*              deadline_us : [O] Absolute deadline in the TP clock epoch, in microseconds.
* Return     : TP_STATUS_OK when the timestamp was written, otherwise a TP status.
* Notes      : None.
*********************************************************************************************************
*/
typedef tp_status_t (TP_CALL *uds_tp_deadline_fn)(can_iso_tp_manager_t*,uint64_t*);

/* All addresses are supplied by the caller (GetProcAddress/NativeLibrary).
 * The adapter never links to or loads ISO_TP.dll itself. */
// Function address table supplied by the application owning the TP module.
struct uds_tp_api_t {
    uds_tp_abi_fn get_abi_info;              // ABI check.
    uds_tp_request_fn request;               // TP N_USData_request.
    uds_tp_abort_tx_fn abort_tx;             // TP TX cancellation.
    uds_tp_abort_rx_fn abort_rx;             // TP RX cancellation.
    uds_tp_process_fn process;               // TP manager_process.
    uds_tp_deadline_fn next_deadline;        // TP next absolute deadline.
};

/* [I] API table; [O] adapter. Construct before TP/UDS threads start. */

/*
*********************************************************************************************************
*                                         uds_tp_adapter_create
* Description: Check the supplied TP V9.1 ABI and copy its native function addresses.
* Parameters : api : [I] Addresses of the required ISO-TP entry points.
*              adapter : [O] Newly allocated adapter, cleared on failure.
* Return     : UDS_OK, UDS_E_INVALID or UDS_E_MEMORY.
* Notes      : Keep the TP module loaded throughout the adapter lifetime.
*********************************************************************************************************
*/
UDS_API uds_status_t UDS_CALL uds_tp_adapter_create(const struct uds_tp_api_t* api,uds_tp_adapter_t** adapter);
/* [I] Adapter; [O] generic transport table to place in UDS manager config. */

/*
*********************************************************************************************************
*                                      uds_tp_adapter_get_transport
* Description: Populate a generic UDS transport table for this adapter.
* Parameters : adapter : [I] Adapter context supplied during setup.
*              transport : [O] Generic table of callbacks and adapter context.
* Return     : UDS_OK or UDS_E_INVALID.
* Notes      : Copy the table into the UDS manager configuration before creation.
*********************************************************************************************************
*/
UDS_API uds_status_t UDS_CALL uds_tp_adapter_get_transport(uds_tp_adapter_t* adapter,struct uds_transport_t* transport);
/* [I] Adapter, UDS manager, TP manager. Must be called prior to either worker. */

/*
*********************************************************************************************************
*                                         uds_tp_adapter_attach
* Description: Associate one UDS manager with one TP manager before traffic begins.
* Parameters : adapter : [I/O] Adapter and its registered transport state.
*              uds : [I] UDS manager to associate with this adapter.
*              tp : [I] TP manager for the selected bus.
* Return     : UDS_OK or UDS_E_INVALID for a null or already attached object.
* Notes      : Configure TP for process-only dispatch if the UDS worker drives it.
*********************************************************************************************************
*/
UDS_API uds_status_t UDS_CALL uds_tp_adapter_attach(uds_tp_adapter_t* adapter,uds_manager_t* uds,can_iso_tp_manager_t* tp);
/* [I] Adapter, unique nonzero endpoint, TP link, TP_PHYSICAL/TP_FUNCTIONAL.
 * Bind every endpoint before any producers or worker start. */

/*
*********************************************************************************************************
*                                          uds_tp_adapter_bind
* Description: Reserve a route from a local UDS endpoint to a TP link and addressing lane.
* Parameters : adapter : [I/O] Adapter and its registered transport state.
*              endpoint : [I] Nonzero logical endpoint identifier, independent of CAN IDs.
*              link : [I] Opaque TP link selecting a logical channel.
*              addressing : [I] TP_PHYSICAL or TP_FUNCTIONAL.
* Return     : UDS_OK, UDS_E_INVALID for an unusable route or UDS_E_MEMORY when the registry is full.
* Notes      : Bind once per lane before starting callbacks. A functional route can serve multiple
*              clients.
*********************************************************************************************************
*/
UDS_API uds_status_t UDS_CALL uds_tp_adapter_bind(uds_tp_adapter_t* adapter,uint64_t endpoint,
    can_iso_tp_link_t* link,tp_addressing_type_t addressing);
/* [I] Adapter. Only after all callbacks/workers quiesce; refuses pending TX. */

/*
*********************************************************************************************************
*                                         uds_tp_adapter_destroy
* Description: Remove this adapter's routes and free its storage.
* Parameters : adapter : [I/O] Adapter and its registered transport state.
* Return     : UDS_OK, UDS_E_INVALID or UDS_E_BUSY for an outstanding transmission.
* Notes      : Stop all callers and callback producers before removing bindings.
*********************************************************************************************************
*/
UDS_API uds_status_t UDS_CALL uds_tp_adapter_destroy(uds_tp_adapter_t* adapter);
/* [I] Adapter as TP manager user_context. Nonblocking wake hook. */

/*
*********************************************************************************************************
*                                           uds_tp_wake_worker
* Description: Forward a TP wake signal to the associated UDS scheduler.
* Parameters : adapter : [I] Adapter context supplied during setup.
* Return     : None.
* Notes      : Pass the adapter as the TP manager user context.
*********************************************************************************************************
*/
UDS_API void TP_CALL uds_tp_wake_worker(void* adapter);
/* [I] TP callback arguments. Install into each link before its creation. */

/*
*********************************************************************************************************
*                                        uds_tp_N_USData_confirm
* Description: Route a TP TX completion to the matching UDS token.
* Parameters : link : [I] Opaque TP link selecting a logical channel.
*              addressing : [I] TP_PHYSICAL or TP_FUNCTIONAL.
*              payload : [I] Borrowed transmit payload, immutable through confirmation.
*              size : [I] Payload length in bytes.
*              result : [I] Final TP result, with N_OK indicating success.
* Return     : None.
* Notes      : Only the registered lane with a pending submission is retired.
*********************************************************************************************************
*/
UDS_API void TP_CALL uds_tp_N_USData_confirm(can_iso_tp_link_t* link,tp_addressing_type_t addressing,
    const uint8_t* payload,uint32_t size,tp_result_t result);

/*
*********************************************************************************************************
*                                       uds_tp_N_USData_indication
* Description: Forward a complete physical PDU or transport error to the UDS manager.
* Parameters : link : [I] Opaque TP link selecting a logical channel.
*              payload : [I] Borrowed incoming PDU bytes, potentially absent on transport error.
*              size : [I] Payload length in bytes.
*              result : [I] Final TP result, with N_OK indicating success.
* Return     : None.
* Notes      : The TP buffer is borrowed only for this callback.
*********************************************************************************************************
*/
UDS_API void TP_CALL uds_tp_N_USData_indication(can_iso_tp_link_t* link,const uint8_t* payload,uint32_t size,tp_result_t result);

/*
*********************************************************************************************************
*                                     uds_tp_N_USData_FF_indication
* Description: Report an accepted first frame on the physical receive lane.
* Parameters : link : [I] Opaque TP link selecting a logical channel.
*              size : [I] Total reassembled PDU length announced at reception start.
* Return     : None.
* Notes      : This is a length notification only. No payload bytes are available yet.
*********************************************************************************************************
*/
UDS_API void TP_CALL uds_tp_N_USData_FF_indication(can_iso_tp_link_t* link,uint32_t size);

#ifdef __cplusplus
}
#endif
#endif
