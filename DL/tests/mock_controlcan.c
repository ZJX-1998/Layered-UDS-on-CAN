/*
*********************************************************************************************************
*                                        mock_controlcan.c
* Description : Simulated ControlCAN driver and physical CAN buses.
*********************************************************************************************************
*/
#include "controlcan_api.h"
#include "mock_bus.h"
#include <assert.h>
#include <string.h>
// Capacity of the bounded simulated receive queue.
#define QUEUE 4096u
// Mock per-channel lifecycle state and bounded receive queue.
// q: Bounded simulated receive queue.
// head: Index of the oldest queued mock frame.
// count: Number of occupied entries in the mock receive queue.
// init: Nonzero when the simulated channel has been initialized.
// active: Nonzero when the channel has been activated.
// fault: Injected driver error or pending mock fault indicator.
struct bus { VCI_CAN_OBJ q[QUEUE]; unsigned head,count,init,active;uint32_t fault; };
static struct bus buses[2]; // Per-physical-channel mock driver state.
static dl_lock_t lock=DL_LOCK_STATIC; // Exclusive synchronization object for shared state.
// opened: Flag indicating the simulated physical device is opened.
// connected: Flag enabling forwarding between simulated buses.
// busy: Flag causing simulated driver submission backpressure or rejection.
static int opened, connected, busy;
// opens: Number of recorded physical device or port opens.
// closes: Number of recorded physical device or port closes.
static unsigned opens,closes;
/*
*********************************************************************************************************
*                                        push
* Description : Append an event to an active mock bus's bounded receive queue.
* Parameters  : b : [I/O] Mock bus holding the receive queue.
*               f : [I] CAN frame associated with the operation.
* Return      : None.
* Notes       : Caller holds the mock lock.
*********************************************************************************************************
*/
static void push(struct bus* b,const VCI_CAN_OBJ* f)
{ if(b->active){assert(b->count<QUEUE);b->q[(b->head+b->count)%QUEUE]=*f;b->count++;} }
/*
*********************************************************************************************************
*                                        mock_reset
* Description : Reset the simulated buses, driver state and test-control flags.
* Parameters  : None.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
void mock_reset(void){dl_lock(&lock);memset(buses,0,sizeof(buses));opened=connected=busy=0;opens=closes=0;dl_unlock(&lock);}
/*
*********************************************************************************************************
*                                        mock_connect
* Description : Enable or disable forwarding between simulated physical buses.
* Parameters  : enabled : [I] Nonzero to enable the simulated behavior.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
void mock_connect(int enabled){dl_lock(&lock);connected=enabled;dl_unlock(&lock);}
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
void mock_set_echo(int enabled){(void)enabled;}
/*
*********************************************************************************************************
*                                        mock_set_fault
* Description : Inject a receive or bus fault into the selected mock bus.
* Parameters  : bus : [I] Zero-based simulated physical bus index.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
void mock_set_fault(unsigned bus){dl_lock(&lock);buses[bus].fault=ERR_CAN_BUSOFF;dl_unlock(&lock);}
/*
*********************************************************************************************************
*                                        mock_set_busy
* Description : Configure a simulated driver submission failure or busy response.
* Parameters  : enabled : [I] Nonzero to enable the simulated behavior.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
void mock_set_busy(int enabled){dl_lock(&lock);busy=enabled;dl_unlock(&lock);}
/*
*********************************************************************************************************
*                                        mock_inject
* Description : Inject a frame or simulated transmit-completion event on the selected mock bus.
* Parameters  : bus : [I] Zero-based simulated physical bus index.
*               f : [I] CAN frame associated with the operation.
*               tx : [I] Nonzero for a simulated transmit completion; legacy backend ignores it.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
void mock_inject(unsigned bus,const struct tp_can_frame_t* f,int tx)
{
	VCI_CAN_OBJ m /* Native ControlCAN Classic CAN frame. */={0};(void)tx;m.ID=f->id.id;m.ExternFlag=f->id.is_extended;m.DataLen=f->dlc;memcpy(m.Data,f->data,f->dlc);
	dl_lock(&lock);push(&buses[bus],&m);dl_unlock(&lock);
}
/*
*********************************************************************************************************
*                                        mock_open_count
* Description : Report the mock's physical-device open counter, if tracked.
* Parameters  : None.
* Return      : Open operation count.
* Notes       : None.
*********************************************************************************************************
*/
unsigned mock_open_count(void){return opens;}
/*
*********************************************************************************************************
*                                        mock_close_count
* Description : Report the mock's physical-device close counter, if tracked.
* Parameters  : None.
* Return      : Close operation count.
* Notes       : None.
*********************************************************************************************************
*/
unsigned mock_close_count(void){return closes;}
/*
*********************************************************************************************************
*                                        open_device
* Description : Simulate opening a supported physical ControlCAN device.
* Parameters  : type : [I] Vendor device type, frame flags or addressing type.
*               index : [I] Zero-based physical device or fixture index.
*               reserved : [I] Reserved native argument.
* Return      : 1 on success; 0 otherwise.
* Notes       : None.
*********************************************************************************************************
*/
static DWORD __stdcall open_device(DWORD type,DWORD index,DWORD reserved)
{ (void)reserved;if(type!=4||index)return 0;dl_lock(&lock);assert(!opened);opened=1;opens++;dl_unlock(&lock);return 1; }
/*
*********************************************************************************************************
*                                        close_device
* Description : Simulate releasing the physical ControlCAN device and its channel state.
* Parameters  : type : [I] Vendor device type, frame flags or addressing type.
*               index : [I] Zero-based physical device or fixture index.
* Return      : 1 on success.
* Notes       : None.
*********************************************************************************************************
*/
static DWORD __stdcall close_device(DWORD type,DWORD index)
{ (void)type;(void)index;dl_lock(&lock);assert(opened);memset(buses,0,sizeof(buses));opened=0;closes++;dl_unlock(&lock);return 1; }
/*
*********************************************************************************************************
*                                        info
* Description : Fill the simulated ControlCAN board information.
* Parameters  : type : [I] Vendor device type, frame flags or addressing type.
*               index : [I] Zero-based physical device or fixture index.
*               p : [O] Destination for native board information.
* Return      : 1 on success.
* Notes       : None.
*********************************************************************************************************
*/
static DWORD __stdcall info(DWORD type,DWORD index,PVCI_BOARD_INFO p)
{ (void)type;(void)index;memset(p,0,sizeof(*p));p->can_Num=2;strcpy(p->str_hw_Type,"Mock USBCAN2");strcpy(p->str_Serial_Num,"123");return 1; }
/*
*********************************************************************************************************
*                                        init
* Description : Validate the expected ControlCAN timing and mark the simulated channel initialized.
* Parameters  : type : [I] Vendor device type, frame flags or addressing type.
*               index : [I] Zero-based physical device or fixture index.
*               ch : [I] Zero-based channel index.
*               p : [I] Native CAN initialization settings.
* Return      : 1 on success.
* Notes       : None.
*********************************************************************************************************
*/
static DWORD __stdcall init(DWORD type,DWORD index,DWORD ch,PVCI_INIT_CONFIG p)
{ (void)type;(void)index;assert(ch<2&&p->Timing0==0&&p->Timing1==0x1c&&p->AccMask==UINT32_MAX);dl_lock(&lock);buses[ch].init=1;dl_unlock(&lock);return 1; }
/*
*********************************************************************************************************
*                                        start
* Description : Mark an initialized simulated ControlCAN channel active.
* Parameters  : type : [I] Vendor device type, frame flags or addressing type.
*               index : [I] Zero-based physical device or fixture index.
*               ch : [I] Zero-based channel index.
* Return      : 1 on success.
* Notes       : None.
*********************************************************************************************************
*/
static DWORD __stdcall start(DWORD type,DWORD index,DWORD ch)
{ (void)type;(void)index;dl_lock(&lock);assert(buses[ch].init);buses[ch].active=1;dl_unlock(&lock);return 1; }
/*
*********************************************************************************************************
*                                        reset
* Description : Clear the selected mock ControlCAN channel state.
* Parameters  : type : [I] Vendor device type, frame flags or addressing type.
*               index : [I] Zero-based physical device or fixture index.
*               ch : [I] Zero-based channel index.
* Return      : 1 on success.
* Notes       : None.
*********************************************************************************************************
*/
static DWORD __stdcall reset(DWORD type,DWORD index,DWORD ch)
{ (void)type;(void)index;dl_lock(&lock);memset(&buses[ch],0,sizeof(buses[ch]));dl_unlock(&lock);return 1; }
/*
*********************************************************************************************************
*                                        clear
* Description : Clear the receive queue on a simulated ControlCAN channel.
* Parameters  : type : [I] Vendor device type, frame flags or addressing type.
*               index : [I] Zero-based physical device or fixture index.
*               ch : [I] Zero-based channel index.
* Return      : 1 on success.
* Notes       : None.
*********************************************************************************************************
*/
static DWORD __stdcall clear(DWORD type,DWORD index,DWORD ch)
{ (void)type;(void)index;dl_lock(&lock);buses[ch].head=buses[ch].count=0;dl_unlock(&lock);return 1; }
/*
*********************************************************************************************************
*                                        error
* Description : Copy the configured mock ControlCAN error information.
* Parameters  : type : [I] Vendor device type, frame flags or addressing type.
*               index : [I] Zero-based physical device or fixture index.
*               ch : [I] Zero-based channel index.
*               p : [O] Destination for native error information.
* Return      : 1 on success.
* Notes       : None.
*********************************************************************************************************
*/
static DWORD __stdcall error(DWORD type,DWORD index,DWORD ch,PVCI_ERR_INFO p)
{ (void)type;(void)index;memset(p,0,sizeof(*p));dl_lock(&lock);p->ErrCode=ch<2?buses[ch].fault:ERR_DEVICENOTEXIST;dl_unlock(&lock);return 1; }
/*
*********************************************************************************************************
*                                        transmit
* Description : Simulate submitting one or more native frames to the mock backend.
* Parameters  : type : [I] Vendor device type, frame flags or addressing type.
*               index : [I] Zero-based physical device or fixture index.
*               ch : [I] Zero-based channel index.
*               p : [I] Native CAN frame array to transmit.
*               n : [I] Requested frame count to transmit or maximum frames to receive.
* Return      : 1 on simulated acceptance; 0 on simulated failure.
* Notes       : None.
*********************************************************************************************************
*/
static ULONG __stdcall transmit(DWORD type,DWORD index,DWORD ch,PVCI_CAN_OBJ p,ULONG n)
{ (void)type;(void)index;assert(n==1&&p->SendType==1);dl_lock(&lock);assert(buses[ch].active);if(busy){dl_unlock(&lock);return 0;}if(connected)push(&buses[1-ch],p);dl_unlock(&lock);return 1; }
/*
*********************************************************************************************************
*                                        receive
* Description : Read queued simulated receive frames or report an empty queue.
* Parameters  : type : [I] Vendor device type, frame flags or addressing type.
*               index : [I] Zero-based physical device or fixture index.
*               ch : [I] Zero-based channel index.
*               p : [O] Destination array for received native CAN frames.
*               n : [I] Requested frame count to transmit or maximum frames to receive.
*               wait : [I] Native receive wait interval in milliseconds.
* Return      : Number of frames copied into the receive buffer.
* Notes       : None.
*********************************************************************************************************
*/
static ULONG __stdcall receive(DWORD type,DWORD index,DWORD ch,PVCI_CAN_OBJ p,ULONG n,INT wait)
{
	ULONG count /* Number of available, queued or processed items. */=0;(void)type;(void)index;assert(wait==0);dl_lock(&lock);
	while(count<n&&buses[ch].count){p[count++]=buses[ch].q[buses[ch].head];buses[ch].head=(buses[ch].head+1)%QUEUE;buses[ch].count--;}
	dl_unlock(&lock);return count;
}
/*
*********************************************************************************************************
*                                        mock_controlcan_api
* Description : Populate a ControlCAN API table with simulated driver entry points.
* Parameters  : api : [O] Destination for the mock native API function table.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
void mock_controlcan_api(struct controlcan_api_t* api)
{ *api=(struct controlcan_api_t){open_device,close_device,info,init,start,reset,clear,error,transmit,receive}; }
