/*
*********************************************************************************************************
*                                               uds_abi.c
* Description: Compile-time structure dimensions, field introspection and status text.
*********************************************************************************************************
*/
#include "uds.h"
#include <string.h>

/*
*********************************************************************************************************
*                                            uds_get_abi_info
* Description: Report the sizes and limits compiled into this UDS binary.
* Parameters : info : [O] Native version, capacity and object sizes.
*              size : [I] Destination capacity in bytes.
* Return     : UDS_OK, or UDS_E_INVALID for a null or undersized output.
* Notes      : Compare the ABI revision and pointer size before passing handles between modules.
*********************************************************************************************************
*/
uds_status_t UDS_CALL uds_get_abi_info(struct uds_abi_info_t* info,uint32_t size)
{
    // ABI values derived from the compiler that built this library.
    struct uds_abi_info_t v={
        UDS_ABI_VERSION,sizeof(void*),sizeof(struct uds_manager_config_t),
        sizeof(struct uds_transport_t),sizeof(struct uds_timing_t),sizeof(struct uds_client_config_t),
        sizeof(struct uds_request_options_t),sizeof(struct uds_result_t),sizeof(struct uds_client_status_t),
        UDS_MAX_CLIENTS,UDS_MAX_FUNCTIONAL
    };
    if (!info || size<sizeof(v)) return UDS_E_INVALID;
    *info=v; return UDS_OK;
}
#if defined(_MSC_VER)
// Obtain the native alignment of type T with the active compiler.
#define ALIGNOF(T) __alignof(T)
#else
// Obtain the native alignment of type T with the active compiler.
#define ALIGNOF(T) _Alignof(T)
#endif
// Write the size and alignment of structure T into the caller-provided layout.
#define LAYOUT(T) layout->size=sizeof(struct T); layout->alignment=ALIGNOF(struct T)
// Append field M of structure T. Local index i selects the next free offset and size entries.
#define MEMBER(T,M) do { uint32_t i=layout->count++; layout->offset[i]=offsetof(struct T,M); layout->member_size[i]=sizeof(((struct T*)0)->M); } while(0)
// Describe MEMBER_NAME within the structure currently selected by TYPE.
#define M(MEMBER_NAME) MEMBER(TYPE,MEMBER_NAME)
/*
*********************************************************************************************************
*                                           uds_get_abi_layout
* Description: Report native alignment, member offsets and widths for one public structure.
* Parameters : type : [I] Public structure selector from UDS_ABI_*.
*              layout : [O] Native layout and member dimensions.
*              size : [I] Destination capacity in bytes.
* Return     : UDS_OK, or UDS_E_INVALID for an unknown type or unusable destination.
* Notes      : Entries follow the declaration order in uds.h.
*********************************************************************************************************
*/
uds_status_t UDS_CALL uds_get_abi_layout(uint32_t type,struct uds_abi_layout_t* layout,uint32_t size)
{
    if (!layout || size<sizeof(*layout)) return UDS_E_INVALID;
    memset(layout,0,sizeof(*layout));
    switch(type) {
    case UDS_ABI_MANAGER_CONFIG:
// Select uds_manager_config_t for the member descriptions in this case.
#define TYPE uds_manager_config_t
        LAYOUT(TYPE); M(get_time_us); M(clock_context); M(transport); M(retry_interval_ms); break;
#undef TYPE
    case UDS_ABI_TRANSPORT:
// Select uds_transport_t for the member descriptions in this case.
#define TYPE uds_transport_t
        LAYOUT(TYPE); M(context); M(T_Data_request); M(T_Data_cancel); M(process); M(next_deadline_us); break;
#undef TYPE
    case UDS_ABI_TIMING:
// Select uds_timing_t for the member descriptions in this case.
#define TYPE uds_timing_t
        LAYOUT(TYPE); M(p2_client_ms); M(p2_star_client_ms); M(p6_client_ms); M(p6_star_client_ms);
        M(p3_client_phys_ms); M(p3_client_func_ms); M(s3_client_ms); M(s3_server_ms);
        M(delta_p2_ms); M(delta_p2_star_ms); M(delta_p6_ms); M(delta_p6_star_ms);
        M(tx_timeout_ms); M(request_timeout_ms); M(max_pending_count); M(timing_mode); M(response_mode); break;
#undef TYPE
    case UDS_ABI_CLIENT_CONFIG:
// Select uds_client_config_t for the member descriptions in this case.
#define TYPE uds_client_config_t
        LAYOUT(TYPE); M(timing); M(physical_endpoint); M(functional_endpoint); M(keep_alive_mode);
        M(max_request_size); M(max_response_size); break;
#undef TYPE
    case UDS_ABI_REQUEST_OPTIONS:
// Select uds_request_options_t for the member descriptions in this case.
#define TYPE uds_request_options_t
        LAYOUT(TYPE); M(flags); M(echo_len); M(timeout_ms); break;
#undef TYPE
    case UDS_ABI_RESULT:
// Select uds_result_t for the member descriptions in this case.
#define TYPE uds_result_t
        LAYOUT(TYPE); M(status); M(transport_status); M(response_len); M(pending_count); M(nrc);
        M(reserved); M(transaction_id); M(elapsed_us); break;
#undef TYPE
    case UDS_ABI_CLIENT_STATUS:
// Select uds_client_status_t for the member descriptions in this case.
#define TYPE uds_client_status_t
        LAYOUT(TYPE); M(session); M(server_p2_ms); M(server_p2_star_ms); M(active); M(desynchronized);
        M(pending_count); M(keep_alive_sent); M(keep_alive_failed); M(unexpected_responses); M(result_ready); break;
#undef TYPE
    default: return UDS_E_INVALID;
    }
    return UDS_OK;
}
#undef M
#undef MEMBER
#undef LAYOUT

