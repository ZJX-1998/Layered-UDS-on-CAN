/*
*********************************************************************************************************
*                                        test_threads.c
* Description: Regression test: Threads.
*********************************************************************************************************
*/
// Expose the POSIX.1-2008 API used by the test.
#define _POSIX_C_SOURCE 200809L
#include "test_shutdown.h"
#include "can_iso_tp_private.h"
#include <assert.h>
#include <stdio.h>
#include <stdatomic.h>
#include <pthread.h>
#include <time.h>
#include <sched.h>
#include <string.h>

// Number of concurrent producer threads in the thread test.
#define PRODUCERS 4
// Number of messages issued by each producer.
#define MESSAGES 2000
static struct can_iso_tp_link_t link; // Native logical channel storage.
static struct can_iso_tp_physical_t physical; // Physical transmit and receive context associated with the channel.
static uint8_t buff[1024]; // Application payload buffer used by a test producer.
static struct can_iso_tp_manager_t manager; // Manager instance for the simulated or active CAN bus.
static struct can_iso_tp_link_t channels[PRODUCERS]; // Registered logical channel handles indexed by channel ID.
static struct can_iso_tp_physical_t physical_channels[PRODUCERS]; // Native physical state storage for concurrent channels.
static uint8_t rx_buffers[PRODUCERS][1024]; // Receive reassembly storage for the test channels.
static atomic_uint sent[PRODUCERS]; // Captured outgoing CAN frame.
static int manager_mode /* Dispatch policy selected for the thread test. */, timestamp_mode /* Flag selecting explicit timestamp APIs. */;
static atomic_uint received[PRODUCERS]; // Received payload or count recorded by the fixture.
static atomic_int end_poll; // Atomic flag requesting the polling thread to stop.
static uint8_t req[2]={0x10,3}; // N-SDU request data used by the producer.
static struct tp_can_frame_t last; // Most recent frame, counter or timestamp recorded by the fixture.
static uint64_t last_token; // Most recent token observed by the fixture.
static int tx_result; // Most recent final transmit result.
/*
*********************************************************************************************************
*                                        manager_time_us
* Description: Read the clock used by the concurrent producer test.
* Parameters : arg : [I] Opaque context passed to the callback or thread.
* Return     : Current time in microseconds.
* Notes      : None.
*********************************************************************************************************
*/
static uint64_t TP_CALL manager_time_us(void* arg)
{
	struct timespec t; // POSIX timestamp or requested sleep duration.
	(void)arg;
	assert(clock_gettime(CLOCK_MONOTONIC,&t)==0);
	return (uint64_t)t.tv_sec*1000000u+(uint64_t)t.tv_nsec/1000u;
}
/*
*********************************************************************************************************
*                                        tx
* Description: Simulate the driver transmit callback for concurrent producers.
* Parameters : l : [I] Logical channel handle.
*              m : [I] CAN frame to submit.
*              token : [I] Unique token for the submitted CAN frame.
*              deadline_us : [I] Absolute deadline in microseconds.
* Return     : A simulated TP_DL submission result.
* Notes      : None.
*********************************************************************************************************
*/
static tp_dl_result_t TP_CALL tx(can_iso_tp_link_t* l,const struct tp_can_frame_t* m,uint64_t token, uint64_t deadline_us)
{
	(void)deadline_us;
	if(manager_mode)
	{
		assert(can_iso_tp_get_channel_id(l)<PRODUCERS);
		if(timestamp_mode)
			assert(can_iso_tp_manager_L_Data_confirm_at(&manager,m,0,token,manager_time_us(NULL))==TP_STATUS_OK);
		else
			assert(can_iso_tp_manager_L_Data_confirm(&manager,m,0,token)==TP_STATUS_OK);
	}
	else {last=*m;last_token=token;}
	return TP_DL_OK;
}
/*
*********************************************************************************************************
*                                        tx_done
* Description: Record and verify the final N-SDU transmission result in the application fixture.
* Parameters : l : [I] Logical channel handle.
*              addressing_type : [I] Physical or functional addressing lane.
*              data : [I] N-SDU payload bytes.
*              len : [I] Byte count of the relevant data.
*              result : [I] Final N-SDU transport result.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void TP_CALL tx_done(can_iso_tp_link_t* l,tp_addressing_type_t addressing_type,const uint8_t* data,uint32_t len,tp_result_t result)
{
	(void)data;(void)len;assert(addressing_type==0);
	if(manager_mode)
	{
		assert(result==N_OK&&can_iso_tp_get_channel_id(l)<PRODUCERS);
		atomic_fetch_add(&sent[can_iso_tp_get_channel_id(l)],1);
	}
	else tx_result=result;
}
/*
*********************************************************************************************************
*                                        rx_done
* Description: Record or verify the received N-SDU and its final transport result.
* Parameters : l : [I] Logical channel handle.
*              data : [I] N-SDU payload bytes.
*              len : [I] Byte count of the relevant data.
*              result : [I] Final N-SDU transport result.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void TP_CALL rx_done(can_iso_tp_link_t* l,const uint8_t* data,uint32_t len,tp_result_t result)
{
	assert(result==N_OK&&len==1&&data[0]<PRODUCERS);
	if(manager_mode)assert(can_iso_tp_get_channel_id(l)==data[0]);
	atomic_fetch_add(&received[data[0]],1);
}
/*
*********************************************************************************************************
*                                        producer
* Description: Generate transport requests from a concurrent producer thread.
* Parameters : arg : [I] Opaque context passed to the callback or thread.
* Return     : Thread return value (NULL).
* Notes      : None.
*********************************************************************************************************
*/
static void* producer(void* arg)
{
	unsigned id=(unsigned)(uintptr_t)arg; // CAN identifier and frame format, or numeric channel identifier.
	unsigned i; // Iteration index for the current loop.
	uint64_t last_snapshot /* Previous diagnostics snapshot used for comparison. */ = 0, last_timing_snapshot /* Previous timing snapshot used for comparison. */ = 0;
	struct tp_can_frame_t msg={0}; // CAN frame being encoded, copied, submitted or inspected.
	msg.id.id=manager_mode?0x700+id:0x7e8;msg.dlc=8;msg.data[0]=1;msg.data[1]=(uint8_t)id;
	for(i=0;i<MESSAGES;i++)
	{
		if(manager_mode)
		{
			assert(can_iso_tp_manager_N_USData_request(&manager,(uint16_t)id,0,req,2)==TP_STATUS_OK);
			if(timestamp_mode)
				assert(can_iso_tp_manager_L_Data_indication_at(&manager,&msg,manager_time_us(NULL))==TP_STATUS_OK);
			else
				assert(can_iso_tp_manager_L_Data_indication(&manager,&msg)==TP_STATUS_OK);
			while(atomic_load(&sent[id])!=i+1)sched_yield();
		}
		else assert(can_iso_tp_L_Data_indication(&link,&msg)==TP_STATUS_OK);
		while(atomic_load(&received[id])!=i+1) sched_yield();
		if (manager_mode)
		{
			struct tp_diagnostics_t d; // Diagnostic snapshot or live diagnostic counters.
			struct can_iso_tp_timing_stats_t timing; // Transport timing statistics for the selected channel.
			assert(can_iso_tp_manager_get_diagnostics(&manager, &d) == TP_STATUS_OK);
			assert(can_iso_tp_get_timing_stats(&channels[id], &timing) == TP_STATUS_OK);
			assert(d.snapshot_time_us >= last_snapshot && timing.snapshot_time_us >= last_timing_snapshot);
			assert(!d.event_overflows);
			last_snapshot = d.snapshot_time_us;
			last_timing_snapshot = timing.snapshot_time_us;
		}
	}
	return NULL;
}
/*
*********************************************************************************************************
*                                        poller
* Description: Call manager processing from the dedicated polling thread.
* Parameters : arg : [I] Opaque context passed to the callback or thread.
* Return     : Thread return value (NULL).
* Notes      : None.
*********************************************************************************************************
*/
static void* poller(void* arg)
{
	struct timespec delay={0,100000}; // Time delay used to exercise concurrency or timestamp ordering.
	(void)arg;
	while(!atomic_load(&end_poll))
	{
		assert(can_iso_tp_manager_process(&manager)==TP_STATUS_OK);
		nanosleep(&delay,NULL);
	}
	return NULL;
}
/*
*********************************************************************************************************
*                                        test_manager_threads
* Description: Exercise concurrent event admission, polling and snapshot access.
* Parameters : use_timestamps : [I] Nonzero to exercise explicit DL timestamp APIs.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void test_manager_threads(int use_timestamps)
{
	pthread_t threads /* Producer thread handles. */[PRODUCERS],poll_thread /* Thread handle for the manager polling routine. */;
	struct can_iso_tp_init_t c; // Channel initialization settings.
	struct can_iso_tp_manager_init_t m={0}; // Manager initialization settings.
	unsigned i; // Iteration index for the current loop.
	assert(test_shutdown(&manager)==TP_STATUS_OK);
	manager_mode=1;timestamp_mode=use_timestamps;
	m.get_time_us=manager_time_us;m.L_Data_request=tx;
	assert(can_iso_tp_manager_create(&manager,&m)==TP_STATUS_OK);
	for(i=0;i<PRODUCERS;i++)
	{
		can_iso_tp_init_defaults(&c);
		c.address.physical_tx_id.id=0x710+i;c.address.physical_rx_id.id=0x700+i;
		c.address.channel_mode = TP_CHANNEL_PHYSICAL_ONLY;c.rx_buffer=rx_buffers[i];c.rx_buffer_capacity=sizeof(rx_buffers[i]);
		c.callbacks.N_USData_confirm=tx_done;c.callbacks.N_USData_indication=rx_done;
		assert(can_iso_tp_manager_add_channel(&manager,(uint16_t)i,&channels[i],&physical_channels[i],&c)==TP_STATUS_OK);
		atomic_store(&received[i],0);
		atomic_store(&sent[i],0);
	}
	atomic_store(&end_poll,0);
	assert(pthread_create(&poll_thread,NULL,poller,NULL)==0);
	for(i=0;i<PRODUCERS;i++)assert(pthread_create(&threads[i],NULL,producer,(void*)(uintptr_t)i)==0);
	for(i=0;i<PRODUCERS;i++)assert(pthread_join(threads[i],NULL)==0);
	atomic_store(&end_poll,1);
	assert(pthread_join(poll_thread,NULL)==0);
	for(i=0;i<PRODUCERS;i++)assert(atomic_load(&received[i])==MESSAGES&&atomic_load(&sent[i])==MESSAGES);
	assert(!manager.event_count&&!manager.event_owner_active&&!manager.event_fault);
	printf("PASS %u concurrent TX requests/confirmations and %u RX events across %u channels with poll thread (%s)\n",
		PRODUCERS*MESSAGES,PRODUCERS*MESSAGES,PRODUCERS,use_timestamps?"explicit DL timestamps":"software arrival timestamps");
}
/*
*********************************************************************************************************
*                                        main
* Description: Run the concurrent producer and poller transport tests.
* Parameters : None.
* Return     : Zero on successful completion; nonzero on reported failure.
* Notes      : None.
*********************************************************************************************************
*/
int main(void)
{
	pthread_t threads /* Producer thread handles. */[PRODUCERS],poll_thread /* Thread handle for the manager polling routine. */;
	struct can_iso_tp_init_t c; // Channel initialization settings.
	struct timespec delay={0,30000000}; // Time delay used to exercise concurrency or timestamp ordering.
	struct can_iso_tp_manager_init_t m={0}; // Manager initialization settings.
	unsigned i; // Iteration index for the current loop.
	can_iso_tp_init_defaults(&c);
	c.address.physical_tx_id.id=0x7e0;c.address.physical_rx_id.id=0x7e8;c.address.functional_tx_id.id=0x7df;
	c.rx_buffer=buff;c.rx_buffer_capacity=sizeof(buff);
	c.timing.n_as_ms=10;c.callbacks.N_USData_confirm=tx_done;c.callbacks.N_USData_indication=rx_done;
	m.L_Data_request=tx;m.get_time_us=manager_time_us;
	assert(can_iso_tp_manager_create(&manager,&m)==TP_STATUS_OK);
	assert(can_iso_tp_manager_add_channel(&manager,0,&link,&physical,&c)==TP_STATUS_OK);
	assert(can_iso_tp_N_USData_request(&link,0,req,2)==TP_STATUS_OK);
	nanosleep(&delay,NULL);
	assert(can_iso_tp_L_Data_confirm(&link,&last,0,last_token)==TP_STATUS_OK);
	assert(tx_result==N_TIMEOUT_A);
	puts("PASS real monotonic clock detects late confirmation without polling");

	assert(pthread_create(&poll_thread,NULL,poller,NULL)==0);
	for(i=0;i<PRODUCERS;i++) assert(pthread_create(&threads[i],NULL,producer,(void*)(uintptr_t)i)==0);
	for(i=0;i<PRODUCERS;i++) assert(pthread_join(threads[i],NULL)==0);
	atomic_store(&end_poll,1);
	assert(pthread_join(poll_thread,NULL)==0);
	for(i=0;i<PRODUCERS;i++) assert(atomic_load(&received[i])==MESSAGES);
	assert(link.manager->event_count==0&&!link.manager->event_owner_active&&!link.manager->event_fault);
	printf("PASS %u concurrent RX events, no losses with poll thread\n",PRODUCERS*MESSAGES);
	if(ISO_TP_MAX_CHANNELS>=PRODUCERS)
	{
		test_manager_threads(0);
		test_manager_threads(1);
	}
	assert(test_shutdown(&manager)==TP_STATUS_OK);
	return 0;
}
