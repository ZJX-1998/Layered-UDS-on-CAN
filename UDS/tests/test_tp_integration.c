/*
*********************************************************************************************************
*                                         test_tp_integration.c
* Description: Drive independent V9.1 transport instances on a simulated CAN bus.
*********************************************************************************************************
*/
/* Real V9.1 TP sources with a deterministic virtual CAN bus; no vendor driver. */
#include "uds_tp_adapter.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Evaluate x once and terminate the test with the failing expression and source line if false.
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"FAIL %d: %s\n",__LINE__,#x); exit(1); } } while(0)
// Reserve this many reassembly bytes for each simulated TP link.
#define CAP 8192u
// One end of a virtual CAN bus, with caller-owned V9.1 transport storage.
struct side {
    // TP manager for the local side of the bus.
    can_iso_tp_manager_t* manager;
    // Destination manager receiving forwarded physical CAN frames.
    can_iso_tp_manager_t* peer;
    // Physical links at indices 0 and 1, plus the tester functional link at index 2.
    can_iso_tp_link_t* links[3];
    // Backing allocation for the opaque TP manager.
    void* store;
    // Per-link storage allocated with the TP library's reported dimensions.
    void* ls[3];
    // Physical state allocations, absent on the functional-only link.
    void* ps[3];
    // Independent per-link receive storage for reassembling segmented PDUs.
    uint8_t rx[3][CAP];
};
// tester owns the UDS side. ecu serves two virtual physical diagnostic connections.
static struct side tester,ecu;
// Response buffers retained until TP confirms all outgoing frames.
static uint8_t reply[2][6000];
// Shared monotonic clock advanced by the simulation in microseconds.
static uint64_t now_us=1000;
// Number of correctly framed 3E 80 broadcasts observed on the virtual bus.
static uint32_t functional_count;
static uint32_t manual_count; // Count explicit 10 83 frames separately from TesterPresent.
// Per-ECU request counters used to detect duplicate delivery.
static uint32_t server_requests[2];

/*
*********************************************************************************************************
*                                                clock_fn
* Description: Read the shared virtual bus clock.
* Parameters : ctx : [I] Caller-owned context passed through to the callback.
* Return     : Monotonic microseconds.
* Notes      : The virtual CAN test ignores the context.
*********************************************************************************************************
*/
static uint64_t TP_CALL clock_fn(void* ctx) { (void)ctx; return now_us; }

/*
*********************************************************************************************************
*                                               send_frame
* Description: Route a virtual CAN frame or count a functional keep-alive and confirm its token.
* Parameters : link : [I] Opaque TP link selecting a logical channel.
*              f : [I] Borrowed CAN frame submitted by the local TP instance.
*              token : [I] Local token supplied with this transmission.
*              deadline : [I] Absolute submission deadline in microseconds.
* Return     : TP_DL_OK or TP_DL_EXPIRED.
* Notes      : Only the virtual data link is simulated. Both ends use the V9.1 transport implementation.
*********************************************************************************************************
*/
static tp_dl_result_t TP_CALL send_frame(can_iso_tp_link_t* link,const struct tp_can_frame_t* f,uint64_t token,uint64_t deadline)
{
    // Originating side from the link context, used to select the destination manager.
    struct side* s=can_iso_tp_get_user_context(link);
    if (now_us>deadline) return TP_DL_EXPIRED;
    if (f->id.id==0x7dfu) {
        CHECK(f->data[0]==2);
        if (f->data[1]==0x10 && f->data[2]==0x83) ++manual_count;
        else { CHECK(f->data[1]==0x3e && f->data[2]==0x80); ++functional_count; }
    } else CHECK(can_iso_tp_manager_L_Data_indication(s->peer,f)==TP_STATUS_OK);
    CHECK(can_iso_tp_L_Data_confirm(link,f,0,token)==TP_STATUS_OK);
    return TP_DL_OK;
}

