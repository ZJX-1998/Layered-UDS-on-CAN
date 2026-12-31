/*
*********************************************************************************************************
*                                        ISO-TP V9.1 Transport Adapter
* Description : Resolve opaque TP links to UDS endpoints. The public TP ABI does not carry a
*               callback context, so a bounded, synchronized registry routes native callbacks.
*********************************************************************************************************
*/
#include "uds_tp_adapter.h"
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
// Process-local lock serializing changes to callback routes and pending tokens.
static SRWLOCK registry_lock=SRWLOCK_INIT;

/*
*********************************************************************************************************
*                                             lock_registry
* Description: Acquire exclusive access to the process-local TP callback routing table.
* Parameters : None.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void lock_registry(void) { AcquireSRWLockExclusive(&registry_lock); }

/*
*********************************************************************************************************
*                                            unlock_registry
* Description: Release exclusive access to the TP callback routing table.
* Parameters : None.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void unlock_registry(void) { ReleaseSRWLockExclusive(&registry_lock); }
#else
#include <pthread.h>
// Process-local lock serializing changes to callback routes and pending tokens.
static pthread_mutex_t registry_lock=PTHREAD_MUTEX_INITIALIZER;

/*
*********************************************************************************************************
*                                             lock_registry
* Description: Acquire exclusive access to the process-local TP callback routing table.
* Parameters : None.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void lock_registry(void) { pthread_mutex_lock(&registry_lock); }

/*
*********************************************************************************************************
*                                            unlock_registry
* Description: Release exclusive access to the TP callback routing table.
* Parameters : None.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void unlock_registry(void) { pthread_mutex_unlock(&registry_lock); }
#endif

// Borrowed TP entry points and the two managers joined at application startup.
struct uds_tp_adapter_t {
    struct uds_tp_api_t api;               // Borrowed native function addresses.
    uds_manager_t* uds;                     // Associated UDS manager.
    can_iso_tp_manager_t* tp;               // Associated TP manager.
};
// One endpoint-to-link mapping with a single outstanding transmission per addressing lane.
struct binding {
    uds_tp_adapter_t* owner;                // Adapter owning the entry.
    can_iso_tp_link_t* link;                 // Opaque TP link.
    uint64_t endpoint,token;                // Local endpoint and active token.
    tp_addressing_type_t addressing;         // Physical/functional lane.
    uint8_t pending;                        // Accepted request awaiting confirmation.
};
static struct binding bindings[UDS_TP_MAX_BINDINGS]; // Static registry; lifecycle externally serialized.

/*
*********************************************************************************************************
*                                              by_endpoint
* Description: Find the route belonging to the adapter and UDS endpoint.
* Parameters : a : [I] Adapter context supplied during setup.
*              endpoint : [I] Nonzero logical endpoint identifier, independent of CAN IDs.
* Return     : Registry entry or NULL.
* Notes      : Call while holding the registry lock.
*********************************************************************************************************
*/
static struct binding* by_endpoint(uds_tp_adapter_t* a,uint64_t endpoint)
{
    // Index into the fixed-capacity registry shared by all adapters.
    uint32_t i;
    for (i=0;i<UDS_TP_MAX_BINDINGS;++i)
        if (bindings[i].owner==a && bindings[i].endpoint==endpoint) return &bindings[i];
    return NULL;
}

/*
*********************************************************************************************************
*                                                by_link
* Description: Resolve a native callback using the opaque TP link and lane.
* Parameters : link : [I] Opaque TP link selecting a logical channel.
*              addressing : [I] TP_PHYSICAL or TP_FUNCTIONAL.
* Return     : Registry entry or NULL.
* Notes      : Call while holding the registry lock.
*********************************************************************************************************
*/
static struct binding* by_link(can_iso_tp_link_t* link,tp_addressing_type_t addressing)
{
    // Index into the fixed-capacity registry shared by all adapters.
    uint32_t i;
    for (i=0;i<UDS_TP_MAX_BINDINGS;++i)
        if (bindings[i].owner && bindings[i].link==link && bindings[i].addressing==addressing) return &bindings[i];
    return NULL;
}

