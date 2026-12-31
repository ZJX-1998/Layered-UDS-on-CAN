/*
*********************************************************************************************************
*                                        test_pc_worker.c
* Description: Regression test: PC worker.
*********************************************************************************************************
*/
// Expose the POSIX.1-2008 API used by the test.
#define _POSIX_C_SOURCE 200809L
#include "test_shutdown.h"
#include "../examples/tp_pc_worker.h"
#include "can_iso_tp_private.h"
#include <assert.h>
#include <stdio.h>
#include <stdatomic.h>
#include <sched.h>
#include <time.h>

// Number of logical channels in the worker stress test.
#define WORKER_CHANNELS 4u
// Number of messages issued in the worker test.
#define WORKER_MESSAGES 1500u
static struct tp_pc_worker_t worker; // Native process-only worker object used by the test.
static struct can_iso_tp_manager_t manager; // Manager instance for the simulated or active CAN bus.
static struct can_iso_tp_link_t links[WORKER_CHANNELS]; // Logical channel handles or native link array.
static struct can_iso_tp_physical_t physical[WORKER_CHANNELS]; // Physical transmit and receive context associated with the channel.
static uint8_t rx_buffers[WORKER_CHANNELS][256]; // Receive reassembly storage for the test channels.
static const uint8_t request_data[2] = {0x10,3}; // Application transmit data or per-channel request storage.
static atomic_uint tx_count /* Number of recorded transmit completion callbacks. */[WORKER_CHANNELS], rx_count /* Number of receive indications recorded by the fixture. */[WORKER_CHANNELS], issued /* Count of issued requests. */;
static atomic_int result /* Current API, DL or final N-SDU result. */[WORKER_CHANNELS], hold_confirmation /* Flag enabling delayed simulated confirmation. */;
static unsigned active_channels; // Number of registered channels participating in worker traffic.
static struct tp_can_frame_t held_frames[WORKER_CHANNELS]; // Frames retained by the simulated driver pending confirmation.
static uint64_t held_tokens[WORKER_CHANNELS]; // Tokens corresponding to held driver frames.

/*
*********************************************************************************************************
*                                        monotonic_us
* Description: Read the native monotonic clock for worker scheduling.
* Parameters : None.
* Return     : Current time in microseconds.
* Notes      : None.
*********************************************************************************************************
*/
static uint64_t monotonic_us(void)
{
	struct timespec ts; // Timestamp used in the test or POSIX time structure.
	assert(clock_gettime(CLOCK_MONOTONIC, &ts) == 0);
	return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}
