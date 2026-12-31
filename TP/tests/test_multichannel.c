/*
*********************************************************************************************************
*                                        test_multichannel.c
* Description: Regression test: Multichannel.
*********************************************************************************************************
*/
#include "test_shutdown.h"
#include "can_iso_tp_private.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

#if ISO_TP_MAX_CHANNELS >= 4
// State, buffers and transport handles for one simulated endpoint.
struct endpoint_t {
	struct can_iso_tp_link_t link; // Native logical channel storage.
	struct can_iso_tp_physical_t physical; // Physical transmit and receive context associated with the channel.
	uint8_t tx[8192]; // Transmit context or transmit test buffer.
	uint8_t rx[8192]; // Receive context or receive test buffer.
	uint8_t received[8192]; // Received payload or count recorded by the fixture.
	uint32_t length; // Length of the N-SDU or associated data range in bytes.
	unsigned confirms /* Completion counters indexed by addressing lane. */[2], indications /* Recorded receive indication count. */;
	tp_result_t result /* Final N-SDU transport result. */[2], rx_result /* Most recent final receive result. */;
};
// Bus frame structure.
struct bus_frame_t {
	can_iso_tp_link_t* link; // Logical channel handle.
	struct tp_can_frame_t msg; // CAN frame being encoded, copied, submitted or inspected.
	uint64_t token; // Unique token identifying a lower-layer submission.
};
// Synthetic standard CAN IDs used by the registration and loopback fixtures.
#define TEST_STD_REQUEST  0x7C1u
#define TEST_STD_RESPONSE 0x7C2u
#define TEST_SPARE_REQUEST  0x7C3u
#define TEST_SPARE_RESPONSE 0x7C4u
static struct can_iso_tp_manager_t manager; // Manager instance for the simulated or active CAN bus.
static struct can_iso_tp_manager_t ecu_manager[2]; // Independent transport managers for the simulated ECU endpoints.
static struct endpoint_t tester /* Simulated diagnostic tester endpoint or array. */[3], ecu /* Simulated ECU endpoint or endpoint array. */[2], spare /* Additional channel or endpoint storage used in registration tests. */;
static struct bus_frame_t bus[8]; // Captured frames awaiting simulated bus delivery.
static unsigned bus_count /* Number of occupied virtual bus slots. */, functional_frames /* Number of captured functional frames. */, functional_during_transfer /* Number of functional frames observed during physical transfer. */, overflow_mode /* Flag enabling simulated event queue overflow. */, poll_flood /* Flag enabling repeated poll admission during the driver callback. */;
static uint64_t now_us /* Current monotonic or simulated clock sample in microseconds. */, last_token /* Most recent token observed by the fixture. */, max_token /* Largest observed submission token. */;
static unsigned timing_mode /* Flag selecting delayed or timestamped test behavior. */, all_ok /* Flag requiring successful transport completion. */;
static uint16_t priority_limit_override; // Custom scheduling burst limit used by the test.
static int ready; // Current readiness value returned by the receive callback.
/*
*********************************************************************************************************
*                                        rx_ready
* Description: Return the test-controlled receive buffer readiness state.
* Parameters : link : [I] Logical channel handle.
*              bytes : [I] Remaining receive payload byte count.
* Return     : The configured readiness result (positive, zero or negative).
* Notes      : None.
*********************************************************************************************************
*/
static int TP_CALL rx_ready(can_iso_tp_link_t* link,uint32_t bytes){(void)link;(void)bytes;return ready;}
static uint8_t functional_data[]={0x3e,0x80}; // Functional SingleFrame payload used in the simulation.

