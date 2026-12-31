/*
*********************************************************************************************************
*                                        UDS Client Manager
* Description : Transport-independent transaction engine. The state lock serializes producers;
*               transport calls execute outside it. One ordinary transaction per client.
*********************************************************************************************************
*/
#include "uds_internal.h"
#include <stdlib.h>
#include <string.h>

static const uint8_t tester_present[2]={0x3e,0x80}; // Immutable functional keep-alive PDU.

/*
*********************************************************************************************************
*                                                uds_now
* Description: Read the configured clock, falling back to the platform clock.
* Parameters : m : [I] Manager to inspect.
* Return     : Current monotonic time in microseconds.
* Notes      : None.
*********************************************************************************************************
*/
uint64_t uds_now(const uds_manager_t* m)
{
    return m->config.get_time_us?m->config.get_time_us(m->config.clock_context):uds_pc_now_us();
}

/*
*********************************************************************************************************
*                                               uds_after
* Description: Convert an interval to an absolute deadline while preserving the infinite sentinel.
* Parameters : now : [I] Current monotonic timestamp in microseconds.
*              ms : [I] Time interval in milliseconds.
* Return     : Deadline in microseconds, saturated at UINT64_MAX minus one.
* Notes      : None.
*********************************************************************************************************
*/
uint64_t uds_after(uint64_t now, uint32_t ms)
{
    // Requested interval converted to microseconds before saturation.
    uint64_t delta=(uint64_t)ms*1000u;
    return now>=UINT64_MAX-delta?UINT64_MAX-1u:now+delta;
}

/*
*********************************************************************************************************
*                                                minimum
* Description: Select the earlier of two scheduler values.
* Parameters : a : [I] First comparison or arithmetic operand.
*              b : [I] Second operand in the same units.
* Return     : Smaller input value.
* Notes      : None.
*********************************************************************************************************
*/
static uint64_t minimum(uint64_t a,uint64_t b) { return a<b?a:b; }

/*
*********************************************************************************************************
*                                                maximum
* Description: Select the larger of two values measured in the same units.
* Parameters : a : [I] First comparison or arithmetic operand.
*              b : [I] Second operand in the same units.
* Return     : Larger input value.
* Notes      : None.
*********************************************************************************************************
*/
static uint64_t maximum(uint64_t a,uint64_t b) { return a>b?a:b; }

/*
*********************************************************************************************************
*                                                  bump
* Description: Increment a diagnostic counter without wrapping at UINT32_MAX.
* Parameters : p : [I/O] Saturating diagnostic counter.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void bump(uint32_t* p) { if (*p!=UINT32_MAX) ++*p; }

/*
*********************************************************************************************************
*                                              uds_changed
* Description: Advance the wake generation and notify result waiters and the scheduler.
* Parameters : m : [I/O] Manager whose state or lifetime changes.
* Return     : None.
* Notes      : The caller holds the manager lock.
*********************************************************************************************************
*/
void uds_changed(uds_manager_t* m) { ++m->generation; uds_pc_signal(&m->wake); uds_pc_worker_signal(&m->worker_wake); }

/*
*********************************************************************************************************
*                                               new_token
* Description: Advance the manager sequence, skipping the reserved zero value.
* Parameters : m : [I/O] Manager whose state or lifetime changes.
* Return     : Nonzero TX correlation token.
* Notes      : None.
*********************************************************************************************************
*/
static uint64_t new_token(uds_manager_t* m)
{
    if (++m->token==0) ++m->token;
    return m->token;
}

/*
*********************************************************************************************************
*                                                  busy
* Description: Test whether the client still owns a transaction or a transport obligation.
* Parameters : c : [I] Client to inspect.
* Return     : Nonzero if admission or configuration must wait.
* Notes      : None.
*********************************************************************************************************
*/
static int busy(const uds_client_t* c)
{
    return c->phase!=PH_IDLE || c->tx_pending || c->submitting || c->cancel_needed;
}

/*
*********************************************************************************************************
*                                               nondefault
* Description: Check whether local session state permits automatic keep-alive.
* Parameters : c : [I] Client to inspect.
* Return     : Nonzero for a synchronized client with session type greater than one.
* Notes      : None.
*********************************************************************************************************
*/
static int nondefault(const uds_client_t* c)
{
    return c->status.session>1 && !c->status.desynchronized;
}

/*
*********************************************************************************************************
*                                                 ready
* Description: Test whether the application may collect the current result.
* Parameters : c : [I] Client to inspect.
* Return     : Nonzero for a readable, unconsumed application result.
* Notes      : Internal keep-alive results are handled separately.
*********************************************************************************************************
*/
static int ready(const uds_client_t* c)
{
    return c->phase==PH_DONE && !c->internal && !c->consumed &&
        ((!c->tx_pending && !c->submitting) || c->result.status<0);
}

/*
*********************************************************************************************************
*                                              find_client
* Description: Locate a physical endpoint in the registered client list.
* Parameters : m : [I] Manager to inspect.
*              endpoint : [I] Nonzero logical endpoint identifier, independent of CAN IDs.
* Return     : Borrowed client handle or NULL.
* Notes      : None.
*********************************************************************************************************
*/
static uds_client_t* find_client(uds_manager_t* m,uint64_t endpoint)
{
    // Client index in the registered physical routes.
    uint32_t i;
    for (i=0;i<m->count;++i) if (m->clients[i]->config.physical_endpoint==endpoint) return m->clients[i];
    return NULL;
}

/*
*********************************************************************************************************
*                                               find_group
* Description: Locate a shared functional endpoint in the manager.
* Parameters : m : [I] Manager to inspect.
*              endpoint : [I] Nonzero logical endpoint identifier, independent of CAN IDs.
* Return     : Borrowed group pointer or NULL.
* Notes      : None.
*********************************************************************************************************
*/
static struct uds_functional* find_group(uds_manager_t* m,uint64_t endpoint)
{
    // Group index in the shared functional routes.
    uint32_t i;
    for (i=0;i<m->group_count;++i) if (m->groups[i].endpoint==endpoint) return &m->groups[i];
    return NULL;
}

/*
*********************************************************************************************************
*                                                 member
* Description: Check whether the client currently participates in this functional keep-alive group.
* Parameters : c : [I] Client to inspect.
*              g : [I] Functional keep-alive group to inspect.
* Return     : Nonzero for an eligible member.
* Notes      : None.
*********************************************************************************************************
*/
static int member(const uds_client_t* c,const struct uds_functional* g)
{
    return c->config.functional_endpoint==g->endpoint &&
        c->config.keep_alive_mode==UDS_KEEP_ALIVE_FUNCTIONAL_CONCURRENT && nondefault(c);
}

/*
*********************************************************************************************************
*                                                 settle
* Description: Return a finished client to idle after TX obligations and result ownership end.
* Parameters : c : [I/O] Client whose transaction or session state changes.
*              now : [I] Reserved timestamp, currently unused.
* Return     : None.
* Notes      : Internal TesterPresent transactions update counters without exposing a user result.
*********************************************************************************************************
*/
static void settle(uds_client_t* c,uint64_t now)
{
    (void)now;
    if (c->phase!=PH_DONE || c->tx_pending || c->submitting || c->cancel_needed) return;
    if (c->internal) {
        if (c->result.status==UDS_NO_POSITIVE_RESPONSE || c->result.status==UDS_OK)
            bump(&c->status.keep_alive_sent);
        else
            bump(&c->status.keep_alive_failed);
        c->phase=PH_IDLE;
    } else if (c->consumed) c->phase=PH_IDLE;
}

/*
*********************************************************************************************************
*                                                 finish
* Description: Publish a terminal result and mark uncertain connections for explicit recovery.
* Parameters : c : [I/O] Client whose transaction or session state changes.
*              status : [I] Signed UDS status code.
*              lower : [I] Lower-layer status, with zero indicating successful transport.
*              now : [I] Current monotonic timestamp in microseconds.
*              uncertain : [I] Nonzero when late replies can make response ownership ambiguous.
* Return     : None.
* Notes      : Storage remains owned until transport confirmation and result consumption permit reuse.
*********************************************************************************************************
*/
static void finish(uds_client_t* c,uds_status_t status,int32_t lower,uint64_t now,int uncertain)
{
    if (c->phase==PH_IDLE || c->phase==PH_DONE) return;
    c->result.status=status;
    c->result.transport_status=lower;
    c->result.elapsed_us=now-c->begun;
    if (uncertain) {
        c->status.desynchronized=1;
        c->status.session=0;
        // Do not free a submitted TX buffer on timeout. Lower-layer confirmation ends the loan.
        if (c->tx_pending || c->phase==PH_WAIT_RX) c->cancel_needed=1;
    }
    if (c->config.keep_alive_mode==UDS_KEEP_ALIVE_PHYSICAL_SEQUENTIAL &&
        (!c->internal || status<0))
        c->keep_due=uds_after(now,c->config.timing.s3_client_ms);
    c->phase=PH_DONE;
    settle(c,now);
    uds_changed(c->manager);
}

