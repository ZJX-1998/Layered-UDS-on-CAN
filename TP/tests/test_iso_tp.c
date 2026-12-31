/*
*********************************************************************************************************
*                                        test_iso_tp.c
* Description: Regression test: Iso tp.
*********************************************************************************************************
*/
#include "test_shutdown.h"
#include "can_iso_tp_private.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static struct can_iso_tp_manager_t manager; // Manager instance for the simulated or active CAN bus.
static struct can_iso_tp_link_t link; // Native logical channel storage.
static struct can_iso_tp_physical_t physical; // Physical transmit and receive context associated with the channel.
static struct tp_can_frame_t sent; // Captured outgoing CAN frame.
static uint64_t now_us /* Current monotonic or simulated clock sample in microseconds. */, sent_token /* Token of the captured outgoing CAN frame. */;
static unsigned sends /* Number of accepted simulated outgoing frames. */, attempts /* Number of simulated driver submission attempts. */, tx_count /* Number of recorded transmit completion callbacks. */, rx_count /* Number of receive indications recorded by the fixture. */, ff_count /* Number of accepted FirstFrame notifications. */;
static int tx_result /* Most recent final transmit result. */, rx_result /* Most recent final receive result. */, ready /* Current readiness value returned by the receive callback. */, reject /* Flag or DL result used to simulate driver rejection. */, mode /* Selected transport or test configuration mode. */;
static uint32_t rx_length /* Total or last received N-SDU byte count. */, ff_length /* Announced length from the last FirstFrame notification. */;
static uint8_t rx_buffer /* Caller-owned receive reassembly buffer. */[10000], tx_buff /* Application-owned transmit payload storage. */[10000], received /* Received payload or count recorded by the fixture. */[10000];
static unsigned tests; // Count of passed test cases.