/*
*********************************************************************************************************
*                                          uds_get_error_string
* Description: Translate the signed UDS API status into a short English diagnostic string.
* Parameters : status : [I] Signed UDS status code.
* Return     : Borrowed static string valid while this module is loaded.
* Notes      : Inspect result.nrc separately for the ECU rejection reason.
*********************************************************************************************************
*/
const char* UDS_CALL uds_get_error_string(uds_status_t status)
{
    switch(status) {
    case UDS_OK: return "Success";
    case UDS_NO_POSITIVE_RESPONSE: return "No positive response requested; ECU execution unconfirmed";
    case UDS_NEGATIVE_RESPONSE: return "ECU negative response";
    case UDS_PENDING: return "Pending";
    case UDS_E_INVALID: return "Invalid argument";
    case UDS_E_BUSY: return "Busy";
    case UDS_E_MEMORY: return "Memory allocation failed";
    case UDS_E_STATE: return "Invalid lifecycle state";
    case UDS_E_TRANSPORT: return "Transport error";
    case UDS_E_TX_TIMEOUT: return "TX timeout";
    case UDS_E_P2: return "P2_Client expired";
    case UDS_E_P2_STAR: return "P2*_Client expired";
    case UDS_E_P6: return "P6_Client expired";
    case UDS_E_P6_STAR: return "P6*_Client expired";
    case UDS_E_TOTAL_TIMEOUT: return "Whole transaction timeout";
    case UDS_E_PENDING_LIMIT: return "ResponsePending limit exceeded";
    case UDS_E_CANCELLED: return "Cancelled";
    case UDS_E_BUFFER: return "Response buffer too small";
    case UDS_E_DESYNC: return "Connection requires explicit resynchronization";
    case UDS_E_PROTOCOL: return "Malformed matching UDS response";
    case UDS_E_STOPPED: return "Manager stopped or faulted";
    case UDS_E_WAIT_TIMEOUT: return "Caller wait timed out";
    default: return "Unknown UDS status";
    }
}