/*
*********************************************************************************************************
*                                            response_budget
* Description: Select the initial or enhanced timeout for the active response mode.
* Parameters : c : [I] Client to inspect.
* Return     : Configured P2, P2*, P6 or P6* duration in milliseconds.
* Notes      : None.
*********************************************************************************************************
*/
static uint32_t response_budget(const uds_client_t* c)
{
    // Effective per-client settings used to select P2 or P6 timing.
    const struct uds_timing_t* t=&c->config.timing;
    if (t->response_mode==UDS_RESPONSE_COMPLETE)
        return c->enhanced?t->p6_star_client_ms:t->p6_client_ms;
    return c->enhanced?t->p2_star_client_ms:t->p2_client_ms;
}

/*
*********************************************************************************************************
*                                             response_error
* Description: Select the timeout code corresponding to the current wait mode.
* Parameters : c : [I] Client to inspect.
* Return     : UDS_E_P2, UDS_E_P2_STAR, UDS_E_P6 or UDS_E_P6_STAR.
* Notes      : None.
*********************************************************************************************************
*/
static uds_status_t response_error(const uds_client_t* c)
{
    if (c->config.timing.response_mode==UDS_RESPONSE_COMPLETE)
        return c->enhanced?UDS_E_P6_STAR:UDS_E_P6;
    return c->enhanced?UDS_E_P2_STAR:UDS_E_P2;
}

/*
*********************************************************************************************************
*                                             expire_client
* Description: Enforce transaction, transmit and response deadlines before processing a new event.
* Parameters : c : [I/O] Client whose transaction or session state changes.
*              now : [I] Current monotonic timestamp in microseconds.
* Return     : None.
* Notes      : An event at the deadline is expired. Silent P3 completion does not prove ECU success.
*********************************************************************************************************
*/
static void expire_client(uds_client_t* c,uint64_t now)
{
    if (c->phase==PH_IDLE) return;
    if (c->phase==PH_DONE) {
        if (c->tx_pending && now>=minimum(c->tx_deadline,c->total) && !c->cancel_needed &&
            c->result.status>=0) {
            c->result.status=now>=c->total?UDS_E_TOTAL_TIMEOUT:UDS_E_TX_TIMEOUT;
            c->result.elapsed_us=now-c->begun;
            c->status.desynchronized=1; c->status.session=0; c->cancel_needed=1;
            uds_changed(c->manager);
        }
        return;
    }
    if (now>=c->total) { finish(c,UDS_E_TOTAL_TIMEOUT,0,now,c->phase!=PH_QUEUED); return; }
    if ((c->tx_pending || c->phase==PH_QUEUED || c->phase==PH_WAIT_TX) && now>=c->tx_deadline) {
        finish(c,UDS_E_TX_TIMEOUT,0,now,c->phase!=PH_QUEUED); return;
    }
    if (now>=c->response_deadline) {
        if (c->phase==PH_WAIT_P3) {
            if (c->tx[0]==0x10 || c->tx[0]==0x11) c->status.session=0;
            finish(c,UDS_NO_POSITIVE_RESPONSE,0,now,0);
        }
        else if (c->phase==PH_WAIT_START) finish(c,response_error(c),0,now,1);
    }
}

/*
*********************************************************************************************************
*                                                 begin
* Description: Copy an admitted request, assign its token and arm the TX and overall deadlines.
* Parameters : c : [I/O] Client whose transaction or session state changes.
*              req : [I] Request bytes including the service identifier.
*              n : [I] Payload length in bytes.
*              options : [I] Validated options for the new transaction.
*              now : [I] Current monotonic timestamp in microseconds.
*              internal : [I] Nonzero for an internally scheduled physical keep-alive.
* Return     : None.
* Notes      : The caller has verified capacity and exclusive use of this client.
*********************************************************************************************************
*/
static void begin(uds_client_t* c,const uint8_t* req,uint32_t n,
    const struct uds_request_options_t* options,uint64_t now,int internal)
{
    // Effective total timeout in milliseconds, with a request override taking priority.
    uint32_t limit=options->timeout_ms?options->timeout_ms:c->config.timing.request_timeout_ms;
    memcpy(c->tx,req,n);
    c->tx_len=n; c->stored_len=0; c->options=*options;
    memset(&c->result,0,sizeof(c->result));
    c->token=new_token(c->manager); c->result.transaction_id=c->token;
    c->begun=now; c->total=limit?uds_after(now,limit):UDS_NO_DEADLINE;
    c->tx_deadline=uds_after(now,c->config.timing.tx_timeout_ms);
    c->next_try=now; c->response_deadline=UDS_NO_DEADLINE;
    c->phase=PH_QUEUED; c->tx_pending=0; c->cancel_needed=0;
    c->enhanced=0; c->internal=(uint8_t)internal; c->consumed=0;
    uds_changed(c->manager);
}

/*
*********************************************************************************************************
*                                             response_wait
* Description: Arm the current P2 or P6 response window.
* Parameters : c : [I/O] Client whose transaction or session state changes.
*              now : [I] Current monotonic timestamp in microseconds.
* Return     : None.
* Notes      : A matching NRC 0x78 selects the enhanced budget before rearming.
*********************************************************************************************************
*/
static void response_wait(uds_client_t* c,uint64_t now)
{
    c->phase=PH_WAIT_START;
    c->response_deadline=uds_after(now,response_budget(c));
}

/* Callbacks never call the lower layer. They only update synchronized state. */

/*
*********************************************************************************************************
*                                           uds_T_Data_confirm
* Description: Retire the matching TX loan and advance physical response timing or functional pacing.
* Parameters : m : [I/O] Manager whose state or lifetime changes.
*              endpoint : [I] Nonzero logical endpoint identifier, independent of CAN IDs.
*              token : [I] Local token supplied with this transmission.
*              lower : [I] Lower-layer status, with zero indicating successful transport.
* Return     : None.
* Notes      : Report exactly one confirmation per accepted submission. A mismatched token is ignored.
*********************************************************************************************************
*/
void UDS_CALL uds_T_Data_confirm(uds_manager_t* m,uint64_t endpoint,uint64_t token,int32_t lower)
{
    // Client selected by the incoming physical endpoint.
    uds_client_t* c;
    // Functional route considered when no matching physical TX is outstanding.
    struct uds_functional* g;
    // Timestamp sampled under the state lock for deadline checks and event ordering.
    uint64_t now;
    // Client index used to update group members after one functional confirmation.
    uint32_t i;
    if (!m) return;
    uds_pc_lock(&m->lock);
    now=uds_now(m);
    // A functional link has no RX callback. Route its TX confirmation by owner and token.
    g=find_group(m,endpoint);
    c=g?g->sender:find_client(m,endpoint);
    if (c && c->tx_pending && c->token==token &&
        ((c->options.flags&UDS_REQUEST_FUNCTIONAL)!=0)==(g!=NULL)) {
        uint32_t guard=g?uds_p3_func(c):uds_p3_phys(c);
        if (g) {
            g->sender=NULL;
            if (!lower && (c->options.flags&UDS_REQUEST_SUPPRESS_POSITIVE))
                g->next_allowed=uds_after(now,guard);
        }
        expire_client(c,now);
        c->tx_pending=0; c->cancel_needed=0;
        if (lower) {
            if (c->phase==PH_DONE && c->result.status>=0) {
                c->result.status=UDS_E_TRANSPORT; c->result.transport_status=lower;
                c->status.desynchronized=1; c->status.session=0;
            } else finish(c,UDS_E_TRANSPORT,lower,now,1);
        } else if (c->phase==PH_WAIT_TX) {
            if (c->options.flags&UDS_REQUEST_SUPPRESS_POSITIVE) {
                c->phase=PH_WAIT_P3;
                c->response_deadline=uds_after(now,guard);
                c->next_allowed=c->response_deadline;
            } else response_wait(c,now);
        } else if (c->phase==PH_WAIT_RX && c->before_som==PH_WAIT_TX) {
            // A first frame arrived before confirmation. Preserve the fallback deadline in case its PDU is
            // unrelated.
            if (c->options.flags&UDS_REQUEST_SUPPRESS_POSITIVE) {
                c->before_som=PH_WAIT_P3; c->next_allowed=uds_after(now,guard);
                c->som_prior_deadline=c->next_allowed;
            } else {
                c->before_som=PH_WAIT_START; c->som_prior_deadline=uds_after(now,response_budget(c));
            }
        } else if (c->options.flags&UDS_REQUEST_SUPPRESS_POSITIVE) {
            c->next_allowed=uds_after(now,guard);
        }
        if (!lower && c->internal) c->keep_due=uds_after(now,c->config.timing.s3_client_ms);
        // A complete reply may precede confirmation. Apply session changes only after both have succeeded.
        if (!lower && c->phase==PH_DONE && c->result.status==UDS_OK) uds_apply_session(c,c->rx,c->stored_len,now);
        settle(c,now);
        uds_changed(m);
    } else if (g && g->pending && g->token==token) {
        // Latest admissible next-send time across all currently eligible clients.
        uint64_t guard=now;
        // Combined result of lower-layer failure, earlier timeout and late confirmation.
        int failed=lower || g->failed || now>=g->tx_deadline;
        g->pending=0; g->cancel_needed=0; g->tx_deadline=0;
        for (i=0;i<m->count;++i) {
            c=m->clients[i];
            if (!member(c,g)) continue;
            if (failed) { if (!g->failed) bump(&c->status.keep_alive_failed); }
            else bump(&c->status.keep_alive_sent);
            c->keep_due=uds_after(now,c->config.timing.s3_client_ms);
            guard=maximum(guard,uds_after(now,uds_p3_func(c)));
        }
        g->next_allowed=guard;
        g->due=0;
        uds_changed(m);
    }
    uds_pc_unlock(&m->lock);
}

