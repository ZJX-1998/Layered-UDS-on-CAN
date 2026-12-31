/*
*********************************************************************************************************
*                                             uds_session.c
* Description: Session tracking and derivation of client response and spacing budgets.
*********************************************************************************************************
*/
#include "uds_internal.h"

/* Convert a server timing record without conflating server and client limits. */

/*
*********************************************************************************************************
*                                                 add_ms
* Description: Combine ECU timing with the configured network allowance.
* Parameters : a : [I] First comparison or arithmetic operand.
*              b : [I] Second operand in the same units.
* Return     : Sum in milliseconds, saturated at UINT32_MAX.
* Notes      : None.
*********************************************************************************************************
*/
static uint32_t add_ms(uint32_t a, uint32_t b)
{
    return a > UINT32_MAX-b ? UINT32_MAX : a+b;
}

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
static uint32_t maximum(uint32_t a, uint32_t b) { return a>b?a:b; }

/*
*********************************************************************************************************
*                                            uds_timing_valid
* Description: Validate nonzero budgets, defined timing modes and the known S3 limit.
* Parameters : t : [I] Complete client timing profile in milliseconds.
* Return     : Nonzero for a usable profile.
* Notes      : Zero overall timeout or pending limit disables that specific limit.
*********************************************************************************************************
*/
int uds_timing_valid(const struct uds_timing_t* t)
{
    return t && t->p2_client_ms && t->p2_star_client_ms &&
        t->p6_client_ms && t->p6_star_client_ms && t->p3_client_phys_ms &&
        t->p3_client_func_ms && t->s3_client_ms && t->tx_timeout_ms &&
        t->timing_mode <= UDS_TIMING_FROM_SERVER &&
        t->response_mode <= UDS_RESPONSE_COMPLETE &&
        (!t->s3_server_ms || t->s3_client_ms < t->s3_server_ms);
}

/*
*********************************************************************************************************
*                                              uds_p3_phys
* Description: Calculate the physical no-positive-response guard.
* Parameters : c : [I] Client to inspect.
* Return     : Larger of physical P3 and the initial P2 or P6 budget, in milliseconds.
* Notes      : None.
*********************************************************************************************************
*/
uint32_t uds_p3_phys(const uds_client_t* c)
{
    // Current timing profile used to enforce the guard for this response mode.
    const struct uds_timing_t* t=&c->config.timing;
    return maximum(t->p3_client_phys_ms,
        t->response_mode==UDS_RESPONSE_START?t->p2_client_ms:t->p6_client_ms);
}

/*
*********************************************************************************************************
*                                              uds_p3_func
* Description: Calculate one client's contribution to the shared functional guard.
* Parameters : c : [I] Client to inspect.
* Return     : Larger of functional P3 and the initial P2 or P6 budget, in milliseconds.
* Notes      : None.
*********************************************************************************************************
*/
uint32_t uds_p3_func(const uds_client_t* c)
{
    // Current timing profile used to enforce the guard for this response mode.
    const struct uds_timing_t* t=&c->config.timing;
    return maximum(t->p3_client_func_ms,
        t->response_mode==UDS_RESPONSE_START?t->p2_client_ms:t->p6_client_ms);
}

/*
*********************************************************************************************************
*                                           uds_apply_session
* Description: Update cached session information on a confirmed 0x50 or 0x51 response.
* Parameters : c : [I/O] Client whose transaction or session state changes.
*              p : [I] Borrowed incoming PDU bytes, potentially absent on transport error.
*              n : [I] Payload length in bytes.
*              now : [I] Current monotonic timestamp in microseconds.
* Return     : None.
* Notes      : Decode big-endian P2 in milliseconds and P2* in 10 ms steps. Only automatic mode updates
*              client timing.
*********************************************************************************************************
*/
void uds_apply_session(uds_client_t* c, const uint8_t* p, uint32_t n, uint64_t now)
{
    // Effective client settings updated only for usable automatic server timing.
    struct uds_timing_t* t=&c->config.timing;
    if (c->tx[0]==0x10 && c->tx_len>=2 && n>=2 &&
        p[0]==0x50 && p[1]==(c->tx[1]&0x7fu)) {
        c->status.session=p[1];
        c->status.server_p2_ms=0;
        c->status.server_p2_star_ms=0;
        if (n==6) {
            // P2ServerMax decoded from two big-endian bytes in milliseconds.
            uint32_t p2=((uint32_t)p[2]<<8)|p[3];
            // P2*ServerMax converted from 10 ms units to milliseconds.
            uint32_t star=(((uint32_t)p[4]<<8)|p[5])*10u;
            c->status.server_p2_ms=p2;
            c->status.server_p2_star_ms=star;
            if (t->timing_mode==UDS_TIMING_FROM_SERVER && p2 && star) {
                t->p2_client_ms=add_ms(p2,t->delta_p2_ms);
                t->p2_star_client_ms=add_ms(star,t->delta_p2_star_ms);
                t->p6_client_ms=add_ms(p2,t->delta_p6_ms);
                t->p6_star_client_ms=add_ms(star,t->delta_p6_star_ms);
            }
        }
        c->keep_due=uds_after(now,t->s3_client_ms);
    } else if (c->tx[0]==0x11 && n>=2 && c->tx_len>=2 &&
        p[0]==0x51 && p[1]==(c->tx[1]&0x7fu)) {
        c->status.session=0;
        c->status.server_p2_ms=0;
        c->status.server_p2_star_ms=0;
    }
}