/*
*********************************************************************************************************
*                                        wait_count
* Description: Wait for an atomic callback counter to reach the expected value.
* Parameters : counter : [I] Saturating or atomic counter.
*              expected : [I] Expected callback counter value.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void wait_count(atomic_uint* counter, unsigned expected)
{
	uint64_t deadline = monotonic_us() + 10000000u; // Absolute test deadline in microseconds.
	while (atomic_load(counter) < expected)
	{
		assert(monotonic_us() < deadline);
		sched_yield();
	}
}
/*
*********************************************************************************************************
*                                        driver
* Description: Simulate driver submissions, confirmations and configured fault conditions.
* Parameters : link : [I] Logical channel handle.
*              msg : [I] CAN frame associated with the operation.
*              token : [I] Unique token for the submitted CAN frame.
*              deadline_us : [I] Absolute deadline in microseconds.
* Return     : A simulated TP_DL submission result.
* Notes      : None.
*********************************************************************************************************
*/
static tp_dl_result_t TP_CALL driver(can_iso_tp_link_t* link, const struct tp_can_frame_t* msg, uint64_t token, uint64_t deadline_us)
{
	assert(pthread_equal(pthread_self(), worker.thread));
	if (monotonic_us() > deadline_us)
		return TP_DL_EXPIRED;
	if (!atomic_load(&hold_confirmation))
		assert(can_iso_tp_L_Data_confirm_at(link, msg, 0, token, monotonic_us()) == TP_STATUS_OK);
	else
	{
		unsigned id = can_iso_tp_get_channel_id(link); // CAN identifier and frame format, or numeric channel identifier.
		held_frames[id] = *msg;
		held_tokens[id] = token;
	}
	atomic_fetch_add(&issued, 1);
	return TP_DL_OK;
}
/*
*********************************************************************************************************
*                                        tx_done
* Description: Record and verify the final N-SDU transmission result in the application fixture.
* Parameters : link : [I] Logical channel handle.
*              type : [I] Physical or functional addressing lane.
*              data : [I] N-SDU payload bytes.
*              length : [I] Payload length in bytes.
*              status : [I] Final N-SDU transport result.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void TP_CALL tx_done(can_iso_tp_link_t* link, tp_addressing_type_t type, const uint8_t data[], uint32_t length, tp_result_t status)
{
	unsigned id = can_iso_tp_get_channel_id(link); // CAN identifier and frame format, or numeric channel identifier.
	assert(pthread_equal(pthread_self(), worker.thread));
	assert(id < active_channels && type == TP_PHYSICAL && data == request_data && length == sizeof(request_data));
	atomic_store(&result[id], status);
	atomic_fetch_add(&tx_count[id], 1);
}
/*
*********************************************************************************************************
*                                        rx_done
* Description: Record or verify the received N-SDU and its final transport result.
* Parameters : link : [I] Logical channel handle.
*              data : [I] N-SDU payload bytes.
*              length : [I] Payload length in bytes.
*              status : [I] Final N-SDU transport result.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void TP_CALL rx_done(can_iso_tp_link_t* link, const uint8_t data[], uint32_t length, tp_result_t status)
{
	unsigned id = can_iso_tp_get_channel_id(link); // CAN identifier and frame format, or numeric channel identifier.
	assert(pthread_equal(pthread_self(), worker.thread));
	assert(id < active_channels && status == N_OK && length == 1 && data[0] == id);
	atomic_fetch_add(&rx_count[id], 1);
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
	unsigned id = (unsigned)(uintptr_t)arg; // CAN identifier and frame format, or numeric channel identifier.
	unsigned i; // Iteration index for the current loop.
	struct tp_can_frame_t msg = {0}; // CAN frame being encoded, copied, submitted or inspected.
	msg.id.id = 0x700u + id; msg.dlc = 8; msg.data[0] = 1; msg.data[1] = (uint8_t)id;
	for (i = 0; i < WORKER_MESSAGES; i++)
	{
		assert(can_iso_tp_N_USData_request(&links[id], TP_PHYSICAL, request_data, sizeof(request_data)) == TP_STATUS_OK);
		assert(can_iso_tp_L_Data_indication(&links[id], &msg) == TP_STATUS_OK);
		wait_count(&tx_count[id], i + 1u);
		wait_count(&rx_count[id], i + 1u);
		assert(atomic_load(&result[id]) == N_OK);
	}
	return NULL;
}
/*
*********************************************************************************************************
*                                        drain_confirmer
* Description: Issue held driver confirmations during controlled worker shutdown.
* Parameters : context : [I] Opaque application or thread context.
* Return     : Thread return value (NULL).
* Notes      : None.
*********************************************************************************************************
*/
static void* drain_confirmer(void* context)
{
	tp_manager_state_t state; // Manager lifecycle state under inspection.
	unsigned i; // Iteration index for the current loop.
	(void)context;
	do {
		assert(can_iso_tp_manager_get_state(&manager, &state) == TP_STATUS_OK);
		sched_yield();
	} while (state == TP_MANAGER_RUNNING || state == TP_MANAGER_STOP_REQUESTED);
	assert(state == TP_MANAGER_STOP_DRAINING);
	for (i = 0; i < active_channels; i++)
		assert(can_iso_tp_manager_L_Data_confirm(&manager, &held_frames[i], 0, held_tokens[i]) == TP_STATUS_OK);
	return NULL;
}