/*
*********************************************************************************************************
*                                        uds_T_DataSOM_indication
* Description: Suspend a start-of-response timer while the transport reassembles a candidate response.
* Parameters : m : [I/O] Manager whose state or lifetime changes.
*              endpoint : [I] Nonzero logical endpoint identifier, independent of CAN IDs.
*              size : [I] Total reassembled PDU length announced at reception start.
* Return     : None.
* Notes      : Complete-message timing ignores this event. Only the final PDU can establish the SID
*              match.
*********************************************************************************************************
*/
void UDS_CALL uds_T_DataSOM_indication(uds_manager_t* m,uint64_t endpoint,uint32_t size)
{
    // Client selected by the incoming physical endpoint.
    uds_client_t* c;
    // Timestamp sampled under the state lock for deadline checks and event ordering.
    uint64_t now;
    if (!m || !size) return;
    uds_pc_lock(&m->lock);
    now=uds_now(m); c=find_client(m,endpoint);
    if (c) {
        expire_client(c,now);
        if (c->config.timing.response_mode==UDS_RESPONSE_START &&
            (c->phase==PH_WAIT_TX || c->phase==PH_WAIT_START || c->phase==PH_WAIT_P3)) {
            c->before_som=c->phase; c->som_prior_deadline=c->response_deadline;
            c->phase=PH_WAIT_RX; c->response_deadline=UDS_NO_DEADLINE;
            uds_changed(m);
        }
    }
    uds_pc_unlock(&m->lock);
}

/*
*********************************************************************************************************
*                                            matches_positive
* Description: Check the requested echo bytes after the response SID.
* Parameters : c : [I] Client to inspect.
*              p : [I] Borrowed incoming PDU bytes, potentially absent on transport error.
*              n : [I] Payload length in bytes.
* Return     : Nonzero if all requested bytes match.
* Notes      : Only the first echoed byte can have its high bit masked.
*********************************************************************************************************
*/
static int matches_positive(const uds_client_t* c,const uint8_t* p,uint32_t n)
{
    // One-based response index. Byte zero carries the positive-response SID.
    uint32_t i;
    if (n<=c->options.echo_len) return 0;
    for (i=1;i<=c->options.echo_len;++i) {
        // Ignore bit 7 only on the first echoed parameter when explicitly requested.
        uint8_t mask=(i==1 && (c->options.flags&UDS_REQUEST_MASK_SUBFUNCTION))?0x7fu:0xffu;
        if ((p[i]&mask)!=(c->tx[i]&mask)) return 0;
    }
    return 1;
}

/*
*********************************************************************************************************
*                                              restore_som
* Description: Restore the pre-SOM wait after an unrelated segmented message.
* Parameters : c : [I/O] Client whose transaction or session state changes.
*              now : [I] Current monotonic timestamp in microseconds.
* Return     : None.
* Notes      : Recheck the saved deadline immediately to avoid extending the original response window.
*********************************************************************************************************
*/
static void restore_som(uds_client_t* c,uint64_t now)
{
    if (c->phase!=PH_WAIT_RX) return;
    c->phase=c->before_som;
    c->response_deadline=c->som_prior_deadline;
    if (c->phase==PH_WAIT_TX && !c->tx_pending) {
        if (c->options.flags&UDS_REQUEST_SUPPRESS_POSITIVE) {
            c->phase=PH_WAIT_P3; c->response_deadline=c->next_allowed;
        } else response_wait(c,now);
    }
    expire_client(c,now);
}

/*
*********************************************************************************************************
*                                         uds_T_Data_indication
* Description: Validate the complete received PDU, extend pending timing or publish the terminal result.
* Parameters : m : [I/O] Manager whose state or lifetime changes.
*              endpoint : [I] Nonzero logical endpoint identifier, independent of CAN IDs.
*              p : [I] Borrowed incoming PDU bytes, potentially absent on transport error.
*              n : [I] Payload length in bytes.
*              lower : [I] Lower-layer status, with zero indicating successful transport.
* Return     : None.
* Notes      : Borrowed data is read during the call. A matching 7F SID 78 never retransmits the request.
*********************************************************************************************************
*/
void UDS_CALL uds_T_Data_indication(uds_manager_t* m,uint64_t endpoint,
    const uint8_t* p,uint32_t n,int32_t lower)
{
    // Client selected by the incoming physical endpoint.
    uds_client_t* c;
    // Timestamp sampled under the state lock for deadline checks and event ordering.
    uint64_t now;
    // negative matches 7F plus the original SID. positive matches the service's positive SID.
    int negative, positive;
    if (!m) return;
    uds_pc_lock(&m->lock);
    now=uds_now(m); c=find_client(m,endpoint);
    if (!c) goto out;
    expire_client(c,now);
    if (c->phase!=PH_WAIT_TX && c->phase!=PH_WAIT_START && c->phase!=PH_WAIT_P3 && c->phase!=PH_WAIT_RX) {
        bump(&c->status.unexpected_responses); goto out;
    }
    if (lower) { finish(c,UDS_E_TRANSPORT,lower,now,1); goto out; }
    if (!p || !n) { finish(c,UDS_E_PROTOCOL,0,now,1); goto out; }
    negative=(p[0]==0x7f && n>=2 && p[1]==c->tx[0]);
    positive=(p[0]==(uint8_t)(c->tx[0]+0x40u));
    if (!negative && !positive) {
        bump(&c->status.unexpected_responses); restore_som(c,now); goto out;
    }
    if (negative && n!=3) { finish(c,UDS_E_PROTOCOL,0,now,1); goto out; }
    if (positive && !matches_positive(c,p,n)) {
        bump(&c->status.unexpected_responses); restore_som(c,now); goto out;
    }
    if (negative && p[2]==0x78) {
        bump(&c->result.pending_count);
        if (c->config.timing.max_pending_count &&
            c->result.pending_count>c->config.timing.max_pending_count) {
            finish(c,UDS_E_PENDING_LIMIT,0,now,1); goto out;
        }
        c->enhanced=1; response_wait(c,now); uds_changed(m); goto out;
    }
    /* Validate the standard session/reset echo even without a user echo filter. */
    if (positive && (c->tx[0]==0x10 || c->tx[0]==0x11) &&
        (n<2 || c->tx_len<2 || p[1]!=(c->tx[1]&0x7f))) {
        bump(&c->status.unexpected_responses); restore_som(c,now); goto out;
    }
    if (positive && c->tx[0]==0x10 && n!=6 &&
        (n!=2 || c->config.timing.timing_mode==UDS_TIMING_FROM_SERVER)) {
        finish(c,UDS_E_PROTOCOL,0,now,1); goto out;
    }
    c->result.response_len=n;
    if (negative) c->result.nrc=p[2];
    if (n>c->config.max_response_size) {
        finish(c,UDS_E_BUFFER,0,now,0); goto out;
    }
    memcpy(c->rx,p,n); c->stored_len=n;
    // If confirmation is outstanding, its callback will commit the session change.
    if (positive && !c->tx_pending) uds_apply_session(c,p,n,now);
    finish(c,negative?UDS_NEGATIVE_RESPONSE:UDS_OK,0,now,0);
out:
    uds_pc_unlock(&m->lock);
}

