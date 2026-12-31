/*
*********************************************************************************************************
*                                        test_tp_integration.c
* Description : V9.1 TP and DL integration tests using simulated vendor drivers.
*********************************************************************************************************
*/
//Integrate with the real V9.1 TP shared library; replace only the vendor driver.
#include "Data_Link.h"
#include "mock_bus.h"
#include "dl_platform.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
// Maximum payload buffer capacity for each TP integration-test lane.
#define N 8192
static uint64_t ids[2]; // Physical channel identifiers obtained by enumeration.
static int legacy; // Flag indicating driver-reported rather than verified transmit confirmation.
static struct DL_Capabilities caps; // Backend capability information.
struct endpoint;
// Opaque TP link storage and N-SDU buffers for one integration-test lane.
struct lane {
	struct endpoint* ep; // Parent test endpoint owning the lane.
	can_iso_tp_link_t* link; // Opaque TP logical channel handle used for routing.
	void* link_storage; // Storage used as an opaque TP link or allocated link memory.
	void* physical_storage; // Caller-owned opaque TP physical-channel storage.
	// rx: Caller-owned TP receive reassembly buffer.
	// tx: Application-owned N-SDU transmit buffer retained through final confirmation.
	// received: Buffer containing the payload copied from the final TP receive indication.
	uint8_t rx[N], tx[N], received[N];
	// tx_len: Number of bytes submitted by the current test lane.
	// received_len: Number of bytes reassembled by the current test lane.
	uint32_t tx_len, received_len;
	int tx_done; // Count of final transmit confirmations for the lane.
};
// Integration-test endpoint containing a physical DL channel, TP manager and lanes.
struct endpoint {
	DL_Handle_t* dl; // Physical DL handle owned by the test endpoint.
	can_iso_tp_manager_t* manager; // Opaque TP manager handle.
	void* manager_storage; // Storage used as an opaque TP manager or allocated manager memory.
	struct lane lane[2]; // Physical transport lanes within the test endpoint.
	struct lane functional; // Independent functional transmit lane within the test endpoint.
};
/*
*********************************************************************************************************
*                                        delay_us
* Description : Pause the integration test between TP processing passes.
* Parameters  : None.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
static void delay_us(void)
{
#ifdef _WIN32
	Sleep(1);
#else
	struct timespec t /* POSIX time value for a monotonic sample or timed wait. */={0,100000};nanosleep(&t,NULL);