/*
*********************************************************************************************************
*                                        manager_clock
* Description: Read the shared simulated clock for the virtual CAN bus.
* Parameters : arg : [I] Opaque context passed to the callback or thread.
* Return     : Current simulated time in microseconds.
* Notes      : None.
*********************************************************************************************************
*/
static uint64_t TP_CALL manager_clock(void* arg){(void)arg;return now_us;}
/*
*********************************************************************************************************
*                                        endpoint
* Description: Recover the application endpoint associated with the supplied link.
* Parameters : link : [I] Logical channel handle.
* Return     : Pointer to the corresponding endpoint fixture.
* Notes      : None.
*********************************************************************************************************
*/
static struct endpoint_t* endpoint(can_iso_tp_link_t* link){return link->config.user_context;}
/*
*********************************************************************************************************
*                                        tx_done
* Description: Record and verify the final N-SDU transmission result in the application fixture.
* Parameters : link : [I] Logical channel handle.
*              addressing_type : [I] Physical or functional addressing lane.
*              data : [I] N-SDU payload bytes.
*              size : [I] Payload or storage size in bytes.
*              result : [I] Final N-SDU transport result.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void TP_CALL tx_done(can_iso_tp_link_t* link,tp_addressing_type_t addressing_type,const uint8_t* data,uint32_t size,tp_result_t result)
{
	struct endpoint_t* e=endpoint(link); // Simulated diagnostic endpoint state.
	assert(data&&size&&addressing_type<=1);
	if(all_ok)assert(result==N_OK);
	e->result[addressing_type]=result;
	e->confirms[addressing_type]++;
}
/*
*********************************************************************************************************
*                                        rx_done
* Description: Record or verify the received N-SDU and its final transport result.
* Parameters : link : [I] Logical channel handle.
*              data : [I] N-SDU payload bytes.
*              size : [I] Payload or storage size in bytes.
*              result : [I] Final N-SDU transport result.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void TP_CALL rx_done(can_iso_tp_link_t* link,const uint8_t* data,uint32_t size,tp_result_t result)
{
	struct endpoint_t* e=endpoint(link); // Simulated diagnostic endpoint state.
	assert(size<=sizeof(e->received));
	e->rx_result=result;
	memcpy(e->received,data,size);
	e->length=size;
	e->indications++;
}
/*
*********************************************************************************************************
*                                        send_frame
* Description: Capture a CAN frame in the virtual adapter slot and exercise optional fault injection.
* Parameters : link : [I] Logical channel handle.
*              msg : [I] CAN frame associated with the operation.
*              token : [I] Unique token for the submitted CAN frame.
*              deadline_us : [I] Absolute deadline in microseconds.
* Return     : A simulated TP_DL submission result.
* Notes      : None.
*********************************************************************************************************
*/
static tp_dl_result_t TP_CALL send_frame(can_iso_tp_link_t* link,const struct tp_can_frame_t* msg,uint64_t token, uint64_t deadline_us)
{
	(void)deadline_us;
	unsigned i; // Iteration index for the current loop.
	//One transmit slot per adapter. The two ECU adapters are independent.
	for(i=0;i<bus_count;i++)
		if(bus[i].link->manager==link->manager)
			return TP_DL_BUSY;
	assert(bus_count<sizeof(bus)/sizeof(bus[0]));
	assert(token!=0);
	if(link->manager==&manager&&manager.config.L_Data_request)
	{
		assert(token>max_token);
		max_token=token;
	}
	bus[bus_count].link=link;bus[bus_count].msg=*msg;bus[bus_count].token=token;bus_count++;
	last_token=token;
	if(poll_flood&&link->manager==&manager)
	{
		unsigned n; // Iteration count or index in the current operation.
		poll_flood=0;
		for(n=0;n<1000;n++)assert(can_iso_tp_manager_process(&manager)==TP_STATUS_OK);
		assert(manager.event_count==1&&manager.poll_pending);
	}
	if(overflow_mode&&link->manager==&manager)
	{
		struct tp_can_frame_t rx={0}; // CAN frame used for the current operation.
		unsigned n; // Iteration count or index in the current operation.
		overflow_mode=0;
		rx.id=tester[1].link.config.address.physical_rx_id;rx.dlc=8;rx.data[0]=1;
		assert(can_iso_tp_manager_N_USData_request(&manager,1,0,tester[1].tx,2)==TP_STATUS_OK);
		for(n=0;n<ISO_TP_MAX_EVENTS;n++)
			(void)can_iso_tp_manager_L_Data_indication(&manager,&rx);
	}
	return TP_DL_OK;
}
/*
*********************************************************************************************************
*                                        config
* Description: Construct the channel configuration used by the test fixture.
* Parameters : e : [I/O] Application endpoint fixture.
*              c : [O] Destination for the test channel configuration.
*              txid : [I] Transmit CAN identifier.
*              rxid : [I] Receive CAN identifier.
*              fd : [I] Nonzero to select CAN FD.
*              dlc : [I] CAN data length code.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void config(struct endpoint_t* e,struct can_iso_tp_init_t* c,uint32_t txid,uint32_t rxid,int fd,uint8_t dlc)
{
	unsigned i; // Iteration index for the current loop.
	memset(e,0,sizeof(*e));
	can_iso_tp_init_defaults(c);
	c->user_context=e;
	c->address.physical_tx_id.id=txid;c->address.physical_rx_id.id=rxid;
	c->address.physical_tx_id.is_extended=txid>0x7ff;c->address.physical_rx_id.is_extended=rxid>0x7ff;
	c->address.physical_tx_id.is_fd=c->address.physical_rx_id.is_fd=fd;
	c->address.channel_mode = TP_CHANNEL_PHYSICAL_ONLY;c->flow_control.tx_dlc=dlc;
	c->rx_buffer=e->rx;c->rx_buffer_capacity=sizeof(e->rx);
	c->callbacks.N_USData_confirm=tx_done;c->callbacks.N_USData_indication=rx_done;
	for(i=0;i<sizeof(e->tx);i++)e->tx[i]=(uint8_t)(i*29+txid);
}
/*
*********************************************************************************************************
*                                        cleanup_manager
* Description: Stop and release the supplied test manager.
* Parameters : m : [I/O] Test manager configuration or instance.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void cleanup_manager(struct can_iso_tp_manager_t* m)
{
	if (m->init_magic)
	{
		all_ok=0;
		assert(can_iso_tp_manager_abort_all(m)==TP_STATUS_OK);
		assert(test_shutdown(m)==TP_STATUS_OK);
	}
}
/*
*********************************************************************************************************
*                                        cleanup
* Description: Stop and release the managers owned by this test fixture.
* Parameters : None.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void cleanup(void)
{
	cleanup_manager(&manager);
	cleanup_manager(&ecu_manager[0]);
	cleanup_manager(&ecu_manager[1]);
	bus_count=0;
}
/*
*********************************************************************************************************
*                                        setup
* Description: Initialize the fixture and register the required test channels.
* Parameters : fd : [I] Nonzero to select CAN FD.
*              dlc : [I] CAN data length code.
*              separate : [I] Flag selecting a separate functional channel.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void setup(int fd,uint8_t dlc,uint8_t separate)
{
	struct can_iso_tp_manager_init_t m={0}; // Manager initialization settings.
	struct can_iso_tp_init_t c; // Channel initialization settings.
	cleanup();now_us=100000;bus_count=max_token=last_token=functional_frames=functional_during_transfer=overflow_mode=poll_flood=0;
	m.get_time_us=manager_clock;
	m.L_Data_request=send_frame;
	m.scheduler.priority_burst_limit=priority_limit_override;
	assert(can_iso_tp_manager_create(&manager,&m)==TP_STATUS_OK);
	config(&tester[0],&c,TEST_STD_REQUEST,TEST_STD_RESPONSE,fd,dlc);
	c.flow_control.fc_bs=5;c.flow_control.stmin_code=0xf1;c.timing.n_as_ms=100;
	if(timing_mode)
	{
		c.timing.n_ar_ms=2;c.timing.n_br_ms=4;c.timing.n_cr_ms=3;c.timing.n_cs_ms=2;c.flow_control.n_wft_max=1;
		c.flow_control.fc_wait_interval_ms=1;
		if(timing_mode==2)c.callbacks.rx_ready=rx_ready;
	}
	if(!separate){c.address.channel_mode = TP_CHANNEL_PHYSICAL_AND_FUNCTIONAL;c.address.functional_tx_id.id=0x7df;c.address.functional_tx_id.is_fd=fd;c.timing.functional_n_as_ms=5;}
	assert(can_iso_tp_manager_add_channel(&manager,0,&tester[0].link,&tester[0].physical,&c)==TP_STATUS_OK);
	config(&tester[1],&c,0x18da10f1,0x18daf110,fd,dlc);
	c.flow_control.fc_bs=9;c.flow_control.stmin_code=0xf3;
	assert(can_iso_tp_manager_add_channel(&manager,1,&tester[1].link,&tester[1].physical,&c)==TP_STATUS_OK);
	if(separate)
	{
		config(&tester[2],&c,0,0,fd,dlc);
		c.address.channel_mode = TP_CHANNEL_FUNCTIONAL_ONLY;c.address.functional_tx_id.id=0x7df;c.address.functional_tx_id.is_fd=fd;
		c.rx_buffer=NULL;c.rx_buffer_capacity=0;c.callbacks.N_USData_indication=NULL;c.timing.n_as_ms=5;
		assert(can_iso_tp_manager_add_channel(&manager,2,&tester[2].link,NULL,&c)==TP_STATUS_OK);
	}
	//Each ECU simulates an independent CAN adapter with its own manager.
	m.L_Data_request=NULL;
	m.L_Data_request=send_frame;
	assert(can_iso_tp_manager_create(&ecu_manager[0],&m)==TP_STATUS_OK);
	assert(can_iso_tp_manager_create(&ecu_manager[1],&m)==TP_STATUS_OK);
	config(&ecu[0],&c,TEST_STD_RESPONSE,TEST_STD_REQUEST,fd,dlc);
	c.flow_control.fc_bs=7;c.flow_control.stmin_code=0;
	assert(can_iso_tp_manager_add_channel(&ecu_manager[0],0,&ecu[0].link,&ecu[0].physical,&c)==TP_STATUS_OK);
	config(&ecu[1],&c,0x18daf110,0x18da10f1,fd,dlc);
	c.flow_control.fc_bs=3;c.flow_control.stmin_code=0xf2;
	assert(can_iso_tp_manager_add_channel(&ecu_manager[1],0,&ecu[1].link,&ecu[1].physical,&c)==TP_STATUS_OK);
}
/*
*********************************************************************************************************
*                                        pop_frame
* Description: Remove and return the next captured CAN bus frame.
* Parameters : None.
* Return     : The dequeued bus frame and its metadata.
* Notes      : None.
*********************************************************************************************************
*/
static struct bus_frame_t pop_frame(void)
{
	struct bus_frame_t f; // Captured CAN frame and its submission metadata.
	assert(bus_count);
	f=bus[0];
	memmove(bus,bus+1,(--bus_count)*sizeof(bus[0]));
	return f;
}
/*
*********************************************************************************************************
*                                        complete_frame
* Description: Deliver the next simulated bus frame and issue its matching confirmation.
* Parameters : None.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void complete_frame(void)
{
	struct bus_frame_t f=pop_frame(); // Captured CAN frame and its submission metadata.
	if(f.link->manager==&manager)
	{
		unsigned id=can_iso_tp_get_channel_id(f.link); // CAN identifier and frame format, or numeric channel identifier.
		if(f.msg.id.id==0x7df)
		{
			assert(f.msg.data[0]==2&&!memcmp(f.msg.data+1,functional_data,2));
			functional_frames++;
			if(!tester[0].confirms[0]&&!tester[1].confirms[0])functional_during_transfer++;
		}
		else
		{
			assert(id<2);
			assert(can_iso_tp_L_Data_indication(&ecu[id].link,&f.msg)==TP_STATUS_OK);
		}
		assert(can_iso_tp_manager_L_Data_confirm(&manager,&f.msg,0,f.token)==TP_STATUS_OK);
	}
	else
	{
		assert(can_iso_tp_manager_L_Data_indication(&manager,&f.msg)==TP_STATUS_OK);
		assert(can_iso_tp_L_Data_confirm(f.link,&f.msg,0,f.token)==TP_STATUS_OK);
	}
}
/*
*********************************************************************************************************
*                                        run_parallel
* Description: Exercise simultaneous transfers across logical channels and verify isolation.
* Parameters : fd : [I] Nonzero to select CAN FD.
*              dlc : [I] CAN data length code.
*              separate : [I] Flag selecting a separate functional channel.
*              interval_steps : [I] Number of simulation steps between functional sends.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void run_parallel(int fd,uint8_t dlc,uint8_t separate,unsigned interval_steps)
{
	unsigned i /* Iteration index for the current loop. */, keep_channel /* Identifier of the channel retained for the isolation check. */=separate?2:0, requests /* Number of issued transfer requests. */=0;
	struct endpoint_t* keep=&tester[keep_channel]; // Count or index retained to verify isolation.
	setup(fd,dlc,separate);
	all_ok=1;
	assert(can_iso_tp_manager_N_USData_request(&manager,0,0,tester[0].tx,8192)==TP_STATUS_OK);
	assert(can_iso_tp_manager_N_USData_request(&manager,1,0,tester[1].tx,4096)==TP_STATUS_OK);
	assert(can_iso_tp_N_USData_request(&ecu[0].link,0,ecu[0].tx,4097)==TP_STATUS_OK);
	assert(can_iso_tp_N_USData_request(&ecu[1].link,0,ecu[1].tx,5000)==TP_STATUS_OK);
	assert(can_iso_tp_manager_N_USData_request(&manager,(uint16_t)keep_channel,1,functional_data,2)==TP_STATUS_OK);
	requests++;
	assert(can_iso_tp_manager_N_USData_request(&manager,(uint16_t)keep_channel,1,functional_data,2)!=TP_STATUS_OK);
	assert(can_iso_tp_manager_N_USData_request(&manager,(uint16_t)keep_channel,1,tester[0].tx,8192)!=TP_STATUS_OK);
	for(i=0;i<100000;i++)
	{
		now_us+=100;
		if(bus_count)complete_frame();
		if(((i+1)%interval_steps)==0 && keep->confirms[1]==requests && !tester[0].confirms[0])
		{
			assert(can_iso_tp_manager_N_USData_request(&manager,(uint16_t)keep_channel,1,functional_data,2)==TP_STATUS_OK);
			requests++;
		}
		assert(can_iso_tp_manager_process(&manager)==TP_STATUS_OK);
		assert(can_iso_tp_manager_process(&ecu_manager[0])==TP_STATUS_OK);
		assert(can_iso_tp_manager_process(&ecu_manager[1])==TP_STATUS_OK);
		if(!bus_count&&tester[0].confirms[0]&&tester[1].confirms[0]&&
			ecu[0].confirms[0]&&ecu[1].confirms[0]&&keep->confirms[1]==requests)break;
	}
	assert(i<100000&&requests>1&&functional_during_transfer>0);
	assert(keep->confirms[1]==requests&&keep->result[1]==N_OK&&functional_frames==requests);
	for(i=0;i<2;i++)
	{
		assert(tester[i].confirms[0]==1&&tester[i].result[0]==N_OK);
		assert(ecu[i].confirms[0]==1&&ecu[i].result[0]==N_OK);
		assert(tester[i].indications==1&&tester[i].rx_result==N_OK);
		assert(ecu[i].indications==1&&ecu[i].rx_result==N_OK);
		assert(tester[i].length==(i?5000:4097)&&ecu[i].length==(i?4096:8192));
		assert(!memcmp(tester[i].received,ecu[i].tx,tester[i].length));
		assert(!memcmp(ecu[i].received,tester[i].tx,ecu[i].length));
	}
	all_ok=0;
	printf("PASS 2 full-duplex channels + %u functional SF (%s, %s, %u ms period, one DL slot per adapter)\n",
		requests,fd?"CAN FD":"CAN CC",separate?"dedicated":"same link",interval_steps/10u);
}
/*
*********************************************************************************************************
*                                        test_config
* Description: Check rejection of conflicting or invalid multichannel configuration.
* Parameters : None.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void test_config(void)
{
	struct can_iso_tp_init_t c; // Channel initialization settings.
	struct tp_can_frame_t msg={0}; // CAN frame being encoded, copied, submitted or inspected.
	setup(0,8,1);
	assert(can_iso_tp_get_channel_id(&tester[2].link)==2);
	// Duplicate TX only, then duplicate RX only, then overlap only the RX buffer.
	config(&spare,&c,TEST_STD_REQUEST,TEST_SPARE_RESPONSE,0,8);
	assert(can_iso_tp_manager_add_channel(&manager,3,&spare.link,&spare.physical,&c)!=TP_STATUS_OK);
	c.address.physical_tx_id.id=TEST_SPARE_REQUEST;c.address.physical_rx_id.id=TEST_STD_RESPONSE;
	assert(can_iso_tp_manager_add_channel(&manager,3,&spare.link,&spare.physical,&c)!=TP_STATUS_OK);
	c.address.physical_rx_id.id=TEST_SPARE_RESPONSE;c.rx_buffer=tester[0].rx+1;
	assert(can_iso_tp_manager_add_channel(&manager,3,&spare.link,&spare.physical,&c)!=TP_STATUS_OK);
	c.rx_buffer=spare.rx;c.address.channel_mode = TP_CHANNEL_PHYSICAL_AND_FUNCTIONAL;c.address.functional_tx_id.id=0x7df;
	assert(can_iso_tp_manager_add_channel(&manager,3,&spare.link,&spare.physical,&c)!=TP_STATUS_OK);
	c.address.channel_mode = TP_CHANNEL_PHYSICAL_ONLY;
	assert(can_iso_tp_manager_add_channel(&manager,2,&spare.link,&spare.physical,&c)!=TP_STATUS_OK);
	assert(can_iso_tp_manager_add_channel(&manager,ISO_TP_MAX_CHANNELS,&spare.link,&spare.physical,&c)!=TP_STATUS_OK);
	assert(can_iso_tp_manager_N_USData_request(&manager,2,0,functional_data,2)!=TP_STATUS_OK);
	assert(can_iso_tp_manager_N_USData_request(&manager,3,0,functional_data,2)!=TP_STATUS_OK);
	msg.id.id=0x777;msg.dlc=8;msg.data[0]=1;
	assert(can_iso_tp_manager_L_Data_indication(&manager,&msg)!=TP_STATUS_OK);
	assert(can_iso_tp_manager_L_Data_confirm(&manager,&msg,0,1)!=TP_STATUS_OK);
	assert(can_iso_tp_manager_add_channel(&manager,3,&spare.link,&spare.physical,&c)==TP_STATUS_OK);
	puts("PASS channel registration, address and buffer conflicts, unknown routing");
}
/*
*********************************************************************************************************
*                                        test_sparse_channels
* Description: Check scheduling and routing with nonconsecutive logical channel IDs.
* Parameters : None.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void test_sparse_channels(void)
{
	struct can_iso_tp_manager_init_t m={0}; // Manager initialization settings.
	struct can_iso_tp_init_t c; // Channel initialization settings.
	struct bus_frame_t f; // Captured CAN frame and its submission metadata.
	struct tp_can_frame_t rx={0}; // CAN frame used for the current operation.
	uint16_t high=ISO_TP_MAX_CHANNELS-1u; // Upper bound of the binary search.
	cleanup();now_us=100000;bus_count=max_token=last_token=0;
	m.get_time_us=manager_clock;m.L_Data_request=send_frame;
	assert(can_iso_tp_manager_create(&manager,&m)==TP_STATUS_OK);
	assert(manager.channel_id_limit==0&&can_iso_tp_manager_process(&manager)==TP_STATUS_OK);
	assert(can_iso_tp_manager_N_USData_request(&manager,0,0,functional_data,2)!=TP_STATUS_OK);
	config(&tester[1],&c,0x7e0,0x7e8,0,8);
	assert(can_iso_tp_manager_add_channel(&manager,high,&tester[1].link,&tester[1].physical,&c)==TP_STATUS_OK);
	config(&tester[0],&c,TEST_STD_REQUEST,TEST_STD_RESPONSE,0,8);
	assert(can_iso_tp_manager_add_channel(&manager,0,&tester[0].link,&tester[0].physical,&c)==TP_STATUS_OK);
	assert(manager.channel_id_limit==ISO_TP_MAX_CHANNELS&&manager.channel_count==2);
	assert(manager.registered_ids[0]==0&&manager.registered_ids[1]==high);
	assert(can_iso_tp_manager_N_USData_request(&manager,1,0,functional_data,2)!=TP_STATUS_OK);
	//One DL mailbox: the high slot waits for the low slot confirmation.
	assert(can_iso_tp_manager_N_USData_request(&manager,0,0,tester[0].tx,2)==TP_STATUS_OK);
	assert(can_iso_tp_manager_N_USData_request(&manager,high,0,tester[1].tx,2)==TP_STATUS_OK);
	assert(bus_count==1);
	f=pop_frame();
	assert(f.link==&tester[0].link);
	assert(can_iso_tp_manager_L_Data_confirm(&manager,&f.msg,0,f.token)==TP_STATUS_OK);
	f=pop_frame();
	assert(f.link==&tester[1].link);
	assert(can_iso_tp_manager_L_Data_confirm(&manager,&f.msg,0,f.token)==TP_STATUS_OK);
	assert(tester[0].confirms[0]==1&&tester[0].result[0]==N_OK);
	assert(tester[1].confirms[0]==1&&tester[1].result[0]==N_OK&&manager.next_channel_id[TP_SCHEDULE_PHYSICAL]==0);
	rx.id=tester[1].link.config.address.physical_rx_id;rx.dlc=8;rx.data[0]=1;rx.data[1]=0x42;
	assert(can_iso_tp_manager_L_Data_indication(&manager,&rx)==TP_STATUS_OK);
	assert(tester[1].indications==1&&tester[1].received[0]==0x42);
	assert(!manager.event_count&&!manager.event_fault);
	puts("PASS empty manager, sparse channel IDs, high slot routing and round-robin wrap");
}
/*
*********************************************************************************************************
*                                        test_isolation
* Description: Verify that transport events on one channel do not corrupt another channel.
* Parameters : None.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void test_isolation(void)
{
	struct bus_frame_t f /* Captured CAN frame and its submission metadata. */, stale /* Frame or timestamp retained to exercise stale-event handling. */;
	struct tp_can_frame_t msg={0}; // CAN frame being encoded, copied, submitted or inspected.
	setup(0,8,0);
	//The physical FF is confirmed, then waits for FC. The independent SF expires.
	assert(can_iso_tp_manager_N_USData_request(&manager,0,0,tester[0].tx,20)==TP_STATUS_OK);
	f=pop_frame();
	assert(can_iso_tp_manager_L_Data_confirm(&manager,&f.msg,0,f.token)==TP_STATUS_OK);
	assert(can_iso_tp_manager_N_USData_request(&manager,0,1,functional_data,2)==TP_STATUS_OK);
	stale=pop_frame();
	now_us+=5000;
	assert(can_iso_tp_manager_process(&manager)==TP_STATUS_OK);
	assert(!tester[0].confirms[1]);
	now_us++;
	assert(can_iso_tp_manager_process(&manager)==TP_STATUS_OK);
	assert(tester[0].confirms[1]==1&&tester[0].result[1]==N_TIMEOUT_A&&!tester[0].confirms[0]);
	assert(can_iso_tp_manager_N_USData_request(&manager,0,1,functional_data,2)==TP_STATUS_OK);
	f=pop_frame();
	assert(f.token!=stale.token);
	assert(can_iso_tp_manager_L_Data_confirm(&manager,&f.msg,0,stale.token)==TP_STATUS_OK);
	assert(tester[0].confirms[1]==1);
	assert(can_iso_tp_manager_L_Data_confirm(&manager,&f.msg,0,f.token)==TP_STATUS_OK);
	assert(tester[0].confirms[1]==2&&tester[0].result[1]==N_OK);
	msg.id=tester[1].link.config.address.physical_rx_id;msg.dlc=8;msg.data[0]=1;msg.data[1]=0x42;
	assert(can_iso_tp_manager_L_Data_indication(&manager,&msg)==TP_STATUS_OK);
	assert(tester[1].indications==1&&tester[1].received[0]==0x42&&!tester[0].indications);
	now_us+=1000000;
	assert(can_iso_tp_manager_process(&manager)==TP_STATUS_OK);
	assert(tester[0].confirms[0]==1&&tester[0].result[0]==N_TIMEOUT_BS);
	puts("PASS independent functional N_As, physical N_Bs, stale token and RX routing");
}
/*
*********************************************************************************************************
*                                        test_functional_retry
* Description: Check functional transmit retry behavior alongside physical transport.
* Parameters : None.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void test_functional_retry(void)
{
	struct bus_frame_t f; // Captured CAN frame and its submission metadata.
	setup(0,8,0);
	assert(can_iso_tp_manager_N_USData_request(&manager,0,0,tester[0].tx,2)==TP_STATUS_OK);
	assert(can_iso_tp_manager_N_USData_request(&manager,0,1,functional_data,2)==TP_STATUS_OK);
	assert(bus_count==1);
	now_us+=3000;
	assert(can_iso_tp_manager_process(&manager)==TP_STATUS_OK);
	assert(!tester[0].confirms[1]&&bus_count==1);
	now_us+=2000;
	assert(can_iso_tp_manager_process(&manager)==TP_STATUS_OK);
	assert(!tester[0].confirms[1]);
	now_us++;
	assert(can_iso_tp_manager_process(&manager)==TP_STATUS_OK);
	assert(tester[0].confirms[1]==1&&tester[0].result[1]==N_TIMEOUT_A);
	f=pop_frame();
	assert(can_iso_tp_manager_L_Data_confirm(&manager,&f.msg,0,f.token)==TP_STATUS_OK);
	assert(tester[0].confirms[0]==1&&tester[0].result[0]==N_OK&&!bus_count);
	puts("PASS functional N_As retry deadline_us not restarted by a busy DL");
}
/*
*********************************************************************************************************
*                                        test_poll_flood
* Description: Check poll coalescing under repeated processing requests.
* Parameters : None.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void test_poll_flood(void)
{
	struct bus_frame_t f; // Captured CAN frame and its submission metadata.
	setup(0,8,1);
	poll_flood=1;
	assert(can_iso_tp_manager_N_USData_request(&manager,0,0,tester[0].tx,2)==TP_STATUS_OK);
	f=pop_frame();
	assert(can_iso_tp_manager_L_Data_confirm(&manager,&f.msg,0,f.token)==TP_STATUS_OK);
	assert(tester[0].confirms[0]==1&&tester[0].result[0]==N_OK);
	assert(!manager.event_count&&!manager.event_fault&&!manager.poll_pending);
	puts("PASS 1000 reentrant polls coalesced without overflowing DL event queue");
}
/*
*********************************************************************************************************
*                                        test_fault
* Description: Check recovery from simulated manager event faults.
* Parameters : None.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void test_fault(void)
{
	setup(0,8,1);
	overflow_mode=1;
	assert(can_iso_tp_manager_N_USData_request(&manager,0,0,tester[0].tx,2)==TP_STATUS_OK);
	assert(tester[0].confirms[0]==1&&tester[0].result[0]==N_ERROR);
	assert(tester[1].confirms[0]==1&&tester[1].result[0]==N_ERROR);
	assert(!manager.event_count&&!manager.event_fault&&!manager.event_owner_active);
	bus_count=0;
	assert(can_iso_tp_manager_N_USData_request(&manager,2,1,functional_data,2)==TP_STATUS_OK);
	complete_frame();
	assert(tester[2].confirms[1]==1&&tester[2].result[1]==N_OK);
	puts("PASS common queue fault terminates accepted requests exactly once and recovers");
}
/*
*********************************************************************************************************
*                                        other_channel_sf
* Description: Inject a SingleFrame on a separate logical channel during another transfer.
* Parameters : None.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void other_channel_sf(void)
{
	struct bus_frame_t f; // Captured CAN frame and its submission metadata.
	assert(can_iso_tp_manager_N_USData_request(&manager,1,0,tester[1].tx,2)==TP_STATUS_OK);
	f=pop_frame();
	assert(f.link==&tester[1].link);
	assert(can_iso_tp_manager_L_Data_confirm(&manager,&f.msg,0,f.token)==TP_STATUS_OK);
	assert(tester[1].confirms[0]==1&&tester[1].result[0]==N_OK);
}
/*
*********************************************************************************************************
*                                        test_parallel_timers
* Description: Verify independent timeout handling for concurrent transport lanes.
* Parameters : None.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void test_parallel_timers(void)
{
	struct tp_can_frame_t ff /* Captured FirstFrame. */={0},fc /* Captured FlowControl frame. */={0};
	struct bus_frame_t f; // Captured CAN frame and its submission metadata.
	timing_mode=1;
	setup(0,8,0);
	ff.id=tester[0].link.config.address.physical_rx_id;ff.dlc=8;ff.data[0]=0x10;ff.data[1]=20;
	assert(can_iso_tp_manager_L_Data_indication(&manager,&ff)==TP_STATUS_OK);
	f=pop_frame();
	assert(f.msg.data[0]==0x30);
	other_channel_sf();
	now_us+=2001;
	assert(can_iso_tp_manager_L_Data_confirm(&manager,&f.msg,0,f.token)==TP_STATUS_OK);
	assert(tester[0].indications==1&&tester[0].rx_result==N_TIMEOUT_A);
	puts("PASS N_Ar timeout isolated from another channel's SF");

	setup(0,8,0);
	assert(can_iso_tp_manager_L_Data_indication(&manager,&ff)==TP_STATUS_OK);
	f=pop_frame();
	assert(can_iso_tp_manager_L_Data_confirm(&manager,&f.msg,0,f.token)==TP_STATUS_OK);
	assert(can_iso_tp_manager_N_USData_request(&manager,0,1,functional_data,2)==TP_STATUS_OK);
	complete_frame();
	other_channel_sf();
	now_us+=3001;
	assert(can_iso_tp_manager_process(&manager)==TP_STATUS_OK);
	assert(tester[0].indications==1&&tester[0].rx_result==N_TIMEOUT_CR);
	assert(tester[0].confirms[1]==1&&tester[0].result[1]==N_OK);
	puts("PASS N_Cr timeout unaffected by parallel functional and physical SF");

	setup(0,8,0);
	assert(can_iso_tp_manager_N_USData_request(&manager,0,0,tester[0].tx,20)==TP_STATUS_OK);
	f=pop_frame();
	assert(can_iso_tp_manager_L_Data_confirm(&manager,&f.msg,0,f.token)==TP_STATUS_OK);
	fc.id=ff.id;fc.dlc=8;fc.data[0]=0x30;fc.data[2]=10;
	assert(can_iso_tp_manager_L_Data_indication(&manager,&fc)==TP_STATUS_OK);
	f=pop_frame();assert(f.msg.data[0]==0x21);
	assert(can_iso_tp_manager_L_Data_confirm(&manager,&f.msg,0,f.token)==TP_STATUS_OK);
	assert(can_iso_tp_manager_N_USData_request(&manager,0,1,functional_data,2)==TP_STATUS_OK);
	complete_frame();
	other_channel_sf();
	now_us+=2001;
	assert(can_iso_tp_manager_process(&manager)==TP_STATUS_OK);
	assert(tester[0].confirms[0]==1&&tester[0].result[0]==N_ERROR);
	assert(tester[0].confirms[1]==1&&tester[0].result[1]==N_OK);
	puts("PASS N_Cs performance deadline_us independent of functional SF");

	timing_mode=2;ready=0;
	setup(0,8,0);
	assert(can_iso_tp_manager_L_Data_indication(&manager,&ff)==TP_STATUS_OK);
	other_channel_sf();
	now_us+=1000;
	assert(can_iso_tp_manager_process(&manager)==TP_STATUS_OK);
	f=pop_frame();assert(f.msg.data[0]==0x31);
	assert(can_iso_tp_manager_L_Data_confirm(&manager,&f.msg,0,f.token)==TP_STATUS_OK);
	assert(can_iso_tp_manager_N_USData_request(&manager,0,1,functional_data,2)==TP_STATUS_OK);
	complete_frame();
	now_us+=4001;
	assert(can_iso_tp_manager_process(&manager)==TP_STATUS_OK);
	assert(tester[0].indications==1&&tester[0].rx_result==N_WFT_OVRN&&!bus_count);
	assert(tester[0].confirms[1]==1&&tester[0].result[1]==N_OK);
	puts("PASS N_Br and N_WFTmax local WAIT limit during parallel transmissions");

	setup(0,8,0);
	assert(can_iso_tp_manager_L_Data_indication(&manager,&ff)==TP_STATUS_OK);
	other_channel_sf();
	now_us+=4001;ready=1;
	assert(can_iso_tp_manager_process(&manager)==TP_STATUS_OK);
	assert(tester[0].indications==1&&tester[0].rx_result==N_ERROR&&!bus_count);
	puts("PASS late N_Br readiness isolated from another successful channel");
	timing_mode=0;
}
/*
*********************************************************************************************************
*                                        test_priority
* Description: Verify scheduling priority among pending transport frame classes.
* Parameters : None.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void test_priority(void)
{
	struct bus_frame_t f; // Captured CAN frame and its submission metadata.
	struct tp_can_frame_t ff={0}; // Captured FirstFrame.
	setup(0,8,0);
	assert(can_iso_tp_manager_N_USData_request(&manager,0,TP_PHYSICAL,tester[0].tx,2)==TP_STATUS_OK);
	assert(can_iso_tp_manager_N_USData_request(&manager,1,TP_PHYSICAL,tester[1].tx,2)==TP_STATUS_OK);
	assert(can_iso_tp_manager_N_USData_request(&manager,0,TP_FUNCTIONAL,functional_data,2)==TP_STATUS_OK);
	ff.id=tester[1].link.config.address.physical_rx_id;ff.dlc=8;ff.data[0]=0x10;ff.data[1]=20;
	assert(can_iso_tp_manager_L_Data_indication(&manager,&ff)==TP_STATUS_OK);
	assert(bus_count==1);
	f=pop_frame();assert(can_iso_tp_manager_L_Data_confirm(&manager,&f.msg,0,f.token)==TP_STATUS_OK);
	f=pop_frame();assert(f.msg.data[0]==0x30);
	assert(can_iso_tp_manager_L_Data_confirm(&manager,&f.msg,0,f.token)==TP_STATUS_OK);
	f=pop_frame();assert(f.msg.id.id==0x7df);
	assert(can_iso_tp_manager_L_Data_confirm(&manager,&f.msg,0,f.token)==TP_STATUS_OK);
	f=pop_frame();assert(f.link==&tester[1].link&&f.msg.data[0]==2);
	assert(can_iso_tp_manager_L_Data_confirm(&manager,&f.msg,0,f.token)==TP_STATUS_OK);
	assert(tester[0].confirms[0]==1&&tester[0].confirms[1]==1&&tester[1].confirms[0]==1);
	puts("PASS one-mailbox scheduling priority FC then functional SF then physical data");
}
/*
*********************************************************************************************************
*                                        test_functional_burst_fairness
* Description: Check that functional traffic cannot starve physical transmission.
* Parameters : None.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void test_functional_burst_fairness(void)
{
	struct can_iso_tp_init_t c; // Channel initialization settings.
	struct bus_frame_t f; // Captured CAN frame and its submission metadata.
	unsigned accepted /* Count or collection of driver-accepted submissions. */ = 0, i /* Iteration index for the current loop. */;
	uint16_t id; // CAN identifier and frame format, or numeric channel identifier.
	priority_limit_override = 3;
	setup(0,8,0);
	assert(manager.config.scheduler.priority_burst_limit == 3);
	config(&tester[2],&c,0,0,0,8);
	c.address.channel_mode = TP_CHANNEL_FUNCTIONAL_ONLY;
	c.address.functional_tx_id.id = 0x7de;
	c.rx_buffer = NULL; c.rx_buffer_capacity = 0; c.callbacks.N_USData_indication = NULL;
	assert(can_iso_tp_manager_add_channel(&manager,2,&tester[2].link,NULL,&c)==TP_STATUS_OK);
	assert(can_iso_tp_manager_N_USData_request(&manager,0,TP_FUNCTIONAL,functional_data,2)==TP_STATUS_OK);
	assert(can_iso_tp_manager_N_USData_request(&manager,2,TP_FUNCTIONAL,functional_data,2)==TP_STATUS_OK);
	assert(can_iso_tp_manager_N_USData_request(&manager,1,TP_PHYSICAL,tester[1].tx,2)==TP_STATUS_OK);
	//Keep two functional lanes continuously offered while one physical frame is pending.
	for(i=0;i<16;i++)
	{
		assert(bus_count==1);
		f=pop_frame();
		assert(can_iso_tp_manager_L_Data_confirm(&manager,&f.msg,0,f.token)==TP_STATUS_OK);
		if(f.link==&tester[1].link)
			break;
		id=can_iso_tp_get_channel_id(f.link);
		assert(id==0||id==2);
		accepted++;
		assert(can_iso_tp_manager_N_USData_request(&manager,id,TP_FUNCTIONAL,functional_data,2)==TP_STATUS_OK);
	}
	assert(i<16 && accepted==3 && tester[1].confirms[0]==1 && tester[1].result[0]==N_OK);
	assert(tester[0].confirms[1]>=1 && tester[2].confirms[1]>=1);
	while(bus_count)
	{
		f=pop_frame();
		assert(can_iso_tp_manager_L_Data_confirm(&manager,&f.msg,0,f.token)==TP_STATUS_OK);
	}
	priority_limit_override = 0;
	puts("PASS configurable burst limit gives physical TX a turn under sustained dual functional traffic");
}