/*
*********************************************************************************************************
*                                                 submit
* Description: Reserve the route token and invoke TP outside the registry lock.
* Parameters : context : [I/O] Adapter and its registered transport state.
*              endpoint : [I] Nonzero logical endpoint identifier, independent of CAN IDs.
*              token : [I] Local token supplied with this transmission.
*              payload : [I] Borrowed transmit payload, immutable through confirmation.
*              size : [I] Payload length in bytes.
* Return     : UDS_SEND_ACCEPTED, UDS_SEND_BUSY or UDS_SEND_ERROR.
* Notes      : A rejected TP submission creates no callback obligation.
*********************************************************************************************************
*/
static uds_send_result_t UDS_CALL submit(void* context,uint64_t endpoint,uint64_t token,const uint8_t* payload,uint32_t size)
{
    // Adapter recovered from the transport or TP wake context.
    uds_tp_adapter_t* a=context;
    // Binding selected by the local endpoint while the registry is locked.
    struct binding* b;
    // Opaque link saved before invoking TP outside the registry lock.
    can_iso_tp_link_t* link;
    // Addressing lane belonging to the selected binding.
    tp_addressing_type_t addressing;
    // TP admission status mapped to the generic transport result.
    tp_status_t rc;
    lock_registry();
    b=by_endpoint(a,endpoint);
    if (!b || !a->tp || !a->uds) { unlock_registry(); return UDS_SEND_ERROR; }
    if (b->pending) { unlock_registry(); return UDS_SEND_BUSY; }
    b->pending=1; b->token=token; link=b->link; addressing=b->addressing;
    unlock_registry();
    rc=a->api.request(link,addressing,payload,size);
    if (rc==TP_STATUS_OK) return UDS_SEND_ACCEPTED;
    lock_registry();
    if (b->pending && b->token==token) b->pending=0;
    unlock_registry();
    return rc==TP_STATUS_BUSY || rc==TP_STATUS_QUEUE_FULL?UDS_SEND_BUSY:UDS_SEND_ERROR;
}

/*
*********************************************************************************************************
*                                                 cancel
* Description: Request a matching TX abort and abort physical reception when applicable.
* Parameters : context : [I/O] Adapter and its registered transport state.
*              endpoint : [I] Nonzero logical endpoint identifier, independent of CAN IDs.
*              token : [I] Local token supplied with this transmission.
* Return     : None.
* Notes      : Aborting cannot retract a frame already on the bus.
*********************************************************************************************************
*/
static void UDS_CALL cancel(void* context,uint64_t endpoint,uint64_t token)
{
    // Adapter recovered from the transport or TP wake context.
    uds_tp_adapter_t* a=context;
    // Binding selected by the local endpoint while the registry is locked.
    struct binding* b;
    // Opaque link saved before invoking TP outside the registry lock.
    can_iso_tp_link_t* link;
    // Addressing lane belonging to the selected binding.
    tp_addressing_type_t addressing;
    // True only for the still-outstanding TX with the requested token.
    int pending;
    lock_registry();
    b=by_endpoint(a,endpoint);
    if (!b) { unlock_registry(); return; }
    link=b->link; addressing=b->addressing; pending=b->pending && b->token==token;
    unlock_registry();
    if (pending) (void)a->api.abort_tx(link,addressing);
    if (addressing==TP_PHYSICAL) (void)a->api.abort_rx(link);
}

/*
*********************************************************************************************************
*                                                process
* Description: Delegate one scheduling pass to the attached TP manager.
* Parameters : context : [I/O] Adapter and its registered transport state.
* Return     : Zero for OK or BUSY, otherwise the TP error code.
* Notes      : None.
*********************************************************************************************************
*/
static int32_t UDS_CALL process(void* context)
{
    // Adapter recovered from the transport or TP wake context.
    uds_tp_adapter_t* a=context;
    // Return code of the TP processing pass.
    tp_status_t rc;
    if (!a->tp) return TP_STATUS_NOT_INITIALIZED;
    rc=a->api.process(a->tp);
    return rc==TP_STATUS_OK || rc==TP_STATUS_BUSY?0:(int32_t)rc;
}

