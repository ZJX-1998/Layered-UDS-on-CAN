/*
*********************************************************************************************************
*                                               test_uds.c
* Description: Exercise admission, deadlines and callbacks against a virtual clock.
*********************************************************************************************************
*/
/* Deterministic UDS protocol tests using a virtual monotonic clock. */
#include "uds.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
// Evaluate x once and terminate the test with the failing expression and source line if false.
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"FAIL %s:%d: %s\n",__FILE__,__LINE__,#x); exit(1); } } while(0)
// Print the passed scenario name supplied as the string literal x.
#define PASS(x) puts("PASS " x)

// Programmable transport fixture used to inject exact event timings and ordering.
struct fake {
    // Manager receiving the simulated transport callbacks.
    uds_manager_t* m;
    // Virtual monotonic time in microseconds.
    uint64_t now;
    // Most recent TX token captured on each endpoint.
    uint64_t token[4];
    // Borrowed transmit pointers for tests that examine ownership before confirmation.
    const uint8_t* payload[4];
    // count records submissions by endpoint. sizes stores the last lengths. cancel_count counts abort
    // requests.
    uint32_t count[4], sizes[4], cancel_count;
    int behavior; // 0 immediate confirm, 1 delayed, 2 busy, 3 fail, 4 echo inline.
};

/*
*********************************************************************************************************
*                                                clock_fn
* Description: Read the current virtual time from the mock fixture.
* Parameters : ctx : [I] Caller-owned context passed through to the callback.
* Return     : Monotonic microseconds.
* Notes      : None.
*********************************************************************************************************
*/
static uint64_t UDS_CALL clock_fn(void* ctx) { return ((struct fake*)ctx)->now; }

/*
*********************************************************************************************************
*                                                send_fn
* Description: Record the submitted PDU and inject the configured mock admission or callback order.
* Parameters : ctx : [I/O] Mock transport state including counters and captured tokens.
*              ep : [I] Nonzero logical endpoint identifier, independent of CAN IDs.
*              token : [I] Local token supplied with this transmission.
*              p : [I] Borrowed transmit payload, immutable through confirmation.
*              n : [I] Payload length in bytes.
* Return     : The selected transport admission result.
* Notes      : None.
*********************************************************************************************************
*/
static uds_send_result_t UDS_CALL send_fn(void* ctx,uint64_t ep,uint64_t token,const uint8_t* p,uint32_t n)
{
    // Fixture selected by the manager's transport context.
    struct fake* f=ctx;
    // Small reply used to inject reception before the inline TX confirmation.
    uint8_t resp[2]={0x50,0x03};
    CHECK(ep<4);
    f->count[ep]++; f->token[ep]=token; f->payload[ep]=p; f->sizes[ep]=n;
    if (f->behavior==2) return UDS_SEND_BUSY;
    if (f->behavior==3) return UDS_SEND_ERROR;
    if (f->behavior==4) {
        resp[0]=(uint8_t)(p[0]+0x40); resp[1]=n>1?p[1]:0;
        uds_T_Data_indication(f->m,ep,resp,sizeof(resp),0);
    }
    if (f->behavior!=1) uds_T_Data_confirm(f->m,ep,token,0);
    return UDS_SEND_ACCEPTED;
}

