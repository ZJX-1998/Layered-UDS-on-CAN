/*
*********************************************************************************************************
*                                        mock_pcan.c
* Description : Simulated PCAN-Basic driver and physical CAN buses.
*********************************************************************************************************
*/
#include "mock_pcan.h"
#include <string.h>
#include <stdio.h>
// Capacity of each simulated PCAN receive queue.
#define QUEUE_CAPACITY 4096
// Simulated PCAN channel state and driver event queue.
struct mock_channel {
	TPCANMsgFD q[QUEUE_CAPACITY]; // Bounded simulated receive queue.
	// head: Index of the oldest queued mock frame.
	// count: Number of occupied entries in the mock receive queue.
	// writes: Number of accepted simulated writes on the channel.
	// initialized: Nonzero when the channel has an initialization cleanup obligation.
	uint32_t head, count, writes, initialized;
	dl_event_t event; // Wake event or translated receive/confirmation event for the worker.
	TPCANStatus read_error; // Native PCAN error to return on the next mock read.
};
static dl_lock_t lock = DL_LOCK_STATIC; // Exclusive synchronization object for shared state.
static struct mock_channel buses[2]; // Per-physical-channel mock driver state.
// echo_enabled: Flag controlling generation of PCAN Echo messages.
// echo_supported: Flag controlling acceptance of the PCAN Echo-enable setting.
// connected: Flag enabling forwarding between simulated buses.
static int echo_enabled = 1, echo_supported = 1, connected;
static TPCANStatus write_error; // Native error injected into PCAN write operations.
/*
*********************************************************************************************************
*                                        bus
* Description : Map a mock PCAN channel handle to its simulated bus.
* Parameters  : h : [I] Native PCAN channel handle.
* Return      : Matching mock bus, or NULL if unknown.
* Notes       : None.
*********************************************************************************************************
*/
static struct mock_channel* bus(TPCANHandle h)
{
	return h == PCAN_USBBUS1 ? &buses[0] : h == PCAN_USBBUS2 ? &buses[1] : NULL;
}
/*
*********************************************************************************************************
*                                        push_locked
* Description : Append a PCAN message to an initialized mock queue and signal its receiver.
* Parameters  : b : [I/O] Mock bus holding the receive queue.
*               f : [I] CAN frame associated with the operation.
* Return      : None.
* Notes       : Caller holds the mock lock.
*********************************************************************************************************
*/
static void push_locked(struct mock_channel* b, const TPCANMsgFD* f)
{
	if (!b || !b->initialized) return;
	if (b->count == QUEUE_CAPACITY) { b->read_error = PCAN_ERROR_QOVERRUN; }
	else { b->q[(b->head+b->count)%QUEUE_CAPACITY] = *f; b->count++; }
	if (b->event) dl_event_signal(b->event);
}
/*
*********************************************************************************************************
*                                        mock_reset
* Description : Reset the simulated buses, driver state and test-control flags.
* Parameters  : None.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
void mock_reset(void)
{
	dl_lock(&lock); memset(buses, 0, sizeof(buses)); echo_enabled=echo_supported=1;
	connected=0; write_error=0; dl_unlock(&lock);
}
/*
*********************************************************************************************************
*                                        mock_echo_mode
* Description : Enable or disable simulated PCAN Echo generation.
* Parameters  : v : [I] Nonzero to generate simulated Echo messages.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
void mock_echo_mode(int v) { dl_lock(&lock); echo_enabled=v; dl_unlock(&lock); }
/*
*********************************************************************************************************
*                                        mock_echo_supported
* Description : Configure whether the mock PCAN backend accepts the Echo-enable parameter.
* Parameters  : v : [I] Nonzero to accept the Echo-enable request.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
void mock_echo_supported(int v) { dl_lock(&lock); echo_supported=v; dl_unlock(&lock); }
/*
*********************************************************************************************************
*                                        mock_write_status
* Description : Set the native result returned by subsequent simulated PCAN writes.
* Parameters  : v : [I] Native PCAN status to return on subsequent writes.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
void mock_write_status(TPCANStatus v) { dl_lock(&lock); write_error=v; dl_unlock(&lock); }
/*
*********************************************************************************************************
*                                        mock_connect
* Description : Enable or disable forwarding between simulated physical buses.
* Parameters  : v : [I] Nonzero to forward frames to the peer mock bus.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
void mock_connect(int v) { dl_lock(&lock); connected=v; dl_unlock(&lock); }
/*
*********************************************************************************************************
*                                        mock_push
* Description : Build a PCAN message and insert it into the selected mock receive queue.
* Parameters  : h : [I] Native PCAN channel handle.
*               id : [I] CAN identifier to inject into the mock receive queue.
*               type : [I] Vendor device type, frame flags or addressing type.
*               dlc : [I] CAN data length code.
*               data : [I] Input CAN payload bytes.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
void mock_push(TPCANHandle h, uint32_t id, uint8_t type, uint8_t dlc, const uint8_t* data)
{
	// f: Native PCAN message constructed for injection.
	// len: DLC-to-payload length lookup table for mock messages.
	TPCANMsgFD f = {0}; static const unsigned char len[16]={0,1,2,3,4,5,6,7,8,12,16,20,24,32,48,64};
	f.ID=id; f.MSGTYPE=type; f.DLC=dlc;
	if (data && dlc<=15) memcpy(f.DATA,data,len[dlc]);
	dl_lock(&lock); push_locked(bus(h),&f); dl_unlock(&lock);
}
/*
*********************************************************************************************************
*                                        mock_read_error
* Description : Set a native read error on a mock PCAN channel and wake its receiver.
* Parameters  : h : [I] Native PCAN channel handle.
*               status : [I] Native driver status or error code.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
void mock_read_error(TPCANHandle h, TPCANStatus status)
{
	struct mock_channel* b /* Mock PCAN physical channel state. */=bus(h); dl_lock(&lock);
	if (b) { b->read_error=status; if (b->event) dl_event_signal(b->event); }
	dl_unlock(&lock);
}
/*
*********************************************************************************************************
*                                        mock_write_count
* Description : Read the selected mock PCAN channel's accepted write count.
* Parameters  : h : [I] Native PCAN channel handle.
* Return      : Number of recorded writes.
* Notes       : None.
*********************************************************************************************************
*/
uint32_t mock_write_count(TPCANHandle h) { uint32_t n /* Snapshot of the accepted mock write counter. */; dl_lock(&lock); n=bus(h)->writes; dl_unlock(&lock); return n; }
/*
*********************************************************************************************************
*                                        mock_initialized
* Description : Check the recorded initialization state of a mock PCAN channel.
* Parameters  : h : [I] Native PCAN channel handle.
* Return      : Nonzero if initialized; zero otherwise.
* Notes       : None.
*********************************************************************************************************
*/
uint32_t mock_initialized(TPCANHandle h) { uint32_t n /* Snapshot of the mock initialization state. */; dl_lock(&lock); n=bus(h)->initialized; dl_unlock(&lock); return n; }
/*
*********************************************************************************************************
*                                        CAN_Initialize
* Description : Simulate initialization of a PCAN Classic CAN channel.
* Parameters  : h : [I] Native PCAN channel handle.
*               br : [I] Native PCAN Classic CAN timing code.
*               ty : [I] Legacy PCAN hardware type.
*               port : [I] Native port handle or legacy hardware I/O port.
*               irq : [I] Legacy PCAN interrupt number.
* Return      : PCAN_ERROR_OK or a native mock PCAN error.
* Notes       : None.
*********************************************************************************************************
*/
TPCANStatus __stdcall CAN_Initialize(TPCANHandle h,TPCANBaudrate br,TPCANType ty,DWORD port,WORD irq)
{
	struct mock_channel* b /* Mock PCAN physical channel state. */=bus(h); (void)br;(void)ty;(void)port;(void)irq;
	if (!b) return PCAN_ERROR_ILLHW;
	dl_lock(&lock);
	if (b->initialized) { dl_unlock(&lock); return PCAN_ERROR_INITIALIZE; }
	memset(b,0,sizeof(*b)); b->initialized=1; dl_unlock(&lock); return 0;
}
/*
*********************************************************************************************************
*                                        CAN_InitializeFD
* Description : Simulate PCAN FD initialization using the same mock channel lifecycle.
* Parameters  : h : [I] Native PCAN channel handle.
*               s : [I] Native PCAN FD timing string.
* Return      : PCAN_ERROR_OK or a native mock PCAN error.
* Notes       : None.
*********************************************************************************************************
*/
TPCANStatus __stdcall CAN_InitializeFD(TPCANHandle h,TPCANBitrateFD s)
{ (void)s; return CAN_Initialize(h,0,0,0,0); }
/*
*********************************************************************************************************
*                                        CAN_Uninitialize
* Description : Disable the selected simulated PCAN channel and clear its queue and event binding.
* Parameters  : h : [I] Native PCAN channel handle.
* Return      : PCAN_ERROR_OK or PCAN_ERROR_ILLHW.
* Notes       : None.
*********************************************************************************************************
*/
TPCANStatus __stdcall CAN_Uninitialize(TPCANHandle h)
{
	struct mock_channel* b=bus(h); // Mock PCAN physical channel state.
	if (!b) return PCAN_ERROR_ILLHW;
	dl_lock(&lock); b->initialized=0; b->event=NULL; b->head=b->count=0; dl_unlock(&lock); return 0;
}
/*
*********************************************************************************************************
*                                        CAN_SetValue
* Description : Simulate selected PCAN channel parameters, including Echo support and receive event
*               registration.
* Parameters  : h : [I] Native PCAN channel handle.
*               p : [I] Native PCAN parameter identifier.
*               value : [I] Input parameter value buffer.
*               size : [I] Available output or parameter buffer size in bytes.
* Return      : Native PCAN status.
* Notes       : None.
*********************************************************************************************************
*/
TPCANStatus __stdcall CAN_SetValue(TPCANHandle h,TPCANParameter p,void* value,DWORD size)
{
	// b: Mock PCAN physical channel state.
	// rc: Status returned by the current API or native operation.
	struct mock_channel* b=bus(h); TPCANStatus rc=0;
	if (!b) return PCAN_ERROR_ILLHW;
	dl_lock(&lock);
	if (p==PCAN_ALLOW_ECHO_FRAMES && !echo_supported) rc=PCAN_ERROR_ILLPARAMTYPE;
	if (p==PCAN_RECEIVE_EVENT) {
		if (size!=sizeof(b->event)) rc=PCAN_ERROR_ILLPARAMVAL;
		else memcpy(&b->event,value,size);
	}
	dl_unlock(&lock); return rc;
}
/*
*********************************************************************************************************
*                                        CAN_GetValue
* Description : Simulate PCAN attached-channel count and attached-channel information queries.
* Parameters  : h : [I] Native PCAN channel handle.
*               p : [I] Native PCAN parameter identifier.
*               value : [O] Destination for the requested native parameter.
*               size : [I] Available output or parameter buffer size in bytes.
* Return      : Native PCAN status.
* Notes       : None.
*********************************************************************************************************
*/
TPCANStatus __stdcall CAN_GetValue(TPCANHandle h,TPCANParameter p,void* value,DWORD size)
{
	// i: Current loop or array index.
	// out: Output channel-information buffer supplied to the mock.
	uint32_t i; TPCANChannelInformation* out=value;
	if (h!=PCAN_NONEBUS) return PCAN_ERROR_ILLHW;
	if (p==PCAN_ATTACHED_CHANNELS_COUNT && size==4) { *(DWORD*)value=2; return 0; }
	if (p!=PCAN_ATTACHED_CHANNELS || size<2*sizeof(*out)) return PCAN_ERROR_ILLPARAMVAL;
	dl_lock(&lock);
	for (i=0;i<2;i++) {
		memset(&out[i],0,sizeof(*out)); out[i].channel_handle=(WORD)(PCAN_USBBUS1+i);
		out[i].device_id=i+1; out[i].device_features=FEATURE_FD_CAPABLE;
		out[i].channel_condition=buses[i].initialized?PCAN_CHANNEL_OCCUPIED:PCAN_CHANNEL_AVAILABLE;
		strcpy(out[i].device_name,"Mock PCAN USB FD");
	}
	dl_unlock(&lock);return 0;
}
/*
*********************************************************************************************************
*                                        CAN_GetStatus
* Description : Return the native status of a recognized mock PCAN handle.
* Parameters  : h : [I] Native PCAN channel handle.
* Return      : PCAN_ERROR_OK or PCAN_ERROR_ILLHW.
* Notes       : None.
*********************************************************************************************************
*/
TPCANStatus __stdcall CAN_GetStatus(TPCANHandle h)
{ return bus(h)?PCAN_ERROR_OK:PCAN_ERROR_ILLHW; }
/*
*********************************************************************************************************
*                                        CAN_GetErrorText
* Description : Format a simulated PCAN error string.
* Parameters  : status : [I] Native driver status or error code.
*               lang : [I] Requested native language identifier.
*               text : [O] Destination text buffer.
* Return      : PCAN_ERROR_OK.
* Notes       : None.
*********************************************************************************************************
*/
TPCANStatus __stdcall CAN_GetErrorText(TPCANStatus status,WORD lang,LPSTR text)
{ (void)lang; snprintf(text,256,"mock status 0x%X",status); return 0; }
/*
*********************************************************************************************************
*                                        CAN_WriteFD
* Description : Simulate a PCAN write, optional Echo and peer-bus forwarding.
* Parameters  : h : [I] Native PCAN channel handle.
*               msg : [I] Native CAN message.
* Return      : Native PCAN status.
* Notes       : None.
*********************************************************************************************************
*/
TPCANStatus __stdcall CAN_WriteFD(TPCANHandle h,TPCANMsgFD* msg)
{
	// b: Mock PCAN physical channel state.
	// rc: Status returned by the current API or native operation.
	// echo: Simulated Echo message or Echo generation enable flag.
	struct mock_channel* b=bus(h); TPCANStatus rc; TPCANMsgFD echo=*msg;
	if (!b) return PCAN_ERROR_ILLHW;
	dl_lock(&lock); rc=write_error;
	if (!rc && b->initialized) {
		b->writes++;
		if (echo_enabled) { echo.MSGTYPE|=PCAN_MESSAGE_ECHO; push_locked(b,&echo); }
		if (connected) push_locked(b==&buses[0]?&buses[1]:&buses[0],msg);
	} else if (!b->initialized) rc=PCAN_ERROR_INITIALIZE;
	dl_unlock(&lock); return rc;
}
/*
*********************************************************************************************************
*                                        CAN_Write
* Description : Convert a Classic CAN message to the mock's FD-sized event representation and submit it.
* Parameters  : h : [I] Native PCAN channel handle.
*               msg : [I] Native CAN message.
* Return      : Native PCAN status.
* Notes       : None.
*********************************************************************************************************
*/
TPCANStatus __stdcall CAN_Write(TPCANHandle h,TPCANMsg* msg)
{
	TPCANMsgFD f /* Native PCAN CAN FD message. */={0}; f.ID=msg->ID; f.MSGTYPE=msg->MSGTYPE; f.DLC=msg->LEN;
	if (msg->LEN<=8) memcpy(f.DATA,msg->DATA,msg->LEN);
	return CAN_WriteFD(h,&f);
}
/*
*********************************************************************************************************
*                                        CAN_ReadFD
* Description : Return a queued mock PCAN FD event or the configured native receive error.
* Parameters  : h : [I] Native PCAN channel handle.
*               msg : [O] Received message destination.
*               ts : [O] Optional microsecond receive timestamp destination.
* Return      : Native PCAN status.
* Notes       : None.
*********************************************************************************************************
*/
TPCANStatus __stdcall CAN_ReadFD(TPCANHandle h,TPCANMsgFD* msg,TPCANTimestampFD* ts)
{
	// b: Mock PCAN physical channel state.
	// rc: Status returned by the current API or native operation.
	struct mock_channel* b=bus(h); TPCANStatus rc=0;
	if (!b) return PCAN_ERROR_ILLHW;
	dl_lock(&lock);
	if (b->read_error) { rc=b->read_error; b->read_error=0; }
	else if (!b->count) rc=PCAN_ERROR_QRCVEMPTY;
	else { *msg=b->q[b->head]; b->head=(b->head+1)%QUEUE_CAPACITY; b->count--; if(ts) *ts=dl_clock_us(); }
	dl_unlock(&lock); return rc;
}
/*
*********************************************************************************************************
*                                        CAN_Read
* Description : Read a mock PCAN event and convert it into a Classic CAN message.
* Parameters  : h : [I] Native PCAN channel handle.
*               msg : [O] Received message destination.
*               ts : [O] Unused timestamp destination in this Classic CAN mock.
* Return      : Native PCAN status.
* Notes       : None.
*********************************************************************************************************
*/
TPCANStatus __stdcall CAN_Read(TPCANHandle h,TPCANMsg* msg,TPCANTimestamp* ts)
{
	// f: Native PCAN CAN FD message.
	// rc: Status returned by the current API or native operation.
	TPCANMsgFD f; TPCANStatus rc=CAN_ReadFD(h,&f,NULL); (void)ts;
	if (!rc) { msg->ID=f.ID; msg->MSGTYPE=f.MSGTYPE; msg->LEN=f.DLC; memcpy(msg->DATA,f.DATA,8); }
	return rc;
}