/*
*********************************************************************************************************
*                                                deadline
* Description: Read the attached TP manager's absolute deadline.
* Parameters : context : [I] Adapter context supplied during setup.
* Return     : Microseconds or UDS_NO_DEADLINE if unavailable.
* Notes      : None.
*********************************************************************************************************
*/
static uint64_t UDS_CALL deadline(void* context)
{
    // Adapter recovered from the transport or TP wake context.
    uds_tp_adapter_t* a=context;
    // Absolute TP wake time in microseconds, initially unbounded.
    uint64_t d=UDS_NO_DEADLINE;
    if (a->tp && a->api.next_deadline(a->tp,&d)!=TP_STATUS_OK) return UDS_NO_DEADLINE;
    return d;
}

/*
*********************************************************************************************************
*                                         uds_tp_adapter_create
* Description: Check the supplied TP V9.1 ABI and copy its native function addresses.
* Parameters : api : [I] Addresses of the required ISO-TP entry points.
*              out : [O] Newly allocated adapter, cleared on failure.
* Return     : UDS_OK, UDS_E_INVALID or UDS_E_MEMORY.
* Notes      : Keep the TP module loaded throughout the adapter lifetime.
*********************************************************************************************************
*/
uds_status_t UDS_CALL uds_tp_adapter_create(const struct uds_tp_api_t* api,uds_tp_adapter_t** out)
{
    // Runtime ABI dimensions obtained from the supplied TP module.
    struct tp_abi_info_t info;
    // New adapter allocated after all required functions and ABI checks pass.
    uds_tp_adapter_t* a;
    if (!out) return UDS_E_INVALID;
    *out=NULL;
    if (!api || !api->get_abi_info || !api->request || !api->abort_tx || !api->abort_rx ||
        !api->process || !api->next_deadline) return UDS_E_INVALID;
    if (api->get_abi_info(&info,sizeof(info))!=TP_STATUS_OK || info.abi_version!=TP_ABI_VERSION ||
        info.version_major!=9 || info.version_minor!=1 || info.pointer_size!=sizeof(void*) ||
        info.channel_config_size!=sizeof(struct can_iso_tp_init_t) ||
        info.manager_config_size!=sizeof(struct can_iso_tp_manager_init_t) ||
        info.can_frame_size!=sizeof(struct tp_can_frame_t)) return UDS_E_INVALID;
    a=calloc(1,sizeof(*a));
    if (!a) return UDS_E_MEMORY;
    a->api=*api; *out=a; return UDS_OK;
}

/*
*********************************************************************************************************
*                                      uds_tp_adapter_get_transport
* Description: Populate a generic UDS transport table for this adapter.
* Parameters : a : [I] Adapter context supplied during setup.
*              t : [O] Generic table of callbacks and adapter context.
* Return     : UDS_OK or UDS_E_INVALID.
* Notes      : Copy the table into the UDS manager configuration before creation.
*********************************************************************************************************
*/
uds_status_t UDS_CALL uds_tp_adapter_get_transport(uds_tp_adapter_t* a,struct uds_transport_t* t)
{
    if (!a || !t) return UDS_E_INVALID;
    t->context=a; t->T_Data_request=submit; t->T_Data_cancel=cancel; t->process=process; t->next_deadline_us=deadline;
    return UDS_OK;
}

/*
*********************************************************************************************************
*                                         uds_tp_adapter_attach
* Description: Associate one UDS manager with one TP manager before traffic begins.
* Parameters : a : [I/O] Adapter and its registered transport state.
*              u : [I] UDS manager to associate with this adapter.
*              t : [I] TP manager for the selected bus.
* Return     : UDS_OK or UDS_E_INVALID for a null or already attached object.
* Notes      : Configure TP for process-only dispatch if the UDS worker drives it.
*********************************************************************************************************
*/
uds_status_t UDS_CALL uds_tp_adapter_attach(uds_tp_adapter_t* a,uds_manager_t* u,can_iso_tp_manager_t* t)
{
    if (!a || !u || !t || a->uds || a->tp) return UDS_E_INVALID;
    a->uds=u; a->tp=t; return UDS_OK;
}