/*
*********************************************************************************************************
*                                               cancel_fn
* Description: Count aborts and retire a delayed mock submission when its token matches.
* Parameters : ctx : [I/O] Mock transport state including counters and captured tokens.
*              ep : [I] Nonzero logical endpoint identifier, independent of CAN IDs.
*              token : [I] Local token supplied with this transmission.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void UDS_CALL cancel_fn(void* ctx,uint64_t ep,uint64_t token)
{
    // Fixture selected by the manager's transport context.
    struct fake* f=ctx; ++f->cancel_count;
    if (f->token[ep]==token && f->behavior==1) uds_T_Data_confirm(f->m,ep,token,9);
}

/*
*********************************************************************************************************
*                                                 setup
* Description: Create a deterministic manager and one or two clients with independent P2 limits.
* Parameters : f : [O] Test fixture reset and initialized by this call.
*              a : [O] Required first test client.
*              b : [O] Optional second client handle or NULL.
*              cfg : [I/O] Client template updated with test endpoints and second-client P2.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void setup(struct fake* f,uds_client_t** a,uds_client_t** b,struct uds_client_config_t* cfg)
{
    // Manager callbacks using the fixture's deterministic clock and transport.
    struct uds_manager_config_t mc;
    memset(f,0,sizeof(*f)); f->now=1000;
    uds_manager_init_defaults(&mc);
    mc.get_time_us=clock_fn; mc.clock_context=f; mc.transport.context=f;
    mc.transport.T_Data_request=send_fn; mc.transport.T_Data_cancel=cancel_fn;
    CHECK(uds_manager_create(&mc,&f->m)==UDS_OK);
    cfg->physical_endpoint=1;
    CHECK(uds_client_create(f->m,cfg,a)==UDS_OK);
    if (b) { cfg->physical_endpoint=2; cfg->timing.p2_client_ms+=100; CHECK(uds_client_create(f->m,cfg,b)==UDS_OK); }
}

/*
*********************************************************************************************************
*                                                  tick
* Description: Advance virtual time and execute one manual UDS scheduler pass.
* Parameters : f : [I/O] Test fixture containing the virtual clock and UDS manager.
*              ms : [I] Time interval in milliseconds.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void tick(struct fake* f,uint32_t ms)
{
    f->now+=(uint64_t)ms*1000u;
    CHECK(uds_manager_process(f->m)==UDS_OK);
}

/*
*********************************************************************************************************
*                                                  done
* Description: Stop the test manager and assert that no TX loan prevents destruction.
* Parameters : f : [I/O] Test fixture containing the virtual clock and UDS manager.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void done(struct fake* f)
{
    CHECK(uds_manager_stop(f->m)==UDS_OK);
    CHECK(uds_manager_destroy(f->m)==UDS_OK);
}

/*
*********************************************************************************************************
*                                                  req
* Description: Submit a two-byte test request and pump the scheduler without advancing time.
* Parameters : c : [I/O] Client whose transaction or session state changes.
*              f : [I/O] Test fixture containing the virtual clock and UDS manager.
*              sid : [I] Request service identifier used by the test.
*              opt : [I] Optional echo, suppression and transaction timeout settings, or NULL.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void req(uds_client_t* c,struct fake* f,uint8_t sid,const struct uds_request_options_t* opt)
{
    // Two-byte request assembled from the test SID and one echoed parameter.
    uint8_t p[]={sid,0x03};
    CHECK(uds_client_request_async(c,p,sizeof(p),opt,NULL)==0);
    tick(f,0);
}

/*
*********************************************************************************************************
*                                                 result
* Description: Consume the current result and compare both returned status values.
* Parameters : c : [I/O] Client whose transaction or session state changes.
*              status : [I] Expected final status for the assertion.
* Return     : Collected result metadata.
* Notes      : None.
*********************************************************************************************************
*/
static struct uds_result_t result(uds_client_t* c,int32_t status)
{
    // r receives final metadata. p receives the matching response bytes.
    struct uds_result_t r={0}; uint8_t p[128];
    CHECK(uds_client_get_result(c,p,sizeof(p),&r)==status);
    CHECK(r.status==status);
    return r;
}