/* One bounded service pass. Release the state lock for every transport call. */

/*
*********************************************************************************************************
*                                             service_client
* Description: Run deadline checks, deferred cancellation, idle keep-alive and physical admission.
* Parameters : m : [I/O] Manager whose state or lifetime changes.
*              c : [I/O] Client whose transaction or session state changes.
* Return     : None.
* Notes      : Release the manager lock across transport calls so inline confirmations can reenter
*              safely.
*********************************************************************************************************
*/
static void service_client(uds_manager_t* m,uds_client_t* c)
{
    // now is the scheduling timestamp. token preserves TX identity while the lock is released.
    uint64_t now,token;
    // Manual functional requests borrow the group TX lane. Responses still use physical RX.
    struct uds_functional* lane;
    // Admission result. BUSY permits retry because the transport did not accept the PDU.
    uds_send_result_t rc;
    // Internal 3E 80 options suppress the positive reply and compare the subfunction without bit 7.
    struct uds_request_options_t opt={UDS_REQUEST_SUPPRESS_POSITIVE|UDS_REQUEST_MASK_SUBFUNCTION,1,0};
    now=uds_now(m);
    expire_client(c,now);
    if (c->cancel_needed && !c->submitting) {
        c->cancel_needed=0;
        token=c->token;
        uds_pc_unlock(&m->lock);
        if (m->config.transport.T_Data_cancel) {
            // A functional request can still own a physical segmented RX.
            if (c->options.flags&UDS_REQUEST_FUNCTIONAL)
                m->config.transport.T_Data_cancel(m->config.transport.context,c->config.functional_endpoint,token);
            m->config.transport.T_Data_cancel(m->config.transport.context,c->config.physical_endpoint,token);
        }
        uds_pc_lock(&m->lock);
        settle(c,uds_now(m));
    }
    if (!busy(c) && !m->stopping && nondefault(c) &&
        c->config.keep_alive_mode==UDS_KEEP_ALIVE_PHYSICAL_SEQUENTIAL &&
        now>=c->keep_due && now>=c->next_allowed) begin(c,tester_present,2,&opt,now,1);
    if (m->stopping || c->phase!=PH_QUEUED || now<c->next_try || now<c->next_allowed) return;
    lane=(c->options.flags&UDS_REQUEST_FUNCTIONAL)?find_group(m,c->config.functional_endpoint):NULL;
    if (lane) {
        if (lane->pending || lane->sender || now<lane->next_allowed) {
            c->next_try=maximum(lane->next_allowed,uds_after(now,m->config.retry_interval_ms));
            return;
        }
        lane->sender=c;
    }
    // Publish the loan before unlocking. The transport may confirm synchronously during submission.
    c->phase=PH_WAIT_TX; c->tx_pending=1; c->submitting=1; token=c->token;
    uds_pc_unlock(&m->lock);
    rc=m->config.transport.T_Data_request(m->config.transport.context,
        lane?lane->endpoint:c->config.physical_endpoint,token,c->tx,c->tx_len);
    uds_pc_lock(&m->lock);
    now=uds_now(m);
    c->submitting=0;
    if (rc!=UDS_SEND_ACCEPTED) {
        if (lane && lane->sender==c) lane->sender=NULL;
        if (c->tx_pending) { c->tx_pending=0; c->cancel_needed=0; }
        if (c->phase==PH_WAIT_TX) {
            if (rc==UDS_SEND_BUSY) {
                c->phase=PH_QUEUED; c->next_try=uds_after(now,m->config.retry_interval_ms);
            } else finish(c,UDS_E_TRANSPORT,(int32_t)rc,now,0);
        }
    }
    expire_client(c,now); settle(c,now); uds_changed(m);
}

/*
*********************************************************************************************************
*                                              group_target
* Description: Combine the earliest member due time with the group's P3 guard and BUSY retry time.
* Parameters : m : [I] Manager to inspect.
*              g : [I] Functional keep-alive group to inspect.
* Return     : Absolute microseconds, or UDS_NO_DEADLINE when no member qualifies.
* Notes      : None.
*********************************************************************************************************
*/
static uint64_t group_target(uds_manager_t* m,struct uds_functional* g)
{
    // i scans the clients. due tracks the earliest eligible member's next keep-alive.
    uint32_t i; uint64_t due=UDS_NO_DEADLINE;
    if (g->sender) return UDS_NO_DEADLINE;
    for (i=0;i<m->count;++i) {
        uds_client_t* c=m->clients[i];
        // Reserve the shared lane through a manual exchange, including its P3 guard.
        if (c->config.functional_endpoint==g->endpoint && (c->options.flags&UDS_REQUEST_FUNCTIONAL) &&
            c->phase!=PH_IDLE && c->phase!=PH_DONE) return UDS_NO_DEADLINE;
        if (member(c,g)) due=minimum(due,c->keep_due);
    }
    return due==UDS_NO_DEADLINE?due:maximum(maximum(due,g->next_allowed),g->due);
}

/*
*********************************************************************************************************
*                                             service_group
* Description: Submit at most one functional TesterPresent for a shared destination.
* Parameters : m : [I/O] Manager whose state or lifetime changes.
*              g : [I/O] Shared functional scheduling and TX state.
* Return     : None.
* Notes      : The smallest member TX budget applies across retries. The group retains accepted TX
*              ownership.
*********************************************************************************************************
*/
static void service_group(uds_manager_t* m,struct uds_functional* g)
{
    // i scans group members. now is in microseconds. token survives the unlocked call.
    // tx accumulates the shortest active member TX timeout in milliseconds.
    uint32_t i; uint64_t now=uds_now(m), token; uint32_t tx=UINT32_MAX;
    // Admission result. BUSY permits retry because the transport did not accept the PDU.
    uds_send_result_t rc;
    if (g->pending) {
        if (!g->failed && now>=g->tx_deadline) {
            g->failed=1; g->cancel_needed=1;
            for (i=0;i<m->count;++i) if (member(m->clients[i],g)) bump(&m->clients[i]->status.keep_alive_failed);
        }
        if (g->cancel_needed) {
            g->cancel_needed=0; token=g->token;
            uds_pc_unlock(&m->lock);
            if (m->config.transport.T_Data_cancel)
                m->config.transport.T_Data_cancel(m->config.transport.context,g->endpoint,token);
            uds_pc_lock(&m->lock);
        }
        return;
    }
    if (m->stopping) return;
    if (group_target(m,g)==UDS_NO_DEADLINE) { g->tx_deadline=0; g->due=0; return; }
    if (g->tx_deadline && now>=g->tx_deadline) goto failed;
    if (group_target(m,g)>now) return;
    for (i=0;i<m->count;++i) if (member(m->clients[i],g) && m->clients[i]->config.timing.tx_timeout_ms<tx)
        tx=m->clients[i]->config.timing.tx_timeout_ms;
    /* Preserve the deadline across BUSY retries, not across completed cycles. */
    if (!g->tx_deadline) g->tx_deadline=uds_after(now,tx);
    if (now>=g->tx_deadline) goto failed;
    g->token=new_token(m); g->pending=1; g->submitting=1; g->failed=0;
    token=g->token;
    uds_pc_unlock(&m->lock);
    rc=m->config.transport.T_Data_request(m->config.transport.context,g->endpoint,token,tester_present,2);
    uds_pc_lock(&m->lock);
    now=uds_now(m);
    g->submitting=0;
    if (rc==UDS_SEND_ACCEPTED) {
        if (!g->pending) g->tx_deadline=0;
        return;
    }
    g->pending=0;
    if (rc==UDS_SEND_BUSY && now<g->tx_deadline) {
        g->due=uds_after(now,m->config.retry_interval_ms);
        return;
    }
failed:
    g->tx_deadline=0; g->due=0;
    for (i=0;i<m->count;++i) if (member(m->clients[i],g)) {
        bump(&m->clients[i]->status.keep_alive_failed);
        m->clients[i]->keep_due=uds_after(now,m->clients[i]->config.timing.s3_client_ms);
    }
}