/*
*********************************************************************************************************
*                                          uds_tp_adapter_bind
* Description: Reserve a route from a local UDS endpoint to a TP link and addressing lane.
* Parameters : a : [I/O] Adapter and its registered transport state.
*              endpoint : [I] Nonzero logical endpoint identifier, independent of CAN IDs.
*              link : [I] Opaque TP link selecting a logical channel.
*              addressing : [I] TP_PHYSICAL or TP_FUNCTIONAL.
* Return     : UDS_OK, UDS_E_INVALID for an unusable route or UDS_E_MEMORY when the registry is full.
* Notes      : Bind once per lane before starting callbacks. A functional route can serve multiple
*              clients.
*********************************************************************************************************
*/
uds_status_t UDS_CALL uds_tp_adapter_bind(uds_tp_adapter_t* a,uint64_t endpoint,can_iso_tp_link_t* link,tp_addressing_type_t addressing)
{
    // Index into the fixed-capacity registry shared by all adapters.
    uint32_t i;
    if (!a || !a->uds || !a->tp || !endpoint || !link || addressing>TP_FUNCTIONAL) return UDS_E_INVALID;
    lock_registry();
    if (by_endpoint(a,endpoint) || by_link(link,addressing)) { unlock_registry(); return UDS_E_INVALID; }
    for (i=0;i<UDS_TP_MAX_BINDINGS;++i) if (!bindings[i].owner) {
        // Free route slot being assigned to this link and lane.
        struct binding* b=&bindings[i];
        b->owner=a; b->link=link; b->endpoint=endpoint; b->addressing=addressing;
        unlock_registry(); return UDS_OK;
    }
    unlock_registry(); return UDS_E_MEMORY;
}

/*
*********************************************************************************************************
*                                         uds_tp_adapter_destroy
* Description: Remove this adapter's routes and free its storage.
* Parameters : a : [I/O] Adapter and its registered transport state.
* Return     : UDS_OK, UDS_E_INVALID or UDS_E_BUSY for an outstanding transmission.
* Notes      : Stop all callers and callback producers before removing bindings.
*********************************************************************************************************
*/
uds_status_t UDS_CALL uds_tp_adapter_destroy(uds_tp_adapter_t* a)
{
    // Index into the fixed-capacity registry shared by all adapters.
    uint32_t i;
    if (!a) return UDS_E_INVALID;
    lock_registry();
    for (i=0;i<UDS_TP_MAX_BINDINGS;++i)
        if (bindings[i].owner==a && bindings[i].pending) { unlock_registry(); return UDS_E_BUSY; }
    for (i=0;i<UDS_TP_MAX_BINDINGS;++i)
        if (bindings[i].owner==a) memset(&bindings[i],0,sizeof(bindings[i]));
    unlock_registry(); free(a); return UDS_OK;
}

/*
*********************************************************************************************************
*                                           uds_tp_wake_worker
* Description: Forward a TP wake signal to the associated UDS scheduler.
* Parameters : context : [I] Adapter context supplied during setup.
* Return     : None.
* Notes      : Pass the adapter as the TP manager user context.
*********************************************************************************************************
*/
void TP_CALL uds_tp_wake_worker(void* context)
{
    // Adapter recovered from the transport or TP wake context.
    uds_tp_adapter_t* a=context;
    if (a && a->uds) uds_manager_wake(a->uds);
}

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
void TP_CALL uds_tp_N_USData_confirm(can_iso_tp_link_t* link,tp_addressing_type_t addressing,
    const uint8_t* payload,uint32_t size,tp_result_t result)
{
    // Binding selected by link and addressing type for TX completion.
    struct binding* b;
    (void)payload; (void)size;
    lock_registry();
    b=by_link(link,addressing);
    if (b && b->pending) {
        b->pending=0;
        uds_T_Data_confirm(b->owner->uds,b->endpoint,b->token,(int32_t)result);
    }
    unlock_registry();
}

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
void TP_CALL uds_tp_N_USData_indication(can_iso_tp_link_t* link,const uint8_t* payload,uint32_t size,tp_result_t result)
{
    // Physical receive binding associated with this TP link.
    struct binding* b;
    lock_registry(); b=by_link(link,TP_PHYSICAL);
    if (b) uds_T_Data_indication(b->owner->uds,b->endpoint,payload,size,(int32_t)result);
    unlock_registry();
}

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
void TP_CALL uds_tp_N_USData_FF_indication(can_iso_tp_link_t* link,uint32_t size)
{
    // Physical receive binding associated with this TP link.
    struct binding* b;
    lock_registry(); b=by_link(link,TP_PHYSICAL);
    if (b) uds_T_DataSOM_indication(b->owner->uds,b->endpoint,size);
    unlock_registry();
}