#endif
}
/*
*********************************************************************************************************
*                                        tx_done
* Description : Verify the final TP send confirmation against the submitted payload and update the lane
*               counter.
* Parameters  : link : [I] Opaque TP logical channel pointer.
*               type : [I] Physical or functional addressing type.
*               p : [I] Borrowed N-SDU payload data.
*               len : [I] N-SDU payload length in bytes.
*               r : [I] Final N-SDU transport result.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
static void TP_CALL tx_done(can_iso_tp_link_t* link,tp_addressing_type_t type,
	const uint8_t* p,uint32_t len,tp_result_t r)
{
	struct lane* l /* Integration-test logical lane state. */=can_iso_tp_get_user_context(link);(void)type;
	assert(r==N_OK && len==l->tx_len && !memcmp(p,l->tx,len));l->tx_done++;
}
/*
*********************************************************************************************************
*                                        rx_done
* Description : Verify and copy the received N-SDU to the integration-test lane.
* Parameters  : link : [I] Opaque TP logical channel pointer.
*               p : [I] Borrowed N-SDU payload data.
*               len : [I] N-SDU payload length in bytes.
*               r : [I] Final N-SDU transport result.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
static void TP_CALL rx_done(can_iso_tp_link_t* link,const uint8_t* p,uint32_t len,tp_result_t r)
{
	struct lane* l=can_iso_tp_get_user_context(link); // Integration-test logical lane state.
	assert(r==N_OK && len<=N && !l->received_len);
	memcpy(l->received,p,len);l->received_len=len;
}
/*
*********************************************************************************************************
*                                        add_lane
* Description : Allocate opaque TP channel and optional physical state, configure the lane and bind it
*               to DL.
* Parameters  : e : [I/O] Test endpoint containing the DL handle, TP manager and lanes.
*               l : [I/O] Logical test lane owning payload and opaque TP storage.
*               abi : [I] ABI size information for allocating opaque channel storage.
*               id : [I] Logical TP channel identifier.
*               txid : [I] Transmit CAN identifier for the logical channel.
*               rxid : [I] Receive CAN identifier for the logical channel.
*               fd : [I] Nonzero to use CAN FD.
*               functional : [I] Nonzero for a functional-only lane.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
static void add_lane(struct endpoint* e,struct lane* l,struct tp_abi_info_t* abi,
	uint16_t id,uint32_t txid,uint32_t rxid,int fd,int functional)
{
	struct can_iso_tp_init_t c; // Logical TP channel initialization settings.
	can_iso_tp_init_defaults(&c); c.user_context=l; l->ep=e;
	c.callbacks.N_USData_confirm=tx_done;
	c.callbacks.N_USData_indication=rx_done;
	c.flow_control.tx_dlc=fd?15:8;
	l->link_storage=calloc(1,abi->link_size);assert(l->link_storage);
	if(functional) {
		c.address.channel_mode=TP_CHANNEL_FUNCTIONAL_ONLY;
		c.address.functional_tx_id.id=txid;c.address.functional_tx_id.is_fd=fd;
	} else {
		l->physical_storage=calloc(1,abi->physical_size);assert(l->physical_storage);
		c.address.physical_tx_id.id=txid;c.address.physical_rx_id.id=rxid;
		c.address.physical_tx_id.is_fd=fd;c.address.physical_rx_id.is_fd=fd;
		c.rx_buffer=l->rx;c.rx_buffer_capacity=sizeof(l->rx);
		c.flow_control.fc_bs=8;
		c.timing.n_as_ms=500;c.timing.n_ar_ms=500;c.timing.n_cs_ms=200;
	}
	assert(can_iso_tp_manager_add_channel_in_storage(e->manager,id,l->link_storage,abi->link_size,
		l->physical_storage,functional?0:abi->physical_size,&c,&l->link)==TP_STATUS_OK);
	assert(DL_BindLink(e->dl,l->link)==DL_OK);
}
/*
*********************************************************************************************************
*                                        init_endpoint
* Description : Initialize an opaque TP manager, open a DL channel and register physical and functional
*               test lanes.
* Parameters  : e : [I/O] Test endpoint containing the DL handle, TP manager and lanes.
*               tester : [I] Nonzero to initialize the tester rather than the peer ECU.
*               fd : [I] Nonzero to use CAN FD.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
static void init_endpoint(struct endpoint* e,int tester,int fd)
{
	struct tp_abi_info_t abi; // TP ABI layout information for opaque storage allocation.
	struct can_iso_tp_manager_init_t m={0}; // TP manager initialization settings and callback registration.
	// d: CAN channel initialization configuration.
	// callbacks: Upper-layer callback table and associated TP manager.
	// status: Native driver status, queried channel status or current error code.
	struct DL_ChannelConfig d;struct DL_Callbacks callbacks;uint32_t status;
	assert(can_iso_tp_get_abi_info(&abi,sizeof(abi))==TP_STATUS_OK && abi.can_frame_size==76);
	DL_InitDefaults(&d);d.can_mode=fd?DL_ISO_CAN_FD:DL_CLASSIC_CAN;d.brs=(uint8_t)fd;
	if(legacy)d.tx_confirm_mode=DL_TX_CONFIRM_DRIVER_REPORTED;
	assert(DL_OpenChannel(ids[tester?0:1],&e->dl,&status)==DL_OK);
	assert(DL_InitChannel(e->dl,&d,&status)==DL_OK);
	m.get_time_us=DL_GetTimeUs;m.L_Data_request=DL_L_Data_request;
	m.scheduler.dispatch_mode=TP_DISPATCH_PROCESS_ONLY;
	m.scheduler.retry_interval_us=100;
	e->manager_storage=calloc(1,abi.manager_size);assert(e->manager_storage);
	assert(can_iso_tp_manager_create_in_storage(e->manager_storage,abi.manager_size,&m,&e->manager)==TP_STATUS_OK);
	callbacks.manager=e->manager;
	callbacks.L_Data_indication=can_iso_tp_manager_L_Data_indication;
	callbacks.L_Data_confirm=can_iso_tp_manager_L_Data_confirm;
	assert(DL_SetCallbacks(e->dl,&callbacks)==DL_OK);
	add_lane(e,&e->lane[0],&abi,0,tester?0x7C1:0x7C2,tester?0x7C2:0x7C1,fd,0);
	add_lane(e,&e->lane[1],&abi,1,tester?0x7C7:0x7C8,tester?0x7C8:0x7C7,fd,0);
	if(tester)add_lane(e,&e->functional,&abi,2,0x7df,0,fd,1);
	assert(DL_StartChannel(e->dl)==DL_OK);
}
/*
*********************************************************************************************************
*                                        submit
* Description : Fill the test N-SDU with a deterministic byte pattern and submit it on the selected
*               addressing lane.
* Parameters  : l : [I/O] Logical test lane owning payload and opaque TP storage.
*               len : [I] N-SDU payload length in bytes.
*               seed : [I] Seed byte for the deterministic payload pattern.
*               type : [I] Vendor device type, frame flags or addressing type.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
static void submit(struct lane* l,uint32_t len,uint8_t seed,uint8_t type)
{
	uint32_t i /* Current loop or array index. */;l->tx_len=len;
	for(i=0;i<len;i++)l->tx[i]=(uint8_t)(i+seed);
	assert(can_iso_tp_N_USData_request(l->link,type,l->tx,len)==TP_STATUS_OK);
}
/*
*********************************************************************************************************
*                                        stop_endpoint
* Description : Drain TP, stop and close DL, verify confirmation accounting and release opaque manager
*               storage.
* Parameters  : e : [I/O] Test endpoint containing the DL handle, TP manager and lanes.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
static void stop_endpoint(struct endpoint* e)
{
	// state: Current TP manager lifecycle state.
	// stats: DL statistics snapshot used by the test or status query.
	tp_manager_state_t state;struct DL_Statistics stats;
	uint64_t deadline=DL_GetTimeUs(NULL)+2000000u; // Absolute timeout for the current integration test operation.
	assert(can_iso_tp_manager_request_stop(e->manager,TP_STOP_DRAIN,1000)==TP_STATUS_OK);
	do {
		tp_status_t rc=can_iso_tp_manager_process(e->manager); // TP API or callback admission status.
		assert(rc==TP_STATUS_OK||rc==TP_STATUS_STOPPED);
		assert(can_iso_tp_manager_get_state(e->manager,&state)==TP_STATUS_OK);
		assert(DL_GetTimeUs(NULL)<deadline);delay_us();
	}while(state!=TP_MANAGER_STOPPED);
	assert(DL_StopChannel(e->dl,1000)==DL_OK);
	assert(DL_GetStatistics(e->dl,&stats)==DL_OK);
	assert(stats.tx_accepted==stats.tx_confirmed+stats.tx_driver_reported && !stats.tx_unconfirmed && !stats.tx_unmatched &&
		!stats.callback_errors && !stats.driver_errors);
	assert(DL_CloseChannel(e->dl)==DL_OK);
	assert(can_iso_tp_manager_dl_quiesced(e->manager)==TP_STATUS_OK);
	assert(can_iso_tp_manager_destroy(e->manager)==TP_STATUS_OK);
	for(unsigned i /* Current loop or array index. */=0;i<2;i++){free(e->lane[i].physical_storage);free(e->lane[i].link_storage);}
	free(e->functional.link_storage);free(e->manager_storage);
}
/*
*********************************************************************************************************
*                                        run
* Description : Exercise bidirectional segmented TP transfers and concurrent functional transmission
*               over a mock backend.
* Parameters  : fd : [I] Nonzero to use CAN FD.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
static void run(int fd)
{
	// a: Integration-test endpoint state.
	// b: Integration-test endpoint state.
	struct endpoint *a=calloc(1,sizeof(*a)),*b=calloc(1,sizeof(*b));
	uint64_t deadline; // Absolute timeout for the current integration test operation.
	assert(a&&b);mock_reset();mock_connect(1);
	// info: Channel enumeration output record or array.
	// selector: Manual vendor device selection for enumeration.
	// count: Number of available, queued or processed items.
	// status: Native driver status, queried channel status or current error code.
	struct DL_ChannelInfo info[3];struct DL_DeviceSelector selector={4,0};uint32_t count,status;
	assert(DL_EnumerateChannels(legacy?&selector:NULL,info,3,&count,&status)==DL_OK&&count==(!strcmp(caps.backend_name,"Vector")?3u:2u));
	ids[0]=info[0].channel_id;ids[1]=info[1].channel_id;
	init_endpoint(a,1,fd);init_endpoint(b,0,fd);
	submit(&a->lane[0],8192,1,TP_PHYSICAL);
	submit(&b->lane[0],4096,2,TP_PHYSICAL);
	submit(&a->lane[1],503,3,TP_PHYSICAL);
	submit(&b->lane[1],317,4,TP_PHYSICAL);
	submit(&a->functional,2,5,TP_FUNCTIONAL);
	deadline=DL_GetTimeUs(NULL)+20000000u;
	for(;;) {
		int done=a->functional.tx_done==1; // Flag indicating that all requested segmented and functional transfers have completed.
		assert(can_iso_tp_manager_process(a->manager)==TP_STATUS_OK);
		assert(can_iso_tp_manager_process(b->manager)==TP_STATUS_OK);
		for(unsigned i /* Current loop or array index. */=0;i<2;i++)
			done=done&&a->lane[i].tx_done==1&&b->lane[i].tx_done==1&&a->lane[i].received_len&&b->lane[i].received_len;
		if(done)break;
		assert(DL_GetTimeUs(NULL)<deadline);delay_us();
	}
	for(unsigned i /* Current loop or array index. */=0;i<2;i++) {
		assert(a->lane[i].received_len==b->lane[i].tx_len && !memcmp(a->lane[i].received,b->lane[i].tx,b->lane[i].tx_len));
		assert(b->lane[i].received_len==a->lane[i].tx_len && !memcmp(b->lane[i].received,a->lane[i].tx,a->lane[i].tx_len));
	}
	stop_endpoint(a);stop_endpoint(b);assert(DL_Shutdown()==DL_OK);free(a);free(b);
	printf("PASS actual V9.1 TP + mock %s DL: %s 8192/4096/503/317 bytes bidirectional + functional SF\n",caps.backend_name,fd?"CAN FD":"Classic CAN");
}
/*
*********************************************************************************************************
*                                        main
* Description : Run Classic CAN and supported CAN FD TP/DL loopback integration tests.
* Parameters  : None.
* Return      : Zero on success; nonzero on a reported failure.
* Notes       : None.
*********************************************************************************************************
*/
int main(void){assert(DL_GetCapabilities(&caps)==DL_OK);legacy=!!(caps.flags&DL_CAP_DRIVER_REPORTED_TX); run(0);if(caps.flags&DL_CAP_ISO_CAN_FD)run(1);return 0;}