/*
*********************************************************************************************************
*                                             state_deadline
* Description: Find the earliest client or group event under the state lock.
* Parameters : m : [I] Manager to inspect.
* Return     : Absolute microseconds, zero for immediate work, or UDS_NO_DEADLINE.
* Notes      : None.
*********************************************************************************************************
*/
static uint64_t state_deadline(uds_manager_t* m)
{
    // i scans clients and groups. d tracks the smallest absolute deadline in microseconds.
    uint32_t i; uint64_t d=UDS_NO_DEADLINE;
    for (i=0;i<m->count;++i) {
        // Client contributing its protocol and keep-alive deadlines to the next wake.
        uds_client_t* c=m->clients[i];
        if (c->cancel_needed) d=0;
        if (c->phase==PH_QUEUED) d=minimum(d,maximum(c->next_try,c->next_allowed));
        if (c->phase!=PH_IDLE && c->phase!=PH_DONE) {
            d=minimum(d,c->total); d=minimum(d,c->response_deadline);
        }
        if (c->tx_pending && (c->phase!=PH_DONE || c->result.status>=0)) d=minimum(d,minimum(c->tx_deadline,c->total));
        if (c->phase==PH_QUEUED) d=minimum(d,c->tx_deadline);
        if (!busy(c) && nondefault(c) && c->config.keep_alive_mode==UDS_KEEP_ALIVE_PHYSICAL_SEQUENTIAL)
            d=minimum(d,maximum(c->keep_due,c->next_allowed));
    }
    for (i=0;i<m->group_count;++i) {
        // Functional group contributing an outstanding TX or a new send time.
        struct uds_functional* g=&m->groups[i];
        if (g->cancel_needed) d=0;
        else if (g->pending) { if (!g->failed) d=minimum(d,g->tx_deadline); }
        else {
            // Group target after member due times, P3 limits and retry pacing.
            uint64_t target=group_target(m,g);
            if (target!=UDS_NO_DEADLINE && g->tx_deadline) target=minimum(target,g->tx_deadline);
            d=minimum(d,target);
        }
    }
    return d;
}

/*
*********************************************************************************************************
*                                              process_once
* Description: Serialize scheduler ownership and service the lower layer before UDS timeouts.
* Parameters : m : [I/O] Manager whose state or lifetime changes.
*              from_worker : [I] Nonzero when invoked by the native worker.
* Return     : UDS_OK, UDS_E_STOPPED, UDS_E_BUSY or UDS_E_TRANSPORT.
* Notes      : The transport hook runs outside the state lock.
*********************************************************************************************************
*/
static uds_status_t process_once(uds_manager_t* m,int from_worker)
{
    // Index for client and group service passes.
    uint32_t i;
    // Transport pump return code, zero when no pump is installed.
    int32_t lower=0;
    uds_pc_lock(&m->lock);
    if (m->processing || (m->worker && !from_worker)) { uds_pc_unlock(&m->lock); return UDS_E_BUSY; }
    if (m->stopping) { uds_pc_unlock(&m->lock); return UDS_E_STOPPED; }
    m->sealed=1; m->processing=1;
    uds_pc_unlock(&m->lock);
    if (m->config.transport.process) lower=m->config.transport.process(m->config.transport.context);
    uds_pc_lock(&m->lock);
    if (lower) {
        m->fault=1;
        for (i=0;i<m->count;++i) {
            // Client whose outstanding transaction must terminate on a transport fault.
            uds_client_t* c=m->clients[i];
            if (c->phase==PH_DONE && c->tx_pending && c->result.status>=0) {
                c->result.status=UDS_E_TRANSPORT; c->result.transport_status=lower;
                c->status.desynchronized=1; c->status.session=0;
                uds_changed(m);
            } else finish(c,UDS_E_TRANSPORT,lower,uds_now(m),1);
        }
    }
    if (!m->fault) {
        for (i=0;i<m->count;++i) service_client(m,m->clients[i]);
        for (i=0;i<m->group_count;++i) service_group(m,&m->groups[i]);
    }
    m->processing=0;
    uds_pc_signal(&m->wake);
    uds_pc_unlock(&m->lock);
    return lower?UDS_E_TRANSPORT:UDS_OK;
}

/*
*********************************************************************************************************
*                                              worker_main
* Description: Process work and wait until the next deadline or a producer signal.
* Parameters : context : [I/O] Worker context maintained by the owner.
* Return     : None.
* Notes      : The generation check prevents sleeping across an event that arrived during processing.
*********************************************************************************************************
*/
static void worker_main(void* context)
{
    // Manager passed to the native thread at startup.
    uds_manager_t* m=context;
    for (;;) {
        // d combines UDS and transport deadlines. now is the clock sample. seq detects wakes during this
        // pass.
        // transport holds the lower-layer deadline, or UDS_NO_DEADLINE if no lower timer is armed.
        uint64_t d,now,seq,transport=UDS_NO_DEADLINE;
        uds_pc_lock(&m->lock);
        if (m->stopping || m->fault) { uds_pc_unlock(&m->lock); break; }
        seq=m->generation;
        uds_pc_unlock(&m->lock);
        (void)process_once(m,1);
        if (m->config.transport.next_deadline_us)
            transport=m->config.transport.next_deadline_us(m->config.transport.context);
        uds_pc_lock(&m->lock);
        if (m->stopping || m->fault) { uds_pc_unlock(&m->lock); break; }
        d=minimum(state_deadline(m),transport);
        now=uds_now(m);
        // A changed generation means a producer has already requested another pass. Do not sleep.
        if (seq==m->generation && d>now)
            uds_pc_worker_wait(&m->worker_wake,&m->wake,&m->lock,d==UDS_NO_DEADLINE?d:d-now);
        uds_pc_unlock(&m->lock);
    }
}

/* Public lifecycle and configuration. */

/*
*********************************************************************************************************
*                                       uds_manager_init_defaults
* Description: Clear the manager configuration and select a 1 ms admission retry interval.
* Parameters : cfg : [O] Manager configuration to initialize.
* Return     : None.
* Notes      : Assign the transport request callback before creation.
*********************************************************************************************************
*/
void UDS_CALL uds_manager_init_defaults(struct uds_manager_config_t* cfg)
{
    if (cfg) { memset(cfg,0,sizeof(*cfg)); cfg->retry_interval_ms=1; }
}

/*
*********************************************************************************************************
*                                        uds_client_init_defaults
* Description: Initialize client timing, capacities and policy defaults.
* Parameters : cfg : [O] Client configuration to initialize.
* Return     : None.
* Notes      : Choose a unique nonzero physical endpoint before creation.
*********************************************************************************************************
*/
void UDS_CALL uds_client_init_defaults(struct uds_client_config_t* cfg)
{
    // Timing substructure populated with initial host defaults.
    struct uds_timing_t* t;
    if (!cfg) return;
    memset(cfg,0,sizeof(*cfg)); t=&cfg->timing;
    t->p2_client_ms=100; t->p2_star_client_ms=5100;
    t->p6_client_ms=1000; t->p6_star_client_ms=6000;
    t->p3_client_phys_ms=100; t->p3_client_func_ms=100;
    t->s3_client_ms=2000; t->delta_p2_ms=50; t->delta_p2_star_ms=100;
    t->delta_p6_ms=950; t->delta_p6_star_ms=1000;
    t->tx_timeout_ms=10000; t->request_timeout_ms=60000;
    cfg->max_request_size=65536; cfg->max_response_size=65536;
}