/*
*********************************************************************************************************
*                                              peer_confirm
* Description: Assert that the virtual ECU completed its outgoing response.
* Parameters : link : [I] Opaque TP link selecting a logical channel.
*              a : [I] TP_PHYSICAL or TP_FUNCTIONAL.
*              p : [I] Borrowed transmit payload, immutable through confirmation.
*              n : [I] Payload length in bytes.
*              r : [I] Final TP result, with N_OK indicating success.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void TP_CALL peer_confirm(can_iso_tp_link_t* link,tp_addressing_type_t a,const uint8_t* p,uint32_t n,tp_result_t r)
{
    (void)link;(void)a;(void)p;(void)n; CHECK(r==N_OK);
}

// Vary payload bytes across frames so reordering and duplicate frames are observable.
static uint8_t payload_pattern(uint32_t offset,uint32_t salt)
{
    return (uint8_t)(offset*37u+(offset>>8)+salt);
}

/*
*********************************************************************************************************
*                                            peer_indication
* Description: Validate the received request and enqueue the corresponding simulated ECU response.
* Parameters : link : [I] Opaque TP link selecting a logical channel.
*              p : [I] Borrowed incoming PDU bytes, potentially absent on transport error.
*              n : [I] Payload length in bytes.
*              r : [I] Final TP result, with N_OK indicating success.
* Return     : None.
* Notes      : The test keeps each reply buffer alive across TP segmentation.
*********************************************************************************************************
*/
static void TP_CALL peer_indication(can_iso_tp_link_t* link,const uint8_t* p,uint32_t n,tp_result_t r)
{
    // ECU index returned by TP, also selecting its persistent response buffer.
    unsigned i=can_iso_tp_get_channel_id(link);
    CHECK(r==N_OK && i<2 && n>=2);
    if (p[0]==0x36) {
        uint32_t j;
        CHECK(i==0 && n==5000 && p[1]==0x01);
        for(j=2;j<n;++j) CHECK(p[j]==payload_pattern(j,0xA5u));
        reply[i][0]=0x76; reply[i][1]=p[1];
        for(j=2;j<sizeof(reply[i]);++j) reply[i][j]=payload_pattern(j,0x5Au);
        CHECK(can_iso_tp_N_USData_request(link,TP_PHYSICAL,reply[i],sizeof(reply[i]))==TP_STATUS_OK);
    } else {
        CHECK(i==1 && n==2 && p[0]==0x22 && p[1]==0x01);
        reply[i][0]=(uint8_t)(p[0]+0x40); reply[i][1]=p[1];
        CHECK(can_iso_tp_N_USData_request(link,TP_PHYSICAL,reply[i],2)==TP_STATUS_OK);
    }
    ++server_requests[i];
}

/*
*********************************************************************************************************
*                                              create_side
* Description: Allocate one virtual bus endpoint and register its physical and optional functional links.
* Parameters : s : [I/O] Virtual bus endpoint and its backing storage.
*              abi : [I] Dimensions and alignments reported by the tested TP library.
*              adapter : [I] Adapter context supplied during setup.
*              client : [I] Nonzero for tester callbacks, zero for the virtual ECU.
* Return     : None.
* Notes      : The tester uses the UDS adapter. The ECU uses local test callbacks.
*********************************************************************************************************
*/
static void create_side(struct side* s,const struct tp_abi_info_t* abi,uds_tp_adapter_t* adapter,int client)
{
    // TP callback table and scheduler settings for one bus endpoint.
    struct can_iso_tp_manager_init_t mc;
    // Logical link index, including the tester-only functional route.
    uint32_t i;
    memset(&mc,0,sizeof(mc));
    mc.get_time_us=clock_fn; mc.L_Data_request=send_frame;
    mc.scheduler.dispatch_mode=TP_DISPATCH_PROCESS_ONLY;
    if (client) { mc.user_context=adapter; mc.wake_worker=uds_tp_wake_worker; }
    s->store=calloc(1,abi->manager_size);
    CHECK(s->store!=NULL);
    CHECK(can_iso_tp_manager_create_in_storage(s->store,abi->manager_size,&mc,&s->manager)==TP_STATUS_OK);
    for (i=0;i<(client?3u:2u);++i) {
        // TP settings for the current link, including block size and STmin.
        struct can_iso_tp_init_t c;
        can_iso_tp_init_defaults(&c); c.user_context=s;
        c.address.physical_tx_id.id=(client?0x700u:0x708u)+i;
        c.address.physical_rx_id.id=(client?0x708u:0x700u)+i;
        c.address.functional_tx_id.id=0x7dfu;
        c.rx_buffer=s->rx[i]; c.rx_buffer_capacity=CAP;
        c.flow_control.fc_bs=(uint8_t)(i?8:4);
        c.flow_control.stmin_code=1;
        c.callbacks.N_USData_confirm=client?uds_tp_N_USData_confirm:peer_confirm;
        c.callbacks.N_USData_indication=client?uds_tp_N_USData_indication:peer_indication;
        c.callbacks.N_USData_FF_indication=client?uds_tp_N_USData_FF_indication:NULL;
        if (i==2) {
            c.address.channel_mode=TP_CHANNEL_FUNCTIONAL_ONLY; c.rx_buffer=NULL; c.rx_buffer_capacity=0;
            c.callbacks.N_USData_indication=NULL; c.callbacks.N_USData_FF_indication=NULL;
        }
        s->ls[i]=calloc(1,abi->link_size);
        s->ps[i]=(i==2)?NULL:calloc(1,abi->physical_size);
        CHECK(s->ls[i] && (s->ps[i] || i==2));
        CHECK(can_iso_tp_manager_add_channel_in_storage(s->manager,(uint16_t)i,s->ls[i],abi->link_size,
            s->ps[i],i==2?0:abi->physical_size,&c,&s->links[i])==TP_STATUS_OK);
    }
}