/*
*********************************************************************************************************
*                                                   rx
* Description: Inject a successful complete receive notification into the virtual transport.
* Parameters : f : [I/O] Test fixture containing the virtual clock and UDS manager.
*              ep : [I] Nonzero logical endpoint identifier, independent of CAN IDs.
*              p : [I] Borrowed incoming PDU bytes, potentially absent on transport error.
*              n : [I] Payload length in bytes.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void rx(struct fake* f,uint64_t ep,const uint8_t* p,uint32_t n) { uds_T_Data_indication(f->m,ep,p,n,0); }

/*
*********************************************************************************************************
*                                                  main
* Description: Run the virtual-clock protocol and lifecycle assertions.
* Parameters : None.
* Return     : Zero on success or a nonzero process status on failure.
* Notes      : None.
*********************************************************************************************************
*/
int main(void)
{
    // Test fixture reset for each independent manager scenario.
    struct fake f;
    // a and b represent separate ECU diagnostic connections.
    uds_client_t *a,*b;
    // Client template modified to exercise timer and keep-alive policies.
    struct uds_client_config_t cc;
    // Per-transaction overrides reused for echo, timeout and suppression cases.
    struct uds_request_options_t opt={0,1,0};
    // Snapshot used to verify session state and keep-alive counters.
    struct uds_client_status_t st;
    // Effective timing copied from the client before changing one or more fields.
    struct uds_timing_t t;
    // Collected transaction metadata used to check NRC, lengths and lower-layer errors.
    struct uds_result_t r;
    // pos is the matching reply. neg rejects the request. pend extends the current 0x22 transaction.
    uint8_t pos[]={0x62,0x03,0xAA}, neg[]={0x7f,0x22,0x31}, pend[]={0x7f,0x22,0x78};
    // Session timing vector for 50 ms P2 and 5000 ms P2*.
    uint8_t ses[]={0x50,0x03,0,0x32,0x01,0xf4};
    // wrong carries a mismatched echo byte. rbuf tests output capacity and pending reads.
    uint8_t wrong[]={0x62,0x04}, rbuf[16];
    uds_client_init_defaults(&cc); cc.timing.p2_client_ms=50; cc.timing.p2_star_client_ms=100;
    cc.timing.p6_client_ms=80; cc.timing.p6_star_client_ms=150;
    cc.timing.p3_client_phys_ms=60; cc.timing.p3_client_func_ms=60;
    cc.timing.tx_timeout_ms=40; cc.timing.request_timeout_ms=1000;
    setup(&f,&a,&b,&cc);
    req(a,&f,0x22,&opt); req(b,&f,0x22,&opt);
    rx(&f,1,wrong,sizeof(wrong)); tick(&f,49);
    CHECK(uds_client_get_result(a,rbuf,sizeof(rbuf),&r)==UDS_PENDING);
    tick(&f,1); result(a,UDS_E_P2);
    CHECK(uds_client_get_result(b,rbuf,sizeof(rbuf),&r)==UDS_PENDING);
    rx(&f,2,pos,sizeof(pos)); result(b,UDS_OK);
    CHECK(uds_client_request_async(a,pos,2,NULL,NULL)==UDS_E_DESYNC);
    CHECK(uds_client_recover(a)==UDS_OK); PASS("independent P2, echo matching, timeout and explicit recovery");
    req(a,&f,0x22,&opt); tick(&f,49); rx(&f,1,pend,3);
    tick(&f,99); rx(&f,1,pend,3); tick(&f,99); rx(&f,1,pos,3);
    r=result(a,UDS_OK); CHECK(r.pending_count==2); PASS("P2* reloaded by repeated 0x78");
    req(a,&f,0x22,&opt); rx(&f,1,pend,3); tick(&f,100); result(a,UDS_E_P2_STAR);
    CHECK(uds_client_recover(a)==0); PASS("P2* exact timeout");
    req(a,&f,0x22,&opt); rx(&f,1,neg,3); r=result(a,UDS_NEGATIVE_RESPONSE); CHECK(r.nrc==0x31); PASS("final NRC returned unchanged");
    req(a,&f,0x22,&opt); tick(&f,49); uds_T_DataSOM_indication(f.m,1,30); tick(&f,150);
    rx(&f,1,pos,3); CHECK(uds_client_get_result(a,rbuf,1,&r)==UDS_E_BUFFER && r.response_len==3);
    result(a,UDS_OK); PASS("FF ends P2; complete response may take longer; result retry with larger buffer");
    req(a,&f,0x22,&opt); uds_T_DataSOM_indication(f.m,1,10); tick(&f,51); rx(&f,1,wrong,2);
    result(a,UDS_E_P2); CHECK(uds_client_recover(a)==0); PASS("unmatched FF cannot indefinitely extend P2");
    CHECK(uds_client_get_timing(a,&t)==0); t.response_mode=UDS_RESPONSE_COMPLETE; CHECK(uds_client_set_timing(a,&t)==0);
    req(a,&f,0x22,&opt); uds_T_DataSOM_indication(f.m,1,20); tick(&f,80); result(a,UDS_E_P6);
    CHECK(uds_client_recover(a)==0);
    req(a,&f,0x22,&opt); rx(&f,1,pend,3); tick(&f,150); result(a,UDS_E_P6_STAR);
    CHECK(uds_client_recover(a)==0); PASS("P6/P6* complete message timing");
    req(a,&f,0x22,&opt); tick(&f,79); rx(&f,1,pend,3);
    tick(&f,149); rx(&f,1,pend,3); tick(&f,149); rx(&f,1,pos,3);
    r=result(a,UDS_OK); CHECK(r.pending_count==2); PASS("P6* reloaded by repeated 0x78");
    t.response_mode=UDS_RESPONSE_START; t.timing_mode=UDS_TIMING_FROM_SERVER; CHECK(uds_client_set_timing(a,&t)==0);
    req(a,&f,0x10,&opt); rx(&f,1,ses,6); result(a,UDS_OK);
    CHECK(uds_client_get_timing(a,&t)==0 && t.p2_client_ms==100 && t.p2_star_client_ms==5100);
    CHECK(uds_client_get_status(a,&st)==0 && st.session==3 && st.server_p2_star_ms==5000); PASS("session tracking and server timing units");
    t.timing_mode=UDS_TIMING_MANUAL; t.p2_client_ms=50; t.p2_star_client_ms=100;
    t.max_pending_count=1; CHECK(uds_client_set_timing(a,&t)==0);
    req(a,&f,0x22,&opt); rx(&f,1,pend,3); rx(&f,1,pend,3); result(a,UDS_E_PENDING_LIMIT);
    CHECK(uds_client_recover(a)==0); PASS("configurable pending limit");
    opt.timeout_ms=70; req(a,&f,0x22,&opt); rx(&f,1,pend,3); tick(&f,70); result(a,UDS_E_TOTAL_TIMEOUT);
    CHECK(uds_client_recover(a)==0); opt.timeout_ms=0; PASS("overall deadline overrides pending wait");
    f.behavior=2; req(a,&f,0x22,&opt); tick(&f,39); tick(&f,1); result(a,UDS_E_TX_TIMEOUT);
    f.behavior=3; req(a,&f,0x22,&opt); result(a,UDS_E_TRANSPORT); PASS("BUSY admission and submission failure");
    f.behavior=1; req(a,&f,0x22,&opt); CHECK(f.payload[1][0]==0x22); tick(&f,40); result(a,UDS_E_TX_TIMEOUT);
    CHECK(f.cancel_count>0 && uds_client_recover(a)==0); PASS("TX confirm timeout, cancel and buffer lifetime");
    f.behavior=0; req(a,&f,0x22,&opt); CHECK(uds_client_cancel(a)==0); result(a,UDS_E_CANCELLED);
    rx(&f,1,pos,3); CHECK(uds_client_recover(a)==0); PASS("cancel and stale response quarantine");
    f.behavior=1; req(a,&f,0x22,&opt); tick(&f,39);
    uds_T_Data_confirm(f.m,1,f.token[1],0); tick(&f,49); rx(&f,1,pos,3); result(a,UDS_OK);
    PASS("P2 starts at delayed successful confirmation, not request admission");
    f.behavior=1; req(a,&f,0x22,&opt); uds_T_DataSOM_indication(f.m,1,10);
    uds_T_Data_confirm(f.m,1,f.token[1],0); tick(&f,51); rx(&f,1,wrong,2);
    result(a,UDS_E_P2); CHECK(uds_client_recover(a)==0);
    PASS("early SOM followed by unmatched response uses original confirm deadline");
    f.behavior=0; req(a,&f,0x22,&opt); uds_T_DataSOM_indication(f.m,1,10);
    uds_T_Data_indication(f.m,1,NULL,0,7); r=result(a,UDS_E_TRANSPORT);
    CHECK(r.transport_status==7); tick(&f,0); CHECK(uds_client_recover(a)==0);
    PASS("transport receive error retains original lower result");
    f.behavior=4; req(a,&f,0x22,&opt); result(a,UDS_OK); PASS("response before synchronous TX confirmation");
    f.behavior=0; opt.flags=UDS_REQUEST_SUPPRESS_POSITIVE; opt.echo_len=0;
    req(a,&f,0x22,&opt); tick(&f,59); CHECK(uds_client_get_result(a,rbuf,sizeof(rbuf),&r)==UDS_PENDING);
    tick(&f,1); result(a,UDS_NO_POSITIVE_RESPONSE); PASS("P3 physical silent completion is not success");
    req(a,&f,0x22,&opt); rx(&f,1,pend,3); tick(&f,60); rx(&f,1,pos,3); result(a,UDS_OK);
    PASS("suppression overridden after NRC 0x78"); done(&f);

    uds_client_init_defaults(&cc); cc.functional_endpoint=3; cc.keep_alive_mode=UDS_KEEP_ALIVE_FUNCTIONAL_CONCURRENT;
    cc.timing.s3_client_ms=200; cc.timing.p2_client_ms=500; cc.timing.p3_client_func_ms=10; cc.timing.request_timeout_ms=2000;
    setup(&f,&a,&b,&cc);
    CHECK(uds_client_set_session(a,3)==0 && uds_client_set_session(b,2)==0);
    req(a,&f,0x22,NULL); req(b,&f,0x22,NULL); tick(&f,200);
    CHECK(f.count[3]==1 && f.payload[3][0]==0x3e && f.payload[3][1]==0x80);
    CHECK(uds_client_get_result(a,rbuf,sizeof(rbuf),&r)==UDS_PENDING);
    rx(&f,1,pos,3); result(a,UDS_OK); rx(&f,2,pos,3); result(b,UDS_OK);
    tick(&f,200); CHECK(f.count[3]==1); tick(&f,400); CHECK(f.count[3]==2);
    CHECK(uds_client_get_status(a,&st)==0 && st.keep_alive_sent==2);
    PASS("shared functional keep-alive while two physical requests active; P3_Func pacing");
    done(&f);

    // Manual functional TX shares the group with TesterPresent, but accepts only the selected physical RX.
    {
        uint8_t session[]={0x10,0x83}, response[]={0x50,3,0,50,0,50};
        struct uds_request_options_t fo={UDS_REQUEST_FUNCTIONAL|UDS_REQUEST_SUPPRESS_POSITIVE|
            UDS_REQUEST_MASK_SUBFUNCTION,1,0};
        uds_client_init_defaults(&cc); cc.functional_endpoint=3;
        cc.timing.p2_client_ms=10; cc.timing.p3_client_func_ms=75; cc.timing.p3_client_phys_ms=30;
        cc.keep_alive_mode=UDS_KEEP_ALIVE_FUNCTIONAL_CONCURRENT;
        cc.timing.s3_client_ms=50;
        setup(&f,&a,&b,&cc);
        CHECK(!uds_client_set_session(a,3));
        f.behavior=1;
        CHECK(!uds_client_request_async(a,session,2,&fo,NULL)); tick(&f,0);
        CHECK(f.count[3]==1 && !f.count[1] && f.payload[3][1]==0x83);
        uds_T_Data_confirm(f.m,1,f.token[3],0); tick(&f,80);
        CHECK(f.count[3]==1 && uds_client_get_result(a,rbuf,sizeof(rbuf),&r)==UDS_PENDING);
        uds_T_Data_confirm(f.m,3,f.token[3],0); tick(&f,74);
        CHECK(uds_client_get_result(a,rbuf,sizeof(rbuf),&r)==UDS_PENDING);
        tick(&f,1); result(a,UDS_NO_POSITIVE_RESPONSE);
        f.behavior=0; fo.flags=UDS_REQUEST_FUNCTIONAL;
        session[1]=3;
        CHECK(!uds_client_request_async(a,session,2,&fo,NULL)); tick(&f,0);
        rx(&f,2,response,sizeof(response));
        CHECK(uds_client_get_result(a,rbuf,sizeof(rbuf),&r)==UDS_PENDING);
        rx(&f,1,response,sizeof(response)); result(a,UDS_OK); tick(&f,50);
        CHECK(f.count[3]==3 && f.payload[3][0]==0x3e);
        req(a,&f,0x22,&fo); CHECK(f.count[3]==3);
        tick(&f,75); CHECK(f.count[3]==4 && f.payload[3][0]==0x22);
        rx(&f,1,pend,3); rx(&f,1,neg,3); CHECK(result(a,UDS_NEGATIVE_RESPONSE).pending_count==1);
        done(&f);
        cc.functional_endpoint=0; cc.keep_alive_mode=0; setup(&f,&a,NULL,&cc);
        CHECK(uds_client_request_async(a,session,2,&fo,NULL)==UDS_E_INVALID);
        done(&f);
        PASS("functional TX token, P3Func, selected RX, NRC, shared TesterPresent and missing route");
    }

    uds_client_init_defaults(&cc); cc.keep_alive_mode=UDS_KEEP_ALIVE_PHYSICAL_SEQUENTIAL; cc.timing.s3_client_ms=200;
    cc.timing.p2_client_ms=500; cc.timing.p3_client_phys_ms=20;
    setup(&f,&a,NULL,&cc); CHECK(uds_client_set_session(a,3)==0);
    req(a,&f,0x22,NULL); tick(&f,200); CHECK(f.count[1]==1);
    rx(&f,1,pos,3); result(a,UDS_OK); tick(&f,200); CHECK(f.count[1]==2);
    CHECK(f.payload[1][0]==0x3e); tick(&f,500);
    CHECK(uds_client_get_status(a,&st)==0 && st.keep_alive_sent==1);
    PASS("sequential physical keep-alive never interrupts physical transaction"); done(&f);

    uds_client_init_defaults(&cc); setup(&f,&a,NULL,&cc); f.behavior=1;
    req(a,&f,0x22,NULL); CHECK(uds_manager_stop(f.m)==0);
    result(a,UDS_E_STOPPED);
    CHECK(uds_manager_destroy(f.m)==UDS_E_BUSY);
    uds_T_Data_confirm(f.m,1,f.token[1],9); CHECK(uds_manager_destroy(f.m)==0);
    PASS("stop retains borrowed payload until final confirmation");
    puts("All deterministic tests passed.");
    return 0;
}