/*
*********************************************************************************************************
*                                           uds_manager_create
* Description: Copy host hooks and initialize the manager's synchronization resources.
* Parameters : cfg : [I] Manager settings and borrowed callback addresses.
*              out : [O] New manager handle, cleared on failure.
* Return     : UDS_OK, UDS_E_INVALID or UDS_E_MEMORY.
* Notes      : Supply both transport scheduler hooks or leave both null. Keep callback contexts alive.
*********************************************************************************************************
*/
uds_status_t UDS_CALL uds_manager_create(const struct uds_manager_config_t* cfg,uds_manager_t** out)
{
    // Manager allocated here and returned only after all native resources are ready.
    uds_manager_t* m;
    if (!out) return UDS_E_INVALID;
    *out=NULL;
    if (!cfg || !cfg->transport.T_Data_request || !cfg->retry_interval_ms ||
        (!!cfg->transport.process!=!!cfg->transport.next_deadline_us)) return UDS_E_INVALID;
    m=calloc(1,sizeof(*m));
    if (!m) return UDS_E_MEMORY;
    m->config=*cfg;
    if (uds_pc_mutex_init(&m->lock)) { free(m); return UDS_E_MEMORY; }
    if (uds_pc_cond_init(&m->wake)) { uds_pc_mutex_destroy(&m->lock); free(m); return UDS_E_MEMORY; }
    if (uds_pc_worker_init(&m->worker_wake)) { uds_pc_cond_destroy(&m->wake); uds_pc_mutex_destroy(&m->lock); free(m); return UDS_E_MEMORY; }
    *out=m; return UDS_OK;
}

/*
*********************************************************************************************************
*                                           uds_client_create
* Description: Register an ECU and reserve independent request and response storage.
* Parameters : m : [I/O] Manager whose state or lifetime changes.
*              cfg : [I] Per-ECU timing, endpoint and buffer settings.
*              out : [O] New manager-owned client handle, cleared on failure.
* Return     : UDS_OK, UDS_E_INVALID, UDS_E_STATE or UDS_E_MEMORY.
* Notes      : Register every client before the first process call or worker start. The manager owns the
*              client.
*********************************************************************************************************
*/
uds_status_t UDS_CALL uds_client_create(uds_manager_t* m,const struct uds_client_config_t* cfg,uds_client_t** out)
{
    // c holds the new client. g points to an existing functional schedule, if any.
    uds_client_t* c; struct uds_functional* g;
    // Registration outcome, initially an argument or route error.
    uds_status_t rc=UDS_E_INVALID;
    if (!out) return rc;
    *out=NULL;
    if (!m || !cfg || !uds_timing_valid(&cfg->timing) || !cfg->physical_endpoint ||
        cfg->physical_endpoint==cfg->functional_endpoint || cfg->max_request_size<2 ||
        !cfg->max_response_size || cfg->keep_alive_mode>UDS_KEEP_ALIVE_FUNCTIONAL_CONCURRENT ||
        (cfg->keep_alive_mode==UDS_KEEP_ALIVE_FUNCTIONAL_CONCURRENT && !cfg->functional_endpoint)) return rc;
    uds_pc_lock(&m->lock);
    if (m->sealed || m->stopping) { rc=UDS_E_STATE; goto out; }
    if (m->count==UDS_MAX_CLIENTS || find_client(m,cfg->physical_endpoint) ||
        find_group(m,cfg->physical_endpoint) || (cfg->functional_endpoint && find_client(m,cfg->functional_endpoint))) goto out;
    g=find_group(m,cfg->functional_endpoint);
    if (cfg->functional_endpoint && !g && m->group_count==UDS_MAX_FUNCTIONAL) goto out;
    c=calloc(1,sizeof(*c));
    if (!c) { rc=UDS_E_MEMORY; goto out; }
    c->tx=malloc(cfg->max_request_size); c->rx=malloc(cfg->max_response_size);
    if (!c->tx || !c->rx) { free(c->tx); free(c->rx); free(c); rc=UDS_E_MEMORY; goto out; }
    c->manager=m; c->config=*cfg;
    c->keep_due=uds_after(uds_now(m),cfg->timing.s3_client_ms);
    if (cfg->functional_endpoint && !g) m->groups[m->group_count++].endpoint=cfg->functional_endpoint;
    m->clients[m->count++]=c; *out=c; rc=UDS_OK;
out:
    uds_pc_unlock(&m->lock); return rc;
}

/*
*********************************************************************************************************
*                                           uds_manager_start
* Description: Seal registration and start the native scheduler for this manager.
* Parameters : m : [I/O] Manager whose state or lifetime changes.
* Return     : UDS_OK, UDS_E_STATE, UDS_E_INVALID or UDS_E_MEMORY.
* Notes      : Requires at least one client. Do not call manual process with a running worker.
*********************************************************************************************************
*/
uds_status_t UDS_CALL uds_manager_start(uds_manager_t* m)
{
    // Worker launch result, including thread creation failure.
    uds_status_t rc=UDS_OK;
    if (!m) return UDS_E_INVALID;
    uds_pc_lock(&m->lock);
    if (m->sealed || m->stopping || m->worker || !m->count) rc=UDS_E_STATE;
    else {
        m->worker=1; m->sealed=1;
        if (uds_pc_thread_start(&m->thread,worker_main,m)) { m->worker=0; m->sealed=0; rc=UDS_E_MEMORY; }
    }
    uds_pc_unlock(&m->lock); return rc;
}

/*
*********************************************************************************************************
*                                            uds_manager_stop
* Description: Stop admission, finish outstanding user requests locally and join the worker.
* Parameters : m : [I/O] Manager whose state or lifetime changes.
* Return     : UDS_OK, UDS_E_INVALID or UDS_E_BUSY during a manual pass.
* Notes      : Call from the owner thread. Continue draining the transport before destroying this
*              manager.
*********************************************************************************************************
*/
uds_status_t UDS_CALL uds_manager_stop(uds_manager_t* m)
{
    // i visits each client. join captures thread ownership before releasing the lock.
    uint32_t i; uint8_t join;
    if (!m) return UDS_E_INVALID;
    uds_pc_lock(&m->lock);
    if (m->processing && !m->worker) { uds_pc_unlock(&m->lock); return UDS_E_BUSY; }
    m->stopping=1; join=m->worker;
    for (i=0;i<m->count;++i) {
        // Client being stopped, including a possible final response awaiting TX confirmation.
        uds_client_t* c=m->clients[i];
        if (c->phase==PH_DONE && c->tx_pending && c->result.status>=0) {
            c->result.status=UDS_E_STOPPED; c->status.desynchronized=1; c->status.session=0;
        } else finish(c,UDS_E_STOPPED,0,uds_now(m),1);
    }
    uds_changed(m); uds_pc_unlock(&m->lock);
    if (join) uds_pc_thread_join(m->thread);
    uds_pc_lock(&m->lock); m->worker=0; uds_pc_unlock(&m->lock);
    return UDS_OK;
}

/*
*********************************************************************************************************
*                                          uds_manager_destroy
* Description: Release the stopped manager, its clients and all client buffers.
* Parameters : m : [I/O] Manager whose state or lifetime changes.
* Return     : UDS_OK, UDS_E_INVALID or UDS_E_BUSY if work or TX loans remain.
* Notes      : Quiesce every producer and API caller first. All client handles expire on success.
*********************************************************************************************************
*/
uds_status_t UDS_CALL uds_manager_destroy(uds_manager_t* m)
{
    // Index for the ownership checks and memory release passes.
    uint32_t i;
    if (!m) return UDS_E_INVALID;
    uds_pc_lock(&m->lock);
    if (!m->stopping || m->worker || m->processing) goto busy_out;
    for (i=0;i<m->count;++i) if (m->clients[i]->tx_pending || m->clients[i]->submitting) goto busy_out;
    for (i=0;i<m->group_count;++i) if (m->groups[i].pending || m->groups[i].submitting) goto busy_out;
    uds_pc_unlock(&m->lock);
    for (i=0;i<m->count;++i) { free(m->clients[i]->tx); free(m->clients[i]->rx); free(m->clients[i]); }
    uds_pc_worker_destroy(&m->worker_wake); uds_pc_cond_destroy(&m->wake); uds_pc_mutex_destroy(&m->lock); free(m); return UDS_OK;
busy_out:
    uds_pc_unlock(&m->lock); return UDS_E_BUSY;
}

/*
*********************************************************************************************************
*                                          uds_manager_process
* Description: Run one nonblocking transport and UDS scheduling pass in manual mode.
* Parameters : m : [I/O] Manager whose state or lifetime changes.
* Return     : UDS_OK, UDS_E_BUSY, UDS_E_STOPPED, UDS_E_TRANSPORT or UDS_E_INVALID.
* Notes      : Use one scheduling owner. Pump timers even when no new frames arrive.
*********************************************************************************************************
*/
uds_status_t UDS_CALL uds_manager_process(uds_manager_t* m) { return m?process_once(m,0):UDS_E_INVALID; }