#include "mock_bus.h"
/*
*********************************************************************************************************
*                                        mock_set_echo
* Description : Control generation of simulated transmit-completion events; legacy ControlCAN does not
*               support Echo.
* Parameters  : enabled : [I] Nonzero to enable the simulated behavior.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
void mock_set_echo(int enabled) { mock_echo_mode(enabled); }
/*
*********************************************************************************************************
*                                        mock_set_fault
* Description : Inject a receive or bus fault into the selected mock bus.
* Parameters  : bus_index : [I] Zero-based simulated physical bus index.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
void mock_set_fault(unsigned bus_index) { mock_read_error((TPCANHandle)(PCAN_USBBUS1+bus_index),PCAN_ERROR_QOVERRUN); }
/*
*********************************************************************************************************
*                                        mock_set_busy
* Description : Configure a simulated driver submission failure or busy response.
* Parameters  : enabled : [I] Nonzero to enable the simulated behavior.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
void mock_set_busy(int enabled) { mock_write_status(enabled?PCAN_ERROR_QXMTFULL:0); }
/*
*********************************************************************************************************
*                                        mock_inject
* Description : Inject a frame or simulated transmit-completion event on the selected mock bus.
* Parameters  : bus_index : [I] Zero-based simulated physical bus index.
*               f : [I] CAN frame associated with the operation.
*               tx : [I] Nonzero for a simulated transmit completion; legacy backend ignores it.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
void mock_inject(unsigned bus_index,const struct tp_can_frame_t* f,int tx)
{
	uint8_t type=(f->id.is_extended?PCAN_MESSAGE_EXTENDED:0)|(f->id.is_fd?PCAN_MESSAGE_FD:0)|(tx?PCAN_MESSAGE_ECHO:0); // Native message flags or vendor device type.
	mock_push((TPCANHandle)(PCAN_USBBUS1+bus_index),f->id.id,type,f->dlc,f->data);
}
/*
*********************************************************************************************************
*                                        mock_open_count
* Description : Report the mock's physical-device open counter, if tracked.
* Parameters  : None.
* Return      : Zero; this mock does not track device opens.
* Notes       : None.
*********************************************************************************************************
*/
unsigned mock_open_count(void) { return 0; }
/*
*********************************************************************************************************
*                                        mock_close_count
* Description : Report the mock's physical-device close counter, if tracked.
* Parameters  : None.
* Return      : Zero; this mock does not track device closes.
* Notes       : None.
*********************************************************************************************************
*/
unsigned mock_close_count(void) { return 0; }
