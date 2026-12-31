/*
*********************************************************************************************************
*                                        test_peak.c
* Description : PCAN-specific bit timing, confirmation and fault regression tests.
*********************************************************************************************************
*/
#include "Data_Link.h"
#include "mock_pcan.h"
#include "dl_backend.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
static dl_lock_t cb_lock=DL_LOCK_STATIC; // Lock protecting captured test callback results.
// confirmations: Number of recorded transmit confirmations.
// failures: Number of recorded failed transmit confirmations.
// rx_count: Number of buffered receive frames or recorded receive callbacks.
static unsigned confirmations, failures, rx_count;
static uint64_t last_token; // Token saved by the most recent confirmation callback.
static struct tp_can_frame_t last_frame; // Most recently captured CAN frame from a test callback.
static tp_status_t rx_result=TP_STATUS_OK; // Configured status to return from the receive-indication callback.
/*
*********************************************************************************************************
*                                        indication
* Description : Record a frame received through the registered TP admission callback.
* Parameters  : manager : [I] Opaque TP manager handle.
*               frame : [I] CAN frame associated with the operation.
* Return      : Configured TP admission result.
* Notes       : None.
*********************************************************************************************************
*/
static tp_status_t DL_CALL indication(can_iso_tp_manager_t* manager,const struct tp_can_frame_t* frame)
{
	tp_status_t rc; // TP API or callback admission status.
	assert(manager);
	dl_lock(&cb_lock); rx_count++; last_frame=*frame; rc=rx_result; dl_unlock(&cb_lock);return rc;
}
/*
*********************************************************************************************************
*                                        confirm
* Description : Record the final DL transmission confirmation, matching token and error count.
* Parameters  : manager : [I] Opaque TP manager handle.
*               frame : [I] CAN frame associated with the operation.
*               error : [I] Completion status: zero for success, nonzero for failure.
*               token : [I] Unique TP token identifying the submitted frame.
* Return      : TP_STATUS_OK.
* Notes       : None.
*********************************************************************************************************
*/
static tp_status_t DL_CALL confirm(can_iso_tp_manager_t* manager,const struct tp_can_frame_t* frame,int8_t error,uint64_t token)
{
	assert(manager);
	dl_lock(&cb_lock); confirmations++; failures+=error!=0; last_token=token; last_frame=*frame; dl_unlock(&cb_lock);return TP_STATUS_OK;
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
static void reset_counts(void)
{
	dl_lock(&cb_lock); confirmations=failures=rx_count=0; last_token=0; rx_result=TP_STATUS_OK; dl_unlock(&cb_lock);
}
/*
*********************************************************************************************************
*                                        delay
* Description : Sleep briefly to allow the simulated driver worker to run.
* Parameters  : None.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
static void delay(void)
{
#ifdef _WIN32
	Sleep(1);
#else
	struct timespec ts /* POSIX timespec for the monotonic clock or timed wait. */={0,1000000}; nanosleep(&ts,NULL);
#endif
}
/*
*********************************************************************************************************
*                                        wait_counts
* Description : Wait for the expected confirmation and receive counts with a bounded timeout.
* Parameters  : c : [I] Expected minimum number of transmit confirmations.
*               r : [I] Expected minimum number of receive indications.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
static void wait_counts(unsigned c,unsigned r)
{
	uint64_t end=DL_GetTimeUs(NULL)+3000000u; // Numeric conversion end pointer or bounded test deadline.
	for (;;) {
		int ok /* Flag indicating expected callback counts are satisfied. */; dl_lock(&cb_lock);ok=confirmations>=c&&rx_count>=r;dl_unlock(&cb_lock);
		if(ok)return;
		assert(DL_GetTimeUs(NULL)<end);delay();
	}
}
/*
*********************************************************************************************************
*                                        open_bus
* Description : Initialize and start a mock PCAN channel and bind its test TP link.
* Parameters  : channel : [I] Native physical channel identifier or index.
*               link : [I] Opaque TP logical channel pointer.
*               mode : [I] Selected CAN or output mode.
*               echo_timeout : [I] Transmit confirmation timeout in milliseconds.
* Return      : Initialized and started DL handle.
* Notes       : None.
*********************************************************************************************************
*/
static DL_Handle_t* open_bus(unsigned channel,can_iso_tp_link_t* link,dl_can_mode_t mode,uint32_t echo_timeout)
{
	// cfg: CAN channel initialization configuration.
	// cb: Upper-layer callback registration for the test channel.
	struct DL_ChannelConfig cfg; struct DL_Callbacks cb={(can_iso_tp_manager_t*)&cb_lock,indication,confirm};
	// h: Registered physical DL handle.
	// driver: Native driver status returned by a DL operation.
	DL_Handle_t* h=NULL; uint32_t driver;
	assert(DL_InitDefaults(&cfg)==DL_OK); cfg.can_mode=mode;cfg.tx_confirm_timeout_ms=echo_timeout;
	if (mode==DL_ISO_CAN_FD) cfg.brs=1;
	assert(DL_OpenChannel(channel,&h,&driver)==DL_OK);
	assert(DL_InitChannel(h,&cfg,&driver)==DL_OK);
	assert(DL_SetCallbacks(h,&cb)==DL_OK);
	assert(DL_BindLink(h,link)==DL_OK);
	assert(DL_StartChannel(h)==DL_OK);return h;
}
/*
*********************************************************************************************************
*                                        close_bus
* Description : Stop and close a mock PCAN handle, asserting successful cleanup.
* Parameters  : h : [I/O] Registered physical DL handle.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
static void close_bus(DL_Handle_t* h)
{
	assert(DL_StopChannel(h,100)==DL_OK);assert(DL_CloseChannel(h)==DL_OK);
}
/*
*********************************************************************************************************
*                                        make_frame
* Description : Construct a standard Classic CAN test frame with diagnostic payload bytes.
* Parameters  : None.
* Return      : Initialized CAN frame.
* Notes       : None.
*********************************************************************************************************
*/
static struct tp_can_frame_t make_frame(void)
{
	struct tp_can_frame_t f /* CAN frame, native message or function address associated with the operation. */={0}; f.id.id=0x7C1; f.dlc=8; f.data[0]=2;f.data[1]=0x10;f.data[2]=3;return f;
}
/*
*********************************************************************************************************
*                                        deadline
* Description : Compute a future send-submission deadline for the test.
* Parameters  : None.
* Return      : Absolute deadline in microseconds.
* Notes       : None.
*********************************************************************************************************
*/
static uint64_t deadline(void) { return DL_GetTimeUs(NULL)+200000u; }
/*
*********************************************************************************************************
*                                        main
* Description : Run the PCAN-specific timing, Echo, fault and lifecycle regression cases.
* Parameters  : None.
* Return      : Zero on success; nonzero on a reported failure.
* Notes       : None.
*********************************************************************************************************
*/
int main(void)
{
	// h: Registered physical DL handle.
	// j: Second physical channel handle in the PCAN test.
	DL_Handle_t *h,*j;
	struct DL_ChannelInfo channels[2]; // Channel enumeration output record or array.
	struct DL_ChannelConfig cfg; // CAN channel initialization configuration.
	struct DL_AbiInfo abi; // DL ABI layout and capacity information.
	struct DL_Statistics stats; // DL statistics snapshot used by the test or status query.
	// f: Valid test CAN frame used for transmission and Echo matching.
	// bad: Deliberately malformed CAN frame used in a validation case.
	struct tp_can_frame_t f=make_frame(), bad;
	// count: Number of available, queued or processed items.
	// status: Native driver status, queried channel status or current error code.
	uint32_t count,status;
	// btr: Classic CAN BTR register encoding.
	// sp: Actual CAN sample point returned by the timing calculator.
	uint16_t btr,sp;
	char fd[256]; // Buffer for the formatted PCAN CAN FD timing string.
	int link_storage[3]; // Storage used as an opaque TP link or allocated link memory.
	can_iso_tp_link_t* l=(can_iso_tp_link_t*)&link_storage[0]; // Logical link handle or test-lane state.
	can_iso_tp_link_t* l2=(can_iso_tp_link_t*)&link_storage[1]; // Second logical link used in the PCAN test.
	mock_reset(); reset_counts();
	assert(DL_GetAbiInfo(&abi,sizeof(abi))==DL_OK && abi.frame_size==76 && abi.tp_abi_version==10);
	assert(DL_EnumerateChannels(NULL,NULL,0,&count,&status)==DL_OK && count==2);
	assert(DL_EnumerateChannels(NULL,channels,1,&count,&status)==DL_BUFFER_TOO_SMALL);
	assert(DL_EnumerateChannels(NULL,channels,2,&count,&status)==DL_OK && channels[0].channel_id==0x51);
	assert(dl_calc_classic(500000,875,&btr,&sp)==DL_OK && btr==0x001c && sp==875);
	assert(dl_calc_classic(250000,875,&btr,&sp)==DL_OK && sp==875);
	assert(dl_calc_classic(0,875,&btr,&sp)==DL_INVALID_PARAM);
	assert(dl_calc_classic(499999,875,&btr,&sp)==DL_INVALID_PARAM);
	assert(dl_calc_fd(500000,875,2000000,800,fd,sizeof(fd))==DL_OK);
	assert(dl_calc_fd(500000,875,2000000,800,fd,2)==DL_BUFFER_TOO_SMALL);
	puts("PASS ABI, enumeration, classic/FD exact timing");
	DL_InitDefaults(&cfg);mock_echo_supported(0);
	assert(DL_OpenChannel(0x51,&h,&status)==DL_OK && !mock_initialized(0x51));
	assert(DL_InitChannel(h,&cfg,&status)==DL_NOT_SUPPORTED);
	assert(DL_CloseChannel(h)==DL_OK && !mock_initialized(0x51));
	mock_echo_supported(1);
	h=open_bus(0x51,l,DL_CLASSIC_CAN,200);
	assert(DL_OpenChannel(0x51,&j,&status)==DL_BUSY);
	assert(DL_Shutdown()==DL_BUSY);
	assert(DL_CloseChannel(h)==DL_BUSY);
	assert(DL_BindLink(h,l2)==DL_BUSY);
	assert(DL_L_Data_request(l,&f,1,0)==TP_DL_EXPIRED);
	bad=f;bad.dlc=16;assert(DL_L_Data_request(l,&bad,1,deadline())==TP_DL_ERROR);
	bad=f;bad.id.is_fd=1;assert(DL_L_Data_request(l,&bad,1,deadline())==TP_DL_ERROR);
	mock_write_status(PCAN_ERROR_QXMTFULL);
	assert(DL_L_Data_request(l,&f,1,deadline())==TP_DL_BUSY);
	mock_write_status(0);mock_echo_mode(0);
	assert(DL_L_Data_request(l,&f,2,deadline())==TP_DL_OK);
	assert(DL_L_Data_request(l,&f,3,deadline())==TP_DL_BUSY);
	assert(DL_GetStatistics(h,&stats)==DL_OK && stats.pending==1 && stats.tx_confirmed==0);
	mock_push(0x51,f.id.id,PCAN_MESSAGE_ECHO,f.dlc,f.data);
	wait_counts(1,0);
	assert(last_token==2 && !failures);
	mock_push(0x51,0x7C2,PCAN_MESSAGE_STANDARD,8,f.data);
	wait_counts(1,1);
	assert(last_frame.id.id==0x7C2);
	mock_push(0x51,0x7C2,PCAN_MESSAGE_RTR,8,f.data);
	mock_push(0x51,0x7C2,PCAN_MESSAGE_STANDARD,255,NULL);
	delay();
	assert(DL_L_Data_request(l,&f,3,deadline())==TP_DL_OK);
	mock_push(0x51,f.id.id,PCAN_MESSAGE_ECHO,8,f.data);
	wait_counts(2,1);
	assert(DL_GetStatistics(h,&stats)==DL_OK && stats.tx_confirmed==2 && stats.tx_accepted==2 &&
		stats.rx_ignored>=1 && stats.rx_invalid>=1);
	close_bus(h);puts("PASS strict Echo matching, deadline, busy, invalid frames, lifecycle");
	reset_counts(); mock_echo_mode(1);
	h=open_bus(0x51,l,DL_ISO_CAN_FD,200); j=open_bus(0x52,l2,DL_ISO_CAN_FD,200);
	f.id.id=0x18da7bf9;f.id.is_extended=1;f.id.is_fd=1;f.dlc=15;memset(f.data,0xa5,64);
	assert(DL_L_Data_request(l,&f,10,deadline())==TP_DL_OK);
	assert(DL_L_Data_request(l2,&f,11,deadline())==TP_DL_OK);
	wait_counts(2,0);assert(!failures);
	close_bus(h);assert(mock_initialized(0x52));close_bus(j);
	puts("PASS FD 64-byte extended frame and independent physical buses");
	reset_counts();mock_echo_mode(0);h=open_bus(0x51,l,DL_CLASSIC_CAN,20);f=make_frame();
	assert(DL_L_Data_request(l,&f,12,deadline())==TP_DL_OK);
	wait_counts(1,0);assert(failures==1 && last_token==12);
	assert(DL_L_Data_request(l,&f,13,deadline())==TP_DL_ERROR);
	mock_push(0x51,f.id.id,PCAN_MESSAGE_ECHO,8,f.data);
	close_bus(h);assert(confirmations==1);puts("PASS missing Echo locks fault; no false successful confirmation");
	reset_counts();h=open_bus(0x51,l,DL_CLASSIC_CAN,200);
	assert(DL_L_Data_request(l,&f,14,deadline())==TP_DL_OK);
	mock_push(0x51,f.id.id+1,PCAN_MESSAGE_ECHO,8,f.data);
	wait_counts(1,0);assert(failures==1 && last_token==14);
	close_bus(h);puts("PASS mismatched Echo rejected");
	reset_counts();h=open_bus(0x51,l,DL_CLASSIC_CAN,200);
	assert(DL_L_Data_request(l,&f,15,deadline())==TP_DL_OK);
	mock_read_error(0x51,PCAN_ERROR_QOVERRUN);wait_counts(1,0);assert(failures==1);
	assert(DL_GetStatistics(h,&stats)==DL_OK && stats.rx_overruns==1);
	close_bus(h);puts("PASS queue overrun fails outstanding request");
	reset_counts();h=open_bus(0x51,l,DL_CLASSIC_CAN,200);
	assert(DL_L_Data_request(l,&f,16,deadline())==TP_DL_OK);
	assert(DL_StopChannel(h,0)==DL_OK);assert(confirmations==1 && failures==1);
	assert(DL_StartChannel(h)==DL_NOT_READY);assert(DL_CloseChannel(h)==DL_OK);
	puts("PASS stop with outstanding frame, exactly one failure, no restart");
	reset_counts();h=open_bus(0x51,l,DL_CLASSIC_CAN,200);
	assert(DL_L_Data_request(l,&f,17,deadline())==TP_DL_OK);
	mock_read_error(0x51,PCAN_ERROR_BUSOFF);wait_counts(1,0);assert(failures==1);
	close_bus(h);puts("PASS bus-off fails outstanding request");
	reset_counts();h=open_bus(0x51,l,DL_CLASSIC_CAN,200);
	dl_lock(&cb_lock);rx_result=TP_STATUS_QUEUE_FULL;dl_unlock(&cb_lock);
	mock_push(0x51,0x7C2,PCAN_MESSAGE_STANDARD,8,f.data);
	wait_counts(0,1);
	for (unsigned i /* Current loop or array index. */=0;i<100;i++) { DL_GetStatistics(h,&stats); if(stats.callback_errors) break; delay(); }
	assert(stats.callback_errors==1 && DL_L_Data_request(l,&f,18,deadline())==TP_DL_ERROR);
	close_bus(h);puts("PASS TP admission fault propagated");
	assert(DL_Shutdown()==DL_OK);
	return 0;
}
