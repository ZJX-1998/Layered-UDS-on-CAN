/*
*********************************************************************************************************
*                                             test_worker.c
* Description: Exercise concurrent clients and synchronous retrieval with a live scheduler.
*********************************************************************************************************
*/
/* Actual native worker, simultaneous clients, and repeated sync/async calls. */
// Request POSIX.1-2008 clock and synchronization declarations.
#define _POSIX_C_SOURCE 200809L
#include "uds.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
// Evaluate x once and terminate the test with the failing expression and source line if false.
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"FAIL %d: %s\n",__LINE__,#x); exit(1); } } while(0)
// m routes mock notifications. count records submissions made by the sole worker thread.
struct mock { uds_manager_t* m; uint32_t count; };

/*
*********************************************************************************************************
*                                                send_fn
* Description: Confirm a test request and echo the endpoint in the simulated response.
* Parameters : ctx : [I/O] Mock transport state including counters and captured tokens.
*              ep : [I] Nonzero logical endpoint identifier, independent of CAN IDs.
*              token : [I] Local token supplied with this transmission.
*              p : [I] Borrowed transmit payload, immutable through confirmation.
*              n : [I] Payload length in bytes.
* Return     : UDS_SEND_ACCEPTED.
* Notes      : None.
*********************************************************************************************************
*/
static uds_send_result_t UDS_CALL send_fn(void* ctx,uint64_t ep,uint64_t token,const uint8_t* p,uint32_t n)
{
    // m holds the mock state. reply echoes the requested parameter and originating endpoint.
    struct mock* m=ctx; uint8_t reply[3];
    ++m->count;
    reply[0]=(uint8_t)(p[0]+0x40); reply[1]=n>1?p[1]:0; reply[2]=(uint8_t)ep;
    uds_T_Data_confirm(m->m,ep,token,0);
    uds_T_Data_indication(m->m,ep,reply,sizeof(reply),0);
    return UDS_SEND_ACCEPTED;
}

/*
*********************************************************************************************************
*                                                  main
* Description: Run 100 rounds on 16 clients followed by a synchronous request.
* Parameters : None.
* Return     : Zero on success or a nonzero process status on failure.
* Notes      : None.
*********************************************************************************************************
*/
int main(void)
{
    // Shared simulation state inspected after joining the worker.
    struct mock f={0};
    // Native scheduler configuration for the mock transport.
    struct uds_manager_config_t mc;
    // Client template reused with a different physical endpoint on every iteration.
    struct uds_client_config_t cc;
    // Sixteen independent ECU clients serviced by one worker.
    uds_client_t* clients[16];
    // Require one echoed parameter byte in each positive response.
    struct uds_request_options_t options={0,1,0};
    // Final result metadata read after the corresponding wait succeeds.
    struct uds_result_t r;
    // request selects the simulated service. response includes the endpoint marker.
    uint8_t request[]={0x22,0x01}, response[3];
    // i indexes the clients. j counts completed submission and collection rounds.
    unsigned i,j;
    uds_manager_init_defaults(&mc); mc.transport.context=&f; mc.transport.T_Data_request=send_fn;
    CHECK(uds_manager_create(&mc,&f.m)==0);
    uds_client_init_defaults(&cc);
    for (i=0;i<16;++i) { cc.physical_endpoint=i+1; CHECK(uds_client_create(f.m,&cc,&clients[i])==0); }
    CHECK(uds_manager_start(f.m)==0);
    for (j=0;j<100;++j) {
        for (i=0;i<16;++i) CHECK(uds_client_request_async(clients[i],request,2,&options,NULL)==0);
        for (i=0;i<16;++i) {
            CHECK(uds_client_wait(clients[i],3000)==0);
            CHECK(uds_client_get_result(clients[i],response,sizeof(response),&r)==UDS_OK);
            CHECK(r.response_len==3 && response[0]==(uint8_t)(request[0]+0x40) &&
                  response[1]==request[1] && response[2]==i+1);
        }
    }
    CHECK(uds_client_request(clients[0],request,2,&options,response,sizeof(response),&r)==UDS_OK);
    CHECK(r.response_len==3 && response[0]==(uint8_t)(request[0]+0x40) &&
          response[1]==request[1] && response[2]==1);
    CHECK(uds_manager_stop(f.m)==0);
    CHECK(f.count==1601); CHECK(uds_manager_destroy(f.m)==0);
    puts("PASS native worker: 1601 transactions across 16 clients (100 rounds + sync)");
    return 0;
}
