/*
*********************************************************************************************************
*                                        mock_vector.c
* Description : Simulated XL Driver API and physical CAN buses.
*********************************************************************************************************
*/
//Mock XL API: the real backend calls these functions through the vendor type definitions.
#include "vector_api.h"
#include "mock_bus.h"
#include <assert.h>
#include <string.h>
// Capacity of the bounded simulated receive queue.
#define QUEUE 4096u
// Queued mock CAN frame and its transmit-completion flag.
// frame: Portable CAN frame data and addressing flags.
// tx: Transmit submission result or transmit event indicator.
struct item { struct tp_can_frame_t frame; int tx; };
// Mock per-channel lifecycle state and bounded receive queue.
struct bus {
	struct item q[QUEUE]; // Bounded simulated receive queue.
	// head: Index of the oldest queued mock frame.
	// count: Number of occupied entries in the mock receive queue.
	// open: Nonzero when the simulated XL port is allocated.
	// active: Nonzero when the channel has been activated.
	// fd: CAN FD timing string, native configuration or format-selection flag.
	// fault: Injected driver error or pending mock fault indicator.
	unsigned head, count, open, active, fd, fault;
};
static struct bus buses[2]; // Per-physical-channel mock driver state.
static dl_lock_t lock = DL_LOCK_STATIC; // Exclusive synchronization object for shared state.
// connected: Flag enabling forwarding between simulated buses.
// echo: Simulated Echo message or Echo generation enable flag.
// busy: Flag causing simulated driver submission backpressure or rejection.
static int connected, echo = 1, busy;
// opens: Number of recorded physical device or port opens.
// closes: Number of recorded physical device or port closes.
static unsigned opens, closes;
/*
*********************************************************************************************************
*                                        bus_at
* Description : Map an XL port handle to the corresponding mock physical bus.
* Parameters  : port : [I] Native port handle or legacy hardware I/O port.
* Return      : Pointer to the selected mock bus; invalid ports fail the test assertion.
* Notes       : None.
*********************************************************************************************************
*/
static struct bus* bus_at(XLportHandle port) { assert(port == 1 || port == 2); return &buses[port - 1]; }
/*
*********************************************************************************************************
*                                        push
* Description : Append an event to an active mock bus's bounded receive queue.
* Parameters  : b : [I/O] Mock bus holding the receive queue.
*               f : [I] CAN frame associated with the operation.
*               tx : [I] Nonzero to indicate a simulated TX completion or notification request.
* Return      : None.
* Notes       : Caller holds the mock lock.
*********************************************************************************************************
*/
static void push(struct bus* b, const struct tp_can_frame_t* f, int tx)
{
	if (!b->active) return;
	assert(b->count < QUEUE);
	b->q[(b->head+b->count)%QUEUE] = (struct item){*f,tx}; b->count++;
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
	dl_lock(&lock); memset(buses,0,sizeof(buses)); connected=busy=0; echo=1; opens=closes=0; dl_unlock(&lock);
}
/*
*********************************************************************************************************
*                                        mock_connect
* Description : Enable or disable forwarding between simulated physical buses.
* Parameters  : enabled : [I] Nonzero to enable the simulated behavior.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
void mock_connect(int enabled) { dl_lock(&lock); connected=enabled; dl_unlock(&lock); }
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
void mock_set_echo(int enabled) { dl_lock(&lock); echo=enabled; dl_unlock(&lock); }
/*
*********************************************************************************************************
*                                        mock_set_fault
* Description : Inject a receive or bus fault into the selected mock bus.
* Parameters  : bus : [I] Zero-based simulated physical bus index.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
void mock_set_fault(unsigned bus) { dl_lock(&lock); buses[bus].fault=1; dl_unlock(&lock); }
/*
*********************************************************************************************************
*                                        mock_set_busy
* Description : Configure a simulated driver submission failure or busy response.
* Parameters  : enabled : [I] Nonzero to enable the simulated behavior.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
void mock_set_busy(int enabled) { dl_lock(&lock); busy=enabled; dl_unlock(&lock); }
/*
*********************************************************************************************************
*                                        mock_inject
* Description : Inject a frame or simulated transmit-completion event on the selected mock bus.
* Parameters  : bus : [I] Zero-based simulated physical bus index.
*               frame : [I] CAN frame associated with the operation.
*               tx : [I] Nonzero for a simulated transmit completion; legacy backend ignores it.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
void mock_inject(unsigned bus,const struct tp_can_frame_t* frame,int tx) { dl_lock(&lock); push(&buses[bus],frame,tx); dl_unlock(&lock); }
/*
*********************************************************************************************************
*                                        mock_open_count
* Description : Report the mock's physical-device open counter, if tracked.
* Parameters  : None.
* Return      : Open operation count.
* Notes       : None.
*********************************************************************************************************
*/
unsigned mock_open_count(void) { return opens; }
/*
*********************************************************************************************************
*                                        mock_close_count
* Description : Report the mock's physical-device close counter, if tracked.
* Parameters  : None.
* Return      : Close operation count.
* Notes       : None.
*********************************************************************************************************
*/
unsigned mock_close_count(void) { return closes; }
/*
*********************************************************************************************************
*                                        open_driver
* Description : Simulate opening the XL Driver interface.
* Parameters  : None.
* Return      : XL_SUCCESS.
* Notes       : None.
*********************************************************************************************************
*/
static XLstatus __stdcall open_driver(void) { return XL_SUCCESS; }
/*
*********************************************************************************************************
*                                        close_driver
* Description : Simulate closing the XL Driver interface.
* Parameters  : None.
* Return      : XL_SUCCESS.
* Notes       : None.
*********************************************************************************************************
*/
static XLstatus __stdcall close_driver(void) { return XL_SUCCESS; }
/*
*********************************************************************************************************
*                                        get_config
* Description : Report the two mock physical XL CAN channels and their capabilities.
* Parameters  : cfg : [O] Destination for the XL driver configuration.
* Return      : XL_SUCCESS.
* Notes       : None.
*********************************************************************************************************
*/
static XLstatus __stdcall get_config(XLdriverConfig* cfg)
{
	memset(cfg,0,sizeof(*cfg)); cfg->channelCount=3;
	for(unsigned i /* Current loop or array index. */=0;i<2;i++) {
		XLchannelConfig* c=&cfg->channel[i]; // Native XL physical channel configuration record.
		strcpy(c->name,"Mock Vector"); c->hwType=XL_HWTYPE_VN1630;
		c->channelMask=(XLaccess)1<<i; c->hwChannel=(unsigned char)i; c->serialNumber=123;
		c->channelBusCapabilities=XL_BUS_ACTIVE_CAP_CAN; c->channelCapabilities=XL_CHANNEL_FLAG_CANFD_ISO_SUPPORT|XL_CHANNEL_FLAG_CANFD_BOSCH_SUPPORT;
	}
	cfg->channel[2].hwType=XL_HWTYPE_VIRTUAL; cfg->channel[2].channelMask=4; cfg->channel[2].channelBusCapabilities=XL_BUS_ACTIVE_CAP_CAN;
	return XL_SUCCESS;
}
/*
*********************************************************************************************************
*                                        open_port
* Description : Simulate opening an XL port and granting its initialization access.
* Parameters  : port : [O] Destination for the opened XL port handle.
*               name : [I] Vendor DLL filename or native application name.
*               mask : [I] Native XL channel access mask.
*               permission : [I/O] Requested and granted native initialization access.
*               q : [I] Native receive queue capacity.
*               version : [I] XL interface version.
*               type : [I] Vendor device type, frame flags or addressing type.
* Return      : Native XL status.
* Notes       : None.
*********************************************************************************************************
*/
static XLstatus __stdcall open_port(XLportHandle* port,char* name,XLaccess mask,XLaccess* permission,unsigned int q,unsigned int version,unsigned int type)
{
	struct bus* b /* Simulated physical CAN bus state. */; (void)name;(void)q;(void)type; assert(mask==1||mask==2); assert(*permission==mask);
	*port=(XLportHandle)mask; dl_lock(&lock); b=bus_at(*port);
	assert(!b->open); b->open=1; b->fd=version==XL_INTERFACE_VERSION_V4; opens++; dl_unlock(&lock); return XL_SUCCESS;
}
/*
*********************************************************************************************************
*                                        close_port
* Description : Simulate releasing an XL port and reset its bus state.
* Parameters  : port : [I] Native port handle or legacy hardware I/O port.
* Return      : Native XL status.
* Notes       : None.
*********************************************************************************************************
*/
static XLstatus __stdcall close_port(XLportHandle port)
{
	dl_lock(&lock); memset(bus_at(port),0,sizeof(struct bus)); closes++; dl_unlock(&lock); return XL_SUCCESS;
}
/*
*********************************************************************************************************
*                                        set_classic
* Description : Validate Classic CAN timing settings supplied to the mock XL driver.
* Parameters  : p : [I] Native XL port handle.
*               mask : [I] Native XL channel access mask.
*               c : [I] Native CAN timing configuration to validate.
* Return      : Native XL status.
* Notes       : None.
*********************************************************************************************************
*/
static XLstatus __stdcall set_classic(XLportHandle p,XLaccess mask,XLchipParams* c)
{ (void)p;(void)mask;assert(c->bitRate==500000&&c->tseg1==13&&c->tseg2==2);return XL_SUCCESS; }
/*
*********************************************************************************************************
*                                        set_fd
* Description : Validate CAN FD timing settings supplied to the mock XL driver.
* Parameters  : p : [I] Native XL port handle.
*               mask : [I] Native XL channel access mask.
*               c : [I] Native CAN timing configuration to validate.
* Return      : Native XL status.
* Notes       : None.
*********************************************************************************************************
*/
static XLstatus __stdcall set_fd(XLportHandle p,XLaccess mask,XLcanFdConf* c)
{ (void)p;(void)mask;assert(c->arbitrationBitRate==500000&&c->dataBitRate==2000000);return XL_SUCCESS; }
/*
*********************************************************************************************************
*                                        set_output
* Description : Simulate setting the XL channel output mode.
* Parameters  : p : [I] Native XL port handle.
*               mask : [I] Native XL channel access mask.
*               mode : [I] Selected CAN or output mode.
* Return      : Native XL status.
* Notes       : None.
*********************************************************************************************************
*/
static XLstatus __stdcall set_output(XLportHandle p,XLaccess mask,int mode)
{ (void)p;(void)mask;(void)mode;return XL_SUCCESS; }
/*
*********************************************************************************************************
*                                        set_mode
* Description : Simulate configuring XL transmit notifications.
* Parameters  : p : [I] Native XL port handle.
*               mask : [I] Native XL channel access mask.
*               tx : [I] Nonzero to indicate a simulated TX completion or notification request.
*               rq : [I] Native transmit-request notification flag.
* Return      : Native XL status.
* Notes       : None.
*********************************************************************************************************
*/
static XLstatus __stdcall set_mode(XLportHandle p,XLaccess mask,int tx,int rq)
{ (void)p;(void)mask;assert(tx==1&&rq==0);return XL_SUCCESS; }
/*
*********************************************************************************************************
*                                        notification
* Description : Supply a mock XL receive-notification handle.
* Parameters  : p : [I] Native XL port handle.
*               h : [O] Destination for the mock receive notification handle.
*               level : [I] Receive queue notification threshold.
* Return      : Native XL status.
* Notes       : None.
*********************************************************************************************************
*/
static XLstatus __stdcall notification(XLportHandle p,XLhandle* h,int level)
{ (void)p;assert(level==1);*h=(XLhandle)(uintptr_t)1;return XL_SUCCESS; }
/*
*********************************************************************************************************
*                                        flush
* Description : Discard queued simulated XL receive events.
* Parameters  : p : [I] Native XL port handle.
* Return      : Native XL status.
* Notes       : None.
*********************************************************************************************************
*/
static XLstatus __stdcall flush(XLportHandle p)
{ dl_lock(&lock);bus_at(p)->count=bus_at(p)->head=0;dl_unlock(&lock);return XL_SUCCESS; }
/*
*********************************************************************************************************
*                                        activate
* Description : Activate the simulated XL channel.
* Parameters  : p : [I] Native XL port handle.
*               m : [I] XL channel access mask.
*               t : [I] Native bus type.
*               f : [I] Native activation flags.
* Return      : Native XL status.
* Notes       : None.
*********************************************************************************************************
*/
static XLstatus __stdcall activate(XLportHandle p,XLaccess m,unsigned int t,unsigned int f)
{ (void)m;(void)t;(void)f;dl_lock(&lock);bus_at(p)->active=1;dl_unlock(&lock);return XL_SUCCESS; }
/*
*********************************************************************************************************
*                                        deactivate
* Description : Deactivate the simulated XL channel.
* Parameters  : p : [I] Native XL port handle.
*               m : [I] XL channel access mask.
* Return      : Native XL status.
* Notes       : None.
*********************************************************************************************************
*/
static XLstatus __stdcall deactivate(XLportHandle p,XLaccess m)
{ (void)m;dl_lock(&lock);bus_at(p)->active=0;dl_unlock(&lock);return XL_SUCCESS; }
/*
*********************************************************************************************************
*                                        send
* Description : Simulate XL acceptance, transmit completion and peer-bus delivery.
* Parameters  : p : [I] Native XL port handle.
*               f : [I] CAN frame associated with the operation.
*               sent : [O] Destination for accepted frame count.
* Return      : Native XL status.
* Notes       : None.
*********************************************************************************************************
*/
static XLstatus send(XLportHandle p,struct tp_can_frame_t* f,unsigned int* sent)
{
	struct bus* b=bus_at(p); // Simulated physical CAN bus state.
	dl_lock(&lock);
	if (busy) { *sent=0;dl_unlock(&lock);return XL_ERR_QUEUE_IS_FULL; }
	assert(b->active); *sent=1;
	if(echo)push(b,f,1);
	if(connected)push(b==&buses[0]?&buses[1]:&buses[0],f,0);
	dl_unlock(&lock);return XL_SUCCESS;
}
/*
*********************************************************************************************************
*                                        transmit
* Description : Simulate submitting one or more native frames to the mock backend.
* Parameters  : p : [I] Native XL port handle.
*               m : [I] XL channel access mask.
*               n : [I/O] Requested and returned native event count.
*               ptr : [I] Native transmit event buffer.
* Return      : Native XL status.
* Notes       : None.
*********************************************************************************************************
*/
static XLstatus __stdcall transmit(XLportHandle p,XLaccess m,unsigned int* n,void* ptr)
{
	// e: Native XL Classic CAN event.
	// f: CAN frame, native message or function address associated with the operation.
	XLevent* e=ptr;struct tp_can_frame_t f={0};(void)m;
	assert(*n==1&&e->tag==XL_TRANSMIT_MSG);
	f.id.id=e->tagData.msg.id&~XL_CAN_EXT_MSG_ID;f.id.is_extended=!!(e->tagData.msg.id&XL_CAN_EXT_MSG_ID);
	f.dlc=(uint8_t)e->tagData.msg.dlc;memcpy(f.data,e->tagData.msg.data,f.dlc);return send(p,&f,n);
}
/*
*********************************************************************************************************
*                                        transmit_fd
* Description : Decode an XL FD transmit event into a common frame and pass it to the simulated bus.
* Parameters  : p : [I] Native XL port handle.
*               m : [I] XL channel access mask.
*               n : [I] Requested number of native events.
*               sent : [O] Destination for accepted frame count.
*               e : [I] Native FD transmit event array.
* Return      : Native XL status.
* Notes       : None.
*********************************************************************************************************
*/
static XLstatus __stdcall transmit_fd(XLportHandle p,XLaccess m,unsigned int n,unsigned int* sent,XLcanTxEvent* e)
{
	struct tp_can_frame_t f /* CAN frame, native message or function address associated with the operation. */={0};(void)m;assert(n==1&&e->tag==XL_CAN_EV_TAG_TX_MSG);
	f.id.id=e->tagData.canMsg.canId&~XL_CAN_EXT_MSG_ID;f.id.is_extended=!!(e->tagData.canMsg.canId&XL_CAN_EXT_MSG_ID);
	f.id.is_fd=!!(e->tagData.canMsg.msgFlags&XL_CAN_TXMSG_FLAG_EDL);
	f.dlc=e->tagData.canMsg.dlc;memcpy(f.data,e->tagData.canMsg.data,dlc_length[f.dlc]);return send(p,&f,sent);
}
/*
*********************************************************************************************************
*                                        pop
* Description : Remove the next simulated XL receive event or return the configured fault or empty
*               result.
* Parameters  : p : [I] Native XL port handle.
*               item : [O] Destination for the next queued mock event.
* Return      : Native XL status.
* Notes       : None.
*********************************************************************************************************
*/
static XLstatus pop(XLportHandle p,struct item* item)
{
	// b: Simulated physical CAN bus state.
	// result: Operation result or test process exit status.
	struct bus* b=bus_at(p);XLstatus result=XL_SUCCESS;
	dl_lock(&lock);if(b->fault){b->fault=0;result=XL_ERR_QUEUE_OVERRUN;}
	else if(!b->count)result=XL_ERR_QUEUE_IS_EMPTY;
	else {*item=b->q[b->head];b->head=(b->head+1)%QUEUE;b->count--;}
	dl_unlock(&lock);return result;
}
/*
*********************************************************************************************************
*                                        receive
* Description : Read queued simulated receive frames or report an empty queue.
* Parameters  : p : [I] Native XL port handle.
*               n : [I/O] Requested and returned native event count.
*               e : [O] Destination for the native receive event.
* Return      : Native XL status.
* Notes       : None.
*********************************************************************************************************
*/
static XLstatus __stdcall receive(XLportHandle p,unsigned int* n,XLevent* e)
{
	// item: Dequeued mock CAN frame and completion classification.
	// rc: Status returned by the current API or native operation.
	struct item item;XLstatus rc=pop(p,&item);*n=0;
	if(rc)return rc;
	*n=1;e->tag=XL_RECEIVE_MSG;e->tagData.msg.flags=item.tx?XL_CAN_MSG_FLAG_TX_COMPLETED:0;
	e->tagData.msg.id=item.frame.id.id|(item.frame.id.is_extended?XL_CAN_EXT_MSG_ID:0);
	e->tagData.msg.dlc=item.frame.dlc;memcpy(e->tagData.msg.data,item.frame.data,item.frame.dlc);return rc;
}
/*
*********************************************************************************************************
*                                        receive_fd
* Description : Convert one queued simulated XL event into its native FD representation.
* Parameters  : p : [I] Native XL port handle.
*               e : [O] Destination for the native receive event.
* Return      : Native XL status.
* Notes       : None.
*********************************************************************************************************
*/
static XLstatus __stdcall receive_fd(XLportHandle p,XLcanRxEvent* e)
{
	// item: Dequeued mock CAN frame and completion classification.
	// rc: Status returned by the current API or native operation.
	// m: Selected native receive or transmit-completion message union member.
	struct item item;XLstatus rc=pop(p,&item);XL_CAN_EV_RX_MSG* m;
	if(rc)return rc;
	e->tag=item.tx?XL_CAN_EV_TAG_TX_OK:XL_CAN_EV_TAG_RX_OK;
	m=item.tx?&e->tagData.canTxOkMsg:&e->tagData.canRxOkMsg;
	m->canId=item.frame.id.id|(item.frame.id.is_extended?XL_CAN_EXT_MSG_ID:0);
	m->msgFlags=item.frame.id.is_fd?XL_CAN_RXMSG_FLAG_EDL:0;m->dlc=item.frame.dlc;
	memcpy(m->data,item.frame.data,dlc_length[m->dlc]);return rc;
}
/*
*********************************************************************************************************
*                                        error_text
* Description : Return a printable mock XL driver error description.
* Parameters  : status : [I] Native driver status or error code.
* Return      : Pointer to a mock error string.
* Notes       : None.
*********************************************************************************************************
*/
static XLstringType __stdcall error_text(XLstatus status) { (void)status;return "mock XL status"; }
/*
*********************************************************************************************************
*                                        mock_vector_api
* Description : Populate an XL Driver API table with simulated driver entry points.
* Parameters  : api : [O] Destination for the mock native API function table.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
void mock_vector_api(struct vector_api_t* api)
{
	*api=(struct vector_api_t){open_driver,close_driver,get_config,open_port,close_port,set_classic,set_fd,set_output,set_mode,notification,flush,activate,deactivate,transmit,transmit_fd,receive,receive_fd,error_text};
}
