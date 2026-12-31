/*
*********************************************************************************************************
*                                                 main.c
* Description: Demonstrate the synchronous client API using a local callback.
*********************************************************************************************************
*/
#include "uds.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// manager routes the callback's replies to the UDS client.
struct demo_context { uds_manager_t* manager; };

/*
*********************************************************************************************************
*                                               demo_send
* Description: Confirm the request and return the corresponding example response.
* Parameters : context : [I] Example context containing the callback destination.
*              endpoint : [I] Nonzero logical endpoint identifier, independent of CAN IDs.
*              token : [I] Local token supplied with this transmission.
*              p : [I] Borrowed transmit payload, immutable through confirmation.
*              n : [I] Payload length in bytes.
* Return     : UDS_SEND_ACCEPTED.
* Notes      : This example uses no external CAN interface.
*********************************************************************************************************
*/
static uds_send_result_t UDS_CALL demo_send(void* context,uint64_t endpoint,uint64_t token,const uint8_t* p,uint32_t n)
{
    // Example context supplied as the transport callback argument.
    struct demo_context* ctx=context;
    // Positive session reply encoding 50 ms P2 and 5000 ms P2* server timing.
    static const uint8_t session[]={0x50,0x03,0x00,0x32,0x01,0xf4};
    // Positive reply to the clear-diagnostic-information request.
    static const uint8_t clear[]={0x54};
    uds_T_Data_confirm(ctx->manager,endpoint,token,0);
    if (n>=2 && p[0]==0x10) uds_T_Data_indication(ctx->manager,endpoint,session,sizeof(session),0);
    else if (n>=1 && p[0]==0x14) uds_T_Data_indication(ctx->manager,endpoint,clear,sizeof(clear),0);
    return UDS_SEND_ACCEPTED;
}

/*
*********************************************************************************************************
*                                                  run
* Description: Execute one synchronous example request and print its response.
* Parameters : client : [I/O] Client whose transaction or session state changes.
*              req : [I] Request bytes including the service identifier.
*              len : [I] Payload length in bytes.
*              echo : [I] Number of request parameter bytes to match after the SID.
* Return     : Zero for a positive response, one on failure.
* Notes      : None.
*********************************************************************************************************
*/
static int run(uds_client_t* client,const uint8_t* req,uint32_t len,uint32_t echo)
{
    // response holds the returned PDU. result describes its length and status.
    uint8_t response[64]; struct uds_result_t result;
    // Match the requested number of echo bytes and inherit the client timeout.
    struct uds_request_options_t opt={0,echo,0};
    // Synchronous call status checked before reading any output bytes.
    uds_status_t rc=uds_client_request(client,req,len,&opt,response,sizeof(response),&result);
    // Byte index used to print each request and response in hexadecimal.
    uint32_t i;
    if (rc!=UDS_OK) { fprintf(stderr,"%s\n",uds_get_error_string(rc)); return 1; }
    for (i=0;i<len;++i) printf("%02X ",req[i]);
    printf(" -> ");
    for (i=0;i<result.response_len;++i) printf("%02X ",response[i]);
    puts(""); return 0;
}

/*
*********************************************************************************************************
*                                                  main
* Description: Run two example requests with a native UDS worker.
* Parameters : None.
* Return     : Zero on success or a nonzero process status on failure.
* Notes      : None.
*********************************************************************************************************
*/
int main(void)
{
    // Local callback context kept alive until the worker has stopped.
    struct demo_context ctx={0};
    // Manager configuration with an in-process send callback.
    struct uds_manager_config_t mc;
    // Physical client configuration with server timing enabled.
    struct uds_client_config_t cc;
    // Manager-owned example client.
    uds_client_t* c;
    // Exercise session timing and a response without echo bytes.
    const uint8_t session[]={0x10,0x03},clear[]={0x14,0xff,0xff,0xff};
    // Exit status, set to success only when every example transaction completes.
    int rc=1;
    uds_manager_init_defaults(&mc);
    mc.transport.context=&ctx; mc.transport.T_Data_request=demo_send;
    if (uds_manager_create(&mc,&ctx.manager)!=0) return 1;
    uds_client_init_defaults(&cc); cc.physical_endpoint=1; cc.timing.timing_mode=UDS_TIMING_FROM_SERVER;
    if (uds_client_create(ctx.manager,&cc,&c)==0 && uds_manager_start(ctx.manager)==0)
        rc=run(c,session,sizeof(session),1) || run(c,clear,sizeof(clear),0);
    if (uds_manager_stop(ctx.manager)!=0 || uds_manager_destroy(ctx.manager)!=0) rc=1;
    return rc;
}