/*
*********************************************************************************************************
*                                      uds_manager_next_deadline_us
* Description: Inspect the earliest UDS deadline and, in idle manual mode, the transport deadline.
* Parameters : m : [I] Manager to inspect.
* Return     : Absolute microseconds, zero for immediate work, or UDS_NO_DEADLINE.
* Notes      : A newly admitted request or receive event can advance the deadline.
*********************************************************************************************************
*/
uint64_t UDS_CALL uds_manager_next_deadline_us(uds_manager_t* m)
{
    // d is the UDS deadline. query_transport permits a lower-layer query in idle manual mode.
    uint64_t d; int query_transport;
    if (!m) return UDS_NO_DEADLINE;
    uds_pc_lock(&m->lock);
    d=state_deadline(m); query_transport=!m->worker && !m->processing;
    uds_pc_unlock(&m->lock);
    if (query_transport && m->config.transport.next_deadline_us)
        d=minimum(d,m->config.transport.next_deadline_us(m->config.transport.context));
    return d;
}

/*
*********************************************************************************************************
*                                            uds_manager_wake
* Description: Signal a change so the worker can recompute its next deadline.
* Parameters : m : [I/O] Manager whose state or lifetime changes.
* Return     : None.
* Notes      : The hook schedules work without recursively running the state machine.
*********************************************************************************************************
*/
void UDS_CALL uds_manager_wake(uds_manager_t* m) { if (m) { uds_pc_lock(&m->lock); uds_changed(m); uds_pc_unlock(&m->lock); } }

/*
*********************************************************************************************************
*                                          uds_manager_clock_us
* Description: Read the manager clock or the native monotonic clock for a null context.
* Parameters : m : [I] Manager context or NULL for the platform clock.
* Return     : Monotonic microseconds.
* Notes      : Never configure this callback to call itself through the same manager.
*********************************************************************************************************
*/
uint64_t UDS_CALL uds_manager_clock_us(void* m) { return m?uds_now(m):uds_pc_now_us(); }

/*
*********************************************************************************************************
*                                         uds_client_set_timing
* Description: Replace the complete timing profile of an idle client and reschedule its keep-alive.
* Parameters : c : [I/O] Client whose transaction or session state changes.
*              t : [I] Complete client timing profile in milliseconds.
* Return     : UDS_OK, UDS_E_BUSY or UDS_E_INVALID.
* Notes      : Use get_timing first to retain fields that should stay unchanged.
*********************************************************************************************************
*/
uds_status_t UDS_CALL uds_client_set_timing(uds_client_t* c,const struct uds_timing_t* t)
{
    if (!c || !uds_timing_valid(t)) return UDS_E_INVALID;
    uds_pc_lock(&c->manager->lock);
    if (busy(c)) { uds_pc_unlock(&c->manager->lock); return UDS_E_BUSY; }
    c->config.timing=*t; c->keep_due=uds_after(uds_now(c->manager),t->s3_client_ms);
    uds_changed(c->manager); uds_pc_unlock(&c->manager->lock); return UDS_OK;
}

/*
*********************************************************************************************************
*                                         uds_client_get_timing
* Description: Copy the effective timing profile under the manager lock.
* Parameters : c : [I] Client to inspect.
*              t : [O] Snapshot of the effective timing profile.
* Return     : UDS_OK or UDS_E_INVALID.
* Notes      : Server-derived timing may differ from the original client configuration.
*********************************************************************************************************
*/
uds_status_t UDS_CALL uds_client_get_timing(uds_client_t* c,struct uds_timing_t* t)
{
    if (!c || !t) return UDS_E_INVALID;
    uds_pc_lock(&c->manager->lock); *t=c->config.timing; uds_pc_unlock(&c->manager->lock); return UDS_OK;
}

/*
*********************************************************************************************************
*                                       uds_client_set_keep_alive
* Description: Change the keep-alive policy and reset the next due time.
* Parameters : c : [I/O] Client whose transaction or session state changes.
*              mode : [I] Disabled, physical sequential or functional concurrent mode.
* Return     : UDS_OK, UDS_E_INVALID or UDS_E_BUSY.
* Notes      : Concurrent mode requires a configured functional endpoint and a known non-default session
*              to transmit.
*********************************************************************************************************
*/
uds_status_t UDS_CALL uds_client_set_keep_alive(uds_client_t* c,uint32_t mode)
{
    if (!c || mode>UDS_KEEP_ALIVE_FUNCTIONAL_CONCURRENT ||
        (mode==UDS_KEEP_ALIVE_FUNCTIONAL_CONCURRENT && !c->config.functional_endpoint)) return UDS_E_INVALID;
    uds_pc_lock(&c->manager->lock);
    if (busy(c)) { uds_pc_unlock(&c->manager->lock); return UDS_E_BUSY; }
    c->config.keep_alive_mode=mode;
    c->keep_due=uds_after(uds_now(c->manager),c->config.timing.s3_client_ms);
    uds_changed(c->manager); uds_pc_unlock(&c->manager->lock); return UDS_OK;
}

/*
*********************************************************************************************************
*                                         uds_client_set_session
* Description: Record a session already established by the application and clear cached server values.
* Parameters : c : [I/O] Client whose transaction or session state changes.
*              session : [I] Session type from 0 to 127, with zero indicating unknown.
* Return     : UDS_OK, UDS_E_INVALID or UDS_E_BUSY.
* Notes      : This operation sends no diagnostic request and does not restore earlier client timing.
*********************************************************************************************************
*/
uds_status_t UDS_CALL uds_client_set_session(uds_client_t* c,uint32_t session)
{
    if (!c || session>0x7f) return UDS_E_INVALID;
    uds_pc_lock(&c->manager->lock);
    if (busy(c) || c->status.desynchronized) { uds_pc_unlock(&c->manager->lock); return UDS_E_BUSY; }
    c->status.session=session; c->status.server_p2_ms=0; c->status.server_p2_star_ms=0;
    c->keep_due=uds_after(uds_now(c->manager),c->config.timing.s3_client_ms);
    uds_changed(c->manager); uds_pc_unlock(&c->manager->lock); return UDS_OK;
}

/*
*********************************************************************************************************
*                                         uds_client_get_status
* Description: Read a synchronized snapshot of transaction, session and keep-alive state.
* Parameters : c : [I] Client to inspect.
*              s : [O] Client state and diagnostic counters.
* Return     : UDS_OK or UDS_E_INVALID.
* Notes      : Read result_ready separately from active. An error can be available before a late TX
*              confirmation.
*********************************************************************************************************
*/
uds_status_t UDS_CALL uds_client_get_status(uds_client_t* c,struct uds_client_status_t* s)
{
    if (!c || !s) return UDS_E_INVALID;
    uds_pc_lock(&c->manager->lock); *s=c->status;
    s->active=(uint32_t)(c->tx_pending || c->submitting || (c->phase!=PH_IDLE && c->phase!=PH_DONE));
    s->result_ready=(uint32_t)ready(c); s->pending_count=c->result.pending_count;
    uds_pc_unlock(&c->manager->lock); return UDS_OK;
}

/*
*********************************************************************************************************
*                                           uds_client_recover
* Description: Clear local desynchronization and invalidate the cached session and server values.
* Parameters : c : [I/O] Client whose transaction or session state changes.
* Return     : UDS_OK, UDS_E_BUSY or UDS_E_INVALID.
* Notes      : Call only after draining late replies and checking the ECU state. This routine does not
*              flush the bus.
*********************************************************************************************************
*/
uds_status_t UDS_CALL uds_client_recover(uds_client_t* c)
{
    if (!c) return UDS_E_INVALID;
    uds_pc_lock(&c->manager->lock);
    if (busy(c)) { uds_pc_unlock(&c->manager->lock); return UDS_E_BUSY; }
    c->status.desynchronized=0; c->status.session=0;
    c->status.server_p2_ms=0; c->status.server_p2_star_ms=0;
    uds_changed(c->manager); uds_pc_unlock(&c->manager->lock); return UDS_OK;
}