/*
*********************************************************************************************************
*                                        test_fc_burst_count_fairness
* Description: Check that FC burst accounting permits service of lower priority lanes.
* Parameters : None.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void test_fc_burst_count_fairness(void)
{
	struct bus_frame_t f; // Captured CAN frame and its submission metadata.
	struct tp_can_frame_t ff /* Captured FirstFrame. */={0},cf /* Captured ConsecutiveFrame. */={0};
	unsigned i /* Iteration index for the current loop. */,k /* Iteration index for a nested loop or channel selection. */,id /* CAN identifier and frame format, or numeric channel identifier. */,sequence /* Current expected frame or scheduling order. */[2]={0,0},fc_count /* Number of captured FlowControl frames. */=0,physical_seen /* Count of physical submissions observed by the test. */=0,functional_seen /* Count of functional submissions observed by the test. */=0;
	priority_limit_override=2;
	setup(0,8,1);
	//Two independent segmented receptions continuously offer next-block FCs.
	ff.dlc=8;ff.data[0]=0x12;ff.data[1]=0; //512 bytes; enough for many blocks.
	ff.id=tester[0].link.config.address.physical_rx_id;
	assert(can_iso_tp_manager_L_Data_indication(&manager,&ff)==TP_STATUS_OK);
	ff.id=tester[1].link.config.address.physical_rx_id;
	assert(can_iso_tp_manager_L_Data_indication(&manager,&ff)==TP_STATUS_OK);
	assert(can_iso_tp_manager_N_USData_request(&manager,0,TP_PHYSICAL,tester[0].tx,2)==TP_STATUS_OK);
	assert(can_iso_tp_manager_N_USData_request(&manager,2,TP_FUNCTIONAL,functional_data,2)==TP_STATUS_OK);
	for(i=0;i<10 && (!physical_seen||!functional_seen);i++)
	{
		assert(bus_count==1);
		f=pop_frame();
		assert(can_iso_tp_manager_L_Data_confirm(&manager,&f.msg,0,f.token)==TP_STATUS_OK);
		if(f.msg.data[0]==0x30)
		{
			id=can_iso_tp_get_channel_id(f.link);
			assert(id<=1);
			fc_count++;
			cf.id=tester[id].link.config.address.physical_rx_id;cf.dlc=8;
			for(k=0;k<tester[id].link.config.flow_control.fc_bs;k++)
			{
				now_us+=(id?300u:100u);
				cf.data[0]=(uint8_t)(0x20|(++sequence[id]&15u));
				assert(can_iso_tp_manager_L_Data_indication(&manager,&cf)==TP_STATUS_OK);
			}
		}
		else if(f.link==&tester[2].link)
			functional_seen=1;
		else if(f.link==&tester[0].link)
			physical_seen=1;
		else
			assert(0);
	}
	assert(physical_seen && functional_seen && fc_count<=3 && tester[0].result[0]==N_OK && tester[2].result[1]==N_OK);
	assert(sequence[0] && sequence[1]); //Independent FC round-robin cursors.
	priority_limit_override=0;
	puts("PASS sustained FC traffic grants both physical and functional opportunities with independent FC round robin");
}