/*
*********************************************************************************************************
*                                        stop_producer
* Description: Exercise request admission concurrently with worker shutdown.
* Parameters : context : [I] Opaque application or thread context.
* Return     : Thread return value (NULL).
* Notes      : None.
*********************************************************************************************************
*/
static void* stop_producer(void* context)
{
	struct tp_can_frame_t msg = {0}; // CAN frame being encoded, copied, submitted or inspected.
	unsigned wanted = WORKER_MESSAGES + 1u; // Expected number of completions or requested channels.
	tp_manager_state_t state; // Manager lifecycle state under inspection.
	(void)context;
	msg.id.id = 0x700; msg.dlc = 8; msg.data[0] = 1; msg.data[1] = 0;
	for (;;)
	{
		tp_status_t status = can_iso_tp_L_Data_indication(&links[0], &msg); // API admission or operation status.
		if (status == TP_STATUS_STOPPED)
			return NULL;
		assert(status == TP_STATUS_OK);
		while (atomic_load(&rx_count[0]) < wanted)
		{
			assert(can_iso_tp_manager_get_state(&manager, &state) == TP_STATUS_OK);
			if (state != TP_MANAGER_RUNNING)
				break;
			sched_yield();
		}
		wanted++;
	}
}
/*
*********************************************************************************************************
*                                        main
* Description: Run the native worker, concurrency and shutdown test suite.
* Parameters : None.
* Return     : Zero on successful completion; nonzero on reported failure.
* Notes      : None.
*********************************************************************************************************
*/
int main(void)
{
	pthread_t producers /* Producer thread handles or contexts. */[WORKER_CHANNELS], stopping_producer /* Thread handle for a producer racing with shutdown. */, confirmer /* Thread handle for delayed driver confirmations. */;
	struct can_iso_tp_manager_init_t m = {0}; // Manager initialization settings.
	struct can_iso_tp_init_t c; // Channel initialization settings.
	struct tp_diagnostics_t stats; // Diagnostic snapshot or live diagnostic counters.
	tp_manager_state_t state; // Manager lifecycle state under inspection.
	unsigned i; // Iteration index for the current loop.
	active_channels = ISO_TP_MAX_CHANNELS < WORKER_CHANNELS ? ISO_TP_MAX_CHANNELS : WORKER_CHANNELS;
	m.L_Data_request = driver;
	assert(tp_pc_worker_init(&worker, &m) == 0);
	assert(can_iso_tp_manager_create(&manager, &m) == TP_STATUS_OK);
	for (i = 0; i < active_channels; i++)
	{
		can_iso_tp_init_defaults(&c);
		c.address.physical_tx_id.id = 0x600u + i;
		c.address.physical_rx_id.id = 0x700u + i;
		c.rx_buffer = rx_buffers[i]; c.rx_buffer_capacity = sizeof(rx_buffers[i]);
		c.callbacks.N_USData_confirm = tx_done; c.callbacks.N_USData_indication = rx_done;
		c.timing.n_as_ms = 500;
		assert(can_iso_tp_manager_add_channel(&manager, (uint16_t)i, &links[i], &physical[i], &c) == TP_STATUS_OK);
	}
	assert(tp_pc_worker_start(&worker, &manager) == 0);
	for (i = 0; i < active_channels; i++)
		assert(pthread_create(&producers[i], NULL, producer, (void*)(uintptr_t)i) == 0);
	for (i = 0; i < active_channels; i++)
		assert(pthread_join(producers[i], NULL) == 0);
	printf("PASS native worker: %u concurrent TX/confirm and %u RX on %u channels; callbacks confined to worker\n",
		active_channels * WORKER_MESSAGES, active_channels * WORKER_MESSAGES, active_channels);
	//No more producer events: the native timer alone must deliver the N_As timeout.
	atomic_store(&hold_confirmation, 1);
	assert(can_iso_tp_N_USData_request(&links[0], TP_PHYSICAL, request_data, sizeof(request_data)) == TP_STATUS_OK);
	wait_count(&tx_count[0], WORKER_MESSAGES + 1u);
	assert(atomic_load(&result[0]) == N_TIMEOUT_A);
	puts("PASS native worker wakes at N_As deadline with no incoming events");
	assert(can_iso_tp_manager_L_Data_confirm(&manager, &held_frames[0], 0, held_tokens[0]) == TP_STATUS_OK);
	//Stop while DL owns requests, without waiting for the A timer.
	for (i = 0; i < active_channels; i++)
		assert(can_iso_tp_N_USData_request(&links[i], TP_PHYSICAL, request_data, sizeof(request_data)) == TP_STATUS_OK);
	wait_count(&issued, active_channels * WORKER_MESSAGES + 1u + active_channels);
	assert(pthread_create(&stopping_producer, NULL, stop_producer, NULL) == 0);
	wait_count(&rx_count[0], WORKER_MESSAGES + 10u);
	assert(pthread_create(&confirmer, NULL, drain_confirmer, NULL) == 0);
	assert(tp_pc_worker_stop_join(&worker, TP_STOP_DRAIN, 1000) == 0);
	assert(pthread_join(stopping_producer, NULL) == 0);
	assert(pthread_join(confirmer, NULL) == 0);
	for (i = 0; i < active_channels; i++)
	{
		assert(atomic_load(&tx_count[i]) == WORKER_MESSAGES + 1u + (i == 0));
		assert(atomic_load(&result[i]) == N_CANCELLED);
		assert(can_iso_tp_N_USData_request(&links[i], TP_PHYSICAL, request_data, sizeof(request_data)) == TP_STATUS_STOPPED);
	}
	assert(can_iso_tp_manager_get_state(&manager, &state) == TP_STATUS_OK && state == TP_MANAGER_STOPPED);
	assert(can_iso_tp_manager_get_diagnostics(&manager, &stats) == TP_STATUS_OK && stats.event_overflows == 0 && !stats.dl_pending_confirmations && !stats.stop_timeouts);
	assert(can_iso_tp_manager_destroy(&manager) == TP_STATUS_OK);
	tp_pc_worker_destroy(&worker);
	puts("PASS V9 native worker drain/join with concurrent RX producer and late DL confirmer, exact cancellation and safe destruction");
	return 0;
}
