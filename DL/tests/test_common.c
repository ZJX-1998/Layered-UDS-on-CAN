/*
*********************************************************************************************************
*                                        test_common.c
* Description : Cross-backend lifecycle, routing, transmission and fault regression tests.
*********************************************************************************************************
*/
//Link the same test separately against all three adapters without vendor headers.
#include "Data_Link.h"
#include "mock_bus.h"
#include "dl_platform.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static dl_lock_t lock=DL_LOCK_STATIC; // Exclusive synchronization object for shared state.
// confirmed: Number of recorded transmit confirmation callbacks.
// failed: Number of recorded unsuccessful confirmations.
// received: Received N-SDU buffer or count of receive indications.
static unsigned confirmed,failed,received;
static uint64_t last_token; // Token saved by the most recent confirmation callback.
static struct tp_can_frame_t last; // Most recently captured callback frame.
// link_storage: Storage used as an opaque TP link or allocated link memory.
// manager_storage: Storage used as an opaque TP manager or allocated manager memory.
static int link_storage[3], manager_storage[2];
/*
*********************************************************************************************************
*                                        indication
* Description : Record a frame received through the registered TP admission callback.
* Parameters  : manager : [I] Opaque TP manager handle.
*               f : [I] CAN frame associated with the operation.
* Return      : TP_STATUS_OK.
* Notes       : None.
*********************************************************************************************************
*/
static tp_status_t DL_CALL indication(can_iso_tp_manager_t* manager,const struct tp_can_frame_t* f)
{ assert(manager);dl_lock(&lock);received++;last=*f;dl_unlock(&lock);return TP_STATUS_OK; }
/*
*********************************************************************************************************
*                                        confirm
* Description : Record the final DL transmission confirmation, matching token and error count.
* Parameters  : manager : [I] Opaque TP manager handle.
*               f : [I] CAN frame associated with the operation.
*               error : [I] Completion status: zero for success, nonzero for failure.
*               token : [I] Unique TP token identifying the submitted frame.
* Return      : TP_STATUS_OK.
* Notes       : None.
*********************************************************************************************************
*/
static tp_status_t DL_CALL confirm(can_iso_tp_manager_t* manager,const struct tp_can_frame_t* f,int8_t error,uint64_t token)
{ assert(manager);dl_lock(&lock);confirmed++;failed+=error!=0;last_token=token;last=*f;dl_unlock(&lock);return TP_STATUS_OK; }
/*
*********************************************************************************************************
*                                        wait_count
* Description : Wait for test confirmation and receive counters to reach the expected values.
* Parameters  : c : [I] Expected minimum number of transmit confirmations.
*               r : [I] Expected minimum number of receive indications.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
static void wait_count(unsigned c,unsigned r)
{
	uint64_t end=DL_GetTimeUs(NULL)+3000000; // Numeric conversion end pointer or bounded test deadline.
	for(;;){int done /* Flag indicating expected callback counts are satisfied. */;dl_lock(&lock);done=confirmed>=c&&received>=r;dl_unlock(&lock);if(done)return;
		assert(DL_GetTimeUs(NULL)<end);
#ifdef _WIN32
		Sleep(1);
#else
		struct timespec t /* POSIX time value for a monotonic sample or timed wait. */={0,1000000};nanosleep(&t,NULL);