/*
*********************************************************************************************************
*                                        test_urgent_fc_priority
* Description: Verify that urgent FC frames are exempt from ordinary burst limits.
* Parameters : None.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void test_urgent_fc_priority(void)
{
	struct bus_frame_t f; // Captured CAN frame and its submission metadata.
	struct tp_can_frame_t ff={0}; // Captured FirstFrame.
	priority_limit_override=1;
	timing_mode=1;setup(0,8,0);
	assert(can_iso_tp_manager_N_USData_request(&manager,0,TP_FUNCTIONAL,functional_data,2)==TP_STATUS_OK);
	assert(can_iso_tp_manager_N_USData_request(&manager,1,TP_PHYSICAL,tester[1].tx,2)==TP_STATUS_OK);
	ff.id=tester[0].link.config.address.physical_rx_id;ff.dlc=8;ff.data[0]=0x10;ff.data[1]=20;
	assert(can_iso_tp_manager_L_Data_indication(&manager,&ff)==TP_STATUS_OK);
	now_us+=1500; //N_Ar=2 ms; FC is now within the 1 ms urgency window.
	f=pop_frame();assert(f.msg.id.id==0x7df);
	assert(can_iso_tp_manager_L_Data_confirm(&manager,&f.msg,0,f.token)==TP_STATUS_OK);
	f=pop_frame();assert(f.msg.data[0]==0x30); //Urgency overrides the physical promotion.
	assert(can_iso_tp_manager_L_Data_confirm(&manager,&f.msg,0,f.token)==TP_STATUS_OK);
	f=pop_frame();assert(f.link==&tester[1].link);
	assert(can_iso_tp_manager_L_Data_confirm(&manager,&f.msg,0,f.token)==TP_STATUS_OK);
	assert(tester[1].result[0]==N_OK);
	priority_limit_override=0;timing_mode=0;
	puts("PASS imminent FC deadline overrides burst promotion without losing physical service");
}
/*
*********************************************************************************************************
*                                        main
* Description: Run the logical channel scheduling and isolation tests.
* Parameters : None.
* Return     : Zero on successful completion; nonzero on reported failure.
* Notes      : None.
*********************************************************************************************************
*/
int main(void)
{
	test_config();
	test_sparse_channels();
	run_parallel(0,8,0,100);
	run_parallel(0,8,1,100);
	run_parallel(0,8,1,2000);
#ifdef SUPPORT_CAN_FD
	run_parallel(1,15,0,100);
	run_parallel(1,12,1,100);
#endif
	test_isolation();
	test_parallel_timers();
	test_functional_retry();
	test_poll_flood();
	test_fault();
	test_priority();
	test_functional_burst_fairness();
	test_fc_burst_count_fairness();
	test_urgent_fc_priority();
	cleanup();
	return 0;
}

#else
/*
*********************************************************************************************************
*                                        main
* Description: Run the logical channel scheduling and isolation tests.
* Parameters : None.
* Return     : Zero on successful completion; nonzero on reported failure.
* Notes      : None.
*********************************************************************************************************
*/
int main(void){puts("SKIP multi-channel tests: ISO_TP_MAX_CHANNELS < 4");return 0;}
#endif