/*
*********************************************************************************************************
*                                               stop_side
* Description: Stop the simulated TP endpoint, verify quiescence and release its storage.
* Parameters : s : [I/O] Virtual bus endpoint and its backing storage.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void stop_side(struct side* s)
{
    // state reports TP stop progress. i bounds the drain loop and visits storage slots.
    tp_manager_state_t state; uint32_t i;
    CHECK(can_iso_tp_manager_request_stop(s->manager,TP_STOP_IMMEDIATE,100)==TP_STATUS_OK);
    for (i=0;i<1000;++i) {
        (void)can_iso_tp_manager_process(s->manager);
        CHECK(can_iso_tp_manager_get_state(s->manager,&state)==TP_STATUS_OK);
        if (state==TP_MANAGER_STOPPED) break;
        now_us+=1000;
    }
    CHECK(state==TP_MANAGER_STOPPED);
    CHECK(can_iso_tp_manager_dl_quiesced(s->manager)==TP_STATUS_OK);
    CHECK(can_iso_tp_manager_destroy(s->manager)==TP_STATUS_OK);
    for (i=0;i<3;++i) { free(s->ls[i]); free(s->ps[i]); }
    free(s->store);
}

/*
*********************************************************************************************************
*                                                  main
* Description: Exchange a 5000-byte request and 6000-byte response while a second ECU and 3E 80 share the
*              bus.
* Parameters : None.
* Return     : Zero on success or a nonzero process status on failure.
* Notes      : None.
*********************************************************************************************************
*/
int main(void)
{
    // Dimensions reported by the actual V9.1 transport library under test.
    struct tp_abi_info_t abi;
    // TP functions passed by address to the UDS adapter.
    struct uds_tp_api_t api={can_iso_tp_get_abi_info,can_iso_tp_N_USData_request,
        can_iso_tp_abort_tx,can_iso_tp_abort_rx,can_iso_tp_manager_process,can_iso_tp_manager_get_next_deadline_us};
    // Bridge between the tester manager and its TP links.
    uds_tp_adapter_t* adapter;
    // UDS manager scheduled by the test's virtual clock.
    uds_manager_t* m;
    // a carries the segmented transaction. b carries the concurrent short request.
    uds_client_t *a,*b;
    // Manual scheduler configuration sharing the transport clock.
    struct uds_manager_config_t mc;
    // Configuration template with independent physical routes and a shared functional route.
    struct uds_client_config_t cc;
    // Match the first response parameter against the request.
    struct uds_request_options_t opt={0,1,0};
    // ar and br hold final metadata for the long and short transactions, respectively.
    struct uds_result_t ar,br;
    // req carries 5000 bytes. resp receives up to 6000 bytes. short_req exercises the second ECU.
    uint8_t req[5000],resp[6000],short_req[]={0x22,0x01};
    // i bounds simulated time. a_done and b_done prevent collecting either response twice.
    unsigned i; int a_done=0,b_done=0;
    CHECK(can_iso_tp_get_abi_info(&abi,sizeof(abi))==TP_STATUS_OK);
    CHECK(uds_tp_adapter_create(&api,&adapter)==UDS_OK);
    create_side(&tester,&abi,adapter,1); create_side(&ecu,&abi,NULL,0);
    tester.peer=ecu.manager; ecu.peer=tester.manager;
    uds_manager_init_defaults(&mc); mc.get_time_us=clock_fn;
    CHECK(uds_tp_adapter_get_transport(adapter,&mc.transport)==0);
    CHECK(uds_manager_create(&mc,&m)==0); CHECK(uds_tp_adapter_attach(adapter,m,tester.manager)==0);
    CHECK(uds_tp_adapter_bind(adapter,1,tester.links[0],TP_PHYSICAL)==0);
    CHECK(uds_tp_adapter_bind(adapter,2,tester.links[1],TP_PHYSICAL)==0);
    CHECK(uds_tp_adapter_bind(adapter,3,tester.links[2],TP_FUNCTIONAL)==0);
    uds_client_init_defaults(&cc); cc.physical_endpoint=1; cc.functional_endpoint=3;
    cc.keep_alive_mode=UDS_KEEP_ALIVE_FUNCTIONAL_CONCURRENT;
    cc.timing.s3_client_ms=200; cc.timing.p2_client_ms=100; cc.timing.request_timeout_ms=20000;
    CHECK(uds_client_create(m,&cc,&a)==0);
    cc.physical_endpoint=2; cc.timing.p2_client_ms=120; CHECK(uds_client_create(m,&cc,&b)==0);
    // Exercise a real functional TP SingleFrame before enabling shared keep-alive.
    {
        uint8_t silent[]={0x10,0x83};
        struct uds_request_options_t options={UDS_REQUEST_FUNCTIONAL|UDS_REQUEST_SUPPRESS_POSITIVE|
            UDS_REQUEST_MASK_SUBFUNCTION,1,0};
        int rc=UDS_PENDING;
        CHECK(!uds_client_request_async(a,silent,sizeof(silent),&options,NULL));
        CHECK(uds_client_request_async(b,silent,sizeof(silent),&options,NULL)==UDS_E_BUSY);
        for (i=0;i<300 && rc==UDS_PENDING;i++) {
            CHECK(!uds_manager_process(m));
            rc=uds_client_get_result(a,resp,sizeof(resp),&ar);
            now_us+=1000;
        }
        CHECK(rc==UDS_NO_POSITIVE_RESPONSE && manual_count==1 && functional_count==0);
    }
    CHECK(uds_client_set_session(a,2)==0 && uds_client_set_session(b,3)==0);
    req[0]=0x36; req[1]=0x01;
    for (i=2;i<sizeof(req);++i) req[i]=payload_pattern(i,0xA5u);
    CHECK(uds_client_request_async(a,req,sizeof(req),&opt,NULL)==0);
    CHECK(uds_client_request_async(b,short_req,sizeof(short_req),&opt,NULL)==0);
    for (i=0;i<20000 && (!a_done || !b_done);++i) {
        // Collection status tested independently for each outstanding client.
        uds_status_t rc;
        CHECK(uds_manager_process(m)==0); CHECK(can_iso_tp_manager_process(ecu.manager)==TP_STATUS_OK);
        if (!a_done) {
            rc=uds_client_get_result(a,resp,sizeof(resp),&ar);
            if (rc!=UDS_PENDING) {
                uint32_t j;
                CHECK(rc==UDS_OK && ar.response_len==sizeof(resp) && resp[0]==0x76 && resp[1]==0x01);
                for(j=2;j<sizeof(resp);++j) CHECK(resp[j]==payload_pattern(j,0x5Au));
                a_done=1;
            }
        }
        if (!b_done) {
            rc=uds_client_get_result(b,resp,sizeof(resp),&br);
            if (rc!=UDS_PENDING) { CHECK(rc==UDS_OK && br.response_len==2 && resp[0]==0x62 && resp[1]==0x01); b_done=1; }
        }
        now_us+=1000;
    }
    CHECK(a_done && b_done && functional_count>=2 && server_requests[0]==1 && server_requests[1]==1);
    printf("PASS actual ISO-TP V9.1: 5000-byte request, 6000-byte response, second ECU concurrent, %u functional keep-alives\n",functional_count);
    CHECK(uds_manager_stop(m)==0);
    stop_side(&tester); stop_side(&ecu);
    CHECK(uds_tp_adapter_destroy(adapter)==0); CHECK(uds_manager_destroy(m)==0);
    return 0;
}
