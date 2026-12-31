/*
*********************************************************************************************************
*                                        test_loopback.c
* Description: Regression test: Loopback.
*********************************************************************************************************
*/
#include "test_shutdown.h"
#include "can_iso_tp_private.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

// State, buffers and transport handles for one simulated endpoint.
struct endpoint {
	struct can_iso_tp_manager_t manager; // Manager instance for the simulated or active CAN bus.
	struct can_iso_tp_link_t link; // Native logical channel storage.
	struct can_iso_tp_physical_t physical; // Physical transmit and receive context associated with the channel.
	struct endpoint* peer; // Loopback endpoint state.
	uint8_t tx[8192]; // Transmit context or transmit test buffer.
	uint8_t rx[8192]; // Receive context or receive test buffer.
	uint8_t received[8192]; // Received payload or count recorded by the fixture.
	unsigned confirmations /* Recorded transmit confirmation count. */, indications /* Recorded receive indication count. */, ffs /* Number of recorded FirstFrame indications. */;
	uint32_t length; // Length of the N-SDU or associated data range in bytes.
};
static struct endpoint a /* Loopback endpoint state. */,b /* Loopback endpoint state. */;
static uint64_t now_us; // Current monotonic or simulated clock sample in microseconds.
/*
*********************************************************************************************************
*                                        clock_us
* Description: Return the simulated monotonic clock used by the test or example.
* Parameters : arg : [I] Opaque context passed to the callback or thread.
* Return     : Current simulated time in microseconds.
* Notes      : None.
*********************************************************************************************************
*/
static uint64_t TP_CALL clock_us(void* arg){(void)arg;return now_us;}
/*
*********************************************************************************************************
*                                        endpoint
* Description: Recover the application endpoint associated with the supplied link.
* Parameters : p : [I] Logical channel handle associated with an endpoint.
* Return     : Pointer to the corresponding endpoint fixture.
* Notes      : None.
*********************************************************************************************************
*/
static struct endpoint* endpoint(can_iso_tp_link_t* p){return p->config.user_context;}
/*
*********************************************************************************************************
*                                        send
* Description: Deliver a frame to the loopback peer and confirm its transmission.
* Parameters : p : [I] Logical channel handle associated with an endpoint.
*              msg : [I] CAN frame associated with the operation.
*              token : [I] Unique token for the submitted CAN frame.
*              deadline_us : [I] Absolute deadline in microseconds.
* Return     : A simulated TP_DL submission result.
* Notes      : None.
*********************************************************************************************************
*/
static tp_dl_result_t TP_CALL send(can_iso_tp_link_t* p,const struct tp_can_frame_t* msg,uint64_t token, uint64_t deadline_us)
{
	(void)deadline_us;
	struct endpoint* e=endpoint(p); // Loopback endpoint state.
	//Deliberately deliver the frame to the peer before reporting confirmation.
	assert(can_iso_tp_L_Data_indication(&e->peer->link,msg)==TP_STATUS_OK);
	assert(can_iso_tp_L_Data_confirm(p,msg,0,token)==TP_STATUS_OK);
	return TP_DL_OK;
}
/*
*********************************************************************************************************
*                                        tx_done
* Description: Record and verify the final N-SDU transmission result in the application fixture.
* Parameters : p : [I] Logical channel handle associated with an endpoint.
*              addressing_type : [I] Physical or functional addressing lane.
*              data : [I] N-SDU payload bytes.
*              size : [I] Payload or storage size in bytes.
*              result : [I] Final N-SDU transport result.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void TP_CALL tx_done(can_iso_tp_link_t* p,tp_addressing_type_t addressing_type,const uint8_t* data,uint32_t size,tp_result_t result)
{
	struct endpoint* e=endpoint(p); // Loopback endpoint state.
	assert(addressing_type==0&&data==e->tx&&size>0&&result==N_OK);e->confirmations++;
}
/*
*********************************************************************************************************
*                                        rx_done
* Description: Record or verify the received N-SDU and its final transport result.
* Parameters : p : [I] Logical channel handle associated with an endpoint.
*              data : [I] N-SDU payload bytes.
*              size : [I] Payload or storage size in bytes.
*              result : [I] Final N-SDU transport result.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void TP_CALL rx_done(can_iso_tp_link_t* p,const uint8_t* data,uint32_t size,tp_result_t result)
{
	struct endpoint* e=endpoint(p); // Loopback endpoint state.
	assert(size<=sizeof(e->received)&&result==N_OK);
	memcpy(e->received,data,size);e->length=size;e->indications++;
}
/*
*********************************************************************************************************
*                                        ff_done
* Description: Record the accepted FirstFrame indication and its announced size.
* Parameters : p : [I] Logical channel handle associated with an endpoint.
*              size : [I] Payload or storage size in bytes.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void TP_CALL ff_done(can_iso_tp_link_t* p,uint32_t size){(void)size;endpoint(p)->ffs++;}
/*
*********************************************************************************************************
*                                        init
* Description: Initialize a loopback endpoint and configure its connection to a peer.
* Parameters : e : [I/O] Application endpoint fixture.
*              peer : [I/O] Peer loopback endpoint.
*              fd : [I] Nonzero to select CAN FD.
*              dlc : [I] CAN data length code.
*              bs : [I] FlowControl block size.
*              st : [I] Encoded STmin separation time.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void init(struct endpoint* e,struct endpoint* peer,int fd,uint8_t dlc,uint8_t bs,uint8_t st)
{
	struct can_iso_tp_init_t c; // Channel initialization settings.
	struct can_iso_tp_manager_init_t m={0}; // Manager initialization settings.
	unsigned i; // Iteration index for the current loop.
	if(e->manager.init_magic)assert(test_shutdown(&e->manager)==TP_STATUS_OK);
	memset(e,0,sizeof(*e));e->peer=peer;
	for(i=0;i<sizeof(e->tx);i++) e->tx[i]=(uint8_t)(i*17+(e==&a?31:137));
	can_iso_tp_init_defaults(&c);c.user_context=e;
	c.address.physical_tx_id.id=e==&a?0x18da10f1:0x18daf110;
	c.address.physical_rx_id.id=e==&a?0x18daf110:0x18da10f1;
	c.address.physical_tx_id.is_extended=c.address.physical_rx_id.is_extended=1;
	c.address.physical_tx_id.is_fd=c.address.physical_rx_id.is_fd=fd;c.address.channel_mode = TP_CHANNEL_PHYSICAL_ONLY;c.flow_control.tx_dlc=dlc;
	c.rx_buffer=e->rx;c.rx_buffer_capacity=sizeof(e->rx);
	m.L_Data_request=send;m.get_time_us=clock_us;
	c.callbacks.N_USData_confirm=tx_done;c.callbacks.N_USData_indication=rx_done;
	c.callbacks.N_USData_FF_indication=ff_done;
	c.flow_control.fc_bs=bs;c.flow_control.stmin_code=st;
	assert(can_iso_tp_manager_create(&e->manager,&m)==TP_STATUS_OK);
	assert(can_iso_tp_manager_add_channel(&e->manager,0,&e->link,&e->physical,&c)==TP_STATUS_OK);
}
/*
*********************************************************************************************************
*                                        run_pair
* Description: Exchange N-SDUs between loopback peers under the supplied CAN format and frame sizes.
* Parameters : fd : [I] Nonzero to select CAN FD.
*              dlc_a : [I] Maximum transmit DLC for endpoint A.
*              dlc_b : [I] Maximum transmit DLC for endpoint B.
*              len_a : [I] N-SDU length sent by endpoint A.
*              len_b : [I] N-SDU length sent by endpoint B.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void run_pair(int fd,uint8_t dlc_a,uint8_t dlc_b,uint32_t len_a,uint32_t len_b)
{
	unsigned i; // Iteration index for the current loop.
	now_us=123456789;
	init(&a,&b,fd,dlc_a,3,0xf3);
	init(&b,&a,fd,dlc_b,7,0xf1);
	assert(can_iso_tp_N_USData_request(&a.link,0,a.tx,len_a)==TP_STATUS_OK);
	assert(can_iso_tp_N_USData_request(&b.link,0,b.tx,len_b)==TP_STATUS_OK);
	for(i=0;i<50000&&(!a.confirmations||!b.confirmations);i++)
	{
		now_us+=100;
		assert(can_iso_tp_manager_process(&a.manager)==TP_STATUS_OK);
		assert(can_iso_tp_manager_process(&b.manager)==TP_STATUS_OK);
	}
	assert(a.confirmations==1&&b.confirmations==1&&a.indications==1&&b.indications==1);
	assert(a.ffs==1&&b.ffs==1);
	assert(a.length==len_b&&b.length==len_a);
	assert(!memcmp(a.received,b.tx,len_b)&&!memcmp(b.received,a.tx,len_a));
	printf("PASS full duplex %s, TX_DLC %u/%u, %u/%u bytes\n",fd?"CAN FD":"CAN CC",dlc_a,dlc_b,len_a,len_b);
}
/*
*********************************************************************************************************
*                                        main
* Description: Exercise bidirectional segmented loopback transfers.
* Parameters : None.
* Return     : Zero on successful completion; nonzero on reported failure.
* Notes      : None.
*********************************************************************************************************
*/
int main(void)
{
	run_pair(0,8,8,4096,8192);
	run_pair(0,8,8,4095,4096);
#ifdef SUPPORT_CAN_FD
	run_pair(1,15,9,4096,8192);
	run_pair(1,15,15,4095,4096);
	run_pair(1,12,14,2049,3001);
	for(unsigned dlc /* CAN data length code. */=8;dlc<=15;dlc++)
		run_pair(1,(uint8_t)dlc,(uint8_t)dlc,129,130);
#endif
	assert(test_shutdown(&a.manager)==TP_STATUS_OK);
	assert(test_shutdown(&b.manager)==TP_STATUS_OK);
	return 0;
}