// Increment the passed-case counter and print s [I], the test description.
#define PASS(s) do{++tests; puts("PASS " s);}while(0)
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
*                                        tx_done
* Description: Record and verify the final N-SDU transmission result in the application fixture.
* Parameters : l : [I] Logical channel handle.
*              addressing_type : [I] Physical or functional addressing lane.
*              data : [I] N-SDU payload bytes.
*              size : [I] Payload or storage size in bytes.
*              res : [I] Final N-SDU transport result.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void TP_CALL tx_done(can_iso_tp_link_t* l, tp_addressing_type_t addressing_type, const uint8_t* data, uint32_t size, tp_result_t res)
{
	assert(addressing_type <= 1 && data == tx_buff && size > 0); tx_count++; tx_result = res;
	if (mode == 4 && tx_count == 1)
		assert(can_iso_tp_N_USData_request(l, 0, tx_buff, 2) == TP_STATUS_OK);
}
/*
*********************************************************************************************************
*                                        rx_done
* Description: Record or verify the received N-SDU and its final transport result.
* Parameters : l : [I] Logical channel handle.
*              data : [I] N-SDU payload bytes.
*              size : [I] Payload or storage size in bytes.
*              res : [I] Final N-SDU transport result.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void TP_CALL rx_done(can_iso_tp_link_t* l, const uint8_t* data, uint32_t size, tp_result_t res)
{
	(void)l; rx_count++; rx_result = res; rx_length = size;
	assert(size <= sizeof(received));
	if (size) memcpy(received,data,size);
}
/*
*********************************************************************************************************
*                                        ff_done
* Description: Record the accepted FirstFrame indication and its announced size.
* Parameters : l : [I] Logical channel handle.
*              size : [I] Payload or storage size in bytes.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void TP_CALL ff_done(can_iso_tp_link_t* l, uint32_t size){(void)l;ff_count++;ff_length=size;}
/*
*********************************************************************************************************
*                                        rx_ready
* Description: Return the test-controlled receive buffer readiness state.
* Parameters : l : [I] Logical channel handle.
*              remain : [I] Remaining receive payload byte count.
* Return     : The configured readiness result (positive, zero or negative).
* Notes      : None.
*********************************************************************************************************
*/
static int TP_CALL rx_ready(can_iso_tp_link_t* l, uint32_t remain){(void)l;assert(remain);return ready;}
/*
*********************************************************************************************************
*                                        incoming
* Description: Construct and inject a received CAN frame into the fixture.
* Parameters : pci : [I] First data byte containing the PCI.
*              b1 : [I] Second byte of the CAN data field.
*              b2 : [I] Third byte of the CAN data field.
*              dlc : [I] CAN data length code.
* Return     : The fixture's frame-admission result.
* Notes      : None.
*********************************************************************************************************
*/
static int incoming(uint8_t pci, uint8_t b1, uint8_t b2, uint8_t dlc)
{
	struct tp_can_frame_t m = {0}; // CAN frame used for the current operation.
	m.id = link.config.address.physical_rx_id; m.dlc = dlc;
	m.data[0] = pci; m.data[1] = b1; m.data[2] = b2;
	return can_iso_tp_L_Data_indication(&link,&m);
}
/*
*********************************************************************************************************
*                                        send_frame_ex
* Description: Capture an outgoing frame and simulate configured DL acceptance or rejection.
* Parameters : l : [I] Logical channel handle.
*              m : [I] CAN frame to submit.
*              token : [I] Unique token for the submitted CAN frame.
*              deadline_us : [I] Absolute deadline in microseconds.
* Return     : A simulated TP_DL submission result.
* Notes      : None.
*********************************************************************************************************
*/
static tp_dl_result_t TP_CALL send_frame_ex(can_iso_tp_link_t* l, const struct tp_can_frame_t* m, uint64_t token, uint64_t deadline_us)
{
	(void)deadline_us;
	unsigned i; // Iteration index for the current loop.
	attempts++;
	if (reject) return TP_DL_BUSY;
	sent = *m; sent_token = token; sends++;
	if (mode == 1 && (m->data[0]>>4) == 1)
	{
		assert(incoming(0x30,0,0,8) == TP_STATUS_OK);
		assert(can_iso_tp_L_Data_confirm(l,m,0,token) == TP_STATUS_OK);
	}
	if ((mode == 2 || mode == 3) && m->data[0] == 0x30)
	{
		if (mode == 2)
		{
			assert(incoming(0x21,1,2,8) == TP_STATUS_OK);
			assert(incoming(0x22,3,4,8) == TP_STATUS_OK);
#if ISO_TP_MAX_EVENTS >= 3
			assert(can_iso_tp_L_Data_confirm(l,m,0,token) == TP_STATUS_OK);
#endif
			//With the minimum two-slot queue, report confirmation after the callback returns.
		}
		else
		{
			for (i=0;i<ISO_TP_MAX_EVENTS;i++)
				assert(incoming(0x21,1,2,8) == TP_STATUS_OK);
			assert(incoming(0x21,1,2,8) != TP_STATUS_OK);
		}
	}
	return TP_DL_OK;
}
/*
*********************************************************************************************************
*                                        config
* Description: Construct the channel configuration used by the test fixture.
* Parameters : None.
* Return     : Initialized channel configuration.
* Notes      : None.
*********************************************************************************************************
*/
static struct can_iso_tp_init_t config(void)
{
	struct can_iso_tp_init_t c; // Channel initialization settings.
	can_iso_tp_init_defaults(&c);
	c.address.channel_mode = TP_CHANNEL_PHYSICAL_AND_FUNCTIONAL;
	c.address.physical_tx_id.id=0x7e0; c.address.physical_rx_id.id=0x7e8; c.address.functional_tx_id.id=0x7df;
	c.rx_buffer=rx_buffer;c.rx_buffer_capacity=sizeof(rx_buffer);
	c.callbacks.N_USData_confirm=tx_done;c.callbacks.N_USData_indication=rx_done;c.callbacks.N_USData_FF_indication=ff_done;
	c.timing.n_as_ms=10;c.timing.n_ar_ms=10;c.timing.n_bs_ms=20;c.timing.n_br_ms=10;c.timing.n_cs_ms=200;c.timing.n_cr_ms=20;
	c.flow_control.n_wft_max=2;
	return c;
}
/*
*********************************************************************************************************
*                                        manager_config
* Description: Construct a manager configuration using the simulated clock and driver.
* Parameters : None.
* Return     : Initialized manager configuration.
* Notes      : None.
*********************************************************************************************************
*/
static struct can_iso_tp_manager_init_t manager_config(void)
{
	struct can_iso_tp_manager_init_t m={0}; // Manager initialization settings.
	m.get_time_us=clock_us;
	m.L_Data_request=send_frame_ex;
	return m;
}
/*
*********************************************************************************************************
*                                        setup
* Description: Initialize the fixture and register the required test channels.
* Parameters : c : [I] Test channel configuration.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void setup(struct can_iso_tp_init_t c)
{
	unsigned i; // Iteration index for the current loop.
	struct can_iso_tp_manager_init_t m=manager_config(); // Manager initialization settings.
	if (manager.init_magic)
	{
		mode=0; now_us=manager.last_clock_us;
		assert(can_iso_tp_manager_abort_all(&manager)==TP_STATUS_OK);
		assert(test_shutdown(&manager)==TP_STATUS_OK);
	}
	now_us=1000000; sent_token=0;
	sends=attempts=tx_count=rx_count=ff_count=rx_length=ff_length=0;
	tx_result=rx_result=-1;ready=reject=mode=0;
	memset(rx_buffer,0,sizeof(rx_buffer)); memset(received,0,sizeof(received));
	for(i=0;i<sizeof(tx_buff);i++) tx_buff[i]=(uint8_t)i;
	assert(can_iso_tp_manager_create(&manager,&m)==TP_STATUS_OK);
	assert(can_iso_tp_manager_add_channel(&manager,0,&link,&physical,&c)==TP_STATUS_OK);
}
/*
*********************************************************************************************************
*                                        advance
* Description: Advance the simulated clock without polling the transport.
* Parameters : us : [I] Simulated time advance in microseconds.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void advance(uint64_t us){now_us+=us;}
/*
*********************************************************************************************************
*                                        poll
* Description: Advance simulated time and process pending transport work.
* Parameters : us : [I] Simulated time advance in microseconds.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void poll(uint64_t us){advance(us);assert(can_iso_tp_manager_process(&manager)==TP_STATUS_OK);}
/*
*********************************************************************************************************
*                                        request
* Description: Submit an N-SDU request through the fixture and verify admission.
* Parameters : size : [I] Payload or storage size in bytes.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void request(uint32_t size){assert(can_iso_tp_N_USData_request(&link,0,tx_buff,size)==TP_STATUS_OK);}
/*
*********************************************************************************************************
*                                        confirm
* Description: Inject a confirmation for a simulated outstanding driver frame.
* Parameters : error : [I] Lower-layer completion status or transport result.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void confirm(int8_t error)
{
	struct tp_can_frame_t m=sent; // CAN frame used for the current operation.
	assert(can_iso_tp_L_Data_confirm(&link,&m,error,sent_token)==TP_STATUS_OK);
}
/*
*********************************************************************************************************
*                                        fc
* Description: Inject a FlowControl frame with the specified status, block size and separation time.
* Parameters : status : [I] FlowControl status to encode.
*              bs : [I] FlowControl block size.
*              st : [I] Encoded STmin separation time.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void fc(uint8_t status,uint8_t bs,uint8_t st){assert(incoming(0x30|status,bs,st,8)==TP_STATUS_OK);}
/*
*********************************************************************************************************
*                                        ff
* Description: Inject a FirstFrame to begin the simulated segmented reception.
* Parameters : length : [I] Payload length in bytes.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void ff(uint8_t length){assert(incoming(0x10,length,0xa5,8)==TP_STATUS_OK);}
/*
*********************************************************************************************************
*                                        cf
* Description: Inject a ConsecutiveFrame with the specified sequence number.
* Parameters : sn : [I] Four-bit ConsecutiveFrame sequence number.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void cf(uint8_t sn){assert(incoming(0x20|sn,0x11,0x22,8)==TP_STATUS_OK);}
/*
*********************************************************************************************************
*                                        start_multiframe
* Description: Start a segmented send and exercise its initial FirstFrame confirmation.
* Parameters : len : [I] Byte count of the relevant data.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void start_multiframe(uint32_t len){request(len);confirm(0);}

/*
*********************************************************************************************************
*                                        main
* Description: Run the ISO-TP frame and timer regression cases.
* Parameters : None.
* Return     : Zero on successful completion; nonzero on reported failure.
* Notes      : None.
*********************************************************************************************************
*/
int main(void)
{
	struct can_iso_tp_init_t c; // Channel initialization settings.
	struct tp_can_frame_t old /* Previously captured CAN frame used to test stale events. */, wrong /* Frame or token deliberately corrupted for validation testing. */;
	uint64_t old_token; // Previously issued token retained for late-confirm testing.
	unsigned i; // Iteration index for the current loop.
	c=config(); setup(c); request(2); advance(10000);confirm(0);
	assert(tx_result==N_OK&&tx_count==1);PASS("SF, initial clock, deadline_us boundary");
	setup(c);request(2);advance(10001);confirm(0);
	assert(tx_result==N_TIMEOUT_A&&tx_count==1);PASS("N_As late confirmation without poll");
	setup(c);reject=1;request(2);poll(5000);reject=0;poll(5000);confirm(0);
	assert(attempts==3&&tx_result==N_OK);PASS("N_As retries share deadline_us");
	setup(c);reject=1;request(2);poll(10001);
	assert(attempts==1&&tx_result==N_TIMEOUT_A);PASS("N_As driver rejection timeout");
	setup(c);request(2);confirm(-1);assert(tx_result==N_ERROR);PASS("driver failure result");
	setup(c);request(20);advance(10001);confirm(0);
	assert(tx_result==N_TIMEOUT_A);PASS("FF late confirmation governed by N_As");
	setup(c);request(20);advance(9000);confirm(0);poll(20000);
	assert(tx_count==0);poll(1);assert(tx_result==N_TIMEOUT_BS);PASS("N_Bs begins at FF confirm");
	setup(c);start_multiframe(32);advance(20001);fc(0,0,0);
	assert(tx_result==N_TIMEOUT_BS&&sends==1);PASS("late FC ignored without poll");
	setup(c);start_multiframe(32);fc(0,1,0);advance(5000);confirm(0);poll(20001);
	assert(tx_result==N_TIMEOUT_BS);PASS("N_Bs after non-final block");
	setup(c);start_multiframe(20);
	for(i=0;i<300;i++){advance(19000);fc(1,255,0xff);}
	assert(tx_count==0);fc(0,0,0);confirm(0);confirm(0);
	assert(tx_result==N_OK);PASS("unlimited incoming WAIT restarts N_Bs");
	setup(c);start_multiframe(20);fc(2,0,0);assert(tx_result==N_BUFFER_OVFLW);PASS("FC overflow");
	setup(c);start_multiframe(20);fc(3,0,0);assert(tx_result==N_INVALID_FS);PASS("invalid FS");
	setup(c);start_multiframe(20);fc(0,0,0xf1);confirm(0);poll(99);
	assert(sends==2);poll(1);assert(sends==3);confirm(0);assert(tx_result==N_OK);PASS("STmin 100 us");
	setup(c);start_multiframe(20);fc(0,0,0xf9);confirm(0);poll(899);
	assert(sends==2);poll(1);confirm(0);assert(tx_result==N_OK);PASS("STmin 900 us");
	setup(c);start_multiframe(32);fc(0,1,0x80);confirm(0);fc(0,1,0);poll(126999);
	assert(sends==2);poll(1);assert(sends==3);PASS("reserved STmin persists across block");
	setup(c);start_multiframe(32);fc(0,1,5);confirm(0);advance(2000);fc(0,1,5);poll(2999);
	assert(sends==2);poll(1);assert(sends==3);PASS("STmin across BS");
	c.timing.n_cs_ms=5;setup(c);start_multiframe(20);fc(0,0,10);confirm(0);poll(5001);
	assert(tx_result==N_ERROR&&sends==2);PASS("N_Cs performance limit");
	c=config();setup(c);start_multiframe(20);fc(0,0,0);advance(10001);confirm(0);
	assert(tx_result==N_TIMEOUT_A);PASS("CF N_As late confirm");
	setup(c);start_multiframe(20);reject=1;fc(0,0,0);poll(5000);reject=0;poll(5000);
	assert(sent.data[0]==0x21);confirm(0);assert(sent.data[0]==0x22);confirm(0);
	assert(tx_result==N_OK);PASS("CF retry preserves SN and offset");
	setup(c);mode=1;request(20);assert(sends==2);confirm(0);confirm(0);
	assert(tx_result==N_OK);PASS("early FC before FF confirmation");
	setup(c);mode=2;ff(20);
#if ISO_TP_MAX_EVENTS < 3
	assert(!rx_count);confirm(0);
#endif
	assert(rx_result==N_OK&&rx_length==20&&ff_count==1&&ff_length==20);
	PASS("multiple early CFs before FC confirmation");
	setup(c);mode=3;ff(20);assert(rx_result==N_ERROR&&rx_count==1&&link.manager->event_count==0);
	mode=0;ff(20);confirm(0);cf(1);cf(2);assert(rx_result==N_OK);PASS("queue overflow aborts and recovers");
	setup(c);request(2);old=sent;old_token=sent_token;poll(10001);
	assert(tx_result==N_TIMEOUT_A);request(2);assert(sent_token!=old_token);
	assert(can_iso_tp_L_Data_confirm(&link,&old,0,old_token)==TP_STATUS_OK&&tx_count==1);
	confirm(0);assert(tx_result==N_OK&&tx_count==2);PASS("token rejects stale identical confirmation");

	c=config();setup(c);mode=4;request(2);confirm(0);
	assert(sends==2&&tx_count==1);confirm(0);assert(tx_count==2);PASS("reentrant request from upper confirmation");
	setup(c);request(2);assert(can_iso_tp_N_USData_request(&link,0,tx_buff,2)!=TP_STATUS_OK);confirm(0);
	assert(tx_count==1);PASS("reject concurrent N-SDU");
	setup(c);assert(can_iso_tp_N_USData_request(&link,1,tx_buff,8)!=TP_STATUS_OK&&sends==0);
	assert(can_iso_tp_N_USData_request(&link,1,tx_buff,7)==TP_STATUS_OK&&sent.id.id==0x7df);confirm(0);
	PASS("functional addressing SF only");
	setup(c);ff(20);assert(ff_count==1&&sent.data[0]==0x30);advance(10001);confirm(0);
	assert(rx_result==N_TIMEOUT_A);PASS("N_Ar late CTS confirmation");
	setup(c);reject=1;ff(20);poll(5000);reject=0;poll(5000);confirm(0);cf(1);cf(2);
	assert(attempts==3&&rx_result==N_OK);PASS("N_Ar CTS retry");
	setup(c);ff(20);advance(9000);confirm(0);poll(20000);assert(rx_count==0);
	poll(1);assert(rx_result==N_TIMEOUT_CR);PASS("N_Cr begins at CTS confirmation");
	setup(c);ff(20);confirm(0);advance(20001);cf(1);assert(rx_result==N_TIMEOUT_CR);
	PASS("late CF rejected without poll");
	setup(c);ff(20);confirm(0);advance(19000);cf(1);advance(19000);cf(2);
	assert(rx_result==N_OK);PASS("N_Cr reload after valid CF");
	setup(c);ff(20);confirm(0);assert(incoming(0x21,0,0,4)==TP_STATUS_OK);
	assert(link.physical->rx_context.rx_offset==6);poll(20001);assert(rx_result==N_TIMEOUT_CR);
	PASS("short non-final CF ignored without advancing offset or N_Cr");
	setup(c);ff(20);confirm(0);cf(2);assert(rx_result==N_WRONG_SN);PASS("wrong sequence number");
	c=config();c.flow_control.fc_bs=1;setup(c);ff(20);confirm(0);cf(1);
	assert(sends==2&&sent.data[0]==0x30);confirm(0);cf(2);
	assert(rx_result==N_OK&&sends==2);PASS("BS, no FC after final CF");
	c=config();setup(c);ff(132);confirm(0);
	for(i=1;i<=18;i++)cf(i&15);
	assert(rx_result==N_OK&&rx_length==132);PASS("SN wraps 15 to 0");
	c.rx_buffer_capacity=8;setup(c);ff(20);assert(sent.data[0]==0x32&&ff_count==0);confirm(0);
	assert(rx_count==0&&link.physical->rx_context.state==TP_RX_IDLE);PASS("overflow sends FC.OVFLW only");

	c=config();c.callbacks.rx_ready=rx_ready;setup(c);ff(20);poll(4999);assert(sends==0);poll(1);
	assert(sent.data[0]==0x31&&link.physical->rx_context.wait_frames_confirmed==0);confirm(0);
	assert(link.physical->rx_context.wait_frames_confirmed==1);poll(5000);confirm(0);
	assert(link.physical->rx_context.wait_frames_confirmed==2);poll(10000);assert(rx_result==N_WFT_OVRN&&sends==2);
	PASS("N_WFTmax counts confirmed WAIT only and reports overrun");
	setup(c);ff(20);poll(5000);confirm(0);poll(5000);confirm(0);ready=1;poll(2000);
	assert(sent.data[0]==0x30);confirm(0);cf(1);cf(2);assert(rx_result==N_OK);
	PASS("CTS after reaching WAIT limit still allowed");
	setup(c);ff(20);ready=1;poll(10001);assert(rx_result==N_ERROR&&sends==0);PASS("late readiness violates N_Br");
	setup(c);ff(20);poll(5000);advance(10001);confirm(0);assert(rx_result==N_TIMEOUT_A);
	PASS("WAIT N_Ar timeout");
	c.flow_control.n_wft_max=0;setup(c);ff(20);poll(10000);assert(rx_result==N_WFT_OVRN&&sends==0);
	PASS("WFTmax zero prohibits WAIT");
	c=config();setup(c);ff(7);assert(sends==0&&ff_count==0);PASS("invalid short FF ignored");
	setup(c);assert(incoming(0x10,0,0,8)==TP_STATUS_OK);assert(sends==0);PASS("invalid 32-bit escape FF rejected");
	setup(c);assert(incoming(0x10,20,0,24)!=TP_STATUS_OK);assert(sends==0);PASS("invalid DLC rejected");
	setup(c);request(2);wrong=sent;wrong.id.is_fd=1;
	assert(can_iso_tp_L_Data_confirm(&link,&wrong,0,sent_token)!=TP_STATUS_OK&&tx_count==0);
	confirm(0);PASS("CAN format included in confirmation match");
	setup(c);wrong=sent;wrong.id=link.config.address.physical_rx_id;wrong.id.is_remote=1;wrong.dlc=8;
	assert(can_iso_tp_L_Data_indication(&link,&wrong)!=TP_STATUS_OK);PASS("RTR rejected");
	setup(c);assert(incoming(1,0x62,0,2)==TP_STATUS_OK&&rx_result==N_OK);PASS("optimized SF");
	setup(c);assert(incoming(1,0x62,0,3)==TP_STATUS_OK&&rx_count==0);PASS("invalid partially padded SF ignored");
	c.padding.rx_padding_mode = TP_RX_PADDING_REQUIRE_PADDED;setup(c);assert(incoming(1,0x62,0,2)==TP_STATUS_OK&&rx_count==0);
	assert(incoming(1,0x62,0,8)==TP_STATUS_OK&&rx_count==1);PASS("strict receive padding");
	c=config();c.padding.tx_padding_mode = TP_TX_PADDING_OPTIMIZE_LENGTH;setup(c);request(2);assert(sent.dlc==3);confirm(0);ff(20);
	assert(sent.dlc==3);PASS("optimized transmit SF and FC");
	{
		struct can_iso_tp_manager_init_t m=manager_config(); // Manager initialization settings.
		mode=0;assert(can_iso_tp_manager_abort_all(&manager)==TP_STATUS_OK);
		assert(test_shutdown(&manager)==TP_STATUS_OK);
		assert(can_iso_tp_manager_create(&manager,&m)==TP_STATUS_OK);
		c=config();c.flow_control.tx_dlc=15;assert(can_iso_tp_manager_add_channel(&manager,0,&link,&physical,&c)!=TP_STATUS_OK);
		c=config();c.flow_control.stmin_code=0x80;assert(can_iso_tp_manager_add_channel(&manager,0,&link,&physical,&c)!=TP_STATUS_OK);
		c=config();c.timing.n_cs_ms=0;assert(can_iso_tp_manager_add_channel(&manager,0,&link,&physical,&c)!=TP_STATUS_OK);
		c=config();c.callbacks.N_USData_confirm=NULL;assert(can_iso_tp_manager_add_channel(&manager,0,&link,&physical,&c)!=TP_STATUS_OK);
		m.get_time_us=NULL;assert(can_iso_tp_manager_create(&manager,&m)!=TP_STATUS_OK);
		m=manager_config();m.L_Data_request=NULL;assert(can_iso_tp_manager_create(&manager,&m)!=TP_STATUS_OK);
		assert(can_iso_tp_manager_process(NULL)!=TP_STATUS_OK);
	}
	PASS("invalid configurations and NULL");
	c=config();setup(c);request(4096);
	assert(sent.data[0]==0x10&&sent.data[1]==0&&sent.data[4]==0x10&&sent.data[5]==0);
	PASS("32-bit FF encoding");
	c=config();setup(c);ff(20);confirm(0);assert(incoming(1,0x62,0,8)==TP_STATUS_OK);
	assert(rx_count==2&&rx_result==N_OK);PASS("unexpected SF aborts old RX and delivers new SF");
	c=config();setup(c);request(2);poll(1000);now_us-=2000;
	assert(can_iso_tp_manager_process(&manager)!=TP_STATUS_OK&&tx_result==N_ERROR);
	PASS("backwards clock fails active request");
#ifdef SUPPORT_CAN_FD
	c=config();c.address.physical_tx_id.is_fd=c.address.physical_rx_id.is_fd=c.address.functional_tx_id.is_fd=1;c.flow_control.tx_dlc=15;
	setup(c);request(62);assert(sent.dlc==15&&sent.data[0]==0&&sent.data[1]==62);confirm(0);
	PASS("CAN FD maximum SF");
	setup(c);request(63);assert(sent.dlc==15&&sent.data[0]==0x10&&sent.data[1]==63);
	confirm(0);fc(0,0,0);assert(sent.dlc==8&&sent.data[0]==0x21);confirm(0);PASS("CAN FD FF and short final CF");
	setup(c);assert(incoming(0,7,0,9)==TP_STATUS_OK&&rx_count==0);
	assert(incoming(0,8,0,9)==TP_STATUS_OK&&rx_result==N_OK&&rx_length==8);PASS("CAN FD escape SF range");
	setup(c);assert(incoming(0x10,62,0,15)==TP_STATUS_OK&&ff_count==0&&sends==0);PASS("CAN FD FF_DLmin");
	setup(c);assert(incoming(0x10,125,0,15)==TP_STATUS_OK&&sent.dlc==8);
	confirm(0);assert(incoming(0x21,1,2,9)==TP_STATUS_OK&&link.physical->rx_context.rx_offset==62);
	assert(incoming(0x21,1,2,15)==TP_STATUS_OK&&rx_result==N_OK);PASS("CAN FD RX_DL and FC length");
	setup(c);assert(incoming(0x10,63,0,9)==TP_STATUS_OK);confirm(0);
	assert(incoming(0x21,1,2,15)==TP_STATUS_OK&&link.physical->rx_context.rx_offset==10);PASS("CAN FD larger-than-RX_DL CF ignored");
	setup(c);request(11);assert(sent.dlc==10&&sent.data[1]==11);confirm(0);
	PASS("CAN FD DLC rounding");
#endif
	now_us=manager.last_clock_us;mode=0;
	assert(can_iso_tp_manager_abort_all(&manager)==TP_STATUS_OK);
	assert(test_shutdown(&manager)==TP_STATUS_OK);
	printf("%u scenarios passed\n",tests);
	return 0;
}