/*
*********************************************************************************************************
*                                        uds_client_request_async
* Description: Copy a physical request and queue one transaction for the client.
* Parameters : c : [I/O] Client whose transaction or session state changes.
*              req : [I] Request bytes including the service identifier.
*              n : [I] Payload length in bytes.
*              opt : [I] Optional echo, suppression and transaction timeout settings, or NULL.
*              id : [O] Optional destination for the local transaction token.
* Return     : UDS_OK on admission, or a negative status before transmission.
* Notes      : The optional local token tracks TX confirmation only. Consume the result before reusing
*              the client.
*********************************************************************************************************
*/
uds_status_t UDS_CALL uds_client_request_async(uds_client_t* c,const uint8_t* req,uint32_t n,
    const struct uds_request_options_t* opt,uint64_t* id)
{
    // Local request policy, zero-initialized when options are absent.
    struct uds_request_options_t o={0,0,0};
    // m owns the client lock. rc reports whether this request was admitted.
    uds_manager_t* m; uds_status_t rc=UDS_OK;
    if (!c || !req || !n || n>c->config.max_request_size || req[0]>0xbf || req[0]==0x7f) return UDS_E_INVALID;
    if (opt) o=*opt;
    if (o.echo_len>=n || (o.flags&~(UDS_REQUEST_SUPPRESS_POSITIVE|UDS_REQUEST_MASK_SUBFUNCTION|
        UDS_REQUEST_FUNCTIONAL))) return UDS_E_INVALID;
    if ((o.flags&UDS_REQUEST_FUNCTIONAL) && !c->config.functional_endpoint) return UDS_E_INVALID;
    if ((req[0]==0x10 || req[0]==0x11 || req[0]==0x3e) && n<2) return UDS_E_INVALID;
    m=c->manager; uds_pc_lock(&m->lock);
    if (m->stopping || m->fault) rc=UDS_E_STOPPED;
    else if (c->status.desynchronized) rc=UDS_E_DESYNC;
    else if (busy(c)) rc=UDS_E_BUSY;
    else if (req[0]==0x3e && c->config.keep_alive_mode==UDS_KEEP_ALIVE_FUNCTIONAL_CONCURRENT) rc=UDS_E_STATE;
    else {
        // Never submit two copies of the same broadcast on behalf of different clients.
        if (o.flags&UDS_REQUEST_FUNCTIONAL) {
            uint32_t i;
            for (i=0;i<m->count;++i) {
                uds_client_t* peer=m->clients[i];
                if (peer!=c && peer->config.functional_endpoint==c->config.functional_endpoint &&
                    (peer->options.flags&UDS_REQUEST_FUNCTIONAL) && busy(peer)) {
                    uds_pc_unlock(&m->lock);
                    return UDS_E_BUSY;
                }
            }
        }
        begin(c,req,n,&o,uds_now(m),0);
        if (id) *id=c->token;
    }
    uds_pc_unlock(&m->lock); return rc;
}

/*
*********************************************************************************************************
*                                            uds_client_wait
* Description: Wait for a user transaction to become readable without consuming its result.
* Parameters : c : [I] Client to inspect.
*              wait_ms : [I] Wait limit in milliseconds, or UINT32_MAX for an indefinite wait.
* Return     : UDS_OK when ready, UDS_E_WAIT_TIMEOUT, UDS_E_STATE or UDS_E_INVALID.
* Notes      : A caller wait timeout leaves the transaction active. Another thread must service the
*              manager.
*********************************************************************************************************
*/
uds_status_t UDS_CALL uds_client_wait(uds_client_t* c,uint32_t wait_ms)
{
    // end is the caller's absolute wait limit. now uses the native clock even during a virtual protocol
    // test.
    uint64_t end,now;
    // Manager supplying the condition variable and state lock.
    uds_manager_t* m;
    if (!c) return UDS_E_INVALID;
    m=c->manager;
    end=wait_ms==UINT32_MAX?UDS_NO_DEADLINE:uds_after(uds_pc_now_us(),wait_ms);
    uds_pc_lock(&m->lock);
    while (!ready(c)) {
        if (c->phase==PH_IDLE || c->internal || c->consumed) { uds_pc_unlock(&m->lock); return UDS_E_STATE; }
        now=uds_pc_now_us();
        if (now>=end) { uds_pc_unlock(&m->lock); return UDS_E_WAIT_TIMEOUT; }
        uds_pc_wait(&m->wake,&m->lock,end==UDS_NO_DEADLINE?end:end-now);
    }
    uds_pc_unlock(&m->lock); return UDS_OK;
}

/*
*********************************************************************************************************
*                                         uds_client_get_result
* Description: Copy a completed transaction's metadata and retained payload to the caller.
* Parameters : c : [I/O] Client whose transaction or session state changes.
*              resp : [O] Destination for the final response, nullable only with zero capacity.
*              cap : [I] Available response buffer bytes.
*              result : [O] Terminal metadata, including required response length and NRC.
* Return     : Transaction status, UDS_PENDING, UDS_E_BUFFER or UDS_E_INVALID.
* Notes      : If the caller buffer is too small, retry with result.response_len bytes. Internal overflow
*              has no retained PDU.
*********************************************************************************************************
*/
uds_status_t UDS_CALL uds_client_get_result(uds_client_t* c,uint8_t* resp,uint32_t cap,struct uds_result_t* result)
{
    // Final transaction status retained across result consumption.
    uds_status_t rc;
    if (!c || !result || (!resp && cap)) return UDS_E_INVALID;
    uds_pc_lock(&c->manager->lock);
    if (!ready(c)) { uds_pc_unlock(&c->manager->lock); return UDS_PENDING; }
    *result=c->result;
    // A short output buffer leaves the saved PDU available for a larger retry.
    if (cap<c->stored_len) { uds_pc_unlock(&c->manager->lock); return UDS_E_BUFFER; }
    if (c->stored_len) memcpy(resp,c->rx,c->stored_len);
    rc=c->result.status; c->consumed=1;
    settle(c,uds_now(c->manager));
    uds_changed(c->manager); uds_pc_unlock(&c->manager->lock); return rc;
}

/*
*********************************************************************************************************
*                                           uds_client_request
* Description: Queue a physical request, wait for completion and retrieve the final result.
* Parameters : c : [I/O] Client whose transaction or session state changes.
*              req : [I] Request bytes including the service identifier.
*              n : [I] Payload length in bytes.
*              opt : [I] Optional echo, suppression and transaction timeout settings, or NULL.
*              resp : [O] Destination for the final response, nullable only with zero capacity.
*              cap : [I] Available response buffer bytes.
*              result : [O] Terminal metadata, including required response length and NRC.
* Return     : Final transaction status or a negative admission, wait or copy error.
* Notes      : Requires a running worker. Early admission errors need not write the result. Never block
*              the worker here.
*********************************************************************************************************
*/
uds_status_t UDS_CALL uds_client_request(uds_client_t* c,const uint8_t* req,uint32_t n,
    const struct uds_request_options_t* opt,uint8_t* resp,uint32_t cap,struct uds_result_t* result)
{
    // Status propagated through admission, waiting and result retrieval.
    uds_status_t rc;
    if (!c || !result || (!resp && cap)) return UDS_E_INVALID;
    uds_pc_lock(&c->manager->lock);
    if (!c->manager->worker || c->manager->fault || c->manager->stopping) {
        uds_pc_unlock(&c->manager->lock); return UDS_E_STATE;
    }
    uds_pc_unlock(&c->manager->lock);
    rc=uds_client_request_async(c,req,n,opt,NULL);
    if (rc!=UDS_OK) return rc;
    rc=uds_client_wait(c,UINT32_MAX);
    return rc==UDS_OK?uds_client_get_result(c,resp,cap,result):rc;
}

/*
*********************************************************************************************************
*                                           uds_client_cancel
* Description: Cancel the current application transaction and notify waiting callers.
* Parameters : c : [I/O] Client whose transaction or session state changes.
* Return     : UDS_OK, UDS_E_STATE or UDS_E_INVALID.
* Notes      : Collect the cancellation result. A submitted request can still execute at the ECU.
*********************************************************************************************************
*/
uds_status_t UDS_CALL uds_client_cancel(uds_client_t* c)
{
    if (!c) return UDS_E_INVALID;
    uds_pc_lock(&c->manager->lock);
    if (c->phase==PH_IDLE || c->phase==PH_DONE || c->internal) {
        uds_pc_unlock(&c->manager->lock); return UDS_E_STATE;
    }
    finish(c,UDS_E_CANCELLED,0,uds_now(c->manager),c->phase!=PH_QUEUED);
    uds_pc_unlock(&c->manager->lock); return UDS_OK;
}