#endif
	}
}
/*
*********************************************************************************************************
*                                        reset_counts
* Description : Reset captured callbacks, results and tokens before the next test case.
* Parameters  : None.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
static void reset_counts(void){dl_lock(&lock);confirmed=failed=received=0;last_token=0;dl_unlock(&lock);}
/*
*********************************************************************************************************
*                                        deadline
* Description : Compute a future send-submission deadline for the test.
* Parameters  : None.
* Return      : Absolute deadline in microseconds.
* Notes       : None.
*********************************************************************************************************
*/
static uint64_t deadline(void){return DL_GetTimeUs(NULL)+200000;}
/*
*********************************************************************************************************
*                                        setup
* Description : Open and configure a mock physical channel and bind its simulated TP links.
* Parameters  : id : [I] Backend-defined physical channel identifier.
*               index : [I] Zero-based physical device or fixture index.
*               legacy : [I] Nonzero to select the legacy driver-reported confirmation mode.
*               fd : [I] Nonzero to use CAN FD.
* Return      : Initialized and started DL handle.
* Notes       : None.
*********************************************************************************************************
*/
static DL_Handle_t* setup(uint64_t id, int index, int legacy, int fd)
{
	// h: Registered physical DL handle.
	// cfg: CAN channel initialization configuration.
	// status: Native driver status, queried channel status or current error code.
	DL_Handle_t* h=NULL;struct DL_ChannelConfig cfg;uint32_t status;
	struct DL_Callbacks callbacks={(can_iso_tp_manager_t*)&manager_storage[index],indication,confirm}; // Upper-layer callback table and associated TP manager.
	assert(DL_OpenChannel(id,&h,&status)==DL_OK && h);
	assert(DL_StartChannel(h)==DL_NOT_READY);
	assert(DL_InitDefaults(&cfg)==DL_OK);
	if(legacy) {
		assert(DL_InitChannel(h,&cfg,&status)==DL_NOT_SUPPORTED);
		cfg.tx_confirm_mode=DL_TX_CONFIRM_DRIVER_REPORTED;
		cfg.can_mode=DL_ISO_CAN_FD;
		assert(DL_InitChannel(h,&cfg,&status)==DL_NOT_SUPPORTED);
		cfg.can_mode=DL_CLASSIC_CAN;
	}
	if(fd){cfg.can_mode=DL_ISO_CAN_FD;cfg.brs=1;}
	cfg.tx_confirm_timeout_ms=100;
	assert(DL_InitChannel(h,&cfg,&status)==DL_OK);
	assert(DL_InitChannel(h,&cfg,&status)==DL_BUSY);
	assert(DL_SetCallbacks(h,&callbacks)==DL_OK);
	assert(DL_BindLink(h,(can_iso_tp_link_t*)&link_storage[index])==DL_OK);
	if(index==0)assert(DL_BindLink(h,(can_iso_tp_link_t*)&link_storage[2])==DL_OK);
	assert(DL_StartChannel(h)==DL_OK); return h;
}
/*
*********************************************************************************************************
*                                        close_handle
* Description : Stop and close the supplied test DL handle, asserting success.
* Parameters  : h : [I/O] Registered physical DL handle.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
static void close_handle(DL_Handle_t* h){assert(DL_StopChannel(h,200)==DL_OK);assert(DL_CloseChannel(h)==DL_OK);}
/*
*********************************************************************************************************
*                                        main
* Description : Exercise the shared DL lifecycle, routing, transmit policies and fault handling against
*               a mock backend.
* Parameters  : None.
* Return      : Zero on success; nonzero on a reported failure.
* Notes       : None.
*********************************************************************************************************
*/
int main(void)
{
	// abi: DL ABI layout and capacity information.
	// caps: Backend capability information.
	// list: Channel enumeration output record or array.
	struct DL_AbiInfo abi;struct DL_Capabilities caps;struct DL_ChannelInfo list[3];
	// selector: Manual vendor device selection for enumeration.
	// stats: DL statistics snapshot used by the test or status query.
	// channel_status: Snapshot of current channel lifecycle and bus state.
	struct DL_DeviceSelector selector={4,0};struct DL_Statistics stats;struct DL_ChannelStatus channel_status;
	// n: Current item count, byte count, timing or clock quantity.
	// status: Native driver status, queried channel status or current error code.
	// open_before: Open counter snapshot before creating test channels.
	// close_before: Close counter snapshot before closing test channels.
	uint32_t n,status,open_before,close_before;
	// a: Registered physical DL handle.
	// b: Registered physical DL handle.
	// other: Additional handle used to test invalid or duplicate opening.
	DL_Handle_t *a,*b,*other;
	struct tp_can_frame_t frame={0}; // Portable CAN frame data and addressing flags.
	can_iso_tp_link_t* link=(can_iso_tp_link_t*)&link_storage[0]; // Opaque TP logical channel handle used for routing.
	can_iso_tp_link_t* link_b=(can_iso_tp_link_t*)&link_storage[1]; // Opaque TP link bound to the second test channel.
	can_iso_tp_link_t* link_func=(can_iso_tp_link_t*)&link_storage[2]; // Opaque functional TP link bound to the first test channel.
	int legacy; // Flag indicating driver-reported rather than verified transmit confirmation.
	uint32_t expected_channels;
	assert(DL_GetAbiInfo(&abi,sizeof(abi))==DL_OK && abi.abi_version==2 && abi.frame_size==76);
	assert(DL_GetCapabilities(&caps)==DL_OK);legacy=!!(caps.flags&DL_CAP_MANUAL_ENUM);
	mock_reset();
	// The Vector mock also exposes one virtual CAN channel, enabled by the existing adapter.
	expected_channels = !strcmp(caps.backend_name,"Vector") ? 3u : 2u;
	if(legacy)assert(DL_EnumerateChannels(NULL,NULL,0,&n,&status)==DL_NOT_SUPPORTED);
	assert(DL_EnumerateChannels(legacy?&selector:NULL,NULL,0,&n,&status)==DL_OK&&n==expected_channels);
	assert(DL_EnumerateChannels(legacy?&selector:NULL,list,1,&n,&status)==DL_BUFFER_TOO_SMALL&&n==expected_channels);
	assert(DL_EnumerateChannels(legacy?&selector:NULL,list,3,&n,&status)==DL_OK&&n==expected_channels);
	assert(list[0].channel_id!=list[1].channel_id);
	open_before=mock_open_count();close_before=mock_close_count();
	a=setup(list[0].channel_id,0,legacy,0);b=setup(list[1].channel_id,1,legacy,0);
	assert(DL_OpenChannel(list[0].channel_id,&other,&status)==DL_BUSY&&!other);
	assert(DL_Shutdown()==DL_BUSY);
	assert(DL_GetChannelStatus(a,&channel_status)==DL_OK && channel_status.state==DL_CHANNEL_RUNNING);
	assert(DL_CloseChannel(a)==DL_BUSY);
	assert(DL_BindLink(a,link_b)==DL_BUSY);
	if(legacy)assert(mock_open_count()==open_before+1);
	frame.id.id=0x7C3;frame.dlc=8;frame.data[0]=2;frame.data[1]=0x10;frame.data[2]=3;
	assert(DL_L_Data_request(link,&frame,1,0)==TP_DL_EXPIRED);
	frame.dlc=9;assert(DL_L_Data_request(link,&frame,1,deadline())==TP_DL_ERROR);frame.dlc=8;
	if(!legacy){mock_set_echo(0);mock_set_busy(1);assert(DL_L_Data_request(link,&frame,1,deadline())==TP_DL_BUSY);mock_set_busy(0);}
	assert(DL_L_Data_request(link,&frame,2,deadline())==TP_DL_OK);
	if(!legacy) {
		assert(DL_L_Data_request(link_func,&frame,3,deadline())==TP_DL_BUSY);
		assert(DL_GetStatistics(a,&stats)==DL_OK && stats.tx_confirmed==0 && stats.pending==1);
		mock_inject(0,&frame,1);
	}
	wait_count(1,0);
	assert(DL_GetStatistics(a,&stats)==DL_OK&&stats.tx_accepted==1);
	assert(legacy?stats.tx_driver_reported==1&&stats.tx_confirmed==0:stats.tx_confirmed==1&&stats.tx_driver_reported==0);
	frame.id.id=0x7C4;mock_inject(0,&frame,0);wait_count(1,1);
	mock_set_echo(1);frame.id.id=0x7df;
	assert(DL_L_Data_request(link_func,&frame,4,deadline())==TP_DL_OK);
	assert(DL_L_Data_request(link_b,&frame,5,deadline())==TP_DL_OK);
	wait_count(3,1);
	close_handle(a);
	if(legacy)assert(mock_close_count()==close_before);
	assert(DL_L_Data_request(link,&frame,6,deadline())==TP_DL_ERROR);
	assert(DL_L_Data_request(link_b,&frame,7,deadline())==TP_DL_OK);wait_count(4,1);
	close_handle(b);
	if(legacy)assert(mock_close_count()==close_before+1);
	printf("PASS %s common lifecycle, enumeration, two physical channels, multiple links, TX policies\n",caps.backend_name);
	//For verified-confirmation backends, never invent success on timeout, loss, mismatch or driver failure.
	if(!legacy) {
		reset_counts();a=setup(list[0].channel_id,0,0,0);mock_set_echo(0);
		assert(DL_L_Data_request(link,&frame,10,deadline())==TP_DL_OK);
		wait_count(1,0);assert(failed==1&&last_token==10);
		assert(DL_L_Data_request(link,&frame,11,deadline())==TP_DL_ERROR);close_handle(a);
		reset_counts();a=setup(list[0].channel_id,0,0,0);
		assert(DL_L_Data_request(link,&frame,12,deadline())==TP_DL_OK);
		frame.id.id++;mock_inject(0,&frame,1);wait_count(1,0);assert(failed==1&&last_token==12);
		close_handle(a);
		reset_counts();a=setup(list[0].channel_id,0,0,0);
		assert(DL_L_Data_request(link,&frame,13,deadline())==TP_DL_OK);mock_set_fault(0);
		wait_count(1,0);assert(failed==1);close_handle(a);
	} else {
		reset_counts();a=setup(list[0].channel_id,0,1,0);mock_set_busy(1);
		assert(DL_L_Data_request(link,&frame,20,deadline())==TP_DL_ERROR);
		assert(DL_GetStatistics(a,&stats)==DL_OK&&stats.state==DL_CHANNEL_FAULT&&!stats.tx_accepted&&!stats.tx_driver_reported);
		close_handle(a);mock_set_busy(0);
	}
	printf("PASS %s mismatch/missing confirmation or legacy failure handling\n",caps.backend_name);
	if(caps.flags&DL_CAP_ISO_CAN_FD) {
		reset_counts();mock_set_echo(1);a=setup(list[0].channel_id,0,0,1);
		frame.id.id=0x18daf17b;frame.id.is_extended=1;frame.id.is_fd=1;frame.dlc=15;memset(frame.data,0xa5,64);
		assert(DL_L_Data_request(link,&frame,21,deadline())==TP_DL_OK);wait_count(1,0);
		assert(!failed&&last.id.id==frame.id.id&&last.dlc==15&&!memcmp(last.data,frame.data,64));close_handle(a);
		puts("PASS CAN FD 64-byte extended frame");
	}
	assert(DL_Shutdown()==DL_OK);return 0;
}
